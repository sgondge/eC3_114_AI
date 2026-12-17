"""Reports after every run: Markdown, HTML and JSON (data/reports/run-NNNNN/ and data/reports/latest.*)."""
from __future__ import annotations

import html
import json
import shutil
import time
from collections import Counter
from pathlib import Path

from .db import DB
from .static_engine import SEVERITIES

STATUS_ICON = {"pass": "pass", "flaky": "FLAKY", "fail": "FAIL", "timeout": "TIMEOUT", "error": "CRASH"}


def _cov_rows(cfg, run_id):
    db = DB(cfg.db_path)
    rows = db.q("SELECT * FROM coverage_history WHERE run_id=? ORDER BY file", (run_id,))
    db.close()
    return rows


def _delta(cur, prev):
    if cur is None or prev is None:
        return ""
    d = round(cur - prev, 1)
    return f" ({'+' if d >= 0 else ''}{d})"


def _md_table(headers, rows):
    out = ["| " + " | ".join(headers) + " |", "|" + "---|" * len(headers)]
    for r in rows:
        out.append("| " + " | ".join(str(x).replace("|", "\\|").replace("\n", " ") for x in r) + " |")
    return out


def markdown(cfg, s) -> str:
    reg, cov, prevc = s["regression"], s.get("coverage", {}), s.get("coverage_prev") or {}
    fsev = Counter(f["severity"] for f in s["findings"])
    fnew = Counter(f["severity"] for f in s["findings"] if f["state"] == "new")
    risk_st = Counter(r["status"] for r in s["risks"])
    L = [f"# eCook3 firmware QA report: run {s['run_id']}", "",
         f"{time.strftime('%Y-%m-%d %H:%M')} · trigger **{s['trigger']}** · scope **{s['scope']}** ({s['selected']} of {s['available']} scenarios) · "
         f"variant `{s['variant']}` · `{s['git'].get('branch')}` @ `{(s['git'].get('commit') or '')[:8]}`"
         f"{' + uncommitted changes' if s['git'].get('dirty') else ''} · {s['executor']} · {s['duration_s']} s", "",
         "## Summary", ""]
    L += _md_table(["", "Result"], [
        ["Scenarios", f"{s['passed']} passed, {s['failed']} failed"],
        ["Checks", f"{s['checks_passed']} passed, {s['checks_failed']} failed"],
        ["New failures", len(reg["new_failures"]) or "none"],
        ["Fixed since last run", len(reg["fixed"]) or "none"],
        ["Flaky (passed on retry)", len(reg["flaky"]) or "none"],
        ["Coverage", (f"lines {cov.get('line_cov')}%{_delta(cov.get('line_cov'), prevc.get('line_cov'))}, functions "
                      f"{cov.get('func_cov')}%{_delta(cov.get('func_cov'), prevc.get('func_cov'))}") if cov.get("line_cov") is not None
         else "partial run (full runs record coverage)"],
        ["Findings", ", ".join(f"{fsev[k]} {k}" + (f" ({fnew[k]} new)" if fnew[k] else "") for k in SEVERITIES if fsev[k]) or "none"],
        ["Resolved findings", s.get("findings_resolved", 0)],
        ["Open bugs", ", ".join(f"{n} {k}" for k, n in Counter(b["severity"] for b in s["open_bugs"]).most_common()) or "none"],
        ["Bugs this run", f"{len(s['bugs']['created'])} created, {len(s['bugs']['reopened'])} reopened (regressions), {len(s['bugs']['closed'])} closed"],
        ["Risks", ", ".join(f"{n} {k}" for k, n in risk_st.most_common())],
        ["Test gaps generated", f"{len(s['gaps'])} (see qa/generated/ecook3qa/CLAUDE_TASKS.md)"],
    ])
    fails = [r for r in s["results"] if r["status"] not in ("pass",)]
    if fails:
        L += ["", "## Failing scenarios", ""]
        rows = []
        for r in fails:
            f = r["failures"][0] if r["failures"] else {"check": "", "detail": ""}
            tag = "NEW" if r["id"] in reg["new_failures"] else ("flaky" if r["status"] == "flaky" else "")
            rows.append([f"`{r['id']}`", r["priority"], STATUS_ICON[r["status"]] + (f" {tag}" if tag else ""), f["check"][:90],
                         f.get("detail", "")[:140], ", ".join(r["bugs"]) or "-"])
        L += _md_table(["Scenario", "Pri", "Status", "First failing check", "Detail", "Bug"], rows)
    if reg["fixed"]:
        L += ["", "## Fixed since the previous run", "", ", ".join(f"`{t}`" for t in reg["fixed"])]
    if s["open_bugs"]:
        L += ["", "## Open bugs", ""]
        order = {k: i for i, k in enumerate(SEVERITIES)}
        rows = [[b["id"], b["severity"], b["status"], b["category"], b["title"][:100], ", ".join(json.loads(b["linked_tests"] or "[]"))]
                for b in sorted(s["open_bugs"], key=lambda b: (order.get(b["severity"], 9), b["id"]))]
        L += _md_table(["Bug", "Sev.", "Status", "Category", "Title", "Tests"], rows)

    L += ["", "## Static analysis and runtime findings", ""]
    big = [f for f in s["findings"] if f["severity"] in ("critical", "high", "medium")]
    for f in big:
        L += [f"### [{f['severity'].upper()}]{' NEW' if f['state'] == 'new' else ''} {f['rule']}: {f['file']}:{f['line']} {f['function']}",
              f"- **Finding:** {f['message']}"]
        if f.get("root_cause"):
            L.append(f"- **Root cause:** {f['root_cause']}")
        if f.get("risk"):
            L.append(f"- **Risk:** {f['risk']}")
        if f.get("fix"):
            L.append(f"- **Fix:** {f['fix']}")
        L.append("")
    low = [f for f in s["findings"] if f["severity"] in ("low", "info")]
    if low:
        L += ["Low / info:", ""] + _md_table(["Rule", "Where", "Function", "Finding"],
                                             [[f["rule"], f"{f['file']}:{f['line']}", f["function"], f["message"][:110]] for f in low])

    fs = s["fsm"]
    if fs["states"]:
        L += ["", "## State machine", "", f"{len(fs['states'])} states, {len(fs['events'])} events.", ""]
        if fs["issues"]:
            L += _md_table(["Sev.", "Issue", "State / event", "Detail"],
                           [[i["severity"], i["kind"], i["state"] or i["event"], i["message"][:160]] for i in fs["issues"]])
        L += ["", "```mermaid", fs["mermaid"], "```"]

    m = s["monitor"]
    L += ["", "## Runtime monitor", "",
          f"Longest main-loop stall: **{m['stall_max']} ms** · peak firmware heap: **{m['heap_peak_max']} B** · leaks: "
          f"{', '.join(f'{t} ({b} B)' for t, b in m['leaks']) or 'none'}", ""]
    if m["top_stalls"]:
        L += _md_table(["Scenario", "Longest stall (ms)"], m["top_stalls"])
    if m["stack"]["frames_top"]:
        L += ["", "Largest stack frames (host estimate):", ""] + _md_table(
            ["Function", "File", "Bytes"], [[f["function"], f["file"], f["bytes"]] for f in m["stack"]["frames_top"][:8]])
    if m["keil"]:
        k = m["keil"]
        L += ["", f"Keil build: flash {k.get('flash_bytes', '?')} B, RAM {k.get('ram_bytes', '?')} B, worst-case stack "
                  f"{k.get('stack_max_bytes', '?')} B{(' + unknown: ' + k['stack_unknown']) if k.get('stack_unknown') else ''}"]
    else:
        L += ["", "Keil memory/stack figures: no local Keil build output found (MDK_ARMv5/**/*.map, *.htm)."]

    rows = _cov_rows(cfg, s["run_id"])
    if rows:
        L += ["", "## Coverage by file", ""] + _md_table(
            ["File", "Lines", "Functions"],
            [[r["file"], f"{r['lines_hit']}/{r['lines_total']} ({100 * r['lines_hit'] // max(r['lines_total'], 1)}%)",
              f"{r['funcs_hit']}/{r['funcs_total']}"] for r in rows])

    ch = s["changes"]
    L += ["", "## Change impact", "", f"Base `{(s.get('base') or 'HEAD')[:8]}`: {len(ch['files'])} changed files."]
    if ch["files"]:
        L += _md_table(["File", "Status", "Changed functions"],
                       [[f, v["status"], ", ".join(v["functions"][:12]) + (" ..." if len(v["functions"]) > 12 else "")] for f, v in ch["files"].items()])
    L += ["", f"Impacted scenarios: {'all (no coverage map yet, or a header changed)' if ch['impacted'] is None else len(ch['impacted'])}",
          f"Changed functions no scenario executes: {', '.join(ch['untested']) or 'none'}"]
    if s["fix_gaps"]:
        L += ["", "Fix commits whose changed functions no scenario executes:", ""] + [
            f"- `{g['commit']}` {g['subject']}: {', '.join(g['untested'][:6])}" for g in s["fix_gaps"]]

    L += ["", "## Firmware risk register", ""]
    L += _md_table(["Risk", "Level", "Status", "Evidence"],
                   [[f"{r['id']} {r['title']}", r["level"], r["status"],
                     "; ".join(x for x in [
                         ("failing: " + ", ".join(r["detail"]["failing_tests"])) if r["detail"]["failing_tests"] else "",
                         ("bugs: " + ", ".join(r["detail"]["open_bugs"])) if r["detail"]["open_bugs"] else "",
                         ("findings: " + ", ".join(r["detail"]["open_findings"])) if r["detail"]["open_findings"] else "",
                         (f"{len(r['detail']['passing_tests'])} passing" if r["detail"]["passing_tests"] else "")] if x)]
                    for r in s["risks"]])
    if s["gaps"]:
        L += ["", "## Generated test gaps", ""] + _md_table(["Kind", "Proposed test", "Target"],
                                                            [[g["kind"], g["test_id"], g["title"][:100]] for g in s["gaps"]])
    return "\n".join(L) + "\n"


