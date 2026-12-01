#include "compare.h"

#include "utf8.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>
#include <system_error>

namespace templater {

namespace {

constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr double infinity = std::numeric_limits<double>::infinity();

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// The digits of a number in base 2, 8 or 16, rounded as JavaScript does.
double radix_number(std::string_view digits, int bits) {
    if (digits.empty()) return nan;
    std::uint64_t leading = 0;
    int exponent = 0;
    bool rest = false; // a bit beyond the leading ones is set
    for (const char c : digits) {
        int digit;
        if (is_digit(c)) {
            digit = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            digit = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            digit = c - 'A' + 10;
        } else {
            return nan;
        }
        if (digit >> bits != 0) return nan;
        for (int i = bits - 1; i >= 0; --i) {
            const bool bit = (digit >> i & 1) != 0;
            if (leading >> 63 == 0) {
                leading = leading << 1 | (bit ? 1 : 0);
            } else {
                rest = rest || bit;
                exponent = std::min(exponent + 1, 5000); // already infinite
            }
        }
    }
    return std::ldexp(static_cast<double>(leading | (rest ? 1 : 0)), exponent);
}

// StringToNumber of ECMA-262.
double string_to_number(std::string_view text) {
    while (const std::size_t n = utf8::space_at(text, 0)) text.remove_prefix(n);
    while (const std::size_t n = utf8::space_before(text, text.size())) text.remove_suffix(n);
    if (text.empty()) return 0;
    if (text.size() > 2 && text[0] == '0') {
        switch (text[1]) {
        case 'x':
        case 'X': return radix_number(text.substr(2), 4);
        case 'o':
        case 'O': return radix_number(text.substr(2), 3);
        case 'b':
        case 'B': return radix_number(text.substr(2), 1);
        default: break;
        }
    }

    const bool negative = text[0] == '-';
    if (negative || text[0] == '+') text.remove_prefix(1);
    const double sign = negative ? -1 : 1;
    if (text == "Infinity") return sign * infinity;

    // Check the grammar, and find the decimal exponent of the first digit that
    // is not 0, to tell too large from too small.
    std::size_t at = 0, digits = 0;
    std::int64_t magnitude = 0;
    bool significant = false;
    for (; at < text.size() && is_digit(text[at]); ++at, ++digits) {
        significant = significant || text[at] != '0';
        if (significant) ++magnitude;
    }
    if (at < text.size() && text[at] == '.') {
        for (++at; at < text.size() && is_digit(text[at]); ++at, ++digits) {
            significant = significant || text[at] != '0';
            if (!significant) --magnitude;
        }
    }
    if (digits == 0) return nan;
    if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
        ++at;
        const bool small = at < text.size() && text[at] == '-';
        if (at < text.size() && (small || text[at] == '+')) ++at;
        if (at == text.size()) return nan;
        std::int64_t exponent = 0;
        for (; at < text.size() && is_digit(text[at]); ++at) {
            exponent = std::min<std::int64_t>(exponent * 10 + (text[at] - '0'), std::int64_t{1} << 40);
        }
        magnitude += small ? -exponent : exponent;
    }
    if (at != text.size()) return nan;
    if (!significant) return sign * 0.0;

    double value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc()) value = magnitude > 0 ? infinity : 0;
    return sign * value;
}

double to_number(const Value &value) {
    switch (value.kind()) {
    case Value::Kind::null: return 0;
    case Value::Kind::boolean: return value.as_boolean() ? 1 : 0;
    case Value::Kind::number: return value.as_number();
    case Value::Kind::string: return string_to_number(value.as_string());
    case Value::Kind::missing:
    case Value::Kind::array:
    case Value::Kind::object: break;
    }
    return nan;
}

// In the order of UTF-16 code units, which is the order of bytes except that
// characters beyond U+FFFF come before U+E000 to U+FFFF.
bool string_less_than(std::string_view a, std::string_view b) {
    const auto found = std::mismatch(a.begin(), a.begin() + static_cast<std::ptrdiff_t>(std::min(a.size(), b.size())),
                                     b.begin());
    if (found.first == a.end() || found.second == b.end()) return a.size() < b.size();
    const unsigned x = static_cast<unsigned char>(*found.first);
    const unsigned y = static_cast<unsigned char>(*found.second);
    if (x >= 0xEE && y >= 0xEE && (x >= 0xF0) != (y >= 0xF0)) return x > y;
    return x < y;
}

bool is_empty(const Value &value) {
    return value.kind() == Value::Kind::missing || value.kind() == Value::Kind::null;
}

bool is_structure(const Value &value) {
    return value.kind() == Value::Kind::array || value.kind() == Value::Kind::object;
}

} // namespace

bool loosely_equal(const Value &a, const Value &b) {
    if (is_empty(a) || is_empty(b)) return is_empty(a) && is_empty(b);
    if (is_structure(a) || is_structure(b)) {
        if (a.kind() != b.kind()) return false;
        return a.kind() == Value::Kind::array ? a.items() == b.items() : a.members() == b.members();
    }
    if (a.kind() == Value::Kind::string && b.kind() == Value::Kind::string) return a.as_string() == b.as_string();
    return to_number(a) == to_number(b);
}

bool less_than(const Value &a, const Value &b) {
    if (a.kind() == Value::Kind::string && b.kind() == Value::Kind::string) {
        return string_less_than(a.as_string(), b.as_string());
    }
    return to_number(a) < to_number(b);
}

} // namespace templater
