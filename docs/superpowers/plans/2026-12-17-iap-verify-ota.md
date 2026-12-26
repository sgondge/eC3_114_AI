# IAP image verification and OTA speed/reliability Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The bootloader and the application verify the whole OTA HEX (record checksums + stamped CRC-32) before anything is erased; the bootloader reads faster and survives a power cut; downloads that did not save completely are retried.

**Architecture:** One header-only streaming checker (`utilities/hex_image.h`) shared by IAP, AP and host tests. The bootloader flow lives in `project/IAP/iap_update.h` behind a port struct so it runs on the host. A Python tool stamps the image after the Keil build.

**Tech Stack:** C99 (ARMCC 5 on target, gcc on host), Python 3, existing `qa/` harness (fwqa `c_unit`, pytest, `qa/sim`).

**Spec:** `docs/eCook3_1.1.4_iap_security_and_ota_spec.md`

## Global Constraints

- Stamp: CRC-32 (zlib) at `0x3028`, end address at `0x3034`, both little-endian; CRC over `0x3000..end-1`, gaps and the CRC word as `0xFF`; `0x3040 < end <= 0x18BFC`, `end % 4 == 0`.
- No new `.c` file in either Keil project (header-only modules); no `sscanf`/`sprintf` in the IAP.
- IAP image must stay under 12 KB (8.5 KB before); AP has about 3.3 KB of flash free.
- Erase range, session store, `fw` marker at `0x18BFC`, file name `eCook3_OTA_TEST1.hex` unchanged.
- C sources CRLF; `.md`, `.py`, `qa/sim` LF.
- No commits from this session (git cannot write here); Sagar commits.

## Review Focus

1. Modem splits a 240-byte read into several `+CFTRANTX: DATA` blocks -> reader must add them up.
2. HEX with CR-only or LF-only line ends, or a trailing blank line after the EOF record -> accepted.
3. File on the modem shorter than `AT+FSATTRI` said (read returns fewer bytes) -> read error, not a hang.
4. Power cut after the erase with no file on the modem any more -> stays in the bootloader, never jumps.
5. Stamped end address inside the image (smaller than the data present) -> address error, not a CRC over a prefix.

---

### Task 1: Streaming checker

**Files:** Create `utilities/hex_image.h`, `qa/c_unit/test_hex_image.c`

**Produces:**
```c
enum { HX_MORE = 0, HX_DONE = 1, HX_E_FORMAT = -1, HX_E_CHECKSUM = -2, HX_E_ADDRESS = -3,
       HX_E_NOSTAMP = -4, HX_E_CRC = -5, HX_E_TRUNCATED = -6, HX_E_SINK = -7 };
typedef int (*hx_sink_t)(void *ctx, uint32_t addr, const uint8_t *data, uint8_t len);   /* 0 = ok */
static uint32_t hx_crc32(uint32_t crc, uint8_t b);          /* running value, start 0xFFFFFFFF, caller inverts */
static void hx_init(hx_t *h, hx_sink_t sink, void *ctx);    /* sink NULL = verify only */
static int  hx_feed(hx_t *h, uint8_t c);                    /* errors are sticky */
static int  hx_finish(const hx_t *h);                       /* at end of file: HX_DONE or the error / HX_E_TRUNCATED */
/* after HX_DONE: h->end, h->want_crc */
```
- [ ] Tests first (good image; flip every 97th character -> never HX_DONE; truncated; unstamped; descending record; data past end; end < data; CR-only/LF-only; text after EOF; CRC-32 of "123456789" = 0xCBF43926), run red, implement, run green.

### Task 2: Stamp tool

**Files:** Create `utilities/ota_stamp.py`, `qa/testsuites/test_ota_stamp.py`; modify `.vscode/tasks.json` (task "OTA: Stamp AP hex")

`ota_stamp.py IN.hex [-o OUT.hex] [--verify]`; exit 0 ok, 1 verify failed, 2 bad input. Default OUT = `IN` with `_ota` before `.hex`.
- [ ] Tests: stamp released 1.1.3.1 AP HEX -> `--verify` passes; re-stamp is identical; flipping a data byte fails `--verify`; non-0xFF slot refused; compiled C checker (Task 1) accepts the stamped file and rejects the original with NOSTAMP.

