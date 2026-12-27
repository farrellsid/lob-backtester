# Summary: C++ LOB engine + benchmark, Nasdaq TotalView-ITCH 5.0, 30 Jul 2019

One page. Every number cites its run id in `results/experiments.csv`. Full readouts:
`RESULTS.md` (verdicts against `PREREG.md`), `results/bench_wsl2.md`,
`results/bench_wsl2_bbo.md`, `results/oracle_report.md`, `results/midas_reconcile.md`,
`results/strip/strip_readout.md`. Design rationale: `docs/DESIGN-DECISIONS.md`.

Rows marked **post-hoc** come from the 2026-12 follow-up pass, whose decision rules (rules
5.1-5.4) were written down before its runs. They sit beside the registered numbers and
replace none of them. `RESULTS.md` has a glossary of the codes used here.

Small counts are message counts, not people, so none are masked.

## Benchmark (WSL2 laptop, shared with other jobs — development numbers, not the headline)

| metric | value | run id |
|---|---|---|
| C-base throughput | 727.48 ns/msg [714.38, 742.72] | [run:r114] |
| C-fast throughput | 281.32 ns/msg [270.89, 294.24] | [run:r115] |
| C-swap throughput | 584.05 ns/msg [578.04, 590.07] | [run:r116] |
| C-base/C-fast paired ratio | 2.598x [2.473, 2.713] — E-P1 held | [run:r117] |
| index share of the base-to-fast gap | 32.1% [29.6%, 34.5%] — E-P2 failed (floor was 50%); the level container's 67.9% is the residual, 1 - index share | [run:r118] |
| latency-vs-throughput rank agreement | Kendall tau 1.0 — E-P3 held | [run:r119] |
| worst thick-name overflow share | 0.078% (AMD) — E-P4 held (ceiling 1%) | [run:r120] |

### Post-hoc: the same benchmark with a top-of-book read inside the timed loop (M3, M4, m1, m4)

Same laptop label. 10 rounds x 6 arms; the read takes the best bid and offer of the touched
symbol after every book message.

| metric | value | run id |
|---|---|---|
| C-base, with the read | 764.8 ns/msg [722.4, 799.0] | [run:r135] |
| C-fast, with the read | 343.7 ns/msg [333.2, 354.0] | [run:r136] |
| C-swap, with the read | 627.1 ns/msg [597.3, 651.2] | [run:r137] |
| winstd (the 4th arm: window levels, std::unordered_map index), with the read | 478.8 ns/msg [456.2, 497.8] | [run:r138] |
| paired ratio base/fast **with the read** (R_bbo) | 2.224x [2.139, 2.306] — rule 5.3 case 2 of 4, "weaker" | [run:r141] [run:r151] |
| paired ratio, update-only, same session (R_upd) | 2.781x [2.656, 2.916] — **update path only (registered workload)**; outside the registered run's [2.473, 2.713], so not reproduced | [run:r142] [run:r150] |
| D = R_bbo / R_upd, formed within a round | 0.803 [0.764, 0.846] — the read narrowed the gap by 19.7% | [run:r143] |
| cost of the read: C-fast / C-base | 72.3 [61.2, 82.4] / 13.3 [-13.0, 38.7] ns/msg — C-base's interval straddles zero | [run:r145] [run:r144] |
| index share of the gap, swap order / window order | 32.6% / 31.9%, interaction +0.7% [-3.9%, +5.2%] — order-robust; the level container accounts for 67-68% in both orders | [run:r146] [run:r147] [run:r148] |
| all four read arms folded the same 64-bit top-of-book value | agree, 10 of 10 rounds | [run:r149] |
| rehash inside the timed slice | none, all 6 arms, all 10 rounds (nothing is pre-sized) | [run:r153]-[run:r158] |
| sampled latency with the read, C-fast p50 / p99 | 350.1 / 1089.2 ns (raw; rdtscp overhead never subtracted) | [run:r160] [run:r159] |
| E-P3 rank agreement, re-checked with the read | Kendall tau 1.0 | [run:r165] |
| bench.py sessions that contributed rounds | 2 (8 of 10 rounds reused by `--resume`; every ratio still formed within one round) | [run:r152] |

