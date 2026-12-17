# qa/: instructions for Claude Code

This folder holds two firmware QA tools and the host simulation they share:

- `fwqa/` (config `fwqa.toml`, docs `docs/ARCHITECTURE.md`, `README.md`): static review, FSM model, pytest/host-C suites, fault and risk catalogue.
- `ecook3qa/` (config `ecook3qa.json`, docs `docs/ECOOK3QA.md`, `docs/ECOOK3QA_ARCHITECTURE.md`): runs the simulation scenarios with
  coverage and a runtime monitor, keeps their history, and writes test gaps for you to implement. The rest of this file is about it.
- `sim/`: the host simulation (real AP sources compiled for the PC against a simulated modem, flash, power boards, keys, battery).

`autotest/` (docs `docs/AUTOTEST.md`) runs both on every AP/IAP change on Sagar's PC; its results are in `data/autotest/`.

Each tool keeps its own data: `data/fwqa.sqlite` and `data/reports/` for fwqa, `data/ecook3qa/` for ecook3qa. Do not mix them.

When asked to "work the QA gaps" (or after changing firmware):

1. `cd qa && python3 -m ecook3qa all` (impacted scenarios) or `--scope full`. Read `data/ecook3qa/reports/latest.md`.
2. Open `generated/ecook3qa/CLAUDE_TASKS.md`. Each item has an ID (`GEN-...`), what to test, where, and a stub in `generated/ecook3qa/stubs/`.
3. For each item you take on:
   - Copy the stub into the matching `qa/sim/tests_*.inc` (stove: `tests_t9.inc`, connectivity: `tests_t10.inc`,
     storage/publishing: `tests_t11.inc`, OTA: `tests_bk.inc`, SMS/stop frames/OTA on battery: `tests_t12.inc`, battery module: `tests_bat.inc`), or a new
     `tests_<topic>.inc` included from `qa/sim/tests.c`.
   - Rename the ID to the suite's convention (e.g. `T9-21`), write a scenario that reproduces the problem with the
     harness API listed at the top of `CLAUDE_TASKS.md`, and register it in the `tests[]` table in `qa/sim/tests.c`.
   - Run it: `python3 -m ecook3qa run --select =T9-21`. A scenario for an open bug should FAIL until the firmware is fixed.
4. Never weaken an existing check to make it pass. If firmware behaviour changed by design, update the check and say why
   in a comment that cites the decision (design-decisions doc or commit).
5. When fixing firmware, run `python3 -m ecook3qa all` before committing; `--fail-on new` is what CI enforces.

Do not edit `data/` (local databases and reports). `bugs_seed.json`, `risks.json` and `ecook3qa.json` are curated: change
them when a decision changes (new risk, bug closed by design, new rule configuration).
