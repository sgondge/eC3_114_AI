"""Test orchestration: discover -> filter -> prioritise -> run per backend (parallel, isolated, retried) -> outcomes."""
from __future__ import annotations

import re
import time
from dataclasses import dataclass, field
from typing import Any, Callable

from ..config import Config
from ..models import TestOutcome, TestSpec
from .backends import BACKENDS, CTestBackend, RunCtx
from .discover import discover_all
from .priority import order
from .simparse import import_sim_results


@dataclass
class ExecResult:
    specs: list[TestSpec]
    outcomes: list[TestOutcome]
    unavailable: dict[str, str] = field(default_factory=dict)
    imported_files: list[str] = field(default_factory=list)
    duration_s: float = 0.0
    order: list[str] = field(default_factory=list)

    def by_id(self) -> dict[str, TestOutcome]:
        return {o.test_id: o for o in self.outcomes}

    def counts(self) -> dict[str, int]:
        c: dict[str, int] = {}
        for o in self.outcomes:
            if o.backend == "import":
                c["imported"] = c.get("imported", 0) + 1
                continue
            c[o.status] = c.get(o.status, 0) + 1
        return c


def select(specs: list[TestSpec], *, pattern: str | None = None, backends: list[str] | None = None, kinds: list[str] | None = None,
           only_ids: set[str] | None = None) -> list[TestSpec]:
    rx = re.compile(pattern) if pattern else None
    out = []
    for s in specs:
        if backends and s.backend not in backends:
            continue
        if kinds and s.kind not in kinds:
            continue
        if only_ids is not None and s.test_id not in only_ids:
            continue
        if rx and not rx.search(f"{s.test_id} {s.title}"):
            continue
        out.append(s)
    return out


def discover(cfg: Config) -> list[TestSpec]:
    specs = discover_all(cfg)
    ctx = RunCtx(cfg)
    specs += CTestBackend().discover(ctx)
    return specs


def execute(cfg: Config, specs: list[TestSpec], *, priority_inputs: dict[str, dict[str, Any]] | None = None, changed: list[str] | None = None,
            log: Callable[[str], None] = lambda m: None, workers: int | None = None, retries: int | None = None, timeout_s: int | None = None,
            run_sim: bool = True) -> ExecResult:
    t0 = time.time()
    ctx = RunCtx(cfg, workers=workers or int(cfg.get("testing.workers", 4)), timeout_s=timeout_s or int(cfg.get("testing.timeout_s", 600)),
                 retries=retries if retries is not None else int(cfg.get("testing.retries", 1)), log=log)
    ordered = order(specs, priority_inputs or {}, changed or [])
    res = ExecResult(specs=specs, outcomes=[], order=[s.test_id for s in ordered])
    by_backend: dict[str, list[TestSpec]] = {}
    for s in ordered:
        by_backend.setdefault(s.backend, []).append(s)

    # fast, high-signal backends first; the (slow) simulator last
    for name in [n for n in ("pytest", "hostc", "ctest", "sim") if n in by_backend]:
        be = BACKENDS[name]
        group = by_backend[name]
        ok, why = be.available(ctx)
        if name == "sim" and not run_sim:
            ok, why = False, "skipped by request (--no-sim)"
        if not ok:
            res.unavailable[name] = why
            if name == "sim":
                imported, files = import_sim_results(cfg)
                res.imported_files = files
                known = {s.test_id for s in group}
                res.outcomes += [o for o in imported if o.test_id in known]
                have = {o.test_id for o in res.outcomes}
                res.outcomes += [TestOutcome(s.test_id, "skipped", 0, 1, False, f"not run here: {why}", "", "sim") for s in group if s.test_id not in have]
            else:
                res.outcomes += [TestOutcome(s.test_id, "skipped", 0, 1, False, f"backend unavailable: {why}", "", name) for s in group]
            continue
        log(f"backend {name}: {len(group)} tests")
        try:
            res.outcomes += be.run(group, ctx)
        except Exception as e:                       # a backend crash must not abort the whole run
            res.outcomes += [TestOutcome(s.test_id, "error", 0, 1, False, f"backend crashed: {e}", "", name) for s in group]
    res.duration_s = round(time.time() - t0, 2)
    return res
