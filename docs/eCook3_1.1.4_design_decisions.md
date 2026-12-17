# eCook3 1.1.4: design decisions

**Status:** Proposed. Source changes are in the working tree, not committed, not built with Keil, not run on a stove.
**Date:** 2026-12-11
**Decider:** Sagar
**Compared:** working tree of branch `fw_1.1.4` against the last commit `7be54d2` ("project files updated", 2026-11-25), which is the 1.1.3.1 baseline.

**Note on `45e6cfe`:** the first commit, `45e6cfeea5043e6a38f373a68c01dd5445fab96b` ("Initial commit", 2026-11-25), holds only a two-line `README.md` and no source code. The 1.1.3.1 sources entered the repository in the next commit, `7be54d2` (620 files). Against `45e6cfe` every source file is new, so there is no earlier code to compare with. The "Before" text in this document therefore describes `7be54d2`, the first and only committed state of the code. The full difference from `45e6cfe` to the working tree is the 1.1.3.1 import plus the changes described here.

Related documents in `docs/`: `eCook3_1.1.4_handover_brief.md` (issue register ISS-xx, requirements, options S-xx), `eCook3_1.1.4_reproduce_and_verify.md` (simulation results, test IDs R-xx and Tx-xx), `eCook3_1.1.4_test_plan.md`, `eCook3_1.1.4_ota_param_commands.md`.

---

## 1. Summary

The working tree changes 29 source files: 1,241 lines added and 425 removed once line endings are ignored. Git reports 16,327 added lines because the files are now saved with CRLF endings while the commit holds LF (see section 6, item 9).

Almost all of the change is in three files: `Payload.c` (publish and confirmation logic), `EEPROM.c` (the cooking-session store) and `Utils.c` (command responses, ICCID, update file check).

| # | Decision | Problem it answers | Main files |
|---|---|---|---|
| D-01 | A payload is "sent" only when its own `+CMQTTPUB` result arrives; one publish in flight at a time | Blue colour code: the same meta or cooking data sent again and again (ISS-01, -02, -03) | `Payload.c`, `Utils.c`, `main.c` |
| D-02 | Detect a lost MQTT session and stop publishing into it | Firmware stayed `CONNECTED` after the modem dropped the session | `Payload.c`, `Utils.c` |
| D-03 | Fix the UART0 transmit ring and the reply wait | Long payloads overwrote their own unsent bytes; replies looked late | `utilities/UART0.c` |
| D-04 | Message ID `mid` in cooking, meta and error payloads, with a stored ICCID fold | Backend cannot tell a resend from new data (ISS-01, -11) | `Payload.c`, `Utils.c`, `Utils.h` |
| D-05 | Session store ends below the option-byte page (1,382 slots, was 1,420) | 38 slots could be written but never erased (ISS-04) | `EEPROM.h` |
| D-06 | Delete by marking the record, erase a page only when it holds no live record, count sessions by scanning | A power cut during delete or counter update lost stored sessions | `EEPROM.c` |
| D-07 | Upload newest first | Requirement: latest stored block first | `Payload.c` |
| D-08 | When the store is full, fold further sessions into an aggregate in the last slot | Last record was overwritten and lost (ISS-05) | `EEPROM.c`, `Payload.c`, `FSM.c` |
| D-09 | No firmware update while sessions are stored (interim, to be replaced by backup then update), and no hand-over of an incomplete file | The bootloader erases the store (ISS-06); a truncated download bricks the application (ISS-07, -08) | `main.c`, `Utils.c` |
| D-10 | `once` strategy means one completed connection per UTC day | `once` connected on every session (ISS-09) | `Payload.c` |
| D-11 | MQTT QoS is a runtime parameter, default 1 | Requested command (REQ-16) | `ota_commands.c`, `Utils.c`, `Payload.c` |
| D-12 | E0 (no pan) is reported only after 5 s without a break | Brief pot lift raised an error and split the session (ISS-14) | `eCooker.c`, `main.c`, `GPTM0.c` |
| D-13 | PB2 5 V detect shortens switch-off, only on boards where PB2 has been seen high | Slow mains-off detection (ISS-15), legacy boards must keep working | `main.c` |
| D-14 | Debug mode from the CLI (`dbg -1`/`dbg -0`), categorised lines, RAM only | No way to see AT traffic and publish results on a bench unit | `dbg_log.c`, `cli.c`, `UART0.c`, log lines across the AP |
| D-15 | Static-analysis clean-up, including four real bug fixes | cppcheck report now shows 0 findings for the application | many |
| D-16 | Ring store with lazy erase, aggregate in a journal page, counter word retired, linker size limit | Flash wear: three pages would pass 10,000 erases well inside the 10-year life; D-08 fold could lose ~51 sessions on a power cut | `EEPROM.c/.h`, `Payload.c`, `FSM.c`, `ota_backup.c`, `cli.c`, `linker.lin` |
| D-17 | Essential mode sends its `CookAgg` once one block is stored, in every strategy | With `always_on`/`on_demand`, essential waited for `numCookBlock` blocks (ncb 10 and 3 stored: nothing sent) | `Payload.c` |
| D-18 | `pu` all or nothing; integers strict; last command response resent until acked | Rejected `pu` left RAM half changed and could reconnect; `"abc"` became 0; responses lost during a reconnect or on a publish error | `ota_commands.c`, `Utils.c/.h`, `Payload.c`, `main.c` |
| D-19 | SMS sweep reads SIM memory (`SM`) then modem memory (`ME`) | SMS-08: an SMS stored on the SIM before the first 1.1.4 sweep was never read | `ota_commands.c` |
| D-20 | `on_demand` keeps MQTT up for the whole on-period and closes it at stove OFF | T10-05 expected a close after each upload; decided intended (no reconnect per upload, commands received while cooking). B-11 closed | — (tests only) |
| D-21 | Sessions closed before network time keep device-time `onT` | By design since 1.1.3; `tsf` stays assessment-only. B-05 closed; T10-13/15 now check that such sessions are published | — (tests only) |

