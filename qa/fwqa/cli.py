"""Command line interface:  python -m fwqa <command>   (run `python -m fwqa -h`)"""
from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

from . import __version__
from .config import load_config
from .models import SEVERITIES, SEV_RANK


def _p(*a: object) -> None:
    print(*a, flush=True)


def _cfg(args):
    return load_config(args.config)


# ---- commands ---------------------------------------------------------------------------------------------------------------------------
def cmd_run(args) -> int:
    from .pipeline import Agent, RunOptions
    cfg = _cfg(args)
    opt = RunOptions(trigger=args.trigger, external=args.external, run_tests=not args.no_tests, run_sim=not args.no_sim, generate=not args.no_generate,
                     history=not args.no_history, pattern=args.pattern, backends=args.backend, kinds=args.kind, update_golden=args.update_golden,
                     update_baseline=args.update_baseline, trace=Path(args.trace) if args.trace else None, formats=tuple(args.format.split(",")),
                     workers=args.workers, retries=args.retries, only_changed=args.changed, fail_on_new=args.fail_on_new)
    out = Agent(cfg, None if not args.quiet else (lambda m: None)).run(opt)
    s = out.payload["summary"]
    t, f = s["tests"], s["findings"]
    _p(f"\nrun #{out.run_id}: {'PASS' if out.passed else 'FAIL'}")
    for r in s["gate"]["reasons"]:
        _p(f"  - {r}")
    _p(f"tests: {t['passed']} passed, {t['failed']} failed, {t['error']} error, {t['xfailed']} xfail, {t['skipped']} skipped, {t['flaky']} flaky "
       f"(+{t['imported']} imported sim results)")
    _p("findings: " + ", ".join(f"{k} {f['by_severity'].get(k, 0)}" for k in reversed(SEVERITIES)) + f"  (new {f['new']}, fixed {f['fixed']})")
    _p(f"fsm issues: {s['fsm']['total']}   open bugs: {s['bugs']['open']} ({s['bugs']['open_high']} HIGH+)")
    for fmt, p in out.paths.items():
        _p(f"report[{fmt}]: {p}")
    return out.exit_code


def cmd_analyze(args) -> int:
    from .analysis.run import run_analysis
    cfg = _cfg(args)
    res = run_analysis(cfg, external=args.external, only_rules=set(args.rule) if args.rule else None, log=lambda m: print(f"[fwqa] {m}", file=sys.stderr))
    floor = SEV_RANK[args.min_severity]
    shown = [f for f in res.findings if SEV_RANK[f.severity] >= floor]
    if args.json:
        _p(json.dumps([f.to_dict() for f in shown], indent=1))
        return 0
    by: dict[str, int] = {}
    for f in res.findings:
        by[f.severity] = by.get(f.severity, 0) + 1
    _p(f"{len(res.findings)} findings in {res.stats['seconds']} s: " + ", ".join(f"{k} {by.get(k, 0)}" for k in reversed(SEVERITIES)))
    for f in shown[: args.limit]:
        _p(f"\n[{f.severity}] {f.rule_id} {f.title}\n  {f.file}:{f.line} {f.function}()  confidence={f.confidence}\n  root cause: {f.root_cause}\n  impact:     {f.risk_impact}\n  fix:        {f.recommendation}")
    if len(shown) > args.limit:
        _p(f"\n... {len(shown) - args.limit} more (use --limit / --json)")
    return 1 if args.fail and any(SEV_RANK[f.severity] >= SEV_RANK["HIGH"] for f in res.findings) else 0


