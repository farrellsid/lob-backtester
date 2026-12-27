"""The benchmark driver for PREREG.md's E-P1..E-P4.

    python3 -m analysis.bench --rounds 3 --out results/bench.json
    python3 -m analysis.bench --rounds 1 --limit 2000000 --out data/processed/bench_smoke.json

`apps/lob_bench.cpp` measures exactly one (configuration, mode) pair in one fresh process. This
module is what makes those measurements comparable:

* **R rounds.** Each round runs every configuration once per mode, in a *seeded random order*
  (PREREG.md: "configurations are interleaved in random order per round"). Interleaving is what
  stops a drift in the machine -- another job starting, a thermal step -- from being attributed to
  whichever configuration happened to run last.
* **Bootstrap CI over runs** for every per-configuration number, so the spread between runs is
  published rather than a single number that looks exact.
* **A paired ratio per round**: base/fast within a round, bootstrapped over rounds. Pairing
  removes the between-round variation that both arms share, which is most of the noise on a shared
  laptop.
* **E-P2's mechanism share** = (base - swap) / (base - fast) in ns per message, per round. It is a
  ratio of differences, so anything that costs every arm the same amount -- message decoding, the
  loop itself -- cancels exactly out of it.
* **E-P3's rank agreement**: the throughput ranking against the sampled-latency ranking.
* **E-P4's overflow** for the top-15 names by order messages in the day profile.

Every judgement here is a pure function (`bootstrap_ci`, `paired_ratios`, `ep2_shares`,
`rank_agreement`, `ep4_table`, `verdict`), pinned in `analysis/test_bench.py`; the I/O around them
is a thin shell. Laptop numbers carry the mandated label and are never the headline.

THE FOLLOW-UP PASS (rules 5.3 and 5.4, written before its runs) adds three things on top,
all POST-HOC and all labelled so:

* **`--arms <mode>:<bbo|upd>:<config>,...`** instead of a configurations-by-modes grid. An arm is
  now a triple, because the same configuration is measured twice in one session -- once with a
  top-of-book read inside the timed loop (`bbo`) and once without it (`upd`, the registered
  workload) -- and the difference between those two is the only thing that makes the read's cost
  attributable. The default arm list is exactly the registered run's six runs, update-only, and the fourth
  configuration `winstd` never appears unless it is asked for by name, so the registered run cannot
  drift into a post-hoc one by accident.
* **Rule 5.3 as pure functions.** `headline_case`, `twobytwo_shares`, `reproduced` and `sink_agree`
  carry thresholds that were fixed in writing BEFORE any of the runs. They are here, in
  code, with every boundary pinned in `analysis/test_bench_fixpass.py`, so the sentence the README
  is allowed to lead with is decided by a function rather than by whoever reads the numbers.
* **`--resume` (rule 5.4).** The WSL VM has restarted under memory pressure and the BBO
  benchmark is about 1.4 h, so a restart must cost at most one round. The whole seeded plan is
  regenerated first, consuming the generator exactly as a fresh run would, and a round is reused
  only if ALL of its runs exist, are complete, match the arm, the limit, the seeds file and the
  binary hash, and share one `session_id`. Anything else is re-run WHOLE: the ratios are paired
  within a round, so half a round from another machine state is worse than no round at all.

E-P1..E-P4 are still computed, and still only from the update-only arms: they are the registered
predictions, measured on the registered workload, and a BBO arm must never enter them.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import random
import subprocess
import sys
import uuid
from pathlib import Path
from typing import NamedTuple

from analysis.common import ATTRIBUTION, md_table, pct, signed_pct, write_json

LAPTOP_LABEL = "WSL2 laptop, shared with other jobs: development numbers, not the headline"
POST_HOC = "POST-HOC (follow-up pass)"

# The registered three (PREREG.md E-P1..E-P4) and the default of --configs. `winstd` is the
# follow-up pass's fourth arm (finding M4) and is deliberately NOT in CONFIGS: it completes the 2x2
# post-hoc, so it has to be named on the command line, and a default run stays the registered one.
CONFIGS = ("base", "fast", "swap")
ALL_CONFIGS = ("base", "fast", "swap", "winstd")
MODES = ("throughput", "latency")
ARM_KINDS = ("bbo", "upd")

DEFAULT_PREFIX = "data/processed/split/prefix.itch"
DEFAULT_SLICE = "data/processed/split/slice.itch"
DEFAULT_SEEDS = "data/processed/split/window_seeds.csv"
DEFAULT_PROFILE = "data/raw/profile_07302019.json"

DEFAULT_SINK_DIR = "data/processed/bench_bbo_sink"

# PREREG.md's own thresholds. Frozen there, not chosen here.
EP2_INDEX_FLOOR = 0.50     # C-swap must recover at least half the C-base -> C-fast gap
EP2_LEVEL_CEILING = 0.15   # the level container must account for less than 15 %
EP4_THRESHOLD = 0.01       # window overflow under 1 % of level operations for the thick names

# Rule 5.3's thresholds. Fixed in writing before the BBO run, not chosen here.
# D = R_bbo / R_upd is the factor by which the top-of-book read moved the speedup ratio, measured
# against an update-only arm in the SAME session; the registered paired-ratio interval was about +-4.5 %, so
# a move beyond twice that is not round-to-round noise on this machine.
CASE_D_LO = 0.90
CASE_D_HI = 1.10
T12_UPD_RATIO_CI = (2.473, 2.713)   # the registered base/fast paired-ratio 95 % interval (r114-r120)

CASE_LABEL = {
    1: "HOLDS: the interval clears 1.0 and the read did not move the ratio",
    2: "WEAKER: the interval clears 1.0 but the read narrowed the gap",
    3: "STRONGER: the interval clears 1.0 and the read widened the gap",
    4: "LOST: no reliable speedup once the top of book is read after every message",
}


# --------------------------------------------------------------------------- pure statistics

def percentile(values, q: float) -> float:
    """Linear interpolation between order statistics (numpy's default, and lob_bench's).

    `values` need not be sorted; a copy is sorted here. `q` is a share in [0, 1].
    """
    v = sorted(float(x) for x in values)
    if not v:
        raise ValueError("percentile of an empty sample")
    r = q * (len(v) - 1)
    lo = int(r)
    hi = min(lo + 1, len(v) - 1)
    return v[lo] * (1.0 - (r - lo)) + v[hi] * (r - lo)


def bootstrap_ci(values, reps: int = 10000, alpha: float = 0.05, seed: int = 20260723) -> dict:
    """Percentile bootstrap of the MEAN over runs.

    Seeded, so two calls on the same sample give the same interval and a published number can be
    reproduced. With a single run there is no interval to give: that is reported as such rather
    than as a zero-width one, which would read as perfect precision.
    """
    vals = [float(v) for v in values]
    n = len(vals)
    if n == 0:
        return {"n": 0, "mean": None, "lo": None, "hi": None, "reps": 0,
                "note": "no runs"}
    mean = sum(vals) / n
    if n == 1:
        return {"n": 1, "mean": mean, "lo": None, "hi": None, "reps": 0,
                "note": "one run: the bootstrap needs at least two, so no interval is reported"}
    rng = random.Random(seed)
    means = []
    for _ in range(reps):
        total = 0.0
        for _ in range(n):
            total += vals[rng.randrange(n)]
        means.append(total / n)
    means.sort()
    return {"n": n, "mean": mean, "lo": percentile(means, alpha / 2.0),
            "hi": percentile(means, 1.0 - alpha / 2.0), "reps": reps,
            "alpha": alpha, "seed": seed}


def paired_ratios(by_round: dict, numerator: str, denominator: str) -> list:
    """One ratio per round, using only rounds where both arms ran and the denominator is non-zero.

    `by_round` maps round index -> {config: value}. Values are ns per message, so
    base/fast is the speedup factor.
    """
    out = []
    for r in sorted(by_round):
        vals = by_round[r]
        a, b = vals.get(numerator), vals.get(denominator)
        if a is None or b is None or b == 0:
            continue
        out.append(float(a) / float(b))
    return out


def ep2_shares(by_round: dict) -> list:
    """(base - swap) / (base - fast) per round: the share of the gap the order index recovers.

    Rounds where C-fast is not faster than C-base are skipped and counted by the caller: the
    quantity is a share OF A GAP, and with no gap (or a negative one) it is not defined. Hiding
    that by returning a large number would turn "E-P1 failed" into "E-P2 held spectacularly".
    """
    out = []
    for r in sorted(by_round):
        vals = by_round[r]
        base, fast, swap = vals.get("base"), vals.get("fast"), vals.get("swap")
        if base is None or fast is None or swap is None:
            continue
        gap = float(base) - float(fast)
        if gap <= 0:
            continue
        out.append((float(base) - float(swap)) / gap)
    return out


def kendall_tau(xs, ys):
    """Kendall's tau-a over paired values, with tied pairs dropped. None when nothing is comparable.

    Three configurations give three pairs, so tau is -1, -1/3, +1/3 or +1; it is reported next to
    the two orderings rather than instead of them.
    """
    n = len(xs)
    if n != len(ys) or n < 2:
        return None
    conc = disc = 0
    for i in range(n):
        for j in range(i + 1, n):
            s = (float(xs[i]) - float(xs[j])) * (float(ys[i]) - float(ys[j]))
            if s > 0:
                conc += 1
            elif s < 0:
                disc += 1
    total = conc + disc
    return None if total == 0 else (conc - disc) / total


def ranking(means: dict) -> list:
    """Configurations ordered fastest first (smallest value first); ties broken by name."""
    return [c for c, _ in sorted(means.items(), key=lambda kv: (kv[1], kv[0]))]


def rank_agreement(throughput_means: dict, latency_means: dict) -> dict:
    """E-P3: does the sampled per-message ranking agree with the throughput ranking?

    Both are "smaller is better" (ns per message, and the sampled p50 in ns), so the two orderings
    are directly comparable. Both are reported whether or not they agree, as E-P3 requires.
    """
    shared = sorted(set(throughput_means) & set(latency_means))
    tput = ranking({c: throughput_means[c] for c in shared})
    lat = ranking({c: latency_means[c] for c in shared})
    xs = [throughput_means[c] for c in shared]
    ys = [latency_means[c] for c in shared]
    return {"configs": shared, "throughput_ranking": tput, "latency_ranking": lat,
            "agree": tput == lat, "kendall_tau": kendall_tau(xs, ys)}


def ep4_table(rows: list, names: list, threshold: float = EP4_THRESHOLD) -> dict:
    """E-P4: overflow share for the thick names, from lob_bench's per-symbol slice counters.

    `rows` is lob_bench's per_symbol_overflow rows; `names` is the day profile's top 15 by order
    messages. A name lob_bench did not report (its row fell outside --top-symbols, or it had no
    level operation in the slice) is listed under `missing` rather than silently scored as 0 %.
    """
    by_name = {r["symbol"]: r for r in rows if r.get("symbol")}
    out, missing = [], []
    for name in names:
        r = by_name.get(name)
        if r is None:
            missing.append(name)
            continue
        lv = int(r["level_ops"])
        of = int(r["overflow_ops"])
        share = (of / lv) if lv else None
        out.append({"symbol": name, "level_ops": lv, "overflow_ops": of,
                    "overflow_share": share, "seeded": bool(r.get("seeded", False)),
                    "under_threshold": (share is not None and share < threshold)})
    worst = max((o["overflow_share"] for o in out if o["overflow_share"] is not None),
                default=None)
    return {"threshold": threshold, "names": out, "missing": missing,
            "names_checked": len(out), "names_under_threshold":
                sum(1 for o in out if o["under_threshold"]),
            "worst_overflow_share": worst}


def verdict(holds, *, determined: bool = True, note: str = "") -> dict:
    """A prediction's outcome: held / failed / undetermined, never a bare boolean."""
    if not determined:
        return {"outcome": "undetermined", "note": note}
    return {"outcome": "held" if holds else "failed", "note": note}


