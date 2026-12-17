# eCook3 1.1.4 — reproduce the issues and verify the fixes

Build under test: branch `fw_1.1.4`, firmware string `1.1.4_t5` (T1 to T5 in one image). Baseline: `main` (1.1.3.1).
Date: 2026-12-06.

## 1. Status

| | Result |
|---|---|
| Simulation, 1.1.4 tree | 78 checks passed, 0 failed (32 test groups, about 55 s) |
| Simulation, 1.1.3.1 tree | same tests: 34 checks show the defect ("REPRODUCED"), the rest behave the same on both |
| Soak (250 random cook cycles, bad network, power cuts) | 1.1.4: 481 of 481 sessions reached the broker. 1.1.3.1: 41 of 557 never delivered |
| Code size | about +5.2 KB (ARM GCC -Os estimate). Headroom before the change was 9.6 KB. **Keil build not done** |
| Hardware | not tested |

Nothing here has run on a real stove, a real A7682E or through Keil. Section 6 lists what the simulation cannot prove.

## 2. How the simulation works

The real application sources in `project/AP` and `utilities` are compiled for a PC (32-bit) without changes. Only the chip is replaced:

- Flash is a memory block mapped at address 0, with NOR rules (a write can only clear bits, an erase clears a 1 KB page). A write onto a non-erased word is counted. A program or erase of the option-byte page while the store is in use is reported as a hardfault.
- Time is virtual. 30 minutes of stove time run in under a second.
- The modem is a model that answers the AT commands the firmware sends. Each test sets how it treats a publish: PUBACK, PUBACK lost, failure URC, silent drop, slow `OK`.
- The power board, keys, mains detect and PB2 are inputs the test sets.
- Power can be cut before the Nth flash operation. The MCU then restarts with the flash as it was at that moment.

Test types in the suite:

| Type | Examples |
|---|---|
| Unit | `mid` against an independent FNV-1a 64 reference (T1-10, T1-15), store capacity and addresses (R-06) |
| Black box (only broker messages, display, UART observed) | R-01 to R-05, R-10, R-11, T1-03, T1-18, T2-01, T4-11 |
| White box (flash content, internal queues, fault injection) | T2-03, T2-CNT, T2-ESS, R-07, R-08, R-09, T1-ERR |
| Soak | T5-05 |

### Run it

Linux or WSL (Ubuntu) on the PC:

```
sudo apt install gcc gcc-multilib
cd eC3_114_AI
./sim/build.sh . /tmp/sim_new                         # this branch
sudo /tmp/sim_new                                     # all tests
sudo /tmp/sim_new R-07                                # one test, by id prefix

git worktree add ../eC3_base main                     # 1.1.3.1
./sim/build.sh ../eC3_base /tmp/sim_base -DVARIANT_BASELINE
sudo /tmp/sim_base
```

`sudo` is needed because the flash is mapped at address 0 (alternative: `sudo sysctl vm.mmap_min_addr=0`).
On the 1.1.4 build a line reads `fixed`, `ok` or `FAIL`. On the baseline build the same check reads `REPRODUCED` when the defect shows.
Saved runs: `qa/sim/results/fw_1.1.4_t5.txt` and `qa/sim/results/baseline_1.1.3.1.txt`.

## 3. Issue by issue

"Sim" columns are measured. "On hardware" is how to see the same thing on a stove with the AWS IoT test client subscribed to `usage-raw-data-topic-prod` and `resp/<serial>`, with the CLI debug mode on (`gsm -d1`) so the AT traffic is visible.

### Blue colour code (same data sent again and again)

| ID | Condition | 1.1.3.1 in sim | 1.1.4 in sim | On hardware |
|---|---|---|---|---|
| R-01 | Modem answers `OK` to `AT+CMQTTPUB` after 80 ms instead of at once | 120 identical meta payloads in 2 min | 1 | Switch the stove on in a weak-signal spot (attenuator or antenna partly unscrewed). Count meta messages in the test client for 5 min. Expect 1 per boot |
| R-02 | PUBACK never arrives for 30 min | meta treated as sent on `OK`, never confirmed | 4 sends in 30 min (5 s, 60 s, 600 s steps), 1 more after a real PUBACK, then stop | After the modem prints `>` for the meta, remove the antenna. In the debug log there must be no `+CMQTTPUB: 0,0` and the meta must come again later, at growing intervals |
| R-03 | Cook chunk dropped while a late meta PUBACK arrives | session erased from flash, never delivered (**data lost**) | session stays stored | Hard to time by hand. Use T2-02 below instead |
| R-04 | Cook chunk never acknowledged | resends have no `mid` | every resend has the same `mid`; 5 tries then 600 s back-off | Cook, switch off, remove antenna during upload. Reconnect. The repeated message in the test client has the same `mid` string |
| R-05, T1-ERR | Error payload cannot be published | error queue cleared, errors lost | errors kept until `+CMQTTPUB: 0,0` | Cause E0 with the antenna off, switch off, refit antenna, switch on. The error message arrives |

