#include "templater/server.h"

#include "templater/hash.h"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using templater::template_hash;

class TempDirectory {
public:
    TempDirectory() {
        std::string pattern = (fs::temp_directory_path() / "templater-server-XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) throw std::runtime_error("mkdtemp");
        path_ = pattern;
    }
    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    std::string path() const { return path_.string(); }

private:
    fs::path path_;
};

templater::Config loopback(int port, const std::string &cache_directory) {
    templater::Config config;
    config.address = "127.0.0.1";
    config.port = static_cast<std::uint16_t>(port);
    config.cache_directory = cache_directory;
    return config;
}

class RunningServer {
public:
    explicit RunningServer(templater::Config config = {})
        : log_([this](std::string_view line) { lines_.emplace_back(line); },
               [] { return std::chrono::system_clock::now(); }) {
        config.address = "127.0.0.1";
        config.port = 0;
        config.cache_directory = directory_.path();
        server_ = std::make_unique<templater::Server>(config, log_);
        std::promise<int> bound;
        auto future = bound.get_future();
        thread_ = std::thread([this, &bound] { server_->run([&bound](int port) { bound.set_value(port); }); });
        port_ = future.get();
    }
    ~RunningServer() { stop(); }

    // Stops the server. Afterwards, lines() may be read.
    void stop() {
        if (!thread_.joinable()) return;
        server_->stop();
        thread_.join();
    }

    int port() const { return port_; }
    const std::vector<std::string> &lines() const { return lines_; }

private:
    TempDirectory directory_;
    std::vector<std::string> lines_;
    templater::Logger log_;
    std::unique_ptr<templater::Server> server_;
    std::thread thread_;
    int port_ = 0;
};

struct Response {
    int status = 0;
    std::map<std::string, std::string> headers; // names in lowercase
    std::string body;

    std::string header(const std::string &name) const {
        const auto found = headers.find(name);
        return found == headers.end() ? std::string() : found->second;
    }
};

// One client connection.
class Client {
public:
    explicit Client(int port) {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        timeval timeout{5, 0};
        setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
        const int one = 1;
        setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(static_cast<std::uint16_t>(port));
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        connected_ = connect(fd_, reinterpret_cast<sockaddr *>(&address), sizeof address) == 0;
    }
    ~Client() { close(fd_); }

    bool connected() const { return connected_; }

