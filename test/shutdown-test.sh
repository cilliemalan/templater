#!/bin/bash
# Signals reach the real binary: SIGTERM drains and exits 0, finishing a
# request in progress, and a second signal exits at once with 1.
# Usage: test/shutdown-test.sh path/to/templater
set -eu
bin=${1:-build/templater}
work=$(mktemp -d)
trap 'kill -9 $pid 2>/dev/null || true; rm -rf "$work"' EXIT
fail() { echo "FAIL: $*" >&2; cat "$work/log" >&2; exit 1; }

# Starts the server, and sets $pid and $port.
start() {
    : >"$work/log"
    TEMPLATER_LISTEN=127.0.0.1:0 TEMPLATER_CACHE_DIR="$work" "$bin" >"$work/log" &
    pid=$!
    for _ in $(seq 100); do
        port=$(sed -n 's/.* listening on 127\.0\.0\.1:\([0-9]*\).*/\1/p' "$work/log")
        [ -n "$port" ] && return
        sleep 0.05
    done
    fail "the server did not start"
}

# Waits for the server to exit, and sets $status.
finish() {
    for _ in $(seq 100); do
        kill -0 "$pid" 2>/dev/null || break
        sleep 0.05
    done
    kill -0 "$pid" 2>/dev/null && fail "the server did not exit"
    status=0
    wait "$pid" || status=$?
}

body='{"template": "ok"}'
head="POST /render HTTP/1.1\r\nHost: x\r\nContent-Length: ${#body}\r\n\r\n"

# Idle: SIGTERM exits 0.
start
kill -TERM "$pid"
finish
[ "$status" = 0 ] || fail "exit status $status after SIGTERM"
grep -q " INFO stopped" "$work/log" || fail "no stopped line"

# A body arriving when SIGTERM comes is still answered.
start
exec 3<>"/dev/tcp/127.0.0.1/$port"
printf "$head%s" "${body:0:5}" >&3
sleep 0.2
kill -TERM "$pid"
sleep 0.2
kill -0 "$pid" 2>/dev/null || fail "exited with a request in progress"
printf '%s' "${body:5}" >&3
reply=$(cat <&3)
exec 3>&-
case "$reply" in
    "HTTP/1.1 200 OK"*ok) ;;
    *) fail "unexpected reply: $reply" ;;
esac
finish
[ "$status" = 0 ] || fail "exit status $status after a graceful shutdown"

# A second signal exits at once, with 1.
start
exec 3<>"/dev/tcp/127.0.0.1/$port"
printf "$head%s" "${body:0:5}" >&3
sleep 0.2
kill -TERM "$pid"
sleep 0.2
kill -0 "$pid" 2>/dev/null || fail "exited with a request in progress"
kill -INT "$pid"
finish
exec 3>&-
[ "$status" = 1 ] || fail "exit status $status after a second signal"
grep -q " WARN stopping at once (a second signal)" "$work/log" || fail "no warning for the second signal"
echo "ok"
