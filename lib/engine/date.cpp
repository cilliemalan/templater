#include "date.h"

#include "utf8.h"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace templater {

namespace {

constexpr std::int64_t ms_per_minute = 60'000;
constexpr std::int64_t ms_per_day = 86'400'000;
constexpr std::int64_t min_time = -62'167'219'200'000; // 0000-01-01T00:00:00.000Z
constexpr std::int64_t max_time = 253'402'300'799'999; // 9999-12-31T23:59:59.999Z
// In the sendgrid dialect, smaller Unix times are seconds.
constexpr double first_milliseconds = 100'000'000'000;

constexpr std::string_view months[] = {"January", "February", "March",     "April",   "May",      "June",
                                       "July",    "August",   "September", "October", "November", "December"};
constexpr std::string_view weekdays[] = {"Sunday",   "Monday", "Tuesday", "Wednesday",
                                         "Thursday", "Friday", "Saturday"};

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// The proleptic Gregorian calendar, with years that begin in March and eras of
// 400 years. Days count from 1970-01-01.
std::int64_t days_from_civil(int year, int month, int day) {
    if (month <= 2) --year;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const int year_of_era = year - era * 400;
    const int day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const int day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return std::int64_t{era} * 146'097 + day_of_era - 719'468;
}

struct Civil {
    int year, month, day;
};

Civil civil_from_days(std::int64_t days) {
    days += 719'468;
    const std::int64_t era = (days >= 0 ? days : days - 146'096) / 146'097;
    const int day_of_era = static_cast<int>(days - era * 146'097);
    const int year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36'524 - day_of_era / 146'096) / 365;
    const int day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    const int shifted = (5 * day_of_year + 2) / 153;
    const int month = shifted < 10 ? shifted + 3 : shifted - 9;
    return {static_cast<int>(era * 400) + year_of_era + (month <= 2 ? 1 : 0), month,
            day_of_year - (153 * shifted + 2) / 5 + 1};
}

int days_in_month(int year, int month) {
    if (month == 2) return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0) ? 29 : 28;
    return month == 4 || month == 6 || month == 9 || month == 11 ? 30 : 31;
}

struct Reader {
    std::string_view text;

    bool skip(char c) {
        if (text.empty() || text[0] != c) return false;
        text.remove_prefix(1);
        return true;
    }

    bool digits(std::size_t count, int &value) {
        if (text.size() < count) return false;
        value = 0;
        for (std::size_t i = 0; i < count; ++i) {
            if (!is_digit(text[i])) return false;
            value = value * 10 + (text[i] - '0');
        }
        text.remove_prefix(count);
        return true;
    }

    // Z, +hhmm or +hh:mm, or also +hh. In minutes.
    bool offset(int &minutes, bool short_form) {
        minutes = 0;
        if (skip('Z')) return true;
        const bool negative = skip('-');
        if (!negative && !skip('+')) return false;
        int hour = 0, minute = 0;
        if (!digits(2, hour)) return false;
        if (!(short_form && text.empty())) {
            skip(':');
            if (!digits(2, minute)) return false;
        }
        if (hour > 23 || minute > 59) return false;
        minutes = (hour * 60 + minute) * (negative ? -1 : 1);
        return true;
    }
};

// Epoch milliseconds from YYYY-MM[-DD[(T| )hh:mm[:ss[.fraction]][offset]]].
bool parse_iso(std::string_view text, std::int64_t &time) {
    Reader in{text};
    int year, month, day = 1, hour = 0, minute = 0, second = 0, ms = 0, offset = 0;
    if (!in.digits(4, year) || !in.skip('-') || !in.digits(2, month)) return false;
    if (in.skip('-')) {
        if (!in.digits(2, day)) return false;
        if (in.skip('T') || in.skip(' ')) {
            if (!in.digits(2, hour) || !in.skip(':') || !in.digits(2, minute)) return false;
            bool fraction = false; // any at all
            if (in.skip(':')) {
                if (!in.digits(2, second)) return false;
                if (in.skip('.') || in.skip(',')) {
                    int unit = 100, digit;
                    if (in.text.empty() || !is_digit(in.text[0])) return false;
                    while (in.digits(1, digit)) {
                        ms += digit * unit;
                        unit /= 10;
                        fraction = fraction || digit != 0;
                    }
                }
            }
            if (!in.text.empty() && !in.offset(offset, true)) return false;
            // 24:00 is the end of the day.
            if (hour > 23 && (hour != 24 || minute != 0 || second != 0 || fraction)) return false;
            if (minute > 59 || second > 59) return false;
        }
    }
    if (!in.text.empty() || month < 1 || month > 12 || day < 1 || day > days_in_month(year, month)) return false;
    time = days_from_civil(year, month, day) * ms_per_day + ((hour * 60 + minute - offset) * ms_per_minute) +
           second * 1000 + ms;
    return true;
}

bool from_number(double number, std::int64_t &time) {
    number = std::floor(number);
    // With room for an offset. Also false for NaN.
    if (!(std::abs(number) <= 1e15)) return false;
    time = static_cast<std::int64_t>(number);
    return true;
}

bool parse_date(const Value &date, Dialect dialect, std::int64_t &time) {
    const bool sendgrid = dialect == Dialect::sendgrid;
    if (date.kind() == Value::Kind::number) {
        const double number = date.as_number();
        if (sendgrid && std::abs(number) < first_milliseconds) return from_number(number * 1000, time);
        return from_number(number, time);
    }
    if (date.kind() != Value::Kind::string) return false;
    std::string_view text = date.as_string();
    if (sendgrid) return parse_iso(text, time);
    while (const std::size_t n = utf8::space_at(text, 0)) text.remove_prefix(n);
    while (const std::size_t n = utf8::space_before(text, text.size())) text.remove_suffix(n);

    // [-+]digits[.digits]
    const std::size_t sign = !text.empty() && (text[0] == '-' || text[0] == '+') ? 1 : 0;
    std::size_t at = sign;
    while (at < text.size() && is_digit(text[at])) ++at;
    bool numeric = at > sign;
    if (numeric && at + 1 < text.size() && text[at] == '.') {
        const std::size_t point = at++;
        while (at < text.size() && is_digit(text[at])) ++at;
        numeric = at > point + 1;
    }
    if (!numeric || at != text.size()) return parse_iso(text, time);
    if (text[0] == '+') text.remove_prefix(1);
    double number = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number, std::chars_format::fixed);
    return parsed.ec == std::errc() && from_number(number, time);
}

