# RESULTS: C++ LOB engine + benchmark, Nasdaq TotalView-ITCH 5.0, 30 Jul 2019

Every claim below cites the run id it came from in `results/experiments.csv`
(`[run:<id>]`), the oracle readout (`results/oracle_report.md`), the MIDAS reconciliation
(`results/midas_reconcile.md`) or the benchmark readouts (`results/bench_wsl2.md` for the
registered run, `results/bench_wsl2_bbo.md` for the post-hoc one). The predictions are frozen in
`PREREG.md` and the oracle's exception classes in `oracle/exceptions.md`. The MIDAS mappings are
every candidate the plan names, not the best of several tried.

Registered and post-hoc results are kept apart. Four read-only reviews of this project
(2026-07-12) found that some of its checks, and its timer, measured less than this file said. The
follow-up pass that came after them added new runs: a benchmark that reads the top of book
inside the timed loop, two more oracle passes, and a fourth benchmark configuration. Everything it
produced is post-hoc, because it asks questions nobody asked until after the day had been replayed.
Its decision rules, including every threshold and which branch a tie takes, were written down
before any of its runs started. They are numbered rules 5.1-5.4, and each one is implemented as code: 5.1 and
5.2 in `analysis/oracle_report.py`, 5.3 and 5.4 in `analysis/bench.py`, with every branch pinned
by a test. The registered verdicts below stay exactly as they were measured ([run:r114]-[run:r120],
[run:r076]-[run:r107]). Each post-hoc result sits *beneath* the registered one it relates to, labelled, and replaces nothing.

## Glossary: the codes this file uses

The public pages avoid these codes. This file is the audit trail, so it uses them, and defines
them once here.

| code | what it means |
|---|---|
| **C-base** | the baseline layout: `std::map` price levels, `std::unordered_map` order index |
| **C-fast** | the hand-built layout: a flat price-window array of levels, a custom open-addressing order index |
| **C-swap** | C-base with *only* the order index swapped for C-fast's (isolates the index) |
| **winstd** | C-fast with *only* the order index swapped back to `std::unordered_map` (isolates the level container; added post-hoc to complete the 2x2) |
| **E-P1 … E-P4** | the four benchmark predictions registered in `PREREG.md` (throughput, mechanism split, latency ranking, window overflow) |
| **O1 … O6** | the six oracle checks registered in `PREREG.md` (execution-at-touch, time priority, crossed/locked book, Q-cross, referential integrity, cross-configuration state hash) |
| **e1 … e4** | the four exception classes frozen in `oracle/exceptions.md` before the first real run (price-to-comply/post-only ranking, reserve replenishment, same-timestamp match events, post-halt resume) |
| **BBO** | best bid and offer, i.e. the top of the book: the price and size a consumer of the feed actually reads |
| **gated execution** | an E or C message that reached an O1/O2 verdict: inside continuous trading, naming a live order reference |
| **LEAN-40** | the name of the project plan this work was scoped from |
| **D2, D3** | two scope decisions made before any real-data run (`PREREG.md` names them): D2 = the SEC MIDAS check, capped at 3 h of analysis, plus the counts-only evening strip; D3 = the publishing rule, under which no real book state or prices leave `data/` |
| **C1, M1-M6, m1-m6, A #n** | labels of individual findings from the four reviews; a section names the finding it answers |
| **[run:rNNN]** | a row in `results/experiments.csv`: date, git sha, metric, value, outcome and notes |

## 0. What is not claimed

- One day only. All engine, oracle and MIDAS numbers are for 2019-07-30. None of it
  generalises to another day's message mix, volatility or halt pattern.
- Laptop timing numbers are development numbers, not the headline. Every `ns/msg`, `Mmsg/s` and
  latency percentile, and the E-P1/E-P2/E-P3/E-P4 verdicts in section 1, come from a WSL2 VM on a
  laptop shared with other jobs, with no CPU pinning. Under WSL2 `taskset`
  pins a vCPU rather than a physical core, and using it would change the run conditions relative
  to the registered run. `results/narval/` does not exist in this repo because I have not
  yet submitted `narval/bench.sbatch`. Until I do, the mechanism split in particular (E-P2) is
  a laptop-only finding without hardware counters behind it, since WSL2 has no
  `perf stat -e cycles:u`.
