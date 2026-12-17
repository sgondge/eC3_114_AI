/* ================================================================ T7: OTA parameter + remote-action commands (1.1.4)
 * Source of truth: docs/eCook3_1.1.4_ota_param_commands.md (pu, rp, rd, mr, qos, lb, gr, fr).
 * Every check here is a 1.1.4 behaviour, so the whole group is skipped on the baseline build.
 * KNOWN lines confirm a documented caveat (doc section 8) still behaves as written; they are listed,
 * not counted as pass or fail, so a later fix shows up as a changed line rather than a red test. */
#ifndef VARIANT_BASELINE

#define DEF_PARAMS "\"params\":{\"ka\":600,\"ps\":0,\"pm\":\"all\",\"cs\":\"on_demand\",\"mp\":10,\"mpi\":86400,\"CEM\":\"1X1X1\",\"ncb\":2,\"qos\":1}"
static void KNOWN(int matches_doc, const char *what, const char *detail) {
    printf("  %-11s %s  -> %s\n", matches_doc ? "KNOWN" : "CHANGED", what, detail);
    if (!matches_doc) S->t_fail++;   /* behaviour moved away from the documented caveat: look at it */
}

/* send one downlink command and give the device time to answer */
static const sim_pub_t *t7_cmd(int cid, const char *json) {
    modem_inject_downlink(json); sim_run_ms(6000);
    char needle[32]; snprintf(needle, sizeof needle, "\"cid\":%d,", cid);
    return sim_last_pub(needle);
}
static int t7_has(const sim_pub_t *r, const char *s) { return r && strstr(r->payload, s) != NULL; }
static int t7_ok(const sim_pub_t *r) { return t7_has(r, "\"ok\":true"); }
static int t7_nok(const sim_pub_t *r) { return t7_has(r, "\"ok\":false"); }
static const char *t7_p(const sim_pub_t *r) { return r ? r->payload : "no response"; }
static void t7_ready(void) {   /* connected, cooking at level 5 so the idle shut-off does not end the session */
    new_device(); on_and_connect(); sim_run_ms(8000);
    sim_post(fw_set_power, 5); sim_run_ms(2000);
}

/* ---------------------------------------------------------------- envelope: documented nested "data" object
 * docs/eCook3_1.1.4_ota_param_commands.md section 2 says options may sit in a "data" object or at the root, and
 * all its pu/lb/qos examples use {"data":{...}}. Up to 2026-12-14 UART0_msg_feed() framed flat objects only
 * (finding F2); since 2026-12-15 it counts brace depth. The functional tests below use the root form. */
static void t7_nested_data(void) {
    begin("T7-00", "Documented nested \"data\":{...} form (all pu/lb/qos examples in the command doc)");
    t7_ready();
    const sim_pub_t *r = t7_cmd(1001, "{\"ty\":\"pu\",\"cid\":1001,\"data\":{\"keepAlive\":300}}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ka\":300"), "pu with data object answered and applied", t7_p(r));
    r = t7_cmd(3001, "{\"ty\":\"lb\",\"cid\":3001,\"data\":{\"maxPower\":5,\"duration\":120}}");
    CHECKF(t7_ok(r), "lb with data object answered", t7_p(r));
    r = t7_cmd(2002, "{\"ty\":\"qos\",\"cid\":2002,\"data\":{\"qos\":0}}");
    CHECKF(t7_ok(r) && t7_has(r, "\"qos\":0"), "qos with data object answered and applied", t7_p(r));
    r = t7_cmd(1002, "{\"ty\":\"rp\",\"cid\":1002}");
    CHECKF(t7_has(r, "\"ka\":300"), "keepAlive from the data-object pu is in effect", t7_p(r));
    /* 1.1.4 framer (2026-12-15): brace depth, strings, cut-off objects */
    r = t7_cmd(1003, "{\r\n  \"ty\": \"pu\",\r\n  \"cid\": 1003,\r\n  \"data\": {\r\n    \"keepAlive\": 420\r\n  }\r\n}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ka\":420"), "multi-line (pretty-printed) command with data object", t7_p(r));
    r = t7_cmd(1004, "{\"ty\":\"rp\",\"cid\":1004,\"note\":\"a}b{c \\\" }\"}");
    CHECKF(t7_has(r, "\"ka\":420"), "braces and an escaped quote inside a string do not end the command", t7_p(r));
    modem_urc(0, "\r\n+CMQTTRXSTART: 0,9,40\r\n+CMQTTRXPAYLOAD: 0,40\r\n{\"ty\":\"pu\",\"cid\":1005,\"data\":{\"keepAlive\":\r\n+CMQTTRXEND: 0\r\n");
    sim_run_ms(3000);
    r = t7_cmd(1006, "{\"ty\":\"rp\",\"cid\":1006}");
    CHECKF(!sim_last_pub("\"cid\":1005,") && t7_has(r, "\"ka\":420"), "a cut-off command is dropped and the next one is still framed", t7_p(r));
    CHECKF(S->hardfaults == 0 && fw_state() == ST_COOKING, "no fault, stove unaffected", "");
}

