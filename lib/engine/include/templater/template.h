#pragma once

#include "templater/ast.h"

#include <chrono>
#include <cstdint>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace templater {

// A place in a template. Both count from 1, and columns count code points.
struct Position {
    std::size_t line = 1;
    std::size_t column = 1;
};

// Where and why a template is invalid.
struct TemplateError {
    enum class Kind : std::uint8_t {
        invalid,  // the template is not valid
        deadline, // parsing ran past its deadline: `position` is where it stopped
    };

    // Why an invalid template is invalid.
    enum class Reason : std::uint8_t {
        syntax,           // it does not follow the grammar, or misuses a helper
        unknown_helper,   // it calls a helper that does not exist
        unknown_variable, // it names an @ variable that is not permitted
        unsupported,      // it uses what Handlebars has and we do not: partials, decorators, raw blocks, log
        too_deep,         // blocks and subexpressions are nested more deeply than allowed
    };

    Kind kind = Kind::invalid;
    Reason reason = Reason::syntax; // when `kind` is invalid
    Position position;
    std::string message;
};

// A parsed template, which owns its source text and its AST.
class Template {
public:
    static constexpr std::size_t default_max_nesting = 64;
    // An upper bound on the stack that parsing and rendering use for each
    // level of nesting, the only part of either that recurses. Measured at
    // about 1 KiB at most, under ASan; a test keeps it honest.
    static constexpr std::size_t stack_per_nesting_level = 4096;

    Template();
    ~Template();
    Template(Template &&) noexcept;
    Template &operator=(Template &&) noexcept;

    // Parses `source`, which must be valid UTF-8. Blocks and subexpressions may
    // be nested up to `max_nesting` deep, counted together. On failure, returns
    // false, sets `error` and leaves this template unchanged. The size is
    // limited only to 4 GiB. Parsing takes time linear in the size, and
    // `deadline` is a backstop, checked now and then. `variables` are the names
    // of the @ variables that a render may supply besides the built-in ones:
    // `@name` refers to the variable at that index. Any other @ name is
    // invalid.
    bool parse(std::string source, TemplateError &error, std::size_t max_nesting = default_max_nesting,
               std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max(),
               const std::vector<std::string> &variables = {});

    // The first statement. Null for an empty template.
    const Statement *root() const;

    // The source text. Empty for an empty template.
    std::string_view source() const;

    // How many block parameters are ever in scope together.
    std::size_t slot_count() const;

    // The memory this template holds: its storage, the heap memory of its
    // source, and the chunks of its AST's arena, which are allocated from the
    // default memory resource at the time it was parsed. 0 if it holds none.
    std::size_t memory_bytes() const;

    // The place of an offset found in the AST.
    Position position(std::size_t offset) const;

private:
    struct Storage;
    std::unique_ptr<Storage> storage_;
};

} // namespace templater
