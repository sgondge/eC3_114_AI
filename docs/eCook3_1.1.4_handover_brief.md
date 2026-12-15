# eCook3 firmware: next iteration handover brief
Generated: 2026-12-06 (rev 3, follow-up answers F1–F4 applied; rev 4, 2026-12-15: ed25519 marked out of scope) | Basis: project context + user clarifications | Target firmware baseline: v1.1.3.1 (repo `sgondge/eC3_114_AI`, commit `7be54d2`, 2026-11-25; identified from `project/AP/eCooker.c:18` `globalPayload.devID.FW = "1.1.3.1"` and `RELEASE/eC3_1131_23092026.hex`; confirmed by user, Q1)

---

## 0. How to use this document

**Purpose.** Sole briefing for designing and implementing eCook3 firmware v1.1.4 on top of v1.1.3.1. You have the repository; you do not have the project conversations, data or field evidence. Everything known is here.

**Evidence tags.**

| Tag | Meaning |
|---|---|
| **[V]** | Verified in firmware source, a release artefact or a project document. Source named. Line numbers refer to commit `7be54d2`. |
| **[S]** | Stated by the team in a project document, not independently verified here. |
| **[S-user Qn / Cn]** | Stated by the user (Sagar, firmware/hardware engineer, ATEC) in the clarification round. Qn = question number, Cn = contradiction number (see §12). |
| **[I]** | Inferred from evidence, not confirmed. |
| **[H]** | Hypothesis or proposed default. Untested. |

**Mandatory instruction.** Before relying on any [S], [S-user], [I] or [H] item, reconcile it against the actual firmware source and the SIMCom A7682E and Holtek HT32F54253 documentation. Where source and this document disagree, source wins; record the difference. [V] items cite a line: re-check the line, since the code may have moved.

**Documentation in the repo is partly stale** (see ISS-21). Trust code over `docs/` and `README.md`.

---

## 1. Mission, scope and design principles

**Objective.** Produce a running v1.1.4 build for rapid testing that implements the change list in `1.1.4 Firmware Specs.docx` (updated version, 2026-12-06) on the v1.1.3.1 baseline. [S: project description; S-user Q1, Q2]

**Scope: in** [S: `1.1.4 Firmware Specs.docx`; refined by S-user answers]

| # | Spec item | Sub-items | Status after clarification |
|---|---|---|---|
| 1 | Resolve the blue colour coding issue | ACK detection fix; unique identifier per payload; ring buffer or other ACK-detection mechanism; LIFO usage data | In scope. Top priority [I]. Definition in §3, ISS-01. |
| 2 | Offline data storage and fetching reliability | — | In scope. Definition: S-user Q5. |
| 3 | OTA: usage data backup on GSM module before OTA, encrypted | — | In scope. Approach: S-user Q3. |
| 4 | OTA Parameter Update performance | Essential mode payload and its connection strategy configuration; connection strategy "once" not working as expected | In scope. "once" defined: S-user Q6. "Performance" undefined (§12 U-03). |
| 5 | SMS and OTA based commands | GSM reboot; firmware reset; FW update status in OTA response; QoS parameter | **Deferred, marked "to do"** [S-user Q7]. Exception: QoS OTA command is specified now [S-user Q14]. |
| 6 | Add debug logs for analysis | Debug mode; daily connection log with timestamps in GSM memory, overwritten daily | In scope. Debug mode defined: S-user Q12. |
| 7 | OTA improvements (speed, reliability, success rate) | — | In scope. Target: S-user Q10. |
| 8 | Firmware OTA parameter update reliability and functionality | — | In scope. Failure not described (§12 U-03). |
| 9 | ~~ed25519 for payload encryption~~ | — | **Out of scope for 1.1.4.** Dropped by Sagar on 2026-12-15 (was "nice to have" [S: spec]). |
| 10 | Battery voltage detection improvement, charge and discharge state | — | In scope. Problem statement: S-user Q13. |
| 11 | 5 s delay before E0 on pot lift | — | In scope. Behaviour: S-user Q11. |
| 12 | 5V detection on PB2 | — | "Good to have"; additive only [S-user Q8]. |
| 13 | Fix option-byte page overlap | — | In scope [S-user C4]. |
| 14 | IAP security | — | **Priority** [S-user F1]. Effect on fielded units to be analysed after implementation (§12 U-01). |
| 15 | README and CHANGELOG update for 1.1.3.1 | — | In scope [S-user C1]. |
| — | ~~EEPROM full erase and hardfault with MCU option byte protection~~ | — | Already implemented. Verify, fix only if broken [S-user Q2]. |

**Scope: out**

- Dual-bank / two-image flash architecture. Keep the single AP image; use GSM module memory for any backup image or data [S-user C2].
- Changing the IAP bootloader on fielded units. Not possible over OTA [S-user Q3].
- Changing the cooking-block storage flash base address [S-user C4].
- Removing or replacing the I2C-based on/off (mains-loss) logic [S-user Q8].
- Changing `ERROR_STATE_THRESHOLD 500` [S-user Q11].
- Hardware changes. New hardware has PB2 5V detection; legacy hardware must stay supported [S-user Q8].
- ed25519 payload encryption (spec item 9, "nice to have"). Dropped from 1.1.4 on 2026-12-15 [S-user].

**Priorities.** The team gave no explicit ranking beyond the labels above ("nice to have", "good to have", "to do"). Proposed order [I]: (1) blue issue and data integrity, (2) offline storage reliability and option-byte fix, (3) OTA reliability and backup, (4) "once"/essential behaviour, (5) debug and logs, E0 delay, battery, QoS command, (6) PB2, (7) SMS/OTA commands (deferred).

**Design principles** [S-user unless tagged]

- All cooking data must be preserved; never overwrite the last stored block (Q5).
- A device must not end in a state where it stops being operable or repeats the same data indefinitely (Q5).
- Erase a block only after it is confirmed published (Q5).
- Must run on every fielded hardware variant and be OTA-deliverable through the existing IAP (Q3, Q8).

---

## 2. Product and platform baseline

### 2.1 Hardware

| Item | Value | Tag / source |
|---|---|---|
| MCU | Holtek HT32F54253, ARM Cortex-M0+ | [V] `README.md`; spec §3.1 |
| Flash | `LIBCFG_FLASH_SIZE` = `LIBCFG_FLASH_PAGESIZE * 127` = 0x1FC00 (127 KB usable); page size 1024 | [V] `library/HT32F5xxxx_Driver/inc/ht32f54243_53_libcfg.h:39,48` |
| SRAM | `LIBCFG_RAM_SIZE` = `1024 * 16` | [V] same file `:49` |
| Stack / heap | `Stack_Size EQU 0xA00`; `Heap_Size EQU 0x1800` | [V] `MDK_ARMv5/startup_ht32f5xxxx_09.s:60,73` |
| Hardware AES | No `LIBCFG_AES` in the 54253 libcfg; hardware CRC present (`LIBCFG_CRC (1)`) | [V] libcfg `:62`; absence [I] |
| Modem | SIMCom A7682E Cat-1 LTE, UART0 115200 (PB9 TX / PB12 RX) | [V] spec §3.1; guide §2 |
| Modem control | PWRKEY PB3 (pulse high), STATUS PB6 (active-low) | [V] spec §4.2 |
| Power boards | I2C masters; MCU is slave `0x50` on I2C0 (PC8/PC9, left) and I2C1 (PB7/PB8, right), 100 kHz | [V] spec §4.1, §7 |
| Battery | LiFePO4; ADC CH9 on PA7; CHG status PD0 (active-low) | [V] spec §3.1, §8.2 |
| Battery ADC math | `gBatVoltage = level/4095.0 * 3.2 * 2` | [V] `project/AP/Utils.c:468-477` |
| 5V detect | PB2 input, pull-up; read into `pb2_status` at `main.c:847`. Present on new hardware only. | [V] `GPIO.c:59-85`, `main.c:106,847`; [S-user Q8] |
| RTC | Internal LSE 32.768 kHz | [V] spec §3.1 |
| Watchdog | Hardware WDT, kicked from BFTM0 (~200 ms) and long operations; IAP calls `WDT_DeInit()` | [V] guide §5.12, §6.2 |
| Power supply ICs | Buck-boost SC8724 and LDO TMI6036-33 on schematic `sch_110`; SC8710 selected in a later design study. Fielded variant not established. | [S] prior hardware review notes, not in project files |
| Antenna | Fielded: XX0-ANT-006. Candidate XX0-ANT-922K, ~+7.2–7.4 dB on B5/B8/B20 in TRP testing; not signed off. | [S] prior antenna evaluation notes, not in project files |

### 2.2 Flash map (as built)

| Region | Address | Notes | Tag |
|---|---|---|---|
| IAP bootloader | 0x00000000 – 0x00002FFF | `IAP_CODE_SIZE (1024 * 12)` | [V] `project/IAP/ht32_board_config.h:31` |
| Serial ID | `SERIAL_ID_ADDRESS 0x00002C00` | Inside IAP range on purpose, so no OTA or AP erase removes it | [V] `EEPROM.h:10`; [S-user C3] |
| Secret key | `SECRET_KEY_ADDRESS 0x00002C04` (16 bytes) | Same | [V] `EEPROM.h:11` |
| Runtime params | `RUNTIME_PARAMS_ADDRESS 0x00002C20` | Same flash page as serial ID and secret key (ISS-20) | [V] `EEPROM.h:22` |
| AP image | 0x00003000 – 0x00016693 (v1.1.3.1 AP hex: 79,508 bytes) | Region available to code ends at 0x18BFF | [V] parsed `RELEASE/eC3_1131_AP_23092026.hex` |
| Legacy cook slot | `EEPROM_Address 0x0000FF90` | Lies inside the AP code range (ISS-24) | [V] `EEPROM.h:5` |
| Session count | `NUMBER_COOKING_SESSIONS_ADDRESS 0x00018C00` | `int32_t` | [V] `EEPROM.h:13` |
| Session store | `COOK_SESSION_BASE_ADDR 0x00019000` – `COOK_SESSION_MAX_ADDR 0x0001FF00` | `COOK_SESSION_SIZE 20`; `COOK_SESSION_MAX_COUNT` evaluates to 1420 | [V] `EEPROM.h:14-17` |
| Option-byte page | starts 0x0001FC00 (= `LIBCFG_FLASH_SIZE`), aliased at 0x1FF00000 | Erasing with option-byte protection enabled hard-faults | [V] comment `EEPROM.c:138-140` |
| Plate meta | `PLATE_NUMBER_ADDRESS` = `META_INFO_START_ADDRESS 0x0001FF04` | Inside the option-byte page | [V] `EEPROM.h:19-20` |

