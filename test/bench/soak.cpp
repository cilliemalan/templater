// Soak test: a running server under hours of mixed valid and hostile traffic,
// with the template cache churning. The server's memory, file descriptors and
// disk use must stay flat, every request must get the reply it should, and
// nothing may stay reserved once the traffic stops.
//
//   soak pid port cache-directory cache-max-bytes seconds [workers]
//
// test/bench/soak.sh starts a server with small cache caps and a short receive
// timeout, and runs this against it. Prints a Markdown table of samples, and
// exits 1 on the first unexpected reply or when a check fails at the end.
//
// Each worker is a thread with its own keep-alive connection that picks a kind
// of request at random, by weight. Valid traffic follows the hash-then-supply
// flow over a pool of templates much larger than the cache, so the cache hits,
// misses, inserts and evicts all the time. Hostile traffic hits every limit,
// sends malformed requests, and drops connections mid-body and mid-reply.

#include "client.h"

#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using bench::Connection;
using bench::Reply;
using bench::json_string;
using bench::post;
using Clock = std::chrono::steady_clock;

[[noreturn]] void fail(const std::string &message) { bench::fail("soak", message); }

int port = 0;

std::string repeated(std::string_view text, std::size_t times) {
    std::string result;
    result.reserve(text.size() * times);
    for (std::size_t i = 0; i < times; ++i) result += text;
    return result;
}

std::string zeros(std::size_t count) { return "[" + repeated("0,", count - 1) + "0]"; }

std::string render_body(std::string_view source, std::string_view data = "{}") {
    return "{\"template\": " + json_string(source) + ", \"data\": " + std::string(data) + "}";
}

// The error code of an error reply's body, or "".
std::string error_code(const Reply &reply) {
    const std::string key = "\"error\":\"";
    const std::size_t at = reply.text.find(key);
    if (at == std::string::npos) return "";
    const std::size_t start = at + key.size();
    return reply.text.substr(start, reply.text.find('"', start) - start);
}

// The pool of valid templates: different sizes, all far more than the cache holds.
constexpr std::size_t kPool = 2000;
constexpr std::size_t kHot = 100;
const std::string kPoolData = R"({"title": "Hello", "items": [1, 2, 3], "when": 1764633600000})";

std::string pool_template(std::size_t id) {
    std::string source = "<h1>{{title}} " + std::to_string(id) + "</h1>\n";
    const std::size_t paragraphs = 1 + id * 7919 % 64; // 1 to 64, about 250 bytes each
    for (std::size_t i = 0; i < paragraphs; ++i) {
        source += "<p>{{#each items}}{{#if @first}}First {{/if}}{{this}}, {{/each}} on "
                  "{{formatDate when \"MMMM D, YYYY\"}}. Lorem ipsum dolor sit amet, consectetur adipiscing "
                  "elit, sed do eiusmod tempor incididunt ut labore et dolore magna aliqua.</p>\n";
    }
    return source;
}

std::mutex hashes_mutex;
std::vector<std::string> hashes(kPool); // learned from the server, by pool id

// The tally of each kind of request.
struct Kind {
    const char *name;
    unsigned weight;
    // Sends one request, or a few, and returns "" when every reply is as it
    // should be, or else what went wrong.
    std::function<std::string(struct Worker &)> run;
    std::atomic<std::uint64_t> count{0};
};

struct Worker {
    std::mt19937_64 random;
    std::unique_ptr<Connection> connection;

    // Sends a request over the keep-alive connection and reads its reply,
    // reconnecting after a reply that closes it. False when the server fails.
    bool exchange(std::string_view request, Reply &reply) {
        if (!connection) connection = std::make_unique<Connection>(port);
        const bool ok = connection->exchange(request, reply);
        if (!ok || reply.closing) connection.reset();
        return ok;
    }

    std::size_t below(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(random); }
};

