"""The follow-up additions to analysis/bench.py (rules 5.3 and 5.4).

    python3 -m pytest -q analysis

Three things are pinned here, and nothing else in this file matters as much as the first:

1. **Rule 5.3's headline rule as a pure function.** `headline_case` decides which sentence the
   README is allowed to lead with. The thresholds (CI_lo 1.0; D 0.90 and 1.10) were fixed in
   writing before any of the runs, and the tie rule says a number
   exactly on a boundary takes "the branch that claims less". Every boundary is tested from both
   sides, because a one-sided `<` instead of `<=` here would silently upgrade a null result into a
   claim -- the exact failure this follow-up pass exists to remove.
2. **The 2x2 shares and the reproduction flag**, on hand-computed numbers rather than on a previous
   run, with the identity `interaction = swap_order - window_order` checked as well as the three
   values.
3. **Resume (rule 5.4).** A WSL VM restart under memory pressure must cost at most one round
   of a 1.4 h benchmark, and must never produce a summary that mixes machine states. These tests
   drive the real `main()` against a FAKE lob_bench -- a Python stub passed with `--bench-bin` that
   writes a run JSON and logs its own argv -- so what is tested is the plan, the validation and the
   command line, with no 4 GB input and no timing.

`analysis/test_bench.py` pins everything the benchmark harness shipped and must stay green: nothing here replaces it.
"""
from __future__ import annotations

import json
import os
import stat
import subprocess
import sys
from pathlib import Path

import pytest

from analysis import bench


# =============================================================== rule 5.3: the headline case

def _ci(lo, hi=None, mean=None):
    return {"n": 10, "mean": mean, "lo": lo, "hi": hi if hi is not None else lo}


def test_headline_case_1_holds_when_the_interval_clears_one_and_d_is_flat():
    assert bench.headline_case(_ci(1.2, 1.4), 1.0) == 1


@pytest.mark.parametrize("d", [0.90, 1.10])
def test_headline_case_1_takes_both_d_boundaries(d):
    """Exactly 0.90 or 1.10 is case 1: 'the read did not move the ratio' claims less than 2 or 3."""
    assert bench.headline_case(_ci(1.2, 1.4), d) == 1


def test_headline_case_2_weaker_just_below_the_lower_d_boundary():
    assert bench.headline_case(_ci(1.2, 1.4), 0.8999) == 2


def test_headline_case_3_stronger_just_above_the_upper_d_boundary():
    assert bench.headline_case(_ci(1.2, 1.4), 1.1001) == 3


def test_headline_case_4_lost_when_the_interval_touches_one():
    """CI_lo exactly 1.0 is 'no reliable speedup': the rule's condition is <= 1.0."""
    assert bench.headline_case(_ci(1.0, 1.4), 1.0) == 4


def test_headline_case_4_is_checked_before_2_and_3():
    """A D far outside [0.90, 1.10] must not promote a run whose interval contains 1.0."""
    assert bench.headline_case(_ci(1.0, 1.4), 0.5) == 4
    assert bench.headline_case(_ci(0.8, 1.4), 2.0) == 4
    assert bench.headline_case(_ci(-0.1, 0.9), 1.0) == 4


def test_headline_case_is_undetermined_without_an_interval_or_without_d():
    """One round gives no bootstrap interval, so rule 5.3's condition cannot be evaluated."""
    assert bench.headline_case({"n": 1, "mean": 2.6, "lo": None, "hi": None}, 1.0) is None
    assert bench.headline_case(_ci(1.2, 1.4), None) is None
    assert bench.headline_case(None, 1.0) is None


def test_headline_case_label_names_every_case():
    assert bench.CASE_LABEL[1].startswith("HOLDS")
    assert bench.CASE_LABEL[2].startswith("WEAKER")
    assert bench.CASE_LABEL[3].startswith("STRONGER")
    assert bench.CASE_LABEL[4].startswith("LOST")


# =============================================================== rule 5.3: the 2x2

def test_twobytwo_shares_on_hand_computable_numbers():
    # gap = 300 - 200 = 100
    #   index share, swap order   = (300 - 210) / 100 = 0.90
    #   index share, window order = (240 - 200) / 100 = 0.40
    #   interaction               = (300 - 210 - 240 + 200) / 100 = 0.50
    by_round = {0: {"base": 300.0, "swap": 210.0, "winstd": 240.0, "fast": 200.0}}
    out = bench.twobytwo_shares(by_round)
    assert out["index_share_swap_order"] == [pytest.approx(0.90)]
    assert out["index_share_window_order"] == [pytest.approx(0.40)]
    assert out["interaction_share"] == [pytest.approx(0.50)]


def test_twobytwo_interaction_is_the_difference_of_the_two_index_shares():
    by_round = {0: {"base": 400.0, "swap": 310.0, "winstd": 260.0, "fast": 200.0},
                1: {"base": 300.0, "swap": 280.0, "winstd": 230.0, "fast": 200.0}}
    out = bench.twobytwo_shares(by_round)
    for s, w, i in zip(out["index_share_swap_order"], out["index_share_window_order"],
                       out["interaction_share"]):
        assert i == pytest.approx(s - w)


def test_twobytwo_shares_are_ordered_by_round():
    by_round = {1: {"base": 400.0, "swap": 300.0, "winstd": 300.0, "fast": 200.0},
                0: {"base": 300.0, "swap": 250.0, "winstd": 250.0, "fast": 200.0}}
    out = bench.twobytwo_shares(by_round)
    assert out["index_share_swap_order"] == [pytest.approx(0.5), pytest.approx(0.5)]


def test_twobytwo_shares_skip_rounds_with_no_gap():
    """No gap means no share of a gap: the same rule ep2_shares already follows."""
    by_round = {0: {"base": 200.0, "swap": 210.0, "winstd": 205.0, "fast": 200.0},   # zero gap
                1: {"base": 190.0, "swap": 210.0, "winstd": 205.0, "fast": 200.0},   # negative
                2: {"base": 300.0, "swap": 240.0, "winstd": 220.0, "fast": 200.0}}
    out = bench.twobytwo_shares(by_round)
    assert out["index_share_swap_order"] == [pytest.approx(0.6)]
    assert out["rounds_usable"] == 1 and out["rounds_total"] == 3


def test_twobytwo_each_quantity_uses_only_the_arms_it_needs():
    """A missing winstd still leaves the registered (base - swap) / (base - fast) share computable."""
    out = bench.twobytwo_shares({0: {"base": 300.0, "swap": 210.0, "fast": 200.0}})
    assert out["index_share_swap_order"] == [pytest.approx(0.90)]
    assert out["index_share_window_order"] == [] and out["interaction_share"] == []
    out2 = bench.twobytwo_shares({0: {"base": 300.0, "winstd": 240.0, "fast": 200.0}})
    assert out2["index_share_swap_order"] == [] and out2["interaction_share"] == []
    assert out2["index_share_window_order"] == [pytest.approx(0.40)]