/* ---------------------------------------------------------------- pu */
static void t7_pu_single(void) {
    begin("T7-01", "pu: each option on its own is applied and echoed in params");
    t7_ready();
    static const struct { const char *json; const char *expect; } c[] = {
        {"{\"ty\":\"pu\",\"cid\":1001,\"keepAlive\":300}",            "\"ka\":300"},
        {"{\"ty\":\"pu\",\"cid\":1002,\"persistentFlag\":1}",         "\"ps\":1"},
        {"{\"ty\":\"pu\",\"cid\":1003,\"payloadMode\":\"essential\"}", "\"pm\":\"essential\""},
        {"{\"ty\":\"pu\",\"cid\":1004,\"connStrategy\":\"always_on\"}", "\"cs\":\"always_on\""},
        {"{\"ty\":\"pu\",\"cid\":1005,\"connStrategy\":\"once\"}",     "\"cs\":\"once\""},
        {"{\"ty\":\"pu\",\"cid\":1006,\"metaIntervalS\":3600}",       "\"mpi\":3600"},
        {"{\"ty\":\"pu\",\"cid\":1007,\"sendMeta\":false}",           "\"CEM\":\"1X1X0\""},
        {"{\"ty\":\"pu\",\"cid\":1008,\"numCookBlock\":5}",           "\"ncb\":5"},
        {"{\"ty\":\"pu\",\"cid\":1009,\"qos\":0}",                    "\"qos\":0"},
        {"{\"ty\":\"pu\",\"cid\":1010,\"sendErrors\":\"FALSE\"}",     "\"CEM\":\"1X0X0\""},
        {"{\"ty\":\"pu\",\"cid\":1011,\"sendCookingSessions\":0}",    "\"CEM\":\"0X0X0\""},
    };
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        const sim_pub_t *r = t7_cmd(1001 + (int)i, c[i].json);
        char what[120]; snprintf(what, sizeof what, "cid %d: ok:true and %s", 1001 + (int)i, c[i].expect);
        CHECKF(t7_ok(r) && t7_has(r, c[i].expect), what, t7_p(r));
    }
}

static void t7_pu_multi(void) {
    begin("T7-02", "pu: multi-parameter profiles, mixed value types, options at the root");
    t7_ready();
    const sim_pub_t *r = t7_cmd(1101, "{\"ty\":\"pu\",\"cid\":1101,\"payloadMode\":\"essential\",\"connStrategy\":\"once\",\"metaIntervalS\":86400,\"sendErrors\":false}");
    CHECKF(t7_ok(r) && t7_has(r, "\"pm\":\"essential\",\"cs\":\"once\"") && t7_has(r, "\"CEM\":\"1X0X1\""), "low-data profile applied", t7_p(r));
    r = t7_cmd(1102, "{\"ty\":\"pu\",\"cid\":1102,\"connStrategy\":\"always_on\",\"keepAlive\":120,\"persistentFlag\":1,\"metaIntervalS\":600,\"payloadMode\":\"all\"}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ka\":120,\"ps\":1,\"pm\":\"all\",\"cs\":\"always_on\"") && t7_has(r, "\"mpi\":600"), "field-debug profile applied", t7_p(r));
    r = t7_cmd(1103, "{\"ty\":\"pu\",\"cid\":1103,\"keepAlive\":\"900\",\"sendCookingSessions\":\"1\",\"sendMeta\":0,\"numCookBlock\":\"3\"}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ka\":900") && t7_has(r, "\"ncb\":3") && t7_has(r, "\"CEM\":\"1X0X0\""), "numeric strings and 0/1 accepted", t7_p(r));
    r = t7_cmd(1104, "{\"ty\":\"pu\",\"cid\":1104,\"keepAlive\":300}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ka\":300"), "option at the message root (no data object)", t7_p(r));
    r = t7_cmd(1105, "{\"ty\":\"pu\",\"cid\":1105,\"keepAlive\":10}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ka\":10,"), "keepAlive lower bound 10 accepted", t7_p(r));
    r = t7_cmd(1106, "{\"ty\":\"pu\",\"cid\":1106,\"keepAlive\":1200,\"numCookBlock\":10,\"qos\":2}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ka\":1200") && t7_has(r, "\"ncb\":10") && t7_has(r, "\"qos\":2"), "upper bounds accepted (1200 s since 2026-12-17, 10 blocks, QoS 2)", t7_p(r));
}

