# eCOOK3 1.1.4 — Flash and RAM plan

Date: 2026-12-16 (rev 4) | Branch: `fw_1.1.4` | Basis: `MDK_ARMv5/HT32/54253/List/HT32.map`, `-O0` build of 2026-12-09 and `-O2` build of 2026-12-11 13:14 IST | Status: **draft; feature sizes and gains are estimates until built**

Tags: **[S]** stated by Sagar, **[V]** verified in the tree or map, **[E]** estimate.

Requirement [S]: all 1.1.4 features are to be implemented, **including SMS commands**, so memory is planned rather than spent first-come.

## 000. Network-fault fixes, SMS QoS and `fw` status — 2026-12-17 [E]

Starting point: `HT32.map` of 2026-12-16 (after the `sscanf` removal, battery state reverted): AP load region `0x14CF4` = 85,236 B compressed, **3,340 B** below the CI limit `0x15A00`; RAM `0x3ED0` = 16,080 B, 288 B free.

| Change | Flash [E] | RAM, static |
|---|---|---|
| Modem watchdog (`main.c`), AT-silence counter (`Utils.c`), `gsmRestartBringUp()` shared with `gr` | | 9 B |
| Radio-reset budget, connect back-off and 90 s connect timeout (`Payload.c`) | | 8 B |
| keepAlive range / live reconnect, KI-03 growing back-off | | 5 B |
| KI-01 CLBS streak (`Utils.c`) | | 2 B |
| T11-05 / T11-12 / T11-17 fixes (`main.c`, `cli.c`) | about 0 (the `%u` code replaces the old `%d` code) | 0 |
| SMS `QOS` (`ota_commands.c`) | | 0 |
| `fw` status (`ota_commands.c`, `Utils.c`), `fw_cid` word in `RuntimeParams` | | 6 B (+4 B in the params struct) |
| **Total, measured with `arm-none-eabi-gcc` on the changed files** | **+1,263 B at `-Os`, +1,738 B at `-O2`** | **≈ 30 B** |

ARM Compiler 5 `-O2` usually lands between the two gcc figures, so expect the AP image near 86.5–87 KB, leaving roughly 1.6–2 KB to the CI limit. The battery-state feature (reverted for size) does not fit in that without first cutting something (section 3 step 3, `cli.c`). **To do on Sagar's side:** Keil build, record the load-region size and RW+ZI here.

## 00. Map check 2026-12-16 and `sscanf` removal [V]

**Map check.** `MDK_ARMv5/HT32/54253/List/HT32.map`, Keil build of 2026-12-16 14:34 IST (`-O2`, 0 errors, 0 warnings). No source file was newer than this map when it was read, so it describes the tree with the 1.1.4 features implemented so far (backup before OTA, `mid`, SMS, debug mode, store-full aggregate; not yet: battery state, daily connection log, IAP security), **before** the `sscanf` removal below.

| | Limit | 2026-12-11 (`-O2`, before features) | 2026-12-16 (features so far) | Free now |
|---|---|---|---|---|
| Application flash (AP load region, compressed) | 89,088 B | 71,116 B | **88,284 B** (`0x158DC`; uncompressed `0x15DAC` = 89,516 B) | **804 B** |
| Margin to the CI limit `0x15A00` (section 7) | 88,576 B | | | **292 B** |
| RAM (RW + ZI, from `0x20000010`) | 16,368 B | 16,000 B | **16,080 B** (`0x3ED0`) | **288 B** |
| Stack, static worst case (Keil call graph) | 2,560 B | not read | **2,404 B** + cycles / function pointers | **156 B** before any interrupt frame |

What this means:

