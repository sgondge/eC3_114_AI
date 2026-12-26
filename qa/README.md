# fwqa — autonomous firmware testing and review agent (eCook3)

`fwqa` reads the firmware (it never modifies it), reviews it, extracts and validates its state machines, generates and runs tests,
keeps a history in SQLite, learns from bugs, and writes an HTML + Markdown + JSON report after every run.

```
cd qa
python -m fwqa doctor          # what can run on this machine
python -m fwqa run             # the whole cycle (exit code 1 = gate failed)
python -m fwqa watch           # re-run on every source change
```

Needs Python >= 3.11 and `pytest`. Everything else is optional and auto-detected: a host C compiler (gcc / clang / `zig cc`; `pip install ziglang`
into `qa/.tools` works), CMake/CTest, cppcheck, clang-tidy, lcov, and Linux + gcc-multilib (+ qemu-user) for the host simulator in `sim/`.
To install CMake (which includes CTest) locally for QA, run `python -m pip install --target .tools cmake` from this directory.
The CTest backend also needs a configured CMake build tree containing `CTestTestfile.cmake`; no such build tree is currently configured.

## What a run does

| step | what | where |
|---|---|---|
| 1 analyse | ~25 static rules over the exact build list (Keil project, or `sources.<target>.lock` when the project file is absent), optional cppcheck / clang-tidy | `fwqa/analysis` |
| 2 state machines | extract UI, connection and payload FSMs, validate them (16 checks), draw Mermaid/DOT/SVG, detect drift against a reviewed golden table | `fwqa/fsm` |
| 3 record | findings, FSM issues, linker-map budgets into SQLite; bugs opened / reopened / auto-fixed by fingerprint | `fwqa/db` |
| 4 generate | one regression guard per open bug, FSM invariants, quality gates, git fix-commit tripwires | `fwqa/generate` -> `generated/` |
| 5 test | pytest suites (parallel, retry, flaky detection), host C unit tests, the Linux simulator (or its stored results elsewhere) | `fwqa/testing` |
| 6 assess | the 13 firmware risks, fault-injection coverage, runtime-trace analysis | `fwqa/risks`, `fwqa/faults`, `fwqa/monitor.py` |
| 7 learn | classify bugs, hot spots, recurring failures, rule precision, coverage gaps | `fwqa/learn` |
| 8 report | `data/reports/run_NNNN.{html,md,json}` plus `latest.*` | `fwqa/report` |

## Commands

| command | purpose |
|---|---|
| `run [--changed] [-k REGEX] [--backend pytest\|hostc\|sim\|ctest] [--kind K] [--external] [--no-sim] [--trace FILE] [--fail-on-new SEV]` | full cycle |
| `analyze [--rule ID] [--min-severity S] [--json] [--fail]` | static analysis only |
| `fsm [--out DIR]` | state-machine extraction, validation and diagrams |
| `discover` | list every test the agent can see |
| `generate` | regenerate `generated/` |
| `report` | re-render a stored run |
| `history [-n N] [--bugs STATUS]` | runs, open bugs, flaky tests |
| `triage <bug-id> false_positive\|accepted\|open --note ...` | teach the agent a human decision; `--accept-tripwire <sha>` accepts a refactor |
| `risks [--markdown]` | the 13 risk scenarios and the fault matrix |
| `monitor [--trace trace.csv]` | linker-map budgets; leak / fragmentation / stack / starvation / watchdog analysis of a trace |
| `learn` | what the agent has learned |

`--update-golden` accepts the current FSM transition tables, `--update-baseline` accepts the current findings as the gate baseline.

## Layout

