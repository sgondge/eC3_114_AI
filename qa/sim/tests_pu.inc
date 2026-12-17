/* ================================================================ PU: OTA parameter update reliability (spec item 8, REQ-30)
 * A pu is all-or-nothing: a rejected pu changes nothing, in RAM or flash, and says so. A bad value is rejected,
 * never coerced. Commands that arrive while a cook publish waits for its PUBACK are all applied and answered. */
#ifndef VARIANT_BASELINE
static const sim_pub_t *pu_wait_resp(int cid, int ms) {
    char needle[32]; snprintf(needle, sizeof needle, "\"cid\":%d,", cid);
    for (int t = 0; t < ms && !sim_last_pub(needle); t += 500) sim_run_ms(500);
    return sim_last_pub(needle);
}
static void pu_01(void) {
    begin("PU-01", "Rejected pu (one bad key among good ones) changes nothing: RAM, flash and live connection");
    t7_ready();
    uint32_t c0 = S->m_connects;
    const sim_pub_t *r = t7_cmd(14001, "{\"ty\":\"pu\",\"cid\":14001,\"keepAlive\":300,\"payloadMode\":\"essential\",\"numCookBlock\":20}");
    CHECKF(t7_nok(r) && t7_has(r, DEF_PARAMS), "answered ok:false with the unchanged parameter set", t7_p(r));
    sim_run_ms(60000);
    r = t7_cmd(14002, "{\"ty\":\"rp\",\"cid\":14002}");
    CHECKF(t7_has(r, DEF_PARAMS), "rp: still the stored values", t7_p(r));
    CHECKF(S->m_connects == c0, "no reconnect for a keepAlive that was rejected", DETAIL("connects %u -> %u", c0, S->m_connects));
    sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(8000);
    r = t7_cmd(14003, "{\"ty\":\"rp\",\"cid\":14003}");
    CHECKF(t7_has(r, DEF_PARAMS), "after a power cycle: unchanged", t7_p(r));
}
static void pu_02(void) {
    begin("PU-02", "Non-numeric or fractional values are rejected, not coerced (qos \"abc\", keepAlive 600.9, numCookBlock \"5x\")");
    t7_ready();
    const sim_pub_t *r = t7_cmd(14011, "{\"ty\":\"pu\",\"cid\":14011,\"qos\":\"abc\"}");
    CHECKF(t7_nok(r) && t7_has(r, "\"qos\":1}"), "qos \"abc\" rejected, qos stays 1", t7_p(r));
    r = t7_cmd(14012, "{\"ty\":\"pu\",\"cid\":14012,\"keepAlive\":600.9}");
    CHECKF(t7_nok(r) && t7_has(r, "\"ka\":600,"), "keepAlive 600.9 rejected", t7_p(r));
    r = t7_cmd(14013, "{\"ty\":\"pu\",\"cid\":14013,\"numCookBlock\":\"5x\"}");
    CHECKF(t7_nok(r) && t7_has(r, "\"ncb\":2,"), "numCookBlock \"5x\" rejected", t7_p(r));
    r = t7_cmd(14014, "{\"ty\":\"pu\",\"cid\":14014,\"numCookBlock\":\"5\",\"qos\":\"2\"}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ncb\":5,") && t7_has(r, "\"qos\":2}"), "numeric strings still accepted (\"5\", \"2\")", t7_p(r));
}
static void pu_03(void) {
    begin("PU-03", "4 commands arrive while a cook chunk waits 8 s for its PUBACK: all applied and answered, upload intact");
    t7_ready(); if (getenv("SIM_DUMP")) sim_post(fw_debug, 1);
    S->ack_delay_ms = 8000;
    add_sessions(6);
    sim_run_until(t8_cook_written, 30000);
    modem_inject_downlink("{\"ty\":\"pu\",\"cid\":14021,\"keepAlive\":300}");
    modem_inject_downlink("{\"ty\":\"pu\",\"cid\":14022,\"numCookBlock\":3}");
    modem_inject_downlink("{\"ty\":\"qos\",\"cid\":14023,\"data\":{\"qos\":0}}");
    modem_inject_downlink("{\"ty\":\"rp\",\"cid\":14024}");
    const sim_pub_t *r = pu_wait_resp(14024, 120000);
    int n = 0; for (int c = 14021; c <= 14024; c++) { char nd[32]; snprintf(nd, sizeof nd, "\"cid\":%d,", c); n += sim_last_pub(nd) != NULL; }
    if (getenv("SIM_DUMP")) printf("%s\n", S->log + (S->log_len > 12000 ? S->log_len - 12000 : 0));
    CHECKF(n == 4, "4 responses", DETAIL("%d of 4", n));
    CHECKF(t7_has(r, "\"ka\":300,") && t7_has(r, "\"ncb\":3,") && t7_has(r, "\"qos\":0}"), "all three changes in the final rp", t7_p(r));
    S->ack_delay_ms = 0; sim_run_ms(60000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 6, "upload completes", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
}
static void pu_04(void) {
    begin("PU-04", "Response publish fails (+CMQTTPUB error): the pu stays applied and its response is sent again");
    t7_ready();
    S->m_pub_mode = PUB_FAIL_URC; S->m_pub_mode_count = 1; S->m_pub_mode_after = PUB_ACK;
    modem_inject_downlink("{\"ty\":\"pu\",\"cid\":14031,\"numCookBlock\":4}");
    sim_run_ms(5 * 60000);
    int delivered = 0; for (uint32_t i = 0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "\"cid\":14031,") && S->pubs[i].delivered) delivered++;
    CHECKF(delivered >= 1, "a response for cid 14031 reaches the broker within 5 min", DETAIL("%d delivered", delivered));
    const sim_pub_t *r = t7_cmd(14032, "{\"ty\":\"rp\",\"cid\":14032}");
    CHECKF(t7_has(r, "\"ncb\":4,"), "and the change is applied", t7_p(r));
}
#endif
