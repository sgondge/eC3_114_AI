"""eCook3 auto-test: run the QA cycle whenever AP or IAP firmware changes.

Runs on the Windows PC that holds the firmware (started at log-on by install_autotest.ps1), or inside WSL/Linux.
It watches project/AP, project/IAP, utilities and qa/sim. When files there change (content, not just a touch) and the
edits have settled, it runs one test cycle:

  1. fwqa       (Windows Python)  AP + IAP: static analysis, FSM checks, generated/pytest/host-C tests  -> AP, IAP, shared changes
  2. ecook3qa   (WSL2 / Linux)    AP: host simulation scenarios with coverage, runtime monitor, regressions -> AP, shared, sim changes

and shows a Windows notification with the result. Changes made during a cycle start another cycle after it.
Changes made while it was not running (PC off, git pull) are picked up at start.

  pythonw qa\\autotest\\autotest.py              watch (what the log-on shortcut runs)
  python  qa\\autotest\\autotest.py --once       one cycle now, both tools, then exit
  python  qa\\autotest\\autotest.py --status     last result and whether the watcher is running
  python  qa\\autotest\\autotest.py --stop       ask the running watcher to stop

Results: qa/data/autotest/summary.html (links to both reports), status.json, history.jsonl, autotest.log, runs/.
Settings: qa/autotest/autotest.json. Standard library only.
"""
from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import html
import json
import os
import shutil
import subprocess
import sys
import time
import traceback
from pathlib import Path

HERE = Path(__file__).resolve().parent
QA = HERE.parent
ROOT = QA.parent
DATA = QA / "data" / "autotest"
WINDOWS = os.name == "nt"
NO_WINDOW = 0x08000000 if WINDOWS else 0          # CREATE_NO_WINDOW: no console flashes from pythonw

RC_SETUP = 3                                      # wsl_cycle.sh: Linux side not set up


# ----------------------------------------------------------------------------------------------------------------- util
def now() -> str:
    return dt.datetime.now().strftime("%Y-%m-%d %H:%M:%S")


def log(msg: str) -> None:
    DATA.mkdir(parents=True, exist_ok=True)
    line = f"{now()}  {msg}"
    p = DATA / "autotest.log"
    try:
        if p.exists() and p.stat().st_size > 2_000_000:
            p.replace(DATA / "autotest.log.1")
        with p.open("a", encoding="utf-8") as f:
            f.write(line + "\n")
    except OSError:
        pass
    if sys.stdout is not None:
        try:
            print(line, flush=True)
        except Exception:
            pass


def load_settings() -> dict:
    with (HERE / "autotest.json").open(encoding="utf-8") as f:
        return json.load(f)


