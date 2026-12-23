# eCook3 1.1.4: OTA improvements (speed, reliability, success rate)

Status: requested by Sagar on 2026-12-22, built on commit `833f7b5`. Replaces `eCook3_1.1.4_iap_security_and_ota_spec.md` (that work was reverted on 2026-12-22).

## 1. What was asked

1. Bootloader: make the update faster.
2. If the update fails, the application that is in flash stays intact, or the new one is flashed again.
3. Report the result of the update on the response topic after it has finished.
4. Application: the download fixes proposed on 2026-12-22 (longer HTTP wait, wait for the save, size check, no fixed waits in the set-up, timing in the log).

## 2. Before (commit `833f7b5`)

- The bootloader erased the application first, then programmed every HEX line it could parse. A line it could not parse was skipped without a word; the record checksum was stored and never checked. A damaged file left a broken application.
- It read 240 characters per request, used 128 of them and waited 200 ms before each request: 1,748 requests for the released 1.1.3.1 file (223,694 characters).
- `fwDownload()` waited 30 s for the HTTP result, took the first `OK` as "file saved" (the modem prints `OK` before the save has finished) and never compared the saved size with the HTTP length.

## 3. Design

### 3.1 Bootloader (`project/IAP/iap_update.h`, called from `project/IAP/main.c`)

| Step | What happens | If it fails |
|---|---|---|
| Pass 1 | The whole file is read and checked: every record checksum, record types (00, 01, 04; 03 and 05 ignored), addresses (start at `0x3000`, ascending, inside the application range), end-of-file record, and a stack pointer and reset vector that `IAP_Go()` would accept. A CRC-32 of the image is built on the way. **Nothing is erased.** | File wrong: the old application starts at once and reports `iap_fail`. Modem silent: the existing retry path (5 resets, then the old application). |
| Erase | Application range, as before. | |
| Pass 2 | The file is read again. Each part that checks is programmed, except the first two words (stack pointer, reset vector), which stay in RAM. | Retry from the top, forever (display `----`), as before: the file stays on the modem, so the new application is flashed again. |
| Check | CRC-32 of what is in flash must equal the CRC from pass 1. Then the reset vector and, last of all, the stack pointer are programmed and read back. | Same retry. |

- **Retries:** the retry counter (`IAP_RETRY_COUNT`, an SRAM word the application never uses) is now cleared on every normal boot. Before, it kept its value from earlier sessions, and after a power-up it is random, so the bootloader could give up after the first failed round instead of five (seen on the bench 2026-12-22).
- **Power cut during programming:** the word at `0x3000` is still `0xFFFFFFFF`, so `IAP_Go()` does not start the half-written image and the bootloader runs the update again.
- **Speed:** 225 characters per read (five 16-byte records), no overlap, no fixed wait; the reply is consumed as it arrives. Reply format of `AT+CFTRANTX="C:/<file>",<off>,<n>,1` on the A7682E (bench log 2026-12-22): `>` then exactly n raw characters, then `OK`, with no `+CFTRANTX: DATA` line. The first version waited for that line and every read timed out (fixed 2026-12-22, parser `iap_rx_feed()` with tests built from the log). The `DATA` block form is still accepted. The released 1.1.3.1 file takes 995 reads per pass, 1,990 in all, against 1,748 reads with a 200 ms wait each before.
- **Damaged reads:** UART0 has no receive FIFO. A part of the file ends after its last line end, so no record spans two reads. A part that does not check is read again (3 tries); only an error that stays counts as an error of the file. A part is programmed only after the same characters checked.
- **No image stamp, no tool:** any Keil application HEX works, including the released 1.1.3.1 file. The CRC is computed from the file in pass 1; it proves that flash holds what the file held, not that the file is the one that was built. A damaged line is caught by its record checksum (1 in 256 that a damaged line still adds up).
- **Memory:** 28 B checker state, 225 B read buffer, 16 B flow state; no `sscanf`. `utilities/UART0.c` is not touched, so nothing shared with the application changes.

### 3.2 Application (`project/AP/Payload.c`, `ota_backup.c`)

- `fwDownload()`: HTTP result wait 120 s (was 30 s). The save is waited for (`+HTTPREADFILE:` line, up to 60 s) and the saved size (`AT+FSATTRI`) must equal the HTTP length; the size decides, so a modem that never prints the line still passes. A failed try ends the HTTP session, deletes the partial file and is repeated (5 tries, as before).
- Set-up commands (`AT+FSLS`, `AT+CSSLCFG`, `AT+HTTPINIT`, `AT+HTTPPARA`, `AT+HTTPTERM`) go on as soon as the modem answers; the old fixed wait is now only the upper limit (`fwAt()`).
- Debug log: `saved <size> of <length>` and `download ok: <n> tries, <s> s`.
- Not changed: the 25 s wait after the modem restart, the 5 s before the file check, the file check itself (size and end-of-file record), the backup before the update.

### 3.3 Result on the response topic

Already in `833f7b5` (`fwStatusService()`), kept and covered by tests: after the reboot the stove sends one `fw` response with the command's `cid` on `resp/<serial>`: `updated` when the bootloader applied the image, `iap_fail` when it left the old application in place. Before the reboot: `dl_fail`, `file_bad`, `bk_fail`. With the new bootloader a file with a damaged line now ends in `iap_fail` with the old application running, instead of a broken stove.

### 3.4 Reach

The bootloader cannot be replaced over the air. Stoves in the field keep theirs and get the application part only (3.2). The new bootloader goes on stoves flashed with e-Link32.

## 4. Size (clang `-Os` for Cortex-M0+, not Keil)

- Application: about +210 B of flash, no RAM.
- Bootloader: to read from `IAP.map` after the Keil build; limit 12 KB (it was 8.5 KB before, and this change removes `sscanf`).

## 5. Tests

- `qa/c_unit/test_iap_update.c` (21 tests, including the `AT+CFTRANTX` reply parser fed the replies from the bench log; also under AddressSanitizer/UBSan): the real bootloader flow on a simulated flash and modem file. Good file; corrupted record, truncated file, modem error text, combined HEX, file with no real stack pointer: flash untouched; every single-character change of a file refused; damaged and lost characters read again; modem silent before and after the erase; file changing between the passes; flash program error; a flash bit that does not take; power cut at every programming step never leaves a half image that starts, and the retry completes.
- Simulation: T3-16 (damaged record: nothing erased, `iap_fail`), T3-17 (`updated` reported, file deleted), T3-19 to T3-22 (short save, save error, no `+HTTPREADFILE` line), T3-23 (download time), plus the existing FWST-01 to FWST-04.

## 6. To do on the bench (Sagar)

- Keil build of IAP and AP; record both sizes.
- Bootloader time before and after on a real A7682E, and that 225-character reads lose nothing (the old bootloader read 240).
- B-OTA-02: 20 update cycles on a real network for the success rate.
- Power cut during pass 1, during the erase and during pass 2.