static void t7_pu_negative(void) {
    begin("T7-03", "pu: invalid values rejected with ok:false, stored values unchanged");
    t7_ready();
    static const struct { const char *json; const char *why; const char *unchanged; } c[] = {
        {"{\"ty\":\"pu\",\"cid\":1201,\"keepAlive\":5}",              "keepAlive below 10",        "\"ka\":600"},
        {"{\"ty\":\"pu\",\"cid\":1202,\"keepAlive\":1201}",          "keepAlive above 1200",      "\"ka\":600"},
        {"{\"ty\":\"pu\",\"cid\":1203,\"payloadMode\":\"Essential\"}", "payloadMode is case-sensitive", "\"pm\":\"all\""},
        {"{\"ty\":\"pu\",\"cid\":1204,\"connStrategy\":\"daily\"}",    "unknown connStrategy",      "\"cs\":\"on_demand\""},
        {"{\"ty\":\"pu\",\"cid\":1205,\"persistentFlag\":2}",         "persistentFlag 2",          "\"ps\":0"},
        {"{\"ty\":\"pu\",\"cid\":1206,\"numCookBlock\":0}",           "numCookBlock 0",            "\"ncb\":2"},
        {"{\"ty\":\"pu\",\"cid\":1207,\"qos\":3}",                    "qos 3",                     "\"qos\":1"},
        {"{\"ty\":\"pu\",\"cid\":1208,\"sendMeta\":\"yes\"}",         "sendMeta \"yes\"",          "\"CEM\":\"1X1X1\""},
        {"{\"ty\":\"pu\",\"cid\":1209,\"metaFreqHz\":0}",             "metaFreqHz 0",              "\"mpi\":86400"},
        {"{\"ty\":\"pu\",\"cid\":1210}",                             "no recognised option",      "\"ka\":600"},
        {"{\"ty\":\"pu\",\"cid\":1213,\"numCookBlock\":11}",          "numCookBlock 11",           "\"ncb\":2"},
        {"{\"ty\":\"pu\",\"cid\":1214,\"metaIntervalS\":0}",          "metaIntervalS 0",           "\"mpi\":86400"},
    };
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        int cid = 0; sscanf(strstr(c[i].json, "\"cid\":") + 6, "%d", &cid);
        const sim_pub_t *r = t7_cmd(cid, c[i].json);
        char what[120]; snprintf(what, sizeof what, "cid %d (%s): ok:false, %s kept", cid, c[i].why, c[i].unchanged);
        CHECKF(t7_nok(r) && t7_has(r, c[i].unchanged), what, t7_p(r));
    }
    const sim_pub_t *r = t7_cmd(1290, "{\"ty\":\"rp\",\"cid\":1290}");
    CHECKF(t7_ok(r) && t7_has(r, DEF_PARAMS), "rp after all rejections: stored parameters still at defaults", t7_p(r));
}