def read_json(p: Path, default=None):
    try:
        with p.open(encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return default


def write_json(p: Path, obj) -> None:
    p.parent.mkdir(parents=True, exist_ok=True)
    tmp = p.with_suffix(p.suffix + ".tmp")
    with tmp.open("w", encoding="utf-8") as f:
        json.dump(obj, f, indent=1)
    os.replace(tmp, p)


def python_exe() -> str:
    """Console python next to the running interpreter (pythonw.exe has no stdout for children to inherit)."""
    exe = Path(sys.executable)
    if exe.name.lower() == "pythonw.exe" and (exe.parent / "python.exe").exists():
        return str(exe.parent / "python.exe")
    return str(exe)


def run(cmd: list, cwd: Path, log_path: Path, timeout: int, env: dict | None = None) -> int:
    """Run cmd, stream its output to log_path. Returns the exit code (124 on timeout, 127 if it cannot start)."""
    log_path.parent.mkdir(parents=True, exist_ok=True)
    with log_path.open("w", encoding="utf-8", errors="replace") as out:
        out.write(f"$ {' '.join(str(c) for c in cmd)}\n(cwd {cwd})\n\n")
        out.flush()
        try:
            p = subprocess.Popen(cmd, cwd=str(cwd), stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                                 env=env, creationflags=NO_WINDOW)
        except OSError as e:
            out.write(f"cannot start: {e}\n")
            return 127
        try:
            return p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            out.write(f"\n*** killed after {timeout} s\n")
            return 124


# ------------------------------------------------------------------------------------------------------------ watching
class Watcher:
    def __init__(self, cfg: dict):
        w = cfg["watch"]
        self.dirs = {ROOT / d: cat for d, cat in w["dirs"].items()}
        self.exts = {e.lower() for e in w["extensions"]}
        self.ignore = [ROOT / i for i in w.get("ignore", [])]
        self.state_path = DATA / "snapshot.json"
        saved = read_json(self.state_path, {}) or {}
        self.known: dict[str, list] = saved.get("files", {})      # rel path -> [mtime, size, sha1]

    def _ignored(self, p: Path) -> bool:
        return any(p == i or i in p.parents for i in self.ignore)

    def scan(self) -> dict[str, tuple]:
        files = {}
        for d in self.dirs:
            if not d.is_dir():
                continue
            for dirpath, dirnames, filenames in os.walk(d):
                dirnames[:] = [n for n in dirnames if not n.startswith(".") and n != "__pycache__"]
                for n in filenames:
                    if os.path.splitext(n)[1].lower() not in self.exts:
                        continue
                    p = Path(dirpath) / n
                    if self._ignored(p):
                        continue
                    try:
                        st = p.stat()
                    except OSError:
                        continue
                    files[p.relative_to(ROOT).as_posix()] = (st.st_mtime, st.st_size)
        return files

    def changes(self, scan: dict[str, tuple]) -> dict[str, str]:
        """{rel: 'modified'|'added'|'deleted'} against the last tested state. Content-checked: a touch is no change."""
        out = {}
        for rel, (mt, size) in scan.items():
            old = self.known.get(rel)
            if old and old[0] == mt and old[1] == size:
                continue
            digest = self._sha(rel)
            if old and old[2] == digest:
                old[0], old[1] = mt, size                           # touched only
                continue
            out[rel] = "modified" if old else "added"
        for rel in self.known:
            if rel not in scan:
                out[rel] = "deleted"
        return out

    def _sha(self, rel: str) -> str:
        try:
            return hashlib.sha1((ROOT / rel).read_bytes()).hexdigest()
        except OSError:
            return ""

    def accept(self, scan: dict[str, tuple]) -> None:
        """Mark this state as tested."""
        known = {}
        for rel, (mt, size) in scan.items():
            old = self.known.get(rel)
            sha = old[2] if old and old[0] == mt and old[1] == size else self._sha(rel)
            known[rel] = [mt, size, sha]
        self.known = known
        write_json(self.state_path, {"saved": now(), "files": known})

    def category(self, rel: str) -> str:
        p = ROOT / rel
        for d, cat in self.dirs.items():
            if d == p or d in p.parents:
                return cat
        return "other"


# --------------------------------------------------------------------------------------------------------- the tools
def wsl_path(p: Path) -> str:
    s = str(p)
    if WINDOWS and len(s) > 2 and s[1] == ":":
        return "/mnt/" + s[0].lower() + s[2:].replace("\\", "/")
    return s


def wsl_available(distro: str) -> tuple[bool, str]:
    if not WINDOWS:
        return True, "native Linux"
    exe = shutil.which("wsl.exe") or shutil.which("wsl")
    if not exe:
        return False, "WSL is not installed (wsl --install -d Ubuntu-22.04, then bash qa/setup_wsl.sh inside it)"
    try:
        r = subprocess.run([exe, "-l", "-q"], capture_output=True, timeout=60, creationflags=NO_WINDOW)
        names = r.stdout.decode("utf-16-le", errors="ignore").replace("\x00", "").split()
    except (OSError, subprocess.TimeoutExpired) as e:
        return False, f"wsl -l failed: {e}"
    if not names:
        return False, "no WSL distribution installed (wsl --install -d Ubuntu-22.04)"
    if distro and distro not in names:
        return False, f"WSL distribution '{distro}' not found (have: {', '.join(names)})"
    return True, distro or names[0]


def run_fwqa(cfg: dict, stamp: str) -> dict:
    res = {"tool": "fwqa", "log": f"runs/{stamp}_fwqa.log"}
    t0 = time.time()
    rc = run([python_exe(), "-m", "fwqa", *cfg["fwqa"]["args"]], QA, DATA / res["log"], cfg["fwqa"]["timeout_seconds"])
    res.update(rc=rc, seconds=round(time.time() - t0))
    rep_path = QA / "data" / "reports" / "latest.json"
    rep = read_json(rep_path) if rep_path.exists() and rep_path.stat().st_mtime >= t0 - 2 else None
    if rc in (124, 127) or not rep:
        res.update(status="error", headline=f"fwqa did not complete (exit {rc}); see the log")
        return res
    s = rep.get("summary", {})
    t, f, b = s.get("tests", {}), s.get("findings", {}), s.get("bugs", {})
    gate = s.get("gate", {})
    res.update(
        status="pass" if gate.get("passed") else "fail",
        report="../reports/latest.html",
        tests=f"{t.get('passed', 0)} passed, {t.get('failed', 0) + t.get('error', 0)} failed, {t.get('xfailed', 0)} known",
        new_failures=s.get("new_failures", []),
        fixed=s.get("fixed_failures", []),
        new_findings=f.get("new", 0),
        reopened=b.get("reopened", 0),
        reasons=[r for r in gate.get("reasons", []) if not r.startswith("info:")][:4],
    )
    res["headline"] = (f"fwqa: {'no new problems' if res['status'] == 'pass' else 'PROBLEMS'} - tests {res['tests']}, "
                       f"{res['new_findings']} new findings")
    return res


def run_ecook3qa(cfg: dict, stamp: str, scope: str, distro: str) -> dict:
    res = {"tool": "ecook3qa", "log": f"runs/{stamp}_ecook3qa.log", "scope": scope}
    script = HERE / "wsl_cycle.sh"
    args = [wsl_path(ROOT), scope, *cfg["ecook3qa"].get("extra_args", [])]
    if WINDOWS:
        exe = shutil.which("wsl.exe") or "wsl.exe"
        cmd = [exe, *(["-d", distro] if distro else []), "-e", "bash", "-lc",
               "tr -d '\\r' < \"$0\" > /tmp/ecook3qa_wsl_cycle.sh && bash /tmp/ecook3qa_wsl_cycle.sh \"$@\"",
               wsl_path(script), *args]
    else:
        cmd = ["bash", str(script), *args]
    t0 = time.time()
    rc = run(cmd, QA, DATA / res["log"], cfg["ecook3qa"]["timeout_seconds"])
    res.update(rc=rc, seconds=round(time.time() - t0))
    if rc == RC_SETUP:
        res.update(status="skipped", headline="simulation skipped: WSL needs setup (bash qa/setup_wsl.sh); see the log")
        return res
    rep_path = QA / "data" / "ecook3qa" / "reports" / "latest.json"
    fresh = rep_path.exists() and rep_path.stat().st_mtime >= t0 - 2
    rep = read_json(rep_path) if fresh else None
    if rc not in (0, 1) or not rep:
        res.update(status="error", headline=f"ecook3qa did not complete (exit {rc}); see the log")
        return res
    reg = rep.get("regression", {})
    new_bad = [f for f in rep.get("findings", []) if f.get("state") == "new" and f.get("severity") in ("critical", "high")]
    res.update(
        status="pass" if rc == 0 else "fail",
        report="../ecook3qa/reports/latest.html",
        scope=rep.get("scope", scope),
        tests=f"{rep.get('passed', 0)}/{rep.get('selected', 0)} scenarios passed",
        new_failures=reg.get("new_failures", []),
        fixed=reg.get("fixed", []),
        new_findings=len(new_bad),
        reopened=len(rep.get("bugs", {}).get("reopened", [])),
        gaps=len(rep.get("gaps", [])),
    )
    if reg.get("previous_run") is None:
        res.update(status="pass", baseline=True, new_failures=[], new_findings=0)
        res["headline"] = (f"sim: baseline recorded - {res['tests']} ({res['scope']}); "
                           f"later cycles report what changes against it")
    else:
        res["headline"] = (f"sim: {'no new problems' if res['status'] == 'pass' else 'PROBLEMS'} - {res['tests']} "
                           f"({res['scope']}), {len(res['new_failures'])} new failures")
    return res


# ------------------------------------------------------------------------------------------------------------ results
def toast(title: str, body: str, link: Path | None) -> None:
    if not WINDOWS:
        return
    esc = lambda s: html.escape(s, quote=True)
    launch = f' activationType="protocol" launch="{esc(link.resolve().as_uri())}"' if link else ""
    xml = (f'<toast{launch}><visual><binding template="ToastGeneric"><text>{esc(title)}</text>'
           f'<text>{esc(body)}</text></binding></visual></toast>')
    ps = (
        "[Windows.UI.Notifications.ToastNotificationManager, Windows.UI.Notifications, ContentType = WindowsRuntime] | Out-Null;"
        "[Windows.Data.Xml.Dom.XmlDocument, Windows.Data.Xml.Dom.XmlDocument, ContentType = WindowsRuntime] | Out-Null;"
        "$x = New-Object Windows.Data.Xml.Dom.XmlDocument; $x.LoadXml($env:ECOOK3_TOAST);"
        "$t = [Windows.UI.Notifications.ToastNotification]::new($x);"
        "$app = '{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\\WindowsPowerShell\\v1.0\\powershell.exe';"
        "[Windows.UI.Notifications.ToastNotificationManager]::CreateToastNotifier($app).Show($t)"
    )
    env = dict(os.environ, ECOOK3_TOAST=xml)
    try:
        subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-WindowStyle", "Hidden", "-Command", ps],
                       env=env, timeout=60, capture_output=True, creationflags=NO_WINDOW)
    except (OSError, subprocess.TimeoutExpired) as e:
        log(f"notification failed: {e}")


