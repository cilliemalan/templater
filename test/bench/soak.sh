#!/bin/bash
# Starts a server with request logging off, a fresh cache with small caps so it
# churns, and a short receive timeout, and runs the soak test against it for
# the given time (default 2 hours). Use a release build, or a sanitizer build
# with longer timeouts: TEMPLATER_RENDER_TIMEOUT=2s TEMPLATER_RECEIVE_TIMEOUT=8s
# (other TEMPLATER_ variables pass through). The receive timeout must stay
# under the 10 s idle timeout of uWebSockets, and many render timeouts long: a
# request waiting behind renders that run to their deadline can see 408.
# Usage: test/bench/soak.sh [build directory] [seconds] [workers]
set -eu
build=${1:-build}
seconds=${2:-7200}
workers=${3:-8}
cache_max=$((4 << 20))
work=$(mktemp -d)
trap 'kill $pid 2>/dev/null || true; wait $pid 2>/dev/null || true; rm -rf "$work"' EXIT
TEMPLATER_LISTEN=127.0.0.1:0 TEMPLATER_CACHE_DIR="$work" TEMPLATER_LOG_REQUESTS=false \
    TEMPLATER_CACHE_MAX_SIZE=$cache_max TEMPLATER_CACHE_MAX_ENTRIES=400 TEMPLATER_RECEIVE_TIMEOUT=${TEMPLATER_RECEIVE_TIMEOUT:-3s} \
    "$build/templater" >"$work/log" &
pid=$!
port=
for _ in $(seq 100); do
    port=$(sed -n 's/.* listening on 127\.0\.0\.1:\([0-9]*\).*/\1/p' "$work/log")
    [ -n "$port" ] && break
    sleep 0.05
done
[ -n "$port" ] || { echo "the server did not start" >&2; cat "$work/log" >&2; exit 1; }
status=0
"$build/soak" "$pid" "$port" "$work" "$cache_max" "$seconds" "$workers" || status=$?
if [ "$status" != 0 ]; then
    echo "server log:" >&2
    tail -n 20 "$work/log" >&2
fi
exit "$status"
