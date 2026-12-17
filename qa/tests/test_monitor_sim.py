"""Runtime-trace analysis, linker-map budgets and simulator-output parsing."""
import pytest

from fwqa.monitor import analyze_trace, linreg, load_trace
from fwqa.testing.simparse import parse_sim_output

pytestmark = pytest.mark.kind("unit")

HOUR = 3_600_000


def rows(metric, series, label=""):
    return [{"t": float(t), "metric": metric, "value": float(v), "label": label} for t, v in series]


def rules(findings):
    return {f.rule_id for f in findings}


def test_linreg_exact_line():
    slope, r2 = linreg([0, 1, 2, 3], [1, 3, 5, 7])
    assert slope == pytest.approx(2) and r2 == pytest.approx(1)


def test_leak_detected(project):
    cfg = project({})
    tr = rows("heap_used", [(h * HOUR, 1000 + 50 * h) for h in range(12)])          # +50 B/h
    _, f = analyze_trace(tr, cfg)
    assert "MON-LEAK" in rules(f)


def test_flat_heap_is_not_a_leak(project):
    tr = rows("heap_used", [(h * HOUR, 1000 + (3 if h % 2 else 0)) for h in range(12)])
    _, f = analyze_trace(tr, project({}))
    assert "MON-LEAK" not in rules(f)


def test_fragmentation_and_stack(project):
    tr = rows("heap_free", [(0, 2000), (1, 2000)]) + rows("heap_largest_free", [(0, 1900), (1, 200)]) + rows("stack_free", [(0, 900), (1, 40)])
    _, f = analyze_trace(sorted(tr, key=lambda r: r["t"]), project({}))
    assert {"MON-FRAG", "MON-STACK"} <= rules(f)


def test_task_starvation_and_overrun(project):
    tr = rows("task_run", [(t, 5) for t in (0, 100, 200, 300, 400, 6000, 6100)], "uiTask")
    tr += rows("task_run", [(t, 5) for t in range(0, 600, 20)], "other") + rows("task_run", [(700, 400)], "other")
    _, f = analyze_trace(sorted(tr, key=lambda r: r["t"]), project({}))
    assert {"MON-STARVE", "MON-TIMING"} <= rules(f)


def test_watchdog_margin_and_reset_storm(project):
    feeds = rows("wdt_feed", [(0, 1), (1000, 1), (2000, 1), (5500, 1), (6500, 1)])
    resets = rows("reset", [(10_000, 1), (100_000, 1), (200_000, 1)])
    _, f = analyze_trace(sorted(feeds + resets, key=lambda r: r["t"]), project({}))
    assert {"MON-WDT", "MON-RSTSTORM"} <= rules(f)


def test_comm_failure_run(project):
    tr = rows("comm_ok", [(i * 1000, 0 if 5 <= i < 30 else 1) for i in range(40)], "modem")
    _, f = analyze_trace(tr, project({}))
    assert "MON-COMM" in rules(f)


def test_healthy_trace_has_no_findings(project):
    tr = rows("heap_used", [(h * HOUR, 1000) for h in range(12)]) + rows("wdt_feed", [(i * 500, 1) for i in range(20)])
    _, f = analyze_trace(sorted(tr, key=lambda r: r["t"]), project({}))
    assert f == []


def test_load_trace_csv_and_jsonl(tmp_path):
    (tmp_path / "a.csv").write_text("t_ms,metric,value,label\n200,x,2,\n100,x,1,l\nbad,row\n", encoding="utf-8")
    (tmp_path / "b.jsonl").write_text('{"t_ms": 5, "metric": "y", "value": 3}\nnot json\n', encoding="utf-8")
    a, b = load_trace(tmp_path / "a.csv"), load_trace(tmp_path / "b.jsonl")
    assert [r["t"] for r in a] == [100, 200] and a[0]["label"] == "l" and b[0]["value"] == 3


SIM_OUT = """\
[T1-01] power off from every state
  ok   idle -> onoff
  ok   cooking -> onoff
[T7-02] cloud timeout recovery
  ok   reconnect scheduled
  FAIL reconnect never attempted after 10 min
[T9-01] known bug reproducer
  REPRODUCED connection hold stuck
[T9-02] not run
"""


def test_sim_output_parsing():
    r = parse_sim_output(SIM_OUT)
    assert r["T1-01"].status == "passed" and r["T1-01"].checks == 2
    assert r["T7-02"].status == "failed" and r["T7-02"].fails == ["reconnect never attempted after 10 min"]
    assert r["T9-01"].status == "passed"                          # "REPRODUCED" is an expected observation, not a harness failure
    assert r["T9-02"].status == "skipped"