- The engine is slow next to a tuned book. A production matching-engine book handles a message in
  well under 100 ns, and every configuration here is in the hundreds. The likely costs are the
  cache footprint of a 364 MB window array, the arena's pointer chasing on delete, decode sharing
  the loop, and an unpinned, shared machine. These stay hypotheses until hardware counters exist
  (`results/bench_wsl2_bbo.md` section 10).
- Correctness rests on the real day, not on the unit tests. The whole C++ suite runs in about
  0.06 s against hand-written synthetic fixtures, so all it can show is that each scenario behaves
  as written. The correctness evidence in this file is O5 (0 unknown references, 0 over-cancels,
  0 reference reuses, 0 level-cache mismatches over 282,229,684 real messages) together with
  O1/O3, checked against rules the matching engine itself must obey.
- The MIDAS reconciliation checks our own counting. It is not an independent market observation.
  MIDAS sums the same Nasdaq direct feed we decoded, so agreement rules out a decoding/accounting
  bug on our side, but it says nothing about whether Nasdaq's own feed is complete.
- The oracle's exception classes describe this feed's behaviour on this day. They are not a
  general theory of ITCH semantics. `oracle/exceptions.md` is frozen, so a class found after the
  first real run is reported as post-hoc and not folded in.
- The private AAPL replay is not published. Under the publishing rule in `PREREG.md` it stays under `data/processed/private/`
  until Nasdaq replies in writing, and nothing in this file, the page or the README describes its
  contents beyond "it exists and is private."
- No strategy or market-making claim. This project is LEAN-40 + the MIDAS check + the private
  replay. The queue-position study (S1) and everything built on top of it
  were cut for this pass.

## 1. Benchmark predictions (`PREREG.md` "Benchmark predictions")

Source: `results/bench_wsl2.md`, from `results/bench_wsl2.json` (10 rounds x 3 configurations x
2 modes, interleaved random order, fresh process per run, untimed prefix then the timed slice).
WSL2 laptop, shared with other jobs: development numbers, not the headline.

| prediction | verdict on this machine | numbers | run ids |
|---|---|---|---|
| **E-P1** C-fast throughput > C-base's | **held** | C-base 727.48 ns/msg, C-fast 281.32 ns/msg, C-swap 584.05 ns/msg; paired ratio base/fast 2.598x, 95% bootstrap CI [2.473, 2.713] (excludes 1.0) | [run:r114] [run:r115] [run:r116] [run:r117] |
| **E-P2** (mechanism) index recovers >=50% of the gap, level container <15% | **failed, both thresholds, in the opposite direction predicted** | index share 32.1%, CI [29.6%, 34.5%]; level-container share 67.9%, which is the residual, 1 - index share: it absorbs any interaction between the two changes, and no level-only configuration was run in the registered run (a departure from a direct measurement; the post-hoc 2x2 below measures it) | [run:r118] |
| **E-P3** sampled latency ranking agrees with throughput ranking | **held** | both rank fast, swap, base (fastest first); Kendall's tau = 1.0 | [run:r119] |
| **E-P4** window overflow <1% of level ops for the thick names | **held** | worst of the day-profile's top-15 thick names (by order messages) is AMD at 0.078% overflow, over the real 10-round timed slice | [run:r120] |

The timed loop in that run never reads the top of the book. It applies messages and does nothing
else. That is the registered workload, and the four verdicts above belong to it. What a consumer of
a market-data feed actually does, reading the best bid and offer after a book change, was not
measured until the follow-up pass, below.

### 1.1 POST-HOC: the same benchmark with a top-of-book read in the timed loop (finding M3)