Section 6 lists changes in the tree that are not design decisions and must be settled before this is committed or built for any unit other than the bench stove. The most serious one: `eCooker.c` now writes serial ID 298851081 at every boot.

---

## 2. Constraints that shaped every decision

These come from the handover brief and were treated as fixed.

- One application image. No dual bank. Free flash before these changes was about 9.6 KB.
- The bootloader (IAP) on fielded units cannot be replaced by OTA.
- The cooking-store base address `0x00019000` and the 20-byte record do not move.
- Serial ID, secret key and runtime parameters stay in the bootloader address range.
- Legacy hardware keeps working. PB2 is an addition, never the only detection.
- `ERROR_STATE_THRESHOLD` is unchanged.
- No cJSON for building payloads (heap corruption in the past). All new payload code uses `snprintf` into stack buffers.

---

## 3. Publishing and connection

### D-01 A payload is sent only when its own `+CMQTTPUB` arrives

**Before (`7be54d2`)**

- Meta: `send24Hrs()` called `metaMarkSent()`, zeroed the counters and sent `AT+CSCLK=2` as soon as `AT+CMQTTPUB` returned `OK`. `OK` means the modem accepted the command, not that the broker has the message.
- `publishMQTTWithRetry()` repeated the whole topic, payload and publish sequence up to 5 times if any step missed its reply. A slow `OK` therefore produced several identical publishes.
- Errors: the queue was detached and freed whatever the result, so errors were lost when the publish failed.
- Cooking chunks waited for `+CMQTTPUB`, but any `+CMQTTPUB` line counted, including one that belonged to a meta, error or command-response publish. A chunk could be erased from flash on someone else's result.
- Command responses were published with no check that MQTT was up or that another publish was waiting.

**Now**

- One publish slot. `mqttPubWaiting()` is true while a cooking chunk or an "aux" publish (meta, error, command response) waits for its result. Nothing else publishes or sends AT commands in that time. The old checks of `g_check_cook_publish` in `main.c` are replaced by `mqttPubWaiting()`.
- `gsm_mqtt_pub_seq` is read just before `AT+CMQTTPUB` is written. The next `+CMQTTPUB` line is the result of that publish. `auxPubCheck()` handles it.
- `AT+CMQTTPUB` is written once per publish and never repeated. Only the topic and payload steps, which are safe to repeat, are retried.
- Meta: marked sent in `auxPubCheck()` on `+CMQTTPUB: 0,0`. The counters (`nconn`, `ntimer`, `nlock`, `stvcnt`) are copied when the publish starts and that copy is subtracted on success, so counts added during the wait are kept. `AT+CSCLK=2` moves to after the result.
- Errors: the queue is copied, not detached. Only the entries that were in the acknowledged payload are removed.
- After a failed publish, meta waits 60 s and then 600 s between attempts (5 s for the first). Errors use the same 60 s / 600 s steps. A failed meta no longer blocks the sequence: errors and sessions go ahead and the meta stays due.
- Command responses take the same slot. `process_uart_json_messages()` handles one command and then waits for that response's result. No response is attempted when MQTT is not connected.
- Result timeout is 65 s (was 60 s for cooking) so the modem's own 60 s result arrives first.

**Why this way**

The brief gave two options. Option A is the single in-flight publish. Option B is a ring of pending message IDs with state kept in flash. Option A was chosen because it needs almost no RAM or flash, and with one publish in flight the attribution problem disappears instead of having to be tracked. Option B would be needed only if several publishes had to overlap, and nothing requires that.

**What it costs**

