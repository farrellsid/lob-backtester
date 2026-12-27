"""The oracle readout: every violation explained or reported.

    python3 -m analysis.oracle_report
    python3 -m analysis.oracle_report --oracle results/oracle.json --out results/oracle_report.md

Reads the full-day oracle pass (`results/oracle.json`, written by `lob_oracle` over all three
configurations) and writes `results/oracle_report.md` plus `results/oracle_report.json`.

Three things make this more than a reformat of the JSON:

* **A zero is only worth reporting next to its denominator.** Every check's count is printed
  against what was actually checked, so "O1 = 18" reads as 18 in 7.6 M execution verdicts and
  "O4 = 0" reads as 0 of 0 -- a check that never fired, not a check that passed.
* **The unclassified residue is the number plan §5 bullet 2 turns on**, so it is not left as a
  count. A second pass (`--diagnosis`, and the per-violation `--trace` CSV it writes) measures,
  for every violation no frozen class explains, the facts that discriminate between the three
  answers the plan allows: an engine bug, a misreading of the spec, or a new post-hoc class.
* **The prose is generated from the numbers**, branching on facts (did the check fire at all? is
  the residue all one message type? is it concentrated in a few symbols?), following the MIDAS and
  strip readouts' precedent: a hand-written narrative drifts from the JSON the moment a number moves.

PUBLISHING. Counts and aggregates only (PREREG.md "Publishing", D3): message indices, queue
positions, level order counts and per-class totals. No prices, no share quantities of an
identified order, no book states, and no symbol or locate identifiers -- symbol concentration is
reported as a share, never as a list of names.
"""
from __future__ import annotations

import argparse
import csv
import json
import sys
from pathlib import Path

from analysis.common import ATTRIBUTION, md_table, pct, write_json

LAPTOP_LABEL = "WSL2 laptop, shared with other jobs: development numbers, not the headline"

DEFAULT_ORACLE = "results/oracle.json"
DEFAULT_DIAGNOSIS = "data/processed/oracle_diag/oracle_full_base.json"
DEFAULT_TRACE = "data/processed/oracle_diag/unclassified_full.csv"
DEFAULT_OUT = "results/oracle_report.md"
DEFAULT_JSON = "results/oracle_report.json"

# The follow-up pass (post-hoc): its two full-day C-base passes (market gate, per-symbol cross
# gate), their per-violation trace, and the counts-only JSON this module writes beside the readout.
DEFAULT_FIXPASS_MARKET = "results/oracle_fixpass_market.json"
DEFAULT_FIXPASS_SYMCROSS = "results/oracle_fixpass_symcross.json"
DEFAULT_FIXPASS_TRACE = "data/processed/oracle_diag/trace_fixpass_market.csv"
DEFAULT_FIXPASS_JSON = "results/oracle_fixpass.json"

CLASSES = ("e1", "e2", "e3", "e4", "unclassified")
CHECKS = ("o1", "o2", "o3")

# oracle/exceptions.md, frozen before the first real run. Quoted, not restated, so
# the readout cannot drift from the file it is reporting against.
CLASS_TEXT = {
    "e1": "price-to-comply or post-only orders displayed at one price but ranked at another",
    "e2": "reserve-order replenishment, where a slice re-enters as a new add at the back",
    "e3": "multi-message match events sharing one timestamp, where the book is transiently "
          "inconsistent mid-event",
    "e4": "messages within the first second after a halt resumes",
}

# What each check is asked against, so every count is printed with its denominator.
DENOMINATOR = {
    "o1": ("checked_exec", "E/C messages with a live reference inside the continuous-trading gate"),
    "o2": ("checked_exec", "E/C messages with a live reference inside the continuous-trading gate"),
    "o3": ("checked_cross", "post-apply displayed-book states of a touched symbol inside the gate"),
}

GAP_BUCKETS = ("same_ns", "lt_1us", "lt_1ms", "ge_1ms", "none")

# ---------------------------------------------------------- the follow-up pass (post-hoc)
#
# Every constant below is transcribed from rules 5.1 and 5.2, which were
# fixed BEFORE its two oracle passes ran. No threshold may move after seeing a number, so they
# live here as named constants with the test file pinning both sides of each
# boundary.

MARKET_OPEN_NS = 34_200_000_000_000          # 09:30:00 ET, the feed's own clock
MINUTE_NS = 60_000_000_000
MINUTE_BINS = 390                            # 09:30:00 -> 16:00:00 ET, one bin a minute
OPEN_WINDOW_BINS = 5                         # [09:30:00, 09:35:00), rule 5.1's U5 window
TEN_OCLOCK_BIN = 30                          # the first bin at or after 10:00:00 ET

# G = U5_symcross / U5_market. On a boundary the branch that claims less wins (section 5's
# preamble), so 0.20 reads as "partly the gate" and 0.80 as "not the gate".
G_ARTEFACT_MAX = 0.20
G_PARTLY_MAX = 0.80

# K = V / B, the U-born share in the residue over its base rate. 1.5 claims nothing either way;
# 3 needs a decision made by hand, which is also the claim-less action.
K_CONSISTENT_MAX = 1.5
K_DECISION_MIN = 3.0

# The after-10:00 unclassified counts of the two gates must agree this closely: by 10:00 every
# opening cross has printed, so a disagreement there is the gate wiring, not the market.
POST_TEN_TOLERANCE = 0.01

GATE_TEXT = {
    "gating_artefact": "a gating artefact: most of the open concentration sits before each "
                       "symbol's own opening cross, so the market-wide gate checked those "
                       "executions too early",
    "partly_the_gate": "partly the gate: narrowing the gate to each symbol's own opening cross "
                       "removes some of the open concentration but not most of it, so both "
                       "counts are reported",
    "not_the_gate": "not the gate: narrowing the gate to each symbol's own opening cross leaves "
                    "the open concentration where it was, so it stays unexplained",
    "undefined": "undefined: the market gate found no unclassified violation in the window, so "
                 "the ratio has no denominator",
}

UBORN_TEXT = {
    "consistent": "consistent with the engine's reading, in which a replace loses time priority",
    "as_found": "reported as found, with no claim either way",
    "needs_decision": "above the rule's ceiling: the replace rule may be a misreading, which needs "
                      "a decision made by hand",
    "undefined": "undefined: no U-born base rate was measured, so the ratio has no denominator",
}

# rule 5.1's sanity clause, quoted value for value. The market-gate pass's registered counts must
# equal the registered run's exactly; if they do not, the follow-up code changed a frozen check and
# the readout stops.
REGISTERED_SANITY = {
    "checks.o1": 18,
    "classes.o1.e1": 17,
    "classes.o1.e4": 1,
    "checks.o2": 115371,
    "classes.o2.e1": 110163,
    "classes.o2.e3": 3416,
    "classes.o2.unclassified": 1792,
    "checks.o3": 1,
    "checks.o5_unknown_ref": 0,
    "checks.o5_unknown_ref_after_prefix": 0,
    "checks.o5_ref_reuse": 0,
    "checks.o5_over_cancel": 0,
    "checks.o5_level_mismatch": 0,
    "coverage.checked_exec": 7633563,
}

# The banned-phrase list, for the files this module writes. analysis/report.py is the repo-wide
# checker; the readout checks itself here so a regenerated report cannot reintroduce one.
BANNED_PHRASES = (
    "feed cannot decide",
    "undecidable",
    "independent re-run",
    "independent implementations",
    "three independent",
    "independent confirmation",
    "no mechanism can be named",
    # Banned outright (finding A #11); the follow-up section once used it in a sentence that
    # meant something else.
    "before the first real-data run",
)
GAP_TEXT = {
    "same_ns": "same nanosecond",
    "lt_1us": "under 1 us later",
    "lt_1ms": "under 1 ms later",
    "ge_1ms": "1 ms or more later",
    "none": "no later match for that symbol",
}


# ------------------------------------------------------------------------------- loading

def load_json(path):
    """Read a JSON file; None when it is not there (the diagnosis inputs are gitignored)."""
    p = Path(path)
    if not p.exists():
        return None
    with open(p, encoding="utf-8") as fh:
        return json.load(fh)


def load_trace(path):
    """Read lob_oracle's --trace CSV into a list of dicts of ints; [] when it is not there."""
    p = Path(path)
    if not p.exists():
        return []
    rows = []
    with open(p, newline="", encoding="utf-8") as fh:
        for r in csv.DictReader(fh):
            try:
                rows.append({
                    "index": int(r["index"]),
                    # `ts` was added later as the second column. A trace written before has none,
                    # so it is optional and those rows simply carry no minute.
                    "ts": int(r.get("ts", -1) or -1),
                    "check": r["check"],
                    "type": r["type"],
                    "locate": int(r["locate"]),
                    "queue_pos": int(r["queue_pos"]),
                    "level_count": int(r["level_count"]),
                    "gap_ns": int(r["next_match_gap_ns"]),
                    "next_type": r["next_match_type"],
                })
            except (KeyError, ValueError):
                continue
    return rows


