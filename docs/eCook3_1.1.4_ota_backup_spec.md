# eCOOK3 1.1.4 — Cooking-data backup before OTA (spec)

Date: 2026-12-11 | Branch: `fw_1.1.4` | Replaces: the "store must be empty" guard described in D-09 of `eCook3_1.1.4_design_decisions.md` | Status: **approved for implementation by Sagar, 2026-12-11**

Tags: **[S]** stated by Sagar, **[V]** verified in the tree, **[C]** Claude's call (change it if you disagree), **[B]** must be checked on the bench.

---

## 1. Intent

The bootloader erases 0x3000–0x1FBFF on every `fw` update, which includes the stored cooking blocks. 1.1.4 must not lose them and must not hold the update back until they are uploaded.

- [S] Before the update, back up the stored cooking blocks to the GSM module file system, encrypted.
- [S] After the MCU boots the new application, if an encrypted backup exists, decrypt it and publish it over MQTT according to the current parameter-update (`pu`) configuration.
- [S] Once all of it is published, delete the backup from the GSM module.
- [S] Method: **restore to flash**. The backup is decrypted back into the normal session store and the existing upload path sends it.

## 2. Goals, non-goals, anti-goals

**Goals**
- No stored cooking block is lost across an `fw` update started by 1.1.4 or later.
- The update no longer depends on the store being empty.
- Restored blocks are published with the same `mid` they had before the update.
- The backup file is not readable as plain records.

**Non-goals**
- Protecting data on the first rollout. A unit running 1.1.3.1 or older does the reboot with its old firmware, which has no backup step. [V]
- `fota` (modem firmware) updates. They do not erase MCU flash; no backup is taken. [V]
- Tamper-proofing. The key and the file are on the same device; this protects the file at rest on the modem only.
- Any bootloader change. The bootloader only reads `eCook3_OTA_TEST1.hex`. [V]

**Anti-goals**
- A unit that reboots into the bootloader without a verified backup while blocks are stored.
- The same blocks restored twice and published under new identities.
- Touching `cacert.pem`, `clientcert.pem`, `clientkey.pem` or the OTA hex file.

## 3. Constraints [V]

| Item | Value | Source |
|---|---|---|
| Application flash free | about 2.3 KB (AP load region 0x152FC of 0x15C00 available) | `MDK_ARMv5/HT32/54253/List/HT32.map`, build of 2026-12-09 |
| RAM free | about 240 bytes (RAM region 0x3F10 of 0x4000) | same map |
| Record | 20 bytes per slot: `pan`, `onT`, `offT`, `pwr`, `Ag`, `Vg` | `EEPROM.h`, `EEPROM.c` |
| Store capacity | 1382 records (27,640 bytes) | `COOK_SESSION_MAX_COUNT` |
| Device secret key | 16 bytes at `SECRET_KEY_ADDRESS` 0x2C04, in the bootloader range, survives the update | `EEPROM.h` |
| Reboot point | `fileSwitch()` in `main.c`, after `otaFileLooksComplete()`, before `BOOT_MODE = BOOT_MODE_IAP` | `main.c:179–187` |
| Guard to remove | `update()` returns while `Emulated_EEPROM_Read_Cooking_Session_Num() > 0` | `main.c:226` |

**Budget for this feature [C]:** at most 1.5 KB of flash, no new static buffers above 64 bytes, stack buffers at most 256 bytes. If the build does not fit, stop and report the size; do not cut verification steps to make it fit.

## 3A. Where the usage data is read from [V]

All addresses are from `project/AP/EEPROM.h` and `EEPROM.c` on `fw_1.1.4`. They are the same as in 1.1.3.1 except the end of the store.

**What is backed up**

