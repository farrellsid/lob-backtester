"""SEC MIDAS reconciliation (decision D2, PREREG.md "SEC MIDAS reconciliation").

    python3 -m analysis.midas

Takes the SEC's own per-security, per-exchange counts for Nasdaq on 2019-07-30 and checks them
against the counts our engine derived from the Nasdaq TotalView-ITCH 5.0 feed for the same day.
MIDAS reads the same direct feed (`plans/midas-definitions.md`), so this checks our processing,
not the feed -- which is exactly the point: it is the only outside answer key the project has.

Steps:
  1. extract `jul19.csv` (and `README.txt`) from `data/raw/midas/...zip` to `data/processed/midas/`;
  2. keep Date 2019-07-30, Exchange Nasdaq;
  3. join on ticker with `data/processed/counts/itch_counts_by_ticker.csv` (the full-day lob_counts pass);
  4. for EVERY pre-registered mapping, report the share of tickers that match exactly and the
     total relative difference. No mapping is chosen after seeing the match rates: they are all
     enumerated in PREREG.md and all reported here.

Outputs: `results/midas_reconcile.md`, `results/midas_reconcile.json`,
`results/midas_per_ticker.csv` (per-ticker counts; publishable, they are counts).
Numbers are logged to results/experiments.csv by the caller with tools/log_run.py.
"""
from __future__ import annotations

import argparse
import sys
import zipfile
from decimal import Decimal, InvalidOperation
from pathlib import Path

import pandas as pd

from analysis.common import ATTRIBUTION, MIDAS_CITATION, md_table, pct, signed_pct, write_json

ZIP_PATH = Path("data/raw/midas/individual_security_exchange_2019_q3.zip")
MEMBER = "jul19.csv"
EXTRA_MEMBERS = ("README.txt",)
MIDAS_DIR = Path("data/processed/midas")
COUNTS_CSV = Path("data/processed/counts/itch_counts_by_ticker.csv")
DAY = "2019-07-30"          # how this repo writes the day
DAY_KEY = "20190730"        # how jul19.csv writes it (checked 2026-07-03)
EXCHANGE = "Nasdaq"
CHUNK = 500_000

# Every mapping below is transcribed from PREREG.md's "SEC MIDAS reconciliation" section.
# (field, mapping key, MIDAS column, our expression, human description, kind, pre-registered?)
MAPPINGS = [
    ("cancels", "xd", "Cancels", lambda d: d["msgs_X"] + d["msgs_D"], "X + D", "count", True),
    ("cancels", "xdu", "Cancels", lambda d: d["msgs_X"] + d["msgs_D"] + d["msgs_U"],
     "X + D + U", "count", True),
    ("trades", "ec", "Trades", lambda d: d["msgs_E"] + d["msgs_C"], "E + C", "count", True),
    ("trades", "ecp", "Trades", lambda d: d["msgs_E"] + d["msgs_C"] + d["msgs_P"],
     "E + C + P", "count", True),
    ("trades", "ecpq", "Trades",
     lambda d: d["msgs_E"] + d["msgs_C"] + d["msgs_P"] + d["msgs_Q_shares_gt0"],
     "E + C + P + Q(shares>0)", "count", True),
    ("littrades", "ec", "LitTrades", lambda d: d["msgs_E"] + d["msgs_C"], "E + C", "count", True),
    ("littrades", "ec_printable", "LitTrades", lambda d: d["msgs_E"] + d["msgs_C_printable"],
     "E + C with printable 'Y'", "count", True),
    ("hidden", "p", "Hidden", lambda d: d["msgs_P"], "P", "count", True),
    ("oddlots", "ec", "OddLots", lambda d: d["oddlot_EC"],
     "E + C, executed shares < 100", "count", True),
    ("oddlots", "ecp", "OddLots", lambda d: d["oddlot_ECP"],
     "E + C + P, executed shares < 100", "count", True),
    ("oddlots", "ecpq", "OddLots", lambda d: d["oddlot_ECPQ"],
     "E + C + P + Q, executed shares < 100", "count", True),
    # Not in PREREG's OddLots list (which says "trades (each mapping above)", i.e. the three
    # Trades mappings). Reported as post-hoc because the column exists and LitTrades has a
    # printable-only variant: it costs nothing and is labelled so it cannot be read as pre-registered.
    ("oddlots", "ec_printable", "OddLots", lambda d: d["oddlot_EC_printable"],
     "E + C printable, executed shares < 100", "count", False),
    ("ordervol", "af", "OrderVol", lambda d: d["shares_AF"], "shares of A + F", "volume", True),
    ("ordervol", "afu", "OrderVol", lambda d: d["shares_AF"] + d["shares_U_new"],
     "shares of A + F + U new shares", "volume", True),
    ("tradevol", "ec", "TradeVol", lambda d: d["exec_shares_EC"],
     "executed shares of E + C", "volume", True),
    ("tradevol", "ecp", "TradeVol", lambda d: d["exec_shares_ECP"],
     "executed shares of E + C + P", "volume", True),
    ("tradevol", "ecpq", "TradeVol", lambda d: d["exec_shares_ECPQ"],
     "executed shares of E + C + P + Q", "volume", True),
]

FIELD_TITLE = {
    "cancels": "Cancels", "trades": "Trades", "littrades": "LitTrades", "hidden": "Hidden",
    "oddlots": "OddLots", "ordervol": "OrderVol ('000 shares)", "tradevol": "TradeVol ('000 shares)",
}
# The four count fields the "unexplained share" headline is taken over. Volumes are excluded
# because a single share of rounding slack would make an exact-match share meaningless as a
# headline; they get their own rows in the tables.
COUNT_FIELDS = ["cancels", "trades", "littrades", "hidden", "oddlots"]


# ---------------------------------------------------------------- pure helpers (unit-tested)

def normalise_ticker(t: str) -> str:
    """Join key: trimmed and upper-cased, nothing else. Any further normalisation would be a
    judgement about how two venues spell a share class, so it is reported, never applied."""
    return str(t).strip().upper()


