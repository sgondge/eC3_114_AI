# eCook3 firmware 1.1.4: build stages and device test plan
Date: 2026-12-06 | Baseline: v1.1.3.1 (`7be54d2`) | Companion to `eCook3_1.1.4_handover_brief.md` (REQ/ISS/S/U IDs refer to that document)

Status: draft for review. Nothing here has been run. Steps marked (confirm) depend on equipment or backend access that has not been confirmed.

---

## 1. Approach

1.1.4 is built in five test builds. Each build is flashed to a real stove and must pass its tests before the next one starts. Publish/ACK comes first because every later feature depends on it, and debug output comes with it because it is the main way to see results on the device.

| Build | FW string (proposed) | Content | Brief IDs |
|---|---|---|---|
| T0 | `1.1.3.1` | Unchanged baseline rebuilt from source. Proves the toolchain and records baseline behaviour. | — |
| T1 | `1.1.4_t1` | Debug mode (CLI, RAM flag). One publish/ACK path for all payload types: marked sent only on `+CMQTTPUB`. `mid` on payloads. | REQ-01…04, REQ-17, S-01, S-02 |
| T2 | `1.1.4_t2` | Storage: option-byte page fix, LIFO upload, erase after ACK, store-full aggregate. | REQ-05…09, REQ-29, S-03…05 |
| T3 | `1.1.4_t3` | OTA: image check in AP before reboot, new IAP with verification, encrypted backup to modem FS and upload after update. | REQ-10, -11, -14, -15, S-06, S-08 |
| T4 | `1.1.4_t4` | "once" per day, essential-mode checks, E0 5 s delay, QoS command, daily connection log, battery state. | REQ-12, -13, -16, -18, -19, -21 |
| T5 | `1.1.4` | PB2 check, KI re-assessment fixes, docs, API key removed from source. Release candidate. | REQ-20, -24, -27, ISS-18 |

Deferred, not tested here: SMS and OTA commands (REQ-31). ed25519 (REQ-28) only if flash space remains.

Test FW strings use the form `1.1.4_t1` (decided 2026-12-06). They reach the backend in `devID.FW`. Work happens on git branch `fw_1.1.4`.

**Size gate for every build.** AP image must end below `0x18C00` (baseline ends at `0x16694`, 9,580 bytes free). IAP must stay within 12 KB (`IAP_CODE_SIZE`). Record flash and RAM from the map file for each build.

---

## 2. Test setup

| Item | Use | Notes |
|---|---|---|
| Stoves | At least 2 single-plate and 1 dual-plate; at least 1 legacy board (no PB2 5V detect) and 1 new board | Board mix (confirm) |
| SIMs | 1 Onomondo (ICCID prefix `894573`), 1 Aeris | Onomondo unit gives SIM-level traces |
| e-Link32 Pro ICP | Flash combined hex (IAP + AP) | Needed for new-IAP tests and recovery |
| USB-UART on USART1, 115200 | Debug output, CLI, GSM bridge (`gsm -b1`) | Log to file with timestamps |
| AWS IoT MQTT test client | Subscribe to `usage-raw-data-topic-prod`, `device-retry-topic`, `resp/<serial_number>`; publish commands | Available (confirmed 2026-12-06) |
| MongoDB / backend read access | Check what was ingested, CBID/DDID outcome, `mid` | Access (confirm) |
| RF attenuation | Shield bag or removable antenna, to cause missed PUBACKs and poor signal | |
| Switched mains outlet | Mains loss during cooking, upload and OTA | |
| Battery variants | Charged, low, and battery disconnected | For battery tests |
| HTTP server for OTA files | Good hex, truncated hex, corrupted hex, wrong-size file | |
| Old-version units | One each on 1.1.0, 1.1.1, 1.1.2, 1.1.3, flashed from `RELEASE/Archives/` | For upgrade-path tests |

**Session generator.** `cook -d N` in the factory CLI writes N dummy sessions. Use it to fill the store quickly. Check that it uses the same write path as real sessions before relying on it for T2.

**Evidence for every test.** USART1 log, the MQTT messages received (with time), the stored session count before and after (`cook -n`), and for Onomondo units the data used.

---

## 3. Build and flash procedure

1. Build AP and IAP in Keil µVision 5 (or the VS Code task that calls `.vscode/keil-build.ps1`). Compiler: ARM V5.06 update 7 (build 960).
2. Check the size gate (§1).
3. Bench flash: combined hex with e-Link32 Pro ICP.
4. Field-path flash: AP-only hex through the `fw` command. Every build from T1 onward must also be installed this way at least once, on a unit running the **old** IAP.
5. Record: build name, commit, hex sizes, map-file flash/RAM, unit serial, IAP version on the unit.

