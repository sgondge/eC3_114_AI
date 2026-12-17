/* ================================================================ T3: OTA hand-over guards */
static uint8_t *make_hex(uint32_t *len, int complete) {
    /* a syntactically valid Intel HEX image for the application area, about 70 KB of text */
    char *b = malloc(120000); uint32_t n = 0; uint32_t addr = 0x3000;
    n += (uint32_t)sprintf(b + n, ":020000040000FA\r\n");
    for (int i = 0; i < 1500; i++, addr += 16) {
        uint8_t sum = 16 + (uint8_t)(addr >> 8) + (uint8_t)addr;
        n += (uint32_t)sprintf(b + n, ":10%04X00", addr & 0xFFFF);
        for (int k = 0; k < 16; k++) { uint8_t v = (uint8_t)(i + k); n += (uint32_t)sprintf(b + n, "%02X", v); sum += v; }
        n += (uint32_t)sprintf(b + n, "%02X\r\n", (uint8_t)(0x100 - sum));
    }
    if (complete) n += (uint32_t)sprintf(b + n, ":00000001FF\r\n"); else n = n * 6 / 10;
    *len = n; return (uint8_t *)b;
}
#ifdef VARIANT_BASELINE
static void fw_debug(int on) { (void)on; }
static void fw_add_mono(int s) { (void)s; }
#else
void fw_debug(int on);
void fw_add_mono(int s);
#endif
static int iap_entered(void) { return S->iap_entries > 0; }

static void ota_run(int complete, int sessions) {
    uint32_t len; uint8_t *hex = make_hex(&len, complete);
    new_device(); on_and_connect(); sim_run_ms(8000);
    modem_serve_file("fw.hex", hex, len); free(hex);
    if (sessions) add_sessions(sessions);
    modem_inject_downlink("{\"ty\":\"fw\",\"cid\":31,\"data\":\"https://ota.example/fw.hex\",\"xapi\":0}");
    sim_run_ms(4000);
    if (getenv("SIM_DUMP")) sim_post(fw_debug, 1);
    sim_post(fw_press_onoff, 0);
    sim_run_until(iap_entered, 180000);
    if (getenv("SIM_DUMP")) printf("%s\n", S->log + (S->log_len > 5000 ? S->log_len - 5000 : 0));
}

static void t_ota_complete(void) {
    begin("T3-01", "Firmware update with a complete image file");
    ota_run(1, 0);
    CHECKF(sim_last_pub("\"cid\":31") != NULL, "fw command acknowledged on resp/<serial>", "");
    CHECKF(S->iap_entries == 1 && S->iap_file_complete, "application hands over to the bootloader with a complete file", DETAIL("bootloader entries %d", S->iap_entries));
}

static void t_ota_truncated(void) {
    begin("R-08", "Firmware download is cut short (file on the modem has no end-of-file record)");
    ota_run(0, 0);
    FIXEDF(S->iap_entries == 0 && !S->bricked, "application refuses the file and keeps running",
           DETAIL("bootloader entered %d time(s)%s", S->iap_entries, S->bricked ? ": it erased the application and can never finish (unit shows ---- until a good file arrives)" : ""));
    if (!IS_BASE) { sim_run_ms(5000); stove_on(); CHECKF(sim_run_until(connected, 120000), "stove still works and reconnects after the refused update", ""); }
}

