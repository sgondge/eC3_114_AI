"""Unit tests for the QA agent itself (fast; no simulation build)."""
import subprocess
from types import SimpleNamespace

from ecook3qa import csrc, fsm, impact, regression, rules
from ecook3qa.db import DB
from ecook3qa.runner import classify, prioritise
from ecook3qa.sim import parse_output

SIM_OUT = """eCook3 simulation, firmware under test: 1.1.4 working tree

[T7-11] fr: queued while cooking
  ok          non-default parameters set  -> {"cid":9101}
  FAIL        secret key unchanged  -> 00000000.. -> ffffffff..
  KNOWN       8.1 caveat  -> x
  info        error 5 on display: yes
  monitor     heap_peak=642 heap_live=0 allocs=101 frees=101 max_stall_ms=4383 resets=1 hardfaults=0

Summary: 1 passed, 1 failed
"""


# ---------------------------------------------------------------- C utilities
def test_strip_keeps_lines_and_removes_comments():
    src = 'int a; // x "y"\n/* multi\nline */ char *s = "/* not a comment */";\n'
    out = csrc.strip_comments_and_strings(src)
    assert out.count("\n") == src.count("\n")
    assert "multi" not in out and "x" not in out.split("\n")[0][6:]
    assert "not a comment" not in out
    assert "not a comment" in csrc.strip_comments_and_strings(src, keep_strings=True)


def test_function_finder(fixture_cfg):
    sf = csrc.load(fixture_cfg.fw_root / "project/AP/FSM.c", fixture_cfg.fw_root)
    names = [f.name for f in sf.functions]
    assert names[:3] == ["enterState", "goCook", "stateOnOffHandler"]
    assert "handleEvent" in names and "getEventFromInput" in names
    fn = next(f for f in sf.functions if f.name == "stateIdleHandler")
    assert sf.function_at(fn.start_line + 2) == "stateIdleHandler"


def test_enum_members_handles_two_enums():
    assert [n for n, _ in csrc.enum_members(open_fsm_h(), "Event")][:2] == ["EVENT_K0", "EVENT_K1"]


def open_fsm_h():
    from ecook3qa_fixtures import FSM_H
    return FSM_H


# ---------------------------------------------------------------- rules
def _rules_by_name(cfg):
    return {f.rule for f in rules.run_all(cfg)}, rules.run_all(cfg)


def test_rules_fire_on_bad_code(fixture_cfg):
    names, fs = _rules_by_name(fixture_cfg)
    for r in ["FW-WDT-ISR", "FW-WAIT-NO-TIMEOUT", "FW-NEGATED-OR", "FW-RX-WRITE", "FW-TX-ID-MISMATCH", "FW-HARDCODED-SERIAL",
              "FW-FLASH-UNCHECKED", "FW-UNSAFE-STRING", "FW-ISR-NONVOLATILE", "FW-STATE-BYPASS"]:
        assert r in names, r
    wdt = next(f for f in fs if f.rule == "FW-WDT-ISR")
    assert wdt.severity == "critical" and wdt.function == "BFTM0_IRQHandler" and wdt.root_cause and wdt.fix
    tx = next(f for f in fs if f.rule == "FW-TX-ID-MISMATCH")
    assert tx.function == "stop"


def test_rules_quiet_on_good_code(fixture_cfg, tmp_path):
    from ecook3qa_fixtures import GOOD_C
    (fixture_cfg.fw_root / "project/AP/bad.c").write_text(GOOD_C)
    names, _ = _rules_by_name(fixture_cfg)
    for r in ["FW-WDT-ISR", "FW-WAIT-NO-TIMEOUT", "FW-NEGATED-OR", "FW-FLASH-UNCHECKED", "FW-ISR-NONVOLATILE"]:
        assert r not in names, r


def test_fingerprint_stable_across_line_moves(fixture_cfg):
    a = {f.fingerprint for f in rules.run_all(fixture_cfg) if f.rule == "FW-HARDCODED-SERIAL"}
    p = fixture_cfg.fw_root / "project/AP/bad.c"
    p.write_text("\n\n\n" + p.read_text())
    csrc._load.cache_clear()
    b = {f.fingerprint for f in rules.run_all(fixture_cfg) if f.rule == "FW-HARDCODED-SERIAL"}
    assert a == b


# ---------------------------------------------------------------- FSM
def test_fsm_issues(fixture_cfg):
    m = fsm.extract(fixture_cfg)
    kinds = {(i["kind"], i["state"] or i["event"]) for i in fsm.validate(fixture_cfg, m)}
    assert ("unreachable-state", "STATE_DEAD") in kinds
    assert ("unreachable-state", "STATE_ERROR") in kinds          # only entered by EVENT_READ_ERROR, which nothing raises
    assert ("event-never-raised", "EVENT_READ_ERROR") in kinds
    assert ("event-key-disabled", "EVENT_K1") in kinds            # KEY01_EN = 0
    assert ("no-user-off-path", "STATE_COOKING") in kinds          # cooking ignores ON/OFF
    assert any(t.src == "STATE_IDLE" and t.dst == "STATE_COOKING" and t.via == "goCook" for t in m.transitions)
    assert any(t.src == "*" and t.dst == "STATE_ONOFF" and t.via == "shutoff" for t in m.transitions)
    assert "stateDiagram-v2" in fsm.mermaid(m) and "digraph" in fsm.dot(m)


