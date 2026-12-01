#pragma once

#include "templater/value.h"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

namespace templater {

// Where and why JSON is invalid.
struct DataError {
    std::size_t offset = 0; // in bytes
    std::string message;
};

// The data of one render: any JSON value.
class Data {
public:
    // The data of a render whose client sent none: an empty object.
    Data();
    ~Data();
    Data(Data &&) noexcept;
    Data &operator=(Data &&) noexcept;

    // Parses strict RFC 8259 JSON in valid UTF-8. Numbers too large for a
    // double are rejected, as RFC 8259 section 6 allows. Of duplicate keys the
    // last one wins, in the position of the first, as in JavaScript. On failure,
    // returns false, sets `error` and leaves this value unchanged.
    // The nesting depth and size are not limited here.
    bool parse(std::string_view json, DataError &error);

    // Everything it refers to is owned by this object, and invalidated by a
    // successful parse().
    const Value &root() const { return root_; }

private:
    struct Storage;
    std::unique_ptr<Storage> storage_;
    Value root_;
};

} // namespace templater
