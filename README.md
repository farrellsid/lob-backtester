# lob-backtester

Banks and trading firms run software that keeps a live copy of every buy and sell order resting on
an exchange, so their systems can act on what the market looks like right now. If that copy is
wrong, or falls behind, they end up acting on a market that isn't there. This project builds one of
those copies for Nasdaq in C++ and replays a full trading day of order events through it
(282,229,684 messages on 30 July 2019, with every order followed individually). Then it checks the
result against an independent count the SEC publishes for the same day. Trade counts and share
volume match the SEC's exactly on 2,288 of 5,752 stocks. The engine also runs 2.2 times faster than
a version built from standard-library containers, even with the top of the book read after every
message. Every check and every success threshold was written down before the day was replayed, and
the checks that failed are published next to the ones that passed.

- 282,229,684 real Nasdaq messages rebuilt, one order at a time.
- 2.2x faster than the `std::map` baseline, top-of-book read included.
- 0 unknown order references over the whole day: every cancel, trade and delete named an order the
  book was already holding.

Results page: https://farrellsid.github.io/lob-backtester/ (source: `docs/index.html`).

## In plain English

- **Order book**: the orders an exchange is holding but has not yet matched, grouped by the price
  each one names and ordered by when it arrived. The oldest order at the best price trades first,
  which is why rebuilding it means tracking every order individually rather than a running total.
- **Nasdaq ITCH**: the feed Nasdaq publishes of those order events, with one compact binary message per
  event, for every stock it lists, in the order the matching engine processed them. This project
  uses one full day of it, released by Nasdaq as sample data.
- **SEC MIDAS**: a dataset in which the U.S. Securities and Exchange Commission counts the same
  events, per stock and per day, and publishes the totals. No reference order book exists for the
  day, so this is what makes an outside check possible.

A replay of individual orders is built but kept private until Nasdaq approves publishing it
(asked 2026-07-03; reply pending). Everything here is counts only.

## How it is checked

A C++17 market-by-order book engine replays the full Nasdaq TotalView-ITCH 5.0 day. There are no
book snapshots for this day to compare a rebuild against, so the rebuild is checked in three ways:

1. Oracle. The rebuilt book is tested against the matching engine's own rules (execution-at-touch,
   price-time priority, crossed/locked-book detection, referential integrity). Every violation is
   either sorted into a pre-registered exception class or reported as found.
2. SEC MIDAS reconciliation. Our per-ticker message counts are compared with the per-security
   totals the SEC publishes separately for the same day, exchange and feed. MIDAS sums the same
   Nasdaq feed we decoded, so agreement rules out a decoding or accounting bug on our side. It is
   not an outside observation of the market.
3. Benchmark. This asks whether a hand-built flat-window/open-addressing layout (C-fast) beats a
   `std::map`/`std::unordered_map` baseline (C-base) once a consumer's best-bid/offer read is
   inside the timed loop, and which half of the design the speedup comes from. Two more
   configurations each change one half to isolate it (C-swap changes only the index; `winstd`
   changes only the level container).

A fourth check replays all three layouts in lock-step and compares their state after every
message. It shows that the hand-built layouts are state-equivalent to the `std::map` baseline on
every message of the day. That is agreement between layouts, not evidence that any of them is
right, because all three share this project's dispatch, order arena and level queues by design.
The evidence for correctness is the referential-integrity check (0 unknown references, 0 reference
reuses, 0 over-cancels, 0 level-cache mismatches), plus the execution-at-touch and crossed-book
checks against rules the matching engine itself has to follow.

Full results with every prediction's verdict: [`RESULTS.md`](RESULTS.md). One-page number index:
[`results/summary.md`](results/summary.md). Design rationale: [`docs/DESIGN-DECISIONS.md`](docs/DESIGN-DECISIONS.md).
The pre-registration was frozen before any oracle, benchmark or MIDAS-join run, and whoever reports
against it cannot edit it: [`PREREG.md`](PREREG.md), [`oracle/exceptions.md`](oracle/exceptions.md).

