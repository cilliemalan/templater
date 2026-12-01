#include "templater/server.h"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <future>
#include <string>
#include <thread>

namespace {

templater::Config loopback(int port) {
    templater::Config config;
    config.address = "127.0.0.1";
    config.port = static_cast<std::uint16_t>(port);
    return config;
}

class RunningServer {
public:
    RunningServer() {
        std::promise<int> bound;
        auto future = bound.get_future();
        thread_ = std::thread([this, &bound] { server_.run(loopback(0), [&bound](int port) { bound.set_value(port); }); });
        port_ = future.get();
    }
    ~RunningServer() {
        server_.stop();
        thread_.join();
    }
    int port() const { return port_; }

private:
    templater::Server server_;
    std::thread thread_;
    int port_ = 0;
};

// Sends a GET request and returns everything received until the server closes
// the connection.
std::string get(int port, const std::string &path) {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    timeval timeout{5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::string response;
    if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof address) == 0) {
        const std::string request = "GET " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
        send(fd, request.data(), request.size(), MSG_NOSIGNAL);
        char buffer[4096];
        ssize_t n;
        while ((n = recv(fd, buffer, sizeof buffer, 0)) > 0) response.append(buffer, static_cast<std::size_t>(n));
    }
    close(fd);
    return response;
}

TEST(Server, SaysHello) {
    RunningServer server;
    ASSERT_NE(server.port(), 0);
    const std::string response = get(server.port(), "/");
    EXPECT_EQ(response.rfind("HTTP/1.1 200 OK\r\n", 0), 0u) << response;
    const auto body = response.find("\r\n\r\n");
    ASSERT_NE(body, std::string::npos) << response;
    EXPECT_EQ(response.substr(body + 4), "Hello, world!\n");
}

TEST(Server, FailsWhenThePortIsTaken) {
    RunningServer server;
    ASSERT_NE(server.port(), 0);
    templater::Server second;
    int bound = -1;
    EXPECT_FALSE(second.run(loopback(server.port()), [&bound](int port) { bound = port; }));
    EXPECT_EQ(bound, 0);
}

} // namespace
