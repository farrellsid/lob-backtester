"""Unit tests for the page builder and, mostly, for its publishing gate.

    python3 -m pytest -q analysis

`analysis.page check` is the only thing standing between a mistake and a published price,
so every way it is meant to fail is pinned here: an undeclared field, a banned token in a key, a
price field in hand-written HTML, a simulated-book region that lost its label, a file copied out of
the private replay folder (by name and by content), and each of the three strings the page may
never lose. The last test runs the gate against the repository's real `docs/`, so a later edit to
the page cannot quietly break it.
"""
import json
import re
import shutil
from pathlib import Path

import pytest

from analysis import page


# ---------------------------------------------------------------- formatting helper

def test_json_text_inlines_numeric_lists_but_not_object_lists():
    out = page.json_text({"series": [1, 2, 3], "rows": [{"a": 1}]})
    assert '"series": [1, 2, 3]' in out
    assert '"rows": [\n' in out


def test_json_text_round_trips():
    obj = {"a": [1.5, 2], "b": {"c": [], "d": {}}, "e": True, "f": None, "g": "x"}
    assert json.loads(page.json_text(obj)) == obj


# ---------------------------------------------------------------- key gates

@pytest.mark.parametrize("key,tokens", [
    ("midas_column", ["midas", "column"]),
    ("o4_q_messages", ["o4", "q", "messages"]),
    ("loNs", ["lo", "ns"]),
    ("peak_msgs_per_s", ["peak", "msgs", "per", "s"]),
])
def test_key_tokens(key, tokens):
    assert page.key_tokens(key) == tokens


@pytest.mark.parametrize("key", ["price", "best_bid", "askPrice", "book_levels", "mid", "frames"])
def test_banned_in_key_catches_a_price_or_book_field(key):
    assert page.banned_in_key(key) is not None


@pytest.mark.parametrize("key", [
    # Near misses that are counts, not prices. 'midas' must not read as 'mid'.
    "midas_tickers", "messages_total", "exec_shares_total", "overflow_ops", "p50_ns", "audits",
])
def test_banned_in_key_lets_counts_through(key):
    assert page.banned_in_key(key) is None


def test_scan_data_keys_rejects_undeclared_and_banned():
    bad = page.scan_data_keys("meta", {"day": "2019-07-30", "invented": 1})
    assert len(bad) == 1 and "invented" in bad[0]
    worse = page.scan_data_keys("meta", {"price": 20803})
    assert len(worse) == 1 and "banned token" in worse[0]


def test_scan_data_keys_allows_itch_message_types_as_keys():
    assert page.scan_data_keys("strip", {"per_type": {"A": 1, "D": 2}}) == []


# ---------------------------------------------------------------- text gates

def test_banned_field_hits_sees_fields_not_prose():
    assert page.banned_field_hits("the engine keeps std::map price levels per symbol") == []
    assert page.banned_field_hits('{"price": 20803}') == ["price"]
    assert page.banned_field_hits("<div data-bid='1'>") == ["bid"]


def test_strip_simulated_splits_the_region():
    text = f"outer price: 1 {page.SIM_START} inner px: 2 {page.SIM_END} tail"
    outside, region = page.strip_simulated(text)
    assert "inner" not in outside and "tail" in outside
    assert "inner" in region


# ---------------------------------------------------------------- the gate end to end

CLEAN_META = {
    "day": "2019-07-30", "attribution": page.ATTRIBUTION, "nasdaq_status": "pending",
    "nasdaq_line": page.NASDAQ_LINE["pending"], "machine_label": page.LAPTOP_LABEL,
    "timing_source": "wsl2", "wsl2_numbers_shown": True,
}
CLEAN_HTML = f"""<!DOCTYPE html><html><body>
<p>{page.ATTRIBUTION}</p>
<p>U.S. Securities and Exchange Commission, see sec.gov for the MIDAS file.</p>
<p>{page.NASDAQ_LINE["pending"]}.</p>
<p>{page.LAPTOP_LABEL}</p>
<!-- {page.SIM_START}: this ladder is {page.SIM_LABEL} -->
<script>const rung = {{px: 100.0}};</script>
<!-- {page.SIM_END} -->
</body></html>"""


