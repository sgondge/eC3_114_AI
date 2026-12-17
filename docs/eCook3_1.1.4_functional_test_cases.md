# eCook3 1.1.4: functional test cases and bug report

Version 2026-12-14. Firmware under test: `fw_1.1.4` working tree in `eC3_114_AI` (last firmware edit 2026-12-12, `1.1.4_cl_t1`).

This document lists the test cases for the whole product: stove usage, connectivity configurations, data storage, data publishing, data retrieval and data erasing. Each case is either automated in the host simulation (`qa/sim/`, method **Sim**) or must be run on a real stove (method **Bench**). The bug list in section 2 is ranked by severity; every bug has a test that reproduces it.

**Results** are from build B: the tree with only the bench line `Emulated_EEPROM_Write_Serial_ID(298851081)` in `eCooker.c` disabled. With that line in place, 16 more checks fail (bug 7). Pass = all checks of the case pass.

**Priority:** P1 = safety, data loss or the device going offline; P2 = wrong data, cost or spec deviation; P3 = cosmetic or tooling.

## 1. Summary

| Area | Rows | Sim | Bench | Sim rows failing (build B) |
|---|---|---|---|---|
| Stove usage | 33 | 21 | 12 | 0 |
| Connectivity | 29 | 23 | 6 | 12 |
| Data storage | 10 | 8 | 2 | 1 |
| Data publishing | 15 | 13 | 2 | 2 |
| Data retrieval | 5 | 4 | 1 | 1 |
| Data erasing | 11 | 10 | 1 | 0 |

A row can group several simulation scenarios. The full run has 119 scenarios (50 new today in T9–T11, 69 from the morning) and gives **379 passed, 24 failed** checks on build B, and **363 passed, 40 failed** on the tree as it is. All 24 failures in build B belong to bugs 1–5, 8–11 and 14–16; no earlier scenario regressed. Logs: `qa/sim/results/fw_1.1.4_2026-12-14_full_B_serial-line-off.txt` and `qa/sim/results/fw_1.1.4_2026-12-14_full_A_as-is.txt`.

## 2. Bugs found, ranked

