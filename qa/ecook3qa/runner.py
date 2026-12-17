"""Test execution: discovery, prioritisation, parallel runs with failure isolation, retries and flaky detection."""
from __future__ import annotations

import hashlib
import os
import re
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass, field
from pathlib import Path

from .sim import FAIL_KINDS, PASS_KINDS, Sim, parse_output


@dataclass
class TestResult:
    test_id: str
    title: str = ""
    status: str = "error"            # pass | fail | flaky | timeout | error
    checks_passed: int = 0
    checks_failed: int = 0
    known: int = 0
    duration_s: float = 0.0
    attempts: int = 0
    output_path: str = ""
    failures: list = field(default_factory=list)
    monitor: dict = field(default_factory=dict)
    info: list = field(default_factory=list)
    checks: list = field(default_factory=list)


def priority_of(cfg, test_id: str) -> str:
    pr = cfg.raw.get("priorities", {})
    if any(test_id.startswith(p) for p in pr.get("P1_prefixes", [])):
        return "P1"
    if any(test_id.startswith(p) for p in pr.get("P3_prefixes", [])):
        return "P3"
    return "P2"


def group_of(test_id: str) -> str:
    m = re.match(r"([A-Z]+[0-9]*)", test_id)
    return m.group(1) if m else test_id


def fingerprint(*parts) -> str:
    norm = "|".join(re.sub(r"\d+", "#", str(p)) for p in parts)
    return hashlib.sha1(norm.encode()).hexdigest()[:12]


def prioritise(cfg, db, test_ids, impacted=()):
    """Failing-last-time first, then impacted by the change, then P1, P2, P3; longest first inside a tier."""
    impacted = set(impacted)
    def key(t):
        last = db.last_status(t) if db else None
        tier = 0 if last in ("fail", "timeout", "error", "flaky") else 1 if t in impacted else 2
        prio = {"P1": 0, "P2": 1, "P3": 2}[priority_of(cfg, t)]
        dur = db.avg_duration(t) if db else 0.0
        return (tier, prio, -dur, t)
    return sorted(test_ids, key=key)


def classify(test_id, rc, out, timed_out) -> TestResult:
    r = TestResult(test_id=test_id)
    blocks = parse_output(out)
    for b in blocks:
        r.title = r.title or b.title
        r.monitor = b.monitor or r.monitor
        r.info += b.info
        for c in b.checks:
            r.checks.append({"kind": c.kind, "what": c.what, "detail": c.detail})
            if c.kind in PASS_KINDS:
                r.checks_passed += 1
            elif c.kind in FAIL_KINDS:
                r.checks_failed += 1
                r.failures.append({"kind": c.kind, "check": c.what, "detail": c.detail[:2000],
                                   "fingerprint": fingerprint(test_id, c.what)})
            else:
                r.known += 1
    if timed_out:
        r.status = "timeout"
        r.failures.append({"kind": "TIMEOUT", "check": "scenario did not finish", "detail": out[-500:], "fingerprint": fingerprint(test_id, "timeout")})
    elif not blocks or "Summary:" not in out:
        r.status = "error"
        r.failures.append({"kind": "CRASH", "check": f"simulation ended abnormally (exit {rc})", "detail": out[-1500:],
                           "fingerprint": fingerprint(test_id, "crash")})
    elif r.checks_failed:
        r.status = "fail"
    else:
        r.status = "pass"
    return r


def _safe(test_id: str) -> str:
    return re.sub(r"[^A-Za-z0-9_.-]", "_", test_id)


def run_tests(cfg, sim: Sim, test_ids, run_dir: Path, workers=0, retries=1, timeout=None, progress=None) -> list:
    timeout = timeout or cfg.sim("scenario_timeout_s", 900)
    workers = workers or cfg.sim("workers", 0) or max(1, (os.cpu_count() or 2))
    out_dir = run_dir / "out"
    out_dir.mkdir(parents=True, exist_ok=True)

    def one(tid):
        attempts, first = 0, None
        while True:
            attempts += 1
            rc, out, dur, to = sim.run(tid, timeout, gcov_dir=run_dir / "gcov" / _safe(tid))
            res = classify(tid, rc, out, to)
            res.attempts, res.duration_s = attempts, round(dur, 2)
            path = out_dir / f"{_safe(tid)}{'' if attempts == 1 else f'.try{attempts}'}.txt"
            path.write_text(out)
            res.output_path = str(path)
            if first is None:
                first = res
            if res.status == "pass" or attempts > retries or res.status == "timeout":
                break
        if first.status != "pass" and res.status == "pass":
            res.status = "flaky"          # failed, then passed on retry: deterministic sim, so worth a look
            res.failures = first.failures
        return res

    results = []
    with ThreadPoolExecutor(max_workers=workers) as ex:
        futs = {ex.submit(one, t): t for t in test_ids}
        for f in as_completed(futs):
            r = f.result()
            results.append(r)
            if progress:
                progress(r, len(results), len(test_ids))
    order = {t: i for i, t in enumerate(test_ids)}
    return sorted(results, key=lambda r: order.get(r.test_id, 1 << 30))
