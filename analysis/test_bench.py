"""Unit tests for the statistics in analysis/bench.py.

    python3 -m pytest -q analysis

Every published benchmark claim passes through one of these functions: the bootstrap interval, the
paired ratio, E-P2's share of the gap, E-P3's rank agreement, E-P4's per-name overflow share, and
the held/failed/undetermined verdict that turns each into a sentence. A mistake in any of them
would misreport a pre-registered prediction, which is the one failure this project is built to
avoid, so they are pinned here against hand-computed values rather than against a previous run.
"""
import json

import pytest

from analysis import bench


# ------------------------------------------------------------------ percentile

def test_percentile_matches_linear_interpolation():
    v = [1.0, 2.0, 3.0, 4.0]
    assert bench.percentile(v, 0.0) == 1.0
    assert bench.percentile(v, 1.0) == 4.0
    assert bench.percentile(v, 0.5) == 2.5          # between the 2nd and 3rd order statistics
    assert bench.percentile(v, 0.25) == pytest.approx(1.75)


def test_percentile_sorts_its_input():
    assert bench.percentile([4, 1, 3, 2], 0.5) == 2.5


def test_percentile_of_empty_sample_raises():
    with pytest.raises(ValueError):
        bench.percentile([], 0.5)


# ------------------------------------------------------------------ bootstrap

def test_bootstrap_ci_no_runs():
    ci = bench.bootstrap_ci([])
    assert ci["n"] == 0 and ci["mean"] is None and ci["lo"] is None


def test_bootstrap_ci_single_run_reports_no_interval():
    """A zero-width interval would read as perfect precision; None says 'not available'."""
    ci = bench.bootstrap_ci([42.0])
    assert ci["n"] == 1 and ci["mean"] == 42.0
    assert ci["lo"] is None and ci["hi"] is None and ci["reps"] == 0


def test_bootstrap_ci_is_seeded_and_reproducible():
    a = bench.bootstrap_ci([10.0, 12.0, 14.0, 11.0], reps=500, seed=7)
    b = bench.bootstrap_ci([10.0, 12.0, 14.0, 11.0], reps=500, seed=7)
    c = bench.bootstrap_ci([10.0, 12.0, 14.0, 11.0], reps=500, seed=8)
    assert a == b
    assert (a["lo"], a["hi"]) != (c["lo"], c["hi"])


def test_bootstrap_ci_brackets_the_mean_and_stays_inside_the_sample():
    vals = [10.0, 12.0, 14.0, 11.0, 13.0]
    ci = bench.bootstrap_ci(vals, reps=2000, seed=3)
    assert ci["mean"] == pytest.approx(12.0)
    assert ci["lo"] <= ci["mean"] <= ci["hi"]
    assert min(vals) <= ci["lo"] and ci["hi"] <= max(vals)


def test_bootstrap_ci_of_identical_runs_is_degenerate():
    ci = bench.bootstrap_ci([5.0, 5.0, 5.0], reps=200, seed=1)
    assert ci["lo"] == 5.0 and ci["hi"] == 5.0


# ------------------------------------------------------------------ paired ratio

def test_paired_ratios_per_round():
    by_round = {0: {"base": 300.0, "fast": 200.0}, 1: {"base": 330.0, "fast": 220.0}}
    assert bench.paired_ratios(by_round, "base", "fast") == [1.5, 1.5]


def test_paired_ratios_skips_incomplete_and_zero_rounds():
    by_round = {0: {"base": 300.0}, 1: {"base": 300.0, "fast": 0.0},
                2: {"base": 300.0, "fast": 150.0}}
    assert bench.paired_ratios(by_round, "base", "fast") == [2.0]


def test_paired_ratios_are_ordered_by_round():
    by_round = {2: {"base": 4.0, "fast": 1.0}, 0: {"base": 2.0, "fast": 1.0}}
    assert bench.paired_ratios(by_round, "base", "fast") == [2.0, 4.0]


