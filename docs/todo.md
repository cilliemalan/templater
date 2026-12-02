# Templater: build plan

Each phase leaves something tested and usable. Work from top to bottom, and tick an item only when its tests pass. Terms are defined in [GLOSSARY.md](../GLOSSARY.md), and the major decisions are in [adr/](adr/).

**Fixed decisions**

- Linux only. HTTP/1.1 only, no HTTP/2 or HTTP/3 ([ADR 0002](adr/0002-http-1.1-only-with-uwebsockets.md)).
- Native C++17 interpreter ([ADR 0001](adr/0001-native-template-interpreter.md)).
- Clients are trusted and on a private network. Template and data content is untrusted: it must not exhaust memory, CPU or disk, or reach files, network or environment. The safety of the rendered HTML is out of scope.
- Single-threaded, scaled by replicas ([ADR 0003](adr/0003-single-threaded.md)).
- Final image is `FROM scratch`, with one static binary.

## 1. Project foundation

- [x] Remove the Windows, macOS, Android and libuv branches from the CMake files. Fail configure on non-Linux.
- [x] Add yyjson (pinned tag, `FetchContent`, static) and link static OpenSSL 3 (`libssl.a`, `libcrypto.a`) from the build system's packages.
- [x] Split the library by responsibility: `engine` (no I/O), `cache`, `server`, `config`. Keep `src/main.cpp` thin.
- [x] Turn on `-Wall -Wextra -Werror` for our code, not third-party code.
- [x] Add CMake presets for release, debug, and ASan + UBSan.
- [x] Keep `test/static-check.sh` passing.

## 2. Template engine

Pure functions: template bytes + data + format + limits → output or error. No network, disk or globals, except the steady clock for the deadline.

### Data values

- [x] Parse JSON with yyjson: strict RFC 8259, valid UTF-8 required. `data` may be any JSON type and defaults to `{}`.
- [x] Duplicate keys: the last one wins. Object keys iterate in the order sent.
- [x] Keep integers beyond 2^53 exact when printing.
- [x] Value printing: numbers as JavaScript prints them (`1`, `0.1`, `1e+21`), booleans as words, strings as they are. Arrays print their items joined with commas, as in JavaScript (nested arrays flatten, null items are empty). Null, missing and **objects print blank**, including objects inside arrays.
- [x] Truthiness (used everywhere): false, 0, `""`, null, missing and `[]` are falsy. Everything else is truthy.

### Parser

- [x] Require valid UTF-8 template bytes. Report line and column on every error.
- [x] The AST refers into the template buffer instead of copying text. Both belong to one render and are freed with it.
- [x] Output tags: `{{x}}`, `{{{x}}}`, `{{&x}}`. Comments: `{{! }}`, `{{!-- --}}`. Escapes: `\{{`.
- [x] Paths: dotted, `[segment]`, `this`, `../`, `@root`, `@index`, `@key`, `@first`, `@last`.
- [x] Literals (string, number, boolean, null, undefined), hash arguments, subexpressions.
- [x] Blocks: `if`, `unless`, `each`, `with`, plain `{{#x}}` sections, inverted `{{^x}}`, `else`, chained `else if` (and other helpers), block params (`as |item i|`).
- [x] Whitespace: `~` control and standalone-line stripping.
- [x] Parse errors for everything excluded: all partials (including inline), decorators, `log`, raw blocks. Also for unknown helpers and wrong argument counts. Never silently ignore.
- [x] Enforce the nesting limit (64) for blocks and subexpressions during parsing, so no template can overflow the stack.

### Interpreter

