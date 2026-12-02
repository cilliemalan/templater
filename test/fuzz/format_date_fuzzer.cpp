// Runs formatDate on a date, a format and an offset: the input is the three,
// separated by NULs. A date that begins with "#" is the number after it.

#include "fuzz.h"
#include "templater/render.h"
#include "templater/template.h"
#include "templater/value.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace {

const templater::Template &formatting() {
    static const templater::Template parsed = [] {
        templater::Template result;
        templater::TemplateError error;
        if (!result.parse("{{formatDate d f o}}", error)) std::abort();
        return result;
    }();
    return parsed;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *bytes, std::size_t size) {
    std::string_view input(reinterpret_cast<const char *>(bytes), size);
    const std::string_view date = fuzz::split(input);
    const std::string_view format = fuzz::split(input);
    const std::string_view offset = input;

    templater::Value date_value = templater::Value::string(date);
    std::string number; // NUL-terminated, for strtod
    if (!date.empty() && date[0] == '#') {
        number.assign(date.substr(1));
        date_value = templater::Value::number(std::strtod(number.c_str(), nullptr));
    }
    // The keys in order, as an object requires.
    const templater::Member members[] = {
        {"d", date_value},
        {"f", templater::Value::string(format)},
        {"o", offset.empty() ? templater::Value() : templater::Value::string(offset)},
    };
    const std::size_t sorted[] = {0, 1, 2};
    const templater::Value data = templater::Value::object(members, sorted, 3);

    for (const templater::Dialect dialect : {templater::Dialect::handlebars, templater::Dialect::sendgrid}) {
        std::string output;
        templater::RenderError error;
        if (!templater::render(formatting(), data, templater::OutputFormat::text, dialect, {}, output, error)) {
            if (error.kind != templater::RenderError::Kind::helper) __builtin_trap();
        }
    }
    return 0;
}
