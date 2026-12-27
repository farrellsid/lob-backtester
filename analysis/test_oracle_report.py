"""Pins the judgement content of analysis/oracle_report.py.

Every number in `results/oracle_report.md` comes out of one of these pure functions, and every
sentence branches on one of them, so a later session changing how the residue is explained has to
change a test to do it. The publishing rule (counts only, no symbol identifiers) is pinned here
too, because a readout is the one artefact that leaves the machine.
"""
from __future__ import annotations

import json

import pytest

from analysis.oracle_report import (
    BANNED_PHRASES,
    REGISTERED_SANITY,
    check_rows,
    class_sums_match,
    diagnosis_summary,
    fixpass_blocked,
    fixpass_summary,
    gap_bucket,
    gate_branch,
    load_trace,
    minute_bin,
    minute_windows,
    o4_summary,
    o5_rows,
    open_rate_ratio,
    render,
    repro_differences,
    repro_ok,
    reproduced,
    split_by_minute,
    trace_summary,
    uborn_branch,
    unexplained,
    verdict,
)


# --------------------------------------------------------------------------------- fixtures

def oracle_doc(**over):
    """A minimal full-day oracle JSON with the shape lob_oracle writes."""
    doc = {
        "messages": 1000,
        "coverage": {"continuous_messages": 900, "checked_exec": 500, "checked_cross": 800,
                     "level_audits": 10, "o4_q_messages": 20, "o4_checked": 0,
                     "o4_ts_checked": 4},
        "checks": {"o1": 2, "o2": 10, "o3": 0, "o3_crossed": 0, "o3_locked": 0,
                   "o3_messages_while_crossed": 0, "o3_crossed_ns_total": 0,
                   "o3_crossed_ns_max": 0,
                   "o4_price_mismatch": 0, "o4_shares_exceed": 0, "o4_q_without_c": 20,
                   "o4_c_without_q": 7, "o4_ts_price_mismatch": 0, "o4_ts_shares_exceed": 0,
                   "o4_ts_q_without_c": 16,
                   "o5_unknown_ref": 0, "o5_unknown_ref_after_prefix": 0, "o5_ref_reuse": 0,
                   "o5_over_cancel": 0, "o5_over_cancel_shares": 0, "o5_level_mismatch": 0,
                   "o6_disagreements": 0},
        "o6": {"enabled": True, "comparisons": 2000, "fast_disagreements": 0,
               "swap_disagreements": 0},
        "classes": {"o1": {"e1": 2, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0},
                    "o2": {"e1": 6, "e2": 0, "e3": 1, "e4": 0, "unclassified": 3},
                    "o3": {"e1": 0, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0}},
        "post_hoc": {"open_second": {"o1": 0, "o2": 0, "o3": 0}},
        "profile_check": {"path": "p.json", "compared": True, "skip_reason": "",
                          "mismatched_types": []},
        "counts_per_type": {"A": 500, "U": 100, "X": 20, "E": 30, "C": 1, "D": 300},
    }
    doc.update(over)
    return doc


def diagnosis_doc(**over):
    d = {
        "total": 3,
        "by_check": {"o1": 0, "o2": 3, "o3": 0},
        "by_type": {"E": 3, "C": 0, "other": 0},
        "c_price_equals_resting": 0,
        "queue_position": {"not_found": 0, "1": 0, "2": 2, "3": 1, "4": 0, "5": 0,
                           "6-10": 0, "11+": 0},
        "next_match_gap_ns": {"same_ns": 2, "lt_1us": 0, "lt_1ms": 1, "ge_1ms": 0, "none": 0},
        "skipped_front_order": {"ranked_elsewhere_c": 0, "same_price_c": 0, "executed_e": 2,
                                "deleted": 1, "replaced": 0, "still_resting": 0},
        "skipped_front_watched": 3,
        "skipped_front_violations": 3,
    }
    d.update(over)
    return {"unclassified_diagnosis": d}


