"""Command line: python -m ecook3qa <command> [options]   (run from the qa/ directory or pass --config)."""
from __future__ import annotations

import argparse
import json
import sys
import time

from .config import load_config


def _cfg(a):
    return load_config(a.config, a.fw_root)


def cmd_all(a, static=True):
    from .pipeline import exit_code, run_pipeline
    cfg = _cfg(a)
    s = run_pipeline(cfg, trigger=a.trigger, scope=a.scope, select=a.select, variant=a.variant, workers=a.workers,
                     retries=a.retries, static=static and not a.no_static, since=a.since, timeout=a.timeout)
    return exit_code(s, a.fail_on)


def cmd_static(a):
    from .static_engine import run_static
    cfg = _cfg(a)
    fs = run_static(cfg, tools=tuple(a.tools.split(",")))
    for f in fs:
        if a.min_severity and ["critical", "high", "medium", "low", "info"].index(f.severity) > \
                ["critical", "high", "medium", "low", "info"].index(a.min_severity):
            continue
        print(f"{f.severity:8s} {f.rule:32s} {f.file}:{f.line} {f.function}\n         {f.message}")
    out = cfg.reports_dir / "static-latest.json"
    out.write_text(json.dumps([f.__dict__ for f in fs], indent=1))
    print(f"\n{len(fs)} findings -> {out}")
    return 1 if any(f.severity == "critical" for f in fs) and a.fail_on != "none" else 0


def cmd_fsm(a):
    from . import fsm
    cfg = _cfg(a)
    m = fsm.extract(cfg)
    issues = fsm.validate(cfg, m)
    print(f"{len(m.states)} states, {len(m.events)} events, {len(m.transitions)} transitions")
    for i in issues:
        print(f"{i['severity']:8s} {i['kind']:22s} {i['state'] or i['event']:28s} {i['message']}")
    (cfg.reports_dir / "fsm.mmd").write_text(fsm.mermaid(m))
    (cfg.reports_dir / "fsm.dot").write_text(fsm.dot(m))
    print(f"\ndiagrams -> {cfg.reports_dir / 'fsm.mmd'} (Mermaid), {cfg.reports_dir / 'fsm.dot'} (Graphviz: dot -Tsvg)")
    return 0


def cmd_impact(a):
    from . import impact
    from .db import DB
    cfg = _cfg(a)
    db = DB(cfg.db_path)
    base = a.since or (db.one("SELECT git_commit FROM test_runs WHERE finished IS NOT NULL ORDER BY id DESC LIMIT 1") or {"git_commit": None})["git_commit"]
    ch = impact.changed_functions(cfg, base)
    tests, untested = impact.impacted_tests(db, ch)
    print(f"base {(base or 'HEAD')[:8]}: {len(ch)} changed files")
    for f, v in ch.items():
        print(f"  {v['status']:9s} {f}: {', '.join(v['functions'][:10])}{' ...' if len(v['functions']) > 10 else ''}")
    print(f"impacted scenarios: {'all (no coverage map yet or header change)' if tests is None else ' '.join(tests) or 'none'}")
    print(f"changed functions without a scenario: {', '.join(untested) or 'none'}")
    return 0


def cmd_list(a):
    from .sim import Sim
    s = Sim(_cfg(a), a.variant)
    s.build()
    for t in s.list():
        print(t)
    return 0


def cmd_bugs(a):
    from .db import DB
    cfg = _cfg(a)
    db = DB(cfg.db_path)
    from .regression import seed_bugs
    seed_bugs(cfg, db)
    for b in db.bugs(a.status):
        print(f"{b['id']:12s} {b['severity']:8s} {b['status']:11s} {b['category']:13s} {b['title'][:80]}  [{', '.join(json.loads(b['linked_tests'] or '[]'))}]")
    return 0


def cmd_history(a):
    from .db import DB
    db = DB(_cfg(a).db_path)
    print(f"{'run':>5} {'when':16} {'trigger':8} {'scope':9} {'variant':10} {'commit':9} {'pass':>5} {'fail':>5} {'lines%':>7}")
    for r in db.q("SELECT * FROM test_runs WHERE finished IS NOT NULL ORDER BY id DESC LIMIT ?", (a.n,)):
        print(f"{r['id']:5d} {time.strftime('%Y-%m-%d %H:%M', time.localtime(r['started'])):16} {r['trigger']:8} {r['scope']:9} "
              f"{(r['variant'] or ''):10} {(r['git_commit'] or '')[:8]:9} {r['passed']:5d} {r['failed']:5d} {('' if r['line_cov'] is None else r['line_cov']):>7}")
    return 0