def ci_excludes(ci: dict, value: float):
    """True/False when the interval is known and clear of `value`, None when there is no interval."""
    if ci.get("lo") is None or ci.get("hi") is None:
        return None
    return ci["lo"] > value or ci["hi"] < value


# ------------------------------------------------------------- rule 5.3, fixed before the runs

def headline_case(r_bbo_ci, d_mean):
    """Which of rule 5.3's four cases this run falls in: 1 HOLDS, 2 WEAKER, 3 STRONGER, 4 LOST.

    `r_bbo_ci` is the bootstrap interval of the paired base/fast ratio on the BBO arms; `d_mean`
    is the point estimate of D = R_bbo / R_upd. Nothing else enters the decision, and the decision
    is what the README is allowed to lead with.

    Two things about the boundaries, both from the written rule and neither chosen here:

    * **Case 4 is checked first** and its condition is `CI_lo <= 1.0`, so an interval that merely
      touches 1.0 is a null result. A `<` here would let a run whose interval contains 1.0 be
      published as a speedup on the strength of D alone.
    * **D exactly 0.90 or 1.10 is case 1.** Section 5's tie rule gives a boundary to "the branch
      that claims less", and case 1 claims the read changed nothing, where 2 and 3 claim it
      narrowed or widened the gap.

    With no interval (one round) or no D (no update-only arm in the same session), the rule's
    condition cannot be evaluated at all: that is None, not case 4. Calling it LOST would be its own
    claim -- "no reliable speedup" -- made on a run that measured nothing either way.
    """
    lo = (r_bbo_ci or {}).get("lo")
    if lo is None:
        return None
    if lo <= 1.0:
        return 4
    if d_mean is None:
        return None
    if d_mean < CASE_D_LO:
        return 2
    if d_mean > CASE_D_HI:
        return 3
    return 1


def twobytwo_shares(by_round: dict) -> dict:
    """E-P2's mechanism split over the full 2x2 of the two changes (finding M4), per round.

    `by_round` maps round -> {config: ns per message} for the BBO throughput arms. The four arms
    are the 2x2 of "window levels?" and "open-addressing index?": base (neither), swap (index
    only), winstd (window only), fast (both). With the gap G = base - fast:

    * index share, **swap order** = (base - swap) / G -- what the index recovers on std::map levels;
    * index share, **window order** = (winstd - fast) / G -- what it recovers on window levels;
    * **interaction** = (base - swap - winstd + fast) / G, which is exactly the difference between
      those two shares.

    The registered run could only report the first and had to take the level container's share as the residual
    1 - index share, which absorbed the interaction silently. Each quantity uses only the arms it
    needs, so a run without winstd still yields the registered share rather than nothing.

    Rounds where C-fast is not faster than C-base are skipped, for the reason `ep2_shares` gives:
    a share of a gap is undefined when there is no gap, and returning a large number would turn a
    failed E-P1 into a spectacular E-P2.
    """
    swap_order, window_order, interaction = [], [], []
    usable = 0
    for r in sorted(by_round):
        v = by_round[r]
        base, fast = v.get("base"), v.get("fast")
        if base is None or fast is None:
            continue
        gap = float(base) - float(fast)
        if gap <= 0:
            continue
        usable += 1
        swap, winstd = v.get("swap"), v.get("winstd")
        if swap is not None:
            swap_order.append((float(base) - float(swap)) / gap)
        if winstd is not None:
            window_order.append((float(winstd) - float(fast)) / gap)
        if swap is not None and winstd is not None:
            interaction.append((float(base) - float(swap) - float(winstd) + float(fast)) / gap)
    return {"index_share_swap_order": swap_order, "index_share_window_order": window_order,
            "interaction_share": interaction, "rounds_usable": usable,
            "rounds_total": len(by_round)}


def reproduced(r_upd_mean, ci=T12_UPD_RATIO_CI):
    """Rule 5.3's reproduction flag: did this session's update-only ratio land in the registered interval?

    The rule says the readout reports a failure when the mean "falls OUTSIDE the registered CI
    [2.473, 2.713]", so an endpoint is inside. None when there is no update-only ratio to check.

    A False does not invalidate the headline: rule 5.3's case is decided on D, which is same-session
    and so immune to drift since the registered run. What it does is mark r114-r120 superseded for the headline
    (they stay as the registered verdicts) and send every README number to this session.
    """
    if r_upd_mean is None:
        return None
    return ci[0] <= float(r_upd_mean) <= ci[1]


def sink_agree(round_runs) -> dict:
    """Rule 5.3's `bench_bbo_checksum_agree`, for the runs of ONE round.

    Each element needs `bbo_read`, and `sink` (the integer in that run's sidecar, or None when the
    sidecar is missing). Every BBO arm folds price, shares and count of both sides of the touch
    after every book message into one 64-bit value, so if the four layouts ever disagree about the
    top of book, the folds differ -- it is a cross-layout equivalence check on the thing the read
    actually reads, free of charge, over the whole slice.

    The value itself is derived from prices and never leaves `data/processed/`, so what comes back
    here is a true/false and some counts and never the fold. With fewer than two sidecars to compare
    there is nothing to agree about, which is None rather than True: a single arm agreeing with
    itself is not evidence.
    """
    bbo = [r for r in round_runs if r.get("bbo_read")]
    with_sink = [r for r in bbo if r.get("sink") is not None]
    values = {int(r["sink"]) for r in with_sink}
    reads = {int(r["bbo_reads"]) for r in bbo if r.get("bbo_reads") is not None}
    return {
        "bbo_arms": [r.get("arm") for r in bbo],
        "arms_compared": len(with_sink),
        "sinks_missing": len(bbo) - len(with_sink),
        "agree": (len(values) == 1) if len(with_sink) >= 2 else None,
        "reads_agree": (len(reads) == 1) if reads else None,
        "note": "the fold itself stays under data/processed/ (data rule); only agreement is here",
    }


# --------------------------------------------------------------------------- arms and the plan

class Arm(NamedTuple):
    """One measurement: a mode, whether the timed loop reads the touch, and a configuration."""

    mode: str
    kind: str
    config: str

    @property
    def key(self) -> str:
        return f"{self.mode}:{self.kind}:{self.config}"


def parse_arms(spec: str) -> list:
    """`--arms throughput:bbo:base,throughput:upd:fast` -> [Arm, ...]; raises on anything else.

    Strict on purpose. A typo'd configuration name that fell through to a default would spend
    about 9 minutes measuring the wrong arm, and a duplicate would silently pair a round with
    itself.
    """
    arms, seen = [], set()
    for token in (t.strip() for t in str(spec).split(",")):
        if not token:
            continue
        parts = token.split(":")
        if len(parts) != 3:
            raise ValueError(f"arm {token!r} is not <mode>:<bbo|upd>:<config>")
        mode, kind, config = parts
        if mode not in MODES:
            raise ValueError(f"arm {token!r}: mode must be one of {MODES}")
        if kind not in ARM_KINDS:
            raise ValueError(f"arm {token!r}: kind must be one of {ARM_KINDS}")
        if config not in ALL_CONFIGS:
            raise ValueError(f"arm {token!r}: config must be one of {ALL_CONFIGS}")
        arm = Arm(mode, kind, config)
        if arm.key in seen:
            raise ValueError(f"arm {token!r} is listed twice")
        seen.add(arm.key)
        arms.append(arm)
    if not arms:
        raise ValueError("--arms is empty")
    return arms


def default_arms(configs, modes) -> list:
    """The registered run, unchanged: every registered configuration in every mode, with no BBO read."""
    return [Arm(mode, "upd", cfg) for mode in modes for cfg in configs]


def run_stem(round_: int, arm: Arm) -> str:
    """The run file's name, e.g. r03_throughput_bbo_fast: round and arm, nothing else.

    The arm is in the name because one round now holds two runs of the same configuration in the
    same mode, and because --resume identifies a run by its path before it trusts anything inside
    it.
    """
    return f"r{round_:02d}_{arm.mode}_{arm.kind}_{arm.config}"


def round_order_arms(arms, rng: random.Random) -> list:
    """The arms of one round, shuffled from a seeded generator, grouped by mode.

    Grouping exists for one reason: with the default arm list this consumes the generator exactly
    as the registered run's `for mode in modes: for cfg in round_order(configs, rng)` did, so re-running the
    registered benchmark is still the same experiment. Rule 5.3's arm lists are single-mode (the BBO run is
    all throughput, the latency run all latency), where the grouping degenerates to one shuffle of the whole
    list, which is what "in a seeded random order" asks for.
    """
    groups: list = []
    for arm in arms:
        for g in groups:
            if g[0].mode == arm.mode:
                g.append(arm)
                break
        else:
            groups.append([arm])
    out = []
    for g in groups:
        order = list(g)
        rng.shuffle(order)
        out.extend(order)
    return out


def plan_runs(arms, rounds: int, rng: random.Random) -> list:
    """The whole seeded (round, arm) order, generated in one pass before anything runs.

    Rule 5.4: --resume regenerates this first and consumes the generator identically, so a restart
    measures the remaining arms in the order the uninterrupted run would have measured them.
    """
    plan = []
    for r in range(rounds):
        for arm in round_order_arms(arms, rng):
            plan.append((r, arm))
    return plan


