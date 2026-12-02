// Renders a template with data: the input is the template, a NUL, and JSON.
// Without the NUL, or if the JSON is invalid, the data is {}. The limits are
// small, and there is no deadline, so that every run is deterministic.

#include "fuzz.h"
#include "templater/data.h"
#include "templater/render.h"
#include "templater/template.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *bytes, std::size_t size) {
    std::string_view input(reinterpret_cast<const char *>(bytes), size);
    const std::string_view source = fuzz::split(input);

    templater::Template parsed;
    templater::TemplateError template_error;
    if (!parsed.parse(std::string(source), template_error)) return 0;
    templater::Data data;
    templater::DataError data_error;
    if (!input.empty()) data.parse(input, data_error);

    templater::RenderLimits limits;
    limits.max_steps = 20'000;
    limits.max_output = 1 << 16;
    for (const templater::Dialect dialect : {templater::Dialect::handlebars, templater::Dialect::sendgrid}) {
        std::string outputs[2];
        bool rendered[2];
        for (const templater::OutputFormat format : {templater::OutputFormat::html, templater::OutputFormat::text}) {
            const auto i = static_cast<std::size_t>(format);
            std::string &output = outputs[i];
            templater::RenderError error;
            rendered[i] = templater::render(parsed, data.root(), format, dialect, limits, output, error);
            if (rendered[i] ? output.size() > limits.max_output : !output.empty()) __builtin_trap();
        }
        // Escaping never removes anything, and never fails what would succeed.
        if (rendered[0] && (!rendered[1] || outputs[0].size() < outputs[1].size())) __builtin_trap();
    }
    return 0;
}
