# SEC MIDAS reconciliation: Nasdaq, 30 July 2019

Take a number people trust and check it against something independent. The SEC publishes its own per-security, per-exchange message counts (MIDAS); we rebuilt the same day from the Nasdaq TotalView-ITCH 5.0 feed and counted it ourselves. MIDAS is summed from the same direct feed, so this checks **our processing, not the feed** -- which is the only kind of outside answer key this project can get, since no reference book snapshots exist.

- Our side: `data/processed/counts/itch_counts_by_ticker.csv`, from the full-day pass over 282,229,684 messages
- SEC side: `data/processed/midas/jul19.csv`, rows with Date = 2019-07-30 and Exchange = Nasdaq
- Attribution: Nasdaq TotalView-ITCH 5.0 sample data. SEC source: U.S. Securities and Exchange Commission, Market Structure: Metrics by Individual Security and Exchange, 2019 Q3 (`individual_security_exchange_2019_q3.zip`, `jul19.csv`), https://www.sec.gov/data-research/sec-markets-data/market-structure-data-security-exchange
- Every mapping below is pre-registered in `PREREG.md`; none was chosen after seeing the match rates. One extra OddLots row is labelled post-hoc.

## 1. How the two universes line up

|  | tickers |
|---|---|
| MIDAS Nasdaq rows for 2019-07-30 | 5,752 |
| ITCH tickers in our full-day counts | 8,849 |
| **joined on ticker (the denominator below)** | **5,752** |
| MIDAS only | 0 |
| ITCH only | 3,097 |

The join is on the ticker as each side spells it, trimmed and upper-cased, and nothing else: any further normalisation would be a judgement about how two venues spell a share class, so it is reported instead of applied. Dropping every non-alphanumeric character would rescue 0 of the one-side-only tickers.

MIDAS-only sample: none.

ITCH-only sample: AABA, AAT, AAU, AB, ABB, ABDC, ABEOW, ABEV, ABIL, ABR, ABR-A, ABR-B, ABR-C, ABUS, ACAMU.

## 2. Match shares, every pre-registered mapping

`total rel. diff.` is (our total - MIDAS total) / MIDAS total over the joined tickers; positive means we counted more than the SEC did. MIDAS volume columns are thousands of shares with three decimals, i.e. exact share counts divided by 1,000, so they are multiplied back up rather than our counts being rounded down.

### Cancels

| our mapping | tickers matching exactly | total rel. diff. (ours vs MIDAS) | within 1 % per ticker | our total | MIDAS total | tickers over / under |
|---|---|---|---|---|---|---|
| `X + D` | 0.12 % | -10.70 % | 2.68 % | 96,828,343 | 108,430,979 | 2,213 / 3,532 |
| `X + D + U` | 0.00 % | +5.71 % | 1.16 % | 114,625,316 | 108,430,979 | 5,752 / 0 |

### Trades

| our mapping | tickers matching exactly | total rel. diff. (ours vs MIDAS) | within 1 % per ticker | our total | MIDAS total | tickers over / under |
|---|---|---|---|---|---|---|
| `E + C` | 18.36 % | -12.64 % | 19.00 % | 6,302,350 | 7,213,986 | 257 / 4,439 |
| `E + C + P` | 39.78 % | +3.72 % | 58.33 % | 7,482,502 | 7,213,986 | 3,464 / 0 |
| `E + C + P + Q(shares>0)` | 31.21 % | +3.79 % | 48.19 % | 7,487,046 | 7,213,986 | 3,957 / 0 |

### LitTrades

| our mapping | tickers matching exactly | total rel. diff. (ours vs MIDAS) | within 1 % per ticker | our total | MIDAS total | tickers over / under |
|---|---|---|---|---|---|---|
| `E + C` | 42.66 % | +3.31 % | 60.17 % | 6,302,350 | 6,100,441 | 3,298 / 0 |
| `E + C with printable 'Y'` | 50.10 % | +3.20 % | 66.88 % | 6,295,566 | 6,100,441 | 2,870 / 0 |

### Hidden