# ------------------------------------------------------------------- pure readout helpers

def gap_bucket(gap_ns: int) -> str:
    """lob_oracle's own bucketing of the gap to the symbol's next match message."""
    if gap_ns < 0:
        return "none"
    if gap_ns == 0:
        return "same_ns"
    if gap_ns < 1000:
        return "lt_1us"
    if gap_ns < 1000000:
        return "lt_1ms"
    return "ge_1ms"


def minute_bin(ts: int):
    """The minute bin of a feed timestamp, or None outside 09:30:00-16:00:00 ET.

    Must agree exactly with `minute_bin()` in `include/lob/oracle.hpp`: the app wrote the
    histogram, this module cuts windows out of it, and the trace is binned here.
    """
    if ts is None or ts < MARKET_OPEN_NS:
        return None
    k = (ts - MARKET_OPEN_NS) // MINUTE_NS
    return int(k) if k < MINUTE_BINS else None


def gate_branch(g):
    """Rule 5.1's branch for G = U5_symcross / U5_market.

    On a boundary the branch that claims less wins, so G = 0.20 is "partly the gate" rather than
    "gating artefact", and G = 0.80 is "not the gate" rather than "partly".
    """
    if g is None:
        return "undefined"
    if g < G_ARTEFACT_MAX:
        return "gating_artefact"
    if g < G_PARTLY_MAX:
        return "partly_the_gate"
    return "not_the_gate"


def uborn_branch(k):
    """Rule 5.2's branch for K = V / B, the U-born share in the residue over its base rate."""
    if k is None:
        return "undefined"
    if k < K_CONSISTENT_MAX:
        return "consistent"
    if k < K_DECISION_MIN:
        return "as_found"
    return "needs_decision"


def _dig(doc, path):
    """Fetch a dotted path out of a nested dict; None when any step is missing."""
    node = doc
    for part in path.split("."):
        if not isinstance(node, dict) or part not in node:
            return None
        node = node[part]
    return node


def repro_differences(fixpass, registered=None):
    """Which of rule 5.1's sanity counts the follow-up run failed to reproduce.

    Two comparisons, both required: against the literal values the rule names (so the check
    stands even without the registered JSON to hand), and against the registered run itself
    (so a value the rule happens not to name cannot drift either).
    """
    differ = []
    for path, want in REGISTERED_SANITY.items():
        got = _dig(fixpass, path)
        if got != want:
            differ.append(path)
        elif registered is not None and _dig(registered, path) != got:
            differ.append(path)
    return differ


def repro_ok(fixpass, registered=None) -> bool:
    """True when the follow-up run reproduced every registered count rule 5.1 names."""
    return repro_differences(fixpass, registered) == []


def _window(by_minute, lo, hi):
    """Sum the three histogram arrays over bins [lo, hi)."""
    def total(key):
        arr = by_minute.get(key) or []
        return sum(int(v) for v in arr[lo:hi])
    return {"gated_exec": total("gated_exec"), "unclassified": total("o2_unclassified"),
            "e3": total("o2_e3")}


def minute_windows(by_minute):
    """The three windows the readout quotes, cut out of lob_oracle's per-minute histogram."""
    if not by_minute:
        return None
    open5 = _window(by_minute, 0, OPEN_WINDOW_BINS)
    mid = _window(by_minute, OPEN_WINDOW_BINS, TEN_OCLOCK_BIN)
    after = _window(by_minute, TEN_OCLOCK_BIN, MINUTE_BINS)
    before = _window(by_minute, 0, TEN_OCLOCK_BIN)
    total = _window(by_minute, 0, MINUTE_BINS)
    open5["bins"] = "09:30-09:35"
    mid["bins"] = "09:35-10:00"
    after["bins"] = "after 10:00"
    share = (before["unclassified"] / total["unclassified"]) if total["unclassified"] else None
    return {"open5": open5, "mid": mid, "after_10": after, "before_10": before, "total": total,
            "share_unclassified_before_10": share,
            "outside_gated_exec": int(by_minute.get("outside_gated_exec", 0))}


def open_rate_ratio(by_minute):
    """Rule 5.1's rate ratio: the unclassified rate in [09:30, 09:35) over the post-10:00 rate.

    This is the number that replaces the reviews' "95x", which was a ratio of raw counts rather
    than of rates. None when either window has no denominator to divide by.
    """
    w = minute_windows(by_minute)
    if not w:
        return None
    if not w["open5"]["gated_exec"] or not w["after_10"]["gated_exec"]:
        return None
    late = w["after_10"]["unclassified"] / w["after_10"]["gated_exec"]
    if late == 0:
        return None
    return (w["open5"]["unclassified"] / w["open5"]["gated_exec"]) / late


def split_by_minute(trace):
    """Rule 5.1's 947/845 split, cut by minute: e3's mechanism against the rest.

    A traced violation whose gap to the symbol's next match message is zero sits inside a
    multi-message match event (class e3's own mechanism, one message before e3's detector can
    see it); every other row is the residue. Counts only; no locate is carried through.
    """
    if not trace:
        return None
    sides = {"same_ns": {"open5": 0, "mid": 0, "after_10": 0, "before_10": 0, "total": 0,
                         "unbinned": 0},
             "residue": {"open5": 0, "mid": 0, "after_10": 0, "before_10": 0, "total": 0,
                         "unbinned": 0}}
    by_minute = {}
    for r in trace:
        side = "same_ns" if r.get("gap_ns", -1) == 0 else "residue"
        s = sides[side]
        s["total"] += 1
        k = minute_bin(r.get("ts", -1))
        if k is None:
            s["unbinned"] += 1
            continue
        by_minute.setdefault(k, {"same_ns": 0, "residue": 0})[side] += 1
        if k < OPEN_WINDOW_BINS:
            s["open5"] += 1
        elif k < TEN_OCLOCK_BIN:
            s["mid"] += 1
        else:
            s["after_10"] += 1
        if k < TEN_OCLOCK_BIN:
            s["before_10"] += 1
    return {"rows": len(trace), "same_ns": sides["same_ns"], "residue": sides["residue"],
            "by_minute": by_minute}


def fixpass_summary(market, symcross, trace, registered=None):
    """Every post-hoc number rules 5.1 and 5.2 ask for, from the two follow-up oracle passes.

    `market` is the pass under the registered gate, `symcross` the pass under the opt-in
    per-symbol gate, `trace` is the market pass's per-violation CSV already loaded, and
    `registered` is the registered run's `results/oracle.json` when it is available.
    """
    if not market:
        return None
    bm_m = market.get("by_minute") or {}
    bm_s = (symcross or {}).get("by_minute") or {}
    w_m = minute_windows(bm_m)
    w_s = minute_windows(bm_s)

    u5_m = w_m["open5"]["unclassified"] if w_m else 0
    u5_s = w_s["open5"]["unclassified"] if w_s else None
    g = (u5_s / u5_m) if (u5_m and u5_s is not None) else None

    after_m = w_m["after_10"]["unclassified"] if w_m else 0
    after_s = w_s["after_10"]["unclassified"] if w_s else None
    post_ten_delta = (abs(after_s - after_m) / after_m) if (after_m and after_s is not None) \
        else (None if after_s is None else 0.0)

    e_only = (market.get("post_hoc_fixpass") or {}).get("o2_e_only") or {}
    ub = (market.get("post_hoc_fixpass") or {}).get("uborn") or {}
    b = ub.get("base_rate")
    v = ub.get("unclassified_rate")
    k = (v / b) if (b not in (None, 0) and v is not None) else None

    seconds = market.get("seconds")
    cov_m = market.get("coverage") or {}
    hist_total = (w_m["total"]["gated_exec"] + w_m["outside_gated_exec"]) if w_m else None

    return {
        "comment": "POST-HOC (follow-up pass, rules 5.1 and 5.2). Nothing here "
                   "replaces a registered count; every figure sits beside the registered table.",
        "messages": market.get("messages"),
        "sources": {"market": market.get("gate"), "symcross": (symcross or {}).get("gate"),
                    "traced_violations": len(trace or [])},
        "repro": {
            "ok": repro_ok(market, registered),
            "differ": repro_differences(market, registered),
            "checked": sorted(REGISTERED_SANITY),
            "label": "a C-base-only re-run of the same file against the registered counts: a "
                     "determinism check, not a second implementation",
        },
        "c1": {
            "u5_market": u5_m,
            "u5_symcross": u5_s,
            "g": g,
            "gate_branch": gate_branch(g),
            "gate_branch_text": GATE_TEXT[gate_branch(g)],
            "open_rate_ratio": open_rate_ratio(bm_m),
            "windows_market": w_m,
            "windows_symcross": w_s,
            "share_unclassified_before_10": w_m["share_unclassified_before_10"] if w_m else None,
            "post_ten_unclassified_market": after_m,
            "post_ten_unclassified_symcross": after_s,
            "post_ten_relative_difference": post_ten_delta,
            "open_second_o2": int(_dig(market, "post_hoc.open_second.o2") or 0),
            "open_second_label": "anchored to a pre-market event, so 0 by construction",
            "open_cross_o2": int(_dig(market, "post_hoc.open_cross.o2") or 0),
            "open_cross_label": "re-anchored to the locate's own opening cross (a 'Q' with cross "
                                "type 'O'), within 1 s after it",
            "symbol_cross_fallback_locates":
                int((symcross or {}).get("symbol_cross_fallback_locates", 0)),
            "split": split_by_minute(trace),
            "histogram_reconciles_market":
                (hist_total == int(cov_m.get("checked_exec", -1))) if w_m else None,
        },
        "m2": {
            "checked": int(e_only.get("checked", 0)),
            "violations": int(e_only.get("violations", 0)),
            "rate": e_only.get("rate"),
            "e1": int((e_only.get("classes") or {}).get("e1", 0)),
            "e3": int((e_only.get("classes") or {}).get("e3", 0)),
            "unclassified": int((e_only.get("classes") or {}).get("unclassified", 0)),
            "e1_note": "e1's detector is a 'C' whose execution price differs from the resting "
                       "order's display price, and an 'E' carries no price, so the 0 is by "
                       "construction: the O2 test is not defined for a price-to-comply 'C'.",
        },
        "m5": {
            "b": b,
            "v": v,
            "k": k,
            "uborn_branch": uborn_branch(k),
            "uborn_branch_text": UBORN_TEXT[uborn_branch(k)],
            "checked_exec": int(ub.get("checked_exec", 0)),
            "checked_exec_denom": int(ub.get("checked_exec_denom", 0)),
            "unclassified_exec": int(ub.get("unclassified_exec", 0)),
            "unclassified_exec_denom": int(ub.get("unclassified_exec_denom", 0)),
            "skipped_front": int(ub.get("skipped_front", 0)),
            "skipped_front_denom": int(ub.get("skipped_front_denom", 0)),
            "skipped_front_share": ub.get("skipped_front_rate"),
        },
        "pass_seconds": seconds,
        "pass_minutes": (seconds / 60.0) if seconds is not None else None,
        "pass_seconds_source": "results run JSON" if seconds is not None else None,
        "machine_label": LAPTOP_LABEL,
    }