def normalise_date(s: str) -> str:
    """Date join key: digits only, so '20190730', '2019-07-30' and '2019/07/30' all agree.
    jul19.csv writes YYYYMMDD; this repo writes YYYY-MM-DD."""
    return "".join(ch for ch in str(s) if ch.isdigit())


def loose_ticker(t: str) -> str:
    """Diagnostic only: drop every non-alphanumeric character (ITCH writes share classes with a
    space, 'BRK B'; other vendors write 'BRK.B' or 'BRKB')."""
    return "".join(ch for ch in normalise_ticker(t) if ch.isalnum())


def volume_to_shares(value: str) -> int | None:
    """MIDAS volume columns are thousands of shares with three decimals, i.e. an exact share
    count divided by 1,000. Multiply back rather than rounding our own counts down to thousands:
    rounding ours would throw away three digits of resolution and manufacture exact matches."""
    try:
        d = Decimal(str(value).strip()) * 1000
    except (InvalidOperation, ValueError):
        return None
    return int(d.to_integral_value(rounding="ROUND_HALF_UP"))


def exact_share(ours: pd.Series, theirs: pd.Series) -> float | None:
    """Share of tickers where our count equals MIDAS's exactly."""
    n = len(ours)
    if n == 0:
        return None
    return float((ours.to_numpy() == theirs.to_numpy()).sum()) / n


def total_rel_diff(ours: pd.Series, theirs: pd.Series) -> float | None:
    """(sum ours - sum MIDAS) / sum MIDAS over the joined tickers. Signed: positive means we
    counted more than the SEC did."""
    denom = float(theirs.sum())
    if denom == 0:
        return None
    return (float(ours.sum()) - denom) / denom


def within_share(ours: pd.Series, theirs: pd.Series, tol: float) -> float | None:
    """Share of tickers whose per-ticker relative difference is within `tol` (MIDAS = 0 counts
    as within only when ours is 0 too)."""
    n = len(ours)
    if n == 0:
        return None
    o = ours.to_numpy(dtype="float64")
    t = theirs.to_numpy(dtype="float64")
    ok = ((t != 0) & (abs(o - t) <= tol * abs(t))) | ((t == 0) & (o == 0))
    return float(ok.sum()) / n


def find_col(cols, name: str) -> str:
    """Resolve a MIDAS column by its base name, tolerating the "('000)" volume suffix.
    Exact match wins, so 'Trades' never resolves to 'TradesForHidden'."""
    if name in cols:
        return name
    hits = [c for c in cols if c.split("(")[0].strip() == name]
    if len(hits) != 1:
        raise KeyError(f"cannot resolve MIDAS column {name!r} among {list(cols)}")
    return hits[0]


# ---------------------------------------------------------------- loading

def extract_member(zip_path: Path, member: str, outdir: Path, required: bool = True) -> Path | None:
    """Extract one member by basename into `outdir`. Skips the work if it is already there."""
    dest = outdir / member
    if dest.exists() and dest.stat().st_size > 0:
        return dest
    outdir.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path) as z:
        names = [n for n in z.namelist() if Path(n).name.lower() == member.lower()]
        if not names:
            if required:
                raise FileNotFoundError(f"{member} not in {zip_path} (members: {z.namelist()})")
            return None
        with z.open(names[0]) as src, open(dest, "wb") as fh:
            while True:
                buf = src.read(1 << 20)
                if not buf:
                    break
                fh.write(buf)
    return dest


def load_midas_day(csv_path: Path) -> tuple[pd.DataFrame, dict]:
    """Stream `jul19.csv` and keep only the Date/Exchange rows this reconciliation is about."""
    keep, total_rows, dates_seen, exch_seen = [], 0, set(), set()
    for chunk in pd.read_csv(csv_path, dtype=str, chunksize=CHUNK, keep_default_na=False):
        total_rows += len(chunk)
        chunk.columns = [c.strip() for c in chunk.columns]
        date = chunk["Date"].map(normalise_date)
        exch = chunk["Exchange"].str.strip()
        if len(dates_seen) < 40:
            dates_seen.update(date.unique().tolist())
        exch_seen.update(exch.unique().tolist())
        keep.append(chunk[(date == DAY_KEY) & (exch == EXCHANGE)])
    df = pd.concat(keep, ignore_index=True) if keep else pd.DataFrame()
    diag = {"csv_rows_total": total_rows, "dates_sample": sorted(dates_seen)[:40],
            "exchanges": sorted(exch_seen)}
    return df, diag


# ---------------------------------------------------------------- reconciliation

