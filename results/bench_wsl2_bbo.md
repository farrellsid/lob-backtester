# Benchmark readout with a top-of-book read inside the timed loop (POST-HOC)

POST-HOC (follow-up pass). Generated from `results/bench_wsl2_bbo.json` by `python3 -m analysis.bench --readout`; every sentence here is selected by rule 5.3's own functions in `analysis/bench.py`, whose thresholds were fixed in writing before the run, and every branch is pinned in `analysis/test_bench_fixpass.py`.

**WSL2 laptop, shared with other jobs: development numbers, not the headline.** The registered readout `results/bench_wsl2.md` (r114-r120) is not edited: the registered predictions stay as measured on the registered workload, and everything below sits beside them, labelled post-hoc.

## Run

- 10 rounds x 6 arms, one fresh process per arm, interleaved in a seeded random order per round (seed 20260723); same split files and seeds as the registered run.
- Arms: `throughput:bbo:base`, `throughput:bbo:fast`, `throughput:bbo:swap`, `throughput:bbo:winstd`, `throughput:upd:base`, `throughput:upd:fast`. `bbo` reads best(locate,'B') and best(locate,'S') of the message's own symbol inside the timed region after every A F E C X D U; `upd` is the registered workload.
- Workload: an untimed prefix of 44,012,462 messages replayed in RAM, then the timed slice of 47,132,338 messages (10:00-11:00 ET).
- 2 sessions contributed rounds, and 8 of 10 rounds were reused by `--resume` (rule 5.4). Every ratio below is formed WITHIN a round and only then bootstrapped, so a difference between sessions cannot enter one.
- Cross-layout agreement on the touch: all BBO arms folded the same 64-bit value in every one of 10 rounds (`bench_bbo_checksum_agree` = 1). The fold itself is derived from prices and stays under `data/processed/`.

## 1. The headline: Case 2 -- WEAKER: the interval clears 1.0 but the read narrowed the gap

**C-fast 343.7 ns/msg against C-base 764.8 ns/msg, including a best-bid/offer read after every book message.** The paired ratio is 2.224 [2.139, 2.306].

D = 0.803 [0.764, 0.846]: the read narrowed the gap by 19.7 % against the update-only ratio measured in the same session.