| # | Sev. | Bug | Evidence (test) | Root cause | Fix direction |
|---|---|---|---|---|---|
| 1 | **Critical**¹ | A modem that powers itself off is never powered on again. The device stays offline (and believes it is CONNECTED) until factory mode or a `gr`, which cannot arrive. A stove OFF/ON or an MCU reset does not help | T10-14 | Nothing calls `GSMpoweron()` when STATUS (PB6) is low. Only the CLI `gsm -p`, factory long-L and `gr` do. A connected state with failing publishes only backs off for 600 s | Check `isGSMpoweredUp()` in the main loop and power the modem on (PWRKEY 50 ms) when it is low, then `NETWORK_INIT`. After N failed publishes in CONNECTED, also probe with `AT` and power-cycle if there is no answer |
| 2 | **Critical** | Radio reset storm with no coverage or registration denied: `CFUN` 0/1 every ~14 s (127 in 30 min, 1277 AT commands). In weak coverage, where attach takes longer than ~14 s, the modem is reset before it can register, so it may never come online | T10-08, T10-09 | `network_on_attach_failed()` calls `network_radio_reset()` after a **single** failed `CGATT?`/`CREG?`, bypassing `NETWORK_RADIO_RESET_MAX` (2) and the 30 s `network_attach_backoff()` | Poll `CGATT?`/`CREG?` for up to 60–120 s before a radio reset; respect `NETWORK_RADIO_RESET_MAX`; then back off with growing waits (30 s → 2 min → 10 min) |
| 3 | **High** | No back-off when the broker refuses the connection: 65 TLS connects in 30 min with the stove on. At about 5–6 KB per handshake that is the 1.5 MB monthly budget in about 2–3 hours, and fleet-wide it invites AWS IoT throttling | T10-12 | `+CMQTTCONNECT: 0,<err>` goes straight to `NETWORK_INIT`; `connRetryCount` is counted but never used | Exponential back-off on connect failure (30 s, 1, 2, 5, 10 min); stop retrying until the next stove ON after about 5 failures with an authorisation code |
| 4 | **High** | Strategy `once` uploads nothing unless a meta payload is due (sendMeta off, or used < 24 h after the last meta, or no valid epoch) | R-11, T4-04, T8-05, T8-10 | `CONN_ONCE` leaves `PAYLOAD_IDLE` only when `metaPayloadDue()` | Also start when blocks or errors are waiting; without a valid epoch take the `on_demand` path |
| 5 | **High** | Sessions cooked before the first network time are published with uptime timestamps (`onT` 4, 34) even after the time is known. The backend sees 1970 dates, and uptime-based `mid`s can repeat across boots, so real sessions may be deduplicated away | T10-13, T10-15 | `closeSession()` stores `device_time` when there is no epoch; nothing converts it when the epoch arrives | When the first epoch arrives, convert stored records with `onT < MIN_VALID_EPOCH` using `epoch − device_time`; until then hold those blocks back from upload |
| 6 | **High** (long-term) | The session-count page (0x18C00) is erased about 1.5 times per session (76 erases for ~50 sessions stored and uploaded). The HT32F54253 is rated for at least 10K cycles per page (datasheet table 21), so about 6,600 sessions; at 10 sessions a day (every level change is a session) that is under 2 years | T11-03 (measured) | The count lives in one fixed word, rewritten by page erase on every append and delete | Store the count as an append-only log in the page (write the next word; erase only when the page is full), or derive the count from the records |
| 7 | **High** | Bench line `Emulated_EEPROM_Write_Serial_ID(298851081)` in `eCooker.c` ANDs every serial to 5249281 and writes onto non-erased flash on every boot | build A: 16 checks in T1-03/10/11/15/18, R-06, R-07, T2-01, T5-05, T8-01..04, T10-02, T11-04, T11-15 | Bench shortcut left in | Remove before any non-bench build |
| 8 | Medium | Commands with a nested `"data":{...}` object are silently dropped; the command doc uses that form everywhere | T7-00 | `UART0_msg_feed()` frames flat objects only (same in 1.1.3.1) | Count brace depth in the framer, or correct the doc and backend to the root form |
| 9 | Medium | Meta location is always `"loc":"NA"` | T11-05 | `main.c` line 679 resets `loc` to "NA" every loop until its own 5-s CLBS poll succeeds; meta goes out ~0.7 s after connect, before that | Drop the reset, or set `main`'s `clbs` from the network-init result |
| 10 | Medium | `always_on`: a `pu` of keepAlive alone or persistentFlag alone never reaches the live connection | T10-04 | `(!keep_alive_changed \|\| !persistent_flag_changed)` in Payload.c, RTC.c (2×), main.c: stays connected unless **both** changed | Use `&&` (stay connected only if neither changed) |
| 11 | Medium | `on_demand` keeps MQTT up for the whole on-period; the spec says connect, send, disconnect | T10-05 | Teardown only at stove OFF | Tear down after `PAYLOAD_DONE`, or update the spec |
| 12 | Medium | A cooking session in progress at an MCU reset (watchdog, hard fault, brown-out) is lost; mains loss is handled | T9-17 | The open session lives only in RAM | Write a provisional record at session start and close it at the end, or checkpoint every few minutes |
| 13 | Medium | `metaFreqHz` 2 gives a meta interval of 0 s: 13 meta payloads in 66 s | T7-15 | Doc caveat 8.2 | Reject values above 1 Hz |
| 14 | Low | keepAlive above 1200 s is accepted and reported by `rp` but the connection uses 1200 | T10-03 | `connect()` clamps to 1200 | Reject > 1200 in `pu`, or use the value |
| 15 | Low | A current sample with a zero fraction byte (exactly n.00 A) is read as 0 A | T11-17 | `main.c` checks only `I2C_Rx_Data[5]` (the fraction byte) | Test both bytes (`[5]` and `[13]`) |
| 16 | Low | CLI `meta -s` prints an empty line instead of the serial | T11-12 | The CLI's `my_fprintf` has no `%u` | Use `%d` or add `%u` |
| 17 | Low | On `on_demand`, errors are only sent once 3 are queued: a single power-board error may never be reported | T11-11 (setup) | `nerr >= 3` gate | Also send when the oldest error is older than a day |