# --------------------------------------------------------- resume: is this run file trustworthy?

def run_matches(doc, arm: Arm, *, limit, seeds, binary_sha256) -> list:
    """Every reason this run JSON is not the run the plan asks for; empty means it is.

    Reasons rather than a bool so a re-run can say WHY, which on a 1.4 h benchmark is the
    difference between a one-line log entry and an hour of guessing.
    """
    if not doc:
        return ["missing"]
    bad = []
    if doc.get("complete") is not True:
        bad.append("incomplete")
    if doc.get("config") != arm.config:
        bad.append("config")
    if doc.get("mode") != arm.mode:
        bad.append("mode")
    if bool(doc.get("bbo_read")) != (arm.kind == "bbo"):
        bad.append("bbo_read")
    if doc.get("limit") != limit:
        bad.append("limit")
    if (doc.get("files") or {}).get("seeds") != seeds:
        bad.append("seeds")
    if doc.get("binary_sha256") != binary_sha256:
        bad.append("binary_sha256")
    if not doc.get("session_id"):
        bad.append("session_id")
    return bad


def round_session(pairs, *, limit, seeds, binary_sha256):
    """The one `session_id` a round's runs share, or None when the round must be re-run whole.

    `pairs` is [(arm, doc or None), ...] for every arm the plan puts in that round. All or nothing:
    rule 5.3's ratios are paired within a round, so a round assembled from two machine states would
    put a drift into the ratio and call it the top-of-book read.
    """
    if not pairs:
        return None
    sessions = set()
    for arm, doc in pairs:
        if run_matches(doc, arm, limit=limit, seeds=seeds, binary_sha256=binary_sha256):
            return None
        sessions.add(doc["session_id"])
    return sessions.pop() if len(sessions) == 1 else None


# --------------------------------------------------------------------------- run plumbing

def bench_binary(explicit: str | None = None) -> Path:
    """Where tools/run.sh would find lob_bench, without rebuilding (run.sh rebuilds every call)."""
    if explicit:
        return Path(explicit)
    build = os.environ.get("LOB_BUILD")
    root = Path(build) if build else Path.home() / "lob-build" / Path.cwd().name
    return root / "bin" / "lob_bench"


def round_order(configs, rng: random.Random) -> list:
    """The configurations for one round, shuffled from a seeded generator.

    Superseded by `round_order_arms` as the driver's own path, and kept because it IS the
    definition of the registered run's order: `test_round_order_arms_reproduces_t12s_rng_consumption_exactly`
    checks the arm-aware version against this one, so the registered benchmark can still be
    re-run as the same experiment.
    """
    order = list(configs)
    rng.shuffle(order)
    return order


def sha256_file(path) -> str:
    """The binary's hash, so --resume cannot reuse a round measured by a different build."""
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def write_json_atomic(path, obj) -> Path:
    """Write JSON to `<path>.bench.tmp` and rename it into place (rule 5.4).

    `lob_bench` already does this for its own run file; this is for the two files THIS module
    writes into a run directory a killed process might be holding open -- the per-round progress
    summary, and the run JSON after its arm, session and binary hash are stamped in. A half-written
    run JSON that a later --resume read as a finished round is the one failure the whole retry
    design exists to prevent.
    """
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    tmp = p.with_name(p.name + ".bench.tmp")
    with open(tmp, "w", encoding="utf-8") as fh:
        json.dump(obj, fh, indent=2, sort_keys=False)
        fh.write("\n")
    os.replace(tmp, p)
    return p


def load_run(path):
    """A run JSON, or None when it is absent or unreadable (a killed write, a truncated file)."""
    try:
        with open(path, encoding="utf-8") as fh:
            return json.load(fh)
    except (OSError, ValueError):
        return None


def read_sink(path):
    """The one integer in a BBO sidecar, or None. Never stored in anything this module writes."""
    if not path:
        return None
    try:
        with open(path, encoding="utf-8") as fh:
            return int(fh.read().strip())
    except (OSError, ValueError):
        return None


def run_one(binary: Path, arm: Arm, out_json: Path, *, prefix: str, slice_: str,
            seeds: str, limit: int | None, top_symbols: int, bbo_sink: str = "") -> dict:
    """One fresh lob_bench process for one arm. `--seeds` goes to every arm, including winstd."""
    cmd = [str(binary), "--config", arm.config, "--mode", arm.mode, "--prefix", prefix,
           "--slice", slice_, "--out", str(out_json), "--top-symbols", str(top_symbols)]
    if seeds:
        cmd += ["--seeds", seeds]
    if limit is not None and limit >= 0:
        cmd += ["--limit", str(limit)]
    if arm.kind == "bbo":
        cmd.append("--bbo")
        if bbo_sink:
            cmd += ["--bbo-sink", bbo_sink]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(f"lob_bench {arm.key} failed ({proc.returncode}): "
                           f"{proc.stderr.strip() or proc.stdout.strip()}")
    doc = load_run(out_json)
    if doc is None:
        raise RuntimeError(f"lob_bench {arm.key} wrote no readable JSON at {out_json}")
    return doc


def top_names(profile_path: str, k: int = 15) -> list:
    """The day profile's top stocks by order messages: E-P4's "thick names", as committed."""
    with open(profile_path, encoding="utf-8") as fh:
        prof = json.load(fh)
    return [name for name, _ in prof.get("top_stocks_by_order_messages", [])][:k]


# --------------------------------------------------------------------------- the analysis

def throughput_ns(run: dict) -> float:
    return float(run["slice_timing"]["ns_per_msg"])


def latency_p50_ns(run: dict) -> float:
    return float(run["latency"]["ns"]["p50"])


def summarise(runs: list, names: list, *, reps: int, seed: int) -> dict:
    """Everything E-P1..E-P4 needs, from the list of per-run lob_bench JSONs."""
    tput = [r for r in runs if r["mode"] == "throughput"]
    lat = [r for r in runs if r["mode"] == "latency"]

    def by_config(sel, value):
        out = {}
        for r in sel:
            out.setdefault(r["config"], []).append(value(r))
        return out

    def by_round(sel, value):
        out = {}
        for r in sel:
            out.setdefault(r["round"], {})[r["config"]] = value(r)
        return out

    tput_vals = by_config(tput, throughput_ns)
    lat_vals = {k: v for k, v in by_config(lat, latency_p50_ns).items()}
    lat_p99 = by_config(lat, lambda r: float(r["latency"]["ns"]["p99"]))

    tput_ci = {c: bootstrap_ci(v, reps=reps, seed=seed) for c, v in tput_vals.items()}
    lat_ci = {c: bootstrap_ci(v, reps=reps, seed=seed) for c, v in lat_vals.items()}
    p99_ci = {c: bootstrap_ci(v, reps=reps, seed=seed) for c, v in lat_p99.items()}

    tput_rounds = by_round(tput, throughput_ns)
    ratios = {}
    for cfg in ("fast", "swap"):
        vals = paired_ratios(tput_rounds, "base", cfg)
        ratios[f"base_over_{cfg}"] = {"per_round": vals,
                                      "ci": bootstrap_ci(vals, reps=reps, seed=seed)}

    shares = ep2_shares(tput_rounds)
    rounds_total = len(tput_rounds)
    share_ci = bootstrap_ci(shares, reps=reps, seed=seed)

    means = {c: tput_ci[c]["mean"] for c in tput_ci}
    lat_means = {c: lat_ci[c]["mean"] for c in lat_ci}

    # --- E-P1
    ep1_ci = ratios["base_over_fast"]["ci"]
    ep1_excl = ci_excludes(ep1_ci, 1.0)
    faster = (means.get("fast") is not None and means.get("base") is not None
              and means["fast"] < means["base"])
    ep1 = verdict(faster and ep1_excl is True,
                  determined=ep1_excl is not None,
                  note=("C-fast is {} C-base on the mean; the paired-ratio interval {} 1.0"
                        .format("faster than" if faster else "not faster than",
                                {True: "excludes", False: "contains", None: "is not available for"}
                                [ep1_excl])))

    # --- E-P2: the share of the gap the index recovers, and the remainder left to the levels.
    index_share = share_ci["mean"]
    level_share = None if index_share is None else 1.0 - index_share
    ep2_determined = index_share is not None and len(shares) > 0
    ep2 = verdict(ep2_determined and index_share >= EP2_INDEX_FLOOR
                  and level_share < EP2_LEVEL_CEILING,
                  determined=ep2_determined,
                  note=("index share >= {:.0%} and level-container share < {:.0%}; the level share "
                        "is the residual 1 - index share, so it carries any interaction between the "
                        "two changes".format(EP2_INDEX_FLOOR, EP2_LEVEL_CEILING)))

    # --- E-P3
    agreement = rank_agreement({c: v for c, v in means.items() if v is not None},
                               {c: v for c, v in lat_means.items() if v is not None})
    ep3 = verdict(agreement["agree"], determined=len(agreement["configs"]) >= 2,
                  note="both rankings are reported whatever the outcome (PREREG.md E-P3)")

    # --- E-P4: deterministic counters, so every C-fast run should report identical per-symbol
    # rows. Whether they actually did is checked rather than assumed.
    fast_runs = [r for r in runs if r["config"] == "fast"]
    per_symbol = []
    rows_agree = None
    if fast_runs:
        def sig(r):
            return {row["symbol"]: (row["level_ops"], row["overflow_ops"])
                    for row in r["per_symbol_overflow"]["rows"]}
        first = sig(fast_runs[0])
        rows_agree = all(sig(r) == first for r in fast_runs[1:])
        per_symbol = fast_runs[0]["per_symbol_overflow"]["rows"]
    ep4_data = ep4_table(per_symbol, names)
    ep4_determined = ep4_data["names_checked"] > 0
    ep4 = verdict(ep4_determined and not ep4_data["missing"]
                  and ep4_data["names_under_threshold"] == ep4_data["names_checked"],
                  determined=ep4_determined,
                  note="overflow share is over the timed slice only, not the prefix that built "
                       "the book")

    return {
        "rounds": rounds_total,
        "throughput_ns_per_msg": tput_ci,
        "latency_p50_ns": lat_ci,
        "latency_p99_ns": p99_ci,
        "paired_ratio_per_round": ratios,
        "ep2": {"share_definition": "(base - swap) / (base - fast), ns per message, per round",
                "per_round": shares, "rounds_usable": len(shares), "rounds_total": rounds_total,
                "index_share": share_ci, "level_container_share": level_share,
                "index_floor": EP2_INDEX_FLOOR, "level_ceiling": EP2_LEVEL_CEILING},
        "ep3": agreement,
        "ep4": dict(ep4_data, per_symbol_rows_agree_across_runs=rows_agree),
        "predictions": {"E-P1": ep1, "E-P2": ep2, "E-P3": ep3, "E-P4": ep4},
    }


