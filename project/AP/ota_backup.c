/* eCOOK3 1.1.4: cooking-block backup to the modem before an "fw" update, restore after boot.
 * Spec: docs/eCook3_1.1.4_ota_backup_spec.md (approved 2026-12-11).
 *
 * File C:/eC3_bk.bin, ASCII hex, no line breaks (36 + 40*n characters):
 *   16-byte header in the clear: "EC3B", version 1, 0, n (u16), nonce (u32), serial low 16 bits, CRC16 of bytes 0-13
 *   n records of 20 bytes (flash slot layout), then the CRC16 of the plaintext records, all encrypted.
 * Cipher: XTEA-32 in counter mode, counter block = nonce || block index. File key = XTEA(secret, "EC3BKUP1") ||
 * XTEA(secret, "EC3BKUP2"); unprovisioned secret (all 0xFF) -> serial || ICCID fold lo || hi || "EC3D".
 * CRC16: CCITT, polynomial 0x1021, initial value 0xFFFF. All multi-byte fields little-endian. */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "ht32.h"
#include "ht32f5xxxx_wdt.h"
#include "UART0.h"
#include "BFTM0.h"
#include "GPTM0.h"
#include "EEPROM.h"
#include "Payload.h"
#include "Utils.h"
#include "FSM.h"
#include "gsm.h"
#include "LEDC.h"
#include "buzzer.h"
#include "RTC.h"
#include "ota_backup.h"
#include "ota_commands.h"   /* updateAnimationActive */
#include "dbg_log.h"

#define BK_BIN        "eC3_bk.bin"
#define BK_DONE       "eC3_bk.done"
#define OTA_HEX       "eCook3_OTA_TEST1.hex"   /* the "fw" download (Payload.c fwDownload) */
#define BK_CHUNK      200u      /* characters per AT+CFTRANTX read: 5 records */
#define BK_TX_GAP_MS  20u       /* pause after every 6 records (240 characters) while writing [B: tune on the bench] */
#define BK_FETCH_TRIES 4u      /* reads of one chunk before the check gives up: a lost UART0 byte costs one re-read */
#define BK_NOANS      0xFFFFFFFFu
#define BK_EIO        (-1)      /* modem did not deliver the data */
#define BK_EFMT       (-2)      /* header wrong (magic, version, CRC, serial, count) */
#define BK_ECRC       (-3)      /* record CRC wrong: corrupted file or wrong key */

enum { BK_ST_CHECK = 0, BK_ST_RESTORE, BK_ST_IDLE };

static uint32_t g_kf[4];        /* file key */
static uint32_t g_ks[2];        /* current keystream block */
static uint32_t g_nonce, g_blk;
static uint8_t  g_ksp;
static bool     g_def_key;      /* secret key not provisioned: default key in use */
static uint8_t  g_bk_st;        /* BK_ST_*, once per boot */
static bool     g_done_pending; /* eC3_bk.done on the modem, delete once the store is empty */
static uint32_t g_bk_next;      /* bftm0_ct of the next service attempt */

typedef struct { uint32_t off, size; uint16_t len, pos; char buf[BK_CHUNK]; } bk_rd_t;

/* ------------------------------------------------------------------ helpers */
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)le16(p) | ((uint32_t)le16(p + 2) << 16); }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }

static uint16_t crc16(uint16_t c, uint8_t b) {
    uint8_t i;
    c ^= (uint16_t)b << 8;
    for (i = 0; i < 8u; i++) {
        c = (c & 0x8000u) ? (uint16_t)((c << 1) ^ 0x1021u) : (uint16_t)(c << 1);
    }
    return c;
}

