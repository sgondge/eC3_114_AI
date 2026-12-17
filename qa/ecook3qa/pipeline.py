"""One QA run end to end. Everything the report needs is collected into a single summary dict."""
from __future__ import annotations

import json
import time
from pathlib import Path

from . import coverage, fsm, gaps, impact, monitor, regression, report, risks
from .db import DB
from .runner import _safe, group_of, prioritise, priority_of, run_tests
from .sim import Sim
from .static_engine import SEVERITIES, run_static


def _log(msg):
    print(msg, flush=True)


def latest_results(db) -> dict:
    """Latest result per test across runs (partial runs only refresh what they ran)."""
    rows = db.q("SELECT r.* FROM test_results r JOIN (SELECT test_id, MAX(run_id) m FROM test_results GROUP BY test_id) x "
                "ON r.test_id=x.test_id AND r.run_id=x.m")
    return {r["test_id"]: r for r in rows}


def run_pipeline(cfg, *, trigger="manual", scope="impacted", select=None, variant="as-is", workers=0, retries=None,
                 static=True, since=None, timeout=None, log=_log) -> dict:
    t0 = time.time()
    db = DB(cfg.db_path)
    regression.seed_bugs(cfg, db)
    git = impact.git_info(cfg)
    prev = db.last_full_run(variant) if not since else None
    base = since or (db.one("SELECT git_commit FROM test_runs WHERE variant IS ? AND finished IS NOT NULL ORDER BY id DESC LIMIT 1",
                            (variant,)) or {"git_commit": None})["git_commit"]
    summary = {"variant": variant, "trigger": trigger, "git": git, "base": base}

    # ---- build + discovery
    log(f"[build] variant {variant}")
    sim = Sim(cfg, variant)
    sim.build()
    ids = sim.list()
    summary["executor"] = sim.executor_name()
    known = {r["id"] for r in db.q("SELECT id FROM test_cases")}

    # ---- change impact
    snap = cfg.data_dir / "baseline" / variant
    changes = impact.changed_functions(cfg, base, None if since else snap)
    impacted, untested = impact.impacted_tests(db, changes)
    summary["changes"] = {"files": changes, "impacted": impacted, "untested": untested}

    # ---- selection
    if select:
        chosen = [t for t in ids if any(t == s.lstrip("=") or (not s.startswith("=") and t.startswith(s)) for s in select)]
        scope = "selected"
    elif scope == "impacted" and impacted is not None and prev is not None:
        rs = set(regression.load_regression_set(cfg))
        new_ids = [t for t in ids if t not in known]
        chosen = sorted(set(impacted) | (rs & set(ids)) | set(new_ids))
    else:
        scope, chosen = "full", list(ids)
    chosen = prioritise(cfg, db, chosen, impacted or ())
    run_id = db.start_run(trigger, scope, git, summary["executor"], variant)
    run_dir = cfg.runs_dir / f"run-{run_id:05d}"
    run_dir.mkdir(parents=True, exist_ok=True)
    (run_dir / "test_ids.json").write_text(json.dumps({_safe(t): t for t in chosen}))
    summary.update(run_id=run_id, scope=scope, selected=len(chosen), available=len(ids))
    log(f"[run {run_id}] scope {scope}: {len(chosen)} of {len(ids)} scenarios on {summary['executor']} "
        f"({len(changes)} changed files since " + ("the last full run" if snap.is_dir() and not since else (base or 'HEAD')[:8]) + ")")

    # ---- static analysis + FSM (independent of the sim run)
    static_findings, fsm_issues, model = [], [], None
    if static:
        log("[static] analysing")
        static_findings = run_static(cfg, log=lambda m: log("  " + m.strip()))
        log("[fsm] extracting the state machine")
        model = fsm.extract(cfg)
        fsm_issues = fsm.validate(cfg, model)
        for i in fsm_issues:
            db.x("INSERT INTO state_machine_issues (run_id, kind, state, event, severity, message) VALUES (?,?,?,?,?,?)",
                 (run_id, i["kind"], i["state"], i["event"], i["severity"], i["message"]))
        (run_dir / "fsm.mmd").write_text(fsm.mermaid(model))
        (run_dir / "fsm.dot").write_text(fsm.dot(model))

    # ---- scenarios
    def progress(r, n, total):
        mark = {"pass": "ok", "flaky": "FLAKY", "fail": "FAIL", "timeout": "TIMEOUT", "error": "CRASH"}[r.status]
        log(f"  [{n:3d}/{total}] {mark:7s} {r.test_id:12s} {r.checks_passed:3d} ok {r.checks_failed:2d} fail  {r.duration_s:6.1f}s")
    results = run_tests(cfg, sim, chosen, run_dir, workers=workers, retries=cfg.sim("retries", 1) if retries is None else retries,
                        timeout=timeout, progress=progress)
    for r in results:
        db.upsert_test_case(r.test_id, run_id, r.title, group_of(r.test_id), priority_of(cfg, r.test_id), "sim")
        db.add_result(run_id, r)
    db.con.commit()

    # ---- coverage
    log("[coverage] collecting")
    cov = coverage.collect(cfg, sim, run_dir, run_id, db, ran=[r.test_id for r in results], full=(scope == "full"))
    summary["coverage"] = {k: v for k, v in cov.items() if k != "uncovered_functions"}

    # ---- runtime monitor
    run_findings = monitor.runtime_findings(cfg, db, run_id)
    stack = monitor.stack_report(cfg, sim.objdir)
    keil = monitor.keil_report(cfg)
    run_findings += monitor.stack_findings(cfg, stack) + monitor.keil_findings(cfg, keil)
    mrows = db.q("SELECT * FROM runtime_metrics WHERE run_id=?", (run_id,))
    summary["monitor"] = {"stack": stack, "keil": keil,
                          "heap_peak_max": max([m["heap_peak"] or 0 for m in mrows] or [0]),
                          "stall_max": max([m["max_stall_ms"] or 0 for m in mrows] or [0]),
                          "top_stalls": [(m["test_id"], m["max_stall_ms"]) for m in sorted(mrows, key=lambda m: -(m["max_stall_ms"] or 0))[:8]],
                          "leaks": [(m["test_id"], m["heap_live"]) for m in mrows if (m["heap_live"] or 0) > 0 and not m["resets"]]}

    # ---- record findings (static + fsm-as-findings + runtime) with new/existing state
    all_findings = static_findings + run_findings
    for f in all_findings:
        f.state = db.record_finding(run_id, f)
    resolved = db.resolve_missing_findings(run_id) if static else 0
    open_rules = {f.rule for f in all_findings} | {f"fsm:{i['kind']}" for i in fsm_issues}

    # ---- regression + bugs + risks + gaps
    cmp = regression.compare(db, run_id)
    bugrep = regression.update_bugs(cfg, db, run_id, results, lambda t: priority_of(cfg, t), open_rules=open_rules)
    reg_added = regression.update_regression_set(cfg, db, run_id, results)
    latest = latest_results(db)
    risk_eval = risks.evaluate(cfg, db, run_id, latest, open_rules)
    fix_gaps = impact.fix_commits_without_tests(cfg, db) if cov else []
    gap_list = gaps.generate(cfg, db, run_id, changes_untested=untested, fix_gaps=fix_gaps, fsm_issues=fsm_issues,
                             static_new=[f for f in all_findings if f.state == "new"], risk_eval=risk_eval, coverage=cov,
                             regression=cmp, scenario_ids=ids)
    db.x("INSERT INTO code_reviews (run_id, git_from, git_to, files, functions, untested, summary) VALUES (?,?,?,?,?,?,?)",
         (run_id, base, git["commit"], json.dumps(list(changes)), json.dumps({k: v["functions"] for k, v in changes.items()}),
          json.dumps(untested), f"{len(changes)} files, {sum(len(v['functions']) for v in changes.values())} functions changed"))

    # ---- totals
    passed = sum(1 for r in results if r.status in ("pass", "flaky"))
    failed = len(results) - passed
    cp, cf = sum(r.checks_passed for r in results), sum(r.checks_failed for r in results)
    db.finish_run(run_id, scenarios=len(results), passed=passed, failed=failed, checks_passed=cp, checks_failed=cf,
                  line_cov=cov.get("line_cov"), func_cov=cov.get("func_cov"))
    prev_cov = db.one("SELECT line_cov, func_cov FROM test_runs WHERE id<? AND scope='full' AND line_cov IS NOT NULL AND variant IS ? "
                      "ORDER BY id DESC LIMIT 1", (run_id, variant))
    summary.update(
        duration_s=round(time.time() - t0, 1), passed=passed, failed=failed, checks_passed=cp, checks_failed=cf,
        results=[{"id": r.test_id, "title": r.title, "status": r.status, "priority": priority_of(cfg, r.test_id),
                  "checks_passed": r.checks_passed, "checks_failed": r.checks_failed, "duration_s": r.duration_s,
                  "failures": r.failures, "monitor": r.monitor, "bugs": [b["id"] for b in db.bugs_for_test(r.test_id)]} for r in results],
        regression=cmp, bugs=bugrep, regression_set_added=reg_added,
        coverage_prev={"line_cov": prev_cov["line_cov"], "func_cov": prev_cov["func_cov"]} if prev_cov else None,
        findings=[f.__dict__ for f in all_findings], findings_resolved=resolved,
        fsm={"issues": fsm_issues, "mermaid": fsm.mermaid(model) if model else "", "matrix": fsm.matrix(model) if model else [],
             "states": model.states if model else [], "events": model.events if model else []},
        risks=risk_eval, gaps=gap_list, fix_gaps=fix_gaps,
        open_bugs=[dict(b) for b in db.bugs() if b["status"] in ("open", "needs-bench")])
    if scope in ("full", "impacted"):
        impact.snapshot(cfg, snap)      # the next impacted run diffs against what was tested here
    paths = report.write_all(cfg, summary)
    summary["reports"] = paths
    log(f"[done] run {run_id}: {passed}/{len(results)} scenarios passed, {cf} failing checks; "
        f"{len(cmp['new_failures'])} new failures, {len(cmp['fixed'])} fixed; "
        f"{sum(1 for f in all_findings if f.state == 'new')} new findings; reports in {Path(paths['md']).parent}")
    db.close()
    return summary


def exit_code(summary, policy="new") -> int:
    """CI gate. new: fail on new scenario failures or new critical/high findings; any: on any failure; none: never."""
    if policy == "none":
        return 0
    if summary["regression"].get("previous_run") is None and policy == "new":
        return 0                    # baseline: the first run records what is there; later runs fail on what is new
    new_bad = [f for f in summary["findings"] if f["state"] == "new" and f["severity"] in ("critical", "high")]
    if policy == "any":
        return 1 if summary["failed"] or any(f["severity"] in ("critical",) for f in summary["findings"]) else 0
    return 1 if summary["regression"]["new_failures"] or new_bad or summary["bugs"]["reopened"] else 0
