"""Test generation: everything the agent writes into qa/generated/ (never edit by hand)."""
from __future__ import annotations

from typing import Any, Callable

from ..analysis.run import AnalysisResult
from ..config import Config
from ..db import Store
from .fsm_tests import generate_fsm_tests
from .gates import generate_gates
from .guards import generate_guards
from .history import generate_tripwires


def generate_all(cfg: Config, store: Store, res: AnalysisResult, *, update_golden: bool = False, update_baseline: bool = False,
                 history: bool = True, log: Callable[[str], None] = lambda m: None) -> dict[str, Any]:
    out: dict[str, Any] = {}
    (cfg.generated_dir / "__init__.py").parent.mkdir(parents=True, exist_ok=True)
    init = cfg.generated_dir / "__init__.py"
    if not init.exists():
        init.write_text("", encoding="utf-8")
    out["fsm"] = generate_fsm_tests(cfg, res, update_golden=update_golden)
    out["gates"] = generate_gates(cfg, res, update_baseline=update_baseline)
    out["guards"] = generate_guards(cfg, store)
    if history:
        try:
            out["history"] = generate_tripwires(cfg)
        except Exception as e:                      # git problems must never block the pipeline
            out["history"] = {"error": str(e)}
    log("generated: " + ", ".join(f"{k}={v}" for k, v in out.items()))
    return out
