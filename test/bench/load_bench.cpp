// Load on a running server over keep-alive connections: throughput and latency
// of renders of the email template of bench/email.h, at a range of connection
// counts. Prints a Markdown table. Each connection is a thread that sends one
// request, waits for its reply, and sends the next.
//
// Two kinds of request: `hash`, the usual one once a template is cached, sends
// the template's hash and the data; `template` sends the whole template every
// time, as a client would that never uses the cache.
//
//   load_bench port [seconds per row] [template bytes] [connections...]
//
// test/bench/load-bench.sh starts a server and runs this against it.

#include "email.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

[[noreturn]] void fail(const std::string &message) {
    std::fprintf(stderr, "load_bench: %s\n", message.c_str());
    std::exit(1);
}

std::string json_string(std::string_view text) {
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

std::string post(const std::string &body) {
    return "POST /render HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n\r\n" + body;
}

struct Reply {
    int status = 0;
    std::string hash;
    std::size_t body = 0;
};

// One keep-alive connection, with blocking I/O.
class Connection {
public:
    explicit Connection(int port) {
        fd_ = socket(AF_INET, SOCK_STREAM, 0);
        const int one = 1;
        setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(static_cast<std::uint16_t>(port));
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(fd_, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0) fail("cannot connect");
    }
    ~Connection() { close(fd_); }
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;

    // Sends a request and reads its reply. False when the connection fails.
    bool exchange(const std::string &request, Reply &reply) {
        for (std::size_t sent = 0; sent < request.size();) {
            const ssize_t n = ::send(fd_, request.data() + sent, request.size() - sent, MSG_NOSIGNAL);
            if (n <= 0) return false;
            sent += static_cast<std::size_t>(n);
        }
        std::size_t head_end;
        while ((head_end = buffer_.find("\r\n\r\n")) == std::string::npos) {
            if (!fill()) return false;
        }
        const std::string_view head(buffer_.data(), head_end);
        if (head.rfind("HTTP/1.1 ", 0) != 0) return false;
        reply.status = std::atoi(buffer_.c_str() + 9);
        reply.hash = header(head, "Template-Hash");
        const std::string length = header(head, "Content-Length");
        if (length.empty()) return false;
        reply.body = std::strtoull(length.c_str(), nullptr, 10);
        while (buffer_.size() < head_end + 4 + reply.body) {
            if (!fill()) return false;
        }
        buffer_.erase(0, head_end + 4 + reply.body);
        return true;
    }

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

struct Result {
    double seconds = 0;
    std::vector<double> latencies; // milliseconds, sorted
    std::size_t failures = 0;
};

Result run(int port, const std::string &request, int connections, double seconds) {
    std::vector<std::vector<double>> latencies(static_cast<std::size_t>(connections));
    std::atomic<std::size_t> failures{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    const auto start = Clock::now();
    for (int i = 0; i < connections; ++i) {
        threads.emplace_back([&, i] {
            Connection connection(port);
            Reply reply;
            auto &mine = latencies[static_cast<std::size_t>(i)];
            while (!stop.load(std::memory_order_relaxed)) {
                const auto sent = Clock::now();
                if (!connection.exchange(request, reply)) fail("the connection failed");
                if (reply.status != 200) {
                    ++failures;
                    continue;
                }
                mine.push_back(std::chrono::duration<double, std::milli>(Clock::now() - sent).count());
            }
        });
    }
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    stop = true;
    for (auto &thread : threads) thread.join();

    Result result;
    result.seconds = std::chrono::duration<double>(Clock::now() - start).count();
    for (const auto &each : latencies) result.latencies.insert(result.latencies.end(), each.begin(), each.end());
    std::sort(result.latencies.begin(), result.latencies.end());
    result.failures = failures;
    return result;
}

double percentile(const std::vector<double> &sorted, double p) {
    if (sorted.empty()) return 0;
    const auto index = static_cast<std::size_t>(std::ceil(p / 100 * static_cast<double>(sorted.size()))) - 1;
    return sorted[std::min(index, sorted.size() - 1)];
}

} // namespace

int main(int argc, char **argv) {
    if (argc < 2) fail("usage: load_bench port [seconds per row] [template bytes] [connections...]");
    const int port = std::atoi(argv[1]);
    const double seconds = argc > 2 ? std::atof(argv[2]) : 5.0;
    const std::size_t size = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 100'000;
    std::vector<int> counts;
    for (int i = 4; i < argc; ++i) counts.push_back(std::atoi(argv[i]));
    if (counts.empty()) counts = {1, 2, 4, 16, 64};

    const std::string source = bench::template_of(size);
    const std::string data(bench::json);
    const std::string supply = post("{\"template\": " + json_string(source) + ", \"data\": " + data + "}");

    // Cache the template, and learn its hash.
    Reply reply;
    {
        Connection connection(port);
        if (!connection.exchange(supply, reply) || reply.status != 200 || reply.hash.empty()) {
            fail("the first render failed, with status " + std::to_string(reply.status));
        }
    }
    const std::string by_hash = post("{\"hash\": \"" + reply.hash + "\", \"data\": " + data + "}");
    std::printf("Template of %zu bytes, output of %zu bytes. Requests of %zu bytes by hash, %zu bytes with the template.\n\n",
                source.size(), reply.body, by_hash.size(), supply.size());

    std::printf("| Request | Connections | Renders/s | p50 | p90 | p99 | Max | Failures |\n");
    std::printf("|---|---|---|---|---|---|---|---|\n");
    double best = 0;
    const struct {
        const char *name;
        const std::string *request;
    } kinds[] = {{"hash", &by_hash}, {"template", &supply}};
    for (const auto &kind : kinds) {
        for (const int connections : counts) {
            const Result result = run(port, *kind.request, connections, seconds);
            const double rate = static_cast<double>(result.latencies.size()) / result.seconds;
            if (kind.request == &by_hash) best = std::max(best, rate);
            std::printf("| %s | %d | %.0f | %.2f ms | %.2f ms | %.2f ms | %.2f ms | %zu |\n", kind.name, connections,
                        rate, percentile(result.latencies, 50), percentile(result.latencies, 90),
                        percentile(result.latencies, 99), result.latencies.empty() ? 0 : result.latencies.back(),
                        result.failures);
            std::fflush(stdout);
        }
    }
    if (best > 0) {
        std::printf("\n1,000 renders/s by hash takes %.0f replicas like this one, at %.0f renders/s each.\n",
                    std::ceil(1000 / best), best);
    }
    return 0;
}