static void t7_pu_cid_rules(void) {
    begin("T7-04", "Command envelope: string cid dropped, repeated cid ignored, unknown command answered ok:false");
    t7_ready();
    uint32_t n0 = S->npub;
    t7_cmd(1211, "{\"ty\":\"pu\",\"cid\":\"1211\",\"keepAlive\":300}");
    int any = 0; for (uint32_t i = n0; i < S->npub; i++) if (strstr(S->pubs[i].topic, "resp/")) any = 1;
    CHECKF(!any, "cid as a string: no response", "");
    const sim_pub_t *r = t7_cmd(1300, "{\"ty\":\"rp\",\"cid\":1300}");
    CHECKF(t7_has(r, "\"ka\":600"), "cid as a string: nothing applied", t7_p(r));
    r = t7_cmd(1301, "{\"ty\":\"pu\",\"cid\":1301,\"keepAlive\":300}");
    CHECKF(t7_ok(r), "first send of cid 1301 applied", t7_p(r));
    int before = sim_count_pubs("\"cid\":1301,", 0);
    t7_cmd(1301, "{\"ty\":\"pu\",\"cid\":1301,\"keepAlive\":400}");
    CHECKF(sim_count_pubs("\"cid\":1301,", 0) == before, "same cid sent again: no second response", DETAIL("%d response(s)", sim_count_pubs("\"cid\":1301,", 0)));
    r = t7_cmd(1302, "{\"ty\":\"rp\",\"cid\":1302}");
    CHECKF(t7_has(r, "\"ka\":300"), "same cid sent again: second value (400) not applied", t7_p(r));
    r = t7_cmd(1303, "{\"ty\":\"zz\",\"cid\":1303}");
    CHECKF(t7_nok(r), "unknown command type answered ok:false", t7_p(r));
    { char big[420]; int k = snprintf(big, sizeof big, "{\"ty\":\"rp\",\"cid\":1304,\"pad\":\"");
      memset(big + k, 'x', 340); strcpy(big + k + 340, "\"}");   /* 373 bytes, limit 320 */
      r = t7_cmd(1304, big); }
    CHECKF(r == NULL && fw_state() == ST_COOKING && S->hardfaults == 0, "command over 320 bytes dropped without a fault", DETAIL("%s, hardfaults %d", r ? "answered" : "no response", S->hardfaults));
    r = t7_cmd(1305, "{\"ty\":\"rp\",\"cid\":1305}");
    CHECKF(t7_ok(r), "next command after the oversize one still answered", t7_p(r));
}

static void t7_pu_persist(void) {
    begin("T7-05", "pu survives a power cycle; rd restores defaults; rp reads back from flash");
    t7_ready();
    const sim_pub_t *r = t7_cmd(9002, "{\"ty\":\"pu\",\"cid\":9002,\"keepAlive\":300,\"payloadMode\":\"essential\",\"numCookBlock\":4}");
    CHECKF(t7_ok(r), "pu accepted", t7_p(r));
    CHECKF(sim_flash_word(0x2C20) == 300, "keepAlive written to flash", DETAIL("flash word %u", sim_flash_word(0x2C20)));
    sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(8000);
    r = t7_cmd(9003, "{\"ty\":\"rp\",\"cid\":9003}");
    CHECKF(t7_ok(r) && t7_has(r, "\"ka\":300") && t7_has(r, "\"pm\":\"essential\"") && t7_has(r, "\"ncb\":4"), "values present after the power cycle", t7_p(r));
    uint32_t lo = fw_param_word(11), hi = fw_param_word(12);
    r = t7_cmd(9007, "{\"ty\":\"rd\",\"cid\":9007}");
    CHECKF(t7_ok(r) && !t7_has(r, "\"params\""), "rd: ok:true, no params in the reply", t7_p(r));
    r = t7_cmd(9008, "{\"ty\":\"rp\",\"cid\":9008}");
    CHECKF(t7_has(r, DEF_PARAMS), "rp after rd: all defaults", t7_p(r));
    CHECKF(fw_param_word(11) == lo && fw_param_word(12) == hi, "rd keeps the ICCID fold (mid)", DETAIL("%08x%08x -> %08x%08x", hi, lo, fw_param_word(12), fw_param_word(11)));
}

static void t7_mr(void) {
    begin("T7-06", "mr: meta sent on request; essential mode after pu payloadMode");
    t7_ready(); sim_run_ms(20000);
    int m0 = count_meta();
    const sim_pub_t *r = t7_cmd(6001, "{\"ty\":\"mr\",\"cid\":6001}"); sim_run_ms(10000);
    CHECKF(t7_ok(r), "mr answered ok:true", t7_p(r));
    CHECKF(count_meta() == m0 + 1, "exactly one more meta delivered", DETAIL("%d -> %d", m0, count_meta()));
    t7_cmd(6002, "{\"ty\":\"pu\",\"cid\":6002,\"sendMeta\":false}");
    int m1 = count_meta();
    t7_cmd(6003, "{\"ty\":\"mr\",\"cid\":6003}"); sim_run_ms(10000);
    printf("  %-11s mr with sendMeta=false  -> %d meta delivered\n", "info", count_meta() - m1);
}

