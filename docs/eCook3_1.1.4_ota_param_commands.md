# eCOOK3 1.1.4 — OTA Parameter Update Command Examples

Source of truth: `project/AP/ota_commands.c`, `main.c` (`process_uart_json_messages`), `Utils.c` (`mqtt_send_action_response`, `params_reset_to_defaults`), `Utils.h` defaults — branch `fw_1.1.4`.

---

## 1. Transport

| Item | Value |
|---|---|
| Command topic (device subscribes, QoS 1) | `<serial>` — the device's decimal Serial ID, e.g. `12345678` |
| Response topic (device publishes) | `resp/<serial>` |
| Max command size | 320 bytes (`MAX_JSON_SIZE`) — longer messages are dropped |
| Commands per main-loop pass | up to 3, and only one while a publish is waiting for `+CMQTTPUB` |

All examples below use serial `12345678`. In the AWS IoT MQTT test client: publish to topic `12345678`, subscribe to `resp/12345678`.

## 2. Command envelope

```json
{ "ty": "<command>", "cid": <int>, "data": { ... } }
```

- `ty` — string, case-sensitive command name.
- `cid` — **number** (not a string). A command whose `cid` equals the previous command's `cid` is silently ignored (no response). Use a fresh `cid` for every send, and avoid `-1` on the first command after boot (`last_cid` starts at `-1`).
- `data` — options object. Option keys are looked up in `data` first, then at the root, so both forms work:

```json
{ "ty": "pu", "cid": 101, "data": { "keepAlive": 300 } }
{ "ty": "pu", "cid": 102, "keepAlive": 300 }
```

## 3. Response format

```json
{ "cid": 101, "ok": true, "sid": 12345678, "params": { ... } }
```

`params` is included for `pu`, `rp` and `qos` and always holds the full runtime parameter set:

| Key | Meaning | Source field |
|---|---|---|
| `ka` | keep-alive, seconds | `keep_alive_s` |
| `ps` | persistent flag 0/1 | `persistent_flag` |
| `pm` | `"all"` / `"essential"` | `payload_mode` |
| `cs` | `"always_on"` / `"on_demand"` / `"once"` | `conn_strategy` |
| `mp` | max power level 0–10 | `max_power_w` |
| `mpi` | meta payload interval, seconds | `meta_payload_interval_s` |
| `CEM` | `"C X E X M"` send flags, e.g. `"1X1X0"` = cooking on, errors on, meta off | `send_cooking_sessions`, `send_error_payloads`, `send_meta_payloads` |
| `ncb` | number of cooking blocks | `num_cooking_blocks` |
| `qos` | MQTT publish QoS | `mqtt_qos` |

`lb`, `rd` and others return only `cid`, `ok`, `sid`. `fw` also returns `st` and `FW` (section 6, `fw`).

> Since 2026-12-17 the last command response is kept until the broker acknowledges it. If it cannot be written (MQTT not `CONNECTED`, for example during the reconnect a `keepAlive` change starts, or another publish waiting) or its `+CMQTTPUB` reports an error, it is sent again when the link is free, 3 sends in all. Only one response is kept: a newer command's response replaces an older one still waiting. `rp`/`pu`/`qos` resends carry the parameter set at the time of the resend. `fw` keeps its own resend (section 6).

## 4. Defaults (`rd` restores these)

| Parameter | Default |
|---|---|
| keepAlive | 600 s |
| payloadMode | `all` |
| connStrategy | `on_demand` |
| maxPower | 10 |
| metaIntervalS | 86400 (24 h) |
| sendCookingSessions / sendErrors / sendMeta | true / true / true |
| persistentFlag | 0 |
| numCookBlock | 2 |
| qos | 1 |
| lb cap duration (when not given) | 60 s |

---

## 5. `pu` — parameter update

### 5.1 Options

