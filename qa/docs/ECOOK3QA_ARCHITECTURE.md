# eCook3 firmware QA agent: architecture

Version 2026-12-16. Code: `qa/ecook3qa/` (Python 3.10+, standard library only; pytest for its own tests). Harness: `qa/sim/`, shared with fwqa (`qa/fwqa/`).

## 1. System architecture

The agent does not re-implement the firmware. The host simulation in `qa/sim/` compiles the real AP sources (`project/AP`,
`utilities/UART0.c`) with gcc for 32-bit Linux and links them against a model of the hardware: flash mapped at address 0,
the A7682E modem with an MQTT broker and SMS store, both power boards over I2C, touch keys, the battery ADC and mains.
Scenarios are C functions (`qa/sim/tests*.inc`) that drive the firmware and assert on what it does. The agent builds that
harness with coverage and monitoring, runs the scenarios, analyses the source, and keeps the history.

```mermaid
flowchart LR
  subgraph repo[eC3_114_AI repository]
    FW[project/AP + utilities<br/>firmware sources]
    SIM[qa/sim/<br/>hardware model + scenarios]
    CFG[qa/ecook3qa.json<br/>bugs_seed.json, risks.json]
  end
  subgraph agent[ecook3qa]
    IMP[impact.py<br/>git diff -> functions -> tests]
    ST[static_engine.py + rules.py<br/>gcc, cppcheck, clang-tidy, firmware rules]
    FSM[fsm.py<br/>state map, issues, diagrams]
    BLD[sim.py<br/>cached instrumented build, variants]
    RUN[runner.py<br/>prioritise, parallel, retry, isolate]
    COV[coverage.py<br/>per-scenario gcov]
    MON[monitor.py<br/>heap, stalls, stack, Keil]
    REG[regression.py<br/>diff, bugs, regression set]
    RSK[risks.py]
    GAP[gaps.py<br/>stubs + CLAUDE_TASKS.md]
    REP[report.py<br/>md, html, json]
    DB[(qa.sqlite)]
  end
  FW --> ST & FSM & IMP & BLD
  SIM --> BLD --> RUN --> COV & MON
  IMP --> RUN
  ST & FSM & RUN & COV & MON --> DB
  DB --> REG --> RSK --> GAP --> REP
  GAP -->|gaps| CC[Claude Code<br/>writes scenarios]
  CC --> SIM
```

One run (`python -m ecook3qa all`):

1. **Change impact**: diff against a copy of the sources as they were at the last full or impacted run
   (`data/ecook3qa/baseline/<variant>`), so uncommitted work that was already tested is not counted again; with no copy yet, or
   with `--since <commit>`, against git. Hunks are mapped to functions.
2. **Static analysis and FSM validation** of the current tree.
3. **Build** the simulation for the selected variant (cached by source hash) with `--coverage -fstack-usage` and the
   runtime monitor linked in.
4. **Select and order** scenarios: full, or impacted (scenarios that execute a changed function) + the regression set +
   new scenarios. Headers changes or a missing coverage map fall back to full.
5. **Run** each scenario in its own process, in parallel, with timeout and retry.
6. **Coverage** per scenario (gcov JSON) refreshes the function-to-scenario map.
7. **Runtime monitor** figures and findings.
8. **Regression**: diff with the previous run, bug lifecycle, regression set.
9. **Risk register** evaluation, **gap generation**, **reports**.

## 2. Folder structure

