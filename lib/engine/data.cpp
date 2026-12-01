#include "templater/data.h"

#include <yyjson.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory_resource>
#include <new>
#include <numeric>
#include <utility>
#include <vector>

namespace templater {

namespace {

struct Free {
    void operator()(yyjson_doc *doc) const { yyjson_doc_free(doc); }
};
using Document = std::unique_ptr<yyjson_doc, Free>;

// Integers up to this one are exact as a double.
constexpr std::uint64_t max_exact = std::uint64_t{1} << 53;

std::string_view text_of(yyjson_val *val) {
    return {static_cast<const char *>(unsafe_yyjson_get_raw(val)), unsafe_yyjson_get_len(val)};
}

// Converts a JSON document to values. Not recursive, so that no data can
// overflow the stack.
class Builder {
public:
    Builder(std::pmr::memory_resource &memory, const char *text) : memory_(memory), text_(text) {}

    bool build(yyjson_val *json, Value &root, DataError &error) {
        pending_.push_back({json, &root});
        while (!pending_.empty()) {
            const Pending next = pending_.back();
            pending_.pop_back();
            if (yyjson_is_arr(next.json)) {
                *next.target = array(next.json);
            } else if (yyjson_is_obj(next.json)) {
                *next.target = object(next.json);
            } else if (!scalar(next.json, *next.target, error)) {
                return false;
            }
        }
        return true;
    }

private:
    struct Pending {
        yyjson_val *json;
        Value *target;
    };

    template <typename T> T *allocate(std::size_t count) {
        return static_cast<T *>(memory_.allocate(count * sizeof(T), alignof(T)));
    }

    Value array(yyjson_val *json) {
        const std::size_t count = yyjson_arr_size(json);
        Value *const items = allocate<Value>(std::max<std::size_t>(count, 1)); // a place of its own
        std::size_t i, max;
        yyjson_val *item;
        yyjson_arr_foreach(json, i, max, item) { pending_.push_back({item, new (items + i) Value}); }
        return Value::array(items, count);
    }

    Value object(yyjson_val *json) {
        entries_.clear();
        std::size_t i, max;
        yyjson_val *key, *val;
        yyjson_obj_foreach(json, i, max, key, val) { entries_.push_back(Entry{text_of(key), val}); }

        // Equal keys end up next to each other, in the order sent.
        order_.resize(entries_.size());
        std::iota(order_.begin(), order_.end(), std::size_t{0});
        std::sort(order_.begin(), order_.end(), [this](std::size_t a, std::size_t b) {
            const int compared = entries_[a].key.compare(entries_[b].key);
            return compared != 0 ? compared < 0 : a < b;
        });
        std::size_t count = 0;
        for (std::size_t n = 0; n < order_.size(); ++n) {
            Entry &entry = entries_[order_[n]];
            if (count > 0 && entries_[order_[count - 1]].key == entry.key) {
                // Every value is still built, so that numbers in it are checked.
                pending_.push_back({entries_[order_[count - 1]].json, allocate_value()});
                entries_[order_[count - 1]].json = entry.json;
                entry.kept = false;
            } else {
                order_[count++] = order_[n];
            }
        }

        Member *const members = allocate<Member>(std::max<std::size_t>(count, 1));
        std::size_t position = 0;
        for (Entry &entry : entries_) {
            if (!entry.kept) continue;
            Member *const member = new (members + position) Member{entry.key, Value()};
            pending_.push_back({entry.json, &member->value});
            entry.position = position++;
        }
        std::size_t *const sorted = allocate<std::size_t>(count);
        for (std::size_t n = 0; n < count; ++n) sorted[n] = entries_[order_[n]].position;
        return Value::object(members, sorted, count);
    }

    Value *allocate_value() { return new (allocate<Value>(1)) Value; }

    template <typename Integer> Value integer(Integer value, std::uint64_t magnitude) {
        if (magnitude <= max_exact) return Value::number(static_cast<double>(value));
        char buffer[24];
        const auto length =
            static_cast<std::size_t>(std::to_chars(buffer, buffer + sizeof buffer, value).ptr - buffer);
        char *const text = allocate<char>(length);
        std::memcpy(text, buffer, length);
        return Value::number(static_cast<double>(value), {text, length});
    }

    bool scalar(yyjson_val *json, Value &out, DataError &error) {
        if (yyjson_is_str(json)) {
            out = Value::string(text_of(json));
        } else if (yyjson_is_bool(json)) {
            out = Value::boolean(unsafe_yyjson_get_bool(json));
        } else if (yyjson_is_uint(json)) {
            const std::uint64_t value = unsafe_yyjson_get_uint(json);
            out = integer(value, value);
        } else if (yyjson_is_sint(json)) {
            const std::int64_t value = unsafe_yyjson_get_sint(json);
            const auto bits = static_cast<std::uint64_t>(value);
            out = integer(value, value < 0 ? ~bits + 1 : bits);
        } else if (yyjson_is_real(json)) {
            out = Value::number(unsafe_yyjson_get_real(json));
        } else if (yyjson_is_raw(json)) {
            // An integer too large for 64 bits, or a number too large for a
            // double. yyjson has already checked that it is a valid number.
            const std::string_view text = text_of(json);
            double value = 0;
            const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
            if (result.ec != std::errc() || !std::isfinite(value)) {
                error.offset = static_cast<std::size_t>(text.data() - text_);
                error.message = "number is too large";
                return false;
            }
            out = text.find_first_of(".eE") == std::string_view::npos ? Value::number(value, text)
                                                                      : Value::number(value);
        } else {
            out = Value::null();
        }
        return true;
    }

    struct Entry {
        std::string_view key;
        yyjson_val *json;
        bool kept = true;
        std::size_t position = 0; // among those kept
    };

    std::pmr::memory_resource &memory_;
    const char *text_;
    std::vector<Pending> pending_;
    std::vector<Entry> entries_;
    std::vector<std::size_t> order_;
};

} // namespace

struct Data::Storage {
    Document document;                          // owns the strings
    std::pmr::monotonic_buffer_resource memory; // owns everything else
};

Data::Data() : root_(Value::object(nullptr, nullptr, 0)) {}
Data::~Data() = default;
Data::Data(Data &&) noexcept = default;
Data &Data::operator=(Data &&) noexcept = default;

bool Data::parse(std::string_view json, DataError &error) {
    // Without YYJSON_READ_INSITU, yyjson copies its input and does not modify it.
    yyjson_read_err read_error{};
    auto storage = std::make_unique<Storage>();
    storage->document.reset(yyjson_read_opts(const_cast<char *>(json.data()), json.size(),
                                             YYJSON_READ_BIGNUM_AS_RAW, nullptr, &read_error));
    if (!storage->document) {
        if (read_error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION) throw std::bad_alloc();
        error.offset = read_error.pos;
        error.message = json.empty() ? "input is empty" : read_error.msg;
        return false;
    }
    // The document's text is a copy of the input, so offsets in it are the same.
    yyjson_doc *const document = storage->document.get();
    Value root;
    Builder builder(storage->memory, document->str_pool);
    if (!builder.build(yyjson_doc_get_root(document), root, error)) return false;
    storage_ = std::move(storage);
    root_ = root;
    return true;
}

} // namespace templater