static void xtea(const uint32_t k[4], uint32_t v[2]) {
    uint32_t v0 = v[0], v1 = v[1], sum = 0;
    uint8_t i;
    for (i = 0; i < 32u; i++) {
        v0 += (((v1 << 4) ^ (v1 >> 5)) + v1) ^ (sum + k[sum & 3u]);
        sum += 0x9E3779B9u;
        v1 += (((v0 << 4) ^ (v0 >> 5)) + v0) ^ (sum + k[(sum >> 11) & 3u]);
    }
    v[0] = v0;
    v[1] = v1;
}

/* Derive the file key and reset the keystream. fold0: default key with ICCID fold 0 (restore retry). */
static void bk_key(uint32_t nonce, bool fold0) {
    uint32_t k[4], v[2];
    uint8_t i;
    for (i = 0; i < 4u; i++) {
        k[i] = rw(SECRET_KEY_ADDRESS + 4u * i);
    }
    g_def_key = (bool)((k[0] & k[1] & k[2] & k[3]) == 0xFFFFFFFFu);
    if (g_def_key) {
        k[0] = Emulated_EEPROM_Read_Serial_ID();
        k[1] = fold0 ? 0u : g_params.iccid_fold_lo;
        k[2] = fold0 ? 0u : g_params.iccid_fold_hi;
        k[3] = 0x44334345u;                             /* "EC3D" */
    }
    for (i = 0; i < 2u; i++) {
        v[0] = 0x42334345u;                             /* "EC3B" */
        v[1] = 0x3150554Bu + ((uint32_t)i << 24);       /* "KUP1", "KUP2" */
        xtea(k, v);
        g_kf[2u * i] = v[0];
        g_kf[2u * i + 1u] = v[1];
    }
    g_nonce = nonce;
    g_blk = 0;
    g_ksp = 8;
}

static uint8_t bk_ks(void) {
    if (g_ksp >= 8u) {
        g_ks[0] = g_nonce;
        g_ks[1] = g_blk++;
        xtea(g_kf, g_ks);
        g_ksp = 0;
    }
    return ((const uint8_t *)g_ks)[g_ksp++];
}

/* Record bytes exactly as in the flash slot (EEPROM.c cook_write_slot). */
static void bk_pack(const CookSession *s, uint8_t *b) {   /* little-endian target */
    b[0] = (uint8_t)s->pan;
    memcpy(b + 1, &s->onT, 4);
    memcpy(b + 5, &s->offT, 4);
    memcpy(b + 9, &s->pwr, 2);
    b[11] = 0;
    memcpy(b + 12, &s->Ag, 4);
    memcpy(b + 16, &s->Vg, 4);
}

/* ------------------------------------------------------------------ modem I/O */
/* Every wait in the backup and the restore goes through here. 1.1.4: the backup runs inside fileSwitch()
 * and holds the main loop for tens of seconds, so the OTA loading animation is stepped here as well
 * (same condition as the main loop: update running, stove off). runLoadingAnimationNonBlocking() keeps
 * its own 150 ms frame timer. otaBackupFailUi() does not use this: Er-b is drawn on its own. */
static void bk_yield(void) {
    GPTM0_ProcessEvents();
    if (updateAnimationActive && currentState == STATE_ONOFF) {
        runLoadingAnimationNonBlocking();
    }
}

static void bk_tx(const char *p, uint16_t n) {
    uint32_t t0 = bftm0_ct;
    while (n > 0u) {
        if (UART0_getBufferSpace() > 0) {
            UART0_tx_data((u8 *)p++, 1);
            n--;
        } else if ((bftm0_ct - t0) > 2000u) {
            return;                                     /* UART stuck: the final OK wait fails */
        } else {
            bk_yield();
        }
    }
}

static void bk_line(const char *s) {
    if (gsm_dbg_hook) {
        gsm_dbg_hook(s, 0);
    }
    bk_tx(s, (uint16_t)strlen(s));
    bk_tx("\r\n", 2);
}

static void bk_hex(uint8_t b) {
    static const char hx[] = "0123456789ABCDEF";
    char h[2];
    h[0] = hx[b >> 4];
    h[1] = hx[b & 15u];
    bk_tx(h, 2);
}