| Option | Type accepted | Valid range / values | Notes |
|---|---|---|---|
| `keepAlive` | int or numeric string | 10 … 1200 (was 10 … 86400 until 2026-12-17) | AWS IoT allows at most 1200 s and the connection always used at most 1200. A value above 1200 stored by an older firmware is read as 1200. A changed value is applied on the live connection (reconnect once nothing is in flight) |
| `persistentFlag` | int or numeric string | 0, 1 | A changed value is applied on the live connection, like `keepAlive` |
| `payloadMode` | string | `"all"`, `"essential"` | Case-sensitive |
| `connStrategy` | string | `"always_on"`, `"on_demand"`, `"once"` | Case-sensitive. `once` = connect once per day; falls back to default without a valid epoch |
| `metaIntervalS` | int or numeric string | 1 … 86400 | Seconds between meta payloads |
| `metaFreqHz` | number or numeric string | (0, 1] | Converted to an interval in whole **seconds** (rounded, at most 86400). Above 1 Hz is rejected (since 2026-12-15) |
| `sendCookingSessions` | bool, number, or `"true"/"false"/"1"/"0"/"TRUE"/"FALSE"` | — | |
| `sendErrors` | same as above | — | |
| `sendMeta` | same as above | — | |
| `numCookBlock` | int or numeric string | 1 … 10 | |
| `qos` | int or numeric string | 0 … 2 | |

Unknown keys are ignored. Options are processed in the table order above, not message order.

### 5.2 Single-parameter examples

```json
{ "ty": "pu", "cid": 1001, "data": { "keepAlive": 300 } }
```
```json
{ "ty": "pu", "cid": 1002, "data": { "persistentFlag": 1 } }
```
```json
{ "ty": "pu", "cid": 1003, "data": { "payloadMode": "essential" } }
```
```json
{ "ty": "pu", "cid": 1004, "data": { "connStrategy": "always_on" } }
```
```json
{ "ty": "pu", "cid": 1005, "data": { "connStrategy": "once" } }
```
```json
{ "ty": "pu", "cid": 1006, "data": { "metaIntervalS": 3600 } }
```
```json
{ "ty": "pu", "cid": 1007, "data": { "sendMeta": false } }
```
```json
{ "ty": "pu", "cid": 1008, "data": { "numCookBlock": 5 } }
```
```json
{ "ty": "pu", "cid": 1009, "data": { "qos": 0 } }
```

Expected response to 1001 (other values at defaults):

```json
{"cid":1001,"ok":true,"sid":12345678,"params":{"ka":300,"ps":0,"pm":"all","cs":"on_demand","mp":10,"mpi":86400,"CEM":"1X1X1","ncb":2,"qos":1}}
```

### 5.3 Multi-parameter examples

Low-data profile (toward the 1.5 MB/month target):

```json
{ "ty": "pu", "cid": 1101, "data": { "payloadMode": "essential", "connStrategy": "once", "metaIntervalS": 86400, "sendErrors": false } }
```

Field debug profile — always on, frequent meta:

```json
{ "ty": "pu", "cid": 1102, "data": { "connStrategy": "always_on", "keepAlive": 120, "persistentFlag": 1, "metaIntervalS": 600, "payloadMode": "all" } }
```

Mixed value types (all accepted):

```json
{ "ty": "pu", "cid": 1103, "data": { "keepAlive": "900", "sendCookingSessions": "1", "sendMeta": 0, "numCookBlock": "3" } }
```

### 5.4 Negative examples (expect `"ok": false`)

