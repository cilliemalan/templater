#include "templater/value.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace templater {

namespace {

// Number::toString of ECMA-262, radix 10.
void print_number(double value, std::string &out) {
    if (std::isnan(value)) {
        out += "NaN";
        return;
    }
    if (value == 0) { // also -0
        out += '0';
        return;
    }
    if (value < 0) {
        out += '-';
        value = -value;
    }
    if (std::isinf(value)) {
        out += "Infinity";
        return;
    }

    // The shortest digits that identify the number, as d[.ddd]e±xx.
    char buffer[32];
    const char *const end =
        std::to_chars(buffer, buffer + sizeof buffer, value, std::chars_format::scientific).ptr;
    const char *const e = std::find(static_cast<const char *>(buffer), end, 'e');
    std::string_view fraction;
    if (e - buffer > 2) fraction = {buffer + 2, static_cast<std::size_t>(e - buffer - 2)};
    int exponent = 0;
    std::from_chars(e + (e[1] == '+' ? 2 : 1), end, exponent);

    const int decimals = static_cast<int>(fraction.size());
    if (exponent >= 21 || exponent < -6) {
        out += buffer[0];
        if (decimals > 0) (out += '.') += fraction;
        out += exponent < 0 ? "e-" : "e+";
        out += std::to_string(std::abs(exponent));
    } else if (exponent < 0) {
        out += "0.";
        out.append(static_cast<std::size_t>(-exponent - 1), '0');
        (out += buffer[0]) += fraction;
    } else if (decimals <= exponent) {
        (out += buffer[0]) += fraction;
        out.append(static_cast<std::size_t>(exponent - decimals), '0');
    } else {
        const auto whole = static_cast<std::size_t>(exponent);
        (out += buffer[0]) += fraction.substr(0, whole);
        (out += '.') += fraction.substr(whole);
    }
}

} // namespace

Value Value::find(std::string_view key) const {
    if (kind_ != Kind::object) return {};
    const std::size_t *const end = sorted_ + size_;
    const std::size_t *const found = std::lower_bound(
        sorted_, end, key, [this](std::size_t i, std::string_view k) { return members()[i].key < k; });
    if (found == end || members()[*found].key != key) return {};
    return members()[*found].value;
}

bool Value::truthy() const {
    switch (kind_) {
    case Kind::missing:
    case Kind::null: return false;
    case Kind::boolean: return boolean_;
    case Kind::number: return number_ != 0 && !std::isnan(number_);
    case Kind::string:
    case Kind::array: return size_ != 0;
    case Kind::object: return true;
    }
    return false;
}

std::size_t Value::print(std::string &out) const {
    const auto print_scalar = [&out](const Value &value) {
        switch (value.kind_) {
        case Kind::boolean: out += value.boolean_ ? "true" : "false"; break;
        case Kind::number:
            if (value.size_ != 0) {
                out += value.text();
            } else {
                print_number(value.number_, out);
            }
            break;
        case Kind::string: out += value.text(); break;
        case Kind::missing:
        case Kind::null:
        case Kind::array:
        case Kind::object: break;
        }
    };
    if (kind_ != Kind::array) {
        print_scalar(*this);
        return 1;
    }

    // Not recursive, so that no data can overflow the stack.
    struct Open {
        const Value *begin, *next, *end;
    };
    std::vector<Open> open{{items(), items(), items() + size_}};
    std::size_t count = 1;
    while (!open.empty()) {
        Open &top = open.back();
        if (top.next == top.end) {
            open.pop_back();
            continue;
        }
        if (top.next != top.begin) out += ',';
        const Value &item = *top.next++;
        ++count;
        if (item.kind_ == Kind::array) {
            open.push_back({item.items(), item.items(), item.items() + item.size_});
        } else {
            print_scalar(item);
        }
    }
    return count;
}

} // namespace templater
