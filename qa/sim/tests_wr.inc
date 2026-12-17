/* WR: store-full aggregate and flash wear (D-16, spec docs/eCook3_1.1.4_store_full_and_flash_wear_spec.md).
 * Store pages are 0x19000..0x1F800 (page index 100..126), the aggregate journal is page 0x18C00 (index 99). */
void fw_wr_cycle(int n);
void fw_wr_cook(int n);
void fw_wr_delete_newest(int n);
void fw_wr_delete_oldest(int n);

#define WR_PG_FIRST 100
#define WR_PG_LAST  126
#define WR_PG_AGJ   99

static uint32_t wr_store_erases_max(const uint32_t *base, int *page) {
    uint32_t mx = 0;
    for (int pg = WR_PG_FIRST; pg <= WR_PG_LAST; pg++) {
        uint32_t d = S->page_erases[pg] - (base ? base[pg] : 0u);
        if (d > mx) { mx = d; if (page) *page = pg; }
    }
    return mx;
}
static uint32_t wr_store_erases_sum(const uint32_t *base) {
    uint32_t s = 0;
    for (int pg = WR_PG_FIRST; pg <= WR_PG_LAST; pg++) s += S->page_erases[pg] - (base ? base[pg] : 0u);
    return s;
}
/* every stored raw record has a larger onT than the one before it (oldest = index 0); returns count checked */
static int wr_order_ok(int *bad_at) {
    long prev = 0; int n = fw_session_count();
    for (int i = 0; i < n; i++) {
        long on; int pan = fw_record(i, &on, NULL, NULL, NULL, NULL);
        if (pan == 'A') continue;
        if (!(pan == 'L' || pan == 'R') || on <= prev) { if (bad_at) *bad_at = i; return 0; }
        prev = on;
    }
    return 1;
}
static void wr_reboot(void) { sim_power_cycle(); sim_run_ms(2000); }
static void wr_offline_device(void) { new_device(); S->m_connect_ok = 0; }
static void wr_fill(void) {
    sim_post(fw_add_sessions, 2000);
    for (int i = 0; i < 200 && fw_session_count() < fw_store_capacity(); i++) sim_run_ms(50);
}
/* 1.1.3.1 record packing (word 0 = pan + onT low 24 bits, written by the test straight into flash) */
static void wr_put_slot(uint32_t slot, char pan, uint32_t on, uint32_t off, uint16_t pwr) {
    volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)(0x19000u + slot * 20u);
    float ag = 4.0f, vg = 230.0f; uint32_t a, v; memcpy(&a, &ag, 4); memcpy(&v, &vg, 4);
    w[0] = (uint32_t)(uint8_t)pan | ((on & 0xFFFFFFu) << 8);
    w[1] = ((on >> 24) & 0xFFu) | ((off & 0xFFFFFFu) << 8);
    w[2] = ((off >> 24) & 0xFFu) | ((uint32_t)pwr << 8);
    w[3] = a; w[4] = v;
}

static void wr_01(void) {
    uint32_t base[128]; int pg = 0;
    begin("WR-01", "20,000 sessions, each uploaded at once: erases spread over the store");
    wr_offline_device(); memcpy(base, S->page_erases, sizeof base);
    for (int k = 0; k < 20; k++) { sim_post(fw_wr_cycle, 1000); }
    uint32_t mx = wr_store_erases_max(base, &pg), agj = S->page_erases[WR_PG_AGJ] - base[WR_PG_AGJ];
    CHECKF(mx <= 20000u / 1300u + 2u, "no store page erased more than once per lap",
           DETAIL("most-erased page 0x%05X: %u erases (all store pages %u), journal page %u", pg * 1024, mx, wr_store_erases_sum(base), agj));
    printf("  %-11s 10 years at 20 sessions/day (73,060) -> about %u erases on the worst store page, %u on the journal page\n", "info",
           (unsigned)(mx * 73060u / 20000u + 1u), (unsigned)(agj * 73060u / 20000u + 1u));
    CHECKF(agj <= 20000u / 1300u, "journal page erased about once per two laps", DETAIL("%u", agj));
    CHECKF(fw_session_count() == 0 && S->nor_violations_store == 0 && S->hardfaults == 0, "store empty, no write onto non-erased flash, no fault",
           DETAIL("stored %d, nor %u, hf %d", fw_session_count(), S->nor_violations_store, S->hardfaults));
    /* same with a reboot after every 10 sessions: the head is found again, page 0 is not hammered */
    memcpy(base, S->page_erases, sizeof base);
    for (int k = 0; k < 150; k++) { sim_post(fw_wr_cycle, 10); wr_reboot(); }
    mx = wr_store_erases_max(base, &pg);
    CHECKF(mx <= 1500u / 1300u + 2u, "150 reboots in 1,500 sessions: still at most one erase per page per lap",
           DETAIL("most-erased page 0x%05X: %u", pg * 1024, mx));
}