```
qa/                      (shared with fwqa: fwqa/, fwqa.toml, testsuites/, c_unit/, docs/ARCHITECTURE.md ...)
  ecook3qa.json          paths, priorities, FSM model, static flags, monitor limits, build variants
  bugs_seed.json         known bugs with linked scenarios and rules (imported once)
  risks.json             firmware risk register (trigger, level, impact, mitigation, tests, bugs, rules)
  regression_set.json    scenarios pinned into every run (written by the agent)
  setup_wsl.sh           one-time WSL2 setup
  CLAUDE.md              instructions for Claude Code (both tools)
  docs/ECOOK3QA.md, docs/ECOOK3QA_ARCHITECTURE.md
  ci/ecook3qa.yml        GitHub Actions workflow (copy to .github/workflows/ to enable)
  ecook3qa/
    cli.py               commands: all, run, static, fsm, impact, list, bugs, history, watch
    pipeline.py          one run end to end; CI exit policy
    config.py, db.py     configuration; SQLite schema and access
    csrc.py              comment/string stripping, function finder, enum reader
    sim.py               build (variants, cache, instrumentation), discovery, execution, output parser
    runner.py            prioritisation, parallel execution, retry/flaky, failure isolation
    coverage.py          per-scenario gcov -> function map, per-file coverage
    static_engine.py     cppcheck / gcc / clang-tidy wrappers, Finding model
    rules.py             eCook3 firmware rules + call graph (ISR context)
    fsm.py               state machine extraction, validation, Mermaid / DOT / matrix
    impact.py            git info, changed functions, impacted scenarios, fix commits without tests
    monitor.py           runtime findings, stack frames, Keil .map/.htm parsing
    regression.py        run diff, bug lifecycle, regression set, failure classification
    risks.py             risk evaluation
    gaps.py              test generation: stubs and CLAUDE_TASKS.md
    report.py            Markdown / HTML / JSON
  tests/ecook3qa/        agent unit tests (test_agent.py); every scenario as pytest (test_firmware_sim.py, -m sim)
  generated/ecook3qa/    CLAUDE_TASKS.md, gaps.json, stubs/*.inc
  data/ecook3qa/         qa.sqlite, build/<variant>, runs/run-NNNNN (outputs, gcov), reports/, baseline/ (gitignored)
  sim/
    build.sh, run.sh     build options SIM_OBJDIR, SIM_FW_CFLAGS, SIM_LDFLAGS, SIM_MONITOR
    sim_mon.c            heap (--wrap malloc), main-loop stall, per-scenario monitor line
    tests.c              --list, =ID exact selection, monitor hooks
    tests_t12.inc        touch-key config, stop frames, SMS, OTA on battery
```

## 3. Implementation notes

- **No C parser dependency.** `csrc.py` blanks comments and strings (keeping offsets) and finds top-level functions by
  brace matching. That copes with Keil extensions and vendor headers that a full parser would choke on, and is enough
  for the firmware's plain C99. Rules work on the stripped text, so commented-out code never triggers them.
- **Finding identity.** A fingerprint of rule + file + function + normalised source line (digits replaced) survives line
  shifts, so a finding stays "existing" until its code changes or disappears ("resolved").
- **Firmware context.** Scenario IDs in the table can differ from the IDs scenarios print (`T5-01` prints `T5-01/02`),
  so each scenario runs alone and every block in its output belongs to it.
- **Statics and resets.** The simulation restores every static in the binary on a firmware reset, so monitor counters
  and test values that must survive live in the shared state block (`S->mon_*`, `S->t_scratch`).
- **Variants.** `ecook3qa.json` `variants` copy the tree and apply literal patches before building, e.g.
  `bench-serial-off` disables the bench-only serial write that otherwise masks 16 checks. A patch whose text is gone
  is skipped with a warning.

## 4. Test runner

Discovery: `ecook3_sim --list`. Execution: `ecook3_sim =<ID>` per process, `GCOV_PREFIX` per scenario. Parallelism:
one worker per CPU (configurable). Order: failed last time → impacted by the change → P1 → P2 → P3, longest first inside a
tier (better packing). Retry: one by default; a scenario that fails and then passes is reported **flaky** (the simulation
is deterministic, so flakiness itself is a finding: usually a timing dependency). Timeout: 900 s per scenario. A process
that ends without its summary line is a **crash** (hard fault, abort, signal) and is recorded with the tail of its output.
Executor: native when page 0 can be mapped, otherwise `qemu-i386 -B 0x100000000` (slower, works everywhere).

## 5. Static analysis engine

| Tool | Scope | Severity mapping |
|---|---|---|
| gcc `-Wall -Wextra -Wformat=2 -Warray-bounds=2 ...` at `-O2` | all AP `.c` + `UART0.c` | array bounds, string overflow, uninitialised → high; format, maybe-uninitialised → medium; switch, fall-through → low |
| cppcheck (warning, style, performance, portability) | same | out of bounds, null, leaks, uninitialised → high; warning → medium; style → low |
| clang-tidy (`clang-analyzer-core.*`, malloc, dead stores, selected bugprone/cert) | same | null dereference, malloc → high; others → medium |
| Firmware rules (`rules.py`) | same | per rule, below |

| Rule | Finds | Severity |
|---|---|---|
| FW-WDT-ISR | `WDT_Restart()` reachable from an IRQ handler without a main-loop heartbeat | critical |
| FW-HARDCODED-SERIAL | `Emulated_EEPROM_Write_Serial_ID(<literal>)` outside the CLI | critical |
| FW-WAIT-NO-TIMEOUT | `while` on a hardware flag / register / `while(1)` outside `main` with no bound, break or counter | high |
| FW-TX-ID-MISMATCH | power-board frame id byte differing from the other paths for the same stove type / bus | high |
| FW-NEGATED-OR | `!a_changed \|\| !b_changed` (De Morgan slip) | medium |
| FW-RX-WRITE | assignment into an `*Rx*` buffer outside receive code | medium |
| FW-FLASH-UNCHECKED | `FLASH_ErasePage/ProgramWordData` result ignored | medium |
| FW-ISR-NONVOLATILE | global written in ISR context, used in the main loop, not volatile | medium |
| FW-STATE-BYPASS | `currentState =` outside `enterState()` | medium |
| FW-UNSAFE-STRING / FW-ATOI | unbounded `sprintf/strcpy/strcat`; `atoi` on input | medium / low |
| FW-TX-STALE-CRC | frame power byte changed without recomputing the CRC | low |
| FW-TICK-MODULO | periodic work keyed on `bftm0_ct % N == 0` | low |

