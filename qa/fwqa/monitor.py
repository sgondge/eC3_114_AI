"""Runtime monitoring.

Two sources:
  * the linker map (always available after a build): flash/RAM budgets per load region, heap/stack reservation
  * a runtime trace (from the simulator, a debug UART capture, or a target soak): leaks, fragmentation, stack depth,
    task starvation, timing violations, watchdog feed gaps and communication health

Trace format (CSV or JSON-lines), long form, one observation per row:
    t_ms,metric,value[,label]
Metrics:  heap_used  heap_free  heap_largest_free  stack_free  cpu_pct  task_run(label=task,value=duration_ms)
          wdt_feed  reset  comm_ok(value 1/0, label=channel)
"""
from __future__ import annotations

import csv
import json
import math
import re
import statistics
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from .config import Config
from .models import Finding


@dataclass
class Metric:
    name: str
    value: float
    unit: str = ""
    limit: float | None = None
    status: str = "ok"             # ok | warn | fail
    note: str = ""

    def to_dict(self) -> dict[str, Any]:
        return self.__dict__.copy()


def _status(pct: float, warn: float, fail: float) -> str:
    return "fail" if pct >= fail else "warn" if pct >= warn else "ok"


# ---- linker map --------------------------------------------------------------------------------------------------------
def parse_map(path: Path, cfg: Config, target: str = "AP") -> list[Metric]:
    if not path.exists():
        return []
    text = path.read_text(encoding="utf-8", errors="replace")
    m_cfg = cfg.get("monitor", {})
    fw, ff = float(m_cfg.get("flash_warn_pct", 90)), float(m_cfg.get("flash_fail_pct", 98))
    rw, rf = float(m_cfg.get("ram_warn_pct", 85)), float(m_cfg.get("ram_fail_pct", 95))
    out: list[Metric] = []
    for m in re.finditer(r"Load Region (\w+) \(Base: (0x[0-9a-fA-F]+), Size: (0x[0-9a-fA-F]+), Max: (0x[0-9a-fA-F]+)", text):
        name, base, size, mx = m.group(1), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16)
        if mx and mx < 0xFFFFFFF0:
            pct = 100.0 * size / mx
            out.append(Metric(f"flash.{name}.used_pct", round(pct, 2), "%", ff, _status(pct, fw, ff),
                              f"{name} region at 0x{base:X}: {size} of {mx} bytes used, {mx - size} free"))
            out.append(Metric(f"flash.{name}.free_bytes", mx - size, "B", None, "fail" if pct >= ff else "warn" if pct >= fw else "ok"))
    ex = re.search(r"Execution Region RAM \(Exec base: 0x[0-9a-fA-F]+, Load base: 0x[0-9a-fA-F]+, Size: (0x[0-9a-fA-F]+)", text)
    heap = re.search(r"^\s*HEAP\s+0x[0-9a-fA-F]+\s+Section\s+(\d+)", text, re.M)
    stack = re.search(r"^\s*STACK\s+0x[0-9a-fA-F]+\s+Section\s+(\d+)", text, re.M)
    ram_total = float(m_cfg.get("ram_total", 16384))
    if ex:
        used = int(ex.group(1), 16)
        hb = int(heap.group(1)) if heap else 0
        sb = int(stack.group(1)) if stack else 0
        pct = 100.0 * used / ram_total
        out.append(Metric("ram.reserved_pct", round(pct, 2), "%", rf, _status(pct, rw, rf),
                          f"{used} of {int(ram_total)} bytes of SRAM are allocated (incl. {hb} B heap and {sb} B stack reservation)"))
        static = used - hb - sb
        out.append(Metric("ram.static_bytes", static, "B", None, "ok", "RW + ZI data excluding the heap/stack reservation"))
        out.append(Metric("ram.heap_reserved", hb, "B"))
        out.append(Metric("ram.stack_reserved", sb, "B"))
        free_after = ram_total - used
        out.append(Metric("ram.unallocated_bytes", free_after, "B", None, "fail" if free_after < 256 else "warn" if free_after < 512 else "ok",
                          "SRAM not claimed by data, heap or stack"))
    for key, label in (("Total RO  Size", "ro"), ("Total RW  Size", "rw"), ("Total ROM Size", "rom")):
        mm = re.search(rf"{re.escape(key)}[^\d]*(\d+)", text)
        if mm:
            out.append(Metric(f"image.{label}_bytes", int(mm.group(1)), "B"))
    return out


