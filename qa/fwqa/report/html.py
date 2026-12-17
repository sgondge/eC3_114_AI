"""Self-contained HTML report: no external assets, works offline and as a CI artifact."""
from __future__ import annotations

from html import escape as e
from typing import Any

SEV_ORDER = ["CRITICAL", "HIGH", "MEDIUM", "LOW", "INFO"]
CSS = """
:root{--bg:#f6f7f9;--card:#fff;--fg:#1b2430;--mut:#667085;--bd:#e3e7ee;--ok:#177245;--bad:#c0262d;--warn:#b26a00;--info:#3b6fb6}
*{box-sizing:border-box}body{margin:0;font:14px/1.45 Segoe UI,Helvetica,Arial,sans-serif;background:var(--bg);color:var(--fg)}
header{background:#14213d;color:#fff;padding:18px 28px}header h1{margin:0 0 4px;font-size:21px}header .sub{color:#b8c2d8;font-size:12.5px}
nav{position:sticky;top:0;background:#fff;border-bottom:1px solid var(--bd);padding:8px 28px;z-index:5;display:flex;gap:16px;flex-wrap:wrap}
nav a{color:var(--info);text-decoration:none;font-weight:600;font-size:13px}main{padding:18px 28px;max-width:1400px;margin:auto}
section{margin:0 0 26px}h2{font-size:17px;margin:0 0 10px;padding-bottom:6px;border-bottom:2px solid var(--bd)}h3{font-size:14.5px;margin:14px 0 6px}
.cards{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));gap:12px}.card{background:var(--card);border:1px solid var(--bd);border-radius:8px;padding:12px 14px}
.card .n{font-size:26px;font-weight:700}.card .l{color:var(--mut);font-size:12px;text-transform:uppercase;letter-spacing:.04em}
.verdict{display:inline-block;padding:3px 12px;border-radius:12px;font-weight:700;margin-left:10px;font-size:14px}.pass{background:#d9f2e4;color:var(--ok)}.fail{background:#fbe0e1;color:var(--bad)}
table{border-collapse:collapse;width:100%;background:var(--card);border:1px solid var(--bd);border-radius:8px;overflow:hidden;font-size:13px}
th,td{padding:6px 9px;border-bottom:1px solid var(--bd);text-align:left;vertical-align:top}th{background:#eef1f6;font-size:12px;text-transform:uppercase;letter-spacing:.03em;cursor:pointer}
.tag{display:inline-block;padding:1px 8px;border-radius:10px;font-size:11.5px;font-weight:700;color:#fff}.CRITICAL{background:#7a0c12}.HIGH{background:#c0262d}.MEDIUM{background:#d98a00}.LOW{background:#5c7fa8}.INFO{background:#98a2b3}
.passed,.covered{background:#177245}.failed,.error,.exposed,.failing,.xpassed{background:#c0262d}.skipped,.untested,.not-run{background:#98a2b3}.xfailed,.partially-mitigated{background:#b26a00}
details{background:var(--card);border:1px solid var(--bd);border-radius:8px;margin:6px 0;padding:6px 12px}summary{cursor:pointer;font-weight:600}
dl{margin:8px 0;display:grid;grid-template-columns:140px 1fr;gap:4px 12px}dt{color:var(--mut)}dd{margin:0}code{background:#eef1f6;padding:1px 5px;border-radius:4px;font-size:12.5px}
.new{background:#fff1c2;border-radius:4px;padding:0 5px;font-size:11px;font-weight:700}.mut{color:var(--mut)}.grid2{display:grid;grid-template-columns:1fr 1fr;gap:14px}
@media(max-width:1000px){.grid2{grid-template-columns:1fr}}input.f{padding:6px 10px;border:1px solid var(--bd);border-radius:6px;width:320px;margin:6px 0}
.bar{height:8px;background:#e3e7ee;border-radius:4px;overflow:hidden}.bar>i{display:block;height:100%;background:var(--ok)}.bar.warn>i{background:var(--warn)}.bar.fail>i{background:var(--bad)}
svg{background:#fff;border:1px solid var(--bd);border-radius:8px;max-height:720px}pre{background:#0f172a;color:#e2e8f0;padding:10px;border-radius:8px;overflow:auto;font-size:12px;max-height:340px}
"""
JS = """
function flt(inp,tid){const q=inp.value.toLowerCase();document.querySelectorAll('#'+tid+' tbody tr').forEach(r=>{r.style.display=r.textContent.toLowerCase().includes(q)?'':'none'})}
function srt(th){const t=th.closest('table'),i=[...th.parentNode.children].indexOf(th),b=t.tBodies[0],rows=[...b.rows],d=th.dataset.d=th.dataset.d==='1'?'-1':'1';
rows.sort((a,c)=>a.cells[i].textContent.localeCompare(c.cells[i].textContent,undefined,{numeric:true})*d);rows.forEach(r=>b.appendChild(r))}
"""


