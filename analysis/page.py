"""The static results page, counts only.

    python3 -m analysis.page build      # writes docs/data/*.json (+ the offline loader) from results/
    python3 -m analysis.page check      # the publishing gate; exits 1 on a violation

`build` reads **only** `results/` and writes one JSON file per section of `docs/index.html`, plus
`docs/data/page-data.js`, which is the same payload wrapped in one assignment so the page works
from a `file://` URL with no server and no CDN (Chrome blocks `fetch()` of a relative path from
`file://`; a classic `<script src>` is not blocked). `docs/index.html` itself is hand-written and
static: it hardcodes no measured number, so a number can only change by re-running `build`.

`check` is the mechanical half of PREREG.md's publishing rule (D2, D3). It fails if `docs/`
carries a price field, a book level, any file from the private replay folder, or is missing the
attribution, the laptop label (when laptop numbers are on the page) or the Nasdaq permission line.
Two gates do the price/book work:

* **every key in every published data file must be on a reviewed allowlist** (`DECLARED`), so a
  field nobody vetted cannot reach `docs/` even if a later change adds it upstream; and
* **no key anywhere in `docs/` may contain a price or book token** (`BANNED_TOKENS`), which also
  covers hand-written files the allowlist does not describe.

The one exemption is the simulated order book: it is a random walk with no input from `results/`,
it lives inside a delimited region of `docs/index.html`, and the region must carry the label
"simulated, not market data" or the check fails. Everything else in `docs/` is scanned.

THE FOLLOW-UP PASS rewrote the first screen and moved the page's headline onto the post-hoc
benchmark:

* a plain-language lede before any technical term, three hero tiles (`hero_tiles`) whose middle one
  is chosen by rule 5.3's case -- read from `fixpass.headline_case`, never recomputed here -- and a
  three-line glossary. No internal code, run id or per-second headroom figure appears on the hero;
* the Nasdaq permission line says who asked whom (A #7);
* the speed numbers, the latency percentiles and the strip's replay figures come from the run that
  reads the top of the book inside the timed loop (`results/bench_wsl2_bbo*.json`, M3/A #8).
  The registered run (`results/bench_wsl2.json`) still supplies E-P1..E-P4's verdicts, which were
  measured on the registered workload and are labelled "update path only" wherever they show.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import re
import sys
from pathlib import Path

from analysis.bench import twobytwo_wording
from analysis.common import ATTRIBUTION, MIDAS_CITATION
from analysis.report import headline_case

# --------------------------------------------------------------------------------- constants

LAPTOP_LABEL = "WSL2 laptop, shared with other jobs: development numbers, not the headline"
SIM_LABEL = "simulated, not market data"

# D3: I emailed Nasdaq on 2026-07-03 and no reply has arrived. The line is published verbatim
# until that changes; --nasdaq-status is how it is changed deliberately rather than by editing
# prose.
#
# The wording is audit finding A #7, fixed in the follow-up pass: the old line read
# "Nasdaq asked 2026-07-03 for permission", which inverts who asked whom. I asked Nasdaq.
NASDAQ_LINE = {
    "pending": "A replay of individual orders is built but kept private until Nasdaq approves "
               "publishing it (asked 2026-07-03; reply pending). Everything here is counts only.",
    "declined": "A replay of individual orders is built but stays private: Nasdaq was asked on "
                "2026-07-03 to approve publishing it and declined. Everything here is counts only.",
    "granted": "A replay of individual orders is built, and Nasdaq approved publishing it in "
               "writing (asked 2026-07-03); the replay is published.",
}

DOCS = Path("docs")
DATA = DOCS / "data"
PRIVATE = Path("data/processed/private")

SRC_MIDAS = "results/midas_reconcile.json"
SRC_ORACLE = "results/oracle_report.json"
SRC_STRIP = "results/strip/strip_summary.json"
SRC_STRIP_CSV = "results/strip/strip_{sym}.csv"
SRC_BENCH_WSL2 = "results/bench_wsl2.json"
SRC_BENCH_NARVAL = "results/narval/bench_narval.json"
SRC_RUNS_WSL2 = "results/bench_wsl2_runs"   # the registered per-round latency runs (update path only)
# The follow-up pass's benchmark (rule 5.3): the same workload with the top of the book read
# inside the timed loop. These carry the page's headline numbers; results/bench_wsl2.json stays as
# the registered run and keeps the E-P1..E-P4 verdicts, which were measured without the read.
SRC_BENCH_BBO = "results/bench_wsl2_bbo.json"
SRC_BENCH_BBO_LAT = "results/bench_wsl2_bbo_latency.json"
SRC_RUNS_BBO_LAT = "results/bench_wsl2_bbo_latency_runs"

CONFIG_LABEL = {
    "base": "C-base: std::map levels + std::unordered_map index",
    "fast": "C-fast: flat window + overflow map, open-addressing index",
    "swap": "C-swap: C-base with only the order index replaced",
    "winstd": "winstd: C-fast with only the order index replaced back",
}
CONFIG_SHORT = {"base": "C-base", "fast": "C-fast", "swap": "C-swap", "winstd": "winstd"}
CHECK_LABEL = {
    "o1": "O1 execution-at-touch",
    "o2": "O2 time priority",
    "o3": "O3 crossed or locked",
}

SIM_START = "SIMULATED-BOOK-START"
SIM_END = "SIMULATED-BOOK-END"
GENERATED_JS = DATA / "page-data.js"
JS_PREFIX = "/* generated by `python3 -m analysis.page build` -- do not edit by hand */\nwindow.LOB_PAGE = "

# ----------------------------------------------------------------------------- the first screen
#
# The follow-up pass fixed the hero: three tiles, in this order, in plain words. A review found
# internal codes (E-P2, e1-e4, C-base, run ids) on public first screens, so nothing here may name
# one -- "the std::map baseline" is the plain name used instead. The same review found a
# per-second headroom figure used as a hero tile; it is gone from here and
# lives in the strip section with its caveat. M1 found "independent implementations" of a book that
# shares its dispatch and its arena, so the correctness tile is O5's zero unknown references rather
# than O6's agreement between the layouts.

HERO_SPEED_LABEL = "faster than the std::map baseline, top-of-book read included"
HERO_SPEED_LOST = ("same speed as the std::map baseline once the top of book is read after every "
                   "message")
HERO_CASES = (1, 2, 3, 4)


def hero_tiles(messages: int, unknown_refs: int, case: int | None,
               ratio: float | None) -> list[dict]:
    """The three hero tiles, with rule 5.3's case deciding only the middle one.

    `case` is read from the benchmark summary (`fixpass.headline_case`), never recomputed here: the
    thresholds that choose it were fixed in writing before the run. A missing case is not
    case 4 -- it means no post-hoc headline exists yet, which is a decision for a person, so this
    raises rather than quietly publishing "no speedup"."""
    if case not in HERO_CASES:
        raise ValueError(
            f"rule 5.3's headline case is {case!r}: the page cannot choose a speed tile without "
            f"one (expected one of {HERO_CASES}; a null case is needs_decision, not case 4)")
    if case != 4 and ratio is None:
        raise ValueError(f"rule 5.3 case {case} quotes a ratio, and none was measured")
    speed = ({"name": "speed", "value": "no reliable speedup", "label": HERO_SPEED_LOST}
             if case == 4 else
             {"name": "speed", "value": f"{float(ratio):.1f}x", "label": HERO_SPEED_LABEL})
    return [
        {"name": "messages", "value": f"{int(messages):,}",
         "label": "real Nasdaq messages rebuilt, one order at a time"},
        speed,
        {"name": "references", "value": f"{int(unknown_refs):,}",
         "label": "unknown order references over the whole day: every cancel, trade and delete "
                  "named an order the book was already holding"},
    ]


def hero_dataset(messages: int, unknown_refs: int, case: int | None,
                 ratio: float | None, case_label: str | None) -> dict:
    return {"case": case, "case_label": case_label,
            "tiles": hero_tiles(messages, unknown_refs, case, ratio)}


# --------------------------------------------------------------------------------- the gates

# A key whose name contains one of these, anywhere in docs/, is a price or a book state by name.
# Tokens are matched whole, after splitting a key on '_' and on camelCase, so "midas_column" is not
# a "mid" and "ours_over_midas_tickers" is not a "quote".
BANNED_TOKENS = frozenset({
    "price", "prices", "px", "bid", "bids", "ask", "asks", "mid", "midpoint", "quote", "quotes",
    "spread", "level", "levels", "depth", "ladder", "book", "books", "bbo", "nbbo", "touch",
    "frame", "frames", "snapshot", "snapshots",
})

# Every key `build` is allowed to emit, per data file. Adding one is a deliberate act: the point of
# the list is that a field reaches the published page only after somebody decided it is a count.
DECLARED = {
    "meta": {
        "title", "day", "messages", "attribution", "sec_citation", "nasdaq_line", "nasdaq_status",
        "machine_label", "timing_source", "histogram_source", "wsl2_numbers_shown", "sources",
        "name", "path", "generated_files",
    },
    "hero": {
        "tiles", "name", "value", "label", "case", "case_label",
    },
    "midas": {
        "lead",
        "day", "exchange", "coverage", "midas_tickers", "itch_tickers", "joined_tickers",
        "itch_only_tickers", "rows", "field", "midas_column", "ours", "kind", "pre_registered",
        "n_tickers", "exact_share", "rel_diff", "within_1pct_share", "sum_ours", "sum_midas",
        "ours_over_midas_tickers", "ours_under_midas_tickers", "best", "best_rows",
        "unexplained_share", "unexplained_tickers", "unexplained", "definition", "headline_share",
        "all_count_fields_exact_tickers", "hidden_identity", "midas_trades", "midas_littrades",
        "midas_hidden", "difference", "exact", "trades_vs_tradevol", "both", "a_only", "b_only",
        "identical", "implied", "cancels_u_message_fraction", "ordervol_u_share_fraction",
        "never_below", "fields", "reading",
    },
    "oracle": {
        "messages", "coverage", "continuous_messages", "checked_exec", "checked_cross", "audits",
        "o4_q_messages", "o4_checked", "o4_ts_checked", "class_rows", "check", "label",
        "denominator", "denominator_label", "violations", "e1", "e2", "e3", "e4", "unclassified",
        "class_text", "name", "text", "referential_rows", "count", "note", "o6", "comparisons",
        "fast_disagreements", "swap_disagreements", "hash_every", "o4", "q_messages", "match_checked",
        "match_coverage", "ts_checked", "ts_coverage", "mismatches", "shares_exceed",
        "unexplained", "share_of_violations", "same_ns", "residue", "verdict", "reading",
        "profile_compared", "mismatched_types",
    },
    "strip": {
        "window", "window_start_second", "symbols", "symbol", "messages_total", "msgs_per_s",
        "peak_msgs_per_s", "peak_at", "peak_dominant_type", "peak_second_by_type",
        "messages_before_close", "messages_after_close", "exec_shares_total",
        "exec_shares_after_close", "restart_at", "restart_ratio", "mean_before_restart",
        "mean_after_restart", "per_type", "earnings_note", "throughput", "config", "config_label",
        "ns_per_msg", "ci_lo", "ci_hi", "strip_messages", "replay_seconds", "peak_replay_ms",
        "peak_headroom_x", "baseline_config", "baseline_ns_per_msg", "baseline_replay_seconds",
        "machine_label", "reading", "peak_symbol", "workload",
    },
    "latency": {
        # the follow-up pass's read-inclusive numbers (rule 5.3), beside the registered ones
        "workload", "update_only_ns_per_msg", "update_only_lo", "update_only_hi",
        "with_read", "ratio", "ratio_update_only", "ratio_change", "mean", "case", "case_label",
        "read_cost_ns", "winstd_ns_per_msg", "layouts_agree", "reproduced", "rounds_reused",
        "sessions", "split", "index_share_swap_order", "index_share_window_order",
        "interaction_share", "difference_pp", "branch", "container_claim_allowed", "lo", "hi",
        "buckets_per_octave", "configs", "config", "config_label", "short", "rounds", "samples",
        "histogram", "lo_ns", "count", "p50_ns", "p50_lo", "p50_hi", "p90_ns", "p99_ns", "p99_lo",
        "p99_hi", "p999_ns", "throughput_ns_per_msg", "throughput_lo", "throughput_hi", "timer",
        "overhead_cycles_median_min", "overhead_cycles_median_max", "overhead_subtracted",
        "tsc_hz_min", "tsc_hz_max", "predictions", "outcome", "ep1_ratio", "ep1_lo", "ep1_hi",
        "ep2_index_share", "ep2_lo", "ep2_hi", "ep2_container_share", "ep2_index_floor",
        "ep2_container_ceiling", "ep3_agree", "ep4_names_checked", "ep4_names_under_threshold",
        "ep4_worst_share", "ep4_worst_symbol", "ep4_threshold", "ops", "overflow_ops",
        "overflow_share", "ep4_rows", "symbol", "stride", "reading", "machine_label",
        "histogram_source", "timing_source", "decode_share", "name", "text",
        "base", "fast", "swap",
    },
}
ALL_DECLARED = frozenset().union(*DECLARED.values())
# The offline loader nests one dataset per section under its own name.
DECLARED["page-data"] = ALL_DECLARED | set(DECLARED)
# Dict keys that are data, not field names: ITCH message types ('A', 'D', ...).
DYNAMIC_KEY = re.compile(r"^[A-Z]$")


def key_tokens(key: str) -> list[str]:
    """Split a key into whole words, on '_' and on camelCase boundaries."""
    parts: list[str] = []
    for chunk in str(key).split("_"):
        parts.extend(p for p in re.split(r"(?<=[a-z0-9])(?=[A-Z])", chunk) if p)
    return [p.lower() for p in parts]


def banned_in_key(key: str) -> str | None:
    """The first banned token in `key`, or None."""
    for tok in key_tokens(key):
        if tok in BANNED_TOKENS:
            return tok
    return None


def walk_keys(obj, path: str = ""):
    """Yield (dotted path, key) for every dict key in a decoded JSON document."""
    if isinstance(obj, dict):
        for k, v in obj.items():
            here = f"{path}.{k}" if path else str(k)
            yield here, str(k)
            yield from walk_keys(v, here)
    elif isinstance(obj, list):
        for i, v in enumerate(obj):
            yield from walk_keys(v, f"{path}[{i}]")


def scan_data_keys(name: str, obj) -> list[str]:
    """Allowlist + banned-token gate for one decoded data file."""
    allowed = DECLARED.get(name, ALL_DECLARED)
    out = []
    for path, key in walk_keys(obj):
        if DYNAMIC_KEY.match(key):
            continue
        tok = banned_in_key(key)
        if tok:
            out.append(f"{name}: key '{path}' carries the banned token '{tok}' "
                       "(a price field or a book level may not be published)")
        elif key not in allowed:
            out.append(f"{name}: key '{path}' is not declared in analysis.page DECLARED; "
                       "a published field has to be reviewed as a count first")
    return out


def banned_field_hits(text: str) -> list[str]:
    """Field-like occurrences of a banned token in hand-written text (`price:`, `"bid":`)."""
    hits = []
    for tok in sorted(BANNED_TOKENS):
        if re.search(rf"(?<![\w-])[\"']?{tok}[\"']?\s*:", text) or \
                re.search(rf"data-{tok}\s*=", text):
            hits.append(tok)
    return hits


def strip_simulated(text: str) -> tuple[str, str]:
    """Split text into (everything outside the simulated-book region, the region itself)."""
    region = ""
    out = text
    while True:
        i = out.find(SIM_START)
        if i < 0:
            break
        j = out.find(SIM_END, i)
        if j < 0:
            break
        region += out[i:j]
        out = out[:i] + out[j + len(SIM_END):]
    return out, region


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for block in iter(lambda: fh.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def load_js_payload(path: Path):
    """Decode the JSON out of the generated `window.LOB_PAGE = {...};` loader."""
    text = path.read_text(encoding="utf-8")
    i = text.find("{")
    j = text.rfind("}")
    if i < 0 or j < i:
        raise ValueError("no JSON object found")
    return json.loads(text[i:j + 1])


def check(docs: Path = DOCS, private: Path = PRIVATE) -> list[str]:
    """Every publishing violation found under `docs/`. Empty means the page may be published."""
    problems: list[str] = []
    index = docs / "index.html"
    if not index.exists():
        return [f"{index} is missing"]
    files = sorted(p for p in docs.rglob("*") if p.is_file())
    if not files:
        return [f"{docs} is empty"]

    # (1) the generated data: the allowlist plus the banned-token gate.
    data_files = [p for p in files if p.suffix == ".json" and p.parent.name == "data"]
    if not data_files:
        problems.append("docs/data/*.json is missing; run `python3 -m analysis.page build` first")
    meta = None
    for p in data_files:
        try:
            obj = json.loads(p.read_text(encoding="utf-8"))
        except json.JSONDecodeError as exc:
            problems.append(f"{p}: not valid JSON ({exc})")
            continue
        if p.stem == "meta":
            meta = obj
        problems.extend(scan_data_keys(p.stem, obj))
    js = docs / GENERATED_JS.relative_to(DOCS)
    if js.exists():
        try:
            problems.extend(scan_data_keys("page-data", load_js_payload(js)))
        except (ValueError, json.JSONDecodeError) as exc:
            problems.append(f"{js}: the generated loader does not decode ({exc})")
    elif data_files:
        problems.append(f"{js} is missing; the page cannot load its numbers offline without it")

    # (2) hand-written files: no price or book field outside the simulated-book region.
    for p in files:
        if p == js:
            continue  # already covered by the allowlist gate above
        if p.suffix in (".json", ".png", ".jpg", ".svg", ".ico", ".woff", ".woff2"):
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        outside, region = strip_simulated(text)
        hits = banned_field_hits(outside)
        if hits:
            problems.append(f"{p}: price/book field(s) {sorted(hits)} outside the "
                            f"{SIM_START} region")
        if region and SIM_LABEL not in region:
            problems.append(f"{p}: the {SIM_START} region must carry the label "
                            f"'{SIM_LABEL}'")
        if text.count(SIM_START) != text.count(SIM_END):
            problems.append(f"{p}: unbalanced {SIM_START}/{SIM_END} markers")

    # (3) nothing from the private replay (D3): not by path, not by name, not by content.
    private_names, private_hashes = set(), {}
    if private.is_dir():
        for p in private.iterdir():
            if p.is_file():
                private_names.add(p.name)
                private_hashes[sha256(p)] = p.name
    for p in files:
        if p.name in private_names:
            problems.append(f"{p}: shares its name with {private}/{p.name} (D3: the replay is "
                            "not published)")
        digest = sha256(p)
        if digest in private_hashes:
            problems.append(f"{p}: byte-identical to {private}/{private_hashes[digest]} "
                            "(D3: the replay is not published)")
        if p.suffix in (".html", ".js", ".json", ".css", ".md", ".txt"):
            text = p.read_text(encoding="utf-8", errors="replace")
            for needle in ("data/processed/private", "aapl_frames", "replay.html"):
                if needle in text:
                    problems.append(f"{p}: refers to the private replay ('{needle}')")

    # (4) the strings the page may never lose. Matched on a whitespace-normalised view, so a
    # sentence hard-wrapped across two lines of HTML still counts as said: the gate is about what
    # the page states with JavaScript off, not about where its source happens to break lines.
    html = index.read_text(encoding="utf-8")
    flat = " ".join(html.split())

    def says(text: str) -> bool:
        return " ".join(str(text).split()) in flat

    if not says(ATTRIBUTION):
        problems.append(f"{index}: missing the attribution '{ATTRIBUTION}'")
    if not says("Securities and Exchange Commission") or not says("sec.gov"):
        problems.append(f"{index}: missing the SEC MIDAS citation")
    status = (meta or {}).get("nasdaq_status", "pending")
    want_line = NASDAQ_LINE.get(status, NASDAQ_LINE["pending"])
    if not says(want_line):
        problems.append(f"{index}: missing the Nasdaq permission line '{want_line}'")
    if not says(SIM_LABEL):
        problems.append(f"{index}: the synthetic order book must be labelled '{SIM_LABEL}'")
    if meta is None:
        problems.append("docs/data/meta.json is missing; `check` cannot tell which machine's "
                        "numbers the page is showing")
    elif meta.get("wsl2_numbers_shown"):
        label = meta.get("machine_label") or LAPTOP_LABEL
        if not says(LAPTOP_LABEL):
            problems.append(f"{index}: laptop numbers are on the page, so it must carry "
                            f"'{LAPTOP_LABEL}'")
        if not says(label):
            problems.append(f"{index}: missing the machine label '{label}' from meta.json")
    return problems


# --------------------------------------------------------------------------------- build

def load_json(path: str | Path):
    p = Path(path)
    if not p.exists():
        return None
    with open(p, encoding="utf-8") as fh:
        return json.load(fh)


def json_text(obj, indent: int = 2, level: int = 0) -> str:
    """Pretty JSON, except that a list of plain numbers stays on one line.

    The page carries two 6,000-second series and three 200-bucket histograms; one number per line
    would make these files 25,000 lines of diff noise in a repo that commits them."""
    pad, step = " " * (indent * level), " " * indent
    if isinstance(obj, dict):
        if not obj:
            return "{}"
        body = ",\n".join(f"{pad}{step}{json.dumps(str(k))}: {json_text(v, indent, level + 1)}"
                          for k, v in obj.items())
        return "{\n" + body + f"\n{pad}}}"
    if isinstance(obj, list):
        if not obj:
            return "[]"
        if all(isinstance(x, (int, float)) and not isinstance(x, bool) for x in obj):
            return "[" + ", ".join(json.dumps(x) for x in obj) + "]"
        body = ",\n".join(f"{pad}{step}{json_text(v, indent, level + 1)}" for v in obj)
        return "[\n" + body + f"\n{pad}]"
    return json.dumps(obj)


def dump_json(path: str | Path, obj) -> Path:
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(json_text(obj) + "\n", encoding="utf-8")
    return p


def read_strip_csv(path: str | Path) -> tuple[int, list[int]]:
    """(first second-of-day, messages per second) from a strip CSV. Counts only: no share column."""
    msgs, start = [], None
    with open(path, newline="", encoding="utf-8") as fh:
        for row in csv.DictReader(fh):
            if start is None:
                start = int(row["ts_ns"]) // 1_000_000_000
            msgs.append(sum(int(v) for k, v in row.items() if k.startswith("msgs_")))
    return start or 0, msgs


def midas_dataset(m: dict) -> dict:
    """Section 1: the SEC reconciliation. Every mapping, with the headline beside the breakdown."""
    rows = []
    best = {f: b["ours"] for f, b in m["best_per_field"].items()}
    for r in m["mappings"]:
        rows.append({
            "field": r["field"], "midas_column": r["midas_column"], "ours": r["ours"],
            "kind": r["kind"], "pre_registered": r["pre_registered"], "n_tickers": r["n_tickers"],
            "exact_share": r["exact_share"], "rel_diff": r["rel_diff"],
            "within_1pct_share": r["within_1pct_share"], "sum_ours": r["sum_ours"],
            "sum_midas": r["sum_midas"],
            "ours_over_midas_tickers": r["ours_over_midas_tickers"],
            "ours_under_midas_tickers": r["ours_under_midas_tickers"],
            "best": best.get(r["field"]) == r["ours"],
        })
    per_field = m["unexplained"]["per_field"]
    best_rows = []
    for field, b in m["best_per_field"].items():
        pf = per_field.get(field, {})
        best_rows.append({
            "field": field, "ours": b["ours"], "exact_share": b["exact_share"],
            "rel_diff": b["rel_diff"],
            "unexplained_share": pf.get("unexplained_share"),
            "unexplained_tickers": pf.get("unexplained_tickers"),
        })
    # MIDAS's own columns check out without us: Trades - LitTrades is exactly Hidden, which is the
    # SEC file agreeing that a hidden print is a trade -- the same reading our E+C+P mapping needs.
    by = {(r["field"], r["mapping"]): r for r in m["mappings"]}
    tr = by[("trades", "ecp")]["sum_midas"]
    lit = by[("littrades", "ec_printable")]["sum_midas"]
    hid = by[("hidden", "p")]["sum_midas"]
    never_below = sorted({r["field"] for r in m["mappings"]
                          if r["kind"] == "count" and r["ours_under_midas_tickers"] == 0
                          and best.get(r["field"]) == r["ours"]})
    return {
        "day": m["day"], "exchange": m["exchange"],
        "coverage": {
            "midas_tickers": m["coverage"]["midas_nasdaq_tickers"],
            "itch_tickers": m["coverage"]["itch_tickers"],
            "joined_tickers": m["coverage"]["joined_tickers"],
            "itch_only_tickers": m["coverage"]["itch_only_tickers"],
        },
        "rows": rows, "best_rows": best_rows,
        "unexplained": {
            "definition": m["unexplained"]["definition"],
            "headline_share": m["unexplained"]["unexplained_share_any_count_field"],
            "all_count_fields_exact_tickers": m["unexplained"]["all_count_fields_exact_tickers"],
            "n_tickers": m["unexplained"]["n_tickers"],
        },
        "hidden_identity": {"midas_trades": tr, "midas_littrades": lit, "midas_hidden": hid,
                            "difference": tr - lit, "exact": (tr - lit) == hid},
        "trades_vs_tradevol": {
            "both": m["trades_vs_tradevol_agreement"]["both"],
            "a_only": m["trades_vs_tradevol_agreement"]["a_only"],
            "b_only": m["trades_vs_tradevol_agreement"]["b_only"],
            "identical": m["trades_vs_tradevol_agreement"]["identical"],
        },
        "implied": {
            "cancels_u_message_fraction": m["metrics"]["midas_cancels_implied_u_message_fraction"],
            "ordervol_u_share_fraction": m["metrics"]["midas_ordervol_implied_u_share_fraction"],
        },
        "never_below": {"fields": never_below, "n_tickers": m["unexplained"]["n_tickers"]},
        "lead": midas_lead(m, best),
        "reading": midas_reading(m, best_rows, never_below),
    }


def midas_lead(m: dict, best: dict) -> str:
    """The SEC section leads with the direction of the difference.

    A review found the section leading with the 99.91 % unexplained share, which reads as a failure when
    the finding underneath it is that our counts are never the lower ones. The direction comes
    first; the share keeps its caption beside it, further down."""
    n = m["unexplained"]["n_tickers"]
    row = next(r for r in m["mappings"]
               if r["field"] == "trades" and r["ours"] == best.get("trades"))
    over, under = row["ours_over_midas_tickers"], row["ours_under_midas_tickers"]
    agree = m["trades_vs_tradevol_agreement"]
    return (
        f"Our trade counts are higher than the SEC's on {over:,} of the {n:,} stocks both files "
        f"list and lower on none of them. On the remaining {n - over - under:,} the two agree "
        "exactly. Whenever the counts differ, ours is the larger one, which looks like a "
        "regular-hours filter on the SEC's side rather than a message we missed. On "
        f"{agree['both']:,} stocks the share volume of those trades matches as well, down to the "
        "single share, under the same reading, and that reading was written down before any of "
        "the counts were compared."
    )


def midas_reading(m: dict, best_rows: list[dict], never_below: list[str]) -> str:
    """Generated from the numbers, so the page's prose cannot drift from the JSON."""
    head = m["unexplained"]["unexplained_share_any_count_field"]
    cancels = next(r for r in best_rows if r["field"] == "cancels")
    hid = next(r for r in best_rows if r["field"] == "hidden")
    bits = [
        f"{head * 100:.2f} % of the {m['unexplained']['n_tickers']:,} joined tickers differ from "
        "MIDAS on at least one of the five count fields, and one field drives that headline: "
        f"Cancels matches exactly on {cancels['exact_share'] * 100:.2f} % of tickers under its "
        "best pre-registered reading."
    ]
    straddle = [r for r in m["mappings"] if r["field"] == "cancels"]
    if any(r["rel_diff"] < 0 for r in straddle) and any(r["rel_diff"] > 0 for r in straddle):
        frac = m["metrics"]["midas_cancels_implied_u_message_fraction"]
        bits.append("MIDAS falls between both pre-registered Cancels readings (X+D is below its "
                    "total and X+D+U is above it), so neither is right, and the gap implies "
                    f"MIDAS counts about {frac * 100:.0f} % of replaces as cancels. This is "
                    "reported as found, because picking the closer reading after seeing the match "
                    "rates is exactly what pre-registration forbids.")
    if m["trades_vs_tradevol_agreement"]["identical"]:
        bits.append(f"Where the counts agree, they agree on two things at once: the same "
                    f"{m['trades_vs_tradevol_agreement']['both']:,} tickers match MIDAS on the "
                    "number of trades and on the share volume of those trades, down to the single "
                    "share, under the same E+C+P reading.")
    bits.append(f"Hidden executions are the cleanest field "
                f"({hid['exact_share'] * 100:.1f} % exact), and the SEC file settles the mapping "
                "on its own: its Trades minus its LitTrades equals its Hidden column exactly.")
    if never_below:
        bits.append("On every trade field our count is at or above MIDAS's, and below it on none "
                    f"of the {m['unexplained']['n_tickers']:,} tickers. That pattern points to a "
                    "regular-hours filter rather than a wrong message set. Section 3 of "
                    "results/midas_reconcile.md sizes it. The clean test is a 09:30-16:00 gated "
                    "re-run, which is named but was deliberately not run within the 3 h analysis "
                    "cap.")
    return " ".join(bits)