```
qa/
  fwqa.toml            all project specifics (targets, FSMs, thresholds, tool paths); the package itself is firmware agnostic
  fwqa/                the agent (see docs/ARCHITECTURE.md)
  testsuites/          hand-written pytest suites (examples: FSM properties, catalogue consistency)
  c_unit/              Unity-style host C tests that run REAL firmware functions (extracted verbatim, no HT32 headers needed)
  tests/               self-tests of the agent: rule fixtures, FSM fixture, store, monitor, extractor, end-to-end lifecycle
  generated/           auto-generated tests and baselines (committed, reviewed like code; never edit by hand)
  data/                history DB, reports, caches (git-ignored)
  docs/                architecture, CI/CD, roadmap, generated risk catalogue
  ci/                  GitHub Actions template and Dockerfile for the Linux toolchain
```

## Writing tests

* **pytest** in `testsuites/`: mark with `@pytest.mark.covers("RISK-08", "fsm:ui", "src:project/AP/FSM.c")` and `@pytest.mark.kind("functional|negative|stress|regression|fault|model|static|unit")`.
  Use `from fwqa import testkit` for `testkit.fsm("ui")`, `testkit.analysis()`, `testkit.fingerprints()`.
* **C** in `c_unit/test_*.c`: `#include "unity_lite.h"` (or real Unity) and put directives at the top:
  `// covers: RISK-04`, `// kind: unit`, `// extract: project/AP/ota_backup.c crc16, xtea` (copies those functions verbatim into
  `extracted_ota_backup.h`), `// links: ../project/AP/foo.c` (compile and link a whole file), `// defines: FOO=1`.
* **Simulator** scenarios (`sim/tests_*.inc`) are discovered automatically; `risks --markdown` lists which faults still need a scenario.

A bug found by any route becomes a regression test automatically: an open bug gets a strict `xfail` guard; when the fix lands the guard
XPASSes, the run flags it, and the generator promotes it to an ordinary test.

## Gate policy

A run fails when a live test fails, a closed bug reappears, or a *new* finding / FSM issue at HIGH or above appears (the first run only records a baseline).
Known bugs (xfail), imported simulator results and the baseline never fail the gate; they are reported.

See `docs/ARCHITECTURE.md`, `docs/CI_CD.md`, `docs/ROADMAP.md`, `docs/RISKS_AND_FAULTS.md`.

## ecook3qa (simulation-scenario agent, same folder)

`qa/` also holds `ecook3qa/`, a second agent built around the host simulation in `sim/`: it builds the simulation with
gcov and a runtime monitor, runs every scenario in its own process, keeps a run/bug/coverage history, detects changed
functions and the scenarios that execute them, and writes test gaps with compilable stubs for Claude Code.

| | fwqa | ecook3qa |
|---|---|---|
| Config | `fwqa.toml` | `ecook3qa.json`, `bugs_seed.json`, `risks.json`, `regression_set.json` |
| Data and reports | `data/fwqa.sqlite`, `data/reports/` | `data/ecook3qa/` |
| Tests | `testsuites/`, `generated/`, `tests/`, `c_unit/` | `sim/tests_*.inc`, `tests/ecook3qa/` |
| Gaps for Claude Code | | `generated/ecook3qa/CLAUDE_TASKS.md` |
| CI template | `ci/fwqa.yml` | `ci/ecook3qa.yml` |
| Runs on | any OS (simulator on Linux) | Linux / WSL2 (`bash setup_wsl.sh`) |

```
python3 -m ecook3qa all --scope full    # first run (about 13 min under qemu)
python3 -m ecook3qa all                 # impacted scenarios + regression set
```

Details: `docs/ECOOK3QA.md`, design: `docs/ECOOK3QA_ARCHITECTURE.md`, instructions for Claude Code: `CLAUDE.md`.

## Auto-test on file change

`autotest/` runs both tools whenever `project/AP`, `project/IAP`, `utilities` or `sim/` change, with a Windows notification
and a summary page (`data/autotest/summary.html`). Install once with
`powershell -ExecutionPolicy Bypass -File qa\autotest\install_autotest.ps1`; details in `docs/AUTOTEST.md`.
