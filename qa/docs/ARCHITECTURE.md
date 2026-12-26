# Architecture

## Principles

1. **Read-only.** The agent never edits firmware. It reads sources, git history, linker maps and simulator results.
2. **Evidence-labelled.** Every claim says what it is based on. A static finding is not a passing test; a model test is not behavioural coverage;
   imported simulator results were not run here. Reports keep these apart, and risk coverage counts only dynamic tests.
3. **Stable identity.** Findings, FSM issues, bugs and failures have line-independent fingerprints, so history, triage and regression guards survive edits.
4. **No day-one noise.** The first run is a baseline; gates fail on *new* problems. Tripwires already superseded by refactors are not generated.
5. **Firmware-agnostic core.** Everything project specific is in `fwqa.toml`.

## Data flow

```mermaid
flowchart LR
  SRC[firmware sources<br/>.uvprojx / sources.lock] --> CLEX[clex: masked C front end]
  CLEX --> SS[SourceSet: functions, call graph,<br/>ISR reachability, SCCs]
  SS --> RULES[rule engine ~25 rules]
  SS --> FSMX[FSM extractor] --> FSMV[FSM validator FSM001-016] --> DIAG[Mermaid / DOT / SVG]
  MAP[linker map] --> MON[monitor: budgets, trace analysis]
  RULES & FSMV & MON --> DB[(SQLite)]
  DB --> BUGS[bug lifecycle<br/>open / reopen / auto-fixed]
  BUGS & FSMV --> GEN[test generators]
  GEN --> GENDIR[generated/ tests + baselines]
  GENDIR & SUITES[testsuites/ tests/ c_unit/ sim/] --> RUN[runner: discover, prioritise,<br/>parallel, retry, isolate]
  RUN --> DB
  DB --> RISK[risk assessment 13 scenarios<br/>+ fault coverage]
  DB --> LEARN[learning engine]
  RISK & LEARN & DB --> REP[reports: HTML / MD / JSON]
```

## Package map (`qa/fwqa`)

| module | responsibility |
|---|---|
| `config.py` | load `fwqa.toml`, resolve paths, find compilers/tools |
| `clex.py` | comment/string/preprocessor masking with offsets preserved; function, variable, enum and call parsing |
| `sourceset.py` | build list, call graph (+ configured edge pruning), ISR reachability, Tarjan SCC, macro/enum tables |
| `analysis/engine.py`, `rules.py`, `external.py`, `run.py` | rule registry, inline `// fwqa-ignore: RULE`, triage, cppcheck/clang-tidy import, analysis result cache |
| `fsm/` | `extract` (dispatcher and assignment styles, edge certainty), `validate`, `model`, `diagram` |
| `db/` | `schema.sql`, `store.py` (runs, outcomes, findings, bugs, coverage, risks, metrics, knowledge) |
| `generate/` | `guards` (bug regression guards), `fsm_tests` (invariants + golden), `gates` (quality gates), `history` (fix-commit tripwires) |
| `testing/` | `discover` (pytest AST, sim, host C), `backends` (pytest, hostc, sim, ctest), `runner`, `priority`, `simparse`, `extract_c` |
| `risks/`, `faults/` | the 13 risk scenarios and the fault-injection matrix, evidence probes and assessment |
| `monitor.py` | linker-map budgets (with snapshot fallback) and runtime trace analysis |
| `learn/` | bug taxonomy, hot spots, recurring failures, rule precision, coverage gaps |
| `report/` | self-contained HTML (sortable, filterable, inline SVG), Markdown, JSON |
| `vcs.py` | git info, changed files, fix-commit mining |
| `pipeline.py`, `cli.py` | orchestration and command line |

## Static analysis

Source text is masked (comments, strings, preprocessor blanked, offsets kept) so rules never match inside comments or literals.
Rules receive a `Ctx` (config, source set) and yield `Finding`s carrying severity, confidence, description, root cause, risk impact,
recommendation, file, function and line. Families: memory safety (MEM001-006), concurrency (CONC001-002, ISR001-002, WDT001), timing/loops
(LOOP001, TIME001), arithmetic (ARITH001-003), API misuse (API001), error handling (ERR001), resources (STACK001, RECUR001), dead code (DEAD001),
architecture (DEP001), logic (LOGIC001), plus budget and trace rules from `monitor.py` (MON-*).

* ISR rules use the call graph from every `*_IRQHandler` / `*_Handler`. Edges that cannot be taken in interrupt context are listed in `analysis.isr_prune_edges`.
* Library/ROM blocking APIs (`printf`, vendor delays) are matched by name because they are not in the call graph.
* Suppress a single line with `// fwqa-ignore: RULE[,RULE]`; mark whole findings via `fwqa triage` (stored in `data/triage.json`, used for rule-precision learning).

## State-machine validation