def oracle_dataset(o: dict) -> dict:
    """Section 3: the oracle table, every count printed against its denominator."""
    cov = o["coverage"]
    denom = {"o1": ("checked_exec", "E/C messages checked inside the gate"),
             "o2": ("checked_exec", "E/C messages checked inside the gate"),
             "o3": ("checked_cross", "post-apply book states of a touched symbol")}
    class_rows = []
    for ch in ("o1", "o2", "o3"):
        cl = o["classes"][ch]
        key, label = denom[ch]
        class_rows.append({
            "check": ch, "label": CHECK_LABEL[ch], "denominator": cov[key],
            "denominator_label": label, "violations": o["checks"][ch],
            "e1": cl["e1"], "e2": cl["e2"], "e3": cl["e3"], "e4": cl["e4"],
            "unclassified": cl["unclassified"],
        })
    ref = [
        ("O5 unknown reference", o["checks"]["o5_unknown_ref"],
         "every D/X/E/C/U names a live order reference"),
        ("O5 live reference reused", o["checks"]["o5_ref_reuse"],
         "no A/F reuses a reference that is still live"),
        ("O5 cancel beyond remaining shares", o["checks"]["o5_over_cancel"],
         "an X never exceeds the shares the order has left"),
        ("O5 cache differs from the sum of its orders", o["checks"]["o5_level_mismatch"],
         f"{cov['level_audits']:,} sampled audits, every 1,000th message"),
        ("O5 per-type counts differ from the day profile",
         len(o["profile_check"]["mismatched_types"]),
         "all 17 message types present on this day"),
    ]
    diag = o.get("unclassified_diagnosis") or {}
    return {
        "messages": o["messages"],
        "coverage": {
            "continuous_messages": cov["continuous_messages"],
            "checked_exec": cov["checked_exec"], "checked_cross": cov["checked_cross"],
            "audits": cov["level_audits"], "o4_q_messages": cov["o4_q_messages"],
            "o4_checked": cov["o4_checked"], "o4_ts_checked": cov["o4_ts_checked"],
        },
        "class_rows": class_rows,
        "class_text": [
            {"name": "e1", "text": "price-to-comply or post-only orders displayed at one price "
                                   "but ranked at another"},
            {"name": "e2", "text": "reserve-order replenishment, where a slice re-enters as a new "
                                   "add at the back"},
            {"name": "e3", "text": "multi-message match events sharing one timestamp, where the "
                                   "book is transiently inconsistent mid-event"},
            {"name": "e4", "text": "messages within the first second after a halt resumes"},
        ],
        "referential_rows": [{"name": n, "count": c, "note": t} for n, c, t in ref],
        "o6": {
            "comparisons": o["o6"]["comparisons"],
            "fast_disagreements": o["o6"]["fast_disagreements"],
            "swap_disagreements": o["o6"]["swap_disagreements"],
            "hash_every": o["o6"]["hash_every"],
        },
        "o4": {
            "q_messages": o["o4"]["q_messages"],
            "match_checked": o["o4"]["match_join"]["checked"],
            "match_coverage": o["o4"]["match_join"]["coverage"],
            "ts_checked": o["o4"]["sym_ts_join"]["checked"],
            "ts_coverage": o["o4"]["sym_ts_join"]["coverage"],
            "mismatches": o["o4"]["sym_ts_join"]["price_mismatch"],
            "shares_exceed": o["o4"]["sym_ts_join"]["shares_exceed"],
        },
        "unexplained": {
            "unclassified": o["unexplained"]["unclassified"],
            "violations": o["unexplained"]["violations"],
            "share_of_violations": o["unexplained"]["share_of_violations"],
            "same_ns": diag.get("same_ns_match"), "residue": diag.get("residue"),
        },
        "profile_compared": o["profile_check"]["compared"],
        "mismatched_types": o["profile_check"]["mismatched_types"],
        "verdict": o["verdict"]["sentence"],
        "reading": oracle_reading(o, diag),
    }


