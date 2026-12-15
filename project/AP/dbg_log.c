/* eCOOK3 1.1.4 debug log writer. See dbg_log.h and docs/eCook3_1.1.4_debug_mode_spec.md.
 *
 * Each line is formatted twice: once to count its bytes, once straight into the USART1 transmit
 * ring. No line buffer: the only RAM is the drop counter. */
#include "ht32.h"
#include "USART1.h"
#include "dbg_log.h"
#include <stdarg.h>
#include <string.h>

extern vu32 bftm0_ct;
extern _USART1_STRUCT txd_scomm1;

static uint32_t dropped_bytes = 0;

typedef struct {
	uint16_t body;    /* characters counted against DLOG_MAX_LINE */
	uint16_t total;   /* every byte of the line, including "..." and "\r\n" */
	uint16_t wp;      /* ring write position while writing */
	uint8_t  write;   /* 0 = count only */
	uint8_t  cut;     /* body reached the limit */
} sink_t;

static void raw(sink_t *k, char c) {
	if (k->write) {
		txd_scomm1.buffer[k->wp] = (u8)c;
		k->wp = (uint16_t)((k->wp + 1U) % USART1_BUF_SIZE);
	}
	k->total++;
}

static void put(sink_t *k, char c) {
	if (k->cut) {
		return;
	}
	if (k->body >= (DLOG_MAX_LINE - 3U)) {
		k->cut = 1;
		return;
	}
	k->body++;
	raw(k, c);
}

static void puts_n(sink_t *k, const char *s, uint16_t n) {
	while (n-- && *s) {
		put(k, *s++);
	}
}

static void puts_z(sink_t *k, const char *s) {
	if (s == NULL) {
		s = "(null)";
	}
	while (*s) {
		put(k, *s++);
	}
}

static void put_u32(sink_t *k, uint32_t v) {
	char d[10];
	uint8_t i = 0;
	do {
		d[i++] = (char)('0' + (v % 10U));
		v /= 10U;
	} while (v != 0U && i < sizeof(d));
	while (i) {
		put(k, d[--i]);
	}
}

static void put_i32(sink_t *k, int32_t v) {
	if (v < 0) {
		put(k, '-');
		put_u32(k, (uint32_t)(-(v + 1)) + 1U);
	} else {
		put_u32(k, (uint32_t)v);
	}
}

static void put_hex(sink_t *k, uint32_t v) {
	int8_t sh;
	uint8_t started = 0;
	for (sh = 28; sh >= 0; sh -= 4) {
		uint8_t nib = (uint8_t)((v >> sh) & 0xFU);
		if (nib != 0U || started || sh == 0) {
			started = 1;
			put(k, (char)(nib < 10U ? ('0' + nib) : ('A' + nib - 10U)));
		}
	}
}

static void fmt_run(sink_t *k, const char *f, va_list ap) {
	while (*f) {
		if (*f != '%') {
			put(k, *f++);
			continue;
		}
		f++;
		while (*f == 'l') {   /* long is 32-bit on this target: %lu = %u */
			f++;
		}
		switch (*f) {
		case 's': puts_z(k, va_arg(ap, const char *)); break;
		case 'c': put(k, (char)va_arg(ap, int)); break;
		case 'd': put_i32(k, (int32_t)va_arg(ap, int)); break;
		case 'u': put_u32(k, (uint32_t)va_arg(ap, unsigned int)); break;
		case 'x': put_hex(k, (uint32_t)va_arg(ap, unsigned int)); break;
		case '%': put(k, '%'); break;
		case '\0': return;
		default: put(k, '%'); put(k, *f); break;
		}
		f++;
	}
}

static void head(sink_t *k, uint32_t ms, const char *cat, char level) {
	put(k, '[');
	put_u32(k, ms);
	puts_z(k, "][");
	puts_z(k, cat);
	put(k, ']');
	if (level) {
		put(k, '[');
		put(k, level);
		put(k, ']');
	}
	put(k, ' ');
}

static void tail(sink_t *k) {
	if (k->cut) {
		raw(k, '.'); raw(k, '.'); raw(k, '.');
	}
	raw(k, '\r');
	raw(k, '\n');
}

static void drop_line(sink_t *k, uint32_t ms) {
	head(k, ms, DC_DBG, 0);
	put_u32(k, dropped_bytes);
	puts_z(k, " bytes dropped");
	tail(k);
}

static bool in_interrupt(void) {
#ifdef SIM_HOST
	return FALSE;
#else
	return (__get_IPSR() != 0U) ? TRUE : FALSE;
#endif
}

/* Room in the ring, read once. Only the USART1 interrupt lowers cnt. */
static uint16_t ring_free(void) {
	uint16_t cnt = *(volatile u16 *)&txd_scomm1.cnt;
	return (cnt >= USART1_BUF_SIZE) ? 0U : (uint16_t)(USART1_BUF_SIZE - cnt);
}

