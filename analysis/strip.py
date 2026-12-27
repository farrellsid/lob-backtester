"""Earnings-strip readout: counts-only message-rate strips for AAPL and AMD (decision D2).

    python3 -m analysis.strip

Reads the per-second strip CSVs the full-day `lob_counts` pass wrote (15:50:00-17:30:00 ET,
counts and executed share volume only, no prices and no book state), republishes them under
`results/strip/`, draws one PNG per symbol, and reports the numbers the page needs:

  * the peak one-second message rate, which is what ties the engine's throughput headline to a
    real evening rather than to a synthetic burst;
  * the 16:30-16:35 vs 15:50-15:55 message-rate ratio, i.e. how much busier the half hour after
    the close was than the half hour before it.

The source CSVs are counts produced by `apps/lob_counts.cpp`; this module adds no new reading of
the feed, so the strip and the MIDAS reconciliation rest on the same pass.
"""
from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

import matplotlib
matplotlib.use("Agg")  # headless WSL: no display, write PNGs straight to disk
import matplotlib.pyplot as plt  # noqa: E402

from analysis.common import ATTRIBUTION, et_clock, md_table, write_json  # noqa: E402

COUNTS_DIR = Path("data/processed/counts")
OUTDIR = Path("results/strip")
SYMBOLS = ("AAPL", "AMD")
NS = 1_000_000_000

CLOSE_S = 16 * 3600                      # 16:00:00 ET, the regular-session close
WIN_BEFORE = (15 * 3600 + 50 * 60, 15 * 3600 + 55 * 60)   # 15:50-15:55
WIN_AFTER = (16 * 3600 + 30 * 60, 16 * 3600 + 35 * 60)    # 16:30-16:35

# Paths that would let us cite the timing of a company's results from data inside this repo.
# None of them exists today, so the readout says "after the close" and makes no claim about what
# happened that evening (the task's rule). Drop a cited source at one of these paths and the
# sentence upgrades itself.
EARNINGS_SOURCES = (
    Path("data/raw/earnings/2019-07-30.json"),
    Path("data/raw/earnings/2019-07-30.csv"),
    Path("plans/earnings-2019-07-30.md"),
)


# ---------------------------------------------------------------- pure helpers (unit-tested)

def msg_columns(columns) -> list[str]:
    """Every per-type message-count column in a strip CSV."""
    return [c for c in columns if c.startswith("msgs_")]


def window_mask(seconds, lo: int, hi: int):
    """Half-open [lo, hi) over a second-of-day series."""
    return (seconds >= lo) & (seconds < hi)


def biggest_step(total_per_s, seconds, search: tuple[int, int], half: int = 300):
    """The second in `search` where the mean rate over the next `half` seconds most exceeds the
    mean over the previous `half`. A crude changepoint, reported as found: it says where the
    traffic restarted, not why. Returns (second_of_day, ratio, mean_before, mean_after) or None."""
    tot = total_per_s.to_numpy(dtype="float64")
    sec = seconds.to_numpy()
    best = None
    for i in range(len(sec)):
        if not (search[0] <= sec[i] < search[1]):
            continue
        if i < half or i + half > len(tot):
            continue
        prev = tot[i - half:i].mean()
        nxt = tot[i:i + half].mean()
        ratio = nxt / max(prev, 0.1)   # floor: a silent half hour is not a zero divisor
        if best is None or ratio > best[1]:
            best = (int(sec[i]), ratio, float(prev), float(nxt))
    return best


def rate_ratio(total_per_s, seconds, win_a: tuple[int, int], win_b: tuple[int, int]) -> float | None:
    """Mean messages/s in win_a divided by mean messages/s in win_b. None if win_b is silent,
    because a ratio against zero is not a number anyone should quote."""
    a = total_per_s[window_mask(seconds, *win_a)]
    b = total_per_s[window_mask(seconds, *win_b)]
    if len(a) == 0 or len(b) == 0 or b.mean() == 0:
        return None
    return float(a.mean()) / float(b.mean())


# ---------------------------------------------------------------- per symbol