def cmd_fsm(args) -> int:
    from .analysis.run import run_analysis
    from .fsm import to_dot, to_mermaid, to_svg
    cfg = _cfg(args)
    res = run_analysis(cfg, only_rules={"__none__"})
    out = Path(args.out) if args.out else cfg.data_path("fsm")
    out.mkdir(parents=True, exist_ok=True)
    for m in res.fsm_models:
        issues = [i for i in res.fsm_issues if i.fsm == m.name]
        (out / f"{m.name}.mmd").write_text(to_mermaid(m, issues), encoding="utf-8")
        (out / f"{m.name}.dot").write_text(to_dot(m, issues), encoding="utf-8")
        (out / f"{m.name}.svg").write_text(to_svg(m, issues), encoding="utf-8")
        _p(f"\n== {m.name}: {len(m.states)} states, {len(m.edges)} transitions, init {m.init}, safe {m.safe}")
        reach = m.reachable()
        for s in m.states:
            outs = sorted({f"{e.event}->{e.dst}" for e in m.edges if e.src == s and e.certainty == "definite" and e.dst != s})
            _p(f"  {s:<22}{'' if s in reach else ' [UNREACHABLE]'} {', '.join(outs[:6])}{' ...' if len(outs) > 6 else ''}")
        for i in issues:
            _p(f"  [{i.severity}] {i.code} {i.title}")
    _p(f"\ndiagrams written to {out}")
    return 0


def cmd_discover(args) -> int:
    from .testing import discover
    cfg = _cfg(args)
    specs = discover(cfg)
    by: dict[str, int] = {}
    for s in specs:
        by[s.backend] = by.get(s.backend, 0) + 1
    _p(f"{len(specs)} tests: " + ", ".join(f"{k} {v}" for k, v in sorted(by.items())))
    if args.list:
        for s in specs:
            _p(f"  {s.test_id:<60} {s.kind:<10} {s.title[:70]}")
    return 0


def cmd_generate(args) -> int:
    from .analysis.run import run_analysis
    from .db import Store
    from .generate import generate_all
    cfg = _cfg(args)
    res = run_analysis(cfg)
    res.save(cfg.data_path("last_analysis.json"))
    with Store(cfg.db_path) as st:
        out = generate_all(cfg, st, res, update_golden=args.update_golden, update_baseline=args.update_baseline, history=not args.no_history)
    _p(json.dumps(out, indent=1))
    return 0


def cmd_report(args) -> int:
    from .report import write_reports
    cfg = _cfg(args)
    d = cfg.reports_dir
    p = d / (f"run_{args.run:04d}.json" if args.run else "latest.json")
    if not p.exists():
        _p(f"no report data at {p}")
        return 2
    payload = json.loads(p.read_text(encoding="utf-8"))
    paths = write_reports(cfg, payload, tuple(args.format.split(",")))
    for k, v in paths.items():
        _p(f"{k}: {v}")
    return 0


def cmd_history(args) -> int:
    from .db import Store
    cfg = _cfg(args)
    with Store(cfg.db_path) as st:
        _p(f"{'run':>4}  {'started':<26} {'status':<8} {'trigger':<10} {'commit':<10} summary")
        for r in reversed(st.recent_runs(args.n)):
            s = json.loads(r["summary_json"] or "{}")
            t = s.get("tests", {})
            _p(f"{r['run_id']:>4}  {r['started_at']:<26} {r['status']:<8} {r['trigger']:<10} {(r['git_commit'] or '')[:8]:<10} "
               f"tests {t.get('passed', 0)}p/{t.get('failed', 0)}f  findings {s.get('findings', {}).get('total', '?')}")
        _p("\nopen bugs:")
        for b in st.q("SELECT * FROM v_open_bugs LIMIT ?", (args.bugs,)):
            _p(f"  BUG-{b['bug_id']:<4} [{b['severity']:<8}] {b['title'][:90]}  ({b['file']}:{b['line']})  class={b['category']}")
        fl = st.q("SELECT * FROM v_flaky_tests LIMIT 10")
        if fl:
            _p("\nflaky tests:")
            for r in fl:
                _p(f"  {r['test_id']}  {r['flaky_pct']}% of {r['runs_total']} runs")
    return 0


