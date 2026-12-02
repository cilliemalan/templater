#include "templater/data.h"
#include "templater/render.h"
#include "templater/template.h"

#include <gtest/gtest.h>

#include <chrono>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace {

using templater::Data;
using templater::DataError;
using templater::Dialect;
using templater::Problem;
using templater::OutputFormat;
using templater::RenderError;
using templater::RenderLimits;
using templater::Template;
using templater::TemplateError;

// The output, or the error with "ERROR" and its position before it.
std::string rendered(std::string_view source, std::string_view json = "{}",
                     OutputFormat format = OutputFormat::html, const RenderLimits &limits = {},
                     Dialect dialect = Dialect::handlebars) {
    Template parsed;
    TemplateError template_error;
    if (!parsed.parse(std::string(source), template_error)) return "PARSE " + template_error.message;
    Data data;
    DataError data_error;
    if (!data.parse(json, data_error)) return "DATA " + data_error.message;
    std::string output = "before";
    RenderError error;
    if (templater::render(parsed, data.root(), format, dialect, limits, output, error)) return output;
    EXPECT_EQ(output, "before") << source;
    return "ERROR " + std::to_string(error.position.line) + ":" + std::to_string(error.position.column) + " " +
           error.message;
}

struct Case {
    std::string_view source, json, expected;
};

void expect_renders(std::initializer_list<Case> cases) {
    for (const Case &c : cases) EXPECT_EQ(rendered(c.source, c.json), c.expected) << c.source << " with " << c.json;
}

TEST(Render, TextAndPaths) {
    expect_renders({
        {"", "{}", ""},
        {"a \\{{b}} c", "{}", "a {{b}} c"},
        {"{{a}} {{a.b}} {{a.b.c}}", R"({"a":{"b":{"c":1}}})", "  1"},
        {"[{{a}}{{a.b.c}}{{n.b}}{{s.b}}{{i.b}}]", R"({"n":null,"s":"x","i":1})", "[]"},
        {"{{this}}{{.}}", "\"a\"", "aa"},
        {"{{a.[b c]}} {{[a b]}} {{\"a b\"}} {{12}} {{true}}", R"({"a":{"b c":1},"a b":2,"12":3,"true":4})",
         "1 2 2 3 4"},
        {"{{a.[0]}},{{a.1.b}},{{a.[2]}},{{a.[01]}},{{a.[-1]}},{{a.[1x]}},{{a.[]}},{{a.[99999999999999999999]}}",
         R"({"a":[1,{"b":2}]})", "1,2,,,,,,"},
        {"{{a.length}} {{s.length}} {{o.length}} {{p.length}} {{i.length}}",
         R"({"a":[1,2],"s":"\u00e9\ud83d\ude00x","o":{},"p":{"length":7},"i":12})", "2 3  7 "},
        {"{{s.[0]}}", R"({"s":"abc"})", ""},
        {"{{@root.a}}{{@root}}{{@../root}}", R"({"a":1})", "1"},
        {"{{../a}}{{@index}}{{@key}}{{@first}}{{@last}}", R"({"a":1})", ""},
        {"{{a}} {{b}} {{c}}", R"({"a":[1,[2,null]],"b":9007199254740993,"c":false})", "1,2, 9007199254740993 false"},
    });
}

TEST(Render, ReachesNothingButTheData) {
    expect_renders({
        {"{{constructor}}{{__proto__}}{{a.constructor}}{{s.toString}}{{a.push}}{{toString.length}}",
         R"({"a":[1],"s":"x"})", ""},
        {"{{lookup this 'constructor'}}{{lookup a '__proto__'}}", R"({"a":[]})", ""},
        {"{{__proto__}} {{constructor.name}}", R"({"__proto__":1,"constructor":{"name":2}})", "1 2"},
    });
}

TEST(Render, BareNamesAreData) {
    expect_renders({
        {"{{length}}|{{if}}|{{or if each}}|{{insert}}", R"({"length":1,"if":2,"insert":3})", "1|2|true|3"},
        {"{{length}}", "{}", ""},
        {"{{length a}}", R"({"length":5,"a":"xy"})", "2"},
        {"{{#length}}a{{/length}}", R"({"length":5})", "a"},
    });
}

TEST(Render, Escapes) {
    const char *const data = R"({"a":"& < > \" ' ` = \u00e9","b":["<",1]})";
    EXPECT_EQ(rendered("{{a}}", data), "&amp; &lt; &gt; &quot; &#x27; &#x60; &#x3D; \xC3\xA9");
    EXPECT_EQ(rendered("{{b}}", data), "&lt;,1");
    EXPECT_EQ(rendered("{{insert x '<'}}<", data), "&lt;<");
    EXPECT_EQ(rendered("{{formatDate 0 '[<]YYYY'}}"), "&lt;1970");
    for (const std::string_view source : {"{{{a}}}", "{{&a}}"}) {
        EXPECT_EQ(rendered(source, data), "& < > \" ' ` = \xC3\xA9");
    }
    for (const std::string_view source : {"{{{a}}}", "{{&a}}", "{{a}}"}) {
        EXPECT_EQ(rendered(source, data, OutputFormat::text), "& < > \" ' ` = \xC3\xA9");
    }
}

TEST(Render, If) {
    for (const std::string_view value : {"false", "0", "\"\"", "null", "[]"}) {
        const std::string json = "{\"a\":" + std::string(value) + "}";
        EXPECT_EQ(rendered("{{#if a}}y{{else}}n{{/if}}", json), "n") << value;
        EXPECT_EQ(rendered("{{#unless a}}y{{else}}n{{/unless}}", json), "y") << value;
        EXPECT_EQ(rendered("{{#with a}}y{{else}}n{{/with}}", json), "n") << value;
        EXPECT_EQ(rendered("{{#a}}y{{else}}n{{/a}}", json), "n") << value;
        EXPECT_EQ(rendered("{{^a}}y{{else}}n{{/a}}", json), "y") << value;
    }
    for (const std::string_view value : {"true", "1", "\"0\"", "[0]", "{}"}) {
        const std::string json = "{\"a\":" + std::string(value) + "}";
        EXPECT_EQ(rendered("{{#if a}}y{{else}}n{{/if}}", json), "y") << value;
        EXPECT_EQ(rendered("{{#unless a}}y{{else}}n{{/unless}}", json), "n") << value;
        EXPECT_EQ(rendered("{{#with a}}y{{else}}n{{/with}}", json), "y") << value;
        EXPECT_EQ(rendered("{{#a}}y{{else}}n{{/a}}", json), "y") << value;
        EXPECT_EQ(rendered("{{^a}}y{{else}}n{{/a}}", json), "n") << value;
    }
    expect_renders({
        {"{{#if a}}y{{/if}}{{#if a.b}}y{{/if}}", "{}", ""},
        {"{{^if a}}n{{else}}y{{/if}}", "{}", "n"},
        {"{{#if 0 includeZero=true}}y{{else}}n{{/if}}", "{}", "y"},
        {"{{#if 0 includeZero=false}}y{{else}}n{{/if}}", "{}", "n"},
        {"{{#if '' includeZero=true}}y{{else}}n{{/if}}", "{}", "n"},
        {"{{#if false includeZero=true}}y{{else}}n{{/if}}", "{}", "n"},
        {"{{#unless 0 includeZero=true}}y{{else}}n{{/unless}}", "{}", "n"},
        {"{{#if a}}1{{else if b}}2{{else with c}}{{d}}{{else}}4{{/if}}", R"({"b":1})", "2"},
        {"{{#if a}}1{{else if b}}2{{else with c}}{{d}}{{else}}4{{/if}}", R"({"c":{"d":3}})", "3"},
        {"{{#if a}}1{{else if b}}2{{else with c}}{{d}}{{else}}4{{/if}}", "{}", "4"},
    });
}