def fixpass_summary(runs: list, sinks: dict | None = None, *, reps: int = 10000,
                    seed: int = 20260723, rounds_reused: int = 0) -> dict:
    """Every quantity rule 5.3 names, plus the case, the sink verdict, the rehash flags and the
    session count, from the per-run JSONs of a `--arms` run.

    `sinks` maps a run's JSON path to the integer in its sidecar; it is a separate argument, and not
    a field on the run, so the fold cannot end up in anything written to results/ -- only
    `sink_agree`'s true/false does.

    Each quantity is per round and paired within the round, then bootstrapped over rounds with the
    same seeded `bootstrap_ci` as the registered summary. Pairing within a round is what makes the
    BBO read's cost attributable at all: `base_bbo - base_upd` is two processes a few minutes apart
    on one machine state, where comparing against the registered run would be two sessions a day apart.
    """
    sinks = sinks or {}
    rounds_all = sorted({r["round"] for r in runs})
    tput = [r for r in runs if r.get("mode") == "throughput"]

    def grid(kind):
        out: dict = {}
        for r in tput:
            if r.get("arm_kind") == kind:
                out.setdefault(r["round"], {})[r["config"]] = throughput_ns(r)
        return out

    bbo, upd = grid("bbo"), grid("upd")

    def ci(values):
        return {"per_round": values, "ci": bootstrap_ci(values, reps=reps, seed=seed)}

    r_bbo = paired_ratios(bbo, "base", "fast")
    r_upd = paired_ratios(upd, "base", "fast")

    # D is formed per round from the two ratios of THAT round and only then bootstrapped, rather
    # than as a ratio of the two means: the whole point is that both ratios saw the same machine.
    d_vals = []
    for rd in sorted(set(bbo) & set(upd)):
        b, u = bbo[rd], upd[rd]
        if {"base", "fast"} <= set(b) and {"base", "fast"} <= set(u) and b["fast"] and u["fast"]:
            ru = u["base"] / u["fast"]
            if ru:
                d_vals.append((b["base"] / b["fast"]) / ru)

    cost = {}
    for cfg in ALL_CONFIGS:
        vals = [bbo[rd][cfg] - upd[rd][cfg] for rd in sorted(set(bbo) & set(upd))
                if cfg in bbo[rd] and cfg in upd[rd]]
        if vals:
            cost[cfg] = ci(vals)

    raw = twobytwo_shares(bbo)
    twobytwo = {
        "definition": {
            "index_share_swap_order": "(base - swap) / (base - fast), BBO arms",
            "index_share_window_order": "(winstd - fast) / (base - fast), BBO arms",
            "interaction_share": "(base - swap - winstd + fast) / (base - fast), BBO arms",
        },
        "rounds_usable": raw["rounds_usable"], "rounds_total": raw["rounds_total"],
        "level_container_means": "layout, pointer chasing and allocator churn together (M4)",
    }
    for key in ("index_share_swap_order", "index_share_window_order", "interaction_share"):
        twobytwo[key] = ci(raw[key])
    s1 = twobytwo["index_share_swap_order"]["ci"]["mean"]
    s2 = twobytwo["index_share_window_order"]["ci"]["mean"]
    twobytwo["index_share_spread"] = None if (s1 is None or s2 is None) else abs(s1 - s2)

    r_bbo_block, r_upd_block, d_block = ci(r_bbo), ci(r_upd), ci(d_vals)
    case = headline_case(r_bbo_block["ci"], d_block["ci"]["mean"])

    per_round_sink = {}
    for rd in rounds_all:
        per_round_sink[str(rd)] = sink_agree(
            [{"arm": r.get("arm"), "bbo_read": bool(r.get("bbo_read")),
              "bbo_reads": r.get("bbo_reads"), "sink": sinks.get(r.get("run_json"))}
             for r in runs if r["round"] == rd])
    decided = [v["agree"] for v in per_round_sink.values() if v["agree"] is not None]

    rehash: dict = {}
    for r in runs:
        entry = rehash.setdefault(r["arm"], {"rounds": 0, "rehashed": 0})
        entry["rounds"] += 1
        entry["rehashed"] += 1 if r.get("rehash_in_slice") else 0
    for entry in rehash.values():
        entry["any"] = entry["rehashed"] > 0

    by_arm: dict = {}
    lat_arm: dict = {}
    for r in runs:
        by_arm.setdefault(r["arm"], []).append(throughput_ns(r))
        if r.get("mode") == "latency" and "latency" in r:
            lat_arm.setdefault(r["arm"], []).append(r["latency"]["ns"])

    return {
        "note": POST_HOC,
        "rounds": len(rounds_all),
        "rounds_reused": rounds_reused,
        "sessions": len({r["session_id"] for r in runs if r.get("session_id")}),
        "arms": sorted({r["arm"] for r in runs}),
        "ns_per_msg": {k: bootstrap_ci(v, reps=reps, seed=seed) for k, v in by_arm.items()},
        "latency_ns": {k: {q: bootstrap_ci([d[q] for d in v], reps=reps, seed=seed)
                           for q in ("p50", "p90", "p99", "p999")}
                       for k, v in lat_arm.items()},
        "ratios": {"r_bbo": r_bbo_block, "r_upd": r_upd_block, "d": d_block,
                   "definition": "r_bbo = base_bbo / fast_bbo, r_upd = base_upd / fast_upd, "
                                 "D = r_bbo / r_upd, all per round then bootstrapped"},
        "bbo_cost_ns": cost,
        "twobytwo": twobytwo,
        "headline_case": case,
        "headline_case_label": CASE_LABEL.get(case, "undetermined: rule 5.3 needs an interval for "
                                                   "R_bbo and a D from the same session"),
        "reproduced": reproduced(r_upd_block["ci"]["mean"]),
        "reproduced_against": list(T12_UPD_RATIO_CI),
        "sink": {"per_round": per_round_sink, "rounds_compared": len(decided),
                 "agree": (all(decided) if decided else None)},
        "rehash_in_slice": rehash,
        "memory": {r["arm"]: r.get("memory") for r in runs if r.get("mode") == "throughput"},
        "thresholds": {"d_lo": CASE_D_LO, "d_hi": CASE_D_HI,
                       "t12_upd_ratio_ci": list(T12_UPD_RATIO_CI)},
    }


# ------------------------------------------------- rule 5.3's readout: generated prose
#
# results/bench_wsl2_bbo.md is written from the run JSON by the functions below, and every branch of
# it is pinned in analysis/test_bench_fixpass.py. Nobody reads the numbers and then picks a
# sentence: `headline_case` turns the numbers into one of rule 5.3's four cases, and
# `case_sentences` fixes what that case is allowed to say. The registered readout
# results/bench_wsl2.md is never touched.

# The 2x2 wording rule's boundary. The rule says the shares must "differ by at most 10 percentage
# points" for the order-robust branch; section 5's preamble says a number exactly on a boundary
# takes the branch that claims less, and quoting NO single index share claims less than quoting one.
# So the comparison is strict: a spread of exactly 10.0 pp is order-dependent.
READOUT_SPREAD_PP = 0.10

LEVEL_CONTAINER = "level container (layout, pointer chasing and allocator churn together)"

# The banned phrases that could plausibly reach a benchmark readout. The whole list is in
# analysis/report.py, the repo-wide checker; the readout checks itself here so a regeneration cannot reintroduce one.
READOUT_BANNED = (
    "feed cannot decide",
    "undecidable",
    "independent re-run",
    "independent implementations",
    "three independent",
    "independent confirmation",
    "before the first real-data run",
    "attributable to the index and the level container and nothing else",
    "69-86",
)

CONFIG_READOUT_LABEL = {
    "base": "C-base (std::map levels, std::unordered_map index)",
    "fast": "C-fast (price-window array, open-addressing index)",
    "swap": "C-swap (std::map levels, open-addressing index)",
    "winstd": "winstd (price-window array, std::unordered_map index)",
}
PER_TYPE_ORDER = ("A", "F", "E", "C", "X", "D", "U")


def _ns(x, places: int = 1) -> str:
    return "-" if x is None else f"{x:.{places}f}"


def _ratio(x) -> str:
    return "-" if x is None else f"{x:.3f}"


def _int(x) -> str:
    return "-" if x is None else f"{int(x):,}"


def _band(block, fmt=_ns) -> str:
    """mean [lo, hi] from a bootstrap block, or just the mean when there is no interval."""
    if not block:
        return "-"
    ci = block.get("ci", block)
    if ci.get("lo") is None or ci.get("hi") is None:
        return fmt(ci.get("mean"))
    return f"{fmt(ci['mean'])} [{fmt(ci['lo'])}, {fmt(ci['hi'])}]"


def _mean(block):
    if not block:
        return None
    return (block.get("ci") or block).get("mean")


def twobytwo_wording(index_share_swap_order, index_share_window_order, *,
                     threshold: float = READOUT_SPREAD_PP) -> dict:
    """Rule 5.3's 2x2 wording rule: is the mechanism split order-robust or order-dependent?

    Returns the branch, the spread, the sentence that branch is allowed to say, and
    `level_dominates_allowed` -- the gate on the one sentence the written rule singles out ("the level
    container, not the index, explains the speedup"), which needs BOTH an order-robust split and an
    index share below 50 % in both orders, and even then says "on this laptop".
    """
    s1, s2 = index_share_swap_order, index_share_window_order
    if s1 is None or s2 is None:
        return {
            "branch": "undetermined", "spread": None, "level_dominates_allowed": False,
            "text": "The 2x2 is undetermined: it needs all four arms in the same round, and this "
                    "run does not have them, so no index share is quoted.",
            "level_text": f"The {LEVEL_CONTAINER} share is not reported for this run.",
        }
    spread = abs(float(s1) - float(s2))
    robust = spread < float(threshold)
    below_half = float(s1) < 0.50 and float(s2) < 0.50
    if robust:
        text = (f"The split is order-robust on this laptop: swapping only the order index recovers "
                f"about {pct(s1, 1)} of the C-base -> C-fast gap, and {pct(s2, 1)} in the other "
                f"order, a spread of {spread * 100.0:.1f} percentage points.")
    else:
        text = (f"The split depends on which change comes first ({pct(s1, 1)} with std::map levels "
                f"against {pct(s2, 1)} with window levels, interaction "
                f"{signed_pct(float(s1) - float(s2), 1)}); no single index share is quoted.")
    allowed = bool(robust and below_half)
    if allowed:
        level_text = (f"On this laptop the {LEVEL_CONTAINER}, not the order index, explains most of "
                      f"the gap: the index recovers under half of it in both orders.")
    else:
        level_text = (f"The remainder of the gap sits in the {LEVEL_CONTAINER}; this run does not "
                      f"license the claim that it, rather than the index, explains the speedup.")
    return {"branch": "order-robust" if robust else "order-dependent", "spread": spread,
            "level_dominates_allowed": allowed, "text": text, "level_text": level_text}