# ---------------------------------------------------------------- parsing / classification
def test_parse_and_classify():
    b = parse_output(SIM_OUT)[0]
    assert b.id == "T7-11" and [c.kind for c in b.checks] == ["ok", "FAIL", "KNOWN"]
    assert b.monitor["max_stall_ms"] == 4383 and b.info == ["info        error 5 on display: yes"]
    r = classify("T7-11", 1, SIM_OUT, False)
    assert r.status == "fail" and r.checks_failed == 1 and r.known == 1 and r.failures[0]["fingerprint"]
    assert classify("X", -11, "[X] t\n  ok a\n", False).status == "error"            # no Summary: crashed
    assert classify("X", -9, "", True).status == "timeout"


# ---------------------------------------------------------------- DB, regression, bug lifecycle
def _res(tid, status):
    return SimpleNamespace(test_id=tid, status=status, checks_passed=1, checks_failed=int(status == "fail"), known=0, duration_s=1.0,
                           attempts=1, output_path="", monitor={}, title=tid,
                           failures=[{"kind": "FAIL", "check": "c", "detail": "d", "fingerprint": "f" + tid}] if status == "fail" else [])


def test_regression_and_bug_lifecycle(fixture_cfg):
    db = DB(fixture_cfg.db_path)
    db.upsert_bug({"id": "B-1", "title": "x", "severity": "high", "status": "fixed", "category": "c", "linked_tests": ["A"]})
    prio = lambda t: "P1"
    r1 = db.start_run("manual", "full", {}, "native", "as-is")
    res1 = [_res("A", "pass"), _res("B", "pass")]
    for r in res1:
        db.add_result(r1, r)
    db.finish_run(r1)
    r2 = db.start_run("manual", "full", {}, "native", "as-is")
    res2 = [_res("A", "fail"), _res("B", "fail")]
    for r in res2:
        db.add_result(r2, r)
    db.finish_run(r2)
    cmp = regression.compare(db, r2)
    assert sorted(cmp["new_failures"]) == ["A", "B"]
    rep = regression.update_bugs(fixture_cfg, db, r2, res2, prio)
    assert rep["reopened"] == ["B-1"] and rep["created"] == ["AUTO-B"]
    assert db.one("SELECT title FROM bugs WHERE id='B-1'")["title"].startswith("REGRESSION")
    r3 = db.start_run("manual", "full", {}, "native", "as-is")
    res3 = [_res("A", "pass"), _res("B", "pass")]
    for r in res3:
        db.add_result(r3, r)
    db.finish_run(r3)
    rep3 = regression.update_bugs(fixture_cfg, db, r3, res3, prio, open_rules=set())
    assert set(rep3["closed"]) == {"B-1", "AUTO-B"}
    assert regression.compare(db, r3)["fixed"] == ["A", "B"]
    # a linked static rule keeps a bug open even when its tests pass
    db.upsert_bug({"id": "B-2", "title": "y", "severity": "high", "status": "open", "category": "c", "linked_tests": ["A"], "linked_rules": ["R"]})
    rep4 = regression.update_bugs(fixture_cfg, db, r3, res3, prio, open_rules={"R"})
    assert "B-2" not in rep4["closed"]


def test_prioritise_failing_first(fixture_cfg):
    db = DB(fixture_cfg.db_path)
    r = db.start_run("manual", "full", {}, "native", "as-is")
    db.add_result(r, _res("T9-02", "fail"))
    order = prioritise(fixture_cfg, db, ["DBG-01", "T10-01", "T9-02", "T9-01"], impacted=["T10-01"])
    assert order[0] == "T9-02" and order[1] == "T10-01" and order[-1] == "DBG-01"


# ---------------------------------------------------------------- change impact
def test_changed_functions(fixture_cfg):
    root = fixture_cfg.fw_root
    g = lambda *a: subprocess.run(["git", "-C", str(root)] + list(a), capture_output=True, text=True, check=True)
    g("init", "-q"); g("config", "user.email", "t@t"); g("config", "user.name", "t")
    g("add", "-A"); g("commit", "-qm", "base")
    p = root / "project/AP/FSM.c"
    p.write_text(p.read_text().replace("case EVENT_K1: break;", "case EVENT_K1: enterState(STATE_IDLE); break;"))
    (root / "project/AP/new.c").write_text("void added(void) {}\n")
    csrc._load.cache_clear()
    ch = impact.changed_functions(fixture_cfg, "HEAD")
    assert ch["project/AP/FSM.c"]["functions"] == ["stateCookingHandler"]
    assert ch["project/AP/new.c"]["status"] == "added" and ch["project/AP/new.c"]["functions"] == ["added"]
    info = impact.git_info(fixture_cfg)
    assert info["dirty"] and info["commit"]


def test_snapshot_diff_only_reports_new_edits(fixture_cfg, tmp_path):
    snap = tmp_path / "snap"
    impact.snapshot(fixture_cfg, snap)
    assert impact.changed_functions(fixture_cfg, None, snap) == {}
    p = fixture_cfg.fw_root / "project/AP/bad.c"
    p.write_text(p.read_text().replace("counter = 0;", "counter = 1;"))
    fn = SimpleNamespace(name="useCounter")
    ch = impact.changed_functions(fixture_cfg, None, snap)
    assert list(ch) == ["project/AP/bad.c"]
    assert ch["project/AP/bad.c"]["functions"] == [fn.name] and not ch["project/AP/bad.c"]["whole_file"]