/* Drop received bytes (echo) for ms milliseconds, feeding the watchdog. */
static void bk_pause(uint16_t ms) {
    uint32_t t0 = bftm0_ct;
    WDT_Restart();
    do {
        while (UART0_getchar() >= 0) {
        }
        bk_yield();
    } while ((bftm0_ct - t0) < ms);
}

/* want '>': the CFTRANRX prompt; want 'K': a final OK. false on ERROR or timeout. */
static bool bk_wait(char want, uint16_t ms) {
    uint32_t t0 = bftm0_ct;
    uint8_t ok = 0, er = 0;
    while ((bftm0_ct - t0) < ms) {
        int c = UART0_getchar();
        if (c < 0) {
            bk_yield();
            continue;
        }
        if (want == '>' && c == '>') {
            return true;
        }
        ok = (c == "\nOK"[ok]) ? (uint8_t)(ok + 1u) : (uint8_t)(c == '\n');
        if (ok == 3u) {
            return (bool)(want == 'K');
        }
        er = (c == "ERROR"[er]) ? (uint8_t)(er + 1u) : (uint8_t)(c == 'E');
        if (er == 5u) {
            return false;
        }
    }
    return false;
}

static GSMResponse bk_at(const char *fmt, const char *arg) {
    char cmd[48];
    snprintf(cmd, sizeof(cmd), fmt, arg);
    return GSMsendATCommand(cmd);
}

/* File size in bytes, 0 if the file does not exist, BK_NOANS if the modem did not answer. */
static uint32_t bk_size(const char *name) {
    GSMResponse r = bk_at("AT+FSATTRI=%s", name);
    const char *p = strstr(r.response, "+FSATTRI:");
    if (p != NULL) {
        return (uint32_t)strtoul(p + 9, NULL, 10);
    }
    return (strstr(r.response, "ERROR") != NULL) ? 0u : BK_NOANS;
}

uint32_t otaFileSize(void) {
    return bk_size(OTA_HEX);
}

static void bk_del(const char *name) {
    (void)bk_at("AT+FSDEL=%s", name);
}

static bool bk_open(const char *name, uint32_t len) {
    char cmd[48];
    UART0_ClearRxBuffer();
    snprintf(cmd, sizeof(cmd), "AT+CFTRANRX=\"C:/%s\",%lu", name, (unsigned long)len);
    bk_line(cmd);
    return bk_wait('>', 3000u);
}

static uint8_t hexv(char c) {
    if (c >= '0' && c <= '9') return (uint8_t)(c - '0');
    if (c >= 'A' && c <= 'F') return (uint8_t)(c - 'A' + 10);
    return 0xFFu;
}

/* Read want characters at off into buf. Returns want, or 0 on failure.
 * 1.1.4 (bench log 2026-12-23): UART0 has a one-byte receive register and its overrun is cleared silently,
 * so a byte the modem sent can be missing here. The data is hex only: a non-hex character before want
 * means the chunk came in short ("\r\n+CFTRANTX: 0" already arriving), so it fails at once and the caller
 * reads the same chunk again. The final OK is then awaited so the next command starts on a quiet line. */