def test_twobytwo_shares_of_nothing():
    out = bench.twobytwo_shares({})
    assert out["index_share_swap_order"] == [] and out["rounds_total"] == 0


# =============================================================== rule 5.3: reproduction flag

@pytest.mark.parametrize("mean", [2.473, 2.598, 2.713])
def test_reproduced_inside_and_on_t12s_interval(mean):
    """The rule says 'falls OUTSIDE [2.473, 2.713]', so an endpoint is inside."""
    assert bench.reproduced(mean) is True


@pytest.mark.parametrize("mean", [2.4729, 2.7131, 1.0, 5.0])
def test_not_reproduced_outside_t12s_interval(mean):
    assert bench.reproduced(mean) is False


def test_reproduced_is_undefined_without_a_mean():
    assert bench.reproduced(None) is None


def test_reproduced_interval_is_a_parameter_not_a_constant():
    assert bench.reproduced(1.5, ci=(1.0, 2.0)) is True
    assert bench.T12_UPD_RATIO_CI == (2.473, 2.713)


# =============================================================== rule 5.3: sink agreement

def _sink_run(config, sink, bbo=True):
    return {"arm": f"throughput:{'bbo' if bbo else 'upd'}:{config}", "config": config,
            "bbo_read": bbo, "sink": sink}


def test_sink_agree_when_every_bbo_arm_folded_the_same_value():
    out = bench.sink_agree([_sink_run("base", 99), _sink_run("fast", 99),
                            _sink_run("swap", 99), _sink_run("winstd", 99)])
    assert out["agree"] is True and out["arms_compared"] == 4


def test_sink_agree_is_false_when_one_arm_disagrees():
    out = bench.sink_agree([_sink_run("base", 99), _sink_run("fast", 99),
                            _sink_run("swap", 98), _sink_run("winstd", 99)])
    assert out["agree"] is False and out["arms_compared"] == 4


def test_sink_agree_ignores_update_only_arms():
    """An update-only arm reads no touch, so it has no sink to compare."""
    out = bench.sink_agree([_sink_run("base", 99), _sink_run("fast", 99),
                            _sink_run("base", 0, bbo=False), _sink_run("fast", None, bbo=False)])
    assert out["agree"] is True and out["arms_compared"] == 2


def test_sink_agree_is_undefined_with_fewer_than_two_sinks():
    assert bench.sink_agree([_sink_run("base", 99)])["agree"] is None
    assert bench.sink_agree([])["agree"] is None
    assert bench.sink_agree([_sink_run("base", None), _sink_run("fast", None)])["agree"] is None


def test_sink_agree_counts_a_missing_sidecar_rather_than_passing_it():
    out = bench.sink_agree([_sink_run("base", 99), _sink_run("fast", 99),
                            _sink_run("swap", None)])
    assert out["agree"] is True and out["arms_compared"] == 2 and out["sinks_missing"] == 1


def test_sink_agree_never_returns_the_sink_value():
    """The data rule: the fold over every top-of-book read is published as agree true/false only."""
    out = bench.sink_agree([_sink_run("base", 1234567), _sink_run("fast", 1234567)])
    assert "1234567" not in json.dumps(out)


def test_sink_agree_also_reports_whether_the_read_counts_matched():
    runs = [dict(_sink_run("base", 9), bbo_reads=7), dict(_sink_run("fast", 9), bbo_reads=8)]
    out = bench.sink_agree(runs)
    assert out["agree"] is True and out["reads_agree"] is False


# =============================================================== arms

def test_parse_arms_round_trips_the_spec():
    arms = bench.parse_arms("throughput:bbo:base,throughput:upd:fast,latency:bbo:swap")
    assert [a.key for a in arms] == ["throughput:bbo:base", "throughput:upd:fast",
                                     "latency:bbo:swap"]
    assert arms[0].mode == "throughput" and arms[0].kind == "bbo" and arms[0].config == "base"


def test_parse_arms_rejects_a_bad_field():
    for spec in ("nope:bbo:base", "throughput:maybe:base", "throughput:bbo:nope",
                 "throughput:bbo", "throughput:bbo:base:extra", ""):
        with pytest.raises(ValueError):
            bench.parse_arms(spec)


def test_parse_arms_rejects_a_duplicate_arm():
    with pytest.raises(ValueError):
        bench.parse_arms("throughput:bbo:base,throughput:bbo:base")


def test_default_arms_are_t12s_configs_x_modes_update_only():
    arms = bench.default_arms(bench.CONFIGS, bench.MODES)
    assert [a.key for a in arms] == [
        "throughput:upd:base", "throughput:upd:fast", "throughput:upd:swap",
        "latency:upd:base", "latency:upd:fast", "latency:upd:swap"]


def test_run_stem_carries_the_arm():
    arm = bench.Arm("throughput", "bbo", "fast")
    assert bench.run_stem(3, arm) == "r03_throughput_bbo_fast"
    assert bench.run_stem(0, bench.Arm("latency", "upd", "base")) == "r00_latency_upd_base"


# =============================================================== the seeded plan

def test_round_order_arms_is_a_seeded_permutation_within_each_mode():
    import random
    arms = bench.parse_arms("throughput:bbo:base,throughput:bbo:fast,latency:upd:base")
    a = bench.round_order_arms(arms, random.Random(5))
    b = bench.round_order_arms(arms, random.Random(5))
    assert a == b
    assert sorted(x.key for x in a) == sorted(x.key for x in arms)
    assert [x.mode for x in a] == ["throughput", "throughput", "latency"]


def test_round_order_arms_reproduces_t12s_rng_consumption_exactly():
    """The default path must consume the generator exactly as the registered benchmark run's loop did, or a re-run of
    the registered benchmark would no longer be the same experiment."""
    import random
    arms = bench.default_arms(bench.CONFIGS, bench.MODES)
    got = [a.config for a in bench.round_order_arms(arms, random.Random(20260723))]
    rng = random.Random(20260723)
    want = bench.round_order(bench.CONFIGS, rng) + bench.round_order(bench.CONFIGS, rng)
    assert got == want


def test_plan_runs_is_rounds_x_arms_and_varies_between_rounds():
    import random
    arms = bench.parse_arms(",".join(f"throughput:bbo:{c}" for c in ("base", "fast", "swap")))
    plan = bench.plan_runs(arms, 4, random.Random(1))
    assert len(plan) == 12
    assert [r for r, _ in plan] == [0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 3]
    orders = {tuple(a.key for r, a in plan if r == k) for k in range(4)}
    assert len(orders) > 1


# =============================================================== run-file validation (rule 5.4)