TEST(Render, Each) {
    expect_renders({
        {"{{#each a}}{{this}}{{@index}}{{@key}}{{@first}}{{@last}};{{/each}}", R"({"a":["x","y"]})",
         "x00truefalse;y11falsetrue;"},
        {"{{#each a}}{{@key}}={{this}}/{{@index}}{{@first}}{{@last}};{{/each}}", R"({"a":{"z":1,"b":2,"1":3}})",
         "z=1/0truefalse;b=2/1falsefalse;1=3/2falsetrue;"},
        {"{{#each a}}x{{else}}none{{/each}}", R"({"a":[]})", "none"},
        {"{{#each a}}x{{else}}none{{/each}}", R"({"a":{}})", "none"},
        {"{{#each a}}x{{else}}none{{/each}}", R"({"a":"text"})", "none"},
        {"{{#each a}}x{{else}}none{{/each}}", "{}", "none"},
        {"{{#each a}}[{{this}}{{b}}]{{/each}}", R"({"a":[null,0,false]})", "[][0][false]"},
        {"{{#each a as |v k|}}{{k}}:{{v.b}} {{/each}}", R"({"a":[{"b":1},{"b":2}]})", "0:1 1:2 "},
        {"{{#each a as |v k|}}{{k}}:{{v}} {{/each}}", R"({"a":{"x":1,"y":2}})", "x:1 y:2 "},
        {"{{#each a}}{{#each b}}{{@../index}}{{@index}}{{this}}{{../../c}}{{@../../index}} {{/each}}{{/each}}",
         R"({"a":[{"b":["p"]},{"b":["q","r"]}],"c":"!"})", "00p! 10q! 11r! "},
        {"{{#each a as |x|}}{{#each x as |y|}}{{x.length}}{{y}}{{/each}}{{/each}}", R"({"a":[[1,2],[3]]})",
         "212213"},
        {"{{#each a}}{{#if @first}}{{this}}{{@root.b}}{{/if}}{{/each}}", R"({"a":[1,2],"b":3})", "13"},
        {"{{#each this}}{{.}}{{/each}}", "[1,2]", "12"},
    });
}

TEST(Render, WithAndSections) {
    expect_renders({
        {"{{#with a}}{{b}}{{../c}}{{../../c}}{{/with}}", R"({"a":{"b":1},"c":2})", "12"},
        {"{{#with a as |x|}}{{x.b}}{{/with}}", R"({"a":{"b":1}})", "1"},
        {"{{#a}}{{b}}{{../c}}{{/a}}", R"({"a":{"b":1},"c":2})", "12"},
        {"{{#a}}{{b}}{{@index}}{{/a}}", R"({"a":[{"b":"x"},{"b":"y"}]})", "x0y1"},
        {"{{#a}}{{b}}{{/a}}", R"({"a":true,"b":1})", "1"},
        {"{{#a}}{{this}}{{/a}}", R"({"a":"s"})", "s"},
        {"{{#a as |v i|}}{{i}}{{v}}{{/a}}", R"({"a":["x","y"]})", "0x1y"},
        {"[{{#a as |v i|}}{{i}}{{v}}{{/a}}]", R"({"a":"x"})", "[]"},
        // Stale values of other blocks cannot be seen.
        {"{{#with a as |x|}}{{/with}}{{#a as |y|}}{{y}}{{/a}}", R"({"a":"x"})", ""},
        // `if` and an equal context are not levels.
        {"{{#with a}}{{#if b}}{{../c}}{{/if}}{{/with}}", R"({"a":{"b":1},"c":2})", "2"},
        {"{{#with a}}{{#with this}}{{../c}}{{/with}}{{/with}}", R"({"a":{"b":1},"c":2})", "2"},
        {"{{#with 1}}{{#with '1'}}{{this.length}}{{../c}}{{/with}}{{/with}}", R"({"c":2})", "12"},
        {"{{#with a}}{{/with}}{{#with b}}{{../c}}{{/with}}", R"({"a":1,"b":1,"c":2})", "2"},
    });
}

TEST(Render, Lookup) {
    expect_renders({
        {"{{lookup a 1}}{{lookup a '0'}}{{lookup a 'length'}}", R"({"a":["x","y"]})", "yx2"},
        {"{{#each k}}{{lookup ../v @index}}{{/each}}", R"({"k":[1,2],"v":["a","b"]})", "ab"},
        {"{{lookup a k}}{{lookup a 'x'}}", R"({"a":{"b":1},"k":"b"})", "1"},
        {"{{lookup a 1}}{{lookup a true}}", R"({"a":{"1":"one","true":"t"}})", "onet"},
        {"{{lookup a 5}}{{lookup a -1}}{{lookup a 0.5}}{{lookup a null}}{{lookup x 'y'}}", R"({"a":[1]})", ""},
        {"{{lookup (lookup a 0) 'b'}}{{#with (lookup a 0)}}{{b}}{{/with}}", R"({"a":[{"b":1}]})", "11"},
        {"{{lookup 0 'x'}}", "{}", "0"},
    });
}