SRAM control words (survive `NVIC_SystemReset`): `BOOT_MODE` at 0x20000000 (`BOOT_MODE_AP 0x55AAFAF0`, `BOOT_MODE_IAP 0x55AAFAF5`); `IAP_RETRY_COUNT` at +4 (`MAX_IAP_RETRIES (5)`); `IAP_FLASH_ERASED_FLAG` at +8 (`IAP_FLASH_ERASED_MAGIC (0xDEAD1234)`). [V] `project/IAP/ht32_board_config.h:39-51`

**Flash headroom.** 0x18C00 − 0x16694 = 9,580 bytes free for AP code before the session-count page. [V computed from hex] All 1.1.4 features must fit in this unless code is reclaimed.

### 2.3 Cloud and protocol stack

| Item | Value | Tag / source |
|---|---|---|
| Broker | AWS IoT Core, `tcp://a3b6socfqdtpq4-ats.iot.ap-southeast-1.amazonaws.com:8883` | [V] `Payload.c:1510` |
| TLS (MQTT) | `AT+CSSLCFG="sslversion",0,4`; `"authmode",0,2`; `cacert.pem`, `clientcert.pem`, `clientkey.pem` on modem FS; `"ignorertctime",0,1`; `"enableSNI",0,1` | [V] `Payload.c` `connect()` |
| MQTT | SIMCom `AT+CMQTT*`; client id = serial (`AT+CMQTTACCQ=0,"<serial>",1`); `AT+CMQTTCFG="version",0,4` | [V] `Payload.c` `connect()` |
| Telemetry topic | `usage-raw-data-topic-prod` (`AT+CMQTTTOPIC=0,25`) | [V] `Payload.c:66-70` |
| Retry-diagnostic topic | `device-retry-topic` | [V] spec §12.5 |
| Command response topic | `resp/<serial_number>` | [V] spec §10.1 |
| Publish | `AT+CMQTTPUB=0,1,60` (QoS 1 hard-coded for telemetry); response helper uses `AT+CMQTTPUB=0,%d,60` | [V] `Payload.c:88,1064`; `Utils.c:263` |
| OTA (MCU) | `fw` command → HTTP(S) GET to modem FS file `eCook3_OTA_TEST1.hex` → reboot into IAP → IAP programs AP via `AT+CFTRANTX` | [V] guide §7.1; `Payload.c:1940-2084`; `IAP/main.c` |
| OTA (modem) | `fota` → `AT+CFOTA=0,1,"<url>","<usr>","<pwd>"` | [V] spec §10.4.2 |
| Backend | IoT Core → MongoDB (raw) → Lambda → PostgreSQL/MySQL → EC2 synchroniser → QuickSight; AWS `ap-southeast-1`; owned by ATEC Engineering/Technology team | [S] `ATEC_Data_Infrastructure_Technical_Documentation 1.pdf` §4, §12 |
| Backend dedup | CBID = f(serial_number, on_time, off_time, pan), primary key; DDID = f(serial_number, pwr, pwrC, duration, pan, pg), secondary | [S] same PDF §10.4 |
| Backend bounds | Max 3,200 W per cooking block; `onT` >70 days older than `created_at` or in the future → block assigned to `created_at` date | [S] same PDF §10.2, §10.3 |
| Remote config | Engineering console can change payload presets remotely from FW 1.1.0 | [S] same PDF §5.1 |

### 2.4 Connectivity providers

- ICCID prefix `894573` → APN `onomondo`; all other SIMs → Aeris APN `iot-eu.aer.net`. [V] `docs/CHANGELOG.md` 1.1.3; guide §5.3
- SIM-level traces are available through Onomondo. [S] prior PCAP forensics notes

### 2.5 Firmware lineage

| Version | Date | Notes | Tag |
|---|---|---|---|
| 1.0.1 – 1.0.4b | Feb–Apr 2025 | Non-OTA images in `RELEASE/Archives/Non-OTA/` | [V] repo |
| 1.1.0 | 2026-01-06 | OTA command framework, runtime params, IAP 12 KB | [V] `docs/CHANGELOG.md` |
| 1.1.1 | 2026-03-24 | OTA and connectivity hardening, FOTA path | [V] same |
| 1.1.2 | 2026-04-02 | `AT+CLBS=0`, CLBS retry on GSM reset, 20-digit ICCID | [V] same |
| 1.1.3 | 2026-08-11 | Duplicate handling (`g_check_cook_publish`), 15 s OFF debounce, connect URC parsing, Onomondo APN, device-time timestamps | [V] same |
| **1.1.3.1** | hex dated 2026-09-23 | **Baseline.** Not described in CHANGELOG, README or spec. Diff vs 1.1.3 not available (single-commit repo). | [V] `eCooker.c:18`, `RELEASE/`; [S-user Q1] |

Upstream repository named in docs: `github.com/atecglobal/eCOOK3_firmware_OTA`, branch `eC3_113_enhancement`. Working repo for this task: `github.com/sgondge/eC3_114_AI` (public). [V] spec header; README

### 2.6 Fleet

| Firmware | Units | Tag |
|---|---|---|
| 1.1.3.1 | 25.8 K | [S-user Q15] |
| 1.1.2 | 16.5 K | [S-user Q15] |
| 1.1.3 | 11.4 K | [S-user Q15] |
| 1.1.0 | 8.6 K | [S-user Q15] |
| 1.1.1 | 2.6 K | [S-user Q15] |
| **Sum** | **64.9 K** | computed |

Conflict: the data-infrastructure document states "approximately 75,000 connected devices" (November 2026) [S: PDF §1]. The ~10 K difference is not explained; non-OTA 1.0.x units are a possible cause [H]. See §12 U-07.

### 2.7 Build, tools and constraints

- Keil µVision 5, ARM MDK Compiler V5.06 update 7 (build 960); workspace under `MDK_ARMv5/` (`eCOOK3_IAP.uvmpw`, `IAP.uvprojx`). [V] `README.md`
- Factory/recovery flash: e-Link32 Pro ICP with the combined hex. Field OTA: AP-only hex. [V] `README.md`
- Static analysis: cppcheck reports in `cppcheck/reports/` (AP: 45 findings: 33 style, 6 warning, 4 portability, 2 error). [V] `cppcheck/reports/AP_cppcheck.txt`
- CI: GitHub Actions on a self-hosted Windows runner with `UV4.exe` headless build has been set up for the upstream project. [S] prior notes; not present in this repo [V]
- Data budget and KPI targets: §10.

---

## 3. Operating reality

| Fact | Tag / source |
|---|---|
| The stove is mains powered; the LiFePO4 battery backs up the MCU. | [V] spec §3.1 |
| On mains loss all four I2C lines go high; firmware forces OFF, closes sessions and puts the modem in `AT+CSCLK=2`. | [V] spec §7.4; `main.c:738-810` |
| MQTT connect is blocked in `STATE_ONOFF` and `STATE_FACTORY` (`mqttConnectAllowed()`). The device only talks to the cloud while the stove is on. | [V] guide §5.3; `Payload.c` `connect()` |
| Default strategy is `CONN_ON_DEMAND`: connect around stove activity, upload, disconnect. Default keep-alive 600 s. | [V] spec §3.4.3 |
| Meta payload is never the sole reason to open MQTT; it piggybacks on an existing session. | [V] comment `Payload.c:1314` |
| Sessions shorter than 5 s are discarded; sessions are capped at 7200 s. Auto-shutoff after 10 min idle at zero power or 2 h active cooking. | [V] spec §6.1, §14.3 |
| Devices operate in areas with intermittent connectivity; backfill is expected when connectivity returns. | [S] PDF §19 |
| Users are households at the "Base of the Pyramid"; usage data drives carbon-credit generation, so lost or duplicated blocks have direct financial impact. | [S] PDF §2, §13.3 |
| Field status colour codes (dashboard): **Green** = device connected to the backend and sent new cooking data. **Yellow** = device connected to the network but unable to connect to MQTT and publish. **Blue** = device keeps sending the same data (same meta payload, or the same stored cooking data) repeatedly. | [S-user Q1, Q3] |
| Share of fleet in Blue: ~20% (Q10) / "few thousands" (Q1). The two figures disagree if the base is 64.9 K (20% = ~13 K). | [S-user]; conflict noted in §12 U-08 |
| Real plug-in patterns, session counts per day, battery drain rates: | Not established in context. |

Design consequences [I]: the upload window is the time the stove is on plus whatever runs before sleep; anything that must reach the cloud has to complete, or be safely resumable, within that window. OTA runs only in `STATE_ONOFF`, i.e. when the user has switched the stove off, which is also when mains may be removed.

---

## 4. Issue register

Fix status values: none / proposed / implemented / field-confirmed. "Fixed in" refers to firmware version.

