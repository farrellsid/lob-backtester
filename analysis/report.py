"""The public-prose check: `python3 -m analysis.report check [paths...]`.

Four reviews of this project (2026-07-12) found a set of sentences that claim more than the runs
support -- "three independent implementations" of a book that shares its dispatch and its arena,
an "independent confirmation" that is an identity inside the SEC's own file, a 404 for the SEC
URL, an "earnings night" nothing in this repo can cite. The follow-up pass turned the fixes into
a list of fourteen phrases that may not appear in a public file, plus two conditional rules. This module is that list, executable:

    python3 -m analysis.report check                    # README.md, RESULTS.md, results/*.md, docs/**
    python3 -m analysis.report check RESULTS.md results # or any explicit file or directory

It exits 1 and prints `file:line: ...` for every problem it finds, 0 when there is none. It
writes nothing and reads no run data apart from rule 5.3's headline case.

Three rules, all fixed in writing before the follow-up runs:

1. **Banned phrases** (`BANNED_PHRASES`), case-insensitively, in every file in scope. The scan
   runs over a whitespace-normalised view of the file, so a claim hard-wrapped across two
   markdown lines is caught too, and is reported at the line it starts on.
2. **The old update-only ratio** (`OLD_RATIO_STRINGS`) may not appear in README.md when
   `results/bench_wsl2_bbo.json` puts rule 5.3's benchmark readout in case 2 (WEAKER) or case 4
   (LOST). In those cases the registered 2.6x is the update path only and may appear in
   RESULTS.md labelled as such, never in the README. With no such JSON the rule does not fire.
3. **README.md must carry a "How this was built" heading** (who wrote the code).
   Only when README.md is itself in scope.

What is deliberately NOT in scope: `results/experiments.csv`. The run log is append-only for its
numbers, so its historical notes are not checked here. The one allowed in-place edit, r123's run-id
typo, is made in the row rather than policed here.
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

# ----------------------------------------------------------------------------- the rules

# The list, verbatim and in its order. Each one is a claim some file made that a review
# showed the runs do not support; the comment says which.
BANNED_PHRASES = (
    "feed cannot decide",                 # C1: the residue concentrates at the open (rule 5.1)
    "undecidable",                        # C1: same
    "independent re-run",                 # M1: a re-run of one binary is determinism
    "independent implementations",        # M1: the layouts share dispatch, arena and queues
    "three independent",                  # M1: same
    "independent confirmation",           # A #3: Trades - LitTrades = Hidden is a definition
    "market-structure-data-analysis",     # A #13: that SEC URL is a 404
    "Nasdaq asked",                       # A #7: Nasdaq was asked; it did not ask
    "earnings night",                     # A #5: nothing in this repo cites what was announced
    "(r027)",                             # A #4: r123's note cites r027; the peak is r050
    "69-86",                              # A #15: a superseded smoke note; the range is 69-146
    "before the first real-data run",     # A #11: a message-type profile preceded PREREG
    "not because the engine miscounted",  # m6 b: not established; the gated pass would test it
    "attributable to the index and the level container and nothing else",  # M4: under-identified
)

# Rule 5.3's "the old ratio": the registered update-only paired ratio, in every form a public
# file has rendered it (2.598, rounded to two or to one decimal place).
OLD_RATIO_STRINGS = ("2.6x", "2.60x", "2.598")
CASE_BANS_OLD_RATIO = (2, 4)

HOW_BUILT_HEADING = "how this was built"
README_NAME = "README.md"
BBO_JSON = "results/bench_wsl2_bbo.json"

# Files a directory argument is walked for. Markdown and HTML are the public prose; JSON and JS
# are the page's generated data, which carries the SEC citation and the Nasdaq line. CSV is left
# out on purpose: see the module docstring.
TEXT_SUFFIXES = (".md", ".html", ".htm", ".js", ".json", ".txt")


# ----------------------------------------------------------------------------- pure helpers

def normalise(text: str) -> tuple[str, list[int]]:
    """A lower-cased, single-spaced view of `text`, plus the 1-based source line of each of its
    characters. Hard-wrapped prose then matches a phrase written on one line, and the match can
    still be reported at a real line number."""
    out: list[str] = []
    lines: list[int] = []
    line = 1
    pending_space = False
    for ch in text:
        if ch.isspace():
            if ch == "\n":
                line += 1
            if out:
                pending_space = True
            continue
        if pending_space:
            out.append(" ")
            lines.append(line)
            pending_space = False
        out.append(ch.lower())
        lines.append(line)
    return "".join(out), lines


def find_phrases(text: str, phrases=BANNED_PHRASES) -> list[tuple[int, str]]:
    """Every (line, phrase) hit, in source order then list order."""
    flat, lines = normalise(text)
    hits: list[tuple[int, str]] = []
    for phrase in phrases:
        needle, _ = normalise(phrase)
        start = 0
        while True:
            i = flat.find(needle, start)
            if i < 0:
                break
            hits.append((lines[i], phrase))
            start = i + 1
    return sorted(hits, key=lambda h: (h[0], h[1]))


def has_how_built_heading(text: str) -> bool:
    """True when some markdown heading line is 'How this was built' (any level, any case)."""
    for raw in text.splitlines():
        line = raw.strip()
        if not line.startswith("#"):
            continue
        if line.lstrip("#").strip().lower() == HOW_BUILT_HEADING:
            return True
    return False


def headline_case(path: str | Path = BBO_JSON) -> int | None:
    """Rule 5.3's case (1-4) from the benchmark summary, or None when there is none to read.

    None is not case 4: with no BBO run there is no post-hoc headline at all, so the conditional
    ratio rule simply does not apply."""
    p = Path(path)
    if not p.exists():
        return None
    try:
        with open(p, encoding="utf-8") as fh:
            data = json.load(fh)
    except (json.JSONDecodeError, OSError):
        return None
    case = (data.get("fixpass") or {}).get("headline_case")
    return int(case) if isinstance(case, int) else None


def rel(path: Path, root: Path) -> str:
    """`path` as a repo-relative posix string when it is under `root`, else as given."""
    try:
        return Path(path).resolve().relative_to(Path(root).resolve()).as_posix()
    except ValueError:
        return Path(path).as_posix()


# ----------------------------------------------------------------------------- scope

def default_paths(root: str | Path = ".") -> list[Path]:
    """The "public files": README.md, RESULTS.md, results/*.md, docs/**."""
    r = Path(root)
    out = [r / README_NAME, r / "RESULTS.md"]
    out += sorted((r / "results").glob("*.md"))
    out += sorted(p for p in (r / "docs").rglob("*") if p.is_file())
    return [p for p in out if p.exists()]


def expand_paths(paths, root: str | Path = ".") -> list[Path]:
    """Files to scan. A directory is walked for TEXT_SUFFIXES; an explicitly named file is
    scanned whatever its suffix, because naming it is the ask."""
    out: list[Path] = []
    for raw in paths:
        p = Path(raw)
        if p.is_dir():
            out += sorted(f for f in p.rglob("*")
                          if f.is_file() and f.suffix.lower() in TEXT_SUFFIXES)
        else:
            out.append(p)
    return out


# ----------------------------------------------------------------------------- checks

def check_file(path: str | Path, root: str | Path = ".", phrases=BANNED_PHRASES) -> list[str]:
    """Banned-phrase problems in one file."""
    p = Path(path)
    name = rel(p, root)
    if not p.exists():
        return [f"{name}: not found"]
    try:
        text = p.read_text(encoding="utf-8")
    except (UnicodeDecodeError, OSError) as exc:
        return [f"{name}: could not be read as UTF-8 text ({exc.__class__.__name__})"]
    return [f"{name}:{line}: banned phrase: {phrase!r}"
            for line, phrase in find_phrases(text, phrases)]


def check(paths=None, root: str | Path = ".", bbo_json: str | Path | None = None) -> list[str]:
    """Every problem across `paths` (default: `default_paths`), in file order."""
    r = Path(root)
    files = default_paths(r) if paths is None else expand_paths(paths, r)
    bbo = Path(bbo_json) if bbo_json is not None else r / BBO_JSON
    case = headline_case(bbo)

    problems: list[str] = []
    for p in files:
        problems += check_file(p, r)
        if p.name != README_NAME or not p.exists():
            continue
        try:
            text = p.read_text(encoding="utf-8")
        except (UnicodeDecodeError, OSError):
            continue
        if case in CASE_BANS_OLD_RATIO:
            for line, phrase in find_phrases(text, OLD_RATIO_STRINGS):
                problems.append(
                    f"{rel(p, r)}:{line}: the registered update-only ratio {phrase!r} may not "
                    f"appear in {README_NAME} in rule 5.3's case {case} "
                    f"(it is the update path only; quote the BBO-inclusive ratio instead)")
        if not has_how_built_heading(text):
            problems.append(
                f"{rel(p, r)}: no \"How this was built\" heading (the README has "
                f"to say who wrote the code)")
    return problems


# ----------------------------------------------------------------------------- CLI

def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="python3 -m analysis.report", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    chk = sub.add_parser("check", help="fail on a banned phrase in a public file")
    chk.add_argument("paths", nargs="*", help="files or directories (default: the public files)")
    chk.add_argument("--root", default=".", help="repo root, for relative reporting")
    chk.add_argument("--bbo-json", default=None, help=f"default: <root>/{BBO_JSON}")
    a = ap.parse_args(argv)

    root = Path(a.root)
    paths = a.paths or None
    case = headline_case(Path(a.bbo_json) if a.bbo_json else root / BBO_JSON)
    files = default_paths(root) if paths is None else expand_paths(paths, root)
    problems = check(paths, root, a.bbo_json)

    if problems:
        print(f"REPORT CHECK FAILED: {len(problems)} problem(s) in {len(files)} file(s)")
        for prob in problems:
            print(f"  {prob}")
        return 1
    where = "the public files" if paths is None else f"{len(files)} file(s)"
    print(f"REPORT CHECK OK ({where}; {len(BANNED_PHRASES)} banned phrases, "
          f"rule 5.3 case {case if case is not None else 'n/a'})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