TEST(Render, Equals) {
    const struct {
        std::string_view a, b;
        bool equal;
    } cases[] = {
        {"3", "\"3\"", true}, {"3", "\" 3.0 \"", true}, {"3", "\"3a\"", false}, {"0", "\"\"", true},
        {"1", "true", true}, {"2", "true", false}, {"0", "false", true}, {"\"1\"", "true", true},
        {"\"true\"", "true", false}, {"\"\"", "false", true}, {"null", "null", true}, {"null", "0", false},
        {"null", "false", false}, {"null", "\"\"", false}, {"\"a\"", "\"a\"", true}, {"\"a\"", "\"A\"", false},
        {"\"1\"", "\"1.0\"", false}, {"255", "\"0xFf\"", true}, {"8", "\"0o10\"", true}, {"5", "\"0b101\"", true},
        {"5", "\"-0x5\"", false}, {"0", "\"0x\"", false}, {"2", "\"0b2\"", false}, {"1000", "\"1e3\"", true},
        {"0.5", "\".5\"", true}, {"5", "\"5.\"", true}, {"5", "\"+5\"", true}, {"-5", "\"-5\"", true},
        {"0", "\".\"", false}, {"0", "\"-\"", false}, {"0", "\"1e\"", false}, {"0", "\"nan\"", false},
        {"0", "\"1e-9999999999999999999999\"", true}, {"0", "\"0e99999\"", true}, {"1", "\"1_0\"", false},
        {"9007199254740993", "9007199254740992", true},
        {"9007199254740996", "\"0x20000000000003\"", true},
        {"0", "\"0xg\"", false}, {"0", "\"0x1g\"", false},
        // Beyond 64 bits, rounded to even: 2^68 + 1 and 2^68 + 2^16 + 2^15 + 1.
        {"295147905179352825856", "\"0x100000000000000001\"", true},
        {"295147905179352956928", "\"0x100000000000018001\"", true},
        {"295147905179352891392", "\"0x100000000000018001\"", false},
        // Never coerced.
        {"[]", "[]", false}, {"[]", "\"\"", false}, {"[1]", "1", false}, {"{}", "{}", false}, {"{}", "[]", false},
        {"[]", "false", false}, {"[]", "null", false}, {"{}", "\"[object Object]\"", false},
    };
    for (const auto &c : cases) {
        const std::string json = "{\"a\":" + std::string(c.a) + ",\"b\":" + std::string(c.b) + "}";
        EXPECT_EQ(rendered("{{equals a b}} {{equals b a}}", json), c.equal ? "true true" : "false false") << json;
        EXPECT_EQ(rendered("{{notEquals a b}} {{notEquals b a}}", json), c.equal ? "false false" : "true true")
            << json;
    }
    expect_renders({
        // Arrays and objects equal themselves.
        {"{{equals a a}}{{equals b @root.b}}{{equals this .}}", R"({"a":[],"b":{}})", "truetruetrue"},
        {"{{equals x null}}{{equals x y}}{{equals x undefined}}{{equals x 0}}", "{}", "truetruetruefalse"},
    });
}

TEST(Render, Comparisons) {
    const struct {
        std::string_view a, b, less, greater;
    } cases[] = {
        {"1", "2", "true", "false"}, {"2", "1", "false", "true"}, {"1", "1", "false", "false"},
        {"\"10\"", "\"9\"", "true", "false"}, {"\"10\"", "9", "false", "true"}, {"\"a\"", "\"b\"", "true", "false"},
        {"\"a\"", "\"ab\"", "true", "false"}, {"\"\"", "\"a\"", "true", "false"}, {"\"a\"", "1", "false", "false"},
        {"null", "1", "true", "false"}, {"false", "true", "true", "false"}, {"null", "-1", "false", "true"},
        {"[1]", "2", "false", "false"}, {"{}", "1", "false", "false"}, {"[]", "[1]", "false", "false"},
        {"\"1e999\"", "1", "false", "true"}, {"\"-1e999\"", "1", "true", "false"},
        {"\"-Infinity\"", "0", "true", "false"}, {"\"infinity\"", "0", "false", "false"},
        // By UTF-16 code unit: U+1F600 comes before U+FF5E.
        {"\"\\ud83d\\ude00\"", "\"\\uff5e\"", "true", "false"},
        {"\"\\ud83d\\ude00\"", "\"\\u20ac\"", "false", "true"},
    };
    for (const auto &c : cases) {
        const std::string json = "{\"a\":" + std::string(c.a) + ",\"b\":" + std::string(c.b) + "}";
        EXPECT_EQ(rendered("{{lessThan a b}}", json), c.less) << json;
        EXPECT_EQ(rendered("{{greaterThan a b}}", json), c.greater) << json;
    }
    EXPECT_EQ(rendered("{{lessThan x 1}}{{greaterThan x 1}}{{lessThan x y}}"), "falsefalsefalse");
}

TEST(Render, AndOr) {
    expect_renders({
        {"{{and 1 'a'}}{{and 1 0}}{{and 1 1 x}}{{and 1 1 1 1 1}}", "{}", "truefalsefalsetrue"},
        {"{{or 0 'a'}}{{or x 0 ''}}{{or x 0 '' 1}}{{or a b}}", R"({"a":[],"b":{}})", "truefalsetruetrue"},
    });
}

TEST(Render, BooleanHelpersAsBlocksAndSubexpressions) {
    const struct {
        std::string_view call, name, expected;
    } cases[] = {
        {"equals 1 1", "equals", "y"},           {"equals 1 2", "equals", "n"},
        {"notEquals 1 2", "notEquals", "y"},     {"notEquals 1 1", "notEquals", "n"},
        {"greaterThan 2 1", "greaterThan", "y"}, {"greaterThan 1 2", "greaterThan", "n"},
        {"lessThan 1 2", "lessThan", "y"},       {"lessThan 2 1", "lessThan", "n"},
        {"and 1 1", "and", "y"},                 {"and 1 0", "and", "n"},
        {"or 0 1", "or", "y"},                   {"or 0 0", "or", "n"},
    };
    for (const auto &c : cases) {
        const std::string call(c.call), name(c.name);
        EXPECT_EQ(rendered("{{#" + call + "}}y{{else}}n{{/" + name + "}}"), c.expected) << call;
        EXPECT_EQ(rendered("{{#if (" + call + ")}}y{{else}}n{{/if}}"), c.expected) << call;
        EXPECT_EQ(rendered("{{#if x}}{{else " + call + "}}y{{else}}n{{/if}}"), c.expected) << call;
    }
    // The context stays.
    EXPECT_EQ(rendered("{{#with a}}{{#equals b 1}}{{b}}{{../c}}{{/equals}}{{/with}}", R"({"a":{"b":1},"c":2})"),
              "12");
}

TEST(Render, Length) {
    expect_renders({
        {"{{length a}} {{length b}} {{length c}} {{length d}} {{length e}} {{length x}}",
         R"({"a":[1,2,3],"b":"\u20ac\ud83d\ude00","c":{"length":9},"d":12,"e":null})", "3 2 0 0 0 0"},
        {"{{#if (greaterThan (length a) 1)}}y{{/if}}", R"({"a":[1,2]})", "y"},
    });
}

TEST(Render, Insert) {
    expect_renders({
        {"{{insert x 'default=Customer'}} {{insert x 'Customer'}}", "{}", "Customer Customer"},
        {"{{insert a 'd'}}{{insert b 'd'}}{{insert c 'd'}}", R"({"a":null,"b":"","c":[]})", "ddd"},
        {"{{insert a 'd'}} {{insert b 'd'}} {{insert c 'd'}}", R"({"a":0,"b":false,"c":"x"})", "0 false x"},
        {"{{insert x 'default='}}{{insert x a}}{{insert x 5}}", R"({"a":"default=b"})", "b5"},
        {"{{insert x 'default=default=b'}}", "{}", "default&#x3D;b"},
    });
}

