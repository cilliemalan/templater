#pragma once

#include "templater/template.h"
#include "templater/value.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace templater {

enum class OutputFormat : std::uint8_t {
    html, // escapes what {{ }} outputs
    text, // escapes nothing
};

struct RenderLimits {
    // One step for every AST node evaluated, loop iteration and output chunk.
    // The same template and data always take the same number.
    std::uint64_t max_steps = 1'000'000;
    // In bytes. Also limits the text that helpers have produced and is in use.
    std::size_t max_output = std::size_t{10} << 20;
    // A backstop, checked now and then.
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
};

// Where and why a render failed.
struct RenderError {
    enum class Kind : std::uint8_t { helper, steps, output, deadline };

    Kind kind = Kind::helper;
    Position position; // for the limits: near what was being evaluated
    std::string message;
};

// Renders a template. On failure, returns false, sets `error` and leaves
// `output` unchanged. `output` is otherwise replaced.
bool render(const Template &source, const Value &data, OutputFormat format, const RenderLimits &limits,
            std::string &output, RenderError &error);

} // namespace templater