**Fixed 2026-12-17** (simulation; Keil build and bench still to do): bugs 1, 2, 3, 9, 10, 14, 15, 16. How:
- 1 (T10-14): modem watchdog in `main.c` — STATUS low for 20 s, or 6 AT commands in a row with no byte back, power-cycles the modem with PWRKEY and restarts the network bring-up; at most once per 10 min; not in factory or during an update. The loading animation in `GSMpoweron()` now runs only when `updateAnimationActive` is set, so the cooking display is not disturbed.
- 2 (T10-08/09): attach failures go through the radio-reset budget: 2 resets in a row, then one per 10 min, 30 s back-off in between (4 resets in 30 min).
- 3 (T10-12): refused or unanswered (90 s) MQTT connects back off 30, 60, 120, then 240 s with the cellular link kept; every 4th failure re-runs the network bring-up first (10 connects in 30 min, recovery within 4 min).
- 9 (T11-05): the network bring-up CLBS result is also kept in `main.c`'s `clbs`, so `loc` is no longer reset to "NA".
- 10 (T10-04): a `pu` that changes keepAlive or persistentFlag reconnects once nothing is in flight; always_on keeps the link at OFF.
- 14 (T10-03): `pu` keepAlive range 10..1200; a stored value above 1200 is read as 1200.
- 15 (T11-17): current = byte 13 + byte 5 / 256, no test on the fraction byte.
- 16 (T11-12): `my_fprintf` handles `%u` (and negative `%d`).

¹ Critical if the A7682E can power itself down in the field (under-voltage power-down on a battery-backed MCU, thermal shutdown). The PWRKEY wiring decides this; bench test B-CN-03 confirms it.

Observations, not counted as bugs: `STATE_ERROR` is never entered (nothing raises `EVENT_READ_ERROR`), so the "Error" part of the upload rule never applies; `device-retry-topic` was never published in any run; `mr` sends meta even with sendMeta off (by design); essential-mode erase correctly keeps blocks stored during an in-flight aggregate (T11-16).

## 3. Test cases

### 3.1 Stove usage

| ID | Pri | Method | Test | Expected | Result |
|---|---|---|---|---|---|
| T9-01 | P1 | Sim | Single plate ON, level 6 for 10 s, OFF | ON → Cooking; level 6 sent to the board (plate id 3); OFF → standby and 0 to the board; one session L, level 6, ~10 s | Pass |
| T9-02 | P1 | Sim | Levels 1→9, 10 s each, then 0 | Each level reaches the board; 9 sessions, levels 1–9 in order, ~10 s each; key 0 stops the plate, stove stays on | Pass |
| T9-03 | P2 | Sim | 4 s and 8 s sessions | ≤ 5 s not stored, > 5 s stored | Pass |
| T9-04 | P1 | Sim | Cook untouched > 2 h | Off at ~7200 s, power 0, session stored ≤ 7200 s | Pass |
| T9-05 | P1 | Sim | Cook untouched > 2 h with child lock on | Off at 2 h while locked | Pass |
| T9-06 | P2 | Sim | ON without cooking; then cook 30 min | Off after ~10 min with no session; cooking prevents it | Pass |
| T9-07 | P1 | Sim | Child lock while cooking | Digits, 0 and ON/OFF ignored, cooking continues; long Lock unlocks | Pass |
| T9-08 | P2 | Sim | Timer 00:30 at level 5 | Countdown; plate off at ~30 s, session stored, stove stays on | Pass |
| T9-09 | P2 | Sim | Timer 01:9x; long Timer during a countdown | Invalid digit rejected (60 s); long Timer cancels, cooking continues | Pass |
| T9-10 | P3 | Sim | Long Sync while cooking | Sync, back to Cooking after ~2.5 s, same session | Pass |
| T9-11 | P2 | Sim | 0+Boost while cooking and in standby; ON/OFF in factory | Ignored while cooking; factory from standby; ON/OFF leaves | Pass |
| T9-12 | P1 | Sim | Dual plate: L 5, R 3, OFF | Plate select; each board gets its level; 2 sessions L5, R3; both boards 0 at OFF | Pass |
| T9-13 | P1 | Sim | Dual: R 3, L 5, Boost L 20 s, Boost off | L 10 to the board, R 0 and its session closed; plate select ignored while boosting; Boost off → L 5; 4 sessions incl. L level 10 | Pass |
| T9-14 | P3 | Sim | Boost on a single plate | Ignored | Pass |
| T9-15 | P1 | Sim | Power-board error 5 while cooking, then cleared | Session closed at the error, E5 shown; restarts at the same level; 2 sessions | Pass |
| T9-16 | P1 | Sim | Mains lost while cooking, then restored | Session stored; after mains returns standby with power 0; next ON starts at 0 | Pass |
| T9-17 | P1 | Sim | MCU reset while cooking | Standby, power 0 (no unattended heating). Open session lost: bug 12 | Pass (info) |
| T9-18 | P2 | Sim | ON without the power board | Stays in standby | Pass |
| T4-08, R-10 | P2 | Sim | Pot lifted 3 s / removed 9 s | No E0 for 3 s, one session; E0 after ~5 s; other errors at once | Pass |
| T5-01/02 | P1 | Sim | Mains removed while cooking, legacy and PB2 boards | UI off in 1170 ms (legacy) / 219 ms (PB2); session stored | Pass |
| T7-08 | P2 | Sim | `lb` power cap while cooking | Clamp, block higher levels, expiry, default 60 s | Pass |
| B-SU-01 | P1 | Bench | Real induction output per level 1–9 and boost, single and dual | Measured W within ±10% of the level table | |
| B-SU-02 | P1 | Bench | Pan removed / non-induction pan / empty pan | E0 after ~5 s, no heating without a pan | |
| B-SU-03 | P1 | Bench | Over-temperature (glass sensor) | Error shown, heating stops, session closed | |
| B-SU-04 | P2 | Bench | Touch keys with wet fingers, water on the glass, two keys at once | No false key events; ON/OFF always works | |
| B-SU-05 | P2 | Bench | Display: level, timer, E-codes, ATEC, H display after OFF, battery level (long Lock in standby) | Matches the functionality guide | |
| B-SU-06 | P3 | Bench | Buzzer and LEDs per key | One beep per accepted key; triple buzz on refusal | |
| B-SU-07 | P2 | Bench | First power-up with no plate count (ATEC screen) | Plate count learned once, then normal ON | |
| B-SU-08 | P1 | Bench | Brown-out: drop the battery to the MCU reset threshold while cooking | No unattended heating after recovery | |
| B-SU-09 | P2 | Bench | Child lock long-press while the timer runs | Countdown continues, keys locked | |
| B-SU-10 | P2 | Bench | 2 h shut-off on a dual stove with both plates on | Both plates off at 2 h | |
| B-SU-11 | P2 | Bench | Mains flicker (100 ms, 1 s) while cooking | No reboot of the MCU; session continuity as specified | |
| B-SU-12 | P1 | Bench | Factory long-R in factory mode | Erase confirmed by LEDs, reset, serial/key kept | |