Adding a rule: a function `(cfg, sources, graph) -> [Finding]` in `rules.py`, appended to `RULES`, with a bad and a good
fixture in `tests/ecook3qa/ecook3qa_fixtures.py` and an assertion in `tests/ecook3qa/test_agent.py`.

## 6. Regression framework and self-learning loop

```mermaid
flowchart TD
  F[failure in a run] --> L{linked bug?}
  L -- no --> A[AUTO bug: classified by group + text<br/>severity from priority]
  L -- open --> U[update last seen]
  L -- fixed --> R[REOPEN as regression]
  A & U & R --> S[pin scenario in regression_set.json]
  P[all linked tests pass<br/>and no linked rule fires] --> C[close bug]
  N[new critical/high finding, FSM issue,<br/>untested changed function, fix commit without test,<br/>uncovered risk, uncovered critical function] --> G[gap + compilable stub]
  G --> T[CLAUDE_TASKS.md] --> W[Claude Code writes the scenario] --> X[ID appears in --list: gap closed]
```

Classification uses the scenario group (SMS, BAT, STP/CFG/T9, T3/BK, T10/T6/T7, T2/WR, T1/MID/T8, KI, T5) and keywords in
the failing check (crash, memory, timing first). Git history feeds in two ways: change impact for the current diff, and
`fix(...)`/`fix:` commits whose changed functions no scenario executes become history gaps.

"Automatically add new tests" is split on purpose: the agent adds the regression *pinning*, the bug record and a
compilable stub with the context; the scenario *body* is written by Claude Code against the harness API, because a
mechanically generated body would assert nothing meaningful about a stove.

## 7. SQLite schema

| Table | Key columns |
|---|---|
| `test_runs` | id, started, finished, trigger (manual/watch/ci), scope (full/impacted/selected), git_commit, git_branch, git_dirty, tree_hash, executor, variant, scenarios, passed, failed, checks_passed, checks_failed, line_cov, func_cov |
| `test_cases` | id, title, grp, priority, source (sim/pytest/generated), first_seen_run, last_seen_run, active |
| `test_results` | (run_id, test_id), status (pass/fail/flaky/timeout/error), checks_passed, checks_failed, known, duration_s, attempts, output_path |
| `failures` | id, run_id, test_id, kind (FAIL/CHANGED/TIMEOUT/CRASH), check_text, detail, fingerprint, bug_id |
| `bugs` | id, title, severity, status (open/fixed/needs-bench/wontfix), category, root_cause, fix_direction, source (seed/auto), linked_tests, linked_rules, first_seen_run, last_seen_run, fixed_run |
| `coverage_history` | (run_id, file), lines_total, lines_hit, funcs_total, funcs_hit |
| `function_coverage` | (file, function, test_id), run_id: which scenarios execute which function |
| `static_findings` | fingerprint (unique), rule, tool, severity, category, file, function, line, message, root_cause, risk, fix, first_seen_run, last_seen_run, status (open/resolved/suppressed) |
| `state_machine_issues` | run_id, kind, state, event, severity, message |
| `runtime_metrics` | (run_id, test_id), heap_peak, heap_live, allocs, frees, max_stall_ms, resets, hardfaults |
| `generated_tests` | kind (static/fsm/change/history/risk/coverage-gap), target, path, status (proposed/implemented), text |
| `code_reviews` | run_id, git_from, git_to, files, functions, untested, summary |
| `risks` | (run_id, risk_id), level, status (mitigated/open/not covered/not run), detail |

## 8. Report generator

After every run: `data/ecook3qa/reports/run-NNNNN/report.{md,html,json}` and `latest.*`. Contents: summary (scenarios, checks,
new failures, fixed, flaky, coverage and delta, findings by severity with new counts, open bugs, risks, gaps); failing
scenarios with first failing check, detail and bug; open bugs; findings with root cause, risk and fix; state machine
issues, diagram and state × event matrix; runtime monitor; coverage by file; change impact; risk register; generated gaps.
The Markdown version is what CI writes into the job summary.

## 9. State machine validator