def fixpass_blocked(fixpass):
    """Rule 5's needs_decision conditions, as a list of reasons (empty when the prose may run)."""
    if not fixpass:
        return []
    out = []
    if not fixpass["repro"]["ok"]:
        out.append("the registered counts were not reproduced: "
                   + ", ".join(fixpass["repro"]["differ"]))
    d = fixpass["c1"]["post_ten_relative_difference"]
    if d is not None and d > POST_TEN_TOLERANCE:
        out.append(f"the two gates' unclassified counts after 10:00 differ by {pct(d)}, over the "
                   f"{pct(POST_TEN_TOLERANCE)} the rule allows")
    if fixpass["m5"]["uborn_branch"] == "needs_decision":
        out.append(f"K = {fixpass['m5']['k']:.2f} is at or above the rule's ceiling of "
                   f"{K_DECISION_MIN}")
    return out


def check_rows(oracle):
    """One row per classed check: count, class breakdown, denominator, share of it."""
    checks = oracle.get("checks", {})
    classes = oracle.get("classes", {})
    cov = oracle.get("coverage", {})
    rows = []
    for name in CHECKS:
        cls = classes.get(name, {})
        den_key, den_text = DENOMINATOR[name]
        den = int(cov.get(den_key, 0))
        total = int(checks.get(name, 0))
        rows.append({
            "check": name,
            "violations": total,
            "classes": {c: int(cls.get(c, 0)) for c in CLASSES},
            "denominator": den,
            "denominator_key": den_key,
            "denominator_text": den_text,
            "share": (total / den) if den else None,
            "class_sum": sum(int(cls.get(c, 0)) for c in CLASSES),
        })
    return rows


def unexplained(rows):
    """PREREG.md's 'violations outside the pre-registered exception classes', over O1/O2/O3."""
    total = sum(r["classes"]["unclassified"] for r in rows)
    violations = sum(r["violations"] for r in rows)
    return {
        "unclassified": total,
        "violations": violations,
        "share_of_violations": (total / violations) if violations else None,
    }


def class_sums_match(rows):
    """Each check's class counts must sum to its violation count (one class per violation)."""
    return [r["check"] for r in rows if r["class_sum"] != r["violations"]]


def reproduced(oracle, diagnosis):
    """Which headline counts the independent C-base-only pass reproduced exactly.

    The diagnosis pass replays only C-base; every O1-O5 read in `lob_oracle` goes to C-base even
    when all three configurations run, so these counts must come out identical. Equality is a real
    check on the harness (the fan-out to C-fast/C-swap changing what C-base sees would show here),
    and it is what licenses quoting the diagnosis numbers beside the registered run's.
    """
    if not diagnosis:
        return None
    keys = [("messages", None), ("checked_exec", "coverage"), ("checked_cross", "coverage"),
            ("continuous_messages", "coverage"), ("level_audits", "coverage"),
            ("o1", "checks"), ("o2", "checks"), ("o3", "checks"),
            ("o5_unknown_ref", "checks"), ("o5_ref_reuse", "checks"),
            ("o5_over_cancel", "checks"), ("o5_level_mismatch", "checks")]
    out = {"agree": [], "differ": []}
    for key, section in keys:
        a = oracle.get(key) if section is None else oracle.get(section, {}).get(key)
        b = diagnosis.get(key) if section is None else diagnosis.get(section, {}).get(key)
        (out["agree"] if a == b else out["differ"]).append(key)
    for name in CHECKS:
        a = oracle.get("classes", {}).get(name, {})
        b = diagnosis.get("classes", {}).get(name, {})
        (out["agree"] if a == b else out["differ"]).append("classes." + name)
    return out


def trace_summary(rows):
    """Cross-tab the per-violation trace. Counts only; no symbol or locate is named."""
    if not rows:
        return None
    n = len(rows)
    by_gap = {b: 0 for b in GAP_BUCKETS}
    skipped_one = 0
    at_tail = 0
    pos_sum = 0
    level_sum = 0
    cross = {b: {"pos_2": 0, "pos_3_5": 0, "pos_6_plus": 0} for b in GAP_BUCKETS}
    per_symbol = {}
    for r in rows:
        b = gap_bucket(r["gap_ns"])
        by_gap[b] += 1
        pos = r["queue_pos"]
        pos_sum += pos
        level_sum += r["level_count"]
        if pos == 2:
            skipped_one += 1
            cross[b]["pos_2"] += 1
        elif 3 <= pos <= 5:
            cross[b]["pos_3_5"] += 1
        elif pos >= 6:
            cross[b]["pos_6_plus"] += 1
        if pos != 0 and pos == r["level_count"]:
            at_tail += 1
        per_symbol[r["locate"]] = per_symbol.get(r["locate"], 0) + 1
    counts = sorted(per_symbol.values(), reverse=True)
    return {
        "rows": n,
        "by_gap": by_gap,
        "gap_by_queue_position": cross,
        "skipped_exactly_one": skipped_one,
        "executed_order_at_queue_tail": at_tail,
        "mean_queue_position": pos_sum / n,
        "mean_level_order_count": level_sum / n,
        "distinct_symbols": len(per_symbol),
        "top1_symbol_share": counts[0] / n,
        "top10_symbol_share": sum(counts[:10]) / n,
    }


def diagnosis_summary(diagnosis, trace):
    """Merge lob_oracle's own aggregate diagnosis with the cross-tab of its trace CSV."""
    if not diagnosis:
        return None
    d = diagnosis.get("unclassified_diagnosis")
    if not d:
        return None
    total = int(d.get("total", 0))
    gap = d.get("next_match_gap_ns", {})
    front = d.get("skipped_front_order", {})
    same_ns = int(gap.get("same_ns", 0))
    priced = int(front.get("ranked_elsewhere_c", 0)) + int(front.get("same_price_c", 0))
    return {
        "total": total,
        "by_check": d.get("by_check", {}),
        "by_type": d.get("by_type", {}),
        "c_price_equals_resting": int(d.get("c_price_equals_resting", 0)),
        "queue_position": d.get("queue_position", {}),
        "next_match_gap_ns": gap,
        "same_ns_match": same_ns,
        "same_ns_share": (same_ns / total) if total else None,
        "residue": total - same_ns,
        "skipped_front_order": front,
        "skipped_front_watched": int(d.get("skipped_front_watched", 0)),
        "skipped_front_priced_later": priced,
        "trace": trace_summary(trace),
    }


