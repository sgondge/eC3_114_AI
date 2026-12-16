/* ================================================================ T2: storage */
static void cook_one_session(int seconds) {
    sim_post(fw_set_power, 5); sim_run_ms((uint32_t)seconds * 1000); sim_post(fw_set_power, 0); sim_run_ms(1500);
}
/* number of distinct session start times among delivered "Cook" payloads, plus sessions inside CookAgg */
static int delivered_sessions(int *agg_sessions) {
    static long seen[4000]; int n = 0, agg = 0;
    for (unsigned i = 0; i < S->npub; i++) {
        const char *p = S->pubs[i].payload; const char *c;
        if (!S->pubs[i].delivered) continue;
        if ((c = strstr(p, "\"CookAgg\":{\"count\":")) != NULL) {
            int dup = 0; for (unsigned j = 0; j < i; j++) if (S->pubs[j].delivered && !strcmp(S->pubs[j].payload + 60, p + 60)) dup = 1;
            if (!dup) agg += atoi(c + 19);
            continue;
        }
        while ((p = strstr(p, "\"onT\":")) != NULL) {
            long on = atol(p + 6); int dup = 0;
            for (int k = 0; k < n; k++) if (seen[k] == on) { dup = 1; break; }
            if (!dup && n < 4000) seen[n++] = on;
            p++;
        }
    }
    if (agg_sessions) *agg_sessions = agg;
    return n;
}

static void t_option_page_overlap(void) {
    begin("R-06", "Session store and the option-byte page (0x1FC00)");
    new_device();
    sim_post(fw_add_sessions, 2000);
    for (int i = 0; i < 2000 && fw_session_count() < fw_store_capacity(); i++) sim_run_ms(50);
    int max = fw_session_count(); uint32_t end = 0x19000u + (uint32_t)max * 20u;
    FIXEDF(end <= 0x1FC00u, "full store ends before the option-byte page", DETAIL("%d sessions, store ends at 0x%05X", max, end));
    sim_post(fw_erase_all, 0); sim_run_ms(500);
    uint32_t w = sim_flash_word(0x1FC04);
    FIXEDF(w == 0xFFFFFFFFu, "nothing left behind in the option-byte page after a full erase", DETAIL("word at 0x1FC04 = 0x%08X", w));
    S->salt = 123457;                                                 /* different data the second time */
    sim_post(fw_add_sessions, 2000);
    for (int i = 0; i < 2000 && fw_session_count() < fw_store_capacity(); i++) sim_run_ms(50);
    FIXEDF(S->nor_violations == 0, "refilling the store never programs a slot that was not erased", DETAIL("%u writes onto non-erased flash (corrupt records)", S->nor_violations));
}

static void t_store_full(void) {
    int agg = 0;
    begin("R-07", "Store full: two more cooking sessions, then upload everything");
    new_device(); S->m_connect_ok = 0;
    sim_post(fw_add_sessions, 2000);
    for (int i = 0; i < 2000 && fw_session_count() < fw_store_capacity(); i++) sim_run_ms(50);
    int max = fw_session_count();
    stove_on(); sim_run_ms(3000);
    cook_one_session(20); cook_one_session(30);
    FIXEDF(S->hardfaults == 0, "no hardfault when a session ends with the store full", DETAIL("%d hardfault(s): %s", S->hardfaults, S->fault_reason));
    long on = 0, off = 0; int pwr = 0; float e = 0, g = 0;
    int pan = fw_record(max, &on, &off, &pwr, &e, &g);
    int praw = fw_record(max - 1, NULL, NULL, NULL, NULL, NULL);
    /* D-16: the aggregate starts with the first session that does not fit; every raw record stays */
    FIXEDF(pan == 'A' && off == 2 && (praw == 'L' || praw == 'R'), "newest record is an aggregate of the 2 sessions that did not fit, nothing overwritten",
           DETAIL("newest pan '%c', count field %ld, total secs %ld; newest raw pan '%c'", pan, off, on, praw));
    CHECKF(fw_session_count() == max + 1, "count = full raw store + the aggregate", DETAIL("%d", fw_session_count()));
    sim_post(fw_press_onoff, 0); sim_run_ms(3000);
    S->m_connect_ok = 1; S->npub = 0;
    on_and_connect();
    for (int i = 0; i < 400 && fw_session_count() > 0; i++) { keep_on_idle(); sim_run_ms(30000); }   /* 1.1.4: uploads only while on */
    int uniq = delivered_sessions(&agg);
    const sim_pub_t *first = NULL; for (unsigned i = 0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "Cook")) { first = &S->pubs[i]; break; }
    FIXEDF(first && strstr(first->payload, "\"CookAgg\":{\"count\":2"), "first upload is the aggregate in essential format", first ? first->payload : "none");
    FIXEDF(fw_session_count() == 0 && uniq + agg == max + 2, "every session accounted for at the broker", DETAIL("%d single + %d in aggregate = %d of %d cooked", uniq, agg, uniq + agg, max + 2));
    CHECKF(S->nor_violations == 0, "no write onto non-erased flash", DETAIL("%u", S->nor_violations));
}