| Item | Value |
|---|---|
| Region | Cooking-session store, **0x00019000 – 0x0001FBFF** (`COOK_SESSION_BASE_ADDR` … `COOK_SESSION_MAX_ADDR`), 27,648 bytes |
| Slot size | 20 bytes (`COOK_SESSION_SIZE`), five 32-bit words |
| Slot address | `0x00019000 + 20 × slot`, slot 0 … 1381 (`COOK_SESSION_MAX_COUNT` = 1382) |
| Last slot | slot 1381 at **0x0001FBE4 – 0x0001FBF7**; holds the store-full aggregate when the store is full |
| Which slots | Only LIVE slots: byte 0 (`pan`) is `'L'`, `'R'` or `'A'` (`COOK_AGG_PAN`). FREE slots (all 0xFF) and DEAD slots (first word 0, or any other `pan`) are skipped. |
| Order | Ascending slot address = oldest first = session index 0 first |
| Read through | `Emulated_EEPROM_Read_Cooking_Session_Num()` for the count and `Emulated_EEPROM_Read_Cook_Session(i)` for each record. The backup code does not read the flash addresses itself. |

**Slot layout (little-endian), copied byte for byte into the backup record**

| Byte | Field |
|---|---|
| 0 | `pan` (`'L'`, `'R'`, `'A'`) |
| 1–4 | `onT` (epoch, s) |
| 5–8 | `offT` (epoch, s) |
| 9–10 | `pwr` (W) |
| 11 | 0 |
| 12–15 | `Ag` (float) |
| 16–19 | `Vg` (float) |

**About `pan`:** in every published payload `pan` is only `'L'` or `'R'` [S], and that is also all a 1.1.3.1 store ever holds. `'A'` is an internal flash marker added in the 1.1.4 tree for the store-full rule (new sessions are folded into the last slot instead of overwriting it). At most one such record exists, only in the last slot, only when the store has filled up; it is published as a `CookAgg` message and never as `"pan":"A"`. The backup has to carry it, otherwise a full store would lose its folded sessions on update.

For an aggregate record the fields mean: `onT` = total seconds, `offT` = session count, `pwr` = average power, `Ag`/`Vg` = energy sums.

**What is not backed up, and why**

| Address | Content | Reason |
|---|---|---|
| 0x00018C00 | Session counter word (`NUMBER_COOKING_SESSIONS_ADDRESS`) | Erased by the bootloader, but 1.1.4 counts sessions by scanning the store; nothing depends on this word |
| 0x00002C00 / 0x00002C04 / 0x00002C20 | Serial ID, secret key, runtime parameters (incl. frozen ICCID fold used by `mid`) | Below 0x3000, in the bootloader range; not erased by an update |
| 0x0001FF04 | Plate number / meta info | In the option-byte page (0x0001FC00 up); the bootloader erase stops at 0x0001FBFF |
| RAM | Error events, stove statistics, meta counters | Never stored in flash; lost on any reset today. Out of scope. |

**Bootloader erase range for reference:** 0x00003000 – 0x0001FBFF (`IAP_APFLASH_START` … `IAP_APFLASH_END`, `project/IAP/main.c:317`). The whole store lies inside it.

**Where the data goes back:** records are appended from slot 0 upward with `Emulated_EEPROM_Write_Cook_Session()`, so DEAD slots are not recreated and the store comes back compacted. An aggregate record (`pan = 'A'`) is the exception [S]: it goes back into the last slot (0x0001FBE4) with `Emulated_EEPROM_Overwrite_Last_Cook_Session()`, after the normal records. The store then reads as full until uploads drain it, as it did before the update.

## 4. Approaches

| Approach | Trade-off | Outcome |
|---|---|---|
| **Restore to flash** | Reuses newest-first order, PUBACK gating, `mid`, `all`/`essential`, `numCookBlock`, `connStrategy`, QoS. Needs a marker so a restore is never repeated. | **Chosen by Sagar, 2026-12-11** |
| Publish straight from the file | Closest to the original wording, but needs a second publish path with its own progress tracking; unlikely to fit in 2.3 KB. | Rejected |
| Hold the update until the store is empty (current tree) | No cipher, little code, but the update can be held back indefinitely. | Rejected earlier by Sagar: "upload first, then update" is not the design |

## 5. The basic encryption [C]