- Uploads drain more slowly, since each publish waits for its result.
- A `+CMQTTPUB` line that arrives after the 65 s timeout would be taken as the result of the next publish. The modem reports at 60 s, so this should not happen. Test T1-09 watches for it.
- If the broker received a message but the PUBACK was lost, the device sends it again. The device cannot tell these cases apart. The backend removes the duplicate by `mid` (D-04).

Simulation: R-01 (120 identical meta payloads in 2 min on 1.1.3.1, 1 on this tree), R-02, R-03, R-05.

### D-02 Detect a lost MQTT session

**Before:** if the modem dropped the session and the `+CMQTTCONNLOST` line was missed, the firmware stayed in `CONNECTED`. Every publish then got `ERROR` on `AT+CMQTTTOPIC`, which counted as a failed publish and fed the retry and back-off logic.

**Now:** `checkMQTTConnection()` reacts to `+CMQTTCONNLOST:` and `+CMQTTNONET`. An `ERROR` reply to `AT+CMQTTTOPIC` triggers `mqttSessionCheck()`, which asks `AT+CMQTTCONNECT?`. If the modem says there is no session, `mqttSessionLost()` moves the state to `NETWORK_READY` and, if the stove is on, schedules a reconnect in 5 s. A pending cooking upload is dropped without counting a failure (`payloadCancelPending()`); the sessions stay in flash.

**Why this way:** a lost link is not a failed publish. Counting it as one pushed healthy devices into the 600 s back-off. No reply at all to `AT+CMQTTCONNECT?` is not treated as a lost session, because a busy modem would then cause false disconnects.

### D-03 UART0 transmit ring and reply wait

`utilities/UART0.c` is compiled into both the application and the bootloader.

- `UART0_getBufferSpace()` used pointer arithmetic that never returned 0. Callers never waited, so a string longer than the ring overwrote its own unsent bytes. It now returns ring size minus the byte count.
- `sendToGSMAndPrintResponse()` started its 42 ms reply wait when the last byte was queued, not when it was sent. For a long MQTT payload the wait was used up before the modem had the whole line. It now waits until the ring is empty (at most 120 ms) and then starts the 42 ms.
- The response buffer is cleared at the start of each call, so an old reply cannot satisfy a new command.

**Why:** these are causes of "reply missed" on long payloads, which under the old code led to the repeated publish in D-01. Fixing only D-01 would hide them.

**Consequence:** the bootloader source set has changed (see section 6, item 4).

---

## 4. Data integrity

### D-04 Message ID `mid`

**Before:** no ID. A resend was byte-identical only by chance, and the backend relied on CBID/DDID heuristics.

**Now:** cooking (`Cook`), aggregate (`CookAgg`), meta and error payloads carry `"mid":"<decimal uint64>"` (after `ts`; in the error payload after `devID`).

- Session mid: FNV-1a 64-bit from seed `0xCBF29CE484222325` over serial (4 bytes), ICCID fold (8), `onT` (4), `offT` (4), power in watts (2), pan character (1), each little-endian.
- Chunk and aggregate mid: FNV-1a 64 from the seed over each session mid (8 bytes) in the order the sessions appear in the payload, which is newest first.
- Meta mid (2026-12-11): FNV-1a 64 from the seed over serial (4), ICCID fold (8), the byte `'M'` (1), `ts` (4), then the counters printed in the payload: `nconn` (4), `ntimer` (2), `nlock` (2) from `STL`, and `stvcnt` (4). `BatV`, `loc` and `sid` are not included.
- A meta report is frozen at its first attempt: `ts` and the counters are kept until its `+CMQTTPUB: 0,0`, so every resend after a lost PUBACK has the same content and the same mid. On the ack the frozen counters are subtracted; counts added meanwhile go into the next report. Before this change `ts` and the counters were re-read on every attempt.
- Error mid (2026-12-11): FNV-1a 64 from the seed over serial (4), ICCID fold (8), the byte `'E'` (1), the number of entries (1), then per entry in payload order `ts` (4) and `err` (1). A resend carries exactly the entries of the first attempt; errors queued during the retries wait for the next payload.
- Emitted as a string so JavaScript backends keep all 64 bits.
- ICCID fold: `fold = fold*10 + digit` over every digit, wrapping in uint64. It is stored in two new words at the end of `RuntimeParams`, written on first read and rewritten only when the modem reports a different ICCID. It survives the `rd` (reset to defaults) command. It is 0 until the first read.

**Why this way**

- The formula and the "ICCID frozen unless SIM swap" rule are the ones you specified. Of the two fold variants in the spec, "all digits with wrap-around" was chosen because it is one loop and deterministic. It must not change later or old and new firmware would give different IDs for the same session.
- The fold is stored, not the ICCID string, because it needs 8 bytes and those fit at the end of the existing parameter block. On a unit updated from 1.1.3.1 those two words are still erased, so the first write needs no page erase.
- Storing it makes the `mid` stable when the ICCID cannot be read after a reset (simulation T1-11, -13, -14).

**What it costs / open**

