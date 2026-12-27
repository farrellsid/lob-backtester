"""Unit tests for the pure helpers in the analysis modules.

    python3 -m pytest -q analysis

The reporting code reads real files, but every judgement it makes (how a ticker is matched, how a
MIDAS volume becomes a share count, what counts as an exact match, where a rate steps up) is a
pure function, and those are what is pinned here. A mistake in any of them would quietly change a
published number.
"""
import pandas as pd
import pytest

from analysis import common, midas, strip


# ---------------------------------------------------------------- common

def test_et_clock():
    assert common.et_clock(0) == "00:00:00"
    assert common.et_clock(15 * 3600 + 50 * 60) == "15:50:00"
    assert common.et_clock(62999) == "17:29:59"


def test_pct_and_signed_pct():
    assert common.pct(0.5) == "50.00 %"
    assert common.pct(None) == "-"
    assert common.signed_pct(-0.107005) == "-10.70 %"
    assert common.signed_pct(0.037222) == "+3.72 %"


def test_md_table_shape():
    t = common.md_table(["a", "b"], [["1", "2"]]).splitlines()
    assert t[0] == "| a | b |" and t[1] == "|---|---|" and t[2] == "| 1 | 2 |"


# ---------------------------------------------------------------- midas join keys

@pytest.mark.parametrize("raw,want", [
    ("20190730", "20190730"), ("2019-07-30", "20190730"), (" 2019/07/30 ", "20190730"),
])
def test_normalise_date(raw, want):
    assert midas.normalise_date(raw) == want


def test_normalise_ticker_trims_and_uppercases_only():
    assert midas.normalise_ticker("  aapl ") == "AAPL"
    # A share class keeps its separator: deciding that 'BRK B' is 'BRK.B' is a judgement the
    # reconciliation reports instead of making.
    assert midas.normalise_ticker("brk b") == "BRK B"


def test_loose_ticker_is_diagnostic_only():
    assert midas.loose_ticker("BRK B") == midas.loose_ticker("brk.b") == "BRKB"


# ---------------------------------------------------------------- midas volumes

def test_volume_to_shares_multiplies_back_exactly():
    # MIDAS writes thousands of shares with three decimals: 55381.079 is 55,381,079 shares.
    assert midas.volume_to_shares("55381.079") == 55381079
    assert midas.volume_to_shares("0.001") == 1
    assert midas.volume_to_shares("0") == 0


def test_volume_to_shares_rounds_half_up_and_survives_junk():
    assert midas.volume_to_shares("1.0005") == 1001   # 1000.5 shares -> 1001
    assert midas.volume_to_shares("") is None
    assert midas.volume_to_shares("n/a") is None


# ---------------------------------------------------------------- midas metrics

def test_exact_share_and_rel_diff():
    ours = pd.Series([10, 20, 30])
    theirs = pd.Series([10, 21, 30])
    assert midas.exact_share(ours, theirs) == pytest.approx(2 / 3)
    assert midas.total_rel_diff(ours, theirs) == pytest.approx((60 - 61) / 61)


def test_exact_share_empty_is_none_not_one():
    assert midas.exact_share(pd.Series([], dtype="int64"), pd.Series([], dtype="int64")) is None
    assert midas.total_rel_diff(pd.Series([1]), pd.Series([0])) is None


def test_within_share_treats_zero_zero_as_a_match():
    ours = pd.Series([100, 0, 50])
    theirs = pd.Series([101, 0, 60])
    assert midas.within_share(ours, theirs, 0.01) == pytest.approx(2 / 3)
    assert midas.within_share(pd.Series([1]), pd.Series([0]), 0.01) == 0.0


def test_find_col_prefers_exact_match_over_prefix():
    cols = ["Trades", "TradesForHidden", "TradeVol('000)", "TradeVolForHidden('000)"]
    assert midas.find_col(cols, "Trades") == "Trades"
    assert midas.find_col(cols, "TradeVol") == "TradeVol('000)"
    with pytest.raises(KeyError):
        midas.find_col(cols, "Cancels")


