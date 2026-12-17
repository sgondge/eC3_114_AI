/* ================================================================ T10: connectivity configurations and network faults */
#ifndef VARIANT_BASELINE

static int t10_connected(void) { return fw_conn_state() == C_CONNECTED; }
static int t10_disconnected(void) { return fw_conn_state() != C_CONNECTED; }
static uint32_t t10_radio_resets(void) { return S->m_cfun_cycles + S->m_resets + S->m_power_offs; }
static const sim_pub_t *t10_cmd(int cid, const char *json) { return t7_cmd(cid, json); }

static void t10_apn(void) {
    begin("T10-01", "APN from the ICCID: 894573... -> onomondo, any other issuer -> iot-eu.aer.net");
    new_device(); on_and_connect();
    CHECKF(!strcmp(S->m_apn, "onomondo"), "Onomondo SIM (89457300...)", DETAIL("APN \"%s\"", S->m_apn));
    sim_factory_new_device(SERIAL); snprintf(S->m_iccid, sizeof S->m_iccid, "89014103211118510720"); sim_run_ms(2000);
    CHECKF(on_and_connect() && !strcmp(S->m_apn, "iot-eu.aer.net"), "other SIM (89014...): Aeris, and it connects", DETAIL("APN \"%s\"", S->m_apn));
}

static void t10_connect_params(void) {
    begin("T10-02", "MQTT connect: client ID = serial, keep-alive and clean-session from the parameters");
    new_device(); on_and_connect();
    CHECKF(strstr(S->m_accq_cmd, "\"542530001\"") != NULL, "client ID is the serial", S->m_accq_cmd);
    CHECKF(strstr(S->m_connect_cmd, ":8883\",600,0") != NULL, "default keep-alive 600 s, clean session 0", S->m_connect_cmd);
    t10_cmd(10201, "{\"ty\":\"pu\",\"cid\":10201,\"keepAlive\":300,\"persistentFlag\":1}");
    sim_post(fw_press_onoff, 0); sim_run_ms(20000);
    on_and_connect();
    CHECKF(strstr(S->m_connect_cmd, ":8883\",300,1") != NULL, "after pu: next connect uses 300 s and flag 1", S->m_connect_cmd);
}

static void t10_keepalive_range(void) {
    begin("T10-03", "keepAlive range is the range the connection uses: above 1200 s rejected, 1200 s accepted and used");
    new_device(); on_and_connect();
    const sim_pub_t *r = t10_cmd(10301, "{\"ty\":\"pu\",\"cid\":10301,\"keepAlive\":3600}");
    CHECKF(r && !t7_ok(r) && t7_has(r, "\"ka\":600"), "pu keepAlive 3600 rejected, ka stays 600", t7_p(r));
    r = t10_cmd(10302, "{\"ty\":\"pu\",\"cid\":10302,\"keepAlive\":1200}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ka\":1200"), "pu keepAlive 1200 accepted and reported", t7_p(r));
    sim_post(fw_press_onoff, 0); sim_run_ms(20000); on_and_connect();
    CHECKF(strstr(S->m_connect_cmd, ":8883\",1200,") != NULL, "connection uses 1200 s", S->m_connect_cmd);
}

static void t10_always_on_param_change(void) {
    begin("T10-04", "always_on: a pu of keepAlive alone (or persistentFlag alone) takes effect on the live connection");
    new_device(); on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(2000);
    t10_cmd(10401, "{\"ty\":\"pu\",\"cid\":10401,\"connStrategy\":\"always_on\"}");
    uint32_t c0 = S->m_connects;
    t10_cmd(10402, "{\"ty\":\"pu\",\"cid\":10402,\"keepAlive\":300}");
    sim_run_ms(5 * 60000);
    CHECKF(S->m_connects > c0 && strstr(S->m_connect_cmd, ":8883\",300,") != NULL, "keepAlive only: reconnected with 300 s within 5 min",
           DETAIL("connects %u -> %u, last %s", c0, S->m_connects, S->m_connect_cmd));
    c0 = S->m_connects;
    t10_cmd(10403, "{\"ty\":\"pu\",\"cid\":10403,\"persistentFlag\":1}");
    sim_run_ms(5 * 60000);
    CHECKF(S->m_connects > c0 && strstr(S->m_connect_cmd, ",1") != NULL && strstr(S->m_connect_cmd, "\",300,1") != NULL, "persistentFlag only: reconnected with flag 1 within 5 min",
           DETAIL("connects %u -> %u, last %s", c0, S->m_connects, S->m_connect_cmd));
}

/* Decision 2026-12-17 (Sagar; B-11 closed by design): on_demand keeps MQTT up for the whole on-period and closes it
 * at stove OFF. New blocks go out on the open link: no TLS handshake and DNS lookup per upload (KI-05), and commands
 * are received while cooking. Before this decision the check expected a close after every upload. */