std::string expect(Worker &worker, std::string_view request, int status, std::string_view code = {}) {
    Reply reply;
    if (!worker.exchange(request, reply)) return "the connection failed";
    // `code` may list alternatives, as in "a|b".
    const std::string got = "|" + error_code(reply) + "|";
    if (reply.status != status || (!code.empty() && ("|" + std::string(code) + "|").find(got) == std::string::npos)) {
        return "expected " + std::to_string(status) + " " + std::string(code) + ", got " +
               std::to_string(reply.status) + " " + reply.text.substr(0, 200);
    }
    return "";
}

// The hash-then-supply flow over the pool, mostly over a hot few.
std::string cached(Worker &worker) {
    const std::size_t id = worker.below(10) < 7 ? worker.below(kHot) : worker.below(kPool);
    std::string hash;
    {
        std::lock_guard<std::mutex> lock(hashes_mutex);
        hash = hashes[id];
    }
    Reply reply;
    if (!hash.empty()) {
        if (!worker.exchange(post("{\"hash\": \"" + hash + "\", \"data\": " + kPoolData + "}"), reply)) {
            return "the connection failed";
        }
        if (reply.status == 200) return reply.hash == hash && reply.body > 0 ? "" : "a wrong reply by hash";
        if (reply.status != 404 || error_code(reply) != "template_not_cached") {
            return "by hash: " + std::to_string(reply.status) + " " + reply.text.substr(0, 200);
        }
    }
    if (!worker.exchange(post(render_body(pool_template(id), kPoolData)), reply)) return "the connection failed";
    if (reply.status != 200 || reply.hash.size() != 64) return "supplied: " + std::to_string(reply.status);
    if (!hash.empty() && reply.hash != hash) return "the hash of a template changed";
    std::lock_guard<std::mutex> lock(hashes_mutex);
    hashes[id] = reply.hash;
    return "";
}

// A valid render in a chunked body, in chunks of a few bytes.
std::string chunked(Worker &worker) {
    const std::string body = render_body("<p>{{a}}</p>", R"({"a": "chunked"})");
    std::string request = "POST /render HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n";
    for (std::size_t at = 0; at < body.size(); at += 7) {
        const std::string chunk = body.substr(at, 7);
        char size[16];
        std::snprintf(size, sizeof size, "%zx\r\n", chunk.size());
        request += size + chunk + "\r\n";
    }
    request += "0\r\n\r\n";
    return expect(worker, request, 200);
}

// Drops a connection partway through a request body.
std::string abort_body(Worker &worker) {
    Connection connection(port);
    const std::string request = post(render_body(pool_template(worker.below(kPool)), kPoolData));
    connection.send(std::string_view(request).substr(0, 1 + worker.below(request.size() - 1)));
    return "";
}

// Drops a connection before reading a large reply.
std::string abort_reply(Worker &worker) {
    Connection connection(port);
    connection.send(post(render_body("{{#each a}}" + repeated("<p>Lorem ipsum dolor sit amet.</p>", 30) + "{{/each}}",
                                     "{\"a\": " + zeros(2000) + "}")));
    // Sometimes the server has begun the reply, sometimes not.
    if (worker.below(2) == 0) std::this_thread::sleep_for(std::chrono::milliseconds(worker.below(5)));
    return "";
}

// A body that stops arriving: 408 after the receive timeout.
std::string stall(Worker &worker) {
    const std::string request = post(render_body("<p>never</p>"));
    Connection connection(port);
    Reply reply;
    if (!connection.send(std::string_view(request).substr(0, request.size() - 3)) || !connection.receive(reply)) {
        return "the connection failed";
    }
    (void)worker;
    return reply.status == 408 ? "" : "expected 408, got " + std::to_string(reply.status);
}

