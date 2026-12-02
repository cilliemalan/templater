#include "templater/render_service.h"

#include "templater/cache.h"
#include "templater/hash.h"

#include <gtest/gtest.h>

#include <stdlib.h>

#include <chrono>
#include <filesystem>
#include <new>
#include <stdexcept>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

using templater::Config;
using templater::RenderService;
using templater::Reply;
using templater::TemplateCache;
using templater::template_hash;

Reply render_ok() {
    Reply reply;
    reply.body = "ok";
    return reply;
}


class RenderServiceTest : public testing::Test {
protected:
    void SetUp() override {
        std::string pattern = (fs::temp_directory_path() / "templater-service-XXXXXX").string();
        ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
        root_ = pattern;
        open();
    }
    void TearDown() override {
        service_.reset();
        cache_.reset();
        std::error_code ignored;
        fs::remove_all(root_, ignored);
    }

    void open() {
        service_.reset();
        cache_.reset();
        cache_ = std::make_unique<TemplateCache>(root_.string(), templater::CacheLimits{},
                                                 [this](const std::string &m) { warnings_.push_back(m); });
        service_ = std::make_unique<RenderService>(config_, *cache_);
    }

    Reply render(const std::string &body) { return service_->render(body); }

    void expect_error(const Reply &reply, int status, const std::string &code) {
        EXPECT_EQ(reply.status, status) << reply.body;
        EXPECT_EQ(reply.error, code) << reply.body;
        EXPECT_EQ(reply.content_type, "application/json");
        EXPECT_EQ(reply.body.rfind("{\"error\":\"" + code + "\",\"message\":\"", 0), 0u) << reply.body;
    }

    fs::path root_;
    Config config_;
    std::unique_ptr<TemplateCache> cache_;
    std::unique_ptr<RenderService> service_;
    std::vector<std::string> warnings_;
};

TEST_F(RenderServiceTest, RendersASuppliedTemplateAndCachesIt) {
    const std::string source = "Hi {{name}}<{{tag}}>";
    const Reply reply = render(R"({"template": "Hi {{name}}<{{tag}}>", "data": {"name": "Ann", "tag": "<b>"}})");
    EXPECT_EQ(reply.status, 200) << reply.body;
    EXPECT_EQ(reply.error, "");
    EXPECT_EQ(reply.body, "Hi Ann<&lt;b&gt;>");
    EXPECT_EQ(reply.content_type, "text/html; charset=utf-8");
    EXPECT_EQ(reply.hash, template_hash(source));
    EXPECT_EQ(reply.template_bytes, source.size());
    EXPECT_EQ(reply.output_bytes, reply.body.size());
    EXPECT_TRUE(cache_->contains(reply.hash));

    const Reply again = render(R"({"hash": ")" + reply.hash + R"(", "format": "text", "data": {"name": "Bo", "tag": "<i>"}})");
    EXPECT_EQ(again.status, 200) << again.body;
    EXPECT_EQ(again.body, "Hi Bo<<i>>");
    EXPECT_EQ(again.content_type, "text/plain; charset=utf-8");
    EXPECT_EQ(again.hash, reply.hash);
}

TEST_F(RenderServiceTest, HashesTheDecodedTemplateNeverTheClients) {
    const Reply reply = render(R"({"template": "caf\u00e9 \ud83d\ude00", "hash": null})");
    expect_error(reply, 400, "invalid_request");
    const Reply decoded = render(R"({"template": "caf\u00e9 \ud83d\ude00"})");
    EXPECT_EQ(decoded.body, "caf\xC3\xA9 \xF0\x9F\x98\x80");
    EXPECT_EQ(decoded.hash, template_hash("caf\xC3\xA9 \xF0\x9F\x98\x80"));
}

TEST_F(RenderServiceTest, ACacheMissAsksForTheTemplate) {
    const std::string hash = template_hash("x");
    const Reply reply = render(R"({"hash": ")" + hash + "\"}");
    expect_error(reply, 404, "template_not_cached");
    EXPECT_EQ(reply.hash, hash);
}

