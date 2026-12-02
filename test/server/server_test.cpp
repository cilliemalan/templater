#include "harness.h"
#include "templater/cache.h"
#include "templater/template.h"

#include "templater/signals.h"

#include <gtest/gtest.h>

#include <atomic>
#include <csignal>

namespace {

using namespace server_test;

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

TEST(Server, AnswersJsonWhenTheClientAcceptsIt) {
    RunningServer server;
    const std::string body = R"({"template": "Hi {{name}}{{zz}}", "data": {"name": "<Ann>"}})";
    const Response json = round_trip(server.port(), post("/render", body, "Accept: text/html, application/json\r\n"));
    EXPECT_EQ(json.status, 200) << json.body;
    EXPECT_EQ(json.header("content-type"), "application/json");
    EXPECT_EQ(json.header("template-hash"), template_hash("Hi {{name}}{{zz}}"));
    EXPECT_EQ(json.body, R"({"output":"Hi &lt;Ann&gt;","problems":[{"code":"missing_value","name":"zz"}]})");

    const Response plain = round_trip(server.port(), post("/render", body, "Accept: */*\r\n"));
    EXPECT_EQ(plain.status, 200);
    EXPECT_EQ(plain.header("content-type"), "text/html; charset=utf-8");
    EXPECT_EQ(plain.body, "Hi &lt;Ann&gt;");
}

TEST(Server, ValidatesWithA204AndNoBody) {
    RunningServer server;
    Client client(server.port());
    ASSERT_TRUE(client.connected());
    const std::string source = "Hello {{name}}!";

    ASSERT_TRUE(client.send(post("/render", R"({"template": "Hello {{name}}!", "validate": true})",
                                 "Accept: application/json\r\n")));
    auto validated = client.receive();
    ASSERT_TRUE(validated);
    EXPECT_EQ(validated->status, 204) << validated->body;
    EXPECT_EQ(validated->header("template-hash"), template_hash(source));
    EXPECT_EQ(validated->header("content-length"), "");
    EXPECT_EQ(validated->header("content-type"), "");
    EXPECT_EQ(validated->header("transfer-encoding"), "");

    // The connection stays open, and the template is cached.
    ASSERT_TRUE(client.send(post("/render", R"({"hash": ")" + template_hash(source) + R"(", "data": {"name": "Bo"}})")));
    auto rendered = client.receive();
    ASSERT_TRUE(rendered);
    EXPECT_EQ(rendered->status, 200) << rendered->body;
    EXPECT_EQ(rendered->body, "Hello Bo!");

    ASSERT_TRUE(client.send(post("/render", R"({"template": "{{> a}}", "validate": true})")));
    auto invalid = client.receive();
    ASSERT_TRUE(invalid);
    EXPECT_EQ(invalid->status, 422);
    EXPECT_EQ(error_code(*invalid), "template_invalid");
    EXPECT_NE(invalid->body.find("\"reason\":\"unsupported\""), std::string::npos) << invalid->body;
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

    for (const std::string path : {"/", "/nothing", "/render/x", "/healthz/x", "/metrics/x"}) {
        response = round_trip(port, get(path));
        EXPECT_EQ(response.status, 404) << path;
        EXPECT_EQ(error_code(response), "not_found") << path;
    }
    EXPECT_EQ(round_trip(port, post("/other", "{}")).status, 404);
}

TEST(Server, AnswersHealthChecksWithoutLoggingThem) {
    RunningServer server;
    Client client(server.port());
    for (int i = 0; i < 3; ++i) {
        ASSERT_TRUE(client.send(get("/healthz")));
        const auto response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 200);
        EXPECT_EQ(response->body, "ok\n");
        EXPECT_EQ(response->header("content-type"), "text/plain; charset=utf-8");
    }
    for (const std::string path : {"/healthz", "/metrics"}) {
        const Response response = round_trip(server.port(), post(path, "{}"));
        EXPECT_EQ(response.status, 405) << path;
        EXPECT_EQ(response.header("allow"), "GET") << path;
    }
    server.stop();
    EXPECT_EQ(count_lines(server, "status=200"), 0u);
    EXPECT_EQ(count_lines(server, "status=405"), 2u);
}