def oracle_reading(o: dict, diag: dict) -> str:
    bits = []
    o6 = o["o6"]
    if o6["fast_disagreements"] == 0 and o6["swap_disagreements"] == 0:
        bits.append(f"The three book layouts agreed on every one of "
                    f"{o6['comparisons']:,} per-message state hashes, so a layout bug cannot be "
                    "hiding inside the speedup the benchmark reports.")
    e1 = o["classes"]["o2"]["e1"] + o["classes"]["o1"]["e1"] + o["classes"]["o3"]["e1"]
    tot = o["unexplained"]["violations"]
    bits.append(f"The checks found {tot:,} violations in {o['coverage']['checked_exec']:,} "
                f"execution verdicts, and {e1 / tot * 100:.1f} % of them carry the signature of "
                "one frozen exception class: e1, an order Nasdaq displayed at one price and "
                "ranked at another.")
    bits.append(o["verdict"]["sentence"])
    if o["o4"]["match_join"]["checked"] == 0:
        bits.append(f"O4 never fired. The pre-registered match-number join between cross prints "
                    f"and their components is empty on this feed "
                    f"(0 of {o['o4']['q_messages']:,} crosses), and that counts as a finding, not "
                    "a pass. The weaker (symbol, timestamp) join is published next to it and never "
                    "merged into it.")
    if diag.get("residue") is not None:
        bits.append(f"The {diag['residue']:,}-violation residue is reported as found rather than "
                    f"given a new class: {diag['by_type']['E']:,} of the {diag['total']:,} "
                    "unclassified violations are an 'E', the one execution message that carries no "
                    "price field, so the feed itself cannot say where the skipped order was "
                    "ranked.")
    return " ".join(bits)