static void wr_02(void) {
    uint32_t base[128]; long agg = 0;
    begin("WR-02", "Never connects: full store, then 5,000 more sessions fold into the aggregate");
    wr_offline_device(); wr_fill();
    int raw = fw_session_count();
    CHECKF(raw == fw_store_capacity() && fw_store_full(), "store full of raw records", DETAIL("%d", raw));
    memcpy(base, S->page_erases, sizeof base);
    for (int k = 0; k < 5; k++) sim_post(fw_wr_cook, 1000);
    uint32_t se = wr_store_erases_sum(base), agj = S->page_erases[WR_PG_AGJ] - base[WR_PG_AGJ];
    int has = fw_has_agg(&agg);
    CHECKF(se == 0, "no store page erased while full", DETAIL("%u store-page erases", se));
    CHECKF(agj <= 5000u / 51u + 1u, "journal page erased once per 51 folds", DETAIL("%u erases (10 years at 20/day, never connecting: about %u)", agj, (unsigned)(agj * 73060u / 5000u + 1u)));
    CHECKF(has && agg == 5000 && fw_session_count() == raw + 1, "aggregate counts all 5,000; every raw record kept",
           DETAIL("agg %ld, stored %d (raw %d)", has ? agg : -1L, fw_session_count(), raw));
    int bad = -1; CHECKF(wr_order_ok(&bad), "raw records still in order", DETAIL("first bad index %d", bad));
    wr_reboot();
    has = fw_has_agg(&agg);
    CHECKF(has && agg == 5000 && fw_session_count() == raw + 1, "aggregate and store the same after a reboot", DETAIL("agg %ld, stored %d", has ? agg : -1L, fw_session_count()));
}

static void wr_03(void) {
    begin("WR-03", "Full store with 19 folded sessions: CookAgg alone first, then Cook chunks newest first");
    wr_offline_device(); wr_fill();
    int raw = fw_session_count();
    long newest_on = 0; fw_record(raw - 1, &newest_on, NULL, NULL, NULL, NULL);
    sim_post(fw_wr_cook, 19);
    S->m_connect_ok = 1; S->npub = 0;
    on_and_connect();
    for (int i = 0; i < 600 && count_cook() < 3; i++) { keep_on_idle(); sim_run_ms(500); }
    const sim_pub_t *c[3] = {0}; int k = 0;
    for (unsigned i = 0; i < S->npub && k < 3; i++) if (strstr(S->pubs[i].payload, "\"Cook")) c[k++] = &S->pubs[i];
    CHECKF(k == 3, "three cooking payloads published", DETAIL("%d", k));
    CHECKF(c[0] && strstr(c[0]->payload, "\"CookAgg\":{\"count\":19,") && !strstr(c[0]->payload, "\"Cook\":["),
           "first: the aggregate alone, count 19", c[0] ? c[0]->payload : "none");
    char want[40]; snprintf(want, sizeof want, "\"onT\":%ld,", newest_on);
    const char *p1 = c[1] ? strstr(c[1]->payload, "\"Cook\":[") : NULL;
    CHECKF(p1 && strstr(p1, want) && strstr(p1, want) == strstr(p1, "\"onT\":"), "second: Cook chunk starting with the newest raw record",
           c[1] ? c[1]->payload : "none");
    long a = 0, b = 0; const char *q = c[2] ? strstr(c[2]->payload, "\"onT\":") : NULL;
    if (p1) a = atol(strstr(p1, "\"onT\":") + 6); if (q) b = atol(q + 6);
    CHECKF(q && b < a, "third: older records", DETAIL("first onT %ld then %ld", a, b));
    CHECKF(!fw_has_agg(NULL) && fw_session_count() <= raw, "aggregate gone from the journal after its PUBACK", DETAIL("stored %d", fw_session_count()));
}

