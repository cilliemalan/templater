# Templater

A microminimal templating engine.

## Build

Templater builds and runs on Linux only. Install CMake 3.21 or newer, Git, a
C/C++17 compiler and the static libraries of OpenSSL 3 (`libssl-dev` on Debian).
The first configure downloads the other third-party libraries with CMake
`FetchContent`.

```sh
cmake --preset release
cmake --build --preset release
```

| Preset | Directory | Purpose |
|---|---|---|
| `release` | `build` | Optimised |
| `debug` | `build-debug` | Debugging |
| `sanitize` | `build-sanitize` | AddressSanitizer and UndefinedBehaviorSanitizer |

`build/templater` is fully statically linked, including the standard C library.
Pass `-DTEMPLATER_STATIC=OFF` to link it dynamically, as `sanitize` does.

## Run

```sh
mkdir -p /tmp/templater-cache
TEMPLATER_CACHE_DIR=/tmp/templater-cache build/templater
curl -i localhost:3000/render -d '{"template": "Hello {{name}}!", "data": {"name": "world"}}'
```

## API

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
fails. The cache is wiped on startup.

Success is `200` with the output as `text/html; charset=utf-8` or
`text/plain; charset=utf-8`, and a `Template-Hash` header. Errors are JSON:

```json
{"error": "template_invalid", "message": "...", "line": 1, "column": 9}
```

with `line` and `column` (counting from 1, columns in code points) only for
errors in a template. A `Template-Hash` header is sent whenever the hash is
known.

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
| 422 | `step_limit`, `output_too_large`, `render_timeout` | The render went over a limit. `render_timeout` covers parsing and rendering together |
| 500 | `internal_error` | The request failed unexpectedly. Only that request fails |
| 503 | `out_of_memory` | The server ran out of memory for this request, with `Retry-After` |
| 503 | `overloaded` | Request bodies being received, or replies not yet taken by slow clients, are over `TEMPLATER_MAX_BUFFERED_BODIES` or `TEMPLATER_MAX_BUFFERED_RESPONSES`, with `Retry-After`. When the body was not read, the connection is closed |

A connection serves one request at a time; open more connections for parallel
renders. Requests sent back to back on one connection are answered in order,
but a request that arrives while the previous reply is still being sent (the
client has not read it yet) closes the connection: there is no pipelining.
Each request is parsed, rendered and answered on the one event-loop
thread as soon as its body is complete, with no queue, so a slow render delays
the others by at most the render timeout. A request whose connection closes
before it is answered is logged with `status=0 error=aborted`. Bodies may be sent with `Content-Length` or chunked.

Slow clients are cut off:

- A connection must send a request's headers within 10 seconds of opening or
  of the previous reply. This, and the 10 second idle timeout while a body
  arrives, are fixed by uWebSockets. That idle timeout is reset whenever
  160 KiB more of the body arrives, so on its own it does not bound how long a
  body takes.
- So a request's body must also arrive in full within
  `TEMPLATER_RECEIVE_TIMEOUT` of its headers, or it is answered
  `408 request_timeout` and the connection is closed.

Memory for requests in flight is capped:

- Connections over `TEMPLATER_MAX_CONNECTIONS` are closed as soon as they are
  accepted, and a warning is logged.
- A body counts against `TEMPLATER_MAX_BUFFERED_BODIES` from its headers
  (its `Content-Length`) or, when chunked, as it arrives, until it is
  answered or its connection closes.
- A reply counts against `TEMPLATER_MAX_BUFFERED_RESPONSES` for the bytes the
  client has not taken yet. While that total is at its cap, new requests are
  answered `503 overloaded` without being read or rendered.

## Health and metrics

`GET /healthz` answers `200` with `ok` while the server runs. `GET /metrics`
answers in the Prometheus text format. Both are on the normal port, are open
in every auth mode (no key or client certificate needed), and are not logged.

| Metric | Type | |
|---|---|---|
| `templater_renders_total{result}` | counter | Requests to `/render`, by `result`: `ok`, an error code from the table above, or `aborted` |
| `templater_render_duration_seconds` | histogram | From a `/render` request's headers to its reply, aborted requests aside |
| `templater_cache_hits_total`, `templater_cache_misses_total` | counter | Cache lookups by hash |
| `templater_cache_evictions_total` | counter | Templates evicted to stay within the cache limits |
| `templater_cache_bytes`, `templater_cache_entries` | gauge | The cache's size on disk (each file rounded up to 4 KiB) and its templates |
| `templater_connections` | gauge | Open connections |
| `templater_buffered_request_bytes`, `templater_buffered_response_bytes` | gauge | What counts against `TEMPLATER_MAX_BUFFERED_BODIES` and `TEMPLATER_MAX_BUFFERED_RESPONSES` |

No metric carries template content, data or hashes.

The probes are answered on the same single thread as renders, so a render in
progress delays them by up to `TEMPLATER_RENDER_TIMEOUT`, and several queued
renders by more. Give liveness and readiness probes a timeout of a second or
more, and several failures before acting.

## Configuration

Settings come from environment variables only. An unknown `TEMPLATER_`
variable, or an invalid value, stops startup with an error naming it.

