# One evening around the close: message rate, 30 July 2019

Counts only (decision D2): message counts per second by ITCH type and executed share volume, for two symbols, from the same full-day pass the MIDAS reconciliation uses. No prices and no book states appear here or in the CSVs.

The strip covers 15:50-17:30 ET, so it straddles the 16:00 close: the left half is the end of the regular session and the right half is **after the close**. Nothing in this repo records *why* either name was busy that evening -- there is no earnings calendar or press-release timestamp in the data -- so this page makes no claim about what was announced or when. What it shows is the message rate, measured from the feed.

## Numbers

| symbol | messages in window | peak msg/s | peak at (ET) | mean msg/s 15:50-15:55 | mean msg/s 16:30-16:35 | ratio | share of window after 16:00 |
|---|---|---|---|---|---|---|---|
| AAPL | 138,549 | 29,023 | 16:00:01 | 70.4 | 53.6 | 0.76x | 60.0% |
| AMD | 93,647 | 10,641 | 16:00:01 | 63.1 | 11.6 | 0.18x | 52.4% |

The ratio is the mean one-second message rate over 16:30-16:35 divided by the mean over 15:50-15:55 -- the two shaded bands in the PNGs. The peak is a true one-second bucket. Averaging over the busiest 60 consecutive seconds instead gives AAPL 656 msg/s, AMD 303 msg/s, so a per-minute figure understates the worst second by AAPL 44x, AMD 35x -- which is why the engine is sized against the second, not the minute.

## What it shows

- **The busiest second is the close itself, and it is not trading.** AAPL 29,023 msg/s at 16:00:01, 29,019 of them 'D'; AMD 10,641 msg/s at 16:00:01, 10,641 of them 'D'. A 'D' is an order delete, so the spike one second after the closing cross is the venue clearing out the resting day orders that did not participate in it. This is the single most demanding second the engine sees in the window, and it is almost entirely removals from the middle of price-level queues -- which is exactly the operation the book's intrusive order arena was designed around, and a useful sanity check that the design was aimed at the right thing.
- **Both names go nearly silent after the close, then restart abruptly -- at different times, 9 minutes apart.** AAPL at 16:29:52 (1.7 msg/s over the five minutes before it, 53.8 over the five after -- a 32x step); AMD at 16:20:04 (0.9 msg/s over the five minutes before it, 33.4 over the five after -- a 37x step). A 9-minute gap between two Nasdaq-listed names rules out a shared session boundary, which would move both at the same instant. The comparison window, 16:30-16:35, was fixed in a written spec before the counting pass, not in `PREREG.md`; it catches AAPL at its restart and AMD 9 minutes into a burst that is already decaying. What the restart *is* is not recorded anywhere in this repo's data -- there is no news feed, earnings calendar or press-release timestamp here to join against -- so this page reports when it happened and how big it was, and stops there.
- **Half an hour after the close is quieter than ten minutes before it** (AAPL 0.76x, AMD 0.18x). The comparison was 16:30-16:35 against 15:50-15:55, and both ratios come out below 1: the run-up into the closing auction is the densest regular-session traffic of the afternoon, and no post-close activity in this window beats it. Reported as found; both windows were fixed in a written spec before the counting pass ran, which is what makes the ratio a prediction rather than a choice -- though they are not in `PREREG.md`, which registers the oracle, benchmark and MIDAS work only.
- **The evening carries most of the window's traffic, and one fixed window cannot capture both names.** A majority of the messages in the strip arrive after 16:00 (AAPL 60%, AMD 52% of each symbol's total), so the post-close hours are not a rounding error. But the fixed 16:30-16:35 ratio reads 0.76x for AAPL and 0.18x for AMD, and that gap is partly an artefact of *when* each name restarted: at its own restart AMD ran at 33.4 msg/s, versus the 11.6 msg/s the fixed window later measured. The number from the window fixed in advance is reported as the headline anyway, with this caveat next to it, rather than being replaced by a per-symbol window chosen after the fact.

## Why this is here

The engine's throughput headline is a number per second. This strip is what a second of that evening actually looked like on one symbol, in the same units, so the headline can be read against real traffic instead of against a synthetic burst. Any replay-time or headroom figure formed by multiplying these counts by that rate (they are in `results/bench_wsl2_bbo.md` section 9) carries the benchmark's own label -- **WSL2 laptop, shared with other jobs: development numbers, not the headline** -- and is a per-second average: bursts inside a second are not measured here, because the finest bucket these CSVs carry is one second. It is also the counts-only half of decision D2: the single-symbol book replay that would show *prices* stays private under `data/processed/private/` until Nasdaq answers in writing (D3).

## Files

| file | what |
|---|---|
| `results/strip/strip_AAPL.csv` | per-second counts by message type plus executed shares (E + C + P), 15:50:00-17:30:00 ET |
| `results/strip/strip_AMD.csv` | per-second counts by message type plus executed shares (E + C + P), 15:50:00-17:30:00 ET |
| `results/strip/strip_AAPL.png` | the same data as a figure |
| `results/strip/strip_AMD.png` | the same data as a figure |
| `results/strip/strip_summary.json` | the numbers in this page, machine-readable |

Source: Nasdaq TotalView-ITCH 5.0 sample data. Copied verbatim from `data/processed/counts`, written by `apps/lob_counts.cpp` over all 282,229,684 messages of the day.