std::string formatted(std::string_view date, std::string_view format, std::string_view offset = "null") {
    return rendered("{{{formatDate d f o}}}", "{\"d\":" + std::string(date) + ",\"f\":\"" + std::string(format) +
                                                  "\",\"o\":" + std::string(offset) + "}");
}

constexpr std::string_view iso = "YYYY-MM-DD HH:mm:ss Z";

TEST(FormatDate, Tokens) {
    const std::string_view date = "\"2024-03-05T04:07:09Z\"";
    EXPECT_EQ(formatted(date, "YYYY YY MMMM MMM MM M DD D dddd ddd hh h HH H mm m ss s A ZZ Z"),
              "2024 24 March Mar 03 3 05 5 Tuesday Tue 04 4 04 4 07 7 09 9 AM +0000 +00:00");
    EXPECT_EQ(formatted("\"2024-12-25T13:47:59Z\"", "YYYY YY MMMM MMM MM M DD D dddd ddd hh h HH H mm m ss s A"),
              "2024 24 December Dec 12 12 25 25 Wednesday Wed 01 1 13 13 47 47 59 59 PM");
    EXPECT_EQ(formatted("\"2024-01-01T00:00Z\"", "h A H"), "12 AM 0");
    EXPECT_EQ(formatted("\"2024-01-01T12:00Z\"", "h A H"), "12 PM 12");
    EXPECT_EQ(formatted(date, "[YYYY] YYYY [] [a [b] c]"), "YYYY 2024  a [b c]");
    EXPECT_EQ(formatted(date, "[YY YY"), "[24 24");
    EXPECT_EQ(formatted(date, "] [a] ["), "] a [");
    EXPECT_EQ(formatted(date, "Y YYY YYYYY d dd ddddd MMMMM AA a Do, \xC3\xA9"),
              "Y 24Y 2024Y d dd Tuesdayd March3 AMAM a 5o, \xC3\xA9");
    EXPECT_EQ(formatted(date, ""), "");
}

TEST(FormatDate, Numbers) {
    EXPECT_EQ(formatted("0", iso), "1970-01-01 00:00:00 +00:00");
    EXPECT_EQ(formatted("1709611629123", iso), "2024-03-05 04:07:09 +00:00");
    EXPECT_EQ(formatted("\"1709611629123\"", iso), "2024-03-05 04:07:09 +00:00");
    EXPECT_EQ(formatted("\" 1709611629123.5 \"", iso), "2024-03-05 04:07:09 +00:00");
    EXPECT_EQ(formatted("-1", iso), "1969-12-31 23:59:59 +00:00");
    EXPECT_EQ(formatted("-0.5", iso), "1969-12-31 23:59:59 +00:00");
    EXPECT_EQ(formatted("\"2024\"", iso), "1970-01-01 00:00:02 +00:00");
    EXPECT_EQ(formatted("\"+86400000\"", iso), "1970-01-02 00:00:00 +00:00");
    EXPECT_EQ(formatted("\"-86400000\"", iso), "1969-12-31 00:00:00 +00:00");
}

TEST(FormatDate, Iso8601) {
    EXPECT_EQ(formatted("\"2024-03\"", iso), "2024-03-01 00:00:00 +00:00");
    EXPECT_EQ(formatted("\"2024-03-05\"", iso), "2024-03-05 00:00:00 +00:00");
    EXPECT_EQ(formatted("\"2024-03-05T04:07\"", iso), "2024-03-05 04:07:00 +00:00");
    EXPECT_EQ(formatted("\"2024-03-05 04:07:09,999999999999\"", iso), "2024-03-05 04:07:09 +00:00");
    EXPECT_EQ(formatted("\"2024-03-05T04:07:09.5-08:00\"", iso), "2024-03-05 12:07:09 +00:00");
    EXPECT_EQ(formatted("\"2024-03-05T04:07+0530\"", iso), "2024-03-04 22:37:00 +00:00");
    EXPECT_EQ(formatted("\"2024-03-05T04:07+02\"", iso), "2024-03-05 02:07:00 +00:00");
    EXPECT_EQ(formatted("\"2024-02-29T24:00:00Z\"", iso), "2024-03-01 00:00:00 +00:00");
    EXPECT_EQ(formatted("\"2000-02-29\"", "dddd"), "Tuesday");
    EXPECT_EQ(formatted("\"1969-12-31\"", "dddd"), "Wednesday");
    EXPECT_EQ(formatted("\"0000-01-01\"", "YYYY YY dddd"), "0000 00 Saturday");
    EXPECT_EQ(formatted("\"9999-12-31\"", "YYYY dddd"), "9999 Friday");
}

TEST(FormatDate, Offsets) {
    EXPECT_EQ(formatted("0", iso, "\"Z\""), "1970-01-01 00:00:00 +00:00");
    EXPECT_EQ(formatted("0", iso, "\"\""), "1970-01-01 00:00:00 +00:00");
    EXPECT_EQ(formatted("0", iso, "\"-0800\""), "1969-12-31 16:00:00 -08:00");
    EXPECT_EQ(formatted("0", iso, "\"-08:00\""), "1969-12-31 16:00:00 -08:00");
    EXPECT_EQ(formatted("0", iso, "\"+05:45\""), "1970-01-01 05:45:00 +05:45");
    EXPECT_EQ(formatted("0", "ZZ", "\"-00:30\""), "-0030");
    EXPECT_EQ(rendered("{{formatDate d 'HH'}}{{formatDate d 'HH' '+0100'}}", R"({"d":0})"), "0001");
    for (const std::string_view offset :
         {"\"z\"", "\"PST\"", "\"08:00\"", "\"-08\"", "\"-8:00\"", "\"-2400\"", "\"-0860\"", "\"-08000\"",
          "\"-08:00 \"", "\"-08:\"", "-800", "true", "[]", "{}"}) {
        EXPECT_EQ(formatted("0", iso, offset), "ERROR 1:4 the offset is not valid") << offset;
    }
}

