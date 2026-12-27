#!/usr/bin/env bash
# Build, then run tests/acceptance/test_<name>.cpp.
# Fails if the test binary does not exist (its headers are missing) or any test fails/skips.
set -uo pipefail
name="$1"
B="${LOB_BUILD:-$HOME/lob-build/$(basename "$PWD")}"
rm -f "$B/bin/test_$name"
bash tools/build.sh >/dev/null 2>&1 || { echo "ACCEPT FAIL: build failed"; bash tools/build.sh | tail -40; exit 1; }
bin="$B/bin/test_$name"
[ -x "$bin" ] || { echo "ACCEPT FAIL: $bin not built (a required header is missing)"; exit 1; }
out="$("$bin" 2>&1)"; rc=$?
echo "$out" | tail -5
if [ $rc -ne 0 ]; then echo "ACCEPT FAIL: tests failed"; exit 1; fi
if echo "$out" | grep -qE "SKIPPED|DISABLED"; then echo "ACCEPT FAIL: skipped tests"; exit 1; fi
echo "ACCEPT OK: test_$name"