static void t_lifo(void) {
    begin("T2-01", "Upload order: newest session first");
    new_device(); on_and_connect(); sim_run_ms(5000);
    add_sessions(6); keep_cooking(); sim_run_ms(60000);
    const sim_pub_t *first = NULL; for (unsigned i = 0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "\"Cook\":")) { first = &S->pubs[i]; break; }
    long on = first ? atol(strstr(first->payload, "\"onT\":") + 6) : 0;
    FIXEDF(on == 1796500000L + 5 * 600L, "first message starts with the newest session", DETAIL("first onT %ld, newest is %ld", on, 1796500000L + 5 * 600L));
    CHECKF(delivered_sessions(NULL) == 6 && fw_session_count() == 0, "all 6 delivered, store empty", "");
    if (!IS_BASE && first) CHECKF(cook_mid_matches(first->payload, S->m_iccid), "mid matches reference in newest-first order", "");
}

static void t_erase_after_ack_only(void) {
    begin("T2-02", "Second chunk gets no PUBACK: only the acknowledged chunk is erased");
    new_device(); on_and_connect(); sim_run_ms(5000);
    add_sessions(6);
    S->m_pub_mode_count = 1; S->m_pub_mode_after = PUB_LOST_ACK;
    keep_cooking(); sim_run_ms(30000);
    CHECKF(fw_session_count() == 4, "4 of 6 sessions still stored", DETAIL("%d", fw_session_count()));
    S->m_pub_mode = PUB_ACK; sim_run_ms(12 * 60000);
    keep_cooking(); sim_run_ms(60000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 6, "after the network recovers everything is delivered", DETAIL("stored %d, delivered %d", fw_session_count(), delivered_sessions(NULL)));
}