Model from `ecook3qa.json` `fsm`: the `State`/`Event` enums in `FSM.h`; `handleEvent()` dispatch to one handler per state;
each handler's `case EVENT_...:` labels (fall-through grouped) and the `enterState(X)` calls under them, directly or via
helpers (call depth 3); `enterState()` called from anywhere else is an any-state exit (shut-off, mains loss). Events are
raisable if a touch key produces them (tkey N → event N, only when `KEYn_EN = 1`) or any code outside the input map uses
them. Checks: unreachable state (including states whose only entries use events nothing raises), state without a handler,
dead end (critical when no any-state exit either), no user path to ON/OFF (child-lock states excluded), event never raised,
event from a disabled key, event never handled, previousState chains. Output: issues, Mermaid, DOT, matrix.

## 10. Example test cases

A generated stub (`generated/ecook3qa/stubs/GEN_FSM_event_key_disabled_KEY_PRESS_9.inc`):

```c
/* Generated by ecook3qa - implement, then register in qa/sim/tests.c: {"GEN-FSM-...", gen_...},
 * TODO: EVENT_KEY_PRESS_9 can only come from a touch key that is disabled (KEY12_EN = 0) ... */
static void gen_gen_fsm_event_key_disabled_key_press_9(void) {
    begin("GEN-FSM-event-key-disabled-KEY_PRESS_9", "FSM: event-key-disabled EVENT_KEY_PRESS_9");
    new_device(); on_and_connect(); sim_run_ms(8000);
    CHECKF(0, "scenario not implemented yet", "");
}
```

Implemented scenarios of each kind are in `qa/sim/tests_t12.inc`: configuration (`CFG-01` reads the real `KEYn_EN`),
stop-frame safety (`STP-01/02`), communication fault handling (`SMS-01..09`), power (`PWR-01/02`; the battery module itself in `tests_bat.inc` BAT-01..06). Fault injection already
available in the harness: network faults (`S->m_net_fault`: no SIM, not registered, denied, no signal, NETOPEN), MQTT
session loss with/without URC, PUBACK lost/late/failed, power cuts at the Nth flash operation, mains loss, power-board
errors, modem silent, broker refusal, missing network time, battery ADC levels, SMS content and storage.

## 11. CI/CD integration

`qa/ci/ecook3qa.yml` on GitHub Actions (ubuntu-22.04). It sits beside fwqa's `qa/ci/fwqa.yml`; GitHub runs a workflow
only from `.github/workflows/`, so copy it there to turn it on.

| Trigger | Scope | Gate |
|---|---|---|
| push to `fw_1.1.4` / `main` touching firmware or qa (including qa/sim) | impacted + regression set | `--fail-on new` |
| pull request | impacted + regression set | `--fail-on new` (blocks the merge) |
| nightly 01:47 IST | full | report only if nothing new |
| manual dispatch | full or impacted | as chosen |

The database and the last tested source snapshot persist between CI runs through the Actions cache (newest per branch, falling back to `fw_1.1.4`).
Reports, gaps and the regression set are uploaded as artifacts, and the Markdown report goes into the job summary.
Locally, `watch` mode gives the same loop on every save in WSL2. A Keil build stays on the Windows side; its `.map`/`.htm`
are read by local runs when present (they are gitignored, so CI does not see them).

Recommended branch protection on `fw_1.1.4`: require the "eCook3 firmware QA" check.

## 12. Roadmap

1. **ARM-accurate figures in CI**: build the AP with `arm-none-eabi-gcc` (or Keil in a Windows runner) to get the real
   image size, `-fstack-usage` ARM frames and a call-graph stack bound; compare against the 16 KB RAM budget.
2. **Hardware in the loop**: a bench stove with a USB relay (mains), a programmable supply (battery), e-Link32 for flash
   readback and the debug USART; the agent drives the bench scenarios (B-* in the test-case document) the same way.
3. **Watchdog model**: model the HT32 WDT in the simulation so a main-loop hang becomes a test (after the ISR feed is fixed).
4. **Timing model**: per-call cycle budgets from the ARM build to turn main-loop stalls into CPU-load estimates.
5. **Property-based fuzzing**: random command / SMS / modem-response sequences with invariants (no data loss, stove can
   always be switched off, no write onto non-erased flash), shrinking failing sequences into new scenarios.
6. **MISRA-C subset** via cppcheck's MISRA addon once the rule set is agreed.
7. **Mutation testing** on `EEPROM.c` and `Payload.c` to measure how well the scenarios catch real defects.
8. **Fleet telemetry loop**: import dashboard colour counts and field crash/reset reasons; map them to risks and scenarios.
9. **Optional AI-written scenario bodies** behind a review gate (API key, generated tests land as a pull request).
