"""SQLite store: run bookkeeping, new/fixed/flaky classification and the bug lifecycle (open -> fixed -> reopened)."""
import pytest

from fwqa.db.store import Store, failure_signature
from fwqa.models import Finding, TestOutcome, TestSpec

pytestmark = pytest.mark.kind("unit")


@pytest.fixture
def store(tmp_path):
    s = Store(tmp_path / "t.sqlite")
    yield s
    s.close()


def finding(rule="MEM001", fn="f", snippet="sprintf(b,x)", line=10):
    return Finding(rule_id=rule, severity="HIGH", title="t", description="d", root_cause="r", risk_impact="i", recommendation="x",
                   file="a.c", function=fn, line=line, snippet=snippet)


def bug(f):
    return {"fingerprint": f.fingerprint, "severity": f.severity, "title": f.title, "rule_id": f.rule_id, "file": f.file, "function": f.function,
            "line": f.line, "category": "memory-safety"}


def test_schema_has_all_required_tables(store):
    names = {r["name"] for r in store.q("SELECT name FROM sqlite_master WHERE type='table'")}
    assert {"TestCases", "TestRuns", "Failures", "Bugs", "CoverageHistory", "StateMachineIssues"} <= names


def test_findings_new_and_fixed_between_runs(store):
    f1, f2 = finding(fn="a"), finding(fn="b")
    r1 = store.begin_run()
    d1 = store.record_findings(r1, [f1, f2])
    assert d1["new"] == [] and len(d1["baseline"]) == 2          # the first run is a baseline, not "everything is new"
    store.finish_run(r1, "pass", {})
    r2 = store.begin_run()
    d2 = store.record_findings(r2, [f2, finding(fn="c")])
    assert d2["fixed"] == [f1.fingerprint] and len(d2["new"]) == 1


def test_bug_lifecycle_open_fix_reopen(store):
    f = finding()
    r1 = store.begin_run()
    ev = store.sync_bugs(r1, "finding", [bug(f)])
    assert len(ev["opened"]) == 1
    r2 = store.begin_run()
    ev = store.sync_bugs(r2, "finding", [bug(f)])
    assert len(ev["seen"]) == 1 and not ev["opened"]
    r3 = store.begin_run()
    ev = store.sync_bugs(r3, "finding", [])
    assert [b["fingerprint"] for b in ev["fixed"]] == [f.fingerprint]
    assert store.bug_by_fp(f.fingerprint)["status"] == "fixed"
    r4 = store.begin_run()
    ev = store.sync_bugs(r4, "finding", [bug(f)])
    assert len(ev["reopened"]) == 1
    row = store.bug_by_fp(f.fingerprint)
    assert row["status"] == "open" and row["reopen_count"] == 1


def test_incomplete_sync_never_closes_bugs(store):
    f = finding()
    store.sync_bugs(store.begin_run(), "finding", [bug(f)])
    ev = store.sync_bugs(store.begin_run(), "finding", [], complete=False)
    assert ev["fixed"] == [] and store.bug_by_fp(f.fingerprint)["status"] == "open"


def test_bugs_of_other_origins_are_not_closed(store):
    f = finding()
    store.sync_bugs(store.begin_run(), "test", [bug(f)])
    ev = store.sync_bugs(store.begin_run(), "finding", [])
    assert ev["fixed"] == []


def test_outcomes_new_failure_fixed_flaky(store):
    spec = [TestSpec("pytest::x::a", "s", "a"), TestSpec("pytest::x::b", "s", "b")]
    r1 = store.begin_run(); store.sync_test_cases(r1, spec)
    store.record_outcomes(r1, [TestOutcome("pytest::x::a", "passed"), TestOutcome("pytest::x::b", "failed", message="boom")])
    r2 = store.begin_run(); store.sync_test_cases(r2, spec)
    d = store.record_outcomes(r2, [TestOutcome("pytest::x::a", "failed", message="now broken"),
                                   TestOutcome("pytest::x::b", "passed", attempts=2, flaky=True)])
    assert d["new_failures"] == ["pytest::x::a"] and d["fixed"] == ["pytest::x::b"] and "pytest::x::b" in d["flaky"]
    assert d["still_failing"] == []


def test_failure_signature_ignores_volatile_numbers():
    a = failure_signature("t", "timeout after 31 ms at 0x2000abcd line 17")
    b = failure_signature("t", "timeout after 99 ms at 0x2000ffff line 18")
    assert a == b and a != failure_signature("t", "different message")


def test_knowledge_store_round_trip(store):
    store.kset("k", {"a": [1, 2]})
    assert store.kget("k") == {"a": [1, 2]} and store.kget("missing", 5) == 5


def test_coverage_delta(store):
    r1 = store.begin_run(); store.record_coverage(r1, "risk", "total", 3, 13)
    r2 = store.begin_run(); store.record_coverage(r2, "risk", "total", 6, 13)
    d = {x["kind"]: x for x in store.coverage_delta(r2)}
    assert d["risk"]["delta"] == pytest.approx((6 - 3) / 13 * 100, abs=0.1)
