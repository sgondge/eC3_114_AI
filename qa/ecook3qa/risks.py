"""Firmware risk register (qa/risks.json) evaluated against the latest results, bugs, static and FSM findings."""
from __future__ import annotations

import json


def evaluate(cfg, db, run_id, results: dict, open_rules: set) -> list:
    risks = json.loads((cfg.qa_dir / "risks.json").read_text())
    bugs = {b["id"]: b for b in db.bugs()}
    out = []
    for r in risks:
        tests = r.get("tests", [])
        ran = {t: results[t] for t in tests if t in results}
        failing = sorted(t for t, x in ran.items() if x["status"] in ("fail", "timeout", "error"))
        not_run = sorted(t for t in tests if t not in results)
        open_bugs = sorted(b for b in r.get("bugs", []) if b in bugs and bugs[b]["status"] in ("open", "needs-bench"))
        rules = sorted(x for x in r.get("rules", []) if x in open_rules)
        if not tests:
            status = "not covered"
        elif failing or open_bugs or rules:
            status = "open"
        elif not_run and not ran:
            status = "not run"
        else:
            status = "mitigated"
        detail = {"failing_tests": failing, "open_bugs": open_bugs, "open_findings": rules, "not_run": not_run,
                  "passing_tests": sorted(t for t, x in ran.items() if x["status"] in ("pass", "flaky"))}
        db.x("INSERT OR REPLACE INTO risks VALUES (?,?,?,?,?)", (run_id, r["id"], r["level"], status, json.dumps(detail)))
        out.append(dict(r, status=status, detail=detail))
    return out