| Command | Why it fails |
|---|---|
| `{"ty":"pu","cid":1201,"data":{"keepAlive":5}}` | Below 10 |
| `{"ty":"pu","cid":1202,"data":{"keepAlive":3600}}` | Above 1200 (since 2026-12-17) |
| `{"ty":"pu","cid":1203,"data":{"payloadMode":"Essential"}}` | Case-sensitive |
| `{"ty":"pu","cid":1204,"data":{"connStrategy":"daily"}}` | Not a valid strategy |
| `{"ty":"pu","cid":1205,"data":{"persistentFlag":2}}` | Must be 0 or 1 |
| `{"ty":"pu","cid":1206,"data":{"numCookBlock":0}}` | Below 1 |
| `{"ty":"pu","cid":1207,"data":{"qos":3}}` | Above 2 |
| `{"ty":"pu","cid":1208,"data":{"sendMeta":"yes"}}` | Not a recognised bool string |
| `{"ty":"pu","cid":1209,"data":{"metaFreqHz":0}}` | Must be > 0 |
| `{"ty":"pu","cid":1210,"data":{}}` | No recognised option → nothing applied |
| `{"ty":"pu","cid":"1211","data":{"keepAlive":300}}` | `cid` is a string → command dropped, **no response** |
| Send 1001 twice in a row | Same `cid` → second one ignored, **no response** |

---

## 6. Related parameter commands

### `fw` — firmware update (options and status)

```json
{ "ty": "fw", "cid": 501, "data": "https://<host>/eCook3_OTA_TEST1.hex", "xapi": 0 }
{ "ty": "fw", "cid": 502, "data": "https://<host>/eCook3_OTA_TEST1.hex", "xapi": 1, "usageBackup": false }
```

| Option | Type | Default | Meaning |
|---|---|---|---|
| `data` | string | — | URL of the `.hex`. Missing → `ok:false`, `st:"no_url"` |
| `xapi` | 0 / 1 | 0 | 1 adds the `X-API-Key` header to the download |
| `usageBackup` | bool, 1/0, `"true"`/`"false"`/`"1"`/`"0"` (2026-12-24) | true | true: the stored cooking blocks are backed up encrypted to the modem before the reboot and restored by the new image; no reboot without a verified backup (`Er-b`, `st:"bk_fail"`). false: no backup, old backup files are deleted, the bootloader erases the stored blocks (lost). Any other value is ignored and the backup stays on |

The update runs at the next stove OFF (download, file check, backup, reboot into the bootloader); see `eCOOK3_Firmware_Specification.md` section 11.1.

#### Status in the response (1.1.4, 2026-12-17)

`fw` used to answer only `ok:true/false` (URL present or not). The response now carries the update status and the firmware that is running, and the device sends further responses **with the same `cid`** as the update goes on:

```json
{"cid":501,"ok":true,"sid":12345678,"st":"queued","FW":"1.1.4_cl_t1"}
```

| `st` | `ok` | When it is sent |
|---|---|---|
| `queued` | true | At once: URL accepted, the update waits for stove OFF |
| `no_url` | false | At once: no URL in the command |
| `dl_fail` | false | Download failed after 5 tries (HTTP status not 200). Sent at the next connection (next stove ON) |
| `file_bad` | false | Downloaded file missing or incomplete. Sent at the next connection |
| `bk_fail` | false | Backup of the stored blocks to the modem not verified, update dropped (`Er-b`). Sent at the next connection |
| `updated` | true | First connection after the reboot into the new image; `FW` is the new version |
| `iap_fail` | false | First connection after the reboot: the bootloader did not apply the image (it gave up before erasing the application) and the old one is running; `FW` is the old version |

- The update runs at stove OFF, when MQTT is not allowed, so every later status waits for the next stove ON and connection. If it cannot be sent then (another publish in flight), it is tried again in the main loop.
- `updated` survives the reboot through one word in the runtime parameters (`fw_cid` = cid + 1, written just before the reboot into the bootloader and cleared once `updated` is written). It is sent once; an MCU reset afterwards does not repeat it.
- `updated` or `iap_fail`: just before the reboot a marker word is written at 0x18BFC, the last word of the application area (reserved in `linker.lin`). The bootloader erases it with the application, so a marker still set at the next boot means the update was not applied. Same once-only rule as `updated`.
- If the device is reset before stove ON, a pending `dl_fail` / `file_bad` / `bk_fail` (RAM only) is lost; `updated` is not.

### `qos` — set MQTT QoS directly