| Variable | Default | |
|---|---|---|
| `TEMPLATER_LISTEN` | `0.0.0.0:3000` | Numeric address and port; IPv6 as `[::]:3000` |
| `TEMPLATER_CACHE_DIR` | `/cache` | Directory for the template cache |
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
| `TEMPLATER_RENDER_TIMEOUT` | `100ms` | Parse and render |
| `TEMPLATER_RECEIVE_TIMEOUT` | `30s` | For a request's body to arrive, from its headers |
| `TEMPLATER_MAX_CONNECTIONS` | `1024` | More are closed on accept |
| `TEMPLATER_MAX_BUFFERED_BODIES` | `256MiB` | Total of request bodies being received |
| `TEMPLATER_MAX_BUFFERED_RESPONSES` | `256MiB` | Total of replies not yet taken by clients |
| `TEMPLATER_CACHE_MAX_SIZE` | `1GiB` | Each file rounded up to 4 KiB |
| `TEMPLATER_CACHE_MAX_ENTRIES` | `100000` | |
| `TEMPLATER_SHUTDOWN_GRACE` | `10s` | May be `0s` |
| `TEMPLATER_LOG_REQUESTS` | `true` | `true` or `false` |

Counts are positive decimal integers. Sizes are counts, optionally followed by
`B`, `KiB`, `MiB` or `GiB`. Durations are counts followed by `ms` or `s`.

`TEMPLATER_MAX_NESTING` must leave the main thread's stack (`ulimit -s`) enough
room: 256 KiB plus 4 KiB per level. Startup says how deep it may go.

With a certificate and key, the server speaks only HTTPS, over TLS 1.2 or 1.3.
Startup fails unless both files load and the key belongs to the certificate. To
rotate them, replace the files and restart. TLS sessions are never resumed
(no session cache and no tickets), so every connection makes a full handshake.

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
  `extendedKeyUsage` without `clientAuth`, and `digitalSignature` or `keyAgreement` if
  `keyUsage` is present). A certificate that fails verification (another CA,
  expired, self-signed, the wrong usage) fails the handshake. A client without
  a certificate can connect, but `/render` answers it `401`.

SIGTERM or SIGINT shuts the server down gracefully: it stops accepting
connections, closes idle ones, and gives requests whose bodies are arriving or
whose replies are being sent `TEMPLATER_SHUTDOWN_GRACE` to finish, closing each
connection after its reply. Then it exits 0, closing whatever is left. A second
signal closes everything at once and exits 1.

Logs are plain text on stdout, one line per event, each starting with the UTC
time and a level. Anything untrusted in them is escaped, and template text,
data, output and keys are never logged.

## Docker

The image is built `FROM scratch` and holds only the static binary and an
empty `/cache`. It runs as user and group `65532`, listens on port 3000 and
needs no writable path but `/cache`, so it runs with a read-only root
filesystem. The binary handles SIGTERM itself as PID 1, so no init is needed;
keep `docker stop`'s timeout above `TEMPLATER_SHUTDOWN_GRACE`.

```sh
docker buildx build --platform linux/amd64,linux/arm64 -t templater .
docker run --read-only -v templater-cache:/cache -p 3000:3000 templater
```

The builder is Debian 13 with its static OpenSSL 3.5, and cross-compiles for
the target architecture, so building for arm64 on amd64 (or the reverse)
needs no emulation. Each image is under 15 MB.

`/cache` must be on disk: a named volume, a host directory writable by
`65532`, or an `emptyDir` without `medium: Memory` in Kubernetes. The cache
relies on the OS page cache to keep hot templates in RAM and drop cold ones;
on tmpfs every cached byte is memory the OS cannot drop, counted against the
container's memory limit. Size the volume above `TEMPLATER_CACHE_MAX_SIZE`.

`TEMPLATER_LISTEN` takes numeric addresses only. The binary is linked
statically against glibc, whose name resolution would need shared libraries
the image does not have.

## Tests

`ctest --preset release` (or `debug`, `sanitize`) runs everything:

- `testtemplater` holds the unit tests.
- `test/static-check.sh [binary]` checks that a binary is statically linked. It
  is skipped for a dynamic build.
- `test/shutdown-test.sh binary` checks that signals shut the binary down.
- `configure-refuses-non-linux` checks that other platforms are refused.

`test/docker-test.sh` needs Docker with Buildx. It
builds the image for amd64 and arm64, checks their sizes, then runs the
native one read-only, as non-root, with a volume for `/cache`: it must bind,
render from the cache, and exit 0 on SIGTERM.

CI (`.github/workflows/ci.yml`) runs on every push to `main` and every pull
request: the `release`, `sanitize` and `fuzz` presets each build and run their
`ctest` preset (with the static check for `release`), and a separate job runs
`test/docker-test.sh`. Fuzzer crashes are kept as a build artifact.

The `fuzz` preset builds libFuzzer targets for the parser, the renderer,
`formatDate` and the request body scanner with clang, ASan and UBSan. `ctest --preset fuzz` runs each for
`TEMPLATER_FUZZ_SECONDS` (10 by default), from the seeds in `test/fuzz/corpus`.
Run one for longer by hand:

```sh
cmake --preset fuzz && cmake --build --preset fuzz
build-fuzz/render_fuzzer -dict=test/fuzz/templates.dict build-fuzz/test/fuzz/corpus/render test/fuzz/corpus/render
```

`test/handlebars/spec.json` holds the cases of the handlebars.js specification
that apply to us. `test/handlebars/import.js` explains how to regenerate it, and
`test/engine/handlebars_test.cpp` lists where we differ, and why.

`build/engine_bench` times the engine, and `test/bench/load-bench.sh` measures a
running server's throughput and latency over keep-alive connections. See
[docs/benchmarks.md](docs/benchmarks.md) for the numbers and what follows from them.
