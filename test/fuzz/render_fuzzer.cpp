// Renders a template with data: the input is the template, a NUL, and JSON.
// Without the NUL, or if the JSON is invalid, the data is {}. The @ variables
// @v and @w are permitted: @v is the data as well, and @w is left out. The
// limits are small, and there is no deadline, so that every run is
// deterministic.

#include "fuzz.h"
#include "templater/data.h"
#include "templater/render.h"
#include "templater/template.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *bytes, std::size_t size) {
    std::string_view input(reinterpret_cast<const char *>(bytes), size);
    const std::string_view source = fuzz::split(input);

    templater::Template parsed;
    templater::TemplateError template_error;
    static const std::vector<std::string> names = {"v", "w"};
    if (!parsed.parse(std::string(source), template_error, templater::Template::default_max_nesting,
                      std::chrono::steady_clock::time_point::max(), names)) {
        return 0;
    }
    templater::Data data;
    templater::DataError data_error;
    if (!input.empty()) data.parse(input, data_error);
    const std::vector<templater::Value> variables = {data.root(), templater::Value()};

    templater::RenderLimits limits;
    limits.max_steps = 20'000;
    limits.max_output = 1 << 16;
    limits.max_problems = 8;
    for (const templater::Dialect dialect : {templater::Dialect::handlebars, templater::Dialect::sendgrid}) {
        std::string outputs[2];
        bool rendered[2];
        for (const templater::OutputFormat format : {templater::OutputFormat::html, templater::OutputFormat::text}) {
            const auto i = static_cast<std::size_t>(format);
            std::string &output = outputs[i];
            templater::RenderError error;
            // Problems for html only, so that text renders without looking for them.
            std::vector<templater::Problem> problems;
            const bool html = format == templater::OutputFormat::html;
            rendered[i] = templater::render(parsed, data.root(), format, dialect, limits, output, error,
                                            html ? &problems : nullptr, &variables);
            if (rendered[i] ? output.size() > limits.max_output : !output.empty()) __builtin_trap();
            if (problems.size() > limits.max_problems) __builtin_trap();
            for (const templater::Problem &problem : problems) {
                if (problem.name.size() > templater::max_problem_name) __builtin_trap();
            }
        }
        // Escaping never removes anything, and never fails what would succeed.
        if (rendered[0] && (!rendered[1] || outputs[0].size() < outputs[1].size())) __builtin_trap();
    }
    return 0;
}