def build_joined(midas: pd.DataFrame, ours: pd.DataFrame) -> tuple[pd.DataFrame, dict]:
    """Inner-join MIDAS's Nasdaq rows and our per-ticker counts on the ticker, and count what
    fell off each side."""
    midas = midas.copy()
    midas["ticker"] = midas["Ticker"].map(normalise_ticker)
    ours = ours.copy()
    ours["ticker"] = ours["symbol"].map(normalise_ticker)

    dup_midas = int(midas["ticker"].duplicated().sum())
    dup_ours = int(ours["ticker"].duplicated().sum())

    num_cols = [c for c in ours.columns if c not in ("locate", "symbol", "ticker")]
    for c in num_cols:
        ours[c] = pd.to_numeric(ours[c], errors="raise").astype("int64")
    ours_g = ours.groupby("ticker", as_index=False)[num_cols].sum()

    midas_cols = {}
    for field, _key, col, _fn, _desc, kind, _prereg in MAPPINGS:
        resolved = find_col(midas.columns, col)
        if resolved in midas_cols:
            continue
        if kind == "volume":
            midas[f"midas_{field}"] = midas[resolved].map(volume_to_shares).astype("Int64")
        else:
            midas[f"midas_{field}"] = pd.to_numeric(midas[resolved], errors="coerce").astype("Int64")
        midas_cols[resolved] = f"midas_{field}"
    keep = ["ticker"] + sorted(set(midas_cols.values()))
    blank_cells = int(midas[keep[1:]].isna().to_numpy().sum())
    midas = midas[keep].fillna(0)
    midas_g = midas.groupby("ticker", as_index=False).sum()
    for c in keep[1:]:
        midas_g[c] = midas_g[c].astype("int64")

    joined = midas_g.merge(ours_g, on="ticker", how="inner")
    only_midas = sorted(set(midas_g["ticker"]) - set(ours_g["ticker"]))
    only_ours = sorted(set(ours_g["ticker"]) - set(midas_g["ticker"]))

    # Diagnostic: would a looser spelling rule rescue any of them? Reported, not applied.
    loose_m = {loose_ticker(t): t for t in only_midas}
    loose_o = {loose_ticker(t): t for t in only_ours}
    rescuable = sorted(set(loose_m) & set(loose_o))

    coverage = {
        "midas_nasdaq_tickers": int(len(midas_g)),
        "itch_tickers": int(len(ours_g)),
        "joined_tickers": int(len(joined)),
        "midas_only_tickers": len(only_midas),
        "itch_only_tickers": len(only_ours),
        "midas_only_sample": only_midas[:25],
        "itch_only_sample": only_ours[:25],
        "duplicate_ticker_rows_midas": dup_midas,
        "duplicate_ticker_rows_itch": dup_ours,
        "blank_or_unparsable_midas_cells": blank_cells,
        "loose_match_rescuable": len(rescuable),
        "loose_match_rescuable_sample": [f"{loose_m[k]} ~ {loose_o[k]}" for k in rescuable[:25]],
    }
    return joined, coverage


def reconcile(joined: pd.DataFrame) -> list[dict]:
    """One result record per pre-registered mapping."""
    out = []
    for field, key, col, fn, desc, kind, prereg in MAPPINGS:
        theirs = joined[f"midas_{field}"].astype("int64")
        ours = fn(joined).astype("int64")
        out.append({
            "field": field, "mapping": key, "midas_column": col, "ours": desc, "kind": kind,
            "pre_registered": prereg,
            "n_tickers": int(len(joined)),
            "exact_share": exact_share(ours, theirs),
            "rel_diff": total_rel_diff(ours, theirs),
            "within_1pct_share": within_share(ours, theirs, 0.01),
            "within_0_1pct_share": within_share(ours, theirs, 0.001),
            "sum_ours": int(ours.sum()), "sum_midas": int(theirs.sum()),
            "ours_over_midas_tickers": int((ours.to_numpy() > theirs.to_numpy()).sum()),
            "ours_under_midas_tickers": int((ours.to_numpy() < theirs.to_numpy()).sum()),
        })
    return out


def best_per_field(records: list[dict], pre_registered_only: bool = True) -> dict[str, dict]:
    """The mapping with the highest exact-match share per field (ties broken by the smaller
    absolute total relative difference). The winner is a *reported* outcome, never a choice:
    every mapping's numbers are published side by side."""
    best: dict[str, dict] = {}
    for r in records:
        if pre_registered_only and not r["pre_registered"]:
            continue
        cur = best.get(r["field"])
        rank = (r["exact_share"] or 0.0, -abs(r["rel_diff"] if r["rel_diff"] is not None else 9e9))
        if cur is None or rank > (cur["exact_share"] or 0.0,
                                 -abs(cur["rel_diff"] if cur["rel_diff"] is not None else 9e9)):
            best[r["field"]] = r
    return best


def unexplained(joined: pd.DataFrame, best: dict[str, dict]) -> dict:
    """The unexplained share, published as found (D2's 3 h cap means it is not chased further).

    Per field: the share of joined tickers that the field's best pre-registered mapping does not
    match exactly. Headline: the share of joined tickers that fail on at least one of the count
    fields under its own best mapping."""
    per_field, all_ok = {}, None
    for field in COUNT_FIELDS:
        r = best.get(field)
        if r is None:
            continue
        fn = next(m[3] for m in MAPPINGS if m[0] == field and m[1] == r["mapping"])
        ok = fn(joined).astype("int64").to_numpy() == joined[f"midas_{field}"].astype("int64").to_numpy()
        per_field[field] = {"mapping": r["mapping"], "unexplained_share": 1.0 - float(ok.sum()) / len(ok),
                            "unexplained_tickers": int(len(ok) - ok.sum())}
        all_ok = ok if all_ok is None else (all_ok & ok)
    n = int(len(joined))
    return {
        "definition": ("share of joined tickers whose count differs from MIDAS under that field's "
                       "best pre-registered mapping; the headline is the share failing on at "
                       "least one of " + ", ".join(FIELD_TITLE[f] for f in per_field)),
        "per_field": per_field,
        "all_count_fields_exact_tickers": int(all_ok.sum()) if all_ok is not None else 0,
        "unexplained_share_any_count_field": (1.0 - float(all_ok.sum()) / n) if all_ok is not None else None,
        "n_tickers": n,
    }


# ---------------------------------------------------------------- reporting

def post_close_probe(joined: pd.DataFrame, counts_dir: Path,
                     symbols=("AAPL", "AMD")) -> dict:
    """Quantify, from repo data only, how much trade activity the strip window sees after the
    16:00 close. Used to size (not to prove) the 'MIDAS counts regular hours only' conjecture."""
    out = {"window": "15:50:00-17:30:00 ET (the earnings strip; no pre-market coverage)",
           "symbols": []}
    idx = joined.set_index("ticker")
    for sym in symbols:
        path = counts_dir / f"strip_{sym}.csv"
        if not path.exists() or sym not in idx.index:
            continue
        st = pd.read_csv(path)
        after = st[st["ts_ns"] >= 16 * 3600 * 1_000_000_000]
        msgs_after = int((after["msgs_E"] + after["msgs_C"] + after["msgs_P"]).sum())
        row = idx.loc[sym]
        day_ecp = int(row["msgs_E"] + row["msgs_C"] + row["msgs_P"])
        midas_trades = int(row["midas_trades"])
        out["symbols"].append({
            "symbol": sym,
            "msgs_after_1600": msgs_after,
            "msgs_day_ecp": day_ecp,
            "share_after_1600": (msgs_after / day_ecp) if day_ecp else None,
            "midas_trades": midas_trades,
            "excess_vs_midas": ((day_ecp - midas_trades) / midas_trades) if midas_trades else None,
            # How much of this ticker's gap to MIDAS the post-close messages alone account for.
            "gap_closed_by_post_close": (msgs_after / (day_ecp - midas_trades)
                                         if day_ecp > midas_trades else None),
        })
    return out