def write_summary(cycle: dict) -> Path:
    DATA.mkdir(parents=True, exist_ok=True)
    rows = []
    for r in cycle["results"]:
        new = ", ".join(r.get("new_failures", [])[:8]) or "-"
        fixed = ", ".join(r.get("fixed", [])[:8]) or "-"
        rep = f'<a href="{r["report"]}">report</a>' if r.get("report") else ""
        rows.append(f"<tr class='{r['status']}'><td>{r['tool']}</td><td>{r['status'].upper()}</td>"
                    f"<td>{html.escape(r.get('tests', ''))}</td><td>{html.escape(new)}</td><td>{html.escape(fixed)}</td>"
                    f"<td>{r.get('new_findings', '-')}</td><td>{r.get('seconds', '')} s</td>"
                    f"<td>{rep} <a href='{r['log']}'>log</a></td></tr>")
        if r.get("headline"):
            rows.append(f"<tr><td></td><td colspan=7 class='note'>{html.escape(r['headline'])}"
                        + "".join(f"<br>{html.escape(x)}" for x in r.get("reasons", [])) + "</td></tr>")
    changed = "".join(f"<li>{html.escape(k)} <span class='note'>({v})</span></li>" for k, v in list(cycle["changes"].items())[:60])
    hist = []
    for line in (DATA / "history.jsonl").read_text(encoding="utf-8").splitlines()[-15:][::-1] if (DATA / "history.jsonl").exists() else []:
        try:
            h = json.loads(line)
        except ValueError:
            continue
        hist.append(f"<tr class='{h['overall']}'><td>{h['started']}</td><td>{h['overall'].upper()}</td>"
                    f"<td>{html.escape(', '.join(h.get('categories', [])))}</td><td>{h.get('n_changes', 0)} files</td>"
                    f"<td>{html.escape(' | '.join(r.get('headline', '') for r in h.get('results', [])))}</td></tr>")
    page = f"""<!DOCTYPE html><html><head><meta charset="utf-8"><title>eCook3 auto-test</title>
<style>body{{font:14px system-ui,sans-serif;margin:24px;max-width:1200px}}table{{border-collapse:collapse;width:100%;margin:8px 0 20px}}
td,th{{border-bottom:1px solid #ddd;padding:5px 8px;text-align:left;vertical-align:top}}.pass td:nth-child(2){{color:#17803d;font-weight:600}}
.fail td:nth-child(2),.error td:nth-child(2){{color:#b42318;font-weight:600}}.skipped td:nth-child(2){{color:#8a6d00}}.note{{color:#666}}
h1{{font-size:20px}}h2{{font-size:16px;margin-top:24px}}</style></head><body>
<h1>eCook3 auto-test: {cycle['overall'].upper()}</h1>
<p>Cycle {cycle['started']} to {cycle['finished']} ({cycle['trigger']}). Changed: {html.escape(', '.join(cycle['categories']) or 'none')}.</p>
<table><tr><th>Tool</th><th>Result</th><th>Tests</th><th>New failures</th><th>Fixed</th><th>New findings</th><th>Time</th><th></th></tr>
{''.join(rows)}</table>
<p class="note">fwqa fails on any failing test or a new HIGH+ finding (known bugs run as expected failures). The simulation fails on
new scenario failures, new high/critical findings or reopened bugs; scenarios that already failed (open bugs) are listed in its report.</p>
<h2>Changed files</h2><ul>{changed or '<li>none (manual run)</li>'}</ul>
<h2>Recent cycles</h2><table>{''.join(hist)}</table>
</body></html>"""
    p = DATA / "summary.html"
    p.write_text(page, encoding="utf-8")
    return p