Scope: one day only, and the timing numbers are laptop numbers (I have not submitted the Narval
headline run yet; see `results/summary.md` open items). There is no strategy or market-making
claim. The private single-symbol book replay is built but stays unpublished until Nasdaq gives
written permission, and it never appears in this repo's tracked files.

## Build (WSL / Linux)

Everything builds and runs under WSL Ubuntu (g++ 15, cmake 4, gtest, zlib) or any equivalent
Linux toolchain; there is no Windows-native build path.

```bash
# from WSL (or any Linux box with build-essential, cmake, libgtest-dev, zlib1g-dev):
bash tools/build.sh        # configure + build (tree lives outside the repo, at ~/lob-build/<repo>) + run every test
bash tools/run.sh lob_oracle data/raw/07302019.NASDAQ_ITCH50.gz --limit 2000000   # smoke any app
python3 -m pytest -q analysis                                                     # Python test suite
```

`tools/accept.sh <name>` runs the locked acceptance suite for one component (`itch`, `reader`,
`index`, `book_base`, `book_fast`, `oracle`). Apps: `lob_profile`, `lob_split`, `lob_oracle`,
`lob_bench`, `lob_counts`, `lob_frames`. Every full-day app takes `--limit N` for a bounded smoke
test. A full 282M-message pass is a background compute job, not something to run interactively (the
oracle's full-day pass takes the 10.1 min measured in the results block below).

To regenerate the results page (`docs/index.html`) from `results/*.json` after re-running any
analysis module:

```bash
python3 -m analysis.page build
```

## Data

- **Nasdaq TotalView-ITCH 5.0 sample data**, 30 Jul 2019: `07302019.NASDAQ_ITCH50.gz`
  (3,662,140,094 bytes; 282,229,684 messages), from
  https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/. sha256:
  `c65784c48c28735901ae442dc00e215834218a359bc12a139ab4eec209bc2d4a`
  (also pinned in `data/raw/SHA256SUMS.txt`). Place it at `data/raw/07302019.NASDAQ_ITCH50.gz`.
- **SEC MIDAS**, 2019 Q3: `individual_security_exchange_2019_q3.zip` (contains `jul19.csv`),
  from https://www.sec.gov/data-research/sec-markets-data/market-structure-data-security-exchange
  ("Market Structure: Metrics by Individual Security and Exchange"). sha256:
  `459b877791f1d65412b81732b7cc9ba9772731a27f5a855ef564a4fe9d020bbe` (pinned in
  `data/raw/midas/sha256.txt`). Place the unzipped `jul19.csv` at
  `data/processed/midas/jul19.csv`.
- Attribution: "Nasdaq TotalView-ITCH 5.0 sample data." Outside reference cited throughout:
  U.S. Securities and Exchange Commission, Market Structure: Metrics by Individual Security and
  Exchange, 2019 Q3.
- This repo publishes only counts and aggregates derived from this data: no prices, no book
  states, and no fixtures derived from real data. `data/` is gitignored end-to-end.

## Results

<!-- results:start -->
- Benchmark, WSL2 laptop (development numbers, not the headline): with a best-bid/offer read after every book message, the hand-built layout ran at 343.7 ns/msg and the std::map baseline at 764.8 ns/msg, a 2.22x paired ratio, 95% CI [2.14, 2.31] [run:r136] [run:r135] [run:r141].
- Sampled latency on the same read-inclusive workload: p50 350.1 ns and p99 1089.2 ns, raw. The measured timer overhead is published next to them and never subtracted [run:r160] [run:r159].
- Swapping only the order index recovered 32.6% of that gap in one order and 31.9% in the other (interaction +0.7%, interval containing zero). So on this laptop most of the speedup comes from the level container (layout, pointer chasing and allocator churn together), not the index. The prediction said the opposite and put the index above 50% [run:r146] [run:r147] [run:r148].
- Referential integrity over the whole day: 0 unknown order references, 0 reference reuses, 0 over-cancels in 2,358,032 cancel messages, and 0 level-cache mismatches in 563,815 audits [run:r094] [run:r096] [run:r097] [run:r098].
- The time-priority test can only be decided on a gated execution message, which carries no price for the exception class that would otherwise claim it. On those messages the rebuilt queue disagreed with the exchange 5,207 times in 7,501,295, or 0.0694% (post-hoc) [run:r129] [run:r130] [run:r131].
- Oracle, full day (282,229,684 messages, 3 configurations in lock-step): 1,792 of 115,371 time-priority violations fell outside the 4 pre-registered exception classes [run:r087].
- 947 of those show a registered class's own mechanism one message before its detector can see it. They are reported post-hoc and never merged in [run:r106]. That leaves 845 for which the feed states no price, reported as found [run:r107].
- These violations cluster at the open: 71.82% arrive before 10:00:00 ET, at 74.0 times the post-10:00 rate per gated execution [run:r128]. Narrowing the gate to each symbol's own opening cross moved none of them, so the concentration is still unexplained [run:r127].
- The three book layouts are state-equivalent to the std::map baseline, with 0 disagreements in 553,579,578 per-message state-hash comparisons. That shows the layouts agree with each other, not that any of them is right [run:r100].
- SEC MIDAS reconciliation (5,752 tickers joined): under the best pre-registered mapping, trade count and executed share volume both match the SEC's exactly, to the single share, on the same 2,288 tickers [run:r017] [run:r041].
- On the other 3,464 tickers our trade count is higher than the SEC's, and it is lower on none. That fits MIDAS counting regular-hours activity only; the gated 09:30-16:00 ET pass that would settle it is named but not run [run:r018].
- 99.91% of tickers fail exact match on at least one of the five count fields. Nearly all of that comes from cancellations, where the SEC's own total falls between the two pre-registered readings instead of matching either. It is a difference in definitions, published as found [run:r046].
- One evening around the close (AAPL/AMD, counts only): the busiest second in the 15:50-17:30 ET window is the venue purging resting day orders one second after the close, with 29,023 messages for AAPL at 16:00:01 [run:r050].
- At the read-inclusive rate above, replaying all 232,196 messages the two symbols sent that evening takes 0.0798 s, and the busiest second takes 10.0 ms, about 100x faster than the feed delivered it (a per-second average; bursts inside a second are not measured). WSL2 laptop [run:r121] [run:r166] [run:r167].
- A full-day streaming pass with the oracle's checks took 10.1 min (608 s) over all 282,229,684 messages on the laptop, baseline layout only. The time comes from the run's own timer, not an estimate [run:r134].
<!-- results:end -->

## Repository layout

- `include/lob/*.hpp`: engine headers (decoder, reader, book, oracle, window-seed table).
- `apps/*.cpp`: one executable per file (`lob_profile`, `lob_split`, `lob_oracle`, `lob_bench`,
  `lob_counts`, `lob_frames`).
- `tests/unit/*.cpp`: gtest cases written alongside the code; `tests/acceptance/`, locked
  reference tests the implementations had to satisfy.
- `analysis/`: Python readout generators (`bench`, `oracle_report`, `midas`, `strip`, `page`,
  `report`).
- `results/`: every number, with a machine-readable JSON twin and a markdown readout per check.
- `docs/`: the static results page (`index.html`) and the design-decisions note.
- `narval/`: the HPC benchmark kit I run by hand (not part of the automated build).

## Pre-registration

`PREREG.md` (SHA-256 `ff28063424a8c0ea1068b7c72300d4ad4c5f3934e4109c34b7272a575603d322`) and
`oracle/exceptions.md` (SHA-256 `57011359958c2ae8c565ee0a67030ad46cf2e9453f62e682071f37cd83ac52f3`)
were written before any timed or real-data run, and are kept
exactly as committed. The full development history, with timestamps, is kept privately and is
available on request.

## How this was built

Built with AI coding assistance (Claude). I chose the questions, made the design calls and
checked the results.