def trace_rows():
    return [
        {"index": 1, "check": "o2", "type": "E", "locate": 54321, "queue_pos": 2,
         "level_count": 4, "gap_ns": 0, "next_type": "E"},
        {"index": 2, "check": "o2", "type": "E", "locate": 54321, "queue_pos": 3,
         "level_count": 3, "gap_ns": 500, "next_type": "E"},
        {"index": 3, "check": "o2", "type": "E", "locate": 11111, "queue_pos": 7,
         "level_count": 20, "gap_ns": 2000000, "next_type": "P"},
    ]


# ------------------------------------------------------------------------------- bucketing

@pytest.mark.parametrize("ns,want", [
    (-1, "none"), (0, "same_ns"), (1, "lt_1us"), (999, "lt_1us"), (1000, "lt_1ms"),
    (999999, "lt_1ms"), (1000000, "ge_1ms"), (10 ** 9, "ge_1ms"),
])
def test_gap_bucket_matches_the_app_boundaries(ns, want):
    # Must agree exactly with gap_slot() in apps/lob_oracle.cpp, or the markdown table and the
    # JSON it is generated beside would disagree about the same violations.
    assert gap_bucket(ns) == want


# ------------------------------------------------------------------------- check accounting

def test_check_rows_prints_every_count_against_its_own_denominator():
    rows = {r["check"]: r for r in check_rows(oracle_doc())}
    assert rows["o1"]["denominator_key"] == "checked_exec"
    assert rows["o1"]["denominator"] == 500
    assert rows["o1"]["share"] == pytest.approx(2 / 500)
    # O3 is asked of post-apply book states, not of executions: a different denominator.
    assert rows["o3"]["denominator_key"] == "checked_cross"
    assert rows["o3"]["denominator"] == 800


def test_class_counts_must_sum_to_the_violation_count():
    assert class_sums_match(check_rows(oracle_doc())) == []
    bad = oracle_doc(classes={"o1": {"e1": 1, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0},
                              "o2": {"e1": 0, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0},
                              "o3": {"e1": 0, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0}})
    assert class_sums_match(check_rows(bad)) == ["o1", "o2"]


def test_unexplained_is_the_unclassified_total_over_all_three_checks():
    u = unexplained(check_rows(oracle_doc()))
    assert u == {"unclassified": 3, "violations": 12,
                 "share_of_violations": pytest.approx(3 / 12)}


def test_a_zero_denominator_gives_no_share_rather_than_a_division_error():
    doc = oracle_doc(coverage={"checked_exec": 0, "checked_cross": 0})
    assert all(r["share"] is None for r in check_rows(doc))
    assert unexplained(check_rows(oracle_doc(classes={
        "o1": {"e1": 0, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0},
        "o2": {"e1": 0, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0},
        "o3": {"e1": 0, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0}},
        checks={"o1": 0, "o2": 0, "o3": 0})))["share_of_violations"] is None


# --------------------------------------------------------------------------------- the trace

def test_trace_summary_cross_tabs_position_against_the_forward_gap():
    s = trace_summary(trace_rows())
    assert s["rows"] == 3
    assert s["by_gap"] == {"same_ns": 1, "lt_1us": 1, "lt_1ms": 0, "ge_1ms": 1, "none": 0}
    assert s["gap_by_queue_position"]["same_ns"]["pos_2"] == 1
    assert s["gap_by_queue_position"]["ge_1ms"]["pos_6_plus"] == 1
    assert s["skipped_exactly_one"] == 1
    # Only row 2 has the executed order at the tail of its level (position 3 of 3). That row is
    # the whole test of the "a replace kept priority" misreading, so it is pinned explicitly.
    assert s["executed_order_at_queue_tail"] == 1
    assert s["mean_queue_position"] == pytest.approx(4.0)
    assert s["distinct_symbols"] == 2
    assert s["top1_symbol_share"] == pytest.approx(2 / 3)


def test_trace_summary_is_none_when_there_is_no_trace():
    assert trace_summary([]) is None


def test_load_trace_tolerates_a_missing_file_and_a_bad_row(tmp_path):
    assert load_trace(tmp_path / "nope.csv") == []
    p = tmp_path / "t.csv"
    p.write_text("index,check,type,locate,queue_pos,level_count,next_match_gap_ns,"
                 "next_match_type\n"
                 "1,o2,E,7,2,4,0,E\n"
                 "oops,o2,E,7,2,4,0,E\n", encoding="utf-8")
    rows = load_trace(p)
    assert len(rows) == 1 and rows[0]["index"] == 1