```json
{ "ty": "qos", "cid": 2001, "data": 0 }
{ "ty": "qos", "cid": 2002, "data": { "qos": 1 } }
{ "ty": "qos", "cid": 2003, "qos": 2 }
```
Range 0–2. Saved to EEPROM only if the value changes. Response includes `params`.

### `lb` — load balancer / max power cap

```json
{ "ty": "lb", "cid": 3001, "data": { "maxPower": 6, "duration": 1800 } }
{ "ty": "lb", "cid": 3002, "data": { "max_power": 4 } }
{ "ty": "lb", "cid": 3003, "data": 8 }
```
- `maxPower` / `max_power`: 0–10. `duration`: seconds, ≥ 0.
- No `duration`, or `duration: 0` → 60 s (`DEFAULT_LOAD_BALANCER_DURATION`).
- Applied immediately: boost is cancelled on both zones if the cap is < 10, and any zone running above the cap is clamped. The cap clears when `device_time` passes `lb_cap_until_epoch`, so it needs a valid epoch.

### `rp` — read parameters back

```json
{ "ty": "rp", "cid": 4001 }
```
Re-reads runtime params from EEPROM into RAM and returns them in `params`. Use after every `pu` test, and to discard unsaved RAM changes (see §8).

### `rd` — reset to defaults

```json
{ "ty": "rd", "cid": 5001 }
```
Restores the §4 defaults (ICCID fold is kept), writes EEPROM, returns `ok: true` without `params`. Follow with `rp` to see the values.

### `mr` — request meta now

```json
{ "ty": "mr", "cid": 6001 }
```
Queues a meta payload through the normal send path. Handy to confirm `sendMeta` / `payloadMode` changes.

### `gr` — GSM reboot (1.1.4)

```json
{ "ty": "gr", "cid": 6101 }
```
Power-cycles the A7682E through PWRKEY (`GSMreboot()`, the same routine as the factory long left-plate hold), then restarts network bring-up from the beginning (CGSN/epoch retries reset, `NETWORK_INIT` after 5 s). No options.

### `fr` — firmware factory reset (1.1.4)

```json
{ "ty": "fr", "cid": 6201 }
```
Same as the factory long right-plate hold, run remotely. In order:

1. Erases **all stored cooking blocks**, uploaded or not (`Emulated_EEPROM_Erase_All_Cook_Sessions()`).
2. Resets runtime parameters to the §4 defaults and writes them to flash (`params_reset_to_defaults()` + `Emulated_EEPROM_Write_RuntimeParams()`).
3. Blinks all red LEDs twice, then `NVIC_SystemReset()` into the application (`BOOT_MODE_AP`).

**Kept:** serial ID, secret key, and the ICCID fold used for the payload `mid`. The serial and key share a flash page with the runtime parameters, so the device compares them before and after the write and logs `[SYS] fr: serial/key changed…` if they differ. After boot the device sends meta once, as on any reset. No options.

### When `gr` and `fr` run

Both return `ok:true` as soon as they are queued (only `cid`, `ok`, `sid`). The action itself waits, like `fw`, until **all** of these hold:

| Condition | Why |
|---|---|
| Stove in `STATE_ONOFF` for at least 5 s | Never interrupt cooking; let the stove-off teardown and `CSCLK` finish |
| No publish waiting for `+CMQTTPUB` and no cook upload in progress | The response and any cook chunk get their PUBACK first |
| No `fw` / `fota` pending or running | The update owns the modem; it ends in a reboot (which drops the queued request) or gives the modem back |

While `gr` runs (up to ~45 s, blocking) the loading animation shows and the ON key is ignored, as during `fw`. If both are queued, `gr` runs first, then `fr`. The request is held in RAM only, so any reset before the stove is turned off drops it. Since MQTT is not connected in `STATE_ONOFF`, there is no completion message; check the next meta (`fr`: boot meta with default parameters; `gr`: device reconnects on the next stove ON) or the debug log (`[GSM] gr: done…`, `[SYS] fr: factory reset, n sessions erased`).