def strip_dataset(s: dict, rates: dict, machine_label: str) -> dict:
    """Section 2: the counts-only evening strip, tied to the engine's throughput.

    `rates` is {"fast": band, "base": band, "workload": text}. Audit finding A #8: the replay-time
    and headroom figures are recomputed from the follow-up pass's read-inclusive C-fast rate (r166, r167),
    because a figure a consumer would care about has to come from the workload a consumer runs."""
    syms = []
    total = 0
    for row in s["symbols"]:
        start, msgs = read_strip_csv(SRC_STRIP_CSV.format(sym=row["symbol"]))
        total += row["messages_total"]
        syms.append({
            "symbol": row["symbol"], "messages_total": row["messages_total"],
            "window_start_second": start, "msgs_per_s": msgs,
            "peak_msgs_per_s": row["peak_msgs_per_s"], "peak_at": row["peak_at"],
            "peak_dominant_type": row["peak_dominant_type"],
            "peak_second_by_type": row["peak_second_by_type"],
            "per_type": row["messages_per_type"],
            "messages_before_close": row["messages_before_close"],
            "messages_after_close": row["messages_after_close"],
            "exec_shares_total": row["exec_shares_ECP_total"],
            "exec_shares_after_close": row["exec_shares_after_close"],
            "restart_at": row["post_close_step_at"],
            "restart_ratio": row["post_close_step_ratio"],
            "mean_before_restart": row["post_close_step_mean_before"],
            "mean_after_restart": row["post_close_step_mean_after"],
        })
    fast, base = rates["fast"], rates["base"]
    peak = max(syms, key=lambda r: r["peak_msgs_per_s"])
    throughput = {
        "config": "fast", "config_label": CONFIG_LABEL["fast"],
        "workload": rates["workload"],
        "ns_per_msg": fast["mean"], "ci_lo": fast["lo"], "ci_hi": fast["hi"],
        "strip_messages": total,
        "replay_seconds": total * fast["mean"] / 1e9,
        "peak_symbol": peak["symbol"], "peak_msgs_per_s": peak["peak_msgs_per_s"],
        "peak_at": peak["peak_at"],
        "peak_replay_ms": peak["peak_msgs_per_s"] * fast["mean"] / 1e6,
        "peak_headroom_x": 1e9 / fast["mean"] / peak["peak_msgs_per_s"],
        "baseline_config": "base", "baseline_ns_per_msg": base["mean"],
        "baseline_replay_seconds": total * base["mean"] / 1e9,
        "machine_label": machine_label,
    }
    return {
        "window": s["symbols"][0]["window"], "symbols": syms, "throughput": throughput,
        "earnings_note": s["earnings_timing_note"],
        "reading": strip_reading(syms, throughput),
    }