static void t_session_during_ack_wait(void) {
    begin("T2-NEW", "A session is stored while a chunk waits for its PUBACK");
    new_device(); S->ack_delay_ms = 6000; on_and_connect(); sim_run_ms(15000);
    add_sessions(2); keep_cooking();
    for (int i = 0; i < 400 && count_cook() < 1; i++) sim_run_ms(50);
    add_sessions(1);
    sim_run_ms(60000);
    CHECKF(delivered_sessions(NULL) == 3 && fw_session_count() == 0, "all 3 sessions delivered once, none deleted unsent", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
}

static void t_power_cut(void) {
    int cuts[48]; for (int i = 0; i < 48; i++) cuts[i] = i;
    int worst = 0, faults = 0, stuck = 0, ncut = 0;
    begin("T2-03", "Power cut at each of the first 48 flash operations after a PUBACK (6 sessions stored)");
    for (unsigned k = 0; k < sizeof cuts / sizeof cuts[0]; k++) {
        new_device(); on_and_connect(); sim_run_ms(5000);
        add_sessions(6); keep_cooking();
        for (int i = 0; i < 400 && count_cook() < 1; i++) sim_run_ms(20);
        S->flash_ops_until_powercut = cuts[k];
        sim_run_ms(10000);
        S->flash_ops_until_powercut = -1;
        keep_cooking(); sim_run_ms(90000);
        int lost = 6 - delivered_sessions(NULL) - 0;
        if (fw_session_count() >= 2) stuck++;          /* 1.1.4: a lone block (< ncb) waits for the next one by design */
        if (lost > worst) worst = lost;
        faults += S->hardfaults;
        ncut += S->power_cuts;
        if (lost > 0 || IS_BASE || fw_session_count() != 0) printf("  %-11s cut after %2d flash operations: delivered %d of 6, left in flash %d\n", "", cuts[k], delivered_sessions(NULL), fw_session_count());
    }
    printf("  %-11s %d runs, power actually cut in %d of them\n", "", (int)(sizeof cuts / sizeof cuts[0]), ncut);
    CHECKF(faults == 0 && stuck == 0, "device always recovers: no hardfault, store drains down to < ncb blocks", DETAIL("hardfaults %d, runs with sessions stuck %d", faults, stuck));
    FIXEDF(worst == 0, "no session lost in any run", DETAIL("worst case %d of 6 sessions lost", worst));
}

static void t_counter_recovery(void) {
    begin("T2-CNT", "Session counter word erased by a power cut (reads 0xFFFFFFFF) with sessions stored");
    new_device(); add_sessions(5); sim_run_ms(500);
    memset((void *)0x18C00u, 0xFF, 1024);                              /* counter page left erased */
    sim_power_cycle(); sim_run_ms(2000);
    FIXEDF(fw_session_count() == 5, "count rebuilt from the store at boot", DETAIL("count after reboot %d (5 sessions are in flash)", fw_session_count()));
}

static void t_essential_mode(void) {
    int agg = 0;
    begin("T2-ESS", "Essential mode: aggregate sent while on and connected, sessions stored during the ACK wait are kept");
    new_device(); S->ack_delay_ms = 6000; on_and_connect(); sim_run_ms(15000);
    sim_post(fw_set_payload_mode, 1);
    add_sessions(4);
    for (int i = 0; i < 400 && sim_count_pubs("CookAgg", 1) < 1; i++) sim_run_ms(50);
    add_sessions(1);
    sim_run_ms(30000);
    delivered_sessions(&agg);
    CHECKF(agg >= 4, "aggregate of 4 delivered while the stove is on", DETAIL("%d sessions in aggregates", agg));
    FIXEDF(agg == 5 || fw_session_count() == 1, "the session stored during the wait is not erased unsent", DETAIL("in aggregates %d, still stored %d", agg, fw_session_count()));
}

static void t_essential_17(void) {
    const sim_pub_t *p;
    int before;
    begin("T2-ESS17", "Essential mode: 17 stored sessions give CookAgg count 17; nothing sent at power-off");
    new_device(); on_and_connect(); sim_run_ms(15000);
    sim_post(fw_press_onoff, 0); sim_run_ms(5000);                    /* stove off, still essential=0 */
    sim_post(fw_set_payload_mode, 1);
    add_sessions(17); sim_run_ms(500);
    before = sim_count_pubs("CookAgg", 0);
    sim_post(fw_press_onoff, 0); sim_run_ms(500);                     /* on again (Idle) */
    sim_post(fw_press_onoff, 0); sim_run_ms(20000);                   /* and off: must not publish */
    FIXEDF(sim_count_pubs("CookAgg", 0) == before, "no aggregate published at power-off", DETAIL("%d aggregate(s) at power-off", sim_count_pubs("CookAgg", 0) - before));
    on_and_connect();
    for (int i = 0; i < 1200 && sim_count_pubs("CookAgg", 1) < 1; i++) sim_run_ms(50);
    p = sim_last_pub("CookAgg");
    FIXEDF(p && strstr(p->payload, "\"count\":17,"), "aggregate counts all 17 stored sessions", p ? p->payload : "none");
    sim_run_ms(15000);
    FIXEDF(fw_session_count() == 0, "store erased after the ack", DETAIL("still stored %d", fw_session_count()));
}
