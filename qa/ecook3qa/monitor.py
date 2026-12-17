"""Runtime monitoring: per-scenario heap/stall/reset figures from the sim, stack frames, Keil memory and stack reports.

What is measured where (be honest about the host):
  * heap peak / leaks, main-loop stalls, resets, hard faults: measured in the simulation (sim_mon.c)
  * stack: host -fstack-usage frames (x86-32, a relative ranking only); the real ARM figure comes from the Keil
    static call graph (.htm "Maximum Stack Usage") when a local Keil build exists
  * RAM / flash use: Keil .map totals when present
  * CPU load: not measurable on the host; main-loop stall time is the proxy (time when keys/shut-off are not serviced)
"""
from __future__ import annotations

import re
from pathlib import Path

from .static_engine import Finding


def runtime_findings(cfg, db, run_id) -> list:
    m = cfg.raw.get("monitor", {})
    warn, fail = m.get("max_stall_ms_warn", 2000), m.get("max_stall_ms_fail", 10000)
    out = []
    rows = db.q("SELECT * FROM runtime_metrics WHERE run_id=?", (run_id,))
    worst = sorted(rows, key=lambda r: -(r["max_stall_ms"] or 0))
    for r in worst[:10]:
        if (r["max_stall_ms"] or 0) >= warn:
            sev = "high" if r["max_stall_ms"] >= fail else "medium"
            out.append(Finding(rule="runtime:main-loop-stall", tool="sim-monitor", severity=sev, file="(simulation)", line=0,
                               function=r["test_id"], category="runtime",
                               message=f"{r['test_id']}: main loop blocked for {r['max_stall_ms']} ms",
                               root_cause="A blocking wait (modem AT exchange, flash, delay) ran inside one main-loop pass.",
                               risk="Keys, display, shut-off timers and mains detection are not serviced during the stall.",
                               fix="Make the wait non-blocking (state machine) or bound it below the configured limit.",
                               snippet=f"stall-{r['test_id']}").finish())
    for r in rows:
        if (r["heap_live"] or 0) > 0 and not (r["resets"] or 0):
            out.append(Finding(rule="runtime:heap-leak", tool="sim-monitor", severity="medium", file="(simulation)", line=0,
                               function=r["test_id"], category="runtime",
                               message=f"{r['test_id']}: {r['heap_live']} B still allocated at the end ({r['allocs']} allocs, {r['frees']} frees)",
                               root_cause="An allocation (cJSON or payload buffer) is not freed on some path.",
                               risk="Heap exhaustion over days of operation on a 16 KB MCU.",
                               fix="Free on every exit path; prefer static buffers.", snippet=f"leak-{r['test_id']}").finish())
        if (r["hardfaults"] or 0) > 0:
            out.append(Finding(rule="runtime:hardfault", tool="sim-monitor", severity="critical", file="(simulation)", line=0,
                               function=r["test_id"], category="runtime", message=f"{r['test_id']}: {r['hardfaults']} hard fault(s)",
                               root_cause="Invalid memory access or illegal state in the firmware.", risk="Reset loop, data loss.",
                               fix="Reproduce with the scenario output; fix the faulting access.", snippet=f"hf-{r['test_id']}").finish())
    return out


def stack_report(cfg, objdir: Path, top=15) -> dict:
    frames = []
    for su in sorted(Path(objdir).glob("*.su")):
        for line in su.read_text(errors="replace").splitlines():
            parts = line.split("\t")
            if len(parts) >= 3:
                loc, size, kind = parts[0], int(parts[1]), parts[2]
                fn = loc.rsplit(":", 1)[-1]
                frames.append({"function": fn, "file": su.stem, "bytes": size, "kind": kind})
    frames.sort(key=lambda f: -f["bytes"])
    return {"frames_top": frames[:top], "functions": len(frames),
            "dynamic": [f for f in frames if "dynamic" in f["kind"]][:10]}