### `GR` / `FR` by SMS (1.1.4)

Same two actions, for stoves that cannot be reached over MQTT. Text, any case and spacing:

```
ATEC <PIN> GR      GSM reboot
ATEC <PIN> FR      factory reset
ATEC <PIN> QOS n   MQTT QoS n = 0, 1 or 2 (2026-12-17)
```

`QOS` is applied as soon as the SMS is read (not at stove OFF), stored in flash, and has the same effect as the MQTT `qos` command: it sets the QoS of meta, error and response publishes; cooking data is always published with QoS 1 or 2. `QOS` with no value or a value above 2 is a bad format and the SMS is deleted. Confirm with `rp` or the debug log (`[CMD] sms QOS n applied`).

- **PIN:** 6 digits, different for every stove, worked out from the serial ID and secret key. Nothing new is stored on the device. Get it with `python utilities/sms_pin.py <serial> <secret_key_hex>` (key as 32 hex digits, bytes in flash order). On a stove whose key was never programmed (all `FF`) the PIN depends on the serial only — the tool warns.
- **Wrong PIN:** after 5 wrong PINs, SMS commands are refused until the next MCU reset (debug log `sms … locked`).
- **No reply SMS.** Accepted commands are queued and run exactly like the MQTT `gr` / `fr` (next stove OFF, same conditions as above). Confirm with the next meta or the debug log (`[CMD] sms GR queued…`).
- **When SMS are read:** new SMS are stored in modem memory (`AT+CNMI=2,0`). Each pass reads SIM storage first (`AT+CPMS="SM","ME","ME"`), where the A76XX factory default put SMS that arrived before the first 1.1.4 sweep, then modem memory (`"ME"`); a SIM without SMS storage skips the first part (2026-12-17, SMS-08). The stove reads them while it is on and the network is up (`NETWORK_READY` or `CONNECTED`): once each time it is turned on, then every 5 min, up to 5 per pass. An SMS sent while the stove is off waits in the modem and is read on the next stove ON. Every SMS read is deleted, command or not.
- **PDU mode:** SMS are read with `AT+CMGF=0` (hex). The UART0 interrupt treats any `{…}` on the line as an MQTT command, so SMS text must never cross the UART in clear. Before 1.1.4, `connect()` set text-mode direct delivery (`CMGF=1`, `CNMI=2,2`), so an SMS containing a JSON command would have been run with no check; 1.1.4 removes that.
- Plain 7-bit and UCS2 SMS are accepted, with or without a user-data header. SMS whose PDU is over 200 hex characters (about 70+ characters of text) are not commands and are just deleted.
- **Replay:** the PIN does not change, so anyone who sees one SMS can resend it.

---

## 7. Suggested test sequence

