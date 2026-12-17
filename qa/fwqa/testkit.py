"""Helpers imported by generated and hand-written pytest suites.

    from fwqa import testkit
    res = testkit.analysis()           # cached AnalysisResult (re-run automatically when the sources changed)
    model = testkit.fsm("ui")
"""
from __future__ import annotations

import os
import threading
from pathlib import Path

from .analysis.run import AnalysisResult, run_analysis, source_digest
from .config import Config, load_config
from .fsm.model import FsmModel

_lock = threading.Lock()
_cache: dict[str, AnalysisResult] = {}


def config() -> Config:
    return load_config(os.environ.get("FWQA_CONFIG") or None)


def cache_path(cfg: Config) -> Path:
    return cfg.data_path("last_analysis.json")


def analysis(cfg: Config | None = None, *, refresh: bool = False) -> AnalysisResult:
    cfg = cfg or config()
    key = str(cfg.path)
    with _lock:
        if not refresh and key in _cache:
            return _cache[key]
        p = cache_path(cfg)
        if not refresh and p.exists():
            try:
                res = AnalysisResult.load(p)
                if res.source_digest == source_digest(cfg):
                    _cache[key] = res
                    return res
            except Exception:
                pass
        res = run_analysis(cfg)
        res.save(p)
        _cache[key] = res
        return res


def fsm(name: str, cfg: Config | None = None) -> FsmModel:
    for m in analysis(cfg).fsm_models:
        if m.name == name:
            return m
    raise KeyError(f"no FSM named {name!r}")


def risk_assessments(cfg: Config | None = None):
    """Risk assessment from static evidence only (no test results): used by the generated risk gates."""
    from .risks import assess_risks
    from .sourceset import SourceSet
    cfg = cfg or config()
    r = analysis(cfg)
    ss = r.sets.get("AP")
    if ss is None:
        tgt = next(t for t in cfg.get("target", []) if t["name"] == "AP")
        ss = SourceSet.for_target(cfg, tgt)
    return assess_risks(ss, r.findings, r.fsm_issues, [], {})


def fingerprints(cfg: Config | None = None) -> set[str]:
    r = analysis(cfg)
    return {f.fingerprint for f in r.findings} | {i.fingerprint for i in r.fsm_issues}
