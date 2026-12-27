# Benchmark readout: WSL2 laptop (development numbers, not the headline)

Source: `results/bench_wsl2.json` (`python3 -m analysis.bench --rounds 10`), the registered run. Every
number below is from a shared laptop running four other jobs — **WSL2 laptop, shared with other
jobs: development numbers, not the headline.** The headline is the Narval run; see `narval/` for
the kit I run there by hand, and `results/narval/` (once the results are copied back) for the real
numbers. This page states each PREREG.md prediction's verdict **on this machine only**.

## Run context

- 10 rounds x 3 configurations (C-base, C-fast, C-swap) x 2 modes (throughput, latency), each
  configuration a fresh process, interleaved in seeded random order per round (seed 20260723).
- Workload: untimed prefix (start of file to 10:00:00 ET, 44,012,462 messages) replayed in-RAM,
  then the timed slice (10:00:00-11:00:00 ET, 47,132,338 messages).
- Timer: `rdtscp`. TSC frequency 2.8032 GHz (stable to 1e-6 across runs). Measured overhead
  median 69-146 cycles (24.6-52.1 ns) depending on machine load; **never subtracted** from the
  latency percentiles below.
- `perf stat -e cycles:u` is unavailable in WSL2 (PREREG.md) — not reported here at all.
- Peak RSS: base 4,282,535,936 B, fast 4,282,658,816 B, swap 4,282,490,880 B — all ~4.08 GiB,
  dominated by holding the decoded prefix+slice in RAM (the thing shared by all three arms), not
  by the book structure. C-fast's window array itself is 364,389,296 B, included in its total.
- Decode's share of the timed slice (shared cost, cancels out of E-P2's ratio of differences):
  base 3.77%, fast 9.71%, swap 4.66%.
- C-fast's overflow share of the timed slice overall: 0.816%.

## E-P1: C-fast throughput is higher than C-base's

**HELD on this machine.**

| config | mean ns/msg | 95% bootstrap CI | n |
|---|---|---|---|
| C-base | 727.48 | [714.38, 742.72] | 10 |
| C-fast | 281.32 | [270.89, 294.24] | 10 |
| C-swap | 584.05 | [578.04, 590.07] | 10 |

Paired ratio base/fast per round: mean **2.598x**, bootstrap CI **[2.473, 2.713]** (excludes
1.0). C-fast is faster than C-base on the mean, and the paired-ratio interval excludes 1.0.

## E-P2 (mechanism): swapping only the index recovers >= 50% of the gap; the level container accounts for < 15%

**FAILED on this machine, against both thresholds.**

Index share (C-swap's share of the C-base -> C-fast gap, `(base - swap) / (base - fast)` per
round): mean **32.1%**, bootstrap CI **[29.6%, 34.5%]** — below the 50% floor. The level
container's share is the residual, **67.9%** — above the 15% ceiling.

On this machine the hand-written open-addressing index is not the dominant source of C-fast's
speedup; the flat price-window level container accounts for most of it. This is reported as
found, not adjusted to fit the prediction: PREREG.md requires E-P2 reported exactly as measured,
and the residual-share definition means the two halves cannot both fail independently — the
story here is "the level container dominates", the mirror image of what was predicted.

## E-P3: the sampled per-message latency ranking agrees with the throughput ranking

**HELD on this machine.**

Throughput ranking: fast, swap, base (fastest first). Latency (p50) ranking: fast, swap, base.
Rankings agree; Kendall's tau = 1.0.

| config | latency p50 (ns) | latency p99 (ns) |
|---|---|---|
| C-fast | 336.33 [329.94, 342.39] | 1191.27 [1148.39, 1244.43] |
| C-swap | 517.73 [509.17, 527.18] | 2196.28 [2117.69, 2292.57] |
| C-base | 731.13 [724.39, 738.69] | 2702.20 [2618.86, 2807.60] |

Latency percentiles are raw; the rdtscp overhead reported above is not subtracted.

## E-P4: window overflow is < 1% of level operations for the thick names

**HELD on this machine.** All 15 of the day profile's top-15 thick names (by order messages) are
under the 1% threshold over the timed slice; worst is AMD at **0.0777%**, next AAPL at
**0.0756%**. The remaining 13 names are all below 0.08%, several at exactly 0.

| symbol | level ops | overflow ops | overflow share |
|---|---|---|---|
| SPY | 426,296 | 3 | 0.0007% |
| QQQ | 351,213 | 7 | 0.0020% |
| IWM | 321,147 | 0 | 0.0000% |
| URTY | 294,738 | 6 | 0.0020% |
| TQQQ | 274,430 | 17 | 0.0062% |
| AAPL | 248,610 | 188 | 0.0756% |
| MSFT | 236,536 | 91 | 0.0385% |
| MU | 226,115 | 44 | 0.0195% |
| QLD | 120,981 | 0 | 0.0000% |
| AMD | 167,216 | 130 | 0.0777% |
| EWZ | 177,981 | 0 | 0.0000% |
| TZA | 180,024 | 50 | 0.0278% |
| DIA | 180,197 | 0 | 0.0000% |
| PFE | 193,924 | 11 | 0.0057% |
| SQQQ | 162,346 | 42 | 0.0259% |

All C-fast runs reported identical per-symbol rows across the 10 rounds (the layout is
deterministic, as expected).

## Summary

| prediction | on this machine |
|---|---|
| E-P1 (C-fast faster) | held |
| E-P2 (index dominates: >=50% / <15%) | failed (index 32%, level 68%) |
| E-P3 (rankings agree) | held |
| E-P4 (overflow <1% for thick names) | held |

Three of four pre-registered predictions held on this laptop; E-P2's mechanism split inverted
(the level container, not the index, explains most of the gap). These are laptop verdicts only:
they are reported because PREREG.md requires every prediction stated whatever the outcome, and
because the harness needed a real workload to debug — not as the project's headline. The
Narval run (`narval/`) is where `perf stat -e cycles:u,instructions:u` is available and where the
headline numbers come from once I submit it.