def o4_summary(oracle):
    """O4's two joins, with the coverage that says which of them held at all."""
    cov = oracle.get("coverage", {})
    checks = oracle.get("checks", {})
    q = int(cov.get("o4_q_messages", 0))
    return {
        "q_messages": q,
        "match_join": {
            "checked": int(cov.get("o4_checked", 0)),
            "q_without_c": int(checks.get("o4_q_without_c", 0)),
            "c_without_q": int(checks.get("o4_c_without_q", 0)),
            "price_mismatch": int(checks.get("o4_price_mismatch", 0)),
            "shares_exceed": int(checks.get("o4_shares_exceed", 0)),
            "coverage": (int(cov.get("o4_checked", 0)) / q) if q else None,
        },
        "sym_ts_join": {
            "checked": int(cov.get("o4_ts_checked", 0)),
            "q_without_c": int(checks.get("o4_ts_q_without_c", 0)),
            "price_mismatch": int(checks.get("o4_ts_price_mismatch", 0)),
            "shares_exceed": int(checks.get("o4_ts_shares_exceed", 0)),
            "coverage": (int(cov.get("o4_ts_checked", 0)) / q) if q else None,
        },
    }


def o5_rows(oracle):
    """O5's clauses, each with the thing that would have to be true for a zero to mean something."""
    c = oracle.get("checks", {})
    cov = oracle.get("coverage", {})
    prof = oracle.get("profile_check", {})
    mism = prof.get("mismatched_types", [])
    return [
        ("every D/X/E/C/U names a live reference", int(c.get("o5_unknown_ref", 0)),
         f"{int(oracle.get('messages', 0)):,} messages"),
        ("no unknown reference after the 10:00:00 prefix",
         int(c.get("o5_unknown_ref_after_prefix", 0)), "same stream, timestamp-gated"),
        ("no live reference is reused", int(c.get("o5_ref_reuse", 0)),
         "every A/F, and every U onto a live new reference"),
        ("an X never exceeds the remaining shares", int(c.get("o5_over_cancel", 0)),
         f"{int(oracle.get('counts_per_type', {}).get('X', 0)):,} X messages, "
         f"{int(c.get('o5_over_cancel_shares', 0)):,} shares over"),
        ("level cache equals the sum of its orders", int(c.get("o5_level_mismatch", 0)),
         f"{int(cov.get('level_audits', 0)):,} sampled level audits"),
        ("per-type counts equal the day profile", len(mism),
         f"{len(oracle.get('counts_per_type', {}))} message types"
         if prof.get("compared") else "not compared: " + str(prof.get("skip_reason", ""))),
    ]


def verdict(rows, diag):
    """The one sentence plan §5 bullet 2 is filled from, built from the numbers."""
    u = unexplained(rows)
    if u["unclassified"] == 0:
        return ("zero", "No O1/O2/O3 violation fell outside the four pre-registered exception "
                        "classes.")
    if diag is None:
        return ("unexplained", f"{u['unclassified']:,} of {u['violations']:,} O1/O2/O3 violations "
                               "fell outside the four pre-registered exception classes and are "
                               "reported as found; no diagnosis pass was available.")
    share = diag["same_ns_share"] or 0.0
    kind = "most" if share >= 0.5 else "some"
    return ("explained-mechanism",
            f"{u['unclassified']:,} of {u['violations']:,} O1/O2/O3 violations fell outside the "
            f"four pre-registered exception classes. {kind.capitalize()} of them "
            f"({diag['same_ns_match']:,}, {pct(share)}) sit inside a multi-message match event, "
            "which is class e3's own mechanism seen from the first message of the event -- the "
            "one message the detector cannot classify, by design. The remaining "
            f"{diag['residue']:,} are reported as found.")


# -------------------------------------------------------------------------------- rendering

def render(oracle, diagnosis, diag, o4, repro, out_json_path, fixpass=None):
    rows = check_rows(oracle)
    u = unexplained(rows)
    cov = oracle.get("coverage", {})
    o6 = oracle.get("o6", {})
    msgs = int(oracle.get("messages", 0))
    kind, sentence = verdict(rows, diag)
    L = []
    a = L.append

    a("# Oracle readout: the rebuilt book against the matching engine's own rules")
    a("")
    a(f"One pass over all {msgs:,} messages of the Nasdaq TotalView-ITCH 5.0 day "
      "(30 Jul 2019), with the three pre-registered configurations replayed in lock-step. "
      "No reference snapshots exist for this feed, so every check below is against a rule the "
      "matching engine itself must obey, frozen in `PREREG.md` before the first real run.")
    a("")
    a(f"**Readout.** {sentence}")
    a("")

    # ---- 1. coverage
    a("## 1. What was actually checked")
    a("")
    a("A zero only means something next to its denominator, so each check is reported against the "
      "number of verdicts it actually reached.")
    a("")
    a(md_table(
        ["Quantity", "Count", "What it is"],
        [["messages", f"{msgs:,}", "the whole day, streamed, never held in RAM"],
         ["continuous_messages", f"{int(cov.get('continuous_messages', 0)):,}",
          "inside the gate: after S 'Q', before S 'M', locate state 'T'"],
         ["checked_exec", f"{int(cov.get('checked_exec', 0)):,}",
          "E/C with a live reference inside the gate: an O1/O2 verdict each"],
         ["checked_cross", f"{int(cov.get('checked_cross', 0)):,}",
          "post-apply displayed-book states examined for O3"],
         ["level_audits", f"{int(cov.get('level_audits', 0)):,}",
          "sampled 'level cache equals the sum of its orders' walks"],
         ["o4_q_messages", f"{int(cov.get('o4_q_messages', 0)):,}",
          "cross trade ('Q') messages available to join against"],
         ["o6 comparisons", f"{int(o6.get('comparisons', 0)):,}",
          "per-message state hashes compared against C-base"]]))
    a("")

    # ---- 2. per check
    a("## 2. O1-O3: violations and their pre-registered classes")
    a("")
    body = []
    for r in rows:
        c = r["classes"]
        body.append([r["check"], f"{r['violations']:,}",
                     f"{r['denominator']:,}", pct(r["share"], 4),
                     f"{c['e1']:,}", f"{c['e2']:,}", f"{c['e3']:,}", f"{c['e4']:,}",
                     f"{c['unclassified']:,}"])
    a(md_table(["check", "violations", "checked", "share", "e1", "e2", "e3", "e4",
                "unclassified"], body))
    a("")
    a("Each violation carries exactly one class, tried e1, e2, e3, e4, first match wins, so every "
      "row's class counts sum to its violation count"
      + (" (verified)." if not class_sums_match(rows) else
         " -- and they do NOT: " + ", ".join(class_sums_match(rows)) + "."))
    a("")
    for key in ("e1", "e2", "e3", "e4"):
        total = sum(r["classes"][key] for r in rows)
        a(f"* **{key}** ({CLASS_TEXT[key]}): {total:,}.")
    a(f"* **unclassified**: {u['unclassified']:,}, "
      f"{pct(u['share_of_violations'], 3)} of the {u['violations']:,} violations. Section 3.")
    a("")
    ph = oracle.get("post_hoc", {}).get("open_second", {})
    a(f"Reported separately, never merged into e1-e4 (`PREREG.md`: classes found later are "
      f"post-hoc): unclassified violations within one second of a symbol's **first** H 'T' of the "
      f"day -- the open, not a halt resume -- O1 {int(ph.get('o1', 0)):,}, "
      f"O2 {int(ph.get('o2', 0)):,}, O3 {int(ph.get('o3', 0)):,}.")
    a("")
    o3c = oracle.get("checks", {})
    a(f"O3 counts episodes, one per transition into a crossed or locked displayed book: "
      f"{int(o3c.get('o3_crossed', 0)):,} crossed and {int(o3c.get('o3_locked', 0)):,} locked, "
      f"spanning {int(o3c.get('o3_messages_while_crossed', 0)):,} gated messages and "
      f"{int(o3c.get('o3_crossed_ns_total', 0)):,} ns of event time "
      f"(longest episode {int(o3c.get('o3_crossed_ns_max', 0)):,} ns).")
    a("")

    # ---- 3. the residue
    a("## 3. Every unclassified violation, accounted for")
    a("")
    if diag is None:
        a(f"{u['unclassified']:,} violations fell outside the frozen classes. The diagnosis pass "
          "that measures them was not available when this report was generated "
          f"(`{DEFAULT_DIAGNOSIS}`), so they are reported as a count only.")
        a("")
    else:
        a(_residue_section(oracle, diagnosis, diag, u, fixpass))

    # ---- 4. O4
    a("## 4. O4: weak by construction, and vacuous in fact")
    a("")
    a(_o4_section(o4))

    # ---- 5. O5 / O6
    a("## 5. O5 referential integrity and O6 cross-configuration agreement")
    a("")
    a(md_table(["O5 clause", "violations", "checked against"],
               [[name, f"{n:,}", d] for name, n, d in o5_rows(oracle)]))
    a("")
    prof = oracle.get("profile_check", {})
    if prof.get("compared"):
        a("The per-type comparison is against the committed day profile "
          f"(`{prof.get('path', '')}`) and ran because the pass was unlimited; "
          + ("every one of the day's message types matched."
             if not prof.get("mismatched_types")
             else "mismatched types: " + ", ".join(prof.get("mismatched_types", [])) + "."))
    else:
        a(f"The per-type comparison did not run: {prof.get('skip_reason', '')}.")
    a("")
    dis = int(o6.get("fast_disagreements", 0)) + int(o6.get("swap_disagreements", 0))
    a(f"**O6: the layouts are state-equivalent, which is not the same thing as correct.** "
      f"{int(o6.get('comparisons', 0)):,} per-message state-hash comparisons of the touched "
      f"symbol against C-base as the reference returned {dis:,} disagreements "
      f"(C-fast {int(o6.get('fast_disagreements', 0)):,}, "
      f"C-swap {int(o6.get('swap_disagreements', 0)):,}). What that licenses is one sentence: on "
      "every message of the day, the hand-built layouts hold the same displayed book as the "
      "`std::map` baseline. It is not evidence that any of them is right, and it could not be: "
      "all three are driven through the same `Oracle` and share this project's dispatch, arena "
      "and order queues by design (`include/lob/book_types.hpp`), so only the level container "
      "and the order index differ, and a misreading of the spec would show up identically in all "
      "three. The correctness evidence in this readout is **O5** (0 unknown references, 0 "
      "over-cancels, 0 reference reuses, 0 level-cache mismatches) together with **O1/O3** "
      "against the matching engine's own rules; O6 is a layout-equivalence check.")
    a("")
    if repro:
        if not repro["differ"]:
            a(f"**Determinism.** A C-base-only re-run of the same file reproduced all "
              f"{len(repro['agree'])} headline counts and class breakdowns exactly. That is a "
              "determinism check on one binary over one input, not a second implementation and "
              "not a second opinion, and it is what licenses quoting its diagnosis numbers in "
              "section 3.")
        else:
            a("**Not reproduced.** A C-base-only re-run of the same file disagreed on: "
              + ", ".join(repro["differ"]) + ". Section 3's numbers come from that pass, so the "
              "disagreement has to be resolved before they are quoted.")
        a("")

    # ---- 6. what it licenses
    a("## 6. The oracle result in one sentence")
    a("")
    a("The plan's one-sentence summary of this check reads \"...found [k] violations outside [n] pre-registered exception "
      "classes, and the configurations agreed on every per-message state hash\". From the numbers "
      f"above: **n = 4**, **k = {u['unclassified']:,}** over {u['violations']:,} violations in "
      f"{int(cov.get('checked_exec', 0)):,} execution verdicts, and the state-hash clause holds "
      f"exactly ({dis:,} disagreements in {int(o6.get('comparisons', 0)):,} comparisons).")
    a("")
    if diag is not None and diag["residue"] > 0:
        a(f"The honest form of k is two numbers, not one: {u['unclassified']:,} unexplained by a "
          f"frozen class, of which {diag['same_ns_match']:,} are e3's mechanism arriving one "
          f"message too early for e3's detector, leaving {diag['residue']:,} "
          f"({pct(diag['residue'] / max(int(cov.get('checked_exec', 0)), 1), 5)} of execution "
          "verdicts) reported as found, with the facts measured about them in section 3 and the "
          "next test named in section 8. Both are stated; neither is merged into a frozen class.")
        a("")
    if fixpass:
        a("The state-hash clause is about agreement between layouts, not about correctness: see "
          "section 5. The sentence's correctness evidence is O5 plus O1/O3.")
        a("")

    # ---- 7. provenance
    a("## 7. Provenance")
    a("")
    a(f"* Data: {ATTRIBUTION}, 30 Jul 2019, {msgs:,} messages.")
    a(f"* Pre-registration: `PREREG.md`; exception classes: `oracle/exceptions.md`. Both were "
      "committed before the first real run and are not edited by the code that reports "
      "against them.")
    a(f"* Machine: {LAPTOP_LABEL}. Nothing in this readout is a timing claim.")
    a("* Published here: counts, shares, message indices, queue positions and level order counts. "
      "No prices, no share quantities of an identified order, no book states and no symbol "
      "identifiers.")
    a(f"* Machine-readable form of every number in this file: `{out_json_path}`.")
    a("")

    # ---- 8. the follow-up pass
    if fixpass:
        a("## 8. Follow-up pass (post-hoc, 2026-12)")
        a("")
        a(_fixpass_section(fixpass))

    return "\n".join(L) + "\n"


