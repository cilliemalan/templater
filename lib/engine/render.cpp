#include "templater/render.h"

#include "compare.h"
#include "date.h"
#include "utf8.h"

#include <charconv>
#include <optional>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace templater {

namespace {

// Thrown by the interpreter, and caught in render().
struct Failure {
    RenderError::Kind kind;
    std::uint32_t offset;
    const char *message;
};

Value count_of(std::size_t count) { return Value::number(static_cast<double>(count)); }

// Recursive, but no deeper than the parser allows blocks and subexpressions to
// be nested.
class Interpreter {
public:
    Interpreter(const Template &source, const Value &data, OutputFormat format, Dialect dialect,
                const RenderLimits &limits, std::vector<Problem> *problems, const std::vector<Value> *variables)
        : limits_(limits), problems_(problems), variables_(variables), html_(format == OutputFormat::html), sendgrid_(dialect == Dialect::sendgrid),
          dialect_(dialect), data_(data), this_(data), depths_{data},
          slots_(source.slot_count()) {}

    std::string run(const Statement *root) {
        check_deadline();
        statements(root);
        return std::move(out_);
    }

private:
    // One iteration of `each`: what @index and the like refer to.
    struct Loop {
        Value key;
        std::size_t index;
        bool last;
    };

    // --- Limits

    [[noreturn]] void fail(RenderError::Kind kind, const char *message) const {
        throw Failure{kind, offset_, message};
    }

    void check_deadline() {
        unchecked_ = 0;
        if (limits_.deadline == std::chrono::steady_clock::time_point::max()) return;
        if (std::chrono::steady_clock::now() >= limits_.deadline) {
            fail(RenderError::Kind::deadline, "the render takes too long");
        }
    }

    void step() {
        if (steps_ == limits_.max_steps) fail(RenderError::Kind::steps, "the render takes too many steps");
        ++steps_;
        if (++unchecked_ >= check_interval) check_deadline();
    }

    // Reading this many bytes is free, but brings the next look at the clock
    // closer, so that long strings cannot delay it much.
    void reads(std::size_t bytes) {
        unchecked_ += bytes / 4096;
        if (unchecked_ >= check_interval) check_deadline();
    }
    void reads(const Value &value) {
        if (value.kind() == Value::Kind::string) reads(value.size());
    }

    // --- Output

    void append(std::string_view text) {
        if (text.size() > limits_.max_output - out_.size()) too_large();
        out_ += text;
    }

    [[noreturn]] void too_large() const { fail(RenderError::Kind::output, "the output is too large"); }

    void append_escaped(std::string_view text) {
        std::size_t begin = 0;
        for (std::size_t at = 0; at < text.size(); ++at) {
            std::string_view entity;
            switch (text[at]) {
            case '&': entity = "&amp;"; break;
            case '<': entity = "&lt;"; break;
            case '>': entity = "&gt;"; break;
            case '"': entity = "&quot;"; break;
            case '\'': entity = "&#x27;"; break;
            case '`': entity = "&#x60;"; break;
            case '=': entity = "&#x3D;"; break;
            default: continue;
            }
            append(text.substr(begin, at - begin));
            append(entity);
            begin = at + 1;
        }
        append(text.substr(begin));
    }

    void output(const Value &value, bool escape) {
        step();
        std::string_view text;
        if (value.kind() == Value::Kind::string) {
            text = value.as_string();
        } else {
            scratch_.clear();
            // Arrays nested deep can print little, but every one takes work.
            reads(value.print(scratch_) * value_cost);
            text = scratch_;
        }
        reads(text.size());
        if (escape && html_) {
            append_escaped(text);
        } else {
            append(text);
        }
    }

    // --- Problems

    void check(const Value &value) {
        if (value.kind() == Value::Kind::missing) {
            report(Problem::Code::missing_value);
        } else if (value.kind() == Value::Kind::object) {
            report(Problem::Code::object_output);
        }
    }

    void report(Problem::Code code) {
        if (problems_->size() >= limits_.max_problems) return;
        std::string_view name = culprit_;
        if (name.size() > max_problem_name) {
            // Not in the middle of a character.
            std::size_t size = max_problem_name;
            while (size > 0 && (static_cast<unsigned char>(name[size]) & 0xC0) == 0x80) --size;
            name = name.substr(0, size);
        }
        for (const Problem &problem : *problems_) {
            if (problem.code == code && problem.name == name) return;
        }
        problems_->push_back({code, std::string(name)});
    }

    // --- Values

