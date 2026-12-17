"""SQLite store: test history, failures, bugs, coverage, static findings, FSM issues, runtime metrics, risks."""
from __future__ import annotations

import json
import sqlite3
import time
from pathlib import Path

SCHEMA_VERSION = 1

SCHEMA = """
CREATE TABLE IF NOT EXISTS meta (key TEXT PRIMARY KEY, value TEXT);

CREATE TABLE IF NOT EXISTS test_runs (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    started REAL NOT NULL, finished REAL,
    trigger TEXT NOT NULL,              -- manual | watch | ci
    scope TEXT NOT NULL,                -- full | impacted | selected
    git_commit TEXT, git_branch TEXT, git_dirty INTEGER, tree_hash TEXT,
    executor TEXT,                      -- native | qemu
    variant TEXT,                       -- build variant label (e.g. as-is)
    scenarios INTEGER DEFAULT 0, passed INTEGER DEFAULT 0, failed INTEGER DEFAULT 0,
    checks_passed INTEGER DEFAULT 0, checks_failed INTEGER DEFAULT 0,
    line_cov REAL, func_cov REAL,
    notes TEXT
);

CREATE TABLE IF NOT EXISTS test_cases (
    id TEXT PRIMARY KEY,                -- scenario id (sim) or pytest node id
    title TEXT, grp TEXT, priority TEXT, source TEXT,   -- sim | pytest | generated
    first_seen_run INTEGER, last_seen_run INTEGER, active INTEGER DEFAULT 1
);

CREATE TABLE IF NOT EXISTS test_results (
    run_id INTEGER NOT NULL, test_id TEXT NOT NULL,
    status TEXT NOT NULL,               -- pass | fail | flaky | timeout | error
    checks_passed INTEGER, checks_failed INTEGER, known INTEGER,
    duration_s REAL, attempts INTEGER, output_path TEXT,
    PRIMARY KEY (run_id, test_id)
);

CREATE TABLE IF NOT EXISTS failures (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id INTEGER NOT NULL, test_id TEXT NOT NULL,
    kind TEXT,                          -- FAIL | CHANGED | TIMEOUT | CRASH
    check_text TEXT, detail TEXT, fingerprint TEXT, bug_id TEXT
);

CREATE TABLE IF NOT EXISTS bugs (
    id TEXT PRIMARY KEY,
    title TEXT, severity TEXT, status TEXT,    -- open | fixed | needs-bench | wontfix
    category TEXT, root_cause TEXT, fix_direction TEXT, source TEXT,   -- seed | auto | static | fsm
    linked_tests TEXT,                  -- JSON list of test ids
    linked_rules TEXT,                  -- JSON list of static/FSM rule ids that also evidence the bug
    first_seen_run INTEGER, last_seen_run INTEGER, fixed_run INTEGER, updated REAL
);

CREATE TABLE IF NOT EXISTS coverage_history (
    run_id INTEGER NOT NULL, file TEXT NOT NULL,
    lines_total INTEGER, lines_hit INTEGER, funcs_total INTEGER, funcs_hit INTEGER,
    PRIMARY KEY (run_id, file)
);

CREATE TABLE IF NOT EXISTS function_coverage (       -- latest map only: which tests execute which function
    file TEXT NOT NULL, function TEXT NOT NULL, test_id TEXT NOT NULL, run_id INTEGER,
    PRIMARY KEY (file, function, test_id)
);

CREATE TABLE IF NOT EXISTS static_findings (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    fingerprint TEXT UNIQUE, rule TEXT, tool TEXT, severity TEXT, category TEXT,
    file TEXT, function TEXT, line INTEGER, message TEXT, root_cause TEXT, risk TEXT, fix TEXT,
    first_seen_run INTEGER, last_seen_run INTEGER, status TEXT          -- open | resolved | suppressed
);

CREATE TABLE IF NOT EXISTS state_machine_issues (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id INTEGER, kind TEXT, state TEXT, event TEXT, severity TEXT, message TEXT
);

CREATE TABLE IF NOT EXISTS runtime_metrics (
    run_id INTEGER NOT NULL, test_id TEXT NOT NULL,
    heap_peak INTEGER, heap_live INTEGER, allocs INTEGER, frees INTEGER,
    max_stall_ms INTEGER, resets INTEGER, hardfaults INTEGER,
    PRIMARY KEY (run_id, test_id)
);

CREATE TABLE IF NOT EXISTS generated_tests (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    created_run INTEGER, kind TEXT,     -- regression-stub | coverage-gap | change-gap | fsm-gap | risk-gap
    target TEXT, path TEXT, status TEXT, -- proposed | implemented | dismissed
    text TEXT, UNIQUE(kind, target)
);

CREATE TABLE IF NOT EXISTS code_reviews (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id INTEGER, git_from TEXT, git_to TEXT,
    files TEXT, functions TEXT, untested TEXT, summary TEXT
);

CREATE TABLE IF NOT EXISTS risks (
    run_id INTEGER NOT NULL, risk_id TEXT NOT NULL, level TEXT, status TEXT, detail TEXT,
    PRIMARY KEY (run_id, risk_id)
);

CREATE INDEX IF NOT EXISTS ix_results_test ON test_results(test_id);
CREATE INDEX IF NOT EXISTS ix_failures_run ON failures(run_id);
"""


