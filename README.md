# Templater

Templater is a small, fast HTTP service that renders Handlebars templates. A
client posts a template (or the hash of one it sent before) and JSON data, and
gets the rendered text back. It is meant to sit behind your applications as a
shared renderer for emails, notifications and other generated text, with strict
limits so that no template or request can take the server down.

## Quick start with Docker

```sh
docker build -t templater .
docker run --read-only -p 3000:3000 templater
```

Then render a template:

```sh
curl localhost:3000/render -d '{"template": "Hello {{name}}!", "data": {"name": "world"}}'
# Hello world!
```

The server is configured with `TEMPLATER_*` environment variables (pass them
with `docker run -e`); see [Configuration](#configuration).

## The template language in brief

Templates are [Handlebars](https://handlebarsjs.com/), with a few extra
helpers. Supported:

- Output with `{{name}}` (HTML-escaped) and `{{{name}}}` (raw), comments,
  whitespace control with `~`, and paths such as `a.b`, `../x` and `@root`.
- The blocks `if`, `unless`, `each`, `with`, sections `{{#x}}` / `{{^x}}`,
  `else` and `else if`.
- The helpers `equals`, `notEquals`, `greaterThan`, `lessThan`, `and`, `or`,
  `length`, `insert` (a default for missing values), `formatDate` and
  `lookup`, including as subexpressions.
- `@` variables the request supplies, for names the server permits.
- A `sendgrid` dialect, chosen per request, that behaves as SendGrid's
  dynamic templates do where they differ from handlebars.js.

Not supported: partials, decorators, raw blocks, `log` and custom helpers. A
template that uses any of them is rejected with an error giving the line and
column; nothing is silently ignored. See the
[template language reference](#template-language-reference) for the details.

## Building and running locally

### Requirements

Templater builds and runs on Linux only. You need:

- CMake 3.21 or newer
- Git
- A C/C++17 compiler (GCC or Clang), with the static C library
- The static libraries of OpenSSL 3 (`libssl-dev` on Debian/Ubuntu)
- Clang, only for the `fuzz` preset
- Docker with Buildx, only for `test/docker-test.sh`

The first configure downloads the other third-party libraries (uWebSockets and
others) with CMake `FetchContent`.

### Build

```sh
cmake --preset release
cmake --build --preset release
```

| Preset | Directory | Purpose |
|---|---|---|
| `release` | `build` | Optimised, fully static binary |
| `debug` | `build-debug` | Debugging |
| `sanitize` | `build-sanitize` | AddressSanitizer and UndefinedBehaviorSanitizer |
| `fuzz` | `build-fuzz` | libFuzzer targets (clang), with ASan and UBSan |

`build/templater` is fully statically linked, including the standard C
library. Pass `-DTEMPLATER_STATIC=OFF` to link it dynamically, as `sanitize`
and `fuzz` do.

### Run

```sh
build/templater
curl -i localhost:3000/render -d '{"template": "Hello {{name}}!", "data": {"name": "world"}}'
```

### Tests

`ctest --preset release` (or `debug`, `sanitize`) runs everything:

- `testtemplater` holds the unit tests.
- `test/static-check.sh [binary]` checks that a binary is statically linked. It
  is skipped for a dynamic build.
- `test/shutdown-test.sh binary` checks that signals shut the binary down.
- `configure-refuses-non-linux` checks that other platforms are refused.

`test/docker-test.sh` builds the image for amd64 and arm64, checks their
sizes, then runs the native one read-only, as non-root, with no volume: it must
bind, render from the cache, and exit 0 on SIGTERM.

The `fuzz` preset builds libFuzzer targets for the parser, the renderer,
`formatDate` and the request body scanner. `ctest --preset fuzz` runs each for
`TEMPLATER_FUZZ_SECONDS` (10 by default), from the seeds in `test/fuzz/corpus`.
Run one for longer by hand:

```sh
cmake --preset fuzz && cmake --build --preset fuzz
build-fuzz/render_fuzzer -dict=test/fuzz/templates.dict build-fuzz/test/fuzz/corpus/render test/fuzz/corpus/render
```

`test/handlebars/spec.json` holds the cases of the handlebars.js specification
that apply to Templater. `test/handlebars/import.js` explains how to regenerate
it, and `test/engine/handlebars_test.cpp` lists where Templater differs, and
why.

`build/engine_bench` times the engine, and `test/bench/load-bench.sh` measures a
running server's throughput and latency. `test/bench/replicas-bench.sh` runs
replicas in Docker containers confined to a few of the machine's CPUs, to
estimate what a machine of 4 or 8 cores does. See
[docs/benchmarks.md](docs/benchmarks.md) for the numbers.

CI (`.github/workflows/ci.yml`) runs on every push to `main` and every pull
request: the `release`, `sanitize` and `fuzz` presets each build and run their
`ctest` preset, and a separate job runs `test/docker-test.sh`. Fuzzer crashes
are kept as a build artifact.

## Running Templater

### API

`POST /render` takes a JSON object with **exactly one** of:

- `template`: the template text, at most `TEMPLATER_MAX_TEMPLATE_SIZE` bytes
  once decoded to UTF-8.
- `hash`: the template hash of a template sent before: the SHA3-256 of its
  UTF-8 bytes, as 64 lowercase hex characters.

and optionally:

- `format`: `html` (the default) escapes what `{{ }}` outputs; `text` escapes
  nothing.
- `data`: any JSON value, `{}` by default. Fields a template uses but the data
  lacks are blank. At most `TEMPLATER_MAX_DATA_SIZE` bytes as sent.
- `dialect`: `handlebars` (the default) renders as handlebars.js does;
  `sendgrid` as SendGrid's dynamic templates do (see
  [Dialects](#dialects)). The template is parsed and cached the same way in
  both, so one cached in one dialect serves the other.
- `variables`: an object of [`@` variables](#variables) for the template,
  each any JSON value. Its members must be names listed in
  `TEMPLATER_VARIABLES`. Together with `data`, at most
  `TEMPLATER_MAX_DATA_SIZE` bytes as sent.
- `validate`: `true` parses (and caches) the template without rendering it,
  ignoring `data` and `variables`. `false` by default.

Other members are ignored, but must still be valid JSON. Arrays and objects
may nest `TEMPLATER_MAX_JSON_NESTING` deep, the request body itself counting as
one level.

Send the hash first, and the template only when it is not cached:

```sh
hash=$(printf '%s' 'Hello {{name}}!' | openssl dgst -sha3-256 -r | cut -d' ' -f1)
curl localhost:3000/render -d '{"hash": "'$hash'", "data": {"name": "world"}}'
# 404 {"error":"template_not_cached",...}: send the template instead
curl localhost:3000/render -d '{"template": "Hello {{name}}!", "data": {"name": "world"}}'
```

The server computes the hash of every template it is sent and never trusts a
client's. A template is cached once it parses, even if rendering it then
fails. The cache is in memory and starts empty.

Success is `200` with the output as `text/html; charset=utf-8` or
`text/plain; charset=utf-8`, and a `Template-Hash` header. A validation that
succeeds is `204` with `Template-Hash` and no body.

When the request's `Accept` header accepts `application/json` (and not with
`q=0`), a successful render is instead JSON, with the problems found in it:

```json
{"output": "Hello !", "problems": [{"code": "missing_value", "name": "name"}]}
```

A problem is never an error; what to do about it is the client's choice:

| `code` | When |
|---|---|
| `missing_value` | An expression that is output resolves to nothing: a missing field, or a variable the request left out. Conditions (`if`, `unless`, `each`, `with`, sections, the boolean helpers) may test missing values, and `insert` may fall back on its default, without a problem |
| `object_output` | An expression that is output resolves to an object, which prints blank. An array prints its items and is no problem |

`name` is the last name of the expression's path (`zz` for `{{o.zz}}`, the key
for `lookup`). Problems are listed in the order found, once for each code and
name, and at most 100 of them. The output limit counts the output alone, not
the JSON around it.

Errors are JSON:

```json
{"error": "template_invalid", "message": "...", "reason": "syntax", "line": 1, "column": 9}
```

with `line` and `column` (counting from 1, columns in code points) only for
errors in a template. `template_invalid` also has a `reason`:

| `reason` | |
|---|---|
| `syntax` | The template is not well formed, or a helper has the wrong arguments |
| `unknown_helper` | A helper that does not exist |
| `unknown_variable` | An `@` variable that is neither built in nor in `TEMPLATER_VARIABLES` |
| `unsupported` | Partials, decorators, raw blocks or `log` |
| `too_deep` | Nested deeper than `TEMPLATER_MAX_NESTING` |

A `Template-Hash` header is sent whenever the hash is known.

| Status | `error` | When |
|---|---|---|
| 400 | `invalid_request` | The body is not a JSON object in strict JSON and UTF-8, has both or neither of `template` and `hash`, or a member of the wrong type or value |
| 400 | `invalid_hash` | `hash` is not 64 lowercase hex characters |
| 401 | `unauthorized` | No valid key (`key` mode, with `WWW-Authenticate: Bearer`) or no client certificate (`client-cert` mode). Decided before the body is read; the connection is closed |
| 404 | `template_not_cached` | The hash is not in the cache: send the template |
| 404 | `not_found` | Any path but `/render`, `/healthz` and `/metrics` |
| 405 | `method_not_allowed` | `/render` with a method other than `POST`, or `/healthz` or `/metrics` with one other than `GET` |
| 408 | `request_timeout` | The body took longer than `TEMPLATER_RECEIVE_TIMEOUT` to arrive. The connection is closed |
| 413 | `body_too_large` | The body is over `TEMPLATER_MAX_BODY_SIZE`. The connection is closed |
| 413 | `template_too_large`, `data_too_large`, `json_too_deep` | Over the other limits |
| 422 | `template_invalid` | The template does not parse |
| 422 | `render_failed` | A helper failed, such as `formatDate` given an invalid date |
| 422 | `step_limit`, `output_too_large`, `render_timeout` | The render went over a limit. `render_timeout` covers parsing and rendering together, or only rendering when the template is cached |
| 500 | `internal_error` | The request failed unexpectedly. Only that request fails |
| 503 | `out_of_memory` | The server ran out of memory for this request, with `Retry-After` |
| 503 | `overloaded` | Request bodies being received, or replies not yet taken by slow clients, are over `TEMPLATER_MAX_BUFFERED_BODIES` or `TEMPLATER_MAX_BUFFERED_RESPONSES`, with `Retry-After`. When the body was not read, the connection is closed |

### A client

A client in Python, with only the standard library. It keeps one connection
open, and sends the template only when the server answers
`template_not_cached`:

```python
import hashlib, http.client, json

class Templater:
    def __init__(self, host="localhost", port=3000):
        self.connection = http.client.HTTPConnection(host, port, timeout=10)

    def render(self, template, data, format="html"):
        hash = hashlib.sha3_256(template.encode("utf-8")).hexdigest()
        status, body = self._post({"hash": hash, "format": format, "data": data})
        if status == 404 and json.loads(body)["error"] == "template_not_cached":
            status, body = self._post({"template": template, "format": format, "data": data})
        if status != 200:
            raise RuntimeError(f"{status}: {body.decode()}")
        return body.decode("utf-8")

    def _post(self, envelope):
        self.connection.request("POST", "/render", json.dumps(envelope),
                                {"Content-Type": "application/json"})
        response = self.connection.getresponse()
        return response.status, response.read()

print(Templater().render("Hello {{name}}!", {"name": "world"}))
```

For HTTPS use `http.client.HTTPSConnection`, with
`ssl.create_default_context(cafile=...)` as its `context`. In `key` mode, add
an `Authorization: Bearer <key>` header; in `client-cert` mode, load the
client's certificate into the context with `load_cert_chain`. A client should
retry `503` after `Retry-After` seconds, on another replica if it can, and
reconnect when the server closes the connection.

### Connections and limits

A connection serves one request at a time; open more connections for parallel
renders. Requests sent back to back on one connection are answered in order,
but a request that arrives while the previous reply is still being sent closes
the connection: there is no pipelining. Each request is parsed, rendered and
answered on the one event-loop thread as soon as its body is complete, with no
queue, so a slow render delays the others by at most the render timeout. A
request whose connection closes before it is answered is logged with
`status=0 error=aborted`. Bodies may be sent with `Content-Length` or chunked.

Slow clients are cut off:

- A connection must send a request's headers within 10 seconds of opening or
  of the previous reply. This, and the 10 second idle timeout while a body
  arrives, are fixed by uWebSockets. That idle timeout is reset whenever
  160 KiB more of the body arrives, so on its own it does not bound how long a
  body takes.
- So a request's body must also arrive in full within
  `TEMPLATER_RECEIVE_TIMEOUT` of its headers, or it is answered
  `408 request_timeout` and the connection is closed.
- Only `POST /render` reads a body. A request to any other path (or method)
  that declares one is answered and its connection closed, rather than the
  body read and thrown away.

Memory for requests in flight is capped:

- Connections over `TEMPLATER_MAX_CONNECTIONS` are closed as soon as they are
  accepted, and a warning is logged.
- A body counts against `TEMPLATER_MAX_BUFFERED_BODIES` from its headers
  (its `Content-Length`) or, when chunked, as it arrives, until it is
  answered or its connection closes.
- A reply counts against `TEMPLATER_MAX_BUFFERED_RESPONSES` for the bytes the
  client has not taken yet. While that total is at its cap, new requests are
  answered `503 overloaded` without being read or rendered.

### Configuration

Settings come from environment variables only. An unknown `TEMPLATER_`
variable, or an invalid value, stops startup with an error naming it.

| Variable | Default | |
|---|---|---|
| `TEMPLATER_LISTEN` | `0.0.0.0:3000` | Numeric address and port; IPv6 as `[::]:3000` |
| `TEMPLATER_TLS_CERT_FILE` | none | PEM certificate chain, the server's certificate first. Needs the key file |
| `TEMPLATER_TLS_KEY_FILE` | none | PEM private key, unencrypted. Needs the certificate file |
| `TEMPLATER_AUTH` | `none` | `none`, `key` or `client-cert`. `key` and `client-cert` need TLS |
| `TEMPLATER_KEYS_FILE` | none | Bearer keys, one per line. `key` mode only, and needed by it |
| `TEMPLATER_TLS_CLIENT_CA_FILE` | none | PEM certificates of the CAs that sign client certificates. `client-cert` mode only, and needed by it |
| `TEMPLATER_MAX_TEMPLATE_SIZE` | `1MiB` | Under 4 GiB |
| `TEMPLATER_MAX_DATA_SIZE` | `100KiB` | Bytes of JSON as sent |
| `TEMPLATER_MAX_BODY_SIZE` | `8MiB` | |
| `TEMPLATER_MAX_OUTPUT_SIZE` | `10MiB` | |
| `TEMPLATER_MAX_NESTING` | `64` | Blocks and subexpressions, counted together |
| `TEMPLATER_MAX_JSON_NESTING` | `64` | Arrays and objects in the request body, the body included |
| `TEMPLATER_MAX_STEPS` | `1000000` | Per render |
| `TEMPLATER_RENDER_TIMEOUT` | `100ms` | Parse and render; only the render for a cached template |
| `TEMPLATER_RECEIVE_TIMEOUT` | `30s` | For a request's body to arrive, from its headers |
| `TEMPLATER_MAX_CONNECTIONS` | `1024` | More are closed on accept |
| `TEMPLATER_MAX_BUFFERED_BODIES` | `256MiB` | Total of request bodies being received |
| `TEMPLATER_MAX_BUFFERED_RESPONSES` | `256MiB` | Total of replies not yet taken by clients |
| `TEMPLATER_CACHE_MAX_SIZE` | `256MiB` | Memory of the parsed templates, counted exactly |
| `TEMPLATER_CACHE_MAX_ENTRIES` | `100000` | Templates in the cache |
| `TEMPLATER_SHUTDOWN_GRACE` | `10s` | May be `0s` |
| `TEMPLATER_LOG_REQUESTS` | `true` | `true` or `false` |
| `TEMPLATER_VARIABLES` | none | Comma-separated names of the [`@` variables](#variables) requests may supply. Each an identifier, and not a built-in (`index`, `key`, `first`, `last`, `root`) |

Counts are positive decimal integers. Sizes are counts, optionally followed by
`B`, `KiB`, `MiB` or `GiB`. Durations are counts followed by `ms` or `s`.

`TEMPLATER_MAX_NESTING` must leave the main thread's stack (`ulimit -s`) enough
room: 256 KiB plus 4 KiB per level. Startup says how deep it may go.

### TLS and authentication

With a certificate and key, the server speaks only HTTPS, over TLS 1.2 or 1.3.
Startup fails unless both files load and the key belongs to the certificate. To
rotate them, replace the files and restart. TLS sessions are never resumed
(no session cache and no tickets), so every connection makes a full handshake.
TLS 1.2 offers only ECDHE key exchange with AES-GCM or ChaCha20-Poly1305, and
TLS 1.3 its standard suites. Renegotiation and compression are off.

`TEMPLATER_AUTH` decides who may render. Only `POST /render` is guarded; other
paths stay open in every mode. Both modes other than `none` refuse to start
without TLS.

- `key`: requests carry `Authorization: Bearer <key>`, with a key from
  `TEMPLATER_KEYS_FILE`. The file holds one key per line; blank lines and
  surrounding whitespace are ignored, and it must hold at least one key. A key
  is 16 to 512 characters of letters, digits and `- . _ ~ + /`, optionally
  ending in `=`, as `openssl rand -base64 32` makes. Keys are compared in
  constant time and never logged. To rotate, add the new key and restart, move
  the clients over, then remove the old key and restart.
- `client-cert`: any client certificate that verifies against
  `TEMPLATER_TLS_CLIENT_CA_FILE` is accepted, for client use (no
  `extendedKeyUsage` without `clientAuth`, and `digitalSignature` or
  `keyAgreement` if `keyUsage` is present). A certificate that fails
  verification (another CA, expired, self-signed, the wrong usage) fails the
  handshake. A client without a certificate can connect, but `/render` answers
  it `401`.

### Health, metrics and logs

`GET /healthz` answers `200` with `ok` while the server runs. `GET /metrics`
answers in the Prometheus text format. Both are on the normal port, are open
in every auth mode, and are not logged.

| Metric | Type | |
|---|---|---|
| `templater_renders_total{result}` | counter | Requests to `/render`, by `result`: `ok`, an error code from the table above, or `aborted` |
| `templater_render_duration_seconds` | histogram | From a `/render` request's headers to its reply, aborted requests aside |
| `templater_cache_hits_total`, `templater_cache_misses_total` | counter | Cache lookups by hash |
| `templater_cache_evictions_total` | counter | Templates evicted to stay within the cache limits |
| `templater_cache_bytes`, `templater_cache_entries` | gauge | The memory the cached templates hold, as counted against `TEMPLATER_CACHE_MAX_SIZE`, and their number |
| `templater_connections` | gauge | Open connections |
| `templater_buffered_request_bytes`, `templater_buffered_response_bytes` | gauge | What counts against `TEMPLATER_MAX_BUFFERED_BODIES` and `TEMPLATER_MAX_BUFFERED_RESPONSES` |

No metric carries template content, data or hashes.

The probes are answered on the same single thread as renders, so a render in
progress delays them by up to `TEMPLATER_RENDER_TIMEOUT`, and several queued
renders by more. Give liveness and readiness probes a timeout of a second or
more, and several failures before acting.

Logs are plain text on stdout, one line per event, each starting with the UTC
time and a level. Anything untrusted in them is escaped, and template text,
data, output and keys are never logged.

### Shutdown

SIGTERM or SIGINT shuts the server down gracefully: it stops accepting
connections, closes idle ones, and gives requests whose bodies are arriving or
whose replies are being sent `TEMPLATER_SHUTDOWN_GRACE` to finish, closing each
connection after its reply. Then it exits 0, closing whatever is left. A second
signal closes everything at once and exits 1.

### Docker image

The image is built `FROM scratch` and holds only the static binary. It runs
as user and group `65532`, listens on port 3000 and needs no writable path or
volume, so it runs with a read-only root filesystem. The binary handles
SIGTERM itself as PID 1, so no init is needed; keep `docker stop`'s timeout
above `TEMPLATER_SHUTDOWN_GRACE`.

To build for both architectures:

```sh
docker buildx build --platform linux/amd64,linux/arm64 -t templater .
```

The builder is Debian 13 with its static OpenSSL 3.5, and cross-compiles for
the target architecture, so building for arm64 on amd64 (or the reverse)
needs no emulation. Each image is under 15 MB.

`TEMPLATER_LISTEN` takes numeric addresses only. The binary is linked
statically against glibc, whose name resolution would need shared libraries
the image does not have.

### Scaling

A replica runs on one thread, so it uses one core, and is scaled by running
more replicas behind any HTTP load balancer. Give each replica one CPU.

- **Throughput.** One replica renders about 1,700 templates of 100 KB per
  second by hash, and about 770 when the template is sent every time
  ([docs/benchmarks.md](docs/benchmarks.md)). The cost of a render is close to
  proportional to the template's size. 1,000 renders/s of 100 KB templates
  takes 1 replica, and 2 to keep that rate with one down.
- **Connections.** Two connections keep a replica busy. More only add queueing:
  each request waits for the renders ahead of it. Spread clients' connections
  across replicas rather than opening many to one.
- **Caches.** Every replica has its own cache, in its own memory. A template
  cached on one replica is a `template_not_cached` miss on the others the
  first time, which the hash-then-supply flow answers by sending it once per
  replica. Load balancing that keeps a client on the same replica raises the
  hit rate, but nothing depends on it.
- **Memory.** A replica's memory is bounded by its limits: request bodies
  being received (`TEMPLATER_MAX_BUFFERED_BODIES`), replies not yet taken
  (`TEMPLATER_MAX_BUFFERED_RESPONSES`), the template cache
  (`TEMPLATER_CACHE_MAX_SIZE`), and the one render in progress, which holds
  its template, data, parsed template (about 6 times the template's size) and
  output. With the defaults, set a memory limit of about 850 MiB, or lower the
  buffer and cache limits to fit a smaller one.
- **Overload.** A replica over its buffer limits answers `503 overloaded`
  with `Retry-After`; a client can retry on another. Point readiness probes
  at `/healthz` with a timeout of a second or more.

## Template language reference

Templates are Handlebars, with extra [helpers](#helpers) for comparisons,
logic, defaults and dates. A template must be valid UTF-8. It can be any text:
the server knows nothing of subjects, emails or test data. Anything the server
does not support is a `template_invalid` error with a line and column, never
silently ignored.

### Tags

| Tag | |
|---|---|
| `{{name}}` | Output, escaped in `html` format |
| `{{{name}}}`, `{{&name}}` | Output, never escaped |
| `{{! note }}`, `{{!-- note --}}` | Comment; only the second form may contain `}}` |
| `\{{` | A literal `{{` |
| `{{~name~}}` | `~` on either side strips the whitespace next to the tag, newlines included |

A block tag (`{{#...}}`, `{{else}}`, `{{/...}}`, `{{^...}}`) or a comment alone
on its line takes the whole line with it, as in Handlebars.

`html` escapes ``& < > " ' ` =`` as Handlebars does; `text` escapes nothing.

### Values

The data is any JSON value. Inside a template:

- `name`, `a.b.c`, `a.[odd key]` look up fields. A missing field is blank and
  falsy, at any depth; a lookup never reaches anything but the data. There are
  no built-in substitutions: a tag such as `{{{unsubscribe}}}` is an ordinary
  field, blank unless the data has it.
- `this` (or `.`) is the current context, `../` goes up one block, and
  `@root` is the data itself.
- `@name` and `@name.path` read a [variable](#variables) the request
  supplied, for names the server permits.
- Arrays and strings have `.length`. A string's length counts Unicode code
  points (UTF-16 code units in the [`sendgrid` dialect](#dialects)).
- Literals: `'string'` or `"string"`, numbers, `true`, `false`, `null`,
  `undefined`.
- Subexpressions: `(helper args...)` as an argument.

Values print as JavaScript prints them: `1`, `0.1`, `1e+21`, `true`, and
strings as they are. Integers beyond 2^53 print exactly as sent. Arrays print
their items joined by commas, nested arrays flattened. `null`, missing
fields and objects print blank, objects inside arrays too.

`false`, `0`, `""`, `null`, missing and `[]` are falsy. Everything else,
`{}` included, is truthy, in every block and helper. The
[`sendgrid` dialect](#dialects) makes `{}` falsy too.

### Blocks

| Block | |
|---|---|
| `{{#if x}}...{{else}}...{{/if}}` | `includeZero=true` makes `0` true |
| `{{#unless x}}...{{/unless}}` | The opposite of `if` |
| `{{#each list}}...{{else}}...{{/each}}` | Arrays, and objects in the order sent. `else` when there is nothing to loop over. Inside: `@index`, `@key`, `@first`, `@last`, and block params `as \|item i\|` |
| `{{#with x}}...{{else}}...{{/with}}` | `x` as the context, `as \|name\|` to name it |
| `{{#x}}...{{/x}}` | A section: loops over an array, otherwise renders with `x` as the context when it is truthy |
| `{{^x}}...{{/x}}` | Renders when `x` is falsy |

`{{else if ...}}` (or `{{else}}` with any block helper) chains another
condition onto a block.

### Helpers

| Helper | Use | |
|---|---|---|
| `equals a b`, `notEquals a b` | inline, block, subexpression | JavaScript `==` on strings, numbers, booleans and null (`3` equals `"3"`). An array or object equals only itself. `notEquals` is always the opposite |
| `greaterThan a b`, `lessThan a b` | inline, block, subexpression | JavaScript `>` and `<`, so two strings compare as text (`"10"` is less than `"9"`). A comparison that is not numeric and not between two strings is false |
| `and a b ...`, `or a b ...` | inline, block, subexpression | Two or more arguments, giving `true` or `false` |
| `length x` | inline, subexpression | Code points of a string, items of an array, otherwise 0 |
| `insert x "default=text"` | inline, subexpression | `x`, or the text when `x` is missing, null, `""` or `[]`. `"text"` without `default=` works too |
| `formatDate date format [offset]` | inline, subexpression | See below |
| `lookup x key` | inline, subexpression | The field or index `key` of `x` |

This is the default `handlebars` dialect; [Dialects](#dialects) lists what
`sendgrid` changes. Inline, the boolean helpers print `true` or `false`. As blocks they take an
`else`: `{{#equals status "paid"}}Paid{{else}}Due{{/equals}}`.

A name without arguments always reads data, even when a helper has that
name: `{{length}}` is the field `length`. With arguments it calls the helper,
and an unknown helper is an error.

`formatDate` takes:

- a date: a number or numeric string of milliseconds since 1970 (UTC; the
  [`sendgrid` dialect](#dialects) differs), or an
  ISO 8601 string, in UTC unless it has an offset. Missing, `null` and `""`
  print nothing; anything else that is not a valid date between the years 0
  and 9999 fails the render with `render_failed`.
- a format of these tokens, in English:

  | Token | | Token | |
  |---|---|---|---|
  | `YYYY`, `YY` | 2024, 24 | `HH`, `H` | 00–23 |
  | `MMMM`, `MMM` | March, Mar | `hh`, `h` | 01–12 |
  | `MM`, `M` | 03, 3 | `A` | AM, PM |
  | `DD`, `D` | 05, 5 | `mm`, `m`, `ss`, `s` | Minutes, seconds |
  | `dddd`, `ddd` | Tuesday, Tue | `ZZ`, `Z` | +0000, +00:00 |

  Text in `[brackets]` prints as it is, brackets removed. Any other character
  prints unchanged.
- optionally, a fixed offset to show the date in: `Z`, `-0800` or `-08:00`.
  The default is UTC. There are no named time zones and no daylight saving.

```handlebars
{{formatDate order.placed "dddd D MMMM YYYY [at] HH:mm" "+02:00"}}
```

### Variables

Besides the built-in `@index`, `@key`, `@first`, `@last` and `@root`, a
template may use `@` variables that the request supplies in `variables`, but
only those named in `TEMPLATER_VARIABLES`. With `TEMPLATER_VARIABLES=unsubscribe,sender`:

```sh
curl localhost:3000/render -d '{
  "template": "<a href=\"{{@unsubscribe}}\">Unsubscribe</a> from {{@sender.name}}",
  "variables": {"unsubscribe": "https://example.com/u/1", "sender": {"name": "Shop"}}}'
```

Any other `@` name is a `template_invalid` error with reason
`unknown_variable`, and a request whose `variables` has any other member is
`400 invalid_request`. Variables come only from the request, never from the
data, and are the same inside every block (`@../sender` is `@sender`). One
the request leaves out is missing: blank and falsy. Since the permitted names
are fixed while the server runs, a cached template renders with any values.

### Dialects

A request's `dialect` chooses how a few things behave; nothing else differs,
and a template parses the same in both. `handlebars`, the default, follows
handlebars.js as described above. `sendgrid` follows SendGrid's dynamic
templates (see [the research](docs/research/sendgrid-dialect.md) for the
sources, and what is not yet confirmed against SendGrid itself):

| | `handlebars` | `sendgrid` |
|---|---|---|
| `{}` | True | False, in every block and helper; `insert` uses its default |
| `formatDate` of a number | Milliseconds | Seconds when its magnitude is below 100,000,000,000, otherwise milliseconds |
| `formatDate` of a numeric string | Milliseconds | Not a date: `render_failed` |
| `equals`, `notEquals` | JavaScript `==` | Numbers and numeric strings by decimal value (`"1"` equals `"1.0"`), anything else by the text it prints (`true` equals `"true"`, `null` equals `""`) |
| `greaterThan`, `lessThan` | JavaScript `>` and `<` | Numbers and numeric strings by decimal value (`"10"` is greater than `"9"`), two other strings as text, anything else false |
| `length`, `.length` of a string | Code points | UTF-16 code units, so an emoji counts 2 |

### Not supported

Partials of any kind (`{{> name}}`, inline partials), decorators, raw blocks
(`{{{{raw}}}}`), `log`, and helpers of your own. Each is a parse error.

### Limits

A template may nest blocks and subexpressions `TEMPLATER_MAX_NESTING` deep.
A render gets `TEMPLATER_MAX_STEPS` steps, where each tag evaluated and each
piece of output costs a step, `TEMPLATER_MAX_OUTPUT_SIZE` bytes of output, and
`TEMPLATER_RENDER_TIMEOUT` of wall-clock time for parsing and rendering
together, or for rendering alone when the template is cached. Over any of them
the render fails cleanly with `step_limit`, `output_too_large` or
`render_timeout`, and no partial output is sent. A 1 MiB template of typical
email markup takes about 370,000 steps and 14 ms to parse and render (see
[docs/benchmarks.md](docs/benchmarks.md)).

### Differences from Handlebars

Measured against handlebars.js 4.7.8, whose specification the tests import
(`test/engine/handlebars_test.cpp` lists every difference):

- `0` and `""` are falsy for `with` and sections too, not only `if`.
- Objects print blank, rather than `[object Object]`.
- Strings have no indexes (`s.[0]`, `lookup s 0`): JavaScript counts UTF-16
  code units, which would split characters. For the same reason `.length` and
  `length` count code points.
- Integers beyond 2^53 stay exact.
- A `null` context stays `null` inside nested blocks, where Handlebars
  replaces it with `{}`.
- `lookup` finds nothing for a key that is null, missing, an array or an
  object, rather than converting it to a string.
- A name without arguments is always data, never a helper call. Unknown
  helpers, wrong argument counts and unknown `@` variables are parse errors,
  not render-time surprises.
- Whether an `else if` tag, or the `else` of `{{^x}}`, stands alone on its
  line, and what a `~` beside them strips, is judged by the branch it belongs
  to: Handlebars looks at the wrong branch.
- `{{{x}}}}` is the output of `x` followed by `}`; Handlebars reads `}}}}` as
  the end of a raw block.
- No partials, decorators, raw blocks, `log` or custom helpers; the only
  helpers are `if`, `unless`, `each`, `with` and those under
  [Helpers](#helpers).

## License

Templater is released under the [MIT License](LICENSE).