def stack_findings(cfg, rep) -> list:
    lim = cfg.raw.get("monitor", {}).get("stack_frame_warn_bytes", 256)
    out = []
    for f in rep.get("frames_top", []):
        if f["bytes"] >= lim:
            out.append(Finding(rule="runtime:stack", tool="stack-usage", severity="low", file=f"project/AP/{f['file']}.c", line=0,
                               function=f["function"], category="runtime",
                               message=f"{f['function']}() uses a {f['bytes']} B stack frame (host estimate)",
                               root_cause="Large local buffers or arrays on the stack.",
                               risk="Stack overflow into globals on a 16 KB RAM part when called deep in a GSM wait chain.",
                               fix="Move large buffers to static storage or reuse a shared work buffer; check the Keil call-graph depth.",
                               snippet=f"stack-{f['function']}").finish())
    return out


def keil_report(cfg) -> dict:
    """Parse the newest Keil .htm (static call graph) and .map if a local build exists (both are gitignored)."""
    rep = {}
    for d in cfg.raw.get("monitor", {}).get("keil_dirs", []):
        base = cfg.fw_root / d
        if not base.exists():
            continue
        htms = sorted(base.rglob("*.htm"), key=lambda p: p.stat().st_mtime, reverse=True)
        for h in htms:
            t = h.read_text(errors="replace")
            m = re.search(r"Maximum Stack Usage\s*=\s*(\d+)\s*bytes(?:\s*\+\s*Unknown\(([^)]*)\))?", t)
            if m:
                rep["stack_max_bytes"] = int(m.group(1))
                rep["stack_unknown"] = (m.group(2) or "").strip()
                cyc = re.findall(r"Mutually Recursive functions.*?<UL>(.*?)</UL>", t, re.S)
                rep["recursion"] = bool(cyc and cyc[0].strip())
                rep["htm"] = str(h.relative_to(cfg.fw_root))
                break
        maps = sorted(base.rglob("*.map"), key=lambda p: p.stat().st_mtime, reverse=True)
        for mp in maps:
            if "IAP" in mp.name.upper():
                continue                                   # the bootloader map; the application's is what matters
            t = mp.read_text(errors="replace")
            ro = re.search(r"Total RO\s+Size \(Code \+ RO Data\)\s+(\d+)", t)
            rw = re.search(r"Total RW\s+Size \(RW Data \+ ZI Data\)\s+(\d+)", t)
            if ro and rw:
                rep["flash_bytes"] = int(ro.group(1))
                rep["ram_bytes"] = int(rw.group(1))
                rep["map"] = str(mp.relative_to(cfg.fw_root))
                break
    return rep


def keil_findings(cfg, rep) -> list:
    m = cfg.raw.get("monitor", {})
    out = []
    if "ram_bytes" in rep and "stack_max_bytes" in rep:
        free = m.get("ram_bytes", 16384) - rep["ram_bytes"]
        if rep["stack_max_bytes"] > 0.8 * max(free, 1) or free < 512:
            out.append(Finding(rule="runtime:ram-headroom", tool="keil", severity="high", file=rep.get("map", ""), line=0,
                               message=f"RAM {rep['ram_bytes']} B used of {m.get('ram_bytes')} B; worst-case stack {rep['stack_max_bytes']} B",
                               root_cause="Static RAM plus worst-case stack leave little headroom.", risk="Stack overflow corrupts globals.",
                               fix="Reduce buffers or stack depth; check the call graph for the deepest chain.", category="runtime",
                               snippet="ram-headroom").finish())
    if rep.get("recursion"):
        out.append(Finding(rule="runtime:recursion", tool="keil", severity="medium", file=rep.get("htm", ""), line=0,
                           message="Keil call graph reports mutually recursive functions (unbounded stack)", category="runtime",
                           root_cause="Recursion makes the worst-case stack unbounded.", risk="Stack overflow.",
                           fix="Remove the recursion.", snippet="recursion").finish())
    return out
