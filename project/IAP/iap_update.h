/* eCOOK3 1.1.4 bootloader: check the OTA file, then program it.
 * Spec: docs/eCook3_1.1.4_ota_improvements_spec.md
 *
 *   Pass 1  read the whole Intel HEX file and check it: every record checksum, record types, addresses
 *           (start at 0x3000, ascending, inside the application range), end-of-file record, and a stack
 *           pointer and reset vector that IAP_Go() would accept. A CRC-32 of the image is built on the way. Nothing is erased. If the file fails, the application that is
 *           in flash is untouched and is started again.
 *   Erase   the application range.
 *   Pass 2  read the file again; every part that checks is programmed, except the first two words (stack
 *           pointer and reset vector), which are kept in RAM.
 *   Check   CRC-32 over what is now in flash must equal the CRC from pass 1. Then the reset vector and,
 *           as the very last word, the stack pointer are programmed.
 *
 * Until that last word is written, the word at 0x3000 reads 0xFFFFFFFF, so IAP_Go() refuses to start a
 * half-programmed image after a power cut and the bootloader runs the update again from the file, which
 * stays on the modem.
 *
 * Speed: the file is read in parts of 225 characters (five 16-byte records) with no fixed wait and no
 * overlap. The old loop read 240 characters, used 128 and waited 200 ms each time.
 *
 * Damaged reads: UART0 has no receive FIFO and a byte can be lost. A part ends after its last line end,
 * so no record spans two reads. A part that does not check is read again (3 tries); only an error that
 * stays is an error of the file. A part is programmed only after the same characters checked.
 *
 * The image needs no stamp or tool: any Keil application HEX works, as before.
 * RAM: 28 B checker state (plus a 28 B copy on the stack), 225 B read buffer, 16 B flow state.
 * Header-only (no new file in IAP.uvprojx). The hardware is reached through iap_port_t so that the same
 * code runs in qa/c_unit/test_iap_update.c. */
#ifndef IAP_UPDATE_H
#define IAP_UPDATE_H

#include <stdint.h>

#ifndef HX_AP_START
#define HX_AP_START   0x00003000u       /* IAP_APFLASH_START */
#endif
#ifndef HX_AP_LIMIT
#define HX_AP_LIMIT   0x00020000u       /* end of the range the bootloader erases (IAP_APFLASH_END + 1) */
#endif
#ifndef IAP_SP_MIN
#define IAP_SP_MIN    0x20000000u       /* stack pointer of a real image: inside SRAM (as IAP_Go() checks) */
#define IAP_SP_MAX    0x20004000u
#endif
#define HX_MAX_DATA   32u               /* data bytes per record (Keil writes 16) */
#define HX_TRIES      3u                /* reads of one part of the file */
#define HX_CHUNK      225u              /* characters per read: five 16-byte records of 45 characters */

enum {
    HX_MORE        = 0,     /* no error so far, end-of-file record not seen yet */
    HX_DONE        = 1,     /* whole file checked */
    HX_E_FORMAT    = -1,    /* not Intel HEX: stray character, record cut short, unsupported record type */
    HX_E_CHECKSUM  = -2,    /* a record checksum is wrong */
    HX_E_ADDRESS   = -3,    /* data outside the application range, not starting at 0x3000, or not ascending */
    HX_E_TRUNCATED = -4,    /* file ended before the end-of-file record, or holds no image */
    HX_E_READ      = -5     /* the modem did not deliver a part of the file */
};

typedef struct {
    uint32_t crc;           /* CRC-32 of the image so far, not yet inverted */
    uint32_t next;          /* address of the next image byte; after HX_DONE: end of the image */
    uint32_t base;          /* upper address bits from the last type 04 record */
    uint32_t word;          /* bytes of the image word being assembled */
    uint16_t addr;          /* address field of the current record */
    int8_t   st;            /* HX_MORE, HX_DONE or HX_E_* */
    uint8_t  idx;           /* bytes of the current record so far; 0xFF = between records */
    uint8_t  hi;            /* first digit of a byte, 0xFF = none */
    uint8_t  len;
    uint8_t  type;
    uint8_t  sum;
    uint8_t  emit;          /* program the words (pass 2, part already checked) */
    uint8_t  rereads;       /* parts of the file read again (wraps) */
} hx_t;