---

## 4. T0: baseline

| ID | Test | Steps | Pass |
|---|---|---|---|
| T0-01 | Rebuild matches release | Build AP from `7be54d2`. Compare with `RELEASE/eC3_1131_AP_23092026.hex`. | Same size (79,508 bytes, `0x3000`–`0x16693`); ideally identical content. Any difference explained. |
| T0-02 | Baseline behaviour log | Cook 3 short sessions, switch off, let it upload. Capture USART1, MQTT and data used. | Log kept as reference for later builds. |
| T0-03 | Reproduce the blue behaviour | With MQTT connected and sessions stored, attenuate RF right after the publish command so the PUBACK is lost, then restore. Repeat for meta (power-cycle to make meta due). | Record whether the same cooking chunk or meta is re-sent, how often, and the stored count. This is the "before" measurement. |
| T0-04 | Baseline OTA | Run `fw` with the 1.1.3.1 AP hex 5 times. | Record success count and duration per attempt. |

---

## 5. T1: publish/ACK, `mid`, debug mode

| ID | Test | Steps | Pass |
|---|---|---|---|
| T1-01 | Debug mode on | Enter factory mode (0 + Boost from OFF), enable debug from the CLI, leave factory mode, cook. | Every AT command and connection state change is printed on USART1. |
| T1-02 | Debug mode clears on reset | Reset the MCU. | No debug output until enabled again. |
| T1-03 | Normal cooking upload | 4 sessions, `numCookBlock` 2, good signal. | 2 messages; each acked once; stored count returns to 0; no repeat. |
| T1-04 | Meta marked sent only on PUBACK | Make meta due. Block RF after `AT+CMQTTPUB` returns `OK` but before `+CMQTTPUB: 0,0`. Restore. | Meta is not marked sent; it is sent again once, then acked; after the ack it is not sent again until the interval elapses. |
| T1-05 | Meta not repeated after reset | After an acked meta, reset the MCU and reconnect. | Exactly one meta is sent after the reset (rule: once per boot, decided 2026-12-06), marked sent on its PUBACK, then not again until the interval elapses. |
| T1-06 | Cook PUBACK lost | As T1-04 for a cooking chunk. | Chunk stays in flash; re-sent with the **same** `mid`; erased after ack; backend shows one block. |
| T1-07 | ACK attribution across payload types | Arrange meta, error and cooking payloads due together; send a `pu` command at the same time. | Each payload is marked sent only by its own `+CMQTTPUB`. No cooking chunk is erased by another payload's ack. |
| T1-08 | Publish error result | Cause `+CMQTTPUB: 0,<non-zero>` (for example disconnect at broker, confirm method). | Treated as not sent; retried; no erase. |
| T1-09 | No endless repeat | Keep PUBACK blocked for 30 minutes with sessions stored. | Retries are bounded and backed off; device stays usable (touch, cooking); data kept; no reset loop. |
| T1-10 | `mid` present and correct | Capture payloads. Recompute `mid` off-device from serial, ICCID, `onT`, `offT`, `pwr` watts, `pan`. | `"mid":"<decimal>"` is a string; value matches the reference calculation for session, chunk and aggregate. |
| T1-11 | `mid` stable | Re-send the same session (T1-06), and reset between send and re-send. | Same `mid` each time. |
| T1-12 | `mid` differs | Two plates in the same second; two devices with the same timing. | Different `mid`. |
| T1-13 | ICCID frozen | Read stored ICCID; power-cycle; block ICCID read (SIM briefly out, confirm method). | `mid` still uses the stored ICCID. |
| T1-14 | SIM swap | Fit a different SIM. | Stored ICCID updates; new `mid` values use it. |
| T1-15 | ICCID unknown | Unit that has never read an ICCID (fresh flash, no SIM). | Hash uses 0; payload still published when a SIM is fitted later; behaviour of sessions recorded before the first read is noted. |
| T1-16 | Backend ingestion | Check MongoDB and the SQL tables for T1 payloads. | Payloads accepted with the extra `mid` field; CBID/DDID still work. |
| T1-17 | Sleep during ack wait | Switch the stove off immediately after a publish. | Device does not sleep until the result arrives or times out; no lost ack. |
| T1-18 | Command handling during upload | Send `rp` while a cooking publish is pending. | Command is answered after the publish completes; not lost. |

---

## 6. T2: storage