static uint16_t bk_fetch(uint32_t off, char *buf, uint16_t want) {
    char cmd[48];
    uint32_t t0;
    uint16_t num = 0, got = 0;
    uint8_t m = 0, st = 0;
    UART0_ClearRxBuffer();
    snprintf(cmd, sizeof(cmd), "AT+CFTRANTX=\"C:/" BK_BIN "\",%lu,%u", (unsigned long)off, (unsigned int)want);
    bk_line(cmd);
    t0 = bftm0_ct;
    while ((bftm0_ct - t0) < 3000u) {
        int c = UART0_getchar();
        if (c < 0) {
            bk_yield();
        } else if (st == 0u) {                          /* "+CFTRANTX: DATA,<len>" */
            m = (c == "DATA,"[m]) ? (uint8_t)(m + 1u) : (uint8_t)(c == 'D');
            st = (m == 5u) ? 1u : 0u;
        } else if (st == 1u) {
            if (c >= '0' && c <= '9') {
                num = (uint16_t)(num * 10u + (uint16_t)(c - '0'));
            } else if (c == '\n') {
                if (num != want) {
                    return 0;
                }
                st = 2;
            }
        } else if (hexv((char)c) > 15u) {
            break;                                      /* short chunk: a data byte was lost */
        } else {
            buf[got++] = (char)c;
            if (got == want) {
                (void)bk_wait('K', 500u);               /* "+CFTRANTX: 0" and OK */
                return got;
            }
        }
    }
    bk_pause(20);                                       /* let the rest of the answer go by */
    return 0;
}

static int bk_get(bk_rd_t *r) {
    uint8_t h, l, tries;
    if (r->pos >= r->len) {
        uint32_t want = r->size - r->off;
        if (want > BK_CHUNK) {
            want = BK_CHUNK;
        }
        if (want == 0u) {
            return BK_EIO;
        }
        for (tries = 0; bk_fetch(r->off, r->buf, (uint16_t)want) != want; ) {
            if (++tries >= BK_FETCH_TRIES) {
                return BK_EIO;                          /* the link is broken, not noisy */
            }
            DLOGW(DC_OTA, "bk read %lu short, again (%u)", (unsigned long)r->off, (unsigned int)tries);
        }
        r->off += want;
        r->len = (uint16_t)want;
        r->pos = 0;
        WDT_Restart();
    }
    h = hexv(r->buf[r->pos++]);
    l = hexv(r->buf[r->pos++]);
    if ((h | l) > 15u) {
        return BK_EIO;
    }
    return (int)((h << 4) | l);
}

/* ------------------------------------------------------------------ restore */
/* Put backup record i back (spec 7.2 step 4). Returns 1 if flash was written. */
static uint8_t bk_put(uint16_t i, const uint8_t *b) {
    CookSession s;
    uint8_t cur[20];
    int32_t n;
    float ag, vg;

    memcpy(&ag, b + 12, 4);
    memcpy(&vg, b + 16, 4);
    if (b[0] == (uint8_t)COOK_AGG_PAN) {
        if (Emulated_EEPROM_Read_Aggregate(&s)) {
            bk_pack(&s, cur);
            if (memcmp(cur, b, 20) == 0) {
                return 0;
            }
        }
        return (uint8_t)(Emulated_EEPROM_Write_Aggregate((long)le32(b + 1), (long)le32(b + 5),
                                                         le16(b + 9), ag, vg) == SUCCESS);   /* journal (D-16) */
    }
    n = Emulated_EEPROM_Read_Cooking_Session_Num();
    if ((int32_t)i < n) {
        s = Emulated_EEPROM_Read_Cook_Session(i);
        bk_pack(&s, cur);
        if (memcmp(cur, b, 20) == 0) {
            return 0;                                   /* already there: store not erased, or an earlier partial restore */
        }
    }
    if (Emulated_EEPROM_Cook_Store_Full()) {
        return 0;
    }
    return (uint8_t)(Emulated_EEPROM_Write_Cook_Session((uint32_t)n, (char)b[0], (long)le32(b + 1), (long)le32(b + 5),
                                                       le16(b + 9), ag, vg) == SUCCESS);
}