- A session first sent before the device has ever read its ICCID gets a different `mid` when resent after the first read. This can happen once in a device's life.
- A SIM swap rewrites the parameter page, which also holds the serial ID and secret key (ISS-20, existing behaviour of every parameter write).
- Command-response payloads have no `mid`.
- Meta `ts` stays the time of the first attempt; a meta that waits hours for a PUBACK reports that older time. If the first attempt had no epoch yet, `ts` stays device time even after the epoch is synced.
- Without an epoch, two boots that send their first meta at the same device time with the same counters would get the same mid. The payloads would then also be identical.
- Simulation: MID-01, MID-02 (meta), MID-03 (errors) in `qa/sim/tests_dbg.inc`.
- The store-full aggregate record (D-08) has its own formula: the session formula on its fields, then both energy sums. This was not in your spec and needs your agreement and the backend owner's.

### D-05 Store ends below the option-byte page

**Before:** `COOK_SESSION_MAX_ADDR 0x0001FF00`, 1,420 slots. Slots 1,382 to 1,419 lay in the option-byte page (from `0x0001FC00`), which the erase routines skip. They could be written once and never erased.

**Now:** `COOK_SESSION_MAX_ADDR 0x0001FBFF`, 1,382 slots. Base address unchanged.

**Why this way:** moving the base is not allowed, so the only fix is to stop short of the page. 38 slots (2.7%) are given up. A unit that already holds records above the new limit ignores them; they cannot be erased by any firmware.

Simulation: R-06 (74 writes onto non-erased flash on 1.1.3.1, 0 on this tree).

### D-06 Delete by marking, erase only empty pages, count by scanning

**Before**

- Deleting uploaded sessions compacted the store: each affected page was read to RAM (heap), erased and rewritten. A power cut between erase and rewrite lost every session in that page.
- The session count lived in one flash word that was rewritten by erasing its page. If power failed there, the word read as -1, was set to 0 at boot, and every stored session was orphaned.
- A record was written first word first, so a power cut left a slot that looked valid but held partial data.

**Now**

- Each slot is FREE (all five words erased), LIVE (pan `L`, `R` or the aggregate marker) or DEAD (anything else).
- A record is deleted by programming its first word to 0. Flash can clear bits without an erase, so no page holding other sessions is touched.
- A page is erased only when no live record uses it (`cook_reclaim()`), from the top down. A power cut during that erase loses nothing.
- A record is written with words 1 to 4 first and the pan word last. It becomes LIVE only when complete. A half-written slot found later is retired, not reused.
- The count is taken by scanning the store at boot (`cook_scan()`). The counter word is still written for tools and older firmware, but no decision depends on it.
- The heap buffer for compaction is gone.
- Callers are unchanged: "session index" still means position among the live records, oldest = 0.

**Why this way:** the first 1.1.4 attempt kept erase-and-rewrite and the simulation showed up to 4 of 6 sessions lost when power was cut at each flash operation after a PUBACK (T2-03). With marking there is no moment at which live data exists only in RAM. Records written by 1.1.3.1 read the same way, so sessions stored before an update are still uploaded.

**What it costs / open**

- Dead slots count as used until their page is erased. With newest-first upload (D-07) the dead slots are at the top and are reclaimed at once. In `essential` mode, sessions stored during the wait sit above the deleted ones, so the deleted slots are reclaimed only when those later sessions are gone too. Capacity is lower for that period.
- Reads walk the slots to find the n-th live record. With 1,382 slots this is a few thousand flash reads per chunk at most. Not measured on the MCU.
- Programming an already programmed word to 0 must be confirmed on the HT32F54253 itself. The simulation models flash as "a write can only clear bits"; the real part must agree.
- One operation still erases a page with live data: updating the store-full aggregate (D-08).

### D-07 Upload newest first

**Before:** oldest first, from `payloadOffset`.

**Now:** the chunk is the last `num_cooking_blocks` records, listed newest to oldest. After the PUBACK exactly those records are deleted (`g_cook_chunk_start`, `g_cook_chunk_size`). The `offset` argument of `sendCookingSessionsChunk()` is ignored. A record that is neither a session nor the aggregate is dropped so the upload cannot stall on it.

**Why this way:** you defined LIFO as "latest stored block first". It also fits D-06: deleting from the top frees whole pages straight away. Sessions stored while a publish waits land above the chunk and are kept.

**What it costs:** on a device with a long backlog and a poor link, the oldest sessions wait longest. The backend already re-dates blocks older than 70 days, so very old sessions arriving last should be checked against that rule.

### D-08 Store full: aggregate in the last slot

**Before:** `closeSession()` overwrote the last slot with the new session. The previous record there was lost, and at the old limit the page being erased was the option-byte page (hardfault in simulation R-07).

**Now:** `cookStoreFullFold()` turns the last slot into an aggregate marked by pan `'A'`. Every further session is added to it. The record keeps its 20-byte layout with fields reused:

