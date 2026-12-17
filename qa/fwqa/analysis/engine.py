"""Static analysis engine: rule registry, execution, suppression and triage."""
from __future__ import annotations

import json
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Iterable, Iterator

from ..clex import Function, SourceFile
from ..config import Config
from ..models import Finding, SEV_RANK, make_fingerprint
from ..sourceset import SourceSet

RuleFn = Callable[["Ctx"], Iterable[Finding]]


@dataclass
class RuleMeta:
    id: str
    title: str
    category: str
    severity: str
    root_cause: str
    risk_impact: str
    recommendation: str
    fn: RuleFn | None = None


REGISTRY: dict[str, RuleMeta] = {}


def rule(id: str, title: str, category: str, severity: str, root_cause: str, risk_impact: str, recommendation: str):
    def deco(fn: RuleFn) -> RuleFn:
        REGISTRY[id] = RuleMeta(id, title, category, severity, root_cause, risk_impact, recommendation, fn)
        return fn
    return deco


class Ctx:
    """Everything a rule needs for one build target."""

    def __init__(self, cfg: Config, ss: SourceSet) -> None:
        self.cfg = cfg
        self.ss = ss

    def functions(self) -> Iterator[tuple[SourceFile, Function, str, int]]:
        for sf in self.ss.c_files:
            for fn in sf.functions:
                yield sf, fn, sf.body(fn), sf.body_offset(fn)

    def finding(self, rule_id: str, sf: SourceFile, off: int, fn: Function | None = None, *, severity: str | None = None,
                title: str | None = None, description: str = "", root_cause: str | None = None,
                impact: str | None = None, fix: str | None = None, confidence: str = "medium", snippet: str | None = None,
                key: str | None = None, line: int | None = None, tags: list[str] | None = None) -> Finding:
        m = REGISTRY[rule_id]
        ln = line if line is not None else sf.line_of(off)
        snip = snippet if snippet is not None else sf.raw_line(ln).strip()
        return Finding(
            rule_id=rule_id, severity=severity or m.severity, title=title or m.title, description=description or m.title,
            root_cause=root_cause or m.root_cause, risk_impact=impact or m.risk_impact, recommendation=fix or m.recommendation,
            file=sf.rel, function=fn.name if fn else self.ss.function_at(sf.rel, ln), line=ln, category=m.category,
            confidence=confidence, snippet=snip, target=self.ss.name, tags=tags or [],
            fingerprint="" if key is None else make_fingerprint(rule_id, sf.rel, key))


# ----------------------------------------------------------------------------------------------------
_IGNORE_RE = re.compile(r"fwqa-ignore\s*:\s*((?:[A-Z][A-Z0-9_]*|\*)(?:\s*,\s*(?:[A-Z][A-Z0-9_]*|\*))*)")


def inline_suppressed(sf: SourceFile, f: Finding) -> bool:
    for ln in (f.line, f.line - 1):
        if ln < 1:
            continue
        m = _IGNORE_RE.search(sf.raw_line(ln))
        if m:
            ids = {x.strip() for x in m.group(1).split(",")}
            if f.rule_id in ids or "*" in ids:
                return True
    return False


class Triage:
    """Human decisions on findings (false positive / accepted risk); persisted so the agent learns."""

    def __init__(self, path: Path) -> None:
        self.path = path
        self.data: dict[str, dict] = {}
        if path.exists():
            try:
                self.data = json.loads(path.read_text(encoding="utf-8"))
            except Exception:
                self.data = {}

    def status(self, fp: str) -> str | None:
        return (self.data.get(fp) or {}).get("status")

    def mark(self, fp: str, status: str, note: str = "", meta: dict | None = None) -> None:
        self.data[fp] = {"status": status, "note": note, **(meta or {})}
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.path.write_text(json.dumps(self.data, indent=2, sort_keys=True), encoding="utf-8")


class AnalysisEngine:
    def __init__(self, cfg: Config) -> None:
        self.cfg = cfg
        from . import rules  # noqa: F401  (registers rules)
        self.triage = Triage(cfg.data_path("triage.json"))

    def run_target(self, ss: SourceSet, only: set[str] | None = None) -> list[Finding]:
        ctx = Ctx(self.cfg, ss)
        out: list[Finding] = []
        disabled = set(self.cfg.get("analysis.disable", []))
        for rid, meta in sorted(REGISTRY.items()):
            if (only and rid not in only) or rid in disabled or meta.fn is None:
                continue
            try:
                out.extend(meta.fn(ctx))
            except Exception as exc:                         # one broken rule must never kill the run
                out.append(Finding(
                    rule_id="FWQA-INTERNAL", severity="INFO", title=f"rule {rid} crashed", description=repr(exc),
                    root_cause="analysis engine defect", risk_impact="rule produced no results",
                    recommendation="fix the rule", file="qa/fwqa/analysis/rules.py", category="tooling"))
        return self.postprocess(ss, out)

    def postprocess(self, ss: SourceSet, findings: list[Finding]) -> list[Finding]:
        seen: set[str] = set()
        keep: list[Finding] = []
        for f in findings:
            sf = ss.files.get(f.file)
            if sf is not None and inline_suppressed(sf, f):
                continue
            st = self.triage.status(f.fingerprint)
            if st in ("false_positive", "accepted"):
                continue
            if f.fingerprint in seen:
                continue
            seen.add(f.fingerprint)
            if f.function and f.source == "fwqa" and f.rule_id != "DEAD001" and f.function in ss.functions \
                    and f.function not in ss.live_functions and SEV_RANK[f.severity] > SEV_RANK["INFO"]:
                f.description += " (Function is not reachable from main or any interrupt: unused vendor/legacy code, severity capped.)"
                f.severity, f.confidence = "INFO", "low"
                f.tags.append("unreachable")
            keep.append(f)
        keep.sort(key=lambda x: (-SEV_RANK[x.severity], x.file, x.line))
        return keep

    def run_all(self, only: set[str] | None = None, targets: list[str] | None = None, *, external: bool = False) -> list[Finding]:
        out: list[Finding] = []
        for tgt in self.cfg.get("target", []):
            if targets and tgt["name"] not in targets:
                continue
            ss = SourceSet.for_target(self.cfg, tgt)
            out.extend(self.run_target(ss, only))
        if external:
            out.extend(self.run_external())
        return out

    def run_external(self) -> list[Finding]:
        from .external import run_cppcheck, run_clang_tidy
        out: list[Finding] = []
        out.extend(run_cppcheck(self.cfg))
        out.extend(run_clang_tidy(self.cfg))
        return out
