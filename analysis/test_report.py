"""Unit tests for `analysis.report check`, the public-prose gate (follow-up pass).

    python3 -m pytest -q analysis

`analysis/report.py` lists fourteen phrases that may not appear in a
public file, plus two conditional rules (the old update-only ratio may not headline README.md in
rule 5.3's case 2 or 4, and README.md must carry a "How this was built" heading). Every one of
them is pinned here on temporary files, so the checker is tested against its own rules rather
than against the state of the repo on any one day.
"""
import json

import pytest

from analysis import report


# ---------------------------------------------------------------- the list itself

def test_the_banned_list_is_exactly_section_6_2s_fourteen():
    assert len(report.BANNED_PHRASES) == 14
    assert len(set(p.lower() for p in report.BANNED_PHRASES)) == 14
    for phrase in (
        "feed cannot decide", "undecidable", "independent re-run", "independent implementations",
        "three independent", "independent confirmation", "market-structure-data-analysis",
        "Nasdaq asked", "earnings night", "(r027)", "69-86", "before the first real-data run",
        "not because the engine miscounted",
        "attributable to the index and the level container and nothing else",
    ):
        assert phrase in report.BANNED_PHRASES


# ---------------------------------------------------------------- phrase scanning

@pytest.mark.parametrize("phrase", report.BANNED_PHRASES)
def test_every_banned_phrase_is_caught(tmp_path, phrase):
    f = tmp_path / "RESULTS.md"
    f.write_text(f"a line\nsomething {phrase} something\nanother line\n", encoding="utf-8")
    problems = report.check_file(f, tmp_path)
    assert len(problems) == 1
    assert problems[0].startswith("RESULTS.md:2:")
    assert phrase.lower() in problems[0].lower()


def test_matching_is_case_insensitive(tmp_path):
    f = tmp_path / "RESULTS.md"
    f.write_text("The feed CANNOT Decide either way.\n", encoding="utf-8")
    assert len(report.check_file(f, tmp_path)) == 1


def test_a_phrase_wrapped_over_a_line_break_is_caught_at_its_first_line(tmp_path):
    # Markdown prose is hard-wrapped, so a line-by-line scan would miss exactly the claims this
    # gate exists to stop. RESULTS.md carried the E-P2 claim split over two lines.
    f = tmp_path / "RESULTS.md"
    f.write_text("the split is\nattributable to the index and the level\n"
                 "container and nothing else that differs.\n", encoding="utf-8")
    problems = report.check_file(f, tmp_path)
    assert len(problems) == 1
    assert problems[0].startswith("RESULTS.md:2:")


def test_a_clean_file_has_no_problems(tmp_path):
    f = tmp_path / "RESULTS.md"
    f.write_text("state-equivalent layouts; reported as found; a residue this feed states no "
                 "price for.\n", encoding="utf-8")
    assert report.check_file(f, tmp_path) == []


def test_two_phrases_in_one_file_are_both_reported(tmp_path):
    f = tmp_path / "x.md"
    f.write_text("undecidable\n\nthree independent ways\n", encoding="utf-8")
    problems = report.check_file(f, tmp_path)
    assert len(problems) == 2
    assert problems[0].startswith("x.md:1:") and problems[1].startswith("x.md:3:")


def test_a_binary_or_unreadable_file_is_reported_not_crashed(tmp_path):
    f = tmp_path / "shot.png"
    f.write_bytes(b"\x89PNG\r\n\x1a\n\xff\xfe\x00broken")
    problems = report.check_file(f, tmp_path)
    assert problems == [] or "could not be read" in problems[0]


# ---------------------------------------------------------------- the headline-case rule

def _bbo(tmp_path, case):
    p = tmp_path / "results" / "bench_wsl2_bbo.json"
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(json.dumps({"fixpass": {"headline_case": case}}), encoding="utf-8")
    return p


@pytest.mark.parametrize("case", [2, 4])
@pytest.mark.parametrize("text", ["a 2.6x paired ratio", "a 2.60x paired ratio",
                                  "the paired ratio 2.598"])
def test_the_old_ratio_is_banned_from_the_readme_in_case_2_and_4(tmp_path, case, text):
    _bbo(tmp_path, case)
    (tmp_path / "README.md").write_text(f"## How this was built\n\n{text}\n", encoding="utf-8")
    problems = report.check([tmp_path / "README.md"], tmp_path)
    assert len(problems) == 1
    assert problems[0].startswith("README.md:3:")
    assert "case" in problems[0]


@pytest.mark.parametrize("case", [1, 3])
def test_the_old_ratio_is_allowed_in_the_readme_in_case_1_and_3(tmp_path, case):
    _bbo(tmp_path, case)
    (tmp_path / "README.md").write_text("## How this was built\n\na 2.6x paired ratio\n",
                                        encoding="utf-8")
    assert report.check([tmp_path / "README.md"], tmp_path) == []


def test_the_old_ratio_rule_applies_to_the_readme_only(tmp_path):
    _bbo(tmp_path, 2)
    f = tmp_path / "RESULTS.md"
    f.write_text("2.6x, update path only (registered workload)\n", encoding="utf-8")
    assert report.check([f], tmp_path) == []


