"""One call that performs the complete static analysis of the firmware and returns a serialisable result."""
from __future__ import annotations

import hashlib
import json
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable

from ..config import Config
from ..fsm import extract_all, validate
from ..fsm.model import FsmModel
from ..models import Finding, FsmIssue
from ..monitor import Metric, metrics_to_findings, parse_map
from ..sourceset import SourceSet
from .engine import AnalysisEngine


@dataclass
class AnalysisResult:
    findings: list[Finding] = field(default_factory=list)
    fsm_models: list[FsmModel] = field(default_factory=list)
    fsm_issues: list[FsmIssue] = field(default_factory=list)
    metrics: list[Metric] = field(default_factory=list)
    stats: dict[str, Any] = field(default_factory=dict)
    source_digest: str = ""
    generated_at: float = 0.0
    sets: dict[str, SourceSet] = field(default_factory=dict, repr=False)      # not serialised

    def to_dict(self) -> dict[str, Any]:
        return {"generated_at": self.generated_at, "source_digest": self.source_digest, "stats": self.stats,
                "findings": [f.to_dict() for f in self.findings], "fsm_models": [m.to_dict() for m in self.fsm_models],
                "fsm_issues": [i.to_dict() for i in self.fsm_issues], "metrics": [m.to_dict() for m in self.metrics]}

    @classmethod
    def from_dict(cls, d: dict[str, Any]) -> "AnalysisResult":
        return cls(findings=[Finding(**f) for f in d.get("findings", [])], fsm_models=[FsmModel.from_dict(m) for m in d.get("fsm_models", [])],
                   fsm_issues=[FsmIssue(**i) for i in d.get("fsm_issues", [])], metrics=[Metric(**m) for m in d.get("metrics", [])],
                   stats=d.get("stats", {}), source_digest=d.get("source_digest", ""), generated_at=d.get("generated_at", 0.0))

    def save(self, path: Path) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(self.to_dict(), indent=1), encoding="utf-8")

    @classmethod
    def load(cls, path: Path) -> "AnalysisResult":
        return cls.from_dict(json.loads(path.read_text(encoding="utf-8")))


def source_digest(cfg: Config) -> str:
    """Hash of every analysed file's size+mtime (cheap) plus the config digest: used to decide whether a cached analysis is still valid."""
    h = hashlib.sha1(cfg.digest().encode())
    for tgt in cfg.get("target", []):
        try:
            ss = SourceSet.for_target(cfg, tgt)
        except Exception:
            continue
        for sf in sorted(list(ss.c_files) + list(ss.h_files), key=lambda s: s.rel):
            st = sf.path.stat()
            h.update(f"{sf.rel}:{st.st_size}:{int(st.st_mtime)}".encode())
    return h.hexdigest()[:16]


def run_analysis(cfg: Config, *, external: bool = False, only_rules: set[str] | None = None, log: Callable[[str], None] = lambda m: None) -> AnalysisResult:
    t0 = time.time()
    res = AnalysisResult(generated_at=time.time())
    engine = AnalysisEngine(cfg)
    for tgt in cfg.get("target", []):
        ss = SourceSet.for_target(cfg, tgt)
        res.sets[tgt["name"]] = ss
        log(f"analysing {tgt['name']}: {len(ss.c_files)} C files, {len(ss.functions)} functions")
        res.findings += engine.run_target(ss, only_rules)
        mp = tgt.get("map_file")
        if mp:
            ms = parse_map(cfg.abs(mp), cfg, tgt["name"])
            snap = cfg.qa_dir / f"map_snapshot.{tgt['name']}.json"
            if ms:                                                     # keep the last real linker numbers for machines without a Keil build
                snap.write_text(json.dumps({"saved": time.strftime("%Y-%m-%d"), "metrics": [m.to_dict() for m in ms]}, indent=1), encoding="utf-8", newline="\n")
            elif snap.exists():
                d = json.loads(snap.read_text(encoding="utf-8"))
                ms = [Metric(**{**m, "note": (m.get("note") or "") + f" [from linker-map snapshot of {d['saved']}]"}) for m in d["metrics"]]
                log(f"{tgt['name']}: no linker map here, using snapshot of {d['saved']}")
            res.metrics += ms
            res.findings += metrics_to_findings(ms, tgt["name"])
    if external:
        log("running external tools (cppcheck / clang-tidy)")
        res.findings += engine.run_external()
    # state machines
    res.fsm_models = extract_all(cfg, res.sets)
    for m in res.fsm_models:
        spec = next((s for s in cfg.get("fsm", []) if s["name"] == m.name), {})
        res.fsm_issues += validate(m, res.sets[spec.get("target", "AP")])
    res.findings.sort(key=lambda f: (-["INFO", "LOW", "MEDIUM", "HIGH", "CRITICAL"].index(f.severity), f.file, f.line))
    res.source_digest = source_digest(cfg)
    res.stats = {"seconds": round(time.time() - t0, 2), "findings": len(res.findings), "fsm_issues": len(res.fsm_issues),
                 "files": {n: len(s.c_files) for n, s in res.sets.items()}, "functions": {n: len(s.functions) for n, s in res.sets.items()}}
    return res
