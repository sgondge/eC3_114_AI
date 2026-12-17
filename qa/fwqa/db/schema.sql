-- fwqa history database. Every table is append-only per run except the "identity" tables
-- (TestCases, Bugs, Knowledge) which are upserted by a stable key.
PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS SchemaInfo (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
);

-- One row per agent invocation ---------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS Runs (
    run_id        INTEGER PRIMARY KEY AUTOINCREMENT,
    started_at    TEXT    NOT NULL,
    finished_at   TEXT,
    trigger       TEXT    NOT NULL DEFAULT 'manual',   -- manual | watch | ci | pre-commit | scheduled
    git_commit    TEXT,
    git_branch    TEXT,
    git_dirty     INTEGER NOT NULL DEFAULT 0,
    changed_files TEXT,                                 -- JSON list used for prioritisation
    status        TEXT    NOT NULL DEFAULT 'running',  -- running | passed | failed | error
    summary_json  TEXT
);

-- Identity of every test the agent knows about ----------------------------------------------------------
CREATE TABLE IF NOT EXISTS TestCases (
    test_id       TEXT PRIMARY KEY,
    suite         TEXT NOT NULL,
    name          TEXT NOT NULL,
    title         TEXT,
    kind          TEXT NOT NULL DEFAULT 'functional',   -- functional|negative|stress|regression|fault|model|static|unit
    backend       TEXT NOT NULL DEFAULT 'pytest',       -- pytest|sim|hostc|ctest|import
    source        TEXT,
    covers_json   TEXT NOT NULL DEFAULT '[]',
    generated     INTEGER NOT NULL DEFAULT 0,
    active        INTEGER NOT NULL DEFAULT 1,           -- 0 when the test disappeared from discovery
    first_seen_run INTEGER REFERENCES Runs(run_id),
    last_seen_run  INTEGER REFERENCES Runs(run_id),
    last_status   TEXT,
    runs_total    INTEGER NOT NULL DEFAULT 0,
    fails_total   INTEGER NOT NULL DEFAULT 0,
    flaky_total   INTEGER NOT NULL DEFAULT 0,
    avg_duration_ms REAL NOT NULL DEFAULT 0
);

-- Result of a test in a run ---------------------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS TestRuns (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id      INTEGER NOT NULL REFERENCES Runs(run_id) ON DELETE CASCADE,
    test_id     TEXT    NOT NULL REFERENCES TestCases(test_id),
    status      TEXT    NOT NULL,                       -- passed|failed|skipped|error|xfailed|xpassed
    duration_ms INTEGER NOT NULL DEFAULT 0,
    attempts    INTEGER NOT NULL DEFAULT 1,
    flaky       INTEGER NOT NULL DEFAULT 0,
    message     TEXT,
    UNIQUE (run_id, test_id)
);
CREATE INDEX IF NOT EXISTS ix_testruns_test ON TestRuns(test_id, run_id);

-- Failure details with a stable signature so repeated failures group together --------------------------------------------
CREATE TABLE IF NOT EXISTS Failures (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id        INTEGER NOT NULL REFERENCES Runs(run_id) ON DELETE CASCADE,
    test_id       TEXT    NOT NULL,
    signature     TEXT    NOT NULL,
    category      TEXT,                                   -- learning classification (see fwqa.learn.taxonomy)
    message       TEXT,
    detail        TEXT,
    is_new        INTEGER NOT NULL DEFAULT 0,
    bug_id        INTEGER REFERENCES Bugs(bug_id)
);
CREATE INDEX IF NOT EXISTS ix_failures_sig ON Failures(signature);

-- Defects: static findings, FSM issues, test failures and risks promoted to a tracked bug ---------------------------------
CREATE TABLE IF NOT EXISTS Bugs (
    bug_id        INTEGER PRIMARY KEY AUTOINCREMENT,
    fingerprint   TEXT NOT NULL UNIQUE,
    origin        TEXT NOT NULL,                          -- finding | fsm | test | risk | manual
    rule_id       TEXT,
    severity      TEXT NOT NULL,
    title         TEXT NOT NULL,
    description   TEXT,
    root_cause    TEXT,
    risk_impact   TEXT,
    recommendation TEXT,
    file          TEXT,
    function      TEXT,
    line          INTEGER,
    category      TEXT,                                   -- classification from the learning taxonomy
    status        TEXT NOT NULL DEFAULT 'open',            -- open | fixed | wontfix | false_positive
    reopen_count  INTEGER NOT NULL DEFAULT 0,
    opened_run    INTEGER REFERENCES Runs(run_id),
    last_seen_run INTEGER REFERENCES Runs(run_id),
    closed_run    INTEGER REFERENCES Runs(run_id),
    guard_test_id TEXT,                                   -- regression test generated for this bug
    fix_commit    TEXT
);
CREATE INDEX IF NOT EXISTS ix_bugs_status ON Bugs(status, severity);

