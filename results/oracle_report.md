# Oracle readout: the rebuilt book against the matching engine's own rules

One pass over all 282,229,684 messages of the Nasdaq TotalView-ITCH 5.0 day (30 Jul 2019), with the three pre-registered configurations replayed in lock-step. No reference snapshots exist for this feed, so every check below is against a rule the matching engine itself must obey, frozen in `PREREG.md` before the first real run.

**Readout.** 1,792 of 115,390 O1/O2/O3 violations fell outside the four pre-registered exception classes. Most of them (947, 52.85 %) sit inside a multi-message match event, which is class e3's own mechanism seen from the first message of the event -- the one message the detector cannot classify, by design. The remaining 845 are reported as found.

## 1. What was actually checked

A zero only means something next to its denominator, so each check is reported against the number of verdicts it actually reached.

| Quantity | Count | What it is |
|---|---|---|
| messages | 282,229,684 | the whole day, streamed, never held in RAM |
| continuous_messages | 268,386,585 | inside the gate: after S 'Q', before S 'M', locate state 'T' |
| checked_exec | 7,633,563 | E/C with a live reference inside the gate: an O1/O2 verdict each |
| checked_cross | 264,290,135 | post-apply displayed-book states examined for O3 |
| level_audits | 563,815 | sampled 'level cache equals the sum of its orders' walks |
| o4_q_messages | 17,700 | cross trade ('Q') messages available to join against |
| o6 comparisons | 553,579,578 | per-message state hashes compared against C-base |

## 2. O1-O3: violations and their pre-registered classes

| check | violations | checked | share | e1 | e2 | e3 | e4 | unclassified |
|---|---|---|---|---|---|---|---|---|
| o1 | 18 | 7,633,563 | 0.0002 % | 17 | 0 | 0 | 1 | 0 |
| o2 | 115,371 | 7,633,563 | 1.5114 % | 110,163 | 0 | 3,416 | 0 | 1,792 |
| o3 | 1 | 264,290,135 | 0.0000 % | 1 | 0 | 0 | 0 | 0 |

Each violation carries exactly one class, tried e1, e2, e3, e4, first match wins, so every row's class counts sum to its violation count (verified).

* **e1** (price-to-comply or post-only orders displayed at one price but ranked at another): 110,181.
* **e2** (reserve-order replenishment, where a slice re-enters as a new add at the back): 0.
* **e3** (multi-message match events sharing one timestamp, where the book is transiently inconsistent mid-event): 3,416.
* **e4** (messages within the first second after a halt resumes): 1.
* **unclassified**: 1,792, 1.553 % of the 115,390 violations. Section 3.

Reported separately, never merged into e1-e4 (`PREREG.md`: classes found later are post-hoc): unclassified violations within one second of a symbol's **first** H 'T' of the day -- the open, not a halt resume -- O1 0, O2 0, O3 0.

O3 counts episodes, one per transition into a crossed or locked displayed book: 1 crossed and 0 locked, spanning 19 gated messages and 67,822 ns of event time (longest episode 67,822 ns).

## 3. Every unclassified violation, accounted for

1,792 O1/O2/O3 violations fell outside e1-e4. All of them are O2 (time priority); O1 and O3 have none. `PREREG.md` makes these an engine bug or a misreading until shown otherwise, so each was measured against the facts that tell those two apart.

### 3.1 Not an engine bug

Five independent properties would have broken first if the book had drifted:

| Property | Result |
|---|---|
| the executed order is present in the level it is resting at | 1,792 of 1,792; 0 not found |
| level cache equals the sum of its orders | 0 mismatches in 563,815 audits |
| three configurations agree on every per-message state hash | 0 in 553,579,578 comparisons |
| per-type counts equal the committed day profile | matched |
| referential integrity (O5, every clause) | 0 violations |

The first row is the decisive one. O2 fires when the executed order is not at the front of its level's FIFO queue; the order is nonetheless **always there**, at a well-defined position, so the engine has not lost or misfiled it. What is in question is whether Nasdaq's ranking at that price equals arrival order -- which `oracle/exceptions.md` class e1 says, in writing, it does not.

### 3.2 Class e3's mechanism, one message before e3 can see it

