/* ================================================================ 1.1.4 additions (2026-12-17):
 * FW update status in the "fw" response, QoS by SMS. */
#ifndef VARIANT_BASELINE

static int fwst_seen(int cid, const char *st, int ok) {
    char c[24], s[32];
    snprintf(c, sizeof c, "\"cid\":%d,", cid); snprintf(s, sizeof s, "\"st\":\"%s\"", st);
    for (uint32_t i = 0; i < S->npub; i++) {
        const char *p = S->pubs[i].payload;
        if (strstr(p, c) && strstr(p, s) && strstr(p, ok ? "\"ok\":true" : "\"ok\":false") && strstr(p, "\"FW\":\"")) return 1;
    }
    return 0;
}
static const char *fwst_last(int cid) {
    char c[24]; snprintf(c, sizeof c, "\"cid\":%d,", cid);
    for (int i = (int)S->npub - 1; i >= 0; i--) if (strstr(S->pubs[i].payload, c)) return S->pubs[i].payload;
    return "no response";
}

static void fwst_updated(void) {
    begin("FWST-01", "fw: answered \"queued\" at once; after the reboot into the new image \"updated\" with the same cid, once");
    bk_request_update(0, 501, 1);
    CHECKF(fwst_seen(501, "queued", 1), "first response: ok true, st queued, FW", fwst_last(501));
    bk_until_reboot(180000);
    CHECKF(S->iap_entries == 1, "update ran", DETAIL("bootloader entries %d", S->iap_entries));
    sim_run_ms(20000);
    on_and_connect(); sim_run_ms(30000);
    CHECKF(fwst_seen(501, "updated", 1), "after the reboot: ok true, st updated, same cid", fwst_last(501));
    int n = 0; for (uint32_t i = 0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "\"st\":\"updated\"")) n++;
    sim_post(fw_press_onoff, 0); sim_run_ms(30000); sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(30000);
    int n2 = 0; for (uint32_t i = 0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "\"st\":\"updated\"")) n2++;
    CHECKF(n == 1 && n2 == 1, "reported once (cid cleared after it was sent, not repeated after an MCU reset)", DETAIL("%d, then %d", n, n2));
}

static void fwst_iap_fail(void) {
    begin("FWST-04", "fw: bootloader gives up without erasing, old image boots: \"iap_fail\" with the cid, not \"updated\", once");
    bk_request_update(0, 504, 1);
    S->iap_no_erase = 1;
    bk_until_reboot(180000);
    CHECKF(S->iap_entries == 1, "reboot into the bootloader", DETAIL("bootloader entries %d", S->iap_entries));
    sim_run_ms(20000);
    on_and_connect(); sim_run_ms(30000);
    CHECKF(fwst_seen(504, "iap_fail", 0) && !fwst_seen(504, "updated", 1), "after the reboot: ok false, st iap_fail, same cid", fwst_last(504));
    sim_post(fw_press_onoff, 0); sim_run_ms(30000); sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(30000);
    int n = 0; for (uint32_t i = 0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "\"st\":\"iap_fail\"")) n++;
    CHECKF(n == 1, "reported once (cid cleared after it was sent)", DETAIL("%d", n));
    CHECKF(sim_flash_word(0x18BFCu) == 0x50465745u, "marker word still set: application area was never erased", DETAIL("0x%08X", sim_flash_word(0x18BFCu)));
    S->iap_no_erase = 0;
    bk_request_update(0, 505, 1);
    bk_until_reboot(180000);
    sim_run_ms(20000);
    on_and_connect(); sim_run_ms(30000);
    CHECKF(fwst_seen(505, "updated", 1), "next update that the bootloader applies: \"updated\" (stale marker erased by the bootloader)", fwst_last(505));
    CHECKF(sim_flash_word(0x18BFCu) == 0xFFFFFFFFu && S->hardfaults == 0, "marker word erased again after the applied update, no fault",
           DETAIL("0x%08X, %d", sim_flash_word(0x18BFCu), S->hardfaults));
}

static void fwst_dl_fail(void) {
    begin("FWST-02", "fw: download fails (HTTP 404): \"dl_fail\" with the cid at the next connection, no reboot");
    new_device(); S->m_http_status = 404;
    bk_request_update(0, 502, 0);
    sim_run_ms(180000);
    CHECKF(S->iap_entries == 0, "no bootloader", DETAIL("entries %d", S->iap_entries));
    S->m_http_status = 200;
    on_and_connect(); sim_run_ms(30000);
    CHECKF(fwst_seen(502, "dl_fail", 0), "ok false, st dl_fail", fwst_last(502));
}

static void fwst_bk_fail(void) {
    begin("FWST-03", "fw: backup to the modem cannot be written: \"bk_fail\" with the cid at the next connection");
    bk_request_update(4, 503, 1);
    S->m_cftranrx_fail = 1; S->m_cftranrx_fail_n = -1;
    sim_run_ms(150000);
    S->m_cftranrx_fail = 0;
    CHECKF(S->iap_entries == 0 && fw_session_count() == 4, "no bootloader, 4 sessions kept", DETAIL("entries %d, stored %d", S->iap_entries, fw_session_count()));
    on_and_connect(); sim_run_ms(30000);
    CHECKF(fwst_seen(503, "bk_fail", 0), "ok false, st bk_fail", fwst_last(503));
}

static void sms_qos(void) {
    begin("SMS-10", "SMS 'ATEC <PIN> QOS <0..2>': applied at once and stored; out of range or wrong PIN ignored");
    t12_on_cooking(); uint32_t pin = t12_pin();
    t12_sms_cmd("ATEC %06u QOS 0", pin, 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    const sim_pub_t *r = t7_cmd(10011, "{\"ty\":\"rp\",\"cid\":10011}");
    CHECKF(t7_has(r, "\"qos\":0"), "QOS 0 applied (rp shows qos 0)", t7_p(r));
    CHECKF(fw_state() == ST_COOKING && S->m_cmgs == 0, "cooking not interrupted, no reply SMS", DETAIL("state %d, CMGS %u", fw_state(), S->m_cmgs));
    t12_sms_cmd("ATEC %06u QOS 3", pin, 0);
    t12_sms_cmd("ATEC %06u QOS", pin, 0);
    t12_sms_cmd("ATEC %06u QOS 2", (pin + 1) % 1000000, 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    r = t7_cmd(10012, "{\"ty\":\"rp\",\"cid\":10012}");
    CHECKF(t12_sms_empty() && t7_has(r, "\"qos\":0"), "QOS 3, QOS without a value, wrong PIN: deleted, qos stays 0", t7_p(r));
    t12_sms_cmd("  atec %06u  qos   2 ", pin, 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(8000);
    r = t7_cmd(10013, "{\"ty\":\"rp\",\"cid\":10013}");
    CHECKF(t7_has(r, "\"qos\":2"), "lower case, extra spaces: QOS 2 applied and kept after an MCU reset", t7_p(r));
}
#endif