/* ---------------------------------------------------------------- qos / lb */
static void t7_qos_forms(void) {
    begin("T7-07", "qos: the three documented message forms");
    t7_ready();
    const sim_pub_t *r = t7_cmd(2001, "{\"ty\":\"qos\",\"cid\":2001,\"data\":0}");
    CHECKF(t7_ok(r) && t7_has(r, "\"qos\":0"), "data as a bare number", t7_p(r));
    r = t7_cmd(2002, "{\"ty\":\"qos\",\"cid\":2002,\"qos\":2}");
    CHECKF(t7_ok(r) && t7_has(r, "\"qos\":2"), "qos key at the root (2)", t7_p(r));
    r = t7_cmd(2003, "{\"ty\":\"qos\",\"cid\":2003,\"qos\":1}");
    CHECKF(t7_ok(r) && t7_has(r, "\"qos\":1"), "key at the root", t7_p(r));
    r = t7_cmd(2004, "{\"ty\":\"qos\",\"cid\":2004,\"qos\":-1}");
    CHECKF(t7_nok(r) && t7_has(r, "\"qos\":1"), "-1 rejected, value kept", t7_p(r));
}

static void t7_lb(void) {
    begin("T7-08", "lb: power cap clamps a running zone, blocks higher levels, and expires");
    new_device(); on_and_connect(); sim_run_ms(8000);
    sim_post(fw_set_power, 9); sim_run_ms(3000);
    int p0 = fw_plate_power(0);
    CHECKF(p0 > 0, "left plate cooking at level 9", DETAIL("power %d", p0));
    const sim_pub_t *r = t7_cmd(3001, "{\"ty\":\"lb\",\"cid\":3001,\"maxPower\":5,\"duration\":120}");
    CHECKF(t7_ok(r), "lb accepted", t7_p(r));
    int p1 = fw_plate_power(0);
    CHECKF(p1 > 0 && p1 < p0, "running zone clamped down at once", DETAIL("power %d -> %d", p0, p1));
    sim_post(fw_set_power, 9); sim_run_ms(2000);
    int p2 = fw_plate_power(0);
    CHECKF(p2 == p1, "level 9 pressed during the cap: stays at the cap", DETAIL("power %d", p2));
    sim_run_ms(130000);
    sim_post(fw_set_power, 9); sim_run_ms(2000);
    int p3 = fw_plate_power(0);
    CHECKF(p3 == p0, "after the 120 s window level 9 is allowed again", DETAIL("power %d (uncapped %d)", p3, p0));
    r = t7_cmd(3003, "{\"ty\":\"lb\",\"cid\":3003,\"data\":8}");
    CHECKF(t7_ok(r), "lb with a bare number (default 60 s)", t7_p(r));
    int p4 = fw_plate_power(0);
    sim_run_ms(70000); sim_post(fw_set_power, 9); sim_run_ms(2000);
    CHECKF(p4 < p0 && fw_plate_power(0) == p0, "default duration: capped, then free again after about 60 s", DETAIL("power %d during, %d after", p4, fw_plate_power(0)));
    r = t7_cmd(3004, "{\"ty\":\"lb\",\"cid\":3004,\"maxPower\":11}");
    CHECKF(t7_nok(r), "maxPower 11 rejected", t7_p(r));
    r = t7_cmd(3005, "{\"ty\":\"lb\",\"cid\":3005,\"maxPower\":5,\"duration\":-5}");
    CHECKF(t7_nok(r), "negative duration rejected", t7_p(r));
}

/* ---------------------------------------------------------------- gr */
static void t7_gr(void) {
    begin("T7-09", "gr: accepted while cooking, runs only 5 s after stove OFF, modem power-cycled, reconnects");
    t7_ready();
    S->m_power_offs = 0; S->m_power_ons = 0;
    int resets0 = S->resets;
    const sim_pub_t *r = t7_cmd(9009, "{\"ty\":\"gr\",\"cid\":9009}");
    CHECKF(t7_ok(r) && !t7_has(r, "\"params\""), "ok:true at once, no params", t7_p(r));
    sim_run_ms(60000);
    CHECKF(S->m_power_offs == 0 && fw_state() == ST_COOKING && connected(), "nothing happens while cooking (60 s)", DETAIL("modem power-offs %u, state %d", S->m_power_offs, fw_state()));
    add_sessions(2); sim_run_ms(30000);                /* 1.1.4: uploaded while cooking */
    int up_on = delivered_sessions(NULL);
    S->salt = 100000; add_sessions(2);
    sim_post(fw_press_onoff, 0); uint32_t off_ms = S->now_ms;   /* within payloadDelay: these 2 stay stored */
    sim_run_ms(90000);
    uint32_t dt = S->m_power_off_ms - off_ms;
    CHECKF(S->m_power_offs == 1 && S->m_powered, "modem powered off once and back on", DETAIL("offs %u, ons %u, powered %d", S->m_power_offs, S->m_power_ons, S->m_powered));
    CHECKF(S->m_power_offs == 1 && dt >= 5000, "not before 5 s in OFF", DETAIL("%u ms after OFF", dt));
    CHECKF(up_on == 2, "sessions stored while cooking were uploaded while on", DETAIL("delivered %d", up_on));
    CHECKF(fw_session_count() == 3, "blocks stored at OFF (2 + the cook closed at OFF) kept through the modem reboot", DETAIL("stored %d", fw_session_count()));
    CHECKF(S->resets == resets0 && S->hardfaults == 0, "no MCU reset, no fault", DETAIL("resets %d -> %d", resets0, S->resets));
    sim_run_ms(60000);
    CHECKF(S->m_power_offs == 1, "runs once only (request cleared)", DETAIL("offs %u", S->m_power_offs));
    CHECKF(on_and_connect(), "next stove ON reconnects to MQTT", "");
    sim_run_ms(30000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 5, "kept blocks uploaded after the reconnect", DETAIL("stored %d, delivered %d", fw_session_count(), delivered_sessions(NULL)));
}

