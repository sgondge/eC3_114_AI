# CI/CD strategy

## Stages

| stage | trigger | command | time | blocks merge? |
|---|---|---|---|---|
| pre-commit (optional) | local | `python -m fwqa run --changed --no-sim` | seconds | no |
| PR gate | every PR | `python -m fwqa run --changed --no-sim --trigger pr --fail-on-new HIGH` | < 2 min | yes |
| main gate | push to main / `fw_*` | `python -m fwqa run --trigger ci --external --fail-on-new HIGH` (Linux, includes simulator) | 5-15 min | yes |
| nightly | cron | same, plus `--trace <soak trace>` from a bench run | longer | alerts |
| release | tag | main gate + `--update-baseline` reviewed by a human + budget check on the real `.map` | | yes |

`ci/fwqa.yml` is a ready GitHub Actions template; `ci/Dockerfile` reproduces the Linux toolchain (gcc-multilib, qemu-user, cppcheck, clang-tidy, lcov) for any other CI.

## What fails a build

* a live test fails (pytest, host C, simulator when run) or a strict xfail unexpectedly passes without being promoted;
* a closed bug reappears;
* a new finding or FSM issue at or above `--fail-on-new` (default HIGH);
* a flash/RAM budget regression (`generated/test_quality_gates.py`, headroom must not shrink below the baseline);
* an FSM transition table changed without review (golden file).

Reported but never failing: known bugs (xfail), the adoption baseline, stored simulator results that were not re-run here, MEDIUM and lower findings.

## State that must persist between runs

`data/fwqa.sqlite` is what turns a pile of results into *new / fixed / flaky / reopened*. In CI keep it with `actions/cache` (template) or push it to a
dedicated branch/artifact store. Commit these (they are inputs, reviewed in PRs): `generated/`, `sources.*.lock`, `map_snapshot.*.json`, `fwqa.toml`.
Do not commit `data/`.

CI has no Keil project (`*.uvprojx` is git-ignored): the agent falls back to `sources.<target>.lock`, which it rewrites whenever the project file *is* present, so
commit it after changing the build list. Linker numbers come from `map_snapshot.<target>.json` unless a build step provides the real `.map`.

## Reviewing agent output

1. Open `data/reports/latest.html` (or the `latest.md` step summary): failures and new findings first.
2. For a finding you judge wrong: `python -m fwqa triage <bug-id> false_positive --note "..."` (feeds rule-precision learning) or `// fwqa-ignore: RULE` at the line.
3. For an intended FSM change: review the diff of `generated/golden/fsm_*.json`, then `run --update-golden`.
4. For an accepted refactor of a past fix: `triage --accept-tripwire <sha>`.
5. Adopt a new baseline only deliberately: `run --update-baseline`.

## Branch / release hygiene

* Protect `main` with the *main gate* job.
* Tag releases only from a green nightly; attach `run_NNNN.html/json` to the release.
* The IAP bootloader target is analysed with the same pipeline; its source set is small and any HIGH finding there should block release.