def make_docs(tmp_path: Path, html: str = CLEAN_HTML, meta: dict | None = None,
              extra: dict | None = None) -> Path:
    docs = tmp_path / "docs"
    (docs / "data").mkdir(parents=True)
    (docs / "index.html").write_text(html, encoding="utf-8")
    data = {"meta": dict(CLEAN_META if meta is None else meta)}
    data.update(extra or {})
    for name, obj in data.items():
        (docs / "data" / f"{name}.json").write_text(page.json_text(obj), encoding="utf-8")
    (docs / "data" / "page-data.js").write_text(
        page.JS_PREFIX + page.json_text(data) + ";\n", encoding="utf-8")
    return docs


def test_a_clean_page_passes(tmp_path):
    assert page.check(make_docs(tmp_path), tmp_path / "nothing") == []


def test_a_price_field_in_the_data_fails(tmp_path):
    docs = make_docs(tmp_path, extra={"strip": {"symbols": [{"symbol": "AAPL", "price": 20803}]}})
    problems = page.check(docs, tmp_path / "nothing")
    assert any("banned token 'price'" in p for p in problems)


def test_a_book_level_in_the_data_fails(tmp_path):
    docs = make_docs(tmp_path, extra={"strip": {"levels": [{"symbol": "AAPL", "count": 3}]}})
    assert any("banned token 'levels'" in p for p in page.check(docs, tmp_path / "nothing"))


def test_a_price_field_in_the_html_outside_the_simulated_region_fails(tmp_path):
    docs = make_docs(tmp_path, html=CLEAN_HTML.replace(
        "<body>", '<body><script>const best = {price: 20803};</script>'))
    assert any("price/book field" in p for p in page.check(docs, tmp_path / "nothing"))


def test_the_simulated_region_must_keep_its_label(tmp_path):
    docs = make_docs(tmp_path, html=CLEAN_HTML.replace(f"this ladder is {page.SIM_LABEL}", "a toy"))
    problems = page.check(docs, tmp_path / "nothing")
    assert any("must carry the label" in p for p in problems)


def test_unbalanced_simulated_markers_fail(tmp_path):
    docs = make_docs(tmp_path, html=CLEAN_HTML.replace(f"<!-- {page.SIM_END} -->", ""))
    assert any("unbalanced" in p for p in page.check(docs, tmp_path / "nothing"))


def test_a_file_from_the_private_replay_fails_by_name(tmp_path):
    docs = make_docs(tmp_path)
    private = tmp_path / "private"
    private.mkdir()
    (private / "replay.html").write_text("the private viewer", encoding="utf-8")
    (docs / "replay.html").write_text("something else entirely", encoding="utf-8")
    assert any("shares its name" in p for p in page.check(docs, private))


def test_a_file_from_the_private_replay_fails_by_content(tmp_path):
    docs = make_docs(tmp_path)
    private = tmp_path / "private"
    private.mkdir()
    (private / "aapl_frames.json").write_text('{"count": 1}', encoding="utf-8")
    (docs / "data" / "renamed.json").write_text('{"count": 1}', encoding="utf-8")
    assert any("byte-identical" in p for p in page.check(docs, private))


def test_naming_the_private_folder_fails(tmp_path):
    docs = make_docs(tmp_path, html=CLEAN_HTML.replace(
        "</body>", "<p>the replay is under data/processed/private</p></body>"))
    assert any("refers to the private replay" in p for p in page.check(docs, tmp_path / "nothing"))


@pytest.mark.parametrize("drop,needle", [
    (page.ATTRIBUTION, "missing the attribution"),
    (page.NASDAQ_LINE["pending"], "missing the Nasdaq permission line"),
    (page.LAPTOP_LABEL, "must carry"),
    (page.SIM_LABEL, "must be labelled"),
])
def test_the_required_strings_are_required(tmp_path, drop, needle):
    docs = make_docs(tmp_path, html=CLEAN_HTML.replace(drop, "(removed)"))
    assert any(needle in p for p in page.check(docs, tmp_path / "nothing"))


def test_a_required_sentence_may_be_hard_wrapped_in_the_html(tmp_path):
    # The Nasdaq line is now a sentence, not a label, so the HTML wraps it. The gate is about what
    # the page says with JavaScript off, not about where its source breaks lines.
    wrapped = page.NASDAQ_LINE["pending"].replace(" ", "\n    ", 1)
    docs = make_docs(tmp_path, html=CLEAN_HTML.replace(page.NASDAQ_LINE["pending"], wrapped))
    assert page.check(docs, tmp_path / "nothing") == []