def cmd_triage(args) -> int:
    from .analysis.engine import Triage
    from .db import Store
    cfg = _cfg(args)
    tri = Triage(cfg.data_path("triage.json"))
    if args.accept_tripwire:
        d = tri.data.setdefault("_tripwires_accepted", {"status": "meta", "shas": []})
        if args.accept_tripwire not in d["shas"]:
            d["shas"].append(args.accept_tripwire)
        tri.path.write_text(json.dumps(tri.data, indent=2, sort_keys=True), encoding="utf-8")
        _p(f"tripwire {args.accept_tripwire} accepted")
        return 0
    with Store(cfg.db_path) as st:
        row = st.one("SELECT * FROM Bugs WHERE bug_id=?", (int(args.ref),)) if args.ref.isdigit() else st.bug_by_fp(args.ref)
        if row is None:
            _p(f"no bug {args.ref!r}")
            return 2
        status = args.status
        tri.mark(row["fingerprint"], status, args.note or "", {"rule_id": row["rule_id"], "bug_id": row["bug_id"]})
        st.set_bug_fields(row["bug_id"], status={"false_positive": "false_positive", "accepted": "wontfix", "open": "open"}[status])
        _p(f"BUG-{row['bug_id']} -> {status}. The finding is suppressed from now on; the agent records this to tune rule {row['rule_id']}.")
    return 0


def _risks_markdown() -> str:
    from .faults.catalog import FAULTS
    from .risks import RISKS
    out = ["# Firmware risk catalogue and fault-injection matrix", "",
           "Generated by `python -m fwqa risks --markdown`; edit `fwqa/risks/catalog.py` / `fwqa/faults/catalog.py`, not this file.", ""]
    for r in RISKS:
        out += [f"## {r.id} {r.name}  ({r.level})", "", f"- **Trigger condition:** {r.trigger}", f"- **Risk level:** {r.level} (raised one notch by the agent when HIGH+ static evidence has fewer than 2 passing behavioural tests)",
                f"- **Impact:** {r.impact}", f"- **Mitigation:** {r.mitigation}", "- **Proposed test coverage:**"]
        out += [f"  - `{p.id}` ({p.kind}) {p.title}: {p.how}" for p in r.proposed]
        if r.faults:
            out.append("- **Fault injections:** " + ", ".join(r.faults))
        out.append("")
    out += ["## Fault-injection catalogue", "", "| id | fault | simulator support | recovery to verify | risks |", "|---|---|---|---|---|"]
    for f in FAULTS:
        gap = f" **Gap:** {f.gap_note}" if f.gap_note else ""
        out.append(f"| {f.id} | {f.name} | {f.support} | {f.recovery}{gap} | {', '.join(f.risks)} |".replace("\n", " "))
    return "\n".join(out) + "\n"


def cmd_risks(args) -> int:
    if getattr(args, "markdown", False):
        sys.stdout.write(_risks_markdown())
        return 0
    from .risks import RISKS
    for r in RISKS:
        _p(f"\n{r.id} [{r.level}] {r.name}\n  trigger:    {r.trigger}\n  impact:     {r.impact}\n  mitigation: {r.mitigation}")
        for p in r.proposed:
            _p(f"  test {p.id} ({p.kind}): {p.title}")
    return 0

def cmd_monitor(args) -> int:
    from .monitor import analyze_trace, load_trace, parse_map
    cfg = _cfg(args)
    ms = []
    for tgt in cfg.get("target", []):
        if tgt.get("map_file"):
            ms += parse_map(cfg.abs(tgt["map_file"]), cfg, tgt["name"])
    fs = []
    if args.trace:
        tm, fs = analyze_trace(load_trace(Path(args.trace)), cfg, Path(args.trace).name)
        ms += tm
    for m in ms:
        _p(f"{m.status.upper():<5} {m.name:<34} {m.value:>12g} {m.unit:<4} {m.note}")
    for f in fs:
        _p(f"[{f.severity}] {f.rule_id} {f.title}: {f.description}")
    return 1 if any(m.status == "fail" for m in ms) else 0