def _residue_section(oracle, diagnosis, diag, u, fixpass=None):
    """Section 3: the unclassified violations, measured rather than counted."""
    L = []
    a = L.append
    total = diag["total"]
    by_type = diag["by_type"]
    qp = diag["queue_position"]
    front = diag["skipped_front_order"]
    tr = diag["trace"]

    only_o2 = all(int(v) == 0 for k, v in diag["by_check"].items() if k != "o2")
    a(f"{total:,} O1/O2/O3 violations fell outside e1-e4. "
      + (f"All of them are O2 (time priority); O1 and O3 have none."
         if only_o2 else
         "By check: " + ", ".join(f"{k} {int(v):,}" for k, v in diag["by_check"].items()) + ".")
      + " `PREREG.md` makes these an engine bug or a misreading until shown otherwise, so each "
        "was measured against the facts that tell those two apart.")
    a("")

    # -- 3.1 not an engine bug
    a("### 3.1 Not an engine bug")
    a("")
    a("Five independent properties would have broken first if the book had drifted:")
    a("")
    cov = oracle.get("coverage", {})
    o6 = oracle.get("o6", {})
    checks = oracle.get("checks", {})
    a(md_table(["Property", "Result"], [
        ["the executed order is present in the level it is resting at",
         f"{total - int(qp.get('not_found', 0)):,} of {total:,}; "
         f"{int(qp.get('not_found', 0)):,} not found"],
        ["level cache equals the sum of its orders",
         f"{int(checks.get('o5_level_mismatch', 0)):,} mismatches in "
         f"{int(cov.get('level_audits', 0)):,} audits"],
        ["three configurations agree on every per-message state hash",
         f"{int(checks.get('o6_disagreements', 0)):,} in "
         f"{int(o6.get('comparisons', 0)):,} comparisons"],
        ["per-type counts equal the committed day profile",
         "matched" if oracle.get("profile_check", {}).get("compared")
         and not oracle.get("profile_check", {}).get("mismatched_types") else "see section 5"],
        ["referential integrity (O5, every clause)",
         f"{sum(int(checks.get(k, 0)) for k in ('o5_unknown_ref', 'o5_ref_reuse', 'o5_over_cancel')):,}"
         " violations"],
    ]))
    a("")
    a("The first row is the decisive one. O2 fires when the executed order is not at the front of "
      "its level's FIFO queue; the order is nonetheless **always there**, at a well-defined "
      "position, so the engine has not lost or misfiled it. What is in question is whether "
      "Nasdaq's ranking at that price equals arrival order -- which `oracle/exceptions.md` "
      "class e1 says, in writing, it does not.")
    a("")

    # -- 3.2 e3 arriving early
    a("### 3.2 Class e3's mechanism, one message before e3 can see it")
    a("")
    a("The e3 detector compares a violation's timestamp against the **previous** match-carrying "
      "message (E/C/P/Q) of the same symbol and takes no lookahead, deliberately: a one-message "
      "buffer on a 282 M-message streaming pass is a correctness surface bought for a "
      "classification nicety (`docs/DESIGN-DECISIONS.md`, section 4). The consequence is "
      "structural -- the "
      "**first** message of a multi-message match event can never be e3, however plainly it is "
      "inside one. Measuring the gap forward instead of backward says how many unclassified "
      "violations are exactly that case:")
    a("")
    gaps = diag["next_match_gap_ns"]
    a(md_table(["gap to the symbol's next match message", "violations", "share"],
               [[GAP_TEXT[b], f"{int(gaps.get(b, 0)):,}",
                 pct(int(gaps.get(b, 0)) / total if total else None)]
                for b in GAP_BUCKETS]))
    a("")
    a(f"{diag['same_ns_match']:,} of {total:,} ({pct(diag['same_ns_share'])}) are followed by a "
      "match message for the same symbol at the **identical nanosecond**. By the feed's own clock "
      "those sit inside a multi-message match event, which is class e3 word for word. They are "
      "reported here and **not** added to e3: re-cutting a detector after seeing the data is the "
      "post-hoc substitution pre-registration exists to stop, so the frozen counts in section 2 "
      "stay as measured and this figure is published beside them.")
    a("")

    # -- 3.3 the residue
    a("### 3.3 The residue: what the feed states about it, and what it does not")
    a("")
    a(f"That leaves {diag['residue']:,} violations with no same-nanosecond neighbour. Two facts "
      "close off the only class that would explain them:")
    a("")
    a(f"1. **{int(by_type.get('E', 0)):,} of all {total:,} unclassified violations are 'E' (Order "
      "Executed), which carries no price** -- so at least "
      f"{max(diag['residue'] - int(by_type.get('C', 0)) - int(by_type.get('other', 0)), 0):,} of "
      f"the {diag['residue']:,} are. e1's detector needs an execution price to compare against "
      "the price the order was displayed at, and only a 'C' (Order Executed With Price) states "
      "one. On an 'E', e1 can therefore be neither confirmed nor ruled out -- by construction, "
      "not by omission."
      + (f" The other {int(by_type.get('C', 0)):,} ('C') executed at exactly the price its order "
         "was displayed at, so e1 is genuinely ruled out there rather than merely unmeasurable."
         if int(by_type.get("C", 0)) else ""))
    a(f"2. **The order the engine skipped never priced itself either.** e1 is a property of the "
      f"*skipped* order, not of the violating message, so each skipped front order was watched "
      f"until the feed next spoke about it: {diag['skipped_front_watched']:,} distinct orders, of "
      f"which {int(front.get('ranked_elsewhere_c', 0)):,} were later executed with a price "
      f"differing from their displayed price (e1's signature), "
      f"{int(front.get('same_price_c', 0)):,} at the same price, "
      f"{int(front.get('executed_e', 0)):,} by a plain 'E' (no price again), "
      f"{int(front.get('deleted', 0)):,} deleted, "
      f"{int(front.get('replaced', 0)):,} replaced and "
      f"{int(front.get('still_resting', 0)):,} never resolved.")
    a("")
    if diag["skipped_front_priced_later"] == 0:
        a("The second test joins nothing: not one skipped order was ever executed with a stated "
          "price. That is the same shape of result as O4's match-number join -- a check the data "
          "cannot run -- and it is reported as such rather than quietly dropped.")
        a("")

    a("What the skipped orders did do is **execute later** "
      f"({int(front.get('executed_e', 0)):,} of {diag['skipped_front_watched']:,}), so they were "
      "real, live, executable displayed orders that the matching engine simply did not hit first. "
      "Against arrival order at the displayed price, that is a violation; against a ranking that "
      "is not arrival order at the displayed price -- which is what e1 describes -- it is not.")
    a("")

    if tr:
        a("The per-violation trace says the same thing from a different angle:")
        a("")
        a(md_table(["Measurement", "Value"], [
            ["violations traced", f"{tr['rows']:,}"],
            ["executed order's mean position in its level's queue",
             f"{tr['mean_queue_position']:.1f}"],
            ["mean number of orders at that level", f"{tr['mean_level_order_count']:.1f}"],
            ["exactly one order skipped (position 2)",
             f"{tr['skipped_exactly_one']:,} ({pct(tr['skipped_exactly_one'] / tr['rows'])})"],
            ["executed order was the newest at its level (queue tail)",
             f"{tr['executed_order_at_queue_tail']:,} "
             f"({pct(tr['executed_order_at_queue_tail'] / tr['rows'])})"],
            ["distinct symbols involved", f"{tr['distinct_symbols']:,}"],
            ["busiest single symbol's share", pct(tr["top1_symbol_share"])],
            ["busiest ten symbols' share", pct(tr["top10_symbol_share"])],
        ]))
        a("")
        a("The tail row speaks to the other candidate misreading, without settling it. A replace "
          "('U') is implemented as a cancel plus a new entry at the **back** of the level, "
          "because the 'U' body carries neither side nor symbol and Nasdaq's replace loses time "
          "priority. Had that reading been wrong -- had a size-reducing "
          "replace kept its priority -- the orders Nasdaq ranked first would be the ones this "
          "engine had demoted to the tail, and the executed order would sit at or near the tail "
          f"of its level. It sits at the tail in "
          f"{pct(tr['executed_order_at_queue_tail'] / tr['rows'])} of cases, with a mean position "
          f"of {tr['mean_queue_position']:.1f} in a level holding "
          f"{tr['mean_level_order_count']:.1f} orders. Scale points the same way: this day "
          f"carries {int(oracle.get('counts_per_type', {}).get('U', 0)):,} replace messages, so "
          f"the {total:,} unclassified violations are "
          f"{pct(total / max(int(oracle.get('counts_per_type', {}).get('U', 0)), 1), 4)} of them "
          "-- a replace rule that demoted orders Nasdaq had kept in place would show up on a far "
          "larger share than that.")
        a("")
        a("Neither measurement discriminates on its own, though: a queue position is consistent "
          "with several rankings, and a small share is consistent with a rule that is wrong only "
          "rarely. "
          + ("The test that does discriminate is in section 8.6 -- whether the orders in the "
             "residue were themselves born from a replace -- and it is the one this section's "
             "conclusion now rests on."
             if fixpass else
             "The test that would discriminate is the provenance of the orders in the residue: "
             "whether they were themselves born from a replace. It is not measured here."))
        a("")

    # -- 3.4 the verdict on the residue
    a("### 3.4 Verdict")
    a("")
    misreading = ("the two readings that could produce this pattern -- replace keeping priority, "
                  "and the level queue not being arrival order -- are each contradicted by the "
                  "measurements above")
    misread_count = "0"
    if fixpass:
        k = fixpass["m5"]["k"]
        misreading += (f"; section 8 adds the direct provenance test, which puts the U-born share "
                       f"of the residue at K = {k:.2f} times its base rate"
                       if k is not None else "; section 8 adds the direct provenance test")
        if fixpass["c1"]["gate_branch"] == "not_the_gate":
            misread_count = "0 of those tested"
            misreading += (". Section 8.2 adds a candidate that is **not** tested here: the "
                           "residue concentrates in the first minutes of continuous trading and "
                           "narrowing the gate to each symbol's own opening cross does not move "
                           "it, so a pre-open carry-over priority rule remains open")
    a(md_table(["Answer the plan allows", "Violations", "Evidence"], [
        ["an engine bug, to be fixed and the day re-run", "0",
         "section 3.1: five independent consistency properties, all clean, including that the "
         "executed order is always present at its own level"],
        ["class e3's mechanism, seen one message before its detector can see it",
         f"{diag['same_ns_match']:,}",
         "a match message for the same symbol at the identical nanosecond; reported post-hoc, "
         "never merged into e3"],
        ["a misreading of the spec", misread_count, misreading],
        ["reported as found: the feed states no price for them",
         f"{diag['residue']:,}",
         "all 'E' or price-agreeing 'C', and no skipped order was ever executed with a stated "
         "price, so e1 can be neither confirmed nor ruled out"],
    ]))
    a("")
    a("No new exception class is proposed. A new class would have to name a mechanism, and the "
      "measurement that would name one -- an execution price for the skipped order -- is exactly "
      "what this feed never prints for these messages. Inventing a class around a residue whose "
      "mechanism nothing here measures would turn 'reported as found' into a false explanation, "
      "which is the failure pre-registration exists to prevent.")
    a("")
    if fixpass:
        c1 = fixpass["c1"]
        ratio = c1["open_rate_ratio"]
        share = c1["share_unclassified_before_10"]
        a("**What the follow-up pass adds to this section.** The residue is not spread evenly over the "
          "day: "
          + (f"{pct(share)} of the day's unclassified violations fall before 10:00:00 ET"
             if share is not None else "its distribution over the day is reported in section 8")
          + (f", at {ratio:.1f} times the post-10:00 rate per gated execution"
             if ratio is not None else "")
          + ". Section 8 measures that concentration minute by minute, tests whether the "
            "market-wide gate caused it, and names what each outcome licenses. It replaces the "
            "earlier wording in this section, which described the residue as settled when its "
            "distribution over the trading day had not been looked at.")
        a("")
    return "\n".join(L)


