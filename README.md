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
build/templater
curl http://localhost:3000/
```

## Configuration

Settings come from environment variables only. An unknown `TEMPLATER_`
variable, or an invalid value, stops startup with an error naming it.

| Variable | Default | |
|---|---|---|
| `TEMPLATER_LISTEN` | `0.0.0.0:3000` | Numeric address and port; IPv6 as `[::]:3000` |
| `TEMPLATER_CACHE_DIR` | `/cache` | Directory for the template cache |
| `TEMPLATER_MAX_TEMPLATE_SIZE` | `1MiB` | Under 4 GiB |
| `TEMPLATER_MAX_DATA_SIZE` | `100KiB` | Bytes of JSON as sent |
| `TEMPLATER_MAX_BODY_SIZE` | `8MiB` | |
| `TEMPLATER_MAX_OUTPUT_SIZE` | `10MiB` | |
| `TEMPLATER_MAX_NESTING` | `64` | Blocks and subexpressions, counted together |
| `TEMPLATER_MAX_JSON_NESTING` | `64` | |
| `TEMPLATER_MAX_STEPS` | `1000000` | Per render |
| `TEMPLATER_RENDER_TIMEOUT` | `100ms` | Parse and render |
| `TEMPLATER_MAX_CONNECTIONS` | `1024` | |
| `TEMPLATER_MAX_BUFFERED_BODIES` | `256MiB` | Total |
| `TEMPLATER_MAX_BUFFERED_RESPONSES` | `256MiB` | Total |
| `TEMPLATER_CACHE_MAX_SIZE` | `1GiB` | Each file rounded up to 4 KiB |
| `TEMPLATER_CACHE_MAX_ENTRIES` | `100000` | |
| `TEMPLATER_SHUTDOWN_GRACE` | `10s` | May be `0s` |
| `TEMPLATER_LOG_REQUESTS` | `true` | `true` or `false` |

Counts are positive decimal integers. Sizes are counts, optionally followed by
`B`, `KiB`, `MiB` or `GiB`. Durations are counts followed by `ms` or `s`.

`TEMPLATER_MAX_NESTING` must leave the main thread's stack (`ulimit -s`) enough
room: 256 KiB plus 4 KiB per level. Startup says how deep it may go.

Logs are plain text on stdout, one line per event, each starting with the UTC
time and a level. Anything untrusted in them is escaped, and template text,
data, output and keys are never logged.

## Tests

`ctest --preset release` (or `debug`, `sanitize`) runs everything:

- `testtemplater` holds the unit tests.
- `test/static-check.sh [binary]` checks that a binary is statically linked. It
  is skipped for a dynamic build.
- `configure-refuses-non-linux` checks that other platforms are refused.

The `fuzz` preset builds libFuzzer targets for the parser, the renderer and
`formatDate` with clang, ASan and UBSan. `ctest --preset fuzz` runs each for
`TEMPLATER_FUZZ_SECONDS` (10 by default), from the seeds in `test/fuzz/corpus`.
Run one for longer by hand:

```sh
cmake --preset fuzz && cmake --build --preset fuzz
build-fuzz/render_fuzzer -dict=test/fuzz/templates.dict build-fuzz/test/fuzz/corpus/render test/fuzz/corpus/render
```

`test/handlebars/spec.json` holds the cases of the handlebars.js specification
that apply to us. `test/handlebars/import.js` explains how to regenerate it, and
`test/engine/handlebars_test.cpp` lists where we differ, and why.

`build/engine_bench` times the engine. See [docs/benchmarks.md](docs/benchmarks.md).