# ---------------------------------------------------------------------------------------------------------------- cycle
def cycle(cfg: dict, changes: dict[str, str], cats: set, trigger: str, force_all: bool = False) -> dict:
    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    status = read_json(DATA / "status.json", {}) or {}
    c = {"started": now(), "trigger": trigger, "changes": changes, "categories": sorted(cats), "results": []}
    log(f"cycle {stamp}: {len(changes)} changed file(s) in {', '.join(sorted(cats)) or '-'} ({trigger})")
    write_json(DATA / "status.json", {**status, "state": "running", "running_since": c["started"], "pid": os.getpid()})

    fq, eq = cfg["fwqa"], cfg["ecook3qa"]
    if fq.get("enabled", True) and (force_all or cats & set(fq["run_on"])):
        log("  fwqa ...")
        r = run_fwqa(cfg, stamp)
        c["results"].append(r)
        log(f"  {r['headline']}")
        if cfg["notify"]["toast"] and (r["status"] != "pass" or not cfg["notify"]["only_on_problems"]):
            more = " Simulation running next." if eq.get("enabled") and (force_all or cats & set(eq["run_on"])) else ""
            toast(f"eCook3 static/unit: {'OK' if r['status'] == 'pass' else r['status'].upper()}", r["headline"] + more,
                  DATA / "summary.html")
        write_summary({**c, "finished": "running", "overall": "running"})

    if eq.get("enabled") and (force_all or cats & set(eq["run_on"])):
        ok, why = wsl_available(eq.get("wsl_distro", ""))
        if not ok:
            r = {"tool": "ecook3qa", "status": "skipped", "headline": f"simulation skipped: {why}", "log": "autotest.log"}
        else:
            last_full = status.get("ecook3qa_last_full")
            scope = eq.get("scope", "impacted")
            hours = eq.get("full_every_hours") or 0
            if hours and (not last_full or time.time() - last_full > hours * 3600):
                scope = "full"
            log(f"  ecook3qa ({scope}) ...")
            r = run_ecook3qa(cfg, stamp, scope, eq.get("wsl_distro", ""))
            if r["status"] in ("pass", "fail") and r.get("scope") == "full":
                status["ecook3qa_last_full"] = time.time()
        c["results"].append(r)
        log(f"  {r['headline']}")

    bad = [r for r in c["results"] if r["status"] in ("fail", "error")]
    c["overall"] = "fail" if bad else ("pass" if c["results"] else "skipped")
    c["finished"] = now()
    link = write_summary(c)
    with (DATA / "history.jsonl").open("a", encoding="utf-8") as f:
        f.write(json.dumps({**c, "changes": None, "n_changes": len(changes)}) + "\n")
    write_summary(c)                                   # again, so the history table includes this cycle
    write_json(DATA / "status.json", {**status, "state": "idle", "last_cycle": c, "pid": os.getpid()})
    if cfg["notify"]["toast"] and c["results"] and (bad or not cfg["notify"]["only_on_problems"]):
        sim = [r for r in c["results"] if r["tool"] == "ecook3qa"]
        if sim:                                        # the fwqa toast already went out
            toast(f"eCook3 auto-test: {'OK' if not bad else 'PROBLEMS'}", " | ".join(r["headline"] for r in c["results"]), link)
    log(f"cycle {stamp}: {c['overall'].upper()}")
    return c


