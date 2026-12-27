#!/usr/bin/env bash
# Run this by hand on Narval. Loads the gcc + cmake modules,
# configures and builds the same CMakeLists.txt the laptop uses, then runs ctest so a bad
# module load or a missing GTest/zlib shows up here rather than mid-sbatch.
#
# Usage: bash narval/build.sh
# Override the build directory with LOB_BUILD (defaults to $SCRATCH if set, else $HOME) --
# project-space home directories on Alliance clusters are typically quota-limited, so a
# multi-GB build tree belongs on scratch, not home.
set -euo pipefail

module load gcc cmake

B="${LOB_BUILD:-${SCRATCH:-$HOME}/lob-build/$(basename "$PWD")}"
mkdir -p "$B"

cmake -S . -B "$B" -DCMAKE_BUILD_TYPE=Release
cmake --build "$B" -j "$(nproc)"
ctest --test-dir "$B" --output-on-failure -j "$(nproc)"

echo "narval/build.sh: built in $B"
