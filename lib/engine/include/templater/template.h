#pragma once

#include "templater/ast.h"

#include <cstddef>
#include <memory>
#include <string>

namespace templater {

// A place in a template. Both count from 1, and columns count code points.
struct Position {
    std::size_t line = 1;
    std::size_t column = 1;
};

// Where and why a template is invalid.
struct TemplateError {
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
    // limited only to 4 GiB.
    bool parse(std::string source, TemplateError &error, std::size_t max_nesting = default_max_nesting);

    // The first statement. Null for an empty template.
    const Statement *root() const;

    // How many block parameters are ever in scope together.
    std::size_t slot_count() const;

    // The place of an offset found in the AST.
    Position position(std::size_t offset) const;

private:
    struct Storage;
    std::unique_ptr<Storage> storage_;
};

} // namespace templater