def metrics_to_findings(metrics: list[Metric], target: str) -> list[Finding]:
    fs = []
    for m in metrics:
        if m.status == "ok" or not (m.name.endswith("used_pct") or m.name.endswith("reserved_pct") or m.name == "ram.unallocated_bytes"):
            continue
        sev = "HIGH" if m.status == "fail" else "MEDIUM"
        fs.append(Finding(
            rule_id="MON-BUDGET", severity=sev, title=f"Resource budget {m.status.upper()}: {m.name} = {m.value:g}{m.unit}",
            description=m.note or f"{m.name} is {m.value:g}{m.unit}.",
            root_cause="The linked image is close to a hard memory limit; there is no headroom for features or fixes.",
            risk_impact="The next feature or bug fix may not link, forcing risky last-minute size optimisation; a RAM overrun surfaces as random HardFault.",
            recommendation="Free flash/RAM before adding code (remove dead code reported by DEAD001, compile with size optimisation, shrink buffers), "
                           "and keep a hard gate on this metric in CI.",
            file=f"map:{target}", function="", line=0, category="resource", confidence="high", source="fwqa-monitor", target=target,
            snippet=m.name))
    return fs


# ---- runtime trace ---------------------------------------------------------------------------------------------------------
def load_trace(path: Path) -> list[dict[str, Any]]:
    rows: list[dict[str, Any]] = []
    text = path.read_text(encoding="utf-8", errors="replace")
    if path.suffix.lower() in (".jsonl", ".ndjson", ".json"):
        for ln in text.splitlines():
            ln = ln.strip()
            if ln:
                try:
                    rows.append(json.loads(ln))
                except json.JSONDecodeError:
                    continue
    else:
        for r in csv.DictReader(text.splitlines()):
            rows.append(r)
    out = []
    for r in rows:
        try:
            out.append({"t": float(r["t_ms"]), "metric": str(r["metric"]).strip(), "value": float(r.get("value", 0) or 0), "label": str(r.get("label", "") or "")})
        except (KeyError, ValueError):
            continue
    out.sort(key=lambda x: x["t"])
    return out


def linreg(xs: list[float], ys: list[float]) -> tuple[float, float]:
    """Return (slope, r2)."""
    n = len(xs)
    if n < 3:
        return 0.0, 0.0
    mx, my = sum(xs) / n, sum(ys) / n
    sxx = sum((x - mx) ** 2 for x in xs)
    if sxx == 0:
        return 0.0, 0.0
    sxy = sum((x - mx) * (y - my) for x, y in zip(xs, ys))
    slope = sxy / sxx
    ss_tot = sum((y - my) ** 2 for y in ys)
    ss_res = sum((y - (my + slope * (x - mx))) ** 2 for x, y in zip(xs, ys))
    return slope, (1 - ss_res / ss_tot) if ss_tot else 0.0