static void wr_05(void) {
    int lost = 0, extra = 0, disorder = 0, cuts = 0, faults = 0, nor = 0;
    begin("WR-05", "Power cut at each flash operation of an erase-ahead (store wraps onto page 0x19000)");
    for (int k = 0; k < 16; k++) {
        wr_offline_device(); wr_fill();
        sim_post(fw_wr_delete_newest, 2000);                 /* everything uploaded: all DEAD, head at the reserve slot */
        uint32_t app0 = S->n_appended, nor0 = S->nor_violations_store;
        S->flash_ops_until_powercut = k;
        sim_post(fw_wr_cook, 3);
        S->flash_ops_until_powercut = -1;
        if (S->power_cuts) cuts++;
        sim_run_ms(2000);
        int done = (int)(S->n_appended - app0), have = fw_session_count(), bad = -1;
        if (have < done) lost += done - have;
        if (have > done) extra += have - done;
        if (!wr_order_ok(&bad)) disorder++;
        sim_post(fw_wr_cook, 60);                            /* carry on over the next page boundary */
        if (fw_session_count() != have + 60 || !wr_order_ok(&bad)) disorder++;
        faults += S->hardfaults; nor += (int)(S->nor_violations_store - nor0);
        if (done != have) printf("  %-11s cut %2d: %d written, %d stored\n", "", k, done, have);
    }
    printf("  %-11s 16 runs, power cut in %d\n", "", cuts);
    CHECKF(lost == 0 && extra == 0, "no record lost or duplicated", DETAIL("lost %d, extra %d", lost, extra));
    CHECKF(disorder == 0 && faults == 0 && nor == 0, "order kept, writing goes on, no write onto non-erased flash",
           DETAIL("disorder %d, faults %d, nor %d", disorder, faults, nor));
}

static void wr_06(void) {
    int bad = 0, cuts = 0, lostagg = 0, rawchg = 0;
    begin("WR-06", "Power cut at each flash operation of a journal append and of a journal compaction");
    for (int k = 0; k < 24; k++) {
        wr_offline_device(); wr_fill();
        int raw = fw_session_count();
        sim_post(fw_wr_cook, 49);                            /* 'A' entries 0..48 */
        S->flash_ops_until_powercut = k;
        sim_post(fw_wr_cook, 3);                             /* entries 49, 50, then a compaction */
        S->flash_ops_until_powercut = -1;
        if (S->power_cuts) cuts++;
        sim_run_ms(2000);
        long agg = 0; int has = fw_has_agg(&agg);
        if (!has) lostagg++;
        else if (agg < 49 || agg > 52) bad++;
        if (fw_session_count() - has != raw) rawchg++;
        if (!has || agg != 52) printf("  %-11s cut %2d: aggregate %s%ld\n", "", k, has ? "" : "lost, was ", has ? agg : 49L);
    }
    printf("  %-11s 24 runs, power cut in %d; aggregate lost in %d (cut inside the compaction window, accepted in spec 4.4)\n", "", cuts, lostagg);
    CHECKF(bad == 0, "aggregate is the old or the new value, never a corrupt one", DETAIL("%d", bad));
    CHECKF(rawchg == 0, "raw records untouched in every run", DETAIL("%d", rawchg));
    CHECKF(lostagg <= 7, "loss limited to the compaction window", DETAIL("%d runs", lostagg));
}