def straddle(lo: dict, hi: dict) -> bool:
    """True when MIDAS's total sits between a narrow and a wide reading of the same field, i.e.
    the narrow one undercounts and the wide one overcounts. Then neither pre-registered reading
    is right and the interesting number is the implied fraction of the disputed messages."""
    return (lo["rel_diff"] is not None and hi["rel_diff"] is not None
            and lo["rel_diff"] < 0 < hi["rel_diff"])


def implied_fraction(lo: dict, hi: dict) -> float | None:
    """Of the messages the wide reading adds and the narrow one omits, the fraction MIDAS counts:
    (MIDAS - narrow) / (wide - narrow)."""
    span = hi["sum_ours"] - lo["sum_ours"]
    if span <= 0:
        return None
    return (lo["sum_midas"] - lo["sum_ours"]) / span


def match_mask(joined: pd.DataFrame, field: str, key: str):
    """Per-ticker boolean: does our count under this mapping equal MIDAS's for that ticker?"""
    fn = next(m[3] for m in MAPPINGS if m[0] == field and m[1] == key)
    return fn(joined).astype("int64").to_numpy() == joined[f"midas_{field}"].astype("int64").to_numpy()


def agreement(joined: pd.DataFrame, a: tuple[str, str], b: tuple[str, str]) -> dict:
    """Do two mappings match MIDAS on the *same* tickers, or merely on the same number of them?
    Equal exact-match shares are not evidence of the same set, so this is computed, not assumed."""
    ma, mb = match_mask(joined, *a), match_mask(joined, *b)
    return {"a": "_".join(a), "b": "_".join(b),
            "both": int((ma & mb).sum()), "a_only": int((ma & ~mb).sum()),
            "b_only": int((mb & ~ma).sum()), "identical": bool((ma == mb).all())}