TEST(FormatDate, MissingAndInvalid) {
    EXPECT_EQ(rendered("[{{formatDate x 'YYYY'}}]"), "[]");
    EXPECT_EQ(formatted("null", iso), "");
    EXPECT_EQ(formatted("\"\"", iso), "");
    for (const std::string_view date :
         {"true", "[]", "{}", "\"soon\"", "\" \"", "\"2024-13\"", "\"2024-00\"", "\"2024-01-00\"", "\"2024-02-30\"",
          "\"2023-02-29\"", "\"1900-02-29\"", "\"2024-04-31\"", "\"2024-1-1\"", "\"2024-01-01T\"", "\"2024-01-01T25:00\"",
          "\"2024-01-01T24:01\"", "\"2024-01-01T24:00:00.0001\"", "\"2024-01-01T00:60\"", "\"2024-01-01T00:00:60\"",
          "\"2024-01-01T00:00:00.\"", "\"2024-01-01T00\"", "\"2024-01-01T00:00x\"", "\"2024-01-01Z\"",
          "\"2024-01-01T00:00+24:00\"", "\"2024-\"", "\"1.\"", "\"1e3\"", "\"0x10\"", "\"-\"", "\"NaN\"", "1e300",
          "-1e300", "1e16", "\"99999999999999999999999999\""}) {
        EXPECT_EQ(formatted(date, iso), "ERROR 1:4 the date is not valid") << date;
    }
    EXPECT_EQ(formatted(("\"" + std::string(5000, '9') + "\""), iso), "ERROR 1:4 the date is not valid");

    const std::string out_of_range = "ERROR 1:4 the date is out of range";
    EXPECT_EQ(formatted("253402300799999", iso), "9999-12-31 23:59:59 +00:00");
    EXPECT_EQ(formatted("253402300800000", iso), out_of_range);
    EXPECT_EQ(formatted("253402300799999", iso, "\"+0001\""), out_of_range);
    EXPECT_EQ(formatted("-62167219200000", iso), "0000-01-01 00:00:00 +00:00");
    EXPECT_EQ(formatted("-62167219200001", iso), out_of_range);
    EXPECT_EQ(formatted("\"0000-01-01\"", iso, "\"-0001\""), out_of_range);
    EXPECT_EQ(formatted("\"0000-01-01T00:00+00:01\"", iso), out_of_range);

    EXPECT_EQ(rendered("a\n {{formatDate 0 x}}"), "ERROR 2:4 the date format is not a string");
    EXPECT_EQ(rendered("{{#if (formatDate 'x' 'Y')}}{{/if}}"), "ERROR 1:8 the date is not valid");
}

// Data is always valid UTF-8, but a character cut short at the end of a string
// must not be read as a space beyond it.
TEST(FormatDate, SurvivesTruncatedCharacters) {
    Template source;
    TemplateError template_error;
    ASSERT_TRUE(source.parse("{{formatDate d 'YYYY'}}", template_error));
    for (const std::string_view date : {"\xE3", "\xE3\x80", "1\xE3", "\xE3\x80\x80" "1"}) {
        const templater::Member members[] = {{"d", templater::Value::string(date)}};
        const std::size_t sorted[] = {0};
        std::string output;
        RenderError error;
        const bool rendered = templater::render(source, templater::Value::object(members, sorted, 1),
                                                OutputFormat::text, Dialect::handlebars, {}, output, error);
        // U+3000 is a space, which is trimmed.
        EXPECT_EQ(rendered ? output : error.message, date.size() == 4 ? "1970" : "the date is not valid");
    }
}

TEST(FormatDate, KeepsTextWhileItIsUsed) {
    expect_renders({
        {"{{#with (formatDate 0 'YYYY') as |x|}}{{#each @root.a}}{{formatDate this 'DD'}}{{/each}}{{x}}{{this}}"
         "{{/with}}",
         R"({"a":[0,86400000,172800000]})", "01020319701970"},
        {"{{equals (formatDate 0 'YYYY') (formatDate 1 'YYYY')}}", "{}", "true"},
        {"{{insert (formatDate x 'YYYY') 'never'}}", "{}", "never"},
        {"{{lookup a (formatDate 0 'YYYY')}}", R"({"a":{"1970":"y"}})", "y"},
    });
}

std::string with_steps(std::string_view source, std::uint64_t steps, std::string_view json = "{}") {
    RenderLimits limits;
    limits.max_steps = steps;
    return rendered(source, json, OutputFormat::html, limits);
}

TEST(Render, LimitsSteps) {
    EXPECT_EQ(with_steps("", 0), "");
    const struct {
        std::string_view source;
        std::uint64_t steps;
    } cases[] = {
        {"a", 2},                                       // statement, chunk
        {"{{a}}", 4},                                   // statement, path, segment, chunk
        {"{{this}}", 3},                                // no segment
        {"{{equals 1 2}}", 5},                          // statement, call, two literals, chunk
        {"{{#if a}}{{/if}}", 5},                        // statement, clause, call, path, segment
        {"{{#each l}}{{/each}}", 8},                    // the same, and three iterations
        {"{{#each l}}x{{/each}}", 14},                  // and two in each
        {"{{#if x}}{{else}}{{/if}}", 6},                // and another clause
    };
    for (const auto &c : cases) {
        EXPECT_EQ(with_steps(c.source, c.steps, R"({"l":[1,2,3]})").find("ERROR"), std::string::npos) << c.source;
        EXPECT_NE(with_steps(c.source, c.steps - 1, R"({"l":[1,2,3]})").find("too many steps"), std::string::npos)
            << c.source;
    }
    // Nested loops that print nothing.
    std::string list = "[0";
    for (int i = 0; i < 999; ++i) list += ",0";
    EXPECT_NE(rendered("{{#each .}}{{#each ..}}{{#each ../..}}{{/each}}{{/each}}{{/each}}", list += "]").find("too many"),
              std::string::npos);
    // The length of strings costs nothing.
    const std::string text = "{\"a\":\"" + std::string(100000, 'x') + "\"}";
    EXPECT_EQ(with_steps("{{a}}", 4, text).size(), 100000u);
}

TEST(Render, LimitsOutput) {
    const auto limited = [](std::string_view source, std::size_t size, OutputFormat format = OutputFormat::html) {
        RenderLimits limits;
        limits.max_output = size;
        return rendered(source, R"({"a":"<<","l":[1,2,3]})", format, limits);
    };
    EXPECT_EQ(limited("abc", 3), "abc");
    EXPECT_EQ(limited("abc", 2), "ERROR 1:1 the output is too large");
    EXPECT_EQ(limited("{{a}}", 8), "&lt;&lt;");
    EXPECT_EQ(limited("{{a}}", 7), "ERROR 1:3 the output is too large");
    EXPECT_EQ(limited("{{a}}", 2, OutputFormat::text), "<<");
    EXPECT_EQ(limited("{{l}}", 5), "1,2,3");
    EXPECT_EQ(limited("{{l}}", 4), "ERROR 1:3 the output is too large");
    EXPECT_EQ(limited("{{#each l}}ab{{/each}}", 6), "ababab");
    EXPECT_EQ(limited("{{#each l}}ab{{/each}}", 5), "ERROR 1:9 the output is too large");
    EXPECT_EQ(limited("", 0), "");
    // Text in use by helpers counts, but not once it is no longer needed.
    EXPECT_EQ(limited("{{or (formatDate 0 'YYYY') (formatDate 0 'YYYY')}}", 8), "true");
    EXPECT_EQ(limited("{{or (formatDate 0 'YYYY') (formatDate 0 'YYYY')}}", 7), "ERROR 1:29 the output is too large");
    EXPECT_EQ(limited("{{#each l}}{{#if (formatDate 0 'YYYY')}}a{{/if}}{{/each}}", 4), "aaa");
}