-- Raw findings of each run (for diffing and trend graphs) -------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS Findings (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id      INTEGER NOT NULL REFERENCES Runs(run_id) ON DELETE CASCADE,
    fingerprint TEXT    NOT NULL,
    rule_id     TEXT    NOT NULL,
    severity    TEXT    NOT NULL,
    category    TEXT,
    confidence  TEXT,
    source      TEXT,
    target      TEXT,
    file        TEXT,
    function    TEXT,
    line        INTEGER,
    title       TEXT,
    json        TEXT NOT NULL,
    UNIQUE (run_id, fingerprint)
);
CREATE INDEX IF NOT EXISTS ix_findings_fp ON Findings(fingerprint);

CREATE TABLE IF NOT EXISTS StateMachineIssues (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id      INTEGER NOT NULL REFERENCES Runs(run_id) ON DELETE CASCADE,
    fsm         TEXT NOT NULL,
    code        TEXT NOT NULL,
    severity    TEXT NOT NULL,
    state       TEXT,
    event       TEXT,
    title       TEXT,
    description TEXT,
    file        TEXT,
    line        INTEGER,
    fingerprint TEXT NOT NULL,
    UNIQUE (run_id, fingerprint)
);

-- FSM snapshot per run, used to detect model drift ----------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS FsmSnapshots (
    id        INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id    INTEGER NOT NULL REFERENCES Runs(run_id) ON DELETE CASCADE,
    fsm       TEXT NOT NULL,
    digest    TEXT NOT NULL,
    states    INTEGER,
    edges     INTEGER,
    json      TEXT NOT NULL,
    UNIQUE (run_id, fsm)
);

-- Coverage of several kinds ------------------------------------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS CoverageHistory (
    id        INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id    INTEGER NOT NULL REFERENCES Runs(run_id) ON DELETE CASCADE,
    kind      TEXT NOT NULL,        -- line | function | fsm_transition | fsm_state | risk | fault | source
    scope     TEXT NOT NULL,        -- 'total' or a file / fsm / risk family
    covered   INTEGER NOT NULL,
    total     INTEGER NOT NULL,
    pct       REAL NOT NULL,
    detail    TEXT
);
CREATE INDEX IF NOT EXISTS ix_cov ON CoverageHistory(kind, scope, run_id);

CREATE TABLE IF NOT EXISTS RiskAssessments (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id       INTEGER NOT NULL REFERENCES Runs(run_id) ON DELETE CASCADE,
    risk_id      TEXT NOT NULL,
    level        TEXT NOT NULL,
    evidence     INTEGER NOT NULL DEFAULT 0,       -- count of static findings supporting the risk
    tests_total  INTEGER NOT NULL DEFAULT 0,
    tests_passing INTEGER NOT NULL DEFAULT 0,
    status       TEXT NOT NULL,                    -- exposed | partially-mitigated | covered | not-applicable
    json         TEXT,
    UNIQUE (run_id, risk_id)
);

CREATE TABLE IF NOT EXISTS RuntimeMetrics (
    id        INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id    INTEGER NOT NULL REFERENCES Runs(run_id) ON DELETE CASCADE,
    name      TEXT NOT NULL,
    value     REAL NOT NULL,
    unit      TEXT,
    limit_val REAL,
    status    TEXT NOT NULL DEFAULT 'ok',          -- ok | warn | fail
    note      TEXT
);
CREATE INDEX IF NOT EXISTS ix_metrics ON RuntimeMetrics(name, run_id);

CREATE TABLE IF NOT EXISTS ReviewReports (
    id        INTEGER PRIMARY KEY AUTOINCREMENT,
    run_id    INTEGER NOT NULL REFERENCES Runs(run_id) ON DELETE CASCADE,
    format    TEXT NOT NULL,
    path      TEXT NOT NULL,
    created_at TEXT NOT NULL
);

-- Self-learning memory ------------------------------------------------------------------------------------------------------------
CREATE TABLE IF NOT EXISTS Knowledge (
    key        TEXT PRIMARY KEY,
    value_json TEXT NOT NULL,
    updated_at TEXT NOT NULL
);

CREATE VIEW IF NOT EXISTS v_open_bugs AS
    SELECT * FROM Bugs WHERE status = 'open'
    ORDER BY CASE severity WHEN 'CRITICAL' THEN 0 WHEN 'HIGH' THEN 1 WHEN 'MEDIUM' THEN 2 WHEN 'LOW' THEN 3 ELSE 4 END, bug_id;

CREATE VIEW IF NOT EXISTS v_flaky_tests AS
    SELECT test_id, runs_total, flaky_total, ROUND(100.0 * flaky_total / MAX(runs_total, 1), 1) AS flaky_pct
    FROM TestCases WHERE flaky_total > 0 ORDER BY flaky_pct DESC;
