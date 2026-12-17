"""The agent: one `Agent.run()` performs analyse -> record -> generate -> test -> assess -> learn -> report."""
from __future__ import annotations

import platform
import re
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable

from . import __version__, vcs
from .analysis.run import AnalysisResult, run_analysis
from .config import Config
from .db import Store
from .faults import FAULTS
from .fsm import to_dot, to_mermaid, to_svg
from .generate import generate_all
from .learn import learn
from .learn.engine import event_coverage, scenario_corpus
from .models import Finding, FsmIssue, SEV_RANK, STATUS_BAD, STATUS_OK, TestOutcome, TestSpec, make_fingerprint, sev_at_least
from .monitor import Metric, analyze_trace, load_trace
from .report import write_reports
from .risks import assess_risks
from .testing import discover, execute, select


@dataclass
class RunOptions:
    trigger: str = "manual"
    external: bool = False             # cppcheck / clang-tidy
    run_tests: bool = True
    run_sim: bool = True
    generate: bool = True
    history: bool = True               # mine git fix commits into tripwire tests
    pattern: str | None = None
    backends: list[str] | None = None
    kinds: list[str] | None = None
    update_golden: bool = False
    update_baseline: bool = False
    trace: Path | None = None
    formats: tuple[str, ...] = ("html", "md", "json")
    workers: int | None = None
    retries: int | None = None
    only_changed: bool = False         # run only tests related to files changed since the last run (plus failing ones)
    fail_on_new: str = "HIGH"          # gate: new finding/FSM issue at or above this severity fails the run


@dataclass
class RunOutcome:
    run_id: int
    passed: bool
    exit_code: int
    payload: dict[str, Any]
    paths: dict[str, Path]


def _fw_version(cfg: Config) -> str | None:
    """Highest version heading in the changelog (headings are not guaranteed to be in descending order)."""
    best: tuple[int, ...] | None = None
    for rel in ("docs/CHANGELOG.md", "CHANGELOG.md"):
        p = cfg.root / rel
        if p.exists():
            for m in re.finditer(r"^##\s*\[?(?:Unreleased\]?\s*[-:]\s*)?v?(\d+\.\d+\.\d+(?:\.\d+)?)", p.read_text(encoding="utf-8", errors="replace"), re.M):
                v = tuple(int(x) for x in m.group(1).split("."))
                if best is None or v > best:
                    best = v
    return ".".join(map(str, best)) if best else None

def _fsm_payload(m, issues: list[FsmIssue], drift: bool) -> dict[str, Any]:
    mine = [i for i in issues if i.fsm == m.name]
    rows = []
    for e in sorted(m.edges, key=lambda e: (e.src, e.event, e.dst, e.line)):
        rows.append((e.src, e.event, e.dst, e.certainty, f"{e.file}:{e.line}"))
    return {"name": m.name, "description": m.description, "states": m.states, "edges": len(m.edges), "digest": m.digest(), "drift": drift,
            "issues": [i.to_dict() for i in mine], "svg": to_svg(m, mine), "mermaid": to_mermaid(m, mine), "dot": to_dot(m, mine), "table": rows}


def parse_lcov(path: Path) -> tuple[int, int, int, int]:
    """(lines_hit, lines_found, funcs_hit, funcs_found) from an lcov .info file."""
    lh = lf = fh = ff = 0
    for ln in path.read_text(encoding="utf-8", errors="replace").splitlines():
        if ln.startswith("LH:"):
            lh += int(ln[3:])
        elif ln.startswith("LF:"):
            lf += int(ln[3:])
        elif ln.startswith("FNH:"):
            fh += int(ln[4:])
        elif ln.startswith("FNF:"):
            ff += int(ln[4:])
    return lh, lf, fh, ff