### 3.2 Connectivity configurations

| ID | Pri | Method | Test | Expected | Result |
|---|---|---|---|---|---|
| T10-01 | P1 | Sim | ICCID 894573… and 89014… | APN onomondo / iot-eu.aer.net; both connect | Pass |
| T10-02 | P1 | Sim | Default connect, then `pu` keepAlive 300 + persistentFlag 1 | Client ID = serial; 600 s, flag 0; next connect 300 s, flag 1 | Pass |
| T10-03 | P3 | Sim | `pu` keepAlive 3600 | Value reported = value used | **Pass** (bug 14 fixed 2026-12-17; test now expects 3600 rejected, 1200 used) |
| T10-04 | P2 | Sim | always_on, `pu` keepAlive only, then persistentFlag only | Reconnects with the new value within 5 min | **Pass** (bug 10 fixed 2026-12-17) |
| T10-05 | P2 | Sim | on_demand: upload while on, then 2 new blocks | Link closes after the upload, reopens for new blocks | **Fail** (bug 11) |
| T10-06 | P2 | Sim | always_on while on for 15 min | Stays connected, no reconnects | Pass |
| T10-07 | P1 | Sim | No SIM 30 min, then SIM back | Bounded attempts; uploads within 15 min | Pass |
| T10-08 | P1 | Sim | Not registered 30 min, then coverage | ≤ 10 radio resets in 30 min; uploads after | **Pass** (bug 2 fixed 2026-12-17: 4 resets) |
| T10-09 | P1 | Sim | Registration denied 30 min | Same | **Pass** (bug 2 fixed 2026-12-17: 4 resets) |
| T10-10 | P1 | Sim | No signal (CSQ 99) 30 min | Same | Pass |
| T10-11 | P1 | Sim | NETOPEN fails 30 min | Same | Pass |
| T10-12 | P1 | Sim | Broker refuses 30 min | ≤ 15 connects in 30 min; uploads after | **Pass** (bug 3 fixed 2026-12-17: 10 connects) |
| T10-13 | P1 | Sim | No network time at all | Real dates in Cook payloads | **Fail** (bug 5) |
| T10-14 | P1 | Sim | Modem powers off while connected | Power-cycles the modem, reconnects within 10 min | **Pass** (bug 1 fixed 2026-12-17: modem watchdog) |
| T10-15 | P1 | Sim | Cooked before the first time sync, uploaded after | Real dates in Cook payloads | **Fail** (bug 5) |
| T6-01..03 | P1 | Sim | MQTT session lost (silent / URC), OFF before connect | No ERROR loop, data kept and uploaded later | Pass |
| R-11, T4-04 | P1 | Sim | Strategy `once` (same day, next day, no epoch) | One connection per day; uploads on the first | **Fail** (bug 4) |
| T8-05, T8-10 | P1 | Sim | `once`: next day, and with sendMeta off | Blocks uploaded at the first ON of the day | **Fail** (bug 4) |
| T8-01..04 | P1 | Sim | Upload rule in all/essential × on_demand/always_on | Upload only while on; nothing while off | Pass |
| T4-11, T7-07 | P2 | Sim | `qos` 0/1/2 and forms | Accepted; cook stays QoS 1, meta follows | Pass |
| T7-09, T7-10 | P2 | Sim | `gr` modem reboot | Runs ≥ 5 s after OFF, waits for a pending PUBACK, reconnects | Pass |
| T7-00 | P2 | Sim | Commands with nested `data` | Answered and applied | **Fail** (bug 8) |
| T7-01..07, T7-15 | P2 | Sim | `pu`, `rp`, `rd`, `mr` options, bounds, cid rules, caveats | As in the command doc | Pass |
| B-CN-01 | P1 | Bench | Real Onomondo and Aeris SIMs, cold start | Registers, CLBS time and location, AWS connect | |
| B-CN-02 | P1 | Bench | Weak coverage (shielded box, −110 dBm) for 1 h | Registers eventually; no CFUN storm (bug 2 fix) | |
| B-CN-03 | P1 | Bench | Factory mode, `gsm -b 1`, send `AT+CPOF`, leave factory | Device powers the modem on again and reconnects (bug 1) | |
| B-CN-04 | P1 | Bench | Revoke the AWS cert / policy for 1 h | Connect attempts back off; data use measured (bug 3) | |
| B-CN-05 | P2 | Bench | 30 days in the field per strategy | Data per month vs the 1.5 MB target | |
| B-CN-06 | P2 | Bench | SIM swap | New ICCID, APN and `mid` fold | |

