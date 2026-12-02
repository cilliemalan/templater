#pragma once

#include "templater/ast.h"

#include <string>

// Writes an AST compactly, for comparison in tests.
namespace ast_dump {

inline std::string expression(const templater::Expression *node) {
    using namespace templater;
    std::string out;
    switch (node->kind) {
    case Expression::Kind::literal: {
        const Value &value = static_cast<const Literal *>(node)->value;
        switch (value.kind()) {
        case Value::Kind::missing: return "undefined";
        case Value::Kind::null: return "null";
        case Value::Kind::string: return '"' + std::string(value.as_string()) + '"';
        default: value.print(out); return out;
        }
    }
    case Expression::Kind::path: {
        const Path &path = *static_cast<const Path *>(node);
        const auto levels = [&path] { return "^" + std::to_string(path.depth); };
        switch (path.root) {
        case Path::Root::context: out = "this" + (path.depth != 0 ? levels() : ""); break;
        case Path::Root::data: out = "@root"; break;
        case Path::Root::index: out = "@index" + (path.depth != 0 ? levels() : ""); break;
        case Path::Root::key: out = "@key" + (path.depth != 0 ? levels() : ""); break;
        case Path::Root::first: out = "@first" + (path.depth != 0 ? levels() : ""); break;
        case Path::Root::last: out = "@last" + (path.depth != 0 ? levels() : ""); break;
        case Path::Root::block_param: out = "$" + std::to_string(path.slot); break;
        case Path::Root::variable: out = "@var" + std::to_string(path.slot); break;
        }
        for (const Segment *s = path.segments; s != nullptr; s = s->next) (out += "/") += s->name;
        return out;
    }
    case Expression::Kind::call: {
        constexpr const char *names[] = {"if",     "unless",      "each",     "with", "lookup", "equals", "notEquals",
                                         "greaterThan", "lessThan", "and",  "or",     "length", "insert", "formatDate"};
        const Call &call = *static_cast<const Call *>(node);
        out = std::string("(") + names[static_cast<int>(call.helper)];
        for (const Expression *a = call.arguments; a != nullptr; a = a->next) (out += ' ') += expression(a);
        for (const HashArgument *h = call.hash; h != nullptr; h = h->next) {
            (((out += ' ') += h->name) += '=') += expression(h->value);
        }
        return out + ")";
    }
    }
    return out;
}

// Text as `<text>`, output as `{x}` or, unescaped, `{{x}}`, and a block as
// `[x: body | y: body | : body]`.
inline std::string statements(const templater::Statement *node) {
    using namespace templater;
    std::string out;
    for (; node != nullptr; node = node->next) {
        switch (node->kind) {
        case Statement::Kind::text: {
            const std::string_view text = static_cast<const Text *>(node)->text;
            if (!text.empty()) ((out += '<') += text) += '>';
            break;
        }
        case Statement::Kind::output: {
            const Output &output = *static_cast<const Output *>(node);
            out += (output.escape ? "{" : "{{") + expression(output.expression) + (output.escape ? "}" : "}}");
            break;
        }
        case Statement::Kind::block:
            out += '[';
            for (const Clause *c = static_cast<const Block *>(node)->clauses; c != nullptr; c = c->next) {
                if (c->subject != nullptr) out += expression(c->subject);
                if (c->slot_count != 0) {
                    out += " $" + std::to_string(c->first_slot) + "+" + std::to_string(c->slot_count);
                }
                out += ':' + statements(c->body);
                if (c->next != nullptr) out += '|';
            }
            out += ']';
            break;
        }
    }
    return out;
}

} // namespace ast_dump