static void t_ota_with_sessions(void) {
    begin("R-09", "Firmware update requested while 6 cooking sessions are still stored");
    ota_run(1, 6);
    if (IS_BASE) {
        int lost = (S->iap_entries > 0) ? S->iap_entry_sessions : 0;
        FIXEDF(lost == 0, "the bootloader never starts with sessions in flash (it would erase them)",
               DETAIL("bootloader entered %d time(s), %d session(s) in flash at entry, %d delivered, %d stored",
                      S->iap_entries, lost, delivered_sessions(NULL), fw_session_count()));
        CHECKF(delivered_sessions(NULL) + fw_session_count() + lost == 6, "every session delivered or still stored", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
        return;
    }
    /* 1.1.4 (OTA backup, approved 2026-12-11): the update no longer waits for the store to empty. The blocks are
     * backed up to the modem, the bootloader erases them, the new application restores them and uploads them. */
    int at_entry = S->iap_entry_sessions, before = delivered_sessions(NULL);
    CHECKF(S->iap_entries == 1 && at_entry > 0 && modem_file("eC3_bk.bin") != NULL,
           "update runs with sessions stored, encrypted backup on the modem at reboot",
           DETAIL("bootloader entries %d, sessions in flash at entry %d, delivered before %d", S->iap_entries, at_entry, before));
    sim_run_ms(60000);
    CHECKF(fw_session_count() == at_entry, "restored after the reboot", DETAIL("stored %d of %d", fw_session_count(), at_entry));
    on_and_connect();
    for (int i = 0; i < 12 && fw_session_count() > 0; i++) { keep_on_idle(); sim_run_ms(10000); }
    FIXEDF(delivered_sessions(NULL) == 6 && fw_session_count() == 0, "all 6 sessions delivered, nothing lost",
           DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
}

static void t_ota_sessions_no_network(void) {
    begin("T3-02", "Update requested, sessions stored, but uploads get no PUBACK");
    uint32_t len; uint8_t *hex = make_hex(&len, 1);
    new_device(); on_and_connect(); sim_run_ms(8000);
    modem_serve_file("fw.hex", hex, len); free(hex);
    modem_inject_downlink("{\"ty\":\"fw\",\"cid\":32,\"data\":\"https://ota.example/fw.hex\",\"xapi\":0}");
    sim_run_ms(4000);
    S->m_pub_mode = PUB_LOST_ACK;
    add_sessions(4);
    sim_post(fw_press_onoff, 0);
    sim_run_ms(15 * 60000);
    if (IS_BASE) {
        FIXEDF(S->iap_entries == 0 && fw_session_count() == 4, "update waits, sessions stay in flash", DETAIL("bootloader entries %d, stored %d", S->iap_entries, fw_session_count()));
    } else {
        FIXEDF(S->iap_entries == 1 && S->iap_entry_sessions == 4 && fw_session_count() == 4,
               "update runs (backup on the modem), the 4 unacknowledged sessions are back in flash afterwards",
               DETAIL("bootloader entries %d, at entry %d, stored now %d", S->iap_entries, S->iap_entry_sessions, fw_session_count()));
    }
}

/* ================================================================ T4: behaviour */
static void t_e0_short(void) {
    begin("R-10", "Pot lifted for 3 s while cooking (power board reports E0)");
    new_device(); stove_on(); sim_run_ms(3000);
    sim_post(fw_set_power, 5); sim_run_ms(10000);
    uint32_t buzz0 = S->buzz_count; S->err_shown = -1;
    sim_set_pb_error(0, 0); sim_run_ms(3000); 
    int shown = S->err_shown; 
    sim_set_pb_error(0, 8); sim_run_ms(10000);
    sim_post(fw_set_power, 0); sim_run_ms(2000);
    FIXEDF(shown != 0, "no E0 on the display during a 3 s lift", DETAIL("display error code %d", shown));
    FIXEDF(fw_session_count() == 1, "cooking continues as one session", DETAIL("%d session record(s) for one cook", fw_session_count()));
    (void)buzz0;
}
static void t_e0_long(void) {
    begin("T4-08", "Pot removed for 9 s: E0 is raised after about 5 s; other errors are not delayed");
    new_device(); stove_on(); sim_run_ms(3000);
    sim_post(fw_set_power, 5); sim_run_ms(10000);
    S->err_shown = -1; uint32_t t0 = S->now_ms;
    sim_set_pb_error(0, 0); sim_run_ms(9000);
    uint32_t dt = (S->err_shown == 0) ? (S->err_shown_ms - t0) : 0;
    CHECKF(S->err_shown == 0, "E0 shown", DETAIL("after %u ms", dt));
    FIXEDF(S->err_shown == 0 && dt >= 4500 && dt <= 6500, "shown about 5 s after the pot was removed", DETAIL("%u ms", dt));
    sim_set_pb_error(0, 8); sim_run_ms(3000);
    S->err_shown = -1; t0 = S->now_ms;
    sim_set_pb_error(0, 5); sim_run_ms(2000);
    CHECKF(S->err_shown == 5 && (S->err_shown_ms - t0) < 1000, "error 5 (glass temperature) shown at once", DETAIL("after %u ms", S->err_shown == 5 ? S->err_shown_ms - t0 : 0));
}

/* 1.1.4 (2026-12-15): "once" = exactly one completed upload per day, not tied to meta. The day's connection
 * sends what is stored and closes; sessions closed after it wait for the next day's connection. */
static void t_once_per_day(void) {
    begin("R-11", "Strategy 'once' set while connected: the day's upload is done; later sessions wait for the next day");
    new_device(); on_and_connect(); sim_run_ms(8000);
    sim_post(fw_set_strategy, 2); sim_run_ms(20000);
    uint32_t c1 = S->m_connects;
    FIXEDF(connected(), "nothing stored: the day's upload is done at once; the link stays open while the stove is on (commands)", DETAIL("conn state %d", fw_conn_state()));
    cook_one_session(20); sim_run_ms(40000);
    FIXEDF(connected() && fw_session_count() == 1, "session closed later while still connected: not uploaded (once a day)", DETAIL("conn %d, stored %d", fw_conn_state(), fw_session_count()));
    sim_post(fw_press_onoff, 0); sim_run_ms(20000);
    FIXEDF(!connected() && S->m_connects == c1 && fw_session_count() == 1, "stove OFF closes the link; the session stays stored", DETAIL("conn %d, connects %u -> %u, stored %d", fw_conn_state(), c1, S->m_connects, fw_session_count()));
    stove_on(); sim_run_ms(20000); cook_one_session(20); sim_run_ms(40000); sim_post(fw_press_onoff, 0); sim_run_ms(20000);
    FIXEDF(S->m_connects == c1 && fw_session_count() == 2, "second ON the same day: no connection; data stays stored", DETAIL("connects %u -> %u, stored %d", c1, S->m_connects, fw_session_count()));
    S->m_epoch += 86400; sim_post((void (*)(int))fw_set_epoch, (int)(S->m_epoch + S->now_ms / 1000));
    stove_on(); sim_run_ms(90000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 2 && S->m_connects == c1 + 1, "next UTC day: one connection uploads both", DETAIL("connects %u -> %u, delivered %d, stored %d", c1, S->m_connects, delivered_sessions(NULL), fw_session_count()));
    sim_post(fw_press_onoff, 0); sim_run_ms(5000);
    stove_on(); sim_run_ms(60000);
    FIXEDF(S->m_connects == c1 + 1, "another ON that day: no connection", DETAIL("connects %u", S->m_connects));
}
static void t_once_no_epoch(void) {
    begin("T4-04", "Strategy 'once' without a valid epoch (device time): one upload per 24 h");
    new_device(); S->m_clbs_ok = 0; sim_post(fw_set_strategy, 2);
    add_sessions(3);
    on_and_connect(); sim_run_ms(60000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 3, "first ON: connects and uploads every stored block", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
    sim_post(fw_press_onoff, 0); sim_run_ms(5000);
    uint32_t c1 = S->m_connects;
    S->salt = 200000; add_sessions(2);
    stove_on(); sim_run_ms(60000);
    FIXEDF(S->m_connects == c1 && fw_session_count() == 2, "second ON within 24 h: no connection, blocks stay", DETAIL("connects %u -> %u, stored %d", c1, S->m_connects, fw_session_count()));
    sim_post(fw_press_onoff, 0); sim_run_ms(5000);
    sim_post(fw_add_mono, 23 * 3600);
    stove_on(); sim_run_ms(30000);
    FIXEDF(S->m_connects == c1 && fw_session_count() == 2, "23 h after the upload: still no connection", DETAIL("connects %u -> %u, stored %d", c1, S->m_connects, fw_session_count()));
    sim_post(fw_press_onoff, 0); sim_run_ms(5000);
    sim_post(fw_add_mono, 3600);
    stove_on(); sim_run_ms(90000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 5, "24 h after the upload: connects and uploads the rest", DETAIL("connects %u -> %u, delivered %d, stored %d", c1, S->m_connects, delivered_sessions(NULL), fw_session_count()));
}

static void t_qos_command(void) {
    begin("T4-11", "OTA command 'qos'");
    new_device(); on_and_connect(); sim_run_ms(8000);
    modem_inject_downlink("{\"ty\":\"qos\",\"cid\":41,\"qos\":0}"); sim_run_ms(6000);
    const sim_pub_t *r = sim_last_pub("\"cid\":41");
    FIXEDF(r && strstr(r->payload, "\"ok\":true") && strstr(r->payload, "\"qos\":0"), "accepted, response carries the new value", r ? r->payload : "no response");
    add_sessions(2); keep_cooking(); sim_run_ms(30000);
    const sim_pub_t *c = sim_last_pub("\"Cook\":");
    if (IS_BASE) FIXEDF(c && c->qos == 0, "next cooking publish uses QoS 0", DETAIL("AT+CMQTTPUB=0,%d,60", c ? c->qos : -1));
    else {
        /* 1.1.4 safe upload (2026-12-11): blocks are erased on +CMQTTPUB, which at QoS 0 only means the modem took
         * the message, so cooking publishes never go below QoS 1. Other payloads follow the setting. */
        CHECKF(c && c->qos == 1, "cooking publish stays at QoS 1 (erase needs a real PUBACK)", DETAIL("AT+CMQTTPUB=0,%d,60", c ? c->qos : -1));
        sim_post(fw_force_meta, 0); sim_run_ms(10000);
        const sim_pub_t *m = sim_last_pub("\"stat\":");
        CHECKF(m && m->qos == 0, "meta follows the setting (QoS 0)", DETAIL("AT+CMQTTPUB=0,%d,60", m ? m->qos : -1));
    }
    sim_run_ms(8000);                                                  /* still on and connected */
    modem_inject_downlink("{\"ty\":\"qos\",\"cid\":42,\"qos\":5}"); sim_run_ms(6000);
    r = sim_last_pub("\"cid\":42");
    if (!IS_BASE) CHECKF(r && strstr(r->payload, "\"ok\":false") && strstr(r->payload, "\"qos\":0"), "value 5 rejected, setting unchanged", r ? r->payload : "no response");
    sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(8000);
    modem_inject_downlink("{\"ty\":\"rp\",\"cid\":43}"); sim_run_ms(6000);
    r = sim_last_pub("\"cid\":43");
    FIXEDF(r && strstr(r->payload, "\"qos\":0"), "setting survives a power cycle", r ? r->payload : "no response");
    modem_inject_downlink("{\"ty\":\"rd\",\"cid\":44}"); sim_run_ms(6000);
    modem_inject_downlink("{\"ty\":\"rp\",\"cid\":45}"); sim_run_ms(6000);
    r = sim_last_pub("\"cid\":45");
    FIXEDF(r && strstr(r->payload, "\"qos\":1"), "reset to defaults gives QoS 1", r ? r->payload : "no response");
}

/* ================================================================ T5: PB2 */
static uint32_t time_to_off(int pb2_present) {
    new_device(); S->pb2_present = pb2_present; stove_on(); sim_run_ms(3000);
    sim_post(fw_set_power, 5); sim_run_ms(8000);
    uint32_t t0 = S->now_ms; sim_mains(0);
    sim_run_until(stove_off, 20000);
    return S->now_ms - t0;
}
static void t_pb2(void) {
    begin("T5-01/02", "Mains removed while cooking: time until the stove UI switches off");
    uint32_t legacy = time_to_off(0), with_pb2 = time_to_off(1);
    CHECKF(legacy > 500 && legacy < 5000, "legacy board (PB2 floats high): I2C detection as before", DETAIL("%u ms", legacy));
    FIXEDF(with_pb2 < legacy / 2, "board with 5V detect on PB2: faster", DETAIL("%u ms (legacy %u ms)", with_pb2, legacy));
    CHECKF(fw_session_count() == 1, "session closed and stored on mains loss", DETAIL("%d", fw_session_count()));
}

/* ================================================================ soak */
static uint32_t rng_state;
static uint32_t rnd(uint32_t n) { rng_state = rng_state * 1664525u + 1013904223u; return (rng_state >> 8) % n; }
static int delivered_has(uint32_t on) {
    char key[32]; snprintf(key, sizeof key, "\"onT\":%u,", on);
    for (unsigned i = 0; i < S->npub; i++) if (S->pubs[i].delivered && strstr(S->pubs[i].payload, key)) return 1;
    return 0;
}
static void t_soak(void) {
    int cycles = 250, cuts = 0, mains_cuts = 0;
    begin("T5-05", "Soak: 250 cooking cycles with a bad network, mains cuts and power cuts at random points");
    new_device(); rng_state = 20261206u;
    S->pubs = realloc(S->pubs, 0), S->pubs = calloc(SIM_MAX_PUB, sizeof(sim_pub_t));
    for (int c = 0; c < cycles; c++) {
        uint32_t r = rnd(100);
        S->m_pub_mode = (r < 60) ? PUB_ACK : (r < 75) ? PUB_LOST_ACK : (r < 88) ? PUB_FAIL_URC : PUB_SILENT_DROP;
        S->ack_delay_ms = 200 + rnd(9000); S->fail_delay_ms = 2000 + rnd(58000); S->pub_ok_delay_ms = (rnd(4) == 0) ? 80 : 0;
        S->m_connect_ok = (rnd(8) != 0);
        if (stove_off()) stove_on();
        /* 1.1.4: uploads and erases happen while the stove is on, so power cuts are armed here (before 1.1.4 they
         * were armed at stove OFF, which no longer touches flash and so never fired) */
        if (!IS_BASE && rnd(6) == 0) { S->flash_ops_until_powercut = (long)rnd(40); cuts++; }
        sim_run_ms(2000 + rnd(40000));
        int n = 1 + (int)rnd(3);
        for (int k = 0; k < n; k++) {
            sim_post(fw_set_power, 1 + (int)rnd(9)); sim_run_ms(8000 + rnd(30000));
            if (rnd(12) == 0) { sim_mains(0); sim_run_ms(4000); sim_mains(1); mains_cuts++; sim_run_ms(3000); if (stove_off()) stove_on(); sim_run_ms(2000); }
            else { sim_post(fw_set_power, 0); sim_run_ms(1500); }
        }
        if (IS_BASE && rnd(6) == 0) { S->flash_ops_until_powercut = (long)rnd(40); cuts++; }
        if (!stove_off()) sim_post(fw_press_onoff, 0);
        sim_run_ms(20000 + rnd(120000));
        S->flash_ops_until_powercut = -1;
        if (S->npub > SIM_MAX_PUB - 200) break;
    }
    /* good network at the end: everything still stored must drain */
    S->m_pub_mode = PUB_ACK; S->ack_delay_ms = 300; S->pub_ok_delay_ms = 0; S->m_connect_ok = 1;
    /* 1.1.4: uploads only while on, so drain with the stove on (back-off windows are 600 s) */
    for (int i = 0; i < 180 && fw_session_count() > 0; i++) { keep_on_idle(); sim_run_ms(30000); }
    if (!stove_off()) { sim_post(fw_press_onoff, 0); sim_run_ms(5000); }
    int missing = 0;
    for (uint32_t i = 0; i < S->n_appended; i++) if (!delivered_has(S->appended[i])) missing++;
    printf("  %-11s %u sessions written to flash, %u publishes, %d power cuts armed (%d fired), %d mains cuts, %d MCU resets\n", "", S->n_appended, S->npub, cuts, S->power_cuts, mains_cuts, S->resets);
    if (!IS_BASE) CHECKF(S->power_cuts >= 10, "power cuts actually hit flash operations", DETAIL("%d of %d armed", S->power_cuts, cuts));
    CHECKF(S->n_appended > 200, "enough sessions were produced", DETAIL("%u", S->n_appended));
    if (IS_BASE) FIXEDF(missing == 0 && fw_session_count() == 0, "every session written to flash reached the broker", DETAIL("%d of %u never delivered, %d left in flash", missing, S->n_appended, fw_session_count()));
    else FIXEDF(missing == fw_session_count() && fw_session_count() < 2, "every session reached the broker or still waits in flash (a lone block waits for ncb = 2)",
                DETAIL("%d of %u not delivered, %d left in flash", missing, S->n_appended, fw_session_count()));
    CHECKF(S->hardfaults == 0, "no hardfault", DETAIL("%d", S->hardfaults));
    CHECKF(S->nor_violations == 0, "no write onto non-erased flash", DETAIL("%u", S->nor_violations));
}