| Item | Definition |
|---|---|
| Cipher | **XTEA, 32 rounds, counter mode.** 64-bit block, 128-bit key. No tables, roughly 200–300 bytes of code. |
| File key | Derived, never the raw secret key: `Kf = XTEA_enc(secret, "EC3BKUP1") ‖ XTEA_enc(secret, "EC3BKUP2")` (two 8-byte blocks → 16 bytes). |
| Default key [S] | If the secret key at 0x2C04 is all 0xFF (not provisioned), use `secret = serial ID (4 bytes) ‖ iccid_fold_lo (4) ‖ iccid_fold_hi (4) ‖ "EC3D"`, little-endian, then derive `Kf` the same way. The ICCID value is the frozen fold in the runtime parameters (0 if unknown), which survives the update. On restore, if the check fails with the current fold, try once more with fold = 0, in case the ICCID was first read after the backup. This key can be worked out by anyone who knows the serial and ICCID, so on such units the file is obscured, not secret. |
| Counter block | 8 bytes, little-endian: `nonce` (4 bytes) ‖ `block_index` (4 bytes, starting at 0). |
| Keystream | `XTEA_enc(Kf, counter block)`; XOR with the plaintext, 8 bytes per block. Decryption is the same operation. |
| Nonce | 32 bits, new for every backup: RTC epoch when valid, mixed with `bftm0_ct`. Stored in the clear in the file header. Two backups must never share a nonce. |
| Integrity | CRC16 (CCITT, polynomial 0x1021) over the plaintext records, stored encrypted after the last record. Detects corruption and a wrong key; does not detect deliberate tampering. |
| Why not stronger | ChaCha20 or AES-CTR with a real integrity tag does not fit the flash that is left. ARC4 (in the bootloader sources) is broken and not used. |

Encrypted: the records and the CRC. Not encrypted: the 16-byte header.

## 6. Backup file

- Name: `C:/eC3_bk.bin` (working), `C:/eC3_bk.done` (restored, waiting for upload to finish). [C]
- Encoding: **ASCII hex, no line breaks.** [C] Reason: the read path (`AT+CFTRANTX` in chunks) is already proven on text by the bootloader, and the UART0 receive code is text-oriented. Cost: the file is twice the size (55 KB at most), which the modem file system can take [B].

| Offset (bytes, before hex) | Size | Field |
|---|---|---|
| 0 | 4 | Magic `EC3B` |
| 4 | 1 | Format version = 1 |
| 5 | 1 | Reserved = 0 |
| 6 | 2 | Record count `n` (1…1382) |
| 8 | 4 | Nonce |
| 12 | 2 | Serial ID, low 16 bits (sanity check) |
| 14 | 2 | CRC16 of bytes 0–13 |
| 16 | 20·n | Records, encrypted, in store order (index 0 first) |
| 16+20·n | 2 | CRC16 of the plaintext records, encrypted |

File size in characters: `36 + 40·n`.

Record content: the same six fields that `Emulated_EEPROM_Write_Cook_Session()` takes, packed as in the flash slot. The store-full aggregate (`pan = 'A'`), if present, is always the last record in the file.

## 7. Flow

### 7.1 Before the update (`fileSwitch()`)

1. Remove the store-empty condition from `update()`. Keep the `cookPublishBusy()` and `mqttPubWaiting()` conditions: a publish in flight finishes first.
2. After `otaFileLooksComplete()` returns true:
   - Delete any `eC3_bk.bin` and `eC3_bk.done` left on the modem.
   - If the store holds 0 records → go to step 4.
   - If the `fw` command carried `"usageBackup":false` (or `0`) → go to step 4 without writing anything. The bootloader erases the stored blocks (section 13).
   - Write `eC3_bk.bin`: header, then each record read with `Emulated_EEPROM_Read_Cook_Session(i)`, encrypted and hex-encoded as it is sent. Nothing is buffered beyond one record. Restart the watchdog while sending.
3. Verify: file size equals `36 + 40·n` (`AT+FSATTRI`), then read the file back in chunks and check both CRCs. Two attempts in total (rewrite once).
   - Verified → step 4.
   - Not verified [S] → **do not reboot into the bootloader and do not erase anything.** Delete the partial file, show **`Er-b`** on the 7-segment display, blinking, for 5 seconds (`writeSevenSegAscii`), three beeps, then clear the display and the update flags. The blocks stay in flash; the update is retried on the next `fw` command.
4. `BOOT_MODE = BOOT_MODE_IAP`, reset.

