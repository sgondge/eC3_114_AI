# eCOOK3 1.1.4 — Debug mode and categorised logs (spec)

Date: 2026-12-11 | Branch: `fw_1.1.4` | Replaces: D-14 (`gsm -d`, removed 2026-12-11) | Covers: REQ-17 | Status: **implemented 2026-12-11 (simulation only; bench checks in section 8 still to do)**

Tags: **[S]** stated by Sagar, **[V]** verified in the tree, **[C]** Claude's call (change it if you disagree), **[B]** check on the bench.

---

## 1. Intent

Give the bench and field engineer one switch that makes the stove explain itself on the debug serial port: every AT command sent to the modem, every cooking block stored or deleted, every feature that triggers, every OTA step, every error and warning, each line tagged so it can be filtered. [S]

The device must behave the same with debug on or off. When the port cannot keep up, lines are dropped and the gap is reported, never waited for. [S]

## 2. Goals, non-goals, anti-goals

**Goals**
- `dbg -1` / `dbg -0` in factory mode turn logging on and off. [S]
- With debug on, every AT command going to the modem is printed. [S]
- Logs for: cooking block added, folded into the store-full aggregate, deleted after publish; every feature triggered; every OTA action; as much detail as is useful. [S]
- Each line carries a category (MQTT, cook, OTA, …) and errors and warnings are marked. [S]
- Overflow: drop and report `[DBG] n bytes dropped`. [S]

**Non-goals**
- Keeping debug on across a reset. The flag is RAM only and off after every reset, including the OTA reboot. [S: Q12, "until MCU reset"]
- Logging to the modem file system (that is the separate daily connection log, REQ-18).
- Remote (MQTT/SMS) switching of debug mode.
- Changing anything that is printed today with debug off (factory `EVENT:` lines, CLI replies).

**Anti-goals**
- Debug on changes timing enough to hide or create a fault (blocking on the port, long work inside interrupts).
- Debug output in an interrupt handler.
- Any new RAM buffer: 384 B of RAM is free in total (`eCook3_1.1.4_memory_plan.md`).
- Secrets on the port: the device secret key, the backup file key and the `X-API-Key` header are never printed.

## 3. Constraints [V]

| Item | Value | Source |
|---|---|---|
| Debug port | USART1, 115,200 baud, PD4 (TX) / PD5 (RX); ≈ 11.5 bytes per ms | `USART1.c` |
| Transmit buffer | 256-byte ring `txd_scomm1`; drained by the USART1 interrupt | `USART1.h`, `USART1.c` |
| Current overflow behaviour | `my_putchar()` spins a bounded loop, then writes anyway; a full ring overwrites unsent bytes | `cli.c:242`, `USART1.c:115` |
| Buzzer | Shares PD4: while beeping the pin is switched to PWM and bytes sent then are lost | `buzzer.c:38,121,156` |
| CLI | Runs only in `STATE_FACTORY`, from `main.c:356`; commands parsed by the `strcmp` chain in `cli()` | `main.c`, `cli.c:1150` |
| Leaving factory | On/off key → `STATE_ONOFF` without a reset, so a RAM flag survives | `FSM.c:1050` |
| Existing hooks kept | `g_debug_mode`, `debugModeSet()`, `gsm_dbg_hook` tap in `UART0.c`, `DBG_PRINT` and the 5 existing `[CONN]`/`[PUB]` lines | `cli.c`, `cli.h`, `UART0.c`, `Payload.c` |
| Existing formatter | `my_fprintf()` supports `%s %c %d %x` only; no `%u`, no widths | `cli.c:645` |
| Flash free | ≈ 18 KB after `-O2` | memory plan |
| RAM free | ≈ 384 B | memory plan |

## 4. Approaches

| Approach | Trade-off | Outcome |
|---|---|---|
| **Non-blocking logger, drop whole lines on overflow, report the count** | Timing unchanged; gaps visible; needs a small new writer | **Chosen by Sagar** |
| Blocking logger (wait for room) | Complete logs, but debug on slows MQTT acknowledgement waits, I2C and touch handling | Rejected by Sagar |
| Keep `my_fprintf()` as is | No new code, but overflow garbles output | Rejected: unreadable under load |