# ------------------------------------------------------------------ E-P2

def test_ep2_share_is_the_fraction_of_the_gap_the_index_recovers():
    by_round = {0: {"base": 300.0, "swap": 210.0, "fast": 200.0}}
    assert bench.ep2_shares(by_round) == [pytest.approx(0.9)]


def test_ep2_share_skips_rounds_with_no_gap():
    """With C-fast no faster than C-base there is no gap to apportion, so E-P2 is not defined."""
    by_round = {0: {"base": 200.0, "swap": 210.0, "fast": 200.0},   # zero gap
                1: {"base": 190.0, "swap": 210.0, "fast": 200.0},   # negative gap
                2: {"base": 300.0, "swap": 240.0, "fast": 200.0}}
    assert bench.ep2_shares(by_round) == [pytest.approx(0.6)]


def test_ep2_share_skips_rounds_missing_an_arm():
    assert bench.ep2_shares({0: {"base": 300.0, "fast": 200.0}}) == []


def test_ep2_share_can_exceed_one_when_swap_beats_fast():
    by_round = {0: {"base": 300.0, "swap": 190.0, "fast": 200.0}}
    assert bench.ep2_shares(by_round) == [pytest.approx(1.1)]


# ------------------------------------------------------------------ E-P3

def test_kendall_tau_identical_and_reversed():
    assert bench.kendall_tau([1, 2, 3], [10, 20, 30]) == pytest.approx(1.0)
    assert bench.kendall_tau([1, 2, 3], [30, 20, 10]) == pytest.approx(-1.0)


def test_kendall_tau_one_swapped_pair_of_three():
    # pairs (1,2),(1,3),(2,3) -> concordant, concordant, discordant
    assert bench.kendall_tau([1, 2, 3], [10, 30, 20]) == pytest.approx(1.0 / 3.0)


def test_kendall_tau_undefined_when_everything_ties():
    assert bench.kendall_tau([1, 1, 1], [2, 2, 2]) is None
    assert bench.kendall_tau([1], [2]) is None
    assert bench.kendall_tau([1, 2], [3]) is None


def test_ranking_is_fastest_first_with_names_breaking_ties():
    assert bench.ranking({"base": 300.0, "fast": 200.0, "swap": 210.0}) == ["fast", "swap", "base"]
    assert bench.ranking({"b": 1.0, "a": 1.0}) == ["a", "b"]


def test_rank_agreement_detects_agreement_and_disagreement():
    tput = {"base": 300.0, "swap": 210.0, "fast": 200.0}
    same = bench.rank_agreement(tput, {"base": 310.0, "swap": 215.0, "fast": 205.0})
    assert same["agree"] is True and same["throughput_ranking"] == ["fast", "swap", "base"]
    assert same["kendall_tau"] == pytest.approx(1.0)
    flip = bench.rank_agreement(tput, {"base": 310.0, "swap": 200.0, "fast": 205.0})
    assert flip["agree"] is False
    assert flip["throughput_ranking"] == ["fast", "swap", "base"]
    assert flip["latency_ranking"] == ["swap", "fast", "base"]


def test_rank_agreement_uses_only_configs_present_in_both():
    out = bench.rank_agreement({"base": 1.0, "fast": 2.0}, {"base": 1.0})
    assert out["configs"] == ["base"]


# ------------------------------------------------------------------ E-P4

def _rows():
    return [
        {"symbol": "SPY", "locate": 1, "level_ops": 1000, "overflow_ops": 5, "seeded": True},
        {"symbol": "QQQ", "locate": 2, "level_ops": 1000, "overflow_ops": 200, "seeded": True},
        {"symbol": "IWM", "locate": 3, "level_ops": 0, "overflow_ops": 0, "seeded": False},
    ]


