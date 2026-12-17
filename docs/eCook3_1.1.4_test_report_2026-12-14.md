# eCook3 1.1.4: test report, 2026-12-14

Host simulation (`qa/sim/`) run against the `fw_1.1.4` working tree in `eC3_114_AI` as of 2026-12-12 03:30 (last edits: `main.c`, `ota_commands.c`, the `gr` / `fr` commands). The simulation compiles the real AP sources (`project/AP`, `utilities/UART0.c`) for the host and drives them through a simulated A7682E modem, MQTT broker, flash, power boards and keys. Nothing here ran on a stove or a real modem.

## 1. Result

| Build | Scenarios | Checks passed | Checks failed |
|---|---|---|---|
| **A**: tree exactly as it is | 69 | 236 | 23 |
| **B**: same tree, only `eCooker.c` line 21 `Emulated_EEPROM_Write_Serial_ID(298851081);` disabled | 69 | 249 | 10 |

The 10 failures in B are two firmware issues (F1, F2). The 13 extra failures in A all come from the bench serial line (F3). Full logs: `qa/sim/results/fw_1.1.4_2026-12-14_A_as-is.txt` and `qa/sim/results/fw_1.1.4_2026-12-14_B_serial-line-off.txt`.

Static checks on the same tree: `gcc -Wall -Wextra` over all AP sources and `UART0.c` gives only `-Wswitch` (one event switch in `FSM.c`) and one misleading-indentation note in `UART0.c` (an intentional empty drain loop followed by the debug hook; harmless). cppcheck: 0 findings, matching the repo's own report of 2026-12-12.

## 2. Findings

### F1. Strategy `once` does not upload stored cooking blocks unless a meta payload is due (bug)

`Payload.c`, `case CONN_ONCE`: the sequence meta → errors → sessions only leaves `PAYLOAD_IDLE` when `metaPayloadDue()` is true. When meta is not due, the device connects and never reaches the sessions step, and the day is not marked done.

| Field situation | What happens |
|---|---|
| `once` with `sendMeta: false` (a low-data profile) | `metaPayloadDue()` is always false: cooking blocks are never uploaded. T8-10: fresh boot, new day, 2 connects, 0 of 4 blocks delivered |
| `once`, stove used less than 24 h after the last meta (e.g. meta at 20:00, cooking next morning) | Connects, uploads nothing, day not marked done, so every stove ON that day reconnects without uploading until meta falls due. T8-05: 10 min connected on day 2, 3 blocks stay |
| `once` without a valid epoch | Should behave like `on_demand` (stated rule). It still runs the meta-gated sequence: nothing uploaded. T4-04 |
| `once` set while already connected that day | First session of the day not uploaded. R-11 |

No data is lost (blocks stay in flash), but they are not sent, and the repeated connections cost data. Suggested direction: in `PAYLOAD_IDLE` also start when blocks or errors are waiting and the link is up, and take the `on_demand` path when there is no valid epoch. Failing checks: R-11 (3), T4-04, T8-05, T8-10.

### F2. Commands with a nested `"data": {...}` object are silently dropped (firmware vs. command doc)

`UART0_msg_feed()` in `utilities/UART0.c` frames commands as flat objects: a second `{` restarts capture, so for `{"ty":"pu","cid":1001,"data":{"keepAlive":300}}` only `{"keepAlive":300}` reaches the parser, and it is discarded for having no `ty` / `cid`. There is no response and nothing is applied. The framer is the same in 1.1.3.1 (`main`), so this is not new in 1.1.4.

`docs/eCook3_1.1.4_ota_param_commands.md` section 2 says both forms work, and every `pu`, `lb` and `qos` example there uses the nested form. On this firmware only the root form works: `{"ty":"pu","cid":1001,"keepAlive":300}`. Bare values in `data` (`"data":8`, `"data":"https://..."`) are fine.

Decision needed: count brace depth in the framer, or correct the doc and use the root form in the AWS test client and the backend. Failing checks: T7-00 (4). All other T7 tests use the root form.

### F3. Bench serial line in `eCooker.c` (already listed in design decisions §6 item 1)

`eCooker_Configuration()` programs serial 298851081 on every boot, and `main()` calls it every 100 ms until the power board answers. On a unit that already has a serial, flash programming can only clear bits, so the result is the AND of the two: 542530001 & 298851081 = 5249281. That wrong serial then appears in `sn`, the MQTT client ID, `resp/<serial>` and every `mid`. It is also a write onto non-erased flash: 2 per boot, 158 in the soak run. Remove it before any build leaves the bench. Effect in build A: T1-03, T1-10, T1-11, T1-15, T1-18, R-06, R-07, T2-01, T5-05, T8-01..04.