TEST(Render, LimitsTime) {
    RenderLimits limits;
    limits.max_steps = UINT64_MAX;
    limits.max_output = SIZE_MAX;
    limits.deadline = std::chrono::steady_clock::now();
    EXPECT_EQ(rendered("a", "{}", OutputFormat::html, limits), "ERROR 1:1 the render takes too long");

    // While rendering, whether it takes many steps or long strings.
    std::string list = "[0";
    for (int i = 0; i < 4999; ++i) list += ",0";
    const std::string json = "{\"l\":" + list + "],\"s\":\"" + std::string(50000, '1') + "\"}";
    for (const std::string_view source :
         {"{{#each l}}{{#each @root.l}}{{#each @root.l}}{{/each}}{{/each}}{{/each}}",
          "{{#each l}}{{#each @root.l}}{{#lessThan @root.s 1}}{{/lessThan}}{{/each}}{{/each}}",
          "{{#each l}}{{#each @root.l}}{{#with @root.s}}{{#with 5}}{{/with}}{{/with}}{{/each}}{{/each}}",
          "{{#each l}}{{#each @root.l}}{{#if (formatDate 0 @root.s)}}{{/if}}{{/each}}{{/each}}"}) {
        const auto start = std::chrono::steady_clock::now();
        limits.deadline = start + std::chrono::milliseconds(20);
        EXPECT_NE(rendered(source, json, OutputFormat::html, limits).find("takes too long"), std::string::npos);
        EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(2));
    }
}

TEST(Render, ReportsWhichLimit) {
    Template source;
    TemplateError template_error;
    ASSERT_TRUE(source.parse("{{formatDate 'x' 'Y'}}", template_error));
    const auto kind = [&source](const RenderLimits &limits) {
        std::string output;
        RenderError error;
        EXPECT_FALSE(
            templater::render(source, Data().root(), OutputFormat::html, Dialect::handlebars, limits, output, error));
        return error.kind;
    };
    RenderLimits limits;
    EXPECT_EQ(kind(limits), RenderError::Kind::helper);
    limits.max_steps = 1;
    EXPECT_EQ(kind(limits), RenderError::Kind::steps);
    limits.deadline = std::chrono::steady_clock::now();
    EXPECT_EQ(kind(limits), RenderError::Kind::deadline);
    limits = {};
    limits.max_output = 0;
    ASSERT_TRUE(source.parse("a", template_error));
    EXPECT_EQ(kind(limits), RenderError::Kind::output);
}

// The output in each dialect, joined by " | ".
std::string in_both(std::string_view source, std::string_view json) {
    return rendered(source, json) + " | " +
           rendered(source, json, OutputFormat::html, {}, Dialect::sendgrid);
}

TEST(SendGrid, AnEmptyObjectIsFalse) {
    const std::string_view source = "{{#if o}}y{{else}}n{{/if}}{{#unless o}}u{{/unless}}{{#with o}}w{{/with}}"
                                    "{{#o}}s{{/o}}{{^o}}i{{/o}}{{#and o 1}}a{{/and}}{{#or o 0}}r{{/or}}"
                                    "{{insert o 'd'}}{{#if x includeZero=o}}z{{/if}}";
    EXPECT_EQ(in_both(source, R"({"o":{},"x":0})"), "ywsarz | nuid");
    EXPECT_EQ(in_both(source, R"({"o":{"k":1},"x":0})"), "ywsarz | ywsarz");
    // Only an object: the other values are as before.
    EXPECT_EQ(in_both("{{#if a}}a{{/if}}{{#if b}}b{{/if}}{{#if c}}c{{/if}}{{#if d}}d{{/if}}",
                      R"({"a":[],"b":"","c":0,"d":[0]})"),
              "d | d");
    EXPECT_EQ(in_both("{{#each o}}e{{else}}n{{/each}}", R"({"o":{}})"), "n | n");
}

TEST(SendGrid, LengthCountsUtf16CodeUnits) {
    EXPECT_EQ(in_both("{{length b}} {{b.length}} {{length a}}", R"({"a":[1,2],"b":"a\u20ac\ud83d\ude00"})"),
              "3 3 2 | 4 4 2");
}

TEST(SendGrid, EqualsComparesDecimalsOrElseText) {
    const struct {
        std::string_view a, b;
        bool handlebars, sendgrid;
    } cases[] = {
        {"3", "\"3\"", true, true},
        {"3", "\"3.0\"", true, true},
        {"\"1\"", "\"1.0\"", false, true},
        {"\"1e3\"", "1000", true, true},
        {"\".5\"", "\"0.50\"", false, true},
        {"\"-0\"", "0", true, true},
        {"\"+5\"", "5", true, true},
        {"0.1", "\"0.1\"", true, true},
        {"9007199254740993", "9007199254740992", true, false},
        {"3", "\" 3 \"", true, false},
        {"255", "\"0xFf\"", true, false},
        {"0", "\"\"", true, false},
        {"1", "true", true, false},
        {"true", "\"true\"", false, true},
        {"null", "\"\"", false, true},
        {"null", "null", true, true},
        {"[1,2]", "\"1,2\"", false, true},
        {"{}", "\"\"", false, true},
        {"{}", "{}", false, true},
        {"\"a\"", "\"a\"", true, true},
        {"\"a\"", "\"A\"", false, false},
        // Exponents beyond 2^40 are text.
        {"\"1e99999999999999999999\"", "\"1e99999999999999999998\"", false, false},
        {"\"1e1099511627776\"", "\"10e1099511627775\"", false, true},
        {"\"1e1099511627777\"", "\"10e1099511627776\"", false, false},
    };
    for (const auto &c : cases) {
        const std::string json = "{\"a\":" + std::string(c.a) + ",\"b\":" + std::string(c.b) + "}";
        const auto both = [](bool x, bool y) {
            return std::string(x ? "true" : "false") + " | " + (y ? "true" : "false");
        };
        EXPECT_EQ(in_both("{{equals a b}}", json), both(c.handlebars, c.sendgrid)) << json;
        EXPECT_EQ(in_both("{{equals b a}}", json), both(c.handlebars, c.sendgrid)) << json;
        EXPECT_EQ(in_both("{{notEquals a b}}", json), both(!c.handlebars, !c.sendgrid)) << json;
    }
    EXPECT_EQ(in_both("{{equals x null}}{{equals x ''}}", "{}"), "truefalse | truetrue");
}