Source: `results/bench_wsl2_bbo.md`, from `results/bench_wsl2_bbo.json` (10 rounds x 6 arms,
seeded random order per round, same split files and seeds as the registered run). After every A F E C
X D U message the arm reads `best(locate,'B')` and `best(locate,'S')` of that message's own symbol
and folds price, shares and count into a 64-bit sink, inside the timed region. Two arms re-run the
registered update-only workload in the same session, so the cost of the read can be attributed.
WSL2 laptop, shared with other jobs: development numbers, not the headline.

| quantity | value (95% bootstrap CI over 10 rounds) | run id |
|---|---|---|
| C-base, with the read | 764.8 ns/msg [722.4, 799.0] | [run:r135] |
| C-fast, with the read | 343.7 ns/msg [333.2, 354.0] | [run:r136] |
| C-swap, with the read | 627.1 ns/msg [597.3, 651.2] | [run:r137] |
| winstd, with the read | 478.8 ns/msg [456.2, 497.8] | [run:r138] |
| **R_bbo**, paired base/fast with the read | **2.224x [2.139, 2.306]** (clears 1.0) | [run:r141] |
| R_upd, paired base/fast, update-only, same session | 2.781x [2.656, 2.916]: **update path only (registered workload)** | [run:r142] |
| D = R_bbo / R_upd, formed per round | 0.803 [0.764, 0.846] | [run:r143] |
| cost of the read, C-fast | 72.3 ns/msg [61.2, 82.4] | [run:r145] |
| cost of the read, C-base | 13.3 ns/msg [-13.0, 38.7]: the interval straddles zero | [run:r144] |
| all four read arms folded the same 64-bit top-of-book value, all 10 rounds | agree = 1 | [run:r149] |

Under rule 5.3's pre-registered classification this is case 2 of 4, "weaker" [run:r151]. The
interval clears 1.0, so the speedup survives the read, but D < 0.90, so the read narrowed the gap,
by 19.7% against the update-only ratio measured in the same session. The cause is on one side
only. C-fast pays a two-level bitmap descent for the touch on every book message (a sum word, an
occ word, count-leading-zeros, then a merge against the overflow map's `begin()`), while
`std::map` pays for a cached `begin()`. On this machine the read is not measurably more expensive
for C-base at all.

The update-only ratio did not reproduce the registered run's interval (mean 2.781 against [2.473, 2.713];
`bench_upd_reproduced` = 0 [run:r150]), so the machine state differs between the two sessions.
That is why every number in section 1.1 comes from this session, and why [run:r114]-[run:r120]
are superseded *for the headline* while staying exactly as the registered verdicts. The case
above is decided on D, which is formed within a round, so this drift cannot affect it.

### 1.2 POST-HOC: the mechanism split as a 2x2, not a residual (findings M4, A #2)

E-P2's registered split only goes one way. C-swap measures the index change, and the level
container's share was taken as the residual `1 - index share`, which quietly absorbs any
interaction. The follow-up pass adds the missing corner, winstd: C-fast's window levels with a
`std::unordered_map` order index. With all four cells of the 2x2 in place, the split can be read
in both orders. Over 10 of 10 usable rounds, on the read-inclusive arms:

| quantity | definition | mean | 95% CI | run id |
|---|---|---|---|---|
| index share, swap order | (base - swap) / (base - fast) | 32.6% | [30.0%, 35.1%] | [run:r146] |
| index share, window order | (winstd - fast) / (base - fast) | 31.9% | [29.6%, 34.5%] | [run:r147] |
| interaction | (base - swap - winstd + fast) / (base - fast) | +0.7% | [-3.9%, +5.2%] | [run:r148] |

The two index shares differ by 0.7 percentage points, so under rule 5.3's wording rule the split
is order-robust on this laptop. Swapping only the order index recovers about a third of the
C-base-to-C-fast gap whichever change is made first, and the interaction's interval contains zero.
The rest belongs to the level container (layout, pointer chasing and allocator churn together):
67.4% in the swap order and 68.1% in the window order (derived from the same per-round values).
Both index shares are below 50%, and that is what allows the plain statement *on this laptop the
level container, not the order index, explains most of the speedup.* Here "level container" means
three things at once: a different container layout, a different amount of pointer chasing, and a
different amount of allocator churn. No arm separates them. A pooled or `std::pmr` map baseline
would, and it is named as the next ablation but not run.