Write command [B]: `AT+CFTRANRX="C:/eC3_bk.bin",<len>` with the whole file streamed after the prompt. If the A7682E limits the length or does not accept a streamed body of this size, use `AT+FSOPEN` / `AT+FSWRITE` / `AT+FSCLOSE` in chunks instead. Check against the A7682E AT manual before coding.

### 7.2 After boot (new application)

Runs once per boot, when the modem first answers AT, in `STATE_ONOFF`, **before any MQTT connection or publish**.

1. `eC3_bk.done` exists → nothing to restore; go to 7.3.
2. `eC3_bk.bin` does not exist → done.
3. Pass 1, check only: read the header (magic, version, header CRC, serial), then read, decrypt and CRC every record without writing anything.
   - Fails three times → leave the file, restore nothing, try again on the next boot. Never delete a backup that could not be read. [C]
4. Pass 2, restore: for record `i` in order —
   - flash session `i` exists and is identical → skip (the store was not erased, or an earlier restore was interrupted);
   - otherwise append with `Emulated_EEPROM_Write_Cook_Session()`;
   - aggregate record (`pan = 'A'`): if the last slot already holds an identical record → skip, otherwise write it to the last slot with `Emulated_EEPROM_Overwrite_Last_Cook_Session()`.
   - Store full → stop; the remaining records are folded into the last slot by the existing store-full rule.
5. Rename `eC3_bk.bin` → `eC3_bk.done` (`AT+FSRENAME` [B]; if unavailable, write a small `eC3_bk.done` and delete the `.bin`).

Consequences:
- Update failed before the erase (bootloader fell back to the old application): every record matches, nothing is written, the file is renamed and later deleted. No duplicates.
- Power cut during pass 2: the next boot skips what is already there and appends the rest.
- Sessions cooked between boot and restore sit at the start of the store, so the compare misses and the backup is appended after them. Order is then slightly off; nothing is lost. Any record that does get published twice carries the same `mid`.

### 7.3 Upload and delete

- The restored records are ordinary stored sessions. They are published by the existing path under the current `pu` settings: `payloadMode`, `numCookBlock`, `connStrategy`, `sendCookingSessions`, `qos`; newest first; removed from flash only on `+CMQTTPUB`. [S]
- When the stored-session count reaches 0 after an acknowledged publish, and `eC3_bk.done` exists, delete it. [S]
- If `sendCookingSessions` is false the records stay in flash and the `.done` file stays on the modem until uploads are enabled and finish.

## 8. Left to the builder