The extractor supports a dispatcher (`switch (state)` -> handler -> `switch (event)`) and assignment/transition-function styles. Each edge has a certainty:
`definite` (inside the handler's `case`), `guarded` (lexically inside a state test) or `any` (call site with no state test). Reachability uses all edges;
soft-lock and dead-end analysis uses only edges the state owns. Events are matched to *producers* (`touchkey = EVENT_X`, `handleEvent(EVENT_X)`), so a state that is
only exited by an event nothing produces is reported.

| code | meaning |
|---|---|
| FSM001 / 002 | state never entered / entered only via an unproducible event |
| FSM003 / 004 / 005 / 006 | no handler or state-owned exit / cannot reach the safe state / no own exit / single exit |
| FSM007 / 008 / 009 / 010 | event handled but never produced / neither produced nor handled / produced but unhandled / handler handles nothing |
| FSM011 / 012 / 013 | enum vs code drift / event not decodable / state-name table mismatch |
| FSM014 / 015 / 016 | blocking guard flag never cleared / only set / exit depends on an unproducible event |

Watchdog-reset loops and soft locks are covered by FSM003-005 for the machine, by `WDT001` for the supervisor, and by the trace rule `MON-RSTSTORM` at runtime.
The transition table of every machine is stored as a golden file; a changed table fails `generated/test_fsm_model.py` until reviewed (`--update-golden`).

## Test execution

* **pytest**: one subprocess per file, in parallel, junit XML, per-file timeout with process-tree kill, per-test retry (passed-after-retry = *flaky*).
* **hostc**: `c_unit/test_*.c` compiled with the detected compiler, `unity_lite.h` (Unity-compatible output). `// extract:` pulls real firmware functions in verbatim.
* **sim**: `qa/sim/run.sh` on Linux with bash + gcc-multilib (+ qemu-user). Elsewhere the newest stored `qa/sim/results/*.txt` per scenario are imported, labelled *imported*, and never fail the gate.
* **ctest**: optional; requires CMake/CTest and a configured CMake build tree with `CTestTestfile.cmake`.
* **Prioritisation**: last failure, recent failures, flaky history, never-run, changed files, cheap model/static tests first, duration.

## Bug lifecycle and self-learning

```
first seen -> open -> (finding disappears) -> fixed -> (finding returns) -> reopened (reopen_count++)
```

* Origins: `finding`, `fsm`, `external`, `test`, `runtime`. Only a *complete* origin can auto-close bugs. A tracked bug is never closed because its severity was re-rated.
* Open bug => strict `xfail` guard in `generated/test_bug_guards.py`. Fixed => the guard XPASSes (a strict failure that says "promote me") and the generator re-emits it as a hard test.
* Failing tests open `test` bugs; bug taxonomy (`learn/taxonomy.py`) classifies them; `learn` ranks hot-spot files, recurring failures, rules with a poor true-positive rate (from triage), and risks/events with no behavioural test.
* Fix commits in git history become tripwires: the lines the fix added must still be present (>= 60 %).

## SQLite schema (`fwqa/db/schema.sql`)

| table | content |
|---|---|
| `Runs` | one row per run: trigger, git commit/branch/dirty, firmware version, status, summary JSON |
| `TestCases` | every test ever discovered: id, backend, kind, suite, covers, generated flag |
| `TestRuns` | outcome per test per run: status, duration, attempts, flaky, message |
| `Failures` | failure occurrences with normalised signature, first/last run, count |
| `Bugs` | lifecycle records (fingerprint, origin, severity, root cause, impact, recommendation, opened/closed run, reopen count) |
| `Findings` | static findings per run (full JSON) |
| `StateMachineIssues`, `FsmSnapshots` | FSM issues per run; transition-table digests for drift detection |
| `CoverageHistory` | risk / fault / FSM-event / line / function coverage per run (+ delta views) |
| `RiskAssessments`, `RuntimeMetrics` | per-run risk status; budgets and trace metrics |
| `ReviewReports`, `Knowledge`, `SchemaInfo` | report paths; key/value learned knowledge; schema version |
| views `v_open_bugs`, `v_flaky_tests` | convenience |

## Fault injection

`faults/catalog.py` lists 17 faults (link drop, weak signal, SIM failure, cloud timeout, broker refusal, corrupt store, RTC failure, sensor disconnect, power-board
failure, brownout, power cut during flash write, reset storm, modem hang, modem FS failure, serial stall, heap/stack exhaustion, flash program error), the
injection mechanism in the simulator, the recovery that must be observed, and whether the simulator can express it (`full | partial | none`). Gaps are reported as
missing coverage with a concrete simulator extension (see `ROADMAP.md`), never silently treated as covered. Full tables: `RISKS_AND_FAULTS.md`.

## Extending

* New rule: add a function with `@rule(...)` in `analysis/rules.py` and a positive + negative fixture in `tests/test_rules.py`.
* New FSM: add a `[[fsm]]` block in `fwqa.toml`.
* New risk: add to `risks/catalog.py` (trigger, level, impact, mitigation, proposed tests, probes); `testsuites/test_catalogue_consistency.py` enforces completeness.
* New backend: subclass `Backend` in `testing/backends.py` and register it in `BACKENDS`.
* Another firmware: copy `fwqa.toml`, change targets/FSMs/thresholds.