def reading(records: list[dict], best: dict[str, dict], probe: dict | None,
            joined: pd.DataFrame) -> list[str]:
    """What the best mappings say about MIDAS's definitions, stated from the numbers."""
    by = {(r["field"], r["mapping"]): r for r in records}
    lines = []

    def s(field, key):
        r = by[(field, key)]
        return f"{pct(r['exact_share'])} exact, {signed_pct(r['rel_diff'])} on the total"

    def subset_note(field, brief=False):
        r = best[field]
        if r["ours_under_midas_tickers"] != 0:
            return ""
        if brief:
            return (f" Here too our count is at or above MIDAS's for all {r['n_tickers']:,} "
                    "tickers, never below.")
        return (f" Under `{r['ours']}` our count is at or above MIDAS's for **every one of the "
                f"{r['n_tickers']:,} joined tickers** (0 under), so on this field MIDAS counts a "
                f"strict subset of what we count.")

    xd, xdu = by[("cancels", "xd")], by[("cancels", "xdu")]
    frac = implied_fraction(xd, xdu)
    # If MIDAS also drops out-of-hours messages, the same Cancels total is reached from a smaller
    # regular-session population, so the implied replace fraction rises. Size that with the
    # out-of-hours share the best Trades mapping implies (ours is a superset of MIDAS there).
    rd = by[("trades", "ecp")]["rel_diff"]
    oohs = rd / (1.0 + rd) if rd and rd > 0 else 0.0
    denom_adj = (1.0 - oohs) * (xdu["sum_ours"] - xd["sum_ours"])
    frac_adj = ((xd["sum_midas"] - (1.0 - oohs) * xd["sum_ours"]) / denom_adj
                if denom_adj > 0 else None)
    lines.append(
        "**Cancels: neither pre-registered reading is right.** The README says \"all cancel "
        "messages, either full or partial\" and does not say whether a replace counts. "
        f"`X + D` gives {s('cancels','xd')}; `X + D + U` gives {s('cancels','xdu')}. "
        + (f"MIDAS's total sits **between** the two: our `X + D` is {pct(-xd['rel_diff'])} below "
           f"it and our `X + D + U` is {pct(xdu['rel_diff'])} above it, and under `X + D + U` "
           f"our count exceeds MIDAS's for all {xdu['n_tickers']:,} tickers with none under. So "
           f"MIDAS counts *some but not all* ITCH replace ('U') messages as cancels: the implied "
           f"fraction is {pct(frac, 1)} of them (post-hoc, derived -- it is read off the two "
           f"pre-registered totals, not measured). That is the single largest unexplained item in "
           f"this reconciliation, and it is published as found. {pct(frac, 1)} is a *lower* bound "
           f"on that fraction: if MIDAS additionally drops out-of-hours messages (see the last "
           f"paragraph of this section), the same total is reached by counting a larger share of a "
           f"smaller regular-session replace population -- "
           f"{pct(frac_adj, 1)} of them if out-of-hours activity is the "
           f"{pct(oohs, 1)} of our count that the Trades field implies. So the defensible "
           f"statement is 'most, but not demonstrably all, replaces', not a single number."
           if straddle(xd, xdu) else
           f"The closer reading is `{best['cancels']['ours']}`."))

    tr = [by[("trades", k)] for k in ("ec", "ecp", "ecpq")]
    win = best["trades"]
    lines.append(
        "**Trades.** \"Count of all trade messages\" leaves open whether non-displayable prints "
        f"count. `E + C` gives {s('trades','ec')}; `E + C + P` gives {s('trades','ecp')}; "
        f"`E + C + P + Q(shares>0)` gives {s('trades','ecpq')}. The best mapping is "
        f"`{win['ours']}`, which says MIDAS's Trades "
        + {"ec": "counts displayed executions only, leaving hidden (P) prints to its own Hidden column.",
           "ecp": "includes non-displayable ('P') prints alongside displayed executions.",
           "ecpq": "includes non-displayable ('P') prints and the opening/closing cross ('Q') prints."
           }[win["mapping"]]
        + " The widest and narrowest of the three readings differ by "
        + signed_pct((tr[2]["sum_ours"] - tr[0]["sum_ours"]) / tr[0]["sum_ours"]
                     if tr[0]["sum_ours"] else None)
        + " in total message count, so the choice between them is not a rounding question."
        + f" Adding the cross prints on top costs accuracy ({pct(tr[2]['exact_share'])} exact vs "
          f"{pct(tr[1]['exact_share'])}), which says the opening and closing crosses are not in "
          "MIDAS's trade count."
        + subset_note("trades"))

    lines.append(
        f"**LitTrades.** `E + C` gives {s('littrades','ec')}; printable-only `E + C(printable 'Y')` "
        f"gives {s('littrades','ec_printable')}. The best mapping is `{best['littrades']['ours']}`, "
        + ("so MIDAS's lit count honours the C message's printable flag -- though the flag moves "
           "only a few thousand messages across 5,752 tickers, so it buys accuracy on the names it "
           "touches rather than on the total."
           if best["littrades"]["mapping"] == "ec_printable" else
           "so MIDAS's lit count does not appear to drop non-printable C executions -- or the "
           "non-printable ones are too few on this day to separate the two readings.")
        + f" Note also an identity inside MIDAS's own columns: Trades - LitTrades = "
          f"{by[('trades','ec')]['sum_midas'] - by[('littrades','ec')]['sum_midas']:,} against a "
          f"Hidden total of {by[('hidden','p')]['sum_midas']:,}"
        + (" -- exactly equal, which confirms nothing: the MIDAS README defines LitTrades as "
           "Trades - Hidden, so the identity holds by definition whatever the feed did. What it "
           "does tell a reader of the file is that MIDAS's Trades includes the hidden prints by "
           "definition, which is why `E + C + P` rather than `E + C` is the message set to read "
           "it as."
           if (by[("trades", "ec")]["sum_midas"] - by[("littrades", "ec")]["sum_midas"]
               == by[("hidden", "p")]["sum_midas"]) else
           ", i.e. close but not equal, so MIDAS's Trades is roughly but not exactly its "
           "LitTrades plus its Hidden."))

    lines.append(
        "**Hidden.** MIDAS counts \"trades against hidden orders from exchanges that report "
        "them\"; on Nasdaq that is the non-displayable trade message 'P'. Mapping Hidden to `P` "
        f"gives {s('hidden','p')} -- the highest exact-match share of any field."
        + subset_note("hidden", brief=True))

    lines.append(
        "**OddLots.** Under 100 executed shares, against each Trades mapping: `E + C` "
        f"{s('oddlots','ec')}; `E + C + P` {s('oddlots','ecp')}; `E + C + P + Q` "
        f"{s('oddlots','ecpq')}. Best: `{best['oddlots']['ours']}`"
        + (", the same trade set the Trades column points at, which is what a consistently built "
           "pair of columns should do."
           if best["oddlots"]["mapping"] == best["trades"]["mapping"] else
           f", which is NOT the set the Trades column points at (`{best['trades']['ours']}`) -- "
           "so either the two columns are built from different message sets or one of the two "
           "readings is wrong.")
        + " The printable-only odd-lot variant (post-hoc) is clearly worse, so MIDAS's odd-lot "
          "count does not drop non-printable executions.")

    av, afu = by[("ordervol", "af")], by[("ordervol", "afu")]
    vfrac = implied_fraction(av, afu)
    lines.append(
        f"**OrderVol.** `shares of A + F` gives {s('ordervol','af')}; adding the new shares of a "
        f"replace gives {s('ordervol','afu')}. "
        + (f"This straddles zero the same way Cancels does, and the implied fraction of replaced "
           f"shares MIDAS counts as newly entered volume is {pct(vfrac, 1)} (post-hoc, derived) "
           f"-- against {pct(frac, 1)} of replace *messages* on the Cancels side. A replace that "
           "MIDAS treats "
           "as a cancel should also be the one whose new shares it treats as new volume, so the "
           "two fractions disagreeing (by message count vs by share count) is consistent with the "
           "counted replaces being the smaller ones -- i.e. size reductions rather than price "
           "moves. That is a conjecture this day's counts cannot settle; the test is in the "
           "follow-up list below."
           if straddle(av, afu) else
           f"Best: `{best['ordervol']['ours']}`.")
        + " No ticker matches OrderVol exactly under either mapping, which is expected: an exact "
          "match would need every one of tens of millions of shares to agree.")

    tk = best["trades"]["mapping"]
    agr = agreement(joined, ("trades", tk), ("tradevol", tk))
    lines.append(
        f"**TradeVol.** Executed shares of `E + C` give {s('tradevol','ec')}; `E + C + P` "
        f"{s('tradevol','ecp')}; `E + C + P + Q` {s('tradevol','ecpq')}. Best: "
        f"`{best['tradevol']['ours']}`"
        + (", consistent with the Trades column: the count and the volume pick the same message "
           "set, which is the check that each reading is not just curve-fitted to one column."
           if best["tradevol"]["mapping"] == best["trades"]["mapping"] else
           f", which disagrees with the Trades column's best mapping (`{best['trades']['ours']}`): "
           "a count and a volume over the same messages should pick the same message set, so this "
           "is a real inconsistency rather than a rounding artefact.")
        + f" Trades and TradeVol under `{by[('trades', tk)]['ours']}` both match on "
          f"{pct(by[('trades', tk)]['exact_share'])} of tickers, and "
        + (f"on exactly the same {agr['both']:,} tickers: where our message count for a name is "
           "right, its share volume is right too, down to the single share. The two are not "
           "independent of each other -- they are a count and a sum over one message set, so a "
           "wrong message set would move both -- which is exactly why they agreeing per ticker is "
           "worth stating: it says the *share quantity* decoded out of each of those messages is "
           "right, which the count alone cannot say. Mismatched share decoding would break the "
           "volume on tickers whose count is right."
           if agr["identical"] else
           f"on {agr['both']:,} tickers in common, with {agr['a_only']:,} matching the count only "
           f"and {agr['b_only']:,} the volume only -- so the equal shares are a coincidence of "
           "totals, not the same set of tickers."))

    if probe and probe.get("symbols"):
        rows = "; ".join(
            f"{p['symbol']}: {p['msgs_after_1600']:,} of its {p['msgs_day_ecp']:,} day-long "
            f"E+C+P messages land after 16:00 ({pct(p['share_after_1600'])}), while our full-day "
            f"count exceeds MIDAS's Trades by {signed_pct(p['excess_vs_midas'])}"
            for p in probe["symbols"])
        mkt = by[("trades", "ecp")]
        lines.append(
            "**Why are we 3-6 % above MIDAS on every trade field, and never below?** The leading "
            "conjecture is that MIDAS counts regular-session activity only, while our pass counts "
            "the whole file (pre-market through 20:00 ET). The only out-of-hours evidence inside "
            "this repo is the evening strip window (15:50-17:30 ET) for two symbols. "
            f"{rows}. Two things line up. First, the direction and shape: our count is at or above "
            f"MIDAS's for every one of the {mkt['n_tickers']:,} tickers under `E + C + P`, which is "
            "what a time filter does and what a wrong message set does not. Second, the "
            "magnitudes: market-wide the excess is "
            f"{signed_pct(mkt['rel_diff'])}, while for these two names it is an order larger -- "
            "which is what you would expect, since out-of-hours trading concentrates in a handful "
            "of liquid names. These two were chosen in the plan (decisions D2) as the evening "
            "strip symbols; nothing in this repo records what happened to either of them that "
            "evening, so no claim is made about it. Removing only the 16:00-17:30 messages the "
            "strip can see already accounts for "
            + ", ".join(f"{pct(p['gap_closed_by_post_close'], 0)} of {p['symbol']}'s gap"
                        for p in probe["symbols"] if p["gap_closed_by_post_close"] is not None)
            + ", with the pre-market not covered at all. "
            "This is sizing, not proof. The clean test is a counts pass gated to "
            "09:30:00-16:00:00; it is not run here because D2 caps this analysis at 3 h and PREREG "
            "requires the unexplained share to be published as found rather than chased.")
    return lines