- **RAM static use is fine for now.** With the features above in, 288 B are free. Battery state (≤ 16 B) and the daily connection log (≤ 64 B) from section 2 would leave about 200 B, still above the 100 B reserve. The "about 70 B short" in section 2 was an estimate against estimates; the measured cost of the implemented features was about 80 B of RW+ZI.
- **Flash is the constraint again.** The features implemented so far took about 17 KB against the 5.6 KB estimate in section 2 for all of them (section 7 rule: over 20 % must be reported — reported here). Only 804 B were left, 292 B inside the CI limit.
- **The stack is the real RAM risk.** Keil's static analysis gives 2,404 B worst case on `main → cli → printCookingBlocks → BFTM0_Delay_ms → GPTM0_ProcessEvents → handleEvent → stateCookingHandler → enterState`, marked "(Cycle)", so the true figure can be higher. The stack is 2,560 B. That chain is only reached through the `cook -p` CLI command (bench or factory use); the deepest field paths are lower (publish path 1,712 B, OTA backup 1,588 B), leaving about 850 B for interrupt frames and the untraced cycles. Cause of the deep chain: `BFTM0_Delay_ms()` runs `GPTM0_ProcessEvents()`, so the whole key/FSM handler nests inside a CLI print. Section 6 step 1 (high-water measurement) is now the next memory task; the quick fix is to stop `printCookingBlocks()` from processing events while it prints.

**`sscanf` removal — done 2026-12-16** (approved [S], section 3 step 1). All 12 calls replaced and the other two users of the scanf code removed:

| Change | Where |
|---|---|
| `strScan()`, a 100-line subset of `sscanf` (`%d`, `%c`, `%s`, `%[...]`, widths, `*`, white space, literals) | `Utils.c`, prototype in `Utils.h` |
| 12 `sscanf` → `strScan`, same format strings | `cli.c` (4), `Payload.c` (5), `Utils.c` (3) |
| Command responses built with one `snprintf` into a 256-byte heap buffer instead of cJSON objects + `cJSON_PrintUnformatted` (whose `print_number()` called `sscanf`) | `Utils.c mqtt_send_action_response()` |
| `atof` → `strtod(..., NULL)` (identical by definition) | `ota_commands.c` |
| cJSON parsing (`cJSON_Parse` → `strtod`) is untouched; `strtod` stays. | |

Checks:
- `strScan` against glibc `sscanf`: 4.5 million random and real-modem inputs over all 12 format strings, 0 differences (return value and every stored field).
- New response JSON against the old cJSON output: 200,000 random parameter sets, including serials above `INT_MAX`, 0 differences, byte for byte.
- Host simulation, full run before and after: 464 passed / 29 failed both times, every line of output identical. The 29 failures are the ones already in `qa/sim/results/fw_1.1.4_2026-12-16_flash_wear.txt`; none is new.

Expected effect [E] (needs a Keil build to confirm):

| | Removed | Added | Net |
|---|---|---|---|
| Flash | scanf library 1,494 B (`__0sscanf`, `scanf_char`, `_scanf`, `_scanf_int`, `_scanf_str`), cJSON object/print functions ≈ 1,900 B, `atof` 42 B | `strScan` ≈ 560–670 B (`arm-none-eabi-gcc -O2/-Os` for Cortex-M0+), `memchr` ≈ 30 B, response format strings ≈ 150 B | **≈ 2.5–3 KB freed** → about 3.3–3.8 KB free |
| RAM, static | — | — | 0 |
| Heap per command response | ≈ 1 KB of cJSON nodes and print buffer | 256 B | ≈ −750 B peak |
| Stack | `sscanf` chains up to 264 B deep under `convertToEpoch`, CLBS parsing, CLI | `strScan` frame | lower on those paths; the 2,404 B worst case is not on them, so it does not change |

**To do on Sagar's side:** build in Keil and record the AP load-region size, RW+ZI and the "Maximum Stack Usage" line from `HT32.htm` here; then a board smoke test of `led -r3 1`, `led -c0 g`, `cook -d 2`, an `rp` command (response JSON), and a cold boot with CLBS (epoch and location).

## 0. Status after the `-O2` switch (2026-12-11) [V]

Sagar switched the application project to `-O2` (`<Optim>3</Optim>`, "Optimize for Time" off). Keil: `Code=67988 RO-data=11192 RW-data=1520 ZI-data=14480`.

| | Limit | `-O0` | `-O2` | Free at `-O2` |
|---|---|---|---|---|
| Application flash (AP load region, compressed) | 89,088 B | 86,780 B | **71,116 B** | **17,972 B** |
| RAM (RW + ZI) | 16,384 B | 16,144 B | **16,000 B** | **384 B** |

