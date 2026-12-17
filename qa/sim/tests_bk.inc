/* ================================================================ T3-11..15, BK: cooking-block backup before an fw update (1.1.4)
 * Spec: docs/eCook3_1.1.4_ota_backup_spec.md. 1.1.4 only (the baseline has no backup). */
void fw_set_fold(int lo);
void fw_add_agg(int unused);

/* kept in the simulator state: statics in the test code are reset together with the firmware's .bss */
#define bk_snap   S->bk_snap
#define bk_snap_n S->bk_snap_n
#define bk_iap_n  S->bk_iap_n

static void bk_take_snapshot(void) {
    bk_snap_n = fw_session_count();
    for (int i = 0; i < bk_snap_n; i++)
        bk_snap[i].pan = fw_record(i, &bk_snap[i].on, &bk_snap[i].off, &bk_snap[i].pwr, &bk_snap[i].ag, &bk_snap[i].vg);
}
/* flash holds exactly the snapshot, record for record (floats bit for bit) */
static int bk_same_as_snapshot(void) {
    if (fw_session_count() != bk_snap_n) { if (getenv("SIM_DUMP")) printf("    count %d, snapshot %d\n", fw_session_count(), bk_snap_n); return 0; }
    for (int i = 0; i < bk_snap_n; i++) {
        struct { int pan; long on, off; int pwr; float ag, vg; } r; r.pan = fw_record(i, &r.on, &r.off, &r.pwr, &r.ag, &r.vg);
        if (r.pan != bk_snap[i].pan || r.on != bk_snap[i].on || r.off != bk_snap[i].off || r.pwr != bk_snap[i].pwr ||
            memcmp(&r.ag, &bk_snap[i].ag, 4) || memcmp(&r.vg, &bk_snap[i].vg, 4)) {
            if (getenv("SIM_DUMP")) printf("    #%d now %c %ld %ld %d %f %f, before %c %ld %ld %d %f %f\n", i, r.pan, r.on, r.off, r.pwr, r.ag, r.vg,
                                           bk_snap[i].pan, bk_snap[i].on, bk_snap[i].off, bk_snap[i].pwr, bk_snap[i].ag, bk_snap[i].vg);
            return 0;
        }
    }
    return 1;
}
static int bk_bin(void) { return modem_file("eC3_bk.bin") != NULL; }
static int bk_done(void) { return modem_file("eC3_bk.done") != NULL; }
static int bk_hex(void) { return modem_file("eCook3_OTA_TEST1.hex") != NULL; }
/* how many snapshot records can be found in the file as plaintext (pan + onT, as stored in flash) */
static int bk_plain_hits(void) {
    sim_file_t *f = modem_file("eC3_bk.bin"); int hits = 0; char h[11];
    if (!f) return 0;
    for (int i = 0; i < bk_snap_n; i++) {
        uint32_t v = (uint32_t)bk_snap[i].on;
        snprintf(h, sizeof h, "%02X%02X%02X%02X", v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24);
        if (memmem(f->data, f->len, h, 8)) hits++;
    }
    return hits;
}
/* every "onT" in delivered Cook payloads, duplicates included */
static int bk_delivered_total(void) {
    int n = 0;
    for (unsigned i = 0; i < S->npub; i++) {
        const char *p = S->pubs[i].payload;
        if (!S->pubs[i].delivered || !strstr(p, "\"Cook\":")) continue;
        while ((p = strstr(p, "\"onT\":")) != NULL) { n++; p++; }
    }
    return n;
}
static int bk_all_snapshot_delivered(void) {
    char k[32];
    for (int i = 0; i < bk_snap_n; i++) {
        int found = 0; snprintf(k, sizeof k, "\"onT\":%ld,", bk_snap[i].on);
        for (unsigned j = 0; j < S->npub && !found; j++) if (S->pubs[j].delivered && strstr(S->pubs[j].payload, k)) found = 1;
        if (!found) return 0;
    }
    return 1;
}
/* mid of a Cook payload recomputed from its own records, with the serial the payload reports (the tree's bench
 * serial line F3 replaces the factory serial) and the ICCID the modem reports */
