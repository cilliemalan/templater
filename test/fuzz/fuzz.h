#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace fuzz {

// Splits the input at its first NUL. The second part is empty without one.
inline std::string_view split(std::string_view &input) {
    const std::size_t nul = input.find('\0');
    if (nul == std::string_view::npos) {
        const std::string_view first = input;
        input = {};
        return first;
    }
    const std::string_view first = input.substr(0, nul);
    input.remove_prefix(nul + 1);
    return first;
}

} // namespace fuzz