TEST(Server, ClosesAfterAnsweringABodyOnlyRenderReads) {
    RunningServer server;
    // Only the headers: the reply must not wait for a body it will not read.
    for (const std::string request :
         {"GET /healthz HTTP/1.1\r\nHost: x\r\nContent-Length: 100000\r\n\r\n",
          "POST /metrics HTTP/1.1\r\nHost: x\r\nContent-Length: 100000\r\n\r\n",
          "PUT /render HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n",
          "POST /other HTTP/1.1\r\nHost: x\r\nContent-Length: 100000\r\n\r\n"}) {
        Client client(server.port());
        ASSERT_TRUE(client.send(request));
        auto response = client.receive();
        ASSERT_TRUE(response) << request;
        EXPECT_EQ(response->header("connection"), "close") << request;
        EXPECT_TRUE(client.closed()) << request;
    }
    // Without a body the connection stays open.
    Client client(server.port());
    for (int i = 0; i < 2; ++i) {
        ASSERT_TRUE(client.send("GET /healthz HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\n\r\n"));
        auto response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 200);
    }
}

// The value of a sample in Prometheus text, or -1 when it is missing.
long long sample(const std::string &text, const std::string &name) {
    const std::string prefix = "\n" + name + " ";
    const auto at = text.find(prefix);
    if (at == std::string::npos) return -1;
    return std::stoll(text.substr(at + prefix.size()));
}

