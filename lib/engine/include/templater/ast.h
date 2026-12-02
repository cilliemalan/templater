#pragma once

#include "templater/value.h"

#include <cstdint>
#include <string_view>

// The parsed form of a template. Every node lives as long as its Template, and
// all text refers into the template's own buffer, except for string literals
// and path segments that contain escapes.
namespace templater {

enum class Helper : std::uint8_t {
    if_,
    unless,
    each,
    with,
    lookup,
    equals,
    not_equals,
    greater_than,
    less_than,
    and_,
    or_,
    length,
    insert,
    format_date,
};

// Nodes are in lists, linked by `next`.

struct Expression {
    enum class Kind : std::uint8_t { literal, path, call };

    Kind kind;
    std::uint32_t offset; // in the template, for errors
    const Expression *next = nullptr;
};

struct Literal : Expression {
    Value value;
};

struct Segment {
    std::string_view name;
    const Segment *next = nullptr;
};

struct Path : Expression {
    enum class Root : std::uint8_t {
        context,     // this, or the context `depth` levels up from it
        data,        // @root
        index,       // these four: of the loop `depth` levels up from the innermost
        key,
        first,
        last,
        block_param, // the block parameter in slot `slot`
        variable,    // the variable that the render supplies in slot `slot`
    };

    Root root = Root::context;
    union {
        std::uint32_t depth = 0;
        std::uint32_t slot;
    };
    const Segment *segments = nullptr;
    // The last name of the path as written, such as `zz` of `o.zz`, `this` or
    // `index` of `@index`. For problem reports.
    std::string_view name;
};

struct HashArgument {
    std::string_view name;
    const Expression *value;
    const HashArgument *next = nullptr;
};

// The number of arguments, and the names in the hash, suit the helper.
struct Call : Expression {
    Helper helper;
    std::uint32_t argument_count = 0;
    const Expression *arguments = nullptr;
    const HashArgument *hash = nullptr;
};

struct Statement {
    enum class Kind : std::uint8_t { text, output, block };

    Kind kind;
    const Statement *next = nullptr;
};

struct Text : Statement {
    std::string_view text; // may be empty
};

struct Output : Statement {
    const Expression *expression;
    bool escape;
};

// One part of a block: `{{#if a}}`, `{{else if b}}` and `{{else}}` each begin a
// clause. `else if` chains are flat, so they do not add to the nesting.
struct Clause {
    std::uint32_t offset;
    // A call of a block helper, or a path for a plain section. Null for the
    // final `else`. When there is nothing to render for it, the next clause is
    // next. `{{^x}}a{{else}}b{{/x}}` parses as `{{#x}}b{{else}}a{{/x}}`.
    const Expression *subject = nullptr;
    // The slots of the block parameters. Those of different clauses may
    // coincide, but never those that are in scope together.
    std::uint32_t first_slot = 0;
    std::uint32_t slot_count = 0;
    const Statement *body = nullptr;
    const Clause *next = nullptr;
};

struct Block : Statement {
    const Clause *clauses;
};

} // namespace templater