- **Flash is no longer the constraint.** The ≈ 5.6 KB the remaining features need, plus reserve, fits with about 12 KB to spare.
- **RAM is now the constraint.** `-O2` freed only 144 B; heap (6,144 B) and stack (2,560 B) are unchanged. Section 6 is the work that matters.

`volatile` review done the same day (section 4 table): variables written in interrupts and read in the main loop that were not `volatile` are now `volatile`. Board regression on the `-O2` build is still to do.

**`sscanf` finding (corrects section 3, step 1).** Removing the 8 `sscanf` calls in `Payload.c` and `Utils.c` frees almost nothing, because the same library code stays linked by two other users [V, map cross-references]:
- `cli.c` (4 calls, kept untouched by Sagar's decision) keeps `__0sscanf`, `_scanf_int`, `_scanf_str`.
- cJSON keeps the scanf core: `parse_number` calls `strtod`, which in MicroLIB is built on `_scanf_real` and `__vfscanf`; `print_number` calls `sscanf` directly; `ota_commands.c` calls `atof`.

The ≈ 2 KB in section 3 is only freed when all three users go. **Done 2026-12-16** (section 00): own calls and `cli.c` replaced, cJSON printing replaced by `snprintf`, `atof` replaced; cJSON parsing keeps `strtod`.

## 1. Where we were at `-O0` [V]

| | Limit | Used | Free |
|---|---|---|---|
| Application flash (0x3000 – 0x18BFF) | 89,088 B | 86,780 B | **2,308 B** |
| RAM | 16,384 B | 16,144 B | **240 B** |

Compiler: ARM Compiler 5.06 update 7, MicroLIB, one ELF section per function, optimisation **`-O0`** (confirmed in Keil by Sagar).

**Largest flash users (code + constants)**

| Module | Bytes | Note |
|---|---|---|
| `Payload.c` | 14,092 | |
| `FSM.c` | 8,604 | |
| C library (`mc_p.l`) | 7,009 | |
| `cli.c` | 6,548 | serial command line, see section 5 |
| `Utils.c` | 5,899 | |
| `main.c` | 5,518 | |
| `cJSON.c` | 5,452 | parses OTA commands of at most 320 bytes |
| `ota_commands.c` | 4,503 | |
| Touch-key library | 4,012 | |
| `LEDC.c` / `TouchFunction.c` | 3,188 / 3,110 | |
| printf with float | 2,384 | needed: 13 `%f` formats in `Payload.c` |
| Float maths | 2,182 | |
| scanf family | 2,056 | 8 `sscanf` calls in `Payload.c`/`Utils.c`, 4 in `cli.c` |

**Largest RAM users**

| Item | Bytes | Note |
|---|---|---|
| Heap | 6,144 | `Heap_Size 0x1800` |
| Stack | 2,560 | `Stack_Size 0xA00` |
| `TouchFunction.c` | 1,992 | touch library data |
| `UART0.c` | 1,788 | 256 B receive buffer + 640 B command ring + transmit |
| `Payload.c` | 969 | |
| `cli.c` | 546 | |
| `USART1.c` | 527 | debug/CLI port buffers |
| `Utils.c` | 508 | |

## 2. What the remaining features need [E]

| Feature | Flash | RAM | Status |
|---|---|---|---|
| Backup before OTA | 1,500 (est. built: 2,900 – 3,800 after log text cut, see backup spec §12) | ≤ 64 (40 used) | implemented 2026-12-14, Keil size to confirm |
| Application-side image check before reboot | 600 | 0 | not started |
| Daily connection log on the modem | 800 | ≤ 64 | not started |
| Battery charge/discharge state | 400 | ≤ 16 | not started |
| `mid` on meta and error payloads | 300 | 0 | not started |
| SMS commands (GSM reboot, firmware reset) [S: in 1.1.4] | 1,500 – 2,000 | ≤ 200 | not started |
| **Total** | **≈ 5,100 – 5,600** | **≈ 350** | |
| Reserve to keep | 500 | 100 | |
| ed25519 payload signing ("nice to have") | > 10,000 | > 1,000 | only thinkable after step 2 below is measured |

**At `-O0` this was a shortfall of about 3.8 KB of flash. At `-O2` flash has about 12 KB to spare; RAM is still short by about 70 B (384 B free against ≈ 350 B needed plus 100 B reserve).**

## 3. Flash: where the space comes from

| Step | Gain [E] | Risk | Status |
|---|---|---|---|
| 1. Replace every `sscanf` with `strtol`/manual parsing | ≈ 2 KB only if `cli.c`, cJSON (`strtod`, `print_number`) and `atof` in `ota_commands.c` also stop using the scanf code; ≈ 0 otherwise (section 0) | Low (own code) to medium (cJSON) | **Done 2026-12-16** (section 00); Keil size to confirm |
| 2. Optimisation `-O0` → `-O2`, optimise for size (section 4) | **15.7 KB measured** | Medium–high; full regression needed | **Done** in Keil; `volatile` review done; board regression to do |
| 3. Trim `cli.c` to the commands that are kept (section 5) | 2 – 5 KB | Low once the list is agreed | Waiting for Sagar's keep/remove list |
| 4. Replace cJSON with a flat key scanner | ~4 KB flash and most of the heap | High | Last resort |

Step 2 alone covers the flash shortfall with about 12 KB to spare.

## 4. Recommended compiler setting

**`-O2`, "Optimize for Time" unticked, "One ELF Section per Function" ticked, MicroLIB on.** Application project only (`Project_54253.uvprojx`); the bootloader project is not touched.

- `-O2` without "Optimize for Time" is the size-oriented setting of ARM Compiler 5 and the level most production Cortex-M0+ firmware ships at.
- Not `-O3`: it inlines and unrolls more, which usually costs flash and makes debugging harder, for speed this product does not need.
- Not `-O1`: gives up part of the saving for no real reduction in risk.

What can change behaviour when moving off `-O0`, and what to do about each:

| Risk | Check |
|---|---|
| Variables shared between interrupts and the main loop that are not `volatile` | **Done 2026-12-11.** Made `volatile`: `epoch_time`, `device_time`, `shutoff`, `toggledisp` (BFTM1 interrupt); `g_clbs_epoch`; `touchkey`, `scanKey` (GPTM0); `i2c0_master_off`, `i2c1_master_off` (I2C slave interrupts); `gBee_Time` (buzzer); `write_pt`, `read_pt`, `cnt` in the UART0 and USART1 ring structures. Already `volatile` before: `bftm0_ct`, `gptm0_ct`, `rtc_ct`, I2C receive buffers and counters, key flags, ADC result. Not changed: the I2C transfer structures (`struct_i2c0`, `struct_I2C1`) — their indices are only used inside the interrupt. |
| Software delay loops (counted `for` loops) run faster or are removed | **Checked.** The only plain counting loop is `delay2()` in `Utils.c`, which is never called. The wake delays in `TouchFunction.c` already use a `volatile` counter. |
| Code that relied on uninitialised locals or out-of-bounds access happening to work | cppcheck report is already in the repo; re-run and fix what it flags |
| Stack use changes (normally goes down) | Measure the high-water mark (section 6) |
| A single file misbehaves and cannot be fixed quickly | Keil allows `-O0` per file; hold that file back and note it here |

Order: switch first, **before** the remaining features are written, so every bench test from now on runs on the setting that ships.

## 5. `cli.c` commands [V] — for Sagar to mark keep / remove

Serial command line on USART1. Two groups exist in the source.

**A. Commands the parser handles today**

| Command | What it does | Keep? |
|---|---|---|
| `gsm -b 1` / `gsm -b 0` | Bridge the CLI port to the modem UART (type AT commands directly) | |
| `meta -s` | Print serial ID | |
| `meta -i` | Print ICCID | |
| `meta -g` | Print location (lat,lon) | |
| `led -r<0..15> <0\|1>` | Switch one red LED | |
| `led -s<0\|1>` | 7-segment: clear, or show 8888 | |
| `led -c<0\|1> <r\|g\|b>` | Set an RGB LED colour | |
| `cook -m` | Print store capacity | |
| `cook -n` | Print stored session count | |
| `cook -p` | Print sessions, then `y`/`n` to erase all | |
| `cook -d <N>` | Write N dummy sessions (test aid) | |

**B. Table-driven commands that are compiled in but appear unreachable**

The table lookup that calls these is commented out (`cli.c:818`), so `led_command` (436 B) and `gsm_command` (348 B) are linked but, as far as the source shows, never called. To be confirmed on a board.

| Command | What it would do |
|---|---|
| `led -r/-s/-0/-1/-c/-t/-b` | LED, 7-segment text, RGB, LED cycle test, brightness |
| `gsm -p<0\|1>` | Pulse the modem power pin |
| `gsm -s` | Read modem status |
| `gsm -b` | Bridge |
| `gsm -t`, `gsm -c`, `gsm -e` | Test, cook and erase helper functions |
| `gsm -d<0\|1>` | **1.1.4 debug mode** (AT traffic, connection state, publish results) |
| `gpio ...` | Pin read/write; not in the table at all |

Note: `gsm -d` is the only switch for the 1.1.4 debug mode. If group B really is unreachable, debug mode cannot be turned on from the CLI in the current build. Whatever is kept, `gsm -d` should move into group A.

## 6. RAM and heap: ways to make more available

The heap (6,144 B) and stack (2,560 B) are 53 % of RAM and neither has been measured. Three things allocate from the heap today [V]:

| User | Where | Size |
|---|---|---|
| cJSON | every OTA command, ≤ 320 bytes of JSON | unknown; a flat 12-key command is roughly 1 KB [E] |
| `realloc` of the in-RAM cook and error lists | `Payload.c:1915`, `Payload.c:1961` | grows by one entry per event; no upper limit in the code |
| `malloc(failpub × 2 × 20)` | `Payload.c:2245` (failed-publish recovery) | depends on the failed count |

| Step | Gain [E] | Risk |
|---|---|---|
| 1. **Measure first.** Fill heap and stack with a pattern at start-up and report the high-water mark through debug mode. Run: largest `pu` command, full-store upload, failed-publish recovery, a burst of errors | none by itself; tells us what is safe | Low |
| 2. Give the error list a fixed, capped static array (and the cook list too if it is still used) instead of `realloc` | makes heap use bounded and removes fragmentation; lets step 4 happen | Low–medium |
| 3. Replace the `malloc` at `Payload.c:2245` with record-by-record handling | removes the largest unpredictable allocation | Medium |
| 4. Then set `Heap_Size` to the measured cJSON peak plus 50 % | 2 – 4 KB of RAM | Low after steps 1–3 |
| 5. Remove the CLI from production builds, or trim it | up to ~550 B (`cli.c`) and ~500 B (`USART1.c`) if the port is not needed | depends on section 5 |
| 6. Re-measure the stack after `-O2`; reduce only if the high-water mark leaves 30 % spare | 0 – 500 B | Medium; `Emulated_EEPROM_Overwrite_Last_Cook_Session` keeps a full flash page on the stack |
| 7. Replace cJSON with a flat scanner | the heap is then needed by nothing | High; last resort |

SMS commands should reuse the existing 320-byte command buffer and the same dispatcher as MQTT commands, so they add parsing code but almost no RAM.

## 7. Rules for every feature from now on

- Record the AP load-region size and RAM size from the map after each feature; put the delta in the feature's notes.
- A feature that exceeds its line in section 2 by more than 20 % stops and is reported before more code is added.
- No new static buffer above 64 bytes, no stack buffer above 256 bytes, and no new `malloc`/`realloc` without a line in this plan.
- The build fails (CI size check) if the AP load region exceeds 0x15A00, leaving 512 B below the session-count page.

## 8. Order of work

1. `-O2` build — done; size recorded; `volatile` and delay-loop review done; board regression to do.
2. Heap and stack high-water measurement (section 6, step 1) — now the priority; the static stack worst case is 2,404 of 2,560 B (section 00).
3. `sscanf` removal — done 2026-12-16 (section 00); Keil build and board smoke test to do.
4. Backup before OTA (spec approved).
5. Remaining features, re-checking this plan's numbers after each.

## 9. Open

1. `cli.c` commands: kept untouched for now [S]; Sagar will revisit.
2. Confirm on a board whether group B commands, including `gsm -d`, respond.
3. `sscanf` removal: done 2026-12-16 (section 00). `cli.c` command set unchanged; only its parsing calls changed.
4. Board regression on the `-O2` build: touch keys, I2C power-board link, deep sleep and wake, RTC/epoch, buzzer, MQTT connect and publish, OTA `fw` end to end.