static void wr_07(void) {
    begin("WR-07", "Stores written by 1.1.3.1: half full; full with no FREE slot; counter word reading as 'A'");
    wr_offline_device();
    for (uint32_t s = 0; s < 500; s++) wr_put_slot(s, (s & 1) ? 'R' : 'L', 1796000000u + s * 600u, 1796000000u + s * 600u + 300u, 5);
    *(volatile uint32_t *)0x18C00u = 500u;
    wr_reboot();
    int bad = -1;
    CHECKF(fw_session_count() == 500 && wr_order_ok(&bad) && !fw_has_agg(NULL), "half full: 500 records in order, no aggregate",
           DETAIL("stored %d, bad %d", fw_session_count(), bad));
    CHECKF(sim_flash_word(0x18C00u) == 0x314A4741u, "journal initialised over the counter word", DETAIL("0x%08X", sim_flash_word(0x18C00u)));
    sim_post(fw_wr_cook, 10);
    CHECKF(fw_session_count() == 510 && wr_order_ok(&bad), "new records go after them", DETAIL("%d", fw_session_count()));

    wr_offline_device();
    memset((void *)0x18C00u, 0xFF, 1024); memset((void *)0x19000u, 0xFF, 0x1FC00u - 0x19000u);
    for (uint32_t s = 0; s < 1382; s++) wr_put_slot(s, (s & 1) ? 'R' : 'L', 1796000000u + s * 600u, 1796000000u + s * 600u + 300u, 5);
    *(volatile uint32_t *)0x18C00u = 65u;                     /* low byte 'A' */
    wr_reboot();
    CHECKF(fw_session_count() == 1382 && wr_order_ok(&bad) && !fw_has_agg(NULL), "full (1,382, no FREE slot): all in order, counter word not taken for an aggregate",
           DETAIL("stored %d, bad %d, agg %d", fw_session_count(), bad, fw_has_agg(NULL)));
    sim_post(fw_wr_cook, 3);
    long agg = 0; int hasagg = fw_has_agg(&agg);
    CHECKF(hasagg && agg == 3 && fw_session_count() == 1383, "next sessions fold into the aggregate", DETAIL("agg %ld, stored %d", agg, fw_session_count()));
    sim_post(fw_wr_delete_newest, 1);                         /* aggregate uploaded */
    sim_post(fw_wr_delete_newest, 200);                       /* newest 200 uploaded (LIFO): about 3 whole pages DEAD */
    uint32_t nor0 = S->nor_violations_store;
    sim_post(fw_wr_cook, 60);
    hasagg = fw_has_agg(NULL);
    CHECKF(!hasagg && fw_session_count() == 1382 - 200 + 60 && wr_order_ok(&bad) && S->nor_violations_store == nor0,
           "without a reboot the drained pages are reused for new raw records", DETAIL("stored %d, agg %d, bad %d", fw_session_count(), hasagg, bad));
}

static void wr_10(void) {
    uint32_t base[128];
    begin("WR-10", "100 reboots with an empty store, 100 with records stored");
    wr_offline_device(); memcpy(base, S->page_erases, sizeof base);
    for (int k = 0; k < 100; k++) wr_reboot();
    uint32_t e = wr_store_erases_sum(base) + S->page_erases[WR_PG_AGJ] - base[WR_PG_AGJ];
    CHECKF(e == 0, "no erase of store or journal pages", DETAIL("%u", e));
    sim_post(fw_wr_cook, 30); memcpy(base, S->page_erases, sizeof base);
    for (int k = 0; k < 100; k++) wr_reboot();
    e = wr_store_erases_sum(base) + S->page_erases[WR_PG_AGJ] - base[WR_PG_AGJ];
    int bad = -1;
    CHECKF(e == 0 && fw_session_count() == 30 && wr_order_ok(&bad), "records kept, still no erase", DETAIL("erases %u, stored %d", e, fw_session_count()));
}