CSS = """body{font:14px/1.5 system-ui,-apple-system,Segoe UI,sans-serif;margin:0;color:#1d2430;background:#f6f7f9}
main{max-width:1180px;margin:0 auto;padding:24px}h1{font-size:22px}h2{font-size:17px;margin-top:32px;border-bottom:1px solid #dde1e6;padding-bottom:4px}
table{border-collapse:collapse;width:100%;background:#fff;margin:8px 0}td,th{border:1px solid #e1e4e8;padding:4px 8px;text-align:left;vertical-align:top}
th{background:#f0f2f5}code{background:#eef0f3;padding:1px 4px;border-radius:3px}.k{display:inline-block;padding:10px 14px;margin:4px;background:#fff;border:1px solid #e1e4e8;border-radius:6px}
.k b{display:block;font-size:20px}.critical{color:#b00020;font-weight:600}.high{color:#c2410c;font-weight:600}.medium{color:#a16207}.low{color:#4b5563}
.FAIL,.CRASH,.TIMEOUT{color:#b00020;font-weight:600}.pass{color:#15803d}.FLAKY{color:#a16207}details{background:#fff;border:1px solid #e1e4e8;border-radius:6px;padding:6px 10px;margin:6px 0}
.mx td{font-size:11px;padding:2px 4px;text-align:center}.mx td.s{text-align:left;font-weight:600}.mx .t{background:#dbeafe}.mx .h{background:#f3f4f6}"""


