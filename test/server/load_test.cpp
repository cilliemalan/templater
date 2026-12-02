// The server under stress: clients that give up at every stage, more clients
// than it takes, shutdown while it is busy, and hostile templates. Whatever
// happens, every reply that arrives is whole, every reservation is released,
// and other requests succeed.

#include "harness.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace server_test;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// The sanitizers, or no optimization, make everything about ten times slower.
#if defined(__SANITIZE_ADDRESS__) || !defined(__OPTIMIZE__)
constexpr int slowness = 10;
#elif defined(__has_feature)
constexpr int slowness = __has_feature(address_sanitizer) ? 10 : 1;
#else
constexpr int slowness = 1;
#endif

std::string repeated(std::string_view text, std::size_t times) {
    std::string result;
    result.reserve(text.size() * times);
    for (std::size_t i = 0; i < times; ++i) result += text;
    return result;
}

// A list of `count` zeros.
std::string zeros(std::size_t count) { return "[" + repeated("0,", count - 1) + "0]"; }

// `text` as a JSON string.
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
        } else {
            result += c;
        }
    }
    return result + "\"";
}

std::string render_request(std::string_view source, std::string_view data = "{}") {
    return post("/render", "{\"template\": " + json_string(source) + ", \"data\": " + std::string(data) + "}");
}

const std::string ok_request = post("/render", R"({"template": "ok"})");

bool renders_ok(int port) {
    const auto response = try_round_trip(port, ok_request);
    return response && response->status == 200 && response->body == "ok";
}

