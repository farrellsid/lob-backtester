# Pre-registration: C++ LOB engine + benchmark on Nasdaq ITCH 5.0 (30 Jul 2019)

Committed by the planner on 2026-07-03, before any timed or real-data run, transcribed from the
locked plan (`career-projects/projects/qt-cpp-lob-backtester/plans/eval-plan-final.md` §2) and
Farrell's decisions D2-D3. Workers may not edit this file. Results that answer a question not
listed here are reported as post-hoc.

## Configurations
- **C-base:** `std::map` price levels, `std::unordered_map` order index.
- **C-fast:** a capped flat price window plus an overflow map, and a hand-written
  open-addressing order index (linear probing, backward-shift deletion).
- **C-swap (IX):** C-base with ONLY the order index replaced by C-fast's.

## Benchmark predictions
- **E-P1:** C-fast throughput is higher than C-base's.
- **E-P2 (mechanism):** swapping only the index (C-swap) recovers >= 50 % of the C-base -> C-fast
  gap; the level container accounts for < 15 %.
- **E-P3:** the sampled per-message latency ranking agrees with the throughput ranking. Both are
  reported if not.
- **E-P4:** window overflow is < 1 % of level operations for the thick names (top 15 by order
  messages in the day profile). Sparse or high-priced names may make the array lose to the map;
  reported as found.

**Windows (no hindsight):** each symbol's window is centred on the opening cross price (Q,
cross type 'O') if one prints, else the midpoint of the first two-sided displayed quote at or
after 09:30:00, else the first displayed add price at or after 09:30:00; +/- 10 %, capped at
4,096 ticks per side (tick 100 in price4 at >= $1.00, else 1). All seeds come from messages
before 10:00:00 (the untimed prefix). Everything else goes to the overflow map. Overflow rate
and memory are reported per configuration.

**Workload:** an interleaved all-symbol hour, 10:00:00-11:00:00 ET (the timed slice), replayed
after the untimed prefix (start of file to 10:00:00) in the same fresh process.

**Timing hygiene:** throughput runs carry no instrumentation. Latency runs time a precomputed,
sorted, seeded 1/256 index list with `rdtscp`. Batch timing is batch cost, never a per-message
tail. Each run is a fresh process. Configurations are interleaved in random order per round.
Statistics: bootstrap CI over runs and a paired ratio per round. `perf stat` cycles/msg
(`:u` events) only where hardware counters exist (not in WSL2).

**Machines:** the headline is the Narval run (1 node, `--exclusive`), which Farrell submits.
Laptop WSL2 numbers are development numbers, labelled so, never the headline.

## Oracle checks
Gated to continuous trading (after S 'Q', before S 'M', locate state 'T'):
- **O1 execution-at-touch:** every E/C hits the best displayed level on its side.
- **O2 time priority:** an E/C at the best level hits the oldest displayed order there.
- **O3 crossed/locked book:** a displayed book that is crossed or locked is counted.
- **O4 Q-cross:** cross-tagged C prints equal the Q price, and their shares are at most the Q
  shares. Weak, and stated as weak.

Always on:
- **O5 referential:** every D/X/E/C/U names a live ref; an X never exceeds the remaining shares;
  no live ref is reused; no unknown ref after the prefix; level cache equals the sum of its
  orders; per-type counts equal the day profile.
- **O6:** per-message state hashes of the touched symbol agree across C-base, C-fast, C-swap.

Exception classes are frozen in `oracle/exceptions.md`. Anything outside them is an engine bug
or a misreading until shown otherwise. Classes found later are reported separately as post-hoc.

## SEC MIDAS reconciliation (D2)
Per ticker, Nasdaq rows for 2019-07-30 in the SEC's `jul19.csv`, against counts from our pass
over the same ITCH day. MIDAS README definitions are quoted in `plans/midas-definitions.md`.
Every mapping below is computed and reported; none is chosen after seeing the match rates:
- Cancels vs (X + D) and vs (X + D + U).
- Trades vs (E + C), (E + C + P), (E + C + P + Q-with-shares>0).
- LitTrades vs (E + C) and vs printable-only (E + C with printable 'Y').
- Hidden vs P.
- OddLots vs trades (each mapping above) with executed shares < 100.
- OrderVol vs shares of A + F, and vs A + F + U new shares; TradeVol vs executed shares of
  each Trades mapping (MIDAS volumes are in thousands of shares; compare after rounding).
Metric per mapping: share of tickers with an exact match, and the total relative difference.
Time cap 3 h of analysis; the unexplained share is published as is.

## Publishing
Counts and aggregates only until Nasdaq replies in writing (D3): no prices, no book states, no
real-derived fixtures in the repo. The private earnings-night replay (AAPL) lives only under
`data/processed/private/` (gitignored, on E:). Attribution: "Nasdaq TotalView-ITCH 5.0 sample
data"; SEC MIDAS cited.
