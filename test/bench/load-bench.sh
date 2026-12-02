#!/bin/bash
# Starts a server with request logging off and a fresh cache, and runs
# load_bench against it. Use a release build.
# Usage: test/bench/load-bench.sh [build directory] [load_bench arguments after the port...]
set -eu
build=${1:-build}
shift || true
work=$(mktemp -d)
trap 'kill $pid 2>/dev/null || true; wait $pid 2>/dev/null || true; rm -rf "$work"' EXIT
TEMPLATER_LISTEN=127.0.0.1:0 TEMPLATER_CACHE_DIR="$work" TEMPLATER_LOG_REQUESTS=false \
    "$build/templater" >"$work/log" &
pid=$!
port=
for _ in $(seq 100); do
    port=$(sed -n 's/.* listening on 127\.0\.0\.1:\([0-9]*\).*/\1/p' "$work/log")
    [ -n "$port" ] && break
    sleep 0.05
done
[ -n "$port" ] || { echo "the server did not start" >&2; cat "$work/log" >&2; exit 1; }
"$build/load_bench" "$port" "$@"