# ------------------------------------------------------------------------------------------------------- single instance
class Lock:
    def __init__(self, path: Path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self.f = open(path, "a+")

    def acquire(self) -> bool:
        try:
            if WINDOWS:
                import msvcrt
                self.f.seek(0)
                msvcrt.locking(self.f.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(self.f.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            return True
        except OSError:
            return False


def watch(cfg: dict) -> int:
    lock = Lock(DATA / "watcher.lock")
    if not lock.acquire():
        log("another auto-test watcher is already running; exiting")
        return 0
    stop = DATA / "stop.request"
    stop.unlink(missing_ok=True)
    w = Watcher(cfg)
    first = not w.known
    log(f"watching {', '.join(d for d in cfg['watch']['dirs'])} under {ROOT}")
    wcfg = cfg["watch"]
    pending_since = None
    last_change_seen = 0.0
    while True:
        if stop.exists():
            stop.unlink(missing_ok=True)
            log("stop requested")
            write_json(DATA / "status.json", {**(read_json(DATA / "status.json", {}) or {}), "state": "stopped"})
            return 0
        try:
            scan = w.scan()
            ch = w.changes(scan)
            req = DATA / "run.request"
            if req.exists():
                req.unlink(missing_ok=True)
                cycle(cfg, ch, {w.category(r) for r in ch}, "manual (run.request)", force_all=True)
                w.accept(scan)
                first, pending_since = False, None
                continue
            if first:
                log("first start: running a baseline cycle")
                cycle(cfg, {}, set(), "first start", force_all=True)
                w.accept(w.scan())
                first = False
                continue
            if ch:
                sig = sorted(ch.items())
                if pending_since is None:
                    pending_since, last_sig = time.time(), sig
                    last_change_seen = time.time()
                    log(f"change: {', '.join(list(ch)[:6])}{' ...' if len(ch) > 6 else ''}")
                elif sig != last_sig:
                    last_sig, last_change_seen = sig, time.time()
                settled = time.time() - last_change_seen >= wcfg["settle_seconds"]
                too_long = time.time() - pending_since >= wcfg["max_settle_seconds"]
                if settled or too_long:
                    cats = {w.category(r) for r in ch}
                    w.accept(scan)                       # edits made during the cycle are picked up next round
                    cycle(cfg, ch, cats, "file change")
                    pending_since = None
                    continue
            else:
                pending_since = None
        except Exception:
            log("watcher error:\n" + traceback.format_exc())
            time.sleep(30)
        time.sleep(wcfg["poll_seconds"])


def main() -> int:
    ap = argparse.ArgumentParser(description="eCook3 auto-test: run the QA cycle when AP/IAP firmware changes")
    ap.add_argument("--once", action="store_true", help="run one cycle now with both tools and exit")
    ap.add_argument("--status", action="store_true", help="show the last result")
    ap.add_argument("--stop", action="store_true", help="stop the running watcher")
    a = ap.parse_args()
    if a.stop:
        DATA.mkdir(parents=True, exist_ok=True)
        (DATA / "stop.request").write_text(now())
        print("stop requested; the watcher exits within a few seconds (after the current cycle, if one is running)")
        return 0
    if a.status:
        s = read_json(DATA / "status.json", {}) or {}
        lock = Lock(DATA / "watcher.lock")
        running = not lock.acquire()
        print(f"watcher: {'running' if running else 'not running'}  state: {s.get('state', '-')}")
        lc = s.get("last_cycle")
        if lc:
            print(f"last cycle {lc['started']} -> {lc['overall'].upper()}")
            for r in lc["results"]:
                print(f"  {r.get('headline', r['tool'])}")
        print(f"summary: {DATA / 'summary.html'}")
        return 0
    cfg = load_settings()
    if a.once:
        lock = Lock(DATA / "watcher.lock")
        if not lock.acquire():
            (DATA / "run.request").write_text(now())
            print("the background watcher is running: it was asked to run a full cycle now.")
            print(f"progress: {DATA / 'autotest.log'}   result: {DATA / 'summary.html'} (and a notification)")
            return 0
        w = Watcher(cfg)
        scan = w.scan()
        ch = w.changes(scan)
        c = cycle(cfg, ch, {w.category(r) for r in ch}, "manual", force_all=True)
        w.accept(scan)
        print(f"\n{c['overall'].upper()}  ->  {DATA / 'summary.html'}")
        return 0 if c["overall"] != "fail" else 1
    return watch(cfg)


if __name__ == "__main__":
    sys.exit(main())