## 5. Design

### 5.1 Command [S]

In factory mode, on the CLI (USART1):

| Input | Effect | Reply |
|---|---|---|
| `dbg -1` | Debug on | `DBG ON` |
| `dbg -0` | Debug off | `DBG OFF` |
| `dbg` [C] | Show state | `DBG ON` or `DBG OFF` |
| anything else starting `dbg` [C] | — | `ERROR: use dbg -1 or dbg -0` |

Added to the `strcmp` chain in `cli()` next to `meta -s`. No other CLI command changes. `gsm -d` is already removed.

On `dbg -1` the first lines printed are a banner [C]: `[SYS] debug on, fw 1.1.4_tN, sn <serial>, state <name>, conn <name>, stored <n>, params ka/pm/cs/ncb/qos/mpi`.

### 5.2 Line format [C]

```
[<ms>][<CAT>] text
[<ms>][<CAT>][E] text      error
[<ms>][<CAT>][W] text      warning
```

- `<ms>` = `bftm0_ct`, milliseconds since boot, decimal, no padding. Epoch is printed where it matters (time sync, cook blocks) rather than on every line, to keep lines short.
- `<CAT>` is one of the categories in 5.3, upper case, at most 4 characters.
- Errors and warnings stay in their own category and add `[E]` / `[W]`, so `grep "\]\[E\]"` finds every error and `grep "\[MQTT\]"` finds every MQTT line including its errors.
- Lines end `\r\n`. Maximum useful line length 120 characters [C]; longer text (AT replies) is cut with `…` at that length.

### 5.3 Categories and what each logs [C]

| Cat | Covers | Examples of lines |
|---|---|---|
| `SYS` | Boot, reset cause, debug on/off, deep sleep enter/exit, watchdog, runtime parameters loaded or written, battery | `boot fw 1.1.4_t2 reset=WDT`, `sleep enter`, `wake after 3412 ms`, `params saved` |
| `FSM` | Stove state changes, key events that change behaviour, lock, timer, shutoff, `lb` power cap active/expired | `state ONOFF -> IDLE`, `key LOCK long`, `power cap 6 for 60 s` |
| `COOK` | Session start and end per plate, block stored (index, pan, onT, offT, pwr, Ag, Vg), store full / folded into aggregate, blocks deleted after PUBACK (range, remaining count), erase-all, failed-publish recovery | `L start onT=1765...`, `stored #12 R 1765..-1765.. 900W`, `full: folded into agg count=31`, `deleted 0..1 (2), left 10` |
| `MQTT` | Connect/disconnect/teardown, subscribe, every publish (kind, length, `mid`, QoS), PUBACK received or timed out, session lost, retry counters, `once` strategy blocking a connection | `pub cook len=412 mid=… qos=1`, `puback ok 2100 ms`, `[E] puback timeout 65 s` |
| `NET` | Network init steps, CSQ value, registration state, attach, APN chosen, FPLMN write, ICCID read and fold, CLBS location and epoch sync | `step 3 CREG stat=5`, `csq 17`, `epoch synced 1765… (CLBS)` |
| `GSM` | Every AT command sent (`> `) and the replies the firmware reads (`< `), modem power/reset | `> AT+CMQTTPUB=0,1,60`, `< +CMQTTPUB: 0,0`, `reset AT+CRESET` |
| `CMD` | Every command received (MQTT now, SMS later): type, cid, accepted/rejected and why, values applied by `pu`, response sent or not | `rx pu cid=104`, `pu keepAlive 600->300`, `[W] dup cid 104 ignored` |
| `OTA` | `fw`/`fota` received, wait reasons (stove not off, publish pending), modem reset, HTTP attempts and status, file size and EOF check, backup write/verify/restore/delete, `Er-b`, reboot into bootloader | `fw url ok, waiting for OFF`, `http try 2 status 200`, `file 61234 B eof ok`, `backup 14 rec ok`, `reboot to IAP` |
| `PWR` | Power-board link (I2C0/I2C1) connect/lost, error codes per plate including the E0 5 s delay, mains on/off detection, PB2 | `I2C0 lost`, `L err 0 pending`, `L E0 after 5 s`, `mains off (I2C)` |
| `DBG` | The logger itself | `412 bytes dropped` |