def html_report(cfg, s, md_text: str) -> str:
    e = html.escape
    reg, cov = s["regression"], s.get("coverage", {})
    kpis = [("Scenarios passed", f"{s['passed']}/{s['passed'] + s['failed']}"), ("New failures", len(reg["new_failures"])),
            ("Fixed", len(reg["fixed"])), ("Line coverage", f"{cov.get('line_cov', '-')}%"),
            ("Critical/high findings", sum(1 for f in s["findings"] if f["severity"] in ("critical", "high"))),
            ("Open bugs", len(s["open_bugs"])), ("Risks open", sum(1 for r in s["risks"] if r["status"] != "mitigated"))]
    H = [f"<!doctype html><html><head><meta charset='utf-8'><title>eCook3 QA run {s['run_id']}</title><style>{CSS}</style></head><body><main>",
         f"<h1>eCook3 firmware QA report: run {s['run_id']}</h1>",
         f"<p>{e(time.strftime('%Y-%m-%d %H:%M'))} · {e(s['trigger'])} · scope {e(s['scope'])} · variant <code>{e(s['variant'])}</code> · "
         f"<code>{e(str(s['git'].get('branch')))}</code> @ <code>{e((s['git'].get('commit') or '')[:8])}</code>"
         f"{' + uncommitted changes' if s['git'].get('dirty') else ''} · {e(s['executor'])} · {s['duration_s']} s</p>",
         "<div>" + "".join(f"<div class='k'><b>{e(str(v))}</b>{e(k)}</div>" for k, v in kpis) + "</div>"]
    H.append("<h2>Scenarios</h2><table><tr><th>Scenario</th><th>Title</th><th>Pri</th><th>Status</th><th>Checks</th><th>Time</th><th>Bug</th></tr>")
    for r in sorted(s["results"], key=lambda r: (r["status"] == "pass", r["id"])):
        st = STATUS_ICON[r["status"]]
        det = ""
        if r["failures"]:
            det = "<details><summary>" + e(r["failures"][0]["check"][:100]) + "</summary>" + "".join(
                f"<div><b>{e(f['check'])}</b><br><code>{e(f.get('detail', '')[:600])}</code></div>" for f in r["failures"]) + "</details>"
        H.append(f"<tr><td><code>{e(r['id'])}</code>{' <b>NEW</b>' if r['id'] in reg['new_failures'] else ''}</td><td>{e(r['title'][:90])}{det}</td>"
                 f"<td>{r['priority']}</td><td class='{st}'>{st}</td><td>{r['checks_passed']}/{r['checks_passed'] + r['checks_failed']}</td>"
                 f"<td>{r['duration_s']}s</td><td>{e(', '.join(r['bugs']))}</td></tr>")
    H.append("</table>")
    H.append("<h2>Findings</h2><table><tr><th>Sev.</th><th>Rule</th><th>Where</th><th>Finding</th></tr>")
    for f in s["findings"]:
        body = e(f["message"])
        if f.get("root_cause") or f.get("fix"):
            body += "<details><summary>root cause, risk, fix</summary>" + "".join(
                f"<p><b>{k}:</b> {e(f.get(v) or '')}</p>" for k, v in (("Root cause", "root_cause"), ("Risk", "risk"), ("Fix", "fix"))) + "</details>"
        H.append(f"<tr><td class='{f['severity']}'>{f['severity']}{' NEW' if f['state'] == 'new' else ''}</td><td>{e(f['rule'])}</td>"
                 f"<td><code>{e(f['file'])}:{f['line']}</code><br>{e(f['function'])}</td><td>{body}</td></tr>")
    H.append("</table>")
    fs = s["fsm"]
    if fs["states"]:
        H.append("<h2>State machine</h2><table><tr><th>Sev.</th><th>Issue</th><th>State/event</th><th>Detail</th></tr>" + "".join(
            f"<tr><td class='{i['severity']}'>{i['severity']}</td><td>{e(i['kind'])}</td><td>{e(i['state'] or i['event'])}</td><td>{e(i['message'])}</td></tr>"
            for i in fs["issues"]) + "</table>")
        H.append(f"<pre class='mermaid'>{e(fs['mermaid'])}</pre>")
        short = lambda x: x.replace("EVENT_", "").replace("_KEY", "").replace("KEY_PRESS_", "K")
        H.append("<details><summary>State × event matrix (-&gt;X transition, H handled, blank ignored)</summary><table class='mx'><tr><th></th>" +
                 "".join(f"<th>{e(short(ev))}</th>" for ev in fs["events"]) + "</tr>" + "".join(
                     "<tr><td class='s'>" + e(row["state"].replace("STATE_", "")) + "</td>" + "".join(
                         f"<td class='{'t' if row[ev].startswith('->') else 'h' if row[ev] else ''}'>{e(row[ev])}</td>" for ev in fs["events"]) + "</tr>"
                     for row in fs["matrix"]) + "</table></details>")
    H.append("<h2>Risk register</h2><table><tr><th>Risk</th><th>Level</th><th>Status</th><th>Trigger</th><th>Mitigation</th><th>Evidence</th></tr>")
    for r in s["risks"]:
        d = r["detail"]
        ev = "; ".join(x for x in [", ".join(d["failing_tests"]) and "failing: " + ", ".join(d["failing_tests"]),
                                   ", ".join(d["open_bugs"]) and "bugs: " + ", ".join(d["open_bugs"]),
                                   ", ".join(d["open_findings"]) and "findings: " + ", ".join(d["open_findings"])] if x)
        H.append(f"<tr><td>{e(r['id'])} {e(r['title'])}</td><td class='{r['level']}'>{r['level']}</td><td>{e(r['status'])}</td>"
                 f"<td>{e(r['trigger'])}</td><td>{e(r['mitigation'])}</td><td>{e(ev)}</td></tr>")
    H.append("</table>")
    H.append("<h2>Full text report</h2><details><summary>Markdown version</summary><pre style='white-space:pre-wrap'>" + e(md_text) + "</pre></details>")
    H.append("<script type='module'>import mermaid from 'https://cdn.jsdelivr.net/npm/mermaid@10/dist/mermaid.esm.min.mjs';"
             "mermaid.initialize({startOnLoad:true});</script></main></body></html>")
    return "\n".join(H)


def write_all(cfg, s) -> dict:
    d = cfg.reports_dir / f"run-{s['run_id']:05d}"
    d.mkdir(parents=True, exist_ok=True)
    md = markdown(cfg, s)
    paths = {"md": d / "report.md", "html": d / "report.html", "json": d / "report.json"}
    paths["md"].write_text(md)
    paths["html"].write_text(html_report(cfg, s, md))
    paths["json"].write_text(json.dumps(s, indent=1, default=str))
    if s.get("fsm", {}).get("mermaid"):
        (d / "fsm.mmd").write_text(s["fsm"]["mermaid"])
    for k, p in paths.items():
        shutil.copy2(p, cfg.reports_dir / f"latest.{k}")
    return {k: str(v) for k, v in paths.items()}