E-P2's registered verdict stays "failed, both thresholds" [run:r118]. Nothing above re-opens it.
The 2x2 is a post-hoc measurement of a quantity the registered run could only infer.

### 1.3 POST-HOC: latency with the read, memory, rehashing, and what still biases the result

- Sampled latency with the same read (3 rounds x 3 arms, stride 256, raw nanoseconds, with the
  measured rdtscp overhead published beside them and never subtracted): C-fast p50 350.1 ns
  [334.3, 358.2] [run:r160] and p99 1089.2 ns [953.5, 1198.6] [run:r159]; C-base 632.0 [run:r161]
  and 2230.2 [run:r162]; C-swap 481.6 [run:r163] and 1905.8 [run:r164]. Percentiles per message
  type for A/F/E/C/X/D/U are in `results/bench_wsl2_bbo.md` section 7 (finding M6). The expensive
  types are 'U' and 'D' in every configuration.
- E-P3 re-checked on the read-inclusive workload: the throughput and sampled-p50 rankings still
  agree, Kendall's tau = 1.0 [run:r165]. The registered E-P3 verdict [run:r119] stands as
  registered. This is a re-check, not a replacement.
- Memory per configuration (finding m1). Peak RSS cannot tell the arms apart. It is about 4.28 GB
  in every one, mostly from holding the decoded prefix and slice in RAM. The differences are in
  `results/bench_wsl2_bbo.md` section 5: C-fast's window array is 364,389,296 B, and the
  open-addressing index holds 4,194,304 slots x 16 B against `std::unordered_map`'s 2,938,679
  buckets x 8 B plus one heap node per live order (the node size is an estimate for this
  toolchain, not a measurement).
- No rehash happened in the timed hour (finding m4). Each index's capacity was recorded before and
  after the slice, for all six arms, in all 10 rounds, and it was unchanged every time
  [run:r153]-[run:r158]. Nothing is pre-sized, because `reserve()` would have changed the arms
  relative to the registered run, so this was measured rather than designed away.
- The window arms count their own work inside the timed loop (finding m3). `level_ops`,
  `overflow_ops`, `best_queries_` and `best_scan_words_` are incremented on the hot path of C-fast
  and winstd, and with the read inside the timed region the last two run there as well. The locked
  `tests/acceptance/test_book_fast.cpp` pins their interface, so they stay. They bias the results
  *against* the window arms, which makes every speedup reported here conservative.
- Ten rounds is a small sample for a 95% percentile bootstrap (finding m2), so every interval in
  sections 1.1-1.3 is indicative and its coverage is not guaranteed.

Overflow fix note. E-P4's number reflects a correction made partway through the project.
A zero-price opening cross was at first read as a real cross price,
and the window grid was at first off the tick grid by up to half a cent. Both problems collapsed
C-fast's array into the overflow map for most symbols (overflow shares as high as 75%,
[run:r059] [run:r060], dead-end, pre-fix). After both fixes, the dead-end rows were left in
`results/experiments.csv` as the record that the defect was found and corrected, not edited away.

## 2. Oracle checks (`PREREG.md` "Oracle checks")

Source: `results/oracle_report.md`, one streaming pass over the whole day with C-base, C-fast
and C-swap replayed in lock-step. This feed has no reference book snapshots, so
every check below is against a rule the matching engine itself must obey.