def case_sentences(case, f: dict) -> list:
    """What rule 5.3's case is allowed to say, with this run's numbers in it.

    `f` carries the facts the table in section 5.3 names: the per-arm rates, R_bbo, R_upd, D and the
    per-arm cost of the read. Each case is a separate branch here and a separate test there, so the
    sentence cannot drift towards whichever reading of the numbers flatters the project.
    """
    head = (f"**C-fast {_ns(f.get('fast_bbo'))} ns/msg against C-base {_ns(f.get('base_bbo'))} "
            f"ns/msg, including a best-bid/offer read after every book message.** The paired ratio "
            f"is {_band(f.get('r_bbo'), _ratio)}.")
    cost = (f"The read costs C-fast {_band(f.get('cost_fast'))} ns/msg and C-base "
            f"{_band(f.get('cost_base'))} ns/msg, measured against update-only arms in the same "
            f"session.")
    d_mean = _mean(f.get("d"))
    registered = (f"This session's update-only arms give {_band(f.get('r_upd'), _ratio)}: that is "
                  f"the registered workload -- **update path only (registered workload)** -- and it "
                  f"is reported beside this headline, never in it.")
    mech = ("C-fast pays a two-level bitmap descent for the touch on every book message (a sum "
            "word, then an occ word, then count-leading-zeros, then a merge against the overflow "
            "map's begin()), where std::map pays a cached begin().")
    if case == 1:
        return [head,
                f"D = {_band(f.get('d'), _ratio)}: the read moved the ratio by "
                f"{signed_pct(None if d_mean is None else d_mean - 1.0, 1)} against the update-only "
                f"ratio measured in the same session, inside rule 5.3's +-10 % band, so the read did "
                f"not move it at all as far as this machine can tell.",
                cost,
                "The caveat that the timed loop never reads the book is retired: the loop now reads "
                "best(locate,'B') and best(locate,'S') of the message's own symbol after every "
                "A F E C X D U."]
    if case == 2:
        return [head,
                f"D = {_band(f.get('d'), _ratio)}: the read narrowed the gap by "
                f"{pct(None if d_mean is None else 1.0 - d_mean, 1)} against the update-only ratio "
                f"measured in the same session.",
                f"{cost} {mech}",
                registered]
    if case == 3:
        return [head,
                f"D = {_band(f.get('d'), _ratio)}: the read widened the gap by "
                f"{pct(None if d_mean is None else d_mean - 1.0, 1)} against the update-only ratio "
                f"measured in the same session.",
                cost,
                registered]
    if case == 4:
        return [f"Rule 5.3's case 4: **no reliable speedup once the top of book is read after every "
                f"message.** The paired ratio with the read is {_band(f.get('r_bbo'), _ratio)}, and "
                f"its interval does not clear 1.0.",
                f"C-fast is {_ns(f.get('fast_bbo'))} ns/msg against C-base "
                f"{_ns(f.get('base_bbo'))} ns/msg with the read. {cost} {mech}",
                "E-P1 stays as registered ('held') on the registered workload -- the update path, "
                "with no top-of-book read -- and this post-hoc result is reported directly beneath "
                "it, never in its place."]
    return ["**Undetermined.** Rule 5.3's case is undetermined for this run: the rule needs a "
            "bootstrap interval for R_bbo and a D formed from update-only arms in the same session, "
            "and this run does not have both, so nothing is claimed about the ratio."]


def reproduction_sentence(ok, r_upd_mean, ci=T12_UPD_RATIO_CI) -> str:
    """Rule 5.3's reproduction flag, in words."""
    span = f"[{ci[0]:.3f}, {ci[1]:.3f}]"
    if ok is None:
        return (f"There is no update-only ratio in this run, so the registered interval {span} "
                f"cannot be re-checked here.")
    if ok:
        return (f"The update-only arms land inside the registered interval: mean R_upd "
                f"{_ratio(r_upd_mean)} against {span} (r114-r120). The machine is in the state the "
                f"registered run measured.")
    return (f"The update-only ratio did not reproduce the registered run's interval (machine state differs): mean "
            f"R_upd {_ratio(r_upd_mean)} against the registered {span} (r114-r120). Every number quoted from "
            f"this run therefore comes from this session, and r114-r120 are superseded for the "
            f"headline while staying exactly as the registered verdicts. Rule 5.3's case is decided "
            f"on D, which is formed within a round, so this drift does not touch it.")


def strip_figures(messages, peak_msgs_per_s, ns_per_msg) -> dict:
    """A #8: the strip's derived figures, recomputed from a given ns/msg.

    The definitions are analysis/page.py's own (`replay_seconds = messages x ns / 1e9`,
    `peak_headroom_x = 1e9 / ns / peak`), so the only thing that changes is which rate goes in.
    """
    caveat = "per-second average; bursts inside a second are not measured"
    if ns_per_msg is None:
        return {"messages": messages, "peak_msgs_per_s": peak_msgs_per_s, "ns_per_msg": None,
                "replay_seconds": None, "peak_replay_ms": None, "peak_headroom_x": None,
                "caveat": caveat}
    ns = float(ns_per_msg)
    return {
        "messages": int(messages), "peak_msgs_per_s": int(peak_msgs_per_s), "ns_per_msg": ns,
        "replay_seconds": int(messages) * ns / 1e9,
        "peak_replay_ms": int(peak_msgs_per_s) * ns / 1e6,
        "peak_headroom_x": 1e9 / ns / int(peak_msgs_per_s),
        "caveat": caveat,
    }


def cost_zero_note(cost: dict) -> str:
    """Name the arms whose cost-of-the-read interval straddles zero, or say nothing.

    13.3 ns/msg with an interval of [-13.0, 38.7] is not a measured cost of 13.3 ns: it is a
    quantity this machine cannot tell from zero. Without this sentence the table reads as if both
    arms paid something, which is the kind of over-reading the follow-up pass exists to remove.
    """
    straddle, clear = [], []
    for cfg in ALL_CONFIGS:
        ci = (cost.get(cfg) or {}).get("ci") or {}
        lo, hi = ci.get("lo"), ci.get("hi")
        if lo is None or hi is None:
            continue
        (straddle if lo <= 0.0 <= hi else clear).append(cfg)
    if not straddle:
        return ""
    names = ", ".join(CONFIG_READOUT_LABEL[c].split(" (")[0] for c in straddle)
    rest = ", ".join(CONFIG_READOUT_LABEL[c].split(" (")[0] for c in clear)
    out = (f"The cost interval straddles zero for {names}, so on this machine the read is not "
           f"measurably more expensive there than no read at all -- std::map's begin() is cached, "
           f"and the two folds are a handful of ALU operations.")
    if clear:
        out += f" It is clear of zero for {rest}, which is where the narrowing comes from."
    return out


def per_type_table(run_docs: list) -> dict:
    """M6: per-message-type percentiles per arm, from the latency runs' own `per_type` blocks.

    Samples are summed over rounds and percentiles averaged over rounds -- the same mean the
    bootstrap reports, without an interval, because a percentile of a percentile over three rounds
    would be a precision this sample does not have. `n` is a SAMPLE count at stride 256, not a
    message count. A throughput run carries no per_type block and contributes nothing.
    """
    out: dict = {}
    for doc in run_docs or []:
        rows = (((doc.get("latency") or {}).get("per_type") or {}).get("rows") or [])
        if not rows:
            continue
        arm = doc.get("arm") or f"{doc.get('mode')}:?:{doc.get('config')}"
        for row in rows:
            cell = out.setdefault(arm, {}).setdefault(
                row["type"], {"n": 0, "rounds": 0, "p50": [], "p90": [], "p99": [], "p999": []})
            cell["n"] += int(row.get("n") or 0)
            cell["rounds"] += 1
            for q in ("p50", "p90", "p99", "p999"):
                if row.get(q) is not None:
                    cell[q].append(float(row[q]))
    for types in out.values():
        for cell in types.values():
            for q in ("p50", "p90", "p99", "p999"):
                vals = cell[q]
                cell[q] = (sum(vals) / len(vals)) if vals else None
    return out


def readout_blocked(fixpass: dict):
    """Rule 5.3 step 1: why the readout must not be written, or None when it may be.

    The BBO sinks are a cross-layout equivalence check on the thing the read reads. If they
    disagree, the arms are not measuring the same book and no timing comparison between them means
    anything, so the readout stops rather than reporting a ratio between two different answers.
    """
    sink = (fixpass or {}).get("sink") or {}
    if sink.get("agree") is False:
        return ("the BBO sinks disagree across arms: the layouts disagree on the touch "
                "(bench_bbo_checksum_agree = 0), so rule 5.3 step 1 stops here")
    if sink.get("agree") is None:
        return ("no round compared two BBO sidecars, so agreement on the touch across layouts is "
                "unverified (bench_bbo_checksum_agree is undefined)")
    return None