| ID | Issue | Symptom observed | Root cause (tag) | Evidence and source | Scale / impact | Fix status | Firmware location | Fixed in |
|---|---|---|---|---|---|---|---|---|
| ISS-01 | Blue colour code | Device re-sends the same meta payload or the same stored cooking data repeatedly | Device misses PUBACK (`+CMQTTPUB: 0,0`) and re-sends [S-user Q1]. Mechanism in code: ISS-02, ISS-03 [I] | User statement; code paths below | ~20% of fleet [S-user Q10] | none | `Payload.c` publish/ACK path; `utilities/UART0.c:28-49` | — |
| ISS-02 | Meta publish not ACK-gated | Repeated meta payloads | `send24Hrs()` calls `metaMarkSent()` when `AT+CMQTTPUB=0,1,60` returns `OK`, not on `+CMQTTPUB: 0,0`. `publishMQTTWithRetry()` repeats the whole topic/payload/pub sequence up to `MAX_MQTT_PUBLISH_RETRIES 5` if any step misses its reply. `send_last_rtc_meta` is RAM-only and 0 after every MCU reset, so first meta is due at every boot. [V code; link to field symptom I] | `Payload.c:57-102, 176-205, 757-832` | Part of ISS-01 | none | as cited | — |
| ISS-03 | Cook publish ACK wait and retry | Same cooking chunk re-sent | Result is detected by an ISR-side matcher that increments `gsm_mqtt_pub_seq` on any `+CMQTTPUB: 0,<d>` line; `cookPubResult()` treats any later line as this publish's result. No ACK within `COOK_PUBLISH_ACK_TIMEOUT_S 60U` → `cookPublishFailed()` → same chunk re-sent; after `MAX_RETRY_PUBLISH_RESP 5` misses → `cookPublishStop()` → wait `COOK_UPLOAD_BACKOFF_S 600UL` → retry again, with no TTL or give-up. A PUBACK belonging to a meta/error/response publish can be taken for the cook publish. [V code; field link I] | `Payload.c:51-56, 1618-1712`; `UART0.c:28-49` | Part of ISS-01; 60% duplicate-block rate [S-user Q10] | partial (1.1.3 added `g_check_cook_publish`) | as cited | — |
| ISS-04 | Session store overlaps option-byte page | Sessions that can be written but not erased; possible hardfault | `COOK_SESSION_MAX_ADDR 0x0001FF00` and `PLATE_NUMBER_ADDRESS 0x0001FF04` lie in the option-byte page (from 0x1FC00). Erase paths stop before that page; slots from index 1382 upward (0x1FBF8 onward) are not erasable. [V code; never observed in field: S-user Q2] | `EEPROM.h:15-20`; `EEPROM.c:138-147, 196-208` | Only when stored count > 1382; plausible when uploads fail for long periods [S-user Q2] | none; fix required without moving base address [S-user C4] | `EEPROM.h`, `EEPROM.c` | — |
| ISS-05 | Store-full behaviour | Loss of the record at the last index | `closeSession()` calls `Emulated_EEPROM_Overwrite_Last_Cook_Session()` when `sess_count >= COOK_SESSION_MAX_COUNT`; this page-erases the page of the last slot (option-byte page at the current max). [V] | `FSM.c:169-171`; `EEPROM.c` | Data loss at capacity | none; replacement behaviour specified in REQ-08 | as cited | — |
| ISS-06 | OTA erases stored sessions | Stored cooking data lost on every MCU OTA | IAP erases every page from `IAP_APFLASH_START` (0x3000) to `IAP_APFLASH_END` (`LIBCFG_FLASH_SIZE - 1` = 0x1FBFF). This range contains the session count (0x18C00) and the session store. [V] | `IAP/main.c:316-318`; `IAP/iap_handler.h:28-29` | Every OTA on a device with un-uploaded sessions | none; backup approach agreed (REQ-10) | IAP (cannot change in field) | — |
| ISS-07 | OTA success rate | About half of OTA attempts fail | Not established. Candidate contributors in ISS-08, §5.2 [H] | [S-user Q10] | Current 50%, target 100% | none | `main.c` `update()`/`updateSwitch()`/`fileSwitch()`; `Payload.c` `fwDownload()`; `IAP/main.c` | — |
| ISS-08 | IAP integrity and security gaps | — | Intel HEX line checksum parsed but not verified; running `CRC16` accumulated but not compared; ARC4 sources not linked; `iap_config.h` security flags inactive. AP is erased before the image is validated; after erase IAP retries forever. [V per guide] | `docs/eCOOK3_Firmware_Functionality_Guide.md` §6.2–6.5, §10.10; spec §11.3 claims the opposite | All fielded units | none; requested [S-user C6] | `IAP/main.c`, `IAP/crc16.c`, `IAP/arc4.c` | — |
| ISS-09 | `CONN_ONCE` has no once-per-day gate | "once" strategy "not working as expected" | Code runs meta → errors → sessions → `mqttFullTeardown()` each time; nothing limits it to one connection per day. Required behaviour is one connection per day (REQ-12). [V code vs S-user Q6] | `Payload.c:1330-1392` | Devices configured `once` | none | as cited | — |
| ISS-10 | Chunk threshold in `PAYLOAD_ALL` | A remainder smaller than `num_cooking_blocks` may never upload in `always_on`/`on_demand` | Scheduler requires `Emulated_EEPROM_Read_Cooking_Session_Num() >= g_params.num_cooking_blocks`. Whether the `EVENT_OFF` path at `main.c:478-490` bypasses this is not checked. [I] | `Payload.c:1289-1291`; `main.c:478-490` | Unknown | none | as cited | — |
| ISS-11 | Duplicate cooking blocks with shifted timestamps | Inflated usage | Firmware bug in 1.1.0–1.1.2 generated duplicates whose on/off times differed slightly, defeating CBID; addressed by OTA; backend added DDID. [S] | PDF §10.4.1 | "majority concentrated within a relatively small percentage of the fleet" [S]; 27.7 K units still on 1.1.0–1.1.2 [S-user Q15] | implemented (which version: not stated) | — | 1.1.3 [I] |
| ISS-12 | Device-time timestamps | `onT`/`offT`/`ts` are seconds-since-boot when no valid epoch | By design since 1.1.3. No in-payload flag marks them; `tsf` from spec §20.3 is not implemented. Backend re-dates blocks older than 70 days. [V code; S-user C5] | `FSM.c:157-164, 204`; `Payload.c:757-768`; CHANGELOG 1.1.3; PDF §10.3 | Any session without CLBS sync | none | as cited | — |
| ISS-13 | Battery state unreliable | Battery voltage reads above 3.5 V even when fully charged or not connected; CHG status unreliable | Not established [S-user Q13] | User statement; ADC config `batVoltage.c`, `Utils.c:468-477` | All units reporting `BatV` | none | `batVoltage.c`, `Utils.c`, `Payload.c:776-783` | — |
| ISS-14 | E0 shown immediately on pot lift | Error display/beep on brief pot lift | No delay between power-board error code 0 and UI error handling. EC2 product had a 5 s delay. [S: spec; V code has no delay] | `main.c:685-703`; `GPTM0.c:172-175` | All units | none | as cited | — |
| ISS-15 | Slow on/off (mains) detection | — | Detection relies on I2C line/master-presence heuristics. `pb2_status` is read but is not the detection path. [V] | `main.c:738-756, 847`; CHANGELOG 1.1.3 known issues | All units | none; additive PB2 check wanted (REQ-20) | as cited | — |
| ISS-16 | Data use above target | 1.6–1.8 MB per month per device | Not established. Prior analysis attributed most bytes to TLS handshakes and retransmissions [S: prior PCAP notes] | [S-user Q10] | Target 1.5 MB/month | none | — | — |
| KI-01 | CLBS retry storm | Repeated `AT+CLBS` in regions absent from SIMCom's LBS database | Unbounded `loc_retry`; missing `clbs_has_ever_succeeded` NVM flag [S: prior notes] | Now: `CLBS_MAX_MODEM_ATTEMPTS 5` (`Utils.h:62`, `Utils.c:864`), `AT+CLBS=0` before `AT+CLBS=4` (`Utils.c:875-881`). No `clbs_has_ever_succeeded` or `loc_retry` identifier in source. [V] | — | implemented; "fixed in 1.1.3.1" [S-user Q9]; re-assess | `Utils.c`, `RTC.c:303` | 1.1.1–1.1.2 [V CHANGELOG] |
| KI-02 | TCP ACK stall during TLS certificate delivery | ~54%+ wasted bytes per session [S: prior notes] | TCP receive buffer overflow on A7682E [S] | Now: `AT+CSOC="Mss",1240` via `gsmApplyA7682eUpstreamTcpMssClamp()` (`gsm.c:27-35`) [V] | — | implemented [S-user Q9]; re-assess | `gsm.c` | ≤1.1.3.1 |
| KI-03 | Indefinite MQTT block retransmission | ~7,334 of 38,778 blocks unacknowledged fleet-wide (date window not recorded) [S: prior notes] | No TTL or retry cap [S] | Now: retry cap 5 then 600 s backoff, but retries resume indefinitely (ISS-03) [V] | — | partial [V]; "fixed" [S-user Q9]; re-assess | `Payload.c` | 1.1.3 |
| KI-04 | UART noise causing 10× TLS handshakes | — | UART noise; resolved by a 10 ms inter-character-delay patch, validated by before/after PCAP [S: prior notes] | No 10 ms inter-character delay located in AP source; `delay()` is a 42-tick wait after each AT line (`UART0.c:391-396`) [V]. Location of the patch unknown. | — | "fixed" [S-user Q9]; not located in code; re-assess | `utilities/UART0.c` | — |
| KI-05 | DNS storm | 20+ DNS queries per reconnection [S: prior notes] | Not established | No DNS configuration command in AP source [V] | — | "fixed" [S-user Q9]; not verifiable from source; re-assess | — | — |
| KI-06 | CLBS double call in secondary boot paths | — | [S: prior notes] | CLBS result cache and `gsmNetworkReadyForClbs()` gate present (`Utils.c:855-866`) [V] | — | implemented [S-user Q9]; re-assess | `Utils.c`, `main.c:572-640` | — |
| ISS-18 | Secret in source | — | `X-API-Key` header value hard-coded in `fwDownload()`; working repo is public. [V] | `Payload.c:1989` | Any party with the key can call the firmware-download API [I] | none | as cited | — |
| ISS-19 | SMS path half-enabled | — | `connect()` sends `AT+CMGF=1` and `AT+CNMI=2,2,0,0,0` (SMS text routed to UART as `+CMT`). No `+CMT` parser exists. The UART JSON framer captures any `{...}` on UART0, so an SMS containing a flat JSON command may reach `dispatch_command()` unauthenticated. [V code; behaviour I] | `Payload.c` `connect()`; `UART0.c:51-60`; `main.c` `process_uart_json_messages()` | Unknown | none | as cited | — |
| ISS-20 | Runtime params share a page with identity | — | `RUNTIME_PARAMS_ADDRESS 0x00002C20` is in the same 1 KB page as serial ID and secret key; a params update that needs `0→1` flips erases and rewrites that page. Power loss mid-write could lose identity. [V layout; risk I] | `EEPROM.h:10-22`; spec §3.4.3 | Every `pu`/`rd`/`lb` write | none | `EEPROM.c` | — |
| ISS-21 | Stale documentation | — | README/CHANGELOG/spec name 1.1.3 as current; spec §11.1 says `AT+FSREAD` (code: `AT+CFTRANTX`); spec §3.1 128 KB vs §3.4.2 127 KB; AP region labelled "~92 KB" (0x3000–0x17FFF is 84 KB); spec §11.3 says ARC4/key/digest are enabled; spec §20 says `cbid`, `tsf`, `tx_payload_crc` are mandatory from v1.1.2 but none exist in AP source. [V] | `README.md`, `docs/` | Misleads implementers | none; update required [S-user C1] | `docs/`, `README.md` | — |
| ISS-22 | Flash headroom | — | 9,580 bytes free in the AP region. [V computed] | §2.2 | Constrains all 1.1.4 features | — | — | — |
| ISS-23 | Faults are silent | — | AP HardFault handler resets immediately; no fault record is stored or reported. [V per guide] | guide §5.14; `ht32f5xxxx_01_it.c` | Hides root causes in the field | none | as cited | — |
| ISS-24 | Legacy slot inside code | — | `EEPROM_Address 0x0000FF90` is inside the AP image range (0x3000–0x16693). Whether `EEPROM_Write_Cook`/`Emulated_EEPROM_Write` is still called is not checked. [V address; I risk] | `EEPROM.h:5` | Unknown | none | `EEPROM.c` | — |
| ISS-25 | Keep-alive range mismatch | — | `pu` accepts `keepAlive` 10–86400; `connect()` clamps to 10–1200. [V] | spec §10.3; `Payload.c` `connect()` | Reported param differs from applied value | none | as cited | — |
| ISS-26 | Option-byte erase hardfault | Hardfault on full erase with option-byte protection | Erase loop reached the option-byte page | Guard implemented in `Emulated_EEPROM_Erase_All_Cook_Sessions()` and `Emulated_EEPROM_Delete_Cook_Sessions_Range()` [V]; `Emulated_EEPROM_Overwrite_Last_Cook_Session()` not guarded [I] | — | implemented; verify [S-user Q2] | `EEPROM.c:133-160, 168-215` | 1.1.3.1 [I] |