| our mapping | tickers matching exactly | total rel. diff. (ours vs MIDAS) | within 1 % per ticker | our total | MIDAS total | tickers over / under |
|---|---|---|---|---|---|---|
| `P` | 61.07 % | +5.98 % | 69.51 % | 1,180,152 | 1,113,545 | 2,239 / 0 |

### OddLots

| our mapping | tickers matching exactly | total rel. diff. (ours vs MIDAS) | within 1 % per ticker | our total | MIDAS total | tickers over / under |
|---|---|---|---|---|---|---|
| `E + C, executed shares < 100` | 24.24 % | -10.46 % | 24.76 % | 3,222,057 | 3,598,411 | 389 / 3,969 |
| `E + C + P, executed shares < 100` | 46.58 % | +3.34 % | 63.84 % | 3,718,674 | 3,598,411 | 3,073 / 0 |
| `E + C + P + Q, executed shares < 100` | 42.16 % | +3.36 % | 59.47 % | 3,719,281 | 3,598,411 | 3,327 / 0 |
| `E + C printable, executed shares < 100` (post-hoc) | 24.77 % | -10.50 % | 25.26 % | 3,220,570 | 3,598,411 | 313 / 4,014 |

### OrderVol ('000 shares)

| our mapping | tickers matching exactly | total rel. diff. (ours vs MIDAS) | within 1 % per ticker | our total | MIDAS total | tickers over / under |
|---|---|---|---|---|---|---|
| `shares of A + F` | 0.00 % | -6.25 % | 3.44 % | 33,888,965,040 | 36,148,244,932 | 2,609 / 3,143 |
| `shares of A + F + U new shares` | 0.00 % | +11.30 % | 0.96 % | 40,234,446,499 | 36,148,244,932 | 5,752 / 0 |

### TradeVol ('000 shares)

| our mapping | tickers matching exactly | total rel. diff. (ours vs MIDAS) | within 1 % per ticker | our total | MIDAS total | tickers over / under |
|---|---|---|---|---|---|---|
| `executed shares of E + C` | 17.42 % | -11.41 % | 19.35 % | 708,363,727 | 799,619,898 | 352 / 4,398 |
| `executed shares of E + C + P` | 39.78 % | +5.54 % | 58.64 % | 843,949,367 | 799,619,898 | 3,464 / 0 |
| `executed shares of E + C + P + Q` | 31.21 % | +17.79 % | 42.47 % | 941,887,285 | 799,619,898 | 3,957 / 0 |

## 3. What the best mappings say about MIDAS's definitions

**Cancels: neither pre-registered reading is right.** The README says "all cancel messages, either full or partial" and does not say whether a replace counts. `X + D` gives 0.12 % exact, -10.70 % on the total; `X + D + U` gives 0.00 % exact, +5.71 % on the total. MIDAS's total sits **between** the two: our `X + D` is 10.70 % below it and our `X + D + U` is 5.71 % above it, and under `X + D + U` our count exceeds MIDAS's for all 5,752 tickers with none under. So MIDAS counts *some but not all* ITCH replace ('U') messages as cancels: the implied fraction is 65.2 % of them (post-hoc, derived -- it is read off the two pre-registered totals, not measured). That is the single largest unexplained item in this reconciliation, and it is published as found. 65.2 % is a *lower* bound on that fraction: if MIDAS additionally drops out-of-hours messages (see the last paragraph of this section), the same total is reached by counting a larger share of a smaller regular-session replace population -- 87.9 % of them if out-of-hours activity is the 3.6 % of our count that the Trades field implies. So the defensible statement is 'most, but not demonstrably all, replaces', not a single number.

**Trades.** "Count of all trade messages" leaves open whether non-displayable prints count. `E + C` gives 18.36 % exact, -12.64 % on the total; `E + C + P` gives 39.78 % exact, +3.72 % on the total; `E + C + P + Q(shares>0)` gives 31.21 % exact, +3.79 % on the total. The best mapping is `E + C + P`, which says MIDAS's Trades includes non-displayable ('P') prints alongside displayed executions. The widest and narrowest of the three readings differ by +18.80 % in total message count, so the choice between them is not a rounding question. Adding the cross prints on top costs accuracy (31.21 % exact vs 39.78 %), which says the opening and closing crosses are not in MIDAS's trade count. Under `E + C + P` our count is at or above MIDAS's for **every one of the 5,752 joined tickers** (0 under), so on this field MIDAS counts a strict subset of what we count.