def render_fixpass_readout(doc: dict, latency: dict | None = None, per_type: dict | None = None,
                           strip: dict | None = None) -> str:
    """results/bench_wsl2_bbo.md, generated from the run JSON. Raises when rule 5.3 step 1 blocks."""
    fp = doc.get("fixpass") or {}
    blocked = readout_blocked(fp)
    if blocked:
        raise ValueError(f"readout blocked: {blocked}")

    ns_by_arm = fp.get("ns_per_msg") or {}

    def arm_mean(kind, cfg):
        return _mean(ns_by_arm.get(f"throughput:{kind}:{cfg}"))

    ratios = fp.get("ratios") or {}
    cost = fp.get("bbo_cost_ns") or {}
    facts = {
        "fast_bbo": arm_mean("bbo", "fast"), "base_bbo": arm_mean("bbo", "base"),
        "swap_bbo": arm_mean("bbo", "swap"), "winstd_bbo": arm_mean("bbo", "winstd"),
        "fast_upd": arm_mean("upd", "fast"), "base_upd": arm_mean("upd", "base"),
        "r_bbo": ratios.get("r_bbo"), "r_upd": ratios.get("r_upd"), "d": ratios.get("d"),
        "cost_fast": cost.get("fast"), "cost_base": cost.get("base"),
    }
    case = fp.get("headline_case")
    label = fp.get("headline_case_label") or CASE_LABEL.get(case, "undetermined")
    tt = fp.get("twobytwo") or {}
    wording = twobytwo_wording(_mean(tt.get("index_share_swap_order")),
                               _mean(tt.get("index_share_window_order")))
    msgs = ((doc.get("context") or {}).get("messages") or {})

    L = []
    L.append("# Benchmark readout with a top-of-book read inside the timed loop (POST-HOC)")
    L.append("")
    L.append(f"{POST_HOC}. Generated from `results/bench_wsl2_bbo.json` by "
             f"`python3 -m analysis.bench --readout`; every sentence here is selected by rule 5.3's "
             f"own functions in `analysis/bench.py`, whose thresholds were fixed in writing "
             f"before the run, and every branch is pinned in `analysis/test_bench_fixpass.py`.")
    L.append("")
    L.append(f"**{LAPTOP_LABEL}.** The registered readout `results/bench_wsl2.md` (r114-r120) "
             f"is not edited: the registered predictions stay as measured on the registered "
             f"workload, and everything below sits beside them, labelled post-hoc.")
    L.append("")

    L.append("## Run")
    L.append("")
    L.append(f"- {fp.get('rounds', 0)} rounds x {len(fp.get('arms') or [])} arms, one fresh process "
             f"per arm, interleaved in a seeded random order per round (seed {doc.get('seed')}); "
             f"same split files and seeds as the registered run.")
    L.append(f"- Arms: " + ", ".join(f"`{a}`" for a in sorted(fp.get("arms") or [])) + ". `bbo` "
             f"reads best(locate,'B') and best(locate,'S') of the message's own symbol inside the "
             f"timed region after every A F E C X D U; `upd` is the registered workload.")
    L.append(f"- Workload: an untimed prefix of {_int(msgs.get('prefix'))} messages replayed in "
             f"RAM, then the timed slice of {_int(msgs.get('slice'))} messages (10:00-11:00 ET).")
    L.append(f"- {fp.get('sessions', 0)} sessions contributed rounds, and "
             f"{fp.get('rounds_reused', 0)} of {fp.get('rounds', 0)} rounds were reused by "
             f"`--resume` (rule 5.4). Every ratio below is formed WITHIN a round and only then "
             f"bootstrapped, so a difference between sessions cannot enter one.")
    sink = fp.get("sink") or {}
    L.append(f"- Cross-layout agreement on the touch: all BBO arms folded the same 64-bit value in "
             f"every one of {sink.get('rounds_compared', 0)} rounds "
             f"(`bench_bbo_checksum_agree` = 1). The fold itself is derived from prices and stays "
             f"under `data/processed/`.")
    L.append("")

    L.append(f"## 1. The headline: Case {case if case else '-'} -- {label}")
    L.append("")
    for s in case_sentences(case, facts):
        L.append(s)
        L.append("")

    L.append("## 2. Did the update-only workload reproduce the registered run?")
    L.append("")
    L.append(reproduction_sentence(fp.get("reproduced"), _mean(ratios.get("r_upd")),
                                   tuple(fp.get("reproduced_against") or T12_UPD_RATIO_CI)))
    L.append("")

    L.append("## 3. Per-arm rate, and what the read costs")
    L.append("")
    rows = []
    for kind in ("bbo", "upd"):
        for cfg in ALL_CONFIGS:
            block = ns_by_arm.get(f"throughput:{kind}:{cfg}")
            if not block:
                continue
            rows.append([CONFIG_READOUT_LABEL[cfg],
                         "with the read" if kind == "bbo" else "update only",
                         _ns(block.get("mean")),
                         f"[{_ns(block.get('lo'))}, {_ns(block.get('hi'))}]",
                         str(block.get("n", "-"))])
    L.append(md_table(["configuration", "workload", "mean ns/msg", "95 % bootstrap CI", "rounds"],
                      rows))
    L.append("")
    cost_rows = [[CONFIG_READOUT_LABEL[c], _band(cost[c])] for c in ALL_CONFIGS if c in cost]
    if cost_rows:
        L.append(md_table(["configuration", "cost of the read (ns/msg, paired per round)"],
                          cost_rows))
        L.append("")
        L.append("The cost is `arm_bbo - arm_upd` within a round, so it is two processes a few "
                 "minutes apart on one machine state. Only the configurations with an update-only "
                 "arm in this session have one.")
        L.append("")
        zero_note = cost_zero_note(cost)
        if zero_note:
            L.append(zero_note)
            L.append("")

    L.append("## 4. The 2x2: what the order index recovers, in both orders")
    L.append("")
    L.append(f"The four BBO arms are the 2x2 of the two changes -- window levels and an "
             f"open-addressing order index. C-base has neither, C-swap the index only, winstd the "
             f"window only, C-fast both. With the gap G = C-base - C-fast, over "
             f"{tt.get('rounds_usable', 0)} of {tt.get('rounds_total', 0)} usable rounds:")
    L.append("")
    L.append(md_table(
        ["quantity", "definition", "mean", "95 % bootstrap CI"],
        [["index share, swap order", "(base - swap) / G",
          pct(_mean(tt.get("index_share_swap_order")), 1),
          f"[{pct((tt.get('index_share_swap_order') or {}).get('ci', {}).get('lo'), 1)}, "
          f"{pct((tt.get('index_share_swap_order') or {}).get('ci', {}).get('hi'), 1)}]"],
         ["index share, window order", "(winstd - fast) / G",
          pct(_mean(tt.get("index_share_window_order")), 1),
          f"[{pct((tt.get('index_share_window_order') or {}).get('ci', {}).get('lo'), 1)}, "
          f"{pct((tt.get('index_share_window_order') or {}).get('ci', {}).get('hi'), 1)}]"],
         ["interaction", "(base - swap - winstd + fast) / G",
          signed_pct(_mean(tt.get("interaction_share")), 1),
          f"[{signed_pct((tt.get('interaction_share') or {}).get('ci', {}).get('lo'), 1)}, "
          f"{signed_pct((tt.get('interaction_share') or {}).get('ci', {}).get('hi'), 1)}]"]]))
    L.append("")
    L.append(wording["text"])
    L.append("")
    L.append(wording["level_text"])
    L.append("")
    L.append("The registered run could only measure the first row and took the level container's share as the "
             "residual 1 - index share, which absorbed the interaction silently; the fourth arm is "
             "what turns that residual into a measured quantity. The registered E-P2 verdict "
             "('failed') stays as registered.")
    L.append("")

    L.append("## 5. Memory per arm (m1) and rehashing inside the slice (m4)")
    L.append("")
    mem = fp.get("memory") or {}
    mem_rows = []
    for arm in sorted(mem):
        m = mem.get(arm) or {}
        if not m:
            continue
        mem_rows.append([
            f"`{arm}`", _int(m.get("window_bytes")),
            f"{_int(m.get('index_capacity_after_slice'))} x {m.get('index_slot_bytes', '-')} = "
            f"{_int(m.get('index_capacity_bytes'))}",
            f"{_int(m.get('map_nodes'))} x ~{m.get('map_node_bytes_each_estimate', '-')} = "
            f"~{_int(m.get('map_node_bytes_estimate'))}",
            _int(m.get("peak_rss_bytes")),
        ])
    if mem_rows:
        L.append(md_table(["arm", "window array (B)", "index capacity x slot (B)",
                           "live map nodes x node size (B, estimated)", "peak RSS (B)"], mem_rows))
        L.append("")
        L.append("Peak RSS cannot tell the arms apart (m1): it is dominated by holding the decoded "
                 "prefix and slice in RAM, which every arm does identically. The three columns "
                 "before it are what actually differs. The node size is an estimate of "
                 "`std::_Rb_tree_node`/`std::__detail::_Hash_node` on this toolchain, not a "
                 "measurement; the std index also holds one node per live order, which the index "
                 "capacity column does not include.")
        L.append("")
    rehash = fp.get("rehash_in_slice") or {}
    if rehash:
        L.append(md_table(["arm", "rehash inside the timed slice", "rounds"],
                          [[f"`{a}`", "yes" if rehash[a].get("any") else "no",
                            str(rehash[a].get("rounds", "-"))] for a in sorted(rehash)]))
        L.append("")
        L.append("m4 asked whether a rehash can land in the timed hour. Nothing is pre-sized "
                 "(`reserve()` would change the arms against the registered run), so this is "
                 "measured rather than designed away: each index's capacity is recorded before and "
                 "after the slice and compared.")
        L.append("")

    lat_fp = (latency or {}).get("fixpass") or {}
    lat_ns = lat_fp.get("latency_ns") or {}
    L.append("## 6. Latency with the read")
    L.append("")
    if lat_ns:
        L.append(f"Sampled per-message latency with the same read in the timed loop, "
                 f"{lat_fp.get('rounds', 0)} rounds x {len(lat_ns)} arms, stride 256. Percentiles "
                 f"are raw nanoseconds: the measured rdtscp overhead is published beside them and "
                 f"never subtracted.")
        L.append("")
        L.append(md_table(
            ["configuration", "p50", "p90", "p99", "p99.9"],
            [[CONFIG_READOUT_LABEL.get(a.split(":")[-1], a)]
             + [_band(lat_ns[a].get(q)) for q in ("p50", "p90", "p99", "p999")]
             for a in sorted(lat_ns)]))
        L.append("")
    else:
        L.append("The latency run with the read contributed no arms to this readout, so no "
                 "BBO-inclusive percentile is quoted here.")
        L.append("")

    if per_type:
        L.append("## 7. Per-message-type latency (M6)")
        L.append("")
        L.append("Samples are summed over rounds and percentiles averaged over them; `n` is a "
                 "SAMPLE count at stride 256, not a message count. Raw nanoseconds, overhead not "
                 "subtracted.")
        L.append("")
        pt_rows = []
        for arm in sorted(per_type):
            types = per_type[arm]
            for t in PER_TYPE_ORDER:
                cell = types.get(t)
                if not cell:
                    continue
                pt_rows.append([CONFIG_READOUT_LABEL.get(arm.split(":")[-1], arm), t,
                                _int(cell.get("n")), _ns(cell.get("p50")), _ns(cell.get("p90")),
                                _ns(cell.get("p99")), _ns(cell.get("p999"))])
        L.append(md_table(["configuration", "type", "samples", "p50", "p90", "p99", "p99.9"],
                          pt_rows))
        L.append("")

    if lat_ns:
        tput_means = {c: arm_mean("bbo", c) for c in ALL_CONFIGS
                      if arm_mean("bbo", c) is not None}
        lat_means = {a.split(":")[-1]: _mean(lat_ns[a].get("p50")) for a in lat_ns
                     if _mean(lat_ns[a].get("p50")) is not None}
        agree = rank_agreement(tput_means, lat_means)
        L.append("## 8. E-P3 rank re-check (post-hoc)")
        L.append("")
        L.append(f"Over the {len(agree['configs'])} configurations measured in both modes with the "
                 f"read: throughput ranking {', '.join(agree['throughput_ranking'])} (fastest "
                 f"first), sampled-p50 ranking {', '.join(agree['latency_ranking'])}; they "
                 f"{'agree' if agree['agree'] else 'disagree'}, Kendall's tau = "
                 f"{_ratio(agree['kendall_tau'])}. The registered E-P3 verdict (r114-r120, update "
                 f"path) stays as registered; this is a post-hoc re-check on the read-inclusive "
                 f"workload, not a replacement.")
        L.append("")

    if strip:
        figs = strip_figures(strip.get("messages"), strip.get("peak_msgs_per_s"),
                             facts.get("fast_bbo"))
        L.append("## 9. The evening strip, recomputed from this run (A #8)")
        L.append("")
        L.append(f"At C-fast's read-inclusive rate of {_ns(figs['ns_per_msg'])} ns/msg, the engine "
                 f"replays all {_int(figs['messages'])} messages the two strip symbols sent between "
                 f"15:50 and 17:30 ET in {figs['replay_seconds']:.4f} s. The busiest second in that "
                 f"window ({strip.get('peak_symbol', '-')} at {strip.get('peak_at', '-')}, "
                 f"{_int(figs['peak_msgs_per_s'])} messages) costs "
                 f"{figs['peak_replay_ms']:.1f} ms, about {figs['peak_headroom_x']:.0f}x faster "
                 f"than the feed delivered it -- a {figs['caveat']}. "
                 f"{LAPTOP_LABEL}.")
        L.append("")

    L.append("## 10. What this run does not measure")
    L.append("")
    L.append("- **Pinning and machine load (m2).** There is no CPU pinning here: `taskset` pins a "
             "vCPU rather than a physical core under WSL2, it is not an allowed command in this "
             "pipeline, and using it would change the run conditions relative to the registered "
             "r114-r120. Every run shares the laptop with other jobs. The Narval kit (`narval/`) "
             "pins with `--cpu-bind=cores` plus `taskset`.")
    L.append("- **The percentile bootstrap undercovers at n = 10 (m2).** Ten rounds is a small "
             "sample for a 95 % percentile bootstrap, so the intervals above are indicative "
             "rather than guaranteed coverage.")
    L.append("- **The window arms count their own work inside the timed loop (m3).** "
             "`level_ops`, `overflow_ops`, `best_queries_` and `best_scan_words_` are incremented "
             "on C-fast's and winstd's hot path, and with the read inside the timed region the "
             "last two now run there too. The locked `tests/acceptance/test_book_fast.cpp` pins "
             "their interface, so they stay; they bias against the window arms, which makes every "
             "speedup reported here conservative rather than flattered.")
    L.append("- **This engine is slow next to a tuned book (M6).** A production matching-engine "
             "book handles a message well under 100 ns; every arm here is in the hundreds. The "
             "likely costs -- the cache footprint of a 364 MB window array, the arena's pointer "
             "chasing on delete, decode sharing the loop, an unpinned and shared machine -- are "
             "hypotheses until hardware counters exist. `perf stat` is unavailable under WSL2 "
             "so those counters come from the Narval run, which times the slice only through "
             "`perf --control`.")
    L.append("- **`perf stat` cycles and misses are absent entirely** for the same reason, so "
             "nothing here attributes the gap to a named hardware event.")
    L.append("")
    L.append(f"Data: {ATTRIBUTION}. Counts and aggregates only: no price, book state or "
             f"per-message top-of-book value appears in this file or anywhere else in `results/`.")
    L.append("")

    out = "\n".join(L)
    low = out.lower()
    for phrase in READOUT_BANNED:
        if phrase.lower() in low:
            raise ValueError(f"readout contains a banned phrase: {phrase!r}")
    return out


