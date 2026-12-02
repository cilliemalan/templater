#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace templater {

struct Member;

// A value during a render. A small view that is cheap to copy: the text, items
// and members it refers to are owned elsewhere (by the Data, for one) and must
// outlive it.
class Value {
public:
    enum class Kind : std::uint8_t {
        missing, // JavaScript's undefined
        null,
        boolean,
        number,
        string,
        array,
        object,
    };

    Value() = default; // missing

    static Value null() { return Value(Kind::null, nullptr, 0); }
    static Value boolean(bool value) {
        Value result(Kind::boolean, nullptr, 0);
        result.boolean_ = value;
        return result;
    }
    // `exact`, if not empty, is what to print for an integer that a double
    // cannot represent.
    static Value number(double value, std::string_view exact = {}) {
        Value result(Kind::number, exact.data(), exact.size());
        result.number_ = value;
        return result;
    }
    static Value string(std::string_view text) { return Value(Kind::string, text.data(), text.size()); }
    static Value array(const Value *items, std::size_t count) { return Value(Kind::array, items, count); }
    // The keys must be unique. `sorted` holds the index of each of the members,
    // in the order of their keys.
    static Value object(const Member *members, const std::size_t *sorted, std::size_t count) {
        Value result(Kind::object, members, count);
        result.sorted_ = sorted;
        return result;
    }

    Kind kind() const { return kind_; }

    // Each of these requires the kind it is named for.
    bool as_boolean() const { return boolean_; }
    double as_number() const { return number_; }
    std::string_view as_string() const { return text(); }

    // The items of an array, or the members of an object in the order sent.
    const Value *items() const { return static_cast<const Value *>(pointer_); }
    const Member *members() const;
    std::size_t size() const { return size_; }

    // The member of an object with this key. Missing if there is none, or if
    // this is not an object.
    Value find(std::string_view key) const;

    // False, 0, "", null, missing and [] are falsy. Everything else is truthy.
    bool truthy() const;

    // Appends the value as a template prints it, unescaped. Like JavaScript,
    // except that objects print nothing and large integers stay exact.
    // Returns the number of values printed, nested ones included: the work,
    // which can be far more than what is appended.
    std::size_t print(std::string &out) const;

private:
    Value(Kind kind, const void *pointer, std::size_t size) : pointer_(pointer), size_(size), kind_(kind) {}

    std::string_view text() const { return {static_cast<const char *>(pointer_), size_}; }

    const void *pointer_ = nullptr;
    std::size_t size_ = 0;
    union {
        const std::size_t *sorted_ = nullptr;
        double number_;
        bool boolean_;
    };
    Kind kind_ = Kind::missing;
};

// One key and value of an object.
struct Member {
    std::string_view key;
    Value value;
};

inline const Member *Value::members() const { return static_cast<const Member *>(pointer_); }

} // namespace templater
