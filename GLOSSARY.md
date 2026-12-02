# Templater

A service that combines templates with data to produce rendered text for trusted clients on a private network.

## Language

**Template**:
Handlebars source text, identified solely by its template hash. Its content is untrusted.
_Avoid_: View, layout, document

**Template hash**:
The SHA3-256 digest of a template's exact bytes. It is the template's only identity; there are no names or versions.
_Avoid_: Template ID, key, fingerprint

**Data**:
The structured values supplied by a client for one render. Its content is untrusted and is never retained.
_Avoid_: Context, model

**Variable**:
A value a client supplies for one render under an `@` name, separately from the data, which a template reads as `@name`. Only names the server permits parse, and the data can never supply or replace one. The built-in `@index`, `@key`, `@first`, `@last` and `@root` are not variables in this sense.
_Avoid_: Global, parameter, substitution

**Render**:
The combination of one template, one data value, its variables, one output format and one dialect into one output.
_Avoid_: Job, execution, batch

**Output format**:
Whether a render produces HTML or plain text. It belongs to the render, not the template, and determines only whether substituted values are escaped.
_Avoid_: Template type, content type

**Dialect**:
Which templating system's behaviour a render follows where systems differ: handlebars.js (the default) or SendGrid. It belongs to the render, not the template, so a parsed template serves every dialect.
_Avoid_: Mode, flavour, compatibility setting

**Problem**:
Something in a successful render that is likely a mistake, such as an output expression that resolved to nothing. It is reported to the client, never enforced; the client decides what to do about it. Distinct from an error, which fails the render.
_Avoid_: Warning, error, issue

**Helper**:
A named operation, built into the service, that a template can invoke. Clients cannot define helpers.
_Avoid_: Extension, function, plugin

**Template cache**:
The bounded, disposable collection of parsed templates the service currently holds in memory. Losing a template from it is never an error in itself.
_Avoid_: Store, repository, registry

**Cache miss**:
A request to render by template hash when the template cache does not hold that template. The client answers it by supplying the template.
_Avoid_: Not found, unknown template
