# ecook3qa: eCook3 firmware QA agent

Lives in `qa/` next to `fwqa` (see `../README.md`); the two share `qa/sim/` but keep separate data and reports.

Reviews the firmware, runs it, remembers the results and tells you what broke, what got fixed and what is still untested.
It drives the host simulation in `qa/sim/`, which compiles the real AP sources (`project/AP`, `utilities/UART0.c`) for the PC
and runs them against a simulated A7682E modem, MQTT broker, flash, power boards, touch keys, battery and SMS store.

## Quick start (WSL2)

```
git clone https://github.com/sgondge/eC3_114_AI.git ~/eC3_114_AI && cd ~/eC3_114_AI && git checkout fw_1.1.4
bash qa/setup_wsl.sh
cd qa
python3 -m ecook3qa all --scope full      # first run: builds the coverage map and the history
python3 -m ecook3qa all                   # later: impacted scenarios + regression set only
```

Open `qa/data/ecook3qa/reports/latest.html`. Test gaps for Claude Code: `qa/generated/ecook3qa/CLAUDE_TASKS.md`.

## Commands

| Command | What it does |
|---|---|
| `all [--scope full\|impacted] [--select ID ...] [--variant V]` | Static analysis, FSM validation, scenarios, coverage, runtime monitor, regression and bug sync, risk register, test-gap generation, reports |
| `run ...` | The same without static analysis and FSM |
| `static [--tools rules,gcc,cppcheck,clang-tidy] [--min-severity high]` | Static analysis only |
| `fsm` | Extract and validate the state machine; writes `data/ecook3qa/reports/fsm.mmd` and `fsm.dot` |
| `impact [--since REF]` | Changed functions since the last run and the scenarios that execute them |
| `list` | Scenario IDs |
| `bugs [--status open]` | Bug database |
| `history` | Recent runs |
| `watch` | Re-run (impacted) on every change, full run every 24 h |

Selectors: `T9` (prefix), `=T9-01` (exact). Exit codes for CI: `--fail-on new` (default: new scenario failures, new
critical/high findings, reopened bugs), `any`, `none`.

## What it checks

- **Static**: gcc strict warnings, cppcheck, clang-tidy (analyzer subset), and firmware rules in `ecook3qa/rules.py`
  (watchdog fed from an ISR, waits without timeout, `!a || !b` flag logic, writes into receive buffers, plate-id byte
  mismatches, stale I2C CRCs, hard-coded serial, unchecked flash results, ISR-shared non-volatile globals, direct state
  writes, unsafe string calls, tick-modulo timing). Each finding: severity, file, function, line, root cause, risk, fix.
- **State machine**: states, events, transitions and any-state exits from `FSM.c`/`FSM.h`; unreachable states, states
  without a handler, dead ends, no ON/OFF path, events never raised (including keys disabled in `ht32_touchkey_conf.h`).
- **Scenarios**: every `sim` scenario in its own process (failure isolation), in parallel, prioritised (last failing,
  then impacted by the change, then P1-P3), with a timeout and one retry (pass-on-retry = flaky).
- **Coverage**: per-scenario gcov; drives change impact and the coverage history.
- **Runtime**: firmware heap peak and leaks, longest main-loop stall, resets and hard faults per scenario; stack frames
  (host estimate); Keil RAM/flash and worst-case stack when a local Keil build exists.
- **Regression**: run-to-run diff (new / fixed / still failing / flaky), bug lifecycle (auto bugs for unexplained
  failures, regressions reopen fixed bugs), a permanent regression set (`regression_set.json`) that every partial run includes.
- **Risks**: `risks.json` (14 firmware risks with trigger, impact, mitigation, tests) evaluated each run.

## Files

| Path | |
|---|---|
| `ecook3qa.json` | Paths, priorities, FSM model, static tool flags, monitor limits, build variants |
| `bugs_seed.json` | Known bugs and their linked scenarios / rules (imported once into the DB) |
| `risks.json` | Firmware risk register |
| `regression_set.json` | Scenarios pinned into every run (written by the agent; commit it) |
| `generated/ecook3qa/` | `CLAUDE_TASKS.md`, `gaps.json`, `stubs/*.inc` (commit them) |
| `data/ecook3qa/` | `qa.sqlite`, builds, run outputs, reports (local; gitignored; CI keeps the DB in the Actions cache) |

| `sim/` | Host simulation and scenarios (`tests_*.inc`), shared with fwqa |
| `tests/ecook3qa/` | Agent unit tests; `pytest -m sim tests/ecook3qa` runs every scenario as a pytest test |
| `ci/ecook3qa.yml` | GitHub Actions workflow (copy to `.github/workflows/` to enable) |

See `ECOOK3QA_ARCHITECTURE.md` for the design, the database schema, CI and the roadmap.
