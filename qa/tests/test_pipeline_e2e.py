"""End to end on a synthetic project: analyse -> DB -> bugs -> generated guard tests -> run them -> reports -> fix -> second run."""
import json
import sqlite3

import pytest

from fwqa.pipeline import Agent, RunOptions

pytestmark = pytest.mark.kind("unit")

BAD = """
#include <stdio.h>
void report(const char *s) { char b[8]; sprintf(b, "%s", s); }
void WDT_Restart(void);
void BFTM0_IRQHandler(void) { WDT_Restart(); }
int main(void) { report("x"); for (;;) { } }
"""
GOOD = """
#include <stdio.h>
void report(const char *s) { char b[8]; snprintf(b, sizeof b, "%s", s); }
void WDT_Restart(void);
void BFTM0_IRQHandler(void) { }
int main(void) { report("x"); for (;;) { WDT_Restart(); } }
"""


def run(cfg, **kw):
    opts = RunOptions(history=False, run_sim=False, **kw)
    return Agent(cfg, log=lambda m: None).run(opts)


def db(cfg):
    c = sqlite3.connect(cfg.db_path)
    c.row_factory = sqlite3.Row
    return c


def test_defect_lifecycle_across_runs(project):
    cfg = project({"main.c": BAD})
    first = run(cfg)
    assert first.run_id == 1
    bugs = db(cfg).execute("SELECT rule_id,status FROM Bugs WHERE origin='finding'").fetchall()
    assert {b["rule_id"] for b in bugs} >= {"WDT001", "MEM001"} and all(b["status"] == "open" for b in bugs)

    # the guard tests generated for the open bugs run as strict xfails
    guards = (cfg.generated_dir / "test_bug_guards.py")
    assert guards.exists() and "xfail" in guards.read_text(encoding="utf-8")
    statuses = [r["status"] for r in db(cfg).execute("SELECT status FROM TestRuns WHERE run_id=1")]
    assert statuses and "xfailed" in statuses and set(statuses) <= {"passed", "xfailed"}, statuses

    # fix the firmware: bugs close, the xfail guards XPASS and are promoted to hard regression tests
    (cfg.root / "src" / "main.c").write_text(GOOD, encoding="utf-8")
    second = run(cfg)
    assert second.run_id == 2
    st = {r["rule_id"]: r["status"] for r in db(cfg).execute("SELECT rule_id,status FROM Bugs WHERE origin='finding'")}
    assert st["WDT001"] == "fixed" and st["MEM001"] == "fixed"

    third = run(cfg)                                    # steady state after the fix: nothing flaky, gate green
    assert third.run_id == 3 and third.passed

    # regression: reintroduce the defect -> bug reopened and the gate fails
    (cfg.root / "src" / "main.c").write_text(BAD, encoding="utf-8")
    fourth = run(cfg)
    row = db(cfg).execute("SELECT status, reopen_count FROM Bugs WHERE rule_id='WDT001'").fetchone()
    assert row["status"] == "open" and row["reopen_count"] >= 1
    assert fourth.passed is False


def test_rerating_severity_below_threshold_does_not_close_a_bug(project):
    """A bug closes only when its finding disappears, not when a threshold/severity change hides it (that once produced a failing 'hard' guard)."""
    cfg = project({"main.c": BAD})
    run(cfg)
    toml = cfg.path.read_text(encoding="utf-8").replace('bug_min_severity = "HIGH"', 'bug_min_severity = "CRITICAL"')
    cfg.path.write_text(toml, encoding="utf-8")
    from fwqa.config import load_config
    cfg2 = load_config(cfg.path)
    run(cfg2)
    st = {r["status"] for r in db(cfg2).execute("SELECT status FROM Bugs WHERE origin='finding'")}
    assert st == {"open"}


def test_reports_are_written_in_all_formats(project):
    cfg = project({"main.c": BAD})
    out = run(cfg)
    rd = cfg.reports_dir
    for name in ("run_0001.html", "run_0001.md", "run_0001.json", "latest.html", "latest.md", "latest.json"):
        assert (rd / name).exists(), name
    data = json.loads((rd / "run_0001.json").read_text(encoding="utf-8"))
    assert {"summary", "tests", "findings", "fsm", "risks", "faults"} <= set(data)
    html = (rd / "run_0001.html").read_text(encoding="utf-8")
    assert "WDT001" in html and "<script" in html and "http://" not in html.split("<body", 1)[-1].replace("http://www.w3.org", "")
    assert "WDT001" in (rd / "run_0001.md").read_text(encoding="utf-8")
    assert out.passed is True                           # the first run only records the baseline; it never fails the gate