    bool send(const std::string &bytes) {
        return ::send(fd_, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(bytes.size());
    }

    // Reads one response, with a Content-Length body. Nothing when the
    // connection closes or times out first.
    std::optional<Response> receive() {
        std::size_t header_end;
        while ((header_end = buffer_.find("\r\n\r\n")) == std::string::npos) {
            if (!fill()) return std::nullopt;
        }
        Response response;
        const std::string head = buffer_.substr(0, header_end);
        std::size_t line_end = head.find("\r\n");
        const std::string status_line = head.substr(0, line_end);
        if (status_line.rfind("HTTP/1.1 ", 0) != 0) return std::nullopt;
        response.status = std::stoi(status_line.substr(9, 3));
        while (line_end != std::string::npos) {
            const std::size_t start = line_end + 2;
            line_end = head.find("\r\n", start);
            const std::string line = head.substr(start, line_end == std::string::npos ? std::string::npos : line_end - start);
            const std::size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string name = line.substr(0, colon);
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
            std::size_t value = colon + 1;
            while (value < line.size() && line[value] == ' ') ++value;
            response.headers[name] = line.substr(value);
        }
        const std::size_t length = std::stoul(response.header("content-length"));
        while (buffer_.size() < header_end + 4 + length) {
            if (!fill()) return std::nullopt;
        }
        response.body = buffer_.substr(header_end + 4, length);
        buffer_.erase(0, header_end + 4 + length);
        return response;
    }

    // True when the server closes the connection, with nothing more to read.
    bool closed() {
        if (!buffer_.empty()) return false;
        return !fill() && last_read_ == 0;
    }

private:
    bool fill() {
        char chunk[65536];
        const ssize_t n = recv(fd_, chunk, sizeof chunk, 0);
        last_read_ = n;
        if (n <= 0) return false;
        buffer_.append(chunk, static_cast<std::size_t>(n));
        return true;
    }

    int fd_;
    bool connected_ = false;
    std::string buffer_;
    ssize_t last_read_ = -1;
};

std::string post(const std::string &path, const std::string &body, const std::string &extra_headers = "") {
    return "POST " + path + " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n" + extra_headers + "\r\n" + body;
}

std::string get(const std::string &path) { return "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n"; }

// Sends a request on a new connection and returns the response.
Response round_trip(int port, const std::string &request) {
    Client client(port);
    EXPECT_TRUE(client.connected());
    EXPECT_TRUE(client.send(request));
    auto response = client.receive();
    EXPECT_TRUE(response.has_value());
    return response.value_or(Response{});
}

std::string error_code(const Response &response) {
    const std::string prefix = "{\"error\":\"";
    if (response.body.rfind(prefix, 0) != 0) return "";
    return response.body.substr(prefix.size(), response.body.find('"', prefix.size()) - prefix.size());
}

TEST(Server, MissThenSupplyThenHitOnOneConnection) {
    RunningServer server;
    const std::string source = "Hello {{name}}!";
    const std::string hash = template_hash(source);
    Client client(server.port());
    ASSERT_TRUE(client.connected());

    ASSERT_TRUE(client.send(post("/render", R"({"hash": ")" + hash + R"(", "data": {"name": "<Ann>"}})")));
    auto miss = client.receive();
    ASSERT_TRUE(miss);
    EXPECT_EQ(miss->status, 404);
    EXPECT_EQ(error_code(*miss), "template_not_cached");
    EXPECT_EQ(miss->header("content-type"), "application/json");

    ASSERT_TRUE(client.send(post("/render", R"({"template": "Hello {{name}}!", "data": {"name": "<Ann>"}})")));
    auto supplied = client.receive();
    ASSERT_TRUE(supplied);
    EXPECT_EQ(supplied->status, 200) << supplied->body;
    EXPECT_EQ(supplied->body, "Hello &lt;Ann&gt;!");
    EXPECT_EQ(supplied->header("content-type"), "text/html; charset=utf-8");
    EXPECT_EQ(supplied->header("template-hash"), hash);
    EXPECT_EQ(supplied->header("uwebsockets"), "");

    ASSERT_TRUE(client.send(post("/render", R"({"hash": ")" + hash + R"(", "format": "text", "data": {"name": "<Bo>"}})")));
    auto hit = client.receive();
    ASSERT_TRUE(hit);
    EXPECT_EQ(hit->status, 200) << hit->body;
    EXPECT_EQ(hit->body, "Hello <Bo>!");
    EXPECT_EQ(hit->header("content-type"), "text/plain; charset=utf-8");
    EXPECT_EQ(hit->header("template-hash"), hash);

    server.stop();
    std::vector<std::string> requests;
    for (const auto &line : server.lines()) {
        if (line.find(" INFO request ") != std::string::npos) requests.push_back(line);
    }
    ASSERT_EQ(requests.size(), 3u);
    EXPECT_NE(requests[0].find("status=404 error=template_not_cached hash=" + hash), std::string::npos) << requests[0];
    EXPECT_NE(requests[1].find("status=200 error=- hash=" + hash), std::string::npos) << requests[1];
    EXPECT_NE(requests[1].find(" template=15 output=18 "), std::string::npos) << requests[1];
    for (const auto &line : server.lines()) EXPECT_EQ(line.find("Ann"), std::string::npos) << line;
}

TEST(Server, AnswersEveryError) {
    templater::Config config;
    config.max_body = 1000;
    RunningServer server(config);
    const int port = server.port();

    Response response = round_trip(port, post("/render", "{"));
    EXPECT_EQ(response.status, 400);
    EXPECT_EQ(error_code(response), "invalid_request");

    response = round_trip(port, post("/render", R"({"template": "{{#if}}"})"));
    EXPECT_EQ(response.status, 422);
    EXPECT_EQ(error_code(response), "template_invalid");
    EXPECT_NE(response.body.find("\"line\":1,\"column\":"), std::string::npos) << response.body;

    response = round_trip(port, post("/render", R"({"template": "x", "data": [[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]})"));
    EXPECT_EQ(response.status, 413);
    EXPECT_EQ(error_code(response), "json_too_deep");

    response = round_trip(port, get("/render"));
    EXPECT_EQ(response.status, 405);
    EXPECT_EQ(error_code(response), "method_not_allowed");
    EXPECT_EQ(response.header("allow"), "POST");
    EXPECT_EQ(round_trip(port, "PUT /render HTTP/1.1\r\nHost: x\r\nContent-Length: 2\r\n\r\n{}").status, 405);

    for (const std::string path : {"/", "/nothing", "/render/x", "/healthz"}) {
        response = round_trip(port, get(path));
        EXPECT_EQ(response.status, 404) << path;
        EXPECT_EQ(error_code(response), "not_found") << path;
    }
    EXPECT_EQ(round_trip(port, post("/other", "{}")).status, 404);
}

TEST(Server, RefusesAnOversizedBodyByItsLengthAndCloses) {
    templater::Config config;
    config.max_body = 1000;
    RunningServer server(config);
    Client client(server.port());
    // Only the headers: the refusal must not wait for the body.
    ASSERT_TRUE(client.send("POST /render HTTP/1.1\r\nHost: x\r\nContent-Length: 1001\r\n\r\n"));
    auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 413);
    EXPECT_EQ(error_code(*response), "body_too_large");
    EXPECT_EQ(response->header("connection"), "close");
    EXPECT_TRUE(client.closed());

    const std::string body = R"({"template": "x", "pad": ")" + std::string(1000 - 28, 'x') + "\"}";
    ASSERT_EQ(body.size(), 1000u);
    EXPECT_EQ(round_trip(server.port(), post("/render", body)).status, 200);
}

std::string chunked(const std::vector<std::string> &chunks) {
    std::string request = "POST /render HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n";
    for (const auto &chunk : chunks) {
        char size[16];
        std::snprintf(size, sizeof size, "%zx\r\n", chunk.size());
        request += size + chunk + "\r\n";
    }
    return request + "0\r\n\r\n";
}

TEST(Server, AcceptsChunkedBodies) {
    RunningServer server;
    Client client(server.port());
    ASSERT_TRUE(client.send(chunked({R"({"templ)", R"(ate": "{{a}})", R"(-{{b}}", "data": {"a": 1, "b": 2}})"})));
    auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200) << response->body;
    EXPECT_EQ(response->body, "1-2");
    // And the connection is still good.
    ASSERT_TRUE(client.send(post("/render", R"({"template": "again"})")));
    response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->body, "again");
}

TEST(Server, CountsChunkedBodiesAgainstTheLimit) {
    templater::Config config;
    config.max_body = 1000;
    RunningServer server(config);
    Client client(server.port());
    ASSERT_TRUE(client.send(chunked({R"({"template": "x", "pad": ")", std::string(600, 'x'), std::string(600, 'x'),
                                     "\"}"})));
    auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 413);
    EXPECT_EQ(error_code(*response), "body_too_large");
    EXPECT_TRUE(client.closed());
}