TEST(Server, ReportsMetrics) {
    RunningServer server;
    const std::string hash = template_hash("Hi {{name}}");
    const std::string by_hash = R"({"hash": ")" + hash + R"(", "data": {"name": "Ann"}})";
    Client client(server.port());
    for (const std::string &body : {by_hash, std::string(R"({"template": "Hi {{name}}", "data": {"name": "Ann"}})"),
                                    by_hash, by_hash, std::string(R"({"template": "{{#if}}"})")}) {
        ASSERT_TRUE(client.send(post("/render", body)));
        ASSERT_TRUE(client.receive());
    }
    // Not renders: not counted.
    EXPECT_EQ(round_trip(server.port(), get("/nothing")).status, 404);
    EXPECT_EQ(round_trip(server.port(), get("/healthz")).status, 200);

    ASSERT_TRUE(client.send(get("/metrics")));
    const auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(response->header("content-type"), "text/plain; version=0.0.4; charset=utf-8");
    const std::string text = "\n" + response->body;
    EXPECT_EQ(sample(text, "templater_renders_total{result=\"ok\"}"), 3) << text;
    EXPECT_EQ(sample(text, "templater_renders_total{result=\"template_not_cached\"}"), 1) << text;
    EXPECT_EQ(sample(text, "templater_renders_total{result=\"template_invalid\"}"), 1) << text;
    EXPECT_EQ(sample(text, "templater_render_duration_seconds_count"), 5) << text;
    EXPECT_EQ(sample(text, "templater_render_duration_seconds_bucket{le=\"+Inf\"}"), 5) << text;
    EXPECT_EQ(sample(text, "templater_cache_hits_total"), 2) << text;
    // A supplied template is looked up too.
    EXPECT_EQ(sample(text, "templater_cache_misses_total"), 3) << text;
    EXPECT_EQ(sample(text, "templater_cache_evictions_total"), 0) << text;
    EXPECT_EQ(sample(text, "templater_cache_entries"), 1) << text;
    templater::Template parsed;
    templater::TemplateError error;
    ASSERT_TRUE(parsed.parse("Hi {{name}}", error));
    EXPECT_EQ(sample(text, "templater_cache_bytes"), static_cast<long long>(templater::TemplateCache::entry_size(parsed)))
        << text;
    EXPECT_EQ(sample(text, "templater_connections"), 1) << text;
    // No template content, data or hashes.
    for (const std::string &secret : {hash, std::string("Hi "), std::string("Ann")}) {
        EXPECT_EQ(text.find(secret), std::string::npos) << secret;
    }
}

TEST(Server, CountsAbortedRenders) {
    RunningServer server;
    {
        Client client(server.port());
        ASSERT_TRUE(client.send("POST /render HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\n{"));
        // Make sure the request has reached the server before closing.
        EXPECT_EQ(round_trip(server.port(), get("/healthz")).status, 200);
    }
    for (int attempt = 0; attempt < 100; ++attempt) {
        const std::string text = "\n" + round_trip(server.port(), get("/metrics")).body;
        if (sample(text, "templater_renders_total{result=\"aborted\"}") == 1) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ADD_FAILURE() << "the aborted render was not counted";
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





TEST(Server, ClosesConnectionsOverTheCap) {
    templater::Config config;
    config.max_connections = 2;
    RunningServer server(config);
    const std::string request = post("/render", R"({"template": "x"})");

    auto first = std::make_unique<Client>(server.port());
    Client second(server.port());
    for (Client *client : {first.get(), &second}) {
        ASSERT_TRUE(client->send(request));
        ASSERT_TRUE(client->receive());
    }
    {
        Client third(server.port());
        ASSERT_TRUE(third.connected()); // accepted by the kernel, then closed
        third.send(request);
        EXPECT_FALSE(third.receive());
    }

    // The open connections still work, and closing one makes room.
    ASSERT_TRUE(second.send(request));
    EXPECT_TRUE(second.receive());
    first.reset();
    EXPECT_TRUE(eventually([&] {
        Client client(server.port());
        return client.send(request) && client.receive().has_value();
    }));

    server.stop();
    EXPECT_GE(count_lines(server, " WARN refusing connections: 2 are open"), 1u);
}

TEST(Server, AnswersOverloadedWhenRequestBodiesFillTheirCap) {
    templater::Config config;
    config.max_body = 1000;
    config.max_buffered_bodies = 1000;
    RunningServer server(config);
    const std::string body = padded_body(800);

    // 800 bytes reserved by the Content-Length, before the body arrives.
    Client slow(server.port());
    ASSERT_TRUE(slow.send(headers_for(800) + body.substr(0, 100)));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    {
        Client client(server.port());
        ASSERT_TRUE(client.send(headers_for(300)));
        auto response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 503);
        EXPECT_EQ(error_code(*response), "overloaded");
        EXPECT_EQ(response->header("retry-after"), "1");
        EXPECT_TRUE(client.closed());
    }
    {
        // A chunked body is counted as it arrives: 150 bytes fit, 250 do not.
        Client client(server.port());
        ASSERT_TRUE(client.send(chunked({R"({"template": "ok", "pad": ")", std::string(150, 'x'), std::string(100, 'x'),
                                         "\"}"})));
        auto response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 503);
        EXPECT_EQ(error_code(*response), "overloaded");
        EXPECT_TRUE(client.closed());
    }
    // Smaller bodies still fit.
    EXPECT_EQ(round_trip(server.port(), post("/render", padded_body(150))).body, "ok");

    // Finishing the body frees its reservation.
    ASSERT_TRUE(slow.send(body.substr(100)));
    auto response = slow.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->body, "ok");
    EXPECT_EQ(round_trip(server.port(), post("/render", padded_body(300))).body, "ok");

    // So does giving up on it.
    {
        Client quitter(server.port());
        ASSERT_TRUE(quitter.send(headers_for(800) + body.substr(0, 100)));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        EXPECT_EQ(round_trip(server.port(), post("/render", padded_body(300))).status, 503);
    }
    EXPECT_TRUE(eventually([&] { return round_trip(server.port(), post("/render", body)).status == 200; }));
}

TEST(Server, AnswersOverloadedWhileRepliesToSlowClientsFillTheirCap) {
    templater::Config config;
    config.max_buffered_responses = std::uint64_t{1} << 20;
    config.render_timeout = std::chrono::seconds(10);
    RunningServer server(config);
    // About 9 MB of output: more than the kernel buffers hold, so that megabytes
    // stay with the server.
    const std::string request = post("/render", R"({"template": "{{#each n}}{{#each @root.n}}{{@root.s}}{{/each}}{{/each}}", )"
                                                R"("format": "text", "data": {"s": ")" +
                                                    std::string(900, 's') + R"(", "n": [)" + [] {
                                                        std::string items;
                                                        for (int i = 0; i < 100; ++i) items += (i ? ",0" : "0");
                                                        return items;
                                                    }() + "]}}");
    const std::string small = post("/render", R"({"template": "ok"})");
    auto overloaded = [&] {
        Client client(server.port());
        if (!client.send(small)) return false;
        auto response = client.receive();
        return response && response->status == 503 && error_code(*response) == "overloaded" &&
               response->header("retry-after") == "1";
    };
    auto served = [&] { return round_trip(server.port(), small).body == "ok"; };

    {
        Client slow(server.port(), 4096);
        ASSERT_TRUE(slow.send(request));
        EXPECT_TRUE(eventually(overloaded));
        // Read at last: the whole reply arrives, and the server takes requests again.
        auto response = slow.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 200);
        EXPECT_EQ(response->body, std::string(100 * 100 * 900, 's'));
        EXPECT_TRUE(eventually(served));
    }
    {
        // A slow client that gives up frees what it held too.
        Client slow(server.port(), 4096);
        ASSERT_TRUE(slow.send(request));
        EXPECT_TRUE(eventually(overloaded));
    }
    EXPECT_TRUE(eventually(served));
}

TEST(Server, ClosesAConnectionThatSendsARequestWhileItsReplyIsUnsent) {
    templater::Config config;
    config.render_timeout = std::chrono::seconds(10);
    RunningServer server(config);
    // About 9 MB of output, more than the kernel buffers hold.
    const std::string big = post("/render", R"({"template": "{{#each n}}{{#each @root.n}}{{@root.s}}{{/each}}{{/each}}", )"
                                            R"("format": "text", "data": {"s": ")" +
                                                std::string(900, 's') + R"(", "n": [)" + [] {
                                                    std::string items;
                                                    for (int i = 0; i < 100; ++i) items += (i ? ",0" : "0");
                                                    return items;
                                                }() + "]}}");
    const std::string small = post("/render", R"({"template": "ok"})");
    Client slow(server.port(), 4096);
    ASSERT_TRUE(slow.send(big));
    // Time for the reply to be rendered and stall.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    // A second request before the first reply is taken: no pipelining.
    ASSERT_TRUE(slow.send(small));
    EXPECT_FALSE(slow.receive()); // closed before the whole reply arrived
    // Other connections are unaffected.
    EXPECT_EQ(round_trip(server.port(), small).body, "ok");
}

TEST(Server, AnswersRequestsWhoseBodiesArriveTooSlowly) {
    templater::Config config;
    config.receive_timeout = std::chrono::milliseconds(300);
    RunningServer server(config);
    const std::string request = post("/render", padded_body(200));
    {
        // Stalled after part of the body.
        Client client(server.port());
        const auto start = std::chrono::steady_clock::now();
        ASSERT_TRUE(client.send(request.substr(0, request.size() - 50)));
        auto response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 408);
        EXPECT_EQ(error_code(*response), "request_timeout");
        EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(300));
        EXPECT_TRUE(client.closed());
    }
    {
        // Trickling bytes in does not extend the deadline.
        Client client(server.port());
        std::optional<Response> response;
        ASSERT_TRUE(client.send(headers_for(200)));
        for (std::size_t i = 0; i < 40; ++i) {
            if (!client.send("x")) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->status, 408);
    }
    // A body that arrives in time is answered, and the server carries on.
    {
        Client client(server.port());
        ASSERT_TRUE(client.send(request.substr(0, 100)));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        ASSERT_TRUE(client.send(request.substr(100)));
        auto response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->body, "ok");
        // The deadline is per request, not per connection.
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        ASSERT_TRUE(client.send(request));
        response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(response->body, "ok");
    }
    server.stop();
    EXPECT_EQ(count_lines(server, " INFO request status=408 error=request_timeout "), 2u);
}