### 3.3 Data storage

| ID | Pri | Method | Test | Expected | Result |
|---|---|---|---|---|---|
| T11-01 | P1 | Sim | Two real sessions (L4 40 s, L7 25 s) | Pan, times, level, Ag 4.1 A, Vg 230 V stored | Pass |
| T11-02 | P1 | Sim | 5 sessions, 3 power cycles | Records identical | Pass |
| T11-03 | P1 | Sim | 50 sessions with uploads | Bootloader and AP code never written; serial/key page not erased; store at 0x19000. Wear measured (info) | Pass; wear finding is bug 6 (76 erases of 0x18C00) |
| R-06, R-07 | P1 | Sim | Store refill near 0x1FC00; store full + 2 sessions | No write onto non-erased flash; full store folds, nothing lost | Pass |
| T2-03 | P1 | Sim | Power cut at each of the first 48 flash ops after a PUBACK | Never lost, never faults | Pass |
| T2-CNT | P1 | Sim | Corrupt count recovery | Count rebuilt from records | Pass |
| T5-05 | P1 | Sim | Soak: 250 cycles, bad network, 78 power cuts | No fault, no loss | Pass |
| T11-17 | P3 | Sim | Exactly 4.00 A current | Averaged as 4 A | **Pass** (bug 15 fixed 2026-12-17) |
| B-ST-01 | P1 | Bench | Pull the battery during a session write (20 times) | Store consistent at next boot | |
| B-ST-02 | P2 | Bench | Read back flash with e-Link32 after 100 sessions | Layout per the functionality guide | |

### 3.4 Data publishing