/* Read the whole file: check only, or check and restore. Returns the record count or BK_E*. */
static int32_t bk_pass(bool restore, bool fold0) {
    bk_rd_t rd;
    uint8_t b[20];
    uint16_t crc = 0xFFFFu, n, i;
    uint8_t j;
    int c;

    memset(&rd, 0, sizeof(rd));
    rd.size = 32u;
    for (j = 0; j < 16u; j++) {
        if ((c = bk_get(&rd)) < 0) return BK_EIO;
        b[j] = (uint8_t)c;
        if (j < 14u) crc = crc16(crc, b[j]);
    }
    n = le16(b + 6);
    if (memcmp(b, "EC3B", 4) != 0 || b[4] != 1u || crc != le16(b + 14) ||
        le16(b + 12) != (uint16_t)Emulated_EEPROM_Read_Serial_ID() || n == 0u || n > COOK_SESSION_MAX_COUNT) {
        return BK_EFMT;
    }
    rd.size = 36u + 40u * (uint32_t)n;
    bk_key(le32(b + 8), fold0);
    crc = 0xFFFFu;
    for (i = 0; i < n; i++) {
        for (j = 0; j < 20u; j++) {
            if ((c = bk_get(&rd)) < 0) return BK_EIO;
            b[j] = (uint8_t)((uint8_t)c ^ bk_ks());
            crc = crc16(crc, b[j]);
        }
        if (restore) {
            (void)bk_put(i, b);
        }
    }
    for (j = 0; j < 2u; j++) {
        if ((c = bk_get(&rd)) < 0) return BK_EIO;
        b[j] = (uint8_t)((uint8_t)c ^ bk_ks());
    }
    if (le16(b) != crc) {
        return BK_ECRC;
    }
    return (int32_t)n;
}

static bool bk_restore(void) {
    int32_t r = BK_EIO;
    uint8_t a;

    for (a = 0; a < 3u && r <= 0; a++) {
        bool fold0 = false;
        r = bk_pass(false, false);
        if (r == BK_ECRC && g_def_key) {               /* ICCID first read after the backup was taken */
            fold0 = true;
            r = bk_pass(false, true);
        }
        if (r > 0) {
            r = bk_pass(true, fold0);
        }
    }
    if (r <= 0) {
        return false;                                   /* file kept on the modem for the next boot */
    }
    if (!bk_at("AT+FSRENAME=%s," BK_DONE, BK_BIN).success) {
        if (bk_open(BK_DONE, 1u)) {                     /* no FSRENAME: write a marker, then drop the .bin */
            bk_tx("1", 1);
            if (bk_wait('K', 5000u)) {
                bk_del(BK_BIN);
            }
        }
    }
    return true;
}

/* ------------------------------------------------------------------ backup */
static bool bk_write(uint16_t n, uint32_t nonce) {
    CookSession s;
    uint8_t b[20];
    uint16_t crc = 0xFFFFu, i;
    uint8_t j;

    memcpy(b, "EC3B", 4);
    b[4] = 1;
    b[5] = 0;
    put16(b + 6, n);
    put32(b + 8, nonce);
    put16(b + 12, (uint16_t)Emulated_EEPROM_Read_Serial_ID());
    for (j = 0; j < 14u; j++) {
        crc = crc16(crc, b[j]);
    }
    put16(b + 14, crc);
    if (!bk_open(BK_BIN, 36u + 40u * (uint32_t)n)) {
        return false;
    }
    for (j = 0; j < 16u; j++) {
        bk_hex(b[j]);
    }
    bk_key(nonce, false);
    crc = 0xFFFFu;
    for (i = 0; i < n; i++) {
        s = Emulated_EEPROM_Read_Cook_Session(i);
        bk_pack(&s, b);
        for (j = 0; j < 20u; j++) {
            crc = crc16(crc, b[j]);
            bk_hex((uint8_t)(b[j] ^ bk_ks()));
        }
        if ((i % 6u) == 5u) {
            bk_pause(BK_TX_GAP_MS);
        }
    }
    bk_pause(1);                                        /* empty the RX ring so the final OK has room */
    bk_hex((uint8_t)((uint8_t)crc ^ bk_ks()));
    bk_hex((uint8_t)((uint8_t)(crc >> 8) ^ bk_ks()));
    return bk_wait('K', 10000u);
}

