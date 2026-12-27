#!/bin/bash
#SBATCH --job-name=lob-bench
#SBATCH --nodes=1
#SBATCH --exclusive
#SBATCH --time=02:00:00
#SBATCH --output=lob-bench-%j.out
#SBATCH --error=lob-bench-%j.err
#
# PREREG.md's headline benchmark run, re-done for the follow-up pass (findings M4/m2): 1 node,
# --exclusive, <= 2 h. Submit it by hand from the repo root on Narval
# (`sbatch --account=<alloc> narval/bench.sbatch`). Produces, under results/narval/:
#   bench_narval.json      -- the same statistics-grade harness as the laptop (10 rounds, the post-hoc
#                              six-arm list: four BBO-read throughput arms -- base/fast/swap/winstd
#                              -- plus the two registered update-only arms, bootstrap CI, paired
#                              ratios): python3 -m analysis.bench --arms ... --resume.
#   perf_<arm>.txt          -- perf stat -e cycles:u,instructions:u,L1-dcache-load-misses:u,
#                              LLC-load-misses:u,dTLB-load-misses:u,branch-misses:u, one run per
#                              arm in the same six-arm list -- the hardware-counter numbers WSL2
#                              cannot give.
#   perf_<arm>_run.json     -- the lob_bench JSON for each perf-wrapped run (message counts,
#                              ns/msg from that single run), needed to turn cycles/instructions
#                              into a per-message rate.
#   lscpu.txt               -- the node this job actually ran on (lscpu can differ node to node).
#
# Slice-only counters (finding M4): perf stat used to wrap the WHOLE lob_bench process -- load, the prefix
# replay and the post-slice decode-only pass included -- which answers "how expensive is reading
# 4 GB of ITCH into RAM" more than "how expensive is the timed slice". `perf stat --delay=-1
# --control fifo:ctl,ack` starts every hardware counter OFF; lob_bench itself (apps/lob_bench.cpp,
# include/lob/perf_ctl.hpp) writes "enable" to the control fifo immediately before the timed slice
# and "disable" immediately after, waiting for perf's "ack" each time, so the counters below cover
# exactly the region the ns/msg numbers already cover, nothing more.
#
# Each perf-wrapped run is still its own, separate pass per arm (not a wrapper around the whole
# analysis.bench invocation): analysis.bench launches lob_bench as its own subprocess per (round,
# arm), so a perf wrapper around the python call would average hardware counters across all six
# arms together, which answers a different question than "cycles per message for this specific
# arm". One perf-wrapped lob_bench call per arm keeps that comparison intact without touching
# analysis/bench.py.
set -euo pipefail

module load gcc cmake

REPO="${SLURM_SUBMIT_DIR:-$PWD}"
cd "$REPO"

OUT="results/narval"
mkdir -p "$OUT"

lscpu > "$OUT/lscpu.txt"

B="${LOB_BUILD:-${SCRATCH:-$HOME}/lob-build/$(basename "$REPO")}"
bash narval/build.sh

PREFIX="data/processed/split/prefix.itch"
SLICE="data/processed/split/slice.itch"
SEEDS="data/processed/split/window_seeds.csv"

if [ ! -f "$PREFIX" ] || [ ! -f "$SLICE" ]; then
  echo "bench.sbatch: $PREFIX/$SLICE missing, building them with lob_split"
  mkdir -p data/processed/split
  "$B/bin/lob_split" data/raw/07302019.NASDAQ_ITCH50.gz --outdir data/processed/split
fi

# The post-hoc six arms (rule 5.3): the four BBO-read throughput arms that
# complete E-P2's 2x2 (base, fast, swap, winstd), plus the two registered update-only arms that
# make the BBO comparison attributable (D = R_bbo / R_upd, same session).
ARMS="throughput:bbo:base,throughput:bbo:fast,throughput:bbo:swap,throughput:bbo:winstd,throughput:upd:base,throughput:upd:fast"

echo "bench.sbatch: statistics-grade run (10 rounds, 6 arms)"
python3 -m analysis.bench --rounds 10 --arms "$ARMS" --resume \
  --prefix "$PREFIX" --slice "$SLICE" --seeds "$SEEDS" \
  --out "$OUT/bench_narval.json" --runs-dir "$OUT/bench_narval_runs" --bench-bin "$B/bin/lob_bench"

echo "bench.sbatch: perf stat, :u counters, one perf-controlled run per arm"
# cycles:u/instructions:u are the pair PREREG.md asks for; the four cache/branch events are the
# ones the follow-up pass adds to say WHERE the gap comes from (m6, "likely costs as hypotheses until
# Narval counters exist") rather than just that one exists.
PERF_EVENTS="cycles:u,instructions:u,L1-dcache-load-misses:u,LLC-load-misses:u,dTLB-load-misses:u,branch-misses:u"
# One fixed core by default; override with LOB_PERF_CORE if the allocated node's topology makes a
# different core number more appropriate (e.g. to stay off core 0's housekeeping interrupts).
CORE="${LOB_PERF_CORE:-0}"
FIFODIR="$(mktemp -d)"
trap 'rm -rf "$FIFODIR"' EXIT

IFS=',' read -r -a ARM_LIST <<< "$ARMS"
for arm in "${ARM_LIST[@]}"; do
  IFS=':' read -r arm_mode arm_kind arm_cfg <<< "$arm"
  tag="${arm_mode}_${arm_kind}_${arm_cfg}"

  BBO_ARGS=()
  if [ "$arm_kind" = "bbo" ]; then
    BBO_ARGS=(--bbo)
  fi

  CTL_FIFO="$FIFODIR/${tag}.ctl"
  ACK_FIFO="$FIFODIR/${tag}.ack"
  mkfifo "$CTL_FIFO" "$ACK_FIFO"

  echo "bench.sbatch: perf stat, arm $tag"
  # --control fifo:ctl,ack is perf's own protocol (man perf-stat): lob_bench is the one side that
  # writes "enable"/"disable" and waits for perf's "ack", via --perf-ctl/--perf-ack
  # (include/lob/perf_ctl.hpp). --cpu-bind=cores asks Slurm's own affinity for the step; taskset is
  # kept as well because --cpu-bind=cores pins the step to its allocated CORES, not to one specific
  # core, and a single-threaded benchmark that can still migrate between two allocated cores picks
  # up cross-core cache effects the ns/msg number is not supposed to include (m2: WSL2 could not do
  # this at all, because taskset there pins a vCPU, not a physical core).
  perf stat --delay=-1 --control "fifo:$CTL_FIFO,$ACK_FIFO" -e "$PERF_EVENTS" \
    -o "$OUT/perf_${tag}.txt" -- \
    srun --cpu-bind=cores -- taskset -c "$CORE" \
    "$B/bin/lob_bench" --config "$arm_cfg" --mode "$arm_mode" "${BBO_ARGS[@]}" \
    --perf-ctl "$CTL_FIFO" --perf-ack "$ACK_FIFO" \
    --prefix "$PREFIX" --slice "$SLICE" --seeds "$SEEDS" \
    --out "$OUT/perf_${tag}_run.json"

  rm -f "$CTL_FIFO" "$ACK_FIFO"
done

echo "bench.sbatch: done, see $OUT/"
