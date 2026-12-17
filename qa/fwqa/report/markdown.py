"""Markdown report (for PR comments, chat, and reading in the repo)."""
from __future__ import annotations

from typing import Any

SEV_ORDER = ["CRITICAL", "HIGH", "MEDIUM", "LOW", "INFO"]
ICON = {"CRITICAL": "[CRIT]", "HIGH": "[HIGH]", "MEDIUM": "[MED]", "LOW": "[LOW]", "INFO": "[INFO]"}


def _cell(s: Any) -> str:
    return str(s if s is not None else "").replace("|", "\\|").replace("\n", " ")


def to_markdown(p: dict[str, Any], max_findings: int = 60) -> str:
    m, s = p["meta"], p["summary"]
    L: list[str] = []
    a = L.append
    a(f"# {m['project']} firmware QA report: run #{m['run_id']}")
    a("")
    a(f"*{m['started_at']}*  |  trigger `{m['trigger']}`  |  commit `{(m['git'].get('commit') or 'n/a')[:10]}`"
      f"{' (dirty tree)' if m['git'].get('dirty') else ''}  |  branch `{m['git'].get('branch') or 'n/a'}`  |  firmware `{m.get('fw_version') or '?'}`")
    a("")
    gate = s["gate"]
    a(f"## Verdict: **{'PASS' if gate['passed'] else 'FAIL'}**")
    for r in gate["reasons"]:
        a(f"- {r}")
    a("")
    t = s["tests"]
    a("## Summary")
    a("")
    a("| | |")
    a("|---|---|")
    a(f"| Tests executed here | {t['executed']} ({t['passed']} passed, {t['failed']} failed, {t['error']} error, {t['xfailed']} known-bug xfail, {t['skipped']} skipped, {t['flaky']} flaky) |")
    a(f"| Imported simulator results | {t['imported']} scenarios ({t['imported_failed']} failing in the stored result files) |")
    a(f"| New failures / fixed / still failing | {len(s['new_failures'])} / {len(s['fixed_failures'])} / {len(s['still_failing'])} |")
    f = s["findings"]
    a(f"| Static findings | {f['total']} (" + ", ".join(f"{k} {f['by_severity'].get(k, 0)}" for k in SEV_ORDER) + f") - {f['new']} new, {f['fixed']} fixed since last run |")
    a(f"| State-machine issues | {s['fsm']['total']} ({s['fsm']['high']} HIGH+), {s['fsm']['new']} new |")
    b = s["bugs"]
    a(f"| Bug database | {b['open']} open ({b['open_high']} HIGH+), {b['opened']} opened, {b['reopened']} reopened, {b['fixed']} fixed this run |")
    for c in s["coverage"]:
        d = "" if c["delta"] is None else f" ({c['delta']:+.1f})"
        a(f"| Coverage: {c['kind']} | {c['now']:.1f}%{d} |")
    a("")
    if s["new_failures"] or s["fixed_failures"]:
        a("### Changes since the previous run")
        for x in s["new_failures"]:
            a(f"- NEW FAILURE `{x}`")
        for x in s["fixed_failures"]:
            a(f"- fixed `{x}`")
        a("")
    if p["unavailable"]:
        a("### Not executed here")
        for k, v in p["unavailable"].items():
            a(f"- **{k}**: {v}")
        a("")
    failing = [x for x in p["tests"] if x["status"] in ("failed", "error", "xpassed")]
    if failing:
        a("## Failing tests")
        a("")
        a("| Test | Status | Kind | Message |")
        a("|---|---|---|---|")
        for x in failing[:50]:
            a(f"| `{x['test_id']}` | {x['status']}{' (imported)' if x['backend'] == 'import' else ''} | {x['kind']} | {_cell(x['message'])[:160]} |")
        a("")
    a("## Static analysis findings")
    a("")
    fs = [x for x in p["findings"] if x["severity"] in ("CRITICAL", "HIGH", "MEDIUM")]
    a(f"Showing {min(len(fs), max_findings)} of {len(fs)} CRITICAL/HIGH/MEDIUM findings (full list in the HTML/JSON report).")
    a("")
    for x in fs[:max_findings]:
        new = " **NEW**" if x.get("is_new") else ""
        a(f"### {ICON[x['severity']]} {x['rule_id']}: {x['title']}{new}")
        a(f"- **Location**: `{x['file']}:{x['line']}`" + (f" in `{x['function']}()`" if x["function"] else "") + f"  |  confidence {x['confidence']}  |  source {x['source']}")
        a(f"- **Description**: {x['description']}")
        a(f"- **Root cause**: {x['root_cause']}")
        a(f"- **Risk / impact**: {x['risk_impact']}")
        a(f"- **Recommended fix**: {x['recommendation']}")
        a("")
    a("## State machines")
    a("")
    for fm in p["fsm"]:
        a(f"### {fm['name']}: {fm['description']}")
        a(f"{len(fm['states'])} states, {fm['edges']} transitions, model digest `{fm['digest']}`" + (" **(model changed since last run)**" if fm.get("drift") else ""))
        a("")
        a("```mermaid")
        a(fm["mermaid"].rstrip())
        a("```")
        a("")
        if fm["issues"]:
            a("| Sev | Code | Issue | State / event | Where |")
            a("|---|---|---|---|---|")
            for i in fm["issues"]:
                a(f"| {i['severity']} | {i['code']} | {_cell(i['title'])} | {_cell(i['state'] or i['event'])} | `{i['file']}:{i['line']}` |")
            a("")
    a("## Firmware risk register")
    a("")
    a("| Risk | Level | Status | Defect evidence | Tests (pass/total) |")
    a("|---|---|---|---|---|")
    for r in p["risks"]:
        a(f"| {r['id']} {r['name']} | {r['level']} | {r['status']} | {len(r['evidence'])} | {r['tests_passing']}/{r['tests_total']} |")
    a("")
    for r in p["risks"]:
        a(f"### {r['id']}: {r['name']}  (level {r['level']}, {r['status']})")
        a(f"- **Trigger**: {r['trigger']}")
        a(f"- **Impact**: {r['impact']}")
        a(f"- **Mitigation**: {r['mitigation']}")
        if r["evidence"]:
            a("- **Evidence found in code**:")
            for e in r["evidence"][:6]:
                a(f"  - {e['severity']} {e['text']}" + (f" (`{e['file']}:{e['line']}`)" if e["file"] else ""))
        a("- **Proposed test coverage**:")
        for pr in r["proposed"]:
            a(f"  - [{'x' if pr['implemented'] else ' '}] `{pr['id']}` ({pr['kind']}) {pr['title']}")
        a("")
    a("## Resource budget")
    a("")
    a("| Metric | Value | Limit | Status |")
    a("|---|---|---|---|")
    for x in p["metrics"]:
        a(f"| {x['name']} | {x['value']:g} {x['unit']} | {'' if x['limit'] is None else format(x['limit'], 'g')} | {x['status']} |")
    a("")
    L2 = p["learning"]
    a("## What the agent learned")
    a("")
    if L2["category_counts"]:
        a("Bug classes: " + ", ".join(f"{k} ({v})" for k, v in sorted(L2["category_counts"].items(), key=lambda kv: -kv[1])))
        a("")
    if L2["hotspots"]:
        a("Defect hotspots:")
        for h in L2["hotspots"][:6]:
            a(f"- `{h['file']}`: score {h['score']}, {h['open']} open of {h['total']}, mostly {h['top_category']}")
        a("")
    if L2["gaps"]:
        a(f"Coverage gaps ({len(L2['gaps'])}):")
        for g in L2["gaps"][:25]:
            a(f"- [{g['kind']}] {g['text']}")
        a("")
    return "\n".join(L) + "\n"
