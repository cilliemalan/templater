# Run everything on one thread

Templater does network I/O, file I/O, parsing and rendering on a single event-loop thread, and scales by running more replicas. This removes queues, locks and cross-thread response handling. A render blocks every other request in that replica, including health checks, so the per-render deadline is short (100 ms by default).

## Considered Options

- **Event loop plus worker pool**: keeps health checks responsive during slow renders, at the cost of concurrency code throughout. Hostile templates could still saturate it by occupying every worker.

## Consequences

Each replica has its own template cache, so a template is supplied once per replica and takes disk space in each.