std::vector<std::unique_ptr<Kind>> kinds() {
    std::vector<std::unique_ptr<Kind>> all;
    const auto add = [&all](const char *name, unsigned weight, std::function<std::string(Worker &)> run) {
        auto kind = std::make_unique<Kind>();
        kind->name = name;
        kind->weight = weight;
        kind->run = std::move(run);
        all.push_back(std::move(kind));
    };
    // A fixed request with the reply it must get.
    const auto fixed = [&add](const char *name, unsigned weight, std::string request, int status, std::string code) {
        add(name, weight, [request = std::move(request), status, code = std::move(code)](Worker &worker) {
            return expect(worker, request, status, code);
        });
    };

    add("cached", 120, cached);
    add("chunked", 4, chunked);
    fixed("each explosion", 3,
          post(render_body("{{#each a}}{{#each @root.a}}{{#each @root.a}}{{#each @root.a}}x{{/each}}{{/each}}{{/each}}{{/each}}",
                           "{\"a\": " + zeros(100) + "}")),
          422, "step_limit|render_timeout");
    fixed("deep nesting", 3, post(render_body(repeated("{{#if a}}", 100) + repeated("{{/if}}", 100))), 422,
          "template_invalid");
    fixed("huge output", 2,
          post(render_body("{{#each a}}{{#each @root.a}}" + repeated("0123456789", 100) + "{{/each}}{{/each}}",
                           "{\"a\": " + zeros(200) + "}")),
          422, "output_too_large|render_timeout");
    fixed("long comparisons", 2,
          post(render_body("{{#each a}}{{#equals s t}}y{{/equals}}{{/each}}",
                           "{\"a\": " + zeros(2000) + ", \"s\": \"" + std::string(40000, 'x') + "\", \"t\": \"" +
                               std::string(40000, 'x') + "\"}")),
          200, "");
    fixed("parse error", 3, post(render_body("<p>{{#if}}</p>")), 422, "template_invalid");
    fixed("unknown helper", 2, post(render_body("{{nope a b}}")), 422, "template_invalid");
    fixed("invalid date", 2, post(render_body("{{formatDate d \"YYYY\"}}", R"({"d": "not a date"})")), 422, "");
    fixed("malformed json", 2, post("{\"template\": \"x"), 400, "");
    fixed("json too deep", 2, post(render_body("x", repeated("[", 100) + repeated("]", 100))), 413, "json_too_deep");
    fixed("data too large", 1, post(render_body("x", json_string(std::string(150000, 'd')))), 413, "data_too_large");
    fixed("bad hash", 2, post(R"({"hash": "../../etc/passwd"})"), 400, "");
    fixed("unknown hash", 2, post("{\"hash\": \"" + std::string(64, 'a') + "\"}"), 404, "template_not_cached");
    fixed("both fields", 1, post(R"({"hash": "x", "template": "x"})"), 400, "");
    fixed("unknown path", 1, "GET /nope HTTP/1.1\r\nHost: localhost\r\n\r\n", 404, "");
    fixed("wrong method", 1, "GET /render HTTP/1.1\r\nHost: localhost\r\n\r\n", 405, "method_not_allowed");
    fixed("oversized body", 1,
          "POST /render HTTP/1.1\r\nHost: localhost\r\nContent-Length: 99999999999\r\n\r\n", 413, "body_too_large");
    add("abort mid-body", 3, abort_body);
    add("abort mid-reply", 3, abort_reply);
    // Weight 0: a thread of its own sends these, since each waits for the receive timeout.
    add("stalled body", 0, stall);
    return all;
}

// The server's resident memory, in KiB.
std::uint64_t rss_kib(int pid) {
    std::ifstream status("/proc/" + std::to_string(pid) + "/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmRSS:", 0) == 0) return std::strtoull(line.c_str() + 6, nullptr, 10);
    }
    fail("the server is gone");
}

std::size_t open_fds(int pid) {
    DIR *dir = opendir(("/proc/" + std::to_string(pid) + "/fd").c_str());
    if (!dir) fail("the server is gone");
    std::size_t count = 0;
    while (const dirent *entry = readdir(dir)) {
        if (entry->d_name[0] != '.') ++count;
    }
    closedir(dir);
    return count;
}

// Bytes on disk of the regular files under `path`, as du counts them.
std::uint64_t disk_bytes(const std::string &path) {
    DIR *dir = opendir(path.c_str());
    if (!dir) return 0;
    std::uint64_t total = 0;
    while (const dirent *entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        struct stat info {};
        if (lstat((path + "/" + name).c_str(), &info) != 0) continue; // removed meanwhile
        if (S_ISDIR(info.st_mode)) total += disk_bytes(path + "/" + name);
        else if (S_ISREG(info.st_mode)) total += static_cast<std::uint64_t>(info.st_blocks) * 512;
    }
    closedir(dir);
    return total;
}