TEST(Server, FailsWhenThePortIsTaken) {
    RunningServer server;
    ASSERT_NE(server.port(), 0);
    templater::Logger log([](std::string_view) {}, [] { return std::chrono::system_clock::now(); });
    templater::Server second(loopback(server.port()), log);
    int bound = -1;
    EXPECT_FALSE(second.run([&bound](int port) { bound = port; }));
    EXPECT_EQ(bound, 0);
}


TEST(Server, ShutsDownAtOnceWhenNothingIsInProgress) {
    RunningServer server;
    Client idle(server.port());
    ASSERT_TRUE(idle.connected());
    // Idle after a reply, on a kept-alive connection.
    Client used(server.port());
    ASSERT_TRUE(used.send(post("/render", R"({"template": "x"})")));
    ASSERT_TRUE(used.receive());
    server.begin_stop();
    EXPECT_TRUE(server.stops_within(std::chrono::seconds(2)));
    EXPECT_TRUE(idle.closed());
    EXPECT_TRUE(used.closed());
    // No longer accepting.
    Client late(server.port());
    EXPECT_FALSE(late.connected() && late.send(get("/")) && late.receive());
    server.stop();
    EXPECT_EQ(count_lines(server, " INFO shutting down: 0 connections busy, waiting up to 10000 ms"), 1u);
}

