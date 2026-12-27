"""Small helpers shared by the analysis modules. Pure functions only, so they are unit-testable."""
from __future__ import annotations

import json
from pathlib import Path

ATTRIBUTION = "Nasdaq TotalView-ITCH 5.0 sample data"
# The dataset page, checked 2026-07-12 ("Metrics by Individual Security and Exchange"; the 2019 Q3
# ZIP it serves matches this repo's local copy byte for byte). The URL this project cited until
# then, .../data-research/market-structure-data-analysis, returns HTTP 404 (audit A #13), so it is
# on the banned list in analysis/report.py: citing a dead link is worse than citing none.
MIDAS_CITATION = (
    "U.S. Securities and Exchange Commission, Market Structure: Metrics by Individual Security "
    "and Exchange, 2019 Q3 (`individual_security_exchange_2019_q3.zip`, `jul19.csv`), "
    "https://www.sec.gov/data-research/sec-markets-data/market-structure-data-security-exchange"
)


def write_json(path: str | Path, obj) -> Path:
    """Write `obj` as pretty JSON, creating parent directories."""
    p = Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    with open(p, "w", encoding="utf-8") as fh:
        json.dump(obj, fh, indent=2, sort_keys=False)
        fh.write("\n")
    return p


def pct(x: float | None, places: int = 2) -> str:
    """Format a 0..1 share as a percentage string; '-' when undefined."""
    if x is None:
        return "-"
    return f"{100.0 * x:.{places}f} %"


def signed_pct(x: float | None, places: int = 2) -> str:
    """Format a signed relative difference as a percentage string; '-' when undefined."""
    if x is None:
        return "-"
    return f"{100.0 * x:+.{places}f} %"


def et_clock(second_of_day: int) -> str:
    """ET wall clock 'HH:MM:SS' from a second-of-day (the ITCH timestamp's own clock)."""
    s = int(second_of_day)
    return f"{s // 3600:02d}:{(s % 3600) // 60:02d}:{s % 60:02d}"


def md_table(headers: list[str], rows: list[list[str]]) -> str:
    """A GitHub-flavoured markdown table."""
    out = ["| " + " | ".join(headers) + " |", "|" + "|".join(["---"] * len(headers)) + "|"]
    for r in rows:
        out.append("| " + " | ".join(str(c) for c in r) + " |")
    return "\n".join(out)
