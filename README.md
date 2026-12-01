# Templater

A microminimal templating engine.

## Build

Install CMake 3.20 or newer, Git and a C/C++17 compiler. The first configure
downloads the third-party libraries with CMake `FetchContent`.

```sh
cmake -B ooo -DCMAKE_BUILD_TYPE=Release
cmake --build ooo
```

On Linux, `ooo/templater` is fully statically linked, including the standard C
library. Pass `-DTEMPLATER_STATIC=OFF` to link it dynamically.

## Run

```sh
ooo/templater
curl http://localhost:3000/
```

## Tests

- `ooo/testtemplater` runs the unit tests.
- `test/static-check.sh [binary]` checks that a binary is statically linked.