def test_ep4_table_shares_and_threshold():
    out = bench.ep4_table(_rows(), ["SPY", "QQQ"])
    spy, qqq = out["names"]
    assert spy["overflow_share"] == pytest.approx(0.005) and spy["under_threshold"] is True
    assert qqq["overflow_share"] == pytest.approx(0.20) and qqq["under_threshold"] is False
    assert out["names_checked"] == 2 and out["names_under_threshold"] == 1
    assert out["worst_overflow_share"] == pytest.approx(0.20)


def test_ep4_table_lists_missing_names_rather_than_scoring_them_zero():
    out = bench.ep4_table(_rows(), ["SPY", "NOPE"])
    assert out["missing"] == ["NOPE"] and out["names_checked"] == 1


def test_ep4_table_zero_level_ops_is_an_undefined_share_not_a_pass():
    out = bench.ep4_table(_rows(), ["IWM"])
    assert out["names"][0]["overflow_share"] is None
    assert out["names"][0]["under_threshold"] is False


# ------------------------------------------------------------------ verdicts

def test_verdict_outcomes():
    assert bench.verdict(True)["outcome"] == "held"
    assert bench.verdict(False)["outcome"] == "failed"
    assert bench.verdict(True, determined=False)["outcome"] == "undetermined"


def test_ci_excludes():
    assert bench.ci_excludes({"lo": 1.2, "hi": 1.4}, 1.0) is True
    assert bench.ci_excludes({"lo": 0.9, "hi": 1.4}, 1.0) is False
    assert bench.ci_excludes({"lo": None, "hi": None}, 1.0) is None


# ------------------------------------------------------------------ round order

def test_round_order_is_a_seeded_permutation():
    import random
    a = [bench.round_order(bench.CONFIGS, random.Random(5)) for _ in range(3)]
    b = [bench.round_order(bench.CONFIGS, random.Random(5)) for _ in range(3)]
    assert a == b
    for order in a:
        assert sorted(order) == sorted(bench.CONFIGS)


def test_round_order_actually_varies_across_rounds():
    import random
    rng = random.Random(1)
    seen = {tuple(bench.round_order(bench.CONFIGS, rng)) for _ in range(50)}
    assert len(seen) > 1


# ------------------------------------------------------------------ binary location

def test_bench_binary_honours_explicit_path_and_lob_build(monkeypatch):
    assert bench.bench_binary("/tmp/x/lob_bench") == __import__("pathlib").Path("/tmp/x/lob_bench")
    monkeypatch.setenv("LOB_BUILD", "/tmp/build")
    assert str(bench.bench_binary()).replace("\\", "/") == "/tmp/build/bin/lob_bench"


def test_top_names_reads_the_day_profile(tmp_path):
    p = tmp_path / "profile.json"
    p.write_text(json.dumps({"top_stocks_by_order_messages": [["SPY", 9], ["QQQ", 8], ["IWM", 7]]}))
    assert bench.top_names(str(p), k=2) == ["SPY", "QQQ"]


# ------------------------------------------------------------------ end to end

def _run(round_, config, mode, ns_per_msg, p50=None, p99=None):
    doc = {
        "round": round_, "config": config, "mode": mode,
        "slice_timing": {"ns_per_msg": ns_per_msg},
        "messages": {"prefix": 10, "slice": 20},
        "timer": {"name": "rdtscp", "tsc_hz": 2.8e9, "overhead_cycles_median": 69,
                  "overhead_ns_median": 24.6, "overhead_subtracted": False},
        "memory": {"peak_rss_bytes": 1234, "window_bytes": 7},
        "overflow": {"applicable": config == "fast", "slice_share": 0.02},
        "per_symbol_overflow": {"rows": _rows()},
    }
    if mode == "latency":
        doc["latency"] = {"ns": {"p50": p50, "p99": p99}}
    else:
        doc["decode_only"] = {"share_of_timed_slice": 0.1}
    return doc


