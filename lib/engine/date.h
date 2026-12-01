#pragma once

#include "templater/value.h"

#include <string>
#include <string_view>

namespace templater {

// Appends a date in a format, as the helper formatDate does. Dates are from the
// year 0 to 9999, also in the zone that they are printed in. Nothing for a date
// that is missing, null or "". Returns null, or else why it failed.
const char *format_date(const Value &date, const Value &format, const Value &offset, std::string &out);

} // namespace templater