def load_strip(path: Path):
    import pandas as pd
    df = pd.read_csv(path)
    df["second_of_day"] = (df["ts_ns"] // NS).astype("int64")
    df["msgs_total"] = df[msg_columns(df.columns)].sum(axis=1)
    return df


def summarise(sym: str, df) -> dict:
    tot = df["msgs_total"]
    sec = df["second_of_day"]
    peak_i = int(tot.to_numpy().argmax())
    before = tot[window_mask(sec, *WIN_BEFORE)]
    after = tot[window_mask(sec, *WIN_AFTER)]
    cols = [c for c in msg_columns(df.columns) if c != "msgs_total"]
    per_type = {c[len("msgs_"):]: int(df[c].sum()) for c in cols}
    peak_types = {c[len("msgs_"):]: int(df[c].iloc[peak_i]) for c in cols
                  if int(df[c].iloc[peak_i]) > 0}
    # Search from 5 minutes after the close (past the order purge) to an hour after it.
    step = biggest_step(tot, sec, (CLOSE_S + 300, CLOSE_S + 3600))
    return {
        "symbol": sym,
        "window": f"{et_clock(int(sec.min()))}-{et_clock(int(sec.max()) + 1)} ET",
        "buckets": int(len(df)),
        "messages_total": int(tot.sum()),
        "messages_per_type": per_type,
        "exec_shares_ECP_total": int(df["exec_shares_ECP"].sum()),
        "peak_msgs_per_s": int(tot.max()),
        "peak_at": et_clock(int(sec.iloc[peak_i])),
        "peak_second_by_type": peak_types,
        "peak_dominant_type": max(peak_types, key=peak_types.get) if peak_types else None,
        "peak_minute_msgs_per_s": float(tot.rolling(60, min_periods=1).mean().max()),
        "mean_msgs_per_s_1550_1555": float(before.mean()),
        "mean_msgs_per_s_1630_1635": float(after.mean()),
        "rate_ratio_1630_vs_1550": rate_ratio(tot, sec, WIN_AFTER, WIN_BEFORE),
        "post_close_step_at": et_clock(step[0]) if step else None,
        "post_close_step_second": step[0] if step else None,
        "post_close_step_ratio": step[1] if step else None,
        "post_close_step_mean_before": step[2] if step else None,
        "post_close_step_mean_after": step[3] if step else None,
        "messages_before_close": int(tot[sec < CLOSE_S].sum()),
        "messages_after_close": int(tot[sec >= CLOSE_S].sum()),
        "exec_shares_after_close": int(df.loc[sec >= CLOSE_S, "exec_shares_ECP"].sum()),
    }


def plot(sym: str, df, s: dict, path: Path) -> None:
    sec = df["second_of_day"].to_numpy()
    hrs = sec / 3600.0
    fig, (ax1, ax2) = plt.subplots(2, 1, figsize=(11, 6.5), sharex=True,
                                   gridspec_kw={"height_ratios": [2, 1]})

    # Log scale: the closing second is three orders of magnitude above a quiet evening second,
    # so a linear axis would show one spike and a flat line.
    ax1.fill_between(hrs, df["msgs_total"].to_numpy(), 0.8, step="mid", linewidth=0,
                     color="#b9c6d6", label="messages per second")
    ax1.plot(hrs, df["msgs_total"].rolling(60, min_periods=1).mean().to_numpy(),
             color="#1f4e79", linewidth=1.4, label="60 s mean")
    ax1.set_yscale("log")
    ax1.set_ylim(bottom=0.8)
    ax1.set_ylabel("messages / s (log)")
    ax1.set_title(f"{sym} - Nasdaq TotalView-ITCH 5.0 message rate, 30 Jul 2019, "
                  f"{s['window']} (counts only)")

    ax2.fill_between(hrs, df["exec_shares_ECP"].to_numpy(), step="mid", linewidth=0,
                     color="#d6c6b9")
    ax2.plot(hrs, df["exec_shares_ECP"].rolling(60, min_periods=1).mean().to_numpy(),
             color="#7a4b1f", linewidth=1.2)
    ax2.set_ylabel("executed shares / s\n(E + C + P)")
    ax2.set_xlabel("ET")

    for ax in (ax1, ax2):
        ax.axvline(CLOSE_S / 3600.0, color="#b03030", linestyle="--", linewidth=1)
        for lo, hi in (WIN_BEFORE, WIN_AFTER):
            ax.axvspan(lo / 3600.0, hi / 3600.0, color="#f0d070", alpha=0.35, linewidth=0)
        ax.margins(x=0)
        ax.grid(axis="y", alpha=0.25)
    ax1.annotate("16:00 close", xy=(CLOSE_S / 3600.0, ax1.get_ylim()[1]),
                 xytext=(4, -12), textcoords="offset points", color="#b03030", fontsize=9)
    ax1.legend(loc="lower left", frameon=False, fontsize=9)

    ticks = list(range(int(sec.min()) // 600 * 600, int(sec.max()) + 1, 600))
    ax2.set_xticks([t / 3600.0 for t in ticks])
    ax2.set_xticklabels([et_clock(t)[:5] for t in ticks], fontsize=8)

    fig.text(0.01, 0.01,
             f"Shaded: the 15:50-15:55 and 16:30-16:35 comparison windows "
             f"(ratio {s['rate_ratio_1630_vs_1550']:.2f}x). Peak {s['peak_msgs_per_s']:,} msg/s at "
             f"{s['peak_at']}, {s['peak_dominant_type']}-dominated. Empty seconds sit on the "
             f"log axis floor. Source: {ATTRIBUTION}; counts only, no prices or book states.",
             fontsize=7.5, color="#444444")
    fig.tight_layout(rect=(0, 0.035, 1, 1))
    path.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(path, dpi=150)
    plt.close(fig)


# ---------------------------------------------------------------- readout

def earnings_citation() -> Path | None:
    """A source inside this repo that states when a company's results were released. There is
    none, so the readout must not claim one (the task's rule)."""
    for p in EARNINGS_SOURCES:
        if p.exists():
            return p
    return None


def reading(summaries: list[dict]) -> list[str]:
    """Three observations, each read straight off the per-second counts."""
    lines = []
    if all(s["peak_at"].startswith("16:00") for s in summaries):
        detail = "; ".join(
            f"{s['symbol']} {s['peak_msgs_per_s']:,} msg/s at {s['peak_at']}, "
            f"{s['peak_second_by_type'].get(s['peak_dominant_type'], 0):,} of them "
            f"'{s['peak_dominant_type']}'" for s in summaries)
        lines.append(
            f"- **The busiest second is the close itself, and it is not trading.** {detail}. "
            "A 'D' is an order delete, so the spike one second after the closing cross is the "
            "venue clearing out the resting day orders that did not participate in it. This is "
            "the single most demanding second the engine sees in the window, and it is almost "
            "entirely removals from the middle of price-level queues -- which is exactly the "
            "operation the book's intrusive order arena was designed around, and a useful sanity "
            "check that the design was aimed at the right thing.")
    if all(s["post_close_step_at"] for s in summaries):
        steps = "; ".join(
            f"{s['symbol']} at {s['post_close_step_at']} "
            f"({s['post_close_step_mean_before']:.1f} msg/s over the five minutes before it, "
            f"{s['post_close_step_mean_after']:.1f} over the five after -- a "
            f"{s['post_close_step_ratio']:.0f}x step)" for s in summaries)
        gap = max(s["post_close_step_second"] for s in summaries) - \
            min(s["post_close_step_second"] for s in summaries)
        same = gap <= 60
        lines.append(
            "- **Both names go nearly silent after the close, then restart abruptly -- "
            + ("within the same minute as each other.**" if same else
               f"at different times, {gap // 60} minutes apart.**")
            + f" {steps}. "
            + ("" if same else
               f"A {gap // 60}-minute gap between two Nasdaq-listed names rules out a shared "
               "session boundary, which would move both at the same instant. ")
            + "The comparison window, 16:30-16:35, was fixed in a written spec "
              "before the counting pass, not in `PREREG.md`; it catches "
            + " and ".join(
                f"{s['symbol']} at its restart" if abs(s["post_close_step_second"] - WIN_AFTER[0]) <= 120
                else f"{s['symbol']} {(WIN_AFTER[0] - s['post_close_step_second']) // 60} minutes "
                     "into a burst that is already decaying" for s in summaries)
            + ". What the restart *is* is not recorded anywhere in this repo's data -- there is no "
              "news feed, earnings calendar or press-release timestamp here to join against -- so "
              "this page reports when it happened and how big it was, and stops there.")
    ratios = ", ".join(f"{s['symbol']} {s['rate_ratio_1630_vs_1550']:.2f}x" for s in summaries)
    lines.append(
        f"- **Half an hour after the close is quieter than ten minutes before it** ({ratios}). "
        "The comparison was 16:30-16:35 against 15:50-15:55, and both ratios come "
        "out below 1: the run-up into the closing auction is the densest regular-session traffic "
        "of the afternoon, and no post-close activity in this window beats it. Reported as found; "
        "both windows were fixed in a written spec before the "
        "counting pass ran, which is what makes the ratio a prediction rather than a choice -- "
        "though they are not in `PREREG.md`, which registers the oracle, benchmark and MIDAS "
        "work only.")
    shares = ", ".join(
        f"{s['symbol']} {s['messages_after_close'] / s['messages_total']:.0%}" for s in summaries)
    hi = max(summaries, key=lambda s: s["rate_ratio_1630_vs_1550"])
    lo = min(summaries, key=lambda s: s["rate_ratio_1630_vs_1550"])
    lines.append(
        f"- **The evening carries most of the window's traffic, and one fixed window cannot "
        f"capture both names.** A majority of the messages in the strip arrive after 16:00 "
        f"({shares} of each symbol's total), so the post-close hours are not a rounding error. "
        f"But the fixed 16:30-16:35 ratio reads {hi['rate_ratio_1630_vs_1550']:.2f}x for "
        f"{hi['symbol']} and {lo['rate_ratio_1630_vs_1550']:.2f}x for {lo['symbol']}, and that "
        f"gap is partly an artefact of *when* each name restarted: at its own restart "
        f"{lo['symbol']} ran at {lo['post_close_step_mean_after']:.1f} msg/s, versus the "
        f"{lo['mean_msgs_per_s_1630_1635']:.1f} msg/s the fixed window later measured. The "
        "number from the window fixed in advance is reported as the headline anyway, with this "
        "caveat next to it, rather than being replaced by a per-symbol window chosen after the "
        "fact.")
    return lines


def render_md(summaries: list[dict], cite: Path | None) -> str:
    rows = [[s["symbol"], f"{s['messages_total']:,}", f"{s['peak_msgs_per_s']:,}", s["peak_at"],
             f"{s['mean_msgs_per_s_1550_1555']:.1f}", f"{s['mean_msgs_per_s_1630_1635']:.1f}",
             f"{s['rate_ratio_1630_vs_1550']:.2f}x",
             f"{s['messages_after_close'] / s['messages_total']:.1%}"]
            for s in summaries]
    if cite is None:
        evening = (
            "The strip covers 15:50-17:30 ET, so it straddles the 16:00 close: the left half is "
            "the end of the regular session and the right half is **after the close**. Nothing in "
            "this repo records *why* either name was busy that evening -- there is no earnings "
            "calendar or press-release timestamp in the data -- so this page makes no claim about "
            "what was announced or when. What it shows is the message rate, measured from the "
            "feed."
        )
    else:
        evening = (f"The strip covers 15:50-17:30 ET, straddling the 16:00 close. The results "
                   f"timing is cited from `{cite}`.")
    return "\n".join([
        "# One evening around the close: message rate, 30 July 2019",
        "",
        "Counts only (decision D2): message counts per second by ITCH type and executed share "
        "volume, for two symbols, from the same full-day pass the MIDAS reconciliation uses. No "
        "prices and no book states appear here or in the CSVs.",
        "",
        evening,
        "",
        "## Numbers",
        "",
        md_table(["symbol", "messages in window", "peak msg/s", "peak at (ET)",
                  "mean msg/s 15:50-15:55", "mean msg/s 16:30-16:35", "ratio",
                  "share of window after 16:00"], rows),
        "",
        "The ratio is the mean one-second message rate over 16:30-16:35 divided by the mean over "
        "15:50-15:55 -- the two shaded bands in the PNGs. The peak is a true one-second bucket. "
        "Averaging over the busiest 60 consecutive seconds instead gives "
        + ", ".join(f"{s['symbol']} {s['peak_minute_msgs_per_s']:,.0f} msg/s"
                    for s in summaries)
        + ", so a per-minute figure understates the worst second by "
        + ", ".join(f"{s['symbol']} {s['peak_msgs_per_s'] / s['peak_minute_msgs_per_s']:.0f}x"
                    for s in summaries)
        + " -- which is why the engine is sized against the second, not the minute.",
        "",
        "## What it shows",
        "",
        *reading(summaries),
        "",
        "## Why this is here",
        "",
        "The engine's throughput headline is a number per second. This strip is what a second of "
        "that evening actually looked like on one symbol, in the same units, so the headline can "
        "be read against real traffic instead of against a synthetic burst. Any replay-time or "
        "headroom figure formed by multiplying these counts by that rate (they are in "
        "`results/bench_wsl2_bbo.md` section 9) carries the benchmark's own label -- **WSL2 "
        "laptop, shared with other jobs: development numbers, not the headline** -- and is a "
        "per-second average: bursts inside a second are not measured here, because the finest "
        "bucket these CSVs carry is one second. It is also the "
        "counts-only half of decision D2: the single-symbol book replay that would show *prices* "
        "stays private under `data/processed/private/` until Nasdaq answers in writing (D3).",
        "",
        "## Files",
        "",
        md_table(["file", "what"],
                 [[f"`results/strip/strip_{s}.csv`",
                   "per-second counts by message type plus executed shares (E + C + P), "
                   "15:50:00-17:30:00 ET"] for s in SYMBOLS]
                 + [[f"`results/strip/strip_{s}.png`", "the same data as a figure"]
                    for s in SYMBOLS]
                 + [["`results/strip/strip_summary.json`", "the numbers in this page, machine-readable"]]),
        "",
        f"Source: {ATTRIBUTION}. Copied verbatim from `{COUNTS_DIR}`, written by "
        "`apps/lob_counts.cpp` over all 282,229,684 messages of the day.",
        "",
    ])


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--counts-dir", default=str(COUNTS_DIR))
    ap.add_argument("--outdir", default=str(OUTDIR))
    a = ap.parse_args(argv)
    counts_dir, outdir = Path(a.counts_dir), Path(a.outdir)
    outdir.mkdir(parents=True, exist_ok=True)

    summaries = []
    for sym in SYMBOLS:
        src = counts_dir / f"strip_{sym}.csv"
        if not src.exists():
            print(f"FAIL: {src} not found -- run the full-day lob_counts pass first",
                  file=sys.stderr)
            return 2
        df = load_strip(src)
        if int(df["msgs_total"].sum()) == 0:
            print(f"FAIL: {src} is all zero -- that is a --limit smoke, not the full-day pass",
                  file=sys.stderr)
            return 3
        shutil.copyfile(src, outdir / f"strip_{sym}.csv")
        s = summarise(sym, df)
        plot(sym, df, s, outdir / f"strip_{sym}.png")
        summaries.append(s)
        print(f"{sym}: {s['messages_total']:,} messages, peak {s['peak_msgs_per_s']:,} msg/s at "
              f"{s['peak_at']}, 16:30-16:35 vs 15:50-15:55 ratio "
              f"{s['rate_ratio_1630_vs_1550']:.4f}, {s['messages_after_close']:,} after the close")

    cite = earnings_citation()
    (outdir / "strip_readout.md").write_text(render_md(summaries, cite), encoding="utf-8")
    write_json(outdir / "strip_summary.json", {
        "source": str(counts_dir), "symbols": summaries,
        "earnings_timing_citation": str(cite) if cite else None,
        "earnings_timing_note": ("No source in this repo states when any company's results were "
                                 "released, so the readout says 'after the close' and claims "
                                 "nothing further."),
        "metrics": {f"strip_{s['symbol'].lower()}_peak_msgs_per_s": s["peak_msgs_per_s"]
                    for s in summaries}
        | {f"strip_{s['symbol'].lower()}_rate_ratio_1630_1550": s["rate_ratio_1630_vs_1550"]
           for s in summaries},
        "attribution": ATTRIBUTION,
    })
    print(f"\nearnings timing citable from repo data: {cite or 'no -- page says only \"after the close\"'}")
    print("\n--- metrics to log (tools/log_run.py) ---")
    for s in summaries:
        k = s["symbol"].lower()
        print(f"strip_{k}_peak_msgs_per_s\t{s['peak_msgs_per_s']}")
        print(f"strip_{k}_rate_ratio_1630_1550\t{s['rate_ratio_1630_vs_1550']:.6f}")
    print(f"\nwrote {outdir}/strip_*.csv, strip_*.png, strip_readout.md, strip_summary.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