typedef struct {
    uint16_t (*read)(uint32_t off, uint8_t *buf, uint16_t want);   /* file characters at off; returns want, or 0 on failure */
    void     (*erase)(void);                                       /* whole application range */
    int      (*program)(uint32_t addr, uint32_t word);             /* 0 = ok */
    uint32_t (*rd32)(uint32_t addr);                               /* read flash */
} iap_port_t;

enum {
    IAP_OK      = 0,
    IAP_E_READ  = 1,    /* the modem did not deliver the file */
    IAP_E_IMAGE = 2,    /* the file is not a correct image (iap.hx.st has the reason) */
    IAP_E_FLASH = 3     /* programming failed, or flash does not hold the image afterwards */
};

static struct {
    const iap_port_t *p;
    hx_t     hx;
    uint32_t hold[2];           /* stack pointer, reset vector */
    uint8_t  ferr;              /* a program call failed */
    uint8_t  buf[HX_CHUNK];
} iap;

/* 0..15, or 0xFF for a character that is not a hex digit. */
static uint8_t hx_nib(uint8_t c) {
    if ((uint8_t)(c - '0') < 10u) {
        return (uint8_t)(c - '0');
    }
    c |= 0x20u;
    if ((uint8_t)(c - 'a') < 6u) {
        return (uint8_t)(c - 'a' + 10u);
    }
    return 0xFFu;
}