# ----------------------------------------------------------------------------- the diagnosis

def test_diagnosis_summary_splits_the_residue_from_the_e3_mechanism():
    d = diagnosis_summary(diagnosis_doc(), trace_rows())
    assert d["total"] == 3
    assert d["same_ns_match"] == 2
    assert d["same_ns_share"] == pytest.approx(2 / 3)
    assert d["residue"] == 1
    # No skipped order was ever executed with a stated price, so the e1 test is undecidable.
    assert d["skipped_front_priced_later"] == 0
    assert d["trace"]["rows"] == 3


def test_diagnosis_summary_is_none_without_a_diagnosis_pass():
    assert diagnosis_summary(None, []) is None
    assert diagnosis_summary({"messages": 1}, []) is None


def test_a_priced_skipped_order_would_be_counted_as_e1_evidence():
    doc = diagnosis_doc()
    doc["unclassified_diagnosis"]["skipped_front_order"] = {
        "ranked_elsewhere_c": 2, "same_price_c": 1, "executed_e": 0, "deleted": 0,
        "replaced": 0, "still_resting": 0}
    assert diagnosis_summary(doc, [])["skipped_front_priced_later"] == 3


# -------------------------------------------------------------------------------------- O4

def test_o4_reports_both_joins_with_their_coverage_and_merges_neither():
    o4 = o4_summary(oracle_doc())
    assert o4["match_join"]["checked"] == 0
    assert o4["match_join"]["coverage"] == 0.0
    assert o4["sym_ts_join"]["checked"] == 4
    assert o4["sym_ts_join"]["coverage"] == pytest.approx(4 / 20)
    assert o4["match_join"]["q_without_c"] == 20


# -------------------------------------------------------------------------------------- O5

def test_o5_rows_cover_every_pre_registered_clause():
    names = [n for n, _, _ in o5_rows(oracle_doc())]
    assert len(names) == 6
    for needle in ("live ref", "after the 10:00:00 prefix", "reused", "remaining shares",
                   "sum of its orders", "day profile"):
        assert any(needle in n for n in names), needle


# --------------------------------------------------------------------------------- verdict

def test_verdict_says_zero_when_nothing_is_unclassified():
    doc = oracle_doc(classes={"o1": {"e1": 2, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0},
                              "o2": {"e1": 10, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0},
                              "o3": {"e1": 0, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0}})
    kind, sentence = verdict(check_rows(doc), None)
    assert kind == "zero"
    assert "outside the four pre-registered exception classes" in sentence


def test_verdict_reports_the_count_as_found_when_no_diagnosis_ran():
    kind, sentence = verdict(check_rows(oracle_doc()), None)
    assert kind == "unexplained"
    assert "no diagnosis pass" in sentence


def test_verdict_names_the_mechanism_when_the_diagnosis_explains_most_of_it():
    diag = diagnosis_summary(diagnosis_doc(), [])
    kind, sentence = verdict(check_rows(oracle_doc()), diag)
    assert kind == "explained-mechanism"
    assert "Most" in sentence and "multi-message match event" in sentence


def test_verdict_says_some_when_the_mechanism_covers_a_minority():
    doc = diagnosis_doc()
    doc["unclassified_diagnosis"]["next_match_gap_ns"] = {"same_ns": 1, "lt_1us": 0,
                                                         "lt_1ms": 2, "ge_1ms": 0, "none": 0}
    _, sentence = verdict(check_rows(oracle_doc()), diagnosis_summary(doc, []))
    assert sentence.startswith("3 of 12") and "Some" in sentence


# --------------------------------------------------------------------- the reproduction check

def test_reproduced_flags_a_base_only_pass_that_disagrees():
    doc = oracle_doc()
    diag = dict(diagnosis_doc())
    diag.update({k: doc[k] for k in ("messages", "coverage", "checks", "classes")})
    assert reproduced(doc, diag)["differ"] == []
    diag["checks"] = dict(doc["checks"], o2=11)
    assert "o2" in reproduced(doc, diag)["differ"]


def test_reproduced_is_none_without_a_second_pass():
    assert reproduced(oracle_doc(), None) is None