def test_the_sec_citation_is_required(tmp_path):
    docs = make_docs(tmp_path, html=CLEAN_HTML.replace("sec.gov", "somewhere"))
    assert any("SEC MIDAS citation" in p for p in page.check(docs, tmp_path / "nothing"))


def test_the_laptop_label_is_not_required_once_the_numbers_are_not_the_laptop_s(tmp_path):
    meta = dict(CLEAN_META, wsl2_numbers_shown=False, timing_source="narval",
                machine_label="Narval HPC node, exclusive allocation: the headline numbers")
    docs = make_docs(tmp_path, html=CLEAN_HTML.replace(page.LAPTOP_LABEL, "(removed)"), meta=meta)
    assert page.check(docs, tmp_path / "nothing") == []


def test_a_missing_loader_fails_because_the_page_could_not_load_offline(tmp_path):
    docs = make_docs(tmp_path)
    (docs / "data" / "page-data.js").unlink()
    assert any("page-data.js is missing" in p for p in page.check(docs, tmp_path / "nothing"))


def test_a_missing_index_fails_on_its_own(tmp_path):
    docs = make_docs(tmp_path)
    (docs / "index.html").unlink()
    assert page.check(docs, tmp_path / "nothing") == [f"{docs / 'index.html'} is missing"]


def test_the_nasdaq_line_follows_the_declared_status(tmp_path):
    # A page built with --nasdaq-status granted must say so; the pending wording no longer passes.
    meta = dict(CLEAN_META, nasdaq_status="granted", nasdaq_line=page.NASDAQ_LINE["granted"])
    docs = make_docs(tmp_path, meta=meta)
    assert any(page.NASDAQ_LINE["granted"] in p for p in page.check(docs, tmp_path / "nothing"))


# ---------------------------------------------------------------- build arithmetic

def test_read_strip_csv_sums_the_message_type_columns(tmp_path):
    csv_path = tmp_path / "strip_X.csv"
    csv_path.write_text(
        "second,ts_ns,msgs_A,msgs_D,exec_shares_ECP\n"
        "0,57000000000000,25,5,900\n"
        "1,57001000000000,10,1,0\n", encoding="utf-8")
    start, msgs = page.read_strip_csv(csv_path)
    assert start == 57000 and msgs == [30, 11]  # exec_shares is a volume column, not a message


def test_histograms_sum_bucket_counts_across_rounds(tmp_path):
    for r in (0, 1):
        (tmp_path / f"r0{r}_latency_fast.json").write_text(json.dumps({"latency": {
            "stride": 256, "samples": 10, "ns": {"p90": 700.0, "p999": 4000.0},
            "histogram_ns": {"buckets_per_octave": 4, "rows": [
                {"lo_ns": 64, "count": 1 + r}, {"lo_ns": 76.1092553602, "count": 4}]},
        }}), encoding="utf-8")
    hists, source = page.histograms(str(tmp_path))
    h = hists["fast"]
    assert h["rounds"] == 2 and h["samples"] == 20
    assert h["histogram"] == {"lo_ns": [64.0, 76.109255], "count": [3, 8]}
    assert h["p90_ns"] == 700.0 and source == "narval"  # the path has no 'wsl2' in it


def test_histograms_of_a_missing_directory_are_empty():
    assert page.histograms(None) == ({}, "none")
    assert page.histograms("results/does-not-exist") == ({}, "none")


def test_strip_throughput_is_the_message_count_times_the_measured_cost(tmp_path):
    data = page.load_json(page.DATA / "strip.json")
    tp = data["throughput"]
    total = sum(s["messages_total"] for s in data["symbols"])
    assert tp["strip_messages"] == total
    assert tp["replay_seconds"] == pytest.approx(total * tp["ns_per_msg"] / 1e9)
    peak = max(s["peak_msgs_per_s"] for s in data["symbols"])
    assert tp["peak_replay_ms"] == pytest.approx(peak * tp["ns_per_msg"] / 1e6)
    assert tp["peak_headroom_x"] == pytest.approx(1e9 / tp["ns_per_msg"] / peak)
    # Every per-second series covers the whole 15:50-17:30 window the strip is defined over.
    for s in data["symbols"]:
        assert len(s["msgs_per_s"]) == 6000
        assert sum(s["msgs_per_s"]) == s["messages_total"]