def strip_reading(syms: list[dict], tp: dict) -> str:
    bits = [
        f"The busiest second in the window is the close itself, and it isn't trading. "
        f"{tp['peak_symbol']} sent {tp['peak_msgs_per_s']:,} messages in the second at "
        f"{tp['peak_at']}, and "
        f"{max(syms, key=lambda r: r['peak_msgs_per_s'])['peak_second_by_type'].get('D', 0):,} of "
        "them were order deletes: the venue clearing out the resting day orders that did not take "
        "part in the closing cross. Those are removals from the middle of a price-level queue, "
        "which is the operation the engine's intrusive order arena was built around."
    ]
    bits.append(f"The engine replays this evening in {tp['replay_seconds']:.4f} s: all "
                f"{tp['strip_messages']:,} messages these two symbols sent between 15:50 and 17:30 "
                f"ET, at {tp['ns_per_msg']:.0f} ns per message {tp['workload']}. Its worst second "
                f"costs {tp['peak_replay_ms']:.1f} ms, about {tp['peak_headroom_x']:.0f}x faster "
                "than the feed delivered it. That is a per-second average; bursts inside a second "
                "are not measured, because the finest bucket these counts carry is one second. "
                f"{tp['machine_label']}.")
    restarts = sorted(syms, key=lambda r: r["restart_at"])
    if len({r["restart_at"][:5] for r in restarts}) > 1:
        a, b = restarts[0], restarts[-1]
        bits.append(f"Both names go nearly silent after the close and then restart abruptly, at "
                    f"different times: {a['symbol']} at {a['restart_at']} "
                    f"({a['restart_ratio']:.0f}x the five minutes before it) and {b['symbol']} at "
                    f"{b['restart_at']} ({b['restart_ratio']:.0f}x). Nothing in this repo records "
                    "why, so the page reports only when it happened and how big it was.")
    return " ".join(bits)