    // In the sendgrid dialect, an empty object is false too.
    bool truthy(const Value &value) const {
        if (sendgrid_ && value.kind() == Value::Kind::object) return value.size() != 0;
        return value.truthy();
    }

    // The text that a value prints, counting the work.
    std::string_view text_of(const Value &value, std::string &buffer) {
        if (value.kind() == Value::Kind::string) {
            reads(value);
            return value.as_string();
        }
        buffer.clear();
        reads(value.print(buffer) * value_cost);
        reads(buffer.size());
        return buffer;
    }

    // --- Statements

    void statements(const Statement *statement) {
        for (; statement != nullptr; statement = statement->next) {
            step();
            const std::size_t texts = texts_.size();
            switch (statement->kind) {
            case Statement::Kind::text: {
                const std::string_view text = static_cast<const Text *>(statement)->text;
                if (text.empty()) break;
                step();
                append(text);
                break;
            }
            case Statement::Kind::output: {
                const Output &node = *static_cast<const Output *>(statement);
                culprit_ = {};
                const Value value = evaluate(*node.expression);
                if (problems_ != nullptr) check(value);
                output(value, node.escape);
                break;
            }
            case Statement::Kind::block:
                for (const Clause *clause = static_cast<const Block *>(statement)->clauses;
                     clause != nullptr && !render_clause(*clause); clause = clause->next) {
                }
                break;
            }
            release(texts);
        }
    }

    // False if there is nothing to render for the subject.
    bool render_clause(const Clause &clause) {
        step();
        offset_ = clause.offset;
        if (clause.subject == nullptr) {
            statements(clause.body);
            return true;
        }
        if (clause.subject->kind != Expression::Kind::call) return section(clause);

        const Call &call = *static_cast<const Call *>(clause.subject);
        switch (call.helper) {
        case Helper::if_:
        case Helper::unless: {
            step();
            const Value value = evaluate(*call.arguments);
            bool condition = truthy(value);
            for (const HashArgument *hash = call.hash; hash != nullptr; hash = hash->next) {
                // includeZero is the only one.
                const bool include_zero = truthy(evaluate(*hash->value));
                if (include_zero && value.kind() == Value::Kind::number) condition = true;
            }
            if (condition != (call.helper == Helper::if_)) return false;
            break;
        }
        case Helper::each: {
            step();
            return loop(clause, evaluate(*call.arguments));
        }
        case Helper::with: {
            step();
            const Value value = evaluate(*call.arguments);
            if (!truthy(value)) return false;
            set_slots(clause, value, Value());
            body(clause, value);
            return true;
        }
        default:
            if (!truthy(evaluate(call))) return false;
            break;
        }
        statements(clause.body);
        return true;
    }

    // {{#x}}
    bool section(const Clause &clause) {
        const Value value = evaluate(*clause.subject);
        if (value.kind() == Value::Kind::array) return loop(clause, value);
        if (!truthy(value)) return false;
        // As in Handlebars: only a loop supplies block parameters.
        set_slots(clause, Value(), Value());
        if (value.kind() == Value::Kind::boolean) {
            statements(clause.body);
        } else {
            body(clause, value);
        }
        return true;
    }

    bool loop(const Clause &clause, const Value &value) {
        const bool object = value.kind() == Value::Kind::object;
        if ((!object && value.kind() != Value::Kind::array) || value.size() == 0) return false;
        loops_.emplace_back();
        for (std::size_t i = 0; i < value.size(); ++i) {
            step();
            const Value item = object ? value.members()[i].value : value.items()[i];
            const Value key = object ? Value::string(value.members()[i].key) : count_of(i);
            loops_.back() = {key, i, i + 1 == value.size()};
            set_slots(clause, item, key);
            body(clause, item);
        }
        loops_.pop_back();
        return true;
    }

    void set_slots(const Clause &clause, const Value &first, const Value &second) {
        if (clause.slot_count > 0) slots_[clause.first_slot] = first;
        if (clause.slot_count > 1) slots_[clause.first_slot + 1] = second;
    }

    // Renders a body in another context. As in Handlebars, one that is equal to
    // the current one is not another level for `../`.
    void body(const Clause &clause, const Value &context) {
        const Value outer = std::exchange(this_, context);
        reads(context);
        reads(depths_.back());
        const bool level = !loosely_equal(context, depths_.back());
        if (level) depths_.push_back(context);
        statements(clause.body);
        if (level) depths_.pop_back();
        this_ = outer;
    }

    // --- Expressions

    Value evaluate(const Expression &expression) {
        step();
        offset_ = expression.offset;
        switch (expression.kind) {
        case Expression::Kind::literal: return static_cast<const Literal &>(expression).value;
        case Expression::Kind::path: return path(static_cast<const Path &>(expression));
        case Expression::Kind::call: return call(static_cast<const Call &>(expression));
        }
        return {};
    }