def run_context(runs: list) -> dict:
    """The facts a reader needs to interpret the numbers: machine timer, memory, decode share."""
    out = {}
    if runs:
        timers = [r["timer"] for r in runs]
        ovh = [float(t["overhead_cycles_median"]) for t in timers]
        hz = [float(t["tsc_hz"]) for t in timers]
        # The per-run spread is reported, not just the first run's figure: the rdtscp pair's own
        # cost is machine-state dependent (69 cycles on an idle laptop, 146 on a busy one), and it
        # is tens of cycles against a per-message cost of a few hundred, so a single quoted value
        # would understate how much of a percentile is the timer.
        out["timer"] = {"name": timers[0]["name"],
                        "tsc_hz": {"min": min(hz), "max": max(hz)},
                        "overhead_cycles_median": {"min": min(ovh), "max": max(ovh),
                                                   "per_run": ovh},
                        "overhead_ns_median": {"min": min(ovh) / max(hz) * 1e9,
                                               "max": max(ovh) / min(hz) * 1e9},
                        "overhead_subtracted": timers[0]["overhead_subtracted"]}
    out["peak_rss_bytes"] = {r["config"]: r["memory"]["peak_rss_bytes"]
                             for r in runs if r["mode"] == "throughput"}
    out["window_bytes"] = {r["config"]: r["memory"].get("window_bytes", 0)
                           for r in runs if r["mode"] == "throughput"}
    out["overflow_slice_share"] = {r["config"]: r["overflow"].get("slice_share")
                                   for r in runs if r["mode"] == "throughput"
                                   and r["overflow"].get("applicable")}
    out["decode_only_share_of_timed_slice"] = {
        r["config"]: r["decode_only"]["share_of_timed_slice"]
        for r in runs if r["mode"] == "throughput" and "decode_only" in r}
    out["messages"] = {"prefix": runs[0]["messages"]["prefix"] if runs else 0,
                       "slice": runs[0]["messages"]["slice"] if runs else 0}
    return out


# --------------------------------------------------------------------------- entry point

def strip_inputs(summary_path):
    """The two strip facts A #8's figures are recomputed from: total messages and the peak second.

    Both come from `results/strip/strip_summary.json` rather than being retyped, so a
    regenerated strip cannot leave this readout quoting last week's totals.
    """
    try:
        with open(summary_path, encoding="utf-8") as fh:
            s = json.load(fh)
    except (OSError, ValueError):
        return None
    syms = s.get("symbols") or []
    if not syms:
        return None
    peak = max(syms, key=lambda r: r.get("peak_msgs_per_s") or 0)
    return {"messages": sum(int(r.get("messages_total") or 0) for r in syms),
            "peak_msgs_per_s": int(peak.get("peak_msgs_per_s") or 0),
            "peak_symbol": peak.get("symbol"), "peak_at": peak.get("peak_at")}