def cmd_learn(args) -> int:
    from .db import Store
    cfg = _cfg(args)
    with Store(cfg.db_path) as st:
        for k in ("categories", "hotspots", "recurring_failures", "coverage_gaps", "rule_stats"):
            _p(f"== {k}\n{json.dumps(st.kget(k, {}), indent=1)}")
    return 0


def cmd_doctor(args) -> int:
    from .testing.backends import BACKENDS, RunCtx
    cfg = _cfg(args)
    ctx = RunCtx(cfg)
    _p(f"fwqa {__version__}  python {sys.version.split()[0]}  config {cfg.path}")
    _p(f"firmware root: {cfg.root}")
    _p(f"c compiler: {cfg.find_c_compiler()}   cppcheck: {cfg.find_tool('cppcheck')}   clang-tidy: {cfg.find_tool('clang-tidy')}   git: {bool(__import__('shutil').which('git'))}")
    for n, b in BACKENDS.items():
        ok, why = b.available(ctx)
        _p(f"backend {n:<7}: {'ready' if ok else 'unavailable: ' + why}")
    for t in cfg.get("target", []):
        up = cfg.root / t.get("uvprojx", "")
        mp = cfg.root / t.get("map_file", "") if t.get("map_file") else None
        _p(f"target {t['name']}: uvprojx {'found' if up.exists() else 'MISSING (using qa/sources.%s.lock)' % t['name']}, map {'found' if mp and mp.exists() else 'missing (snapshot)'}")
    return 0