### F4. `metaFreqHz` above 1 Hz (documented caveat 8.2, now measured)

`metaFreqHz: 2` sets the meta interval to 0 s: **13 meta payloads in 66 s** in the simulation. One mistyped command would burn the monthly data budget. Suggest rejecting values above 1 Hz, or dropping `metaFreqHz` in favour of `metaIntervalS`.

### Observations (no failing check)

- `STATE_ERROR` is never entered: nothing raises `EVENT_READ_ERROR`. Power-board errors are shown while the FSM stays in Cooking, so the "Error" part of the upload rule never applies. Uploads continue while an error is shown (T8-09).
- With `ncb` = 2, a single stored block waits until a second one exists (T8-08). After a power cut during erase, an already-delivered block can remain as a lone block and is re-sent later with the same `mid` (T2-03, cut after 9 flash operations).
- A `fw` update waits as long as any block is stored, and blocks are only uploaded while the stove is on, so an update requested at OFF runs after the next on-cycle has emptied the store (R-09). This changes when the approved OTA-backup design is implemented.
- `mr` sends meta even with `sendMeta: false` (by design per the code comment).
- Cooking publishes never go below QoS 1, whatever `qos` says (safe upload: blocks are erased on `+CMQTTPUB`). Meta follows the setting (T4-11).
- The other documented caveats still hold: 8.1 a failed `pu` leaves earlier options in RAM until `rp`; 8.3 `metaFreqHz` overrides `metaIntervalS`; 8.4 `"abc"` → 0 and `600.9` → 600; 8.5 an unchanged `persistentFlag` returns `ok:true`.

## 3. What was added or changed in the suite

New scenario groups:

- **T7 (16 scenarios), OTA parameter and remote-action commands.** `pu` with every option, multi-parameter profiles, mixed types, root form, bounds; 12 negative cases with stored values unchanged; string `cid`, repeated `cid`, unknown command, command over 320 bytes; persistence over a power cycle; `rd` and `rp`; `mr`; the three `qos` forms; `lb` clamp, block, expiry and default 60 s. For `gr`: queued while cooking, runs only ≥ 5 s after OFF, waits for a pending PUBACK, runs once, keeps stored blocks, reconnects. For `fr`: queued while cooking, cooking not interrupted, erases all blocks including unsent ones, default parameters, serial, key and ICCID fold kept, boot meta once, dropped by a power cut before OFF. `gr` + `fr` together run `gr` first; `fw` + `fr` hands over to the bootloader without running `fr`. Plus the doc §8 caveats (T7-15, reported as KNOWN).
- **T8 (10 scenarios), the 2026-12-11 upload rule.** Uploads while on in `all` / `essential` × `on_demand` / `always_on`, plus `once`; nothing published while off; a publish already written at OFF completes and erases only its blocks; a failed publish is not retried while off; `ncb` hold-back; uploads during a shown error; `once` with meta off.

Existing tests updated for the upload rule (cooking data is no longer sent at stove OFF), with the same assertions about delivery and loss: R-03, R-04, T1-03, T1-10, T1-11, T1-15, DBG-01, DBG-02, DBG-04, R-07, T2-01, T2-02, T2-NEW, T2-03, R-09, R-11, T4-04, T4-11, T5-05, T6-02. Notable rewrites:

- **R-09** now checks that no block is lost, the update waits while blocks are stored, and the update runs once the next on-cycle has emptied the store.
- **T4-11** checks the safe-upload QoS contract.
- **T5-05**: power cuts are now armed while the stove is on. Armed at OFF, none fired under the new rule (0 of 51); now 78 of 81 fire, with a check that they do.

Harness: a modem power-off/on counter (PWRKEY), plate power accessor, `t_scratch` in the shared state for test values that must survive a firmware reset, a bigger downlink buffer, and `qa/sim/run.sh` (build and run; falls back to `qemu-i386` where page 0 cannot be mapped).

## 4. Not covered

Not implemented in the tree, so not testable yet: encrypted OTA backup to the modem and restore (approved 2026-12-11), SMS commands, `sscanf` removal, IAP record-checksum verification, IAP security. Not covered by the simulation: the Keil `-O2` build and image size, the bootloader itself, real A7682E timing and URCs, touch hardware. `gr` timing is simulated; the real PWRKEY sequence takes up to about 45 s.

## 5. How to run

```
qa/sim/run.sh            # all 69 scenarios, about 8 minutes under QEMU
qa/sim/run.sh T7         # one group by ID prefix
```

Needs Linux with `gcc-multilib`, plus `qemu-user` where the kernel refuses a mapping at page 0. Build B was made by commenting out `eCooker.c` line 21 in a copy of the tree; the firmware sources in the folder were not changed.
