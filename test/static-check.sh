#!/bin/sh
# Static-link check: the release binary must
# need no shared libraries. Usage: test/static-check.sh [path/to/templater]
set -eu
bin=${1:-build/templater}
[ -x "$bin" ] || { echo "FAIL: $bin is not an executable" >&2; exit 1; }

desc=$(file -b "$bin")
echo "file: $desc"
case "$desc" in
    *"statically linked"*|*"static-pie linked"*) ;;
    *) echo "FAIL: file does not report a static binary" >&2; exit 1 ;;
esac

# ldd exits non-zero for a static binary; its message differs between glibc
# ("not a dynamic executable") and musl (which names its own loader, a .so). A
# resolved library is listed with "=>" or a load address.
if ldd "$bin" 2>&1 | grep -qE '=>|\(0x'; then
    echo "FAIL: ldd lists shared libraries:" >&2
    ldd "$bin" >&2
    exit 1
fi
echo "PASS: $bin is statically linked"