def render_md(records, coverage, unexp, best, diag, counts_meta, probe, joined) -> str:
    def rows_for(field):
        rs = [r for r in records if r["field"] == field]
        return [[f"`{r['ours']}`" + ("" if r["pre_registered"] else " (post-hoc)"),
                 pct(r["exact_share"]), signed_pct(r["rel_diff"]),
                 pct(r["within_1pct_share"]), f"{r['sum_ours']:,}", f"{r['sum_midas']:,}",
                 f"{r['ours_over_midas_tickers']:,} / {r['ours_under_midas_tickers']:,}"]
                for r in rs]

    hdr = ["our mapping", "tickers matching exactly", "total rel. diff. (ours vs MIDAS)",
           "within 1 % per ticker", "our total", "MIDAS total", "tickers over / under"]
    parts = [
        "# SEC MIDAS reconciliation: Nasdaq, 30 July 2019",
        "",
        "Take a number people trust and check it against something independent. The SEC publishes "
        "its own per-security, per-exchange message counts (MIDAS); we rebuilt the same day from "
        "the Nasdaq TotalView-ITCH 5.0 feed and counted it ourselves. MIDAS is summed from the "
        "same direct feed, so this checks **our processing, not the feed** -- which is the only "
        "kind of outside answer key this project can get, since no reference book snapshots exist.",
        "",
        f"- Our side: `{COUNTS_CSV}`, from the full-day pass over "
        f"{counts_meta.get('messages', 'n/a'):,} messages"
        if isinstance(counts_meta.get("messages"), int) else f"- Our side: `{COUNTS_CSV}`",
        f"- SEC side: `{MIDAS_DIR / MEMBER}`, rows with Date = {DAY} and Exchange = {EXCHANGE}",
        f"- Attribution: {ATTRIBUTION}. SEC source: {MIDAS_CITATION}",
        "- Every mapping below is pre-registered in `PREREG.md`; none was chosen after seeing the "
        "match rates. One extra OddLots row is labelled post-hoc.",
        "",
        "## 1. How the two universes line up",
        "",
        md_table(["", "tickers"], [
            [f"MIDAS Nasdaq rows for {DAY}", f"{coverage['midas_nasdaq_tickers']:,}"],
            ["ITCH tickers in our full-day counts", f"{coverage['itch_tickers']:,}"],
            ["**joined on ticker (the denominator below)**", f"**{coverage['joined_tickers']:,}**"],
            ["MIDAS only", f"{coverage['midas_only_tickers']:,}"],
            ["ITCH only", f"{coverage['itch_only_tickers']:,}"],
        ]),
        "",
        f"The join is on the ticker as each side spells it, trimmed and upper-cased, and nothing "
        f"else: any further normalisation would be a judgement about how two venues spell a share "
        f"class, so it is reported instead of applied. Dropping every non-alphanumeric character "
        f"would rescue {coverage['loose_match_rescuable']} of the one-side-only tickers"
        + (f" (e.g. {', '.join(coverage['loose_match_rescuable_sample'][:6])})."
           if coverage["loose_match_rescuable_sample"] else "."),
        "",
        f"MIDAS-only sample: {', '.join(coverage['midas_only_sample'][:15]) or 'none'}.",
        "",
        f"ITCH-only sample: {', '.join(coverage['itch_only_sample'][:15]) or 'none'}.",
        "",
        "## 2. Match shares, every pre-registered mapping",
        "",
        "`total rel. diff.` is (our total - MIDAS total) / MIDAS total over the joined tickers; "
        "positive means we counted more than the SEC did. MIDAS volume columns are thousands of "
        "shares with three decimals, i.e. exact share counts divided by 1,000, so they are "
        "multiplied back up rather than our counts being rounded down.",
    ]
    for field in ["cancels", "trades", "littrades", "hidden", "oddlots", "ordervol", "tradevol"]:
        parts += ["", f"### {FIELD_TITLE[field]}", "", md_table(hdr, rows_for(field))]

    parts += ["", "## 3. What the best mappings say about MIDAS's definitions", ""]
    parts += [line + "\n" for line in reading(records, best, probe, joined)]

    worst = max(unexp["per_field"], key=lambda f: unexp["per_field"][f]["unexplained_share"])
    best_rec = {f: next(r for r in records
                        if r["field"] == f and r["mapping"] == unexp["per_field"][f]["mapping"])
                for f in unexp["per_field"]}
    others_exact = [best_rec[f]["exact_share"] for f in best_rec if f != worst]
    others_1pct = [best_rec[f]["within_1pct_share"] for f in best_rec if f != worst]
    parts += [
        "## 4. The unexplained share",
        "",
        "Published as found: decision D2 caps this reconciliation at 3 h of analysis and says the "
        "unexplained share is published as is, so no mapping was tuned, no ticker was dropped and "
        "no tolerance was introduced to make a column pass.",
        "",
        md_table(["field", "best pre-registered mapping", "unexplained share (exact match)",
                  "tickers", "within 1 % per ticker"],
                 [[FIELD_TITLE[f], f"`{unexp['per_field'][f]['mapping']}`",
                   pct(unexp["per_field"][f]["unexplained_share"]),
                   f"{unexp['per_field'][f]['unexplained_tickers']:,}",
                   pct(best_rec[f]["within_1pct_share"])]
                  for f in unexp["per_field"]]),
        "",
        f"Across all {len(unexp['per_field'])} count fields at once, "
        f"{unexp['all_count_fields_exact_tickers']:,} of {unexp['n_tickers']:,} joined tickers "
        f"match MIDAS exactly on every one of them, so the headline unexplained share is "
        f"**{pct(unexp['unexplained_share_any_count_field'])}** of tickers failing at least one "
        f"count field. That headline is driven by {FIELD_TITLE[worst]} "
        f"({pct(unexp['per_field'][worst]['unexplained_share'])} unexplained on its own, because "
        "MIDAS's figure falls between the two pre-registered readings rather than matching either). "
        "Whether that is a definitional difference or a counting error on our side is **not yet "
        "established**: the counts pass gated to 09:30:00-16:00:00 ET named below is the test that "
        "would separate the two, and it has not been run. "
        f"The other fields land between {pct(min(others_exact))} and {pct(max(others_exact))} "
        f"exact, and between {pct(min(others_1pct))} and {pct(max(others_1pct))} within 1 % per "
        "ticker.",
        "",
        "## 5. What would settle the rest",
        "",
        "In order of how much of the gap they would explain, none of them run here (D2's 3 h cap):",
        "",
        "1. **A counts pass gated to 09:30:00-16:00:00 ET.** Tests whether MIDAS counts regular "
        "hours only, which is the leading explanation for our being 3-6 % above MIDAS on every "
        "trade field with no ticker below it. One flag on `lob_counts` and one re-run.",
        "2. **Split the replace ('U') count by whether the new share count is lower than the old.** "
        "Tests whether MIDAS counts a size-reducing replace as a partial cancel and a price-moving "
        "one as something else, which is what the Cancels and OrderVol straddles point at. Needs a "
        "book lookup our counts pass already does for executions.",
        "3. **Ticker-universe diff.** MIDAS's 5,752 Nasdaq tickers are a subset of our 8,849 ITCH "
        "symbols, with none on the MIDAS side only. MIDAS's per-security file covers only Stock "
        "and ETF rows (3,646 + 2,106 on this day), so the 3,097 ITCH-only symbols are outside "
        "that universe (preferreds, warrants, units, rights and others); they are not classified "
        "here. This affects coverage, not the match rates, since the denominator is the join.",
        "",
        "## 6. Limits",
        "",
        "- MIDAS sums the same Nasdaq direct feed, so an agreement is a check on our decoding and "
        "accounting, not an independent observation of the market. It can still fail, which is why "
        "it is worth doing: a decoding or accounting bug on our side has nowhere to hide.",
        "- The MIDAS README defines each field in one sentence and does not enumerate ITCH message "
        "types, so each mapping is a reading of that sentence. That is why all of them are "
        "reported rather than the best one, and why they were enumerated in `PREREG.md` before the "
        "join was run.",
        "- An exact-match share is a harsh metric for a field whose definition is ambiguous by one "
        "message type: a single disputed message makes a ticker fail. The total relative difference "
        "and the within-1 % column are reported next to it for that reason.",
        "- Per-ticker numbers are in `results/midas_per_ticker.csv`. They are counts, which the "
        "publishing rule allows; no price or book state appears here or there.",
        "",
        f"Rows counted in `{MEMBER}`: {diag['csv_rows_total']:,}; exchanges present: "
        f"{', '.join(diag['exchanges'])}.",
        "",
    ]
    return "\n".join(parts)