TEST(Load, ReleasesEverythingWhenClientsAbortAtEveryStage) {
    templater::Config config;
    config.max_body = 10000;
    config.max_buffered_bodies = 10000;
    config.max_buffered_responses = std::uint64_t{1} << 20;
    config.max_connections = 4;
    config.render_timeout = 10s;
    RunningServer server(config);
    const int port = server.port();
    // Needs every byte of the request body cap.
    const std::string full = post("/render", padded_body(10000));
    const std::string half = full.substr(0, full.size() - 5000);

    const std::vector<std::pair<std::string, std::string>> stages = {
        {"in the request line", "POST /ren"},
        {"in the headers", "POST /render HTTP/1.1\r\nHost: x\r\nContent-Le"},
        {"before the body", headers_for(10000)},
        {"in the body", half},
        {"in a chunked body", chunked({R"({"template": "ok", "pad": ")", std::string(3000, 'x')}).substr(0, 3100)},
        {"after the body", full},
    };
    for (const bool reset : {false, true}) {
        for (const auto &[stage, bytes] : stages) {
            SCOPED_TRACE(stage + (reset ? " (reset)" : " (closed)"));
            Client client(port);
            ASSERT_TRUE(client.connected());
            ASSERT_TRUE(client.send(bytes));
            std::this_thread::sleep_for(100ms);
            client.abort(reset);
            // The whole body cap is free again.
            EXPECT_TRUE(eventually([&] {
                const auto response = try_round_trip(port, full);
                return response && response->status == 200;
            }));
        }
        {
            SCOPED_TRACE(std::string("while the reply is sent") + (reset ? " (reset)" : " (closed)"));
            Client slow(port, 4096);
            ASSERT_TRUE(slow.send(big_render()));
            // The reply stalls, holding more than the response cap.
            EXPECT_TRUE(eventually([&] {
                const auto response = try_round_trip(port, ok_request);
                return response && response->status == 503;
            }));
            slow.abort(reset);
            EXPECT_TRUE(eventually([&] { return renders_ok(port); }));
        }
    }

    // Every connection was counted out: the cap's worth are served at once.
    EXPECT_TRUE(eventually([&] {
        std::vector<std::unique_ptr<Client>> clients;
        for (int i = 0; i < 4; ++i) {
            clients.push_back(std::make_unique<Client>(port));
            if (!clients.back()->send(ok_request)) return false;
        }
        for (auto &client : clients) {
            const auto response = client->receive();
            if (!response || response->body != "ok") return false;
        }
        return true;
    }));

    server.stop();
    // Each request that reached its body, and was given up on before its
    // reply, is logged once as aborted.
    EXPECT_EQ(count_lines(server, " INFO request status=0 error=aborted "), 6u);
    EXPECT_EQ(count_lines(server, " INFO request status=0 error=aborted hash=- body=0 "), 2u);
}

TEST(Load, ServesOrRefusesCleanlyWhenOverloaded) {
    templater::Config config;
    config.max_connections = 8;
    config.max_body = 20000;
    config.max_buffered_bodies = 50000;
    RunningServer server(config);
    const int port = server.port();
    const std::string body = padded_body(20000);
    const std::string request = post("/render", body);

    // More clients than connections, each sending bodies in parts, more than
    // fit in the request body cap together.
    constexpr int clients = 32;
    constexpr int requests_each = 10;
    std::atomic<int> served{0}, overloaded{0}, refused{0};
    std::mutex mutex;
    std::vector<std::string> failures;
    std::vector<std::thread> threads;
    for (int t = 0; t < clients; ++t) {
        threads.emplace_back([&] {
            auto client = std::make_unique<Client>(port);
            for (int i = 0; i < requests_each; ++i) {
                if (!client->connected() || !client->send(request.substr(0, 10000))) {
                    ++refused;
                    client = std::make_unique<Client>(port);
                    continue;
                }
                std::this_thread::sleep_for(2ms);
                client->send(request.substr(10000));
                const auto response = client->receive();
                if (!response) {
                    // Closed over the connection cap, or after refusing a body.
                    if (client->buffered() != 0) {
                        std::lock_guard<std::mutex> lock(mutex);
                        failures.push_back("a reply cut short");
                    }
                    ++refused;
                    client = std::make_unique<Client>(port);
                } else if (response->status == 200 && response->body == "ok") {
                    ++served;
                } else if (response->status == 503 && error_code(*response) == "overloaded" &&
                           response->header("retry-after") == "1") {
                    ++overloaded;
                    client = std::make_unique<Client>(port); // closed after a 503
                } else {
                    std::lock_guard<std::mutex> lock(mutex);
                    failures.push_back(std::to_string(response->status) + " " + response->body);
                }
            }
        });
    }
    for (auto &thread : threads) thread.join();
    EXPECT_TRUE(failures.empty()) << failures.front();
    // Each way of turning requests away was used.
    EXPECT_GT(served.load(), 0);
    EXPECT_GT(overloaded.load(), 0);
    EXPECT_GT(refused.load(), 0);
    EXPECT_EQ(served + overloaded + refused, clients * requests_each);

    // Once the burst is over, everything held is released.
    EXPECT_TRUE(eventually([&] {
        std::vector<std::unique_ptr<Client>> open;
        for (int i = 0; i < 2; ++i) {
            open.push_back(std::make_unique<Client>(port));
            if (!open.back()->send(request)) return false;
        }
        for (auto &client : open) {
            const auto response = client->receive();
            if (!response || response->body != "ok") return false;
        }
        return true;
    }));
}

TEST(Load, ShutsDownGracefullyUnderLoad) {
    templater::Config config;
    config.render_timeout = 10s;
    config.shutdown_grace = 5s;
    RunningServer server(config);
    const int port = server.port();
    const std::string request = post("/render", padded_body(2000));

    std::atomic<bool> loaded{false};
    std::atomic<int> served{0};
    std::mutex mutex;
    std::vector<std::string> failures;
    auto fail = [&](std::string what) {
        std::lock_guard<std::mutex> lock(mutex);
        failures.push_back(std::move(what));
    };
    // Clients that keep sending requests in two parts until their connection
    // closes, which it does after the reply to the request in progress.
    std::vector<std::thread> workers;
    for (int t = 0; t < 8; ++t) {
        workers.emplace_back([&] {
            Client client(port);
            if (!client.connected()) return fail("not connected");
            for (int i = 0;; ++i) {
                if (i == 5) loaded = true;
                if (!client.send(request.substr(0, 1000))) return;
                std::this_thread::sleep_for(1ms);
                if (!client.send(request.substr(1000))) return;
                const auto response = client.receive();
                if (!response) {
                    if (client.buffered() != 0) fail("a reply cut short");
                    return;
                }
                if (response->status != 200 || response->body != "ok") {
                    return fail(std::to_string(response->status) + " " + response->body);
                }
                ++served;
                if (response->header("connection") == "close") {
                    if (!client.closed()) fail("open after Connection: close");
                    return;
                }
            }
        });
    }
    // A slow reader of a large reply, and a body stalled halfway.
    Client slow(port, 4096);
    ASSERT_TRUE(slow.send(big_render()));
    Client stalled(port);
    ASSERT_TRUE(stalled.send(request.substr(0, 1500)));
    ASSERT_TRUE(eventually([&] { return loaded.load(); }));
    std::this_thread::sleep_for(100ms);

    const auto start = Clock::now();
    server.begin_stop();
    std::this_thread::sleep_for(100ms);
    EXPECT_FALSE(server.has_stopped());
    EXPECT_FALSE(renders_ok(port)); // no longer accepting

    ASSERT_TRUE(stalled.send(request.substr(1500)));
    auto response = stalled.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->body, "ok");
    EXPECT_EQ(response->header("connection"), "close");
    response = slow.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->body.size(), 100u * 100 * 900);

    for (auto &worker : workers) worker.join();
    EXPECT_TRUE(server.stops_within(2s));
    EXPECT_LT(Clock::now() - start, config.shutdown_grace);
    EXPECT_TRUE(failures.empty()) << failures.front();
    EXPECT_GE(served.load(), 5);
    server.stop();
    EXPECT_EQ(count_lines(server, " WARN "), 0u);
}