def band(block) -> dict:
    """{mean, lo, hi} from one of analysis.bench's bootstrap blocks (with or without its `ci`)."""
    if not block:
        return {"mean": None, "lo": None, "hi": None}
    ci = block.get("ci", block)
    return {"mean": ci.get("mean"), "lo": ci.get("lo"), "hi": ci.get("hi")}


READ_WORKLOAD = "with the top of the book read after every book message"
UPDATE_ONLY = "update path only (registered workload)"


def with_read_block(f: dict) -> dict:
    """The follow-up pass's read-inclusive summary (rule 5.3), as the page publishes it.

    Everything here is a quantity analysis.bench already computed and logged; the case is read, not
    re-decided. The 2x2 wording comes from the same function the readout uses, so the page and
    `results/bench_wsl2_bbo.md` cannot disagree about which branch the numbers are in."""
    tt = f["twobytwo"]
    swap_order = band(tt["index_share_swap_order"])
    win_order = band(tt["index_share_window_order"])
    wording = twobytwo_wording(swap_order["mean"], win_order["mean"])
    return {
        "rounds": f["rounds"], "rounds_reused": f["rounds_reused"], "sessions": f["sessions"],
        "case": f["headline_case"], "case_label": f["headline_case_label"],
        "layouts_agree": bool((f.get("sink") or {}).get("agree")),
        "reproduced": f["reproduced"],
        "ratio": band(f["ratios"]["r_bbo"]),
        "ratio_update_only": band(f["ratios"]["r_upd"]),
        "ratio_change": band(f["ratios"]["d"]),
        "read_cost_ns": {"base": band((f.get("bbo_cost_ns") or {}).get("base")),
                         "fast": band((f.get("bbo_cost_ns") or {}).get("fast"))},
        "winstd_ns_per_msg": band(f["ns_per_msg"].get("throughput:bbo:winstd")),
        "split": {
            "index_share_swap_order": swap_order, "index_share_window_order": win_order,
            "interaction_share": band(tt["interaction_share"]),
            "difference_pp": None if wording["spread"] is None else wording["spread"] * 100.0,
            "branch": wording["branch"],
            "container_claim_allowed": wording["level_dominates_allowed"],
        },
    }


def read_effect_sentence(wr: dict) -> str:
    """What rule 5.3's case is allowed to say on the page about the read's effect.

    One branch per case, so the sentence cannot drift towards whichever reading of D flatters the
    engine. The update-only ratio is always labelled: it is the registered workload."""
    r_upd, d = wr["ratio_update_only"], wr["ratio_change"]
    tail = (f"The same session's update-only arms ({UPDATE_ONLY}) give "
            f"{r_upd['mean']:.2f}x, so with the read the ratio is "
            f"{d['mean'] * 100:.0f} % of that [{d['lo'] * 100:.0f} %, {d['hi'] * 100:.0f} %].")
    cost = (f"That read costs the hand-built layout "
            f"{wr['read_cost_ns']['fast']['mean']:.0f} ns per message and the std::map baseline "
            f"{wr['read_cost_ns']['base']['mean']:.0f} ns: the array descends a two-level bitmap "
            "for the best price on both sides, while std::map keeps its first element cached.")
    case = wr["case"]
    if case == 1:
        return ("Reading the top of the book left the ratio where it was, inside the 10 % band "
                f"fixed before the run. {tail}")
    if case == 2:
        return f"Reading the top of the book narrowed the gap. {tail} {cost}"
    if case == 3:
        return f"Reading the top of the book widened the gap. {tail} {cost}"
    return ("There is no reliable speedup once the top of the book is read after every message: "
            f"the interval on the ratio includes 1.0. {tail} {cost}")