def cmd_watch(a):
    from . import impact
    from .pipeline import run_pipeline
    cfg = _cfg(a)
    poll = cfg.raw.get("watch", {}).get("poll_s", 30)
    full_every = cfg.raw.get("watch", {}).get("full_run_every_h", 24) * 3600
    last_hash, last_full = None, 0.0
    print(f"watching {cfg.fw_root} every {poll} s (full run every {full_every // 3600} h); Ctrl+C to stop")
    while True:
        try:
            h = impact.git_info(cfg)["tree_hash"]
            now = time.time()
            if now - last_full > full_every:
                run_pipeline(cfg, trigger="watch", scope="full", variant=a.variant)
                last_full, last_hash = time.time(), h
            elif h != last_hash:
                if last_hash is not None:
                    time.sleep(poll)                 # let an editor save burst settle
                    h = impact.git_info(cfg)["tree_hash"]
                run_pipeline(cfg, trigger="watch", scope="impacted", variant=a.variant)
                last_hash = h
            time.sleep(poll)
        except KeyboardInterrupt:
            return 0
        except Exception as ex:                      # keep watching; report the error
            print(f"[watch] run failed: {ex}", file=sys.stderr)
            time.sleep(poll * 4)


def main(argv=None):
    p = argparse.ArgumentParser(prog="ecook3qa", description="eCook3 firmware QA agent")
    p.add_argument("--config", help="path to the config (default qa/ecook3qa.json)")
    p.add_argument("--fw-root", help="firmware repository root (default from config)")
    sub = p.add_subparsers(dest="cmd")

    def run_opts(sp):
        sp.add_argument("--scope", choices=["full", "impacted"], default="impacted")
        sp.add_argument("--select", nargs="+", help="scenario ids or prefixes (=ID for exact)")
        sp.add_argument("--variant", default="as-is")
        sp.add_argument("--trigger", default="manual", choices=["manual", "watch", "ci", "auto"])
        sp.add_argument("--workers", type=int, default=0)
        sp.add_argument("--retries", type=int)
        sp.add_argument("--timeout", type=float)
        sp.add_argument("--since", help="git ref to diff against (default: commit of the previous run)")
        sp.add_argument("--no-static", action="store_true")
        sp.add_argument("--fail-on", choices=["new", "any", "none"], default="new")

    sp = sub.add_parser("all", help="static + FSM + scenarios + coverage + regression + risks + gaps + reports"); run_opts(sp)
    sp = sub.add_parser("run", help="scenarios only (no static/FSM)"); run_opts(sp)
    sp = sub.add_parser("static", help="static analysis only")
    sp.add_argument("--tools", default="rules,gcc,cppcheck,clang-tidy")
    sp.add_argument("--min-severity", choices=["critical", "high", "medium", "low", "info"])
    sp.add_argument("--fail-on", choices=["new", "any", "none"], default="none")
    sub.add_parser("fsm", help="extract and validate the state machine, write diagrams")
    sp = sub.add_parser("impact", help="changed functions and impacted scenarios"); sp.add_argument("--since")
    sp = sub.add_parser("list", help="list scenarios"); sp.add_argument("--variant", default="as-is")
    sp = sub.add_parser("bugs", help="bug database"); sp.add_argument("--status")
    sp = sub.add_parser("history", help="recent runs"); sp.add_argument("-n", type=int, default=20)
    sp = sub.add_parser("watch", help="re-run on every change; full run daily"); sp.add_argument("--variant", default="as-is")

    a = p.parse_args(argv)
    if not a.cmd:
        p.print_help()
        return 2
    return {"all": cmd_all, "run": lambda x: cmd_all(x, static=False), "static": cmd_static, "fsm": cmd_fsm, "impact": cmd_impact,
            "list": cmd_list, "bugs": cmd_bugs, "history": cmd_history, "watch": cmd_watch}[a.cmd](a)
