// Templates and data written to exhaust the engine. Each must fail cleanly on a
// limit, or succeed, and do either quickly, with the default limits.

#include "templater/data.h"
#include "templater/render.h"
#include "templater/template.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <string_view>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

using templater::Data;
using templater::DataError;
using templater::OutputFormat;
using templater::RenderError;
using templater::RenderLimits;
using templater::Template;
using templater::TemplateError;

constexpr std::size_t max_template = std::size_t{1} << 20;
constexpr std::size_t max_data = 100 << 10;
// The sanitizers, or no optimization, make everything about ten times slower.
#if defined(__SANITIZE_ADDRESS__) || !defined(__OPTIMIZE__)
constexpr bool slow = true;
#elif defined(__has_feature)
constexpr bool slow = __has_feature(address_sanitizer);
#else
constexpr bool slow = false;
#endif
constexpr auto slowness = slow ? 10 : 1;
constexpr auto deadline = 100ms * slowness;
// How far past the deadline a render may stop, on a busy machine.
constexpr auto overshoot = 100ms * slowness;
// How long parsing may take.
constexpr auto ample = 5s;

std::string repeated(std::string_view text, std::size_t times) {
    std::string result;
    result.reserve(text.size() * times);
    for (std::size_t i = 0; i < times; ++i) result += text;
    return result;
}

// A list of `count` zeros.
std::string zeros(std::size_t count) { return "[" + repeated("0,", count - 1) + "0]"; }

// As the service would: parse and render under the default limits and the
// deadline. The output, or "PARSE", "STEPS", "OUTPUT", "DEADLINE" or "HELPER".
// Parsing has no deadline of its own here, so the render's starts after it.
std::string attempt(std::string source, std::string_view json = "{}") {
    EXPECT_LE(source.size(), max_template);
    EXPECT_LE(json.size(), max_data);
    Template parsed;
    TemplateError template_error;
    Data data;
    DataError data_error;
    const auto start = Clock::now();
    EXPECT_TRUE(data.parse(json, data_error)) << data_error.message;
    if (!parsed.parse(std::move(source), template_error)) return "PARSE";
    EXPECT_LT(Clock::now() - start, ample);

    const auto render_start = Clock::now();
    RenderLimits limits;
    limits.deadline = render_start + deadline;
    std::string result;
    RenderError error;
    if (!templater::render(parsed, data.root(), OutputFormat::html, templater::Dialect::handlebars, limits, result, error)) {
        constexpr const char *kinds[] = {"HELPER", "STEPS", "OUTPUT", "DEADLINE"};
        result = kinds[static_cast<int>(error.kind)];
    }
    // The clock is read often enough that the deadline is not overshot by much.
    EXPECT_LT(Clock::now() - render_start, deadline + overshoot) << result.substr(0, 20);
    return result;
}

// A limit on work: steps, or the deadline if the work is slow.
bool exhausted(const std::string &result) { return result == "STEPS" || result == "DEADLINE"; }

// The output limit, unless the work takes too long first: some of these reach
// the limit in most of the deadline, and a slow build or a busy machine
// crosses it. Either stops the render cleanly, and in time.
bool too_large(const std::string &result) { return result == "OUTPUT" || result == "DEADLINE"; }

TEST(Hostile, NestedLoopsExplode) {
    const std::string list = "{\"l\":" + zeros(1000) + "}";
    EXPECT_EQ(attempt("{{#each l}}{{#each ../l}}{{#each ../../l}}x{{/each}}{{/each}}{{/each}}", list), "STEPS");
    // Without output, and through sections and block parameters.
    // Loops without output take longer per step, so under the sanitizers the
    // deadline may come first.
    EXPECT_TRUE(exhausted(attempt("{{#l}}{{#@root.l}}{{#@root.l}}{{/@root.l}}{{/@root.l}}{{/l}}", list)));
    EXPECT_TRUE(exhausted(attempt(
        "{{#each l as |a|}}{{#each @root.l as |b|}}{{#each @root.l as |c|}}{{/each}}{{/each}}{{/each}}", list)));
    // Two items, 64 loops deep: 2^64 iterations.
    std::string open, close;
    for (int i = 0; i < 64; ++i) {
        open += "{{#each @root.l}}";
        close += "{{/each}}";
    }
    EXPECT_TRUE(exhausted(attempt(open + close, "{\"l\":[0,0]}")));
    // Over the members of a large object.
    std::string object = "{";
    for (int i = 0; i < 5000; ++i) object += (i ? ",\"" : "\"") + std::to_string(i) + "\":0";
    EXPECT_TRUE(exhausted(attempt("{{#each this}}{{#each @root}}{{/each}}{{/each}}", object + "}")));
}

