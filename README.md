# eCOOK 3.0 Firmware

Firmware for the ATEC eCOOK 3.0 smart electric cooking stove. It runs on the Holtek HT32F54253 (ARM Cortex-M0+) and covers stove UI, cooking-session tracking, cellular MQTT reporting, and over-the-air updates.

Repository: [atecglobal/eCOOK3_firmware_OTA](https://github.com/atecglobal/eCOOK3_firmware_OTA)

## Overview

The firmware is a dual-image design:

- **IAP bootloader** (12 KB) — Intel HEX programming, OTA flash write, jump to application
- **AP application** — FSM, touch UI, I2C power-board control, GSM/MQTT, cooking-session storage

The application talks to AWS IoT Core over MQTT using a SIMCom A7682E Cat-1 LTE module. It supports single-plate and dual-plate stoves, capacitive touch keys, a 7-segment LED display, persistent cooking records in internal flash (emulated EEPROM), and remote management through an OTA command framework.

## Key features

- Capacitive touch UI, 7-segment display, red/RGB LEDs, and buzzer feedback
- Independent left/right cooking sessions with persistent flash storage
- MQTT payloads: meta, cooking (full or essential), errors, connection retry
- OTA commands: `fw`, `fota`, `pu`, `lb`, `so`, `mr`, `rd`, `rp`, `pg`, `qos`, `gr` (GSM reboot), `fr` (factory reset); `gr` and `fr` also by PIN-protected SMS (1.1.4)
- Payloads marked sent only on their MQTT PUBACK, each cooking payload with a message id `mid` (1.1.4)
- Power-cut-safe session store with a store-full aggregate, and backup of stored sessions to the modem before an OTA update (1.1.4)
- Bench debug mode on the CLI (`dbg -1` / `dbg -0`, factory mode) (1.1.4)
- Factory CLI and GSM bridge mode for provisioning
- SIM APN selection (Onomondo / Aeris) from ICCID prefix

## Hardware

| Component | Part / spec |
| --- | --- |
| Main MCU | Holtek HT32F54253, ARM Cortex-M0+, 128 KB flash, 16 KB SRAM |
| GSM module | SIMCom A7682E Cat-1 LTE |
| User input | 24-key capacitive touch panel (Holtek Touch Key Library) |
| Display | LEDC 4-digit 7-segment, red indicators, 2x RGB LEDs |
| Power boards | I2C slaves (left I2C0 / right I2C1, address 0x50) |
| Battery | LiFePO4, ADC on PA7 |
| RTC | Internal LSE 32.768 kHz |

## Repository layout

```
eCOOK3_firmware_OTA/
├── project/AP/          Application firmware (FSM, payload, OTA, UI)
├── project/IAP/         In-application programming bootloader
├── library/             Holtek CMSIS, drivers, Touch Key, USB
├── utilities/           Board support and middleware
├── MDK_ARMv5/           Keil µVision 5 project (HT32F54253)
├── RELEASE/             Shipped .hex images (latest + Archives/)
├── qa/                  QA agents (fwqa, ecook3qa) and the host simulation in qa/sim/ (Linux, gcc)
└── docs/                Firmware specification, changelog, 1.1.4 specs, diagrams
```

## Documentation

| Document | Description |
| --- | --- |
| [docs/eCOOK3_Firmware_Specification.md](docs/eCOOK3_Firmware_Specification.md) | Firmware specification (architecture, FSM, OTA, payloads) |
| [docs/CHANGELOG.md](docs/CHANGELOG.md) | Release overview, hex files, fixes, and GitHub Release notes |
| [RELEASE/](RELEASE/) | Combined (IAP+AP) and AP-only hex images |
| [docs/eCook3_1.1.4_handover_brief.md](docs/eCook3_1.1.4_handover_brief.md) | 1.1.4 scope, requirements and constraints |
| [docs/eCook3_1.1.4_design_decisions.md](docs/eCook3_1.1.4_design_decisions.md) | 1.1.4 changes against 1.1.3.1 and the reasons |
| [docs/eCook3_1.1.4_memory_plan.md](docs/eCook3_1.1.4_memory_plan.md) | Flash, RAM and stack budget with map-file figures |
| [docs/eCook3_1.1.4_test_plan.md](docs/eCook3_1.1.4_test_plan.md) | 1.1.4 test plan; test cases and reports are next to it in `docs/` |
| [docs/eCook3_1.1.4_KI_recheck.md](docs/eCook3_1.1.4_KI_recheck.md) | KI-01 to KI-06 re-check |

## Development environment

- **IDE:** Keil µVision 5
- **Compiler:** ARM MDK Compiler Version 5 [V 5.06 update 7 (build 960)]; application at `-O2` from 1.1.4, MicroLIB, one ELF section per function
- **Target MCU:** HT32F54253
- **Factory / recovery flash:** e-Link32 Pro ICP Tool with the combined hex in `RELEASE/`

## Building and flashing

1. Open the Keil workspace under `MDK_ARMv5/` and build the IAP + AP images.
2. For first-time flash, factory programming, or recovery, program the combined hex with **e-Link32 Pro ICP Tool**. Current release (1.1.3.1): [RELEASE/eC3_1131_23092026.hex](RELEASE/eC3_1131_23092026.hex).
3. For OTA/FOTA on devices that already have IAP, use the AP-only image: [RELEASE/eC3_1131_AP_23092026.hex](RELEASE/eC3_1131_AP_23092026.hex).
4. 1.1.4 is in development on branch `fw_1.1.4` (test string `1.1.4_cl_t1`). The IAP bootloader is changed too (file check before the erase, faster reads; `docs/eCook3_1.1.4_ota_improvements_spec.md`): stoves in the field keep theirs and take the AP-only image, the new bootloader goes on with e-Link32. After each build, compare the AP load-region size and RAM in `MDK_ARMv5/HT32/54253/List/HT32.map` with `docs/eCook3_1.1.4_memory_plan.md`.

## Testing without hardware

`qa/sim/run.sh` builds the AP sources for the host against a modelled A7682E modem, flash and board, and runs the scenarios; `qa/sim/run.sh T7` runs only IDs starting with `T7`. Needs Linux with `gcc-multilib` (and `qemu-user` where page 0 cannot be mapped). Results of earlier runs are in `qa/sim/results/`.

Release notes, known issues, and test links are in [docs/CHANGELOG.md](docs/CHANGELOG.md).