// The value of an unlabelled metric, from GET /metrics.
double metric(const std::string &text, std::string_view name) {
    for (std::size_t line = 0; line < text.size();) {
        const std::size_t end = text.find('\n', line);
        const std::string_view row(text.data() + line, (end == std::string::npos ? text.size() : end) - line);
        if (row.size() > name.size() && row.substr(0, name.size()) == name && row[name.size()] == ' ') {
            return std::strtod(std::string(row.substr(name.size() + 1)).c_str(), nullptr);
        }
        if (end == std::string::npos) break;
        line = end + 1;
    }
    fail("no metric " + std::string(name));
}

struct Sample {
    double at; // seconds
    std::uint64_t rss_kib;
    std::size_t fds;
    std::uint64_t disk;
};

} // namespace

int main(int argc, char **argv) {
    if (argc < 6) fail("usage: soak pid port cache-directory cache-max-bytes seconds [workers]");
    const int pid = std::atoi(argv[1]);
    port = std::atoi(argv[2]);
    const std::string cache_directory = argv[3];
    const std::uint64_t cache_max = std::strtoull(argv[4], nullptr, 10);
    const double seconds = std::atof(argv[5]);
    const int workers = argc > 6 ? std::atoi(argv[6]) : 8;
    // Memory settles as the allocator's pools fill: compare from after this.
    const double warmup = std::min(120.0, seconds / 5);
    // A few temporary files may be in flight beside the cache's cap.
    const std::uint64_t disk_slack = 4u << 20;

    auto all = kinds();
    unsigned total_weight = 0;
    for (const auto &kind : all) total_weight += kind->weight;

    const std::size_t idle_fds = open_fds(pid);
    std::atomic<bool> stop{false};
    std::mutex failure_mutex;
    std::string failure;
    std::vector<std::thread> threads;
    for (int i = 0; i < workers; ++i) {
        threads.emplace_back([&, i] {
            Worker worker;
            worker.random.seed(static_cast<std::uint64_t>(i) * 0x9e3779b97f4a7c15u + 1);
            while (!stop.load(std::memory_order_relaxed)) {
                unsigned pick = static_cast<unsigned>(worker.below(total_weight));
                Kind *kind = nullptr;
                for (const auto &each : all) {
                    if (pick < each->weight) {
                        kind = each.get();
                        break;
                    }
                    pick -= each->weight;
                }
                const std::string problem = kind->run(worker);
                ++kind->count;
                if (!problem.empty()) {
                    std::lock_guard<std::mutex> lock(failure_mutex);
                    if (failure.empty()) failure = std::string(kind->name) + ": " + problem;
                    stop = true;
                }
            }
        });
    }

    // One more connection at a time, whose bodies stop arriving.
    threads.emplace_back([&] {
        Worker worker;
        Kind &kind = *all.back();
        while (!stop.load(std::memory_order_relaxed)) {
            const std::string problem = kind.run(worker);
            ++kind.count;
            if (!problem.empty()) {
                std::lock_guard<std::mutex> lock(failure_mutex);
                if (failure.empty()) failure = std::string(kind.name) + ": " + problem;
                stop = true;
            }
        }
    });

    std::printf("| Minute | RSS | File descriptors | Cache on disk | Requests |\n|---|---|---|---|---|\n");
    std::vector<Sample> samples;
    const auto start = Clock::now();
    const auto elapsed = [&start] { return std::chrono::duration<double>(Clock::now() - start).count(); };
    double next_row = 0;
    while (!stop && elapsed() < seconds) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (kill(pid, 0) != 0) fail("the server is gone");
        const Sample sample{elapsed(), rss_kib(pid), open_fds(pid), disk_bytes(cache_directory)};
        samples.push_back(sample);
        if (sample.disk > cache_max + disk_slack) {
            fail("the cache holds " + std::to_string(sample.disk) + " bytes on disk, over its cap");
        }
        if (sample.at >= next_row) {
            std::uint64_t requests = 0;
            for (const auto &kind : all) requests += kind->count;
            std::printf("| %.1f | %.1f MiB | %zu | %.1f MiB | %llu |\n", sample.at / 60, sample.rss_kib / 1024.0,
                        sample.fds, sample.disk / 1048576.0, static_cast<unsigned long long>(requests));
            std::fflush(stdout);
            next_row += std::max(10.0, seconds / 30);
        }
    }
    stop = true;
    for (auto &thread : threads) thread.join();
    if (!failure.empty()) fail("unexpected reply: " + failure);

    std::printf("\n| Request | Count |\n|---|---|\n");
    for (const auto &kind : all) {
        std::printf("| %s | %llu |\n", kind->name, static_cast<unsigned long long>(kind->count.load()));
    }
    std::printf("\n");

    std::vector<std::string> problems;
    // Flat: the peak of the last quarter is no higher than the peak of the
    // quarter after the warmup, give or take noise.
    std::uint64_t early_rss = 0, late_rss = 0;
    std::size_t early_fds = 0, late_fds = 0;
    const double span = seconds - warmup;
    for (const Sample &sample : samples) {
        if (sample.at >= warmup && sample.at < warmup + span / 4) {
            early_rss = std::max(early_rss, sample.rss_kib);
            early_fds = std::max(early_fds, sample.fds);
        }
        if (sample.at >= seconds - span / 4) {
            late_rss = std::max(late_rss, sample.rss_kib);
            late_fds = std::max(late_fds, sample.fds);
        }
    }
    std::printf("Peak RSS %.1f MiB after the warmup, %.1f MiB at the end. Peak file descriptors %zu, then %zu.\n",
                early_rss / 1024.0, late_rss / 1024.0, early_fds, late_fds);
    if (late_rss > early_rss + early_rss / 10 + 4096) problems.push_back("memory grew");
    if (late_fds > early_fds + static_cast<std::size_t>(workers) + 1) problems.push_back("file descriptors grew");

    // Once idle, nothing is held: no connections but ours, no buffered bytes,
    // and the descriptors the server had before the traffic.
    std::size_t fds = 0;
    for (int i = 0; i < 50; ++i) {
        fds = open_fds(pid);
        if (fds <= idle_fds) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (fds != idle_fds) {
        problems.push_back("the server holds " + std::to_string(fds) + " file descriptors once idle, not " +
                           std::to_string(idle_fds));
    }
    Connection connection(port);
    Reply reply;
    if (!connection.exchange("GET /metrics HTTP/1.1\r\nHost: localhost\r\n\r\n", reply) || reply.status != 200) {
        fail("cannot get /metrics");
    }
    const double connections = metric(reply.text, "templater_connections");
    const double bodies = metric(reply.text, "templater_buffered_request_bytes");
    const double responses = metric(reply.text, "templater_buffered_response_bytes");
    std::printf("Once idle: %.0f connections, %.0f bytes of bodies and %.0f of responses buffered. Cache: %.0f "
                "entries, %.0f bytes, %.0f hits, %.0f misses, %.0f evictions.\n",
                connections, bodies, responses, metric(reply.text, "templater_cache_entries"),
                metric(reply.text, "templater_cache_bytes"), metric(reply.text, "templater_cache_hits_total"),
                metric(reply.text, "templater_cache_misses_total"),
                metric(reply.text, "templater_cache_evictions_total"));
    if (connections != 1) problems.push_back("connections are still counted once idle");
    if (bodies != 0 || responses != 0) problems.push_back("bytes are still reserved once idle");
    if (metric(reply.text, "templater_cache_evictions_total") == 0) problems.push_back("the cache never evicted");

    for (const auto &problem : problems) std::fprintf(stderr, "soak: %s\n", problem.c_str());
    if (!problems.empty()) return 1;
    std::printf("The server stayed flat.\n");
    return 0;
}