Checked and not found in context: forbidden-network lockouts as a field issue (an FPLMN clear routine exists, §6.2); SoftSIM problems; MTU problems other than KI-02.

---

## 5. Findings from field data and diagnostics

No raw datasets, traces or test reports are in the project. Figures below are team statements.

### 5.1 Connectivity

- KI-01 to KI-06 taxonomy from Onomondo SIM-level PCAP forensics (early work March 2026). [S: prior notes]
- TLS 1.2 mutual TLS with a 4-level AWS certificate chain on all devices; no TLS session resumption in the A7682E AT stack, no workaround; ~5–6 KB per handshake; ~78% overhead-to-payload ratio fleet-wide. [S: prior notes; sample size and window not recorded]
- Backend troubleshooting lists "intermittent connection and data transmission" with SIM connectivity as the likely cause. [S: PDF §19]

### 5.2 OTA

- OTA success rate: 50% current. [S-user Q10; denominator and window not given]
- Structural facts that bear on success [V per guide unless noted]:
  - Download and flash only start in `STATE_ONOFF`; `AT+CRESET` first, 25 s wait, `fwDownload()` with up to 5 retries, then 5 s, then FS check, then IAP.
  - IAP: GSM power-on (two 10 s attempts), `IAP_WaitForGSMReady(3000, 20000)`, then erase, then chunked read; 3 retries per chunk.
  - AP is erased before a single byte of the new image is validated; after erase, failure means retry forever (display `----`).
  - No integrity check on the downloaded file before reboot beyond presence in `AT+FSLS` (`findHexFilenameInFSLS`).
  - Behaviour on mains removal or low battery during download or flashing: not established.

### 5.3 Power and battery

- Battery voltage reads above 3.5 V when fully charged or when no battery is connected; CHG pin unreliable. [S-user Q13]
- `BatV` is reported as `"<volts>X<chg>"`; values outside 0–4.2 V are reported as `NA`. [V] `Payload.c:776-783`
- Drain rates, cut-off behaviour, brown-out configuration: not established.

### 5.4 Data usage

- Current 1.6–1.8 MB per device per month; target 1.5 MB. [S-user Q10]
- An earlier internal target was ≤35 KB per session. Superseded by the monthly target above. [S: prior notes]

### 5.5 Telemetry quality

- Duplicate-block rate: 60% current. [S-user Q10; definition, denominator and window not given]
- Blue devices: ~20% of fleet. [S-user Q10]
- Version comparison: duplicates with shifted timestamps attributed to 1.1.0–1.1.2. [S: PDF §10.4.1]
- 1.1.3 release test artefacts exist (DQE summary, duplication handling test, 1.1.3 / 1.0.7.3 field test sheet) but are external links and were not readable. [V links in CHANGELOG]

---

## 6. Current firmware behaviour (as established)

All items [V] from source at `7be54d2` or from `docs/eCOOK3_Firmware_Functionality_Guide.md` unless tagged. Items marked ⚠ were taken from the guide and not re-checked line by line.

### 6.1 Boot

1. Reset → IAP `main()`. If `BOOT_MODE != BOOT_MODE_IAP` → `IAP_Go()` → AP at 0x3000. Else `IAP_Download()`. ⚠
2. AP `main()` init order: `initGlobalPayload()`, I2C0/I2C1, GPIO, BFTM0/BFTM1, GPTM0, touch, UART0/USART1, LEDC, RTC, `eCooker_Configuration()`, `intializeCookNum()`, ADC, CRC, Systick, NVIC, `Emulated_EEPROM_Read_RuntimeParams()`. ⚠
3. Super-loop; no RTOS.

### 6.2 Connection state machine (`Payload.c`)

`DISCONNECTED → NETWORK_INIT → NETWORK_READY → CONNECTING → CONNECTED → DISCONNECTING`

Network-init steps (`NetworkInitStep`, `Payload.c:310-326`): `NET_STEP_BOOT_QUIET`, `NET_STEP_AT_PROBE` (`AT`), `NET_STEP_CPIN` (`AT+CPIN?`), `NET_STEP_ICCID`, `NET_STEP_FPLMN`, `NET_STEP_CSQ` (`AT+CSQ`), `NET_STEP_APN`, `NET_STEP_CGATT_SET` (skipped: "AT+CGATT=1 blocks the AT channel"), `NET_STEP_CGATT_CHECK` (`AT+CGATT?`), `NET_STEP_CREG` (`AT+CREG?`, then `AT+CGREG?`), `NET_STEP_CPSI` (`AT+CPSI?`), `NET_STEP_PDP_ACTIVE`, `NET_STEP_PDP_VERIFY` (`AT+CGACT?`), `NET_STEP_NETOPEN` (`AT+NETOPEN?` / `AT+NETOPEN`), `NET_STEP_CLBS`.

- Per-step retry cap: `NETWORK_INIT_STEP_RETRY_MAX 5`; general `MAX_RETRY 5`. Failures lead to CFUN reset/backoff. ⚠ for the backoff detail.
- FPLMN: read `AT+CRSM=176,28539,0,0,12`; clear `AT+CRSM=214,28539,0,0,12,"FFFFFFFFFFFFFFFFFFFFFFFF"`; `FPLMN_MAX_ATTEMPTS 5`; at most one write per GSM reboot cycle; followed by CFUN 0/1. (`Utils.c:527-611`)
- ICCID via `AT+CICCID` (`Utils.c:482`). The spec says `AT+ICCID`; code wins.
- AT response timeout `GSM_RESPONSE_TIMEOUT_MS 8000` (`Utils.c:57`).

MQTT connect sequence (`connect()`), sent with `sendToGSM()` (fire-and-forget) in this order:

```
AT+CMGF=1
AT+CNMI=2,2,0,0,0
(if !mqtt_service_started)
AT+CMQTTDISC=0
AT+CMQTTREL=0
AT+CMQTTSTOP
AT+CSOC="Mss",1240
AT+CSSLCFG="sslversion",0,4
AT+CSSLCFG="authmode",0,2
AT+CSSLCFG="cacert",0,"cacert.pem"
AT+CSSLCFG="clientcert",0,"clientcert.pem"
AT+CSSLCFG="clientkey",0,"clientkey.pem"
AT+CSSLCFG="ignorertctime",0,1
AT+CSSLCFG="enableSNI",0,1
AT+CMQTTSTART
AT+CMQTTACCQ=0,"<serial>",1
AT+CMQTTCFG="checkUTF8",0,0
AT+CMQTTCFG="version",0,4
...
AT+CMQTTCONNECT=0,"tcp://a3b6socfqdtpq4-ats.iot.ap-southeast-1.amazonaws.com:8883",<ka>,<ps>
```

`<ka>` = `g_params.keep_alive_s` clamped 10–1200; `<ps>` = `g_params.persistent_flag` clamped 0–1. Connect completes on URC `+CMQTTCONNECT: 0,0`; `+CMQTTCONNECT: 0,<1-9…>` → `NETWORK_INIT`; fallback query `AT+CMQTTCONNECT?` after 5 s without URC. (`Payload.c:1712-1775`)

### 6.3 Publish and ACK

- Sequence per message (`publishMQTTWithRetry`, `Payload.c:57-102`): `AT+CMQTTTOPIC=0,25` → `>` → `usage-raw-data-topic-prod` → `OK` → `AT+CMQTTPAYLOAD=0,<len>` → `>` → payload → `OK` → `AT+CMQTTPUB=0,1,60` → `OK`.
- Non-cook payloads: up to `MAX_MQTT_PUBLISH_RETRIES 5` full-sequence retries; success = `OK` to the PUB command.
- Cook payloads: one attempt (`publish_cook_once`); then wait for the PUBACK URC through `gsm_mqtt_pub_seq` / `gsm_mqtt_pub_ok`; timeout `COOK_PUBLISH_ACK_TIMEOUT_S 60U`.
- On ACK, `PAYLOAD_ALL`: `Emulated_EEPROM_Delete_Cook_Sessions_Range(payloadOffset, n)` (page-wise compaction using a `malloc(FLASH_PAGE_SIZE)` buffer). `PAYLOAD_ESSENTIAL`: `Emulated_EEPROM_Erase_All_Cook_Sessions()`.
- On miss: see ISS-03. `failedOffsets[MAX_FAILED_OFFSETS 42]`, `storeFailedEraseRest()` exist for failed-chunk recovery.
- `cookPublishBusy()` blocks deep sleep and JSON command dispatch while a cook publish is pending.
- Stove-off payload debounce: `EVENT_OFF_PAYLOAD_DEBOUNCE_S 15` (`main.c:39`).

### 6.4 Strategies and payload modes

| Strategy | Behaviour in code |
|---|---|
| `CONN_ALWAYS_ON`, `CONN_ON_DEMAND` | Share one scheduler branch: cook upload when CONNECTED (`PAYLOAD_ALL`: count ≥ `num_cooking_blocks`; `PAYLOAD_ESSENTIAL`: in `STATE_ONOFF` with count > 0), errors when `nerr >= 3`, meta when due. (`Payload.c:1287-1328`) |
| `CONN_ONCE` | `PAYLOAD_IDLE → PAYLOAD_SEND_24HRS → PAYLOAD_SEND_ERRORS → PAYLOAD_SEND_SESSIONS → PAYLOAD_DONE → mqttFullTeardown()`. No day gate. (`Payload.c:1330-1392`) |

Runtime parameters and `pu` keys: see spec §3.4.3 and §10.3–10.4 (accurate for key names and ranges, except ISS-25). ⚠

### 6.5 Time

- Epoch from `AT+CLBS=4` (after `AT+CLBS=0`), max `CLBS_MAX_MODEM_ATTEMPTS 5` per modem session; validity window 1735689600–4102444800; 24 h re-sync. NTP helper present (`AT+CNTP="pool.ntp.org",0`) (`Utils.c:841-842`); whether it is called is not checked.
- Without valid epoch: session `onTime` = `device_time` (`FSM.c:204`); meta `ts` = `device_time` (`Payload.c:762-768`).

### 6.6 Sleep and power

- `STATE_ONOFF`: modem `AT+CSCLK=2`; MCU deep sleep with wake on I2C activity, touch or UART; `DEEP_SLEEP_POLL_MAX_MS 30000u` (`TouchFunction.c:33`). Deep sleep skipped while `cookPublishBusy()`. ⚠
- Sleep gates the UART clock; a `+CMQTTPUB` result arriving during sleep is lost (comment `main.c:415`).

### 6.7 OTA flow