def latency_dataset(bench: dict, bbo: dict, bbo_lat: dict, runs_dir: str | None,
                    timing_source: str, machine_label: str) -> dict:
    """Section 4: the read-inclusive histograms and rates, with the registered verdicts beside them.

    The headline numbers are the follow-up pass's (M3): the registered timed loop never read the top of
    the book, so its rates answer a question no consumer of a feed asks. The registered E-P1..E-P4
    verdicts stay exactly as measured, on the registered workload, and are labelled as such."""
    summary = bench["summary"]
    hists, hist_source = histograms(runs_dir)
    rates, lat_ns = bbo["ns_per_msg"], bbo_lat["latency_ns"]
    configs = []
    for cfg in ("base", "fast", "swap"):
        h = hists.get(cfg, {})
        tp = band(rates.get(f"throughput:bbo:{cfg}"))
        upd = band(rates.get(f"throughput:upd:{cfg}"))
        p = lat_ns.get(f"latency:bbo:{cfg}") or {}
        p50, p90, p99, p999 = (band(p.get(k)) for k in ("p50", "p90", "p99", "p999"))
        configs.append({
            "config": cfg, "config_label": CONFIG_LABEL[cfg], "short": CONFIG_SHORT[cfg],
            "workload": READ_WORKLOAD,
            "rounds": h.get("rounds", 0), "samples": h.get("samples", 0),
            "stride": h.get("stride"),
            "histogram": h.get("histogram", {"lo_ns": [], "count": []}),
            "p50_ns": p50["mean"], "p50_lo": p50["lo"], "p50_hi": p50["hi"],
            "p90_ns": p90["mean"], "p999_ns": p999["mean"],
            "p99_ns": p99["mean"], "p99_lo": p99["lo"], "p99_hi": p99["hi"],
            "throughput_ns_per_msg": tp["mean"], "throughput_lo": tp["lo"],
            "throughput_hi": tp["hi"],
            "update_only_ns_per_msg": upd["mean"], "update_only_lo": upd["lo"],
            "update_only_hi": upd["hi"],
        })
    with_read = with_read_block(bbo)
    ep1 = summary["paired_ratio_per_round"]["base_over_fast"]["ci"]
    ep2 = summary["ep2"]
    ep4 = summary["ep4"]
    worst = max(ep4["names"], key=lambda r: r["overflow_share"]) if ep4["names"] else {}
    preds = summary["predictions"]
    timer = bench["context"]["timer"]
    return {
        "buckets_per_octave": 4,
        "workload": READ_WORKLOAD,
        "configs": configs,
        "with_read": with_read,
        "timing_source": timing_source, "histogram_source": hist_source,
        "machine_label": machine_label,
        "timer": {
            "overhead_cycles_median_min": timer["overhead_cycles_median"]["min"],
            "overhead_cycles_median_max": timer["overhead_cycles_median"]["max"],
            "overhead_subtracted": timer["overhead_subtracted"],
            "tsc_hz_min": timer["tsc_hz"]["min"], "tsc_hz_max": timer["tsc_hz"]["max"],
        },
        "decode_share": bench["context"]["decode_only_share_of_timed_slice"],
        "predictions": [
            {"name": "E-P1", "text": "C-fast throughput is higher than C-base's",
             "outcome": preds["E-P1"]["outcome"]},
            {"name": "E-P2", "text": "swapping only the order index recovers >= 50 % of the gap; "
                                     "the level container accounts for < 15 %",
             "outcome": preds["E-P2"]["outcome"]},
            {"name": "E-P3", "text": "the sampled per-message latency ranking agrees with the "
                                     "throughput ranking",
             "outcome": preds["E-P3"]["outcome"]},
            {"name": "E-P4", "text": "window overflow is < 1 % of level operations for the thick "
                                     "names", "outcome": preds["E-P4"]["outcome"]},
        ],
        "ep1_ratio": ep1["mean"], "ep1_lo": ep1["lo"], "ep1_hi": ep1["hi"],
        "ep2_index_share": ep2["index_share"]["mean"], "ep2_lo": ep2["index_share"]["lo"],
        "ep2_hi": ep2["index_share"]["hi"], "ep2_container_share": ep2["level_container_share"],
        "ep2_index_floor": ep2["index_floor"], "ep2_container_ceiling": ep2["level_ceiling"],
        "ep3_agree": summary["ep3"]["agree"],
        "ep4_threshold": ep4["threshold"], "ep4_names_checked": ep4["names_checked"],
        "ep4_names_under_threshold": ep4["names_under_threshold"],
        "ep4_worst_share": ep4["worst_overflow_share"], "ep4_worst_symbol": worst.get("symbol"),
        "ep4_rows": [{"symbol": r["symbol"], "ops": r["level_ops"],
                      "overflow_ops": r["overflow_ops"], "overflow_share": r["overflow_share"]}
                     for r in ep4["names"]],
        "reading": latency_reading(configs, with_read, summary, ep2),
    }


def latency_reading(configs: list[dict], wr: dict, summary: dict, ep2: dict) -> str:
    """The section's prose, generated from the read-inclusive numbers (M3, M4, A #2).

    The registered run's mechanism share was a residual (1 - index share) with no level-only
    configuration behind it; the fourth arm measures both orders, so the claim this paragraph is
    allowed to make is decided by rule 5.3's own wording function rather than here."""
    by = {c["config"]: c for c in configs}
    fast, base = by["fast"], by["base"]
    ratio = wr["ratio"]
    clears = "excludes" if (ratio["lo"] or 0) > 1.0 else "includes"
    bits = [f"With the best bid and offer read after every book message, C-fast replays the "
            f"interleaved all-symbol hour at {fast['throughput_ns_per_msg']:.0f} ns per message, "
            f"against {base['throughput_ns_per_msg']:.0f} ns for the std::map baseline. That is a "
            f"paired ratio of {ratio['mean']:.2f}x, with a bootstrap interval of "
            f"[{ratio['lo']:.2f}, {ratio['hi']:.2f}] that {clears} 1.0."]
    bits.append(read_effect_sentence(wr))
    wording = twobytwo_wording(wr["split"]["index_share_swap_order"]["mean"],
                               wr["split"]["index_share_window_order"]["mean"])
    bits.append(wording["text"])
    bits.append(wording["level_text"])
    if ep2["index_share"]["mean"] < ep2["index_floor"]:
        bits.append(f"So the pre-registered mechanism prediction failed in both directions: "
                    f"the order index was predicted to recover at least "
                    f"{ep2['index_floor'] * 100:.0f} % of the gap, and the flat price-window array "
                    f"of levels to account for under {ep2['level_ceiling'] * 100:.0f} % of it. "
                    "This is reported as measured, and the registered verdict stays as "
                    "registered.")
    if wr["reproduced"] is False:
        bits.append("The update-only arms did not reproduce the registered run's interval on this "
                    "machine, so every figure in this section comes from one session. The "
                    "registered verdicts below it stay exactly as they were measured.")
    if wr["layouts_agree"]:
        bits.append(f"All four layouts folded the same value for the top of the book in every one "
                    f"of {wr['rounds']} rounds, so the arms were reading the same book while they "
                    "were being timed.")
    return " ".join(bits)


def latency_run_files(runs_dir: str | Path, cfg: str) -> list[Path]:
    """The per-round latency run JSONs for one configuration, under either naming scheme.

    The registered runs are `r00_latency_fast.json`; the follow-up pass's arms carry their kind,
    so its latency runs are `r00_latency_bbo_fast.json`. A glob for one scheme silently finds
    nothing in the other, which would drop the histograms off the page without failing anything."""
    pattern = re.compile(rf"^r\d+_latency_(?:[a-z]+_)?{re.escape(cfg)}\.json$")
    return sorted(p for p in Path(runs_dir).glob("r*_latency_*.json")
                  if pattern.match(p.name))


