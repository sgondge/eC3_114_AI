/* Test fixture: builds a small application image and writes it out as Intel HEX text the way Keil does.
 * Host only. */
#ifndef HEX_FIXTURE_H
#define HEX_FIXTURE_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../../project/IAP/iap_update.h"

#define FX_MAX_IMG  (HX_AP_LIMIT - HX_AP_START)
static uint8_t fx_img[FX_MAX_IMG];      /* image bytes, index 0 = 0x3000 */
static uint32_t fx_len;                 /* multiple of 4 */
static char *fx_hex;                    /* HEX text */
static uint32_t fx_hex_len;

static void fx_w32(uint32_t addr, uint32_t v) {
    uint8_t *p = fx_img + (addr - HX_AP_START);
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
/* len bytes of pseudo-random code with a plausible vector table. */
static void fx_make_image(uint32_t len) {
    uint32_t i, s = 0xC0FFEEu;
    fx_len = len;
    for (i = 0; i < len; i++) { s = s * 1664525u + 1013904223u; fx_img[i] = (uint8_t)(s >> 24); }
    fx_w32(0x3000, 0x20003FC8u);        /* stack pointer */
    fx_w32(0x3004, 0x000030C1u);        /* reset vector */
    fx_w32(0x3010, 0xFFFFFFFFu); fx_w32(0x3014, 0xFFFFFFFFu);   /* reserved vectors: all-0xFF words are not programmed */
}
static uint32_t fx_rec(char *o, uint8_t n, uint16_t addr, uint8_t type, const uint8_t *d, const char *eol) {
    uint8_t sum = (uint8_t)(n + (addr >> 8) + addr + type), k;
    uint32_t w = (uint32_t)sprintf(o, ":%02X%04X%02X", n, addr, type);
    for (k = 0; k < n; k++) { w += (uint32_t)sprintf(o + w, "%02X", d[k]); sum = (uint8_t)(sum + d[k]); }
    w += (uint32_t)sprintf(o + w, "%02X%s", (uint8_t)(0u - sum), eol);
    return w;
}
/* Writes fx_img as HEX the way Keil does: 04 record per 64 KB, 16-byte records, 05 record, EOF. */
static void fx_write_hex(const char *eol) {
    uint32_t a, n = 0, hi = 0xFFFFFFFFu;
    uint8_t ext[2], start[4] = { 0x00, 0x00, 0x30, 0xC1 };
    free(fx_hex);
    fx_hex = malloc(fx_len * 3u + 4096u);
    for (a = HX_AP_START; a < HX_AP_START + fx_len; a += 16) {
        uint32_t left = HX_AP_START + fx_len - a;
        if ((a >> 16) != hi) {
            hi = a >> 16; ext[0] = (uint8_t)(hi >> 8); ext[1] = (uint8_t)hi;
            n += fx_rec(fx_hex + n, 2, 0, 0x04, ext, eol);
        }
        n += fx_rec(fx_hex + n, (uint8_t)(left < 16 ? left : 16), (uint16_t)a, 0x00, fx_img + (a - HX_AP_START), eol);
    }
    n += fx_rec(fx_hex + n, 4, 0, 0x05, start, eol);
    n += fx_rec(fx_hex + n, 0, 0, 0x01, NULL, eol);
    fx_hex_len = n;
    fx_hex[n] = 0;
}
static void fx_make(uint32_t len) { fx_make_image(len); fx_write_hex("\r\n"); }

/* Run the whole text through the checker, one character at a time. */
static int fx_check(const char *txt, uint32_t n, hx_t *out) {
    hx_t h; uint32_t i;
    hx_init(&h);
    for (i = 0; i < n; i++) (void)hx_feed(&h, (uint8_t)txt[i]);
    if (out) *out = h;
    return (h.st == HX_MORE) ? HX_E_TRUNCATED : h.st;
}
/* The parts hx_run() reads: offsets and lengths, as the firmware cuts them (after the last line end). */
static uint32_t fx_parts(const char *txt, uint32_t len, uint32_t *offs, uint32_t max) {
    uint32_t off = 0, k = 0;
    while (off < len) {
        uint32_t n = (len - off > HX_CHUNK) ? HX_CHUNK : len - off, i = n;
        if (off + n < len) { while (i && txt[off + i - 1] != '\n') i--; if (i) n = i; }
        if (offs && k < max) offs[k] = off;
        k++; off += n;
    }
    return k;
}
#endif