TEST(SendGrid, ComparisonsAreDecimalOrElseBetweenStrings) {
    const struct {
        std::string_view a, b, handlebars, sendgrid; // less and greater
    } cases[] = {
        {"\"10\"", "\"9\"", "true false", "false true"},
        {"\"10\"", "9", "false true", "false true"},
        {"\"1.5\"", "\"1.50\"", "true false", "false false"},
        {"\"-1\"", "\"-2\"", "true false", "false true"},
        {"\"-0.001\"", "\"0\"", "true false", "true false"},
        {"\"1e999\"", "1", "false true", "false true"},
        {"9007199254740993", "9007199254740992", "false false", "false true"},
        {"\"a\"", "\"b\"", "true false", "true false"},
        {"\"a\"", "1", "false false", "false false"},
        {"\"Infinity\"", "0", "false true", "false false"},
        {"null", "1", "true false", "false false"},
        {"false", "true", "true false", "false false"},
        {"[1]", "2", "false false", "false false"},
        {"\"\\ud83d\\ude00\"", "\"\\uff5e\"", "true false", "true false"},
    };
    for (const auto &c : cases) {
        const std::string json = "{\"a\":" + std::string(c.a) + ",\"b\":" + std::string(c.b) + "}";
        EXPECT_EQ(in_both("{{lessThan a b}} {{greaterThan a b}}", json),
                  std::string(c.handlebars) + " | " + std::string(c.sendgrid))
            << json;
    }
}

TEST(SendGrid, FormatDateReadsSmallNumbersAsSeconds) {
    const auto both = [](std::string_view date) {
        return in_both("{{formatDate d 'YYYY-MM-DD HH:mm:ss'}}", "{\"d\":" + std::string(date) + "}");
    };
    EXPECT_EQ(both("1709611629"), "1970-01-20 18:53:31 | 2024-03-05 04:07:09");
    EXPECT_EQ(both("1709611629.5"), "1970-01-20 18:53:31 | 2024-03-05 04:07:09");
    EXPECT_EQ(both("1709611629123"), "2024-03-05 04:07:09 | 2024-03-05 04:07:09");
    EXPECT_EQ(both("-1"), "1969-12-31 23:59:59 | 1969-12-31 23:59:59");
    EXPECT_EQ(both("99999999999"), "1973-03-03 09:46:39 | 5138-11-16 09:46:39");
    EXPECT_EQ(both("-99999999999"), "1966-10-31 14:13:20 | ERROR 1:3 the date is out of range");
    EXPECT_EQ(both("100000000000"), "1973-03-03 09:46:40 | 1973-03-03 09:46:40");
    // A numeric string is not a time.
    EXPECT_EQ(both("\"1709611629123\""), "2024-03-05 04:07:09 | ERROR 1:3 the date is not valid");
    EXPECT_EQ(both("\"2024\""), "1970-01-01 00:00:02 | ERROR 1:3 the date is not valid");
    EXPECT_EQ(both("\"2024-03-05T04:07:09Z\""), "2024-03-05 04:07:09 | 2024-03-05 04:07:09");
    EXPECT_EQ(both("null"), " | ");
}

TEST(Render, RendersTheDeepestNesting) {
    std::string source, close;
    for (int i = 0; i < 64; ++i) {
        source += "{{#with a}}";
        close += "{{/with}}";
    }
    EXPECT_EQ(rendered(source + "{{@root.b}}" + close, R"({"a":1,"b":2})"), "");
    std::string calls = "1";
    for (int i = 0; i < 64; ++i) calls = "(or 0 " + calls + ")";
    EXPECT_EQ(rendered("{{or 0 " + calls + "}}"), "true");
}

// The problems of a render, as "code name" joined by ", ", after its output and
// " | ".
std::string problems(std::string_view source, std::string_view json = "{}", const RenderLimits &limits = {},
                     Dialect dialect = Dialect::handlebars) {
    Template parsed;
    TemplateError template_error;
    if (!parsed.parse(std::string(source), template_error)) return "PARSE " + template_error.message;
    Data data;
    DataError data_error;
    if (!data.parse(json, data_error)) return "DATA " + data_error.message;
    std::string output;
    RenderError error;
    std::vector<Problem> found{{Problem::Code::object_output, "stale"}};
    if (!templater::render(parsed, data.root(), OutputFormat::html, dialect, limits, output, error, &found)) {
        return "ERROR " + error.message;
    }
    std::string result = output + " |";
    for (const Problem &problem : found) {
        result += problem.code == Problem::Code::missing_value ? " missing_value " : " object_output ";
        result += problem.name;
    }
    return result;
}

TEST(Problems, NoneForAGoodRender) {
    EXPECT_EQ(problems("a{{b}}{{c.d}}{{l}}{{{b}}}", R"({"b":"x","c":{"d":0},"l":[1,2]})"), "ax01,2x |");
    EXPECT_EQ(problems("{{n}}{{f}}{{s}}", R"({"n":null,"f":false,"s":""})"), "false |");
}

TEST(Problems, MissingValues) {
    EXPECT_EQ(problems("{{zz}}"), " | missing_value zz");
    EXPECT_EQ(problems("{{o.zz}}{{{o.p.q}}}", R"({"o":{"p":{}}})"), " | missing_value zz missing_value q");
    EXPECT_EQ(problems("{{o.[a b]}}", R"({"o":{}})"), " | missing_value a b");
    EXPECT_EQ(problems("{{../x}}{{@root.y}}"), " | missing_value x missing_value y");
    EXPECT_EQ(problems("{{l.[5]}}{{l.length}}", R"({"l":[1]})"), "1 | missing_value 5");
    EXPECT_EQ(problems("{{@index}}"), " | missing_value index");
    EXPECT_EQ(problems("{{#with o}}{{../..}}{{/with}}", R"({"o":{"a":1}})"), " | missing_value ..");
    EXPECT_EQ(problems("{{#each l as |x|}}{{x.a}}{{/each}}", R"({"l":[1]})"), " | missing_value a");
}

TEST(Problems, DistinctAndCapped) {
    EXPECT_EQ(problems("{{zz}}{{zz}}{{o.zz}}{{o}}{{o}}", R"({"o":{}})"), " | missing_value zz object_output o");
    RenderLimits limits;
    limits.max_problems = 2;
    EXPECT_EQ(problems("{{a}}{{b}}{{c}}{{a}}", "{}", limits), " | missing_value a missing_value b");
    limits.max_problems = 0;
    EXPECT_EQ(problems("{{a}}"), " | missing_value a");
    EXPECT_EQ(problems("{{a}}", "{}", limits), " |");
}

TEST(Problems, LongNamesAreCutAtACharacter) {
    const std::string name = std::string(127, 'a') + "\xC3\xA9" + "b";
    const std::string result = problems("{{lookup this n}}", "{\"n\":\"" + name + "\"}");
    EXPECT_EQ(result, " | missing_value " + std::string(127, 'a'));
}

TEST(Problems, ObjectOutput) {
    EXPECT_EQ(problems("{{o}}", R"({"o":{"a":1}})"), " | object_output o");
    EXPECT_EQ(problems("{{this}}", R"({"o":{"a":1}})"), " | object_output this");
    EXPECT_EQ(problems("{{l}}", R"({"l":[{"a":1},2]})"), ",2 |");
    EXPECT_EQ(problems("{{#each l}}{{this}}{{/each}}", R"({"l":[{"a":1},2]})"), "2 | object_output this");
}

