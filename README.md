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