| check | result | run ids |
|---|---|---|
| O1 execution-at-touch | 18 violations in 7,633,563 execution verdicts (0.0002%); 17 classed e1, 1 classed e4, 0 unclassified | [run:r076] [run:r077] [run:r080] [run:r081] |
| O2 time priority | 115,371 violations (1.51%); 110,163 e1, 3,416 e3, 1,792 unclassified | [run:r082] [run:r083] [run:r085] [run:r087] |
| O3 crossed/locked book | 1 episode over 264,290,135 gated post-apply book states (19 messages, 67,822 ns); classed e1 | [run:r088] [run:r089] [run:r093] |
| O4 Q-cross (pre-registered as weak) | **vacuous on this feed**: the match-number join links 0 of 17,700 cross prints; the weaker (symbol, timestamp) fallback links 1,829 of 17,700 (10.3%), with 0 price mismatches and 0 share exceedances | [run:r101] [run:r102] [run:r103] [run:r104] |
| O5 referential integrity | 0 violations across every clause (unknown ref, ref reuse, over-cancel, level-cache mismatch, per-type profile match) | [run:r094] [run:r095] [run:r096] [run:r097] [run:r098] [run:r099] |
| O6 cross-configuration state hash | **0 disagreements** in 553,579,578 per-message state-hash comparisons of C-fast and C-swap against C-base | [run:r100] |

What O6 does and does not show. The hand-built layouts are state-equivalent to the `std::map`
baseline on every message of the day, and that is all the 553,579,578 comparisons support. They
are not evidence that any of the layouts is right, and they could not be. All three are driven
through the same `Oracle` and share this project's dispatch, order arena and level queues by design
(`include/lob/book_types.hpp`). Only the level container and the order index differ, so a
misreading of the spec would show up identically in all three. The correctness evidence in this
file is O5 plus O1/O3, never O6.

Determinism, not a second opinion. A C-base-only re-run of the same file reproduced all 15
headline counts and class breakdowns exactly [run:r111]. That is a determinism check on one binary
over one input. It is what justifies quoting the diagnostic numbers below, and it is not a second
implementation.

O4's coverage is smaller than 17,700 suggests (finding m5). The denominator counts every cross
print, including the ones that carry zero shares, and on this day most of them do. Over the 5,752
tickers the MIDAS join covers, only 4,544 'Q' messages carry shares > 0
(`results/midas_reconcile.md`, the `E + C + P + Q(shares>0)` Trades row). So the fallback join's
10.3% is measured against a denominator made up mostly of crosses that printed no trade at all,
and it does not tell you the coverage of crosses that *did* print.

The 1,792 unclassified O2 violations in full (`results/oracle_report.md` section 3).
All of them are O2 (time priority); O1 and O3 have none. A second full-day diagnostic pass
(`--trace`, [run:r105]) found:

- 947 (52.85%) are followed by a match message for the *same symbol at the identical
  nanosecond* [run:r106], by the feed's own clock, inside a multi-message match event. That is
  class e3's own mechanism, seen from the first message of the event, which e3's detector cannot
  classify because it was built with no lookahead. These are reported post-hoc and never merged
  into e3's frozen count, following `PREREG.md`'s rule that classes found later are reported
  separately.
- 845 are reported as found [run:r107]. 1,791 of all 1,792 are an 'E' (Order Executed), which
  carries no price, so e1 (price-to-comply/post-only ranking) can be neither confirmed nor ruled
  out for them. Its detector needs an execution price to compare with the price the order was
  displayed at, and only a 'C' states one. Of the 748 distinct orders the engine skipped, 0 were
  ever executed with a stated price [run:r108], which closes the same test from the other side.
- They are not an engine bug. In all 1,792 cases the executed order is present at a well-defined
  queue position [run:r110]. The level caches matched their orders in all 563,815 audits, all
  three configurations agreed on all 553,579,578 state hashes, and the per-type counts matched the
  committed day profile.
- They are not the replace rule. This engine implements a replace ('U') as a cancel plus a new
  entry at the *back* of the level, because the 'U' body carries neither side nor symbol and
  Nasdaq's replace loses time priority. If that reading were wrong, the
  orders Nasdaq ranked first would be the ones this engine had demoted, and the executed order
  would cluster at the tail of its level. It is at the tail in only 11.05% of cases, against a mean
  position of 5.0 in a level holding 21.0 orders [run:r109]. The follow-up pass replaced that indirect
  argument with a direct one; see section 2.3.

No new exception class is proposed for the 845. A class has to name a mechanism, and the one
measurement that would name one, an execution price for the skipped order, is exactly what this
feed never prints for these messages.

