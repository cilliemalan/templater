// An HTTP test harness: a server running on its own thread, and a raw client.
#pragma once

#include "templater/hash.h"
#include "templater/server.h"

#include <gtest/gtest.h>
#include <openssl/err.h>
#include <openssl/ssl.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace server_test {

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

inline templater::Config loopback(int port, const std::string &cache_directory) {
    templater::Config config;
    config.address = "127.0.0.1";
    config.port = static_cast<std::uint16_t>(port);
    config.cache_directory = cache_directory;
    return config;
}

class RunningServer {
public:
    // `shutdown_requests`, when given, is polled by the server as signals are.
    explicit RunningServer(templater::Config config = {}, std::function<int()> shutdown_requests = {})
        : log_([this](std::string_view line) { lines_.emplace_back(line); },
               [] { return std::chrono::system_clock::now(); }) {
        config.address = "127.0.0.1";
        config.port = 0;
        config.cache_directory = directory_.path();
        server_ = std::make_unique<templater::Server>(config, log_);
        std::promise<int> bound;
        auto future = bound.get_future();
        std::promise<void> stopped;
        stopped_ = stopped.get_future();
        thread_ = std::thread([this, &bound, stopped = std::move(stopped), shutdown_requests]() mutable {
            server_->run([&bound](int port) { bound.set_value(port); }, shutdown_requests);
            stopped.set_value();
        });
        port_ = future.get();
    }
    ~RunningServer() { stop(); }

    // Stops the server gracefully and waits for it. Afterwards, lines() may be read.
    void stop() {
        if (!thread_.joinable()) return;
        if (!has_stopped()) server_->stop();
        thread_.join();
    }

    // Starts a graceful shutdown without waiting for it.
    void begin_stop() { server_->stop(); }

    // Stops the server at once.
    void stop_now() { server_->stop_now(); }

    // Whether run() returns within `timeout`.
    bool stops_within(std::chrono::milliseconds timeout) {
        return stopped_.wait_for(timeout) == std::future_status::ready;
    }
    bool has_stopped() { return stops_within(std::chrono::milliseconds(0)); }

    int port() const { return port_; }
    const std::vector<std::string> &lines() const { return lines_; }

private:
    TempDirectory directory_;
    std::vector<std::string> lines_;
    templater::Logger log_;
    std::unique_ptr<templater::Server> server_;
    std::thread thread_;
    std::future<void> stopped_;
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

// One client connection, over TCP or TLS.
class Client {
public:
    // Over TLS with this context, offering to resume `session` when given:
    // connected() is false when the handshake fails.
    Client(int port, SSL_CTX *tls, SSL_SESSION *session = nullptr) : Client(port) {
        if (!connected_) return;
        ssl_ = SSL_new(tls);
        SSL_set_fd(ssl_, fd_);
        if (session != nullptr) SSL_set_session(ssl_, session);
        SSL_set_tlsext_host_name(ssl_, "localhost");
        SSL_set1_host(ssl_, "localhost");
        connected_ = SSL_connect(ssl_) == 1;
        ERR_clear_error();
    }

    // A `receive_buffer` other than 0 sets the socket's receive buffer, to
    // make a slow client.
    explicit Client(int port, int receive_buffer = 0) {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        if (receive_buffer != 0) setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &receive_buffer, sizeof receive_buffer);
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
    ~Client() {
        if (ssl_ != nullptr) SSL_free(ssl_);
        if (fd_ >= 0) close(fd_);
    }
    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;

    bool connected() const { return connected_; }

    // The TLS session, or null over TCP.
    SSL *ssl() const { return ssl_; }

    // Closes the connection: with a FIN when `reset` is false, otherwise with
    // an RST, as a client that crashes or times out might.
    void abort(bool reset) {
        if (fd_ < 0) return;
        if (reset) {
            const linger hard{1, 0};
            setsockopt(fd_, SOL_SOCKET, SO_LINGER, &hard, sizeof hard);
        }
        close(fd_);
        fd_ = -1;
    }

