# Templater: in-memory AST cache

Replace the disk template cache with an in-memory LRU of parsed templates. Work from top to bottom, and tick an item only when its tests pass. Terms are defined in [GLOSSARY.md](../GLOSSARY.md), and the major decisions are in [adr/](adr/).

Don't run long background tasks. Breaking changes are fine.

**Fixed decisions**

- No disk cache, and no option for one. The container needs no volume and runs with a read-only root filesystem.
- The cache holds parsed `Template`s (AST and source together), never bare text. A hit skips the parse.
- Bounded by `TEMPLATER_CACHE_MAX_SIZE` (default 256 MiB, counted exactly) and `TEMPLATER_CACHE_MAX_ENTRIES` (default 100,000), with LRU eviction on both.
- `cache` depends on `engine`. The engine reports a template's memory; the cache never looks inside it.
- Running out of memory still answers `503 out_of_memory` and leaves the cache alone.
- `TEMPLATER_CACHE_DIR` is removed without a trace: an unknown variable like any other.

## 1. Engine: measure a template's memory

- [ ] Give `Template::Storage`'s `monotonic_buffer_resource` a counting upstream resource that records the bytes it hands out.
- [ ] Add `Template::memory_bytes()`: the arena's chunks, plus `source.capacity()`, plus `sizeof(Storage)`.
- [ ] Tests: an empty template, a text-only template and a tag-heavy template report sizes that grow with their content; the count matches what the upstream allocated.

## 2. Cache: in-memory LRU of templates

- [ ] Rewrite `TemplateCache` to hold `Template`s in memory: an LRU list plus an index by hash. Remove the directory, lock, wipe, temporary files, `O_NOFOLLOW`, `disk_size` and `kBlockSize`.
- [ ] An entry's size is `memory_bytes()` plus a fixed per-entry overhead for its hash, index slot and list node. `CacheLimits::max_bytes` and `CacheStats::bytes` count that.
- [ ] `lookup(hash)` returns a `const Template *`, valid until the next `insert`, and makes it the most recently used. Document that lifetime.
- [ ] `insert(hash, Template &&)` evicts by LRU on both caps. A hash already present only becomes the most recently used. A template bigger than the whole cache is not stored.
- [ ] Drop the `Warn` callback if nothing uses it any more.
- [ ] Link `cache` against `engine` in CMake.
- [ ] Rewrite `test/cache/cache_test.cpp`: eviction order, both caps, the oversize template, re-inserting a present hash, hit and miss counts, bytes back to 0 after everything is evicted. Delete the tests for the lock, the wipe and foreign files.
- [ ] Churn test, in place of the soak test: insert templates of mixed sizes, many times the caps, for a few seconds. Take glibc's `mallinfo2()` (`uordblks` plus `hblkhd`) before, during and after. The heap must stay within the byte cap plus a margin throughout, and return close to where it started once the cache is emptied. This catches memory that is freed but never returned to the OS, which LeakSanitizer does not. Skip it under ASan, whose allocator `mallinfo2()` does not measure.

## 3. Render service

- [ ] Hash path: on a hit, render the cached `Template` without parsing; on a miss, answer `404 template_not_cached` as now.
- [ ] Supplied template: hash it, then look it up. On a hit, render the cached `Template` and skip the parse; on a miss, parse, insert it once it parses (whether or not it renders), and render it.
- [ ] Both lookups count in `templater_cache_hits_total` and `templater_cache_misses_total`.
- [ ] Make sure nothing inserts into the cache while a cached `Template` is being rendered.
- [ ] Tests in `render_service_test.cpp`: hash miss, supply, hash hit; supplying a cached template hits; a template that parses but fails to render is cached; one that fails to parse is not.

## 4. Configuration, server and main

- [ ] Remove `TEMPLATER_CACHE_DIR` and the cache directory from `config.h`, `config.cpp`, `server.cpp`, `main.cpp` and the test harness (`harness.h`, `tls_test.cpp`, `auth_test.cpp`, `shutdown-test.sh`, `load-bench.sh`).
- [ ] Change the default `TEMPLATER_CACHE_MAX_SIZE` to 256 MiB. Keep `TEMPLATER_CACHE_MAX_ENTRIES` at 100,000.
- [ ] `config_test.cpp`: `TEMPLATER_CACHE_DIR` is now rejected as unknown, and the new default.
- [ ] `metrics.h`: `templater_cache_bytes` now means bytes in memory; update its help text.

## 5. Docker image

- [ ] Remove the `/cache` directory and `VOLUME /cache` from the `Dockerfile`.
- [ ] `test/docker-test.sh`: run `--read-only` with no volume; it must still bind, render from the cache and exit 0 on SIGTERM.
- [ ] `test/bench/compose.yaml`: remove the tmpfs for `/cache`.

## 6. Remove the soak test

- [ ] Delete `test/bench/soak.cpp` and `test/bench/soak.sh`, and the `soak` target in `test/CMakeLists.txt`.
- [ ] Delete the soak section of `docs/benchmarks.md`, and every other mention of it.

## 7. Measure

- [ ] Rerun `build/engine_bench`, `test/bench/load-bench.sh` and `test/bench/replicas-bench.sh`, and replace their tables in `docs/benchmarks.md`.
- [ ] Replace the "No AST cache" conclusion with the measured cost of a hit, and what a hit saves against a supplied template.

## 8. Documentation

- [ ] ADR 0004: cache parsed templates in memory. Why the disk cache went (wiped on every start, so it only cost a volume), why ASTs despite about 6× their size (a parse is about 60% of a render), and why the page-cache argument lost.
- [ ] ADR 0003: update its consequence: each replica's cache is memory, not disk.
- [ ] README: the quick start without `-v`; the run instructions without a cache directory; "The cache is wiped on startup" becomes "the cache is in memory and starts empty"; the configuration table (no `TEMPLATER_CACHE_DIR`, 256 MiB, no 4 KiB rounding); the metrics table; the Docker section without `/cache` or the tmpfs warning; the memory guidance of about 850 MiB with the defaults (bodies + responses + cache + one render); `render_timeout` on a hit covers only the render; the throughput numbers from step 7.
- [ ] `docs/security-review.md`: remove the cache-paths section and its findings, or mark them obsolete with the reason.
- [ ] `GLOSSARY.md`: check that **Template cache** and **Cache miss** still fit.
- [ ] Search the repository for `/cache`, `CACHE_DIR`, `page cache`, `disk` and `soak`, and fix what is left.