void print_padded(int value, int width, std::string &out) {
    char buffer[8];
    for (int i = width; i-- > 0; value /= 10) buffer[i] = static_cast<char>('0' + value % 10);
    out.append(buffer, static_cast<std::size_t>(width));
}

void print_number(int value, std::size_t width, std::string &out) {
    print_padded(value, width == 2 || value > 9 ? 2 : 1, out);
}

} // namespace

const char *format_date(const Value &date, const Value &format, const Value &offset, Dialect dialect,
                        std::string &out) {
    const auto absent = [](const Value &value) {
        return value.kind() == Value::Kind::missing || value.kind() == Value::Kind::null ||
               (value.kind() == Value::Kind::string && value.size() == 0);
    };
    if (absent(date)) return nullptr;
    std::int64_t time = 0;
    if (!parse_date(date, dialect, time)) return "the date is not valid";
    int minutes = 0;
    if (!absent(offset)) {
        if (offset.kind() != Value::Kind::string) return "the offset is not valid";
        Reader in{offset.as_string()};
        if (!in.offset(minutes, false) || !in.text.empty()) return "the offset is not valid";
    }
    if (format.kind() != Value::Kind::string) return "the date format is not a string";
    time += minutes * ms_per_minute;
    if (time < min_time || time > max_time) return "the date is out of range";

    std::int64_t days = time / ms_per_day;
    if (time % ms_per_day < 0) --days;
    const int second_of_day = static_cast<int>((time - days * ms_per_day) / 1000);
    const Civil civil = civil_from_days(days);
    const int hour = second_of_day / 3600;
    const int minute = second_of_day / 60 % 60;
    const int hour12 = hour % 12 == 0 ? 12 : hour % 12;
    const std::string_view month = months[civil.month - 1];
    const std::string_view weekday = weekdays[((days + 4) % 7 + 7) % 7]; // day 0 was a Thursday

    const std::string_view text = format.as_string();
    std::size_t close = 0; // the next ] from `at`, when looked for
    for (std::size_t at = 0; at < text.size();) {
        const char c = text[at];
        if (c == '[') {
            if (close <= at) close = text.find(']', at);
            if (close != std::string_view::npos) {
                out += text.substr(at + 1, close - at - 1);
                at = close + 1;
                continue;
            }
        }
        // As many of the letter as there are, up to the longest token.
        const std::size_t longest = c == 'Y' || c == 'M' || c == 'd' ? 4 : 2;
        std::size_t length = 1;
        while (length < longest && at + length < text.size() && text[at + length] == c) ++length;
        switch (c) {
        case 'Y':
            if (length == 3) length = 2;
            if (length == 4) {
                print_padded(civil.year, 4, out);
            } else if (length == 2) {
                print_padded(civil.year % 100, 2, out);
            } else {
                out += c;
            }
            break;
        case 'M':
            if (length <= 2) {
                print_number(civil.month, length, out);
            } else {
                out += length == 3 ? month.substr(0, 3) : month;
            }
            break;
        case 'd':
            if (length <= 2) {
                out.append(length, c);
            } else {
                out += length == 3 ? weekday.substr(0, 3) : weekday;
            }
            break;
        case 'D': print_number(civil.day, length, out); break;
        case 'h': print_number(hour12, length, out); break;
        case 'H': print_number(hour, length, out); break;
        case 'm': print_number(minute, length, out); break;
        case 's': print_number(second_of_day % 60, length, out); break;
        case 'A':
            length = 1;
            out += hour < 12 ? "AM" : "PM";
            break;
        case 'Z':
            out += minutes < 0 ? '-' : '+';
            print_padded(std::abs(minutes) / 60, 2, out);
            if (length == 1) out += ':';
            print_padded(std::abs(minutes) % 60, 2, out);
            break;
        default:
            length = 1;
            out += c;
            break;
        }
        at += length;
    }
    return nullptr;
}

} // namespace templater
