# Interpret templates with a native C++ engine

Template content is untrusted, so we parse it to an AST and interpret it with our own C++ engine rather than embed an existing one. The language is a fixed subset of Handlebars with built-in helpers only. There are no partials, so a template's nesting is fixed at parse time and one hash fully identifies it.

There are no raw blocks either. In Handlebars, `{{{{name}}}}…{{{{/name}}}}` calls a block helper named `name` and passes it the unprocessed text, and there is no built-in raw helper, so raw blocks need custom helpers. Without one, Handlebars treats the block as a section over a data field and usually renders nothing. We make them a parse error rather than accept something that would silently misbehave. The usual reason to want one, printing literal `{{`, is covered by the escape `\{{`.

## Considered Options

- **handlebars.js in QuickJS**: reference behaviour, but it compiles untrusted templates into JavaScript and executes them, with a larger memory footprint and attack surface.
- **handlebars.c**: LGPL, no release since 2022, and a VM that must not be used concurrently.
