// Load on a running server over keep-alive connections: throughput and latency
// of renders of the email template of bench/email.h, at a range of connection
// counts. Prints a Markdown table. Each connection is a thread that sends one
// request, waits for its reply, and sends the next.
//
// Two kinds of request: `hash`, the usual one once a template is cached, sends
// the template's hash and the data; `template` sends the whole template every
// time, as a client would that never uses the cache.
//
//   load_bench targets [seconds per row] [template bytes] [connections...]
//
// `targets` is a port on loopback, or a comma-separated list of servers as
// ipv4:port. With several servers, which hold separate caches, connection i
// goes to server i modulo their number, as a load balancer that spreads
// connections would send it.
//
// test/bench/load-bench.sh starts a server and runs this against it, and
// test/bench/replicas-bench.sh does the same with replicas in containers.

#include "client.h"
#include "email.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

using bench::Connection;
using bench::Reply;
using bench::json_string;
using bench::post;
using Clock = std::chrono::steady_clock;

[[noreturn]] void fail(const std::string &message) { bench::fail("load_bench", message); }

struct Target {
    std::string host;
    int port = 0;
};

std::vector<Target> parse_targets(const std::string &text) {
    std::vector<Target> targets;
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = std::min(text.find(',', start), text.size());
        const std::string item = text.substr(start, end - start);
        const std::size_t colon = item.rfind(':');
        Target target;
        if (colon == std::string::npos) {
            target = {"127.0.0.1", std::atoi(item.c_str())};
        } else {
            target = {item.substr(0, colon), std::atoi(item.c_str() + colon + 1)};
        }
        if (target.port <= 0 || target.port > 65535) fail("not a target: " + item);
        targets.push_back(target);
        start = end + 1;
    }
    return targets;
}

struct Result {
    double seconds = 0;
    std::vector<double> latencies; // milliseconds, sorted
    std::size_t failures = 0;
};

Result run(const std::vector<Target> &targets, const std::string &request, int connections, double seconds) {
    std::vector<std::vector<double>> latencies(static_cast<std::size_t>(connections));
    std::atomic<std::size_t> failures{0};
    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;
    const auto start = Clock::now();
    for (int i = 0; i < connections; ++i) {
        threads.emplace_back([&, i] {
            const Target &target = targets[static_cast<std::size_t>(i) % targets.size()];
            Connection connection(target.port, target.host.c_str());
            if (!connection.connected()) fail("cannot connect to " + target.host + ":" + std::to_string(target.port));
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
    if (argc < 2) fail("usage: load_bench targets [seconds per row] [template bytes] [connections...]");
    const std::vector<Target> targets = parse_targets(argv[1]);
    const double seconds = argc > 2 ? std::atof(argv[2]) : 5.0;
    const std::size_t size = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 100'000;
    std::vector<int> counts;
    for (int i = 4; i < argc; ++i) counts.push_back(std::atoi(argv[i]));
    if (counts.empty()) counts = {1, 2, 4, 16, 64};

    const std::string source = bench::template_of(size);
    const std::string data(bench::json);
    const std::string supply = post("{\"template\": " + json_string(source) + ", \"data\": " + data + "}");

    // Cache the template on every server, and learn its hash.
    Reply reply;
    for (const Target &target : targets) {
        Connection connection(target.port, target.host.c_str());
        if (!connection.exchange(supply, reply) || reply.status != 200 || reply.hash.empty()) {
            fail("the first render on " + target.host + ":" + std::to_string(target.port) + " failed, with status " +
                 std::to_string(reply.status));
        }
    }
    const std::string by_hash = post("{\"hash\": \"" + reply.hash + "\", \"data\": " + data + "}");
    std::printf("Template of %zu bytes, output of %zu bytes. Requests of %zu bytes by hash, %zu bytes with the template.\n",
                source.size(), reply.body, by_hash.size(), supply.size());
    std::printf("%zu server%s.\n\n", targets.size(), targets.size() == 1 ? "" : "s");

    std::printf("| Request | Connections | Renders/s | p50 | p90 | p99 | Max | Failures |\n");
    std::printf("|---|---|---|---|---|---|---|---|\n");
    double best = 0;
    const struct {
        const char *name;
        const std::string *request;
    } kinds[] = {{"hash", &by_hash}, {"template", &supply}};
    for (const auto &kind : kinds) {
        for (const int connections : counts) {
            const Result result = run(targets, *kind.request, connections, seconds);
            const double rate = static_cast<double>(result.latencies.size()) / result.seconds;
            if (kind.request == &by_hash) best = std::max(best, rate);
            std::printf("| %s | %d | %.0f | %.2f ms | %.2f ms | %.2f ms | %.2f ms | %zu |\n", kind.name, connections,
                        rate, percentile(result.latencies, 50), percentile(result.latencies, 90),
                        percentile(result.latencies, 99), result.latencies.empty() ? 0 : result.latencies.back(),
                        result.failures);
            std::fflush(stdout);
        }
    }
    if (best > 0 && targets.size() == 1) {
        std::printf("\n1,000 renders/s by hash takes %.0f replicas like this one, at %.0f renders/s each.\n",
                    std::ceil(1000 / best), best);
    } else if (best > 0) {
        std::printf("\nAt best %.0f renders/s by hash in all, %.0f per server.\n", best,
                    best / static_cast<double>(targets.size()));
    }
    return 0;
}