TEST(Server, FinishesABodyArrivingWhenShutdownStarts) {
    RunningServer server;
    const std::string request = post("/render", padded_body(200));
    Client client(server.port());
    ASSERT_TRUE(client.send(request.substr(0, request.size() - 50)));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    server.begin_stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_FALSE(server.has_stopped());
    // New connections are refused meanwhile.
    Client late(server.port());
    EXPECT_FALSE(late.connected() && late.send(get("/")) && late.receive());

    ASSERT_TRUE(client.send(request.substr(request.size() - 50)));
    auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(response->body, "ok");
    EXPECT_EQ(response->header("connection"), "close");
    EXPECT_TRUE(client.closed());
    EXPECT_TRUE(server.stops_within(std::chrono::seconds(2)));
}

TEST(Server, FinishesSendingAReplyWhenShutdownStarts) {
    templater::Config config;
    config.render_timeout = std::chrono::seconds(10);
    RunningServer server(config);
    Client slow(server.port(), 4096);
    ASSERT_TRUE(slow.send(big_render()));
    // Time for the reply to be rendered and stall.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    server.begin_stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_FALSE(server.has_stopped());
    auto response = slow.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(response->status, 200);
    EXPECT_EQ(response->body, std::string(100 * 100 * 900, 's'));
    // Begun before the shutdown, the reply kept the connection open: it is closed once idle.
    EXPECT_TRUE(slow.closed());
    EXPECT_TRUE(server.stops_within(std::chrono::seconds(2)));
}

TEST(Server, ClosesWhatIsLeftWhenTheGracePeriodEnds) {
    templater::Config config;
    config.shutdown_grace = std::chrono::milliseconds(300);
    RunningServer server(config);
    const std::string request = post("/render", padded_body(200));
    Client stalled(server.port());
    ASSERT_TRUE(stalled.send(request.substr(0, 100)));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto start = std::chrono::steady_clock::now();
    server.begin_stop();
    EXPECT_TRUE(server.stops_within(std::chrono::seconds(3)));
    EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(300));
    EXPECT_FALSE(stalled.receive());
    server.stop();
    EXPECT_EQ(count_lines(server, " WARN shutdown grace period over: closing 1 connections still busy"), 1u);
    EXPECT_EQ(count_lines(server, " INFO request status=0 error=aborted "), 1u);
}

TEST(Server, StopsAtOnceWhenAsked) {
    RunningServer server;
    Client stalled(server.port());
    ASSERT_TRUE(stalled.send(post("/render", padded_body(200)).substr(0, 100)));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    server.begin_stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_FALSE(server.has_stopped());
    server.stop_now();
    EXPECT_TRUE(server.stops_within(std::chrono::seconds(2)));
    EXPECT_FALSE(stalled.receive());
}

TEST(Server, PollsForShutdownRequests) {
    std::atomic<int> requests{0};
    RunningServer server({}, [&requests] { return requests.load(); });
    Client stalled(server.port());
    ASSERT_TRUE(stalled.send(post("/render", padded_body(200)).substr(0, 100)));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_FALSE(server.stops_within(std::chrono::milliseconds(200)));
    // The first request starts a graceful shutdown, which waits for the body.
    requests = 1;
    EXPECT_FALSE(server.stops_within(std::chrono::milliseconds(300)));
    Client late(server.port());
    EXPECT_FALSE(late.connected() && late.send(get("/")) && late.receive());
    // The second stops at once.
    requests = 2;
    EXPECT_TRUE(server.stops_within(std::chrono::seconds(2)));
    EXPECT_FALSE(stalled.receive());
    server.stop();
    EXPECT_EQ(count_lines(server, " WARN stopping at once (a second signal): closing 1 connections"), 1u);
}

TEST(Signals, CountsShutdownSignals) {
    templater::install_shutdown_handlers();
    EXPECT_EQ(templater::shutdown_requests(), 0);
    ASSERT_EQ(std::raise(SIGTERM), 0);
    EXPECT_EQ(templater::shutdown_requests(), 1);
    ASSERT_EQ(std::raise(SIGINT), 0);
    EXPECT_EQ(templater::shutdown_requests(), 2);
    std::signal(SIGTERM, SIG_DFL);
    std::signal(SIGINT, SIG_DFL);
}

} // namespace