    Value path(const Path &node) {
        Value value = path_root(node);
        for (const Segment *segment = node.segments; segment != nullptr; segment = segment->next) {
            if (value.kind() == Value::Kind::missing) break;
            step();
            value = member(value, segment->name);
        }
        culprit_ = node.name;
        return value;
    }

    Value path_root(const Path &node) const {
        switch (node.root) {
        case Path::Root::context:
            if (node.depth == 0) return this_;
            return node.depth < depths_.size() ? depths_[depths_.size() - 1 - node.depth] : Value();
        case Path::Root::block_param: return slots_[node.slot];
        case Path::Root::data: return node.depth <= loops_.size() ? data_ : Value();
        // Every frame has the same ones, as in Handlebars, so `../` makes no
        // difference.
        case Path::Root::variable:
            return variables_ != nullptr && node.slot < variables_->size() ? (*variables_)[node.slot] : Value();
        default: break;
        }
        if (node.depth >= loops_.size()) return {};
        const Loop &loop = loops_[loops_.size() - 1 - node.depth];
        switch (node.root) {
        case Path::Root::index: return count_of(loop.index);
        case Path::Root::key: return loop.key;
        case Path::Root::first: return Value::boolean(loop.index == 0);
        case Path::Root::last: return Value::boolean(loop.last);
        default: return {};
        }
    }

    // Nothing but the data itself, and the length of arrays and strings.
    Value member(const Value &value, std::string_view name) {
        if (value.kind() == Value::Kind::object) return value.find(name);
        const bool array = value.kind() == Value::Kind::array;
        if (name == "length" && (array || value.kind() == Value::Kind::string)) return length(value);
        if (!array || name.empty() || (name[0] == '0' && name.size() > 1)) return {};
        std::size_t index = 0;
        const char *const end = name.data() + name.size();
        const auto parsed = std::from_chars(name.data(), end, index);
        if (parsed.ec != std::errc() || parsed.ptr != end || index >= value.size()) return {};
        return value.items()[index];
    }

    Value length(const Value &value) {
        if (value.kind() == Value::Kind::array) return count_of(value.size());
        if (value.kind() != Value::Kind::string) return count_of(0);
        reads(value);
        // In the sendgrid dialect, UTF-16 code units, as JavaScript and .NET count.
        return count_of(sendgrid_ ? utf8::count_utf16(value.as_string()) : utf8::count(value.as_string()));
    }

    Value call(const Call &node) {
        if (node.helper == Helper::and_ || node.helper == Helper::or_) {
            // All are evaluated, as arguments are in Handlebars.
            bool all = true, any = false;
            for (const Expression *argument = node.arguments; argument != nullptr; argument = argument->next) {
                const bool truthy = this->truthy(evaluate(*argument));
                all = all && truthy;
                any = any || truthy;
            }
            return Value::boolean(node.helper == Helper::and_ ? all : any);
        }

        Value arguments[3]; // the parser allows no helper more
        std::size_t count = 0;
        for (const Expression *argument = node.arguments; argument != nullptr; argument = argument->next) {
            arguments[count++] = evaluate(*argument);
        }
        offset_ = node.offset;
        const Value &a = arguments[0], &b = arguments[1];
        switch (node.helper) {
        case Helper::equals:
        case Helper::not_equals:
            return Value::boolean(equal(a, b) == (node.helper == Helper::equals));
        case Helper::greater_than:
        case Helper::less_than:
            return Value::boolean(node.helper == Helper::less_than ? ordered(a, b) : ordered(b, a));
        case Helper::lookup: return lookup(a, b);
        case Helper::length: return length(a);
        case Helper::insert: return insert(a, b);
        case Helper::format_date: return date(a, b, arguments[2]);
        default: return {}; // the rest are blocks only
        }
    }

    // Numbers and numeric strings by their decimal values, other values by the
    // text they print in the sendgrid dialect. JavaScript's == otherwise.
    bool equal(const Value &a, const Value &b) {
        if (!sendgrid_) {
            reads(a);
            reads(b);
            return loosely_equal(a, b);
        }
        const std::string_view x = text_of(a, scratch_), y = text_of(b, other_scratch_);
        if (is_scalar_text(a) && is_scalar_text(b)) {
            if (const std::optional<int> order = decimal_order(x, y)) return *order == 0;
        }
        return x == y;
    }