static int bk_mid_ok(const char *payload) {
    const char *m = strstr(payload, "\"mid\":\""), *sn = strstr(payload, "\"sn\":\""), *p = payload;
    uint64_t got, h = 0xCBF29CE484222325ULL; int n = 0;
    if (!m || !sn) return 0;
    got = strtoull(m + 7, NULL, 10);
    uint32_t serial = (uint32_t)strtoul(sn + 6, NULL, 10);
    while ((p = strstr(p, "{\"pan\":\"")) != NULL) {
        char pan = p[8]; long on = 0, off = 0; unsigned w = 0;
        if (sscanf(p, "{\"pan\":\"%*c\",\"onT\":%ld,\"offT\":%ld,\"pwr\":%u", &on, &off, &w) != 3) return 0;
        h = fnv(h, session_mid(serial, iccid_fold(S->m_iccid), (uint32_t)on, (uint32_t)off, (uint16_t)w, pan), 8);
        p++; n++;
    }
    return n > 0 && h == got;
}
static int bk_cook_mids_ok(void) {
    int n = 0;
    for (unsigned i = 0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "\"Cook\":")) { if (!bk_mid_ok(S->pubs[i].payload)) return 0; n++; }
    return n > 0;
}
static void bk_drain(void) { for (int i = 0; i < 40 && fw_session_count() > 0; i++) { keep_on_idle(); sim_run_ms(10000); } }

/* Stove on and connected, "fw" command, stove off, then n sessions stored (no upload at OFF). */
static void bk_request_update(int n, int cid, int fresh) {
    char cmd[120]; uint32_t len; uint8_t *hex = make_hex(&len, 1);
    if (fresh) new_device();
    on_and_connect(); sim_run_ms(8000);
    modem_serve_file("fw.hex", hex, len); free(hex);
    snprintf(cmd, sizeof cmd, "{\"ty\":\"fw\",\"cid\":%d,\"data\":\"https://ota.example/fw.hex\",\"xapi\":0}", cid);
    modem_inject_downlink(cmd);
    sim_run_ms(4000);
    sim_post(fw_press_onoff, 0); sim_run_ms(200);
    if (n) add_sessions(n);
    for (int i = 0; i < 600 && fw_session_count() < n; i++) sim_run_ms(100);   /* the post waits while the main loop is busy */
    if (getenv("SIM_DUMP")) printf("    after add: count %d at %u ms, post pending %d\n", fw_session_count(), S->now_ms, S->post_pending);
    bk_take_snapshot();
}
static int bk_iap_more(void) { return S->iap_entries > bk_iap_n; }
static void bk_until_reboot(uint32_t ms) { bk_iap_n = S->iap_entries; sim_run_until(bk_iap_more, ms); }

static void bk_t3_11_12(void) {
    begin("T3-11/12", "10 sessions stored, fw update: encrypted backup on the modem, restored after boot, uploaded");
    bk_request_update(10, 41, 1);
    bk_until_reboot(180000);
    sim_file_t *f = modem_file("eC3_bk.bin");
    CHECKF(S->iap_entries == 1 && S->iap_entry_sessions == 10, "update starts with 10 sessions stored (no longer waits for an empty store)",
           DETAIL("bootloader entries %d, sessions in flash at entry %d", S->iap_entries, S->iap_entry_sessions));
    CHECKF(f && f->len == 36 + 40 * 10, "eC3_bk.bin on the modem at the reboot, 36 + 40 x 10 characters", DETAIL("%u", f ? (unsigned)f->len : 0u));
    CHECKF(f && !memcmp(f->data, "45433342", 8) && bk_plain_hits() == 0, "header in the clear, no record readable as plaintext",
           DETAIL("plaintext onT found for %d of 10 records", bk_plain_hits()));
    sim_run_ms(60000);
    CHECKF(bk_same_as_snapshot(), "after the reboot the 10 sessions are back in flash, field for field, stove still off",
           DETAIL("stored %d", fw_session_count()));
    CHECKF(!bk_bin() && bk_done(), "eC3_bk.bin renamed to eC3_bk.done after the restore", "");
    CHECKF(!bk_hex(), "firmware file deleted from the modem on the new application's first boot", "");
    CHECKF(bk_delivered_total() == 0, "nothing published while the stove is off", DETAIL("%d", bk_delivered_total()));
    on_and_connect(); bk_drain();
    CHECKF(bk_all_snapshot_delivered() && bk_delivered_total() == 10 && fw_session_count() == 0,
           "all 10 published once after the update, store empty", DETAIL("delivered %d (with repeats), stored %d", bk_delivered_total(), fw_session_count()));
    CHECKF(bk_cook_mids_ok(), "every Cook payload's mid matches the reference for its records (same fields, so same mid as before the update)", "");
    sim_run_ms(10000);
    CHECKF(!bk_done() && !bk_bin(), "eC3_bk.done deleted after the last PUBACK", "");
    CHECKF(S->nor_violations_store == 0 && S->hardfaults == 0, "no write onto non-erased flash in the session store, no fault", DETAIL("%u, %d", S->nor_violations_store, S->hardfaults));
}