def test_without_the_bbo_json_the_case_rule_does_not_fire(tmp_path):
    (tmp_path / "README.md").write_text("## How this was built\n\na 2.6x ratio\n",
                                        encoding="utf-8")
    assert report.check([tmp_path / "README.md"], tmp_path) == []
    assert report.headline_case(tmp_path / "results" / "bench_wsl2_bbo.json") is None


def test_headline_case_is_read_from_the_fixpass_block(tmp_path):
    assert report.headline_case(_bbo(tmp_path, 2)) == 2
    assert report.headline_case(_bbo(tmp_path, 4)) == 4


# ---------------------------------------------------------------- the "How this was built" rule

def test_a_readme_without_the_how_this_was_built_heading_fails(tmp_path):
    (tmp_path / "README.md").write_text("# lob-backtester\n\nSome prose.\n", encoding="utf-8")
    problems = report.check([tmp_path / "README.md"], tmp_path)
    assert len(problems) == 1
    assert "How this was built" in problems[0]


@pytest.mark.parametrize("heading", ["## How this was built", "### how this was BUILT"])
def test_a_readme_with_the_heading_passes(tmp_path, heading):
    (tmp_path / "README.md").write_text(f"# lob-backtester\n\n{heading}\n\nprose\n",
                                        encoding="utf-8")
    assert report.check([tmp_path / "README.md"], tmp_path) == []


def test_the_phrase_outside_a_heading_does_not_satisfy_the_rule(tmp_path):
    (tmp_path / "README.md").write_text("# lob\n\nSee how this was built elsewhere.\n",
                                        encoding="utf-8")
    assert len(report.check([tmp_path / "README.md"], tmp_path)) == 1


def test_the_heading_rule_only_applies_when_the_readme_is_in_scope(tmp_path):
    (tmp_path / "README.md").write_text("# lob\n\nno heading here\n", encoding="utf-8")
    other = tmp_path / "RESULTS.md"
    other.write_text("clean\n", encoding="utf-8")
    assert report.check([other], tmp_path) == []


# ---------------------------------------------------------------- scope

def test_default_scope_is_the_four_public_places(tmp_path):
    (tmp_path / "README.md").write_text("x\n", encoding="utf-8")
    (tmp_path / "RESULTS.md").write_text("x\n", encoding="utf-8")
    (tmp_path / "results" / "strip").mkdir(parents=True)
    (tmp_path / "results" / "summary.md").write_text("x\n", encoding="utf-8")
    (tmp_path / "results" / "experiments.csv").write_text("x\n", encoding="utf-8")
    (tmp_path / "results" / "strip" / "strip_readout.md").write_text("x\n", encoding="utf-8")
    (tmp_path / "docs" / "data").mkdir(parents=True)
    (tmp_path / "docs" / "index.html").write_text("x\n", encoding="utf-8")
    (tmp_path / "docs" / "data" / "meta.json").write_text("{}\n", encoding="utf-8")

    got = {p.relative_to(tmp_path).as_posix() for p in report.default_paths(tmp_path)}
    assert "README.md" in got and "RESULTS.md" in got
    assert "results/summary.md" in got
    assert "docs/index.html" in got and "docs/data/meta.json" in got
    # results/*.md is not recursive, and the append-only run log is not public prose.
    assert "results/strip/strip_readout.md" not in got
    assert "results/experiments.csv" not in got


def test_a_directory_argument_is_walked_for_text_files_only(tmp_path):
    d = tmp_path / "results"
    (d / "strip").mkdir(parents=True)
    (d / "a.md").write_text("x\n", encoding="utf-8")
    (d / "b.json").write_text("{}\n", encoding="utf-8")
    (d / "experiments.csv").write_text("x\n", encoding="utf-8")
    (d / "strip" / "c.md").write_text("x\n", encoding="utf-8")
    got = {p.relative_to(tmp_path).as_posix() for p in report.expand_paths([d], tmp_path)}
    assert got == {"results/a.md", "results/b.json", "results/strip/c.md"}


def test_an_explicit_file_is_scanned_whatever_its_suffix(tmp_path):
    f = tmp_path / "notes.csv"
    f.write_text("undecidable\n", encoding="utf-8")
    assert report.expand_paths([f], tmp_path) == [f]
    assert len(report.check([f], tmp_path)) == 1


def test_a_missing_path_is_a_problem_not_a_silent_pass(tmp_path):
    problems = report.check([tmp_path / "nope.md"], tmp_path)
    assert len(problems) == 1 and "not found" in problems[0]


# ---------------------------------------------------------------- the CLI

def test_main_exits_1_and_lists_every_problem(tmp_path, capsys):
    f = tmp_path / "RESULTS.md"
    f.write_text("this feed cannot decide\n", encoding="utf-8")
    rc = report.main(["check", str(f)])
    out = capsys.readouterr().out
    assert rc == 1
    assert "RESULTS.md:1:" in out
    assert "feed cannot decide" in out


def test_main_exits_0_on_a_clean_file(tmp_path, capsys):
    f = tmp_path / "RESULTS.md"
    f.write_text("reported as found\n", encoding="utf-8")
    assert report.main(["check", str(f)]) == 0
    assert "OK" in capsys.readouterr().out


def test_main_rejects_an_unknown_subcommand(tmp_path):
    with pytest.raises(SystemExit):
        report.main(["fix", str(tmp_path)])