## Oracle, full day (282,229,684 messages, 3 configurations in lock-step)

| metric | value | run id |
|---|---|---|
| O1 execution-at-touch violations | 18 of 7,633,563 (17 e1, 1 e4, 0 unclassified) | [run:r076] [run:r081] |
| O2 time-priority violations | 115,371 of 7,633,563 (110,163 e1, 3,416 e3, 1,792 unclassified) | [run:r082] [run:r087] |
| O3 crossed/locked episodes | 1 of 264,290,135 gated states | [run:r088] |
| O4 match-number join | vacuous: 0 of 17,700 crosses; (symbol,ts) fallback links 1,829 (10.3%), 0 mismatches. Only 4,544 'Q' across the 5,752 MIDAS-joined tickers carry shares > 0, so that denominator is mostly zero-share crosses | [run:r101] [run:r102] |
| O5 referential integrity | 0 violations, every clause | [run:r094]-[run:r099] |
| O6 cross-config state-hash agreement | 0 disagreements of 553,579,578 — the layouts are state-equivalent to the std::map baseline, which is not the same as correct; the correctness evidence is O5 plus O1/O3 | [run:r100] |
| unclassified O2 residual | 947 are e3's mechanism one message early (post-hoc); 845 reported as found, the feed stating no price for them | [run:r106] [run:r107] |
| C-base-only re-run | reproduced all 15 headline counts exactly — a determinism check on one binary, not a second implementation | [run:r111] |

### Post-hoc: the follow-up pass's two extra full-day passes (C1, M2, M5)

| metric | value | run id |
|---|---|---|
| registered counts reproduced by the follow-up code | all 14 the rule names, exactly | [run:r124] |
| unclassified O2 in 09:30-09:35: market gate / per-symbol-cross gate | 905 / 905, so G = 1.000 — rule 5.1's "not the gate" branch; the open concentration stays unexplained | [run:r125] [run:r126] [run:r127] |
| share of the day's unclassified arriving before 10:00, and its rate | 71.82%, at 74.0x the post-10:00 rate per gated execution | [run:r128] |
| O2 counted on 'E' only (where e1's detector cannot fire) | 5,207 of 7,501,295 = 0.0694% — the rate to quote, not the registered 1.51% | [run:r129] [run:r130] [run:r131] |
| replace-born share of the residue vs. its base rate | K = 0.01 — consistent with the engine's reading, in which a replace loses time priority | [run:r132] [run:r133] |
| full-day streaming pass with the oracle's checks | 10.1 min (608 s), C-base only, market gate | [run:r134] |

## SEC MIDAS reconciliation (5,752 tickers joined)

| metric | value | run id |
|---|---|---|
| Trades best mapping (E+C+P) | 39.78% exact, +3.72% total | [run:r017] [run:r018] |
| LitTrades best mapping (E+C printable) | 50.10% exact, +3.20% total | [run:r023] [run:r024] |
| Hidden (P) | 61.07% exact, +5.98% total | [run:r025] [run:r026] |
| OddLots best mapping (E+C+P, <100sh) | 46.58% exact, +3.34% total | [run:r029] [run:r030] |
| TradeVol best mapping | 39.78% exact — same 2,288 tickers as Trades | [run:r041] [run:r042] |
| Cancels | straddles X+D (-10.7%) and X+D+U (+5.7%); MIDAS counts ~65.2% of replaces as cancels (post-hoc, derived) | [run:r011]-[run:r014] [run:r047] |
| OrderVol | straddles A+F (-6.25%) and A+F+U (+11.3%); ~35.6% of replaced shares counted as new volume (post-hoc, derived) | [run:r035]-[run:r038] [run:r048] |
| headline unexplained share | 99.91% of tickers fail exact match on >=1 of 5 count fields; whether that is definitional or a counting error is not yet established | [run:r046] |

## One evening around the close (AAPL/AMD, 15:50-17:30 ET, counts only)

| metric | value | run id |
|---|---|---|
| AAPL peak msg/s | 29,023 at 16:00:01 (29,019 are 'D' deletes) | [run:r050] |
| AMD peak msg/s | 10,641 at 16:00:01 (all 'D' deletes) | [run:r051] |
| post-close restart times | AAPL 16:29:52, AMD 16:20:04 — 9 min apart | [run:r054] |
| strip messages | 232,196 | [run:r121] |
| replay time at C-fast's read-inclusive rate (post-hoc) | 0.0798 s — WSL2 laptop development number | [run:r166] |
| peak-second headroom vs. the feed (post-hoc) | 100x — a per-second average; bursts inside a second are not measured. WSL2 laptop development number | [run:r167] |
| the same two figures at the registered update-only rate | 0.065 s, 122x — superseded by the two rows above | [run:r122] [run:r123] |

## Open items

1. **The Narval run has not been submitted.** `narval/bench.sbatch` (kit in `narval/`,
   instructions in `narval/README.md`) has not been run, so `results/narval/` does not exist in
   this repo. Until it is, every benchmark number above is the WSL2 laptop's development number,
   and in particular E-P2's mechanism split (index about a third of the gap, the level container
   the rest, inverting the pre-registered prediction) has no hardware-counter (`cycles:u`)
   backing, since WSL2 exposes none. The kit times the slice only, through `perf stat --control`
   with cache, TLB and branch events, pins with `--cpu-bind=cores` plus `taskset`, and runs the
   six-arm list including the top-of-book read. The first real submission is also the first
   end-to-end test of the `perf --control` handshake, which could not run here (no `perf` under
   WSL2). `docs/index.html` and `RESULTS.md` both pick up `results/narval/bench_narval.json` once
   it exists (`analysis.page build`); re-run that after collecting (see `narval/collect.md`).
