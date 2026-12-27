#!/usr/bin/env bash
# Configure + build in WSL (build tree on the Linux filesystem, never on D:),
# then run every registered test. Usage (from Windows): wsl -d Ubuntu -- bash tools/build.sh
set -euo pipefail
B="${LOB_BUILD:-$HOME/lob-build/$(basename "$PWD")}"
mkdir -p "$B"
cmake -S . -B "$B" -DCMAKE_BUILD_TYPE=Release >"$B/configure.log" 2>&1 || { tail -40 "$B/configure.log"; exit 1; }
if ! cmake --build "$B" -j 8 >"$B/build.log" 2>&1; then
  grep -E "error" "$B/build.log" | head -40; tail -15 "$B/build.log"; exit 1
fi
grep -E "warning" "$B/build.log" | head -20 || true
ctest --test-dir "$B" --output-on-failure -j 4 | tail -25