static void bk_t3_13(void) {
    begin("T3-13", "Update fails after the backup (bootloader starts the old application without erasing)");
    bk_request_update(10, 42, 1);
    S->iap_no_erase = 1;
    bk_until_reboot(180000);
    uint32_t prog0 = S->program_ops;
    sim_run_ms(60000);
    CHECKF(bk_same_as_snapshot(), "sessions still in flash, no duplicates", DETAIL("stored %d", fw_session_count()));
    CHECKF(S->program_ops - prog0 <= 2, "restore compares and writes nothing (counter word at most)", DETAIL("%u flash words written", S->program_ops - prog0));
    CHECKF(!bk_hex(), "old application deletes the firmware file the bootloader did not apply", "");
    on_and_connect(); bk_drain();
    CHECKF(bk_delivered_total() == 10 && fw_session_count() == 0, "each session published once", DETAIL("delivered %d, stored %d", bk_delivered_total(), fw_session_count()));
    sim_run_ms(10000);
    CHECKF(!bk_done() && !bk_bin(), "backup files removed", "");
}

static void bk_t3_14(void) {
    begin("T3-14", "PUBACKs blocked after the update: data and eC3_bk.done kept, no repeat restore");
    bk_request_update(6, 43, 1);
    bk_until_reboot(180000);
    sim_run_ms(60000);
    CHECKF(bk_same_as_snapshot() && bk_done(), "restored", DETAIL("stored %d", fw_session_count()));
    S->m_pub_mode = PUB_LOST_ACK;
    on_and_connect(); sim_post(fw_set_power, 5);
    sim_run_ms(8 * 60000);
    int sends = sim_count_pubs("\"Cook\":", 0);
    CHECKF(fw_session_count() == 6 && bk_done(), "no PUBACK: 6 sessions stay in flash, eC3_bk.done stays", DETAIL("stored %d", fw_session_count()));
    CHECKF(sends <= 6, "cook publishes bounded (no repeat storm)", DETAIL("%d in 8 min", sends));
    sim_post(fw_set_power, 0); sim_run_ms(2000);               /* the 8-min cook itself is stored as a 7th session */
    uint32_t rd0 = S->m_cftrantx_cmds; int before = fw_session_count();
    sim_power_cycle(); sim_run_ms(60000);
    CHECKF(fw_session_count() == before && S->m_cftrantx_cmds == rd0, "after another reboot eC3_bk.done means no second restore",
           DETAIL("stored %d before, %d after, file reads %u", before, fw_session_count(), S->m_cftrantx_cmds - rd0));
    S->m_pub_mode = PUB_ACK;
    on_and_connect(); bk_drain(); sim_run_ms(10000);
    CHECKF(fw_session_count() == 0 && !bk_done(), "acks back: uploaded, eC3_bk.done deleted", DETAIL("stored %d", fw_session_count()));
}