**LitTrades.** `E + C` gives 42.66 % exact, +3.31 % on the total; printable-only `E + C(printable 'Y')` gives 50.10 % exact, +3.20 % on the total. The best mapping is `E + C with printable 'Y'`, so MIDAS's lit count honours the C message's printable flag -- though the flag moves only a few thousand messages across 5,752 tickers, so it buys accuracy on the names it touches rather than on the total. Note also an identity inside MIDAS's own columns: Trades - LitTrades = 1,113,545 against a Hidden total of 1,113,545 -- exactly equal, which confirms nothing: the MIDAS README defines LitTrades as Trades - Hidden, so the identity holds by definition whatever the feed did. What it does tell a reader of the file is that MIDAS's Trades includes the hidden prints by definition, which is why `E + C + P` rather than `E + C` is the message set to read it as.

**Hidden.** MIDAS counts "trades against hidden orders from exchanges that report them"; on Nasdaq that is the non-displayable trade message 'P'. Mapping Hidden to `P` gives 61.07 % exact, +5.98 % on the total -- the highest exact-match share of any field. Here too our count is at or above MIDAS's for all 5,752 tickers, never below.

**OddLots.** Under 100 executed shares, against each Trades mapping: `E + C` 24.24 % exact, -10.46 % on the total; `E + C + P` 46.58 % exact, +3.34 % on the total; `E + C + P + Q` 42.16 % exact, +3.36 % on the total. Best: `E + C + P, executed shares < 100`, the same trade set the Trades column points at, which is what a consistently built pair of columns should do. The printable-only odd-lot variant (post-hoc) is clearly worse, so MIDAS's odd-lot count does not drop non-printable executions.

**OrderVol.** `shares of A + F` gives 0.00 % exact, -6.25 % on the total; adding the new shares of a replace gives 0.00 % exact, +11.30 % on the total. This straddles zero the same way Cancels does, and the implied fraction of replaced shares MIDAS counts as newly entered volume is 35.6 % (post-hoc, derived) -- against 65.2 % of replace *messages* on the Cancels side. A replace that MIDAS treats as a cancel should also be the one whose new shares it treats as new volume, so the two fractions disagreeing (by message count vs by share count) is consistent with the counted replaces being the smaller ones -- i.e. size reductions rather than price moves. That is a conjecture this day's counts cannot settle; the test is in the follow-up list below. No ticker matches OrderVol exactly under either mapping, which is expected: an exact match would need every one of tens of millions of shares to agree.

**TradeVol.** Executed shares of `E + C` give 17.42 % exact, -11.41 % on the total; `E + C + P` 39.78 % exact, +5.54 % on the total; `E + C + P + Q` 31.21 % exact, +17.79 % on the total. Best: `executed shares of E + C + P`, consistent with the Trades column: the count and the volume pick the same message set, which is the check that each reading is not just curve-fitted to one column. Trades and TradeVol under `E + C + P` both match on 39.78 % of tickers, and on exactly the same 2,288 tickers: where our message count for a name is right, its share volume is right too, down to the single share. The two are not independent of each other -- they are a count and a sum over one message set, so a wrong message set would move both -- which is exactly why they agreeing per ticker is worth stating: it says the *share quantity* decoded out of each of those messages is right, which the count alone cannot say. Mismatched share decoding would break the volume on tickers whose count is right.