static int t7_cook_written(void) { return sim_count_pubs("\"Cook\":", 0) >= 1; }
static void t7_gr_waits_for_upload(void) {
    begin("T7-10", "gr: waits for a cook publish that is already written and still waiting for its PUBACK");
    new_device(); on_and_connect(); sim_run_ms(8000);   /* Idle: no cook block of its own at OFF */
    S->m_power_offs = 0;
    const sim_pub_t *r = t7_cmd(9020, "{\"ty\":\"gr\",\"cid\":9020}");
    CHECKF(t7_ok(r), "gr queued", t7_p(r));
    S->ack_delay_ms = 25000;                       /* the PUBACK takes 25 s */
    add_sessions(3);
    sim_run_until(t7_cook_written, 30000);
    uint32_t pub_ms = S->now_ms;
    sim_post(fw_press_onoff, 0);                   /* off while that publish waits */
    sim_run_ms(120000);
    S->ack_delay_ms = 0;
    CHECKF(S->m_power_offs == 1, "gr ran", DETAIL("offs %u", S->m_power_offs));
    CHECKF(S->m_power_offs == 1 && S->m_power_off_ms >= pub_ms + 25000, "modem not rebooted before the PUBACK arrived",
           DETAIL("reboot %u ms after the publish (PUBACK at 25000 ms)", S->m_power_off_ms - pub_ms));
    CHECKF(fw_session_count() + delivered_sessions(NULL) == 3, "no session lost to the modem reboot", DETAIL("stored %d, delivered %d", fw_session_count(), delivered_sessions(NULL)));
}

/* ---------------------------------------------------------------- fr */
/* kept in S: a firmware reset restores every static in this binary, tests included */
#define t7_key (S->t_scratch)
#define t7_reset_seen_base (S->t_scratch[4])
static void t7_save_key(void) { for (int i = 0; i < 4; i++) t7_key[i] = sim_flash_word(0x2C04 + 4 * i); }
static int t7_key_same(void) { for (int i = 0; i < 4; i++) if (t7_key[i] != sim_flash_word(0x2C04 + 4 * i)) return 0; return 1; }
static int t7_reset_seen(void) { return S->resets > (int)t7_reset_seen_base; }