Rule now applied to every payload (meta, cooking, aggregate, error, command response): marked sent only on its own `+CMQTTPUB: 0,0`. One publish is in flight at a time.

The backend still has to drop duplicates by `mid`. A PUBACK that is lost after AWS accepted the message will always produce one resend; the firmware cannot tell the two cases apart.

### mid

| ID | Check | 1.1.4 in sim |
|---|---|---|
| T1-10 | `mid` equals FNV-1a 64 over serial, ICCID fold, onT, offT, watts, pan | matches |
| T1-11/13/14 | same `mid` after MCU reset with the ICCID unreadable; SIM swap changes it | matches |
| T1-15 | ICCID never read → fold 0 | matches |

On hardware: take one cooking message from the test client and compute the value with the reference function `fnv` in `qa/sim/tests.c`. Field `"mid":"<decimal>"`.

### Offline store

| ID | Condition | 1.1.3.1 in sim | 1.1.4 in sim | On hardware |
|---|---|---|---|---|
| R-06 | Store limit against the option-byte page 0x1FC00 | 1420 sessions, store ends at 0x1FEF0, data left in the option page, 74 writes onto non-erased flash on refill | 1382 sessions, ends at 0x1FBF8, 0 bad writes | Fill the store with the CLI (`cook -d 1382`, check with `cook -n`), read flash 0x1FC00–0x1FFFF with the programmer: unchanged |
| R-07 | Store full, 2 more sessions, then upload | hardfault, last record overwritten, 0 of 1422 sessions reached the broker | no fault; last slot becomes an aggregate of 3; aggregate sent first as `CookAgg`; 1384 of 1384 accounted for | With a full store cook twice more, fit the SIM. First message is `CookAgg` with `count` 3, then normal chunks, newest first |
| T2-01 | Upload order | oldest first | newest first | 6 sessions offline, reconnect: first message carries the latest `onT` |
| T2-02 | Second chunk gets no PUBACK | — | 4 of 6 stay stored, all 6 arrive later | 6 sessions offline, reconnect, remove antenna after the first cooking message. Later all 6 are in the client, the first chunk only once |
| T2-03 | Power cut at each of 48 flash operations after a PUBACK | up to 4 of 6 sessions lost | 0 lost in every run | Pull mains at the moment the upload completes, 20 times. Compare sessions cooked with sessions received |
| T2-CNT | Counter word erased by a power cut | count 0 after boot, 5 sessions orphaned | count rebuilt as 5 | covered by the step above |
| T2-ESS | Session ends while the aggregate waits for PUBACK | that session erased unsent | kept | — |

Store format note: a deleted record is now marked by programming its first word to 0, and a page is erased only when it holds no live record. Records written by 1.1.3.1 are read as before, so sessions stored before the update are still uploaded. This path was simulated only for records written by the 1.1.4 code; test once on hardware by updating a unit that has stored sessions (but see R-09: the update now waits until they are uploaded).

### Firmware update

| ID | Condition | 1.1.3.1 in sim | 1.1.4 in sim | On hardware |
|---|---|---|---|---|
| R-08 | Download cut short (no end-of-file record in the hex file) | application jumps to the bootloader, which erases the application and cannot finish | file refused, stove keeps running | Send `fw`, remove the antenna during the download. Stove must return to normal operation with the old version |
| R-09 | Update requested with 6 sessions stored | bootloader entered with 4 sessions still in flash (erased) | all 6 uploaded first, then the bootloader | Store sessions offline, reconnect and send `fw` at once. All sessions appear in the client before the unit reboots |
| T3-02 | Same, but uploads get no PUBACK | update proceeds, sessions lost | update waits | — |
| T3-01 | Complete file | ok | ok | Normal update from 1.1.3.1 to 1.1.4 and from 1.1.4 to 1.1.4, 10 times each |

### Behaviour