TEST(Hostile, DeepNesting) {
    // As deep as allowed renders, and deeper does not parse.
    EXPECT_EQ(attempt(repeated("{{#with a}}", 64) + "x" + repeated("{{/with}}", 64), "{\"a\":{}}"), "");
    EXPECT_EQ(attempt(repeated("{{#with a}}", 65) + repeated("{{/with}}", 65)), "PARSE");
    EXPECT_EQ(attempt("{{or 1 " + repeated("(or 1 ", 65) + repeated(")", 65) + "}}"), "PARSE");
    // A whole template of them, closed or not.
    EXPECT_EQ(attempt(repeated("{{#if a}}", max_template / 9)), "PARSE");
    EXPECT_EQ(attempt(repeated("{{#a}}{{/a}}", max_template / 12), "{\"a\":[0]}"), "");
    EXPECT_EQ(attempt("{{or 1 " + repeated("(", max_template / 2) + "}}"), "PARSE");
    // ../ beyond every level, and long paths.
    EXPECT_EQ(attempt("{{" + repeated("../", max_template / 3 - 2) + "a}}"), "");
    EXPECT_EQ(attempt("{{a" + repeated(".a", max_template / 2 - 4) + "}}", "{\"a\":{}}"), "");
    // Data nested as deep as it fits, printed in a loop.
    const std::string deep = repeated("[", max_data / 2 - 512) + repeated("]", max_data / 2 - 512);
    EXPECT_TRUE(exhausted(attempt("{{#each l}}{{#each @root.l}}{{@root.d}}{{/each}}{{/each}}",
                                  "{\"l\":" + zeros(100) + ",\"d\":" + deep + "}")));
}

TEST(Hostile, HugeOutput) {
    const std::string text = repeated("x", max_data - 1024);
    const std::string big = "{\"s\":\"" + text + "\",\"l\":" + zeros(200) + "}";
    EXPECT_TRUE(too_large(attempt("{{#each l}}{{@root.s}}{{/each}}", big)));
    // Escaping makes it larger.
    const std::string escaped = "{\"s\":\"" + repeated("<", max_data / 2) + "\",\"l\":" + zeros(60) + "}";
    EXPECT_TRUE(too_large(attempt("{{#each l}}{{@root.s}}{{/each}}", escaped)));
    // A large template, repeated.
    EXPECT_TRUE(
        too_large(attempt("{{#each l}}" + repeated("y", max_template - 64) + "{{/each}}", "{\"l\":" + zeros(20) + "}")));
    // Arrays print all their items.
    const std::string items = "{\"a\":" + zeros(max_data / 2 - 1024) + ",\"l\":" + zeros(500) + "}";
    EXPECT_TRUE(too_large(attempt("{{#each l}}{{@root.a}}{{/each}}", items)));
    // Helpers that produce text.
    const std::string format = "{\"f\":\"" + repeated("MMMM", max_data / 4 - 1024) + "\",\"l\":" + zeros(1000) + "}";
    EXPECT_TRUE(too_large(attempt("{{#each l}}{{formatDate 0 @root.f}}{{/each}}", format)));
    // Their text is freed once it is no longer used, so only work is limited.
    EXPECT_TRUE(exhausted(attempt("{{#each l}}{{#if (formatDate 0 @root.f)}}{{/if}}{{/each}}", format)));
}