TEST(Problems, InsideEach) {
    EXPECT_EQ(problems("{{#each l}}{{name}}:{{zz}};{{/each}}", R"({"l":[{"name":"a"},{"name":"b","zz":1}]})"),
              "a:;b:1; | missing_value zz");
    EXPECT_EQ(problems("{{#each o}}{{@key}}={{this.v}} {{/each}}", R"({"o":{"a":{"v":1},"b":{}}})"),
              "a=1 b=  | missing_value v");
}

TEST(Problems, InSubexpressions) {
    EXPECT_EQ(problems("{{lookup o 'zz'}}{{lookup o 1}}{{lookup o k}}", R"({"o":{"a":1}})"),
              " | missing_value zz missing_value 1 missing_value k");
    EXPECT_EQ(problems("{{lookup (lookup o 'p') 'zz'}}", R"({"o":{"p":{}}})"), " | missing_value zz");
    EXPECT_EQ(problems("{{lookup (lookup o 'zz') 'a'}}", R"({"o":{}})"), " | missing_value a");
    EXPECT_EQ(problems("{{insert (lookup o 'zz') (lookup o 'yy')}}", R"({"o":{}})"), " | missing_value yy");
    EXPECT_EQ(problems("{{insert o.zz o.yy}}", R"({"o":{}})"), " | missing_value yy");
    EXPECT_EQ(problems("{{equals zz 1}}{{length zz}}{{and zz yy}}"), "false0false |");
    EXPECT_EQ(problems("{{lookup o 'p'}}", R"({"o":{"p":{}}})"), " | object_output p");
}

TEST(Problems, ConditionsAndDefaultsMayTestMissingValues) {
    EXPECT_EQ(problems("{{#if zz}}a{{else}}b{{/if}}{{#unless zz}}c{{/unless}}"), "bc |");
    EXPECT_EQ(problems("{{#each zz}}a{{else}}b{{/each}}{{#with zz}}a{{/with}}{{#zz}}a{{/zz}}{{^zz}}c{{/zz}}"), "bc |");
    EXPECT_EQ(problems("{{#if (equals zz 1)}}a{{/if}}{{#if (lookup o 'zz')}}a{{/if}}", R"({"o":{}})"), " |");
    EXPECT_EQ(problems("{{insert zz 'default=x'}}{{insert zz 'y'}}"), "xy |");
    // Behind a condition, a missing value is a problem only where it is output.
    EXPECT_EQ(problems("{{#if a}}{{zz}}{{/if}}", R"({"a":false})"), " |");
    EXPECT_EQ(problems("{{#if a}}{{zz}}{{/if}}", R"({"a":true})"), " | missing_value zz");
    EXPECT_EQ(problems("{{#if zz}}{{else}}{{zz}}{{/if}}"), " | missing_value zz");
}

TEST(Problems, InTheSendGridDialect) {
    EXPECT_EQ(problems("{{#if o}}a{{/if}}{{o}}{{zz}}", R"({"o":{}})", {}, Dialect::sendgrid),
              " | object_output o missing_value zz");
}

TEST(Problems, NotWantedNotFound) {
    // render() without a list is the same render.
    EXPECT_EQ(rendered("{{zz}}{{o}}", R"({"o":{}})"), "");
}

// A render with the variables `a` and `b` permitted, and their values as the
// members of `variables`; the output, then " |" and the problems.
std::string with_variables(std::string_view source, std::string_view variables, std::string_view json = "{}") {
    const std::vector<std::string> names{"a", "b"};
    Template parsed;
    TemplateError template_error;
    if (!parsed.parse(std::string(source), template_error, Template::default_max_nesting,
                      std::chrono::steady_clock::time_point::max(), names)) {
        return "PARSE " + template_error.message;
    }
    Data data, supplied;
    DataError data_error;
    if (!data.parse(json, data_error) || !supplied.parse(variables, data_error)) return "DATA " + data_error.message;
    std::vector<templater::Value> values(names.size());
    for (std::size_t slot = 0; slot < names.size(); ++slot) values[slot] = supplied.root().find(names[slot]);
    std::string output;
    RenderError error;
    std::vector<Problem> found;
    if (!templater::render(parsed, data.root(), OutputFormat::html, Dialect::handlebars, {}, output, error, &found,
                           &values)) {
        return "ERROR " + error.message;
    }
    std::string result = output + " |";
    for (const Problem &problem : found) {
        result += problem.code == Problem::Code::missing_value ? " missing_value " : " object_output ";
        result += problem.name;
    }
    return result;
}

TEST(Variables, RenderAsSupplied) {
    EXPECT_EQ(with_variables("{{@a}} {{@b.c}}", R"({"a":"<x>","b":{"c":[1,2]}})"), "&lt;x&gt; 1,2 |");
    EXPECT_EQ(with_variables("{{#if @a}}y{{else}}n{{/if}}{{#each @b}}{{this}}{{/each}}", R"({"a":0,"b":[3,4]})"),
              "n34 |");
    EXPECT_EQ(with_variables("{{lookup @b 'k'}}{{length @a}}{{equals @a 'xy'}}", R"({"a":"xy","b":{"k":"v"}})"),
              "v2true |");
}

TEST(Variables, AreTheSameInEveryContext) {
    const std::string source = "{{#each l}}{{#with this}}{{@a}}{{@../a}}{{/with}}{{/each}}{{#with o}}{{@a}}{{/with}}";
    EXPECT_EQ(with_variables(source, R"({"a":"v"})", R"({"l":[{"x":1}],"o":{"y":2}})"), "vvv |");
}

TEST(Variables, ALeftOutVariableIsMissing) {
    EXPECT_EQ(with_variables("[{{@a}}][{{@b.c}}]{{#if @a}}x{{/if}}", R"({"b":{}})"),
              "[][] | missing_value a missing_value c");
    // With none supplied at all, as well.
    Template parsed;
    TemplateError template_error;
    ASSERT_TRUE(parsed.parse("[{{@a}}]", template_error, Template::default_max_nesting,
                             std::chrono::steady_clock::time_point::max(), {"a"}));
    std::string output;
    RenderError error;
    ASSERT_TRUE(templater::render(parsed, templater::Value(), OutputFormat::html, Dialect::handlebars, {}, output,
                                  error));
    EXPECT_EQ(output, "[]");
}

TEST(Variables, TheDataCannotSupplyThem) {
    EXPECT_EQ(with_variables("[{{@a}}][{{a}}][{{@root.a}}]", "{}", R"({"a":"data"})"),
              "[][data][data] | missing_value a");
    EXPECT_EQ(with_variables("[{{@a}}]", R"({"a":"var"})", R"({"a":"data","@a":"data"})"), "[var] |");
}

} // namespace
