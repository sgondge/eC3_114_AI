# ecook3qa: test gaps to implement

Generated 2026-12-17 12:41 from run 1. Each item has a compilable stub in `qa/generated/ecook3qa/stubs/`.
For each item: copy the stub into the right `qa/sim/tests_*.inc`, write the scenario so it reproduces the problem, register it in `qa/sim/tests.c`, run `python -m ecook3qa run --select <ID>`, and keep it failing until the firmware is fixed (or passing when it documents correct behaviour). The agent marks the gap implemented once the ID appears in `sim --list`.

Harness API (qa/sim/sim.h, qa/sim/tests.c, tests_t*.inc): new_device(), on_and_connect(), keep_cooking(), keep_on_idle(),
stove_on(), add_sessions(n), sim_run_ms(ms), sim_run_until(cond, ms), sim_post(fw_fn, arg), sim_mains(on), sim_set_pb_error(plate, code),
sim_power_cycle(), modem_inject_downlink(json), modem_mqtt_lost(urc), modem_sms_arrive(pdu), key(EV_..) / offline_device(plates) (T9),
fw_session_count(), fw_state(), fw_conn_state(), fw_plate_power(r), fw_i2c_tx(bus, i), sim_count_pubs(needle, delivered), sim_last_pub(needle),
sim_log_has(text), S-> state (m_net_fault, m_pub_mode, ack_delay_ms, bat_adc, flash_ops_until_powercut, ...).
Checks: CHECKF(cond, what, detail) must hold; FIXEDF(...) for 1.1.4 fixes; DETAIL(fmt, ...) for the detail text.

## New failures in this run (investigate first)

- `BK-08`
- `CFG-01`
- `PWR-01`
- `R-06`
- `R-07`
- `T1-03`
- `T1-10`
- `T1-11`
- `T1-15`
- `T1-18`
- `T10-02`
- `T11-04`
- `T11-12`
- `T2-01`
- `T5-05`
- `T8-01`
- `T8-02`
- `T8-03`
- `T8-04`

## static-gap (5)

### GEN-ST-FW_WDT_ISR-788826: FW-WDT-ISR in BFTM0_IRQHandler
- Where: project/AP/BFTM0.c:130 BFTM0_IRQHandler()
- Do: WDT_Restart() is called from interrupt context (BFTM0_IRQHandler) without a main-loop liveness check. Root cause: The timer ISR keeps running when the main loop is stuck, so feeding the watchdog there means it can never fire. Write a scenario that shows the effect at runtime (it should fail now and pass after the fix: Set a heartbeat flag once per main-loop pass (and in long, bounded waits); feed the watchdog in the ISR only if the flag was set since the last feed, then clear it. Add a sim scenario that hangs the main loop and expects a reset.)
- Stub: `generated/ecook3qa/stubs/GEN_ST_FW_WDT_ISR_788826.inc`

### GEN-ST-FW_HARDCODED_SERIAL-346e5e: FW-HARDCODED-SERIAL in eCooker_Configuration
- Where: project/AP/eCooker.c:21 eCooker_Configuration()
- Do: Serial ID 298851081 written with a literal outside the factory CLI. Root cause: Bench shortcut: the serial is programmed on every call, onto flash that is not erased. Write a scenario that shows the effect at runtime (it should fail now and pass after the fix: Remove before any non-bench build; keep serial programming in the factory CLI only.)
- Stub: `generated/ecook3qa/stubs/GEN_ST_FW_HARDCODED_SERIAL_346e5e.inc`

### GEN-ST-FW_WAIT_NO_TIMEOUT-569748: FW-WAIT-NO-TIMEOUT in RTC_Configuration
- Where: project/AP/RTC.c:89 RTC_Configuration()
- Do: Loop `while (CKCU_GetClockReadyStatus(CKCU_FLAG_LSERDY) == RESET)` has no timeout or exit. Root cause: The loop waits on a hardware/flag condition and nothing bounds it. Write a scenario that shows the effect at runtime (it should fail now and pass after the fix: Bound the wait with bftm0_ct (or a counter) and handle the timeout path; log it in debug mode.)
- Stub: `generated/ecook3qa/stubs/GEN_ST_FW_WAIT_NO_TIMEOUT_569748.inc`

### GEN-ST-FW_WAIT_NO_TIMEOUT-f5ebdb: FW-WAIT-NO-TIMEOUT in Touch_Key_Main_Sleep_Function
- Where: project/AP/TouchFunction.c:141 Touch_Key_Main_Sleep_Function()
- Do: Loop `while (USART_GetIntStatus(HTCFG_UART_PORT, USART_INT_TXDE))` has no timeout or exit. Root cause: The loop waits on a hardware/flag condition and nothing bounds it. Write a scenario that shows the effect at runtime (it should fail now and pass after the fix: Bound the wait with bftm0_ct (or a counter) and handle the timeout path; log it in debug mode.)
- Stub: `generated/ecook3qa/stubs/GEN_ST_FW_WAIT_NO_TIMEOUT_f5ebdb.inc`

### GEN-ST-clang_analyzer_core_NullDereference-9e2d01: clang-tidy:clang-analyzer-core.NullDereference in extract_imei
- Where: project/AP/Utils.c:852 extract_imei()
- Do: Dereference of null pointer (loaded from variable 'line_start'). Root cause:  Write a scenario that shows the effect at runtime (it should fail now and pass after the fix: )
- Stub: `generated/ecook3qa/stubs/GEN_ST_clang_analyzer_core_NullDereferen.inc`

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

## history-gap (6)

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
