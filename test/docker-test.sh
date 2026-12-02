#!/bin/bash
# Builds the image for amd64 and arm64, checks that each is under 15 MB, and
# runs the native one the way production does: from scratch, as a non-root
# user, with a read-only root filesystem and a /cache volume. It must bind,
# render, cache, and exit 0 on SIGTERM as PID 1.
# Usage: test/docker-test.sh [image-tag]
set -eu
cd "$(dirname "$0")/.."
tag=${1:-templater:test}
limit=$((15 * 1000 * 1000))
work=$(mktemp -d)
container=
cleanup() {
    [ -n "$container" ] && docker rm -f "$container" >/dev/null 2>&1
    [ -n "${volume:-}" ] && docker volume rm "$volume" >/dev/null 2>&1
    rm -rf "$work"
}
trap cleanup EXIT
fail() {
    echo "FAIL: $*" >&2
    [ -n "$container" ] && docker logs "$container" >&2
    exit 1
}

# Size: the uncompressed contents of each architecture's image.
for arch in amd64 arm64; do
    docker buildx build --quiet --platform "linux/$arch" \
        --output "type=local,dest=$work/$arch" . >/dev/null
    size=$(du -sb "$work/$arch" | cut -f1)
    echo "$arch: $size bytes"
    [ "$size" -lt "$limit" ] || fail "the $arch image is $size bytes, over $limit"
    file -b "$work/$arch/templater" | grep -q "statically linked" ||
        fail "the $arch binary is not static"
done

native=$(docker version --format '{{.Server.Arch}}')
docker buildx build --quiet --platform "linux/$native" --load -t "$tag" . >/dev/null

# Run: read-only root, a fresh volume for /cache, no capabilities, and the
# image's own user. Port 0 is avoided: the test needs to know the port.
volume=templater-test-$$
docker volume create "$volume" >/dev/null
container=$(docker run -d --read-only --cap-drop ALL \
    --security-opt no-new-privileges -v "$volume:/cache" \
    -e TEMPLATER_LISTEN=0.0.0.0:3000 -p 127.0.0.1::3000 "$tag")
port=$(docker port "$container" 3000/tcp | head -n1 | sed 's/.*://')

for _ in $(seq 100); do
    docker logs "$container" 2>&1 | grep -q "listening on 0.0.0.0:3000" && break
    sleep 0.1
done
docker logs "$container" 2>&1 | grep -q "listening on 0.0.0.0:3000" || fail "the server did not bind"

[ "$(docker inspect -f '{{.State.Pid}}' "$container")" != 0 ] || fail "not running"
user=$(docker inspect -f '{{.Config.User}}' "$container")
[ "$user" = 65532:65532 ] || fail "runs as '$user'"

url="http://127.0.0.1:$port"
[ "$(curl -fsS "$url/healthz")" = ok ] || fail "healthz"
template='Hello {{name}}!'
hash=$(printf '%s' "$template" | openssl dgst -sha3-256 -r | cut -d' ' -f1)
status=$(curl -s -o /dev/null -w '%{http_code}' "$url/render" -d '{"hash": "'"$hash"'"}')
[ "$status" = 404 ] || fail "hash before the template: $status"
reply=$(curl -fsS "$url/render" -d '{"template": "'"$template"'", "data": {"name": "world"}}')
[ "$reply" = "Hello world!" ] || fail "render: $reply"
reply=$(curl -fsS "$url/render" -d '{"hash": "'"$hash"'", "data": {"name": "cache"}}')
[ "$reply" = "Hello cache!" ] || fail "render from the cache: $reply"

# SIGTERM to PID 1 shuts down gracefully, well within docker stop's 10 s.
start=$(date +%s)
docker stop "$container" >/dev/null
[ $(($(date +%s) - start)) -lt 5 ] || fail "SIGTERM took too long"
code=$(docker inspect -f '{{.State.ExitCode}}' "$container")
[ "$code" = 0 ] || fail "exit code $code after SIGTERM"
docker logs "$container" 2>&1 | grep -q " INFO stopped" || fail "no stopped line"
echo "PASS: the image binds, renders and caches read-only as non-root, and stops on SIGTERM"