def test_the_midas_hidden_identity_is_computed_not_asserted():
    m = page.load_json(page.DATA / "midas.json")
    h = m["hidden_identity"]
    assert h["difference"] == h["midas_trades"] - h["midas_littrades"]
    assert h["exact"] == (h["difference"] == h["midas_hidden"])


def test_the_page_prose_reports_a_failed_prediction_as_measured():
    lat = page.load_json(page.DATA / "latency.json")
    ep2 = next(p for p in lat["predictions"] if p["name"] == "E-P2")
    if ep2["outcome"] == "failed" and lat["ep2_index_share"] < lat["ep2_index_floor"]:
        # the benchmark readout's finding: the level container, not the hand-written index, carries the gap. The page
        # has to say so in the direction it was measured, not in the direction it was predicted --
        # and after the follow-up pass (M4, A #2) from the measured 2x2 rather than from a residual.
        assert "level container" in lat["reading"]
        split = lat["with_read"]["split"]
        for share in ("index_share_swap_order", "index_share_window_order"):
            assert f"{split[share]['mean'] * 100:.1f} %" in lat["reading"]
        assert "residual" not in lat["reading"]


def test_the_oracle_section_names_no_symbol_and_no_locate():
    # Counts and aggregates only (the oracle readout's decision): the violation census is published as shares, not
    # as a list of the symbols and locate codes the violations fell on.
    o = page.load_json(page.DATA / "oracle.json")
    text = json.dumps(o)
    assert '"locate' not in text and '"symbol' not in text
    tickers = [r["symbol"] for r in page.load_json(page.DATA / "latency.json")["ep4_rows"]]
    assert tickers, "the thick-name list should not be empty"
    for t in tickers:
        assert t not in text


# ---------------------------------------------------------------- the first screen
#
# The follow-up pass fixed in writing what the first screen says, and the reviews it
# comes from (A #5/#7/#8 and the first-screen reviews) are all about wording rather than arithmetic. So
# the wording is pinned here: the hero's tile order and its text in each of rule 5.3's four cases,
# the Nasdaq permission line's direction, the plain-language lede before any technical term, the
# three-line glossary, and the two sentences that have to carry a caveat.

def flat_html() -> str:
    """docs/index.html with its whitespace collapsed; the page wraps its prose, the gate does not
    care where, and neither should an assertion about what the page says."""
    return " ".join((page.DOCS / "index.html").read_text(encoding="utf-8").split())


HERO_ARGS = dict(messages=282_229_684, unknown_refs=0, ratio=2.2241363817293127)
HERO_NAMES = ["messages", "speed", "references"]
# No internal code may reach the hero. Plain names only ("std::map baseline").
HERO_CODES = ("C-base", "C-fast", "C-swap", "winstd", "E-P1", "E-P2", "E-P3", "E-P4",
              "O1", "O5", "O6", "e1", "e3", "LEAN-40", "run:r", "R_bbo", "MIDAS")


@pytest.mark.parametrize("case", [1, 2, 3, 4])
def test_the_hero_is_three_tiles_in_the_order_section_6_3_fixes(case):
    tiles = page.hero_tiles(case=case, **HERO_ARGS)
    assert [t["name"] for t in tiles] == HERO_NAMES
    assert tiles[0]["value"] == "282,229,684"
    assert "real Nasdaq messages rebuilt" in tiles[0]["label"]
    # O5, never O6: the correctness tile is the referential one (M1).
    assert tiles[2]["value"] == "0"
    assert "unknown order references" in tiles[2]["label"]
    assert "whole day" in tiles[2]["label"]
    assert "state hash" not in tiles[2]["label"] and "agree" not in tiles[2]["label"]


@pytest.mark.parametrize("case", [1, 2, 3])
def test_the_speed_tile_quotes_the_read_inclusive_ratio(case):
    speed = page.hero_tiles(case=case, **HERO_ARGS)[1]
    assert speed["value"] == "2.2x"
    assert speed["label"] == "faster than the std::map baseline, top-of-book read included"


def test_the_speed_tile_says_so_when_the_read_takes_the_speedup_away():
    speed = page.hero_tiles(case=4, **HERO_ARGS)[1]
    assert "2.2x" not in speed["value"] and "x" != speed["value"][-1:]
    assert "same speed as the std::map baseline once the top of book is read" in speed["label"]