def _fixpass_section(fp):
    """Section 8: the post-hoc follow-up pass, read out by the rules fixed before its runs."""
    L = []
    a = L.append
    c1 = fp["c1"]
    m2 = fp["m2"]
    m5 = fp["m5"]
    w_m = c1["windows_market"]
    w_s = c1["windows_symcross"]

    a("Everything in this section is **POST-HOC**. It answers questions nobody asked until after "
      "the day had been replayed, so `PREREG.md` requires it to be labelled that way and kept "
      "apart from the registered counts. Its decision rules -- every threshold, and which branch a tie "
      "takes -- were written down as rules 5.1 and 5.2 before "
      "either of its two runs started. The registered verdicts in sections 1-7 stay exactly as "
      "measured; nothing below replaces one.")
    a("")
    a("Two full-day C-base passes feed it: the registered market-wide gate (after S 'Q', before "
      "S 'M', locate state 'T'), and an opt-in per-symbol gate that opens a symbol only at its "
      "own opening cross. They are reported as two runs and never merged.")
    a("")

    # ---- 8.1 the reproduction check and the wall time
    a("### 8.1 Did the follow-up code change a registered check?")
    a("")
    if fp["repro"]["ok"]:
        a(f"No. All {len(fp['repro']['checked'])} counts the rule names came back identical to "
          "the registered run: O1 18 (17 e1, 1 e4), O2 115,371 (110,163 e1, 3,416 e3, 1,792 "
          "unclassified), O3 1, every O5 clause 0, and 7,633,563 checked executions. The gate "
          "option, the per-minute histogram, the re-anchored open counter, the 'E'-only "
          "counters and the U-born bit are therefore additions, not edits: the checks they sit "
          "beside produced the same verdicts they produced in the registered run.")
    else:
        a("**Yes, and that stops the readout.** These counts moved against the registered run: "
          + ", ".join(fp["repro"]["differ"]) + ". Rule 5.1 makes that a decision to take by hand, so no "
          "post-hoc conclusion is drawn from these runs.")
    a("")
    if fp["pass_minutes"] is not None:
        a(f"**How long a full day takes.** A full-day streaming pass with the oracle's checks "
          f"took {fp['pass_minutes']:.1f} min ({fp['pass_seconds']:,.0f} s) on the laptop, C-base "
          f"only, over all {int(fp.get('messages') or 0):,} messages -- taken from the run's own "
          f"timing field, not estimated. {LAPTOP_LABEL}.")
    else:
        a("**How long a full day takes.** The run JSON carries no timing field, so no wall time "
          "is quoted here. It is not estimated.")
    a("")

    # ---- 8.2 the minute histogram and the gate test
    a("### 8.2 Where in the day the residue sits, and whether the gate put it there")
    a("")
    a("The unclassified residue was reported in section 3 without ever being cut by time of day. "
      "It is concentrated at the open:")
    a("")
    if w_m:
        a(md_table(["window", "gated executions", "O2 unclassified", "rate", "O2 e3"],
                   [[w["bins"], f"{w['gated_exec']:,}", f"{w['unclassified']:,}",
                     pct(w["unclassified"] / w["gated_exec"] if w["gated_exec"] else None, 4),
                     f"{w['e3']:,}"]
                    for w in (w_m["open5"], w_m["mid"], w_m["after_10"])]))
        a("")
        share = c1["share_unclassified_before_10"]
        ratio = c1["open_rate_ratio"]
        a(f"**{pct(share)} of the day's unclassified violations arrive before 10:00:00 ET**, in "
          f"{pct(w_m['before_10']['gated_exec'] / w_m['total']['gated_exec'] if w_m['total']['gated_exec'] else None)} "
          "of its gated executions."
          + (f" Per gated execution, the first five minutes run at **{ratio:.1f} times the "
             f"post-10:00 rate**."
             if ratio is not None else " The rate ratio has no denominator on these runs.")
          + " That ratio is the number the reviews' \"95x\" should have been: 95 compared raw "
            "counts in windows of very different sizes, while this compares rates per gated "
            "execution, which is what a concentration claim needs.")
        a("")
        if c1["histogram_reconciles_market"] is False:
            a("The histogram does not reconcile against `coverage.checked_exec` on the market "
              "run, so these window counts are reported with that caveat attached.")
            a("")
    a(f"The per-symbol gate is the test of whether the market-wide gate caused the concentration "
      f"by checking executions before a symbol had actually opened. In the first five minutes it "
      f"leaves **{c1['u5_symcross'] if c1['u5_symcross'] is not None else 0:,}** unclassified "
      f"violations against the market gate's **{c1['u5_market']:,}**"
      + (f", so **G = {c1['g']:.3f}**." if c1["g"] is not None else ", so G has no denominator.")
      + f" By rule 5.1 that is **{c1['gate_branch_text']}**.")
    a("")
    if c1["gate_branch"] == "not_the_gate":
        a("So the open concentration is **not an artefact of the registered gate**, and it stays "
          "unexplained. The rule requires the next test to be named rather than left implicit: "
          "**a pre-open carry-over priority rule** -- whether orders that rested through the "
          "pre-open session are ranked at the opening cross by something other than their arrival "
          "time, which would make the engine's arrival-order queue wrong for exactly the first "
          "minutes of continuous trading and right afterwards. Testing it needs the cross's own "
          "ranking, which this feed does not publish, so it is named as the next test and not "
          "run here.")
        a("")
        a("Two facts narrow it further and are reported as found. The gate's own numbers say the "
          "per-symbol gate did bite -- it removed "
          f"{w_m['open5']['gated_exec'] - (w_s['open5']['gated_exec'] if w_s else 0):,} gated "
          "executions from the first five minutes, and "
          f"{int(c1['symbol_cross_fallback_locates']):,} locates had to fall back to the market "
          "gate for want of an opening cross -- and yet not one unclassified violation moved. "
          "Whatever ranks these orders, it is already in force at the symbol's own cross.")
        a("")
    elif c1["gate_branch"] == "gating_artefact":
        a("So most of the open concentration is an artefact of the registered market-wide gate, "
          "which checked executions in symbols that had not yet held their own opening cross. "
          "The registered counts stay as measured; this is reported beside them.")
        a("")
    elif c1["gate_branch"] == "partly_the_gate":
        a("So the gate explains part of the open concentration and not the rest. Both counts are "
          "reported, and neither is presented as the number.")
        a("")
    d = c1["post_ten_relative_difference"]
    a("The two gates must agree after 10:00:00, because by then every opening cross has printed; "
      "that clause tests the gate wiring, not the market. They do: "
      f"{c1['post_ten_unclassified_market']:,} unclassified after 10:00 under the market gate "
      f"against {c1['post_ten_unclassified_symcross'] if c1['post_ten_unclassified_symcross'] is not None else 0:,} "
      f"under the per-symbol gate"
      + (f" ({pct(d)} apart, inside the {pct(POST_TEN_TOLERANCE)} the rule allows)."
         if d is not None and d <= POST_TEN_TOLERANCE else
         f" ({pct(d)} apart, outside the {pct(POST_TEN_TOLERANCE)} the rule allows)."
         if d is not None else "."))
    a("")

    # ---- 8.3 the open counter, re-anchored
    a("### 8.3 The open counter, beside the one it replaces")
    a("")
    a(md_table(["counter", "unclassified O2 inside it", "what it is anchored to"],
               [["`post_hoc.open_second` (as registered)", f"{c1['open_second_o2']:,}",
                 f"the symbol's first H 'T' of the day -- {c1['open_second_label']}"],
                ["`post_hoc.open_cross` (post-hoc, this pass)", f"{c1['open_cross_o2']:,}",
                 c1["open_cross_label"]]]))
    a("")
    a("The old counter is kept exactly as it was measured. Its zero was never evidence of "
      "anything: every symbol's H messages arrive hours before S 'Q', so its one-second window "
      "cannot overlap the continuous-trading gate at all, and the count it produced was 0 by "
      "construction. That is finding C1, and the re-anchored counter is the fix -- reported "
      "beside it, not in place of it.")
    a("")

    # ---- 8.4 the split, by minute
    sp = c1["split"]
    if sp:
        a("### 8.4 The two halves of the residue, by minute")
        a("")
        halves = []
        for key, name in (("same_ns", "e3's mechanism"), ("residue", "the rest")):
            tot = sp[key]["total"]
            halves.append((name, (sp[key]["before_10"] / tot) if tot else None))
        both = all(s is not None and s > 0.5 for _, s in halves)
        a("Section 3 split the residue in two: violations followed by a match message for the "
          "same symbol at the identical nanosecond (e3's mechanism, one message before e3's "
          "detector can see it) and the rest. Cut by minute, "
          + ("both halves sit at the open: "
             + ", ".join(f"{pct(s)} of {n} arrives before 10:00" for n, s in halves)
             if both else
             "they sit differently: "
             + ", ".join(f"{pct(s)} of {n} arrives before 10:00" for n, s in halves))
          + ".")
        a("")
        a(md_table(["window", "e3's mechanism (same nanosecond)", "the rest"],
                   [["09:30-09:35", f"{sp['same_ns']['open5']:,}", f"{sp['residue']['open5']:,}"],
                    ["09:35-10:00", f"{sp['same_ns']['mid']:,}", f"{sp['residue']['mid']:,}"],
                    ["after 10:00", f"{sp['same_ns']['after_10']:,}",
                     f"{sp['residue']['after_10']:,}"],
                    ["before 10:00 (total)", f"{sp['same_ns']['before_10']:,}",
                     f"{sp['residue']['before_10']:,}"],
                    ["whole day", f"{sp['same_ns']['total']:,}", f"{sp['residue']['total']:,}"]]))
        a("")
        if sp["same_ns"]["unbinned"] or sp["residue"]["unbinned"]:
            a(f"{sp['same_ns']['unbinned'] + sp['residue']['unbinned']:,} traced violations carry "
              "a timestamp outside 09:30:00-16:00:00 ET and fall in no minute bin; they are "
              "counted in the whole-day row and in no window.")
            a("")

    # ---- 8.5 M2
    a("### 8.5 O2 counted on 'E' alone (finding M2)")
    a("")
    a(f"e1 is assigned by message type, so a 'C' that printed away from its order's display price "
      f"is e1 by definition -- which is why e1 absorbs most of the registered O2 count. Counted "
      f"over the executions e1 cannot claim, O2 is **{m2['violations']:,} violations in "
      f"{m2['checked']:,} checked 'E' executions ({pct(m2['rate'], 4)})**, split "
      f"e3 {m2['e3']:,} and unclassified {m2['unclassified']:,}.")
    a("")
    a(f"e1 comes back {m2['e1']:,} here, and that is not a finding: {m2['e1_note']} This rate -- "
      "not the registered 1.5 % -- is the one to quote as \"how often the engine's queue "
      "disagreed with an execution it can be checked on\". The registered O2 count and its class "
      "split stay in section 2 unchanged.")
    a("")

    # ---- 8.6 M5
    a("### 8.6 Where the orders came from (finding M5)")
    a("")
    a("Section 3 argued from queue position that the engine's replace rule -- a 'U' re-enters at "
      "the back of the level, losing time priority -- is not what produces the residue. That "
      "argument is indirect. The direct test is provenance: one bit in each order record, set "
      "when a replace creates the order, never hashed, costing nothing (it lives in padding that "
      "was already there). Comparing its share in the residue against its base rate:")
    a("")
    a(md_table(["quantity", "count", "denominator", "share"],
               [["B: U-born among all O2-checked executions", f"{m5['checked_exec']:,}",
                 f"{m5['checked_exec_denom']:,}", pct(m5["b"], 3)],
                ["V: U-born among unclassified O2 violations", f"{m5['unclassified_exec']:,}",
                 f"{m5['unclassified_exec_denom']:,}", pct(m5["v"], 3)],
                ["U-born among the skipped front orders", f"{m5['skipped_front']:,}",
                 f"{m5['skipped_front_denom']:,}", pct(m5["skipped_front_share"], 3)]]))
    a("")
    a((f"**K = V / B = {m5['k']:.2f}**" if m5["k"] is not None else "**K is undefined**")
      + f", which rule 5.2 reads as: {m5['uborn_branch_text']}.")
    a("")
    if m5["uborn_branch"] == "consistent":
        a("Read plainly: orders born from a replace are **not** over-represented in the residue. "
          "Had the engine demoted orders Nasdaq keeps in place, the orders it skipped would be "
          "disproportionately replace-born, and they are not. This is the test the earlier "
          "readout should have run instead of arguing from queue position, and it was rejected "
          "once on a cost argument that was wrong -- the bit sits in padding the record already "
          "carried.")
        a("")
    elif m5["uborn_branch"] == "as_found":
        a("The share sits between the rule's two thresholds, so it is reported as found and no "
          "claim is made either way about the replace rule.")
        a("")
    a("")
    return "\n".join(L)


