// Parses arbitrary bytes as a template, at the default nesting limit and a
// small one.

#include "templater/template.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *bytes, std::size_t size) {
    const std::string source(reinterpret_cast<const char *>(bytes), size);
    for (const std::size_t nesting : {templater::Template::default_max_nesting, std::size_t{2}}) {
        templater::Template parsed;
        templater::TemplateError error;
        if (!parsed.parse(source, error, nesting)) {
            if (error.message.empty() || error.position.line == 0 || error.position.column == 0) __builtin_trap();
        }
    }
    return 0;
}