def test_an_undetermined_case_is_not_quietly_read_as_case_4():
    # rule 5.3: a null headline case is needs_decision, not "no speedup".
    with pytest.raises(ValueError):
        page.hero_tiles(case=None, **HERO_ARGS)
    with pytest.raises(ValueError):
        page.hero_tiles(case=2, messages=282_229_684, unknown_refs=0, ratio=None)


@pytest.mark.parametrize("case", [1, 2, 3, 4])
def test_the_hero_carries_no_internal_code_and_no_run_id(case):
    text = " ".join(t["value"] + " " + t["label"] for t in page.hero_tiles(case=case, **HERO_ARGS))
    for code in HERO_CODES:
        assert code not in text, f"the hero must use plain names, not {code!r}"
    assert "independent" not in text.lower()  # M1


@pytest.mark.parametrize("case", [1, 2, 3, 4])
def test_the_hero_has_no_per_second_headroom_tile(case):
    # 122x is a per-second average and is the wrong metric for a hero tile. It stays in the
    # strip section, with its caveat.
    text = " ".join(t["value"] + " " + t["label"] for t in page.hero_tiles(case=case, **HERO_ARGS))
    for wrong in ("headroom", "faster than the feed", "per second", "msg/s"):
        assert wrong not in text


@pytest.mark.parametrize("case,needle", [
    (1, "left the ratio where it was"),
    (2, "narrowed the gap"),
    (3, "widened the gap"),
    (4, "no reliable speedup"),
])
def test_the_read_effect_sentence_follows_the_case(case, needle):
    wr = {"case": case, "ratio": {"mean": 2.2241, "lo": 2.1386, "hi": 2.3059},
          "ratio_update_only": {"mean": 2.7806, "lo": 2.6557, "hi": 2.9162},
          "ratio_change": {"mean": 0.8034, "lo": 0.7637, "hi": 0.8456},
          "read_cost_ns": {"base": {"mean": 13.3, "lo": -13.0, "hi": 38.7},
                           "fast": {"mean": 72.3, "lo": 61.2, "hi": 82.4}}}
    sentence = page.read_effect_sentence(wr)
    assert needle in sentence
    assert "update path only" in sentence  # the registered workload is always labelled


def test_the_nasdaq_line_says_who_asked_whom():
    # A #7: "Nasdaq asked ... for permission" inverts it. Nasdaq was asked.
    line = page.NASDAQ_LINE["pending"]
    assert "Nasdaq asked" not in line
    assert "kept private until Nasdaq approves publishing it" in line
    assert "asked 2026-07-03" in line and "reply pending" in line
    assert "counts only" in line
    for status in page.NASDAQ_LINE:
        assert "Nasdaq asked" not in page.NASDAQ_LINE[status]


def test_the_real_page_states_the_nasdaq_line_statically():
    html = flat_html()
    assert page.NASDAQ_LINE["pending"] in html
    assert "Nasdaq asked" not in html


def test_the_page_carries_none_of_the_banned_phrases():
    # analysis/report.py is the repo-wide gate; docs/ is in its scope, so the page has to pass
    # it too. Pinned here as well, because `report check` and `page check` run at different times.
    from analysis import report
    for name in ("index.html",):
        text = (page.DOCS / name).read_text(encoding="utf-8")
        assert report.find_phrases(text) == []
    for name in ("meta.json", "midas.json", "oracle.json", "strip.json", "latency.json",
                 "hero.json", "page-data.js"):
        text = (page.DATA / name).read_text(encoding="utf-8")
        assert report.find_phrases(text) == []


def test_the_lede_is_plain_language_and_comes_first():
    html = flat_html()
    body = html[html.index("<body>"):]
    lede = body.index('id="lede"')
    for term in ("ITCH", "std::map", "rdtscp", "market-by-order", "TotalView"):
        assert term not in body[:lede], f"{term!r} appears before the plain-language lede"
    # The corrected wording: an independent count, not an answer key; counts and volume together.
    assert "an independent count the SEC publishes" in body
    assert "matches the SEC" in body and "trade counts and share volume exactly on" in body
    assert "answer key" not in body.lower()


def test_the_glossary_defines_three_terms_in_plain_words():
    html = flat_html()
    i = html.index('id="glossary"')
    j = html.index("</dl>", i)
    gloss = html[i:j]
    assert len(re.findall(r"<dt[ >]", gloss)) == 3
    assert len(re.findall(r"<dd[ >]", gloss)) == 3
    for term in ("Order book", "Nasdaq ITCH", "SEC MIDAS"):
        assert term in gloss