| ID | Test | Steps | Pass |
|---|---|---|---|
| T2-01 | LIFO order | Store 6 sessions with distinct times; upload. | Newest sessions arrive first. |
| T2-02 | Erase only after ack | Block the ack on the second chunk. | First chunk erased, second kept; count correct; nothing else lost. |
| T2-03 | Power loss during erase | Remove all power (mains and battery) during the erase after an ack. Repeat 10 times. | No hardfault loop; count is valid at boot; at most the acked chunk is re-sent, with the same `mid`. |
| T2-04 | Fill to capacity | Fill the store with `cook -d`. | Count stops at the new limit; no write at or above `0x1FC00` (check with a flash read-back). |
| T2-05 | Option-byte protection | On a unit with option-byte protection enabled: fill, full erase (`gsm -e`), partial delete after ack. | No hardfault. |
| T2-06 | Store-full aggregate | With the store full, cook 3 more sessions. | The last block is updated as an aggregate; no older block is overwritten; totals equal the 3 sessions. |
| T2-07 | Aggregate publish and return | Reconnect after T2-06. | Firmware publishes the aggregate in essential format by itself, then continues with normal chunks; `payloadMode` parameter is unchanged afterwards. |
| T2-08 | Drain a full store | Upload from full to empty. | All blocks arrive once; count 0; total energy matches what was stored; no blue behaviour. |
| T2-09 | Migration from 1.1.3.1 | Unit on 1.1.3.1 with stored sessions, including a count above the new limit; OTA to T2. | Agreed migration rule holds; no hardfault; sessions below the limit are uploaded. |
| T2-10 | Plate count kept | Check the plate number after erase, full store and OTA. | Unchanged. |
| T2-11 | Long run | 200 store/upload cycles with random ack loss (script or manual batches). | No stuck state; count always valid; no duplicate `mid` accepted twice by the backend. |

---

## 7. T3: OTA, IAP security, backup

Run every OTA test on two units: **old IAP + new AP** (the field case) and **new IAP + new AP**.

| ID | Test | Steps | Pass |
|---|---|---|---|
| T3-01 | Good image | `fw` with a valid AP hex, 20 times per unit. | 20/20 succeed; duration recorded. |
| T3-02 | Truncated file | Serve a hex cut short. | AP rejects it before rebooting into IAP; current firmware keeps running; failure reported. |
| T3-03 | Corrupted file | Flip bytes in one HEX line (checksum wrong). | As T3-02. With new IAP only: if the check is bypassed, IAP also rejects it. |
| T3-04 | Wrong image | Valid HEX that is not an eCook3 AP image (confirm how the image is identified). | Rejected. |
| T3-05 | Download interrupted | Block RF during the HTTP download; restore. | Retries; no reboot into IAP without a verified file. |
| T3-06 | Mains loss during download | Switch mains off mid-download. | Device recovers on next power-up; old firmware runs; OTA can be re-triggered. |
| T3-07 | Power loss during flashing | Remove all power while IAP is programming. Repeat 5 times at different points. | On power-up IAP completes the update from the modem file; no dead unit. |
| T3-08 | Modem does not start in IAP | Use `IAP_TEST_FAIL_GSM_POWER` (new IAP build). | Falls back as designed; no brick. |
| T3-09 | IAP fault hooks | `IAP_TEST_FAIL_AT_CMD`, `IAP_TEST_FAIL_CHUNK_N`, `IAP_TEST_FAIL_FLASH_WRITE`, `IAP_TEST_FAIL_NO_EOF`. | Each ends in recovery, not in a dead unit. |
| T3-10 | New IAP size and boot | Flash the new combined hex. | IAP ≤ 12 KB; normal boot; serial ID, secret key and runtime params unchanged. |
| T3-11 | Backup written | Store 10 sessions; trigger `fw`. | Encrypted backup file exists on the modem FS before reboot; content is not readable as plain records. |
| T3-12 | Backup uploaded after update | Let the update finish. | New firmware reads the file, publishes all 10 sessions with the same `mid` values they had before, deletes the file after the acks. |
| T3-13 | Backup survives failure | Make the OTA fail after the backup (T3-02). | Sessions still in flash; backup file removed or reused without duplicates. |
| T3-14 | Backup with no ack | Block acks after the update. | Backup file is kept until acked; no data loss; no repeat storm. |
| T3-15 | Modem files intact | After 5 OTAs, check `cacert.pem`, `clientcert.pem`, `clientkey.pem`. | Present; MQTT still connects. |
| T3-16 | Upgrade paths | OTA to the T3 AP from 1.1.0, 1.1.1, 1.1.2, 1.1.3 and 1.1.3.1. | Each succeeds; params and identity kept; stored sessions handled as designed. |
| T3-17 | Rollback | OTA from T3 back to 1.1.3.1. | Succeeds; device works. |
| T3-18 | Parameter update | Each `pu` key, `rd`, `rp`, `lb`; power-cycle after each. | Applied, persisted, and answered on `resp/<serial_number>` with correct values. |

