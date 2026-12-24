# ecook3qa: test gaps to implement

Generated 2026-12-24 15:43 from run 40. Each item has a compilable stub in `qa/generated/ecook3qa/stubs/`.
For each item: copy the stub into the right `qa/sim/tests_*.inc`, write the scenario so it reproduces the problem, register it in `qa/sim/tests.c`, run `python -m ecook3qa run --select <ID>`, and keep it failing until the firmware is fixed (or passing when it documents correct behaviour). The agent marks the gap implemented once the ID appears in `sim --list`.

Harness API (qa/sim/sim.h, qa/sim/tests.c, tests_t*.inc): new_device(), on_and_connect(), keep_cooking(), keep_on_idle(),
stove_on(), add_sessions(n), sim_run_ms(ms), sim_run_until(cond, ms), sim_post(fw_fn, arg), sim_mains(on), sim_set_pb_error(plate, code),
sim_power_cycle(), modem_inject_downlink(json), modem_mqtt_lost(urc), modem_sms_arrive(pdu), key(EV_..) / offline_device(plates) (T9),
fw_session_count(), fw_state(), fw_conn_state(), fw_plate_power(r), fw_i2c_tx(bus, i), sim_count_pubs(needle, delivered), sim_last_pub(needle),
sim_log_has(text), S-> state (m_net_fault, m_pub_mode, ack_delay_ms, bat_adc, flash_ops_until_powercut, ...).
Checks: CHECKF(cond, what, detail) must hold; FIXEDF(...) for 1.1.4 fixes; DETAIL(fmt, ...) for the detail text.

## fsm-gap (5)

### GEN-FSM-unreachable_state-ERROR: FSM: unreachable-state STATE_ERROR
- Where: project/AP/FSM.c
- Do: STATE_ERROR is never entered: its only entries use events nothing raises (EVENT_READ_ERROR) (dead state; its handling is dead code) -> write a scenario that drives the FSM there and asserts recovery (or confirm the state/event is intentionally dead and remove it).
- Stub: `generated/ecook3qa/stubs/GEN_FSM_unreachable_state_ERROR.inc`

### GEN-FSM-unreachable_state-PAYGO: FSM: unreachable-state STATE_PAYGO
- Where: project/AP/FSM.c
- Do: STATE_PAYGO is never entered by any transition (dead state; its handling is dead code) -> write a scenario that drives the FSM there and asserts recovery (or confirm the state/event is intentionally dead and remove it).
- Stub: `generated/ecook3qa/stubs/GEN_FSM_unreachable_state_PAYGO.inc`

### GEN-FSM-event_key_disabled-KEY_PRESS_9: FSM: event-key-disabled EVENT_KEY_PRESS_9
- Where: project/AP/FSM.c
- Do: EVENT_KEY_PRESS_9 can only come from a touch key that is disabled (KEY12_EN = 0); its handling in STATE_COOKING, STATE_TIMER is unreachable -> write a scenario that drives the FSM there and asserts recovery (or confirm the state/event is intentionally dead and remove it).
- Stub: `generated/ecook3qa/stubs/GEN_FSM_event_key_disabled_KEY_PRESS_9.inc`

### GEN-FSM-event_key_disabled-BOOST_KEY: FSM: event-key-disabled EVENT_BOOST_KEY
- Where: project/AP/FSM.c
- Do: EVENT_BOOST_KEY can only come from a touch key that is disabled (KEY13_EN = 0); its handling in STATE_COOKING is unreachable -> write a scenario that drives the FSM there and asserts recovery (or confirm the state/event is intentionally dead and remove it).
- Stub: `generated/ecook3qa/stubs/GEN_FSM_event_key_disabled_BOOST_KEY.inc`

### GEN-FSM-event_never_raised-READ_ERROR: FSM: event-never-raised EVENT_READ_ERROR
- Where: project/AP/FSM.c
- Do: EVENT_READ_ERROR is handled in STATE_COOKING, STATE_ONOFF but nothing raises it (dead handler / missing source) -> write a scenario that drives the FSM there and asserts recovery (or confirm the state/event is intentionally dead and remove it).
- Stub: `generated/ecook3qa/stubs/GEN_FSM_event_never_raised_READ_ERROR.inc`

## history-gap (10)

### GEN-FIX-runLoadingAnimationNonBlocking: Fix 27fb4238 (fix(ota): re-read short backup chunks and keep the OTA anima) has no test
- Where: git show 27fb4238
- Do: Reproduce the defect fixed by commit 27fb4238 "fix(ota): re-read short backup chunks and keep the OTA animation running" through runLoadingAnimationNonBlocking() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_runLoadingAnimationNonBlocking.inc`

### GEN-FIX-gsmFotaDownload: Fix f7a88b46 (fix(ota): wait for the download to be saved, check its size,) has no test
- Where: git show f7a88b46
- Do: Reproduce the defect fixed by commit f7a88b46 "fix(ota): wait for the download to be saved, check its size, drop fixed waits" through gsmFotaDownload() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_gsmFotaDownload.inc`