# ------------------------------------------------------------------------------- rendering

def _render(doc=None, diagnosis=None, trace=None):
    doc = doc or oracle_doc()
    diagnosis = diagnosis if diagnosis is not None else diagnosis_doc()
    trace = trace if trace is not None else trace_rows()
    diag = diagnosis_summary(diagnosis, trace)
    return render(doc, diagnosis, diag, o4_summary(doc), reproduced(doc, diagnosis),
                  "results/oracle_report.json")


def test_rendered_readout_carries_the_headline_numbers_and_the_labels():
    md = _render()
    assert "# Oracle readout" in md
    for needle in ("1,000", "500", "Nasdaq TotalView-ITCH 5.0 sample data",
                   "development numbers, not the headline", "PREREG.md",
                   "oracle/exceptions.md"):
        assert needle in md, needle
    # Every section the task names must be present.
    for heading in ("## 1.", "## 2.", "## 3.", "## 4.", "## 5.", "## 6.", "## 7."):
        assert heading in md, heading


def test_rendered_readout_names_no_symbol_or_locate():
    # PREREG.md publishing: counts and aggregates only. The trace carries locate codes; the
    # readout must reduce them to a concentration share and never print one.
    md = _render()
    assert "54321" not in md
    assert "11111" not in md
    assert "distinct symbols involved" in md


def test_rendered_readout_degrades_to_a_count_when_the_diagnosis_is_missing():
    md = _render(diagnosis={}, trace=[])
    assert "reported as a count only" in md
    assert "### 3.2" not in md


def test_rendered_readout_states_the_o4_match_join_is_empty():
    md = _render()
    assert "that join is empty" in md
    assert "0 of 0" in md


def test_report_json_round_trips(tmp_path):
    # The markdown is the readout; the JSON beside it must carry the same numbers for the results page.
    doc = oracle_doc()
    diag = diagnosis_summary(diagnosis_doc(), trace_rows())
    payload = {"unexplained": unexplained(check_rows(doc)), "unclassified_diagnosis": diag}
    again = json.loads(json.dumps(payload))
    assert again["unexplained"]["unclassified"] == 3
    assert again["unclassified_diagnosis"]["residue"] == 1


# ======================================================================================
# The follow-up pass (post-hoc). Every branch boundary in rules
# 5.1 and 5.2 is pinned here, because the rules were fixed BEFORE the follow-up runs and
# a later session must not be able to move a threshold without changing a test.
# ======================================================================================

OPEN_NS = 34_200_000_000_000           # 09:30:00 ET in the feed's own clock
MIN_NS = 60_000_000_000


def fixpass_doc(gate="market", open5_unclassified=10, **over):
    """A full-day follow-up oracle JSON, shaped like results/oracle_fixpass_market.json.

    The registered counts carry rule 5.1's literal sanity values so the reproduction check
    passes by default; a test that wants a failure moves one of them.
    """
    gated = [100] * 5 + [200] * 25 + [1000] * 360
    uncl = [open5_unclassified] * 5 + [1] * 25 + [36] + [0] * 359
    e3 = [20] * 5 + [2] * 25 + [10] + [0] * 359
    doc = {
        "gate": gate,
        "seconds": 608.001,
        "messages": 282229684,
        "symbol_cross_fallback_locates": 0,
        "coverage": {"checked_exec": 7633563, "checked_cross": 1, "continuous_messages": 2,
                     "level_audits": 3, "o4_q_messages": 20, "o4_checked": 0,
                     "o4_ts_checked": 4},
        "checks": {"o1": 18, "o2": 115371, "o3": 1,
                   "o5_unknown_ref": 0, "o5_unknown_ref_after_prefix": 0, "o5_ref_reuse": 0,
                   "o5_over_cancel": 0, "o5_level_mismatch": 0},
        "classes": {"o1": {"e1": 17, "e2": 0, "e3": 0, "e4": 1, "unclassified": 0},
                    "o2": {"e1": 110163, "e2": 0, "e3": 3416, "e4": 0, "unclassified": 1792},
                    "o3": {"e1": 1, "e2": 0, "e3": 0, "e4": 0, "unclassified": 0}},
        "post_hoc": {"open_second": {"o1": 0, "o2": 0, "o3": 0},
                     "open_cross": {"o1": 0, "o2": 52, "o3": 0}},
        # The three arrays plus outside_gated_exec must reconcile against coverage.checked_exec
        # (the follow-up pass's own integrity rule), so the fixture's filler makes them add up.
        "by_minute": {"bins": 390, "bin_0_starts_et": "09:30:00",
                      "outside_gated_exec": 7633563 - (500 + 5000 + 360000),
                      "gated_exec": gated, "o2_unclassified": uncl, "o2_e3": e3},
        "post_hoc_fixpass": {
            "o2_e_only": {"checked": 1000, "violations": 50, "rate": 0.05,
                          "classes": {"e1": 0, "e2": 0, "e3": 20, "e4": 0,
                                      "unclassified": 30}},
            "uborn": {"checked_exec": 50, "checked_exec_denom": 1000,
                      "unclassified_exec": 10, "unclassified_exec_denom": 100,
                      "skipped_front": 5, "skipped_front_denom": 50,
                      "base_rate": 0.05, "unclassified_rate": 0.10,
                      "skipped_front_rate": 0.10},
        },
    }
    doc.update(over)
    return doc


