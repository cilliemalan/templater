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
| 10 KB | 76 µs | 52 µs | 0.13 ms | 3,413 | 10 KB | 51 KB |
| 100 KB | 754 µs | 502 µs | 1.26 ms | 35,249 | 102 KB | 600 KB |
| 1 MiB | 8,773 µs | 5,674 µs | 14.45 ms | 371,422 | 1,078 KB | 6,824 KB |

What follows from them:

- **The AST cache pays.** Parsing is about 60% of the time of a parse and
  render, and a cache hit skips it: a 100 KB template that is cached costs
  0.50 ms to render instead of 1.26 ms, 2.5 times as fast. The price is
  memory: a parsed template takes about 6 times its size besides its text, so
  the default cache of 256 MiB holds about 380 templates of 100 KB, or tens
  of thousands of templates of a few KB.
- **The step budget fits.** A maximum-size template of this kind takes 371,422
  steps: the default budget of 1,000,000 leaves room for 2.7 times as much
  work per byte.
- **The deadline fits.** A maximum-size template takes 14 ms to parse and
  render, against the default deadline of 100 ms.
- **Throughput.** On this machine, one core does about 2,000 renders per
  second of a cached 100 KB template in the engine alone, before HTTP, and
  about 790 when each render parses.

## Load

`test/bench/load-bench.sh` (release preset) starts the real binary on
loopback, with request logging off and an empty cache, and runs
`build/load_bench` against it. Each connection is kept alive and sends one
request at a time, waiting for each reply. The template is the 100 KB one
above, with the same data, and its output is 103 KB. A **hash** request sends
the template's hash and the data (955 bytes), so the server finds the parsed
template in the cache and renders it. A **template** request sends the whole
template every time (105 KB), as a client would that never uses the cache:
the server receives, scans and hashes it, and then finds it in the cache too,
so it does not parse it either. Each row runs for 5 s. The client runs on the
same machine, on other cores.

Measured on 2026-12-02, on an Intel Core Ultra 7 155H, with GCC 13.3. This
laptop's rates vary by about 15% from run to run:

| Request | Connections | Renders/s | p50 | p90 | p99 | Max |
|---|---|---|---|---|---|---|
| hash | 1 | 1,209 | 0.83 ms | 0.99 ms | 1.32 ms | 3.33 ms |
| hash | 2 | 1,739 | 1.14 ms | 1.22 ms | 1.34 ms | 3.10 ms |
| hash | 4 | 1,740 | 1.75 ms | 3.47 ms | 3.61 ms | 4.68 ms |
| hash | 16 | 1,437 | 10.27 ms | 13.45 ms | 25.07 ms | 27.90 ms |
| hash | 64 | 1,573 | 36.97 ms | 46.59 ms | 73.48 ms | 112.46 ms |
| template | 1 | 682 | 1.41 ms | 1.73 ms | 2.16 ms | 4.51 ms |
| template | 2 | 771 | 2.53 ms | 2.66 ms | 3.72 ms | 5.22 ms |
| template | 4 | 735 | 4.16 ms | 8.15 ms | 9.67 ms | 12.20 ms |
| template | 16 | 668 | 23.86 ms | 26.46 ms | 49.84 ms | 68.76 ms |
| template | 64 | 667 | 92.76 ms | 108.54 ms | 184.84 ms | 217.63 ms |

No request failed. What follows from them:

- **One replica does about 1,700 renders/s of 100 KB templates by hash**, one
  core's worth. A hit costs about 0.57 ms in all: the engine's render of
  0.50 ms, and about 0.07 ms for HTTP, the envelope and the cache lookup.
  With the disk cache, which read and parsed the template on every request,
  the same replica did about 660 renders/s: the AST cache is 2.6 times the
  throughput. Two connections are enough to keep the replica busy: one
  request is on the wire while the other renders.
- **1,000 renders/s takes 1 replica** at about 60% load, and 2 to keep that
  rate with one replica down or with room for bursts. Smaller templates go
  further: the cost of a render is close to proportional to template size.
- **Sending the template every time costs over half of the throughput**
  (about 770 renders/s), for receiving, scanning and hashing 105 KB per
  request, about 0.7 ms: more than the render itself, now that a hit skips
  the parse. Clients should send the hash first, and the template only on
  `template_not_cached`.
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

There are no results here yet: on the laptop above, with 4 replicas, the
replicas' CPUs averaged 1,273 MHz of their 4,650 MHz under load (on
2026-12-02), and the script warned.
