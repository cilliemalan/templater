#include "templater/render_service.h"

#include "templater/cache.h"
#include "templater/envelope.h"
#include "templater/hash.h"
#include "templater/template.h"

#include <gtest/gtest.h>


#include <chrono>
#include <new>
#include <stdexcept>
#include <memory>
#include <string>
#include <vector>

namespace {


using templater::Config;
using templater::RenderService;
using templater::Reply;
using templater::Template;
using templater::TemplateCache;
using templater::template_hash;

Reply render_ok() {
    Reply reply;
    reply.body = "ok";
    return reply;
}


class RenderServiceTest : public testing::Test {
protected:
    void SetUp() override { open(); }

    void open(templater::CacheLimits limits = {}) {
        service_.reset();
        cache_ = std::make_unique<TemplateCache>(limits);
        service_ = std::make_unique<RenderService>(config_, *cache_);
    }

    Reply render(const std::string &body) { return service_->render(body); }

    void expect_error(const Reply &reply, int status, const std::string &code) {
        EXPECT_EQ(reply.status, status) << reply.body;
        EXPECT_EQ(reply.error, code) << reply.body;
        EXPECT_EQ(reply.content_type, "application/json");
        EXPECT_EQ(reply.body.rfind("{\"error\":\"" + code + "\",\"message\":\"", 0), 0u) << reply.body;
    }