def analyze_trace(rows: list[dict[str, Any]], cfg: Config, source: str = "trace") -> tuple[list[Metric], list[Finding]]:
    mc = cfg.get("monitor", {})
    metrics: list[Metric] = []
    fs: list[Finding] = []

    def finding(rule: str, sev: str, title: str, desc: str, cause: str, impact: str, fix: str, snippet: str) -> None:
        fs.append(Finding(rule_id=rule, severity=sev, title=title, description=desc, root_cause=cause, risk_impact=impact, recommendation=fix,
                          file=source, category="runtime", confidence="medium", source="fwqa-monitor", snippet=snippet))

    by: dict[str, list[dict[str, Any]]] = {}
    for r in rows:
        by.setdefault(r["metric"], []).append(r)
    span_h = ((rows[-1]["t"] - rows[0]["t"]) / 3.6e6) if len(rows) > 1 else 0

    # leak: heap_used slope (bytes/hour) with a good linear fit, only meaningful over a long enough window
    hu = by.get("heap_used", [])
    if len(hu) >= 5 and span_h > 0:
        slope_ms, r2 = linreg([x["t"] for x in hu], [x["value"] for x in hu])
        per_h = slope_ms * 3.6e6
        lim = float(mc.get("leak_slope_bytes_per_hour", 8))
        st = "fail" if per_h > lim and r2 > 0.6 else "ok"
        metrics.append(Metric("heap.used_slope", round(per_h, 2), "B/h", lim, st, f"r2={r2:.2f} over {span_h:.1f} h"))
        if st == "fail":
            finding("MON-LEAK", "HIGH", f"Heap grows {per_h:.1f} B/h (r2={r2:.2f})", f"heap_used rises linearly over {span_h:.1f} h: {hu[0]['value']:.0f} -> {hu[-1]['value']:.0f} B.",
                    "Memory allocated per cycle is not released (or a buffer is appended to without bound).",
                    "On the 6 KB heap the device exhausts memory in the field after days; failures then look random.",
                    "Bisect by exercising one feature at a time while tracing heap_used; free on every error path.", "heap_used slope")
        metrics.append(Metric("heap.used_peak", max(x["value"] for x in hu), "B"))
    # fragmentation: largest free block versus total free
    lf, hf = by.get("heap_largest_free", []), by.get("heap_free", [])
    if lf and hf:
        n = min(len(lf), len(hf))
        worst = max((1 - lf[i]["value"] / hf[i]["value"]) for i in range(n) if hf[i]["value"] > 0) if n else 0
        st = "fail" if worst > 0.7 else "warn" if worst > 0.5 else "ok"
        metrics.append(Metric("heap.fragmentation_worst", round(worst, 3), "ratio", 0.5, st))
        if st != "ok":
            finding("MON-FRAG", "MEDIUM" if st == "warn" else "HIGH", f"Heap fragmentation up to {worst:.0%}",
                    "The largest free block is much smaller than the total free heap.", "Interleaved long- and short-lived allocations of different sizes.",
                    "An allocation of a size that fits in total free memory fails.", "Use fixed-size pools or allocate long-lived objects once at boot.", "heap_largest_free")
    # stack
    sf = by.get("stack_free", [])
    if sf:
        stack_total = float(mc.get("stack_bytes", cfg.get("analysis.stack_bytes", 2560)))
        used_peak = stack_total - min(x["value"] for x in sf)
        pct = 100 * used_peak / stack_total
        warn = float(mc.get("stack_warn_pct", 75))
        st = "fail" if pct >= 95 else "warn" if pct >= warn else "ok"
        metrics.append(Metric("stack.peak_used_pct", round(pct, 1), "%", warn, st, f"peak {used_peak:.0f} of {stack_total:.0f} B"))
        if st != "ok":
            finding("MON-STACK", "HIGH" if st == "fail" else "MEDIUM", f"Stack peak {pct:.0f}% of {stack_total:.0f} B",
                    "Measured stack depth is near the limit.", "Deep call chains or large locals on the busiest path.",
                    "Stack overflow corrupts the heap/data below it: unpredictable failure.", "Reduce locals/recursion; run the static STACK001 analysis for the path.", "stack_free")
    # task timing and starvation
    runs: dict[str, list[dict[str, Any]]] = {}
    for r in by.get("task_run", []):
        runs.setdefault(r["label"], []).append(r)
    gap_lim = float(mc.get("starvation_gap_ms", 2000))
    factor = float(mc.get("task_overrun_factor", 1.5))
    for task, rs in runs.items():
        durs = [x["value"] for x in rs]
        med = statistics.median(durs)
        mx = max(durs)
        if med > 0 and mx > med * factor * 3:
            metrics.append(Metric(f"task.{task}.max_ms", mx, "ms", med * factor, "warn", f"median {med:.1f} ms"))
            finding("MON-TIMING", "MEDIUM", f"Task {task} overran: {mx:.0f} ms vs median {med:.1f} ms",
                    f"{task} ran up to {mx / med:.1f}x its typical duration.", "Occasional blocking call or retry inside the task.",
                    "Other tasks (keys, watchdog, power control) are delayed by that long.", "Move the blocking part to a state-machine step with a deadline.", f"task {task}")
        gaps = [rs[i + 1]["t"] - rs[i]["t"] for i in range(len(rs) - 1)]
        if gaps and max(gaps) > gap_lim:
            metrics.append(Metric(f"task.{task}.max_gap_ms", max(gaps), "ms", gap_lim, "fail"))
            finding("MON-STARVE", "HIGH", f"Task {task} starved for {max(gaps):.0f} ms", f"No run of {task} for {max(gaps):.0f} ms (limit {gap_lim:.0f}).",
                    "A higher-priority loop or blocking call keeps the CPU.", "Delayed key scanning / power control / watchdog supervision.",
                    "Find the blocking section with the trace timestamps around the gap.", f"task gap {task}")
    # watchdog
    feeds = by.get("wdt_feed", [])
    wdt_ms = float(mc.get("wdt_timeout_ms", cfg.get("monitor.wdt_timeout_ms", 4000)))
    if len(feeds) > 2:
        gaps = [feeds[i + 1]["t"] - feeds[i]["t"] for i in range(len(feeds) - 1)]
        metrics.append(Metric("wdt.max_feed_gap_ms", max(gaps), "ms", wdt_ms * 0.5, "fail" if max(gaps) >= wdt_ms * 0.8 else "warn" if max(gaps) > wdt_ms * 0.5 else "ok"))
        if max(gaps) >= wdt_ms * 0.8:
            finding("MON-WDT", "HIGH", f"Watchdog fed with only {wdt_ms - max(gaps):.0f} ms margin", f"Longest gap between feeds {max(gaps):.0f} ms, timeout {wdt_ms:.0f} ms.",
                    "The main loop can block almost as long as the watchdog period.", "Occasional watchdog resets that are very hard to reproduce.",
                    "Feed from the supervised main loop and keep every blocking section well below half the period.", "wdt gap")
    resets = by.get("reset", [])
    if resets:
        metrics.append(Metric("resets.count", len(resets), "", 1, "warn" if len(resets) > 1 else "ok"))
        times = [r["t"] for r in resets]
        storm = any(times[i + 2] - times[i] < 600_000 for i in range(len(times) - 2))
        if storm:
            finding("MON-RSTSTORM", "CRITICAL", "Reset storm: 3 resets within 10 minutes", "The device rebooted at least three times in ten minutes.",
                    "A fault that recurs after every boot (corrupt store, hung peripheral).", "Boot loop: stove unusable, flash wear, battery drain.",
                    "Add a persistent reset counter with a degraded-mode breaker.", "resets")
    # communication health
    comm: dict[str, list[dict[str, Any]]] = {}
    for r in by.get("comm_ok", []):
        comm.setdefault(r["label"] or "link", []).append(r)
    for ch, rs in comm.items():
        ok = sum(1 for x in rs if x["value"] >= 1)
        rate = ok / len(rs)
        longest = cur = 0
        for x in rs:
            cur = cur + 1 if x["value"] < 1 else 0
            longest = max(longest, cur)
        metrics.append(Metric(f"comm.{ch}.success_pct", round(100 * rate, 1), "%", 90, "ok" if rate >= 0.9 else "warn"))
        metrics.append(Metric(f"comm.{ch}.longest_failure_run", longest, "ops", 10, "ok" if longest < 10 else "warn"))
        if longest >= 10 and rate < 0.9:
            finding("MON-COMM", "MEDIUM", f"Channel {ch}: {longest} consecutive failures", f"Success rate {rate:.0%}, longest failure run {longest}.",
                    "Link stays down and the retry logic keeps hammering it or gives up.", "Data not delivered; possible retry storm.", "Check back-off and escalation for this channel.", f"comm {ch}")
    return metrics, fs