static void bk_t3_15(void) {
    static const char *certs[3] = { "cacert.pem", "clientcert.pem", "clientkey.pem" };
    int ok_certs = 1, lost = 0, updates = 0;
    begin("T3-15", "Five updates in a row with sessions stored: certificates untouched, MQTT works, nothing lost");
    new_device();
    for (int c = 0; c < 3; c++) modem_file_put(certs[c], (const uint8_t *)certs[c], (uint32_t)strlen(certs[c]));
    for (int u = 0; u < 5; u++) {
        S->salt = 100000 * (u + 1);
        bk_request_update(3 + u, 60 + u, 0);
        bk_until_reboot(180000);
        updates += (S->iap_entries == u + 1);
        sim_run_ms(60000);
        if (!bk_same_as_snapshot()) lost++;
        on_and_connect(); bk_drain(); sim_run_ms(10000);
        if (!bk_all_snapshot_delivered()) lost++;
    }
    for (int c = 0; c < 3; c++) { sim_file_t *f = modem_file(certs[c]); if (!f || f->len != strlen(certs[c]) || memcmp(f->data, certs[c], f->len)) ok_certs = 0; }
    CHECKF(updates == 5, "five updates handed to the bootloader", DETAIL("%d", updates));
    CHECKF(ok_certs, "cacert.pem, clientcert.pem, clientkey.pem unchanged", "");
    CHECKF(lost == 0 && fw_session_count() == 0, "every update: restored and uploaded", DETAIL("%d problem(s), stored %d", lost, fw_session_count()));
    CHECKF(connected() && !bk_done() && !bk_bin(), "connected at the end, no backup files left", DETAIL("conn %d", fw_conn_state()));
}

static void bk_full_store(void) {
    begin("BK-06", "Full store (1381 sessions + store-full aggregate in the journal): backup, verify, restore");
    bk_request_update(0, 44, 1);
    sim_post(fw_add_sessions, fw_max_sessions() - 1);
    for (int i = 0; i < 600 && fw_session_count() < fw_max_sessions() - 1; i++) sim_run_ms(100);
    sim_post(fw_add_agg, 0);
    for (int i = 0; i < 600 && fw_session_count() < fw_max_sessions(); i++) sim_run_ms(100);
    bk_take_snapshot();
    long on; int pan = fw_record(bk_snap_n - 1, &on, NULL, NULL, NULL, NULL);
    CHECKF(bk_snap_n == fw_max_sessions() && pan == 'A', "store full, aggregate is the newest record", DETAIL("%d stored, last pan '%c'", bk_snap_n, pan));
    bk_until_reboot(600000);
    sim_file_t *f = modem_file("eC3_bk.bin");
    CHECKF(S->iap_entries == 1 && f && f->len == 36u + 40u * (uint32_t)bk_snap_n, "verified backup, 55,316 characters",
           DETAIL("entries %d, file %u", S->iap_entries, f ? (unsigned)f->len : 0u));
    printf("  %-11s backup write + read-back took %.1f s (simulated, line rate not modelled)\n", "info", (S->iap_entry_ms - S->m_cftranrx_ms) / 1000.0);
    uint32_t t0 = S->now_ms;
    for (int i = 0; i < 600 && !bk_done(); i++) sim_run_ms(500);
    printf("  %-11s restore finished %.1f s after the reboot\n", "info", (S->now_ms - t0) / 1000.0);
    CHECKF(bk_same_as_snapshot(), "all 1382 records restored in order, the aggregate back in the journal", DETAIL("stored %d", fw_session_count()));
    CHECKF(S->hardfaults == 0 && S->nor_violations_store == 0, "no fault, no write onto non-erased flash in the session store", DETAIL("%d %u", S->hardfaults, S->nor_violations_store));
}

static void bk_power_cut_restore(void) {
    begin("BK-07", "Power cut in the middle of the restore, then boot again");
    bk_request_update(10, 45, 1);
    bk_until_reboot(180000);
    S->flash_ops_until_powercut = 22;      /* 5 words per record: cut inside the 5th record */
    sim_run_ms(90000);
    CHECKF(S->power_cuts >= 1, "power was cut", DETAIL("%d: %s", S->power_cuts, S->fault_reason));
    CHECKF(bk_same_as_snapshot(), "all 10 records present once after the next boot", DETAIL("stored %d", fw_session_count()));
    CHECKF(bk_done() && S->nor_violations_store == 0, "restore completed, no write onto non-erased flash in the session store", DETAIL("%u", S->nor_violations_store));
}