def fixpass_trace():
    """Five traced violations, one per interesting minute window, with ts in the feed's clock."""
    def row(i, ts, gap):
        return {"index": i, "ts": ts, "check": "o2", "type": "E", "locate": 7, "queue_pos": 2,
                "level_count": 4, "gap_ns": gap, "next_type": "E"}
    return [
        row(1, OPEN_NS + 30 * 10 ** 9, 0),          # bin 0, e3's mechanism
        row(2, OPEN_NS + 4 * MIN_NS, 500),          # bin 4, residue
        row(3, OPEN_NS + 10 * MIN_NS, 0),           # bin 10, e3's mechanism
        row(4, OPEN_NS + 45 * MIN_NS, 2000000),     # bin 45, after 10:00, residue
        row(5, OPEN_NS - 1, 0),                     # before the open: no bin at all
    ]


# -------------------------------------------------------------- 5.1: the gate branch (G)

@pytest.mark.parametrize("g,want", [
    (0.0, "gating_artefact"),
    (0.19999, "gating_artefact"),
    # Exactly on a boundary, the branch that claims less wins (section 5 preamble), so 0.20
    # is "partly the gate", not "gating artefact".
    (0.20, "partly_the_gate"),
    (0.5, "partly_the_gate"),
    (0.79999, "partly_the_gate"),
    (0.80, "not_the_gate"),
    (1.0, "not_the_gate"),
    (2.0, "not_the_gate"),
    (None, "undefined"),
])
def test_gate_branch_pins_both_boundaries_of_rule_5_1(g, want):
    assert gate_branch(g) == want


# ------------------------------------------------------------- 5.2: the U-born branch (K)

@pytest.mark.parametrize("k,want", [
    (0.0, "consistent"),
    (1.49999, "consistent"),
    # 1.5 claims nothing either way, which is less than "consistent with the engine's reading".
    (1.5, "as_found"),
    (2.0, "as_found"),
    (2.99999, "as_found"),
    # 3 needs a decision made by hand by the rule's own words, and is also the claim-less action.
    (3.0, "needs_decision"),
    (10.0, "needs_decision"),
    (None, "undefined"),
])
def test_uborn_branch_pins_both_boundaries_of_rule_5_2(k, want):
    assert uborn_branch(k) == want


# ---------------------------------------------------- 5.1 sanity: the reproduction check

def test_repro_ok_against_the_frozen_sanity_values():
    fp = fixpass_doc()
    assert repro_differences(fp) == []
    assert repro_ok(fp, None) is True
    # And against the registered run itself, which must carry the same values.
    assert repro_ok(fp, fixpass_doc(gate="symbol_cross")) is True