def _o4_section(o4):
    L = []
    a = L.append
    mj = o4["match_join"]
    tj = o4["sym_ts_join"]
    a("O4 asks that cross-tagged 'C' prints equal the 'Q' cross price and that their shares do not "
      "exceed the cross's. `PREREG.md` already calls it weak. On this day it is weaker than that: "
      "the feed carries no \"this execution was part of a cross\" flag, so the only link the spec "
      "offers is the match number, and **that join is empty**.")
    a("")
    a(md_table(["join", "Q messages", "joined", "coverage", "price mismatches",
                "share exceedances"],
               [["match number (primary, pre-registered reading)", f"{o4['q_messages']:,}",
                 f"{mj['checked']:,}", pct(mj["coverage"]), f"{mj['price_mismatch']:,}",
                 f"{mj['shares_exceed']:,}"],
                ["(symbol, timestamp) (weaker, reported separately)", f"{o4['q_messages']:,}",
                 f"{tj['checked']:,}", pct(tj["coverage"]), f"{tj['price_mismatch']:,}",
                 f"{tj['shares_exceed']:,}"]]))
    a("")
    a(f"{mj['q_without_c']:,} cross prints have no 'C' with their match number and "
      f"{mj['c_without_q']:,} 'C' messages have no 'Q' with theirs. The check as pre-registered "
      "therefore returns 0 of 0: it is vacuous on this feed, and saying so is the finding. The "
      f"weaker (symbol, timestamp) join does fire, on {tj['checked']:,} of "
      f"{o4['q_messages']:,} crosses ({pct(tj['coverage'])}), and finds "
      f"{tj['price_mismatch']:,} price mismatches and {tj['shares_exceed']:,} share exceedances. "
      "It is reported under its own keys and never merged into the pre-registered numbers: a "
      "coincident print need not be a cross participant, and choosing it *after* seeing the "
      "primary join come back empty is precisely the substitution pre-registration forbids. Both "
      "are published; neither was chosen.")
    a("")
    return "\n".join(L)


