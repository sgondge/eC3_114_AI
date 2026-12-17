/* eCook3 host simulation: runtime monitor (linked only when sim/build.sh runs with SIM_MONITOR=1).
 * Per scenario it prints one line the QA agent parses:
 *   monitor     heap_peak=<B> heap_live=<B> allocs=<n> frees=<n> max_stall_ms=<ms> resets=<n> hardfaults=<n>
 * heap: every malloc/calloc/realloc/free in the firmware and cJSON goes through the --wrap functions below.
 * max_stall_ms: longest virtual time without a new main-loop pass, i.e. the longest blocking wait (touch keys,
 * shut-off timers and display are not serviced during it). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "sim.h"

void *__real_malloc(size_t n);
void __real_free(void *p);
void *__real_calloc(size_t a, size_t b);
void *__real_realloc(void *p, size_t n);


int sim_in_fw(void);
#define HDR 8u                 /* [size][tag] in front of every block, keeps 8-byte alignment */
#define TAG_FW 0x46574D4Du     /* allocated by firmware code (counted); anything else is the harness's own */
static void *track(void *raw, size_t n) {
    if (!raw) return NULL;
    uint32_t *h = (uint32_t *)raw; h[0] = (uint32_t)n; h[1] = 0;
    if (sim_in_fw()) { h[1] = TAG_FW; S->mon_live += (uint32_t)n; S->mon_allocs++; if (S->mon_live > S->mon_peak) S->mon_peak = S->mon_live; }
    return (uint8_t *)raw + HDR;
}
void *__wrap_malloc(size_t n) { return track(__real_malloc(n + HDR), n); }
void *__wrap_calloc(size_t a, size_t b) { void *p = __wrap_malloc(a * b); if (p) memset(p, 0, a * b); return p; }
void __wrap_free(void *p) {
    if (!p) return;
    uint32_t *h = (uint32_t *)((uint8_t *)p - HDR);
    if (h[1] == TAG_FW) { S->mon_live = S->mon_live > h[0] ? S->mon_live - h[0] : 0; S->mon_frees++; }
    __real_free(h);
}
void *__wrap_realloc(void *p, size_t n) {
    if (!p) return __wrap_malloc(n);
    uint32_t old = *(uint32_t *)((uint8_t *)p - HDR);
    void *q = __wrap_malloc(n);
    if (q) { memcpy(q, p, old < n ? old : n); __wrap_free(p); }
    return q;
}

void sim_mon_begin(const char *id) {
    (void)id; S->mon_live = S->mon_peak = S->mon_allocs = S->mon_frees = 0;
    S->mon_max_stall_ms = 0; S->mon_last_main_ms = 0;
    S->mon_resets0 = S->resets; S->mon_faults0 = S->hardfaults;
}
void sim_mon_end(const char *id) {
    (void)id;
    printf("  monitor     heap_peak=%u heap_live=%u allocs=%u frees=%u max_stall_ms=%u resets=%d hardfaults=%d\n",
           S->mon_peak, S->mon_live, S->mon_allocs, S->mon_frees, S->mon_max_stall_ms, S->resets - S->mon_resets0, S->hardfaults - S->mon_faults0);
}