| Step | Send | Check |
|---|---|---|
| 1 | `{"ty":"rp","cid":9001}` | Baseline `params` |
| 2 | `{"ty":"pu","cid":9002,"data":{"keepAlive":300,"payloadMode":"essential"}}` | `ok:true`, `ka:300`, `pm:"essential"` |
| 3 | Power-cycle the stove, then `{"ty":"rp","cid":9003}` | Values survived reboot (EEPROM write) |
| 4 | `{"ty":"pu","cid":9004,"data":{"keepAlive":5}}` | `ok:false`, `ka` still 300 |
| 5 | `{"ty":"pu","cid":9004,"data":{"keepAlive":400}}` | **No response** (duplicate `cid`) |
| 6 | `{"ty":"lb","cid":9005,"data":{"maxPower":5,"duration":120}}` while cooking at level 9 | Zone drops to 5, back to 10 cap after ~120 s |
| 7 | `{"ty":"mr","cid":9006}` | Meta arrives in essential format |
| 8 | `{"ty":"rd","cid":9007}` then `{"ty":"rp","cid":9008}` | All §4 defaults |
| 9 | `{"ty":"gr","cid":9009}` while on, then turn the stove off | `ok:true` at once; ~5 s after OFF the loading animation runs and the modem power-cycles; next stove ON reconnects |
| 10 | `pu` some non-default values, cook to store blocks, then `{"ty":"fr","cid":9010}` while cooking and turn the stove off | `ok:true` at once; cooking not interrupted; ~5 s after OFF red LEDs blink twice and the MCU resets; session count 0; `rp` shows §4 defaults; serial and key unchanged (factory CLI); `mid` unchanged |
| 11 | `{"ty":"fw",...}` then `{"ty":"fr","cid":9011}`, stove off | Update runs first; `fr` is dropped by the IAP reboot |
| 12 | SMS `ATEC <PIN> GR` while the stove is on and connected | Within 5 min `[CMD] sms GR queued`; at stove OFF the modem power-cycles; SMS gone from the modem (`AT+CMGL=4` empty in GSM bridge) |
| 13 | SMS `ATEC <PIN> FR` with the stove off, then turn it on, then off | Read at stove ON; factory reset at OFF (as step 10) |
| 14 | SMS `ATEC 000000 FR` five times, then the right PIN | Five `wrong PIN`, then `locked`; nothing queued; works again after an MCU reset |
| 15 | SMS `{"ty":"fr","cid":9015}` and SMS `hello` | Both deleted, nothing runs |
| 16 | SMS `ATEC <PIN> QOS 0` while on, then `{"ty":"rp","cid":9016}` | Within 5 min `[CMD] sms QOS 0 applied`; `rp` shows `qos:0` |
| 17 | `{"ty":"fw","cid":9017,...}` with a good image, stove off, wait for the reboot, stove on | `st:"queued"` at once; after the reboot and connect `{"cid":9017,"ok":true,...,"st":"updated","FW":"<new>"}` |
| 18 | `{"ty":"fw","cid":9018,"data":"https://<host>/missing.hex"}`, stove off, then on | At the next connection `{"cid":9018,"ok":false,...,"st":"dl_fail"}`; no reboot |
| 19 | always_on, connected: `{"ty":"pu","cid":9019,"data":{"keepAlive":300}}` | Within a few seconds the device reconnects; debug log `ka/ps changed: reconnect to apply`, `AT+CMQTTCONNECT=…,300,…` |
| 20 | Cook to store blocks, then `{"ty":"fw","cid":9020,...,"usageBackup":false}`, stove off, wait for the reboot, stove on | `st:"queued"`; no backup file written (debug log `backup off (usageBackup=0)`); after the reboot `st:"updated"` and the session count is 0 |

---

## 8. Caveats found while reading the code

1. ~~A failed `pu` can still change RAM.~~ Fixed 2026-12-17: `pu` is all or nothing. If any option is rejected, or the parameters cannot be written to flash, RAM is restored, no reconnect is started, and the response is `ok:false` with the unchanged set. Example: `{"ty":"pu","cid":7001,"data":{"keepAlive":300,"numCookBlock":20}}` → `ok:false`, `ka` stays 600.
2. ~~`metaFreqHz` above 1 Hz sets the meta interval to 0.~~ Fixed 2026-12-15: values above 1 Hz are rejected (`ok:false`, nothing changed). `0.5` → 2 s, `0.001` → 1000 s. Prefer `metaIntervalS`.
3. **`metaFreqHz` overrides `metaIntervalS`** when both are in the same command (it is processed later).
4. ~~Numeric strings go through `atoi`.~~ Fixed 2026-12-17: integer options take a whole JSON number or a string of digits only (`"5"`, `"-3"`). `"qos":"abc"`, `"numCookBlock":"5x"` and `"keepAlive":600.9` are rejected with `ok:false` and change nothing. Applies to `pu`, `qos` and `lb`.
5. **`persistentFlag` with its current value** returns `ok:true` and rewrites EEPROM but does not raise `persistent_flag_changed`.
6. ~~Responses are lost when not connected.~~ Fixed 2026-12-17: the response is sent again (section 3). With several commands queued, only the newest unsent response is kept.