1. `fw` command stores URL (`fw_url_buf[256]`) and sets `updateAvailable`.
2. In `STATE_ONOFF`: `AT` then `AT+CRESET`; ~25 s later `fwDownload()`:
   `AT+FSLS` → `AT+FSDEL=eCook3_OTA_TEST1.hex` (if present) → `AT+CSSLCFG="sslversion",1,3` → `AT+CSSLCFG="ignorertctime",1,1` → `AT+CSSLCFG="enableSNI",1,1` → `AT+HTTPINIT` → `AT+HTTPPARA="URL","<url>"` → `AT+HTTPPARA="SSLCFG",1` → (if `xapi`) `AT+HTTPPARA="CONTENT","text/plain"` and `AT+HTTPPARA="USERDATA","X-API-Key: <redacted>"` → `AT+HTTPACTION=0` → `AT+HTTPREADFILE="eCook3_OTA_TEST1.hex",1` → `AT+HTTPTERM`. (`Payload.c:1940-2084`)
3. ~5 s later `fileSwitch()`: if the file is listed, `BOOT_MODE = BOOT_MODE_IAP`, `NVIC_SystemReset()`.
4. IAP: `WDT_DeInit()`; modem power; `ATE0`, `AT+CMEE=0`, `AT+FSLS`, `AT+FSATTRI=eCook3_OTA_TEST1.hex`; set erased flag; erase 0x3000–0x1FBFF; loop `AT+CFTRANTX="C:/eCook3_OTA_TEST1.hex",offset,240,1` with offset += 128; program words; success requires EOF record 0x01. ⚠ for the AT list.
5. Failure: `IAP_FailAndRetry()` (see ISS-08).
6. `findHexFilenameInFSLS` also deletes a stray file named `iPhone_Ring.mp3` (`Utils.c:1153-1155`). Any new file kept on the modem FS must not be touched by this routine; verify.

### 6.8 Errors and UI

- Power-board error code in `I2C_Rx_Data[2]` (0–7 error, 8 none). Error payload queued after `ERROR_STATE_THRESHOLD 500` (compared against `device_time`, a 1 s counter) (`main.c:36, 692-700`). Do not change [S-user Q11].
- Error codes: 0 no pan; 1 low mains; 2 high mains; 3 glass NTC failure; 4 IGBT NTC failure; 5 glass temperature high; 6 IGBT temperature high; 7 circuit failure. [S: PDF §11.6]

### 6.9 Factory CLI

`cli()` runs blocking in `STATE_FACTORY` on USART1; commands `led`, `gsm` (`-p0/1`, `-s`, `-b0/1` bridge, `-t`, `-e`), `cook` (`-m`, `-n`, `-p`, `-d N`). Factory entry: 0 + Boost from OFF. ⚠

---

## 7. Requirements for the next iteration

Priority: P1 must, P2 should, P3 optional, D deferred. Priority values are proposed [I] except where the origin column shows a team label.

| ID | Requirement | Rationale | Priority | Origin |
|---|---|---|---|---|
| REQ-01 | A payload must not be re-sent once the broker has acknowledged it; a device must not repeat the same meta or cooking payload indefinitely. | ISS-01, -02, -03 | P1 | stated (spec) + user Q1 |
| REQ-02 | Every payload type (meta, cooking, essential, error, retry, command response) is treated as published and marked sent only on its `+CMQTTPUB` result, never on the `OK` to the AT command. Each `+CMQTTPUB` result must be attributed to the publish that caused it. Mechanism (ring buffer or other) is open. | ISS-02, -03 | P1 | stated (spec) + user F3 |
| REQ-03 | Every published payload carries a unique message identifier `mid`, computed as in §8 S-01. Field: `"mid":"<decimal uint64>"`, emitted as a JSON string. | ISS-01, -11 | P1 | user Q4 |
| REQ-04 | Field order and widths of the `mid` hash input are frozen once released. The ICCID used in the hash is frozen per device: it changes only on a SIM swap or a modified SoftSIM. Unknown ICCID → 0. | ISS-01 | P1 | user Q4, F2 |
| REQ-05 | Upload order is LIFO: the most recently stored block is published first. | ISS-01 | P1 | stated (spec) + user Q5 |
| REQ-06 | A block is erased from flash only after its publish is acknowledged; every acknowledged block is erased. | ISS-03 | P1 | user Q5 |
| REQ-07 | The session store must not use the option-byte page. `COOK_SESSION_BASE_ADDR` stays 0x00019000. | ISS-04, -26 | P1 | user C4 |
| REQ-08 | When the store is full: do not overwrite the last block. Keep folding new sessions into the last block as an essential-mode (aggregated) record. The firmware itself publishes that record in essential mode, then returns to normal chunked publishing of `num_cooking_blocks`. | ISS-05 | P1 | user Q5 |
| REQ-09 | No upload or storage path may leave the device inoperable or stuck. | ISS-01, -03 | P1 | user Q5 |
| REQ-10 | Before an MCU OTA, back up stored usage data to the GSM module filesystem, encrypted; key derived from the device secret key at `SECRET_KEY_ADDRESS 0x00002C04`. First implementation: after the update, upload the backup directly from the modem filesystem. | ISS-06 | P1 | stated (spec) + user Q3 |
| REQ-11 | The IAP bootloader on fielded units stays unchanged; 1.1.4 must be deliverable as an AP-only hex. Assess whether IAP needs any change and report it. | ISS-06, -08 | P1 | user Q3 |
| REQ-12 | `connStrategy = once`: exactly one completed upload per day, not tied to the meta payload. Later cooking sessions on the same day do not connect. Valid epoch: one per UTC day. No valid epoch (device time): one per 24 h measured on a clock that counts deep sleep. (Revised 2026-12-15; replaces the earlier fallback to the default connection mode.) | ISS-09 | P1 | user Q6; revised by user 2026-12-15 |
| REQ-13 | Essential payload mode must work with its connection-strategy configuration. | ISS-09 | P2 | stated (spec) |
| REQ-14 | OTA success rate target 100% (current 50%); improve speed and reliability. | ISS-07, -08 | P1 | stated (spec) + user Q10 |
| REQ-15 | Implement IAP security as a priority; analyse the impact on fielded units and on OTA performance once the changes are in effect. | ISS-08 | P1 | user C6, F1 |
| REQ-16 | Add an OTA command to set MQTT QoS to 0, 1 or 2, with a response. Default stays 1. | — (spec item) | P2 | user Q14 |
| REQ-17 | Debug mode: enabled from the CLI, valid until MCU reset; prints the commands the firmware executes, for field debugging. | ISS-23 | P2 | user Q12 |
| REQ-18 | Daily connection log with timestamps stored in GSM module memory; file overwritten every day. | ISS-23 | P2 | stated (spec) |
| REQ-19 | E0 (no pan) only: 5 s delay before the error is raised. Plate power unchanged during the delay. If the pot returns within 5 s the session continues. `ERROR_STATE_THRESHOLD 500` unchanged. | ISS-14 | P2 | stated (spec) + user Q11 |
| REQ-20 | Add a PB2 5V check on top of the existing I2C logic to speed up turn-on and turn-off detection. I2C logic stays primary; legacy hardware must behave as today. | ISS-15 | P3 ("good to have") | user Q8 |
| REQ-21 | Battery: reliable voltage reading and a charge / discharge state. | ISS-13 | P2 | stated (spec) + user Q13 |
| REQ-22 | Data use ≤ 1.5 MB per device per month. | ISS-16 | P2 | user Q10 |
| REQ-23 | Blue share 0%. | ISS-01 | P1 | user Q10 |
| REQ-24 | Re-assess the KI-01 to KI-06 implementations in 1.1.3.1 and report whether further changes are needed. | KI-01…06 | P2 | user Q9 |
| REQ-25 | Assess feasibility and impact of `tsf` and `tx_payload_crc` (spec §20). | ISS-12 | P2 | user C5 |
| REQ-26 | Meta payload may be sent with or without a valid epoch timestamp. | ISS-12 | — (existing behaviour, keep) | user C7 |
| REQ-27 | Update `README.md` and `docs/CHANGELOG.md` with the 1.1.3.1 changes; correct the spec items in ISS-21. | ISS-21 | P2 | user C1 |
| REQ-28 | ~~ed25519 for payload encryption.~~ | — | Out of scope (dropped 2026-12-15) | stated (spec); dropped by user 2026-12-15 |
| REQ-29 | Verify the option-byte hardfault fix; fix only if defective. | ISS-26 | P2 | user Q2 |
| REQ-30 | OTA parameter update: performance, reliability and functionality. | — (undefined, §12 U-03) | P2 | stated (spec) |
| REQ-31 | GSM reboot via SMS and OTA; firmware reset via SMS and OTA; FW update status in the OTA response; QoS via SMS. | ISS-19 | D ("to do") | stated (spec); deferred user Q7 |
| REQ-32 | Backward compatibility: new JSON fields are additive; existing field names and types stay. | ISS-11 | P1 | derived from PDF §5.1, §10.4 [I] |

---

## 8. Proposed solutions and design options

Nothing in this section is a finding. Status: agreed / under consideration / rejected.

### S-01 Message identifier `mid` (addresses ISS-01, -11; REQ-03, -04). Status: **agreed** [S-user Q4]

Verbatim specification from the user:

```
seed = 0xCBF29CE484222325
h = FNV1a64(seed,
      serial_u32,
      iccid_fold_u64,     // see below; 0 if ICCID unknown
      (uint32_t)onT,
      (uint32_t)offT,
      (uint16_t)pwr_watts, // use mapped watts, not level index
      (uint8_t)pan         // 'L' or 'R'
)
session_mid = h   // uint64
```

ICCID fold:

```
if ICCID string available:
  iccid_fold = 0
  for each digit d in ICCID:
    iccid_fold = iccid_fold * 10 + d     // big-integer style into uint64
    // or: process last 18 digits only into uint64
else:
  iccid_fold = 0   // still unique per device via serial
```

Chunk mid (`PAYLOAD_ALL`, N sessions in one MQTT message):

```
chunk_mid = FNV1a64_combine(session_mid[0] … session_mid[N-1])
          // e.g. start from seed, feed each session_mid as 8 bytes in LIFO order
```

Aggregated mid (`PAYLOAD_ESSENTIAL`): `agg_mid = FNV1a64` over all included sessions' fingerprints, same combine rule.

```c
static uint64_t fnv1a64_update(uint64_t h, const uint8_t *p, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 0x100000001B3ULL;
    }
    return h;
}
```

- Feed each field little-endian, fixed width, fixed order. Never change the order.
- Emit `"mid":"18446744073709551615"` as a string so JS backends keep uint64 precision.
- Stated properties: same session re-sent → same `mid`; different `onT` → different; dual plate same second → different via `pan`; two devices → different via serial; SIM swap changes the `mid` space; ICCID unknown → `iccid_fold = 0`.
- Stated limit: collision probability ~1 in 2^64.