- [x] Evaluate paths. A missing path is empty. Lookups never reach anything but the data. Arrays and strings have `.length`, and strings count Unicode code points.
- [x] A bare name without arguments reads a data field, even if it is also a helper name. With arguments it is the helper.
- [x] Escaping: `html` escapes `& < > " ' `` ` `` =` exactly as Handlebars does for `{{ }}`. `text` escapes nothing. `{{{ }}}` and `{{& }}` never escape.
- [x] Built-in `if` (with `includeZero=true`), `unless`, `each` (arrays and objects, with `else`), `with`, `lookup`.
- [x] Deterministic step budget: every AST node evaluated and every output chunk costs steps. No charge by string length: the data and template size limits bound each operation.
- [x] Output size limit, and a wall-clock deadline checked every few hundred steps as a backstop.
- [x] Output goes to one buffer. Nothing partial escapes on failure.

### Helpers

- [x] `equals` / `notEquals`: JavaScript `==` on primitives (`3` equals `"3"`). `notEquals` is always the exact negation. Define and test objects and arrays, which are never coerced.
- [x] `greaterThan` / `lessThan`: JavaScript comparison on primitives. Non-numeric mismatches are false.
- [x] `and` / `or`: two or more arguments, returning booleans.
- [x] All six above work as blocks (with `else`) and as subexpressions.
- [x] `length` (inline only): string code points or array items, otherwise 0.
- [x] `insert` (inline only): accepts `"default=Customer"` and a plain `"Customer"`. The default is used for missing, null and empty values.
- [x] `formatDate` (inline only):
  - [x] Numbers and numeric strings are epoch **milliseconds**. Other strings are ISO 8601, UTC when they have no offset.
  - [x] Optional offset argument: `Z`, `-0800` or `-08:00`. No named zones or DST. Default UTC.
  - [x] Tokens: `YYYY YY MMMM MMM MM M DD D dddd ddd hh h HH H mm m ss s A ZZ Z`, plus `[literal]`. English names. Other characters print unchanged.
  - [x] A missing date prints nothing. An invalid date or offset is a render error. Guard against out-of-range dates and integer overflow.

### Engine verification

- [x] Unit tests for every item above.
- [x] Import the handlebars.js spec cases for supported features, test-time only. List each deliberate difference (for example, blank objects) with its reason. Known from the parser: standalone lines and `~` in `else if` chains and around the `else` of `{{^x}}` (Handlebars looks at the wrong branch), and `{{{x}}}}` is output followed by `}`. Known from the interpreter: 0 and `""` are falsy for `with` and sections too, strings have no indexes, objects print blank, a `null` context stays `null` inside nested blocks (Handlebars replaces it with `{}`), and `lookup` finds nothing for a key that is null, missing, an array or an object.
- [x] libFuzzer targets for the parser, the renderer and `formatDate`, under ASan + UBSan.
- [x] Hostile-template suite: nested `each` explosion, deep nesting, huge output, long-string comparisons in loops, pathological tags and whitespace. Each must hit a limit cleanly.
- [x] Benchmark parse and render of 10 KB, 100 KB and 1 MiB templates. Record the numbers. They decide whether caching ASTs is ever worth it.

## 3. Template cache

Templates live on disk so process memory does not grow. The OS page cache decides what stays in RAM.

- [x] SHA3-256 of the exact template bytes through OpenSSL EVP. Check published test vectors.
- [x] Use a dedicated subdirectory of the configured directory, with files named by 64 lowercase hex characters. Open with `O_NOFOLLOW`.
- [x] Take an exclusive lock on startup, and refuse to start if another process holds it.
- [x] After locking, wipe the cache. Delete only regular files in that subdirectory matching our naming patterns (including temporary files).
- [x] In-memory index only: hash, size and LRU position.
- [x] Insert: write a temporary file, then rename. No `fsync`, since the cache is disposable. Inserting a hash that is already present only refreshes its LRU position.
- [x] Lookup: plain `open` + `read`, no mmap. A missing, short or unreadable file drops the entry and counts as a cache miss.
- [x] Validate hashes as exactly 64 hex characters before they get near a path.
- [x] Evict by LRU on both caps: total bytes (each file rounded up to 4 KiB) and entry count.
- [x] A failed write (for example, a full disk) is logged and never fails the render.
- [x] Tests: eviction order, both caps, startup wipe leaves foreign files alone, locking.

## 4. Configuration and logging

- [x] Environment variables only, prefixed `TEMPLATER_`. An unknown `TEMPLATER_` variable or invalid value is a startup error naming it.
- [x] Every limit is configurable. Defaults:

  | Setting | Default |
  |---|---|
  | Address and port (numeric only) | `0.0.0.0:3000` |
  | Template size | 1 MiB |
  | Data size (bytes of JSON as sent) | 100 KiB |
  | Request body | 8 MiB |
  | Output size | 10 MiB |
  | Block/subexpression nesting | 64 |
  | JSON nesting | 64 |
  | Steps per render | 1,000,000 |
  | Wall clock per render (parse + render) | 100 ms |
| Receiving a request body | 30 s |
  | Connections | 1,024 |
  | Buffered request bodies, total | 256 MiB |
  | Buffered responses, total | 256 MiB |
  | Cache bytes | 1 GiB |
  | Cache entries | 100,000 |
  | Shutdown grace period | 10 s |

- [x] Reject limits that would make the parser's nesting bound unsafe for the main thread's stack size.
- [x] Plain text logs on stdout, every line prefixed with the date and time (ISO 8601, UTC).
- [x] Log startup, shutdown, warnings, and one line per request: status, error code, hash, sizes, duration. Request lines can be turned off.
- [x] Never log template text, data, output or keys. Escape control characters in anything logged, so untrusted content cannot forge lines.

## 5. Render endpoint (plain HTTP)

- [x] Remove the hello-world route and its test. Add a catch-all route: uWebSockets drops the connection when nothing matches.
- [x] `POST /render` with a JSON body holding **exactly one** of `hash` or `template`, plus optional `format` (`html` default, or `text`) and optional `data`. Ignore unknown fields in this envelope. (Fields a template references but the data lacks are blank, and data the template does not use is ignored.)
- [x] Always compute the hash from the decoded template's UTF-8 bytes. Never trust a client's hash for a supplied template.
- [x] Cache a supplied template once it parses, even if its render then fails. Never cache one that does not parse.
- [x] Success: `200`, raw output as `text/html; charset=utf-8` or `text/plain; charset=utf-8`, with a `Template-Hash` header.
- [x] Errors: `{"error": code, "message": ..., "line": n, "column": n}`, with line and column only where they apply.

  | Status | When |
  |---|---|
  | 400 | Malformed request |
  | 401 | Missing or wrong key, or no client certificate when one is required |
  | 404 | `template_not_cached` (cache miss), or a different code for an unknown path |
  | 405 | Wrong method |
| 408 | Request body took too long to arrive |
  | 413 | Template, data, body or JSON nesting over a limit |
  | 422 | Template does not parse, render failed, or a render limit was exceeded |
  | 503 | Overloaded, with `Retry-After` |

- [x] Scan the body once **before** building the JSON document: enforce the nesting limit, and measure `data` as sent against the data limit. A value `[[],[],...]` expands many times over in memory, so do not build a document from anything outside the four known fields.
- [x] Count body bytes as they arrive, including chunked bodies that have no `Content-Length`.
- [x] Reject an oversized body early and close the connection.
- [x] Log one line per request with `Logger::request`, and the cache's warnings through the `Logger`.
- [x] End-to-end tests: cache miss then supply then hit, both formats, every error, keep-alive, chunked bodies, bodies split across many packets.

## 6. Limits and overload

- [x] Everything runs on the event-loop thread. Once a body is complete, parse, render and respond synchronously, with no queue.
- [x] Apply the wall-clock deadline to template parsing as well as rendering. Calibrate the step budget and deadline from the phase 2 benchmark: a maximum-size legitimate template must fit comfortably.
- [x] Register `onAborted` while a body is arriving, and drop the request's state when it fires.
- [x] Enforce the connection cap with `filter`, and the body and response caps with `503`. Release every reservation on every path, including aborts.
- [x] Count responses still unsent to slow clients against the response cap.
- [x] One request at a time per connection, no pipelining. Clients wanting parallel renders open more connections. uWebSockets already closes a connection that sends a request while another is pending: test and document it.
- [x] uWebSockets hard-codes a 10 s idle timeout and resets it as body bytes arrive. Accept and document it, and add our own total deadline for receiving a request.
- [x] Catch allocation failure and exceptions around each request: fail that request only.
- [x] Graceful shutdown on SIGTERM or SIGINT, with handlers installed explicitly because we run as PID 1: stop accepting, finish requests already arriving or being sent within the grace period, exit 0. A second signal exits immediately.
- [x] Fix `Server::stop()` as needed. It currently closes every connection at once.
- [x] Signal handlers only set a flag that an event-loop timer checks. `Loop::defer` takes a lock and is unsafe in a signal handler.
- [x] Tests: aborts at every stage, overload, shutdown under load, and the hostile-template suite over HTTP. Other requests may be delayed by a deadline's length, but must succeed.

## 7. TLS and authentication

- [x] Build uSockets with OpenSSL (`LIBUS_USE_OPENSSL` instead of `LIBUS_NO_SSL`, and compile `crypto/sni_tree.cpp`). Run either `uWS::App` or `uWS::SSLApp` behind one interface.
- [x] TLS 1.2 and 1.3, PEM cert and key files. Check at startup that they load and match. Rotation is a restart.
- [x] `TEMPLATER_AUTH=none|key|client-cert`, exactly one mode. TLS is optional with `none` and **mandatory** otherwise: refuse to start without it.
- [x] `key` mode: `Authorization: Bearer <key>`, checked before the body is read. Keys come from `TEMPLATER_KEYS_FILE`, one per line, so they can be rotated. Refuse to start if it is empty. Compare in constant time.
- [x] `client-cert` mode: any certificate signed by the configured CA is accepted. Refuse to start without a CA. The handshake accepts clients without a certificate, and `/render` answers them 401, checked before the body is read. A certificate that fails verification still fails the handshake.
- [x] **Security:** authorize a render only when the native `SSL` handle has a peer certificate **and** `SSL_get_verify_result` is `X509_V_OK`. The verify result alone is also OK when no certificate was sent.
- [x] Turn TLS session resumption off on the native `SSL_CTX` (no cache, no tickets). Tested: with the uSockets defaults and a client CA, every client that tries to resume fails the handshake, because no session ID context is set.
- [x] Test client-cert mode with: no certificate, wrong CA, expired, self-signed, wrong key usage, valid. Only the valid one may render. Without a certificate, `/render` is 401 while `/healthz` and `/metrics` work. (They are not 401 yet; phase 8 must extend `ClientCertAuth.WithoutACertificateOnlyRenderIsRefused` to expect 200.)
- [x] Test that `key` and `client-cert` refuse plaintext, and every refused startup combination.

## 8. Health and metrics

- [ ] `GET /healthz` and `GET /metrics` on the normal port. No separate listener.
- [ ] Both are open in every auth mode, needing neither a key nor a certificate.
- [ ] Prometheus text format: renders by result, cache hits, misses, evictions, bytes and entries, connections, and a latency histogram. No template content, data, or per-hash labels.
- [ ] Document that probes can be delayed while renders run, so probe timeouts should be a second or more.

## 9. Docker image

- [ ] Multi-stage Dockerfile: Debian 13 builder with its packaged static OpenSSL 3.5, then `scratch` with the binary, a numeric non-root user, and a writable `/cache` volume.
- [ ] amd64 and arm64, each under 15 MB.
- [ ] Check in the real scratch image that the bind works. uSockets calls `getaddrinfo`, which is fragile in static glibc, hence numeric addresses only.
- [ ] Verify with a read-only root filesystem, as non-root, with SIGTERM as PID 1.
- [ ] Document that `/cache` must be a disk volume: on tmpfs it is RAM the OS cannot drop.
- [ ] Add `.dockerignore`.

## 10. Finish

- [ ] CI: build, unit and end-to-end tests, ASan + UBSan, a short fuzz run, static check, image build and smoke test.
- [ ] Load benchmark over keep-alive connections: report throughput and latency for 100 KB templates per replica, and how many replicas 1,000 renders/s takes. Reported, not a pass/fail gate.
- [ ] Soak test: hours of mixed valid and hostile traffic with cache churn. Memory, file descriptors and disk use must stay flat.
- [ ] README: API with the hash-then-supply flow and a client example, template language and every difference from Handlebars and SendGrid, configuration reference, auth and TLS, Docker, scaling with replicas.
- [ ] Security review of the finished code: parser, cache paths, auth, limits.