def histograms(runs_dir: str | None) -> tuple[dict, str]:
    """Sum the per-round latency histograms per configuration. The ns bucket grid is fixed
    (64 ns x 2^(k/4)), so rounds add bucket by bucket even though each run calibrates its own TSC."""
    if not runs_dir:
        return {}, "none"
    d = Path(runs_dir)
    if not d.is_dir():
        return {}, "none"
    out: dict[str, dict] = {}
    for cfg in ("base", "fast", "swap"):
        files = latency_run_files(d, cfg)
        if not files:
            continue
        buckets: dict[float, int] = {}
        samples = 0
        p90: list[float] = []
        p999: list[float] = []
        stride = None
        for f in files:
            run = load_json(f)
            lat = run["latency"]
            stride = lat["stride"]
            samples += lat["samples"]
            p90.append(lat["ns"]["p90"])
            p999.append(lat["ns"]["p999"])
            for row in lat["histogram_ns"]["rows"]:
                lo = round(float(row["lo_ns"]), 6)
                buckets[lo] = buckets.get(lo, 0) + int(row["count"])
        los = sorted(buckets)
        out[cfg] = {
            "rounds": len(files), "samples": samples, "stride": stride,
            "histogram": {"lo_ns": los, "count": [buckets[lo] for lo in los]},
            "p90_ns": sum(p90) / len(p90), "p999_ns": sum(p999) / len(p999),
        }
    return out, ("wsl2" if "wsl2" in str(d) else "narval")


def build(outdir: Path = DATA, nasdaq_status: str = "pending") -> tuple[dict, list[Path]]:
    """Write docs/data/*.json (+ the offline loader) from results/. Returns (payload, files)."""
    midas = load_json(SRC_MIDAS)
    oracle = load_json(SRC_ORACLE)
    stripsum = load_json(SRC_STRIP)
    narval = load_json(SRC_BENCH_NARVAL)
    registered = load_json(SRC_BENCH_WSL2)
    bbo_lat = load_json(SRC_BENCH_BBO_LAT)
    missing = [n for n, v in (("midas", midas), ("oracle", oracle), ("strip", stripsum),
                              ("bench (registered)", registered),
                              ("bench (read-inclusive latency)", bbo_lat))
               if v is None]

    # The headline is Narval's whenever its results have been copied back; the laptop is the fallback
    # and says so. Per narval/collect.md, `bench_narval.json` is the same rule-5.3 summary as the
    # laptop's `bench_wsl2_bbo.json` over the same six arms, so it slots in here -- while the
    # registered E-P1..E-P4 verdicts stay the laptop's, because that is where they were registered
    # and measured. The per-round latency histograms are laptop-only by design (collect.md does not
    # copy the per-run JSONs back), so the page can mix sources -- and says which is which.
    if narval is not None:
        bbo, timing_source = narval, "narval"
        machine_label = "Narval HPC node, exclusive allocation: the headline numbers"
    else:
        bbo, timing_source = load_json(SRC_BENCH_BBO), "wsl2"
        machine_label = LAPTOP_LABEL
        if bbo is None:
            missing.append("bench (read-inclusive throughput)")
    runs_dir = SRC_RUNS_BBO_LAT
    if missing:
        raise FileNotFoundError(
            "analysis.page build needs the published oracle, MIDAS, strip and benchmark results, "
            "registered and post-hoc: missing " + ", ".join(missing))

    fixpass = bbo["fixpass"]
    lat = latency_dataset(registered, fixpass, bbo_lat["fixpass"], runs_dir, timing_source,
                          machine_label)
    rates = {"fast": band(fixpass["ns_per_msg"].get("throughput:bbo:fast")),
             "base": band(fixpass["ns_per_msg"].get("throughput:bbo:base")),
             "workload": READ_WORKLOAD}
    data = {
        "hero": hero_dataset(
            messages=oracle["messages"],
            unknown_refs=oracle["checks"]["o5_unknown_ref"],
            case=headline_case(SRC_BENCH_NARVAL if timing_source == "narval" else SRC_BENCH_BBO),
            ratio=lat["with_read"]["ratio"]["mean"],
            case_label=fixpass.get("headline_case_label")),
        "midas": midas_dataset(midas),
        "oracle": oracle_dataset(oracle),
        "strip": strip_dataset(stripsum, rates, machine_label),
        "latency": lat,
    }
    wsl2_shown = timing_source == "wsl2" or lat["histogram_source"] == "wsl2"
    sources = [
        {"name": "midas", "path": SRC_MIDAS},
        {"name": "oracle", "path": SRC_ORACLE},
        {"name": "strip", "path": SRC_STRIP},
        {"name": "bench", "path": SRC_BENCH_NARVAL if timing_source == "narval"
         else SRC_BENCH_BBO},
        {"name": "bench (registered)", "path": SRC_BENCH_WSL2},
        {"name": "bench (latency)", "path": SRC_BENCH_BBO_LAT},
        {"name": "histograms", "path": runs_dir},
    ]
    files = [f"{Path(outdir).as_posix()}/{k}.json" for k in list(data) + ["meta"]] + \
            [f"{Path(outdir).as_posix()}/{GENERATED_JS.name}"]
    data["meta"] = {
        "title": "A C++ order book, checked against the SEC",
        "day": midas["day"], "messages": oracle["messages"],
        "attribution": ATTRIBUTION, "sec_citation": MIDAS_CITATION,
        "nasdaq_status": nasdaq_status,
        "nasdaq_line": NASDAQ_LINE[nasdaq_status],
        "machine_label": machine_label, "timing_source": timing_source,
        "histogram_source": lat["histogram_source"], "wsl2_numbers_shown": wsl2_shown,
        "sources": sources, "generated_files": files,
    }

    written = []
    for name, obj in data.items():
        written.append(dump_json(Path(outdir) / f"{name}.json", obj))
    js = Path(outdir) / GENERATED_JS.name
    js.parent.mkdir(parents=True, exist_ok=True)
    js.write_text(JS_PREFIX + json_text(data) + ";\n", encoding="utf-8")
    written.append(js)
    return data, written


# --------------------------------------------------------------------------------- main

def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("command", choices=["build", "check"])
    ap.add_argument("--outdir", default=str(DATA), help="where build writes (default: %(default)s)")
    ap.add_argument("--docs", default=str(DOCS), help="what check scans (default: %(default)s)")
    ap.add_argument("--nasdaq-status", default="pending", choices=sorted(NASDAQ_LINE),
                    help="D3's state; change it only when Nasdaq has replied in writing")
    a = ap.parse_args(argv)

    if a.command == "build":
        try:
            data, written = build(Path(a.outdir), a.nasdaq_status)
        except FileNotFoundError as exc:
            print(f"analysis.page build: {exc}", file=sys.stderr)
            return 1
        tp = data["strip"]["throughput"]
        print(f"wrote {len(written)} files under {a.outdir}: "
              f"timing_source={data['meta']['timing_source']} "
              f"histogram_source={data['meta']['histogram_source']} "
              f"strip_messages={tp['strip_messages']} "
              f"replay_seconds={tp['replay_seconds']:.4f}")
        # Build never leaves the page in a state `check` would reject.
        problems = check(Path(a.docs))
        for p in problems:
            print(f"PAGE CHECK FAIL: {p}", file=sys.stderr)
        return 1 if problems else 0

    problems = check(Path(a.docs))
    for p in problems:
        print(f"PAGE CHECK FAIL: {p}")
    if problems:
        print(f"PAGE CHECK: {len(problems)} violation(s)")
        return 1
    print(f"PAGE CHECK OK: {a.docs} carries no price field, no book level and no file from the "
          "private replay, and states the attribution, the machine label and the Nasdaq line")
    return 0


if __name__ == "__main__":
    sys.exit(main())