| Field | Meaning in an aggregate |
|---|---|
| `onT` | total seconds |
| `offT` | number of sessions |
| `pwr` | average power in watts |
| `Ag` | sum of configured energy, Wh |
| `Vg` | sum of measured energy, Wh |

On upload the aggregate is sent alone as a `CookAgg` message, then normal chunks continue. If it grew while its publish was waiting, only the part that was sent is removed (`cookAggKeepRemainder()`).

**Why this way:** you ruled out overwriting ("fold new data into the last block in essential mode, never overwrite it"). A distinct pan value was the suggested marker (U-10) and needs no format change. Reusing `CookAgg` means the backend already knows the message shape.

**What it costs / open**

- Each fold erases and rewrites the last page from RAM with interrupts off. A power cut in that window loses the records in that page (about 51). This is the one remaining place with that exposure, and it applies only when the store is already full.
- Individual sessions folded into the aggregate lose their timestamps.
- The field reuse and the `mid` for this record (D-04) are implementation choices that the backend owner has not seen.

Simulation: R-07 (1,384 of 1,384 sessions accounted for).

**Superseded in part by D-16 (2026-12-16):** the aggregate no longer sits in the last slot and the fold no longer erases a store page; the payload behaviour above is unchanged.

### D-09 Firmware update guards

**Before:** `update()` started as soon as the stove was off. The bootloader erases the whole application area, which includes the session store, so un-uploaded sessions were lost on every update. `fileSwitch()` rebooted into the bootloader if a `.hex` file existed, whatever its content. The bootloader erases the application before it reads the file, so a truncated download left no application.

**Now**

- `update()` returns while any publish is waiting (so the `fw` response gets its result), and while any session is stored or being uploaded. The update waits for a later stove-off.
- `otaFileLooksComplete()` runs before the reboot: file size at least 20,000 bytes (`AT+FSATTRI`) and the Intel HEX end-of-file record `:00000001FF` in the last 48 bytes (`AT+CFTRANTX`). Three attempts.

**Why this way**

- **This guard is not the required design and is to be replaced.** The requirement (REQ-10, S-06, confirmed by Sagar on 2026-12-11) is: first take a backup of the stored cooking blocks, then run the OTA update. The backup goes to the GSM module file system, encrypted with a key derived from the device secret key, and is uploaded from there after the update. The tree instead holds the update back until the store is empty, which was the "simpler alternative" in the brief. That was chosen during implementation because it needs no cipher, no key handling and little flash, but it was not agreed. The backup is not implemented.
- The file check is the part of image verification that works with the bootloader already in the field. It catches the truncated download, which is the failure that cannot be recovered from.

**What it costs / open**

- This is not IAP security. Line checksums and a whole-image digest are not checked. A complete but corrupted file still passes. You asked for IAP security on priority; it is not in this tree and needs your decision on scope.
- Until the backup flow replaces the guard, an update can be held back indefinitely on a device that cannot empty its store: uploads backing off for lack of PUBACK, `sendCookingSessions` set to false, or in `all` mode a remainder smaller than `numCookBlock` if that path does not drain (ISS-10, not checked). Backup then update removes this, because the update no longer depends on the store being empty.
- Open for the backup flow: the cipher (U-18: ChaCha20 or AES-128-CTR with an integrity tag, subject to code size), and a check that the update file clean-up and modem FOTA leave the backup file alone.
- The file name `eCook3_OTA_TEST1.hex` is fixed in the check, as it is in the bootloader.

Simulation: R-08, R-09, T3-01, T3-02.

---

## 5. Behaviour, commands and tooling

### D-10 `once` = one completed connection per UTC day

**Before:** `CONN_ONCE` connected on every session.

**Now:** when an MQTT session is closed with nothing left to upload, the UTC day (`epoch / 86400`) is recorded. `mqttConnectAllowed()` and `connect()` refuse a new connection on the same day. Without a valid synced epoch nothing is blocked, so the device behaves as `on_demand`.

**Why this way:** your definition, with the defaults proposed in U-11: UTC day, and only a completed upload uses up the day. The day is kept in RAM only, so after an MCU reset the next session connects again. Storing it would cost a parameter-page write per day in the page that holds the serial ID.

**Open:** UTC versus local day is still your call.

