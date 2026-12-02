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
_Avoid_: Context, model, variables

**Render**:
The combination of one template, one data value and one output format into one output.
_Avoid_: Job, execution, batch

**Output format**:
Whether a render produces HTML or plain text. It belongs to the render, not the template, and determines only whether substituted values are escaped.
_Avoid_: Template type, content type

**Helper**:
A named operation, built into the service, that a template can invoke. Clients cannot define helpers.
_Avoid_: Extension, function, plugin

**Template cache**:
The bounded, disposable collection of parsed templates the service currently holds in memory. Losing a template from it is never an error in itself.
_Avoid_: Store, repository, registry

**Cache miss**:
A request to render by template hash when the template cache does not hold that template. The client answers it by supplying the template.
_Avoid_: Not found, unknown template
