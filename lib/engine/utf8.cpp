#include "utf8.h"

#include <algorithm>

namespace templater::utf8 {

namespace {

unsigned byte_at(std::string_view text, std::size_t at) {
    return at < text.size() ? static_cast<unsigned char>(text[at]) : 0;
}

} // namespace

std::size_t find_invalid(std::string_view text) {
    std::size_t at = 0;
    while (at < text.size()) {
        const unsigned lead = byte_at(text, at);
        if (lead < 0x80) {
            ++at;
            continue;
        }
        std::size_t length;
        unsigned low = 0x80, high = 0xBF; // of the second byte
        if (lead >= 0xC2 && lead <= 0xDF) {
            length = 2;
        } else if (lead >= 0xE0 && lead <= 0xEF) {
            length = 3;
            if (lead == 0xE0) low = 0xA0;  // overlong
            if (lead == 0xED) high = 0x9F; // surrogates
        } else if (lead >= 0xF0 && lead <= 0xF4) {
            length = 4;
            if (lead == 0xF0) low = 0x90;  // overlong
            if (lead == 0xF4) high = 0x8F; // beyond U+10FFFF
        } else {
            return at;
        }
        if (byte_at(text, at + 1) < low || byte_at(text, at + 1) > high) return at;
        for (std::size_t i = 2; i < length; ++i) {
            if ((byte_at(text, at + i) & 0xC0) != 0x80) return at;
        }
        at += length;
    }
    return std::string_view::npos;
}

std::size_t count(std::string_view text) {
    return static_cast<std::size_t>(std::count_if(
        text.begin(), text.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

std::size_t count_utf16(std::string_view text) {
    // A character beyond U+FFFF, which takes two, has four bytes.
    return count(text) + static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](char c) {
               return static_cast<unsigned char>(c) >= 0xF0;
           }));
}

std::size_t space_at(std::string_view text, std::size_t at) {
    const unsigned a = byte_at(text, at);
    if (a < 0x80) return a == ' ' || (a >= '\t' && a <= '\r') ? 1 : 0;
    const unsigned b = byte_at(text, at + 1);
    if (a == 0xC2) return b == 0xA0 ? 2 : 0; // U+00A0
    if (a < 0xE1 || a > 0xEF) return 0;
    // Also safe for a character cut short, which is not valid UTF-8.
    const unsigned c = byte_at(text, at + 2);
    if ((b & 0xC0) != 0x80 || (c & 0xC0) != 0x80) return 0;
    const unsigned code = (a & 0x0F) << 12 | (b & 0x3F) << 6 | (c & 0x3F);
    const bool space = code == 0x1680 || (code >= 0x2000 && code <= 0x200A) || code == 0x2028 ||
                       code == 0x2029 || code == 0x202F || code == 0x205F || code == 0x3000 || code == 0xFEFF;
    return space ? 3 : 0;
}

std::size_t space_before(std::string_view text, std::size_t end) {
    for (std::size_t length = 1; length <= 3 && length <= end; ++length) {
        if (space_at(text, end - length) == length) return length;
        if ((byte_at(text, end - length) & 0xC0) != 0x80) break; // the first byte of the character
    }
    return 0;
}

} // namespace templater::utf8