def tag(s: str, cls: str | None = None) -> str:
    return f'<span class="tag {e(cls or s)}">{e(s)}</span>'


def _table(id_: str, heads: list[str], rows: list[list[str]], filt: bool = True) -> str:
    h = "".join(f'<th onclick="srt(this)">{e(x)}</th>' for x in heads)
    b = "".join("<tr>" + "".join(f"<td>{c}</td>" for c in r) + "</tr>" for r in rows)
    f = f'<input class="f" placeholder="filter..." oninput="flt(this,\'{id_}\')">' if filt else ""
    return f'{f}<table id="{id_}"><thead><tr>{h}</tr></thead><tbody>{b}</tbody></table>'


def _bar(pct: float, status: str = "ok") -> str:
    return f'<div class="bar {status}"><i style="width:{min(max(pct, 0), 100):.0f}%"></i></div>'


def to_html(p: dict[str, Any]) -> str:
    m, s = p["meta"], p["summary"]
    t, gate = s["tests"], s["gate"]
    o: list[str] = []
    a = o.append
    a(f"<!doctype html><html lang=en><head><meta charset=utf-8><title>{e(m['project'])} QA run {m['run_id']}</title><style>{CSS}</style></head><body>")
    a(f"<header><h1>{e(m['project'])} firmware QA <span class='verdict {'pass' if gate['passed'] else 'fail'}'>{'PASS' if gate['passed'] else 'FAIL'}</span></h1>"
      f"<div class=sub>run #{m['run_id']} &middot; {e(m['started_at'])} &middot; trigger {e(m['trigger'])} &middot; commit {e((m['git'].get('commit') or 'n/a')[:10])}"
      f"{' (dirty)' if m['git'].get('dirty') else ''} &middot; branch {e(m['git'].get('branch') or 'n/a')} &middot; firmware {e(str(m.get('fw_version') or '?'))}"
      f" &middot; agent {e(m['agent_version'])}</div></header>")
    a("<nav>" + "".join(f'<a href="#{i}">{n}</a>' for i, n in [("sum", "Summary"), ("tests", "Tests"), ("find", "Findings"), ("fsm", "State machines"), ("risk", "Risks"),
                                                               ("faults", "Fault injection"), ("res", "Resources"), ("learn", "Learning"), ("env", "Environment")]) + "</nav><main>")
    # summary -------------------------------------------------------------------------------------------------------------------------
    a("<section id=sum><h2>Summary</h2><div class=cards>")
    f = s["findings"]
    cards = [(t["passed"], "tests passed"), (t["failed"] + t["error"], "tests failed/error"), (t["xfailed"], "known-bug xfail"), (t["flaky"], "flaky"),
             (len(s["new_failures"]), "new failures"), (len(s["fixed_failures"]), "fixed since last"), (f["total"], "static findings"),
             (f["by_severity"].get("CRITICAL", 0) + f["by_severity"].get("HIGH", 0), "CRITICAL+HIGH"), (s["fsm"]["total"], "FSM issues"),
             (s["bugs"]["open"], "open bugs"), (t["imported"], "imported sim results")]
    for n, l in cards:
        a(f"<div class=card><div class=n>{n}</div><div class=l>{l}</div></div>")
    a("</div>")
    a("<h3>Quality gate</h3><ul>" + "".join(f"<li>{e(r)}</li>" for r in gate["reasons"]) + "</ul>")
    if s["coverage"]:
        a("<h3>Coverage</h3><table><thead><tr><th>kind</th><th>now</th><th>previous</th><th>change</th></tr></thead><tbody>")
        for c in s["coverage"]:
            a(f"<tr><td>{e(c['kind'])}</td><td>{c['now']:.1f}% {_bar(c['now'])}</td><td>{'' if c['before'] is None else format(c['before'], '.1f') + '%'}</td>"
              f"<td>{'' if c['delta'] is None else format(c['delta'], '+.1f')}</td></tr>")
        a("</tbody></table>")
    if s["new_failures"] or s["fixed_failures"]:
        a("<h3>Since the previous run</h3><ul>" + "".join(f"<li><b>new failure</b> <code>{e(x)}</code></li>" for x in s["new_failures"]) +
          "".join(f"<li>fixed <code>{e(x)}</code></li>" for x in s["fixed_failures"]) + "</ul>")
    a("</section>")
    # tests -----------------------------------------------------------------------------------------------------------------------------
    a("<section id=tests><h2>Tests</h2>")
    rows = []
    order = {"failed": 0, "error": 1, "xpassed": 2, "xfailed": 3, "skipped": 4, "passed": 5}
    for x in sorted(p["tests"], key=lambda x: (order.get(x["status"], 9), x["test_id"])):
        st = tag(x["status"]) + (' <span class=new>flaky</span>' if x["flaky"] else "") + (' <span class=mut>(imported)</span>' if x["backend"] == "import" else "")
        rows.append([e(x["test_id"]), st, e(x["kind"]), e(x["backend"]), str(x["duration_ms"]), e((x["message"] or "")[:220])])
    a(_table("ttab", ["test", "status", "kind", "backend", "ms", "message"], rows))
    a("</section>")
    # findings ----------------------------------------------------------------------------------------------------------------------------
    a(f"<section id=find><h2>Static analysis findings ({f['total']})</h2>")
    a("<p class=mut>" + " &middot; ".join(f"{tag(k)} {f['by_severity'].get(k, 0)}" for k in SEV_ORDER) + "</p>")
    for sev in SEV_ORDER:
        group = [x for x in p["findings"] if x["severity"] == sev]
        if not group:
            continue
        a(f"<h3>{tag(sev)} {len(group)}</h3>")
        for x in group[: (400 if sev != "INFO" else 40)]:
            new = ' <span class=new>NEW</span>' if x.get("is_new") else ""
            a(f"<details><summary>{e(x['rule_id'])} &middot; {e(x['title'])}{new} <span class=mut>&mdash; {e(x['file'])}:{x['line']}</span></summary><dl>"
              f"<dt>Location</dt><dd><code>{e(x['file'])}:{x['line']}</code>{' in <code>' + e(x['function']) + '()</code>' if x['function'] else ''}</dd>"
              f"<dt>Severity / confidence</dt><dd>{tag(x['severity'])} {e(x['confidence'])} ({e(x['source'])})</dd>"
              f"<dt>Description</dt><dd>{e(x['description'])}</dd><dt>Root cause</dt><dd>{e(x['root_cause'])}</dd>"
              f"<dt>Risk impact</dt><dd>{e(x['risk_impact'])}</dd><dt>Recommended fix</dt><dd>{e(x['recommendation'])}</dd>"
              + (f"<dt>Code</dt><dd><code>{e(x['snippet'][:200])}</code></dd>" if x.get("snippet") else "") + "</dl></details>")
    a("</section>")
    # FSM -----------------------------------------------------------------------------------------------------------------------------------
    a("<section id=fsm><h2>State machines</h2>")
    for fm in p["fsm"]:
        a(f"<h3>{e(fm['name'])} <span class=mut>&mdash; {e(fm['description'])}</span></h3>")
        a(f"<p class=mut>{len(fm['states'])} states, {fm['edges']} transitions, digest <code>{e(fm['digest'])}</code>"
          f"{' <b style=color:#c0262d>model changed since the previous run</b>' if fm.get('drift') else ''}</p>")
        a(fm["svg"])
        if fm["issues"]:
            rows = [[tag(i["severity"]), e(i["code"]), e(i["title"]), e(i["state"] or i["event"]), e(i["description"]), f"<code>{e(i['file'])}:{i['line']}</code>"] for i in fm["issues"]]
            a(_table(f"fsmt_{fm['name']}", ["sev", "code", "issue", "state/event", "detail", "where"], rows, filt=False))
        else:
            a("<p>No state-machine issues.</p>")
        a(f"<details><summary>Transition table ({fm['edges']})</summary>" +
          _table(f"fsmtab_{fm['name']}", ["from", "event", "to", "certainty", "where"], [[e(r[0]), e(r[1]), e(r[2]), e(r[3]), f"<code>{e(r[4])}</code>"] for r in fm["table"]]) + "</details>")
    a("</section>")
    # risks ------------------------------------------------------------------------------------------------------------------------------------
    a("<section id=risk><h2>Firmware risk register</h2>")
    rows = [[e(r["id"]), e(r["name"]), tag(r["level"]), tag(r["status"]), str(len(r["evidence"])), f"{r['tests_passing']}/{r['tests_total']}"] for r in p["risks"]]
    a(_table("rtab", ["id", "risk", "level", "status", "evidence", "tests pass/total"], rows, filt=False))
    for r in p["risks"]:
        a(f"<details><summary>{e(r['id'])} &middot; {e(r['name'])} {tag(r['level'])} {tag(r['status'])}</summary><dl>"
          f"<dt>Trigger</dt><dd>{e(r['trigger'])}</dd><dt>Impact</dt><dd>{e(r['impact'])}</dd><dt>Mitigation</dt><dd>{e(r['mitigation'])}</dd>")
        if r["evidence"]:
            a("<dt>Evidence in code</dt><dd><ul>" + "".join(f"<li>{tag(x['severity'])} {e(x['text'])} <code>{e(x['file'])}:{x['line']}</code></li>" for x in r["evidence"][:10]) + "</ul></dd>")
        a("<dt>Proposed tests</dt><dd><ul>" + "".join(f"<li>{'[x]' if x['implemented'] else '[ ]'} <code>{e(x['id'])}</code> ({e(x['kind'])}) {e(x['title'])}<br><span class=mut>{e(x['how'])}</span></li>" for x in r["proposed"]) + "</ul></dd>")
        if r["tests"]:
            a("<dt>Existing tests</dt><dd>" + ", ".join(f"<code>{e(x['test_id'].split('::')[-1])}</code> {tag(x['status'])}" for x in r["tests"][:30]) + (" ..." if len(r["tests"]) > 30 else "") + "</dd>")
        a("</dl></details>")
    a("</section>")
    # faults ------------------------------------------------------------------------------------------------------------------------------------
    a("<section id=faults><h2>Fault injection coverage</h2>")
    rows = [[e(x["id"]), e(x["name"]), e(x["support"]), e(x["inject"]), e(x["recovery"]), f"{x['tests_passing']}/{x['tests_total']}", e(x["gap_note"])] for x in p["faults"]]
    a(_table("ftab", ["id", "fault", "sim support", "how to inject", "recovery to verify", "tests pass/total", "gap"], rows, filt=False))
    a("</section>")
    # resources ------------------------------------------------------------------------------------------------------------------------------------
    a("<section id=res><h2>Resource budget and runtime metrics</h2>")
    rows = [[e(x["name"]), f"{x['value']:g} {e(x['unit'])}", "" if x["limit"] is None else f"{x['limit']:g}", tag(x["status"].upper(), {"ok": "passed", "warn": "xfailed", "fail": "failed"}[x["status"]]), e(x["note"])] for x in p["metrics"]]
    a(_table("mtab", ["metric", "value", "limit", "status", "note"], rows, filt=False) if rows else "<p class=mut>No map file or trace available.</p>")
    a("</section>")
    # learning --------------------------------------------------------------------------------------------------------------------------------------
    L = p["learning"]
    a("<section id=learn><h2>What the agent learned</h2><div class=grid2><div>")
    a("<h3>Bug classes</h3>" + (_table("ctab", ["class", "bugs"], [[e(k), str(v)] for k, v in sorted(L["category_counts"].items(), key=lambda kv: -kv[1])], filt=False) if L["category_counts"] else "<p class=mut>none yet</p>"))
    a("<h3>Defect hotspots</h3>" + (_table("htab", ["file", "score", "open", "total", "main class"], [[f"<code>{e(h['file'])}</code>", str(h["score"]), str(h["open"]), str(h["total"]), e(h["top_category"])] for h in L["hotspots"]], filt=False) if L["hotspots"] else "<p class=mut>none yet</p>"))
    a("</div><div><h3>Coverage gaps</h3>" + (_table("gtab", ["kind", "gap", "action"], [[e(g["kind"]), e(g["text"]), e(g["action"])] for g in L["gaps"]]) if L["gaps"] else "<p class=mut>none</p>"))
    a("</div></div>")
    g = p["generation"]
    if g:
        a("<h3>Generated this run</h3><pre>" + e("\n".join(f"{k}: {v}" for k, v in g.items())) + "</pre>")
    a("</section>")
    # env --------------------------------------------------------------------------------------------------------------------------------------------
    a("<section id=env><h2>Environment</h2><dl>")
    for k, v in p["environment"].items():
        a(f"<dt>{e(k)}</dt><dd>{e(str(v))}</dd>")
    for k, v in p["unavailable"].items():
        a(f"<dt>backend {e(k)}</dt><dd>not executed: {e(v)}</dd>")
    a("</dl></section></main>")
    a(f"<script>{JS}</script></body></html>")
    return "".join(o)