/* CRC-32 (zlib: polynomial 0xEDB88320), one byte, no table. */
static uint32_t hx_crc32(uint32_t crc, uint8_t b) {
    uint8_t i;
    crc ^= b;
    for (i = 0; i < 8u; i++) {
        crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

static void hx_init(hx_t *h) {
    uint8_t *p = (uint8_t *)h, n = (uint8_t)sizeof(*h);
    while (n-- > 0u) {
        *p++ = 0;
    }
    h->crc = 0xFFFFFFFFu;
    h->next = HX_AP_START;
    h->idx = 0xFFu;
    h->hi = 0xFFu;
}

/* One complete image word. The first two are only kept; the others are programmed when prog is set. */
static void iap_word(uint32_t a, uint32_t w, uint8_t prog) {
    if (a < (HX_AP_START + 8u)) {
        iap.hold[(a - HX_AP_START) >> 2] = w;
    } else if (prog && w != 0xFFFFFFFFu && iap.ferr == 0u && iap.p->program(a, w) != 0) {
        iap.ferr = 1;
    }
}

/* Image bytes from h->next up to (not including) to, in address order. d == 0: a gap (0xFF). */
static void hx_put(hx_t *h, uint32_t to, const uint8_t *d) {
    while (h->next < to && h->st == HX_MORE) {
        uint32_t a = h->next;
        uint8_t v = (d != 0) ? *d : 0xFFu, sh = (uint8_t)(8u * (a & 3u));
        if (a >= HX_AP_LIMIT) {
            h->st = HX_E_ADDRESS;
            return;
        }
        h->next = a + 1u;
        h->word = (h->word & ~((uint32_t)0xFFu << sh)) | ((uint32_t)v << sh);
        if (sh == 24u) {
            iap_word(a & ~(uint32_t)3u, h->word, h->emit);
        }
        h->crc = hx_crc32(h->crc, v);
    }
}

/* One byte of the current record (count, address, type, data or checksum). */
static void hx_byte(hx_t *h, uint8_t v) {
    uint8_t i = h->idx++, k = (uint8_t)(i - 4u);
    h->sum = (uint8_t)(h->sum + v);
    if (i == 0u) {
        h->len = v;
        if (v > HX_MAX_DATA) {
            h->st = HX_E_FORMAT;
        }
    } else if (i == 3u) {
        h->type = v;
    } else if (i < 3u || (k < h->len && h->type != 0x00u)) {
        h->addr = (uint16_t)((h->addr << 8) | v);   /* address field; data of a 04 record */
    } else if (k < h->len) {                        /* data byte of a 00 record */
        uint32_t a = h->base + h->addr + k;
        if (a < h->next || (h->next == HX_AP_START && a != HX_AP_START)) {
            h->st = HX_E_ADDRESS;                   /* not starting at 0x3000, or not ascending */
        } else {
            hx_put(h, a, 0);                        /* gap before this record */
            hx_put(h, a + 1u, &v);
        }
    } else {                                        /* checksum: end of record */
        h->idx = 0xFFu;
        if (h->sum != 0u) {
            h->st = HX_E_CHECKSUM;
        } else if (h->type == 0x04u) {
            h->base = (uint32_t)h->addr << 16;
            if (h->len != 2u) {
                h->st = HX_E_FORMAT;
            }
        } else if (h->type == 0x01u) {
            if (h->next < (HX_AP_START + 8u)) {
                h->st = HX_E_TRUNCATED;             /* no stack pointer and reset vector: not an image */
            } else {
                hx_put(h, (h->next + 3u) & ~(uint32_t)3u, 0);   /* fill the last word */
                if (h->st == HX_MORE) {
                    h->st = HX_DONE;
                }
            }
        } else if (h->type == 0x02u || h->type > 0x05u) {
            h->st = HX_E_FORMAT;                    /* 03 and 05 (start address) are ignored */
        }
    }
}

/* Next character of the file. Returns HX_MORE, HX_DONE or an error; once not HX_MORE it stays. */
static int hx_feed(hx_t *h, uint8_t c) {
    uint8_t v;
    if (h->st != HX_MORE) {
        return h->st;                               /* anything after the end-of-file record is ignored */
    }
    if (h->idx == 0xFFu) {
        if (c == ':') {
            h->idx = 0;
            h->sum = 0;
            h->addr = 0;
        } else if (c != '\r' && c != '\n' && c != ' ' && c != '\t') {
            h->st = HX_E_FORMAT;
        }
        return h->st;
    }
    v = hx_nib(c);
    if (v > 15u) {
        h->st = HX_E_FORMAT;                        /* includes a line end inside a record */
    } else if (h->hi > 15u) {
        h->hi = v;
    } else {
        v = (uint8_t)((h->hi << 4) | v);
        h->hi = 0xFFu;
        hx_byte(h, v);
    }
    return h->st;
}

/* One pass over the file of `size` characters. emit = 1: a part that checked is fed a second time with
 * programming on. Returns HX_DONE or an error. */
static int hx_run(hx_t *h, uint32_t size, uint8_t emit) {
    hx_t save;
    uint32_t off = 0;
    uint16_t n, i;
    uint8_t t, pass;

    hx_init(h);
    while (off < size && h->st >= 0) {
        save = *h;
        for (t = 0; t < HX_TRIES; t++) {
            n = (uint16_t)(((size - off) > HX_CHUNK) ? HX_CHUNK : (size - off));
            if (iap.ferr || iap.p->read(off, iap.buf, n) != n) {
                n = 0;                              /* no answer; after a program error no more reads */
            } else if ((off + n) < size) {
                i = n;
                while (i != 0u && iap.buf[i - 1u] != '\n') {
                    i--;
                }
                if (i != 0u) {
                    n = i;                          /* end the part after its last line end */
                }
            }
            for (pass = 0; pass <= emit; pass++) {
                *h = save;
                h->emit = pass;
                if (n == 0u) {
                    h->st = HX_E_READ;
                }
                for (i = 0; i < n && h->st >= 0; i++) {
                    (void)hx_feed(h, iap.buf[i]);
                }
                if (h->st < 0) {
                    break;                          /* pass 1 cannot fail once pass 0 checked */
                }
            }
            if (h->st >= 0) {
                break;
            }
            save.rereads++;
        }
        h->emit = 0;
        off += n;
    }
    if (h->st == HX_MORE) {
        h->st = HX_E_TRUNCATED;                     /* file ended without the end-of-file record */
    }
    return h->st;
}

/* Reply to AT+CFTRANTX="C:/<file>",<off>,<want>,1, fed one character at a time. The A7682E answers this
 * form with ">" and then exactly <want> raw file bytes, then OK (bench log 2026-12-22). The 3-parameter form
 * answers "+CFTRANTX: DATA,<n>" blocks instead; both are accepted. Returns IAP_RX_MORE, IAP_RX_DATA once all
 * <want> bytes are in (the OK may still follow), IAP_RX_OK when the OK after them has arrived, or
 * IAP_RX_ERR (ERROR, or a block longer than asked for). */
enum { IAP_RX_ERR = -1, IAP_RX_MORE = 0, IAP_RX_DATA = 1, IAP_RX_OK = 2 };
typedef struct {
    uint8_t *buf;
    uint16_t want, got, num;
    uint8_t  st, m, e;
} iap_rx_t;

static void iap_rx_init(iap_rx_t *r, uint8_t *buf, uint16_t want) {
    r->buf = buf;
    r->want = want;
    r->got = 0;
    r->num = 0;
    r->st = 0;
    r->m = 0;
    r->e = 0;
}

static int iap_rx_feed(iap_rx_t *r, uint8_t c) {
    if (r->st == 0u) {                              /* before the data: ">", "DATA,<n>" or "ERROR" */
        r->m = (c == (uint8_t)"DATA,"[r->m]) ? (uint8_t)(r->m + 1u) : (uint8_t)(c == 'D');
        r->e = (c == (uint8_t)"ERROR"[r->e]) ? (uint8_t)(r->e + 1u) : (uint8_t)(c == 'E');
        if (r->e == 5u) {
            return IAP_RX_ERR;
        }
        if (c == '>') {
            r->num = (uint16_t)(r->want - r->got);  /* raw form: the rest of the data follows at once */
            r->st = 2;
        } else if (r->m == 5u) {
            r->num = 0;
            r->st = 1;
        }
    } else if (r->st == 1u) {                       /* block length, up to the line end */
        if ((uint8_t)(c - '0') < 10u) {
            r->num = (uint16_t)(r->num * 10u + (uint16_t)(c - '0'));
        } else if (c == '\n') {
            if (r->num == 0u || r->num > (uint16_t)(r->want - r->got)) {
                return IAP_RX_ERR;
            }
            r->st = 2;
        }
    } else if (r->st == 2u) {                       /* file bytes */
        r->buf[r->got++] = c;
        if (r->got == r->want) {
            r->st = 3;
            r->m = 0;
            return IAP_RX_DATA;
        }
        if (--r->num == 0u) {
            r->st = 0;                              /* next "DATA," block */
            r->m = 0;
            r->e = 0;
        }
    } else {                                        /* after the data: the OK, so the modem is ready again */
        r->m = (c == 'O') ? 1u : ((r->m == 1u && c == 'K') ? 2u : 0u);
        if (r->m == 2u) {
            return IAP_RX_OK;
        }
        return IAP_RX_DATA;
    }
    return IAP_RX_MORE;
}

static int iap_pass(uint32_t size, uint8_t prog) {
    int r;
    iap.ferr = 0;
    r = hx_run(&iap.hx, size, prog);
    if (iap.ferr) {
        return IAP_E_FLASH;
    }
    if (r == HX_E_READ) {
        return IAP_E_READ;
    }
    return (r == HX_DONE) ? IAP_OK : IAP_E_IMAGE;
}

/* size: file size in characters. *erased is set to 1 before the erase starts: from then on there is no
 * old application to go back to. */
static int iap_update(const iap_port_t *p, uint32_t size, uint8_t *erased) {
    uint32_t a, end, want, crc = 0xFFFFFFFFu;
    int r;
    uint8_t k;

    iap.p = p;
    *erased = 0;
    r = iap_pass(size, 0);
    if (r != IAP_OK) {
        return r;
    }
    end = iap.hx.next;
    want = iap.hx.crc;
    if (iap.hold[0] < IAP_SP_MIN || iap.hold[0] > IAP_SP_MAX || iap.hold[1] < HX_AP_START || iap.hold[1] >= end) {
        iap.hx.st = HX_E_FORMAT;
        return IAP_E_IMAGE;                         /* stack pointer or reset vector of no real image: it could not start */
    }

    *erased = 1;
    p->erase();
    iap.hold[0] = 0xFFFFFFFFu;
    iap.hold[1] = 0xFFFFFFFFu;
    r = iap_pass(size, 1);
    if (r != IAP_OK) {
        return r;
    }
    if (iap.hx.next != end || iap.hx.crc != want) {
        return IAP_E_IMAGE;                         /* the file changed between the passes */
    }
    for (a = HX_AP_START; a < end; a += 4u) {
        uint32_t w = (a < (HX_AP_START + 8u)) ? iap.hold[(a - HX_AP_START) >> 2] : p->rd32(a);
        for (k = 0; k < 32u; k = (uint8_t)(k + 8u)) {
            crc = hx_crc32(crc, (uint8_t)(w >> k));
        }
    }
    if (crc != want) {
        return IAP_E_FLASH;
    }
    if (p->program(HX_AP_START + 4u, iap.hold[1]) != 0 || p->program(HX_AP_START, iap.hold[0]) != 0 ||
        p->rd32(HX_AP_START + 4u) != iap.hold[1] || p->rd32(HX_AP_START) != iap.hold[0]) {
        return IAP_E_FLASH;
    }
    return IAP_OK;
}

#endif /* IAP_UPDATE_H */