def test_straddle_and_implied_fraction():
    lo = {"rel_diff": -0.1, "sum_ours": 90, "sum_midas": 100}
    hi = {"rel_diff": +0.2, "sum_ours": 120, "sum_midas": 100}
    assert midas.straddle(lo, hi)
    # MIDAS counts 10 of the 30 messages the wide reading adds.
    assert midas.implied_fraction(lo, hi) == pytest.approx(1 / 3)
    assert not midas.straddle(lo, {"rel_diff": -0.05, "sum_ours": 95, "sum_midas": 100})


def test_every_prereg_mapping_has_a_distinct_name():
    keys = [(f, k) for f, k, *_ in midas.MAPPINGS]
    assert len(keys) == len(set(keys))
    # PREREG.md enumerates these fields; a silent rename would orphan a logged metric name.
    assert {f for f, *_ in midas.MAPPINGS} == {
        "cancels", "trades", "littrades", "hidden", "oddlots", "ordervol", "tradevol"}


# ---------------------------------------------------------------- strip

def test_msg_columns_picks_only_message_counts():
    cols = ["second", "ts_ns", "msgs_A", "msgs_D", "exec_shares_ECP"]
    assert strip.msg_columns(cols) == ["msgs_A", "msgs_D"]


def test_window_mask_is_half_open():
    sec = pd.Series([99, 100, 101, 199, 200])
    assert list(strip.window_mask(sec, 100, 200)) == [False, True, True, True, False]


def test_rate_ratio():
    sec = pd.Series(range(0, 10))
    tot = pd.Series([1, 1, 1, 1, 1, 4, 4, 4, 4, 4])
    assert strip.rate_ratio(tot, sec, (5, 10), (0, 5)) == pytest.approx(4.0)
    # A silent reference window gives no ratio rather than an infinity someone could quote.
    assert strip.rate_ratio(pd.Series([0] * 10), sec, (5, 10), (0, 5)) is None


def test_biggest_step_finds_the_restart():
    sec = pd.Series(range(0, 60))
    tot = pd.Series([1] * 30 + [50] * 30)
    found = strip.biggest_step(tot, sec, (10, 50), half=10)
    assert found is not None
    second, ratio, before, after = found
    assert second == 30
    assert before == pytest.approx(1.0) and after == pytest.approx(50.0)
    assert ratio == pytest.approx(50.0)


def test_biggest_step_floors_a_silent_before_window():
    sec = pd.Series(range(0, 60))
    tot = pd.Series([0] * 30 + [5] * 30)
    _, ratio, before, _ = strip.biggest_step(tot, sec, (10, 50), half=10)
    assert before == 0.0
    assert ratio == pytest.approx(50.0)  # 5 / max(0, 0.1)


def test_earnings_claim_is_gated_on_a_repo_source():
    # The task allows the page to say Apple's results landed after the close only if that can be
    # cited from data in this repo. Nothing here records it, so the gate must stay shut.
    assert strip.earnings_citation() is None
    md = strip.render_md([_fake_summary("AAPL"), _fake_summary("AMD")], None)
    assert "after the close" in md
    assert "makes no claim" in md
    # The page names tickers, never a company or an event it cannot cite.
    for forbidden in ("apple", "advanced micro", "earnings release", "reported results"):
        assert forbidden not in md.lower()


def _fake_summary(sym: str) -> dict:
    return {
        "symbol": sym, "window": "15:50:00-17:30:00 ET", "buckets": 6000,
        "messages_total": 1000, "messages_per_type": {"A": 500, "D": 500},
        "exec_shares_ECP_total": 10, "peak_msgs_per_s": 100, "peak_at": "16:00:01",
        "peak_second_by_type": {"D": 100}, "peak_dominant_type": "D",
        "peak_minute_msgs_per_s": 10.0, "mean_msgs_per_s_1550_1555": 2.0,
        "mean_msgs_per_s_1630_1635": 1.0, "rate_ratio_1630_vs_1550": 0.5,
        "post_close_step_at": "16:30:00", "post_close_step_second": 16 * 3600 + 30 * 60,
        "post_close_step_ratio": 10.0, "post_close_step_mean_before": 1.0,
        "post_close_step_mean_after": 10.0,
        "messages_before_close": 400, "messages_after_close": 600,
        "exec_shares_after_close": 5,
    }
