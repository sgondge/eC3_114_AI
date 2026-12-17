"""Regression framework: run-to-run comparison, bug lifecycle, permanent regression set, generated tests and gaps."""
from __future__ import annotations

import json
import re
from pathlib import Path

CATEGORY_RULES = [
    (r"^(SMS)", "sms"), (r"^(BAT)", "power"), (r"^(STP|CFG|T9)", "stove-usage"), (r"^(T3|BK)", "ota"),
    (r"^(T10|T6|T7)", "connectivity"), (r"^(T2|WR|T11-0[1-3])", "storage"), (r"^(T1|R-0|MID|T8)", "publishing"),
    (r"^(KI)", "connectivity"), (r"^(DBG)", "debug"), (r"^(T5)", "reliability"), (r"^(T4)", "stove-usage"),
]
KEYWORD_CATEGORIES = [
    (r"stall|timeout|did not finish", "timing"), (r"hardfault|crash|abnormal", "crash"), (r"heap|leak", "memory"),
    (r"flash|erase|store", "storage"), (r"connect|MQTT|CFUN|radio|network", "connectivity"), (r"shut-?off|heating|plate", "safety"),
]
SEV_BY_PRIO = {"P1": "high", "P2": "medium", "P3": "low"}


def classify(test_id: str, text: str) -> str:
    for pat, cat in KEYWORD_CATEGORIES:
        if re.search(pat, text, re.I) and cat in ("crash", "memory", "timing"):
            return cat
    for pat, cat in CATEGORY_RULES:
        if re.match(pat, test_id):
            return cat
    for pat, cat in KEYWORD_CATEGORIES:
        if re.search(pat, text, re.I):
            return cat
    return "logic"


def seed_bugs(cfg, db, run_id=None):
    p = cfg.qa_dir / "bugs_seed.json"
    if not p.exists():
        return 0
    n = 0
    for b in json.loads(p.read_text()):
        if db.one("SELECT 1 FROM bugs WHERE id=?", (b["id"],)):
            continue
        b = dict(b, source="seed", first_seen_run=run_id)
        db.upsert_bug(b)
        n += 1
    return n


def regression_set_path(cfg) -> Path:
    return cfg.qa_dir / "regression_set.json"


def load_regression_set(cfg) -> dict:
    p = regression_set_path(cfg)
    return json.loads(p.read_text()) if p.exists() else {}


def compare(db, run_id) -> dict:
    cur = db.results(run_id)
    prev_run = db.previous_run(run_id)
    prev = db.results(prev_run["id"]) if prev_run else {}
    bad = ("fail", "timeout", "error")
    out = {"previous_run": prev_run["id"] if prev_run else None, "new_failures": [], "fixed": [], "still_failing": [], "flaky": [],
           "new_tests": [], "removed_tests": []}
    for t, r in cur.items():
        p = prev.get(t)
        if r["status"] == "flaky":
            out["flaky"].append(t)
        if p is None:
            out["new_tests"].append(t)
            if r["status"] in bad:
                out["new_failures"].append(t)
        elif r["status"] in bad and p["status"] not in bad:
            out["new_failures"].append(t)
        elif r["status"] in bad:
            out["still_failing"].append(t)
        elif p["status"] in bad and r["status"] in ("pass", "flaky"):
            out["fixed"].append(t)
    if prev_run and prev_run["scope"] == "full" and db.run(run_id)["scope"] == "full":
        out["removed_tests"] = sorted(set(prev) - set(cur))
    return out


def update_bugs(cfg, db, run_id, results, priority_of, open_rules=frozenset()) -> dict:
    """Link failures to bugs, reopen fixed bugs that fail again, close bugs whose tests all pass, create AUTO bugs."""
    report = {"created": [], "reopened": [], "closed": [], "updated": []}
    by_test = {r.test_id: r for r in results}
    bugs = db.bugs()
    linked = {}
    for b in bugs:
        for t in json.loads(b["linked_tests"] or "[]"):
            linked.setdefault(t, []).append(b)
    for r in results:
        failing = r.status in ("fail", "timeout", "error")
        if not failing:
            continue
        bl = linked.get(r.test_id, [])
        if not bl:
            first = r.failures[0] if r.failures else {"check": r.status, "detail": ""}
            bid = "AUTO-" + re.sub(r"[^A-Za-z0-9]+", "-", r.test_id).strip("-")
            cat = classify(r.test_id, first["check"] + " " + first.get("detail", ""))
            db.upsert_bug({"id": bid, "title": f"{r.test_id}: {first['check'][:120]}", "severity": SEV_BY_PRIO[priority_of(r.test_id)],
                           "status": "open", "category": cat, "root_cause": "to be analysed", "fix_direction": "",
                           "source": "auto", "linked_tests": [r.test_id], "first_seen_run": run_id, "last_seen_run": run_id})
            report["created"].append(bid)
            for f in r.failures:
                db.x("UPDATE failures SET bug_id=? WHERE run_id=? AND test_id=? AND fingerprint=?", (bid, run_id, r.test_id, f["fingerprint"]))
            continue
        for b in bl:
            if b["status"] == "fixed":
                db.x("UPDATE bugs SET status='open', last_seen_run=?, fixed_run=NULL, title=?, updated=strftime('%s','now') WHERE id=?",
                     (run_id, ("REGRESSION: " + b["title"]) if not b["title"].startswith("REGRESSION") else b["title"], b["id"]))
                report["reopened"].append(b["id"])
            else:
                db.x("UPDATE bugs SET last_seen_run=? WHERE id=?", (run_id, b["id"]))
                report["updated"].append(b["id"])
            db.x("UPDATE failures SET bug_id=? WHERE run_id=? AND test_id=?", (b["id"], run_id, r.test_id))
    # close bugs whose linked tests all ran and passed in this run
    for b in db.bugs():
        if b["status"] not in ("open", "needs-bench"):
            continue
        tests = json.loads(b["linked_tests"] or "[]")
        ran = [by_test[t] for t in tests if t in by_test]
        rules_open = [x for x in json.loads(b["linked_rules"] or "[]") if x in open_rules]
        if tests and len(ran) == len(tests) and all(r.status in ("pass", "flaky") for r in ran) and not rules_open:
            db.x("UPDATE bugs SET status='fixed', fixed_run=? WHERE id=?", (run_id, b["id"]))
            report["closed"].append(b["id"])
    return report


def update_regression_set(cfg, db, run_id, results) -> list:
    """Every scenario that has ever failed, or is linked to a bug, is pinned and runs in every partial run."""
    rs = load_regression_set(cfg)
    added = []
    for r in results:
        if r.status in ("fail", "timeout", "error", "flaky") and r.test_id not in rs:
            first = r.failures[0]["check"] if r.failures else r.status
            rs[r.test_id] = {"added_run": run_id, "reason": first[:160]}
            added.append(r.test_id)
    for b in db.bugs():
        for t in json.loads(b["linked_tests"] or "[]"):
            if t not in rs:
                rs[t] = {"added_run": run_id, "reason": f"linked to {b['id']}"}
                added.append(t)
    regression_set_path(cfg).write_text(json.dumps(dict(sorted(rs.items())), indent=1))
    return added