TEST(Server, AcceptsABodySplitAcrossManyPackets) {
    RunningServer server;
    Client client(server.port());
    const std::string request =
        post("/render", R"({"template": "{{#each this}}{{this}};{{/each}}", "data": [1, "two", 3.5, true]})");
    for (const char c : request) {
        ASSERT_TRUE(client.send(std::string(1, c)));
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200) << response->body;
    EXPECT_EQ(response->body, "1;two;3.5;true;");
}

TEST(Server, AnswersRequestsSentTogetherInOrder) {
    RunningServer server;
    Client client(server.port());
    ASSERT_TRUE(client.send(post("/render", R"({"template": "one"})") + post("/render", R"({"template": "two"})")));
    auto first = client.receive();
    auto second = client.receive();
    ASSERT_TRUE(first && second);
    EXPECT_EQ(first->body, "one");
    EXPECT_EQ(second->body, "two");
}

TEST(Server, DropsARequestAbortedWhileItsBodyArrives) {
    RunningServer server;
    {
        Client client(server.port());
        ASSERT_TRUE(client.send("POST /render HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\n{\"template\""));
        // Time for the start of the body to be read.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        EXPECT_EQ(round_trip(server.port(), post("/render", R"({"template": "x"})")).status, 200);
    }
    // The server carries on.
    EXPECT_EQ(round_trip(server.port(), post("/render", R"({"template": "y"})")).body, "y");
    server.stop();
    std::size_t aborted = 0;
    for (const auto &line : server.lines()) {
        if (line.find(" INFO request status=0 error=aborted hash=- body=11 ") != std::string::npos) ++aborted;
    }
    EXPECT_EQ(aborted, 1u);
}

TEST(Server, FailsWhenThePortIsTaken) {
    RunningServer server;
    ASSERT_NE(server.port(), 0);
    TempDirectory directory;
    templater::Logger log([](std::string_view) {}, [] { return std::chrono::system_clock::now(); });
    templater::Server second(loopback(server.port(), directory.path()), log);
    int bound = -1;
    EXPECT_FALSE(second.run([&bound](int port) { bound = port; }));
    EXPECT_EQ(bound, 0);
}

TEST(Server, RefusesACacheDirectoryInUse) {
    TempDirectory directory;
    templater::Logger log([](std::string_view) {}, [] { return std::chrono::system_clock::now(); });
    templater::Server first(loopback(0, directory.path()), log);
    EXPECT_THROW(templater::Server(loopback(0, directory.path()), log), std::system_error);
}

} // namespace
