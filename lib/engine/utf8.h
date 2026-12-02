#pragma once

#include <cstddef>
#include <string_view>

namespace templater::utf8 {

// The offset of the first byte that is not part of valid UTF-8, or npos.
std::size_t find_invalid(std::string_view text);

// The number of code points in valid UTF-8.
std::size_t count(std::string_view text);

// The number of UTF-16 code units in valid UTF-8.
std::size_t count_utf16(std::string_view text);

// The number of bytes in the whitespace character (as JavaScript's \s) that
// begins at `at`, which may be the end. 0 if there is none. Never more than
// there are, even in text that is not valid UTF-8.
std::size_t space_at(std::string_view text, std::size_t at);

// The same for the character that ends just before `end`.
std::size_t space_before(std::string_view text, std::size_t end);

} // namespace templater::utf8
