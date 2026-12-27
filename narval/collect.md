# What to copy back from Narval

After `narval/bench.sbatch` finishes (check `sacct -j <jobid>` or the `.out` file for
`bench.sbatch: done`), copy these back to the laptop's `results/narval/` (create it if it
doesn't exist) so the results page (`analysis/page.py`) can read them. Nothing else under `/project` needs to leave Narval:
the staged `.gz`, the built binaries and `data/processed/split/*` are all either already in the
repo's `data/raw/` (gitignored, pinned by sha256) or regenerable by `lob_split`.

The follow-up pass (findings M4/m2) changed two things here: the arm list is now the post-hoc
run's six arms (`throughput:bbo:base`, `throughput:bbo:fast`,
`throughput:bbo:swap`, `throughput:bbo:winstd`, `throughput:upd:base`, `throughput:upd:fast`),
and each `perf_*` file's name is tagged `<mode>_<bbo|upd>_<config>` (e.g.
`perf_throughput_bbo_fast.txt`) instead of just `<config>`, since there are now six perf-wrapped
runs instead of three and `fast` appears in both a BBO and an update-only arm.

| File (on Narval, under `results/narval/`) | Copy to (laptop) | What it's for |
|---|---|---|
| `bench_narval.json` | `results/narval/bench_narval.json` | The headline numbers: the same `analysis.bench` statistics (bootstrap CI, paired ratio per rule 5.3, the 2x2 index/interaction shares, E-P3 rank agreement, E-P4 overflow table) as the laptop's `results/bench_wsl2_bbo.json`, run on dedicated hardware instead of a shared laptop, across all six arms. |
| `perf_throughput_bbo_base.txt`, `perf_throughput_bbo_fast.txt`, `perf_throughput_bbo_swap.txt`, `perf_throughput_bbo_winstd.txt`, `perf_throughput_upd_base.txt`, `perf_throughput_upd_fast.txt` | `results/narval/` | Raw `perf stat -e cycles:u,instructions:u,L1-dcache-load-misses:u,LLC-load-misses:u,dTLB-load-misses:u,branch-misses:u` output, one perf-controlled run per arm. Each covers the TIMED SLICE ONLY (`perf stat --delay=-1 --control fifo:ctl,ack`, enabled/disabled by `lob_bench --perf-ctl/--perf-ack` around the slice, not around load/prefix/decode-only). Cycles/msg = `cycles:u / slice messages` (slice message count is in the matching `perf_<tag>_run.json`'s `messages.slice`); this is the number PREREG.md asks for and WSL2 cannot produce, now scoped to the same region the ns/msg numbers are. |
| `perf_<tag>_run.json` (one per arm above, same `<tag>`) | `results/narval/` | The `lob_bench` JSON for that perf-wrapped run (message counts, ns/msg from that single run, `bbo_read`/`bbo_reads`, `perf_ctl: true`) — needed to turn the raw cycles count into cycles/msg and to confirm the run actually used perf control. |
| `lscpu.txt` | `results/narval/` | The actual node's CPU (model, core count, cache sizes, frequency) — record this beside the numbers; Narval allocates different node types and a later re-run may land on a different one. |
| `lob-bench-<jobid>.out`, `lob-bench-<jobid>.err` | `results/narval/` | The job log. Keep it even if everything else succeeded — it is the evidence of which module versions loaded and that nothing silently fell back to a smaller run. |

## Do NOT copy back

- `data/processed/split/{prefix.itch,slice.itch,window_seeds.csv}` — these are real-data-derived
  intermediate files (byte-exact message bodies). Per PREREG.md's publishing rule they must never
  enter the repo or leave Narval; `bench.sbatch` regenerates them there from the pinned `.gz` if
  they're missing, which is why staging the `.gz` (not these files) is `narval/README.md`'s step 1.
- Anything under `results/narval/bench_narval_runs/` beyond what's already folded into
  `bench_narval.json` — those are per-(round, config, mode) `lob_bench` JSONs that
  `python3 -m analysis.bench` already summarised; they're useful for debugging a run on Narval
  itself but are not a second source of truth to reconcile against the summary.

## After collecting

Re-run the (unprivileged, local) `results/bench_wsl2_bbo.json`-style readout (rule 5.3) against
`results/narval/bench_narval.json` to get the headline version of the same predictions (R_bbo,
D, the 2x2 index/interaction shares, the headline case), and add the six
`cycles:u`/`instructions:u`/cache/branch numbers (one per arm, timed-slice-only) that only
Narval can produce. That readout is a separate step, not part of this kit.