### Task 3: Bootloader flow

**Files:** Create `project/IAP/iap_update.h`, `qa/c_unit/test_iap_update.c`

**Produces:**
```c
typedef struct {
    uint16_t (*read)(uint32_t off, uint8_t *buf, uint16_t want);  /* bytes read, 0 = failed */
    void     (*erase)(void);                                      /* whole application range */
    int      (*program)(uint32_t addr, uint32_t word);            /* 0 = ok */
    uint32_t (*rd32)(uint32_t addr);
    void     (*tick)(void);                                       /* display animation */
} iap_port_t;
enum { IAP_OK = 0, IAP_E_READ = 1, IAP_E_IMAGE = 2, IAP_E_FLASH = 3 };
static int iap_update(const iap_port_t *p, uint32_t size, uint8_t *erased);   /* *erased set before the erase */
#define IAP_READ_CHUNK 240u
#define IAP_READ_TRIES 3
```
- [ ] Tests on a RAM flash + file: good image -> flash equals image, SP/PC last; corrupt/unstamped/truncated -> IAP_E_IMAGE, zero erases; read fails twice then works -> OK; read always fails -> IAP_E_READ, zero erases; power cut (longjmp) after each of the first N program calls and every 50th after -> word at 0x3000 is 0xFFFFFFFF, rerun completes; program error -> IAP_E_FLASH with erased = 1.

### Task 4: Bootloader wiring

**Files:** Modify `project/IAP/main.c`

- [ ] Remove `parseHexLine`, `IntelHexRecord`, the chunk loop, `sscanf`, `sprintf`. Add ports: `iap_read` (send `AT+CFTRANTX` with no fixed delay, parse `DATA,<n>` blocks from `UART0_getchar()`, 2 s timeout), `iap_erase`, `iap_program` (`FLASH_ProgramWordData`), `iap_rd32`, `iap_tick`. `IAP_Download()`: unchanged up to the file size; then `iap_update()`; OK -> clear flags, boot AP; IMAGE with nothing erased -> boot AP at once; otherwise `IAP_FailAndRetry()`. Test-mode switches keep working through the ports.
- [ ] Verify: `gcc -fsyntax-only` with stub headers; fwqa static pass via autotest.

### Task 5: Application check

**Files:** Modify `project/AP/ota_backup.c`, `project/AP/Utils.c` (remove old body), `project/AP/Utils.h` (comment)

- [ ] `bool otaFileLooksComplete(void)` in `ota_backup.c`: size via `bk_size`, read 200 characters at a time with a file-name parameter added to `bk_fetch`, feed `hx_feed`, `WDT_Restart()` per read, 2 tries, `DLOGE(DC_OTA, "file check: err %d at %lu")`.

### Task 6: Download

**Files:** Modify `project/AP/Payload.c` (`fwDownload`)

- [ ] Inside the retry loop: `+HTTPACTION` wait 120 s; on 200 send `AT+HTTPREADFILE`, wait for `+HTTPREADFILE:` up to 60 s, require result 0; `AT+FSATTRI` size == HTTP length; else `AT+HTTPTERM`, delete the file, next try.

### Task 7: Simulation

**Files:** Modify `qa/sim/tests_t4.inc` (`make_hex` stamped; new T3-16 corrupted record, T3-17 unstamped, T3-18 save never completes, T3-19 short save then good), `qa/sim/tests.c` (register), `qa/sim/sim_core.c` (bootloader model: invalid file -> no erase, old application), `qa/sim/sim_modem.c` (knobs `m_readfile_silent_n`, `m_readfile_short_n`), `qa/sim/sim.h`

- [ ] Run through the autotest watcher on Sagar's PC; read `qa/data/autotest/status.json`.

### Task 8: Documents

**Files:** Modify `docs/CHANGELOG.md`, `docs/eCook3_1.1.4_design_decisions.md`, `docs/eCook3_1.1.4_functional_test_cases.md`, `README.md`; memory-plan note on sizes to measure.