Follow-up [S-user F2]: keep the ICCID frozen unless it is changed by a SIM swap or a modified SoftSIM; for an unknown ICCID use 0. Reading applied [I]: persist the ICCID (or its fold) in flash after the first successful read and use the stored value for every `mid`; replace it only when the modem reports a different ICCID.

Open points (§12): the two fold variants give different values for a 20-digit ICCID (the first wraps modulo 2^64, which is deterministic), so one must be chosen and frozen (U-04). A session first sent with `iccid_fold = 0` and re-sent after the ICCID is first stored gets a different `mid`; this can only happen before the device's first successful ICCID read (U-04). `mid` for meta, error, retry and response payloads is not defined (U-05). Backend use of `mid` alongside CBID/DDID is not confirmed (U-06).

### S-02 ACK attribution (ISS-02, -03; REQ-01, -02). Status: principle **agreed** [S-user F3]; mechanism under consideration

- Agreed rule: meta and every other payload are marked sent only on `+CMQTTPUB`, not on AT `OK`.

- Option A [H]: single in-flight publish; record `gsm_mqtt_pub_seq` before every publish of any type; treat exactly the next `+CMQTTPUB` as its result; no other publish allowed until result or timeout. Small code. Slower drain.
- Option B [H]: small ring of pending `mid`s with state (sent / acked / failed), persisted minimal state so a reboot does not replay acked blocks. Matches the spec's "ring buffer" wording. More flash and RAM.
- Meta: gate `metaMarkSent()` on PUBACK [S-user F3]. After an MCU reset meta is sent once per boot [S-user F4]; no marker is kept across resets.
- Trade-off common to both: QoS 1 allows the broker to have received a message whose PUBACK was lost; duplicates are then removed by `mid` at the backend, not by the device.

### S-03 Option-byte overlap without moving the base (ISS-04, -05; REQ-07). Status: under consideration

- Limit the usable store to slots fully below 0x0001FC00: indices 0–1381 (1382 records) [V computed; design H].
- Fielded units holding count > 1382: sessions above the limit sit in the option-byte page and cannot be erased; define a one-time migration (publish then ignore) [H].
- `PLATE_NUMBER_ADDRESS 0x0001FF04` stays in the option-byte page unless the user agrees to move it (U-09).

### S-04 LIFO upload (REQ-05, -06). Status: under consideration

- Publish from the highest index downward. Removing the tail chunk needs no compaction of older records [I]. NOR constraint: freed tail slots must be erased before reuse; page-level erase applies only when a page holds no live record [H].
- Rejected: last-slot overwrite at capacity (current behaviour) [S-user Q5].

### S-05 Store-full aggregate (REQ-08). Status: agreed in principle [S-user Q5]; design open

- Last slot becomes an aggregate with the `CookAgg` fields (`count`, `avgPwrW`, `totalSecs`, `pwrC`, `PgWh`). A 20-byte slot cannot hold all of these plus a marker without a format decision (U-10). Each update of a programmed slot needs a page read-modify-erase-write: wear and power-loss exposure [I].

### S-06 Pre-OTA backup (ISS-06; REQ-10, -11). Status: agreed [S-user Q3]; cipher open

- Flow [H]: on `fw`, before `BOOT_MODE = BOOT_MODE_IAP`, AP writes count + records to a modem FS file, encrypted; new AP on first boot reads the file (`AT+CFTRANTX`), decrypts, publishes, deletes the file after ACK. The user is open to restoring to flash instead if it proves more reliable.
- IAP impact [I]: none required. IAP only reads `eCook3_OTA_TEST1.hex`. Check that `findHexFilenameInFSLS` and `fwDownload()` FS clean-up leave the backup file alone, and that modem FOTA (`fota`) does not wipe the FS.
- Cipher candidates requested by the user. None is from project context; all [H]:

| Candidate | For | Against |
|---|---|---|
| AES-128-CTR + truncated CMAC/HMAC, software | Standard; integrity tag detects corruption | No hardware AES on this MCU [I]; code size against 9.5 KB headroom |
| ChaCha20 (+ Poly1305 optional) | Small, fast on Cortex-M0+, no tables | Poly1305 adds size |
| XTEA-CTR + CRC16 | Smallest footprint; CRC hardware exists | Weak integrity; non-standard |
| ARC4 (sources already in `project/IAP/arc4.c`) | Already in repo | Cryptographically broken; not recommended |

- Simpler alternative [H]: block OTA start until the store has been drained (all sessions published and acknowledged), with backup only as fallback. Removes most of the encryption need.
- Key and data live on the same device; encryption protects the file at rest on the modem FS only [I].

### S-07 `once` per day (ISS-09; REQ-12). Status: agreed behaviour [S-user Q6]; details open

- ~~Persist the epoch day of the last completed session; connect only if the day differs; no valid epoch → behave as `CONN_ON_DEMAND` (default).~~ Superseded 2026-12-15.
- Implemented 2026-12-15 [S-user]: the day's connection is made at the first stove ON. It sends meta only if due, then queued errors, then every stored block, and disconnects. The day counts as done only when all stored blocks were sent. With a valid epoch the device is blocked for the rest of that UTC day. Without one it is blocked for 24 h, measured on `mono_time` (seconds since boot, deep sleep included). Kept in RAM, so an MCU reset allows one more connection. See `Payload.c` (`onceBlocksConnect`, `onceMarkDone`).
- Open: UTC versus local day (U-11).

### S-08 IAP security (ISS-08; REQ-15). Status: **agreed, priority** [S-user F1]; split between A and B is the applied reading [I]

- Option A [H]: AP-side verification. Before rebooting into IAP, AP reads the downloaded file back from the modem FS and checks a digest/signature and every HEX line checksum. Works on fielded units, no IAP change. Does not protect the IAP read itself.
- Option B [H]: new IAP with enforced verification. Only for units flashed by ICP (new production or returns). Fielded units keep the old IAP.
- Impact on OTA time: one extra full read of the file over `AT+CFTRANTX` in option A [I].
- ed25519 (REQ-28) is out of scope for 1.1.4 (dropped 2026-12-15); not part of IAP security.

### S-09 E0 delay (REQ-19). Status: agreed [S-user Q11]

- Timestamp first E0 per plate; suppress display, beep and `left.error`/`right.error` state until 5 s continuous; clear on code 8. Applies to code 0 only. `ERROR_STATE_THRESHOLD` path untouched.

### S-10 QoS command (REQ-16). Status: agreed [S-user Q14]; details open

- New OTA command plus response on `resp/<serial_number>`; values 0/1/2; default 1. Command name, persistence in `RuntimeParams`, and which topics it applies to are open (U-12). ACK logic (S-02) must handle QoS 0 (no PUBACK) and QoS 2. AWS IoT Core support for QoS 2 must be confirmed before enabling it (external fact, not from project context).

### S-11 Debug mode and logs (REQ-17, -18). Status: agreed scope [S-user Q12]; details open

- RAM flag set from CLI, cleared by reset; when set, echo each AT command and state transition on USART1. CLI currently runs only in `STATE_FACTORY`; the flag must stay effective after leaving factory mode [I].
- Daily log file on modem FS; content and size cap not defined (U-13).

### S-12 PB2 (REQ-20). Status: agreed as additive [S-user Q8]

- Use PB2 only to shorten detection time; never let PB2 alone hold the stove on or off, since legacy boards lack the signal. How firmware tells new from legacy hardware is open (U-14).

### Rejected options (do not re-propose)

| Option | Reason | Source |
|---|---|---|
| Dual-bank flash (8 KB / 52 KB / 52 KB / 16 KB) | AP region cannot hold two images; use GSM memory for backups | S-user C2 |
| Changing IAP via OTA | Not possible | S-user Q3 |
| Moving the cooking-block storage address | Not allowed | S-user C4 |
| Overwriting the last block when full | Loses data | S-user Q5 |
| PB2 as the primary on/off detection | Legacy hardware support | S-user Q8 |
| Changing `ERROR_STATE_THRESHOLD` | Keep as is | S-user Q11 |
| AWS OTA SDK / FreeRTOS OTA PAL | Too heavy for 128 KB flash / 16 KB SRAM | S: prior architecture notes |
| cJSON for payload building | Reverted to `snprintf`; heap corruption caused hardfaults | V: CHANGELOG `e0f9265`; comment `Payload.c:785` |

---

## 9. Telemetry and observability spec

### 9.1 Currently reported [V spec §12; code `Payload.c`]

| Payload | Topic | Format |
|---|---|---|
| Meta | `usage-raw-data-topic-prod` | `{"devID":{"sn":"<sn>","FW":"<fw>","pt":"<plates>","mc":"<mfr>","sid":"<iccid>","loc":"<lat,lon>"},"ts":<epoch>,"stat":{"BatV":"<v>X<chg>","STL":"<conn>X<timer>X<lock>","stvcnt":"<count>"}}` (buffer 512) |
| Cooking (all) | same | `{"devID":{"sn":"<sn>","FW":"<fw>"},"ts":<epoch>,"Cook":[{"pan":"<L\|R>","onT":<epoch>,"offT":<epoch>,"pwr":<watts>,"pwrC":<wh>,"Pg":<wh>}, ...]}` (buffer 1024) |
| Cooking (essential) | same | `{"devID":{"sn":"<sn>","FW":"<fw>"},"ts":<epoch>,"CookAgg":{"count":<n>,"avgPwrW":<watts>,"totalSecs":<secs>,"pwrC":<wh>,"PgWh":<wh>}}` (buffer 256) |
| Error | same | `{"devID":{"sn":"<sn>"},"errC":[{"ts":"<epoch>","err":"<code>"}, ...]}` (buffer 768; `MAX_ERRC 8`) |
| Connection retry | `device-retry-topic` | `{"devID":{"sn":"<sn>"},"ts":<epoch>,"retry":<count>}` (buffer 160) |
| Command response | `resp/<serial_number>` | `{"cid":<id>,"ok":<bool>,"sid":<serial>}`; `pu`/`rp` add `params` with `ka`,`ps`,`pm`,`cs`,`mp`,`mpi`,`CEM`,`ncb` |

Backend samples show `avgPwrW`, `pwrC`, `PgWh` as strings on FW 1.1.0 [S: PDF §11.5]; changed to floats in 1.1.1 [V: CHANGELOG `1b6f652`]. Backend error sample shows numeric `errC[].ts` and a top-level `ts` [S: PDF §11.4]; spec shows string `ts` and no top-level `ts`. Check code.

### 9.2 Defects and gaps