**Why are we 3-6 % above MIDAS on every trade field, and never below?** The leading conjecture is that MIDAS counts regular-session activity only, while our pass counts the whole file (pre-market through 20:00 ET). The only out-of-hours evidence inside this repo is the evening strip window (15:50-17:30 ET) for two symbols. AAPL: 17,000 of its 76,474 day-long E+C+P messages land after 16:00 (22.23 %), while our full-day count exceeds MIDAS's Trades by +39.22 %; AMD: 14,026 of its 54,868 day-long E+C+P messages land after 16:00 (25.56 %), while our full-day count exceeds MIDAS's Trades by +57.84 %. Two things line up. First, the direction and shape: our count is at or above MIDAS's for every one of the 5,752 tickers under `E + C + P`, which is what a time filter does and what a wrong message set does not. Second, the magnitudes: market-wide the excess is +3.72 %, while for these two names it is an order larger -- which is what you would expect, since out-of-hours trading concentrates in a handful of liquid names. These two were chosen in the plan (decisions D2) as the evening strip symbols; nothing in this repo records what happened to either of them that evening, so no claim is made about it. Removing only the 16:00-17:30 messages the strip can see already accounts for 79 % of AAPL's gap, 70 % of AMD's gap, with the pre-market not covered at all. This is sizing, not proof. The clean test is a counts pass gated to 09:30:00-16:00:00; it is not run here because D2 caps this analysis at 3 h and PREREG requires the unexplained share to be published as found rather than chased.

## 4. The unexplained share

Published as found: decision D2 caps this reconciliation at 3 h of analysis and says the unexplained share is published as is, so no mapping was tuned, no ticker was dropped and no tolerance was introduced to make a column pass.

| field | best pre-registered mapping | unexplained share (exact match) | tickers | within 1 % per ticker |
|---|---|---|---|---|
| Cancels | `xd` | 99.88 % | 5,745 | 2.68 % |
| Trades | `ecp` | 60.22 % | 3,464 | 58.33 % |
| LitTrades | `ec_printable` | 49.90 % | 2,870 | 66.88 % |
| Hidden | `p` | 38.93 % | 2,239 | 69.51 % |
| OddLots | `ecp` | 53.42 % | 3,073 | 63.84 % |

Across all 5 count fields at once, 5 of 5,752 joined tickers match MIDAS exactly on every one of them, so the headline unexplained share is **99.91 %** of tickers failing at least one count field. That headline is driven by Cancels (99.88 % unexplained on its own, because MIDAS's figure falls between the two pre-registered readings rather than matching either). Whether that is a definitional difference or a counting error on our side is **not yet established**: the counts pass gated to 09:30:00-16:00:00 ET named below is the test that would separate the two, and it has not been run. The other fields land between 39.78 % and 61.07 % exact, and between 58.33 % and 69.51 % within 1 % per ticker.

## 5. What would settle the rest

In order of how much of the gap they would explain, none of them run here (D2's 3 h cap):

1. **A counts pass gated to 09:30:00-16:00:00 ET.** Tests whether MIDAS counts regular hours only, which is the leading explanation for our being 3-6 % above MIDAS on every trade field with no ticker below it. One flag on `lob_counts` and one re-run.
2. **Split the replace ('U') count by whether the new share count is lower than the old.** Tests whether MIDAS counts a size-reducing replace as a partial cancel and a price-moving one as something else, which is what the Cancels and OrderVol straddles point at. Needs a book lookup our counts pass already does for executions.
3. **Ticker-universe diff.** MIDAS's 5,752 Nasdaq tickers are a subset of our 8,849 ITCH symbols, with none on the MIDAS side only. MIDAS's per-security file covers only Stock and ETF rows (3,646 + 2,106 on this day), so the 3,097 ITCH-only symbols are outside that universe (preferreds, warrants, units, rights and others); they are not classified here. This affects coverage, not the match rates, since the denominator is the join.

## 6. Limits

- MIDAS sums the same Nasdaq direct feed, so an agreement is a check on our decoding and accounting, not an independent observation of the market. It can still fail, which is why it is worth doing: a decoding or accounting bug on our side has nowhere to hide.
- The MIDAS README defines each field in one sentence and does not enumerate ITCH message types, so each mapping is a reading of that sentence. That is why all of them are reported rather than the best one, and why they were enumerated in `PREREG.md` before the join was run.
- An exact-match share is a harsh metric for a field whose definition is ambiguous by one message type: a single disputed message makes a ticker fail. The total relative difference and the within-1 % column are reported next to it for that reason.
- Per-ticker numbers are in `results/midas_per_ticker.csv`. They are counts, which the publishing rule allows; no price or book state appears here or there.

Rows counted in `jul19.csv`: 1,420,507; exchanges present: Amex, Arca, Bats-Y, Bats-Z, Boston, CHX, Edge-A, Edge-X, IEX, NSX, NYSE, Nasdaq, Phlx.