**Revised 2026-12-15 (test report finding F1, Sagar's instruction).** In the 12-14 test report, "once" uploaded only when a meta payload was also due. Without a valid epoch it fell back to `on_demand`. Both are replaced:

- The day's sequence starts as soon as the day's connection is up. It sends meta only if due, then queued errors, then every stored block. `metaPayloadDue()` no longer gates it.
- The day counts as done at the moment the last stored block is acknowledged (`onceMarkDone()`). If the stove goes off, the link drops or publishes keep failing before that, the next stove ON connects again.
- After the day's upload the link stays open while the stove is on, so OTA commands still arrive, and closes at stove OFF. Nothing more is uploaded in it. Sessions closed after the upload wait for the next day.
- With a valid epoch, the device is blocked for the rest of the UTC day of completion. If the upload completed on device time and the epoch was synced later, the completion day is worked out as `epoch_time - (mono_time - once_done_mono)`.
- Without a valid epoch (device time), the device is blocked for 24 h after completion. The 24 h are measured on the new `mono_time` (`BFTM0.c`): seconds since boot, corrected after deep sleep in `TouchFunction.c` like `epoch_time`, and never set to an epoch. `device_time` cannot be used because it stops during deep sleep.
- Still RAM only: an MCU reset allows one more connection that day.

Simulation: R-11, T4-04 (24 h on device time, using `fw_add_mono`), T8-05, T8-10.

**Also 2026-12-15.** F2: `UART0_msg_feed()` now counts brace depth outside JSON strings, so `{"ty":..,"cid":..,"data":{..}}` and multi-line commands are framed whole. A `\n+` (URC) inside an open object drops it. `UART0.c` is shared with the IAP build, so the IAP binary built from this tree changes again (section 6 item 4). F4: `metaFreqHz` is limited to (0, 1] Hz and rounded to whole seconds (at most 86400). Simulation: T7-00, T7-15.

### D-11 QoS as a runtime parameter

**Now:** new field `mqtt_qos` in `RuntimeParams`, default 1. Set by the new command `{"ty":"qos","cid":n,"qos":0|1|2}` or by key `qos` in `pu`. The response carries the full parameter set, where `qos` is the value in use. Telemetry publishes build `AT+CMQTTPUB=0,<qos>,60` from it; an out-of-range stored value falls back to 1. The response to the `qos` command itself is sent at QoS 1.

**Why this way:** stored with the other parameters so it survives a power cycle and is reported by `rp`. Both a dedicated command and a `pu` key exist because the request named a command while every other parameter goes through `pu`.

**Open**

- With QoS 0 there is no PUBACK from the broker. D-01 then depends on the modem still printing `+CMQTTPUB: 0,0` once the packet has left. Confirm on the A7682E before using QoS 0 in the field; otherwise every publish would time out at 65 s.
- QoS 2 must be confirmed against AWS IoT Core before it is offered. To my knowledge AWS IoT Core does not support QoS 2; if that still holds, the command should reject 2.

### D-12 E0 only after 5 s

**Before:** error code 0 (no pan) from the power board was shown at once, beeped, set `left.error` / `right.error` and closed the session.

**Now:** every reader of the error byte goes through `stoveErrCode(plate)`. Code 0 is returned as 8 (no error) until it has lasted `E0_DELAY_MS` (5,000 ms) without a break. All other codes pass through at once.

**Why this way:** one function in front of the raw byte means display, buzzer, session logic and error reporting all see the same value. A delay added at only one of those places would leave the others reacting immediately. `ERROR_STATE_THRESHOLD` is untouched.

Simulation: R-10 (pot lifted 3 s: no E0, one session), T4-08.

### D-13 PB2 5 V detect

**Now:** if PB2 has been seen high on this board since boot and then stays low for 50 main-loop passes, `turnOff` is set. The existing I2C check is unchanged and remains the main detection.

**Why this way:** legacy boards have no signal on PB2. A pin that floats high or is tied low must never switch the stove off. Requiring a high level first means a tied-low pin never arms the check; requiring 50 low passes filters glitches. This answers U-14 (how to tell new from legacy boards) without a hardware version flag.

**Open:** a legacy board where PB2 floats high and later drifts low would arm and trigger. Check the pin state on a legacy board with a scope.

Simulation: T5-01/02 (219 ms to UI off with PB2, 1,170 ms on legacy).

### D-14 Debug mode

**Now (2026-12-11):** replaced by `dbg -1` / `dbg -0` with categorised lines and a non-blocking writer. See `eCook3_1.1.4_debug_mode_spec.md`, section 10 (as built). The flag is in RAM and is off after every reset.

**Why this way:** the tap is a function pointer in `UART0.c` that is NULL unless the application sets it, so the bootloader build carries one pointer and three `if` checks and prints nothing. RAM only, so a unit cannot leave the bench with debug output on.

### D-15 Static-analysis clean-up

The cppcheck report for the application now shows 0 findings. Most edits are renames of shadowed variables, removed dead code and format-specifier corrections (`%u` for the serial ID, with buffers enlarged from 10 to 11 bytes for a 10-digit serial plus terminator). Four are real fixes:

| File | Fix |
|---|---|
| `cli.c` `asciiToBinary()` | Hex prefix test compared character 0 twice, so `0x..` was never recognised. Output value is now zeroed first. |
| `cli.c` | `sscanf("led -c%d %s", ..., &col)` wrote a string into a single `char`. Now `%c`. |
| `buzzer.c` | `Buzzer_Init(0)` divided by zero. A zero frequency now means 2,000 Hz. |
| `TouchFunction.c` | Key-enable mask shifted an `int` by up to 31 bits. Operands are now `u32`. |

Four suppressions were added, each with its reason in the comment (`I2C0.c`, `I2C1.c`, `IAP/BFTM0.c`, `cli.c`).

### D-16 Flash wear for a 10-year life (2026-12-16)

Spec: `eCook3_1.1.4_store_full_and_flash_wear_spec.md`.

**Before:** writes restarted at slot 0 and `cook_reclaim()` erased emptied pages after every delete, so page `0x19000` was erased about once per upload. The counter word at `0x18C00` was rewritten (page erase) after every store and every delete. Once the store was full, every fold erased and rewrote the last store page (D-08). At 20 sessions a day each of these pages passes 10,000 erases in well under 10 years (73,060 to 146,000).

**Now**

- Ring store: new records go after the newest one and wrap; a page is erased only when the write position needs it and only if no live record overlaps it. Boot finds the position from the FREE slots, which only exist between the newest and the oldest record. A full 1.1.3.1 store (no FREE slot) is read in slot order.
- Store-full aggregate in the old counter page as an append-only journal (`'A'` snapshot, `'T'` none, `'E'` erase-ahead in progress), presented by the index API as the newest record. The aggregate starts with the first session that does not fit; no raw record is folded.
- Counter word retired; `storeFailedEraseRest()` removed; aggregate acknowledged by `Delete_Aggregate()` / the remainder instead of its index.
- `linker.lin`: `AP 0x00003000 0x00015C00`.

**Why this way:** keeps the store address, record format and IAP unchanged, and reads older stores as they are. One extra page was available (the counter page); a second, which a fully power-safe journal would need, is not.

**What it costs / open**

- A power cut inside a journal compaction (once per 51 journal writes) can lose the aggregate, not raw records (WR-06: 6 of 24 cut positions).
- After a partial LIFO drain, deleted slots that share a page with a live record are reused only when that page empties.
- Params page `0x2C00` (serial, key, params) not changed: `lb` costs two erases, each risking the serial and key. Open (spec decision 3).
- Not built in Keil; size to be confirmed from `HT32.map`.

Simulation: WR-01 to WR-12 (35 checks pass); worst store page 14 erases in 20,000 sessions, journal 98 erases in 5,000 folds. Full suite 459 passed / 30 failed, same 30 as before.

### D-17 Essential mode is not held back by `numCookBlock` (decided by Sagar 2026-12-17)

**Before:** with `always_on` and `on_demand`, the upload started only when the store held `numCookBlock` blocks, in both payload modes. In essential mode one `CookAgg` covers every stored block, so the threshold only delayed data: `numCookBlock` 10 with 3 blocks stored sent nothing. `once` already sent whatever was stored.
**Now:** essential mode starts the upload at 1 stored block in every strategy. `all` mode keeps `numCookBlock` as its chunk size and threshold (T8-08 unchanged).
Simulation: ESS-01 to ESS-06 (essential x always_on / on_demand / once, below ncb and full store with folded aggregate).

### D-18 OTA parameter update reliability

Spec item "Firmware OTA parameter update reliability and functionality" had no failure description (handover U-03). Bench simulation of every `pu` path found three defects, now fixed:
1. A rejected `pu` left the earlier options changed in RAM, and a `keepAlive` among them still forced a reconnect. Now `g_params` and the two "changed" flags are restored when any option is rejected or the flash write fails (PU-01).
2. `json_get_int()` took `"abc"` as 0, `"5x"` as 5 and 600.9 as 600, and reported `ok:true`. Now only whole numbers and digit strings are accepted (PU-02; T7-15 items 8.1 and 8.4 changed from KNOWN to fixed).
3. A response that could not be written, or whose `+CMQTTPUB` failed, was lost (the `rp` after a `keepAlive` change was dropped by the reconnect). Now the last response is kept and resent by `respRetryService()`, 3 sends in all, one slot (PU-03, PU-04).

### D-19 SMS on the SIM (SMS-08)

**Before:** the sweep set `AT+CPMS="ME","ME","ME"` and read only modem memory. A76XX factory default is `"SM","SM","SM"`, so an SMS that arrived before the first 1.1.4 sweep (new unit, or a field unit just updated from 1.1.3.x) stayed on the SIM unread.
**Now:** each sweep reads `"SM"` (storage kept on `"ME"`), then `"ME"`, sharing the 5-per-sweep budget. A SIM without SMS storage answers ERROR to the first `CPMS` and that pass is skipped.

---

## 6. Changes in the tree that need a decision before commit

These are in the diff but are not explained in the 1.1.4 documents. Items 1 to 3 must not reach a build for any other unit.

| # | Change | Risk | Suggested action |
|---|---|---|---|
| 1 | `eCooker.c`: `Emulated_EEPROM_Write_Serial_ID(298851081);` at every boot | Every unit flashed with this build takes the same serial: same MQTT client ID, same command topic, same `mid` space | Remove before commit. Bench-only |
| 2 | `eCooker.c`: firmware string is `"1.1.4_cl_t1"` | Documents say `1.1.4_t1` and `1.1.4_t5`. The build cannot be matched to a test record | Set one agreed string per build |
| 3 | `ht32_touchkey_conf.h`: `KEY12_EN` and `KEY13_EN` changed from 1 to 0 | Two touch keys disabled. No reason recorded | Confirm intended (board variant?) or revert |
| 4 | `project/IAP/main.c`, `IAP/BFTM0.c`, shared `utilities/UART0.c` changed | The bootloader binary built from this tree differs from the one in the field, against the "IAP stays unchanged" rule. In `IAP/main.c` the watchdog restart after `NVIC_SystemReset()` was removed (unreachable) and `len` became unsigned | Keep flashing the released bootloader binary, or rebuild, confirm it fits 12 KB and retest. Do not mix |
| 5 | `RTC.c` `checkShutoff()`: `? 1 : 1` became `? 1 : 3` | **Resolved 2026-12-17.** `? 1 : 3` is correct: single plate uses id 3 on bus 0 in every other stop path and in the level command (STP-01), so the old `? 1 : 1` was the defect. The real STP-02 failure was the next line, `I2C1_Tx_Data[0] = 3`: the R board on a dual stove got id 3 instead of 1 at the 2 h shut-off. Now 1, as in its level command | Confirm on a dual-plate stove that the R plate stops at the 2 h shut-off |
| 6 | `RTC.c` `__init__RTCEpoch()`: an `if` was replaced by a bare block with a comment that the condition was already checked above | Correct only while the earlier check stays in place | Review once |
| 7 | `MDK_ARMv5/RTE/_HT32/RTE_Components.h` now defines `RTE_DataExchange_JSON_cJSON`; `.uvguix`, `.uvmpw`, `IAP.lnp` changed | Keil workspace state, not design | Leave the `.uvguix.*` files out of the commit; check the cJSON pack entry is wanted |
| 8 | `IAP/main.c`: record checksum is now stored in the record but still not verified | No change in protection. Already on your to-do list | Decide with IAP security scope |
| 9 | All 37 files are saved with CRLF; the commit holds LF | The commit diff would show 16,327 added lines and hide the 1,241 real ones | Add `* text=auto` (or `eol=crlf` for sources) in `.gitattributes`, or convert back, before committing |

---

## 7. What is not verified

- No Keil build. Code size was estimated on 2026-12-06 at about +5.2 KB against 9.6 KB free. The session-lost handling, QoS command and UART changes dated 2026-12-09 came after that estimate.
- The simulation results in `qa/sim/results/` (78 checks passed, soak 481 of 481 sessions delivered) are dated 2026-12-06.
- Re-run 2026-12-11 on the tree with debug mode and meta/error `mid`: 116 checks, 107 pass, 9 fail (T1-03, T1-10, T1-11, T1-15, T1-18, T2-01, R-06, R-07, T5-05). All 9 come from section 6, item 1: the fixed serial is programmed over the serial the simulation writes, so `sn` differs from the test's reference and the word is a write onto non-erased flash. With that one line disabled all 116 pass. Same 9 failures before the 2026-12-11 changes. Running the simulation needs `vm.mmap_min_addr=0`; some sandboxes refuse page 0 even then.
- Nothing has run on a stove or a real A7682E. Section 6 of `eCook3_1.1.4_reproduce_and_verify.md` lists what only hardware can show.

## 8. Not implemented

IAP security inside the bootloader, encrypted pre-update backup, daily connection log, battery state, SMS commands, KI-01 to KI-06 re-assessment, README and CHANGELOG entries.

## 9. Actions

1. [ ] Settle section 6, items 1 to 5 and 9.
2. [ ] Re-run the simulation on the current tree and save the result.
3. [ ] Keil build of the application; record the image size.
4. [ ] Decide: released bootloader binary or rebuilt one (item 4).
5. [ ] Hardware checks: programming a word to 0 on the HT32F54253 (D-06); `+CMQTTPUB` behaviour at QoS 0 (D-11); PB2 level on a legacy board (D-13).
6. [ ] Your decisions: aggregate record format and its `mid` (D-08, D-04); UTC day for `once` (D-10); QoS 2 allowed or rejected (D-11); cipher for the pre-update backup (D-09); IAP security scope.
7. [ ] Implement backup of cooking blocks to the modem file system before OTA, with upload of the backup after the update, and remove the "store must be empty" guard (D-09).
8. [ ] Tell the backend owner about `mid`, newest-first order and the `CookAgg` message that can now arrive in `all` mode.