static void bk_write_fails(void) {
    begin("BK-08", "Backup cannot be written or verified: no reboot into the bootloader, sessions kept, Er-b");
    bk_request_update(10, 46, 1);
    S->m_cftranrx_fail = 1; S->m_cftranrx_fail_n = -1;           /* modem refuses the file */
    sim_run_ms(120000);
    CHECKF(S->iap_entries == 0 && bk_same_as_snapshot(), "write refused: no bootloader, 10 sessions untouched",
           DETAIL("entries %d, stored %d", S->iap_entries, fw_session_count()));
    CHECKF(S->m_cftranrx_cmds == 2 && !bk_bin(), "two attempts, no partial file left", DETAIL("%u attempts", S->m_cftranrx_cmds));
    CHECKF(S->seg_erb_ms != 0 && S->seg_erb_shows >= 5, "Er-b blinking on the display", DETAIL("shown %u times", S->seg_erb_shows));
    CHECKF(!bk_hex(), "update dropped: firmware file deleted from the modem", "");
    bk_request_update(10, 47, 1);
    S->m_cftranrx_fail = 2; S->m_cftranrx_fail_n = 1;            /* first file arrives with one character changed */
    bk_until_reboot(180000);
    CHECKF(S->iap_entries == 1 && S->m_cftranrx_cmds == 2, "corrupted first write caught by the read-back, second one verified, update runs",
           DETAIL("entries %d, writes %u", S->iap_entries, S->m_cftranrx_cmds));
    sim_run_ms(60000);
    CHECKF(bk_same_as_snapshot(), "restored after that update", DETAIL("stored %d", fw_session_count()));
    bk_request_update(10, 48, 1);
    S->m_cftranrx_fail = 3; S->m_cftranrx_fail_n = -1;           /* modem keeps only half of the file */
    sim_run_ms(120000);
    CHECKF(S->iap_entries == 0 && bk_same_as_snapshot() && !bk_bin(), "file shorter than expected: no bootloader, sessions kept",
           DETAIL("entries %d, stored %d", S->iap_entries, fw_session_count()));
}

static void bk_read_fails(void) {
    begin("BK-09", "Backup cannot be read after the reboot: kept on the modem, restored on a later boot");
    bk_request_update(8, 49, 1);
    bk_until_reboot(180000);
    S->m_cftrantx_fail_n = -1;      /* reads fail from the reboot on (the pre-reboot read-back went through) */
    sim_run_ms(90000);
    CHECKF(fw_session_count() == 0 && bk_bin() && !bk_done(), "nothing restored, eC3_bk.bin kept", DETAIL("stored %d", fw_session_count()));
    on_and_connect(); sim_run_ms(30000);
    CHECKF(connected(), "stove and MQTT work meanwhile", "");
    sim_post(fw_press_onoff, 0); sim_run_ms(5000);
    S->m_cftrantx_fail_n = 0;
    sim_power_cycle(); sim_run_ms(60000);
    CHECKF(bk_same_as_snapshot() && bk_done(), "next boot with a readable file: all 8 restored", DETAIL("stored %d", fw_session_count()));
}

static void bk_keys(void) {
    begin("BK-10", "Keys: ICCID learnt after the backup (default key retried with fold 0); provisioned secret key");
    bk_request_update(5, 50, 1);
    sim_post(fw_set_fold, 0);                   /* backup taken while the ICCID fold is still 0 */
    bk_until_reboot(180000);
    uint32_t rd0 = S->m_cftrantx_cmds;
    sim_run_ms(60000);
    /* 5 records = 236 characters = 3 reads per pass: check (stored fold, CRC miss), check (fold 0), restore */
    CHECKF(bk_same_as_snapshot() && S->m_cftrantx_cmds - rd0 == 9, "backup made with fold 0 restores after the stored ICCID fold is back (second key tried)",
           DETAIL("stored %d, file reads %u", fw_session_count(), S->m_cftrantx_cmds - rd0));
    sim_factory_new_device(SERIAL);
    for (int i = 0; i < 4; i++) *(volatile uint32_t *)(uintptr_t)(0x2C04u + 4u * i) = 0x1234567u * (uint32_t)(i + 3);
    sim_run_ms(2000);
    bk_request_update(5, 51, 0);
    bk_until_reboot(180000);
    int plain = bk_plain_hits();
    sim_run_ms(60000);
    CHECKF(plain == 0 && bk_same_as_snapshot(), "provisioned secret key: file unreadable, restore exact", DETAIL("plaintext %d, stored %d", plain, fw_session_count()));
}