def cmd_watch(args) -> int:
    from .pipeline import Agent, RunOptions
    cfg = _cfg(args)
    roots = [cfg.root / "project", cfg.root / "utilities", cfg.qa_dir / "testsuites"]

    def snap() -> dict[str, float]:
        out: dict[str, float] = {}
        for r in roots:
            for p in r.rglob("*"):
                if p.suffix in (".c", ".h", ".py") and p.is_file():
                    out[str(p)] = p.stat().st_mtime
        return out

    last = snap()
    _p(f"watching {len(last)} files, every {args.interval}s (Ctrl+C to stop)")
    Agent(cfg).run(RunOptions(trigger="watch", run_sim=False, only_changed=True, history=False))
    try:
        while True:
            time.sleep(args.interval)
            cur = snap()
            if cur != last:
                changed = sorted(k for k in cur if last.get(k) != cur[k])[:5]
                _p(f"change detected: {[Path(c).name for c in changed]}")
                last = cur
                time.sleep(1.0)
                try:
                    Agent(cfg).run(RunOptions(trigger="watch", run_sim=False, only_changed=True, history=False))
                except Exception as e:
                    _p(f"run failed: {e}")
    except KeyboardInterrupt:
        return 0


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(prog="fwqa", description="Autonomous firmware testing and review agent (eCook3)")
    ap.add_argument("--config", help="path to fwqa.toml (default: qa/fwqa.toml)")
    ap.add_argument("--version", action="version", version=f"fwqa {__version__}")
    sub = ap.add_subparsers(dest="cmd", required=True)

    r = sub.add_parser("run", help="full cycle: analyse, generate tests, run tests, assess risks, learn, report")
    r.add_argument("--trigger", default="manual")
    r.add_argument("--external", action="store_true", help="also run cppcheck / clang-tidy")
    r.add_argument("--no-tests", action="store_true")
    r.add_argument("--no-sim", action="store_true", help="never try to run the Linux simulator; import stored results")
    r.add_argument("--no-generate", action="store_true")
    r.add_argument("--no-history", action="store_true", help="skip mining git fix commits")
    r.add_argument("-k", "--pattern", help="regex over test ids/titles")
    r.add_argument("--backend", action="append", choices=["pytest", "hostc", "sim", "ctest"])
    r.add_argument("--kind", action="append")
    r.add_argument("--update-golden", action="store_true", help="accept the current FSM transition tables as the new golden")
    r.add_argument("--update-baseline", action="store_true", help="accept the current findings as the new quality-gate baseline")
    r.add_argument("--trace", help="runtime trace (CSV/JSONL) to analyse")
    r.add_argument("--format", default="html,md,json")
    r.add_argument("--workers", type=int)
    r.add_argument("--retries", type=int)
    r.add_argument("--changed", action="store_true", help="only tests related to changed files, failing ones and new ones")
    r.add_argument("--fail-on-new", default="HIGH", choices=SEVERITIES)
    r.add_argument("--quiet", action="store_true")
    r.set_defaults(fn=cmd_run)

    a = sub.add_parser("analyze", help="static analysis only")
    a.add_argument("--external", action="store_true")
    a.add_argument("--rule", action="append")
    a.add_argument("--min-severity", default="MEDIUM", choices=SEVERITIES)
    a.add_argument("--limit", type=int, default=25)
    a.add_argument("--json", action="store_true")
    a.add_argument("--fail", action="store_true", help="exit 1 when any HIGH+ finding exists")
    a.set_defaults(fn=cmd_analyze)

    f = sub.add_parser("fsm", help="extract, validate and draw the state machines")
    f.add_argument("--out")
    f.set_defaults(fn=cmd_fsm)

    d = sub.add_parser("discover", help="list tests across all backends")
    d.add_argument("--list", action="store_true")
    d.set_defaults(fn=cmd_discover)

    g = sub.add_parser("generate", help="(re)generate tests into qa/generated")
    g.add_argument("--update-golden", action="store_true")
    g.add_argument("--update-baseline", action="store_true")
    g.add_argument("--no-history", action="store_true")
    g.set_defaults(fn=cmd_generate)

    rp = sub.add_parser("report", help="re-render a stored run")
    rp.add_argument("--run", type=int)
    rp.add_argument("--format", default="html,md,json")
    rp.set_defaults(fn=cmd_report)

    h = sub.add_parser("history", help="run history, open bugs, flaky tests")
    h.add_argument("-n", type=int, default=10)
    h.add_argument("--bugs", type=int, default=30)
    h.set_defaults(fn=cmd_history)

    t = sub.add_parser("triage", help="mark a bug as false positive / accepted (the agent learns from it)")
    t.add_argument("ref", nargs="?", default="", help="bug id or fingerprint")
    t.add_argument("status", nargs="?", choices=["false_positive", "accepted", "open"])
    t.add_argument("--note")
    t.add_argument("--accept-tripwire", metavar="SHA")
    t.set_defaults(fn=cmd_triage)

    sp = sub.add_parser("risks", help="print the firmware risk catalogue")
    sp.add_argument("--markdown", action="store_true", help="emit the catalogue (risks + fault matrix) as Markdown")
    sp.set_defaults(fn=cmd_risks)
    m = sub.add_parser("monitor", help="linker-map budgets and optional runtime trace analysis")
    m.add_argument("--trace")
    m.set_defaults(fn=cmd_monitor)
    sub.add_parser("learn", help="show what the agent has learned").set_defaults(fn=cmd_learn)
    sub.add_parser("doctor", help="check the environment").set_defaults(fn=cmd_doctor)
    w = sub.add_parser("watch", help="re-run on every source change")
    w.add_argument("--interval", type=float, default=5.0)
    w.set_defaults(fn=cmd_watch)
    return ap


def main(argv: list[str] | None = None) -> int:
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass
    args = build_parser().parse_args(argv)
    if args.cmd == "triage" and not args.accept_tripwire and (not args.ref or not args.status):
        build_parser().error("triage needs <ref> <status> (or --accept-tripwire SHA)")
    try:
        return int(args.fn(args) or 0)
    except KeyboardInterrupt:
        return 130