static void wr_11(void) {
    begin("WR-11", "Factory erase with a full store and an aggregate");
    wr_offline_device(); wr_fill(); sim_post(fw_wr_cook, 5);
    sim_post(fw_erase_all, 0); sim_run_ms(500);
    int blank = 1; for (uint32_t a = 0x19000u; a < 0x1FC00u; a += 4) if (sim_flash_word(a) != 0xFFFFFFFFu) { blank = 0; break; }
    for (uint32_t a = 0x18C04u; a < 0x19000u; a += 4) if (sim_flash_word(a) != 0xFFFFFFFFu) { blank = 0; break; }
    CHECKF(blank && sim_flash_word(0x18C00u) == 0x314A4741u && fw_session_count() == 0 && !fw_has_agg(NULL) && fw_ring_head() == 0,
           "store and journal blank, magic written, head 0", DETAIL("blank %d, stored %d, head %d", blank, fw_session_count(), fw_ring_head()));
    wr_reboot();
    CHECKF(fw_session_count() == 0 && !fw_has_agg(NULL), "still empty after a reboot", DETAIL("%d", fw_session_count()));
}

static void wr_12(void) {
    int bad = -1;
    begin("WR-12", "Ring wraps: partial drains, new records across the end of the store, reboot");
    wr_offline_device();
    sim_post(fw_wr_cook, 1000);
    sim_post(fw_wr_delete_oldest, 900);                       /* essential-style: oldest go first */
    sim_post(fw_wr_cook, 800);                                /* runs past slot 1381 onto page 0x19000 */
    int h = fw_ring_head();
    CHECKF(fw_session_count() == 900 && wr_order_ok(&bad) && h < 1000, "900 records in order across the wrap", DETAIL("stored %d, head %d, bad %d", fw_session_count(), h, bad));
    wr_reboot();
    CHECKF(fw_session_count() == 900 && wr_order_ok(&bad) && fw_ring_head() == h, "same order and head after a reboot", DETAIL("head %d -> %d, bad %d", h, fw_ring_head(), bad));
    sim_post(fw_wr_delete_newest, 300);                       /* LIFO: newest 300 uploaded */
    sim_post(fw_wr_cook, 400);
    CHECKF(fw_session_count() == 1000 && wr_order_ok(&bad), "after a LIFO drain new records still sort newest last", DETAIL("stored %d, bad %d", fw_session_count(), bad));
    sim_post(fw_wr_delete_oldest, 2000);
    sim_post(fw_wr_cook, fw_store_capacity());
    CHECKF(fw_session_count() >= fw_store_capacity() - 52, "capacity back after a full drain", DETAIL("stored %d of %d", fw_session_count(), fw_store_capacity()));
    CHECKF(S->nor_violations_store == 0 && S->hardfaults == 0, "no write onto non-erased flash, no fault", DETAIL("%u %d", S->nor_violations_store, S->hardfaults));
}

static void wr_13(void) {
    int bad = -1; long agg = 0;
    begin("WR-13", "Full store, newest 278 uploaded (LIFO), no reboot: the freed slots take new raw records");
    wr_offline_device(); sim_post(fw_wr_cook, fw_store_capacity());   /* rising onT throughout */
    sim_post(fw_wr_delete_newest, 278);
    CHECKF(fw_session_count() == fw_store_capacity() - 278, "1,103 left after the LIFO drain", DETAIL("%d", fw_session_count()));
    uint32_t nor0 = S->nor_violations_store;
    sim_post(fw_wr_cook, 278);
    int has = fw_has_agg(&agg);
    int raw = fw_session_count() - has;
    /* only the DEAD slots that share a page with the newest remaining record cannot be reused yet (< 52) */
    CHECKF(raw >= fw_store_capacity() - 52 && raw - 1103 + (has ? agg : 0L) == 278 && wr_order_ok(&bad) && S->nor_violations_store == nor0,
           "freed slots reused for raw records without a reboot; nothing lost, order kept",
           DETAIL("raw %d (+%d new), aggregate %ld, bad %d, nor %u", raw, raw - 1103, has ? agg : 0L, bad, S->nor_violations_store - nor0));
}
