#include "templater/envelope.h"

#include <cstdint>
#include <vector>

namespace templater {

namespace {

// The length of the UTF-8 sequence at `at` and its code point, or 0 when it is
// not valid UTF-8: truncated, overlong, a surrogate or beyond U+10FFFF.
std::size_t utf8_sequence(std::string_view text, std::size_t at, std::uint32_t &code_point) {
    const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
    const unsigned char lead = byte(at);
    std::size_t length;
    std::uint32_t minimum;
    if (lead < 0x80) {
        code_point = lead;
        return 1;
    } else if (lead >= 0xC2 && lead <= 0xDF) {
        length = 2, minimum = 0x80, code_point = lead & 0x1Fu;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
        length = 3, minimum = 0x800, code_point = lead & 0x0Fu;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
        length = 4, minimum = 0x10000, code_point = lead & 0x07u;
    } else {
        return 0;
    }
    if (text.size() - at < length) return 0;
    for (std::size_t i = 1; i < length; ++i) {
        const unsigned char next = byte(at + i);
        if ((next & 0xC0) != 0x80) return 0;
        code_point = (code_point << 6) | (next & 0x3Fu);
    }
    if (code_point < minimum || code_point > 0x10FFFF || (code_point >= 0xD800 && code_point <= 0xDFFF)) return 0;
    return length;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The four hex digits at `at`, or -1.
long hex4(std::string_view text, std::size_t at) {
    if (text.size() - at < 4) return -1;
    long value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const int digit = hex_digit(text[at + i]);
        if (digit < 0) return -1;
        value = value * 16 + digit;
    }
    return value;
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

void append_utf8(std::string &out, std::uint32_t code_point) {
    if (code_point < 0x80) {
        out += static_cast<char>(code_point);
    } else if (code_point < 0x800) {
        out += static_cast<char>(0xC0 | (code_point >> 6));
        out += static_cast<char>(0x80 | (code_point & 0x3F));
    } else if (code_point < 0x10000) {
        out += static_cast<char>(0xE0 | (code_point >> 12));
        out += static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code_point & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (code_point >> 18));
        out += static_cast<char>(0x80 | ((code_point >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((code_point >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code_point & 0x3F));
    }
}

class Scanner {
public:
    Scanner(std::string_view text, std::size_t max_nesting, Envelope &envelope, EnvelopeError &error)
        : text_(text), max_nesting_(max_nesting), envelope_(envelope), error_(error) {}

    bool scan() {
        enum class Want { value, value_or_end, key_or_end, key, colon, comma_or_end };
        Want want = Want::value;
        std::optional<std::string_view> *member = nullptr; // the envelope member being read
        std::size_t member_start = 0;

        skip_space();
        if (at_end() || text_[at_] != '{') {
            return fail(EnvelopeError::Kind::not_object, "the request body must be a JSON object");
        }
        for (bool started = false;; started = true) {
            skip_space();
            if (started && stack_.empty()) {
                if (!at_end()) return fail(EnvelopeError::Kind::malformed, "unexpected text after the JSON value");
                return true;
            }
            if (at_end()) return fail(EnvelopeError::Kind::malformed, "unexpected end of the JSON");
            const char c = text_[at_];
            // Set when a whole value has just been read.
            bool finished = false;
            switch (want) {
            case Want::value_or_end:
                if (c == ']') {
                    ++at_;
                    stack_.pop_back();
                    finished = true;
                    break;
                }
                [[fallthrough]];
            case Want::value:
                if (stack_.size() == 1) member_start = at_;
                if (c == '{' || c == '[') {
                    if (stack_.size() >= max_nesting_) {
                        return fail(EnvelopeError::Kind::too_deep, "arrays and objects are nested more than " +
                                                                       std::to_string(max_nesting_) + " deep");
                    }
                    stack_.push_back(c);
                    ++at_;
                    want = c == '{' ? Want::key_or_end : Want::value_or_end;
                } else {
                    if (!scalar()) return false;
                    finished = true;
                }
                break;
            case Want::key_or_end:
                if (c == '}') {
                    ++at_;
                    stack_.pop_back();
                    finished = true;
                    break;
                }
                [[fallthrough]];
            case Want::key: {
                if (c != '"') return fail(EnvelopeError::Kind::malformed, "expected a string key");
                const std::size_t start = at_;
                if (!string()) return false;
                if (stack_.size() == 1) member = known(text_.substr(start, at_ - start));
                want = Want::colon;
                break;
            }
            case Want::colon:
                if (c != ':') return fail(EnvelopeError::Kind::malformed, "expected ':'");
                ++at_;
                want = Want::value;
                break;
            case Want::comma_or_end:
                if (c == ',') {
                    ++at_;
                    want = stack_.back() == '{' ? Want::key : Want::value;
                } else if (c == (stack_.back() == '{' ? '}' : ']')) {
                    ++at_;
                    stack_.pop_back();
                    finished = true;
                } else {
                    return fail(EnvelopeError::Kind::malformed,
                                stack_.back() == '{' ? "expected ',' or '}'" : "expected ',' or ']'");
                }
                break;
            }
            if (finished) {
                // A member of the envelope is complete when we are back in it.
                if (stack_.size() == 1 && member != nullptr) {
                    *member = text_.substr(member_start, at_ - member_start);
                    member = nullptr;
                }
                want = Want::comma_or_end;
            }
        }
    }

private:
    bool at_end() const { return at_ >= text_.size(); }

    void skip_space() {
        while (!at_end() && (text_[at_] == ' ' || text_[at_] == '\t' || text_[at_] == '\n' || text_[at_] == '\r')) {
            ++at_;
        }
    }

    bool fail(EnvelopeError::Kind kind, std::string message) {
        error_.kind = kind;
        error_.offset = at_;
        error_.message = std::move(message);
        return false;
    }

    std::optional<std::string_view> *known(std::string_view key) {
        std::string decoded;
        if (key.find('\\') != std::string_view::npos) {
            // None of the names we know take more than this, however escaped.
            if (key.size() > 64) return nullptr;
            decoded = decode_json_string(key);
        } else {
            decoded = key.substr(1, key.size() - 2);
        }
        if (decoded == "hash") return &envelope_.hash;
        if (decoded == "template") return &envelope_.template_;
        if (decoded == "format") return &envelope_.format;
        if (decoded == "dialect") return &envelope_.dialect;
        if (decoded == "validate") return &envelope_.validate;
        if (decoded == "data") return &envelope_.data;
        if (decoded == "variables") return &envelope_.variables;
        return nullptr;
    }

    bool scalar() {
        switch (text_[at_]) {
        case '"':
            return string();
        case 't':
            return literal("true");
        case 'f':
            return literal("false");
        case 'n':
            return literal("null");
        default:
            if (text_[at_] == '-' || is_digit(text_[at_])) return number();
            return fail(EnvelopeError::Kind::malformed, "expected a JSON value");
        }
    }

    bool literal(std::string_view word) {
        if (text_.substr(at_, word.size()) != word) return fail(EnvelopeError::Kind::malformed, "invalid literal");
        at_ += word.size();
        return true;
    }

    bool digits() {
        if (at_end() || !is_digit(text_[at_])) return fail(EnvelopeError::Kind::malformed, "invalid number");
        while (!at_end() && is_digit(text_[at_])) ++at_;
        return true;
    }

    bool number() {
        if (text_[at_] == '-') ++at_;
        if (!at_end() && text_[at_] == '0') {
            ++at_;
        } else if (!digits()) {
            return false;
        }
        if (!at_end() && text_[at_] == '.') {
            ++at_;
            if (!digits()) return false;
        }
        if (!at_end() && (text_[at_] == 'e' || text_[at_] == 'E')) {
            ++at_;
            if (!at_end() && (text_[at_] == '+' || text_[at_] == '-')) ++at_;
            if (!digits()) return false;
        }
        return true;
    }

    // At the opening quote. Leaves `at_` after the closing one.
    bool string() {
        ++at_;
        for (;;) {
            if (at_end()) return fail(EnvelopeError::Kind::malformed, "unterminated string");
            const auto c = static_cast<unsigned char>(text_[at_]);
            if (c == '"') {
                ++at_;
                return true;
            } else if (c == '\\') {
                if (!escape()) return false;
            } else if (c < 0x20) {
                return fail(EnvelopeError::Kind::malformed, "control character in a string");
            } else if (c < 0x80) {
                ++at_;
            } else {
                std::uint32_t code_point;
                const std::size_t length = utf8_sequence(text_, at_, code_point);
                if (length == 0) return fail(EnvelopeError::Kind::malformed, "invalid UTF-8");
                at_ += length;
            }
        }
    }

    // At the backslash.
    bool escape() {
        ++at_;
        if (at_end()) return fail(EnvelopeError::Kind::malformed, "unterminated string");
        const char c = text_[at_];
        if (c == '"' || c == '\\' || c == '/' || c == 'b' || c == 'f' || c == 'n' || c == 'r' || c == 't') {
            ++at_;
            return true;
        }
        if (c != 'u') return fail(EnvelopeError::Kind::malformed, "invalid escape");
        const long unit = hex4(text_, at_ + 1);
        if (unit < 0) return fail(EnvelopeError::Kind::malformed, "invalid \\u escape");
        at_ += 5;
        if (unit >= 0xDC00 && unit <= 0xDFFF) return fail(EnvelopeError::Kind::malformed, "unpaired surrogate");
        if (unit >= 0xD800 && unit <= 0xDBFF) {
            const long low = text_.substr(at_, 2) == "\\u" ? hex4(text_, at_ + 2) : -1;
            if (low < 0xDC00 || low > 0xDFFF) return fail(EnvelopeError::Kind::malformed, "unpaired surrogate");
            at_ += 6;
        }
        return true;
    }

    std::string_view text_;
    std::size_t max_nesting_;
    Envelope &envelope_;
    EnvelopeError &error_;
    std::size_t at_ = 0;
    std::vector<char> stack_; // '{' or '[' for each array and object we are in
};

} // namespace

bool scan_envelope(std::string_view body, std::size_t max_nesting, Envelope &envelope, EnvelopeError &error) {
    Envelope found;
    if (!Scanner(body, max_nesting, found, error).scan()) return false;
    envelope = found;
    return true;
}

std::string decode_json_string(std::string_view json) {
    std::string out;
    out.reserve(json.size());
    for (std::size_t i = 1; i + 1 < json.size(); ++i) {
        const char c = json[i];
        if (c != '\\') {
            out += c;
            continue;
        }
        const char e = json[++i];
        switch (e) {
        case 'b':
            out += '\b';
            break;
        case 'f':
            out += '\f';
            break;
        case 'n':
            out += '\n';
            break;
        case 'r':
            out += '\r';
            break;
        case 't':
            out += '\t';
            break;
        case 'u': {
            auto code_point = static_cast<std::uint32_t>(hex4(json, i + 1));
            i += 4;
            if (code_point >= 0xD800 && code_point <= 0xDBFF) {
                const auto low = static_cast<std::uint32_t>(hex4(json, i + 3));
                code_point = 0x10000 + ((code_point - 0xD800) << 10) + (low - 0xDC00);
                i += 6;
            }
            append_utf8(out, code_point);
            break;
        }
        default: // " \ /
            out += e;
        }
    }
    return out;
}

std::string encode_json_string(std::string_view text) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 2);
    out += '"';
    for (std::size_t i = 0; i < text.size();) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += static_cast<char>(c);
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20) {
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 0xF];
        } else if (c < 0x80) {
            out += static_cast<char>(c);
        } else {
            std::uint32_t code_point;
            const std::size_t length = utf8_sequence(text, i, code_point);
            if (length == 0) {
                out += "\xEF\xBF\xBD";
                ++i;
                continue;
            }
            out.append(text, i, length);
            i += length;
            continue;
        }
        ++i;
    }
    out += '"';
    return out;
}

} // namespace templater
