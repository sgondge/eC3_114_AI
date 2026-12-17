"""SQLite persistence: run history, test results, defects, coverage, knowledge."""
from __future__ import annotations

import datetime as _dt
import json
import re
import sqlite3
from contextlib import contextmanager
from pathlib import Path
from typing import Any, Iterable, Iterator

from ..models import Finding, FsmIssue, TestOutcome, TestSpec, STATUS_BAD, make_fingerprint

SCHEMA_VERSION = "1"
SCHEMA_FILE = Path(__file__).with_name("schema.sql")


def now_iso() -> str:
    return _dt.datetime.now(_dt.timezone.utc).astimezone().isoformat(timespec="seconds")


_NUM = re.compile(r"0x[0-9a-fA-F]+|\b\d+(?:\.\d+)?\b")
_PATH = re.compile(r"[A-Za-z]:[\\/][^\s:]+|/[\w./-]+")


def failure_signature(test_id: str, message: str) -> str:
    """Group failures by *what* went wrong, not by addresses/timings/line numbers in the message."""
    first = next((ln for ln in (message or "").splitlines() if ln.strip()), "")
    norm = _PATH.sub("<path>", first)
    norm = _NUM.sub("N", norm)
    return make_fingerprint("failure", test_id, norm[:200])


class Store:
    def __init__(self, path: Path) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        self.path = path
        self.db = sqlite3.connect(str(path), timeout=30, isolation_level=None)
        self.db.row_factory = sqlite3.Row
        self.db.execute("PRAGMA journal_mode = WAL")
        self.db.execute("PRAGMA foreign_keys = ON")
        self.db.executescript(SCHEMA_FILE.read_text(encoding="utf-8"))
        self.db.execute("INSERT OR REPLACE INTO SchemaInfo(key, value) VALUES ('version', ?)", (SCHEMA_VERSION,))

    # ---- plumbing ----------------------------------------------------------------------------------
    def close(self) -> None:
        self.db.close()

    def __enter__(self) -> "Store":
        return self

    def __exit__(self, *exc: Any) -> None:
        self.close()

    @contextmanager
    def tx(self) -> Iterator[sqlite3.Connection]:
        self.db.execute("BEGIN IMMEDIATE")
        try:
            yield self.db
        except BaseException:
            self.db.execute("ROLLBACK")
            raise
        else:
            self.db.execute("COMMIT")

    def q(self, sql: str, args: Iterable[Any] = ()) -> list[sqlite3.Row]:
        return list(self.db.execute(sql, tuple(args)))

    def one(self, sql: str, args: Iterable[Any] = ()) -> sqlite3.Row | None:
        r = self.q(sql, args)
        return r[0] if r else None

    # ---- runs ------------------------------------------------------------------------------------------
    def begin_run(self, *, trigger: str = "manual", git: dict[str, Any] | None = None, changed: list[str] | None = None) -> int:
        git = git or {}
        cur = self.db.execute(
            "INSERT INTO Runs(started_at, trigger, git_commit, git_branch, git_dirty, changed_files) VALUES (?,?,?,?,?,?)",
            (now_iso(), trigger, git.get("commit"), git.get("branch"), int(bool(git.get("dirty"))), json.dumps(changed or [])))
        return int(cur.lastrowid)

    def finish_run(self, run_id: int, status: str, summary: dict[str, Any]) -> None:
        self.db.execute("UPDATE Runs SET finished_at=?, status=?, summary_json=? WHERE run_id=?",
                        (now_iso(), status, json.dumps(summary, default=str), run_id))

    def previous_run(self, run_id: int, *, with_table: str | None = None) -> int | None:
        """Most recent earlier run, optionally one that actually recorded rows in `with_table`."""
        if with_table:
            r = self.one(f"SELECT MAX(run_id) AS r FROM {with_table} WHERE run_id < ?", (run_id,))
        else:
            r = self.one("SELECT MAX(run_id) AS r FROM Runs WHERE run_id < ? AND status != 'running'", (run_id,))
        return r["r"] if r and r["r"] is not None else None

    def run_row(self, run_id: int) -> sqlite3.Row | None:
        return self.one("SELECT * FROM Runs WHERE run_id=?", (run_id,))

    def recent_runs(self, n: int = 20) -> list[sqlite3.Row]:
        return self.q("SELECT * FROM Runs ORDER BY run_id DESC LIMIT ?", (n,))

    # ---- tests -----------------------------------------------------------------------------------------------
    def sync_test_cases(self, run_id: int, specs: Iterable[TestSpec]) -> None:
        specs = list(specs)
        with self.tx() as db:
            for s in specs:
                db.execute(
                    """INSERT INTO TestCases(test_id, suite, name, title, kind, backend, source, covers_json, generated, active, first_seen_run, last_seen_run)
                       VALUES (?,?,?,?,?,?,?,?,?,1,?,?)
                       ON CONFLICT(test_id) DO UPDATE SET suite=excluded.suite, name=excluded.name, title=excluded.title, kind=excluded.kind,
                           backend=excluded.backend, source=excluded.source, covers_json=excluded.covers_json, generated=excluded.generated,
                           active=1, last_seen_run=excluded.last_seen_run""",
                    (s.test_id, s.suite, s.name, s.title, s.kind, s.backend, s.source, json.dumps(s.covers), int(s.generated), run_id, run_id))
            ids = [s.test_id for s in specs]
            if ids:
                marks = ",".join("?" * len(ids))
                db.execute(f"UPDATE TestCases SET active=0 WHERE test_id NOT IN ({marks}) AND backend NOT IN ('import')", ids)

    def record_outcomes(self, run_id: int, outcomes: Iterable[TestOutcome]) -> dict[str, list[str]]:
        """Persist results; return {'new_failures': [...], 'fixed': [...], 'still_failing': [...], 'flaky': [...]}."""
        out: dict[str, list[str]] = {"new_failures": [], "fixed": [], "still_failing": [], "flaky": []}
        outcomes = list(outcomes)
        with self.tx() as db:
            for o in outcomes:
                prev = db.execute(
                    "SELECT status FROM TestRuns WHERE test_id=? AND run_id<? ORDER BY run_id DESC LIMIT 1", (o.test_id, run_id)).fetchone()
                prev_bad = bool(prev and prev["status"] in STATUS_BAD)
                bad = o.status in STATUS_BAD
                db.execute(
                    "INSERT OR REPLACE INTO TestRuns(run_id,test_id,status,duration_ms,attempts,flaky,message) VALUES (?,?,?,?,?,?,?)",
                    (run_id, o.test_id, o.status, o.duration_ms, o.attempts, int(o.flaky), (o.message or "")[:2000]))
                db.execute(
                    """UPDATE TestCases SET last_status=?, runs_total=runs_total+1, fails_total=fails_total+?, flaky_total=flaky_total+?,
                         avg_duration_ms = (avg_duration_ms * runs_total + ?) / (runs_total + 1) WHERE test_id=?""",
                    (o.status, int(bad), int(o.flaky), o.duration_ms, o.test_id))
                if bad:
                    sig = failure_signature(o.test_id, o.message)
                    db.execute("INSERT INTO Failures(run_id,test_id,signature,message,detail,is_new) VALUES (?,?,?,?,?,?)",
                               (run_id, o.test_id, sig, (o.message or "")[:2000], (o.detail or "")[:20000], int(not prev_bad)))
                    (out["still_failing"] if prev_bad else out["new_failures"]).append(o.test_id)
                elif prev_bad and o.status in ("passed", "xfailed"):
                    out["fixed"].append(o.test_id)
                if o.flaky:
                    out["flaky"].append(o.test_id)
        return out

    def test_history(self, test_id: str, n: int = 20) -> list[sqlite3.Row]:
        return self.q("SELECT run_id,status,duration_ms FROM TestRuns WHERE test_id=? ORDER BY run_id DESC LIMIT ?", (test_id, n))

    def priority_inputs(self, window: int = 20) -> dict[str, dict[str, Any]]:
        """Per test: recent failure count, last status, avg duration. Used to order execution (likely-to-fail first)."""
        rows = self.q(
            """SELECT tc.test_id, tc.last_status, tc.avg_duration_ms, tc.flaky_total,
                      (SELECT COUNT(*) FROM (SELECT status FROM TestRuns tr WHERE tr.test_id = tc.test_id ORDER BY run_id DESC LIMIT ?)
                        WHERE status IN ('failed','error','xpassed')) AS recent_fails
               FROM TestCases tc WHERE tc.active=1""", (window,))
        return {r["test_id"]: dict(r) for r in rows}

    # ---- findings & bugs ----------------------------------------------------------------------------------------
    def record_findings(self, run_id: int, findings: Iterable[Finding]) -> dict[str, list[str]]:
        findings = list(findings)
        prev = self.previous_run(run_id, with_table="Findings")
        prev_fps = {r["fingerprint"] for r in self.q("SELECT fingerprint FROM Findings WHERE run_id=?", (prev,))} if prev else set()
        cur_fps: set[str] = set()
        with self.tx() as db:
            for f in findings:
                cur_fps.add(f.fingerprint)
                db.execute(
                    """INSERT OR REPLACE INTO Findings(run_id,fingerprint,rule_id,severity,category,confidence,source,target,file,function,line,title,json)
                       VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                    (run_id, f.fingerprint, f.rule_id, f.severity, f.category, f.confidence, f.source, f.target, f.file, f.function, f.line,
                     f.title, json.dumps(f.to_dict())))
        return {"new": sorted(cur_fps - prev_fps) if prev else [], "fixed": sorted(prev_fps - cur_fps) if prev else [],
                "baseline": [] if prev else sorted(cur_fps)}

    def findings(self, run_id: int) -> list[dict[str, Any]]:
        return [json.loads(r["json"]) for r in self.q("SELECT json FROM Findings WHERE run_id=?", (run_id,))]

    def record_fsm_issues(self, run_id: int, issues: Iterable[FsmIssue]) -> dict[str, list[str]]:
        issues = list(issues)
        prev = self.previous_run(run_id, with_table="StateMachineIssues")
        prev_fps = {r["fingerprint"] for r in self.q("SELECT fingerprint FROM StateMachineIssues WHERE run_id=?", (prev,))} if prev else set()
        cur = set()
        with self.tx() as db:
            for i in issues:
                cur.add(i.fingerprint)
                db.execute(
                    """INSERT OR REPLACE INTO StateMachineIssues(run_id,fsm,code,severity,state,event,title,description,file,line,fingerprint)
                       VALUES (?,?,?,?,?,?,?,?,?,?,?)""",
                    (run_id, i.fsm, i.code, i.severity, i.state, i.event, i.title, i.description, i.file, i.line, i.fingerprint))
        return {"new": sorted(cur - prev_fps) if prev else [], "fixed": sorted(prev_fps - cur) if prev else []}

    def record_fsm_snapshot(self, run_id: int, fsm: str, digest: str, states: int, edges: int, payload: dict[str, Any]) -> str | None:
        """Store the model; return the previous digest if it differs (model drift)."""
        prev = self.one("SELECT digest FROM FsmSnapshots WHERE fsm=? AND run_id<? ORDER BY run_id DESC LIMIT 1", (fsm, run_id))
        self.db.execute("INSERT OR REPLACE INTO FsmSnapshots(run_id,fsm,digest,states,edges,json) VALUES (?,?,?,?,?,?)",
                        (run_id, fsm, digest, states, edges, json.dumps(payload)))
        return prev["digest"] if prev and prev["digest"] != digest else None

    def sync_bugs(self, run_id: int, origin: str, candidates: list[dict[str, Any]], *, complete: bool = True) -> dict[str, list[dict[str, Any]]]:
        """Open / reopen / close bugs of one origin. `candidates` must carry fingerprint, severity, title (+ optional fields).
        When `complete` the set is the full picture for this origin, so open bugs missing from it are marked fixed."""
        ev: dict[str, list[dict[str, Any]]] = {"opened": [], "reopened": [], "fixed": [], "seen": []}
        seen: set[str] = set()
        with self.tx() as db:
            for c in candidates:
                fp = c["fingerprint"]
                seen.add(fp)
                row = db.execute("SELECT * FROM Bugs WHERE fingerprint=?", (fp,)).fetchone()
                fields = {k: c.get(k) for k in ("rule_id", "severity", "title", "description", "root_cause", "risk_impact", "recommendation",
                                                 "file", "function", "line", "category")}
                if row is None:
                    cur = db.execute(
                        """INSERT INTO Bugs(fingerprint,origin,rule_id,severity,title,description,root_cause,risk_impact,recommendation,file,function,line,
                                            category,status,opened_run,last_seen_run) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,'open',?,?)""",
                        (fp, origin, fields["rule_id"], fields["severity"], fields["title"], fields["description"], fields["root_cause"],
                         fields["risk_impact"], fields["recommendation"], fields["file"], fields["function"], fields["line"], fields["category"],
                         run_id, run_id))
                    ev["opened"].append({**c, "bug_id": cur.lastrowid})
                elif row["status"] == "fixed":
                    db.execute("UPDATE Bugs SET status='open', reopen_count=reopen_count+1, closed_run=NULL, last_seen_run=?, severity=?, line=? WHERE bug_id=?",
                               (run_id, fields["severity"], fields["line"], row["bug_id"]))
                    ev["reopened"].append({**c, "bug_id": row["bug_id"]})
                else:
                    db.execute("UPDATE Bugs SET last_seen_run=?, severity=?, line=?, title=? WHERE bug_id=?",
                               (run_id, fields["severity"], fields["line"], fields["title"], row["bug_id"]))
                    ev["seen"].append({**c, "bug_id": row["bug_id"], "status": row["status"]})
            if complete:
                for row in db.execute("SELECT * FROM Bugs WHERE origin=? AND status='open'", (origin,)).fetchall():
                    if row["fingerprint"] not in seen:
                        db.execute("UPDATE Bugs SET status='fixed', closed_run=? WHERE bug_id=?", (run_id, row["bug_id"]))
                        ev["fixed"].append(dict(row))
        return ev

    def set_bug_fields(self, bug_id: int, **fields: Any) -> None:
        cols = ", ".join(f"{k}=?" for k in fields)
        self.db.execute(f"UPDATE Bugs SET {cols} WHERE bug_id=?", (*fields.values(), bug_id))

    def bugs(self, status: str | None = None) -> list[sqlite3.Row]:
        if status:
            return self.q("SELECT * FROM Bugs WHERE status=? ORDER BY bug_id", (status,))
        return self.q("SELECT * FROM Bugs ORDER BY bug_id")

    def bug_by_fp(self, fp: str) -> sqlite3.Row | None:
        return self.one("SELECT * FROM Bugs WHERE fingerprint=?", (fp,))

    # ---- coverage / risk / metrics / reports ------------------------------------------------------------------------
    def record_coverage(self, run_id: int, kind: str, scope: str, covered: int, total: int, detail: Any = None) -> float:
        pct = round(100.0 * covered / total, 2) if total else 0.0
        self.db.execute("INSERT INTO CoverageHistory(run_id,kind,scope,covered,total,pct,detail) VALUES (?,?,?,?,?,?,?)",
                        (run_id, kind, scope, covered, total, pct, json.dumps(detail) if detail is not None else None))
        return pct

    def coverage_delta(self, run_id: int) -> list[dict[str, Any]]:
        rows = self.q("SELECT kind, scope, pct FROM CoverageHistory WHERE run_id=? AND scope='total'", (run_id,))
        out = []
        for r in rows:
            p = self.one("SELECT pct FROM CoverageHistory WHERE kind=? AND scope='total' AND run_id<? ORDER BY run_id DESC LIMIT 1", (r["kind"], run_id))
            out.append({"kind": r["kind"], "now": r["pct"], "before": p["pct"] if p else None,
                        "delta": round(r["pct"] - p["pct"], 2) if p else None})
        return out

    def record_risk(self, run_id: int, risk_id: str, level: str, evidence: int, tests_total: int, tests_passing: int, status: str, payload: dict[str, Any]) -> None:
        self.db.execute(
            "INSERT OR REPLACE INTO RiskAssessments(run_id,risk_id,level,evidence,tests_total,tests_passing,status,json) VALUES (?,?,?,?,?,?,?,?)",
            (run_id, risk_id, level, evidence, tests_total, tests_passing, status, json.dumps(payload)))

    def record_metric(self, run_id: int, name: str, value: float, unit: str = "", limit: float | None = None, status: str = "ok", note: str = "") -> None:
        self.db.execute("INSERT INTO RuntimeMetrics(run_id,name,value,unit,limit_val,status,note) VALUES (?,?,?,?,?,?,?)",
                        (run_id, name, value, unit, limit, status, note))

    def record_report(self, run_id: int, fmt: str, path: str) -> None:
        self.db.execute("INSERT INTO ReviewReports(run_id,format,path,created_at) VALUES (?,?,?,?)", (run_id, fmt, path, now_iso()))

    # ---- knowledge ----------------------------------------------------------------------------------------------------------
    def kget(self, key: str, default: Any = None) -> Any:
        r = self.one("SELECT value_json FROM Knowledge WHERE key=?", (key,))
        return json.loads(r["value_json"]) if r else default

    def kset(self, key: str, value: Any) -> None:
        self.db.execute("INSERT INTO Knowledge(key,value_json,updated_at) VALUES (?,?,?) ON CONFLICT(key) DO UPDATE SET value_json=excluded.value_json, updated_at=excluded.updated_at",
                        (key, json.dumps(value, default=str), now_iso()))