static void t7_fr(void) {
    begin("T7-11", "fr: queued while cooking; at OFF erases all blocks, default params, keeps serial/key/ICCID fold, MCU reset");
    t7_ready();
    const sim_pub_t *r = t7_cmd(9101, "{\"ty\":\"pu\",\"cid\":9101,\"keepAlive\":300,\"payloadMode\":\"essential\",\"numCookBlock\":5}");
    CHECKF(t7_ok(r), "non-default parameters set", t7_p(r));
    uint32_t serial = sim_flash_word(0x2C00), lo = fw_param_word(11), hi = fw_param_word(12); t7_save_key();
    r = t7_cmd(9010, "{\"ty\":\"fr\",\"cid\":9010}");
    CHECKF(t7_ok(r) && !t7_has(r, "\"params\""), "ok:true at once", t7_p(r));
    int resets0 = S->resets;
    S->m_pub_mode = PUB_FAIL_URC;                  /* uploads fail: blocks stay in flash until fr erases them */
    add_sessions(3);
    sim_run_ms(30000);
    CHECKF(fw_state() == ST_COOKING && S->resets == resets0, "cooking not interrupted", DETAIL("state %d, resets %d", fw_state(), S->resets - resets0));
    sim_post(fw_debug, 1);
    sim_post(fw_press_onoff, 0); uint32_t off_ms = S->now_ms;
    t7_reset_seen_base = (uint32_t)resets0;
    int reset = sim_run_until(t7_reset_seen, 300000);
    uint32_t dt = S->now_ms - off_ms;
    CHECKF(reset, "MCU reset after stove OFF", DETAIL("%u ms after OFF", dt));
    CHECKF(reset && dt >= 5000, "not before 5 s in OFF", DETAIL("%u ms", dt));
    S->m_pub_mode = PUB_ACK;
    sim_run_ms(3000);
    CHECKF(fw_session_count() == 0, "all stored blocks erased (including not-uploaded ones)", DETAIL("stored %d", fw_session_count()));
    CHECKF(sim_flash_word(0x2C00) == serial, "serial ID unchanged", DETAIL("%u", sim_flash_word(0x2C00)));
    CHECKF(t7_key_same(), "secret key unchanged", DETAIL("%08x.. -> %08x..", t7_key[0], sim_flash_word(0x2C04)));
    CHECKF(fw_param_word(11) == lo && fw_param_word(12) == hi, "ICCID fold (mid) unchanged", "");
    CHECKF(sim_flash_word(0x2C20) == 600, "keepAlive back to 600 in flash", DETAIL("%u", sim_flash_word(0x2C20)));
    CHECKF(!sim_log_has("fr: serial/key changed") && !sim_log_has("fr: erase "), "no fr error logged", "");
    CHECKF(S->hardfaults == 0, "no fault", "");
    int m0 = count_meta();
    on_and_connect(); sim_run_ms(30000);
    CHECKF(count_meta() == m0 + 1, "boot meta sent once after the reset", DETAIL("%d", count_meta() - m0));
    r = t7_cmd(9012, "{\"ty\":\"rp\",\"cid\":9012}");
    CHECKF(t7_has(r, DEF_PARAMS), "rp shows the defaults", t7_p(r));
    sim_run_ms(60000);
    CHECKF(S->resets == resets0 + 1, "fr ran once only", DETAIL("resets +%d", S->resets - resets0));
}

static void t7_fr_dropped_by_reset(void) {
    begin("T7-12", "fr: a power cut before stove OFF drops the queued request (RAM only)");
    t7_ready();
    t7_cmd(9201, "{\"ty\":\"pu\",\"cid\":9201,\"keepAlive\":300}");
    const sim_pub_t *r = t7_cmd(9202, "{\"ty\":\"fr\",\"cid\":9202}");
    CHECKF(t7_ok(r), "fr queued", t7_p(r));
    S->m_pub_mode = PUB_FAIL_URC;                  /* keep the sessions in flash */
    add_sessions(2);
    sim_power_cycle(); sim_run_ms(2000);
    int resets0 = S->resets;
    stove_on(); sim_run_ms(10000); sim_post(fw_press_onoff, 0); sim_run_ms(30000);
    S->m_pub_mode = PUB_ACK;
    CHECKF(S->resets == resets0, "no factory reset after the power cut", DETAIL("resets +%d", S->resets - resets0));
    CHECKF(fw_session_count() == 2 && sim_flash_word(0x2C20) == 300, "blocks and parameters kept", DETAIL("stored %d, ka %u", fw_session_count(), sim_flash_word(0x2C20)));
}

static void t7_gr_then_fr(void) {
    begin("T7-13", "gr + fr queued together: gr runs first, then fr");
    t7_ready();
    sim_post(fw_debug, 1);
    t7_cmd(9301, "{\"ty\":\"fr\",\"cid\":9301}");
    t7_cmd(9302, "{\"ty\":\"gr\",\"cid\":9302}");
    S->m_power_offs = 0; int resets0 = S->resets;
    sim_log_clear();
    sim_post(fw_press_onoff, 0);
    t7_reset_seen_base = (uint32_t)resets0; sim_run_until(t7_reset_seen, 300000);
    const char *g = strstr(S->log, "gr: GSM reboot"), *f = strstr(S->log, "fr: factory reset");
    CHECKF(S->m_power_offs == 1 && S->resets == resets0 + 1, "both ran", DETAIL("modem power-offs %u, MCU resets +%d", S->m_power_offs, S->resets - resets0));
    CHECKF(g && f && g < f, "gr before fr", DETAIL("gr %s, fr %s", g ? "logged" : "missing", f ? "logged" : "missing"));
}

