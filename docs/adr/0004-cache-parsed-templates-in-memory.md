# Cache parsed templates in memory

The template cache holds parsed templates (AST and source together) in memory, in an LRU bounded by bytes and by entries, and a hit renders without parsing. It replaces a cache of template files on disk, and there is no option to keep one.

The disk cache's one advantage was that it kept templates out of process memory, but it was wiped on every start, so it never outlived the process: its persistence was worth nothing, and its cost was a volume, an exclusive lock and the file handling that the security review had to harden. And every hit read the file and parsed it again. Parsing is about 60% of a parse and render ([benchmarks](../benchmarks.md)), so a cached AST makes a hit of a 100 KB template about 2.5 times as fast, and a replica serves about 2.6 times as many renders by hash.

The price is memory: a parsed template takes about 6 times its size besides its text. The engine reports exactly what each template holds, so the cache can stay within `TEMPLATER_CACHE_MAX_SIZE` (256 MiB by default) counted in real bytes rather than estimated, and still holds tens of thousands of templates of a few KB.

## Considered Options

- **Keep the disk cache and rely on the page cache**: the argument was that the OS keeps hot templates in RAM and drops cold ones when memory is short, so the cache costs no memory we must budget for. It lost because the page cache only holds the source: every hit still parses, which is most of the cost. On tmpfs, or a Kubernetes `emptyDir` in memory, the files are memory the OS cannot drop anyway, counted against the container's limit.
- **Cache source text in memory**: no volume, but a hit still parses, saving only the file read.
- **Cache both, ASTs in memory over source on disk**: two caches to bound and keep consistent, for a second tier that is cold after every restart.

## Consequences

- The container needs no volume and runs with a read-only root filesystem.
- A replica's memory limit must include the cache: about 850 MiB with the defaults.
- A cached template may be rendered only before the next insert, which may evict it, so the render service inserts before it renders and never during.
