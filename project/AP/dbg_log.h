/* eCOOK3 1.1.4 debug log (spec: docs/eCook3_1.1.4_debug_mode_spec.md).
 *
 * Line format on USART1:  [<ms>][<CAT>] text        normal
 *                         [<ms>][<CAT>][E] text     error
 *                         [<ms>][<CAT>][W] text     warning
 *
 * Off (g_debug_mode false) every macro is one flag test. On, a line goes into the 256-byte USART1
 * transmit ring only if all of it fits; otherwise it is dropped and counted, and the next line that
 * fits is preceded by "[<ms>][DBG] <n> bytes dropped". Never waits, never writes from an interrupt.
 *
 * Formatter: %s %c %d %u %x %lu %ld %%. No widths, no floats (print fixed-point integers). */
#ifndef DBG_LOG_H
#define DBG_LOG_H

#include <stdint.h>
#include "ht32.h"   /* bool is the HT32 enum, not <stdbool.h> */

extern bool g_debug_mode;

/* Categories (spec 5.3) */
#define DC_SYS  "SYS"
#define DC_FSM  "FSM"
#define DC_COOK "COOK"
#define DC_MQTT "MQTT"
#define DC_NET  "NET"
#define DC_GSM  "GSM"
#define DC_CMD  "CMD"
#define DC_OTA  "OTA"
#define DC_PWR  "PWR"
#define DC_DBG  "DBG"

#define DLOG_MAX_LINE 120U   /* characters before "\r\n"; longer lines end in "..." */

#ifdef SIM_HOST
__attribute__((format(printf, 3, 4)))   /* host build checks every DLOG format string */
#endif
void dlog_line(const char *cat, char level, const char *fmt, ...);
/* Modem traffic: dir 0 = sent ("> "), 1 = read ("< "). Multi-line text gives one line per line;
 * secrets (X-API-Key) are masked and URL query strings are cut. */
void dlog_gsm(const char *text, uint8_t dir);
/* Before deep sleep with debug on: wait until the ring is empty, at most max_ms. */
void dlog_drain(uint32_t max_ms);
/* Bytes dropped since the last report (for tests). */
uint32_t dlog_dropped(void);

#define DLOG(cat, ...)  do { if (g_debug_mode) { dlog_line((cat), 0,   __VA_ARGS__); } } while (0)
#define DLOGW(cat, ...) do { if (g_debug_mode) { dlog_line((cat), 'W', __VA_ARGS__); } } while (0)
#define DLOGE(cat, ...) do { if (g_debug_mode) { dlog_line((cat), 'E', __VA_ARGS__); } } while (0)

#endif