    // a < b. Numbers and numeric strings by their decimal values, or else two
    // strings as text, in the sendgrid dialect. JavaScript's < otherwise.
    bool ordered(const Value &a, const Value &b) {
        if (!sendgrid_) {
            reads(a);
            reads(b);
            return less_than(a, b);
        }
        if (!is_scalar_text(a) || !is_scalar_text(b)) return false;
        const std::string_view x = text_of(a, scratch_), y = text_of(b, other_scratch_);
        if (const std::optional<int> order = decimal_order(x, y)) return *order < 0;
        return a.kind() == Value::Kind::string && b.kind() == Value::Kind::string && text_less_than(x, y);
    }

    static bool is_scalar_text(const Value &value) {
        return value.kind() == Value::Kind::number || value.kind() == Value::Kind::string;
    }

    Value lookup(const Value &value, const Value &key) {
        std::string_view name;
        bool named = true;
        switch (key.kind()) {
        case Value::Kind::string: name = key.as_string(); break;
        case Value::Kind::boolean:
        case Value::Kind::number:
            culprit_buffer_.clear();
            key.print(culprit_buffer_);
            name = culprit_buffer_;
            break;
        default: named = false; break; // the key is the culprit, if anything is
        }
        if (named) culprit_ = name;
        if (value.kind() != Value::Kind::array && !value.truthy()) return value; // as in Handlebars
        return named ? member(value, name) : Value();
    }

    Value insert(const Value &value, const Value &otherwise) const {
        const bool empty = value.kind() == Value::Kind::missing || value.kind() == Value::Kind::null ||
                           ((value.kind() == Value::Kind::string || value.kind() == Value::Kind::array ||
                             (sendgrid_ && value.kind() == Value::Kind::object)) &&
                            value.size() == 0);
        if (!empty) return value;
        constexpr std::string_view prefix("default=");
        if (otherwise.kind() == Value::Kind::string && otherwise.as_string().substr(0, prefix.size()) == prefix) {
            return Value::string(otherwise.as_string().substr(prefix.size()));
        }
        return otherwise;
    }

    Value date(const Value &date, const Value &format, const Value &offset) {
        reads(date);
        reads(format);
        std::string text;
        if (const char *const error = format_date(date, format, offset, dialect_, text)) {
            fail(RenderError::Kind::helper, error);
        }
        reads(text.size());
        if (text.size() > limits_.max_output - texts_size_) too_large();
        texts_size_ += text.size();
        // Not a std::string: its characters move with it, when short, and the
        // list moves its items when it grows.
        texts_.emplace_back(text.begin(), text.end());
        return Value::string({texts_.back().data(), texts_.back().size()});
    }

    // Frees what helpers have produced since there were `count` texts.
    void release(std::size_t count) {
        while (texts_.size() > count) {
            texts_size_ -= texts_.back().size();
            texts_.pop_back();
        }
    }

    static constexpr std::size_t check_interval = 256;
    // Visiting a value takes about as long as reading this many bytes.
    static constexpr std::size_t value_cost = 64;

    const RenderLimits &limits_;
    std::vector<Problem> *const problems_; // null when not wanted
    const std::vector<Value> *const variables_; // by slot; may be null
    // The name of what was evaluated last, for problems: valid until the
    // statement it is in is done.
    std::string_view culprit_;
    std::string culprit_buffer_;
    const bool html_;
    const bool sendgrid_;
    const Dialect dialect_;
    const Value data_;
    std::uint64_t steps_ = 0;
    std::size_t unchecked_ = 0; // steps, or as much work, since the clock was read
    std::uint32_t offset_ = 0;  // of what was evaluated last, for errors

    Value this_;
    std::vector<Value> depths_; // what `../` goes through, the innermost last
    std::vector<Loop> loops_;
    std::vector<Value> slots_; // block parameters

    std::string out_;
    std::string scratch_;
    std::string other_scratch_; // for the second of two values
    std::vector<std::vector<char>> texts_; // produced by helpers, and in use
    std::size_t texts_size_ = 0;
};

} // namespace

bool render(const Template &source, const Value &data, OutputFormat format, Dialect dialect,
            const RenderLimits &limits, std::string &output, RenderError &error, std::vector<Problem> *problems,
            const std::vector<Value> *variables) {
    try {
        std::vector<Problem> found;
        output = Interpreter(source, data, format, dialect, limits, problems ? &found : nullptr, variables).run(source.root());
        if (problems != nullptr) *problems = std::move(found);
        return true;
    } catch (const Failure &failure) {
        error.kind = failure.kind;
        error.position = source.position(failure.offset);
        error.message = failure.message;
        return false;
    }
}

} // namespace templater