static void commit(uint16_t wp, uint16_t n) {
	txd_scomm1.write_pt = wp;
	NVIC_DisableIRQ(USART1_IRQn);
	txd_scomm1.cnt = (u16)(txd_scomm1.cnt + n);
	NVIC_EnableIRQ(USART1_IRQn);
	USART_IntConfig(HT_USART1, USART_INT_TXC, ENABLE);
}

/* Decide whether a line of `len` bytes, plus the pending drop report, fits. Returns FALSE after
 * counting the line as dropped; *rep_len is the length of the report to write first (0 = none). */
static bool reserve(uint32_t ms, uint16_t len, uint16_t *rep_len) {
	sink_t r;
	*rep_len = 0;
	if (in_interrupt()) {
		dropped_bytes += len;
		return FALSE;
	}
	if (dropped_bytes != 0U) {
		memset(&r, 0, sizeof(r));
		drop_line(&r, ms);
		*rep_len = r.total;
	}
	if ((uint32_t)len + *rep_len > ring_free()) {
		dropped_bytes += len;
		return FALSE;
	}
	return TRUE;
}

void dlog_line(const char *cat, char level, const char *fmt, ...) {
	va_list ap;
	sink_t k;
	uint16_t rep_len;
	uint32_t ms = bftm0_ct;

	if (!g_debug_mode) {
		return;
	}
	memset(&k, 0, sizeof(k));
	head(&k, ms, cat, level);
	va_start(ap, fmt);
	fmt_run(&k, fmt, ap);
	va_end(ap);
	tail(&k);
	if (!reserve(ms, k.total, &rep_len)) {
		return;
	}

	memset(&k, 0, sizeof(k));
	k.write = 1;
	k.wp = txd_scomm1.write_pt;
	if (rep_len) {
		drop_line(&k, ms);
		dropped_bytes = 0;
		k.body = 0; k.cut = 0;
	}
	head(&k, ms, cat, level);
	va_start(ap, fmt);
	fmt_run(&k, fmt, ap);
	va_end(ap);
	tail(&k);
	commit(k.wp, k.total);
}

/* ---- modem traffic ---- */

/* Text of one modem line with secrets masked: X-API-Key value hidden, URL query string cut. */
static void gsm_body(sink_t *k, const char *s, uint16_t n) {
	const char *key = NULL;
	const char *q = NULL;
	uint16_t i;
	uint8_t is_url = (n > 17U && strncmp(s, "AT+HTTPPARA=\"URL\"", 17) == 0) ? 1U : 0U;

	for (i = 0; i + 9U <= n; i++) {
		if (strncmp(s + i, "X-API-Key", 9) == 0) {
			key = s + i;
			break;
		}
	}
	if (is_url) {
		for (i = 0; i < n; i++) {
			if (s[i] == '?') {
				q = s + i;
				break;
			}
		}
	}
	if (key != NULL) {
		puts_n(k, s, (uint16_t)(key - s));
		puts_z(k, "X-API-Key: <hidden>");
	} else if (q != NULL) {
		puts_n(k, s, (uint16_t)(q - s));
		puts_z(k, "?<cut>");
	} else {
		puts_n(k, s, n);
	}
}

static void gsm_one(const char *s, uint16_t n, uint8_t dir) {
	sink_t k;
	uint16_t rep_len;
	uint32_t ms = bftm0_ct;
	const char *pfx = dir ? "< " : "> ";

	memset(&k, 0, sizeof(k));
	head(&k, ms, DC_GSM, 0);
	puts_z(&k, pfx);
	gsm_body(&k, s, n);
	tail(&k);
	if (!reserve(ms, k.total, &rep_len)) {
		return;
	}
	memset(&k, 0, sizeof(k));
	k.write = 1;
	k.wp = txd_scomm1.write_pt;
	if (rep_len) {
		drop_line(&k, ms);
		dropped_bytes = 0;
	}
	k.body = 0; k.cut = 0;
	head(&k, ms, DC_GSM, 0);
	puts_z(&k, pfx);
	gsm_body(&k, s, n);
	tail(&k);
	commit(k.wp, k.total);
}

void dlog_gsm(const char *text, uint8_t dir) {
	const char *p = text;
	if (!g_debug_mode || text == NULL) {
		return;
	}
	while (*p) {
		const char *e = p;
		while (*e && *e != '\r' && *e != '\n') {
			e++;
		}
		if (e > p) {
			gsm_one(p, (uint16_t)(e - p), dir);
		}
		p = e;
		while (*p == '\r' || *p == '\n') {
			p++;
		}
	}
}

void dlog_drain(uint32_t max_ms) {
	uint32_t start = bftm0_ct;
	if (!g_debug_mode) {
		return;
	}
	while ((*(volatile u16 *)&txd_scomm1.cnt != 0U) && ((bftm0_ct - start) < max_ms)) {
		__NOP();
	}
}

uint32_t dlog_dropped(void) {
	return dropped_bytes;
}