TEST_F(RenderServiceTest, DataDefaultsToAnEmptyObjectAndMayBeAnything) {
    EXPECT_EQ(render(R"({"template": "[{{#each this}}x{{else}}empty{{/each}}]"})").body, "[empty]");
    EXPECT_EQ(render(R"({"template": "{{this}}", "data": [1, 2]})").body, "1,2");
    EXPECT_EQ(render(R"({"template": "{{this}}", "data": "s"})").body, "s");
    EXPECT_EQ(render(R"({"template": "[{{this}}]", "data": null})").body, "[]");
    EXPECT_EQ(render(R"({"template": "{{a}}{{b}}", "data": {"a": 1, "unused": 2}, "extra": [1]})").body, "1");
}

TEST_F(RenderServiceTest, CachesATemplateThatParsesEvenIfItsRenderFails) {
    const std::string source = R"({{formatDate d "YYYY"}})";
    const Reply reply = render(R"({"template": "{{formatDate d \"YYYY\"}}", "data": {"d": "not a date"}})");
    expect_error(reply, 422, "render_failed");
    EXPECT_NE(reply.body.find("\"line\":1,\"column\":"), std::string::npos) << reply.body;
    EXPECT_EQ(reply.hash, template_hash(source));
    EXPECT_TRUE(cache_->contains(template_hash(source)));
}

TEST_F(RenderServiceTest, NeverCachesATemplateThatDoesNotParse) {
    const Reply reply = render(R"({"template": "a\n {{#if x}}"})");
    expect_error(reply, 422, "template_invalid");
    EXPECT_NE(reply.body.find("\"line\":2,\"column\":"), std::string::npos) << reply.body;
    EXPECT_EQ(cache_->stats().entries, 0u);
    EXPECT_EQ(render(R"({"template": "{{nope 1}}"})").error, "template_invalid");
}

TEST_F(RenderServiceTest, RefusesMalformedRequests) {
    for (const std::string body : {
             "", "nope", "[]", "{", R"({"template": "x"} x)", "{}", R"({"data": {}})",
             R"({"template": "x", "hash": "x"})", R"({"template": 1})", R"({"template": null})",
             R"({"template": "x", "format": "pdf"})", R"({"template": "x", "format": 1})",
             R"({"template": "x", "format": null})", R"({"hash": 1})", R"({"template": "x", "data": "\x"})",
         }) {
        expect_error(render(body), 400, "invalid_request");
    }
    expect_error(render(R"({"hash": "abc"})"), 400, "invalid_hash");
    expect_error(render(R"({"hash": ")" + std::string(64, 'A') + "\"}"), 400, "invalid_hash");
    expect_error(render(R"({"hash": "../../../../etc/passwd"})"), 400, "invalid_hash");
}

TEST_F(RenderServiceTest, EnforcesTheSizeLimits) {
    config_.max_template = 10;
    config_.max_data = 12;
    config_.max_body = 100;
    config_.max_json_nesting = 3;
    open();
    EXPECT_EQ(render(R"({"template": "0123456789"})").status, 200);
    const Reply big = render(R"({"template": "0123456789a"})");
    expect_error(big, 413, "template_too_large");
    EXPECT_EQ(big.template_bytes, 11u);
    // The decoded size counts: 10 bytes sent as 60.
    EXPECT_EQ(render(R"({"template": "\u0030\u0030\u0030\u0030\u0030\u0030\u0030\u0030\u0030\u0030"})").status, 200);

    // The data as sent, spaces included.
    EXPECT_EQ(render(R"({"template": "", "data": [1, 2, 3, 4]})").status, 200);
    expect_error(render(R"({"template": "", "data": [1, 2, 3,  4]})"), 413, "data_too_large");

    expect_error(render(R"({"template": "", "x": ")" + std::string(100, 'x') + "\"}"), 413, "body_too_large");

    EXPECT_EQ(render(R"({"template": "", "data": [[]]})").status, 200);
    expect_error(render(R"({"template": "", "data": [[[]]]})"), 413, "json_too_deep");
    expect_error(render(R"({"template": "", "unknown": [[[]]]})"), 413, "json_too_deep");
}

TEST_F(RenderServiceTest, EnforcesTheRenderLimits) {
    config_.max_steps = 1000;
    config_.max_output = 100;
    config_.max_nesting = 2;
    open();
    expect_error(render(R"({"template": "{{#each this}}{{#each ../this}}{{/each}}{{/each}}", "data": [)" +
                        std::string("1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,"
                                    "1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1") +
                        "]}"),
                 422, "step_limit");
    expect_error(render(R"({"template": "{{this}}{{this}}", "data": ")" + std::string(60, 'x') + "\"}"), 422,
                 "output_too_large");
    EXPECT_EQ(render(R"({"template": "{{#if a}}{{#if b}}{{/if}}{{/if}}"})").status, 200);
    expect_error(render(R"({"template": "{{#if a}}{{#if b}}{{#if c}}{{/if}}{{/if}}{{/if}}"})"), 422,
                 "template_invalid");
}

TEST_F(RenderServiceTest, TheDeadlineCoversParsing) {
    config_.render_timeout = std::chrono::milliseconds(0);
    open();
    std::string source;
    for (int i = 0; i < 1000; ++i) source += "a{{b}}";
    const Reply reply = render(R"({"template": ")" + source + "\"}");
    expect_error(reply, 422, "render_timeout");
    EXPECT_NE(reply.body.find("parsing took longer"), std::string::npos) << reply.body;
    EXPECT_EQ(reply.hash, template_hash(source));
    // It did not parse, so it is not cached.
    EXPECT_FALSE(cache_->lookup(template_hash(source)));
}

TEST_F(RenderServiceTest, GuardedFailsOnlyTheRequest) {
    Reply reply = templater::guarded([]() -> Reply { throw std::bad_alloc(); });
    expect_error(reply, 503, "out_of_memory");
    EXPECT_EQ(reply.retry_after, 1);
    reply = templater::guarded([]() -> Reply { throw std::runtime_error("secret"); });
    expect_error(reply, 500, "internal_error");
    EXPECT_EQ(reply.body.find("secret"), std::string::npos);
    EXPECT_EQ(reply.retry_after, 0);
    EXPECT_EQ(templater::status_line(500), "500 Internal Server Error");
    EXPECT_EQ(templater::status_line(408), "408 Request Timeout");
    EXPECT_EQ(templater::guarded([] { return render_ok(); }).status, 200);
}

TEST_F(RenderServiceTest, ErrorMessagesAreValidJson) {
    const Reply reply = templater::error_reply(400, "code", "a \"quote\"\n\xFF", templater::ErrorPosition{3, 4});
    EXPECT_EQ(reply.body, "{\"error\":\"code\",\"message\":\"a \\\"quote\\\"\\n\xEF\xBF\xBD\",\"line\":3,\"column\":4}");
}

} // namespace