2. **Nasdaq's written reply.** I asked Nasdaq for permission on 2026-07-03; no reply yet. The
   private AAPL replay (`data/processed/private/`, gitignored) is built and working, and stays
   unpublished (not linked from the page, `RESULTS.md`, or this file beyond "it exists") until
   that reply says yes in writing.
3. **The 3-6% MIDAS trade-field excess has a leading explanation, not a proof.** A counts pass
   gated to 09:30:00-16:00:00 ET would test whether MIDAS counts regular-session activity only
   (one `lob_counts` flag plus a re-run; a compute task, not run here because of the 3 h analysis
   cap). `results/midas_reconcile.md` section 5 lists this and one more follow-up (splitting
   replaces by whether the new size is smaller, to test the Cancels/OrderVol straddle directly).
4. **Other follow-ups, named and not run:**
    - the gated 09:30-16:00 MIDAS pass (item 3) and a **1 ms burst window** for the strip, which
      would replace the per-second headroom figure, about 90 min of compute each;
    - whether to add an outside earnings citation (an Apple or AMD press-release URL), which would
      restore the earnings framing the strip section used to carry, or keep "one evening around the
      close" and make no claim about what was announced;
    - the allocator ablation in item 5.
5. **The open residue's next test, and two unbuilt ablations.** 71.8% of the unclassified O2
   violations arrive in the half hour after the open and narrowing the gate to each symbol's own
   opening cross does not move them [run:r127]; the test that would explain it — a pre-open
   carry-over priority rule — needs the opening cross's own ranking, which this feed does not
   publish. The ablations are a pooled or `std::pmr` map baseline, to split allocator churn from
   container layout inside the level container's share (M4), and caching the `std::map` level
   iterator in each order record, deliberately kept out of C-base so it could not shift cost
   between the two halves of the E-P2 split.