---

## 8. T4: behaviour features

| ID | Test | Steps | Pass |
|---|---|---|---|
| T4-01 | "once", first session of the day | `connStrategy` = `once`, valid epoch; cook and switch off. | Connects, sends meta, errors and sessions, disconnects. |
| T4-02 | "once", second session same day | Cook again the same day. | No connection; session stored. |
| T4-03 | "once", next day | Cross the day boundary (set time or wait). | Connects once and uploads both days' data. |
| T4-04 | "once", no valid epoch | Prevent time sync. | Behaves as the default mode (`on_demand`). |
| T4-05 | "once" with failed upload | Block acks during the day's connection. | Follows the agreed rule on whether a retry is allowed the same day; data kept. |
| T4-06 | Essential mode | `payloadMode` = `essential` with each strategy. | One `CookAgg` per upload with correct totals and `mid`; sessions erased only after ack. |
| T4-07 | E0 short lift | While cooking, lift the pot for 2–3 s and replace. | No E0 on display, no beep; power level unchanged; one session continues. |
| T4-08 | E0 long lift | Lift for more than 5 s. | E0 shown and beep after about 5 s. |
| T4-09 | Other errors not delayed | Cause a different error code (for example low mains, if available). | Shown without the 5 s delay. |
| T4-10 | Error payload timing unchanged | Hold E0 past the existing threshold. | Error payload behaviour same as baseline. |
| T4-11 | QoS command | Send the QoS command with 0, 1, 2 and an invalid value. | Response on `resp/<serial_number>`; publishes use the set value; invalid value rejected; default 1 after reset to defaults. |
| T4-12 | QoS 0 and 2 publish path | Upload sessions at QoS 0 and at QoS 2. | Sent/erase rule behaves as designed for each; no stuck state. QoS 2 only if the broker supports it. |
| T4-13 | Daily connection log | Run for 2 days with several connections. | One file on the modem FS with a timestamped line per connection; file replaced on day change; size within the cap. |
| T4-14 | Battery states | Charged battery, low battery, no battery; on mains and off mains. | Reported voltage and charge/discharge state are correct in each case, including "no battery". |
| T4-15 | Data use | Normal use for 7 days on an Onomondo SIM. | Projected monthly use ≤ 1.5 MB. |

---

## 9. T5: release candidate

| ID | Test | Steps | Pass |
|---|---|---|---|
| T5-01 | PB2 on new board | Switch mains off and on. | Off/on detected faster than baseline; no false trigger. |
| T5-02 | PB2 on legacy board | Same. | Behaviour identical to baseline. |
| T5-03 | Full regression | Touch keys, power levels, boost, timer, lock, dual-plate, load balancer (`lb`), remote shutoff (`so`), 2 h and 10 min shutoffs, factory mode, deep sleep and wake. | Same as baseline. |
| T5-04 | Network recovery | No coverage for 1 h, then restore; weak signal; modem reset during upload. | Reconnects without user action; no repeated identical payloads. |
| T5-05 | Soak | 5 units, 7 days, normal cooking plus daily mains cuts. | No resets other than deliberate ones; no blue behaviour; all sessions in the backend exactly once. |
| T5-06 | Pilot | Staged OTA to a small field group covering each current version. | Agreed with the release owner (confirm). |

---

## 10. Exit criteria

| Measure | Target | Source |
|---|---|---|
| Repeated identical payloads after a broker ack | 0 in all tests | REQ-01 |
| Blue behaviour in soak and pilot | 0 units | Target 0% (current 20%) |
| OTA success on bench | 100% of valid-image attempts; 0 dead units in fault tests | Target 100% (current 50%) |
| Data use | ≤ 1.5 MB per device per month | Current 1.6–1.8 MB |
| Stored sessions lost | 0 | REQ-06, REQ-08 |
| Size | AP below `0x18C00`; IAP ≤ 12 KB | Brief §2.2 |
| Duplicate-block rate | Target not set (current 60%) | Open (U-25) |

## 11. Open points that affect tests

- `mid` fold variant for the ICCID, and `mid` for meta and error payloads (T1-10).
- Migration rule for units holding more sessions than the new limit (T2-09).
- Store-full aggregate record format (T2-06).
- Backup cipher (T3-11).
- "once": day boundary and failed-upload rule (T4-03, T4-05).
- QoS command name and whether it persists (T4-11).
- Daily log content and size cap (T4-13).
- MongoDB / backend read access for the tester (AWS IoT test client is available).
