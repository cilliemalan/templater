#pragma once

#include "templater/value.h"

namespace templater {

// JavaScript's ==, except that arrays and objects are never coerced: they equal
// only themselves.
bool loosely_equal(const Value &a, const Value &b);

// JavaScript's <, except that it is false for arrays and objects.
bool less_than(const Value &a, const Value &b);

} // namespace templater