The e3 detector compares a violation's timestamp against the **previous** match-carrying message (E/C/P/Q) of the same symbol and takes no lookahead, deliberately: a one-message buffer on a 282 M-message streaming pass is a correctness surface bought for a classification nicety (`docs/DESIGN-DECISIONS.md`, section 4). The consequence is structural -- the **first** message of a multi-message match event can never be e3, however plainly it is inside one. Measuring the gap forward instead of backward says how many unclassified violations are exactly that case:

| gap to the symbol's next match message | violations | share |
|---|---|---|
| same nanosecond | 947 | 52.85 % |
| under 1 us later | 13 | 0.73 % |
| under 1 ms later | 475 | 26.51 % |
| 1 ms or more later | 357 | 19.92 % |
| no later match for that symbol | 0 | 0.00 % |

947 of 1,792 (52.85 %) are followed by a match message for the same symbol at the **identical nanosecond**. By the feed's own clock those sit inside a multi-message match event, which is class e3 word for word. They are reported here and **not** added to e3: re-cutting a detector after seeing the data is the post-hoc substitution pre-registration exists to stop, so the frozen counts in section 2 stay as measured and this figure is published beside them.

### 3.3 The residue: what the feed states about it, and what it does not

That leaves 845 violations with no same-nanosecond neighbour. Two facts close off the only class that would explain them:

