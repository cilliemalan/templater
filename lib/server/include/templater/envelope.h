#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace templater {

// The members of a render request's body that we use, each as the JSON text
// that was sent (a string with its quotes, for example). Absent when not sent.
// Of a member sent more than once, the last counts, as in JavaScript.
struct Envelope {
    std::optional<std::string_view> hash;
    std::optional<std::string_view> template_;
    std::optional<std::string_view> format;
    std::optional<std::string_view> dialect;
    std::optional<std::string_view> validate;
    std::optional<std::string_view> data;
    std::optional<std::string_view> variables;
};

struct EnvelopeError {
    enum class Kind : std::uint8_t {
        malformed,  // not strict RFC 8259 JSON in valid UTF-8
        not_object, // valid JSON, but not an object
        too_deep,   // arrays and objects nested deeper than the limit
    };

    Kind kind = Kind::malformed;
    std::size_t offset = 0; // in bytes
    std::string message;
};

// Checks a whole request body in one pass, without building anything from it:
// it must be one JSON object, in strict RFC 8259 JSON and valid UTF-8, with
// arrays and objects (the body itself included) nested at most `max_nesting`
// deep. Finds the members `hash`, `template`, `format`, `dialect`, `validate`,
// `data` and `variables` of the body, and ignores the others. Not recursive.
bool scan_envelope(std::string_view body, std::size_t max_nesting, Envelope &envelope, EnvelopeError &error);

// The text of a JSON string that scan_envelope() accepted, quotes included.
std::string decode_json_string(std::string_view json);

// `text` as a JSON string, quotes included. Invalid UTF-8 becomes U+FFFD.
std::string encode_json_string(std::string_view text);

} // namespace templater
