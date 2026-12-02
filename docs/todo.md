# Templater: what Remailer needs

Remailer is moving its template rendering from Handlebars.Net to Templater (Remailer's ADR 4). This adds what it
needs that any client could use. Work from top to bottom, and tick an item only when its tests pass. Terms are
defined in [GLOSSARY.md](../GLOSSARY.md), and the major decisions are in [adr/](adr/).

Breaking changes are fine, but a request without the new members renders exactly as it does now.

**Fixed decisions**

- Handlebars.js stays the default. SendGrid's behaviour is a dialect a request chooses, never a server setting.
- Every dialect difference is decided at render time, so the template cache does not depend on the dialect.
- Problems are reported, never enforced: there is no strict flag. The client decides what to do about them.
- Validation reports the first error only, as parsing does now.
- `@` variables come only from the request, never from the data, and only names the server permits parse.

## 1. A `sendgrid` dialect

- [x] Find out what SendGrid does for each difference below, from its documentation and, where that is silent, by
  sending test templates. Record the findings in `docs/research/sendgrid-dialect.md`. Where SendGrid behaves as
  handlebars.js does, drop the difference.
  - Truthiness of `{}`: false in SendGrid (as Remailer documents it), true in handlebars.js.
  - `formatDate` of a number: Remailer reads Unix seconds when the absolute value is below 100,000,000,000 and
    milliseconds otherwise, and does not take a numeric string as Unix time.
  - `equals` and `notEquals`: Remailer compares numbers and numeric strings by decimal value, otherwise the printed
    text.
  - `length` of a string: UTF-16 code units (SendGrid runs on JavaScript), against code points here.
  - Anything else that turns up, such as `greaterThan` and `lessThan` on numeric strings.
- [x] Request member `dialect`: `"handlebars"` (the default) or `"sendgrid"`. Any other value is
  `400 invalid_request`.
- [x] Implement each confirmed difference in the engine behind the dialect.
- [x] Tests for each difference in both dialects. The handlebars.js spec cases still pass in the default dialect.
- [x] An ADR for the dialect: why it exists, and why it is chosen per request.
- [ ] Confirm the findings marked *unconfirmed* in `docs/research/sendgrid-dialect.md` by sending its test templates
  through SendGrid (this needs an account), and change the dialect where SendGrid differs.
  - [x] A script that sends the test templates through SendGrid, and renders them locally in both dialects to
    compare: `docs/research/sendgrid-dialect-check.sh`.
  - [ ] Run it with a SendGrid account, record the results, and change the dialect where SendGrid differs.

## 2. A problem report

- [x] With `Accept: application/json`, a successful render answers `200` with
  `{"output": "...", "problems": [{"code": "missing_value", "name": "zz"}]}`. Without it, the response stays as it is.
- [x] `missing_value`: an expression that is output resolves to nothing. Conditions (`if`, `unless`, `each`,
  `with`, sections) may test missing values without a problem, and so may `insert` when it uses its default.
- [x] `object_output`: an expression that is output resolves to an object, which prints blank. An array prints its
  items joined by commas and is no problem.
- [x] `name` is the last segment of the path (`zz` for `o.zz`). Problems are distinct by code and name, and their
  number is capped.
- [x] Output limits count the output, not the JSON around it.
- [x] Tests, including a missing value inside `each`, in a subexpression, and behind a condition.

## 3. Validation without rendering

- [x] Request member `"validate": true`: parse the template (and cache it), but do not render. Success is `204` with
  `Template-Hash`. Errors are as for a render. `data` is ignored.
- [x] `template_invalid` gains `reason`: `syntax`, `unknown_helper`, `unknown_variable`, `unsupported` (partials,
  decorators, raw blocks) or `too_deep`.
- [x] Tests for each reason, and that validation renders nothing.

## 4. Client-supplied `@` variables

- [x] `TEMPLATER_VARIABLES`: a comma-separated list of permitted names, none by default. A name that is not an
  identifier, or that is built in (`index`, `key`, `first`, `last`, `root`), stops startup.
- [x] Parsing accepts `@name` and `@name.path` for permitted names, and still rejects any other (`unknown_variable`).
- [x] Request member `variables`: an object whose members are permitted names, each any JSON value. Any other member
  is `400 invalid_request`. A permitted variable the request leaves out is missing.
- [x] The data can never supply or replace a variable. Variables count towards `TEMPLATER_MAX_DATA_SIZE` together
  with the data.
- [x] Tests, including the cache: a template cached under one set of variables renders with another.

## 5. Release

- [x] README: the new request members, the JSON response, `reason`, `TEMPLATER_VARIABLES` and the dialect in the
  language reference.
- [x] GLOSSARY.md: dialect, problem, variable.
- [x] Fuzz corpus and dictionary: the new members and syntax.
- [x] Publish a release, so the image is published with a version tag that Remailer can pin
  (v0.3.0: `ghcr.io/cilliemalan/templater:0.3.0`).