def readout_main(a) -> int:
    """`--readout`: write results/bench_wsl2_bbo.md from the run JSONs. Measures nothing."""
    doc = load_run(a.readout)
    if doc is None:
        print(f"analysis.bench: cannot read {a.readout}", file=sys.stderr)
        return 1
    blocked = readout_blocked(doc.get("fixpass") or {})
    if blocked:
        # Rule 5.3 step 1. The caller stops with needs_decision on this; nothing is written,
        # because a readout that reports ratios between layouts that disagree on the touch would be
        # comparing two different books.
        print(f"analysis.bench: READOUT BLOCKED -- {blocked}", file=sys.stderr)
        return 2
    latency = load_run(a.readout_latency) if Path(a.readout_latency).exists() else None
    per_type = None
    if latency:
        docs = [load_run(r["json"]) for r in (latency.get("runs") or []) if r.get("json")]
        per_type = per_type_table([d for d in docs if d]) or None
    strip = strip_inputs(a.readout_strip) if Path(a.readout_strip).exists() else None
    md = render_fixpass_readout(doc, latency=latency, per_type=per_type, strip=strip)
    out = Path(a.readout_md)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(md, encoding="utf-8")
    fp = doc.get("fixpass") or {}
    print(f"wrote {out}")
    print(f"  case {fp.get('headline_case')} ({fp.get('headline_case_label')})")
    print(f"  R_bbo={_ratio(_mean((fp.get('ratios') or {}).get('r_bbo')))} "
          f"R_upd={_ratio(_mean((fp.get('ratios') or {}).get('r_upd')))} "
          f"D={_ratio(_mean((fp.get('ratios') or {}).get('d')))} "
          f"reproduced={fp.get('reproduced')}")
    if strip:
        figs = strip_figures(strip["messages"], strip["peak_msgs_per_s"],
                             _mean((fp.get("ns_per_msg") or {}).get("throughput:bbo:fast")))
        print(f"  strip: messages={figs['messages']} peak={figs['peak_msgs_per_s']} "
              f"replay_seconds={figs['replay_seconds']:.10f} "
              f"peak_replay_ms={figs['peak_replay_ms']:.6f} "
              f"headroom_x={figs['peak_headroom_x']:.6f}")
    print(f"  latency arms: {len(((latency or {}).get('fixpass') or {}).get('latency_ns') or {})}; "
          f"per-type arms: {len(per_type or {})}")
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="Benchmark driver (PREREG.md E-P1..E-P4)")
    ap.add_argument("--rounds", type=int, default=3)
    ap.add_argument("--limit", type=int, default=None,
                    help="cap messages read from EACH of the prefix and the slice (smoke runs)")
    ap.add_argument("--out", default="results/bench.json")
    ap.add_argument("--prefix", default=DEFAULT_PREFIX)
    ap.add_argument("--slice", dest="slice", default=DEFAULT_SLICE)
    ap.add_argument("--seeds", default=DEFAULT_SEEDS)
    ap.add_argument("--profile", default=DEFAULT_PROFILE)
    ap.add_argument("--configs", default=",".join(CONFIGS))
    ap.add_argument("--modes", default=",".join(MODES))
    ap.add_argument("--arms", default=None,
                    help="comma list of <mode>:<bbo|upd>:<config>; overrides --configs/--modes. "
                         "Default: every --configs in every --modes, update-only (the registered run)")
    ap.add_argument("--resume", action="store_true",
                    help="reuse complete rounds in --runs-dir (rule 5.4); the seeded order is "
                         "regenerated in full either way")
    ap.add_argument("--bbo-sink-dir", default=DEFAULT_SINK_DIR,
                    help="where each BBO arm's top-of-book fold is written (data rule: under "
                         "data/processed/, never published)")
    ap.add_argument("--bootstrap", type=int, default=10000)
    ap.add_argument("--seed", type=int, default=20260723,
                    help="seeds both the per-round configuration order and the bootstrap")
    ap.add_argument("--top-symbols", type=int, default=1000)
    ap.add_argument("--bench-bin", default=None)
    ap.add_argument("--runs-dir", default=None)
    ap.add_argument("--readout", default=None,
                    help="write the POST-HOC rule 5.3 readout from an existing --out JSON and "
                         "measure nothing")
    ap.add_argument("--readout-latency", default="results/bench_wsl2_bbo_latency.json",
                    help="the latency+BBO run, for the per-type table and the E-P3 re-check; "
                         "skipped when absent")
    ap.add_argument("--readout-strip", default="results/strip/strip_summary.json",
                    help="the strip summary, for A #8's recomputed figures; skipped when absent")
    ap.add_argument("--readout-md", default="results/bench_wsl2_bbo.md")
    a = ap.parse_args(argv)

    if a.readout:
        return readout_main(a)

    configs = [c for c in a.configs.split(",") if c]
    modes = [m for m in a.modes.split(",") if m]
    try:
        arms = parse_arms(a.arms) if a.arms else default_arms(configs, modes)
    except ValueError as exc:
        print(f"analysis.bench: {exc}", file=sys.stderr)
        return 2
    binary = bench_binary(a.bench_bin)
    if not binary.exists():
        print(f"analysis.bench: {binary} not built -- run tools/build.sh first", file=sys.stderr)
        return 1
    for path in (a.prefix, a.slice):
        if not Path(path).exists():
            print(f"analysis.bench: missing {path} (lob_split output)",
                  file=sys.stderr)
            return 1
    seeds = a.seeds if a.seeds and Path(a.seeds).exists() else ""
    if a.seeds and not seeds:
        print(f"analysis.bench: no window seeds at {a.seeds}; C-fast will run with every price in "
              f"its overflow map", file=sys.stderr)

    out_path = Path(a.out)
    runs_dir = Path(a.runs_dir) if a.runs_dir else out_path.parent / (out_path.stem + "_runs")
    runs_dir.mkdir(parents=True, exist_ok=True)

    binary_sha = sha256_file(binary)
    session_id = str(uuid.uuid4())

    # Rule 5.4: the WHOLE seeded plan first, before anything is read off disk or run, so --resume
    # and a fresh start consume the generator identically and measure the remaining arms in the
    # same order.
    rng = random.Random(a.seed)
    plan = plan_runs(arms, a.rounds, rng)
    round_arms: dict = {}
    for rd, arm in plan:
        round_arms.setdefault(rd, []).append(arm)

    reusable: dict = {}
    if a.resume:
        for rd in sorted(round_arms):
            pairs = [(arm, load_run(runs_dir / f"{run_stem(rd, arm)}.json"))
                     for arm in round_arms[rd]]
            if round_session(pairs, limit=a.limit, seeds=seeds,
                             binary_sha256=binary_sha) is not None:
                reusable[rd] = [doc for _, doc in pairs]

    runs, sinks, rounds_done = [], {}, 0
    for rd in sorted(round_arms):
        if rd in reusable:
            runs.extend(reusable[rd])
            print(f"  round {rd}: reused {len(reusable[rd])} complete runs from session "
                  f"{reusable[rd][0]['session_id']}")
        else:
            for arm in round_arms[rd]:
                stem = run_stem(rd, arm)
                target = runs_dir / f"{stem}.json"
                sink_path = str(Path(a.bbo_sink_dir) / f"{stem}.txt") if arm.kind == "bbo" else ""
                res = run_one(binary, arm, target, prefix=a.prefix, slice_=a.slice, seeds=seeds,
                              limit=a.limit, top_symbols=a.top_symbols, bbo_sink=sink_path)
                res["round"] = rd
                res["arm"] = arm.key
                res["arm_kind"] = arm.kind
                res["session_id"] = session_id
                res["binary_sha256"] = binary_sha
                res["run_json"] = str(target)
                write_json_atomic(target, res)
                runs.append(res)
                print(f"  round {rd} {arm.key:24s} ns/msg={res['slice_timing']['ns_per_msg']:.2f}")
        rounds_done += 1
        for res in runs:
            if res.get("bbo_read") and res["run_json"] not in sinks:
                sinks[res["run_json"]] = read_sink(res.get("bbo_sink_path"))
        # Rule 5.4's progress file, rewritten atomically after every COMPLETED round: a restart
        # loses at most one round, and --out itself does not exist until every round is in.
        write_json_atomic(runs_dir / "summary.partial.json", {
            "app": "analysis.bench", "note": POST_HOC + "; progress file, not a result",
            "session_id": session_id, "rounds_complete": rounds_done,
            "rounds_planned": a.rounds, "rounds_reused": len(reusable),
            "arms": [arm.key for arm in arms],
            "fixpass": fixpass_summary(runs, sinks, reps=a.bootstrap, seed=a.seed,
                                       rounds_reused=len(reusable)),
        })

    # E-P1..E-P4 are the registered predictions on the registered workload: the update-only arms
    # and nothing else. A BBO arm shares its configuration name with one of them, so without this
    # filter the two would be averaged together and the registered summary would quietly become a
    # mixture of the registered run and a post-hoc one.
    registered = [r for r in runs if not r.get("bbo_read")]
    names = top_names(a.profile) if Path(a.profile).exists() else []
    summary = summarise(registered, names, reps=a.bootstrap, seed=a.seed)
    fixpass = fixpass_summary(runs, sinks, reps=a.bootstrap, seed=a.seed,
                              rounds_reused=len(reusable))

    doc = {
        "app": "analysis.bench",
        "rounds": a.rounds,
        "limit": a.limit,
        "seed": a.seed,
        "bootstrap_reps": a.bootstrap,
        "configs": configs,
        "modes": modes,
        "arms": [arm.key for arm in arms],
        "session_id": session_id,
        "resume": bool(a.resume),
        "binary_sha256": binary_sha,
        "inputs": {"prefix": a.prefix, "slice": a.slice, "seeds": seeds, "profile": a.profile},
        "thick_names": names,
        "context": run_context(registered),
        "summary": summary,
        "fixpass": fixpass,
        "runs": [{"round": r["round"], "arm": r.get("arm"), "config": r["config"],
                  "mode": r["mode"], "bbo_read": bool(r.get("bbo_read")),
                  "session_id": r.get("session_id"),
                  "ns_per_msg": r["slice_timing"]["ns_per_msg"],
                  "json": r["run_json"]} for r in runs],
        "notes": [
            LAPTOP_LABEL,
            ATTRIBUTION,
            "One configuration per process; configurations interleaved in a seeded random order "
            "per round (PREREG.md timing hygiene).",
            "The timed slice covers itch::decode plus book.apply per message from an in-RAM copy "
            "of the 10:00-11:00 ET slice, after an untimed replay of the prefix in the same "
            "process. Decode is a constant shared by every arm and cancels out of E-P2's "
            "ratio of differences; its measured share is in context.decode_only_share_of_timed_"
            "slice.",
            "Latency percentiles are raw: the measured rdtscp overhead is published beside them "
            "and never subtracted.",
            "perf stat cycles/msg is not available in WSL2; the headline run is Narval's.",
        ],
    }
    if any(arm.kind == "bbo" for arm in arms):
        doc["notes"].insert(2, (
            f"{POST_HOC}: the arms marked bbo also read best(locate,'B') and best(locate,'S') of "
            f"the message's own symbol after every A F E C X D U, INSIDE the timed region. The "
            f"update-only arms in this same session are the registered workload and are what the "
            f"read's cost is measured against; `summary` (E-P1..E-P4) is computed from those alone, "
            f"and `fixpass` carries rule 5.3's quantities. The registered verdicts r114-r120 stand "
            f"as registered."))
    if "winstd" in {arm.config for arm in arms}:
        doc["notes"].insert(3, (
            "The fourth arm winstd (window levels + std::unordered_map index) completes E-P2's 2x2 "
            "post-hoc, so the index share is reported in both orders with the interaction beside "
            "it instead of the level share being a residual. 'Level container' means layout, "
            "pointer chasing and allocator churn together (M4)."))
    if a.resume:
        doc["notes"].append(
            f"--resume: {len(reusable)} of {a.rounds} rounds were reused from an earlier "
            f"invocation; fixpass.sessions counts how many sessions contributed (rule 5.4).")
    if a.limit is not None and a.limit >= 0:
        doc["notes"].insert(1, f"SMOKE RUN: --limit {a.limit} truncates the prefix, so the book "
                               f"the slice runs against is only partly built and these timings "
                               f"are a harness check, not a measurement of the hour.")
    write_json(out_path, doc)

    p = summary["predictions"]
    print(f"wrote {out_path}")
    for key in ("E-P1", "E-P2", "E-P3", "E-P4"):
        print(f"  {key}: {p[key]['outcome']}")
    print(f"  throughput ns/msg: "
          + ", ".join(f"{c}={summary['throughput_ns_per_msg'][c]['mean']:.2f}"
                      for c in sorted(summary["throughput_ns_per_msg"])))
    print(f"  E-P3 rankings: throughput {summary['ep3']['throughput_ranking']} "
          f"vs latency {summary['ep3']['latency_ranking']} (agree={summary['ep3']['agree']})")
    print(f"  E-P4 thick names under {EP4_THRESHOLD:.0%}: "
          f"{summary['ep4']['names_under_threshold']}/{summary['ep4']['names_checked']}"
          + (f", missing {summary['ep4']['missing']}" if summary["ep4"]["missing"] else ""))
    if any(arm.kind == "bbo" for arm in arms):
        fp = fixpass
        def _m(block):
            v = block["ci"]["mean"]
            return "-" if v is None else f"{v:.4f}"
        print(f"  POST-HOC rule 5.3: R_bbo={_m(fp['ratios']['r_bbo'])} "
              f"R_upd={_m(fp['ratios']['r_upd'])} D={_m(fp['ratios']['d'])} "
              f"case={fp['headline_case']} ({fp['headline_case_label']})")
        print(f"  index share swap order={_m(fp['twobytwo']['index_share_swap_order'])} "
              f"window order={_m(fp['twobytwo']['index_share_window_order'])} "
              f"interaction={_m(fp['twobytwo']['interaction_share'])}")
        print(f"  sink agree={fp['sink']['agree']} over {fp['sink']['rounds_compared']} rounds; "
              f"reproduced={fp['reproduced']}; sessions={fp['sessions']}; "
              f"rounds reused={fp['rounds_reused']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
