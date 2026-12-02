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

## Load

`test/bench/load-bench.sh` (release preset) starts the real binary on
loopback, with request logging off and a fresh cache, and runs
`build/load_bench` against it. Each connection is kept alive and sends one
request at a time, waiting for each reply. The template is the 100 KB one
above, with the same data, and its output is 103 KB. A **hash** request sends
the template's hash and the data (955 bytes), so the server reads the template
from the cache, parses and renders it. A **template** request sends the whole
template every time (105 KB), as a client would that never uses the cache.
Each row runs for 5 s. The client runs on the same machine, on other cores.

Measured on 2026-12-02, on an Intel Core Ultra 7 155H, with GCC 13.3:

| Request | Connections | Renders/s | p50 | p90 | p99 | Max |
|---|---|---|---|---|---|---|
| hash | 1 | 598 | 1.62 ms | 2.00 ms | 2.27 ms | 3.09 ms |
| hash | 2 | 661 | 3.01 ms | 3.08 ms | 3.33 ms | 4.67 ms |
| hash | 4 | 656 | 4.57 ms | 9.12 ms | 10.65 ms | 11.77 ms |
| hash | 16 | 654 | 22.67 ms | 24.60 ms | 45.89 ms | 69.37 ms |
| hash | 64 | 659 | 95.63 ms | 96.29 ms | 190.86 ms | 192.57 ms |
| template | 1 | 435 | 2.28 ms | 2.35 ms | 2.93 ms | 3.23 ms |
| template | 2 | 458 | 4.32 ms | 4.42 ms | 5.38 ms | 8.24 ms |
| template | 4 | 458 | 6.55 ms | 13.07 ms | 13.49 ms | 18.47 ms |
| template | 16 | 456 | 32.69 ms | 33.37 ms | 65.80 ms | 92.96 ms |
| template | 64 | 453 | 138.67 ms | 140.27 ms | 277.08 ms | 316.55 ms |

No request failed. What follows from them:

- **One replica does about 660 renders/s of 100 KB templates by hash**, one
  core's worth. HTTP, the envelope and the cache read cost about 0.3 ms per
  request on top of the engine's 1.2 ms. Two connections are enough to keep
  the replica busy: one request is on the wire while the other renders.
- **1,000 renders/s takes 2 replicas** at about 76% load each, and 3 to keep
  that rate with one replica down or with room for bursts. Smaller templates
  go further: the cost of a render is close to proportional to template size.
- **Sending the template every time costs about 30% of throughput** (455
  renders/s), for receiving, scanning and hashing 105 KB per request. Clients
  should send the hash first, and the template only on `template_not_cached`.
- **Latency is queueing.** The replica renders one request at a time, so once
  it is saturated, more connections only add waiting: p50 is about the number
  of connections times the time of one render. Requests on a busy replica
  can wait twice that (p99), because the event loop serves the connections
  that are ready in batches. Size replicas for throughput, and keep the
  connections per replica few.

## Replicas

`test/bench/replicas-bench.sh` (release preset, and Docker with Compose)
estimates what a machine of a few cores does. It builds the image, starts
replicas with `test/bench/compose.yaml`, all confined to the same CPUs of this
machine as pods share a node, each with its own cache in memory, and runs
`build/load_bench` against them all from the CPUs that are left. Connection i
goes to replica i modulo their number, as a load balancer that spreads
connections would send it. The client connects to the containers' addresses
on the bridge network, so Docker's port proxy takes no part.

```sh
test/bench/replicas-bench.sh --cores 4   # 4 physical cores, one thread each
test/bench/replicas-bench.sh --vcpus 8   # 4 cores with both threads: a cloud machine of 8 vCPUs
test/bench/replicas-bench.sh --cpuset 2,4,6,8 --replicas 8 -- 8 32
```

`--cores` and `--vcpus` take the fastest cores. There is one replica per CPU
unless `--replicas` says otherwise, and the connection counts default to 1, 2,
4 and 16 per replica. See `--help` for the rest.

The script samples the frequency of the replicas' CPUs during the run and
warns when it stays well below their maximum. Run it only where it does not:
a laptop held back by its power or heat limits measures those limits, not the
server. Use a desktop, a server or a cloud machine, and leave it idle
otherwise. The client needs little: about 0.05 CPUs per replica.

## Soak

`test/bench/soak.sh [build] [seconds] [workers]` (release preset; default two
hours and 8 workers) starts the real binary with a 4 MiB, 400-entry cache and
a 3 s receive timeout, and runs `build/soak` against it. Each worker keeps a
connection alive and picks a request at random:

- **Valid, about three quarters:** the hash-then-supply flow over a pool of
  2,000 templates of 0.3 to 16 KB, 70% of the time from a hot 100. The pool is
  several times what the cache holds, so it hits, misses, inserts and evicts
  all the time. Also valid renders in chunked bodies.
- **Hostile:** `each` explosions (step limit), deep nesting, huge output,
  long string comparisons in a loop, parse errors, unknown helpers, invalid
  dates, malformed and too-deep JSON, oversized data, bad and unknown hashes,
  both `hash` and `template`, unknown paths, wrong methods, and a
  `Content-Length` over the body limit.
- **Dropped connections:** partway through a body, and before reading a 2 MB
  reply. One more thread at a time sends a body that stops arriving, and gets
  408.

Every reply must have the status and error code it should, or the soak stops
at once. Every half second it samples the server's resident memory, open file
descriptors, and the cache's bytes on disk, which must never pass the cap (with
4 MiB of slack for temporary files). At the end, the peak memory and file
descriptors of the last quarter must be no higher than those of the quarter
after the warmup (memory within 10% + 4 MiB, descriptors within the number of
connections). Once idle, the server must hold the descriptors it had before
the traffic, count one connection (the soak's own), hold no bytes for bodies or
replies, and the cache must have evicted.

Run on 2026-12-02 for 9 minutes, on an Intel Core Ultra 7 155H, with GCC 13.3:
838,425 requests, all answered as they should be. Resident memory moved
between 6 and 36 MiB as renders came and went, and was back at 6 MiB at the
end. File descriptors stayed between 20 and 25, and returned to their idle
count. The cache stayed at 3.6 to 3.8 MiB on disk, with 477,191 hits, 160,535
misses and 151,682 evictions. A 3-minute run of the sanitizer build
(`TEMPLATER_RENDER_TIMEOUT=2s TEMPLATER_RECEIVE_TIMEOUT=8s`) was clean too:
ASan's own quarantine holds its memory at about 300 MiB, flat.