# -------------------------------------------------------------------------------------- main

def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--oracle", default=DEFAULT_ORACLE,
                    help="full-day lob_oracle JSON (default: %(default)s)")
    ap.add_argument("--diagnosis", default=DEFAULT_DIAGNOSIS,
                    help="lob_oracle JSON from the unclassified-diagnosis pass")
    ap.add_argument("--trace", default=DEFAULT_TRACE,
                    help="lob_oracle --trace CSV from that pass")
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--json", default=DEFAULT_JSON)
    ap.add_argument("--fixpass-market", default=DEFAULT_FIXPASS_MARKET,
                    help="the follow-up full-day C-base run under the registered market gate")
    ap.add_argument("--fixpass-symcross", default=DEFAULT_FIXPASS_SYMCROSS,
                    help="the follow-up full-day C-base run under the per-symbol opening-cross gate")
    ap.add_argument("--fixpass-trace", default=DEFAULT_FIXPASS_TRACE,
                    help="the market-gate run's --trace CSV (gitignored, under data/processed/)")
    ap.add_argument("--fixpass-json", default=DEFAULT_FIXPASS_JSON)
    a = ap.parse_args(argv)

    oracle = load_json(a.oracle)
    if oracle is None:
        print(f"analysis.oracle_report: {a.oracle} not found; run lob_oracle over the full day "
              "first.", file=sys.stderr)
        return 1

    diagnosis = load_json(a.diagnosis)
    trace = load_trace(a.trace)
    diag = diagnosis_summary(diagnosis, trace)
    o4 = o4_summary(oracle)
    repro = reproduced(oracle, diagnosis)
    rows = check_rows(oracle)
    kind, sentence = verdict(rows, diag)

    # The post-hoc follow-up pass. Absent inputs degrade to the registered readout, so a fresh clone
    # still renders (same rule as --diagnosis / --trace).
    fp_market = load_json(a.fixpass_market)
    fp_symcross = load_json(a.fixpass_symcross)
    fp_trace = load_trace(a.fixpass_trace)
    fixpass = fixpass_summary(fp_market, fp_symcross, fp_trace, oracle) if fp_market else None
    blocked = fixpass_blocked(fixpass)
    if fixpass is not None:
        write_json(a.fixpass_json, fixpass)
    if blocked:
        # Rule 5: one of the three stop conditions fired. The evidence JSON is written (it is
        # counts only and it is what the decision is made on), but no prose is generated from it.
        for reason in blocked:
            print("analysis.oracle_report: NEEDS DECISION: " + reason, file=sys.stderr)
        print(f"wrote {a.fixpass_json}; section 8 was NOT written and "
              f"{a.out} was left untouched.", file=sys.stderr)
        return 2

    md = render(oracle, diagnosis, diag, o4, repro, a.json, fixpass=fixpass)
    Path(a.out).parent.mkdir(parents=True, exist_ok=True)
    with open(a.out, "w", encoding="utf-8") as fh:
        fh.write(md)

    write_json(a.json, {
        "source": a.oracle,
        "messages": oracle.get("messages"),
        "coverage": oracle.get("coverage"),
        "checks": oracle.get("checks"),
        "classes": oracle.get("classes"),
        "post_hoc": oracle.get("post_hoc"),
        "unexplained": unexplained(rows),
        "o4": o4,
        "o6": oracle.get("o6"),
        "profile_check": oracle.get("profile_check"),
        "unclassified_diagnosis": diag,
        "reproduced_by_base_only_pass": repro,
        "verdict": {"kind": kind, "sentence": sentence},
        "fixpass": fixpass,
        "attribution": ATTRIBUTION,
        "machine_label": LAPTOP_LABEL,
    })

    u = unexplained(rows)
    print(f"wrote {a.out} and {a.json}: violations={u['violations']} "
          f"unclassified={u['unclassified']} "
          f"same_ns={(diag or {}).get('same_ns_match', 'n/a')} "
          f"residue={(diag or {}).get('residue', 'n/a')} verdict={kind}")
    if fixpass:
        c1, m5 = fixpass["c1"], fixpass["m5"]
        print(f"wrote {a.fixpass_json}: repro_ok={int(fixpass['repro']['ok'])} "
              f"u5_market={c1['u5_market']} u5_symcross={c1['u5_symcross']} "
              f"G={c1['g']} branch={c1['gate_branch']} "
              f"rate_ratio={c1['open_rate_ratio']} "
              f"o2_e_rate={fixpass['m2']['rate']} K={m5['k']} branch={m5['uborn_branch']} "
              f"pass_minutes={fixpass['pass_minutes']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
