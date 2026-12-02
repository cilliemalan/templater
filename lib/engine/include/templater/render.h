#pragma once

#include "templater/template.h"
#include "templater/value.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace templater {

enum class OutputFormat : std::uint8_t {
    html, // escapes what {{ }} outputs
    text, // escapes nothing
};

// Where the language's behaviour differs between template engines, which one
// to follow. Chosen for each render: a parsed template serves every dialect.
enum class Dialect : std::uint8_t {
    handlebars, // handlebars.js
    sendgrid,   // SendGrid's dynamic templates. See docs/research/sendgrid-dialect.md
};

struct RenderLimits {
    // One step for every AST node evaluated, loop iteration and output chunk.
    // The same template and data always take the same number.
    std::uint64_t max_steps = 1'000'000;
    // In bytes. Also limits the text that helpers have produced and is in use.
    std::size_t max_output = std::size_t{10} << 20;
    // A backstop, checked now and then.
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    // The most problems to report. Those after it are left out.
    std::size_t max_problems = 100;
};

// Something about a render that is likely a mistake, though the render
// succeeds. Reported, never enforced.
struct Problem {
    enum class Code : std::uint8_t {
        missing_value, // an expression that is output resolves to nothing
        object_output, // an expression that is output resolves to an object, which prints blank
    };

    Code code = Code::missing_value;
    // The last name of the expression's path, such as `zz` of `o.zz`, or the
    // key that `lookup` looked up. At most max_problem_name bytes.
    std::string name;

    friend bool operator==(const Problem &a, const Problem &b) { return a.code == b.code && a.name == b.name; }
};

constexpr std::size_t max_problem_name = 128;

// Where and why a render failed.
struct RenderError {
    enum class Kind : std::uint8_t { helper, steps, output, deadline };

    Kind kind = Kind::helper;
    Position position; // for the limits: near what was being evaluated
    std::string message;
};

// Renders a template. On failure, returns false, sets `error` and leaves
// `output` unchanged. `output` is otherwise replaced. When `problems` is not
// null, it is replaced with the distinct problems found, in the order found;
// conditions may test missing values without a problem. `variables` are the
// values of the @ variables that the template was parsed to permit, by slot;
// one that is missing, or past the end, is missing. Null when there are none.
bool render(const Template &source, const Value &data, OutputFormat format, Dialect dialect,
            const RenderLimits &limits, std::string &output, RenderError &error,
            std::vector<Problem> *problems = nullptr, const std::vector<Value> *variables = nullptr);

} // namespace templater
