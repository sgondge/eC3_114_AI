# Auto-test on your PC

`qa/autotest/` reruns the test cycle every time the firmware changes, without you starting it.

## What triggers a cycle

A background watcher checks these folders every 3 seconds:

- `project/AP` (AP)
- `project/IAP` (IAP)
- `utilities` (shared)
- `qa/sim` (simulation)

A file only counts as changed if its content changed: a Keil "save all" or a OneDrive sync that only touches the file is ignored. The watcher waits until edits have been quiet for 10 seconds (at most 2 minutes), then runs:

| Changed | fwqa (Windows, about 40 s) | Simulation (ecook3qa in WSL2, minutes) |
|---|---|---|
| AP | yes | yes: the scenarios that execute the changed functions, plus the regression set |
| IAP | yes | no (the simulation builds the AP only) |
| utilities | yes | yes |
| qa/sim | no | yes |

- **fwqa** covers both targets: static analysis of AP and IAP, the FSM golden tables, generated and pytest suites, and the host C tests (`c_unit/`).
- **The simulation** runs the real AP code against the modelled modem, flash and boards, and adds coverage, a heap and stall monitor, and run-to-run regression tracking.
- **Full runs:** once every 24 hours (on the first change after that) the simulation runs all scenarios.

**Edits during a cycle and changes while the PC is off:**

- If you change something while a cycle is running, another cycle runs after it.
- Changes made while the watcher was not running (PC off, `git pull`, branch switch) are tested when it starts.

## Results

- **Notifications:** one when fwqa finishes and one when the simulation finishes. Clicking either opens the summary.
- **Summary page:** `qa/data/autotest/summary.html` has the result per tool, the new and fixed failures, the changed files, the recent cycles, and links to both full reports:
  - `qa/data/reports/latest.html` (fwqa)
  - `qa/data/ecook3qa/reports/latest.html` (simulation)
- **Other files:** `autotest.log`, `history.jsonl`, and one log per tool and cycle in `runs/`.
- **Test gaps:** after each simulation run they are written to `qa/generated/ecook3qa/CLAUDE_TASKS.md`.

A cycle FAILS when:

- **fwqa:** any test fails, or there is a new HIGH or worse finding. Known bugs run as expected failures.
- **Simulation:** a scenario fails that passed before, there is a new high or critical finding, or a fixed bug fails again.

Scenarios that already failed (open bugs) are listed in the report but do not fail the cycle. The simulation's first run records a baseline.

## Install (once)

1. **Python 3.11+ on Windows.** You already have it for fwqa.
2. **Simulation (optional but recommended).** Install WSL2, then set it up once in a WSL terminal:

   ```
   wsl --install -d Ubuntu-22.04
   cd /mnt/c/Users/sgond/OneDrive/Desktop/eC3_114_AI && bash qa/setup_wsl.sh
   ```

   Without WSL the cycles still run fwqa and report the simulation as skipped. The watcher copies the tree into WSL (`~/.ecook3qa/mirror`, incremental) before each run, because building over the Windows drive is slow. The simulation's history stays in `~/.ecook3qa/data`.
3. **Start the watcher.** In PowerShell, from the repository:

   ```
   powershell -ExecutionPolicy Bypass -File qa\autotest\install_autotest.ps1
   ```

   This adds a shortcut to your Startup folder (no admin rights needed), starts the watcher hidden, and runs a first baseline cycle.

## Everyday use

| | |
|---|---|
| Run a cycle now | double-click `qa\autotest\run_autotest_now.cmd` (if the watcher is running, it runs the cycle for you) |
| Last result, watcher running? | `py qa\autotest\autotest.py --status` |
| Stop the watcher | `py qa\autotest\autotest.py --stop` |
| Remove from start-up | `powershell -ExecutionPolicy Bypass -File qa\autotest\uninstall_autotest.ps1` |

## Settings: `qa/autotest/autotest.json`

| Key | Meaning |
|---|---|
| `watch.dirs` | Folders watched and their category |
| `watch.settle_seconds`, `max_settle_seconds` | How long edits must be quiet before a cycle starts |
| `fwqa.run_on`, `ecook3qa.run_on` | Which categories start each tool |
| `fwqa.args` | Default: `run --changed --no-sim` (tests related to the change, plus failing and new tests) |
| `ecook3qa.scope`, `full_every_hours` | `impacted` per change, plus a full run every N hours |
| `ecook3qa.wsl_distro` | Empty means the default WSL distribution |
| `ecook3qa.extra_args` | For example `["--variant", "bench-serial-off"]` |
| `notify.only_on_problems` | `true` means a notification only when a cycle has problems |

The watcher also works inside Linux or WSL on a Linux clone (`python3 qa/autotest/autotest.py`). It then runs the simulation in place, without mirroring, and sends no notifications.