def test_repro_ok_lists_rule_5_1s_own_counts():
    # The rule names O1 18 (17 e1, 1 e4), O2 115,371 (110,163 e1, 3,416 e3, 1,792 unclassified),
    # O3 1, O5 all 0 and 7,633,563 checked executions. All of them, and nothing invented.
    assert REGISTERED_SANITY["checks.o1"] == 18
    assert REGISTERED_SANITY["classes.o1.e1"] == 17
    assert REGISTERED_SANITY["classes.o1.e4"] == 1
    assert REGISTERED_SANITY["checks.o2"] == 115371
    assert REGISTERED_SANITY["classes.o2.e1"] == 110163
    assert REGISTERED_SANITY["classes.o2.e3"] == 3416
    assert REGISTERED_SANITY["classes.o2.unclassified"] == 1792
    assert REGISTERED_SANITY["checks.o3"] == 1
    assert REGISTERED_SANITY["coverage.checked_exec"] == 7633563
    for clause in ("o5_unknown_ref", "o5_ref_reuse", "o5_over_cancel", "o5_level_mismatch"):
        assert REGISTERED_SANITY["checks." + clause] == 0


@pytest.mark.parametrize("path,value", [
    ("checks.o2", 115372),
    ("classes.o2.unclassified", 1791),
    ("coverage.checked_exec", 7633562),
    ("checks.o5_over_cancel", 1),
])
def test_repro_ok_is_false_when_any_registered_count_moved(path, value):
    fp = fixpass_doc()
    head, _, leaf = path.rpartition(".")
    node = fp
    for part in head.split("."):
        node = node[part]
    node[leaf] = value
    assert path in repro_differences(fp)
    assert repro_ok(fp, None) is False


# --------------------------------------------------------- 5.1: the per-minute histogram

@pytest.mark.parametrize("ts,want", [
    (OPEN_NS - 1, None),
    (OPEN_NS, 0),
    (OPEN_NS + MIN_NS - 1, 0),
    (OPEN_NS + MIN_NS, 1),
    (OPEN_NS + 29 * MIN_NS, 29),
    (OPEN_NS + 30 * MIN_NS, 30),
    (OPEN_NS + 389 * MIN_NS, 389),
    (OPEN_NS + 390 * MIN_NS, None),
])
def test_minute_bin_matches_oracle_hpps_own_binning(ts, want):
    # Must agree exactly with minute_bin() in include/lob/oracle.hpp, or the histogram the app
    # wrote and the windows this module cuts out of it would be about different minutes.
    assert minute_bin(ts) == want


def test_minute_windows_cuts_the_three_windows_the_readout_quotes():
    w = minute_windows(fixpass_doc()["by_minute"])
    assert w["open5"] == {"bins": "09:30-09:35", "gated_exec": 500, "unclassified": 50, "e3": 100}
    assert w["mid"]["gated_exec"] == 5000 and w["mid"]["unclassified"] == 25
    assert w["after_10"]["gated_exec"] == 360000 and w["after_10"]["unclassified"] == 36
    assert w["before_10"]["unclassified"] == 75
    assert w["total"]["unclassified"] == 111
    assert w["share_unclassified_before_10"] == pytest.approx(75 / 111)


def test_open_rate_ratio_replaces_the_reviews_95x_with_a_computed_number():
    # (50 / 500) / (36 / 360,000) = 0.1 / 0.0001 = 1,000.
    assert open_rate_ratio(fixpass_doc()["by_minute"]) == pytest.approx(1000.0)


def test_open_rate_ratio_is_none_when_the_late_rate_is_zero():
    bm = fixpass_doc()["by_minute"]
    bm["o2_unclassified"] = [10] * 5 + [0] * 385
    assert open_rate_ratio(bm) is None
    empty = {"gated_exec": [0] * 390, "o2_unclassified": [0] * 390, "o2_e3": [0] * 390}
    assert open_rate_ratio(empty) is None


# ------------------------------------------------- 5.1: the 947/845 split, by minute

def test_split_by_minute_separates_e3s_mechanism_from_the_residue():
    s = split_by_minute(fixpass_trace())
    assert s["rows"] == 5
    assert s["same_ns"]["total"] == 3 and s["residue"]["total"] == 2
    assert s["same_ns"]["open5"] == 1 and s["same_ns"]["mid"] == 1
    assert s["same_ns"]["after_10"] == 0 and s["same_ns"]["unbinned"] == 1
    assert s["residue"]["open5"] == 1 and s["residue"]["after_10"] == 1
    assert s["residue"]["before_10"] == 1
    assert s["by_minute"][0] == {"same_ns": 1, "residue": 0}
    assert s["by_minute"][45] == {"same_ns": 0, "residue": 1}