static void t10_on_demand_lifetime(void) {
    begin("T10-05", "on_demand: link stays up while on, new blocks go out without a reconnect, link closes at stove OFF");
    new_device(); on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(2000);
    add_sessions(2); sim_run_ms(60000);
    CHECKF(fw_session_count() == 0, "blocks uploaded", DETAIL("stored %d", fw_session_count()));
    uint32_t c0 = S->m_connects;
    sim_run_ms(5 * 60000);
    CHECKF(t10_connected() && S->m_connects == c0, "still connected 5 min after the upload, stove on", DETAIL("conn %d, connects %u -> %u", fw_conn_state(), c0, S->m_connects));
    S->salt = 100000; add_sessions(2); sim_run_ms(3 * 60000);
    CHECKF(S->m_connects == c0 && fw_session_count() == 0, "new blocks uploaded on the open link", DETAIL("connects %u -> %u, stored %d", c0, S->m_connects, fw_session_count()));
    sim_post(fw_press_onoff, 0);
    int closed = sim_run_until(t10_disconnected, 2 * 60000);
    CHECKF(closed, "MQTT closed at stove OFF", DETAIL("conn %d", fw_conn_state()));
}

static void t10_always_on_lifetime(void) {
    begin("T10-06", "always_on: link stays up while the stove is on");
    new_device(); on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(2000);
    t10_cmd(10601, "{\"ty\":\"pu\",\"cid\":10601,\"connStrategy\":\"always_on\"}");
    add_sessions(2); sim_run_ms(60000);
    uint32_t c0 = S->m_connects;
    sim_run_ms(15 * 60000);
    CHECKF(t10_connected() && S->m_connects == c0 && fw_session_count() == 0, "still connected 15 min after the upload, no reconnects",
           DETAIL("conn %d, connects %u -> %u", fw_conn_state(), c0, S->m_connects));
    sim_post(fw_press_onoff, 0); sim_run_ms(30000);
    printf("  %-11s always_on after stove OFF: %s\n", "info", t10_connected() ? "stays connected" : "disconnected (MQTT is blocked in standby)");
}

/* 30 minutes of a network fault with the stove on and blocks stored, then the fault clears. */
static void t10_fault(int fault, const char *id, const char *title) {
    begin(id, title);
    sim_factory_new_device(SERIAL); S->m_net_fault = fault; sim_run_ms(2000);
    add_sessions(4);
    stove_on(); sim_post(fw_set_power, 5);
    uint32_t r0 = t10_radio_resets(), at0 = S->m_at_count;
    for (int m = 0; m < 30; m++) { if (stove_off()) { stove_on(); sim_post(fw_set_power, 5); } sim_run_ms(60000); }
    uint32_t resets = t10_radio_resets() - r0, at = S->m_at_count - at0;
    CHECKF(S->hardfaults == 0 && fw_session_count() >= 4, "30 min: no fault, blocks kept", DETAIL("stored %d", fw_session_count()));
    CHECKF(S->m_connects <= 15, "MQTT connect attempts bounded (<= 15 in 30 min)", DETAIL("%u attempts", S->m_connects));
    CHECKF(resets <= 10, "radio resets bounded (<= 10 in 30 min)", DETAIL("%u (CFUN %u, CRESET %u, PWRKEY %u)", resets, S->m_cfun_cycles, S->m_resets, S->m_power_offs));
    printf("  %-11s AT commands in 30 min: %u\n", "info", at);
    S->m_net_fault = NF_NONE;
    int rec = 0; for (int m = 0; m < 15 && !rec; m++) { if (stove_off()) { stove_on(); sim_post(fw_set_power, 5); } sim_run_ms(60000); rec = fw_session_count() == 0; }
    CHECKF(rec, "fault cleared: connects and uploads within 15 min", DETAIL("stored %d, conn %d", fw_session_count(), fw_conn_state()));
}
static void t10_no_sim(void)       { t10_fault(NF_NO_SIM, "T10-07", "No SIM (CPIN error) for 30 min, then the SIM is back"); }
static void t10_not_reg(void)      { t10_fault(NF_NOT_REGISTERED, "T10-08", "Not registered (searching, CGATT 0) for 30 min, then coverage returns"); }
static void t10_reg_denied(void)   { t10_fault(NF_REG_DENIED, "T10-09", "Registration denied for 30 min, then allowed"); }
static void t10_no_signal(void)    { t10_fault(NF_NO_SIGNAL, "T10-10", "No signal (CSQ 99) for 30 min, then signal returns"); }
static void t10_netopen_fail(void) { t10_fault(NF_NETOPEN_FAIL, "T10-11", "Registered but NETOPEN fails for 30 min, then works"); }