// A hostile request, and the error codes it may be answered with: a limit on
// work may show as the step limit or, in a slow build, as the deadline.
struct Hostile {
    std::string name;
    std::string request;
    int status;
    std::set<std::string> codes; // "" for a 200
};

std::vector<Hostile> hostile_requests() {
    constexpr std::size_t max_template = std::size_t{1} << 20;
    constexpr std::size_t max_data = 100 << 10;
    const std::set<std::string> work = {"step_limit", "render_timeout"};
    const std::set<std::string> parse = {"template_invalid", "render_timeout"};
    const std::set<std::string> output = {"output_too_large", "render_timeout"};

    std::string open, close;
    for (int i = 0; i < 64; ++i) {
        open += "{{#each @root.l}}";
        close += "{{/each}}";
    }
    const std::string long_a(max_data / 2 - 1024, '1');
    const std::string literal(max_template / 2 - 64, 'z');
    return {
        {"nested loops", render_request("{{#each l}}{{#each ../l}}{{#each ../../l}}x{{/each}}{{/each}}{{/each}}",
                                        "{\"l\":" + zeros(1000) + "}"),
         422, work},
        {"2^64 iterations", render_request(open + close, "{\"l\":[0,0]}"), 422, work},
        {"too deep", render_request(repeated("{{#with a}}", 65) + repeated("{{/with}}", 65)), 422, parse},
        {"unclosed subexpressions", render_request("{{or 1 " + repeated("(", max_template / 2 - 16) + "}}"), 422,
         parse},
        {"huge output",
         render_request("{{#each l}}{{@root.s}}{{/each}}",
                        "{\"s\":\"" + std::string(max_data - 1024, 'x') + "\",\"l\":" + zeros(200) + "}"),
         422, output},
        {"long comparisons",
         render_request("{{#each l}}{{#each @root.l}}{{#if (equals @root.a @root.b)}}{{/if}}{{/each}}{{/each}}",
                        "{\"a\":\"" + long_a + "2\",\"b\":\"" + long_a + "3\",\"l\":" + zeros(1000) + "}"),
         422, work},
        {"long literals",
         render_request("{{#each l}}{{#each @root.l}}{{#equals '" + literal + "a' '" + literal +
                            "b'}}{{/equals}}{{/each}}{{/each}}",
                        "{\"l\":" + zeros(1000) + "}"),
         422, work},
        {"open tags", render_request(repeated("{{", max_template / 2 - 16)), 422, parse},
        {"standalone lines", render_request(repeated(std::string(1000, ' ') + "{{!}}\n", max_template / 1006 - 1)),
         200, {"", "render_timeout"}},
        {"template too large", render_request(std::string(max_template + 1, 't')), 413, {"template_too_large"}},
        {"data too large", render_request("x", "\"" + std::string(max_data, 'd') + "\""), 413, {"data_too_large"}},
    };
}

TEST(Load, HostileTemplatesHitALimitAndOthersAreServed) {
    RunningServer server;
    const int port = server.port();
    const auto requests = hostile_requests();

    // A bystander, rendering on its own connection throughout.
    std::atomic<bool> done{false};
    std::atomic<int> served{0};
    std::atomic<bool> failed{false};
    Clock::duration slowest{};
    std::thread bystander([&] {
        Client client(port);
        while (!done) {
            const auto start = Clock::now();
            if (!client.send(ok_request)) {
                failed = true;
                return;
            }
            const auto response = client.receive();
            if (!response || response->body != "ok") {
                failed = true;
                return;
            }
            slowest = std::max(slowest, Clock::now() - start);
            ++served;
            std::this_thread::sleep_for(1ms);
        }
    });

    // Twice: the second time, the templates that parsed come from the cache.
    Client client(port);
    for (int round = 0; round < 2; ++round) {
        for (const auto &hostile : requests) {
            SCOPED_TRACE(hostile.name);
            ASSERT_TRUE(client.send(hostile.request));
            const auto response = client.receive();
            ASSERT_TRUE(response); // and the connection stays open
            EXPECT_TRUE(response->status == hostile.status || error_code(*response) == "render_timeout")
                << response->status << " " << response->body.substr(0, 200);
            EXPECT_EQ(hostile.codes.count(error_code(*response)), 1u) << response->body.substr(0, 200);
        }
    }
    done = true;
    bystander.join();
    EXPECT_FALSE(failed.load());
    EXPECT_GT(served.load(), 0);
    // Delayed by a hostile request at most: the deadline, and the work around it.
    EXPECT_LT(slowest, 500ms * slowness);
}

} // namespace