| ID | Condition | 1.1.3.1 in sim | 1.1.4 in sim | On hardware |
|---|---|---|---|---|
| R-10 | Pot lifted 3 s | E0 at once, one cook split into 2 sessions | no E0, 1 session, plate power kept | Lift the pot for 3 s: no E0, one record in the cooking message |
| T4-08 | Pot removed 9 s | E0 after 1 ms | E0 after 5.0 s; error 5 still immediate | Stopwatch from lift to E0: about 5 s |
| R-11 | `cs` = `once`, second session the same day | connects again | no second connection, data stored; next day connects and uploads all | Set `once`, cook twice. The second session arrives the next UTC day |
| T4-04 | `once` without a valid time | — | behaves as `on_demand` | — |
| T4-11 | Command `{"ty":"qos","cid":n,"qos":0}` | rejected | accepted, response shows `"qos":0`, publish uses `AT+CMQTTPUB=0,0,60`, survives power cycle, default 1, value 5 rejected | Send the command from the test client, read the response on `resp/<serial>`, check the AT line in debug mode |
| T5-01/02 | Mains removed while cooking | 1170 ms to UI off | 219 ms with PB2 detect, 1170 ms on legacy boards | Scope from mains off to display off on a new board and on a legacy board |
| T1-05 | Meta | — | once per boot, not on the second session | Reset the MCU, cook twice: one meta |
| T1-01/02 | Debug mode | — | off by default, `gsm -d1` prints AT traffic, off after reset | as stated |

## 4. Defects the simulation found in my own first T1 code

- A command response was dropped when a step before the publish looked failed. Fixed (3 retries of the topic and payload steps).
- First store design (erase and rewrite on delete) lost up to 4 of 6 sessions on a power cut. Replaced by the tombstone design.

## 5. Not implemented in this build

| Item | State |
|---|---|
| IAP security / image verification inside the bootloader | **Not done.** IAP source is untouched. The only protection added is on the application side (file size and end-of-file record checked before handing over). You asked for this on priority; it needs a bootloader change that cannot go out by OTA, so it needs your decision on scope |
| Encrypted backup of sessions to the modem file system before an update | Not done. Replaced by "no update while sessions are stored" |
| Daily connection log on the modem file system | Not done |
| Battery charge / discharge state | Not done |
| SMS commands | Deferred, as agreed |
| `tsf`, `tx_payload_crc` feasibility; KI-01 to KI-06 review | KI review done 2026-12-16 (`docs/eCook3_1.1.4_KI_recheck.md`); `tsf` / `tx_payload_crc` not done |
| README / CHANGELOG entry for 1.1.3.1 and 1.1.4 | Done 2026-12-16; the 1.1.3.1 change list itself is not in the repository and still needs filling in |

## 6. What only hardware can show

1. Keil build: compiles, and image size stays under the 127 KB limit (estimate: about 4.3 KB spare).
2. Whether the A7682E prints `+CMQTTPUB: 0,0` for QoS 0. If it does not, QoS 0 payloads would be resent after the timeout.
3. QoS 2 against AWS IoT. AWS IoT Core does not support QoS 2; expect a failure. The command accepts 2 because the spec lists it.
4. The real text of `+FSATTRI:` on your modem firmware. The file check parses the number after that tag.
5. PB2 polarity and level on the new board. The code assumes high = 5 V present and falls back to I2C detection if PB2 was never seen high.
6. Timing with the real power board (E0 report rate) and the real modem (wake, sleep, reconnect).
7. Update from each fleet version to 1.1.4 with the existing bootloader.

## 7. Changed files

`project/AP`: `Payload.c/.h`, `EEPROM.c/.h`, `Utils.c/.h`, `main.c`, `FSM.c`, `GPTM0.c`, `eCooker.c/.h`, `ota_commands.c`, `cli.c/.h`. `utilities`: `UART0.c/.h` (one hook for debug printing; shared with IAP, so rebuild the IAP only if you intend to reflash it — otherwise leave the IAP binary as it is).
New: `qa/sim/` (simulation and tests, not part of the Keil project).

## 8. Suggested order on hardware

1. Keil build, note the size. Flash one unit.
2. T1-05, T1-03, T1-18 (normal path).
3. R-01, R-02, R-04 (blue).
4. R-10, T4-08, T4-11.
5. R-06, R-07 (needs a full store, about 1382 sessions).
6. R-08, R-09 last, on a unit you can reflash with the programmer.