The read costs C-fast 72.3 [61.2, 82.4] ns/msg and C-base 13.3 [-13.0, 38.7] ns/msg, measured against update-only arms in the same session. C-fast pays a two-level bitmap descent for the touch on every book message (a sum word, then an occ word, then count-leading-zeros, then a merge against the overflow map's begin()), where std::map pays a cached begin().

This session's update-only arms give 2.781 [2.656, 2.916]: that is the registered workload -- **update path only (registered workload)** -- and it is reported beside this headline, never in it.

## 2. Did the update-only workload reproduce the registered run?

The update-only ratio did not reproduce the registered run's interval (machine state differs): mean R_upd 2.781 against the registered [2.473, 2.713] (r114-r120). Every number quoted from this run therefore comes from this session, and r114-r120 are superseded for the headline while staying exactly as the registered verdicts. Rule 5.3's case is decided on D, which is formed within a round, so this drift does not touch it.

## 3. Per-arm rate, and what the read costs

| configuration | workload | mean ns/msg | 95 % bootstrap CI | rounds |
|---|---|---|---|---|
| C-base (std::map levels, std::unordered_map index) | with the read | 764.8 | [722.4, 799.0] | 10 |
| C-fast (price-window array, open-addressing index) | with the read | 343.7 | [333.2, 354.0] | 10 |
| C-swap (std::map levels, open-addressing index) | with the read | 627.1 | [597.3, 651.2] | 10 |
| winstd (price-window array, std::unordered_map index) | with the read | 478.8 | [456.2, 497.8] | 10 |
| C-base (std::map levels, std::unordered_map index) | update only | 751.5 | [714.1, 784.9] | 10 |
| C-fast (price-window array, open-addressing index) | update only | 271.4 | [255.7, 286.9] | 10 |

| configuration | cost of the read (ns/msg, paired per round) |
|---|---|
| C-base (std::map levels, std::unordered_map index) | 13.3 [-13.0, 38.7] |
| C-fast (price-window array, open-addressing index) | 72.3 [61.2, 82.4] |

The cost is `arm_bbo - arm_upd` within a round, so it is two processes a few minutes apart on one machine state. Only the configurations with an update-only arm in this session have one.

The cost interval straddles zero for C-base, so on this machine the read is not measurably more expensive there than no read at all -- std::map's begin() is cached, and the two folds are a handful of ALU operations. It is clear of zero for C-fast, which is where the narrowing comes from.

## 4. The 2x2: what the order index recovers, in both orders

The four BBO arms are the 2x2 of the two changes -- window levels and an open-addressing order index. C-base has neither, C-swap the index only, winstd the window only, C-fast both. With the gap G = C-base - C-fast, over 10 of 10 usable rounds:

| quantity | definition | mean | 95 % bootstrap CI |
|---|---|---|---|
| index share, swap order | (base - swap) / G | 32.6 % | [30.0 %, 35.1 %] |
| index share, window order | (winstd - fast) / G | 31.9 % | [29.6 %, 34.5 %] |
| interaction | (base - swap - winstd + fast) / G | +0.7 % | [-3.9 %, +5.2 %] |

The split is order-robust on this laptop: swapping only the order index recovers about 32.6 % of the C-base -> C-fast gap, and 31.9 % in the other order, a spread of 0.7 percentage points.

On this laptop the level container (layout, pointer chasing and allocator churn together), not the order index, explains most of the gap: the index recovers under half of it in both orders.

The registered run could only measure the first row and took the level container's share as the residual 1 - index share, which absorbed the interaction silently; the fourth arm is what turns that residual into a measured quantity. The registered E-P2 verdict ('failed') stays as registered.

## 5. Memory per arm (m1) and rehashing inside the slice (m4)

| arm | window array (B) | index capacity x slot (B) | live map nodes x node size (B, estimated) | peak RSS (B) |
|---|---|---|---|---|
| `throughput:bbo:base` | 0 | 2,938,679 x 8 = 23,509,432 | 764,882 x ~64 = ~48,952,448 | 4,283,199,488 |
| `throughput:bbo:fast` | 364,389,296 | 4,194,304 x 16 = 67,108,864 | 368,502 x ~64 = ~23,584,128 | 4,283,064,320 |
| `throughput:bbo:swap` | 0 | 4,194,304 x 16 = 67,108,864 | 764,882 x ~64 = ~48,952,448 | 4,282,978,304 |
| `throughput:bbo:winstd` | 364,389,296 | 2,938,679 x 8 = 23,509,432 | 368,502 x ~64 = ~23,584,128 | 4,283,150,336 |
| `throughput:upd:base` | 0 | 2,938,679 x 8 = 23,509,432 | 764,882 x ~64 = ~48,952,448 | 4,283,052,032 |
| `throughput:upd:fast` | 364,389,296 | 4,194,304 x 16 = 67,108,864 | 368,502 x ~64 = ~23,584,128 | 4,282,994,688 |

Peak RSS cannot tell the arms apart (m1): it is dominated by holding the decoded prefix and slice in RAM, which every arm does identically. The three columns before it are what actually differs. The node size is an estimate of `std::_Rb_tree_node`/`std::__detail::_Hash_node` on this toolchain, not a measurement; the std index also holds one node per live order, which the index capacity column does not include.

| arm | rehash inside the timed slice | rounds |
|---|---|---|
| `throughput:bbo:base` | no | 10 |
| `throughput:bbo:fast` | no | 10 |
| `throughput:bbo:swap` | no | 10 |
| `throughput:bbo:winstd` | no | 10 |
| `throughput:upd:base` | no | 10 |
| `throughput:upd:fast` | no | 10 |

m4 asked whether a rehash can land in the timed hour. Nothing is pre-sized (`reserve()` would change the arms against the registered run), so this is measured rather than designed away: each index's capacity is recorded before and after the slice and compared.

## 6. Latency with the read

Sampled per-message latency with the same read in the timed loop, 3 rounds x 3 arms, stride 256. Percentiles are raw nanoseconds: the measured rdtscp overhead is published beside them and never subtracted.

| configuration | p50 | p90 | p99 | p99.9 |
|---|---|---|---|---|
| C-base (std::map levels, std::unordered_map index) | 632.0 [624.3, 636.8] | 1444.9 [1418.1, 1464.8] | 2230.2 [2218.5, 2236.7] | 12567.7 [11319.1, 13337.4] |
| C-fast (price-window array, open-addressing index) | 350.1 [334.3, 358.2] | 619.2 [570.8, 656.7] | 1089.2 [953.5, 1198.6] | 8643.2 [4936.1, 12663.0] |
| C-swap (std::map levels, open-addressing index) | 481.6 [475.2, 486.9] | 1187.3 [1171.2, 1200.1] | 1905.8 [1875.0, 1929.9] | 12635.0 [11938.6, 12999.8] |

## 7. Per-message-type latency (M6)

Samples are summed over rounds and percentiles averaged over them; `n` is a SAMPLE count at stride 256, not a message count. Raw nanoseconds, overhead not subtracted.

| configuration | type | samples | p50 | p90 | p99 | p99.9 |
|---|---|---|---|---|---|---|
| C-base (std::map levels, std::unordered_map index) | A | 246,381 | 476.7 | 919.9 | 1556.6 | 9924.3 |
| C-base (std::map levels, std::unordered_map index) | F | 864 | 475.3 | 938.8 | 1393.8 | 4968.4 |
| C-base (std::map levels, std::unordered_map index) | E | 13,686 | 675.5 | 1543.3 | 2341.9 | 13189.9 |
| C-base (std::map levels, std::unordered_map index) | C | 228 | 303.1 | 1283.3 | 2506.6 | 4823.8 |
| C-base (std::map levels, std::unordered_map index) | X | 4,896 | 676.4 | 1280.3 | 2013.2 | 11705.9 |
| C-base (std::map levels, std::unordered_map index) | D | 238,065 | 836.9 | 1579.9 | 2244.6 | 12814.4 |
| C-base (std::map levels, std::unordered_map index) | U | 45,540 | 1190.2 | 1969.9 | 2695.3 | 16162.2 |
| C-fast (price-window array, open-addressing index) | A | 246,381 | 305.5 | 479.0 | 886.8 | 10823.4 |
| C-fast (price-window array, open-addressing index) | F | 864 | 316.2 | 529.6 | 1228.5 | 4868.2 |
| C-fast (price-window array, open-addressing index) | E | 13,686 | 337.1 | 642.1 | 1146.7 | 9984.3 |
| C-fast (price-window array, open-addressing index) | C | 228 | 234.7 | 555.7 | 840.4 | 892.6 |
| C-fast (price-window array, open-addressing index) | X | 4,896 | 353.0 | 573.7 | 968.9 | 8213.8 |
| C-fast (price-window array, open-addressing index) | D | 238,065 | 419.9 | 666.9 | 1101.7 | 7233.3 |
| C-fast (price-window array, open-addressing index) | U | 45,540 | 499.5 | 785.2 | 1601.1 | 11418.2 |
| C-swap (std::map levels, open-addressing index) | A | 246,381 | 364.7 | 825.3 | 1464.2 | 11820.1 |
| C-swap (std::map levels, open-addressing index) | F | 864 | 380.3 | 838.3 | 1255.8 | 4050.1 |
| C-swap (std::map levels, open-addressing index) | E | 13,686 | 416.4 | 1228.5 | 1972.7 | 13344.8 |
| C-swap (std::map levels, open-addressing index) | C | 228 | 300.9 | 926.1 | 2036.5 | 3963.5 |
| C-swap (std::map levels, open-addressing index) | X | 4,896 | 493.7 | 1097.1 | 1709.8 | 5848.5 |
| C-swap (std::map levels, open-addressing index) | D | 238,065 | 619.6 | 1278.3 | 1929.3 | 12735.3 |
| C-swap (std::map levels, open-addressing index) | U | 45,540 | 968.7 | 1621.2 | 2343.5 | 14702.3 |

## 8. E-P3 rank re-check (post-hoc)

Over the 3 configurations measured in both modes with the read: throughput ranking fast, swap, base (fastest first), sampled-p50 ranking fast, swap, base; they agree, Kendall's tau = 1.000. The registered E-P3 verdict (r114-r120, update path) stays as registered; this is a post-hoc re-check on the read-inclusive workload, not a replacement.

## 9. The evening strip, recomputed from this run (A #8)

At C-fast's read-inclusive rate of 343.7 ns/msg, the engine replays all 232,196 messages the two strip symbols sent between 15:50 and 17:30 ET in 0.0798 s. The busiest second in that window (AAPL at 16:00:01, 29,023 messages) costs 10.0 ms, about 100x faster than the feed delivered it -- a per-second average; bursts inside a second are not measured. WSL2 laptop, shared with other jobs: development numbers, not the headline.

## 10. What this run does not measure

- **Pinning and machine load (m2).** There is no CPU pinning here: `taskset` pins a vCPU rather than a physical core under WSL2, it is not an allowed command in this pipeline, and using it would change the run conditions relative to the registered r114-r120. Every run shares the laptop with other jobs. The Narval kit (`narval/`) pins with `--cpu-bind=cores` plus `taskset`.
- **The percentile bootstrap undercovers at n = 10 (m2).** Ten rounds is a small sample for a 95 % percentile bootstrap, so the intervals above are indicative rather than guaranteed coverage.
- **The window arms count their own work inside the timed loop (m3).** `level_ops`, `overflow_ops`, `best_queries_` and `best_scan_words_` are incremented on C-fast's and winstd's hot path, and with the read inside the timed region the last two now run there too. The locked `tests/acceptance/test_book_fast.cpp` pins their interface, so they stay; they bias against the window arms, which makes every speedup reported here conservative rather than flattered.
- **This engine is slow next to a tuned book (M6).** A production matching-engine book handles a message well under 100 ns; every arm here is in the hundreds. The likely costs -- the cache footprint of a 364 MB window array, the arena's pointer chasing on delete, decode sharing the loop, an unpinned and shared machine -- are hypotheses until hardware counters exist. `perf stat` is unavailable under WSL2 so those counters come from the Narval run, which times the slice only through `perf --control`.
- **`perf stat` cycles and misses are absent entirely** for the same reason, so nothing here attributes the gap to a named hardware event.

Data: Nasdaq TotalView-ITCH 5.0 sample data. Counts and aggregates only: no price, book state or per-message top-of-book value appears in this file or anywhere else in `results/`.