class DB:
    def __init__(self, path: Path):
        self.path = Path(path)
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.con = sqlite3.connect(str(self.path))
        self.con.row_factory = sqlite3.Row
        self.con.executescript(SCHEMA)
        self.con.execute("INSERT OR IGNORE INTO meta VALUES ('schema_version', ?)", (str(SCHEMA_VERSION),))
        self.con.commit()

    # ------------------------------------------------------------ generic
    def q(self, sql, args=()):
        return self.con.execute(sql, args).fetchall()

    def one(self, sql, args=()):
        r = self.con.execute(sql, args).fetchone()
        return r

    def x(self, sql, args=()):
        cur = self.con.execute(sql, args)
        self.con.commit()
        return cur

    # ------------------------------------------------------------ runs
    def start_run(self, trigger, scope, git: dict, executor, variant) -> int:
        cur = self.x("INSERT INTO test_runs (started, trigger, scope, git_commit, git_branch, git_dirty, tree_hash, executor, variant) "
                     "VALUES (?,?,?,?,?,?,?,?,?)",
                     (time.time(), trigger, scope, git.get("commit"), git.get("branch"), int(bool(git.get("dirty"))),
                      git.get("tree_hash"), executor, variant))
        return cur.lastrowid

    def finish_run(self, run_id, **kv):
        kv["finished"] = time.time()
        cols = ", ".join(f"{k}=?" for k in kv)
        self.x(f"UPDATE test_runs SET {cols} WHERE id=?", (*kv.values(), run_id))

    def run(self, run_id):
        return self.one("SELECT * FROM test_runs WHERE id=?", (run_id,))

    def previous_run(self, run_id, same_variant=True):
        r = self.run(run_id)
        if same_variant:
            return self.one("SELECT * FROM test_runs WHERE id<? AND finished IS NOT NULL AND variant IS ? ORDER BY id DESC LIMIT 1",
                            (run_id, r["variant"]))
        return self.one("SELECT * FROM test_runs WHERE id<? AND finished IS NOT NULL ORDER BY id DESC LIMIT 1", (run_id,))

    def last_full_run(self, variant=None):
        return self.one("SELECT * FROM test_runs WHERE scope='full' AND finished IS NOT NULL AND variant IS ? ORDER BY id DESC LIMIT 1",
                        (variant,))

    # ------------------------------------------------------------ tests
    def upsert_test_case(self, test_id, run_id, title="", grp="", priority="P2", source="sim"):
        self.con.execute("INSERT INTO test_cases (id, title, grp, priority, source, first_seen_run, last_seen_run) VALUES (?,?,?,?,?,?,?) "
                         "ON CONFLICT(id) DO UPDATE SET title=COALESCE(NULLIF(excluded.title,''), title), grp=excluded.grp, "
                         "priority=excluded.priority, last_seen_run=excluded.last_seen_run, active=1",
                         (test_id, title, grp, priority, source, run_id, run_id))

    def add_result(self, run_id, r):
        self.con.execute("INSERT OR REPLACE INTO test_results VALUES (?,?,?,?,?,?,?,?,?)",
                         (run_id, r.test_id, r.status, r.checks_passed, r.checks_failed, r.known, r.duration_s, r.attempts, r.output_path))
        for f in r.failures:
            self.con.execute("INSERT INTO failures (run_id, test_id, kind, check_text, detail, fingerprint) VALUES (?,?,?,?,?,?)",
                             (run_id, r.test_id, f["kind"], f["check"], f["detail"], f["fingerprint"]))
        if r.monitor:
            m = r.monitor
            self.con.execute("INSERT OR REPLACE INTO runtime_metrics VALUES (?,?,?,?,?,?,?,?,?)",
                             (run_id, r.test_id, m.get("heap_peak"), m.get("heap_live"), m.get("allocs"), m.get("frees"),
                              m.get("max_stall_ms"), m.get("resets"), m.get("hardfaults")))
        self.con.commit()

    def results(self, run_id) -> dict:
        return {row["test_id"]: row for row in self.q("SELECT * FROM test_results WHERE run_id=?", (run_id,))}

    def last_status(self, test_id):
        r = self.one("SELECT status FROM test_results WHERE test_id=? ORDER BY run_id DESC LIMIT 1", (test_id,))
        return r["status"] if r else None

    def failure_streak(self, test_id) -> int:
        n = 0
        for row in self.q("SELECT status FROM test_results WHERE test_id=? ORDER BY run_id DESC LIMIT 50", (test_id,)):
            if row["status"] in ("fail", "timeout", "error"):
                n += 1
            else:
                break
        return n

    def avg_duration(self, test_id) -> float:
        r = self.one("SELECT AVG(duration_s) a FROM (SELECT duration_s FROM test_results WHERE test_id=? ORDER BY run_id DESC LIMIT 5)", (test_id,))
        return (r["a"] or 0.0) if r else 0.0

    # ------------------------------------------------------------ bugs
    def upsert_bug(self, bug: dict):
        bug = dict(bug)
        bug["linked_tests"] = json.dumps(sorted(set(bug.get("linked_tests", []))))
        bug["linked_rules"] = json.dumps(sorted(set(bug.get("linked_rules", [])))) if bug.get("linked_rules") else None
        bug["updated"] = time.time()
        cols = ["id", "title", "severity", "status", "category", "root_cause", "fix_direction", "source", "linked_tests",
                "linked_rules", "first_seen_run", "last_seen_run", "fixed_run", "updated"]
        vals = [bug.get(c) for c in cols]
        self.con.execute(f"INSERT INTO bugs ({', '.join(cols)}) VALUES ({', '.join('?' * len(cols))}) ON CONFLICT(id) DO UPDATE SET "
                         + ", ".join(f"{c}=COALESCE(excluded.{c}, {c})" for c in cols[1:]), vals)
        self.con.commit()

    def bugs(self, status=None):
        if status:
            return self.q("SELECT * FROM bugs WHERE status=? ORDER BY id", (status,))
        return self.q("SELECT * FROM bugs ORDER BY id")

    def bugs_for_test(self, test_id):
        return [b for b in self.bugs() if test_id in json.loads(b["linked_tests"] or "[]")]

    # ------------------------------------------------------------ static
    def record_finding(self, run_id, f) -> str:
        """Insert or refresh a finding; returns 'new' or 'existing'."""
        row = self.one("SELECT id, status FROM static_findings WHERE fingerprint=?", (f.fingerprint,))
        if row:
            self.con.execute("UPDATE static_findings SET last_seen_run=?, line=?, severity=?, message=?, status=CASE WHEN status='suppressed' "
                             "THEN status ELSE 'open' END WHERE id=?", (run_id, f.line, f.severity, f.message, row["id"]))
            state = "existing" if row["status"] != "resolved" else "new"
        else:
            self.con.execute("INSERT INTO static_findings (fingerprint, rule, tool, severity, category, file, function, line, message, root_cause, "
                             "risk, fix, first_seen_run, last_seen_run, status) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?, 'open')",
                             (f.fingerprint, f.rule, f.tool, f.severity, f.category, f.file, f.function, f.line, f.message,
                              f.root_cause, f.risk, f.fix, run_id, run_id))
            state = "new"
        self.con.commit()
        return state

    def resolve_missing_findings(self, run_id) -> int:
        cur = self.x("UPDATE static_findings SET status='resolved' WHERE status='open' AND last_seen_run<?", (run_id,))
        return cur.rowcount

    # ------------------------------------------------------------ misc
    def add_generated(self, run_id, kind, target, path, text) -> bool:
        try:
            self.x("INSERT INTO generated_tests (created_run, kind, target, path, status, text) VALUES (?,?,?,?, 'proposed', ?)",
                   (run_id, kind, target, path, text))
            return True
        except sqlite3.IntegrityError:
            self.x("UPDATE generated_tests SET text=?, path=? WHERE kind=? AND target=? AND status='proposed'", (text, path, kind, target))
            return False

    def close(self):
        self.con.close()
