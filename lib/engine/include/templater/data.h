#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

struct yyjson_doc;
struct yyjson_val;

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

    // Parses strict RFC 8259 JSON in valid UTF-8. Numbers too large for a
    // double are rejected, as RFC 8259 section 6 allows. On failure, returns
    // false, sets `error` and leaves this value unchanged.
    // The nesting depth and size are not limited here.
    bool parse(std::string_view json, DataError &error);

    // Owned by this object, and invalidated by a successful parse().
    yyjson_val *root() const;

private:
    struct Free {
        void operator()(yyjson_doc *doc) const;
    };
    std::unique_ptr<yyjson_doc, Free> doc_;
};

} // namespace templater