class Agent:
    def __init__(self, cfg: Config, log: Callable[[str], None] | None = None) -> None:
        self.cfg = cfg
        self.log = log or (lambda m: print(f"[fwqa] {m}", file=sys.stderr, flush=True))

    # ------------------------------------------------------------------------------------------------------------------------------
    def run(self, opt: RunOptions | None = None) -> RunOutcome:
        opt = opt or RunOptions()
        cfg, log = self.cfg, self.log
        t_start = time.time()
        store = Store(cfg.db_path)
        try:
            return self._run(cfg, store, opt, log, t_start)
        finally:
            store.close()

    def _run(self, cfg: Config, store: Store, opt: RunOptions, log: Callable[[str], None], t_start: float) -> RunOutcome:
        git = vcs.info(cfg.root)
        prev_row = store.recent_runs(1)
        prev_commit = prev_row[0]["git_commit"] if prev_row else None
        changed = vcs.changed_files(cfg.root, prev_commit)
        run_id = store.begin_run(trigger=opt.trigger, git=git, changed=changed)
        baseline_run = store.previous_run(run_id) is None
        status = "error"
        try:
            # 1. static analysis + state machines + linker map --------------------------------------------------------------------
            res = run_analysis(cfg, external=opt.external, log=log)
            if opt.trace:
                rows = load_trace(opt.trace)
                tm, tf = analyze_trace(rows, cfg, source=str(opt.trace.name))
                res.metrics += tm
                res.findings += tf
            from .analysis.run import source_digest
            res.save(cfg.data_path("last_analysis.json"))
            fnd_ev = store.record_findings(run_id, res.findings)
            fsm_ev = store.record_fsm_issues(run_id, res.fsm_issues)
            new_fps = set(fnd_ev["new"])
            drift: dict[str, bool] = {}
            for m in res.fsm_models:
                old = store.record_fsm_snapshot(run_id, m.name, m.digest(), len(m.states), len(m.edges), m.to_dict())
                drift[m.name] = old is not None
            for m in res.metrics:
                store.record_metric(run_id, m.name, m.value, m.unit, m.limit, m.status, m.note)
            # 2. bug database -------------------------------------------------------------------------------------------------------
            min_sev = cfg.get("analysis.bug_min_severity", "HIGH")
            # A tracked bug is never closed just because its severity was re-rated below the threshold: it closes only when the finding is gone.
            known = {b["fingerprint"] for b in store.bugs()}
            wanted = lambda sev, fp: sev_at_least(sev, min_sev) or fp in known  # noqa: E731
            internal = [f for f in res.findings if wanted(f.severity, f.fingerprint) and f.source in ("fwqa", "fwqa-monitor")]
            external = [f for f in res.findings if wanted(f.severity, f.fingerprint) and f.source not in ("fwqa", "fwqa-monitor")]
            cand = lambda f: {"fingerprint": f.fingerprint, "rule_id": f.rule_id, "severity": f.severity, "title": f.title, "description": f.description,  # noqa: E731
                              "root_cause": f.root_cause, "risk_impact": f.risk_impact, "recommendation": f.recommendation, "file": f.file,
                              "function": f.function, "line": f.line, "category": None}
            bug_ev = store.sync_bugs(run_id, "finding", [cand(f) for f in internal])
            if opt.external:
                ev2 = store.sync_bugs(run_id, "external", [cand(f) for f in external])
                for k in ("opened", "reopened", "fixed"):
                    bug_ev[k] += ev2[k]
            fsm_cands = [{"fingerprint": i.fingerprint, "rule_id": i.code, "severity": i.severity, "title": f"[{i.fsm}] {i.title}", "description": i.description,
                          "root_cause": "state-machine structure", "risk_impact": "stove can become unresponsive or unrecoverable without a reset",
                          "recommendation": i.recommendation, "file": i.file, "function": i.state or i.event, "line": i.line, "category": "state-machine"}
                         for i in res.fsm_issues if wanted(i.severity, i.fingerprint)]
            ev3 = store.sync_bugs(run_id, "fsm", fsm_cands)
            for k in ("opened", "reopened", "fixed"):
                bug_ev[k] += ev3[k]
            # 3. test generation ---------------------------------------------------------------------------------------------------------
            gen: dict[str, Any] = {}
            if opt.generate:
                gen = generate_all(cfg, store, res, update_golden=opt.update_golden, update_baseline=opt.update_baseline, history=opt.history, log=log)
            # 4. tests --------------------------------------------------------------------------------------------------------------------
            specs = discover(cfg)
            store.sync_test_cases(run_id, specs)
            ex = None
            outcomes: list[TestOutcome] = []
            unavailable: dict[str, str] = {}
            tev = {"new_failures": [], "fixed": [], "still_failing": [], "flaky": []}
            if opt.run_tests:
                chosen = select(specs, pattern=opt.pattern, backends=opt.backends, kinds=opt.kinds)
                if opt.only_changed and changed:
                    pri = store.priority_inputs()
                    keep = {s.test_id for s in chosen if pri.get(s.test_id, {}).get("last_status") in STATUS_BAD or s.backend == "sim"
                            or any(c in changed or any(x.split(":", 1)[-1] in ch for ch in changed) for c in s.covers for x in [c])
                            or s.source in changed or s.test_id not in pri}
                    chosen = [s for s in chosen if s.test_id in keep]
                log(f"running {len(chosen)} of {len(specs)} tests")
                ex = execute(cfg, chosen, priority_inputs=store.priority_inputs(int(cfg.get("testing.history_priority_window", 20))), changed=changed,
                             log=log, workers=opt.workers, retries=opt.retries, run_sim=opt.run_sim)
                outcomes = ex.outcomes
                unavailable = ex.unavailable
                live = [o for o in outcomes if o.backend != "import"]
                tev = store.record_outcomes(run_id, outcomes)
                # failing tests become bugs, closed when they pass again
                tb = []
                for o in live:
                    if o.status in ("failed", "error") and not o.test_id.endswith("::<collection>") or o.status == "xpassed":
                        sp = next((s for s in specs if s.test_id == o.test_id), None)
                        tb.append({"fingerprint": make_fingerprint("test", o.test_id), "rule_id": "TEST", "severity": "HIGH" if (sp and sp.kind in ("regression", "fault", "stress")) else "MEDIUM",
                                   "title": f"test failing: {o.test_id}", "description": (o.message or "")[:500], "root_cause": "see test output",
                                   "risk_impact": "behaviour verified by this test is broken", "recommendation": "see the failing assertion",
                                   "file": sp.source if sp else "", "function": o.test_id, "line": 0, "category": None})
                ev4 = store.sync_bugs(run_id, "test", tb, complete=False)
                passed_ids = {o.test_id for o in live if o.status in STATUS_OK}
                for b in store.bugs("open"):
                    if b["origin"] == "test" and b["function"] in passed_ids:
                        store.set_bug_fields(b["bug_id"], status="fixed", closed_run=run_id)
                        ev4["fixed"].append(dict(b))
                for k in ("opened", "reopened", "fixed"):
                    bug_ev[k] += ev4[k]
            # 5. coverage, risks, faults ------------------------------------------------------------------------------------------------------
            results: dict[str, str] = {}
            for r in store.q("SELECT test_id, last_status FROM TestCases WHERE active=1"):
                results[r["test_id"]] = r["last_status"] or "not-run"
            for o in outcomes:
                results[o.test_id] = o.status
            ap = res.sets.get("AP")
            assessments = assess_risks(ap, res.findings, res.fsm_issues, specs, results)
            for a in assessments:
                store.record_risk(run_id, a.risk.id, a.level, a.defects, a.tests_total, a.tests_passing, a.status, a.to_dict())
            covered_risks = sum(1 for a in assessments if any(t["status"] in STATUS_OK and t["kind"] not in ("static", "model") for t in a.tests))
            store.record_coverage(run_id, "risk", "total", covered_risks, len(assessments), {a.risk.id: a.status for a in assessments})
            fault_rows = []
            spec_by_id = {s.test_id: s for s in specs}
            for f in FAULTS:
                rx = re.compile(f.existing) if f.existing else None
                linked = [s for s in specs if (rx and s.backend in ("sim", "import") and rx.search(f"{s.name} {s.title}")) or f"fault:{f.id}" in s.covers]
                passing = [s for s in linked if results.get(s.test_id) in STATUS_OK]
                fault_rows.append({**f.to_dict(), "tests_total": len(linked), "tests_passing": len(passing)})
            store.record_coverage(run_id, "fault", "total", sum(1 for r in fault_rows if r["tests_passing"]), len(fault_rows))
            cov, tot, _missing = event_coverage(res.fsm_models, scenario_corpus(cfg))
            store.record_coverage(run_id, "fsm_event", "total", cov, tot)
            lcov = cfg.data_path("coverage", "lcov.info")
            if lcov.exists():
                lh, lf, fh, ff = parse_lcov(lcov)
                store.record_coverage(run_id, "line", "total", lh, lf)
                store.record_coverage(run_id, "function", "total", fh, ff)
            # 6. learning ------------------------------------------------------------------------------------------------------------------------
            lr = learn(cfg, store, run_id, assessments=assessments, specs=specs, results=results, fsm_models=res.fsm_models)
            # 7. report ---------------------------------------------------------------------------------------------------------------------------
            payload = self._payload(cfg, store, run_id, git, changed, opt, res, specs, outcomes, ex, unavailable, tev, fnd_ev, fsm_ev, bug_ev, drift,
                                    assessments, fault_rows, lr, gen, new_fps, baseline_run, t_start)
            paths = write_reports(cfg, payload, opt.formats)
            for fmt, p in paths.items():
                store.record_report(run_id, fmt, str(p))
            status = "passed" if payload["summary"]["gate"]["passed"] else "failed"
            store.finish_run(run_id, status, {"gate": payload["summary"]["gate"], "tests": payload["summary"]["tests"], "findings": payload["summary"]["findings"],
                                              "seconds": round(time.time() - t_start, 1)})
            return RunOutcome(run_id, status == "passed", 0 if status == "passed" else 1, payload, paths)
        except BaseException as exc:
            store.finish_run(run_id, "error", {"error": repr(exc)})
            raise

    # ------------------------------------------------------------------------------------------------------------------------------------------
    def _payload(self, cfg, store, run_id, git, changed, opt, res: AnalysisResult, specs, outcomes, ex, unavailable, tev, fnd_ev, fsm_ev, bug_ev, drift,
                 assessments, fault_rows, lr, gen, new_fps, baseline_run, t_start) -> dict[str, Any]:
        spec_by_id = {s.test_id: s for s in specs}
        tests = []
        for o in sorted(outcomes, key=lambda o: o.test_id):
            sp = spec_by_id.get(o.test_id)
            tests.append({"test_id": o.test_id, "status": o.status, "duration_ms": o.duration_ms, "attempts": o.attempts, "flaky": o.flaky,
                          "message": o.message, "backend": o.backend, "kind": sp.kind if sp else "functional", "title": sp.title if sp else "",
                          "covers": sp.covers if sp else []})
        live = [o for o in outcomes if o.backend != "import"]
        live_ids = {o.test_id for o in live}
        imp = [o for o in outcomes if o.backend == "import"]
        cnt = lambda st: sum(1 for o in live if o.status == st)  # noqa: E731
        tsum = {"executed": len(live), "passed": cnt("passed"), "failed": cnt("failed"), "error": cnt("error"), "skipped": cnt("skipped"), "xfailed": cnt("xfailed"),
                "xpassed": cnt("xpassed"), "flaky": sum(1 for o in live if o.flaky), "imported": len(imp), "imported_failed": sum(1 for o in imp if o.status in STATUS_BAD),
                "total_discovered": len(specs)}
        by_sev: dict[str, int] = {}
        for f in res.findings:
            by_sev[f.severity] = by_sev.get(f.severity, 0) + 1
        findings = []
        for f in res.findings:
            d = f.to_dict()
            d["is_new"] = f.fingerprint in new_fps
            findings.append(d)
        high_fsm = sum(1 for i in res.fsm_issues if sev_at_least(i.severity, "HIGH"))
        open_bugs = store.bugs("open")
        bsum = {"open": len(open_bugs), "open_high": sum(1 for b in open_bugs if sev_at_least(b["severity"], "HIGH")), "opened": len(bug_ev["opened"]),
                "reopened": len(bug_ev["reopened"]), "fixed": len(bug_ev["fixed"])}
        # ---- gate -----------------------------------------------------------------------------------------------------------------------------
        reasons: list[str] = []
        ok = True
        bad_live = [o for o in live if o.status in STATUS_BAD and not o.test_id.endswith("::<collection>")] + [o for o in live if o.test_id.endswith("::<collection>")]
        if bad_live:
            ok = False
            reasons.append(f"{len(bad_live)} test(s) failed or errored: " + ", ".join(o.test_id.split("::", 1)[-1] for o in bad_live[:5]) + (" ..." if len(bad_live) > 5 else ""))
        if bug_ev["reopened"]:
            ok = False
            reasons.append(f"{len(bug_ev['reopened'])} previously fixed defect(s) came back (regression)")
        if not baseline_run:
            newf = [f for f in res.findings if f.fingerprint in new_fps and sev_at_least(f.severity, opt.fail_on_new)]
            newi = [i for i in res.fsm_issues if i.fingerprint in set(fsm_ev["new"]) and sev_at_least(i.severity, opt.fail_on_new)]
            if newf or newi:
                ok = False
                reasons.append(f"{len(newf)} new static finding(s) and {len(newi)} new state-machine issue(s) at {opt.fail_on_new} or above")
        else:
            reasons.append("baseline run: existing findings are recorded as the starting point; the gate fails only on test failures until the next run")
        if ok and not reasons:
            reasons.append("no failing tests, no new HIGH+ findings, no regressions")
        elif ok:
            reasons.insert(0, "no failing tests, no new HIGH+ findings, no regressions")
        if tsum["imported_failed"]:
            reasons.append(f"info: stored simulator result files report {tsum['imported_failed']} failing scenario(s) (not re-executed here; run the sim on Linux/CI)")
        if tsum["xfailed"]:
            reasons.append(f"info: {tsum['xfailed']} known-bug test(s) are expected failures (xfail) and will turn into hard regression tests when fixed")
        cov = store.coverage_delta(run_id)
        env = {"python": sys.version.split()[0], "platform": platform.platform(), "c_compiler": " ".join(cfg.find_c_compiler() or []) or "none",
               "cppcheck": cfg.find_tool("cppcheck") or "not found", "git": "yes" if git["available"] else "no", "database": str(cfg.db_path), "duration_s": round(time.time() - t_start, 1),
               "analysis_seconds": res.stats.get("seconds"), "analysed_files": res.stats.get("files"), "functions": res.stats.get("functions")}
        return {
            "meta": {"project": cfg.get("project.name", "firmware"), "run_id": run_id, "started_at": time.strftime("%Y-%m-%d %H:%M:%S"), "trigger": opt.trigger, "git": git,
                     "changed_files": changed, "fw_version": _fw_version(cfg), "agent_version": __version__},
            "summary": {"gate": {"passed": ok, "reasons": reasons}, "tests": tsum, "new_failures": [x for x in tev["new_failures"] if x in live_ids],
                        "fixed_failures": [x for x in tev["fixed"] if x in live_ids], "still_failing": [x for x in tev["still_failing"] if x in live_ids],
                        "findings": {"total": len(res.findings), "by_severity": by_sev, "new": len(fnd_ev["new"]), "fixed": len(fnd_ev["fixed"])},
                        "fsm": {"total": len(res.fsm_issues), "high": high_fsm, "new": len(fsm_ev["new"]), "fixed": len(fsm_ev["fixed"])},
                        "bugs": bsum, "coverage": cov},
            "tests": tests, "findings": findings,
            "fsm": [_fsm_payload(m, res.fsm_issues, drift.get(m.name, False)) for m in res.fsm_models],
            "risks": [a.to_dict() for a in assessments], "faults": fault_rows,
            "metrics": [m.to_dict() for m in res.metrics],
            "learning": lr.to_dict(), "generation": gen, "unavailable": unavailable, "environment": env,
            "bugs": {"open": [dict(b) for b in open_bugs], "opened": [{k: v for k, v in b.items() if k in ("bug_id", "title", "severity", "file", "line")} for b in bug_ev["opened"]],
                     "reopened": [{k: v for k, v in b.items() if k in ("bug_id", "title", "severity")} for b in bug_ev["reopened"]],
                     "fixed": [{k: v for k, v in dict(b).items() if k in ("bug_id", "title", "severity")} for b in bug_ev["fixed"]]},
        }