TEST(Hostile, LongStringsInLoops) {
    // Two long strings that differ only at the end.
    const std::string a(max_data / 2 - 1024, '1');
    const std::string json = "{\"a\":\"" + a + "2\",\"b\":\"" + a + "3\",\"l\":" + zeros(1000) + "}";
    for (const std::string_view call :
         {"equals @root.a @root.b", "notEquals @root.a @root.b", "lessThan @root.a @root.b",
          "greaterThan @root.a @root.b", "equals @root.a 1", "lessThan @root.a 1", "length @root.a",
          "insert @root.a 'x'", "lookup @root @root.a", "formatDate @root.a 'YYYY'", "and @root.a @root.b"}) {
        const std::string result =
            attempt("{{#each l}}{{#each @root.l}}{{#if (" + std::string(call) + ")}}{{/if}}{{/each}}{{/each}}", json);
        EXPECT_TRUE(exhausted(result) || result == "HELPER") << call << ": " << result.substr(0, 20);
    }
    // As the context, which `../` compares with the one before.
    EXPECT_TRUE(exhausted(attempt("{{#each l}}{{#each @root.l}}{{#with @root.a}}{{#with @root.b}}{{../length}}"
                                  "{{/with}}{{/with}}{{/each}}{{/each}}",
                                  json)));
    // Long literals in the template.
    const std::string literal(max_template / 2 - 64, 'z');
    EXPECT_TRUE(exhausted(attempt("{{#each l}}{{#each @root.l}}{{#equals '" + literal + "a' '" + literal +
                                      "b'}}{{/equals}}{{/each}}{{/each}}",
                                  "{\"l\":" + zeros(1000) + "}")));
}

TEST(Hostile, PathologicalTags) {
    const std::size_t n = max_template;
    for (const std::string &source : {
             "{{" + std::string(n - 2, ' '),
             "{{" + std::string(n - 4, ' ') + "a}}",
             "{{!" + std::string(n - 3, '-'),
             "{{!--" + repeated("}}", n / 2 - 4),
             repeated("\\{{", n / 3),
             repeated("\\\\{{a}}", n / 7),
             repeated("{{", n / 2),
             repeated("}}", n / 2),
             repeated("{{a}}", n / 5),
             repeated("{{{a}}}", n / 7),
             repeated("{{~a~}}", n / 7),
             repeated("{{!}}", n / 5),
             "{{'" + std::string(n - 3, '\\'),
             "{{[" + std::string(n - 3, '\\'),
             "{{or '" + repeated("\\'", n / 2 - 8) + "' 1}}",
             "{{#each a as |" + repeated("b ", n / 2 - 16) + "|}}{{/each}}",
             "{{#" + std::string(n / 2 - 8, 'a') + "}}{{/" + std::string(n / 2 - 8, 'b') + "}}",
             "{{or 1 " + repeated("1 ", n / 2 - 8) + "}}",
             "{{or " + repeated("-", n - 8) + "}}",
             "{{" + std::string(n - 2, '.') + "}}",
             "{{" + repeated("@", n - 2) + "}}",
             repeated("\xE3\x80\x80", n / 3),
             "{{" + repeated("\xE3\x80\x80", n / 3 - 2) + "a}}",
         }) {
        const std::string result = attempt(source.substr(0, max_template), "{\"a\":[1]}");
        EXPECT_LE(result.size(), source.size()) << source.substr(0, 20);
    }
}

TEST(Hostile, PathologicalWhitespace) {
    const std::size_t n = max_template;
    for (const std::string &source : {
             // Standalone lines, each looking back over a long line.
             repeated(std::string(1000, ' ') + "{{!}}\n", n / 1006),
             repeated(std::string(1000, ' ') + "{{#a}}\n", n / 2014) + repeated("{{/a}}\n", n / 2014),
             "\n" + repeated("{{!}} ", n / 6),
             // Stripping long runs of whitespace, again and again.
             repeated(" {{~!~}} ", n / 9),
             std::string(n / 2, ' ') + repeated("{{~!}}", n / 12),
             repeated("{{!~}}", n / 12) + std::string(n / 2, ' '),
             repeated("\xE2\x80\x83", n / 6) + "{{~a~}}" + repeated("\xE2\x80\x83", n / 6),
             repeated("\r\n", n / 2),
         }) {
        const std::string result = attempt(source.substr(0, max_template), "{\"a\":[1]}");
        EXPECT_LE(result.size(), source.size()) << source.substr(0, 20);
    }
}

} // namespace