### 2.1 POST-HOC: where in the day the residue sits, and whether the gate put it there (finding C1)

Section 2 reported the residue without ever breaking it down by time of day. The post-hoc "open"
counter that should have caught this was anchored to each symbol's first H 'T' of the day, which
is a pre-market event hours before continuous trading starts, so its zero was 0 by construction
and never evidence of anything. Two more full-day C-base passes fix the anchor and test the gate
(`results/oracle_report.md` section 8). Both reproduced all 14 registered counts
the rule names, exactly [run:r124], so the follow-up code added counters without editing checks.

| window | gated executions | O2 unclassified | rate | run ids |
|---|---|---|---|---|
| 09:30-09:35 | 166,099 | 905 | 0.5449% | [run:r125] |
| 09:35-10:00 | 605,596 | 382 | 0.0631% | |
| after 10:00 | 6,861,868 | 505 | 0.0074% | |

71.82% of the day's unclassified violations arrive before 10:00:00 ET, at 74.0 times the
post-10:00 rate per gated execution [run:r128]. (A review estimated "95x". That figure compared
raw counts in windows of very different sizes, while 74.0 compares rates per gated execution.)

The obvious suspect was the registered gate itself. It opens the whole market at the S 'Q' system
event, so it may check a symbol's executions before that symbol has actually opened. The test is
an opt-in per-symbol gate that opens a locate only at its own opening cross. In the first five
minutes it leaves 905 unclassified violations, the same 905 the market gate leaves, so
G = 1.000 [run:r127], which is rule 5.1's "not the gate" branch. The per-symbol gate did have an
effect (it removed 1,942 gated executions from that window, with 0 locates falling back for lack
of a cross), and still not one unclassified violation moved. After 10:00 the two gates also agree
(505 against 505), as they must once every cross has printed, and that is the rule's check on the
wiring.