def _two_rounds():
    runs = []
    for r in (0, 1):
        runs += [_run(r, "base", "throughput", 300.0), _run(r, "swap", "throughput", 210.0),
                 _run(r, "fast", "throughput", 200.0),
                 _run(r, "base", "latency", 305.0, 310.0, 600.0),
                 _run(r, "swap", "latency", 215.0, 215.0, 420.0),
                 _run(r, "fast", "latency", 205.0, 205.0, 400.0)]
    return runs


def test_summarise_end_to_end_all_predictions_hold():
    s = bench.summarise(_two_rounds(), ["SPY"], reps=200, seed=11)
    assert s["rounds"] == 2
    assert s["throughput_ns_per_msg"]["fast"]["mean"] == pytest.approx(200.0)
    assert s["paired_ratio_per_round"]["base_over_fast"]["per_round"] == [1.5, 1.5]
    assert s["ep2"]["index_share"]["mean"] == pytest.approx(0.9)
    assert s["ep2"]["level_container_share"] == pytest.approx(0.1)
    assert s["ep3"]["agree"] is True
    assert s["ep4"]["per_symbol_rows_agree_across_runs"] is True
    p = s["predictions"]
    assert p["E-P1"]["outcome"] == "held"
    assert p["E-P2"]["outcome"] == "held"
    assert p["E-P3"]["outcome"] == "held"
    assert p["E-P4"]["outcome"] == "held"


def test_summarise_reports_a_failed_e_p1_without_claiming_e_p2():
    """C-fast slower than C-base: E-P1 fails and E-P2 has no gap to apportion."""
    runs = []
    for r in (0, 1):
        runs += [_run(r, "base", "throughput", 200.0), _run(r, "swap", "throughput", 210.0),
                 _run(r, "fast", "throughput", 260.0)]
    s = bench.summarise(runs, ["SPY"], reps=200, seed=11)
    assert s["predictions"]["E-P1"]["outcome"] == "failed"
    assert s["ep2"]["rounds_usable"] == 0
    assert s["predictions"]["E-P2"]["outcome"] == "undetermined"


def test_summarise_with_one_round_leaves_e_p1_undetermined():
    """One run gives no interval, so 'C-fast is faster' cannot be claimed, only observed."""
    runs = [_run(0, "base", "throughput", 300.0), _run(0, "swap", "throughput", 210.0),
            _run(0, "fast", "throughput", 200.0)]
    s = bench.summarise(runs, ["SPY"], reps=50, seed=11)
    assert s["predictions"]["E-P1"]["outcome"] == "undetermined"
    assert s["ep2"]["index_share"]["mean"] == pytest.approx(0.9)


def test_summarise_flags_e_p4_names_it_could_not_find():
    s = bench.summarise(_two_rounds(), ["SPY", "GONE"], reps=50, seed=11)
    assert s["ep4"]["missing"] == ["GONE"]
    assert s["predictions"]["E-P4"]["outcome"] == "failed"


def test_summarise_detects_per_symbol_rows_disagreeing_between_runs():
    runs = _two_rounds()
    bad = [r for r in runs if r["config"] == "fast"][0]
    bad["per_symbol_overflow"] = {"rows": [dict(_rows()[0], overflow_ops=999)]}
    s = bench.summarise(runs, ["SPY"], reps=50, seed=11)
    assert s["ep4"]["per_symbol_rows_agree_across_runs"] is False


def test_run_context_collects_the_machine_facts():
    ctx = bench.run_context(_two_rounds())
    assert ctx["timer"]["name"] == "rdtscp"
    assert ctx["timer"]["overhead_cycles_median"]["min"] == 69.0
    assert len(ctx["timer"]["overhead_cycles_median"]["per_run"]) == 12
    assert ctx["peak_rss_bytes"] == {"base": 1234, "swap": 1234, "fast": 1234}
    assert ctx["overflow_slice_share"] == {"fast": pytest.approx(0.02)}
    assert ctx["decode_only_share_of_timed_slice"]["base"] == pytest.approx(0.1)