def test_the_hero_tiles_are_rendered_from_data_not_from_the_html():
    html = flat_html()
    header = html[html.index("<header"):html.index("</header>")]
    assert 'id="hero-tiles"' in header
    hero = page.load_json(page.DATA / "hero.json")
    assert [t["name"] for t in hero["tiles"]] == HERO_NAMES
    for t in hero["tiles"]:
        assert t["label"] not in header
    assert hero["tiles"][0]["value"] not in header   # the message count
    assert hero["tiles"][1]["value"] not in header   # the speed ratio
    # The case is read from the benchmark summary, never recomputed by the page.
    bbo = page.load_json(page.SRC_BENCH_BBO)
    assert hero["case"] == bbo["fixpass"]["headline_case"]
    assert hero["tiles"][1]["value"] == \
        f"{bbo['fixpass']['ratios']['r_bbo']['ci']['mean']:.1f}x"


def test_the_sec_section_leads_with_the_direction_of_the_difference():
    html = flat_html()
    assert 'id="sec-lead"' in html
    m = page.load_json(page.DATA / "midas.json")
    lead = m["lead"]
    assert "lower on none" in lead
    assert "higher than the SEC's" in lead
    # The 99.91 % keeps its plain caption beside it: the tile is still there, and the
    # sentence that explains it is in the same section.
    assert 'id="sec-unexplained"' in html
    assert "at least one of the five count fields" in html


def test_the_strip_section_is_retitled_and_labels_its_headroom():
    html = flat_html()
    assert "One evening around the close" in html
    assert "earnings night" not in html.lower()
    s = page.load_json(page.DATA / "strip.json")
    # A #8: the headroom sentence carries both caveats.
    assert "per-second average" in s["reading"]
    assert page.LAPTOP_LABEL in s["reading"]
    assert "bursts inside a second are not measured" in s["reading"]


def test_the_strip_replay_figures_use_the_read_inclusive_rate():
    # A #8: recompute from the follow-up pass's C-fast rate (r166/r167), not from the update-only one.
    s = page.load_json(page.DATA / "strip.json")
    bbo = page.load_json(page.SRC_BENCH_BBO)
    rate = bbo["fixpass"]["ns_per_msg"]["throughput:bbo:fast"]["mean"]
    tp = s["throughput"]
    assert tp["ns_per_msg"] == pytest.approx(rate)
    assert "read" in tp["workload"]
    assert tp["replay_seconds"] == pytest.approx(tp["strip_messages"] * rate / 1e9)


def test_the_benchmark_section_shows_the_read_and_labels_the_update_path():
    html = flat_html()
    assert "update path only" in html
    lat = page.load_json(page.DATA / "latency.json")
    bbo = page.load_json(page.SRC_BENCH_BBO)["fixpass"]
    by_cfg = {c["config"]: c for c in lat["configs"]}
    for cfg in ("base", "fast", "swap"):
        assert by_cfg[cfg]["throughput_ns_per_msg"] == \
            pytest.approx(bbo["ns_per_msg"][f"throughput:bbo:{cfg}"]["mean"])
    for cfg in ("base", "fast"):
        assert by_cfg[cfg]["update_only_ns_per_msg"] == \
            pytest.approx(bbo["ns_per_msg"][f"throughput:upd:{cfg}"]["mean"])
    assert by_cfg["swap"]["update_only_ns_per_msg"] is None  # no update-only swap arm this session
    wr = lat["with_read"]
    assert wr["case"] == bbo["headline_case"]
    assert wr["ratio"]["mean"] == pytest.approx(bbo["ratios"]["r_bbo"]["ci"]["mean"])
    assert wr["ratio_update_only"]["mean"] == pytest.approx(bbo["ratios"]["r_upd"]["ci"]["mean"])
    assert wr["layouts_agree"] is True


def test_the_benchmark_percentiles_are_the_read_inclusive_ones():
    lat = page.load_json(page.DATA / "latency.json")
    bbo_lat = page.load_json(page.SRC_BENCH_BBO_LAT)["fixpass"]["latency_ns"]
    for c in lat["configs"]:
        want = bbo_lat.get(f"latency:bbo:{c['config']}")
        if want:
            assert c["p50_ns"] == pytest.approx(want["p50"]["mean"])
            assert c["p99_ns"] == pytest.approx(want["p99"]["mean"])


