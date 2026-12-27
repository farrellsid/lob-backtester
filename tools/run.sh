#!/usr/bin/env bash
# Run one built app: wsl -d Ubuntu -- bash tools/run.sh <app> [args...]
set -euo pipefail
B="${LOB_BUILD:-$HOME/lob-build/$(basename "$PWD")}"
app="$1"; shift
case "$app" in */*|.*) echo "bad app name"; exit 2;; esac
bash tools/build.sh >/dev/null 2>&1 || { echo "RUN FAIL: build failed"; bash tools/build.sh | tail -40; exit 1; }
[ -x "$B/bin/$app" ] || { echo "RUN FAIL: app $app not built (apps/$app.cpp missing?)"; exit 1; }
exec "$B/bin/$app" "$@"
