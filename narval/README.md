# Narval kit (run by hand)

This is the headline benchmark run for PREREG.md's E-P1..E-P4, re-done for the follow-up pass
(findings M3/M4/m2): 1 Narval node, `--exclusive`, <= 2 h, with hardware performance counters
available (WSL2 has none). Everything in `results/bench_wsl2.md`
and `results/bench_wsl2_bbo.json` is the laptop's development number; this is what replaces it as
the headline once it's run.

**What changed from the first version of the kit.** Two things:
- **Six arms, not three.** `bench.sbatch` now runs the post-hoc laptop run's arm list: four BBO-read throughput arms
  (`base`, `fast`, `swap`, `winstd` -- the fourth arm completing PREREG.md E-P2's 2x2) plus the
  two registered update-only arms (`base`, `fast`) that make the BBO comparison attributable in
  the same session (rule 5.3, implemented in `analysis/bench.py`).
- **`perf stat` now times the slice only, not the whole process** (finding M4). Before this
  change, `perf stat -- lob_bench ...` wrapped load, the prefix replay, the timed slice AND the
  post-slice decode-only pass, which answers "how expensive is reading 4 GB of ITCH into RAM" more
  than "how expensive is the timed slice". `perf stat --delay=-1 --control fifo:ctl,ack` starts
  every counter OFF; `lob_bench --perf-ctl <fifo> --perf-ack <fifo>`
  (`include/lob/perf_ctl.hpp`) writes `enable` to the control fifo immediately before the timed
  slice and `disable` immediately after, waiting for perf's `ack` each time, so the hardware
  counters below cover exactly the same region the ns/msg numbers do.

## 1. Stage the data

The 3,662,140,094-byte gzip is the same file the laptop used
(`data/raw/07302019.NASDAQ_ITCH50.gz`). Stage it onto Narval through a Data Transfer Node (DTN),
not a login node, and verify it byte-for-byte before trusting anything built from it:

```bash
# from a DTN (not a login or compute node)
scp <laptop-or-source>:/path/to/07302019.NASDAQ_ITCH50.gz /project/<alloc>/<you>/lob/data/raw/
```

Then, on Narval, check the hash against the one already pinned in the repo
(`data/raw/SHA256SUMS.txt`):

```bash
cd /project/<alloc>/<you>/lob
sha256sum data/raw/07302019.NASDAQ_ITCH50.gz
# compare the first field by eye against data/raw/SHA256SUMS.txt:
cat data/raw/SHA256SUMS.txt
```

A mismatch means a bad transfer or a different file — stop and re-stage before building or
running anything; do not try to patch around it.

Also copy `data/raw/profile_07302019.json` (the day's per-type/per-symbol message-count
profile; `analysis.bench` reads it for E-P4's thick-name list) and the repo itself (clone or
rsync) to the same `/project` tree. `bench.sbatch` assumes the repo root is the working
directory when submitted.

## 2. Load modules and build

```bash
cd /project/<alloc>/<you>/lob
bash narval/build.sh
```

`narval/build.sh` runs `module load gcc cmake` before configuring
and building, same CMakeLists.txt the laptop uses. If `cmake` fails to find GTest or zlib, run
`module spider gtest` / `module spider zlib` (names and default versions vary by cluster
software stack) and `module load` whatever `spider` reports, then re-run `narval/build.sh`.
Sort this out before touching `bench.sbatch`.

## 3. Record the hardware

```bash
lscpu > results/narval/lscpu.txt
```

(`bench.sbatch` also does this automatically inside the job, so the record matches the node the
job actually ran on — `lscpu` can differ node to node even within one cluster.)

## 4. Submit the benchmark

```bash
mkdir -p results/narval
sbatch --account=<your_alloc> narval/bench.sbatch
```

Check `squeue -u $USER` for status; the job's stdout/stderr land next to the submission
directory as `lob-bench-<jobid>.out` / `.err` (see `bench.sbatch`'s `#SBATCH --output/--error`
lines — adjust if your site's scheduler config paths differ). The job now budgets <= 2 h
(`#SBATCH --time=02:00:00`): the 10-round statistics run over six arms is about 1.4 h on its own
(as on the laptop), plus six short perf-wrapped single runs afterward. `bench.sbatch` creates and removes its
own control/ack FIFO pair per perf-wrapped run under a `mktemp -d` directory it cleans up on exit
— nothing to create by hand. If the allocated node's topology makes core 0 a bad pin (e.g. IRQ
housekeeping lands there), set `LOB_PERF_CORE=<n>` in the submission environment before `sbatch`.

## 5. Collect

See `narval/collect.md` for exactly which files to copy back to the laptop's `results/narval/`
and what the results page (`analysis/page.py`) reads from each.

## What this kit does NOT do

It does not stage the .gz, submit the job, or copy results back by itself. Every step above is
a command run by hand, because Narval needs my own SSH login, MFA and allocation. It does not re-derive `data/processed/split/{prefix.itch,slice.itch,window_seeds.csv}`
if they are already staged under `/project` from a prior run; `bench.sbatch` builds them with
`lob_split` only if they're missing, since the whole file is 3.66 GB and the split step itself
reads a large prefix of it.
