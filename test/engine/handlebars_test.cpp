// Runs the cases imported from handlebars.js: see test/handlebars/import.js.

#include "templater/data.h"
#include "templater/render.h"
#include "templater/template.h"

#include <gtest/gtest.h>
#include <yyjson.h>

#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <string_view>

namespace {

// Imported cases where we mean to differ. `expected` is what we do instead:
// the output, or the error with "PARSE " or "ERROR " before it.
struct Difference {
    std::string_view name, expected, reason;
};

constexpr Difference differences[] = {
    {"regressions / Regressions / GH-731: zero context rendering", "",
     "0 and \"\" are falsy for sections and `with` too, as everywhere else"},
    {"security / security issues / GH-1558: Prevent explicit call of helperMissing-helpers / without the option "
     "\"allowExplicitCallOfHelperMissing\" / should throw an exception when calling  \"{{helperMissing}}\" ",
     "", "a bare name is data, and helperMissing is no helper of ours"},
    {"security / security issues / GH-1558: Prevent explicit call of helperMissing-helpers / without the option "
     "\"allowExplicitCallOfHelperMissing\" / should throw an exception when calling  "
     "\"{{#helperMissing}}{{/helperMissing}}\" ",
     "", "a bare name is data, and helperMissing is no helper of ours"},
};

// Every other deliberate difference, with what handlebars.js 4.7.8 does.
struct Known {
    std::string_view source, json, handlebars, ours, reason;
};

constexpr Known known[] = {
    // Handlebars looks at the wrong branch for these, so we treat them as it
    // treats a plain `else`.
    {"a\n{{#if a}}{{else if b}}{{else}}\n{{/if}}\n", "{}", "a\n\n\n", "a\n\n",
     "whether the tag of an `else if` stands alone on its line is judged by the wrong branch"},
    {"x{{^a}}\n {{else}}\n {{a}}x{{/a}}y\n", R"({"a":"A"})", "x\n xy\n", "x xy\n",
     "whether the `else` of {{^x}} stands alone on its line is judged by the wrong branch"},
    {"{{^a}} b {{~else}} c {{/a}}", "{}", " b ", " b", "the ~ of the `else` of {{^x}} strips the wrong branch"},
    {"{{^a}} b {{else~}} c {{/a}}", R"({"a":1})", " c ", "c ", "the ~ of the `else` of {{^x}} strips the wrong branch"},
    {"{{{a}}}}", R"({"a":1})", "PARSE", "1}",
     "the lexer of Handlebars reads }}}} as the end of a raw block, which we do not support"},
    {"{{#with a}}y{{else}}n{{/with}}", R"({"a":0})", "y", "n", "0 is falsy everywhere"},
    {"{{#a}}y{{else}}n{{/a}}", R"({"a":0})", "y", "n", "0 is falsy everywhere"},
    {"{{#a}}y{{else}}n{{/a}}", R"({"a":""})", "y", "n", "\"\" is falsy everywhere"},
    {"{{s.[0]}}{{lookup s 1}}", R"({"s":"abc"})", "ab", "",
     "strings have no indexes: JavaScript counts UTF-16 code units, which would split characters"},
    {"{{o}}|{{l}}", R"({"o":{"a":1},"l":[1,{"a":1}]})", "[object Object]|1,[object Object]", "|1,",
     "objects print blank: [object Object] is never what a template means"},
    {"{{#each l}}{{#if true}}{{#with this}}y{{else}}n{{/with}}{{/if}}{{/each}}", R"({"l":[null]})", "y", "n",
     "a null context stays null in nested blocks, where Handlebars replaces it with {}"},
    {"{{lookup o n}}|{{lookup o x}}|{{lookup o l}}|{{lookup o p}}",
     R"({"o":{"null":1,"undefined":2,"1,2":3,"[object Object]":4},"n":null,"l":[1,2],"p":{}})", "1|2|3|4", "|||",
     "lookup finds nothing for a key that is null, missing, an array or an object, rather than converting it to "
     "a string"},
};

std::string outcome(const std::string &source, std::string_view json) {
    templater::Template parsed;
    templater::TemplateError template_error;
    if (!parsed.parse(source, template_error)) return "PARSE " + template_error.message;
    templater::Data data;
    templater::DataError data_error;
    if (!data.parse(json, data_error)) return "DATA " + data_error.message;
    std::string output;
    templater::RenderError error;
    if (templater::render(parsed, data.root(), templater::OutputFormat::html, templater::Dialect::handlebars, {}, output, error)) return output;
    return "ERROR " + error.message;
}

bool is_error(std::string_view result) { return result.substr(0, 6) == "PARSE " || result.substr(0, 6) == "ERROR "; }

struct Free {
    void operator()(yyjson_doc *document) const { yyjson_doc_free(document); }
    void operator()(char *text) const { std::free(text); }
};

std::string_view field(yyjson_val *object, const char *name) {
    yyjson_val *const value = yyjson_obj_get(object, name);
    return value ? std::string_view(yyjson_get_str(value), yyjson_get_len(value)) : std::string_view();
}

TEST(Handlebars, Specification) {
    yyjson_read_err read_error{};
    const std::unique_ptr<yyjson_doc, Free> document(
        yyjson_read_file(TEMPLATER_HANDLEBARS_SPEC, 0, nullptr, &read_error));
    ASSERT_TRUE(document) << read_error.msg;

    std::map<std::string_view, const Difference *> unused;
    for (const Difference &difference : differences) {
        EXPECT_TRUE(unused.emplace(difference.name, &difference).second) << difference.name;
    }
    std::size_t i, count;
    yyjson_val *json;
    yyjson_arr_foreach(yyjson_doc_get_root(document.get()), i, count, json) {
        const std::string_view name = field(json, "name");
        const std::string source(field(json, "template"));
        std::size_t size = 0;
        const std::unique_ptr<char, Free> data(yyjson_val_write(yyjson_obj_get(json, "data"), 0, &size));
        ASSERT_TRUE(data);
        const std::string actual = outcome(source, {data.get(), size});
        const bool error = yyjson_obj_get(json, "error") != nullptr;
        const bool same = error ? is_error(actual) : actual == field(json, "output");

        const auto found = unused.find(name);
        if (found != unused.end()) {
            EXPECT_EQ(actual, found->second->expected) << name << "\n" << source;
            EXPECT_FALSE(same) << name << " is listed as a difference, but there is none";
            unused.erase(found);
            continue;
        }
        EXPECT_TRUE(same) << name << "\n  template: " << source << "\n  data: " << data.get()
                          << "\n  expected: " << (error ? "an error" : field(json, "output"))
                          << "\n  actual: " << actual;
    }
    EXPECT_GT(count, 200u);
    for (const auto &entry : unused) ADD_FAILURE() << "there is no case " << entry.first;
}

TEST(Handlebars, KnownDifferences) {
    for (const Known &difference : known) {
        const std::string actual = outcome(std::string(difference.source), difference.json);
        EXPECT_EQ(actual, difference.ours) << difference.source;
        if (difference.handlebars == "PARSE") {
            EXPECT_FALSE(is_error(actual)) << difference.source;
        } else {
            EXPECT_NE(actual, difference.handlebars) << difference.source;
        }
    }
}

} // namespace
