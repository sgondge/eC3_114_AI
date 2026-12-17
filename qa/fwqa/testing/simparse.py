"""Parse output of the eCook3 host simulator (sim/tests.c et al.) and import stored result files."""
from __future__ import annotations

import datetime as _dt
import re
from dataclasses import dataclass, field
from pathlib import Path

from ..config import Config
from ..models import TestOutcome

_HEAD = re.compile(r"^\[([^\]]+)\]\s*(.*)$")
_RES = re.compile(r"^\s{2}(ok|fixed|FAIL|info|not-reprod\.|REPRODUCED)\s+(.*)$")


@dataclass
class SimResult:
    test_id: str
    title: str
    status: str                       # passed | failed | skipped
    checks: int = 0
    fails: list[str] = field(default_factory=list)


def parse_sim_output(text: str) -> dict[str, SimResult]:
    out: dict[str, SimResult] = {}
    cur: SimResult | None = None
    for line in text.splitlines():
        m = _HEAD.match(line)
        if m and not line.startswith(" "):
            cur = SimResult(m.group(1).strip(), m.group(2).strip(), "skipped")
            out[cur.test_id] = cur
            continue
        r = _RES.match(line)
        if r and cur:
            kind, what = r.group(1), r.group(2).strip()
            if kind == "FAIL":
                cur.status = "failed"
                cur.fails.append(what)
                cur.checks += 1
            elif kind in ("ok", "fixed", "not-reprod.", "REPRODUCED"):
                cur.checks += 1
                if cur.status != "failed":
                    cur.status = "passed"
    return out


def _file_date(p: Path) -> float:
    m = re.search(r"(\d{4}-\d{2}-\d{2})", p.name)
    if m:
        return _dt.datetime.strptime(m.group(1), "%Y-%m-%d").timestamp() + p.stat().st_mtime % 86400 / 1e6
    return p.stat().st_mtime


def import_sim_results(cfg: Config) -> tuple[list[TestOutcome], list[str]]:
    """Outcomes for `sim::<ID>` from stored result files (newest file wins per test). Baseline-variant files are ignored
    because their pass/fail semantics are inverted (REPRODUCED = issue present)."""
    pattern = cfg.get("testing.sim.import_results", "sim/results/*.txt")
    files = sorted((p for p in cfg.root.glob(pattern) if p.is_file() and not p.name.lower().startswith("baseline")), key=_file_date)
    latest: dict[str, tuple[SimResult, Path]] = {}
    for p in files:
        try:
            parsed = parse_sim_output(p.read_text(encoding="utf-8", errors="replace"))
        except OSError:
            continue
        for tid, res in parsed.items():
            if res.status != "skipped":
                latest[tid] = (res, p)
    outs = []
    for tid, (res, p) in latest.items():
        msg = f"imported from {p.name}" + ("; " + " | ".join(res.fails[:3]) if res.fails else "")
        outs.append(TestOutcome(f"sim::{tid}", res.status, 0, 1, False, msg, "\n".join(res.fails), "import"))
    return outs, [p.name for p in files]