So the open concentration is not an artefact of the gate, and it is still unexplained. The rule
requires naming the next test: a pre-open carry-over priority rule. The question is whether orders
that rested through the pre-open session are ranked at the opening cross by something other than
their arrival time. If they are, this engine's arrival-order queue would be wrong for exactly the
first minutes of continuous trading and right afterwards. Testing that needs the cross's own
ranking, which this feed does not publish, so the test is named and not run. The re-anchored
counter (unclassified within 1 s after the locate's own 'Q' cross) reads 52. It is reported next
to the old first-H-'T' counter, not in place of it.

Both parts of the residue sit at the open: 67.79% of e3's mechanism and 76.33% of the rest arrive
before 10:00 (`results/oracle_report.md` section 8.4).

How long the day takes. A full-day streaming pass with the oracle's checks took 10.1 min (608 s)
on the laptop, C-base only, over all 282,229,684 messages. That figure is the run's own timing
field, not an estimate [run:r134]. The symbol-cross pass took 12.6 min. WSL2 laptop, shared with
other jobs: development numbers, not the headline.

### 2.2 POST-HOC: O2 counted only where it can be decided (finding M2)

e1 is assigned by message type. A 'C' (Order Executed With Price) that printed away from its
order's display price *is* e1 by definition, which is why e1 absorbs 110,163 of the 115,371
registered O2 violations. Counted only over the executions e1 cannot claim, the gated 'E'
messages that carry no price, O2 comes to 5,207 violations in 7,501,295 checked 'E' executions,
0.0694% [run:r129] [run:r130] [run:r131], split into e3 3,416 and unclassified 1,791. e1 is 0
there by construction, not as a finding, because the O2 test is simply not defined for a
price-to-comply 'C'.

The rate to quote for "how often the engine's queue disagreed with an execution it can be checked
on" is 0.0694%, not the registered 1.51%. The registered O2 count and its class split stay in the
table above, unchanged.

### 2.3 POST-HOC: where the residue's orders came from (finding M5)

The queue-position argument above is indirect. The direct test is provenance: one bit in each
order record, set when a replace creates the order and never hashed. It costs nothing, because it
lives in padding the record already had. (The cost argument this test was first rejected on was
wrong.)

| quantity | count | denominator | share | run id |
|---|---|---|---|---|
| B: replace-born among all O2-checked executions (the base rate) | 426,732 | 7,633,563 | 5.590% | |
| V: replace-born among unclassified O2 violations | 1 | 1,792 | 0.056% | |
| replace-born among the skipped front orders | 1 | 1,792 | 0.056% | [run:r133] |

K = V / B = 0.01 [run:r132], which rule 5.2 reads as *consistent with the engine's reading, in
which a replace loses time priority*. Orders born from a replace are not over-represented in the
residue. If the engine had demoted orders that Nasdaq keeps in place, the orders it skipped would
be disproportionately replace-born, and they are not. Section 2's conclusion now rests on this
test.

## 3. SEC MIDAS reconciliation (`PREREG.md` "SEC MIDAS reconciliation")

Source: `results/midas_reconcile.md`, every pre-registered mapping, 5,752 Nasdaq tickers joined
[run:r049]. MIDAS sums the same direct feed, so this checks our own counting and is not an
independent market observation. With no book snapshots available, it is still the only outside
answer key this project can get.

| field | best pre-registered mapping | exact-match share | total relative difference | reading |
|---|---|---|---|---|
| Trades | `E+C+P` | 39.78% [run:r017] | +3.72% [run:r018] | best mapping found; the same tickers match on TradeVol |
| LitTrades | `E+C` printable-only | 50.10% [run:r023] | +3.20% [run:r024] | MIDAS honours the 'C' printable flag |
| Hidden | `P` | 61.07% [run:r025] | +5.98% [run:r026] | highest exact-match share of any field; no competing reading |
| OddLots | `E+C+P`, <100 shares | 46.58% [run:r029] | +3.34% [run:r030] | same message set `Trades` points at |
| TradeVol | executed shares of `E+C+P` | 39.78% [run:r041] | +5.54% [run:r042] | matches Trades on **exactly the same 2,288 tickers** |
| Cancels | neither reading (straddle) | `X+D` 0.12% / `X+D+U` 0.00% [run:r011] [run:r013] | `X+D` -10.70% / `X+D+U` +5.71% [run:r012] [run:r014] | MIDAS counts 65.2% of replaces as cancels (post-hoc, derived; lower bound) [run:r047] |
| OrderVol | neither reading (straddle) | both 0.00% [run:r035] [run:r037] | `A+F` -6.25% / `A+F+U` +11.30% [run:r036] [run:r038] | MIDAS counts 35.6% of replaced shares as new volume (post-hoc, derived) [run:r048] |

Headline unexplained share: 99.91% of tickers fail exact match on at least one of Cancels,
Trades, LitTrades, Hidden, OddLots [run:r046]. It is published as found, under the pre-registered rule that the
unexplained share is reported as it is and not chased past the 3 h analysis cap. Almost all of it
comes from Cancels (99.88% unexplained on its own), because MIDAS's own total sits *between* the
two pre-registered readings instead of matching either. It is not yet established whether that
gap is definitional or a counting error on our side. The gated 09:30-16:00 ET pass named below is
the test that would separate the two, and it has not been run.

The strongest single result here is not an identity. MIDAS's own `Trades - LitTrades` equals its
`Hidden` exactly, but its README *defines* LitTrades as `Trades - Hidden`, so that holds whatever
the feed did and confirms nothing. What does carry weight is that our Trades count and our
TradeVol sum match MIDAS on exactly the same 2,288 tickers. Those two are not independent of each
other, since one is a count and the other a sum over the same message set. Still, a ticker whose
message count is right and whose share volume is also right, to the single share, tells you the
*share quantity* decoded from each message is right, and the count alone cannot tell you that.

We are above MIDAS on every trade field and below it on zero of 5,752 tickers. The leading
explanation, a regular-hours filter on MIDAS's side, is consistent with that, but this repo's data
cannot prove it. Removing only the two strip symbols' after-16:00 messages already accounts for
79% of AAPL's gap and 70% of AMD's gap (`results/midas_reconcile.md` section 3), and that does not
even cover pre-market. The clean test, a counts pass gated to 09:30:00-16:00:00 ET, is named as a
follow-up and not run, per the 3 h analysis cap.

Universe. MIDAS's per-security file covers only Stock and ETF rows (3,646 + 2,106 on this day),
so the 3,097 symbols that appear in our counts but not in MIDAS fall outside that universe
(preferreds, warrants, units, rights and others). They are not classified here. They affect
coverage, not the match rates, because the denominator is the join.

## 4. One evening around the close (counts only, no prices)

Source: `results/strip/strip_readout.md` [run:r050]-[run:r055]. AAPL and AMD, 15:50-17:30 ET,
30 Jul 2019, counts and executed volume only. The two symbols and both comparison windows were
fixed in a written spec before the counting
pass ran. They are not in `PREREG.md`, which registers only the oracle,
benchmark and MIDAS work.

- AAPL's busiest second is 16:00:01 ET at 29,023 msg/s, and 29,019 of those are 'D' (order
  deletes). This is the venue purging resting day orders one second after the close, not trading
  [run:r050].
