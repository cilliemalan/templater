// A minimal blocking HTTP/1.1 client for the benchmarks and the soak test:
// one keep-alive connection to the server, one request at a time.
#pragma once

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace bench {

[[noreturn]] inline void fail(const char *program, const std::string &message) {
    std::fprintf(stderr, "%s: %s\n", program, message.c_str());
    std::exit(1);
}

// `text` as a JSON string, quoted.
inline std::string json_string(std::string_view text) {
    std::string result = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            result += '\\';
            result += c;
        } else if (c == '\n') {
            result += "\\n";
        } else if (c == '\r') {
            result += "\\r";
        } else if (c == '\t') {
            result += "\\t";
        } else {
            result += c;
        }
    }
    return result + "\"";
}

// A whole request to POST /render.
inline std::string post(std::string_view body) {
    return "POST /render HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n\r\n" + std::string(body);
}

struct Reply {
    int status = 0;
    std::string hash;      // the Template-Hash header
    std::size_t body = 0;  // bytes of body
    std::string text;      // the body, when it is at most 64 KiB
    bool closing = false;  // the server closes the connection after it
};

// One keep-alive connection, with blocking I/O.
class Connection {
public:
    // Connects to `host`, a numeric IPv4 address, or leaves the connection
    // failed: see `connected`.
    explicit Connection(int port, const char *host = "127.0.0.1") {
        fd_ = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        const int one = 1;
        setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(static_cast<std::uint16_t>(port));
        if (inet_pton(AF_INET, host, &address.sin_addr) != 1 ||
            connect(fd_, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0) {
            close(fd_);
            fd_ = -1;
        }
    }
    ~Connection() {
        if (fd_ >= 0) close(fd_);
    }
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;

    bool connected() const { return fd_ >= 0; }

    // Sends bytes without waiting for anything. False when the connection fails.
    bool send(std::string_view bytes) {
        if (fd_ < 0) return false;
        for (std::size_t sent = 0; sent < bytes.size();) {
            const ssize_t n = ::send(fd_, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) return false;
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }

    // Reads one reply, which must have a Content-Length. False when the
    // connection fails first.
    bool receive(Reply &reply) {
        std::size_t head_end;
        while ((head_end = buffer_.find("\r\n\r\n")) == std::string::npos) {
            if (!fill()) return false;
        }
        const std::string_view head(buffer_.data(), head_end);
        if (head.rfind("HTTP/1.1 ", 0) != 0) return false;
        reply.status = std::atoi(buffer_.c_str() + 9);
        reply.hash = header(head, "Template-Hash");
        reply.closing = header(head, "Connection") == "close";
        const std::string length = header(head, "Content-Length");
        if (length.empty()) return false;
        reply.body = std::strtoull(length.c_str(), nullptr, 10);
        while (buffer_.size() < head_end + 4 + reply.body) {
            if (!fill()) return false;
        }
        if (reply.body <= 65536) {
            reply.text.assign(buffer_, head_end + 4, reply.body);
        } else {
            reply.text.clear();
        }
        buffer_.erase(0, head_end + 4 + reply.body);
        return true;
    }

    // Sends a request and reads its reply. False when the connection fails.
    bool exchange(std::string_view request, Reply &reply) { return send(request) && receive(reply); }

private:
    static std::string header(std::string_view head, std::string_view name) {
        for (std::size_t line = head.find("\r\n"); line != std::string_view::npos; line = head.find("\r\n", line + 2)) {
            const std::string_view rest = head.substr(line + 2);
            if (rest.size() <= name.size() || rest[name.size()] != ':') continue;
            if (!std::equal(name.begin(), name.end(), rest.begin(),
                            [](char a, char b) { return std::tolower(a) == std::tolower(b); })) {
                continue;
            }
            std::string_view value = rest.substr(name.size() + 1, rest.find("\r\n") - name.size() - 1);
            while (!value.empty() && value.front() == ' ') value.remove_prefix(1);
            return std::string(value);
        }
        return "";
    }

    bool fill() {
        char chunk[65536];
        const ssize_t n = recv(fd_, chunk, sizeof chunk, 0);
        if (n <= 0) return false;
        buffer_.append(chunk, static_cast<std::size_t>(n));
        return true;
    }

    int fd_;
    std::string buffer_;
};

} // namespace bench