    Config config_;
    std::unique_ptr<TemplateCache> cache_;
    std::unique_ptr<RenderService> service_;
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

TEST_F(RenderServiceTest, TheDialectIsChosenForEachRender) {
    const std::string source = "{{#if o}}y{{else}}n{{/if}}";
    const Reply first = render(R"({"template": "{{#if o}}y{{else}}n{{/if}}", "data": {"o": {}}})");
    EXPECT_EQ(first.status, 200) << first.body;
    EXPECT_EQ(first.body, "y");

    // The one parsed template serves both.
    const std::string by_hash = R"({"hash": ")" + template_hash(source) + R"(", "data": {"o": {}}, "dialect": )";
    EXPECT_EQ(render(by_hash + R"("sendgrid"})").body, "n");
    EXPECT_EQ(render(by_hash + R"("handlebars"})").body, "y");
    EXPECT_EQ(render(by_hash + R"("sendgrid"})").body, "n");
    EXPECT_EQ(cache_->stats().entries, 1u);
    EXPECT_EQ(cache_->stats().hits, 3u);
}

TEST_F(RenderServiceTest, HashMissSupplyThenHashHit) {
    const std::string source = "{{#each this}}[{{this}}]{{/each}}";
    const std::string hash = template_hash(source);
    const std::string by_hash = R"({"hash": ")" + hash + R"(", "data": [1, 2]})";
    expect_error(render(by_hash), 404, "template_not_cached");
    EXPECT_EQ(cache_->stats().misses, 1u);

    const Reply supplied = render(R"({"template": "{{#each this}}[{{this}}]{{/each}}", "data": [3]})");
    EXPECT_EQ(supplied.body, "[3]");
    EXPECT_EQ(cache_->stats().misses, 2u); // looked up before it was parsed
    EXPECT_EQ(cache_->stats().entries, 1u);

    const Reply hit = render(by_hash);
    EXPECT_EQ(hit.status, 200) << hit.body;
    EXPECT_EQ(hit.body, "[1][2]");
    EXPECT_EQ(hit.hash, hash);
    EXPECT_EQ(hit.template_bytes, source.size());
    EXPECT_EQ(cache_->stats().hits, 1u);
    EXPECT_EQ(cache_->stats().misses, 2u);
}

TEST_F(RenderServiceTest, SupplyingACachedTemplateHitsTheCache) {
    const std::string body = R"({"template": "Hi {{name}}", "data": {"name": "Ann"}})";
    EXPECT_EQ(render(body).body, "Hi Ann");
    EXPECT_EQ(cache_->stats().hits, 0u);
    const Template *cached = cache_->lookup(template_hash("Hi {{name}}"));
    ASSERT_NE(cached, nullptr);

    const Reply again = render(R"({"template": "Hi {{name}}", "data": {"name": "Bo"}})");
    EXPECT_EQ(again.body, "Hi Bo");
    EXPECT_EQ(again.template_bytes, 11u);
    EXPECT_EQ(cache_->stats().hits, 2u);
    EXPECT_EQ(cache_->stats().entries, 1u);
    // The same template: it was not parsed and inserted again.
    EXPECT_EQ(cache_->lookup(template_hash("Hi {{name}}")), cached);
}

TEST_F(RenderServiceTest, ATemplateTooBigForTheCacheStillRenders) {
    open({1, 100});
    const Reply reply = render(R"({"template": "Hi {{name}}", "data": {"name": "Ann"}})");
    EXPECT_EQ(reply.status, 200) << reply.body;
    EXPECT_EQ(reply.body, "Hi Ann");
    EXPECT_EQ(cache_->stats().entries, 0u);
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

TEST_F(RenderServiceTest, ValidatesAndCachesWithoutRendering) {
    const std::string source = "Hi {{name}}{{o}}";
    // The data is ignored, and not counted against its limit.
    config_.max_data = 10;
    open();
    const Reply reply = render(R"({"template": "Hi {{name}}{{o}}", "validate": true, "data": {"name": "Ann Smith"}})");
    EXPECT_EQ(reply.status, 204) << reply.body;
    EXPECT_EQ(reply.error, "");
    EXPECT_EQ(reply.body, "");
    EXPECT_EQ(reply.content_type, "");
    EXPECT_EQ(reply.hash, template_hash(source));
    EXPECT_EQ(reply.template_bytes, source.size());
    EXPECT_EQ(reply.output_bytes, 0u);
    EXPECT_TRUE(cache_->contains(reply.hash));

    // Asking for JSON changes nothing: there is nothing rendered to report on.
    const Reply json = service_->render(R"({"template": "Hi {{name}}{{o}}", "validate": true})", true);
    EXPECT_EQ(json.status, 204) << json.body;
    EXPECT_EQ(json.body, "");

    // A cached template validates by its hash, and one that is not is a miss.
    EXPECT_EQ(render(R"({"hash": ")" + reply.hash + R"(", "validate": true})").status, 204);
    const Reply miss = render(R"({"hash": ")" + template_hash("x") + R"(", "validate": true})");
    expect_error(miss, 404, "template_not_cached");

    // `false` renders as usual, and so does the data.
    const Reply rendered = render(R"({"hash": ")" + reply.hash + R"(", "validate": false, "data": {"name":1}})");
    EXPECT_EQ(rendered.status, 200) << rendered.body;
    EXPECT_EQ(rendered.body, "Hi 1");
    expect_error(render(R"({"hash": ")" + reply.hash + R"(", "data": {"name": "Ann Smith"}})"), 413, "data_too_large");

    // Nothing renders: a template that would exceed the render limits validates.
    config_.max_output = 1;
    config_.max_steps = 1;
    open();
    EXPECT_EQ(render(R"({"template": "{{#each this}}{{this}}{{/each}}", "validate": true})").status, 204);
    EXPECT_EQ(render(R"({"template": "{{formatDate d \"YYYY\"}}", "validate": true})").status, 204);
}

TEST_F(RenderServiceTest, ValidationReportsTheFirstErrorWithItsReason) {
    config_.max_nesting = 1;
    open();
    const struct {
        std::string source, reason;
    } cases[] = {
        {"a\n {{#if x}}", "syntax"},
        {"{{nope 1}}", "unknown_helper"},
        {"{{@nope}}", "unknown_variable"},
        {"{{> partial}}", "unsupported"},
        {"{{*decorator}}", "unsupported"},
        {"{{{{raw}}}}{{{{/raw}}}}", "unsupported"},
        {"{{#if a}}{{#if b}}{{/if}}{{/if}}", "too_deep"},
        // Only the first.
        {"{{nope 1}}{{@nope}}", "unknown_helper"},
    };
    for (const auto &c : cases) {
        for (const bool validate : {false, true}) {
            const std::string body = R"({"template": )" + templater::encode_json_string(c.source) +
                                     (validate ? R"(, "validate": true})" : "}");
            const Reply reply = render(body);
            expect_error(reply, 422, "template_invalid");
            EXPECT_NE(reply.body.find(",\"reason\":\"" + c.reason + "\",\"line\":"), std::string::npos)
                << c.source << " " << reply.body;
            EXPECT_EQ(reply.hash, template_hash(c.source));
        }
    }
    EXPECT_EQ(cache_->stats().entries, 0u);
    // Other errors have no reason.
    const Reply failed = render(R"({"template": "{{formatDate d \"YYYY\"}}", "data": {"d": "not a date"}})");
    expect_error(failed, 422, "render_failed");
    EXPECT_EQ(failed.body.find("reason"), std::string::npos) << failed.body;
}

TEST_F(RenderServiceTest, RefusesMalformedRequests) {
    for (const std::string body : {
             "", "nope", "[]", "{", R"({"template": "x"} x)", "{}", R"({"data": {}})",
             R"({"template": "x", "hash": "x"})", R"({"template": 1})", R"({"template": null})",
             R"({"template": "x", "format": "pdf"})", R"({"template": "x", "format": 1})",
             R"({"template": "x", "format": null})", R"({"hash": 1})", R"({"template": "x", "data": "\x"})",
             R"({"template": "x", "dialect": "SendGrid"})", R"({"template": "x", "dialect": "handlebars.js"})",
             R"({"template": "x", "dialect": null})", R"({"template": "x", "dialect": 1})",
             R"({"template": "x", "validate": "true"})", R"({"template": "x", "validate": 1})",
             R"({"template": "x", "validate": null})", R"({"template": "x", "validate": {}})",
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

TEST_F(RenderServiceTest, AnswersJsonWithProblemsWhenAsked) {
    const std::string body = R"({"template": "<{{o.zz}}{{o}}{{#if yy}}{{/if}}{{#each l}}{{zz}}{{/each}}>\n", )"
                             R"("data": {"o": {}, "l": [1, 2]}})";
    const Reply json = service_->render(body, true);
    EXPECT_EQ(json.status, 200) << json.body;
    EXPECT_EQ(json.content_type, "application/json");
    EXPECT_EQ(json.body, R"({"output":"<>\n","problems":[{"code":"missing_value","name":"zz"},)"
                         R"({"code":"object_output","name":"o"}]})");
    EXPECT_EQ(json.output_bytes, 3u);
    EXPECT_EQ(json.hash, template_hash("<{{o.zz}}{{o}}{{#if yy}}{{/if}}{{#each l}}{{zz}}{{/each}}>\n"));
    EXPECT_TRUE(json.error.empty());

    const Reply clean = service_->render(R"({"template": "a\"b", "format": "text"})", true);
    EXPECT_EQ(clean.body, R"({"output":"a\"b","problems":[]})");
    EXPECT_EQ(clean.content_type, "application/json");

    // Without it, as before.
    const Reply plain = render(body);
    EXPECT_EQ(plain.body, "<>\n");
    EXPECT_EQ(plain.content_type, "text/html; charset=utf-8");

    // Errors are as they always are.
    expect_error(service_->render(R"({"template": "{{#if}}"})", true), 422, "template_invalid");
}

TEST_F(RenderServiceTest, OutputLimitsCountTheOutputNotTheJson) {
    config_.max_output = 10;
    open();
    const Reply reply = service_->render(R"({"template": "\n\n\n\n\n\n\n\n\n\n", "format": "text"})", true);
    EXPECT_EQ(reply.status, 200) << reply.body;
    EXPECT_EQ(reply.body, R"({"output":"\n\n\n\n\n\n\n\n\n\n","problems":[]})");
    EXPECT_EQ(reply.output_bytes, 10u);
    expect_error(service_->render(R"({"template": "\n\n\n\n\n\n\n\n\n\n\n", "format": "text"})", true), 422,
                 "output_too_large");
}

TEST(AcceptsJson, ReadsTheMediaRanges) {
    using templater::accepts_json;
    EXPECT_TRUE(accepts_json("application/json"));
    EXPECT_TRUE(accepts_json("Application/JSON"));
    EXPECT_TRUE(accepts_json("text/html, application/json;q=0.5"));
    EXPECT_TRUE(accepts_json(" application/json ; charset=utf-8 ,text/plain"));
    EXPECT_TRUE(accepts_json("application/json;q=0.001"));
    EXPECT_FALSE(accepts_json(""));
    EXPECT_FALSE(accepts_json("*/*"));
    EXPECT_FALSE(accepts_json("application/*"));
    EXPECT_FALSE(accepts_json("text/html"));
    EXPECT_FALSE(accepts_json("application/jsonx"));
    EXPECT_FALSE(accepts_json("application/problem+json"));
    EXPECT_FALSE(accepts_json("application/json;q=0"));
    EXPECT_FALSE(accepts_json("application/json; Q=0.000"));
    EXPECT_TRUE(accepts_json("application/json;q=0, application/json"));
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
    EXPECT_FALSE(cache_->contains(template_hash(source)));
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

TEST_F(RenderServiceTest, Variables) {
    config_.variables = {"unsubscribe", "sender"};
    open();
    Reply reply = render(R"({"template": "{{@unsubscribe}} {{@sender.name}} {{name}}", )"
                         R"("variables": {"unsubscribe": "u", "sender": {"name": "S"}}, "data": {"name": "N"}})");
    EXPECT_EQ(reply.status, 200) << reply.body;
    EXPECT_EQ(reply.body, "u S N");

    // One left out is missing.
    reply = service_->render(R"({"template": "[{{@sender}}]", "variables": {"unsubscribe": 1}})", true);
    EXPECT_EQ(reply.body, R"({"output":"[]","problems":[{"code":"missing_value","name":"sender"}]})");
    reply = render(R"({"template": "[{{@sender}}]"})");
    EXPECT_EQ(reply.body, "[]");

    // The data can never supply one.
    reply = render(R"({"template": "[{{@sender}}]", "data": {"sender": "d", "@sender": "d"}})");
    EXPECT_EQ(reply.body, "[]");

    // Any value, and duplicates as in JavaScript.
    reply = render(R"({"template": "{{@sender}}", "variables": {"sender": [1, true, null], "sender": 2.5}})");
    EXPECT_EQ(reply.body, "2.5");

    // Names that are not permitted do not parse.
    reply = render(R"({"template": "{{@other}}"})");
    expect_error(reply, 422, "template_invalid");
    EXPECT_NE(reply.body.find("\"reason\":\"unknown_variable\""), std::string::npos) << reply.body;
}

TEST_F(RenderServiceTest, VariablesMustBeAnObjectOfPermittedNames) {
    config_.variables = {"a"};
    open();
    expect_error(render(R"({"template": "", "variables": {"b": 1}})"), 400, "invalid_request");
    expect_error(render(R"({"template": "", "variables": {"a": 1, "index": 1}})"), 400, "invalid_request");
    expect_error(render(R"({"template": "", "variables": {"@a": 1}})"), 400, "invalid_request");
    for (const std::string value : {"[]", "\"a\"", "1", "null", "true"}) {
        expect_error(render(R"({"template": "", "variables": )" + value + "}"), 400, "invalid_request");
    }
    EXPECT_EQ(render(R"({"template": "x", "variables": {}})").status, 200);
    // None permitted: any member is an error.
    config_.variables.clear();
    open();
    expect_error(render(R"({"template": "", "variables": {"a": 1}})"), 400, "invalid_request");
    EXPECT_EQ(render(R"({"template": "x", "variables": {}})").body, "x");
}

TEST_F(RenderServiceTest, VariablesCountTowardsTheDataLimit) {
    config_.variables = {"a"};
    config_.max_data = 20;
    open();
    // 12 bytes of data and 8 of variables, then one more.
    EXPECT_EQ(render(R"({"template": "{{x}}{{@a}}", "data": {"x":"1234"}, "variables": {"a":12}})").body, "123412");
    expect_error(render(R"({"template": "{{x}}{{@a}}", "data": {"x":"12345"}, "variables": {"a":12}})"), 413,
                 "data_too_large");
    expect_error(render(R"({"template": "", "variables": {"a": "12345678901234"}})"), 413, "data_too_large");
}

TEST_F(RenderServiceTest, ACachedTemplateRendersWithOtherVariables) {
    config_.variables = {"a"};
    open();
    const std::string source = "[{{@a}}]";
    Reply reply = render(R"({"template": ")" + source + R"(", "variables": {"a": "<one>"}})");
    EXPECT_EQ(reply.body, "[&lt;one&gt;]");
    ASSERT_TRUE(cache_->contains(reply.hash));
    const std::string hash = reply.hash;
    reply = render(R"({"hash": ")" + hash + R"(", "variables": {"a": "two"}})");
    EXPECT_EQ(reply.body, "[two]");
    reply = render(R"({"hash": ")" + hash + R"("})");
    EXPECT_EQ(reply.body, "[]");
    reply = render(R"({"template": ")" + source + R"(", "variables": {"a": 3}})");
    EXPECT_EQ(reply.body, "[3]");
}

TEST_F(RenderServiceTest, ValidationIgnoresTheVariables) {
    config_.variables = {"a"};
    config_.max_data = 5;
    open();
    EXPECT_EQ(render(R"({"template": "{{@a}}", "validate": true, "variables": {"zz": "123456789"}})").status, 204);
    const Reply reply = render(R"({"template": "{{@b}}", "validate": true})");
    expect_error(reply, 422, "template_invalid");
    EXPECT_NE(reply.body.find("unknown_variable"), std::string::npos);
}

} // namespace