1. **1,791 of all 1,792 unclassified violations are 'E' (Order Executed), which carries no price** -- so at least 844 of the 845 are. e1's detector needs an execution price to compare against the price the order was displayed at, and only a 'C' (Order Executed With Price) states one. On an 'E', e1 can therefore be neither confirmed nor ruled out -- by construction, not by omission. The other 1 ('C') executed at exactly the price its order was displayed at, so e1 is genuinely ruled out there rather than merely unmeasurable.
2. **The order the engine skipped never priced itself either.** e1 is a property of the *skipped* order, not of the violating message, so each skipped front order was watched until the feed next spoke about it: 748 distinct orders, of which 0 were later executed with a price differing from their displayed price (e1's signature), 0 at the same price, 705 by a plain 'E' (no price again), 43 deleted, 0 replaced and 0 never resolved.

The second test joins nothing: not one skipped order was ever executed with a stated price. That is the same shape of result as O4's match-number join -- a check the data cannot run -- and it is reported as such rather than quietly dropped.

What the skipped orders did do is **execute later** (705 of 748), so they were real, live, executable displayed orders that the matching engine simply did not hit first. Against arrival order at the displayed price, that is a violation; against a ranking that is not arrival order at the displayed price -- which is what e1 describes -- it is not.

The per-violation trace says the same thing from a different angle:

| Measurement | Value |
|---|---|
| violations traced | 1,792 |
| executed order's mean position in its level's queue | 5.0 |
| mean number of orders at that level | 21.0 |
| exactly one order skipped (position 2) | 953 (53.18 %) |
| executed order was the newest at its level (queue tail) | 198 (11.05 %) |
| distinct symbols involved | 309 |
| busiest single symbol's share | 4.74 % |
| busiest ten symbols' share | 29.85 % |

The tail row speaks to the other candidate misreading, without settling it. A replace ('U') is implemented as a cancel plus a new entry at the **back** of the level, because the 'U' body carries neither side nor symbol and Nasdaq's replace loses time priority. Had that reading been wrong -- had a size-reducing replace kept its priority -- the orders Nasdaq ranked first would be the ones this engine had demoted to the tail, and the executed order would sit at or near the tail of its level. It sits at the tail in 11.05 % of cases, with a mean position of 5.0 in a level holding 21.0 orders. Scale points the same way: this day carries 21,253,951 replace messages, so the 1,792 unclassified violations are 0.0084 % of them -- a replace rule that demoted orders Nasdaq had kept in place would show up on a far larger share than that.

Neither measurement discriminates on its own, though: a queue position is consistent with several rankings, and a small share is consistent with a rule that is wrong only rarely. The test that does discriminate is in section 8.6 -- whether the orders in the residue were themselves born from a replace -- and it is the one this section's conclusion now rests on.

### 3.4 Verdict

| Answer the plan allows | Violations | Evidence |
|---|---|---|
| an engine bug, to be fixed and the day re-run | 0 | section 3.1: five independent consistency properties, all clean, including that the executed order is always present at its own level |
| class e3's mechanism, seen one message before its detector can see it | 947 | a match message for the same symbol at the identical nanosecond; reported post-hoc, never merged into e3 |
| a misreading of the spec | 0 of those tested | the two readings that could produce this pattern -- replace keeping priority, and the level queue not being arrival order -- are each contradicted by the measurements above; section 8 adds the direct provenance test, which puts the U-born share of the residue at K = 0.01 times its base rate. Section 8.2 adds a candidate that is **not** tested here: the residue concentrates in the first minutes of continuous trading and narrowing the gate to each symbol's own opening cross does not move it, so a pre-open carry-over priority rule remains open |
| reported as found: the feed states no price for them | 845 | all 'E' or price-agreeing 'C', and no skipped order was ever executed with a stated price, so e1 can be neither confirmed nor ruled out |

No new exception class is proposed. A new class would have to name a mechanism, and the measurement that would name one -- an execution price for the skipped order -- is exactly what this feed never prints for these messages. Inventing a class around a residue whose mechanism nothing here measures would turn 'reported as found' into a false explanation, which is the failure pre-registration exists to prevent.

**What the follow-up pass adds to this section.** The residue is not spread evenly over the day: 71.82 % of the day's unclassified violations fall before 10:00:00 ET, at 74.0 times the post-10:00 rate per gated execution. Section 8 measures that concentration minute by minute, tests whether the market-wide gate caused it, and names what each outcome licenses. It replaces the earlier wording in this section, which described the residue as settled when its distribution over the trading day had not been looked at.

## 4. O4: weak by construction, and vacuous in fact

O4 asks that cross-tagged 'C' prints equal the 'Q' cross price and that their shares do not exceed the cross's. `PREREG.md` already calls it weak. On this day it is weaker than that: the feed carries no "this execution was part of a cross" flag, so the only link the spec offers is the match number, and **that join is empty**.

| join | Q messages | joined | coverage | price mismatches | share exceedances |
|---|---|---|---|---|---|
| match number (primary, pre-registered reading) | 17,700 | 0 | 0.00 % | 0 | 0 |
| (symbol, timestamp) (weaker, reported separately) | 17,700 | 1,829 | 10.33 % | 0 | 0 |

17,700 cross prints have no 'C' with their match number and 135,558 'C' messages have no 'Q' with theirs. The check as pre-registered therefore returns 0 of 0: it is vacuous on this feed, and saying so is the finding. The weaker (symbol, timestamp) join does fire, on 1,829 of 17,700 crosses (10.33 %), and finds 0 price mismatches and 0 share exceedances. It is reported under its own keys and never merged into the pre-registered numbers: a coincident print need not be a cross participant, and choosing it *after* seeing the primary join come back empty is precisely the substitution pre-registration forbids. Both are published; neither was chosen.

## 5. O5 referential integrity and O6 cross-configuration agreement

| O5 clause | violations | checked against |
|---|---|---|
| every D/X/E/C/U names a live reference | 0 | 282,229,684 messages |
| no unknown reference after the 10:00:00 prefix | 0 | same stream, timestamp-gated |
| no live reference is reused | 0 | every A/F, and every U onto a live new reference |
| an X never exceeds the remaining shares | 0 | 2,358,032 X messages, 0 shares over |
| level cache equals the sum of its orders | 0 | 563,815 sampled level audits |
| per-type counts equal the day profile | 0 | 17 message types |

The per-type comparison is against the committed day profile (`data/raw/profile_07302019.json`) and ran because the pass was unlimited; every one of the day's message types matched.

**O6: the layouts are state-equivalent, which is not the same thing as correct.** 553,579,578 per-message state-hash comparisons of the touched symbol against C-base as the reference returned 0 disagreements (C-fast 0, C-swap 0). What that licenses is one sentence: on every message of the day, the hand-built layouts hold the same displayed book as the `std::map` baseline. It is not evidence that any of them is right, and it could not be: all three are driven through the same `Oracle` and share this project's dispatch, arena and order queues by design (`include/lob/book_types.hpp`), so only the level container and the order index differ, and a misreading of the spec would show up identically in all three. The correctness evidence in this readout is **O5** (0 unknown references, 0 over-cancels, 0 reference reuses, 0 level-cache mismatches) together with **O1/O3** against the matching engine's own rules; O6 is a layout-equivalence check.

**Determinism.** A C-base-only re-run of the same file reproduced all 15 headline counts and class breakdowns exactly. That is a determinism check on one binary over one input, not a second implementation and not a second opinion, and it is what licenses quoting its diagnosis numbers in section 3.

## 6. The oracle result in one sentence

The plan's one-sentence summary of this check reads "...found [k] violations outside [n] pre-registered exception classes, and the configurations agreed on every per-message state hash". From the numbers above: **n = 4**, **k = 1,792** over 115,390 violations in 7,633,563 execution verdicts, and the state-hash clause holds exactly (0 disagreements in 553,579,578 comparisons).

The honest form of k is two numbers, not one: 1,792 unexplained by a frozen class, of which 947 are e3's mechanism arriving one message too early for e3's detector, leaving 845 (0.01107 % of execution verdicts) reported as found, with the facts measured about them in section 3 and the next test named in section 8. Both are stated; neither is merged into a frozen class.

The state-hash clause is about agreement between layouts, not about correctness: see section 5. The sentence's correctness evidence is O5 plus O1/O3.

## 7. Provenance

* Data: Nasdaq TotalView-ITCH 5.0 sample data, 30 Jul 2019, 282,229,684 messages.
* Pre-registration: `PREREG.md`; exception classes: `oracle/exceptions.md`. Both were committed before the first real run and are not edited by the code that reports against them.
* Machine: WSL2 laptop, shared with other jobs: development numbers, not the headline. Nothing in this readout is a timing claim.
* Published here: counts, shares, message indices, queue positions and level order counts. No prices, no share quantities of an identified order, no book states and no symbol identifiers.
* Machine-readable form of every number in this file: `results/oracle_report.json`.

## 8. Follow-up pass (post-hoc, 2026-12)

Everything in this section is **POST-HOC**. It answers questions nobody asked until after the day had been replayed, so `PREREG.md` requires it to be labelled that way and kept apart from the registered counts. Its decision rules -- every threshold, and which branch a tie takes -- were written down as rules 5.1 and 5.2 before either of its two runs started. The registered verdicts in sections 1-7 stay exactly as measured; nothing below replaces one.

Two full-day C-base passes feed it: the registered market-wide gate (after S 'Q', before S 'M', locate state 'T'), and an opt-in per-symbol gate that opens a symbol only at its own opening cross. They are reported as two runs and never merged.

### 8.1 Did the follow-up code change a registered check?

No. All 14 counts the rule names came back identical to the registered run: O1 18 (17 e1, 1 e4), O2 115,371 (110,163 e1, 3,416 e3, 1,792 unclassified), O3 1, every O5 clause 0, and 7,633,563 checked executions. The gate option, the per-minute histogram, the re-anchored open counter, the 'E'-only counters and the U-born bit are therefore additions, not edits: the checks they sit beside produced the same verdicts they produced in the registered run.

**How long a full day takes.** A full-day streaming pass with the oracle's checks took 10.1 min (608 s) on the laptop, C-base only, over all 282,229,684 messages -- taken from the run's own timing field, not estimated. WSL2 laptop, shared with other jobs: development numbers, not the headline.

### 8.2 Where in the day the residue sits, and whether the gate put it there

The unclassified residue was reported in section 3 without ever being cut by time of day. It is concentrated at the open:

| window | gated executions | O2 unclassified | rate | O2 e3 |
|---|---|---|---|---|
| 09:30-09:35 | 166,099 | 905 | 0.5449 % | 1,702 |
| 09:35-10:00 | 605,596 | 382 | 0.0631 % | 619 |
| after 10:00 | 6,861,868 | 505 | 0.0074 % | 1,095 |

**71.82 % of the day's unclassified violations arrive before 10:00:00 ET**, in 10.11 % of its gated executions. Per gated execution, the first five minutes run at **74.0 times the post-10:00 rate**. That ratio is the number the reviews' "95x" should have been: 95 compared raw counts in windows of very different sizes, while this compares rates per gated execution, which is what a concentration claim needs.

The per-symbol gate is the test of whether the market-wide gate caused the concentration by checking executions before a symbol had actually opened. In the first five minutes it leaves **905** unclassified violations against the market gate's **905**, so **G = 1.000**. By rule 5.1 that is **not the gate: narrowing the gate to each symbol's own opening cross leaves the open concentration where it was, so it stays unexplained**.

So the open concentration is **not an artefact of the registered gate**, and it stays unexplained. The rule requires the next test to be named rather than left implicit: **a pre-open carry-over priority rule** -- whether orders that rested through the pre-open session are ranked at the opening cross by something other than their arrival time, which would make the engine's arrival-order queue wrong for exactly the first minutes of continuous trading and right afterwards. Testing it needs the cross's own ranking, which this feed does not publish, so it is named as the next test and not run here.

Two facts narrow it further and are reported as found. The gate's own numbers say the per-symbol gate did bite -- it removed 1,942 gated executions from the first five minutes, and 0 locates had to fall back to the market gate for want of an opening cross -- and yet not one unclassified violation moved. Whatever ranks these orders, it is already in force at the symbol's own cross.

The two gates must agree after 10:00:00, because by then every opening cross has printed; that clause tests the gate wiring, not the market. They do: 505 unclassified after 10:00 under the market gate against 505 under the per-symbol gate (0.00 % apart, inside the 1.00 % the rule allows).

### 8.3 The open counter, beside the one it replaces

| counter | unclassified O2 inside it | what it is anchored to |
|---|---|---|
| `post_hoc.open_second` (as registered) | 0 | the symbol's first H 'T' of the day -- anchored to a pre-market event, so 0 by construction |
| `post_hoc.open_cross` (post-hoc, this pass) | 52 | re-anchored to the locate's own opening cross (a 'Q' with cross type 'O'), within 1 s after it |

The old counter is kept exactly as it was measured. Its zero was never evidence of anything: every symbol's H messages arrive hours before S 'Q', so its one-second window cannot overlap the continuous-trading gate at all, and the count it produced was 0 by construction. That is finding C1, and the re-anchored counter is the fix -- reported beside it, not in place of it.

### 8.4 The two halves of the residue, by minute

Section 3 split the residue in two: violations followed by a match message for the same symbol at the identical nanosecond (e3's mechanism, one message before e3's detector can see it) and the rest. Cut by minute, both halves sit at the open: 67.79 % of e3's mechanism arrives before 10:00, 76.33 % of the rest arrives before 10:00.

| window | e3's mechanism (same nanosecond) | the rest |
|---|---|---|
| 09:30-09:35 | 437 | 468 |
| 09:35-10:00 | 205 | 177 |
| after 10:00 | 305 | 200 |
| before 10:00 (total) | 642 | 645 |
| whole day | 947 | 845 |

### 8.5 O2 counted on 'E' alone (finding M2)

e1 is assigned by message type, so a 'C' that printed away from its order's display price is e1 by definition -- which is why e1 absorbs most of the registered O2 count. Counted over the executions e1 cannot claim, O2 is **5,207 violations in 7,501,295 checked 'E' executions (0.0694 %)**, split e3 3,416 and unclassified 1,791.

e1 comes back 0 here, and that is not a finding: e1's detector is a 'C' whose execution price differs from the resting order's display price, and an 'E' carries no price, so the 0 is by construction: the O2 test is not defined for a price-to-comply 'C'. This rate -- not the registered 1.5 % -- is the one to quote as "how often the engine's queue disagreed with an execution it can be checked on". The registered O2 count and its class split stay in section 2 unchanged.

### 8.6 Where the orders came from (finding M5)

Section 3 argued from queue position that the engine's replace rule -- a 'U' re-enters at the back of the level, losing time priority -- is not what produces the residue. That argument is indirect. The direct test is provenance: one bit in each order record, set when a replace creates the order, never hashed, costing nothing (it lives in padding that was already there). Comparing its share in the residue against its base rate:

| quantity | count | denominator | share |
|---|---|---|---|
| B: U-born among all O2-checked executions | 426,732 | 7,633,563 | 5.590 % |
| V: U-born among unclassified O2 violations | 1 | 1,792 | 0.056 % |
| U-born among the skipped front orders | 1 | 1,792 | 0.056 % |

**K = V / B = 0.01**, which rule 5.2 reads as: consistent with the engine's reading, in which a replace loses time priority.

Read plainly: orders born from a replace are **not** over-represented in the residue. Had the engine demoted orders Nasdaq keeps in place, the orders it skipped would be disproportionately replace-born, and they are not. This is the test the earlier readout should have run instead of arguing from queue position, and it was rejected once on a cost argument that was wrong -- the bit sits in padding the record already carried.


