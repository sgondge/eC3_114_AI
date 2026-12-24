# ecook3qa: test gaps to implement

Generated 2026-12-24 14:10 from run 37. Each item has a compilable stub in `qa/generated/ecook3qa/stubs/`.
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

## change-gap (1)

### GEN-CH-cook_count_sync: Changed function cook_count_sync() is executed by no scenario
- Where: project/AP/EEPROM.c, function cook_count_sync()
- Do: Write a scenario that executes cook_count_sync() (project/AP/EEPROM.c) and checks its observable effect.
- Stub: `generated/ecook3qa/stubs/GEN_CH_cook_count_sync.inc`

## history-gap (9)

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

## coverage-gap (15)

### GEN-COV-EEPROM_Write_Cook: EEPROM_Write_Cook() never executed by any scenario
- Where: project/AP/EEPROM.c:EEPROM_Write_Cook
- Do: Add a scenario that reaches EEPROM_Write_Cook() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_EEPROM_Write_Cook.inc`

### GEN-COV-Emulated_EEPROM_Overwrite_Last_Cook_Sess: Emulated_EEPROM_Overwrite_Last_Cook_Session() never executed by any scenario
- Where: project/AP/EEPROM.c:Emulated_EEPROM_Overwrite_Last_Cook_Session
- Do: Add a scenario that reaches Emulated_EEPROM_Overwrite_Last_Cook_Session() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_Emulated_EEPROM_Overwrite_Last_C.inc`

### GEN-COV-Emulated_EEPROM_Read: Emulated_EEPROM_Read() never executed by any scenario
- Where: project/AP/EEPROM.c:Emulated_EEPROM_Read
- Do: Add a scenario that reaches Emulated_EEPROM_Read() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_Emulated_EEPROM_Read.inc`

### GEN-COV-Emulated_EEPROM_Read_Cooking_Session_Num: Emulated_EEPROM_Read_Cooking_Session_Num_Flash() never executed by any scenario
- Where: project/AP/EEPROM.c:Emulated_EEPROM_Read_Cooking_Session_Num_Flash
- Do: Add a scenario that reaches Emulated_EEPROM_Read_Cooking_Session_Num_Flash() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_Emulated_EEPROM_Read_Cooking_Ses.inc`

### GEN-COV-Emulated_EEPROM_Read_Last_Slot: Emulated_EEPROM_Read_Last_Slot() never executed by any scenario
- Where: project/AP/EEPROM.c:Emulated_EEPROM_Read_Last_Slot
- Do: Add a scenario that reaches Emulated_EEPROM_Read_Last_Slot() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_Emulated_EEPROM_Read_Last_Slot.inc`

### GEN-COV-Emulated_EEPROM_Read_Plate_Number: Emulated_EEPROM_Read_Plate_Number() never executed by any scenario
- Where: project/AP/EEPROM.c:Emulated_EEPROM_Read_Plate_Number
- Do: Add a scenario that reaches Emulated_EEPROM_Read_Plate_Number() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_Emulated_EEPROM_Read_Plate_Numbe.inc`

### GEN-COV-Emulated_EEPROM_Read_Secret_Key: Emulated_EEPROM_Read_Secret_Key() never executed by any scenario
- Where: project/AP/EEPROM.c:Emulated_EEPROM_Read_Secret_Key
- Do: Add a scenario that reaches Emulated_EEPROM_Read_Secret_Key() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_Emulated_EEPROM_Read_Secret_Key.inc`

### GEN-COV-Emulated_EEPROM_Write: Emulated_EEPROM_Write() never executed by any scenario
- Where: project/AP/EEPROM.c:Emulated_EEPROM_Write
- Do: Add a scenario that reaches Emulated_EEPROM_Write() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_Emulated_EEPROM_Write.inc`

### GEN-COV-Emulated_EEPROM_Write_Cooking_Session_Nu: Emulated_EEPROM_Write_Cooking_Session_Num() never executed by any scenario
- Where: project/AP/EEPROM.c:Emulated_EEPROM_Write_Cooking_Session_Num
- Do: Add a scenario that reaches Emulated_EEPROM_Write_Cooking_Session_Num() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_Emulated_EEPROM_Write_Cooking_Se.inc`

### GEN-COV-Emulated_EEPROM_Write_Plate_Number: Emulated_EEPROM_Write_Plate_Number() never executed by any scenario
- Where: project/AP/EEPROM.c:Emulated_EEPROM_Write_Plate_Number
- Do: Add a scenario that reaches Emulated_EEPROM_Write_Plate_Number() in project/AP/EEPROM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_Emulated_EEPROM_Write_Plate_Numb.inc`

### GEN-COV-batlvlDelay: batlvlDelay() never executed by any scenario
- Where: project/AP/FSM.c:batlvlDelay
- Do: Add a scenario that reaches batlvlDelay() in project/AP/FSM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_batlvlDelay.inc`

### GEN-COV-countdownTimeLeft: countdownTimeLeft() never executed by any scenario
- Where: project/AP/FSM.c:countdownTimeLeft
- Do: Add a scenario that reaches countdownTimeLeft() in project/AP/FSM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_countdownTimeLeft.inc`

### GEN-COV-countdownTimeRight: countdownTimeRight() never executed by any scenario
- Where: project/AP/FSM.c:countdownTimeRight
- Do: Add a scenario that reaches countdownTimeRight() in project/AP/FSM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_countdownTimeRight.inc`

### GEN-COV-current_power_cap: current_power_cap() never executed by any scenario
- Where: project/AP/FSM.c:current_power_cap
- Do: Add a scenario that reaches current_power_cap() in project/AP/FSM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_current_power_cap.inc`

### GEN-COV-enforce_max_power_cap_from_lb: enforce_max_power_cap_from_lb() never executed by any scenario
- Where: project/AP/FSM.c:enforce_max_power_cap_from_lb
- Do: Add a scenario that reaches enforce_max_power_cap_from_lb() in project/AP/FSM.c, or mark it dead code.
- Stub: `generated/ecook3qa/stubs/GEN_COV_enforce_max_power_cap_from_lb.inc`
