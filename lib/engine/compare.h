#pragma once

#include "templater/value.h"

#include <optional>
#include <string_view>

namespace templater {

// JavaScript's ==, except that arrays and objects are never coerced: they equal
// only themselves.
bool loosely_equal(const Value &a, const Value &b);

// JavaScript's <, except that it is false for arrays and objects.
bool less_than(const Value &a, const Value &b);

// The order of two decimal numerals, by their exact values: negative, zero or
// positive. A numeral is an optional sign, digits with an optional decimal
// point (`5.`, `.5`), and an optional exponent (`1e-3`) of at most 2^40.
// Nothing for text that is not a numeral.
std::optional<int> decimal_order(std::string_view a, std::string_view b);

// Text in the order of its UTF-16 code units, as JavaScript and .NET order it.
bool text_less_than(std::string_view a, std::string_view b);

} // namespace templater