| Item | Detail | Link |
|---|---|---|
| No message identifier | Backend derives CBID/DDID | ISS-01, -11 |
| Timestamps may be device time with no flag | `ts`, `onT`, `offT` | ISS-12 |
| `BatV` unreliable | Reads >3.5 V without battery | ISS-13 |
| `STL` first field is `nconn` (connect count) | Backend doc labels it "Sync" count | PDF §11.2 vs spec §12.1 |
| CSQ measured but not reported | `globalPayload.GSMsignalStrength` set at `Payload.c:482`; not in any payload [I] | — |
| No reset-cause, fault, or OTA-status telemetry | — | ISS-23 |
| No modem/network diagnostics (registration state, operator, band, attach failures) | Only `retry` count | — |

### 9.3 Requested

- `mid` on payloads (REQ-03).
- FW update status in OTA response (REQ-31, deferred).
- Debug output on USART1 in debug mode (REQ-17).
- Daily connection log on modem FS with timestamps (REQ-18).
- Battery charge/discharge state (REQ-21); field name and format not defined.
- `tsf` flag: feasibility only (REQ-25). Spec §20.3.2 format: `"tsf":1` inside each `Cook[]` object.

---

## 10. KPIs and baselines

| KPI | Current | Target | How computed | Tag |
|---|---|---|---|---|
| OTA success rate | 50% | 100% | Not defined | S-user Q10 |
| OTA duration | Not established | Not established | — | — |
| Data per device per month | 1.6–1.8 MB | 1.5 MB | Not defined (SIM-provider usage assumed [H]) | S-user Q10 |
| Share of Blue devices | 20% | 0% | Dashboard colour code; denominator not given | S-user Q10 |
| Duplicate-block rate | 60% | Not given | Not defined | S-user Q10 |
| Unacknowledged MQTT blocks | ~7,334 of 38,778 (18.9%) | — | CSV payload analysis; window not recorded | S: prior notes |
| TLS handshake cost | ~5–6 KB per handshake; ~78% overhead-to-payload | — | PCAP | S: prior notes |
| Backend KPIs | Activations; average kWh by country; device health incl. colour codes | — | PDF §13.2 | S |

---

## 11. Constraints and non-negotiables

| Constraint | Tag / source |
|---|---|
| Baseline v1.1.3.1; single AP image; AP-only hex delivered through the existing `fw` → IAP path | S-user Q1, C2, Q3 |
| IAP on fielded units cannot change | S-user Q3 |
| `COOK_SESSION_BASE_ADDR` unchanged | S-user C4 |
| Serial ID, secret key and runtime params stay in the IAP address range | S-user C3 |
| I2C-based on/off logic stays; legacy hardware supported | S-user Q8 |
| `ERROR_STATE_THRESHOLD 500` unchanged | S-user Q11 |
| Default QoS 1 | S-user Q14 |
| No loss of cooking data; no overwrite of the last block | S-user Q5 |
| Flash: 9,580 bytes AP headroom; SRAM 16 KB; stack 0xA00; heap 0x1800 | V §2.1, §2.2 |
| No heap use in payload building (`snprintf` into static/stack buffers) | V: `Payload.c:785`; CHANGELOG `e0f9265` |
| Command JSON must be a single flat object ≤ 320 bytes (`MAX_JSON_SIZE 320`); duplicate `cid` ignored | V: `main.c:42`; spec §10.1 |
| Fleet upgrade paths from 1.1.0, 1.1.1, 1.1.2, 1.1.3, 1.1.3.1 | S-user Q15 |
| Backend: usage data feeds carbon-credit reporting; payload changes must not break CBID/DDID ingestion; max 3,200 W bound | S: PDF §10, §13.3 |
| Safety limits in firmware: 7200 s session cap, 10 min idle shutoff, power caps 3200 W single / 3300 W double | V: spec §14.3, §12.2 |
| Toolchain: Keil µVision 5, ARM Compiler V5.06 update 7 (build 960); cppcheck with MISRA C:2012 selective enforcement | V README; S prior notes |
| Do not copy the `X-API-Key` value into documents, logs or commits; the working repo is public | V: ISS-18 |
| Regulatory / certification limits | Not established in context. |
| Cost targets | Not established in context. |

---

## 12. Clarification register and open questions

### 12.1 Phase 1 questions

| # | Question | Status | Answer or default applied | Tag | Section | Impact |
|---|---|---|---|---|---|---|
| Q1 | Baseline; blue scope; colour codes | answered | 1.1.3.1. Blue root cause: missed PUBACK. Green/Yellow/Blue defined. | S-user | §2.5, §3, ISS-01 | High |
| Q2 | Scope; option-byte overlap evidence | answered | Updated spec is the scope; struck item done, verify. No field evidence of large backlogs on blue stoves; overlap can occur if uploads keep failing. | S-user | §1, ISS-04 | High |
| Q3 | Backup before OTA | answered | Start with upload straight from modem FS; key from secret key; IAP unchanged; cipher open, suggestions requested | S-user | S-06 | High |
| Q4 | UUID schema | answered | FNV-1a 64-bit `mid` (S-01) | S-user | S-01 | High |
| Q5 | LIFO and offline storage | answered | Newest first; store-full aggregate in last block; never overwrite | S-user | REQ-05…09 | High |
| Q6 | Essential mode, "once", `pu` performance | partly answered | "once" = once per day with epoch fallback. `pu` performance not addressed. | S-user | REQ-12, U-03 | High |
| Q7 | SMS and OTA commands | deferred | "To do"; revisit later | S-user | REQ-31 | Medium |
| Q8 | Hardware | answered | PB2 on new hardware; additive; "good to have" | S-user | REQ-20 | Medium |
| Q9 | KI-01…06 | answered | Fixed in 1.1.3.1; re-assess | S-user | §4, REQ-24 | Medium |
| Q10 | Success criteria | answered | OTA 50%→100%; data 1.6–1.8→1.5 MB/month; blue 20%→0%; duplicates 60% (no target) | S-user | §10 | High |
| Q11 | E0 delay | answered | E0 only; power unchanged; session continues; threshold unchanged | S-user | REQ-19 | Medium |
| Q12 | Debug mode | answered | CLI; until MCU reset; print executed commands | S-user | REQ-17 | Medium |
| Q13 | Battery | partly answered | Problem described; no detection rule or thresholds | S-user | ISS-13, U-15 | Medium |
| Q14 | QoS | answered | Default 1; OTA command for 0/1/2 with response | S-user | REQ-16 | Medium |
| Q15 | Fleet and process | partly answered | Fleet split given. Test rig, staging, rollback, approver not answered. | S-user | §2.6, U-16 | Medium |
| C1 | Version in docs | answered | Add 1.1.3.1 to README and CHANGELOG | S-user | REQ-27 | Low |
| C2 | Dual-bank | answered | Rejected; single AP image | S-user | §1 | High |
| C3 | Identity in IAP range | answered | Intentional | S-user | §2.2 | Low |
| C4 | Option-byte overlap | answered | Fix; do not move storage address | S-user | REQ-07 | High |
| C5 | Spec §20 | answered | `cbid` is backend-side; `tsf`, `tx_payload_crc` not implemented; assess | S-user | REQ-25 | Medium |
| C6 | IAP security | answered | Implement; report impact | S-user | REQ-15, U-01 | High |
| C7 | Meta timestamp | answered | With or without valid epoch | S-user | REQ-26 | Low |
| C8 | `AT+FSREAD` vs `AT+CFTRANTX` | unanswered | Code wins: `AT+CFTRANTX` | I | §6.7 | Low |
| C9 | Struck item meaning | answered (Q2) | Implemented | S-user | ISS-26 | Low |
| F1 | IAP security vs unchanged IAP (follow-up) | answered | Implement IAP security on priority; analyse the effect after the changes are in | S-user | REQ-15, S-08, U-01 | High |
| F2 | `mid` ICCID handling (follow-up) | answered | ICCID frozen unless SIM swap / modified SoftSIM; unknown → 0 | S-user | S-01, REQ-04, U-04 | High |
| F4 | Meta after MCU reset; test FW string; branch (follow-up) | answered | Meta once per boot. Test FW strings `1.1.4_t1` etc. Git branch `fw_1.1.4`. AWS IoT test client available for verification. | S-user | S-02, test plan | Medium |
| F3 | PUBACK gating (follow-up) | answered | Meta and every payload marked sent only on `+CMQTTPUB`, not AT `OK` | S-user | REQ-02, S-02 | High |

### 12.2 Unresolved items, ranked by how much they block design