- Where the code lives (a new `ota_backup.c/.h` is suggested) and the exact hook for "modem first answers AT".
- Chunk size for reading (the bootloader uses 240 with 128-byte steps; 200 characters = 5 records is suggested).
- Which CRC16 routine to reuse (`CRC.c` or the bootloader's `crc16.c`); bitwise is fine.
- Confirm `findHexFilenameInFSLS()` and the `fwDownload()` clean-up ignore `eC3_bk.*`.

## 9. Bench checks before this is called done

| # | Check | Maps to test plan |
|---|---|---|
| 1 | 10 sessions stored, `fw` sent: `eC3_bk.bin` exists before reboot, content is not readable as records | T3-11 |
| 2 | After the update the 10 sessions are published with their original `mid`; `.done` is deleted after the last ack | T3-12 |
| 3 | Update fails after the backup: sessions still in flash, no duplicates, file removed | T3-13 |
| 4 | Acks blocked after the update: `.done` kept, data kept, no repeat storm | T3-14 |
| 5 | Certificates and MQTT still work after 5 updates | T3-15 |
| 6 | Full store (1382 records): write and verify time, watchdog, modem file-system space | new |
| 7 | Power cut during restore, then boot: all records present once | new |
| 8 | Backup write forced to fail: no reboot into the bootloader, sessions intact | new |
| 9 | Map file: feature size against the 1.5 KB budget; total AP size below 0x15C00 | new |

## 10. Decisions by Sagar, 2026-12-11

1. Aggregate record is restored into the last slot.
2. Backup failure: `Er-b` blinking for 5 s, data stays in flash, no update.
3. All 1.1.4 features are to be implemented; flash and RAM are planned in `eCook3_1.1.4_memory_plan.md`. This feature's budget stays at 1.5 KB.
4. Unprovisioned secret key (all 0xFF): default key from serial ID and ICCID (section 5).
5. Rollback to 1.1.3.1 loses the backed-up blocks: accepted.
6. First rollout from 1.1.3.1 or older has no backup: accepted.

## 11. Open items (bench or A7682E manual)

1. `AT+CFTRANRX` streamed length limit and `AT+FSRENAME` on the A7682E firmware in the field [B].
2. Whether the backup file survives `AT+CRESET`, and modem file-system space next to the OTA hex (U-19) [B].
3. ~~`Er-b` rendering~~: `writeSevenSegAscii` only drew digits; rewritten to draw `E`, `r`, `b`, `-` (section 12). It had no other callers.

## 12. Implementation (2026-12-14)

Status: **implemented on `fw_1.1.4`, simulation passing, not yet built in Keil or run on a stove.**

### Where it lives

| File | Change |
|---|---|
| `project/AP/ota_backup.c/.h` (new) | XTEA-CTR, CRC16, file write / read-back, restore, once-per-boot service, `Er-b` |
| `project/AP/main.c` | `update()`: store-empty guard removed, `cookPublishBusy()` kept. `fileSwitch()`: `otaBackupBeforeUpdate()` after `otaFileLooksComplete()`; failure path shows `Er-b` and clears the update flags. Main loop: `otaBackupService()` after `update()` (skipped while an update is in progress) |
| `project/AP/Payload.c` | `cookUploadStateOk()` also requires `!otaRestoreHold()` |
| `project/AP/LEDC.c` | `writeSevenSegAscii()` draws `0-9 E r b -`, one character per digit |
| `MDK_ARMv5/Project_54253.uvprojx` | `ota_backup.c/.h` added to the AP target |
| `qa/sim/` | A7682E file writes (`AT+CFTRANRX`, `AT+FSRENAME`), fault knobs, `tests_bk.inc` (T3-11 … T3-15, BK-06 … BK-10); R-09 and T3-02 changed to the new behaviour |

### Choices made while building [C]

1. **Uploads wait for the restore.** At boot the service asks the modem for `eC3_bk.done` / `eC3_bk.bin` (`AT+FSATTRI`, any stove state, once the modem answers and no publish is in flight). While a `.bin` may still need restoring, stored-session uploads are held (`otaRestoreHold()`). The restore itself runs only in `STATE_ONOFF`; if the stove is switched on before the modem answers, the restore and the uploads wait for the next OFF. After three failed reads the hold is released and the file stays for the next boot.
2. **`.done` deletion** is checked every 60 s: store count 0 and no publish in flight. Same effect as "after the last acknowledged publish", and it also cleans up after `fr`.
3. **Reads**: 200 characters (5 records) per `AT+CFTRANTX`, mode 0 (`+CFTRANTX: DATA,<len>` header). **Writes**: one `AT+CFTRANRX` for the whole file, 20 ms pause every 240 characters, RX drained during the pauses. Both constants are at the top of `ota_backup.c` [B: tune on the bench].
4. **CRC16** initial value 0xFFFF (CCITT-FALSE). XTEA checked against the published vectors (key `00010203…0F`, plaintext `41424344 45464748` → `497DF3D0 72612CB5`).
5. **Rename fallback**: if `AT+FSRENAME` fails, a 1-byte `eC3_bk.done` is written and the `.bin` deleted only after that write is confirmed.
6. The session counter word (0x18C00) is written once at the end of a restore, not per record.
7. A new nonce is used for each write attempt (epoch XOR `bftm0_ct`).

### Size [E] — over the 1.5 KB budget

Not yet linked in Keil: the 12:15 build on 2026-12-14 ran with a project still open from before `ota_backup.c` was added, so it stopped at link (`L6218E` undefined `otaBackup*`). Reload `Project_54253.uvprojx` and rebuild.

`arm-none-eabi-gcc 13.2`, Cortex-M0+, `ota_backup.c` alone, after removing its debug-log text (Sagar, 2026-12-14): **2,942 B at `-Os`, 3,825 B at `-O2`** (was 3,323 / 4,212 with the log lines), 40 B static RAM. The `main.c` / `Payload.c` / `LEDC.c` changes add roughly 150 B. ARM Compiler 5 at `-O2` is usually between the two gcc figures. Largest stack frame: `bk_pass` ≈ 390 B (200-character read buffer), called from the main loop only.

Still about twice the budget in section 3; per memory plan rev 3 the AP image has ≈ 18 KB free at `-O2`, so it fits the image. Confirm the real number from `HT32.map` (bench check 9).

**Debug log:** `ota_backup.c` writes no log lines. With debug mode on, `main.c` still logs the file check result and whether the backup was verified (and the block count kept when it was not); the modem commands the backup sends appear in the GSM trace.

### Simulation result (host sim, `qa/sim/run.sh`)

Full suite, on the tree including the SMS-command changes and the `main.c` cast fixes of 2026-12-14: **404 passed, 40 failed**. The 40 failures are exactly the 40 that fail on that tree without this feature (bench serial line F3, strategy `once` F1, nested `data` F2, and others in the 2026-12-14 report); none new. New and changed checks all pass:

| Test | Covers |
|---|---|
| T3-11/12 | 10 blocks: `.bin` of 436 characters before the reboot, no record readable as plaintext; restored field for field with the stove off; nothing published at OFF; all 10 published once with matching `mid`; `.done` deleted after the last PUBACK |
| T3-13 | Bootloader gives up before erasing: restore writes nothing, each block published once, files removed |
| T3-14 | PUBACKs blocked: blocks and `.done` kept, ≤ 6 publishes in 8 min, no second restore after another reboot |
| T3-15 | 5 updates in a row: certificate files untouched, every update restored and uploaded, connected at the end |
| BK-06 | Full store, 1381 records + aggregate: 55,316-character file verified, all 1382 restored, aggregate back in the last slot |
| BK-07 | Power cut inside the restore: next boot completes it, each record once, no write onto non-erased flash |
| BK-08 | Write refused: no bootloader, blocks kept, `Er-b` blinking, 2 attempts; one corrupted write caught by the read-back and retried; half-stored file caught by the size check |
| BK-09 | File unreadable after the reboot: nothing restored, file kept, stove and MQTT work; next boot restores |
| BK-10 | Backup taken with ICCID fold 0, restored with the stored fold after the fold-0 retry; provisioned secret key round trip |
| R-09, T3-02 | Updated: the update now runs with blocks stored and they come back after it |

The simulation does not model line rate, A7682E timing, or the watchdog. Estimated real times for a full store: write ≈ 10 s (55 KB at 115,200 baud plus pauses), read-back ≈ 10–15 s, restore at boot ≈ 20–30 s (two passes) [E].

### Still open for the bench

Section 11 items 1 and 2, and bench checks 1–9 in section 9 on a real unit.

## 13. `usageBackup` switch in the `fw` command (2026-12-24)

Requested by Sagar: an optional `usageBackup` field in the `fw` command turns the backup on or off for that update.

```json
{"ty":"fw","cid":735576,"data":"https://.../114_c1_OTA_23122026.hex","usageBackup":0}
```

- Absent, `true`, `1`, `"true"`, `"1"` → backup on (default, behaviour of sections 7.1–7.3).
- `false`, `0`, `"false"`, `"0"` → backup off: `eC3_bk.bin` / `eC3_bk.done` left from an earlier attempt are still deleted (so the next boot restores nothing stale), nothing is written, the update reboots into the bootloader and the stored blocks are erased. Debug line: `backup off (usageBackup=0), N block(s) will be erased by the update`.
- Any other value → debug warning, backup stays on (keeping data is the safe side).
- Not stored: it applies to the `fw` command that carries it. A new `fw` without the field is back to backup on.

Code: `ParsedPayload.usageBackup` (`Utils.h`), parsed in `command_fw()` (`ota_commands.c`) with `json_get_bool`, passed as `otaBackupBeforeUpdate(bool useBackup)` from `fileSwitch()` (`main.c`).

Sim: BK-14 (`usageBackup:0`, 8 blocks + a stale `eC3_bk.bin`: no file written, stale file deleted, bootloader entered, store empty after, nothing restored) and BK-15 (`true`, `1`, `"maybe"`, absent → backup; `false`, `"false"` → no backup; every case reaches the bootloader). Both pass.