bool otaBackupBeforeUpdate(bool useBackup) {
    int32_t n = Emulated_EEPROM_Read_Cooking_Session_Num();
    uint32_t len = 36u + 40u * (uint32_t)n;
    uint8_t a;
    bool ok = false;

    g_done_pending = false;
    bk_del(BK_BIN);
    bk_del(BK_DONE);
    if (n <= 0) {
        return true;
    }
    if (!useBackup) {
        /* 1.1.4: backup switched off by the "fw" command. Stale files are gone (above), so the next boot
         * restores nothing; the blocks in flash are erased by the bootloader. */
        DLOGW(DC_OTA, "backup off (usageBackup=0), %d block(s) will be erased by the update", (int)n);
        return true;
    }
    /* 1.1.4: the animation runs backwards while the blocks are written and checked, forwards in the rest
     * of the update (download before this, bootloader after it). */
    loadingAnimReverse = true;
    for (a = 0; a < 2u && !ok; a++) {
        uint32_t nonce = (uint32_t)epoch_time ^ ((uint32_t)bftm0_ct << 12) ^ (uint32_t)bftm0_ct;
        ok = (bool)(bk_write((uint16_t)n, nonce) && bk_size(BK_BIN) == len && bk_pass(false, false) == n);
        if (!ok) {
            bk_del(BK_BIN);
        }
    }
    loadingAnimReverse = false;
    return ok;
}

void otaBackupFailUi(void) {
    uint32_t t0 = bftm0_ct, el;
    buzz(3);
    while ((el = bftm0_ct - t0) < 5000u) {
        writeSevenSegAscii((((el / 300u) & 1u) != 0u) ? (char *)"    " : (char *)"Er-b");
        GPTM0_ProcessEvents();
    }
    clearSevenSegDisplay();
}

/* ------------------------------------------------------------------ service */
bool otaRestoreHold(void) {
    return (bool)(g_bk_st != BK_ST_IDLE);
}

void otaBackupService(void) {
    if ((int32_t)(bftm0_ct - g_bk_next) < 0 || currentState == STATE_FACTORY || !isGSMpoweredUp() ||
        mqttPubWaiting() || cookPublishBusy() || currentConnState == NETWORK_INIT || currentConnState == CONNECTING) {
        return;
    }
    g_bk_next = bftm0_ct + 2000u;
    if (g_bk_st == BK_ST_CHECK) {
        uint32_t d = bk_size(BK_DONE);
        uint32_t b = (d == 0u) ? bk_size(BK_BIN) : 0u;
        if (d == BK_NOANS || b == BK_NOANS) {
            return;                                     /* modem not answering yet: try again */
        }
        g_done_pending = (bool)(d != 0u);
        g_bk_st = (b != 0u) ? BK_ST_RESTORE : BK_ST_IDLE;
        /* 1.1.4: the application is running, so a firmware image left on the modem is no longer needed:
         * after a good update, and after the bootloader gave up before erasing (old image kept). Not while
         * a new "fw" download is waiting for its reboot. The bootloader never deletes the file. */
        if (!fwUpdate.success && update_bftm0 == 0u && file_bftm0 == 0u) {
            uint32_t h = bk_size(OTA_HEX);
            if (h != 0u && h != BK_NOANS) {
                bk_del(OTA_HEX);
                DLOG(DC_OTA, "boot: old fw file deleted (%lu bytes)", (unsigned long)h);
            }
        }
    } else if (g_bk_st == BK_ST_RESTORE) {
        if (currentState == STATE_ONOFF) {
            g_done_pending = bk_restore();
            g_bk_st = BK_ST_IDLE;
        }
    } else if (g_done_pending && Emulated_EEPROM_Read_Cooking_Session_Num() == 0) {
        g_bk_next = bftm0_ct + 60000u;
        bk_del(BK_DONE);
        g_done_pending = (bool)(bk_size(BK_DONE) != 0u);
    }
}
