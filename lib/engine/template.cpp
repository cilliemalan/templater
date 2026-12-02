#include "templater/template.h"

#include "utf8.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstring>
#include <memory_resource>
#include <new>
#include <system_error>
#include <utility>
#include <vector>

namespace templater {

namespace {

constexpr std::uint32_t unlimited = UINT32_MAX;

struct HelperInfo {
    std::string_view name;
    Helper helper;
    std::uint32_t min_arguments, max_arguments;
    bool block;              // usable as a block
    bool value;              // usable as output or as a subexpression
    std::size_t block_params; // the most it can supply
};

constexpr HelperInfo helpers[] = {
    {"if", Helper::if_, 1, 1, true, false, 0},
    {"unless", Helper::unless, 1, 1, true, false, 0},
    {"each", Helper::each, 1, 1, true, false, 2},
    {"with", Helper::with, 1, 1, true, false, 1},
    {"lookup", Helper::lookup, 2, 2, false, true, 0},
    {"equals", Helper::equals, 2, 2, true, true, 0},
    {"notEquals", Helper::not_equals, 2, 2, true, true, 0},
    {"greaterThan", Helper::greater_than, 2, 2, true, true, 0},
    {"lessThan", Helper::less_than, 2, 2, true, true, 0},
    {"and", Helper::and_, 2, unlimited, true, true, 0},
    {"or", Helper::or_, 2, unlimited, true, true, 0},
    {"length", Helper::length, 1, 1, false, true, 0},
    {"insert", Helper::insert, 2, 2, false, true, 0},
    {"formatDate", Helper::format_date, 2, 3, false, true, 0},
};

// A plain section is a loop when its value is an array.
constexpr std::size_t section_block_params = 2;

const HelperInfo *find_helper(std::string_view name) {
    for (const HelperInfo &info : helpers) {
        if (info.name == name) return &info;
    }
    return nullptr;
}

bool takes_hash(Helper helper, std::string_view name) {
    return (helper == Helper::if_ || helper == Helper::unless) && name == "includeZero";
}

// For error messages: text from the template, shortened.
std::string quoted(std::string_view text) {
    constexpr std::size_t max = 60;
    std::string result = "\"";
    if (text.size() <= max) {
        result += text;
    } else {
        std::size_t end = max;
        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
        (result += text.substr(0, end)) += "...";
    }
    return result += '"';
}

// Thrown by the parser, and caught in Template::parse().
struct Failure {
    std::size_t offset;
    std::string message;
    TemplateError::Kind kind = TemplateError::Kind::invalid;
    TemplateError::Reason reason = TemplateError::Reason::syntax;
};

using Reason = TemplateError::Reason;

[[noreturn]] void fail(std::size_t offset, std::string message, Reason reason = Reason::syntax) {
    throw Failure{offset, std::move(message), TemplateError::Kind::invalid, reason};
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

struct Token {
    enum class Kind {
        id,        // also `.` and `..`
        bracketed, // [segment], without the brackets
        separator,
        at,
        equals,
        string, // without the quotes
        number,
        true_,
        false_,
        null,
        undefined,
        open_call,
        close_call,
        open_params, // as |
        close_params,
        close,
        close_unescaped,
    };

    Kind kind = Kind::close;
    std::size_t begin = 0, end = 0;
    std::string_view text;
    bool escaped = false; // `text` contains backslashes to resolve
    bool strip = false;   // a close with a ~
};

// Follows the lexer, grammar and whitespace control of Handlebars 4.7, without
// building the parts that are not supported.
class Parser {
public:
    Parser(std::string_view source, std::pmr::memory_resource &memory, std::size_t max_nesting,
           std::chrono::steady_clock::time_point deadline, const std::vector<std::string> &variables)
        : source_(source), memory_(memory), max_nesting_(max_nesting), deadline_(deadline), variables_(variables) {}

    const Statement *parse() {
        const Statement *root = nullptr;
        tail_ = &root;
        bool escaped = false;
        // Each turn reads one text or one tag, in time linear in its length.
        std::size_t turns = 0;
        while (at_ < source_.size()) {
            if (++turns % deadline_interval == 0 && std::chrono::steady_clock::now() >= deadline_) {
                throw Failure{at_, "parsing took longer than the time allowed", TemplateError::Kind::deadline};
            }
            if (escaped || !starts("{{")) {
                escaped = content(escaped);
            } else {
                tag();
            }
        }
        // A standalone tag can also end at the end of the template.
        if (edge_.standalone) trim_line_end();
        if (!frames_.empty()) {
            fail(frames_.back().offset, "block " + quoted(frames_.back().name) + " is never closed");
        }
        return root;
    }

    std::size_t slot_count() const { return max_slots_; }

private:
    using Tail = const Statement **;

    // An open block.
    struct Frame {
        std::size_t offset;
        std::string_view name; // the path as written, to match with the closing tag
        Tail tail;             // where to continue when it closes
        Block *block;
        Clause *clause;    // the one being parsed
        std::size_t scope; // how many block parameters are in scope outside it
        bool inverted;     // {{^x}}
        bool final;        // the final `else` has been seen
    };

    // What whitespace control needs to know about the point just passed.
    struct Edge {
        Text *before = nullptr;    // the text before the last tag, if any
        bool strip = false;        // the last tag ended in ~
        bool standalone = false;   // the last tag is alone on its line, so far
    };

    template <typename T> T *make() { return new (memory_.allocate(sizeof(T), alignof(T))) T(); }

    template <typename T> T *make_expression(Expression::Kind kind, std::size_t offset) {
        T *const node = make<T>();
        node->kind = kind;
        node->offset = static_cast<std::uint32_t>(offset);
        return node;
    }

    template <typename T> T *append(Statement::Kind kind) {
        T *const node = make<T>();
        node->kind = kind;
        *tail_ = node;
        tail_ = &node->next;
        return node;
    }

    bool starts(std::string_view prefix) const { return source_.compare(at_, prefix.size(), prefix) == 0; }
    char peek(std::size_t ahead = 0) const {
        return at_ + ahead < source_.size() ? source_[at_ + ahead] : '\0';
    }
    bool skip(char c) {
        if (at_ >= source_.size() || source_[at_] != c) return false;
        ++at_;
        return true;
    }
    void skip_spaces() {
        while (const std::size_t length = utf8::space_at(source_, at_)) at_ += length;
    }

    // --- Text and whitespace control

    // Reads text up to the next tag or escaped tag. `escaped` when it begins
    // with a tag that a backslash escaped. Returns whether one follows.
    bool content(bool escaped) {
        const std::size_t begin = at_;
        std::size_t end;
        bool escapes_next = false;
        if (escaped) {
            end = source_.find("{{", begin + 2);
            at_ = std::min(end, source_.size());
            if (end != std::string_view::npos) {
                // The next round handles these backslashes.
                for (int i = 0; i < 2 && at_ > begin + 2 && source_[at_ - 1] == '\\'; ++i) --at_;
            }
            end = at_;
        } else {
            end = source_.find("{{", begin);
            at_ = end = std::min(end, source_.size());
            if (at_ < source_.size()) {
                const std::string_view text = source_.substr(begin, end - begin);
                if (text.size() >= 2 && text.substr(text.size() - 2) == "\\\\") {
                    --end; // an escaped backslash, then a tag
                } else if (!text.empty() && text.back() == '\\') {
                    --end;
                    escapes_next = true;
                }
            }
        }
        if (end > begin) add_text(source_.substr(begin, end - begin), at_ == source_.size());
        return escapes_next;
    }

    void add_text(std::string_view text, bool last) {
        Text *const node = append<Text>(Statement::Kind::text);
        node->text = text;
        if (edge_.standalone && begins_with_line_end(text, last)) {
            trim_line_end();
            std::size_t n = 0;
            while (n < text.size() && (text[n] == ' ' || text[n] == '\t')) ++n;
            if (n < text.size() && text[n] == '\r') ++n;
            if (n < text.size() && text[n] == '\n') ++n;
            node->text.remove_prefix(n);
        }
        if (edge_.strip) {
            std::size_t n = 0;
            while (const std::size_t length = utf8::space_at(node->text, n)) n += length;
            node->text.remove_prefix(n);
        }
        edge_ = {};
        last_text_ = node;
        last_original_ = text;
        last_is_first_ = !started_;
        started_ = true;
    }

    // Whether there is only whitespace on the rest of the line, judged by the
    // text after a tag. `last` if that is all there is.
    static bool begins_with_line_end(std::string_view text, bool last) {
        std::size_t n = 0;
        while (const std::size_t length = utf8::space_at(text, n)) {
            if (text[n] == '\n') return true;
            n += length;
        }
        return last && n == text.size();
    }

    // Whether there is only whitespace on the line so far.
    bool at_line_start() const {
        if (last_text_ == nullptr) return !started_;
        std::size_t n = last_original_.size();
        while (const std::size_t length = utf8::space_before(last_original_, n)) {
            n -= length;
            if (last_original_[n] == '\n') return true;
        }
        return last_is_first_ && n == 0;
    }

    void trim_line_end() {
        if (edge_.before == nullptr) return;
        std::string_view &text = edge_.before->text;
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    }

    // Applies the whitespace control of a tag that has just been read.
    void finish_tag(bool strip_before, bool strip_after, bool can_stand_alone) {
        Edge edge;
        edge.before = last_text_;
        edge.strip = strip_after;
        edge.standalone = can_stand_alone && at_line_start();
        if (strip_before && last_text_ != nullptr) {
            std::string_view &text = last_text_->text;
            while (const std::size_t n = utf8::space_before(text, text.size())) text.remove_suffix(n);
        }
        edge_ = edge;
        last_text_ = nullptr;
        started_ = true;
    }

    // --- Tags

    void tag() {
        const std::size_t begin = at_;
        tag_ = begin;
        if (starts("{{{{")) fail(begin, "raw blocks are not supported", Reason::unsupported);
        at_ += 2;
        const bool strip = skip('~');
        switch (peek()) {
        case '!': comment(begin, strip); return;
        case '>': fail(begin, "partials are not supported", Reason::unsupported);
        case '*': fail(begin, "decorators are not supported", Reason::unsupported);
        case '#':
            ++at_;
            if (peek() == '>') fail(begin, "partials are not supported", Reason::unsupported);
            if (peek() == '*') fail(begin, "decorators and inline partials are not supported", Reason::unsupported);
            open_block(begin, strip, false);
            return;
        case '/':
            ++at_;
            close_block(begin, strip);
            return;
        case '^':
            ++at_;
            if (closes_here()) {
                else_tag(begin, strip);
            } else {
                open_block(begin, strip, true);
            }
            return;
        case '{':
            ++at_;
            output(strip, false, Token::Kind::close_unescaped);
            return;
        case '&':
            ++at_;
            output(strip, false, Token::Kind::close);
            return;
        default: break;
        }
        skip_spaces();
        if (starts("else")) {
            const char after = peek(4);
            if (after == '~' || after == '}' || utf8::space_at(source_, at_ + 4) != 0) {
                at_ += 4;
                if (closes_here()) {
                    else_tag(begin, strip);
                } else {
                    else_chain(begin, strip);
                }
                return;
            }
        }
        output(strip, true, Token::Kind::close);
    }

    // Whether only the end of the tag is left.
    bool closes_here() {
        skip_spaces();
        return starts("}}") || starts("~}}");
    }

    void comment(std::size_t begin, bool strip) {
        const bool dashed = source_.compare(at_, 3, "!--") == 0;
        // The closing dashes may be the opening ones.
        std::size_t end = source_.find("}}", at_ + 1);
        if (dashed) {
            const auto closes = [this](std::size_t i) {
                if (source_[i - 1] == '~') --i;
                return source_[i - 1] == '-' && source_[i - 2] == '-';
            };
            while (end != std::string_view::npos && !closes(end)) end = source_.find("}}", end + 1);
        }
        if (end == std::string_view::npos) fail(begin, "comment is never closed");
        at_ = end + 2;
        finish_tag(strip, source_[end - 1] == '~', true);
    }

    void output(bool strip, bool escape, Token::Kind closer) {
        next();
        const Expression *const expression = head(false, nullptr);
        expect_close(closer);
        const bool strip_after = token_.strip;
        at_ = token_.end;
        finish_tag(strip, strip_after, false);
        Output *const node = append<Output>(Statement::Kind::output);
        node->expression = expression;
        node->escape = escape;
    }

    void open_block(std::size_t begin, bool strip, bool inverted) {
        next();
        std::string_view name;
        const Expression *const subject = head(true, &name);
        check_nesting(begin, 1);
        Frame frame{};
        frame.offset = begin;
        frame.name = name;
        frame.scope = params_.size();
        frame.inverted = inverted;
        frame.clause = make<Clause>();
        frame.clause->offset = static_cast<std::uint32_t>(begin);
        frame.clause->subject = subject;
        frame.block = append<Block>(Statement::Kind::block);
        frame.block->clauses = frame.clause;
        frame.tail = tail_;
        frames_.push_back(frame);
        if (inverted && token_.kind == Token::Kind::open_params) {
            fail(token_.begin, "an inverted block cannot have block parameters");
        }
        block_params(*frame.clause);
        end_block_tag(strip);
        tail_ = &frame.clause->body;
    }

    // The final {{else}} or {{^}}.
    void else_tag(std::size_t begin, bool strip) {
        begin_clause(begin, nullptr);
        frames_.back().final = true;
        // Not read as a token, since a } can follow as text.
        const bool strip_after = skip('~');
        at_ += 2;
        finish_tag(strip, strip_after, true);
    }

    void else_chain(std::size_t begin, bool strip) {
        check_else(begin);
        if (frames_.back().inverted) fail(begin, "an inverted block can only have a plain else");
        params_.resize(frames_.back().scope);
        // The tag of the block is not inside the block, as when it was opened.
        in_chain_ = true;
        next();
        const Expression *const subject = head(true, nullptr);
        in_chain_ = false;
        begin_clause(begin, subject);
        block_params(*frames_.back().clause);
        end_block_tag(strip);
    }

    void check_else(std::size_t begin) const {
        if (frames_.empty()) fail(begin, "else outside of a block");
        if (frames_.back().final) fail(begin, "nothing but the end of the block can follow its final else");
    }

    void begin_clause(std::size_t begin, const Expression *subject) {
        check_else(begin);
        Frame &frame = frames_.back();
        params_.resize(frame.scope);
        Clause *const clause = make<Clause>();
        clause->offset = static_cast<std::uint32_t>(begin);
        clause->subject = subject;
        frame.clause->next = clause;
        frame.clause = clause;
        tail_ = &clause->body;
    }

    void close_block(std::size_t begin, bool strip) {
        next();
        const std::size_t name_begin = token_.begin;
        std::size_t name_end = name_begin;
        simple_expression(false, &name_end);
        const std::string_view name = source_.substr(name_begin, name_end - name_begin);
        expect_close(Token::Kind::close);
        if (frames_.empty()) fail(begin, "there is no block to close");
        const Frame &frame = frames_.back();
        if (frame.name != name) {
            fail(begin, quoted(name) + " cannot close the block " + quoted(frame.name));
        }
        if (frame.inverted) invert(frame);
        params_.resize(frame.scope);
        tail_ = frame.tail;
        frames_.pop_back();
        end_block_tag(strip);
    }

    // Makes the body of {{^x}} what is rendered when the subject is falsy.
    void invert(const Frame &frame) {
        Clause *const first = const_cast<Clause *>(frame.block->clauses);
        if (frame.clause != first) {
            std::swap(first->body, frame.clause->body);
            return;
        }
        Clause *const otherwise = make<Clause>();
        otherwise->offset = first->offset;
        otherwise->body = std::exchange(first->body, nullptr);
        first->next = otherwise;
    }

    void end_block_tag(bool strip) {
        expect_close(Token::Kind::close);
        at_ = token_.end;
        finish_tag(strip, token_.strip, true);
    }

    // Reads `as |a b|`, if it is there, into the clause.
    void block_params(Clause &clause) {
        clause.first_slot = static_cast<std::uint32_t>(params_.size());
        if (token_.kind != Token::Kind::open_params) return;

        std::size_t supplied = section_block_params;
        if (clause.subject->kind == Expression::Kind::call) {
            const Helper helper = static_cast<const Call *>(clause.subject)->helper;
            for (const HelperInfo &info : helpers) {
                if (info.helper == helper) supplied = info.block_params;
            }
        }
        const std::size_t begin = token_.begin;
        for (next(); token_.kind != Token::Kind::close_params; next()) {
            if (token_.kind != Token::Kind::id || token_.text[0] == '.') {
                fail(token_.begin, "expected the name of a block parameter");
            }
            if (clause.slot_count == supplied) {
                fail(token_.begin, "this block has only " + std::to_string(supplied) + " block parameters");
            }
            for (std::size_t i = clause.first_slot; i < params_.size(); ++i) {
                if (params_[i] == token_.text) fail(token_.begin, "block parameter is named twice");
            }
            params_.push_back(token_.text);
            ++clause.slot_count;
        }
        if (clause.slot_count == 0) fail(begin, "expected the name of a block parameter");
        max_slots_ = std::max(max_slots_, params_.size());
        next();
    }

    // --- Expressions. On entry the current token is the first of the
    // expression, and on return it is the first one after it.

    // The content of a tag: a helper call, or a value. `name` receives the
    // source of what is called or read.
    const Expression *head(bool block, std::string_view *name) {
        const std::size_t begin = token_.begin;
        std::size_t end = begin;
        bool helper_name = false;
        Expression *const value = simple_expression(true, &end, &helper_name);
        if (name != nullptr) *name = source_.substr(begin, end - begin);
        if (begins_argument() || token_.kind == Token::Kind::equals) {
            return call(*value, helper_name, block, false);
        }
        // A bare name is data, even if it is the name of a helper. But a block
        // helper without its argument can only be a mistake.
        if (block && helper_name) {
            const HelperInfo *const info = find_helper(static_cast<const Path *>(value)->segments->name);
            if (info != nullptr && info->block) return call(*value, helper_name, block, false);
        }
        resolve(static_cast<Path &>(*value));
        return value;
    }

    bool begins_argument() const {
        switch (token_.kind) {
        case Token::Kind::id:
        case Token::Kind::bracketed:
        case Token::Kind::at:
        case Token::Kind::string:
        case Token::Kind::number:
        case Token::Kind::true_:
        case Token::Kind::false_:
        case Token::Kind::null:
        case Token::Kind::undefined:
        case Token::Kind::open_call: return true;
        default: return false;
        }
    }

    // The arguments of a call of `callee`, which has just been read.
    const Expression *call(const Expression &callee, bool helper_name, bool block, bool subexpression) {
        if (!helper_name) fail(callee.offset, "only a helper can have arguments");
        const std::string_view name = static_cast<const Path &>(callee).segments->name;
        const HelperInfo *const info = find_helper(name);
        if (info == nullptr) {
            if (name == "log") fail(callee.offset, "the helper \"log\" is not supported", Reason::unsupported);
            fail(callee.offset, "unknown helper " + quoted(name), Reason::unknown_helper);
        }
        if (block && !info->block) fail(callee.offset, quoted(name) + " cannot be used as a block");
        if (!block && !info->value) {
            fail(callee.offset, quoted(name) + (subexpression ? " cannot be used as a subexpression"
                                                              : " can only be used as a block"));
        }

        Call *const node = make_expression<Call>(Expression::Kind::call, callee.offset);
        node->helper = info->helper;
        const Expression **tail = &node->arguments;
        const HashArgument **hash_tail = &node->hash;
        while (begins_argument()) {
            const Token first = token_;
            if (first.kind == Token::Kind::id || first.kind == Token::Kind::bracketed) {
                const std::size_t resume = at_;
                next();
                if (token_.kind == Token::Kind::equals) {
                    hash_tail = hash_argument(*node, *info, text_of(first), first.begin, hash_tail);
                    continue;
                }
                token_ = first;
                at_ = resume;
            }
            if (node->hash != nullptr) fail(first.begin, "positional arguments must come before named ones");
            Expression *const argument = this->argument();
            ++node->argument_count;
            *tail = argument;
            tail = &argument->next;
        }
        if (node->argument_count < info->min_arguments || node->argument_count > info->max_arguments) {
            std::string expected = std::to_string(info->min_arguments);
            if (info->max_arguments == unlimited) {
                expected += " or more";
            } else if (info->max_arguments != info->min_arguments) {
                expected += " to " + std::to_string(info->max_arguments);
            }
            fail(callee.offset, quoted(name) + " takes " + expected +
                                    (expected == "1" ? " argument" : " arguments") + ", not " +
                                    std::to_string(node->argument_count));
        }
        return node;
    }

    const HashArgument **hash_argument(Call &node, const HelperInfo &info, std::string_view name,
                                       std::size_t begin, const HashArgument **tail) {
        if (!takes_hash(info.helper, name)) {
            fail(begin, quoted(info.name) + " has no argument named " + quoted(name));
        }
        for (const HashArgument *other = node.hash; other != nullptr; other = other->next) {
            if (other->name == name) fail(begin, "argument " + quoted(name) + " is given twice");
        }
        next();
        HashArgument *const hash = make<HashArgument>();
        hash->name = name;
        hash->value = argument();
        *tail = hash;
        return &hash->next;
    }

    Expression *argument() {
        if (token_.kind != Token::Kind::open_call) {
            Expression *const value = simple_expression(false, nullptr);
            if (value->kind == Expression::Kind::path) resolve(static_cast<Path &>(*value));
            return value;
        }
        const std::size_t begin = token_.begin;
        check_nesting(begin, ++calls_);
        next();
        bool helper_name = false;
        const Expression *const callee = simple_expression(true, nullptr, &helper_name);
        Expression *const node = const_cast<Expression *>(call(*callee, helper_name, false, true));
        if (token_.kind != Token::Kind::close_call) fail_unexpected(") to end the subexpression");
        --calls_;
        next();
        return node;
    }

    // A path or a literal. With `literal_is_path` a literal is the name of a
    // field, as in `{{"a b"}}`. `end` receives the end of it in the source, and
    // `helper_name` whether it can be the name of a helper: a single plain name.
    Expression *simple_expression(bool literal_is_path, std::size_t *end, bool *helper_name = nullptr) {
        if (token_.kind == Token::Kind::id || token_.kind == Token::Kind::bracketed ||
            token_.kind == Token::Kind::at) {
            return path(end, helper_name);
        }
        const Token token = token_;
        Value value;
        switch (token.kind) {
        case Token::Kind::string: value = Value::string(text_of(token)); break;
        case Token::Kind::number: value = number(token); break;
        case Token::Kind::true_: value = Value::boolean(true); break;
        case Token::Kind::false_: value = Value::boolean(false); break;
        case Token::Kind::null: value = Value::null(); break;
        case Token::Kind::undefined: break;
        default: fail_unexpected("a name or a value");
        }
        if (end != nullptr) *end = token.end;
        next();
        if (literal_is_path) {
            Path *const node = make_expression<Path>(Expression::Kind::path, token.begin);
            Segment *const segment = make<Segment>();
            segment->name = token.kind == Token::Kind::string ? value.as_string() : token.text;
            node->segments = segment;
            node->name = segment->name;
            if (helper_name != nullptr) *helper_name = true;
            block_param_allowed_ = true;
            return node;
        }
        Literal *const node = make_expression<Literal>(Expression::Kind::literal, token.begin);
        node->value = value;
        return node;
    }

    Path *path(std::size_t *end, bool *helper_name) {
        Path *const node = make_expression<Path>(Expression::Kind::path, token_.begin);
        const bool at = token_.kind == Token::Kind::at;
        if (at) next();
        bool scoped = false; // begins with this, . or ..
        const Segment **tail = &node->segments;
        std::size_t count = 0;
        while (true) {
            if (token_.kind != Token::Kind::id && token_.kind != Token::Kind::bracketed) {
                fail_unexpected("a name");
            }
            const std::string_view name = token_.text;
            if (token_.kind == Token::Kind::id && (name == "this" || name == "." || name == "..")) {
                if (count > 0) fail(token_.begin, quoted(name) + " can only be at the start of a path");
                scoped = true;
                if (name == "..") ++node->depth;
                node->name = name;
            } else {
                Segment *const segment = make<Segment>();
                segment->name = text_of(token_);
                node->name = segment->name;
                *tail = segment;
                tail = &segment->next;
                ++count;
            }
            if (end != nullptr) *end = token_.end;
            next();
            if (token_.kind != Token::Kind::separator) break;
            next();
        }
        if (at) data_variable(*node);
        if (helper_name != nullptr) *helper_name = !at && !scoped && count == 1;
        block_param_allowed_ = !at && !scoped;
        return node;
    }

    void data_variable(Path &node) const {
        if (node.segments == nullptr) fail(node.offset, "expected a name after @");
        const std::string_view name = node.segments->name;
        if (name == "root") {
            node.root = Path::Root::data;
        } else if (name == "index") {
            node.root = Path::Root::index;
        } else if (name == "key") {
            node.root = Path::Root::key;
        } else if (name == "first") {
            node.root = Path::Root::first;
        } else if (name == "last") {
            node.root = Path::Root::last;
        } else if (const auto found = std::find(variables_.begin(), variables_.end(), name);
                   found != variables_.end()) {
            node.root = Path::Root::variable;
            node.slot = static_cast<std::uint32_t>(found - variables_.begin());
        } else {
            fail(node.offset, "unknown variable " + quoted("@" + std::string(name.substr(0, 60))),
                 Reason::unknown_variable);
        }
        node.segments = node.segments->next;
    }

    // Lets the path begin with a block parameter.
    void resolve(Path &node) {
        if (!block_param_allowed_ || node.root != Path::Root::context || node.segments == nullptr) return;
        for (std::size_t i = params_.size(); i-- > 0;) {
            if (params_[i] != node.segments->name) continue;
            node.root = Path::Root::block_param;
            node.slot = static_cast<std::uint32_t>(i);
            node.segments = node.segments->next;
            return;
        }
    }

    Value number(const Token &token) const {
        const std::string_view text = token.text;
        double value = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec == std::errc::result_out_of_range) {
            // Too small is zero, but too large is an error, as in data.
            const std::size_t digit = text.find_first_not_of("-0");
            if (digit < text.find('.')) fail(token.begin, "number is too large");
            value = 0;
        }
        // As in data, 64-bit integers stay exact.
        const bool negative = text[0] == '-';
        std::uint64_t magnitude = 0;
        const auto integer =
            std::from_chars(text.data() + (negative ? 1 : 0), text.data() + text.size(), magnitude);
        constexpr std::uint64_t max_exact = std::uint64_t{1} << 53;
        constexpr std::uint64_t max_negative = std::uint64_t{1} << 63;
        const bool whole = integer.ec == std::errc() && integer.ptr == text.data() + text.size();
        if (whole && magnitude > max_exact && (!negative || magnitude <= max_negative) &&
            text[negative ? 1 : 0] != '0') {
            return Value::number(value, text);
        }
        return Value::number(value);
    }

    // `levels` more than the open blocks.
    void check_nesting(std::size_t offset, std::size_t levels) const {
        const std::size_t open = frames_.size() - (in_chain_ ? 1 : 0);
        if (open + levels > max_nesting_) {
            fail(offset, "blocks and subexpressions are nested more than " + std::to_string(max_nesting_) +
                             " deep",
                 Reason::too_deep);
        }
    }

    // --- Tokens

    // The text of a string or name, with its escapes resolved.
    std::string_view text_of(const Token &token) {
        if (!token.escaped) return token.text;
        char *const copy = static_cast<char *>(memory_.allocate(token.text.size(), 1));
        std::size_t size = 0;
        const bool brackets = token.kind == Token::Kind::bracketed;
        const char quote = source_[token.begin];
        for (std::size_t i = 0; i < token.text.size(); ++i) {
            if (token.text[i] == '\\' && i + 1 < token.text.size()) {
                const char c = token.text[i + 1];
                if (brackets ? c == ']' || c == '\\' : c == quote) ++i;
            }
            copy[size++] = token.text[i];
        }
        return {copy, size};
    }

    void expect_close(Token::Kind kind) const {
        if (token_.kind == kind) return;
        fail_unexpected(kind == Token::Kind::close ? "}} to end the tag" : "}}} to end the tag");
    }

    [[noreturn]] void fail_unexpected(const std::string &expected) const {
        fail(token_.begin, "expected " + expected + ", not " +
                               quoted(source_.substr(token_.begin, token_.end - token_.begin)));
    }

    bool id_char(std::size_t at) const {
        if (at >= source_.size()) return false;
        const char c = source_[at];
        if (static_cast<unsigned char>(c) < 0x80) {
            constexpr std::string_view excluded("!\"#%&'()*+,./;<=>@[\\]^`{|}~");
            return excluded.find(c) == std::string_view::npos && utf8::space_at(source_, at) == 0;
        }
        return utf8::space_at(source_, at) == 0;
    }

    bool any_at(std::size_t at, std::string_view characters) const {
        return at < source_.size() && (characters.find(source_[at]) != std::string_view::npos ||
                                       utf8::space_at(source_, at) != 0);
    }
    bool ends_id(std::size_t at) const { return any_at(at, "=~}/.)|]"); }
    bool ends_literal(std::size_t at) const { return any_at(at, "~})]"); }

    void set(Token::Kind kind, std::size_t end) {
        token_.kind = kind;
        token_.end = end;
        token_.text = source_.substr(token_.begin, end - token_.begin);
        at_ = end;
    }

    // Reads the next token of the tag.
    void next() {
        skip_spaces();
        token_ = {};
        token_.begin = at_;
        if (at_ >= source_.size()) fail(tag_, "tag is never closed");

        const std::size_t strip = peek() == '~' ? 1 : 0;
        if (source_.compare(at_ + strip, 2, "}}") == 0 && !(strip == 0 && peek(2) == '}')) {
            token_.strip = strip != 0;
            set(Token::Kind::close, at_ + strip + 2);
            return;
        }
        const char c = peek();
        switch (c) {
        case '}': {
            const std::size_t inner = peek(1) == '~' ? 1 : 0;
            if (source_.compare(at_ + 1 + inner, 2, "}}") != 0) break;
            token_.strip = inner != 0;
            set(Token::Kind::close_unescaped, at_ + inner + 3);
            return;
        }
        case '(': set(Token::Kind::open_call, at_ + 1); return;
        case ')': set(Token::Kind::close_call, at_ + 1); return;
        case '=': set(Token::Kind::equals, at_ + 1); return;
        case '@': set(Token::Kind::at, at_ + 1); return;
        case '|': set(Token::Kind::close_params, at_ + 1); return;
        case '/': set(Token::Kind::separator, at_ + 1); return;
        case '.':
            if (peek(1) == '.') {
                set(Token::Kind::id, at_ + 2);
            } else if (any_at(at_ + 1, "=~}/.)|")) {
                set(Token::Kind::id, at_ + 1);
            } else {
                set(Token::Kind::separator, at_ + 1);
            }
            return;
        case '"':
        case '\'': delimited(Token::Kind::string, c, "string is never closed"); return;
        case '[': delimited(Token::Kind::bracketed, ']', "[ is never closed"); return;
        default: break;
        }
        if (is_digit(c) || (c == '-' && is_digit(peek(1)))) {
            if (const std::size_t end = number_end()) {
                set(Token::Kind::number, end);
                return;
            }
        }
        std::size_t end = at_;
        while (id_char(end)) ++end;
        if (end == at_ || (end < source_.size() && !ends_id(end))) {
            std::size_t length = 1;
            while (end + length < source_.size() &&
                   (static_cast<unsigned char>(source_[end + length]) & 0xC0) == 0x80) {
                ++length;
            }
            fail(end, "unexpected " + quoted(source_.substr(end, length)));
        }
        if (end == source_.size()) fail(tag_, "tag is never closed");
        const std::string_view text = source_.substr(at_, end - at_);
        if (text == "as") {
            std::size_t bar = end;
            while (const std::size_t length = utf8::space_at(source_, bar)) bar += length;
            if (bar > end && bar < source_.size() && source_[bar] == '|') {
                set(Token::Kind::open_params, bar + 1);
                return;
            }
        }
        Token::Kind kind = Token::Kind::id;
        if (ends_literal(end)) {
            if (text == "true") kind = Token::Kind::true_;
            if (text == "false") kind = Token::Kind::false_;
            if (text == "null") kind = Token::Kind::null;
            if (text == "undefined") kind = Token::Kind::undefined;
        }
        set(kind, end);
    }

    // The end of the number that begins here, or 0 if it is something else.
    std::size_t number_end() const {
        std::size_t end = at_ + 1; // a digit or a minus
        while (end < source_.size() && is_digit(source_[end])) ++end;
        if (end + 1 < source_.size() && source_[end] == '.' && is_digit(source_[end + 1])) {
            ++end;
            while (end < source_.size() && is_digit(source_[end])) ++end;
        }
        return ends_literal(end) ? end : 0;
    }

    // Reads text up to `close`, which a backslash escapes.
    void delimited(Token::Kind kind, char close, const char *unclosed) {
        std::size_t end = at_ + 1;
        for (;; ++end) {
            if (end >= source_.size()) fail(token_.begin, unclosed);
            if (source_[end] == close) break;
            if (source_[end] == '\\') {
                token_.escaped = true;
                if (end + 1 < source_.size() && source_[end + 1] == close) ++end;
            }
        }
        set(kind, end + 1);
        token_.text = source_.substr(token_.begin + 1, end - token_.begin - 1);
    }

    const std::string_view source_;
    std::pmr::memory_resource &memory_;
    const std::size_t max_nesting_;
    const std::chrono::steady_clock::time_point deadline_;
    const std::vector<std::string> &variables_; // the permitted @ names, by slot
    // How many texts and tags to read between looks at the clock.
    static constexpr std::size_t deadline_interval = 256;

    std::size_t at_ = 0;  // the next byte to read
    std::size_t tag_ = 0; // where the current tag begins
    Token token_;
    std::size_t calls_ = 0; // open subexpressions
    bool in_chain_ = false; // in the tag of an `else if`
    bool block_param_allowed_ = false; // for the path just read

    Tail tail_ = nullptr; // where the next statement goes
    std::vector<Frame> frames_;
    std::vector<std::string_view> params_; // block parameters in scope, by slot
    std::size_t max_slots_ = 0;

    bool started_ = false; // there has been any text or tag
    Edge edge_;
    // The text just before the current tag, or null if a tag (or nothing) is.
    Text *last_text_ = nullptr;
    std::string_view last_original_; // before any whitespace control
    bool last_is_first_ = false;     // it begins the template
};

Position position_in(std::string_view source, std::size_t offset) {
    const std::string_view before = source.substr(0, offset);
    const std::size_t line_break = before.rfind('\n');
    Position position;
    position.line += static_cast<std::size_t>(std::count(before.begin(), before.end(), '\n'));
    position.column += utf8::count(line_break == std::string_view::npos ? before : before.substr(line_break + 1));
    return position;
}

// Hands out memory from the default resource at the time it was made, and
// counts the bytes that are out.
class CountingResource final : public std::pmr::memory_resource {
public:
    std::size_t bytes() const { return bytes_; }

private:
    void *do_allocate(std::size_t bytes, std::size_t alignment) override {
        void *p = upstream_->allocate(bytes, alignment);
        bytes_ += bytes;
        return p;
    }
    void do_deallocate(void *p, std::size_t bytes, std::size_t alignment) override {
        upstream_->deallocate(p, bytes, alignment);
        bytes_ -= bytes;
    }
    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }

    std::pmr::memory_resource *upstream_ = std::pmr::get_default_resource();
    std::size_t bytes_ = 0;
};

} // namespace

struct Template::Storage {
    std::string source;
    // Declared before the arena, which returns its chunks to it.
    CountingResource chunks;
    std::pmr::monotonic_buffer_resource memory{&chunks};
    const Statement *root = nullptr;
    std::size_t slot_count = 0;
};

Template::Template() = default;
Template::~Template() = default;
Template::Template(Template &&) noexcept = default;
Template &Template::operator=(Template &&) noexcept = default;

bool Template::parse(std::string source, TemplateError &error, std::size_t max_nesting,
                     std::chrono::steady_clock::time_point deadline, const std::vector<std::string> &variables) {
    auto storage = std::make_unique<Storage>();
    storage->source = std::move(source);
    const std::string_view text = storage->source;
    try {
        if (text.size() > UINT32_MAX) fail(0, "template is too large");
        const std::size_t invalid = utf8::find_invalid(text);
        if (invalid != std::string_view::npos) fail(invalid, "template is not valid UTF-8");
        Parser parser(text, storage->memory, max_nesting, deadline, variables);
        storage->root = parser.parse();
        storage->slot_count = parser.slot_count();
    } catch (const Failure &failure) {
        error.kind = failure.kind;
        error.reason = failure.reason;
        error.position = position_in(text, failure.offset);
        error.message = failure.message;
        return false;
    }
    storage_ = std::move(storage);
    return true;
}

const Statement *Template::root() const { return storage_ ? storage_->root : nullptr; }

std::string_view Template::source() const { return storage_ ? std::string_view(storage_->source) : std::string_view(); }

std::size_t Template::slot_count() const { return storage_ ? storage_->slot_count : 0; }

std::size_t Template::memory_bytes() const {
    if (!storage_) return 0;
    // A short source lives inside the string, so inside `Storage`; a longer
    // one is on the heap, with room for its terminating null.
    const std::string &source = storage_->source;
    const std::size_t source_bytes = source.capacity() > std::string().capacity() ? source.capacity() + 1 : 0;
    return sizeof(Storage) + source_bytes + storage_->chunks.bytes();
}

Position Template::position(std::size_t offset) const {
    return position_in(storage_ ? std::string_view(storage_->source) : std::string_view(), offset);
}

} // namespace templater
