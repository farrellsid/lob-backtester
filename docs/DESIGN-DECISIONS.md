# Design decisions I can defend

Four choices, each with the alternatives rejected and why.

## 1. The order index is a template parameter, not a second class

`MapBookT<Index>` takes the order index as a compile-time parameter. C-base is
`MapBookT<StdOrderIndex>` (wraps `std::unordered_map`); C-swap is `MapBookT<OpenIndex<uint32_t>>`
— literally C-base with *only* the index swapped, not a hand-maintained lookalike that could
drift. `OpenIndex` is open addressing with linear probing and backward-shift deletion (no
tombstones, so lookup never degrades as cancels accumulate — and 119,999,061 of this day's 282M
messages are deletes). Rejected: a second hand-written `SwapBook` class (two copies of ~200
lines, any divergence silently joins the measured gap); runtime polymorphism (an indirect call on
the hottest path, which is exactly what's being measured); a preprocessor switch (can't build all
three configurations into one binary, which the cross-config state-hash check, O6, needs).
**Why it matters:** this is what makes the E-P2 mechanism split ("index vs. level container")
measurable at all — C-base and C-swap differ in one template parameter and nothing else, so the
share the index recovers is attributable to the index. What that one comparison could *not* do is
measure the level container: its share was taken as the residual `1 - index share`, which silently
absorbs any interaction between the two changes. A fourth configuration added later closes that
hole — `winstd`, the window level container with a `std::unordered_map` index — so the 2x2 is
complete and the split can be read in both orders. It comes out order-robust on this laptop
(index 32.6% swapping the index first, 31.9% swapping the window first, interaction +0.7% with an
interval containing zero), which is what licenses saying the level container dominates rather than
merely that the residual is large. "Level container" there means three things at once — container
layout, pointer chasing and allocator churn — and no configuration separates them; a pooled or
`std::pmr` map baseline would, and is the next ablation.

## 2. A capped flat price window, sized from the open, with no hindsight

C-fast's level container is a flat array of price slots, ±10% around each symbol's opening-cross
price (or a documented fallback), capped at 4,096 ticks/side; everything outside goes to an
overflow `std::map`. The seed is computed only from messages before the 10:00:00 ET untimed
prefix ends — nothing from the timed slice leaks into how the array is sized. Rejected: sizing
from the day's VWAP or from the slice itself (hindsight — using prices the engine hasn't seen
yet); a growable/recentring window (real, and listed as a future ablation, but it adds a
correctness surface this pass didn't need). A zero-price opening cross (printed for every symbol
with no real cross) and an off-grid window centre (a one-cent-spread midpoint lands on a half
cent) both silently broke this for most symbols for one session each; both were caught by the
benchmark harness itself overflowing far more than predicted, fixed, and left in
`results/experiments.csv` as dead-end rows rather than edited away.

## 3. One shared order arena, intrusive doubly-linked FIFO queues per level

Every order record lives in one `std::vector<OrderRec>` slab shared across all 8,849 symbols,
linked by 32-bit slot indices (not pointers, so the slab can reallocate) with head/tail per
price level. This gives exact Nasdaq time priority and O(1) removal from the middle of a
queue — the operation 120M+ messages a day actually do. Rejected: `std::list` per level (real
O(1), but every order becomes a separate heap node with no locality, so the oracle's queue walks
get slow and the allocation cost would only be charged to the baseline); `std::deque` with
cancel tombstones (tombstone density on a 120M-delete day makes the level cache drift from the
sum of its orders); a plain `std::vector` with linear-scan removal (compact, but O(level depth),
and SPY carries 2.1M order messages a day, so an O(level depth) removal is paid millions of
times). The queue implementation is identical across every configuration on purpose: they differ
in the level container, the order index, or both, so the queue itself can never be a hidden extra
difference in the benchmark.

## 4. The oracle gates on the book's own session state, and classifies before counting

Correctness is checked against rules the matching engine itself must obey (price-time priority,
execution-at-touch, referential integrity), gated to continuous trading via a shared `Session`
object the book itself maintains (`after S 'Q', before S 'M', locate state 'T'`) — not inferred
by the oracle after the fact, so the counts pass and the private replay get the identical gate
for free. Every violation gets exactly one of four pre-registered exception classes
(e1 price-to-comply/post-only ranking, e2 reserve replenishment, e3 same-timestamp match events,
e4 post-halt-resume), tried most-specific-first, frozen in `oracle/exceptions.md` *before* the
first real run. Rejected: tracking session state inside the oracle (would be written three times,
for the oracle, the counts pass, and the replay, and duplicated code drifts); broadest-class-first
ordering (would bury the dominant e1 mechanism under e4/e3); re-cutting a class after seeing the
data (e.g. giving e3 one message of lookahead once it was known that would reclassify 947
violations) — rejected explicitly, because that is the exact post-hoc substitution
pre-registration exists to prevent. The 1,792 violations the frozen classes don't explain are
reported in two numbers, not massaged into one: 947 that are e3's own mechanism one message too
early for its detector (reported post-hoc, never merged in), and an 845 residue the feed
literally states no price for, reported as found. A later post-hoc pass cut that residue by minute
and found 71.8% of it in the half hour after the open, at 74 times the rest of the day's rate per
checked execution, which narrowing the gate to each symbol's own opening cross does not move: the
concentration is real and unexplained, and the next test (a pre-open carry-over priority rule) is
named in `RESULTS.md` rather than guessed at.

**Where the correctness evidence actually comes from.** Not from the test suite: the whole C++
suite runs in about 0.06 s against hand-written synthetic fixtures, which can show that a scenario
behaves as written and nothing more. Correctness rests on O5 plus O1/O3 on the real day — 0
unknown order references, 0 over-cancels, 0 reference reuses and 0 level-cache mismatches across
282,229,684 real messages, against rules the matching engine itself must obey. A real-derived
golden fixture would be the obvious addition and is forbidden here (the publishing rule in
`PREREG.md`: no real book state leaves `data/`), so the real day *is* the fixture.
