# SendGrid's dynamic templates against handlebars.js

What the `sendgrid` dialect does differently from the default, and why. Each difference was checked against
SendGrid's documentation, [Using Handlebars](https://www.twilio.com/docs/sendgrid/for-developers/sending-email/using-handlebars)
(modified 2025-09-25, read 2026-12-02), and against what Remailer documents and does today with Handlebars.Net
(Remailer's `docs/templates.md`, `ValueComparison.cs`, `TemplateDate.cs`).

**Not yet confirmed by test sends.** The plan was to send test templates through SendGrid where its documentation is
silent. That needs a SendGrid account and was not possible here, so where the documentation is silent the dialect
follows Remailer: Remailer's templates are the ones moving to Templater, and they were written against Remailer's
behaviour. Each such case is marked *unconfirmed* below; a test send may still change it.

## Summary

| Difference | handlebars.js (default) | `sendgrid` | Source |
|---|---|---|---|
| Truthiness of `{}` | true | false | Remailer, and Go's raymond; *unconfirmed* |
| `formatDate` of a number | milliseconds | seconds below 100,000,000,000 in magnitude, milliseconds otherwise | Remailer; documentation says only "epoch"; *unconfirmed* |
| `formatDate` of a numeric string | milliseconds | not a date | Remailer; *unconfirmed* |
| `equals`, `notEquals` | JavaScript `==` | decimal value of numbers and numeric strings, otherwise the printed text | documentation (`3` equals `"3"`) and Remailer |
| `greaterThan`, `lessThan` | JavaScript `<` and `>` | decimal value of numbers and numeric strings, otherwise two strings as text, otherwise false | Remailer; documentation shows numbers only |
| `length` of a string | code points | UTF-16 code units | Remailer (.NET strings); *unconfirmed* |
| `insert` of `{}` | inserts the object | uses the default | follows from `{}` being false; Remailer |

## Truthiness of `{}`

The documentation lists only the falsy scalars: "empty strings, zero integers, and zero floating point numbers
evaluate to `false`". It says nothing about objects or arrays.

Remailer documents an empty object as false "as in Handlebars.Net and SendGrid". SendGrid is widely reported to run
its templates on [raymond](https://github.com/aymerick/raymond), a Go implementation of Handlebars, whose truthiness
is false for any empty array, slice, map or string. That agrees, but it is hearsay until a test send confirms it.

In the dialect, every truth test uses it: `if`, `unless` (and `includeZero`), `with`, sections `{{#x}}` and `{{^x}}`,
`and`, `or`, and the boolean helpers as blocks. A non-empty object stays true, and arrays, strings and numbers are
unchanged. `each` over `{}` renders its `else` in both dialects already.

## `formatDate`

The documentation: "The formatDate helper takes a time in either epoch or ISO8601 format." It does not say whether
epoch time is seconds or milliseconds, nor whether a numeric string is one. Its only example is an ISO string.

Remailer reads a number as Unix seconds when its absolute value is below 100,000,000,000 (the year 5138 in seconds,
1973 in milliseconds), and as milliseconds otherwise, and does not take a numeric string as Unix time. The dialect
does the same. A numeric string is read only as ISO 8601, so `"2024"` and `"1709611629123"` fail the render with
`render_failed`, and so does a time out of the years 0 to 9999 once read as seconds (`-99999999999`). ISO text is
read as by the default dialect, but without trimming white space around it.

The tokens and the offset argument are as documented, and already the same in both dialects.

Also documented, and not part of the dialect: `formatDate` with no format prints the full ISO 8601 timestamp. Both
dialects require a format, since the number of arguments is checked when parsing, before a dialect is known.

## `equals` and `notEquals`

The documentation: "The `equals` helper will also attempt to coerce data types to make a comparison of values
independent of their data type", with the example that `{{#equals 3 "3"}}` is true. For `notEquals` it gives
`{{#notequals 3 "3"}}` as true, which contradicts the coercion it describes in the same sentence, and writes the name
in lower case; it is taken to be an error in the documentation, and `notEquals` is always the opposite of `equals`.

The dialect follows Remailer: two values that are each a number or a numeric string compare by exact decimal value,
and anything else by the text it prints. So `"1"` equals `"1.0"`, `true` equals `"true"`, `null` and missing equal
`""`, `{}` equals `""`, and `[1,2]` equals `"1,2"`; `1` does not equal `true`, `0` does not equal `""`, `"0xFF"` is
not a number, and `" 3 "` does not equal `3`. A numeric string is an optional sign, digits with an optional decimal
point (`5.`, `.5`), and an optional exponent, without white space or separators. Exponents beyond 2^40 are not
numbers. Comparison is exact, so integers beyond 2^53 that JavaScript would round to one value differ.

Remailer converts to .NET `decimal`, which has 28 digits, and compares numbers beyond its range as text. The dialect
compares any number exactly instead.

## `greaterThan` and `lessThan`

The documentation shows only numbers. The dialect follows Remailer: by decimal value when both are numbers or numeric
strings, otherwise two strings by UTF-16 code units, otherwise false. So `"10"` is greater than `"9"` (handlebars.js
compares them as text), and `null`, booleans, arrays and objects are never ordered (handlebars.js converts `null`
and booleans to numbers).

## `length`

The documentation: "The length helper will return the number of characters in a given string or array", and 0 for
anything else. It does not say what a character is. Remailer counts UTF-16 code units (.NET's `string.Length`), as
JavaScript would. The dialect counts UTF-16 code units for both `length` and `.length`, so an emoji counts 2.

If SendGrid does run on Go, it may count bytes or code points instead, and only a test send can tell.

## `insert`

The documentation shows `{{insert name "default=Customer"}}` and a default without `default=`, as Templater already
supports. Remailer also uses the default for an empty object; the dialect does too, since an empty object is empty
there.

## Not different

- `and` and `or`: the documentation shows two arguments; both dialects take two or more.
- `each`, `@root`, missing values printing nothing, `if`/`else if`/`else`, `unless`, triple-stash: as handlebars.js.
- The documentation does not mention `@index`, `@first`, `@last` or `@key`; they are left as handlebars.js has them.

## To confirm by test sends

[`sendgrid-dialect-check.sh`](sendgrid-dialect-check.sh) does these: `sendgrid` sends one email per case through
SendGrid (it needs an API key and a verified sender), and `local` renders the same cases with a running Templater in
both dialects, to compare against.

1. `{{#if o}}` with `{"o": {}}`.
2. `formatDate` of `1709611629`, `1709611629123` and `"1709611629123"`.
3. `length` of `"a😀"`: 2 (code points), 3 (UTF-16) or 5 (bytes).
4. `equals` of `"1"` and `"1.0"`, `true` and `"true"`, `null` and `""`; `notEquals 3 "3"`.
5. `greaterThan "10" "9"`, and `lessThan null 1`.

### Results

What `sendgrid-dialect-check.sh local` prints for each case today (checked 2026-12-02). Fill in the SendGrid column
from the emails, which have no body when SendGrid failed the render. Where SendGrid differs from the `sendgrid`
column, change the dialect and this document.

| Case | `handlebars` | `sendgrid` | SendGrid |
|---|---|---|---|
| `if-empty-object` | `true` | `false` | *not yet sent* |
| `formatDate-seconds` | `1970-01-20 18:53:31` | `2024-03-05 04:07:09` | *not yet sent* |
| `formatDate-milliseconds` | `2024-03-05 04:07:09` | `2024-03-05 04:07:09` | *not yet sent* |
| `formatDate-numeric-string` | `2024-03-05 04:07:09` | render fails (`the date is not valid`) | *not yet sent* |
| `length` | `2` | `3` | *not yet sent* |
| `equals` | `"1"="1.0":false true="true":false null="":false 3!="3":false` | `"1"="1.0":true true="true":true null="":true 3!="3":false` | *not yet sent* |
| `ordering` | `"10">"9":false null<1:true` | `"10">"9":true null<1:false` | *not yet sent* |