def test_latency_run_files_match_both_naming_schemes(tmp_path):
    # the post-hoc latency run's per-round files are r00_latency_bbo_fast.json; the registered benchmark run's are r00_latency_fast.json. The page
    # has to find whichever set it is pointed at.
    for name in ("r00_latency_fast.json", "r01_latency_bbo_fast.json", "r02_latency_bbo_base.json",
                 "summary.partial.json"):
        (tmp_path / name).write_text("{}", encoding="utf-8")
    assert [p.name for p in page.latency_run_files(tmp_path, "fast")] == \
        ["r00_latency_fast.json", "r01_latency_bbo_fast.json"]
    assert [p.name for p in page.latency_run_files(tmp_path, "base")] == \
        ["r02_latency_bbo_base.json"]
    assert page.latency_run_files(tmp_path, "swap") == []


def test_the_two_by_two_reading_follows_rule_5_3():
    lat = page.load_json(page.DATA / "latency.json")
    reading = lat["reading"]
    split = lat["with_read"]["split"]
    if split["branch"] == "order-robust" and split["container_claim_allowed"]:
        assert "on this laptop" in reading
        assert "level container (layout, pointer chasing and allocator churn together)" in reading
    assert "the level container, not the index, explains the speedup" not in reading


# ---------------------------------------------------------------- the real page

def test_the_repository_page_passes_its_own_gate():
    assert page.check(page.DOCS, page.PRIVATE) == []


def test_the_real_page_hardcodes_no_measured_number():
    # Every figure is rendered from docs/data at load time, so the HTML carries none of them.
    html = (page.DOCS / "index.html").read_text(encoding="utf-8")
    data = page.load_json(page.DATA / "meta.json")
    assert str(data["messages"]) not in html
    assert "282,229,684" not in html
    for n in ("29,023", "232,196", "553,579,578", "99.91", "1,792",
              # the follow-up pass's figures, including the hero's speed tile
              "2.2x", "343.7", "764.8", "2,288", "100x"):
        assert n not in html


def test_every_element_the_page_script_writes_to_exists():
    # The page is static HTML filled in by its own script, and the test setup has no browser to open
    # it in. A mistyped id is the one failure that would be silent, so it is pinned here: every
    # $("x") and getElementById("x") must name an id the document actually declares.
    html = (page.DOCS / "index.html").read_text(encoding="utf-8")
    ids = set(re.findall(r'\bid="([^"]+)"', html))
    used = set(re.findall(r'\$\("([^"]+)"\)', html)) | \
        set(re.findall(r'getElementById\("([^"]+)"\)', html))
    assert used, "the page script should address elements by id"
    assert used <= ids, f"script writes to ids the page does not declare: {sorted(used - ids)}"


def test_every_toggle_the_page_script_wires_up_exists():
    html = (page.DOCS / "index.html").read_text(encoding="utf-8")
    for attr in re.findall(r'querySelectorAll\("\[data-([a-z]+)\]"\)', html):
        assert f"data-{attr}=" in html, f"no button carries data-{attr}"


def test_the_page_loads_its_data_without_a_server_and_without_a_cdn():
    html = (page.DOCS / "index.html").read_text(encoding="utf-8")
    assert 'src="data/page-data.js"' in html  # a classic script tag, not fetch()
    assert "fetch(" not in html
    assert "http://" not in html
    assert len(re.findall(r'src="https?://', html)) == 0
    assert len(re.findall(r'href="https?://(?!www\.sec\.gov)', html)) == 0


def test_build_writes_only_from_results(tmp_path):
    out = tmp_path / "data"
    data, written = page.build(out, "pending")
    assert {p.name for p in written} == {
        "meta.json", "midas.json", "oracle.json", "strip.json", "latency.json", "hero.json",
        "page-data.js"}
    assert data["meta"]["attribution"] == page.ATTRIBUTION
    assert data["meta"]["nasdaq_line"] == page.NASDAQ_LINE["pending"]
    # Written by build, identical to what the committed page carries. The only field that may
    # differ is the manifest, which records wherever this invocation wrote.
    for name in ("meta", "midas", "oracle", "strip", "latency", "hero"):
        got = json.loads((out / f"{name}.json").read_text(encoding="utf-8"))
        want = page.load_json(page.DATA / f"{name}.json")
        if name == "meta":
            assert got.pop("generated_files")[0].startswith(str(out))
            want.pop("generated_files")
        assert got == want
    shutil.rmtree(tmp_path, ignore_errors=True)