The builder adds a line wherever one of these things happens; the examples set the level of detail, not a closed list. Error and warning marks are used for: failed AT command, timeout, retry exhausted, flash write/erase failure, publish failure, invalid command, file check failure, backup failure, unexpected state.

### 5.4 Writer and overflow [S + C]

- New module `dbg_log.c/.h` [C] with `DLOG(cat, fmt, ...)`, `DLOGE(...)`, `DLOGW(...)` macros that expand to nothing when `g_debug_mode` is false (one `if`), so cost with debug off is a flag test.
- Own minimal formatter streaming straight into the ring: `%s %c %d %u %x %lu`, no floats [C]. Values that are floats (`Ag`, `Vg`, battery) are printed as fixed-point integers (e.g. `Vg=1.05` as `1050 mWh`) [C]. No stack buffer above 32 bytes.
- **Whole-line drop** [C]: before writing, compute the line length (one formatting pass with a counting sink, or a worst-case bound); if the ring has less free space than the line, drop the whole line and add its length to `dropped_bytes`. Partial lines are never written.
- When a later line fits and `dropped_bytes > 0`, first write `[<ms>][DBG] <n> bytes dropped`, then reset the counter. [S]
- Never wait for the ring. Never write when called from an interrupt (check `__get_IPSR() != 0` → count as dropped). [C]
- The ring stays 256 bytes; no new RAM except the drop counter (4 bytes).
- The GSM tap (`gsm_dbg_hook`) and the five existing `DBG_PRINT` lines are moved onto the new writer, keeping their meaning, in the new format (`[GSM] > …`, `[GSM] < …`, `[MQTT] …`).
- Debug-off paths are unchanged: `my_fprintf()`, factory `EVENT:` lines and CLI replies keep their current behaviour.

### 5.5 Deep sleep [C]

With debug on, deep-sleep entry waits until the transmit ring is empty, at most 30 ms, so the last lines before sleep are not cut. With debug off nothing changes. This is the one place debug on adds time; it happens only at sleep entry.

### 5.6 What is never printed [C]

Device secret key, derived backup key, `X-API-Key`, full certificates. The `fw` URL is printed (it is needed to debug OTA); query strings are cut at `?`.

## 6. Memory budget [C]

| | Flash | RAM |
|---|---|---|
| Writer, formatter, command | ≈ 600 B | 4 B static, ≤ 32 B stack |
| Log lines across the code (≈ 120–150 lines) | ≈ 3,500 – 4,500 B | 0 |
| **Total** | **≈ 4 – 5 KB** of the ≈ 18 KB free | **4 B** |

If the build exceeds 5.5 KB for this feature, stop and report before trimming. Log lines are compiled into every build (not `#ifdef`), so field units can be debugged.

## 7. Left to the builder

- Exact wording of each line within the format and categories above.
- How the reset cause is read on the HT32F54253 (`RSTCU` flags) for the boot line.
- Whether `%lu` is needed (long is 32-bit on this target, so `%u` may be enough).
- Which existing ad-hoc `printf`/`my_fprintf` debug lines outside factory flows should be converted; leave factory `EVENT:` output alone.

## 8. Bench checks

| # | Check |
|---|---|
| 1 | Factory mode: `dbg -1` → `DBG ON` and banner; `dbg -0` → `DBG OFF`; `dbg -x` → error line |
| 2 | Leave factory with the on/off key: logs keep coming; reset: logs stop |
| 3 | Full cook on both plates, stove off, upload: `COOK` lines for start, stored, deleted after PUBACK; `MQTT` publish and PUBACK lines; every AT command appears as `[GSM] >` |
| 4 | Store-full fold: `COOK` fold line with count |
| 5 | Each OTA command (`pu`, `rp`, `rd`, `lb`, `so`, `mr`, `qos`, `fw`, `fota`, unknown, duplicate cid): `CMD` line, values applied, response |
| 6 | `fw` end to end: every `OTA` step through `reboot to IAP`; after reboot debug is off |
| 7 | MQTT connect burst: `[DBG] n bytes dropped` appears and lines are never garbled or half-written |
| 8 | Timing: same cook-and-upload run with debug on and off; PUBACK wait times and cook upload duration within 5 % |
| 9 | Beep during logging: only lines sent during the beep are missing; output resumes cleanly |
| 10 | Debug off: factory `EVENT:` output byte-identical to before |
| 11 | No secret key, backup key or `X-API-Key` in any log |
| 12 | Map file: feature within 5.5 KB flash, ≤ 8 B static RAM |