def _doc(arm, *, limit=2000, seeds="s.csv", sha="abc", session="S1", complete=True):
    return {"complete": complete, "config": arm.config, "mode": arm.mode,
            "bbo_read": arm.kind == "bbo", "limit": limit,
            "files": {"prefix": "p", "slice": "s", "seeds": seeds},
            "binary_sha256": sha, "session_id": session}


_ARM = bench.Arm("throughput", "bbo", "fast")
_SPEC = dict(limit=2000, seeds="s.csv", binary_sha256="abc")


def test_run_matches_a_good_file():
    assert bench.run_matches(_doc(_ARM), _ARM, **_SPEC) == []


@pytest.mark.parametrize("key,value", [
    ("config", "base"), ("mode", "latency"), ("bbo_read", False), ("limit", 4000),
    ("binary_sha256", "zzz"), ("session_id", None), ("complete", False),
])
def test_run_matches_rejects_each_mismatch(key, value):
    doc = _doc(_ARM)
    if value is None:
        doc.pop(key)
    else:
        doc[key] = value
    assert bench.run_matches(doc, _ARM, **_SPEC) != []


def test_run_matches_rejects_a_different_seeds_file():
    doc = _doc(_ARM)
    doc["files"]["seeds"] = "other.csv"
    assert bench.run_matches(doc, _ARM, **_SPEC) != []


def test_run_matches_rejects_a_missing_file():
    assert bench.run_matches(None, _ARM, **_SPEC) == ["missing"]


def test_round_session_returns_the_shared_session_id():
    arms = [bench.Arm("throughput", "bbo", c) for c in ("base", "fast")]
    pairs = [(a, _doc(a, session="S9")) for a in arms]
    assert bench.round_session(pairs, **_SPEC) == "S9"


def test_round_session_rejects_a_mixed_session():
    arms = [bench.Arm("throughput", "bbo", c) for c in ("base", "fast")]
    pairs = [(arms[0], _doc(arms[0], session="S1")), (arms[1], _doc(arms[1], session="S2"))]
    assert bench.round_session(pairs, **_SPEC) is None


def test_round_session_rejects_a_round_with_a_missing_run():
    arms = [bench.Arm("throughput", "bbo", c) for c in ("base", "fast")]
    pairs = [(arms[0], _doc(arms[0])), (arms[1], None)]
    assert bench.round_session(pairs, **_SPEC) is None


def test_round_session_of_no_runs_is_not_reusable():
    assert bench.round_session([], **_SPEC) is None


# =============================================================== the fake lob_bench

# A stand-in for apps/lob_bench: it writes a run JSON with the fields analysis.bench reads, folds a
# per-config "sink" into the sidecar when asked, and appends its own argv to $LOB_STUB_LOG so a test
# can assert WHICH runs happened and in WHAT order. No timing, no input files, no book.
_STUB = '''#!{python}
import json, os, sys

ns_table = json.loads(os.environ["LOB_STUB_NS"])
argv = sys.argv[1:]
flags, opts, i = set(), {{}}, 0
while i < len(argv):
    if argv[i] == "--bbo":
        flags.add("bbo")
        i += 1
    else:
        opts[argv[i].lstrip("-")] = argv[i + 1]
        i += 2

log = os.environ.get("LOB_STUB_LOG")
if log:
    with open(log, "a", encoding="utf-8") as fh:
        fh.write(" ".join(argv) + "\\n")
if os.environ.get("LOB_STUB_FAIL") == opts["config"]:
    sys.stderr.write("stub: asked to fail for " + opts["config"] + "\\n")
    sys.exit(3)

cfg, bbo = opts["config"], "bbo" in flags
ns = float(ns_table[cfg + (":bbo" if bbo else ":upd")])
sink = int(os.environ.get("LOB_STUB_SINK_" + cfg, os.environ.get("LOB_STUB_SINK", "4242")))
if bbo and "bbo-sink" in opts:
    os.makedirs(os.path.dirname(opts["bbo-sink"]) or ".", exist_ok=True)
    with open(opts["bbo-sink"], "w", encoding="utf-8") as fh:
        fh.write(str(sink) + "\\n")

doc = {{
    "app": "lob_bench", "complete": True, "config": cfg, "mode": opts["mode"],
    "bbo_read": bbo, "bbo_reads": 7 if bbo else 0,
    "bbo_sink_path": opts.get("bbo-sink", ""), "bbo_sink_nonzero": bbo,
    "rehash_in_slice": cfg == "base",
    "files": {{"prefix": opts["prefix"], "slice": opts["slice"],
              "seeds": opts.get("seeds", "")}},
    "limit": int(opts["limit"]) if "limit" in opts else None,
    "messages": {{"prefix": 10, "slice": 20}},
    "slice_timing": {{"total_ns": 20, "ns_per_msg": ns, "msg_per_s": 1.0,
                     "instrumented": opts["mode"] == "latency"}},
    "timer": {{"name": "stub", "tsc_hz": 2.8e9, "overhead_cycles_median": 69,
              "overhead_ns_median": 24.6, "overhead_subtracted": False}},
    "overflow": {{"applicable": cfg in ("fast", "winstd"), "slice_share": 0.01}},
    "per_symbol_overflow": {{"rows": []}},
    "memory": {{"peak_rss_bytes": 1000, "window_bytes": 7, "order_slots": 3,
               "orders_live_at_end": 2, "index_capacity_before_slice": 8,
               "index_capacity_after_slice": 16 if cfg == "base" else 8,
               "index_slot_bytes": 16, "index_capacity_bytes": 128,
               "rehash_in_slice": cfg == "base", "map_nodes": 5,
               "map_node_bytes_estimate": 200}},
}}
if opts["mode"] == "latency":
    doc["latency"] = {{"ns": {{"p50": ns, "p90": ns * 2, "p99": ns * 3, "p999": ns * 4}}}}
else:
    doc["decode_only"] = {{"share_of_timed_slice": 0.1, "ns_per_msg": ns * 0.1}}

with open(opts["out"] + ".tmp", "w", encoding="utf-8") as fh:
    json.dump(doc, fh)
os.replace(opts["out"] + ".tmp", opts["out"])
'''

# ns per message per arm, chosen so every rule-5.3 quantity is hand-computable:
#   R_bbo = 300/200 = 1.50          R_upd = 290/200 = 1.45        D = 1.50/1.45 = 1.0345 -> case 1
#   BBO cost: base 10 ns, fast 0 ns
#   gap 100: index share swap order 0.90, window order 0.40, interaction 0.50
_NS = {"base:bbo": 300.0, "fast:bbo": 200.0, "swap:bbo": 210.0, "winstd:bbo": 240.0,
       "base:upd": 290.0, "fast:upd": 200.0, "swap:upd": 205.0, "winstd:upd": 235.0}