def test_split_by_minute_is_none_without_a_trace():
    assert split_by_minute([]) is None


def test_split_by_minute_counts_a_trace_with_no_ts_column_as_unbinned():
    rows = [dict(r, ts=-1) for r in fixpass_trace()]
    s = split_by_minute(rows)
    assert s["same_ns"]["unbinned"] == 3 and s["residue"]["unbinned"] == 2
    assert s["by_minute"] == {}


def test_load_trace_reads_the_ts_column_t21_added(tmp_path):
    p = tmp_path / "t.csv"
    p.write_text("index,ts,check,type,locate,queue_pos,level_count,next_match_gap_ns,"
                 "next_match_type\n"
                 f"1,{OPEN_NS},o2,E,7,2,4,0,E\n", encoding="utf-8")
    assert load_trace(p)[0]["ts"] == OPEN_NS


# ---------------------------------------------------------------- the follow-up summary

def _fixpass(market=None, symcross=None, trace=None):
    return fixpass_summary(market or fixpass_doc(),
                           symcross if symcross is not None
                           else fixpass_doc(gate="symbol_cross", open5_unclassified=5),
                           fixpass_trace() if trace is None else trace,
                           None)


def test_fixpass_summary_computes_g_and_its_branch():
    fp = _fixpass()
    # 25 unclassified in the first five minutes under the symbol-cross gate, 50 under the
    # market gate: G = 0.5, the middle branch.
    assert fp["c1"]["u5_market"] == 50
    assert fp["c1"]["u5_symcross"] == 25
    assert fp["c1"]["g"] == pytest.approx(0.5)
    assert fp["c1"]["gate_branch"] == "partly_the_gate"
    assert fp["c1"]["open_rate_ratio"] == pytest.approx(1000.0)


def test_fixpass_summary_keeps_the_old_open_counter_beside_the_new_one():
    fp = _fixpass()
    assert fp["c1"]["open_second_o2"] == 0
    assert fp["c1"]["open_cross_o2"] == 52
    assert "by construction" in fp["c1"]["open_second_label"]


def test_fixpass_summary_carries_m2_and_m5():
    fp = _fixpass()
    assert fp["m2"]["violations"] == 50 and fp["m2"]["checked"] == 1000
    assert fp["m2"]["rate"] == pytest.approx(0.05)
    assert fp["m2"]["e1"] == 0
    assert fp["m5"]["b"] == pytest.approx(0.05) and fp["m5"]["v"] == pytest.approx(0.10)
    assert fp["m5"]["k"] == pytest.approx(2.0)
    assert fp["m5"]["uborn_branch"] == "as_found"
    assert fp["m5"]["skipped_front_share"] == pytest.approx(0.10)


def test_fixpass_summary_takes_the_wall_time_from_the_runs_own_timing():
    fp = _fixpass()
    assert fp["pass_seconds"] == pytest.approx(608.001)
    assert fp["pass_minutes"] == pytest.approx(608.001 / 60.0)
    assert fp["pass_seconds_source"] == "results run JSON"


def test_fixpass_summary_never_estimates_a_missing_wall_time():
    # The wall time is quoted or it is absent. An estimate is not allowed.
    m = fixpass_doc()
    del m["seconds"]
    fp = _fixpass(market=m)
    assert fp["pass_seconds"] is None and fp["pass_minutes"] is None


def test_fixpass_summary_reconciles_the_histogram_against_checked_exec():
    fp = _fixpass()
    assert fp["c1"]["histogram_reconciles_market"] is True
    bad = fixpass_doc()
    bad["by_minute"]["outside_gated_exec"] = 7
    assert _fixpass(market=bad)["c1"]["histogram_reconciles_market"] is False


# ----------------------------------------------------- when the rules say needs_decision

def test_nothing_blocks_the_prose_when_every_rule_is_satisfied():
    assert fixpass_blocked(_fixpass()) == []


def test_a_broken_reproduction_blocks_the_prose():
    bad = fixpass_doc()
    bad["checks"]["o2"] = 115372
    reasons = fixpass_blocked(_fixpass(market=bad))
    assert any("reproduc" in r for r in reasons)


