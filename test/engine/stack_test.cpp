// Measures the stack that parsing and rendering use for each level of nesting,
// which the configuration relies on to keep deep templates from overflowing
// the main thread's stack.

#include "templater/data.h"
#include "templater/render.h"
#include "templater/template.h"

#include <gtest/gtest.h>

#include <pthread.h>

#include <cstddef>
#include <string>
#include <vector>

namespace {

using templater::Template;

constexpr std::size_t kDeep = 256;

std::string repeated(const std::string &text, std::size_t count) {
    std::string result;
    for (std::size_t i = 0; i < count; ++i) result += text;
    return result;
}

struct Job {
    std::string source;
    std::size_t max_nesting = kDeep;
    bool parsed = false;
    bool rendered = false;
};

void *run(void *argument) {
    Job &job = *static_cast<Job *>(argument);
    Template parsed;
    templater::TemplateError error;
    job.parsed = parsed.parse(job.source, error, job.max_nesting);
    if (!job.parsed) return nullptr;
    templater::Data data;
    templater::DataError data_error;
    if (!data.parse(R"({"a":{"a":1},"l":[1]})", data_error)) return nullptr;
    std::string output;
    templater::RenderError render_error;
    job.rendered = templater::render(parsed, data.root(), templater::OutputFormat::html, templater::Dialect::handlebars, templater::RenderLimits{},
                                     output, render_error);
    return nullptr;
}

// The bytes of stack a parse and render of `source` touch, measured on a
// thread whose painted stack is far larger than needed.
std::size_t stack_used(const std::string &source) {
    constexpr std::size_t size = std::size_t{16} << 20;
    constexpr unsigned char paint = 0xA5;
    std::vector<unsigned char> stack(size, paint);
    Job job{source};
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstack(&attributes, stack.data(), size);
    pthread_t thread;
    EXPECT_EQ(pthread_create(&thread, &attributes, run, &job), 0);
    pthread_join(thread, nullptr);
    pthread_attr_destroy(&attributes);
    EXPECT_TRUE(job.parsed && job.rendered) << source.substr(0, 60);
    std::size_t untouched = 0;
    while (untouched < size && stack[untouched] == paint) ++untouched;
    return size - untouched;
}

struct Nesting {
    const char *name;
    std::string open, close;
};

TEST(Stack, EachLevelOfNestingFitsItsAllowance) {
    // Every block that renders its body, and subexpressions, nested as deep as
    // allowed. Each must enter every level, or the measurement means nothing.
    const std::vector<Nesting> cases = {
        {"with", "{{#with @root}}", "{{/with}}"},
        {"each", "{{#each @root.l}}", "{{/each}}"},
        {"if", "{{#if 1}}", "{{/if}}"},
        {"unless", "{{#unless 0}}", "{{/unless}}"},
        {"section", "{{#@root.l}}", "{{/@root.l}}"},
        {"inverted", "{{^@root.x}}", "{{/@root.x}}"},
        {"helper block", "{{#equals 1 1}}", "{{/equals}}"},
        {"subexpression argument", "{{#if (or 0 (and 1 1))}}", "{{/if}}"},
        {"else if", "{{#if 0}}{{else if 1}}", "{{/if}}"},
        {"else each", "{{#each @root.x}}{{else each @root.l}}", "{{/each}}"},
        {"with subexpression", "{{#with (lookup @root 'a')}}{{#with @root}}", "{{/with}}{{/with}}"},
    };
    for (const Nesting &nesting : cases) {
        const std::size_t shallow = stack_used(nesting.open + "x" + nesting.close);
        const std::size_t levels = kDeep / 2;
        const std::size_t deep = stack_used(repeated(nesting.open, levels) + "x" + repeated(nesting.close, levels));
        const std::size_t per_level = deep > shallow ? (deep - shallow) / (levels - 1) : 0;
        EXPECT_LT(per_level, Template::stack_per_nesting_level) << nesting.name;
    }
    // Subexpressions alone.
    const std::size_t shallow = stack_used("{{or 0 1}}");
    const std::size_t deep = stack_used("{{or 0 " + repeated("(or 0 ", kDeep - 1) + "1" + repeated(")", kDeep - 1) + "}}");
    EXPECT_LT((deep - shallow) / (kDeep - 1), Template::stack_per_nesting_level);
}

} // namespace
