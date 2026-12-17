"""Evaluate the risk catalogue against the current analysis and test inventory."""
from __future__ import annotations

import re
from dataclasses import dataclass, field
from typing import Any, Iterable

from ..models import Finding, FsmIssue, SEV_RANK, SEVERITIES, TestSpec, STATUS_OK, STATUS_BAD
from ..sourceset import SourceSet
from .catalog import RISKS, Risk
from ..faults.catalog import by_id as faults_by_id

LEVELS = ["LOW", "MEDIUM", "HIGH", "CRITICAL"]


@dataclass
class Evidence:
    kind: str                      # finding | fsm | missing-mitigation | defect-site | context
    text: str
    severity: str = "INFO"
    file: str = ""
    line: int = 0
    ref: str = ""                  # rule id / FSM code
    defect: bool = True

    def to_dict(self) -> dict[str, Any]:
        return self.__dict__.copy()


@dataclass
class Assessment:
    risk: Risk
    level: str
    status: str                    # exposed | partially-mitigated | covered | untested | failing
    evidence: list[Evidence] = field(default_factory=list)
    context: list[Evidence] = field(default_factory=list)
    tests: list[dict[str, Any]] = field(default_factory=list)
    proposed_status: list[dict[str, Any]] = field(default_factory=list)
    fault_gaps: list[dict[str, str]] = field(default_factory=list)

    @property
    def defects(self) -> int:
        return len(self.evidence)

    @property
    def tests_total(self) -> int:
        return len(self.tests)

    @property
    def tests_passing(self) -> int:
        return sum(1 for t in self.tests if t["status"] in STATUS_OK)

    def to_dict(self) -> dict[str, Any]:
        r = self.risk
        return {"id": r.id, "name": r.name, "trigger": r.trigger, "base_level": r.level, "level": self.level, "status": self.status,
                "impact": r.impact, "mitigation": r.mitigation, "evidence": [e.to_dict() for e in self.evidence],
                "context": [c.to_dict() for c in self.context[:12]], "tests": self.tests, "tests_total": self.tests_total,
                "tests_passing": self.tests_passing, "proposed": self.proposed_status, "fault_gaps": self.fault_gaps}


def _bump(level: str) -> str:
    return LEVELS[min(LEVELS.index(level) + 1, len(LEVELS) - 1)]


def _probe_evidence(r: Risk, ss: SourceSet | None, findings: list[Finding], fsm_issues: list[FsmIssue]) -> tuple[list[Evidence], list[Evidence]]:
    defects: list[Evidence] = []
    context: list[Evidence] = []
    for p in r.probes:
        t = p["type"]
        if t == "finding":
            rules = set(p["rules"])
            ff = re.compile(p["file"]) if p.get("file") else None
            fn = re.compile(p["func"]) if p.get("func") else None
            for f in findings:
                if f.rule_id not in rules or SEV_RANK[f.severity] < SEV_RANK["LOW"]:
                    continue
                if ff and not ff.search(f.file):
                    continue
                if fn and not fn.search(f.function or ""):
                    continue
                defects.append(Evidence("finding", f"{f.rule_id}: {f.title}", f.severity, f.file, f.line, f.rule_id))
        elif t == "fsm":
            codes = set(p["codes"])
            for i in fsm_issues:
                if i.code in codes and (not p.get("fsm") or i.fsm == p["fsm"]) and SEV_RANK[i.severity] >= SEV_RANK["MEDIUM"]:
                    defects.append(Evidence("fsm", f"[{i.fsm}] {i.code}: {i.title}", i.severity, i.file, i.line, i.code))
        elif ss is None:
            continue
        elif t in ("present", "defect", "absent"):
            fre = re.compile(p.get("files", ".*"))
            rx = re.compile(p["regex"])
            hits: list[tuple[str, int]] = []
            for sf in list(ss.c_files) + list(ss.h_files):
                if not fre.search(sf.rel):
                    continue
                for m in rx.finditer(sf.code):
                    hits.append((sf.rel, sf.line_of(m.start())))
            if t == "present":
                for f_, l_ in hits[:12]:
                    context.append(Evidence("context", p["label"], "INFO", f_, l_, defect=False))
                if not hits:
                    context.append(Evidence("context", f"{p['label']}: none found", "INFO", defect=False))
            elif t == "defect":
                for f_, l_ in hits:
                    defects.append(Evidence("defect-site", p["label"], p.get("severity", "MEDIUM"), f_, l_))
            elif t == "absent" and not hits:
                defects.append(Evidence("missing-mitigation", p["label"], p.get("severity", "MEDIUM")))
    # de-duplicate (same text+file+line)
    seen: set[tuple] = set()
    out = []
    for e in defects:
        k = (e.text, e.file, e.line)
        if k not in seen:
            seen.add(k)
            out.append(e)
    out.sort(key=lambda e: -SEV_RANK.get(e.severity, 0))
    return out, context


def assess_risks(ss: SourceSet | None, findings: list[Finding], fsm_issues: list[FsmIssue], tests: Iterable[TestSpec],
                 results: dict[str, str]) -> list[Assessment]:
    """results: test_id -> last status (from this run or imported history)."""
    tests = list(tests)
    faults = faults_by_id()
    out: list[Assessment] = []
    for r in RISKS:
        defects, context = _probe_evidence(r, ss, findings, fsm_issues)
        rx = re.compile(r.sim_match) if r.sim_match else None
        linked = []
        for t in tests:
            by_tag = r.id in t.covers or any(c.startswith(r.id + "/") for c in t.covers)
            by_title = bool(rx and t.backend in ("sim", "import", "hostc") and rx.search(f"{t.name} {t.title}"))
            if by_tag or by_title:
                linked.append({"test_id": t.test_id, "title": t.title or t.name, "backend": t.backend, "kind": t.kind,
                               "status": results.get(t.test_id, "not-run"), "via": "tag" if by_tag else "title"})
        # static/model gates prove the code *looks* right; only dynamic tests count as behavioural coverage of a risk
        dynamic = [t for t in linked if t["kind"] not in ("static", "model")]
        passing = sum(1 for t in dynamic if t["status"] in STATUS_OK)
        failing = sum(1 for t in linked if t["status"] in STATUS_BAD)
        top = max((SEV_RANK.get(e.severity, 0) for e in defects), default=0)
        if failing:
            status = "failing"
        elif not defects:
            status = "covered" if passing else "untested"
        else:
            status = "partially-mitigated" if passing >= 2 else "exposed"
        level = r.level
        if defects and top >= SEV_RANK["HIGH"] and passing < 2:
            level = _bump(level)
        realized = {c for t in tests for c in t.covers}
        proposed = [{"id": p.id, "title": p.title, "kind": p.kind, "how": p.how, "implemented": p.id in realized} for p in r.proposed]
        gaps = []
        for fid in r.faults:
            f = faults.get(fid)
            if f and f.support != "full":
                gaps.append({"fault": fid, "name": f.name, "note": f.gap_note})
        out.append(Assessment(r, level, status, defects, context, linked, proposed, gaps))
    return out
