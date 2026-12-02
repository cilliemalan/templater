# Benchmarks

## Engine

`build/engine_bench` (release preset) parses and renders templates made by
repeating a section of a typical HTML email: text, output tags, an `each` over
five items, `if`, `equals`, `greaterThan`, `insert`, `length` and `formatDate`.
Each row is the mean over at least 2 s, on one core. **Steps** is the fewest
that the render needs. **AST** is the memory that the parsed template holds
besides its text.

Measured on 2026-12-02, on an Intel Core Ultra 7 155H, with GCC 13.3:

| Template | Parse | Render | Total | Steps | Output | AST |
|---|---|---|---|---|---|---|
| 10 KB | 68 µs | 48 µs | 0.12 ms | 3,413 | 10 KB | 51 KB |
| 100 KB | 693 µs | 504 µs | 1.20 ms | 35,249 | 102 KB | 600 KB |
| 1 MiB | 7,836 µs | 5,392 µs | 13.23 ms | 371,422 | 1,078 KB | 6,824 KB |

What follows from them:

- **No AST cache.** Parsing is about 60% of the time of a render, but a
  parsed template takes about 6 times its size in memory. Caching ASTs would
  save at most 0.7 ms per 100 KB render, and would hold the template cache's
  contents in process memory, many times over. The template cache stays on
  disk, and every render parses.
- **The step budget fits.** A maximum-size template of this kind takes 371,422
  steps: the default budget of 1,000,000 leaves room for 2.7 times as much
  work per byte.
- **The deadline fits.** A maximum-size template takes 13 ms to parse and
  render, against the default deadline of 100 ms.
- **Throughput.** On this machine, one replica does about 830 renders per
  second of 100 KB templates in the engine alone, before HTTP and the cache.
