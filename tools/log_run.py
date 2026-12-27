"""Append one number to results/experiments.csv in the headquarters format.

    python3 tools/log_run.py --arm "C-fast throughput" --metric ns_per_msg --value 41.2 \
        --outcome kept [--baseline r003] [--notes "WSL2 laptop, shared, indicative"]

Columns: run_id,date,commit,arm,metric,value,baseline_run_id,outcome,notes. run_id is r001,
r002, ... (next free); commit is read from .git without calling git. Prints the run id.
"""
import argparse
import csv
import datetime as dt
import sys
from pathlib import Path

COLS = ["run_id", "date", "commit", "arm", "metric", "value", "baseline_run_id", "outcome", "notes"]


def _path(s: str) -> Path:
    s = s.strip().replace("\\", "/")
    if len(s) > 2 and s[1] == ":" and Path("/mnt").exists():  # Windows path seen from WSL
        s = f"/mnt/{s[0].lower()}{s[2:]}"
    return Path(s)


def head_commit(root: Path) -> str:
    g = root / ".git"
    if g.is_file():  # worktree: "gitdir: <path>"
        g = _path(g.read_text().split("gitdir:", 1)[1])
    common = g
    cd = g / "commondir"
    if cd.exists():
        c = _path(cd.read_text())
        common = c if c.is_absolute() else (g / c).resolve()
    head = (g / "HEAD").read_text().strip()
    if not head.startswith("ref:"):
        return head[:12]
    ref = head.split(" ", 1)[1]
    for base in (g, common):
        p = base / ref
        if p.exists():
            return p.read_text().strip()[:12]
    packed = common / "packed-refs"
    if packed.exists():
        for line in packed.read_text().splitlines():
            if line.endswith(" " + ref):
                return line.split()[0][:12]
    return "unknown"


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--arm", required=True)
    ap.add_argument("--metric", required=True)
    ap.add_argument("--value", required=True)
    ap.add_argument("--outcome", required=True, choices=["baseline", "kept", "dead-end"])
    ap.add_argument("--baseline", default="")
    ap.add_argument("--notes", default="")
    a = ap.parse_args(argv)
    float(a.value)  # must be numeric
    path = Path("results/experiments.csv")
    path.parent.mkdir(exist_ok=True)
    rows = []
    if path.exists():
        with open(path, newline="", encoding="utf-8") as fh:
            rows = list(csv.DictReader(fh))
    n = max([int(r["run_id"][1:]) for r in rows if r["run_id"][1:].isdigit()] or [0]) + 1
    rid = f"r{n:03d}"
    new = not path.exists()
    with open(path, "a", newline="", encoding="utf-8") as fh:
        w = csv.DictWriter(fh, fieldnames=COLS)
        if new:
            w.writeheader()
        w.writerow({"run_id": rid, "date": dt.date.today().isoformat(), "commit": head_commit(Path(".")),
                    "arm": a.arm, "metric": a.metric, "value": a.value, "baseline_run_id": a.baseline,
                    "outcome": a.outcome, "notes": a.notes})
    print(rid)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