static void t7_fw_then_fr(void) {
    begin("T7-14", "fw + fr queued: the update runs, fr is dropped by the bootloader hand-over");
    uint32_t len; uint8_t *hex = make_hex(&len, 1);
    new_device(); on_and_connect(); sim_run_ms(8000);   /* Idle, no cook: the store stays empty so the update may run */
    t7_cmd(9401, "{\"ty\":\"pu\",\"cid\":9401,\"keepAlive\":300}");
    modem_serve_file("fw.hex", hex, len); free(hex);
    modem_inject_downlink("{\"ty\":\"fw\",\"cid\":9402,\"data\":\"https://ota.example/fw.hex\",\"xapi\":0}"); sim_run_ms(5000);
    t7_cmd(9403, "{\"ty\":\"fr\",\"cid\":9403}");
    sim_post(fw_debug, 1); sim_log_clear();
    sim_post(fw_press_onoff, 0);
    sim_run_until(iap_entered, 240000);
    CHECKF(S->iap_entries == 1 && S->iap_file_complete, "update handed over to the bootloader", DETAIL("entries %d", S->iap_entries));
    CHECKF(!sim_log_has("fr: factory reset"), "fr did not run first", "");
    CHECKF(sim_flash_word(0x2C20) == 300, "parameters untouched", DETAIL("ka %u", sim_flash_word(0x2C20)));
}

/* ---------------------------------------------------------------- doc section 8 caveats */
static void t7_caveats(void) {
    begin("T7-15", "Documented caveats (doc section 8): still behaving as written?");
    t7_ready();
    const sim_pub_t *r = t7_cmd(7001, "{\"ty\":\"pu\",\"cid\":7001,\"keepAlive\":300,\"numCookBlock\":20}");
    /* 1.1.4 (2026-12-17, PU-01): pu is all-or-nothing; a rejected pu leaves RAM as it was. */
    FIXEDF(t7_nok(r) && t7_has(r, "\"ka\":600"), "8.1 failed pu leaves nothing applied in RAM", t7_p(r));
    r = t7_cmd(7002, "{\"ty\":\"rp\",\"cid\":7002}");
    CHECKF(t7_has(r, "\"ka\":600"), "8.1 rp rolls RAM back to the stored value", t7_p(r));
    r = t7_cmd(7003, "{\"ty\":\"pu\",\"cid\":7003,\"metaIntervalS\":100,\"metaFreqHz\":0.5}");
    KNOWN(t7_has(r, "\"mpi\":2,"), "8.3 metaFreqHz overrides metaIntervalS (0.5 Hz -> 2 s)", t7_p(r));
    int m0 = count_meta();
    r = t7_cmd(7004, "{\"ty\":\"pu\",\"cid\":7004,\"metaFreqHz\":2}");
    sim_run_ms(60000);
    /* 1.1.4 (2026-12-15): metaFreqHz is limited to (0, 1]; 2 Hz used to set the interval to 0 s (13 metas in 66 s). */
    FIXEDF(t7_nok(r) && t7_has(r, "\"mpi\":2,"), "8.2 metaFreqHz 2 rejected, interval unchanged (still 2 s from 7003)", t7_p(r));
    (void)m0;
    t7_cmd(7005, "{\"ty\":\"rd\",\"cid\":7005}");
    r = t7_cmd(7006, "{\"ty\":\"pu\",\"cid\":7006,\"qos\":\"abc\"}");
    /* 1.1.4 (2026-12-17, PU-02): integers must be whole numbers or digit strings; no atoi / truncation. */
    FIXEDF(t7_nok(r) && t7_has(r, "\"qos\":1"), "8.4 non-numeric string rejected (\"abc\", qos stays 1)", t7_p(r));
    r = t7_cmd(7007, "{\"ty\":\"pu\",\"cid\":7007,\"keepAlive\":600.9}");
    FIXEDF(t7_nok(r) && t7_has(r, "\"ka\":600,"), "8.4 fractional number rejected (600.9)", t7_p(r));
    r = t7_cmd(7008, "{\"ty\":\"pu\",\"cid\":7008,\"persistentFlag\":0}");
    KNOWN(t7_ok(r), "8.5 persistentFlag with its current value returns ok:true", t7_p(r));
}
#endif