## 9. Open

1. Line format and categories in 5.2–5.3 are my proposal: confirm or change.
2. Deep-sleep wait (5.5): acceptable?

## 10. As built (2026-12-11)

Files: `dbg_log.c/.h` (new, added to `Project_54253.uvprojx`), `cli.c/.h` (`dbg` command, banner, GSM tap), log lines in `Payload.c`, `FSM.c`, `GPTM0.c`, `EEPROM.c`, `ota_commands.c`, `main.c`, `TouchFunction.c`, `Utils.c`. `DBG_PRINT` and the old `[TX]`/`[RX]`/`[CONN]`/`[PUB]` lines are gone; everything goes through `DLOG`/`DLOGW`/`DLOGE`.

Differences from sections 5 and 7:

| Item | Spec | As built | Why |
|---|---|---|---|
| Cut marker | `…` | `...` (ASCII) | Serial terminals mangle the UTF-8 character |
| Banner | One line | Two `[SYS]` lines: state, then `params ka/pm/cs/ncb/qos/mpi` | One line exceeded 120 characters |
| Boot / reset-cause line | `[SYS] boot … reset=` | Not added | Debug is off after every reset, so a boot line can never print |
| OTA backup lines | write/verify/restore/delete, `Er-b` | Not added | The pre-update backup is not in the tree yet; add the lines when it is built |
| `[GSM] <` | Every reply the firmware reads | Replies read by `sendToGSMAndPrintResponse()` and `GSMsendATCommand()`, one log line per reply line. URCs parsed straight from the RX ring (`+CMQTTPUB`, `+CMQTTCONNECT`, `+HTTPACTION`) show up as `MQTT`/`OTA` lines instead | Those paths have no single read point |
| `%lu` | Open | `%lu`/`%ld` accepted, same as `%u`/`%d` (long is 32-bit) | |
| Format check | — | Host build marks `dlog_line` `format(printf)`, so every `DLOG` format string is checked by gcc | |

What the lines look like (simulation, cook then stove off, good network):

```
[47843][SYS] debug on, fw 1.1.4_cl_t1, sn 5249281, state COOKING, conn CONNECTED, stored 0
[47843][SYS] params ka=600 pm=all cs=on_demand ncb=2 qos=1 mpi=86400
[67858][COOK] stored #1 L 1796553044-1796553064 lvl 5 (20 s) Ag=0 mA Vg=230 V
[67858][FSM] state COOKING -> ONOFF
[70858][COOK] upload chunk #0..#1 (2) of 2
[70858][GSM] > AT+CMQTTTOPIC=0,25
[71026][MQTT] pub cook len=258 mid=2398633532104445930 qos=1 try=1
[71026][GSM] > AT+CMQTTPUB=0,1,60
[71326][MQTT] puback cook ok 300 ms
[71326][COOK] deleted #0..#1 (2), left 0
[71452][MQTT] conn CONNECTED -> NETWORK_READY
```

Simulation tests added in `qa/sim/tests_dbg.inc`: DBG-01 (banner, categories, every line well formed, `dbg -0` silences), DBG-02 (port stalled: whole lines dropped, `[DBG] n bytes dropped`, nothing half-written, upload unaffected), DBG-03 (X-API-Key hidden, URL query cut, one line per reply line), DBG-04 (debug off prints nothing). T1-01 updated to the new format. The CLI parsing of `dbg -1`/`dbg -0`/`dbg -x` is not simulated (no factory-mode CLI input in the sim): bench check 1.

Not measured: flash and RAM size (bench check 12, needs a Keil build), timing on hardware (check 8).
