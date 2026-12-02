#pragma once

#include "templater/render.h"
#include "templater/value.h"

#include <string>
#include <string_view>

namespace templater {

// Appends a date in a format, as the helper formatDate does. Dates are from the
// year 0 to 9999, also in the zone that they are printed in. Nothing for a date
// that is missing, null or "". Returns null, or else why it failed.
//
// A number is milliseconds since 1970, as is a numeric string. In the sendgrid
// dialect, a number whose magnitude is below 100,000,000,000 is seconds
// instead, and a numeric string is not a time.
const char *format_date(const Value &date, const Value &format, const Value &offset, Dialect dialect,
                        std::string &out);

} // namespace templater