| ID | Pri | Method | Test | Expected | Result |
|---|---|---|---|---|---|
| T11-04 | P1 | Sim | Meta, Cook, CookAgg, errC, response in one run | All valid JSON; spec fields; right topics | Pass |
| T11-05 | P2 | Sim | Meta content | ICCID, plates, location, time, BatV, STL, stvcnt | **Pass** (bug 9 fixed 2026-12-17) |
| T11-06 | P1 | Sim | Real cooks at levels 2 and 8 | 400 W / 1500 W; pwrC = W·s/3600; Pg = A·V·s/3600 | Pass |
| T11-07 | P2 | Sim | Dual plate level 3 and boost | 500 W and 1650 W | Pass |
| T11-08 | P1 | Sim | ncb 1, 5, 10 with 10 blocks | 10 / 2 / 1 messages, 10 entries, complete JSON | Pass |
| T11-09 | P1 | Sim | Essential aggregate of 4 known blocks | count, totalSecs, avgPwrW, pwrC exact | Pass |
| T11-10 | P1 | Sim | 3 errors, PUBACK lost, then ok | Kept until PUBACK; 3 {ts, err} entries | Pass |
| T11-11 | P2 | Sim | sendCookingSessions / sendErrors off, then on | Nothing published or deleted while off; all after | Pass |
| T1-*, R-01..05 | P1 | Sim | PUBACK handling, `mid`, meta once per boot | Mark sent only on PUBACK; `mid` per spec | Pass |
| T2-01 | P2 | Sim | Upload order | Newest first | Pass |
| T8-06..09 | P1 | Sim | OFF during a pending PUBACK, failed publish at OFF, ncb hold-back, error shown | Per the upload rule | Pass |
| T10-13, T10-15 | P1 | Sim | Timestamps without network time | Real dates | **Fail** (bug 5) |
| T7-15 | P2 | Sim | metaFreqHz 2 | Documented caveat behaves as written (reported, not counted) | Pass; 13 metas in 66 s is bug 13 |
| B-PB-01 | P1 | Bench | AWS IoT test client: compare every payload for 1 day against stove use | 1:1, no duplicates, no gaps | |
| B-PB-02 | P2 | Bench | Dashboard colour after 1 week | Green; Blue share 0% | |

### 3.5 Data retrieval

| ID | Pri | Method | Test | Expected | Result |
|---|---|---|---|---|---|
| T11-12 | P2 | Sim | Factory CLI `cook -n`, `cook -m`, `cook -p`, `meta -s`, `meta -i` | Correct count, capacity, all blocks with watts, serial, ICCID | **Pass** (bug 16 fixed 2026-12-17) |
| T7-05 | P2 | Sim | `rp` over MQTT after a power cycle | Stored parameters returned | Pass |
| T1-18 | P2 | Sim | `rp` response topic | `resp/<serial>` | Pass |
| T11-15 | P3 | Sim | `cook -d 7`, `cook -d 5000` | 7 records; stops at capacity, no fault | Pass |
| B-RT-01 | P2 | Bench | Factory key 0 (count on display), Timer (FW version), PayGo (serial) | Shown correctly | |

### 3.6 Data erasing

| ID | Pri | Method | Test | Expected | Result |
|---|---|---|---|---|---|
| T11-13 | P1 | Sim | `y` alone; `cook -p` + other + `y`; `cook -p` + `y` | Only the last erases; store works after | Pass |
| T11-14 | P1 | Sim | Factory long-R | Blocks erased, defaults, serial/key kept, reset | Pass |
| T11-16 | P1 | Sim | Essential: session closes while the aggregate waits for PUBACK | That block survives | Pass |
| T7-11, T7-12 | P1 | Sim | `fr` factory reset; power cut before OFF | Erase at OFF, keys kept; dropped by the cut | Pass |
| T7-13, T7-14 | P2 | Sim | `gr` + `fr`, `fw` + `fr` | gr then fr; update first, fr dropped | Pass |
| R-03, R-04, T2-02 | P1 | Sim | Lost / late / crossed PUBACKs | Nothing erased without its own PUBACK | Pass |
| T2-NEW | P1 | Sim | New session during a PUBACK wait | Not erased | Pass |
| T2-ESS, T2-ESS17 | P1 | Sim | Essential erase | Only covered blocks erased | Pass |
| T8-06 | P1 | Sim | OFF while a chunk waits for PUBACK | Only its blocks erased | Pass |
| R-09, T3-* | P1 | Sim | Update with blocks stored | Update waits; nothing erased | Pass |
| B-ER-01 | P1 | Bench | `fr` over MQTT on a real stove with unsent data | Erased only after OFF; serial/key intact (read with e-Link32) | |

## 4. How to run

```
qa/sim/run.sh            # all 119 scenarios, about 12 minutes under QEMU
qa/sim/run.sh T9         # stove usage    (T10 connectivity, T11 storage/publishing/retrieval/erasing)
```

Linux with `gcc-multilib`; `qemu-user` where page 0 cannot be mapped. New harness features: key events (`fw_key`), factory CLI input (`fw_cli`), I2C frame read-back, injectable network faults (`S->m_net_fault`: no SIM, not registered, denied, no signal, NETOPEN failure), capture of the APN, client ID and MQTT connect line, and flash program counts per page.