static void t10_broker_refuses(void) {
    begin("T10-12", "Broker refuses the connection for 30 min (stove on, blocks stored), then accepts");
    sim_factory_new_device(SERIAL); S->m_connect_ok = 0; sim_run_ms(2000);
    add_sessions(4); stove_on(); sim_post(fw_set_power, 5);
    for (int m = 0; m < 30; m++) { if (stove_off()) { stove_on(); sim_post(fw_set_power, 5); } sim_run_ms(60000); }
    CHECKF(S->m_connects <= 15, "connect attempts bounded (<= 15 in 30 min)", DETAIL("%u attempts", S->m_connects));
    CHECKF(fw_session_count() == 4, "blocks kept", DETAIL("stored %d", fw_session_count()));
    S->m_connect_ok = 1;
    int rec = 0; for (int m = 0; m < 15 && !rec; m++) { if (stove_off()) { stove_on(); sim_post(fw_set_power, 5); } sim_run_ms(60000); rec = fw_session_count() == 0; }
    CHECKF(rec, "accepted: uploads within 15 min", DETAIL("stored %d", fw_session_count()));
    const sim_pub_t *rt = sim_last_pub("device-retry-topic");
    printf("  %-11s retry diagnostics published: %s\n", "info", rt ? rt->payload : "none");
}

static void t10_no_epoch(void) {
    begin("T10-13", "No network time (CLBS fails): connects; cooked sessions are published with device time");
    sim_factory_new_device(SERIAL); S->m_clbs_ok = 0; sim_run_ms(2000);
    CHECKF(on_and_connect(), "connects without network time", "");
    sim_post(fw_key, EV_K0 + 5); sim_run_ms(20000); sim_post(fw_key, EV_K0 + 3); sim_run_ms(20000); sim_post(fw_key, EV_K0);
    sim_run_ms(60000);
    const sim_pub_t *c = sim_last_pub("\"Cook\":");
    long on = 0; const char *p = c ? strstr(c->payload, "\"onT\":") : NULL; if (p) on = atol(p + 6);
    /* By design since 1.1.3 (Sagar 2026-12-17; B-05 closed as wontfix): a session closed before any network time
     * carries device time (seconds since boot) and is not converted later; tsf was assessment-only (spec section 20).
     * The check guards that such a session is still published, with device time, not dropped or held back. */
    CHECKF(c && on > 0 && on < 1735689600L, "published with device-time onT (no network time, by design)", c ? c->payload : "no cook publish");
    S->m_clbs_ok = 1;
}

static void t10_modem_dies(void) {
    begin("T10-14", "Modem stops answering while connected: firmware notices, power-cycles it and reconnects");
    new_device(); on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(5000);
    uint32_t po = S->m_power_offs, pon = S->m_power_ons;
    S->m_powered = 0; S->m_connected = 0; S->m_mqtt_started = 0;   /* silent: no URC, no answers */
    add_sessions(2);
    int back = 0; for (int m = 0; m < 20 && !back; m++) { sim_run_ms(30000); back = t10_connected() && fw_session_count() == 0; }
    CHECKF(back, "reconnected and uploaded within 10 min", DETAIL("conn %d, stored %d, modem powered %d, PWRKEY off/on %u/%u", fw_conn_state(), fw_session_count(), S->m_powered, S->m_power_offs - po, S->m_power_ons - pon));
    CHECKF(S->hardfaults == 0 && fw_state() == ST_COOKING, "stove kept cooking", DETAIL("state %d", fw_state()));
    if (!back) {   /* how does it get out: the next stove OFF/ON? */
        sim_post(fw_press_onoff, 0); sim_run_ms(60000);
        stove_on(); int rec = 0; for (int m = 0; m < 10 && !rec; m++) { sim_run_ms(30000); rec = t10_connected() && fw_session_count() == 0; }
        printf("  %-11s after a stove OFF/ON: %s (modem powered %d, PWRKEY on %u)\n", "info", rec ? "recovered" : "still not recovered", S->m_powered, S->m_power_ons - pon);
        if (!rec) { sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(60000);
            printf("  %-11s after an MCU reset: %s\n", "info", fw_session_count() == 0 ? "recovered" : "still not recovered"); }
    }
}
static void t10_cooked_before_sync(void) {
    begin("T10-15", "Cooked before the first network time (no coverage at boot), uploaded after: published with device time");
    sim_factory_new_device(SERIAL); S->m_net_fault = NF_NOT_REGISTERED; sim_run_ms(2000);
    stove_on(); sim_run_ms(2000);
    sim_post(fw_key, EV_K0 + 5); sim_run_ms(30000); sim_post(fw_key, EV_K0 + 3); sim_run_ms(30000); sim_post(fw_key, EV_K0);
    CHECKF(fw_session_count() == 2, "2 sessions stored without network time", DETAIL("stored %d", fw_session_count()));
    S->m_net_fault = NF_NONE;
    for (int m = 0; m < 10 && fw_session_count() > 0; m++) { if (stove_off()) stove_on(); sim_run_ms(60000); }
    const sim_pub_t *c = sim_last_pub("\"Cook\":");
    long on = 0; const char *p = c ? strstr(c->payload, "\"onT\":") : NULL; if (p) on = atol(p + 6);
    /* By design since 1.1.3 (Sagar 2026-12-17; B-05 wontfix): see T10-13. */
    CHECKF(c && on > 0 && on < 1735689600L, "published with device-time onT (cooked before sync, by design)", c ? c->payload : "no cook publish");
}
#endif