| ID | Open item | Default applied | Tag | How to close, and where |
|---|---|---|---|---|
| U-01 | IAP security is a priority [S-user F1], but a new IAP cannot reach fielded units by OTA (Q3). The user will analyse the effect after implementation. | Implement both: AP-side image verification before reboot (works with the old IAP) and verification inside a new IAP for ICP-flashed units. Test 1.1.4 AP on old and new IAP. | I | Check `project/IAP/main.c`, `iap_config.h`; measure the new IAP against 12 KB (`IAP_CODE_SIZE`). |
| U-02 | Exact mechanism by which PUBACK is missed in the field | Treat ISS-02 and ISS-03 as the cause | I | Reproduce on bench with debug mode: log every `+CMQTTPUB` URC against publishes; check sleep entry (`main.c:415`), `UART0_ClearRxBuffer()` calls, and cross-type ACK attribution. Ask the user for 2–3 blue serials and their raw MongoDB payloads. |
| U-03 | "OTA Parameter Update performance" and "parameter update reliability and functionality": failure not described | Investigation task: test every `pu` key, persistence and response on bench | H | Ask the user; review `ota_commands.c`, `EEPROM.c` params write, `main.c` `process_uart_json_messages()` (blocked while `cookPublishBusy()`). |
| U-04 | `mid`: ICCID frozen per device, 0 if unknown [S-user F2]. Still open: which fold variant; where the frozen ICCID is stored; `mid` change for sessions first sent before the first ICCID read | Fold all digits with uint64 wrap-around; store the ICCID in the runtime-params area; accept the first-read edge case | H | Confirm with the user and backend owner before release; the formula is frozen afterwards. Check `RUNTIME_PARAMS_SIZE` and ISS-20. |
| U-05 | `mid` for meta, error, retry and response payloads | Hash of serial, payload type and `ts` | H | Ask the user. |
| U-06 | Backend handling of `mid` (dedupe key vs CBID/DDID); tolerance for unknown fields | Additive field, backend ignores unknown keys | H | Backend owner (ATEC Engineering/Technology team); Lambda ingestion code. |
| U-07 | Fleet total 64.9 K vs ~75,000 | Use 64.9 K for OTA-capable fleet | I | Ask the user; engineering console. |
| U-08 | Blue count: "few thousands" vs 20% | Use 20% | I | Dashboard export. |
| U-09 | Is writing/reading `PLATE_NUMBER_ADDRESS 0x0001FF04` safe with option-byte protection enabled; may it move | Leave in place | H | HT32F54253 datasheet/flash user manual (option-byte page); test on a protected unit. |
| U-10 | Record format for the store-full aggregate; how the publisher recognises it | Reserve a distinct `pan` marker value in the last slot | H | Design, then confirm with the user and backend owner. |
| U-11 | "Once per day": day boundary; does a failed upload consume the day | UTC day; only a completed upload counts | H | Ask the user. |
| U-12 | QoS command: name, persistence, scope; QoS 2 support at AWS IoT Core | Persist in `RuntimeParams`; all telemetry topics; verify QoS 2 before enabling | H | Ask the user; AWS IoT Core documentation; `RUNTIME_PARAMS_SIZE` and the params page layout. |
| U-13 | Daily log: line content, size cap, retrieval method; modem FS free space | One line per connect attempt; 8 KB cap; read on request | H | Ask the user; `AT+FSMEM` on a device. |
| U-14 | How firmware distinguishes PB2-equipped from legacy hardware | Treat PB2 as valid only after it has been seen to change state with I2C presence | H | Ask the user; schematics of both board revisions. |
| U-15 | Battery: fielded power-path ICs, expected voltage range, CHG pin behaviour without battery | Investigation task | H | Schematic `sch_110`; bench measurement; `batVoltage.c` (sampling time 0, vref constant 3.2). |
| U-16 | Test rig, release staging, rollback, approver | As for 1.1.3 (DQE + field test), staged OTA from the engineering console | H | Ask the user. |
| U-17 | 1.1.3 → 1.1.3.1 diff | Unknown | — | Upstream repo `atecglobal/eCOOK3_firmware_OTA` history; ask the user. |
| U-18 | Cipher for the backup | ChaCha20 or AES-128-CTR with an integrity tag, subject to size | H | Measure code size; user decision. |
| U-19 | Does modem FS content survive modem FOTA and `AT+CRESET`; is `clientkey.pem` etc. at risk from new file writes | Assume FS persists across `AT+CRESET` (the OTA hex already relies on it [I]) | I | A7682E documentation; bench test. |
| U-20 | Behaviour on mains loss or low battery during OTA download and IAP flashing | Unknown | — | Bench test with IAP test hooks (`IAP_TEST_*` in `IAP/ht32_board_config.h`). |
| U-21 | Can 1.1.0–1.1.2 units take the 1.1.4 AP hex directly (their IAP version may differ) | Yes | H | Compare IAP in `RELEASE/Archives/*` combined hexes (first 12 KB). |
| U-22 | KI-04 patch location; KI-05 fix mechanism | Unknown | — | Ask the user; search upstream history. |
| U-23 | Other colour codes (beyond Green/Yellow/Blue) | Not defined | — | Ask the user. |
| U-24 | ISS-10, ISS-19, ISS-20, ISS-24 are inferred risks | Treat as to-verify | I | Code review and bench test at the cited lines. |
| U-25 | Target for duplicate-block rate; KPI definitions and measurement windows | None | — | Ask the user. |

Low-impact gaps carried forward: regulatory/certification limits; cost targets; real plug-in patterns and session counts; contents of the 1.1.3 DQE and field test documents; figures in the PDF and `docs/images/`.

---

## 13. Recommended first steps for Claude Code

1. Read `project/AP/Payload.c`, `main.c`, `EEPROM.c`, `EEPROM.h`, `FSM.c`, `Utils.c`, `ota_commands.c`, `utilities/UART0.c`, and `project/IAP/main.c`, `ht32_board_config.h`. Re-check every line reference in §2, §4 and §6.
2. Reconcile all [S], [S-user], [I], [H] items with source and with the A7682E AT command manual and HT32F54253 datasheet (flash/option bytes, ADC, WDT). Record differences.
3. Confirm the build reproduces `RELEASE/eC3_1131_AP_23092026.hex` (size 79,508 bytes, 0x3000–0x16693) and record the map-file flash/RAM usage. Establish the real headroom.
4. Close the remaining parts of U-04/U-05/U-06 (`mid` fold variant, non-cooking payloads, backend) and U-03 with the user before the affected feature is coded. Build order and device tests: `docs/eCook3_1.1.4_test_plan.md`.
5. Close U-02: instrument and reproduce the missed-PUBACK path; write down the confirmed mechanism.
6. Verify ISS-26 and design the option-byte fix (S-03), including the migration rule for fielded units with count > 1382.
7. Design the publish/ACK core once for all payload types (S-02), with LIFO order (S-04), `mid` (S-01) and erase-after-ACK. This is the blue fix; review it before anything else is layered on.
8. Design store-full behaviour (S-05) on top of step 7.
9. OTA: add pre-reboot image verification (S-08 A), the backup flow (S-06), and test with the `IAP_TEST_*` fault hooks; measure success rate on bench.
10. `once` per day (S-07) and essential-mode checks.
11. E0 delay (S-09), QoS command (S-10), debug mode and daily log (S-11), battery investigation (ISS-13).
12. Re-assess KI-01…KI-06 (REQ-24) and `tsf` / `tx_payload_crc` feasibility (REQ-25); report.
13. PB2 (S-12) only if flash headroom remains. ed25519 (REQ-28) is out of scope.
14. Update `README.md`, `docs/CHANGELOG.md` and the spec (REQ-27). Remove the hard-coded API key from source (ISS-18) and raise key rotation with the user.

---

## 14. Appendix A: Glossary and identifiers

| Term | Meaning |
|---|---|
| AP | Application image at 0x00003000 |
| IAP | In-Application Programming bootloader, 0x00000000–0x00002FFF |
| Blue / Yellow / Green | Dashboard colour codes: repeated data / network but no MQTT publish / new cooking data received |
| Cooking block / session | One continuous cooking period at one power level on one plate; 20-byte flash record (`pan`, `onT`, `offT`, `pwr`, `Ag`, `Vg`) |
| CBID | Backend Cooking Block ID from serial_number, on_time, off_time, pan |
| DDID | Backend secondary dedup ID from serial_number, pwr, pwrC, duration, pan, pg |
| `mid` | New firmware message identifier, FNV-1a 64-bit (S-01) |
| `cbid` (spec §20) | Device-side monotonic ID described in the spec; not implemented in firmware |
| `tsf` | Timestamp flag from spec §20.3; not implemented |
| CLBS | SIMCom cell-location service (`AT+CLBS`), used for epoch and location |
| FPLMN | Forbidden PLMN list on the SIM (EF 28539) |
| KI-01…KI-06 | Known-issue taxonomy from PCAP forensics |
| Essential mode | `PAYLOAD_ESSENTIAL`: one aggregated `CookAgg` payload instead of per-session blocks |
| `pu`, `rp`, `rd`, `lb`, `so`, `mr`, `fw`, `fota`, `pg` | OTA command types (`ty`) |
| EC2 (in spec item) | Earlier eCook 2 product (source of the 5 s E0 delay) [I]; not the AWS service |
| EC2 synchroniser | Backend process on AWS EC2 that validates and aggregates usage |
| DQE | Team's quality/test function that produced the 1.1.3 test summary [I] |
| Part numbers | HT32F54253; SIMCom A7682E; SC8724, SC8710, TMI6036-33 (power supply, variant unconfirmed); antennas XX0-ANT-006 (fielded), XX0-ANT-922K (candidate) |
| Endpoints / topics | `tcp://a3b6socfqdtpq4-ats.iot.ap-southeast-1.amazonaws.com:8883`; `usage-raw-data-topic-prod`; `device-retry-topic`; `resp/<serial_number>` |
| APNs | `onomondo` (ICCID prefix `894573`); `iot-eu.aer.net` (Aeris) |
| Modem FS files | `eCook3_OTA_TEST1.hex`; `cacert.pem`; `clientcert.pem`; `clientkey.pem` |
| Key constants | `MAX_RETRY 5`; `MAX_MQTT_PUBLISH_RETRIES 5`; `MAX_RETRY_PUBLISH_RESP 5`; `COOK_PUBLISH_ACK_TIMEOUT_S 60U`; `COOK_UPLOAD_BACKOFF_S 600UL`; `MAX_FAILED_OFFSETS 42`; `NETWORK_INIT_STEP_RETRY_MAX 5`; `CLBS_MAX_MODEM_ATTEMPTS 5`; `CGSN_MAX_RETRY_COUNT 5`; `FPLMN_MAX_ATTEMPTS 5`; `GSM_RESPONSE_TIMEOUT_MS 8000`; `MAX_SESSION_DURATION_SEC 7200U`; `EVENT_OFF_PAYLOAD_DEBOUNCE_S 15`; `ERROR_STATE_THRESHOLD 500`; `MAX_JSON_SIZE 320`; `MAX_JSON_MESSAGES_PER_LOOP 3`; `MAX_ERRC 8`; `GSM_A7682E_CLAMP_IPV4_MTU 1240`; `MAX_IAP_RETRIES (5)` |

---

## 15. Appendix B: Source index

| Source | Contribution |
|---|---|
| `1.1.4 Firmware Specs.docx` (updated, uploaded 2026-12-06) | 1.1.4 change list and grouping (§1, §7) |
| `ecook3_firmware_brief_prompt.md` | Structure and rules for this document |
| `eCOOK3_Firmware_Specification.md` (v1.1.3; also `docs/` in repo) | Architecture, flash map, FSM, payload formats, OTA commands, §20 (unimplemented) |
| `eCOOK3_Firmware_Functionality_Guide.md` (v1.1.3) | Module and function behaviour, IAP pipeline, notes on inactive security features |
| `ATEC_Data_Infrastructure_Technical_Documentation 1.pdf` (v1.0, Nov 2026) | Backend pipeline, CBID/DDID, bounds, timestamp correction, fleet size, error codes. Text only; figures not read. |
| Repo `sgondge/eC3_114_AI` @ `7be54d2` | All [V] code facts: `project/AP/*`, `project/IAP/*`, `utilities/UART0.c`, `library/.../ht32f54243_53_libcfg.h`, `MDK_ARMv5/startup_ht32f5xxxx_09.s`, `RELEASE/*`, `docs/CHANGELOG.md`, `README.md`, `cppcheck/reports/*` |
| Project source file copies (AP and IAP `.c`/`.h`) | Same content family as the repo; repo used as the reference |
| Prior work notes held outside the project (PCAP forensics, antenna evaluation, hardware review, architecture study) | KI-01…KI-06 definitions and figures; TLS cost figures; power-supply and antenna parts; rejected dual-bank design. Summaries only; underlying data not available. Tagged [S: prior notes]. |
| Phase 1 clarification round, 2026-12-04 to 2026-12-06 (user: Sagar) | All [S-user] items: Q1–Q15, C1–C7, follow-ups F1–F4 |
| Not readable | Google Drive links in `docs/CHANGELOG.md` (1.1.3 release folder, DQE summary, duplication handling test, 1.1.3 / 1.0.7.3 field test sheet); PCAP traces, Onomondo exports, MQTT-block CSV; upstream git history; EC2 reference code for the E0 delay |
