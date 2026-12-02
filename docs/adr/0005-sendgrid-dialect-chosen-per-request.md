# A SendGrid dialect, chosen for each request

Templater follows handlebars.js. SendGrid's dynamic templates differ from it in a few places that change what a
template prints: an empty object is false, `formatDate` reads small numbers as Unix seconds, `equals` and the
comparisons treat numeric strings as numbers, and `length` counts UTF-16 code units. Templates written for SendGrid
(and for Remailer, which imitated SendGrid) depend on these, so moving them to Templater without them would change
mail silently. The `sendgrid` dialect has them; the findings and what is still unconfirmed are in
[research/sendgrid-dialect.md](../research/sendgrid-dialect.md).

The dialect is a request member, `"dialect": "sendgrid"`, not a server setting. handlebars.js stays the default, so a
request without it renders as before. A template's dialect belongs to the template, which the client owns: one
client may hold both kinds, and a replica shared by several clients cannot know which each one means. A server
setting would also make the same request render differently on differently configured replicas.

Every difference is decided while rendering, none while parsing. A parsed template is the same in both dialects, so
the cache and the template hash do not depend on the dialect, and a template cached by a request in one dialect
serves a request in the other.

## Considered Options

- **A server setting** (`TEMPLATER_DIALECT`): simplest for a deployment that serves only SendGrid templates. It lost
  because it ties a template's meaning to where it is rendered, not to the template.
- **Separate helpers** (`sgEquals` and the like): explicit in the template, but SendGrid's templates use the plain
  names, and truthiness is not a helper.
- **Dialect-specific parsing**, such as SendGrid's `formatDate` without a format: it would make the parsed template,
  and so the cache, depend on the dialect. The arity stays the same in both.

## Consequences

- The engine takes the dialect as an argument to `render`, and the interpreter branches on it in a few helpers and
  in its truth test.
- Behaviour that is not yet confirmed by sending test templates through SendGrid follows Remailer, and may change
  in the `sendgrid` dialect alone.
