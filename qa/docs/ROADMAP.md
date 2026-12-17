# Roadmap

Ordered by value for the eCook3 product. "Sim" = the host simulator in `../sim`.

## Near term (weeks)

1. **Run the simulator in CI on Linux** (`ci/Dockerfile`), so the 150+ scenarios feed the history instead of being imported. Today 21 scenarios fail in the stored results.
2. **Coverage**: gcov/lcov build of the sim and of `c_unit` on Linux; `data/coverage/lcov.info` is already ingested into `CoverageHistory` (line and function).
3. **Scenario generator**: emit `.inc` files for the proposed fault tests that the catalogue lists but no sim test covers (RISK-xx/Tn), syntax-checked with `zig cc -target x86-linux-gnu`.
4. **More host C unit tests** with `// extract:`: payload JSON builders, power-averaging maths, battery state helpers, store slot arithmetic.
5. **Burn down the findings** the agent reports (watchdog fed from ISR, flash writes from ISR, 1 KB stack locals, unbounded `sprintf`, RTC LSE wait, UI error state) and let the guards promote themselves.

## Simulator extensions that unlock more fault coverage

| gap (see `RISKS_AND_FAULTS.md`) | proposal |
|---|---|
| Flash program/erase error (FLT-17) | a hook `s->flash_fail_next` honoured by the simulated `FLASH_*` functions; tests assert the store marks the slot bad and retries elsewhere |
| Corrupted store word (FLT-06, partial) | helper to flip bits in a chosen slot/aggregate record before boot |
| RTC failure / drift (FLT-07, partial) | a simulated RTC with drift, loss on brownout and LSE start-up failure (also exercises the unbounded LSE wait, LOOP001) |
| Heap / stack exhaustion (FLT-16) | a bounded simulated heap (6 KB) with a high-water mark and fail-after-N allocation; stack watermark via a guard pattern |
| Power-board / I2C failure (FLT-09, partial) | NACK, stuck-bus and short-read injection per transaction |

## Medium term

* **Cortex-M0+ emulation** (Renode or QEMU) for the real binary: timer/ISR interleavings, watchdog behaviour, flash timing. Run the same scenario suite against the ELF.
* **Hardware-in-the-loop** bench adapter: serial CLI + relay for brownout, a power meter for `pwrC` accuracy; traces fed to `fwqa monitor --trace`.
* **Stack and heap measurement** from the real target: paint-and-scan watermark exported over the CLI into the trace format (`t_ms,metric,value,label`).
* **Flash-wear model**: count erase cycles per page from sim runs and project years of life for the ring store.
* **Property-based / fuzz tests** for the payload parser and OTA command parser (libFuzzer or AFL on host builds of the extracted functions).
* **Mutation testing** of `c_unit` (the extractor already allows mutating the extracted copy; `tests/test_extract_c.py` shows the pattern) to measure test strength.
* **Incremental analysis**: cache per-file parse results to make `watch` instant on a large tree.

## Long term

* Fleet feedback loop: field logs (reset counters, reconnect statistics) into `RuntimeMetrics`, re-ranking risks by what actually happens in the field.
* Trend dashboards over `CoverageHistory`, flaky rate and bug age; mail/Slack digest from `latest.md`.
* Pluggable rule packs (MISRA-C subsets, CERT-C) alongside the project-specific rules.
* Optional LLM-assisted triage and test drafting behind the same fingerprint/triage interfaces (suggestions only; humans accept).