### GEN-FIX-main: Fix 09c17dbb (fix(power): read whole-amp currents correctly) has no test
- Where: git show 09c17dbb
- Do: Reproduce the defect fixed by commit 09c17dbb "fix(power): read whole-amp currents correctly" through main() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_main.inc`

### GEN-FIX-main: Fix 91ddd77a (fix(ota): make pu all-or-nothing, strict integers and keepAl) has no test
- Where: git show 91ddd77a
- Do: Reproduce the defect fixed by commit 91ddd77a "fix(ota): make pu all-or-nothing, strict integers and keepAlive 10..1200" through main() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_main.inc`

### GEN-FIX-DeepSleepMode_Configuration: Fix bfd32f19 (fix(conn): make the "once" strategy one completed upload per) has no test
- Where: git show bfd32f19
- Do: Reproduce the defect fixed by commit bfd32f19 "fix(conn): make the "once" strategy one completed upload per UTC day" through DeepSleepMode_Configuration() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_DeepSleepMode_Configuration.inc`

### GEN-FIX-auxKindName: Fix fa176272 (fix(mqtt): confirm each publish by its own +CMQTTPUB and add) has no test
- Where: git show fa176272
- Do: Reproduce the defect fixed by commit fa176272 "fix(mqtt): confirm each publish by its own +CMQTTPUB and add message id" through auxKindName() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_auxKindName.inc`

### GEN-FIX-freeErr: Fix fa176272 (fix(mqtt): confirm each publish by its own +CMQTTPUB and add) has no test
- Where: git show fa176272
- Do: Reproduce the defect fixed by commit fa176272 "fix(mqtt): confirm each publish by its own +CMQTTPUB and add message id" through freeErr() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_freeErr.inc`

### GEN-FIX-sendRetryDetails: Fix fa176272 (fix(mqtt): confirm each publish by its own +CMQTTPUB and add) has no test
- Where: git show fa176272
- Do: Reproduce the defect fixed by commit fa176272 "fix(mqtt): confirm each publish by its own +CMQTTPUB and add message id" through sendRetryDetails() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_sendRetryDetails.inc`

### GEN-FIX-updatePayload: Fix fa176272 (fix(mqtt): confirm each publish by its own +CMQTTPUB and add) has no test
- Where: git show fa176272
- Do: Reproduce the defect fixed by commit fa176272 "fix(mqtt): confirm each publish by its own +CMQTTPUB and add message id" through updatePayload() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_updatePayload.inc`

### GEN-FIX-main: Fix fa176272 (fix(mqtt): confirm each publish by its own +CMQTTPUB and add) has no test
- Where: git show fa176272
- Do: Reproduce the defect fixed by commit fa176272 "fix(mqtt): confirm each publish by its own +CMQTTPUB and add message id" through main() and assert the fixed behaviour.
- Stub: `generated/ecook3qa/stubs/GEN_FIX_main.inc`

## risk-gap (3)

### GEN-RISK-RK-02: Risk RK-02 Infinite retry loops
- Where: qa/risks.json
- Do: Trigger: Broker refuses, TLS fails, publish ERROR loop, attach failure loop. Mitigation expected: Exponential back-off on every retry path; give up until next stove ON after N authorisation failures. Add a fault-injection scenario for the trigger.
- Stub: `generated/ecook3qa/stubs/GEN_RISK_RK_02.inc`

### GEN-RISK-RK-06: Risk RK-06 RTC drift / missing time
- Where: qa/risks.json
- Do: Trigger: No CLBS time at boot, LSE crystal failure, epoch jumps between days. Mitigation expected: Convert early records when the epoch arrives; bounded LSE wait with fallback to LSI. Add a fault-injection scenario for the trigger.
- Stub: `generated/ecook3qa/stubs/GEN_RISK_RK_06.inc`

### GEN-RISK-RK-14: Risk RK-14 Unattended heating
- Where: qa/risks.json
- Do: Trigger: Stop frame not acted on by the power board (plate id), main loop hang with watchdog fed in ISR, 2 h shut-off not running. Mitigation expected: Consistent stop frames; heartbeat-gated watchdog; shut-off independent of the main loop. Add a fault-injection scenario for the trigger.
- Stub: `generated/ecook3qa/stubs/GEN_RISK_RK_14.inc`