- Both names go quiet after the close and then restart abruptly, 9 minutes apart (AAPL 16:29:52,
  AMD 16:20:04) [run:r054], which rules out a shared session boundary. This repo has no earnings
  calendar or press-release timestamp, so it makes no claim about what was announced. The rule
  for that claim is enforced in code (`analysis/strip.py::earnings_citation`), not only in prose.
- At C-fast's read-inclusive rate of 343.7 ns/msg [run:r136], the engine replays all 232,196
  messages the two symbols sent in that window in 0.0798 s [run:r166], and the single busiest
  second costs 10.0 ms, about 100x faster than the feed delivered it [run:r167]. Both are a
  per-second average: bursts inside a second are not measured (one second is the finest bucket
  these counts carry). Both are also WSL2 laptop, shared with other jobs: development numbers, not
  the headline. The earlier figures from the update-only run (0.065 s, 122x, [run:r122]
  [run:r123]) are the same arithmetic at the registered workload's rate, and these replace them.

## 5. Provenance

- Data: Nasdaq TotalView-ITCH 5.0 sample data, 30 Jul 2019, 282,229,684 messages,
  `data/raw/07302019.NASDAQ_ITCH50.gz` (sha256 in `data/raw/SHA256SUMS.txt`).
- Independent reference: U.S. Securities and Exchange Commission, Market Structure: Metrics by
  Individual Security and Exchange, 2019 Q3 (`individual_security_exchange_2019_q3.zip`,
  `jul19.csv`),
  https://www.sec.gov/data-research/sec-markets-data/market-structure-data-security-exchange.
- Pre-registration: `PREREG.md` (SHA-256
  `ff28063424a8c0ea1068b7c72300d4ad4c5f3934e4109c34b7272a575603d322`) and `oracle/exceptions.md`
  (SHA-256 `57011359958c2ae8c565ee0a67030ad46cf2e9453f62e682071f37cd83ac52f3`), both written
  before any oracle, benchmark or MIDAS-join run, and kept exactly as committed. The full development history, with timestamps, is kept privately and is available on
  request. Two things were done
  before them: a message-type profile of the day (`data/raw/profile_07302019.json`), which E-P4's thick-name list is taken from, and a MIDAS file-format check, which
  read MIDAS rows with no ITCH-side comparison. Neither exposed an outcome that any prediction
  turns on.
- Every number above has a row in `results/experiments.csv`. The fuller readouts are
  `results/bench_wsl2.md`, `results/bench_wsl2_bbo.md`, `results/oracle_report.md`,
  `results/midas_reconcile.md` and `results/strip/strip_readout.md`. Machine-readable forms:
  `results/bench_wsl2.json`, `results/bench_wsl2_bbo.json`, `results/oracle_report.json`,
  `results/oracle_fixpass.json`, `results/midas_reconcile.json`,
  `results/strip/strip_summary.json`.