    // Bytes received but not yet taken as a response: after receive() fails,
    // anything here is a reply cut short.
    std::size_t buffered() const { return buffer_.size(); }

    bool send(const std::string &bytes) {
        if (ssl_ != nullptr) {
            const bool sent = SSL_write(ssl_, bytes.data(), static_cast<int>(bytes.size())) == static_cast<int>(bytes.size());
            ERR_clear_error();
            return sent;
        }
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
        ssize_t n;
        if (ssl_ != nullptr) {
            n = SSL_read(ssl_, chunk, sizeof chunk);
            // A clean close, with or without close_notify, reads as an end of file.
            if (n <= 0) n = SSL_get_error(ssl_, static_cast<int>(n)) == SSL_ERROR_ZERO_RETURN ? 0 : -1;
            ERR_clear_error();
        } else {
            n = recv(fd_, chunk, sizeof chunk, 0);
        }
        last_read_ = n;
        if (n <= 0) return false;
        buffer_.append(chunk, static_cast<std::size_t>(n));
        return true;
    }

    int fd_;
    SSL *ssl_ = nullptr;
    bool connected_ = false;
    std::string buffer_;
    ssize_t last_read_ = -1;
};

inline std::string post(const std::string &path, const std::string &body, const std::string &extra_headers = "") {
    return "POST " + path + " HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n" + extra_headers + "\r\n" + body;
}

inline std::string get(const std::string &path) { return "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n"; }

// Sends a request on a new connection and returns the response, or nothing
// when the connection fails or closes first.
inline std::optional<Response> try_round_trip(int port, const std::string &request) {
    Client client(port);
    if (!client.connected() || !client.send(request)) return std::nullopt;
    return client.receive();
}

// Sends a request on a new connection and returns the response.
inline Response round_trip(int port, const std::string &request) {
    Client client(port);
    EXPECT_TRUE(client.connected());
    EXPECT_TRUE(client.send(request));
    auto response = client.receive();
    EXPECT_TRUE(response.has_value());
    return response.value_or(Response{});
}

inline std::string error_code(const Response &response) {
    const std::string prefix = "{\"error\":\"";
    if (response.body.rfind(prefix, 0) != 0) return "";
    return response.body.substr(prefix.size(), response.body.find('"', prefix.size()) - prefix.size());
}

inline std::string chunked(const std::vector<std::string> &chunks) {
    std::string request = "POST /render HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n";
    for (const auto &chunk : chunks) {
        char size[16];
        std::snprintf(size, sizeof size, "%zx\r\n", chunk.size());
        request += size + chunk + "\r\n";
    }
    return request + "0\r\n\r\n";
}

// Retries `attempt` for up to five seconds, until it returns true.
template <typename Attempt> bool eventually(Attempt attempt) {
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!attempt()) {
        if (std::chrono::steady_clock::now() > give_up) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return true;
}

inline std::size_t count_lines(const RunningServer &server, const std::string &text) {
    return static_cast<std::size_t>(std::count_if(server.lines().begin(), server.lines().end(), [&](const std::string &line) {
        return line.find(text) != std::string::npos;
    }));
}

// A request body of exactly `size` bytes that renders "ok".
inline std::string padded_body(std::size_t size) {
    const std::string start = R"({"template": "ok", "pad": ")";
    return start + std::string(size - start.size() - 2, 'x') + "\"}";
}

// The headers of a POST /render with a `length` byte body.
inline std::string headers_for(std::size_t length) {
    return "POST /render HTTP/1.1\r\nHost: x\r\nContent-Length: " + std::to_string(length) + "\r\n\r\n";
}

// About 9 MB of text output: more than the kernel buffers hold.
inline std::string big_render() {
    std::string items;
    for (int i = 0; i < 100; ++i) items += (i ? ",0" : "0");
    return post("/render", R"({"template": "{{#each n}}{{#each @root.n}}{{@root.s}}{{/each}}{{/each}}", )"
                           R"("format": "text", "data": {"s": ")" +
                               std::string(900, 's') + R"(", "n": [)" + items + "]}}");
}

} // namespace server_test