_ARMS6 = ("throughput:bbo:base,throughput:bbo:fast,throughput:bbo:swap,throughput:bbo:winstd,"
          "throughput:upd:base,throughput:upd:fast")


def _stub(tmp_path: Path) -> Path:
    p = tmp_path / "fake_lob_bench.py"
    p.write_text(_STUB.format(python=sys.executable), encoding="utf-8")
    p.chmod(p.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return p


class _Harness:
    """Everything one `main()` call needs: a stub binary, fake inputs and a scratch runs dir."""

    def __init__(self, tmp_path, monkeypatch):
        self.tmp = tmp_path
        self.binary = _stub(tmp_path)
        self.log = tmp_path / "calls.log"
        for name in ("prefix.itch", "slice.itch", "seeds.csv"):
            (tmp_path / name).write_text("locate,center,source\n", encoding="utf-8")
        monkeypatch.setenv("LOB_STUB_NS", json.dumps(_NS))
        monkeypatch.setenv("LOB_STUB_LOG", str(self.log))
        self.runs_dir = tmp_path / "runs"
        self.out = tmp_path / "summary.json"

    def argv(self, *extra, rounds=2, arms=_ARMS6):
        base = ["--rounds", str(rounds), "--limit", "2000",
                "--prefix", str(self.tmp / "prefix.itch"), "--slice", str(self.tmp / "slice.itch"),
                "--seeds", str(self.tmp / "seeds.csv"),
                "--profile", str(self.tmp / "no_such_profile.json"),
                "--bench-bin", str(self.binary), "--runs-dir", str(self.runs_dir),
                "--bbo-sink-dir", str(self.tmp / "sinks"),
                "--bootstrap", "200", "--out", str(self.out)]
        if arms:
            base += ["--arms", arms]
        return base + list(extra)

    def run(self, *extra, **kw):
        return bench.main(self.argv(*extra, **kw))

    def calls(self):
        if not self.log.exists():
            return []
        return [l for l in self.log.read_text(encoding="utf-8").splitlines() if l]

    def clear_log(self):
        self.log.write_text("", encoding="utf-8")

    def order(self):
        """The (round, arm) order actually executed, read back out of the stub's own log."""
        out = []
        for line in self.calls():
            toks = line.split()
            stem = Path(toks[toks.index("--out") + 1]).stem
            out.append(stem)
        return out

    def summary(self):
        return json.loads(self.out.read_text(encoding="utf-8"))


@pytest.fixture
def h(tmp_path, monkeypatch):
    return _Harness(tmp_path, monkeypatch)


# =============================================================== end to end: arms and the sink

def test_bbo_arms_get_the_read_and_a_sidecar_and_update_arms_do_not(h):
    assert h.run(rounds=1) == 0
    by_stem = {}
    for line in h.calls():
        toks = line.split()
        by_stem[Path(toks[toks.index("--out") + 1]).stem] = toks
    assert set(by_stem) == {f"r00_throughput_{k}_{c}" for k, c in
                            [("bbo", "base"), ("bbo", "fast"), ("bbo", "swap"),
                             ("bbo", "winstd"), ("upd", "base"), ("upd", "fast")]}
    bbo = by_stem["r00_throughput_bbo_winstd"]
    assert "--bbo" in bbo
    assert bbo[bbo.index("--bbo-sink") + 1].endswith("r00_throughput_bbo_winstd.txt")
    upd = by_stem["r00_throughput_upd_base"]
    assert "--bbo" not in upd and "--bbo-sink" not in upd


def test_every_arm_including_winstd_is_given_the_seeds_file(h):
    """winstd is C-fast's window with a std index: unseeded it would be a different level
    container, and rule 5.3's (winstd - fast) / (base - fast) would measure the wrong thing."""
    assert h.run(rounds=1) == 0
    for line in h.calls():
        assert "--seeds" in line.split()


def test_sinks_land_under_the_given_sink_dir_one_per_run(h):
    assert h.run(rounds=1) == 0
    names = sorted(p.name for p in (h.tmp / "sinks").iterdir())
    assert names == ["r00_throughput_bbo_base.txt", "r00_throughput_bbo_fast.txt",
                     "r00_throughput_bbo_swap.txt", "r00_throughput_bbo_winstd.txt"]


def test_the_default_arms_run_t12s_six_runs_with_no_bbo(h):
    assert h.run(rounds=1, arms=None) == 0
    stems = sorted(h.order())
    assert stems == sorted(f"r00_{m}_upd_{c}" for m in ("throughput", "latency")
                           for c in ("base", "fast", "swap"))
    assert all("--bbo" not in line.split() for line in h.calls())


# =============================================================== end to end: the summary

def test_summary_computes_every_rule_5_3_quantity(h):
    assert h.run() == 0
    fp = h.summary()["fixpass"]
    assert fp["ratios"]["r_bbo"]["ci"]["mean"] == pytest.approx(1.5)
    assert fp["ratios"]["r_upd"]["ci"]["mean"] == pytest.approx(1.45)
    assert fp["ratios"]["d"]["ci"]["mean"] == pytest.approx(1.5 / 1.45)
    assert fp["bbo_cost_ns"]["base"]["ci"]["mean"] == pytest.approx(10.0)
    assert fp["bbo_cost_ns"]["fast"]["ci"]["mean"] == pytest.approx(0.0)
    assert fp["twobytwo"]["index_share_swap_order"]["ci"]["mean"] == pytest.approx(0.90)
    assert fp["twobytwo"]["index_share_window_order"]["ci"]["mean"] == pytest.approx(0.40)
    assert fp["twobytwo"]["interaction_share"]["ci"]["mean"] == pytest.approx(0.50)
    assert fp["twobytwo"]["index_share_spread"] == pytest.approx(0.50)
    assert fp["ns_per_msg"]["throughput:bbo:winstd"]["mean"] == pytest.approx(240.0)


def test_summary_reports_the_case_the_sink_the_rehash_flags_and_the_sessions(h):
    assert h.run() == 0
    fp = h.summary()["fixpass"]
    assert fp["headline_case"] == 1                      # D = 1.0345, CI of R_bbo clears 1.0
    assert fp["headline_case_label"].startswith("HOLDS")
    assert fp["reproduced"] is False                     # 1.45 is nowhere near the registered benchmark run's [2.473, 2.713]
    assert fp["sink"]["agree"] is True and fp["sink"]["rounds_compared"] == 2
    assert fp["rehash_in_slice"]["throughput:bbo:base"]["any"] is True
    assert fp["rehash_in_slice"]["throughput:bbo:fast"]["any"] is False
    assert fp["sessions"] == 1
    assert fp["rounds"] == 2


def test_summary_never_carries_a_sink_value(h):
    """Rule 5.3: the sink stays under data/processed/; only agree true/false is published."""
    h.binary  # noqa: B018  (the stub writes 4242 into every sidecar)
    assert h.run(rounds=1) == 0
    assert "4242" not in h.out.read_text(encoding="utf-8")


def test_a_disagreeing_sink_is_reported_as_a_disagreement(h, monkeypatch):
    monkeypatch.setenv("LOB_STUB_SINK_swap", "777")
    assert h.run(rounds=1) == 0
    assert h.summary()["fixpass"]["sink"]["agree"] is False


def test_the_registered_summary_is_computed_from_the_update_only_arms_alone(h):
    """E-P1..E-P4 belong to the registered workload; a BBO arm must never enter them."""
    assert h.run() == 0
    s = h.summary()["summary"]
    assert sorted(s["throughput_ns_per_msg"]) == ["base", "fast"]
    assert s["throughput_ns_per_msg"]["base"]["mean"] == pytest.approx(290.0)
    assert s["paired_ratio_per_round"]["base_over_fast"]["ci"]["mean"] == pytest.approx(1.45)
    assert h.summary()["context"]["peak_rss_bytes"] == {"base": 1000, "fast": 1000}


# =============================================================== end to end: rule 5.4 resume

def test_a_partial_summary_is_written_after_every_round_and_out_only_at_the_end(h, monkeypatch):
    monkeypatch.setenv("LOB_STUB_FAIL", "winstd")
    with pytest.raises(RuntimeError):
        h.run(rounds=2)
    assert not h.out.exists()
    assert not (h.runs_dir / "summary.partial.json").exists()   # round 0 never completed


def test_the_partial_summary_records_how_many_rounds_are_done(h):
    assert h.run(rounds=2) == 0
    partial = json.loads((h.runs_dir / "summary.partial.json").read_text(encoding="utf-8"))
    assert partial["rounds_complete"] == 2
    assert partial["rounds_planned"] == 2


def test_resume_reuses_complete_rounds_and_reruns_nothing(h):
    assert h.run() == 0
    first = h.order()
    h.clear_log()
    assert h.run("--resume") == 0
    assert h.calls() == []
    fp = h.summary()["fixpass"]
    assert fp["rounds"] == 2 and fp["rounds_reused"] == 2 and fp["sessions"] == 1
    assert h.order() == []
    assert first  # the first invocation really did run them


def test_resume_reruns_a_round_whose_run_file_is_missing(h):
    assert h.run() == 0
    victim = h.runs_dir / "r01_throughput_bbo_swap.json"
    victim.unlink()
    h.clear_log()
    assert h.run("--resume") == 0
    assert {s.split("_", 1)[0] for s in h.order()} == {"r01"}
    assert len(h.order()) == 6                      # the whole round, not just the missing run
    assert h.summary()["fixpass"]["rounds_reused"] == 1
    assert h.summary()["fixpass"]["sessions"] == 2  # round 0 from the first invocation


def test_resume_reruns_a_round_with_a_partial_run_file(h):
    assert h.run() == 0
    victim = h.runs_dir / "r00_throughput_upd_fast.json"
    doc = json.loads(victim.read_text(encoding="utf-8"))
    doc["complete"] = False
    victim.write_text(json.dumps(doc), encoding="utf-8")
    h.clear_log()
    assert h.run("--resume") == 0
    assert {s.split("_", 1)[0] for s in h.order()} == {"r00"}
    assert h.summary()["fixpass"]["rounds_reused"] == 1


def test_resume_reruns_a_round_whose_runs_come_from_two_sessions(h):
    """Pairing within a round is only meaningful on one machine state (rule 5.4)."""
    assert h.run() == 0
    victim = h.runs_dir / "r01_throughput_bbo_base.json"
    doc = json.loads(victim.read_text(encoding="utf-8"))
    doc["session_id"] = "not-the-others"
    victim.write_text(json.dumps(doc), encoding="utf-8")
    h.clear_log()
    assert h.run("--resume") == 0
    assert {s.split("_", 1)[0] for s in h.order()} == {"r01"}
    assert len(h.order()) == 6


def test_resume_reruns_a_round_measured_with_a_different_binary(h):
    assert h.run() == 0
    victim = h.runs_dir / "r00_throughput_bbo_fast.json"
    doc = json.loads(victim.read_text(encoding="utf-8"))
    doc["binary_sha256"] = "0" * 64
    victim.write_text(json.dumps(doc), encoding="utf-8")
    h.clear_log()
    assert h.run("--resume") == 0
    assert {s.split("_", 1)[0] for s in h.order()} == {"r00"}


def test_resume_reruns_a_round_measured_with_a_different_limit(h):
    assert h.run() == 0
    victim = h.runs_dir / "r01_throughput_upd_base.json"
    doc = json.loads(victim.read_text(encoding="utf-8"))
    doc["limit"] = 999
    victim.write_text(json.dumps(doc), encoding="utf-8")
    h.clear_log()
    assert h.run("--resume") == 0
    assert {s.split("_", 1)[0] for s in h.order()} == {"r01"}


def test_the_run_order_is_identical_with_and_without_resume(h):
    """--resume regenerates the whole seeded plan and consumes the RNG exactly as a fresh run
    does, so a restart cannot reorder the arms it still has to measure."""
    assert h.run() == 0
    fresh = h.order()
    for p in sorted(h.runs_dir.glob("*.json")):
        p.unlink()
    h.clear_log()
    assert h.run("--resume") == 0
    assert h.order() == fresh


def test_resume_on_an_empty_runs_dir_runs_everything(h):
    assert h.run("--resume") == 0
    assert len(h.order()) == 12
    assert h.summary()["fixpass"]["rounds_reused"] == 0


def test_resume_keeps_the_session_id_of_the_rounds_it_reuses(h):
    assert h.run() == 0
    first = json.loads((h.runs_dir / "r00_throughput_bbo_base.json").read_text(encoding="utf-8"))
    (h.runs_dir / "r01_throughput_bbo_base.json").unlink()
    assert h.run("--resume") == 0
    again = json.loads((h.runs_dir / "r00_throughput_bbo_base.json").read_text(encoding="utf-8"))
    assert again["session_id"] == first["session_id"]
    redone = json.loads((h.runs_dir / "r01_throughput_bbo_base.json").read_text(encoding="utf-8"))
    assert redone["session_id"] != first["session_id"]


def test_each_run_json_is_stamped_with_the_arm_the_session_and_the_binary_hash(h):
    assert h.run(rounds=1) == 0
    doc = json.loads((h.runs_dir / "r00_throughput_bbo_swap.json").read_text(encoding="utf-8"))
    assert doc["arm"] == "throughput:bbo:swap" and doc["round"] == 0
    assert doc["binary_sha256"] == bench.sha256_file(h.binary)
    assert len(doc["session_id"]) == 36 and doc["complete"] is True


def test_session_id_is_a_fresh_uuid_per_invocation(h):
    assert h.run(rounds=1) == 0
    a = json.loads((h.runs_dir / "r00_throughput_bbo_base.json").read_text(encoding="utf-8"))
    for p in sorted(h.runs_dir.glob("*.json")):
        p.unlink()
    assert h.run(rounds=1) == 0
    b = json.loads((h.runs_dir / "r00_throughput_bbo_base.json").read_text(encoding="utf-8"))
    assert a["session_id"] != b["session_id"]


def test_sha256_file_matches_the_shell_tool(tmp_path):
    p = tmp_path / "x.bin"
    p.write_bytes(b"abc")
    assert bench.sha256_file(p) == (
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")


# =============================================================== the stub itself

def test_the_fake_bench_binary_is_a_faithful_stand_in(tmp_path, monkeypatch):
    """If the stub drifts from apps/lob_bench's JSON the resume tests would pass on a fiction."""
    binary = _stub(tmp_path)
    out = tmp_path / "one.json"
    env = dict(os.environ, LOB_STUB_NS=json.dumps(_NS))
    cmd = [str(binary), "--config", "fast", "--mode", "throughput", "--prefix", "p",
           "--slice", "s", "--seeds", "sd", "--limit", "5", "--out", str(out), "--bbo",
           "--bbo-sink", str(tmp_path / "sink" / "a.txt")]
    proc = subprocess.run(cmd, capture_output=True, text=True, env=env)
    assert proc.returncode == 0, proc.stderr
    doc = json.loads(out.read_text(encoding="utf-8"))
    for key in ("complete", "config", "mode", "bbo_read", "bbo_reads", "limit", "files",
                "messages", "slice_timing", "timer", "memory", "overflow",
                "per_symbol_overflow", "rehash_in_slice"):
        assert key in doc, key
    assert doc["slice_timing"]["ns_per_msg"] == pytest.approx(200.0)
    assert (tmp_path / "sink" / "a.txt").read_text(encoding="utf-8").strip() == "4242"


# ============================================ the readout, one branch per rule-5.3 outcome
#
# The prose in results/bench_wsl2_bbo.md is GENERATED from the run JSON, and every branch of it is
# pinned here (the same pattern as the oracle and MIDAS readouts). The point is that nobody chooses the sentence after seeing the
# numbers: rule 5.3 fixed the thresholds before the run, `headline_case` turns the numbers into a
# case, and these tests fix what each case is allowed to say.

def test_twobytwo_wording_is_order_robust_below_the_spread_threshold():
    w = bench.twobytwo_wording(0.33, 0.30)
    assert w["branch"] == "order-robust"
    assert "order-robust" in w["text"]
    assert "33" in w["text"] and "30" in w["text"]
    assert w["spread"] == pytest.approx(0.03)


def test_twobytwo_wording_is_order_dependent_exactly_on_the_boundary():
    """10.0 pp exactly takes the branch that claims less (section 5's tie rule).

    The rule's own wording is "differ by at most 10 percentage points" for the order-robust branch,
    which would make the boundary order-ROBUST. Section 5's preamble overrides it: a number exactly
    on a boundary takes the branch that claims less, and quoting no single index share claims less
    than quoting one. 0.2 - 0.1 is exactly float(0.1), so this really is the boundary.
    """
    w = bench.twobytwo_wording(0.2, 0.1)
    assert w["spread"] == pytest.approx(0.1)
    assert w["branch"] == "order-dependent"
    assert "no single index share" in w["text"]
    assert "depends on which change comes first" in w["text"]


def test_twobytwo_wording_just_inside_the_boundary_is_order_robust():
    assert bench.twobytwo_wording(0.19, 0.10)["branch"] == "order-robust"


@pytest.mark.parametrize("s1,s2,allowed", [
    (0.33, 0.30, True),      # order-robust and both below half
    (0.52, 0.50, False),     # order-robust, but not below half in both orders
    (0.50, 0.48, False),     # 50 % exactly is not "below 50 %"
    (0.20, 0.10, False),     # order-dependent
])
def test_only_an_order_robust_split_below_half_may_say_the_levels_dominate(s1, s2, allowed):
    assert bench.twobytwo_wording(s1, s2)["level_dominates_allowed"] is allowed


def test_the_level_container_always_carries_its_definition():
    for pair in [(0.33, 0.30), (0.2, 0.1), (0.6, 0.55)]:
        assert ("level container (layout, pointer chasing and allocator churn together)"
                in bench.twobytwo_wording(*pair)["level_text"])


def test_twobytwo_wording_without_both_shares_claims_nothing():
    w = bench.twobytwo_wording(None, 0.3)
    assert w["branch"] == "undetermined"
    assert w["level_dominates_allowed"] is False


def test_twobytwo_wording_threshold_is_a_parameter_not_a_constant():
    assert bench.twobytwo_wording(0.33, 0.30, threshold=0.01)["branch"] == "order-dependent"


# ------------------------------------------------------------------ the four headline cases

def _facts(**over):
    f = {
        "fast_bbo": 343.7, "base_bbo": 764.8, "swap_bbo": 627.1, "winstd_bbo": 478.8,
        "fast_upd": 271.4, "base_upd": 751.5,
        "r_bbo": {"mean": 2.224, "lo": 2.139, "hi": 2.306},
        "r_upd": {"mean": 2.781, "lo": 2.656, "hi": 2.916},
        "d": {"mean": 0.803, "lo": 0.764, "hi": 0.846},
        "cost_fast": {"mean": 72.3, "lo": 61.2, "hi": 82.4},
        "cost_base": {"mean": 13.3, "lo": -13.0, "hi": 38.7},
    }
    f.update(over)
    return f


def test_case_1_leads_with_the_bbo_numbers_and_drops_update_path_only():
    t = " ".join(bench.case_sentences(1, _facts(d={"mean": 1.0, "lo": 0.95, "hi": 1.05})))
    assert "including a best-bid/offer read after every book message" in t
    assert "343.7" in t and "764.8" in t and "2.224" in t
    assert "update path only" not in t


def test_case_2_leads_with_r_bbo_and_says_the_read_narrowed_the_gap():
    t = " ".join(bench.case_sentences(2, _facts()))
    assert "2.224" in t and "narrowed" in t
    assert "72.3" in t                     # what the read costs C-fast
    assert "bitmap descent" in t           # rule 5.3's one sentence on why
    assert "update path only (registered workload)" in t


def test_case_3_says_the_read_widened_the_gap_with_the_per_arm_costs():
    t = " ".join(bench.case_sentences(3, _facts(d={"mean": 1.2, "lo": 1.1, "hi": 1.3})))
    assert "widened" in t and "72.3" in t and "13.3" in t


def test_case_4_claims_no_reliable_speedup_and_nothing_more():
    t = " ".join(bench.case_sentences(4, _facts(r_bbo={"mean": 1.02, "lo": 0.97, "hi": 1.08})))
    assert "no reliable speedup once the top of book is read after every message" in t
    assert "narrowed" not in t and "widened" not in t


def test_an_undetermined_case_claims_nothing():
    t = " ".join(bench.case_sentences(None, _facts()))
    assert "undetermined" in t
    assert "no reliable speedup" not in t


# ------------------------------------------------------------------- the reproduction flag

def test_reproduction_sentence_when_the_update_only_ratio_landed_in_t12s_interval():
    t = bench.reproduction_sentence(True, 2.60, (2.473, 2.713))
    assert "2.600" in t and "2.473" in t and "2.713" in t
    assert "did not reproduce" not in t


def test_reproduction_sentence_when_it_did_not():
    t = bench.reproduction_sentence(False, 2.781, (2.473, 2.713))
    assert "did not reproduce" in t and "machine state differs" in t
    assert "superseded" in t


def test_reproduction_sentence_without_a_ratio():
    assert "no update-only" in bench.reproduction_sentence(None, None, (2.473, 2.713))


# -------------------------------------------------------------------- derived strip figures

def test_a_cost_interval_that_straddles_zero_is_named_as_such():
    note = bench.cost_zero_note({"base": {"ci": {"mean": 13.3, "lo": -13.0, "hi": 38.7}},
                                 "fast": {"ci": {"mean": 72.3, "lo": 61.2, "hi": 82.4}}})
    assert "straddles zero" in note and "C-base" in note
    assert "clear of zero for C-fast" in note


def test_no_note_when_every_cost_is_clear_of_zero():
    assert bench.cost_zero_note({"fast": {"ci": {"mean": 72.3, "lo": 61.2, "hi": 82.4}}}) == ""


def test_a_cost_interval_touching_zero_counts_as_straddling_it():
    assert "straddles zero" in bench.cost_zero_note(
        {"base": {"ci": {"mean": 5.0, "lo": 0.0, "hi": 9.0}}})


def test_strip_figures_are_the_page_definitions_on_hand_numbers():
    f = bench.strip_figures(1000, 1000, 1000.0)
    assert f["replay_seconds"] == pytest.approx(0.001)       # 1000 msgs x 1000 ns
    assert f["peak_replay_ms"] == pytest.approx(1.0)         # 1000 msgs in the busiest second
    assert f["peak_headroom_x"] == pytest.approx(1000.0)     # 1 s / 1 ms
    assert "bursts inside a second are not measured" in f["caveat"]


def test_strip_figures_need_a_rate():
    assert bench.strip_figures(1000, 1000, None)["replay_seconds"] is None


# ----------------------------------------------------------------- per-message-type latency

def _lat_run(arm, rows):
    return {"arm": arm, "latency": {"per_type": {"rows": rows}}}


def test_per_type_table_sums_samples_and_averages_percentiles_over_rounds():
    runs = [
        _lat_run("latency:bbo:fast", [{"type": "A", "n": 10, "p50": 100.0, "p90": 200.0,
                                       "p99": 300.0, "p999": 400.0}]),
        _lat_run("latency:bbo:fast", [{"type": "A", "n": 20, "p50": 200.0, "p90": 400.0,
                                       "p99": 500.0, "p999": 600.0}]),
    ]
    cell = bench.per_type_table(runs)["latency:bbo:fast"]["A"]
    assert cell["n"] == 30 and cell["rounds"] == 2
    assert cell["p50"] == pytest.approx(150.0) and cell["p99"] == pytest.approx(400.0)


def test_per_type_table_keeps_the_arms_apart():
    table = bench.per_type_table([
        _lat_run("latency:bbo:fast", [{"type": "D", "n": 1, "p50": 1.0}]),
        _lat_run("latency:bbo:base", [{"type": "D", "n": 2, "p50": 2.0}]),
    ])
    assert table["latency:bbo:fast"]["D"]["p50"] == pytest.approx(1.0)
    assert table["latency:bbo:base"]["D"]["p50"] == pytest.approx(2.0)


def test_per_type_table_of_a_throughput_run_is_empty():
    assert bench.per_type_table([{"arm": "throughput:bbo:fast"}]) == {}


# ---------------------------------------------------------- step 1: the sinks must agree first

def test_the_readout_is_blocked_when_the_layouts_disagree_on_the_touch():
    why = bench.readout_blocked({"sink": {"agree": False, "rounds_compared": 10}})
    assert why and "disagree" in why


def test_the_readout_is_blocked_when_no_round_compared_two_sidecars():
    assert bench.readout_blocked({"sink": {"agree": None, "rounds_compared": 0}})


def test_the_readout_is_not_blocked_when_every_round_agreed():
    assert bench.readout_blocked({"sink": {"agree": True, "rounds_compared": 10}}) is None


# ------------------------------------------------------------------------ the whole readout

def _ci3(mean, lo=None, hi=None):
    return {"n": 10, "mean": mean, "lo": lo if lo is not None else mean * 0.95,
            "hi": hi if hi is not None else mean * 1.05}


def _block(mean):
    return {"per_round": [mean], "ci": _ci3(mean)}


def _memory(window_bytes):
    return {"peak_rss_bytes": 4283064320, "order_slots": 1814541,
            "orders_live_at_end": 1814071, "index_capacity_before_slice": 4194304,
            "index_capacity_after_slice": 4194304, "index_slot_bytes": 16,
            "index_capacity_bytes": 67108864, "rehash_in_slice": False,
            "map_nodes": 368502, "map_node_bytes_estimate": 23584128,
            "map_node_bytes_each_estimate": 64,
            "map_nodes_are": "overflow levels outside the price window",
            "window_bytes": window_bytes}


def _readout_doc(**over):
    fp = {
        "note": bench.POST_HOC, "rounds": 10, "rounds_reused": 8, "sessions": 2,
        "arms": ["throughput:bbo:base", "throughput:bbo:fast", "throughput:bbo:swap",
                 "throughput:bbo:winstd", "throughput:upd:base", "throughput:upd:fast"],
        "ns_per_msg": {"throughput:bbo:base": _ci3(764.8), "throughput:bbo:fast": _ci3(343.7),
                       "throughput:bbo:swap": _ci3(627.1), "throughput:bbo:winstd": _ci3(478.8),
                       "throughput:upd:base": _ci3(751.5), "throughput:upd:fast": _ci3(271.4)},
        "latency_ns": {},
        "ratios": {"r_bbo": _block(2.224), "r_upd": _block(2.781), "d": _block(0.803)},
        "bbo_cost_ns": {"base": _block(13.3), "fast": _block(72.3)},
        "twobytwo": {"rounds_usable": 10, "rounds_total": 10,
                     "index_share_swap_order": _block(0.326),
                     "index_share_window_order": _block(0.319),
                     "interaction_share": _block(0.007), "index_share_spread": 0.007},
        "headline_case": 2, "headline_case_label": bench.CASE_LABEL[2],
        "reproduced": False, "reproduced_against": [2.473, 2.713],
        "sink": {"per_round": {}, "rounds_compared": 10, "agree": True},
        "rehash_in_slice": {a: {"rounds": 10, "rehashed": 0, "any": False}
                            for a in ("throughput:bbo:base", "throughput:bbo:fast",
                                      "throughput:bbo:swap", "throughput:bbo:winstd",
                                      "throughput:upd:base", "throughput:upd:fast")},
        "memory": {"throughput:bbo:base": _memory(0), "throughput:bbo:fast": _memory(364389296),
                   "throughput:bbo:swap": _memory(0), "throughput:bbo:winstd": _memory(364389296),
                   "throughput:upd:base": _memory(0), "throughput:upd:fast": _memory(364389296)},
        "thresholds": {"d_lo": 0.90, "d_hi": 1.10, "t12_upd_ratio_ci": [2.473, 2.713]},
    }
    fp.update(over)
    return {"app": "analysis.bench", "rounds": 10, "seed": 20260723,
            "context": {"messages": {"prefix": 44012462, "slice": 47132338}},
            "summary": {}, "fixpass": fp}


def _latency_doc():
    return {"fixpass": {"rounds": 3, "sessions": 1,
                        "latency_ns": {f"latency:bbo:{c}": {q: _ci3(v * m) for q, m in
                                                            (("p50", 1.0), ("p90", 2.0),
                                                             ("p99", 3.5), ("p999", 20.0))}
                                       for c, v in (("base", 632.0), ("fast", 350.1),
                                                    ("swap", 481.6))},
                        "ns_per_msg": {f"latency:bbo:{c}": _ci3(v) for c, v in
                                       (("base", 649.5), ("fast", 318.6), ("swap", 534.0))},
                        "sink": {"agree": True, "rounds_compared": 3}},
            "runs": []}


def _md(**kw):
    kw.setdefault("doc", _readout_doc())
    return bench.render_fixpass_readout(**kw)


def test_the_readout_header_carries_post_hoc_the_rule_and_the_laptop_label():
    md = _md()
    assert md.startswith("# ")
    assert "POST-HOC" in md
    assert "follow-up pass" in md
    assert bench.LAPTOP_LABEL in md


def test_the_readout_states_the_case_it_was_given_and_its_numbers():
    md = _md()
    assert "Case 2" in md and bench.CASE_LABEL[2] in md
    assert "2.224" in md and "343.7" in md and "764.8" in md


def test_the_readout_states_a_different_case_when_the_numbers_give_one():
    md = _md(doc=_readout_doc(headline_case=4, headline_case_label=bench.CASE_LABEL[4],
                              ratios={"r_bbo": _block(1.02), "r_upd": _block(2.78),
                                      "d": _block(0.37)}))
    assert "Case 4" in md
    assert "no reliable speedup once the top of book is read after every message" in md


def test_the_readout_carries_every_arm_with_its_rate_and_the_read_cost():
    md = _md()
    for name in ("C-base", "C-fast", "C-swap", "winstd"):
        assert name in md
    assert "478.8" in md and "627.1" in md       # winstd and swap, BBO arms
    assert "271.4" in md and "751.5" in md       # the update-only pair
    assert "72.3" in md and "13.3" in md         # the per-arm cost of the read


def test_the_readout_carries_the_2x2_with_the_wording_rule_applied():
    md = _md()
    assert "order-robust" in md
    assert "level container (layout, pointer chasing and allocator churn together)" in md


def test_the_readout_carries_the_reproduction_flag():
    assert "did not reproduce" in _md()
    assert "did not reproduce" not in _md(doc=_readout_doc(reproduced=True))


def test_the_readout_carries_memory_and_rehash_per_arm():
    md = _md()
    assert "364,389,296" in md                   # C-fast's window array (m1)
    assert "67,108,864" in md                    # index capacity x slot bytes (m1)
    assert "rehash" in md.lower()
    assert "no" in md.lower()


def test_the_readout_carries_the_session_count_and_the_reused_rounds():
    md = _md()
    assert "2 session" in md
    assert "8 of 10" in md


def test_the_readout_carries_the_three_disclosures_and_m6():
    md = _md()
    assert "no CPU pinning" in md                       # m2
    assert "undercovers" in md                          # m2, the bootstrap at n = 10
    assert "conservative" in md                         # m3, the counters bias against C-fast
    assert "well under 100 ns" in md                    # M6
    assert "hypotheses" in md                           # M6, until the Narval counters exist


def test_the_readout_carries_the_latency_tables_when_the_latency_run_ran():
    md = _md(latency=_latency_doc(),
             per_type={"latency:bbo:fast": {"U": {"n": 15180, "rounds": 3, "p50": 506.2,
                                                  "p90": 797.3, "p99": 1918.1, "p999": 14147.8}}})
    assert "350.1" in md                     # p50 with the read
    assert "1,225" in md or "1225" in md     # p99 = 3.5 x 350.1
    assert "15,180" in md and "506.2" in md  # the per-type row
    assert "Kendall" in md                   # the post-hoc E-P3 re-check


def test_the_readout_says_so_when_the_latency_run_did_not_run():
    md = _md()
    assert "latency run with the read contributed no arms" in md
    assert "Kendall" not in md


def test_the_readout_carries_the_recomputed_strip_figures_when_given_them():
    md = _md(strip={"messages": 232196, "peak_msgs_per_s": 29023, "peak_symbol": "AAPL",
                    "peak_at": "16:00:01"})
    assert "232,196" in md and "29,023" in md
    assert "bursts inside a second are not measured" in md


def test_the_readout_refuses_to_render_when_the_sinks_disagree():
    doc = _readout_doc(sink={"per_round": {}, "rounds_compared": 10, "agree": False})
    with pytest.raises(ValueError, match="disagree"):
        bench.render_fixpass_readout(doc=doc)


def test_the_readout_contains_no_banned_phrase():
    md = _md(latency=_latency_doc(), strip={"messages": 232196, "peak_msgs_per_s": 29023,
                                            "peak_symbol": "AAPL", "peak_at": "16:00:01"})
    low = md.lower()
    for phrase in bench.READOUT_BANNED:
        assert phrase.lower() not in low, phrase


def test_the_readout_never_quotes_a_price_or_the_sink():
    md = _md()
    for token in ("sink value", "best bid price", "0x"):
        assert token not in md