def write_per_ticker(joined: pd.DataFrame, path: Path) -> None:
    cols = ["ticker"]
    out = joined[["ticker"]].copy()
    for field, key, _col, fn, _desc, _kind, _prereg in MAPPINGS:
        mcol = f"midas_{field}"
        if mcol not in out.columns:
            out[mcol] = joined[mcol].astype("int64")
            cols.append(mcol)
        name = f"itch_{field}_{key}"
        out[name] = fn(joined).astype("int64")
        cols.append(name)
    path.parent.mkdir(parents=True, exist_ok=True)
    out[cols].to_csv(path, index=False)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--zip", default=str(ZIP_PATH))
    ap.add_argument("--counts", default=str(COUNTS_CSV))
    ap.add_argument("--outdir", default="results")
    a = ap.parse_args(argv)

    zip_path, counts_csv, outdir = Path(a.zip), Path(a.counts), Path(a.outdir)
    if not zip_path.exists():
        print(f"FAIL: {zip_path} not found", file=sys.stderr)
        return 2
    if not counts_csv.exists():
        print(f"FAIL: {counts_csv} not found -- run the full-day lob_counts pass first",
              file=sys.stderr)
        return 2

    csv_path = extract_member(zip_path, MEMBER, MIDAS_DIR)
    extract_member(zip_path, EXTRA_MEMBERS[0], MIDAS_DIR, required=False)
    print(f"midas csv: {csv_path} ({csv_path.stat().st_size:,} bytes)")

    midas, diag = load_midas_day(csv_path)
    print(f"{MEMBER}: {diag['csv_rows_total']:,} rows; exchanges {diag['exchanges']}")
    if midas.empty:
        print(f"FAIL: no rows with Date={DAY_KEY} Exchange={EXCHANGE}. "
              f"Dates seen (sample): {diag['dates_sample'][:10]}", file=sys.stderr)
        return 3
    print(f"Date={DAY} Exchange={EXCHANGE}: {len(midas):,} rows; columns {list(midas.columns)}")

    ours = pd.read_csv(counts_csv, dtype={"symbol": str})
    joined, coverage = build_joined(midas, ours)
    print(f"joined {coverage['joined_tickers']:,} tickers "
          f"(midas-only {coverage['midas_only_tickers']}, itch-only {coverage['itch_only_tickers']})")

    records = reconcile(joined)
    by = {(r["field"], r["mapping"]): r for r in records}
    best = best_per_field(records)
    unexp = unexplained(joined, best)

    counts_meta = {}
    summary_path = counts_csv.parent / "counts_summary.json"
    if summary_path.exists():
        import json
        counts_meta = json.loads(summary_path.read_text(encoding="utf-8"))

    probe = post_close_probe(joined, counts_csv.parent)

    outdir.mkdir(parents=True, exist_ok=True)
    (outdir / "midas_reconcile.md").write_text(
        render_md(records, coverage, unexp, best, diag, counts_meta, probe, joined),
        encoding="utf-8")
    write_per_ticker(joined, outdir / "midas_per_ticker.csv")
    write_json(outdir / "midas_reconcile.json", {
        "day": DAY, "exchange": EXCHANGE,
        "sources": {"midas_zip": str(zip_path), "midas_csv": str(csv_path),
                    "itch_counts": str(counts_csv), "itch_messages": counts_meta.get("messages")},
        "coverage": coverage, "diagnostics": diag, "post_close_probe": probe,
        "trades_vs_tradevol_agreement": agreement(joined, ("trades", best["trades"]["mapping"]),
                                                  ("tradevol", best["trades"]["mapping"])),
        "mappings": records,
        "best_per_field": {f: {"mapping": r["mapping"], "ours": r["ours"],
                               "exact_share": r["exact_share"], "rel_diff": r["rel_diff"]}
                           for f, r in best.items()},
        "unexplained": unexp,
        "metrics": {f"midas_{r['field']}_exact_share_{r['mapping']}": r["exact_share"]
                    for r in records}
        | {f"midas_{r['field']}_rel_diff_{r['mapping']}": r["rel_diff"] for r in records}
        | {"midas_trades_exact_share_best": best["trades"]["exact_share"],
           "midas_trades_best_mapping": best["trades"]["mapping"],
           "midas_unexplained_share_any_count_field": unexp["unexplained_share_any_count_field"],
           "midas_cancels_implied_u_message_fraction": implied_fraction(by[("cancels", "xd")],
                                                                        by[("cancels", "xdu")]),
           "midas_ordervol_implied_u_share_fraction": implied_fraction(by[("ordervol", "af")],
                                                                       by[("ordervol", "afu")])},
        "attribution": ATTRIBUTION, "sec_citation": MIDAS_CITATION,
    })

    print("\n--- metrics to log (tools/log_run.py) ---")
    for r in records:
        print(f"midas_{r['field']}_exact_share_{r['mapping']}\t{r['exact_share']:.6f}\t"
              f"midas_{r['field']}_rel_diff_{r['mapping']}\t"
              f"{'' if r['rel_diff'] is None else format(r['rel_diff'], '.6f')}\t"
              f"n={r['n_tickers']} ours={r['sum_ours']} midas={r['sum_midas']}"
              f"{'' if r['pre_registered'] else ' POST-HOC'}")
    print(f"midas_trades_exact_share_best\t{best['trades']['exact_share']:.6f}\t"
          f"(mapping {best['trades']['mapping']} = {best['trades']['ours']})")
    print(f"midas_unexplained_share_any_count_field\t"
          f"{unexp['unexplained_share_any_count_field']:.6f}")
    print(f"midas_cancels_implied_u_message_fraction\t"
          f"{implied_fraction(by[('cancels', 'xd')], by[('cancels', 'xdu')]):.6f}")
    print(f"midas_ordervol_implied_u_share_fraction\t"
          f"{implied_fraction(by[('ordervol', 'af')], by[('ordervol', 'afu')]):.6f}")
    for p in probe["symbols"]:
        print(f"probe {p['symbol']}: after16:00={p['msgs_after_1600']:,} of day E+C+P "
              f"{p['msgs_day_ecp']:,} ({100*p['share_after_1600']:.2f} %), excess vs MIDAS "
              f"{100*p['excess_vs_midas']:+.2f} %")
    print(f"\nwrote {outdir / 'midas_reconcile.md'}, {outdir / 'midas_reconcile.json'}, "
          f"{outdir / 'midas_per_ticker.csv'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