def test_a_post_10_00_disagreement_over_one_percent_blocks_the_prose():
    sc = fixpass_doc(gate="symbol_cross", open5_unclassified=5)
    sc["by_minute"]["o2_unclassified"][30] = 40      # 40 vs 36 is 11 %, over the 1 % rule
    reasons = fixpass_blocked(_fixpass(symcross=sc))
    assert any("10:00" in r for r in reasons)


def test_a_post_10_00_disagreement_inside_one_percent_does_not_block():
    sc = fixpass_doc(gate="symbol_cross", open5_unclassified=5)
    sc["by_minute"]["o2_unclassified"][30] = 36
    assert fixpass_blocked(_fixpass(symcross=sc)) == []


def test_k_at_or_above_three_blocks_the_prose():
    m = fixpass_doc()
    # K = 0.2 / 0.05 = 4, over the ceiling. The boundary itself (K = 3 exactly) is pinned in
    # test_uborn_branch_pins_both_boundaries_of_rule_5_2; binary floats cannot represent it as a
    # quotient of these two rates.
    m["post_hoc_fixpass"]["uborn"]["unclassified_rate"] = 0.2
    reasons = fixpass_blocked(_fixpass(market=m))
    assert any("K" in r for r in reasons)


# ------------------------------------------------------------------- the rendered prose

def _render_fixpass(**kw):
    doc = oracle_doc()
    # A C-base-only pass that agrees with the full run, which is what the registered oracle pass measured, so the
    # determinism wording in section 5 is the branch under test.
    diagnosis = dict(diagnosis_doc())
    diagnosis.update({k: doc[k] for k in ("messages", "coverage", "checks", "classes")})
    diag = diagnosis_summary(diagnosis, trace_rows())
    return render(doc, diagnosis, diag, o4_summary(doc), reproduced(doc, diagnosis),
                  "results/oracle_report.json", fixpass=_fixpass(**kw))


def test_section_8_is_written_only_when_the_follow_up_pass_ran():
    assert "## 8. Follow-up pass (post-hoc, 2026-12)" in _render_fixpass()
    assert "## 8." not in _render()


def test_section_8_carries_every_number_rule_5_1_and_5_2_name():
    md = _render_fixpass()
    for needle in ("G = 0.500", "times the post-10:00 rate", "09:30-09:35",
                   "anchored to a pre-market event, so 0 by construction",
                   "K = 2.00", "e3's mechanism", "POST-HOC"):
        assert needle in md, needle


def test_the_whole_readout_is_free_of_the_banned_phrases():
    # the banned-phrase list, plus rule 5.1's "in every branch" clause.
    md = _render_fixpass().lower()
    for phrase in BANNED_PHRASES:
        assert phrase.lower() not in md, phrase
    assert "feed cannot decide" not in md
    assert "undecidable" not in md


def test_o6_is_stated_as_state_equivalence_and_not_as_correctness():
    # M1: O6 shows the layouts agree with each other. The correctness evidence is O5 + O1/O3.
    md = _render_fixpass()
    assert "state-equivalent" in md
    assert "O5" in md and "O1/O3" in md


def test_the_base_only_pass_is_described_as_a_determinism_check():
    md = _render_fixpass()
    assert "determinism" in md


def test_the_not_the_gate_branch_names_the_next_test_and_stops_claiming_zero_misreadings():
    # G = 1.0: the per-symbol gate leaves the open residue exactly where it was. Rule 5.1 then
    # requires the next test to be named, and section 3.4 may no longer read "0 misreadings"
    # as if every candidate had been tested.
    md = _render_fixpass(symcross=fixpass_doc(gate="symbol_cross"))
    assert "G = 1.000" in md
    assert "pre-open carry-over priority rule" in md
    assert "| a misreading of the spec | 0 of those tested |" in md


def test_the_gating_artefact_branch_says_the_gate_explains_it():
    md = _render_fixpass(symcross=fixpass_doc(gate="symbol_cross", open5_unclassified=1))
    assert "G = 0.100" in md
    assert "artefact of the registered market-wide gate" in md
    assert "pre-open carry-over priority rule" not in md
