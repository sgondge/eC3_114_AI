/* ================================================================ T11: data storage, publishing, retrieval and erasing */
#ifndef VARIANT_BASELINE
#include "cJSON.h"
#include <math.h>

static const char *t11_str(cJSON *o, const char *k) { cJSON *v = cJSON_GetObjectItem(o, k); return (v && v->type == cJSON_String) ? v->valuestring : NULL; }
static double t11_num(cJSON *o, const char *k) { cJSON *v = cJSON_GetObjectItem(o, k); return (v && v->type == cJSON_Number) ? v->valuedouble : -1e9; }
static int t11_count(const char *hay, const char *needle) { int n = 0; while ((hay = strstr(hay, needle)) != NULL) { n++; hay++; } return n; }
static void t11_factory(void) { if (!stove_off()) { sim_post(fw_key, EV_ONOFF); sim_run_ms(500); } sim_post(fw_key, EV_0B); sim_run_ms(4500); }
static const char *t11_cli(const char *line) { sim_log_clear(); fw_cli(line); sim_run_ms(1500); return S->log; }

/* ---------------------------------------------------------------- storage */
static void t11_record_fields(void) {
    begin("T11-01", "Stored record: pan, start/end time, level, measured current and voltage");
    offline_device(1); S->ag = 4.1f;   /* 4.00 A has a zero fraction byte, which main.c reads as 0 A (see T11-17) */
    key(EV_ONOFF); key(EV_K0 + 4); sim_run_ms(40000); key(EV_K0 + 7); sim_run_ms(25000); key(EV_K0);
    float ag = 0, vg = 0; fw_record(0, NULL, NULL, NULL, &ag, &vg);
    CHECKF(fw_session_count() == 2, "2 records", DETAIL("stored %d", fw_session_count()));
    CHECKF(rec_pan(0) == 'L' && rec_pwr(0) == 4 && rec_secs(0) >= 39 && rec_secs(0) <= 41, "record 0: L, level 4, 40 s", DETAIL("%c %d %d s", rec_pan(0), rec_pwr(0), rec_secs(0)));
    CHECKF(rec_pan(1) == 'L' && rec_pwr(1) == 7 && rec_secs(1) >= 24 && rec_secs(1) <= 26, "record 1: L, level 7, 25 s", DETAIL("%c %d %d s", rec_pan(1), rec_pwr(1), rec_secs(1)));
    CHECKF(ag > 4.0f && ag < 4.2f && vg > 220.0f && vg < 240.0f, "average current and voltage from the power board (4.1 A, 230 V)", DETAIL("Ag %.2f A, Vg %.1f V", ag, vg));
}

static void t11_persistence(void) {
    begin("T11-02", "Records survive 3 power cycles unchanged");
    offline_device(1); key(EV_ONOFF);
    for (int i = 1; i <= 5; i++) { key(EV_K0 + i); sim_run_ms(10000); }
    key(EV_K0);
    long on0[5], off0[5]; int p0[5];
    for (int i = 0; i < 5; i++) fw_record(i, &on0[i], &off0[i], &p0[i], NULL, NULL);
    for (int k = 0; k < 3; k++) { sim_power_cycle(); sim_run_ms(3000); }
    int same = fw_session_count() == 5;
    for (int i = 0; i < 5 && same; i++) { long a, b; int p; fw_record(i, &a, &b, &p, NULL, NULL); if (a != on0[i] || b != off0[i] || p != p0[i]) same = 0; }
    CHECKF(same, "5 records identical after 3 power cycles", DETAIL("stored %d", fw_session_count()));
}

static void t11_flash_regions(void) {
    begin("T11-03", "Flash: the application never erases or writes the bootloader or its own code; the serial/key page only for parameter changes");
    new_device(); on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(2000);
    uint32_t p11 = S->page_erases[11];
    for (int c = 0; c < 20; c++) { S->salt = c * 100000; add_sessions(2); sim_run_ms(40000); }
    sim_post(fw_press_onoff, 0); sim_run_ms(10000);
    for (int c = 0; c < 10; c++) { stove_on(); sim_run_ms(5000); sim_post(fw_key, EV_K0 + 3); sim_run_ms(20000); sim_post(fw_press_onoff, 0); sim_run_ms(10000); }
    int iap = 0, ap = 0;
    for (int pg = 0; pg < 11; pg++) iap += S->page_erases[pg] + S->page_programs[pg];
    for (int pg = 12; pg < 96; pg++) ap += S->page_erases[pg] + S->page_programs[pg];
    CHECKF(iap == 0, "bootloader area 0x0000-0x2BFF untouched", DETAIL("%d erase/program ops", iap));
    CHECKF(ap == 0, "application code area 0x3000-0x17FFF untouched", DETAIL("%d erase/program ops", ap));
    CHECKF(S->page_erases[11] == p11, "serial/key/params page (0x2C00) not erased by cooking and uploads", DETAIL("%u erases during 50 sessions", S->page_erases[11] - p11));
    uint32_t mx = 0; int mp = 0; for (int pg = 96; pg < 128; pg++) if (S->page_erases[pg] > mx) { mx = S->page_erases[pg]; mp = pg; }
    printf("  %-11s most-erased page 0x%05X: %u erases for about 50 sessions (count page 0x18C00: %u)\n", "info", mp * 1024, mx, S->page_erases[99]);
    CHECKF(S->page_programs[100] > 0, "sessions start at 0x19000 (store address unchanged)", "");
}

/* ---------------------------------------------------------------- publishing */
static void t11_all_json(void) {
    begin("T11-04", "Every published payload is valid JSON with the fields the spec lists for its type");
    new_device(); on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(2000);
    add_sessions(4); sim_post(fw_add_errors, 3); sim_run_ms(60000);
    t7_cmd(11401, "{\"ty\":\"rp\",\"cid\":11401}");
    t7_cmd(11402, "{\"ty\":\"pu\",\"cid\":11402,\"payloadMode\":\"essential\"}");
    S->salt = 100000; add_sessions(3); sim_run_ms(60000);
    int bad = 0, n[5] = {0}; char why[200] = "";
    for (uint32_t i = 0; i < S->npub; i++) {
        cJSON *r = cJSON_Parse(S->pubs[i].payload);
        if (!r) { bad++; snprintf(why, sizeof why, "not JSON: %.80s", S->pubs[i].payload); continue; }
        cJSON *dev = cJSON_GetObjectItem(r, "devID");
        int ok = dev && t11_str(dev, "sn") && !strcmp(t11_str(dev, "sn"), "542530001");
        if (cJSON_GetObjectItem(r, "stat")) { n[0]++; ok = ok && t11_str(dev, "FW") && t11_str(dev, "pt") && t11_str(dev, "mc") && t11_str(dev, "sid") && t11_str(dev, "loc") && t11_num(r, "ts") > 1.7e9 && t11_str(r, "mid"); }
        else if (cJSON_GetObjectItem(r, "Cook")) { n[1]++; ok = ok && t11_num(r, "ts") > 1.7e9 && t11_str(r, "mid") && cJSON_GetArraySize(cJSON_GetObjectItem(r, "Cook")) > 0; }
        else if (cJSON_GetObjectItem(r, "CookAgg")) { n[2]++; ok = ok && t11_str(r, "mid") && t11_num(cJSON_GetObjectItem(r, "CookAgg"), "count") > 0; }
        else if (cJSON_GetObjectItem(r, "errC")) { n[3]++; ok = ok && t11_str(r, "mid") && cJSON_GetArraySize(cJSON_GetObjectItem(r, "errC")) > 0; }
        else if (cJSON_GetObjectItem(r, "cid")) { n[4]++; ok = cJSON_GetObjectItem(r, "ok") != NULL && !strncmp(S->pubs[i].topic, "resp/542530001", 14); }
        if (!ok) { bad++; snprintf(why, sizeof why, "fields: %.100s", S->pubs[i].payload); }
        if (!cJSON_GetObjectItem(r, "cid") && strcmp(S->pubs[i].topic, "usage-raw-data-topic-prod")) { bad++; snprintf(why, sizeof why, "topic %s", S->pubs[i].topic); }
        cJSON_Delete(r);
    }
    CHECKF(bad == 0 && n[0] && n[1] && n[2] && n[3] && n[4], "all payloads parse and carry their fields (meta, Cook, CookAgg, errC, response)",
           DETAIL("%u payloads (meta %d, Cook %d, CookAgg %d, errC %d, resp %d), %d bad %s", S->npub, n[0], n[1], n[2], n[3], n[4], bad, why));
}

static void t11_meta_fields(void) {
    begin("T11-05", "Meta: serial, FW, plates, ICCID, location from the network, time, battery, counters");
    new_device(); on_and_connect(); sim_run_ms(60000);
    const sim_pub_t *m = sim_last_pub("\"stat\":");
    cJSON *r = m ? cJSON_Parse(m->payload) : NULL; cJSON *dev = r ? cJSON_GetObjectItem(r, "devID") : NULL; cJSON *st = r ? cJSON_GetObjectItem(r, "stat") : NULL;
    CHECKF(dev && !strcmp(t11_str(dev, "sid") ? t11_str(dev, "sid") : "", "89457300000000012345") && !strcmp(t11_str(dev, "pt") ? t11_str(dev, "pt") : "", "1"), "ICCID and plate count", m ? m->payload : "no meta");
    CHECKF(dev && t11_str(dev, "loc") && strstr(t11_str(dev, "loc"), "12.97") && strstr(t11_str(dev, "loc"), "77.59"), "location from AT+CLBS (12.9716, 77.5946)", DETAIL("loc \"%s\"", dev && t11_str(dev, "loc") ? t11_str(dev, "loc") : "?"));
    double ts = r ? t11_num(r, "ts") : 0; double now = (double)S->m_epoch + S->now_ms / 1000.0;
    CHECKF(ts > now - 120 && ts < now + 5, "ts is the current network time", DETAIL("ts %.0f, network %.0f", ts, now));
    const char *bat = st ? t11_str(st, "BatV") : NULL; const char *stl = st ? t11_str(st, "STL") : NULL;
    CHECKF(bat && strchr(bat, 'X') && atof(bat) > 2.5 && atof(bat) < 3.8, "BatV is \"<volts>X<charging>\" for a LiFePO4 cell", DETAIL("BatV \"%s\"", bat ? bat : "?"));
    CHECKF(stl && t11_count(stl, "X") == 2 && st && t11_str(st, "stvcnt"), "STL \"<connects>X<timers>X<locks>\" and stvcnt present", DETAIL("STL \"%s\"", stl ? stl : "?"));
    if (r) cJSON_Delete(r);
}

static void t11_cook_math(void) {
    begin("T11-06", "Cook payload: watts from the level table, pwrC = W x s / 3600, Pg from measured A x V");
    new_device(); S->ag = 4.1f; on_and_connect(); sim_run_ms(20000);
    sim_post(fw_key, EV_K0 + 2); sim_run_ms(36000); sim_post(fw_key, EV_K0 + 8); sim_run_ms(45000); sim_post(fw_key, EV_K0);
    sim_run_ms(60000);
    const sim_pub_t *c = sim_last_pub("\"Cook\":");
    cJSON *r = c ? cJSON_Parse(c->payload) : NULL; cJSON *a = r ? cJSON_GetObjectItem(r, "Cook") : NULL;
    int ok2 = 0, ok8 = 0; char d[300] = "";
    for (int i = 0; a && i < cJSON_GetArraySize(a); i++) {
        cJSON *e = cJSON_GetArrayItem(a, i); double s = t11_num(e, "offT") - t11_num(e, "onT"), w = t11_num(e, "pwr"), pc = t11_num(e, "pwrC"), pg = t11_num(e, "Pg");
        double pg_ref = 4.1 * 230.0 * s / 3600.0;
        snprintf(d + strlen(d), sizeof d - strlen(d), "[%s %.0f s %.0f W pwrC %.2f Pg %.2f] ", t11_str(e, "pan"), s, w, pc, pg);
        if (w == 400 && fabs(pc - w * s / 3600.0) < 0.06 && fabs(pg - pg_ref) < 0.6) ok2 = 1;
        if (w == 1500 && fabs(pc - w * s / 3600.0) < 0.06 && fabs(pg - pg_ref) < 0.6) ok8 = 1;
    }
    CHECKF(ok2 && ok8, "level 2 = 400 W and level 8 = 1500 W, energies consistent", d[0] ? d : (c ? c->payload : "no cook publish"));
    if (r) cJSON_Delete(r);
}

static void t11_dual_watts(void) {
    begin("T11-07", "Dual plate: watts from the dual table (level 3 = 500 W), boost = 1650 W");
    sim_factory_new_device(SERIAL); S->plates = 2; sim_run_ms(3000);
    on_and_connect(); sim_run_ms(20000);
    sim_post(fw_key, EV_L); sim_post(fw_key, EV_K0 + 3); sim_run_ms(30000);
    sim_post(fw_key, EV_BOOST); sim_run_ms(30000); sim_post(fw_key, EV_BOOST); sim_run_ms(10000); sim_post(fw_key, EV_K0);
    sim_run_ms(90000);
    int w500 = 0, w1650 = 0;
    for (uint32_t i = 0; i < S->npub; i++) { if (strstr(S->pubs[i].payload, "\"pwr\":500,")) w500 = 1; if (strstr(S->pubs[i].payload, "\"pwr\":1650,")) w1650 = 1; }
    CHECKF(w500 && w1650, "500 W and 1650 W sessions published", DETAIL("500 W %s, 1650 W %s", w500 ? "yes" : "no", w1650 ? "yes" : "no"));
}

static void t11_ncb(void) {
    begin("T11-08", "numCookBlock 1, 5 and 10: 10 blocks go out as 10, 2 and 1 messages, each complete JSON");
    static const int ncb[3] = {1, 5, 10}, want[3] = {10, 2, 1};
    for (int k = 0; k < 3; k++) {
        new_device(); on_and_connect(); sim_run_ms(15000);
        char cmd[80]; snprintf(cmd, sizeof cmd, "{\"ty\":\"pu\",\"cid\":%d,\"numCookBlock\":%d}", 11800 + k, ncb[k]);
        t7_cmd(11800 + k, cmd);
        sim_post(fw_set_power, 5); sim_run_ms(2000);
        uint32_t n0 = S->npub; add_sessions(10); sim_run_ms(120000);
        int msgs = 0, entries = 0, bad = 0;
        for (uint32_t i = n0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "\"Cook\":")) {
            cJSON *r = cJSON_Parse(S->pubs[i].payload); if (!r) { bad++; continue; }
            msgs++; entries += cJSON_GetArraySize(cJSON_GetObjectItem(r, "Cook")); cJSON_Delete(r);
        }
        char what[100]; snprintf(what, sizeof what, "ncb %d: %d message(s), 10 entries, store empty", ncb[k], want[k]);
        CHECKF(msgs == want[k] && entries == 10 && bad == 0 && fw_session_count() == 0, what, DETAIL("%d messages, %d entries, %d not JSON, stored %d", msgs, entries, bad, fw_session_count()));
    }
}

static void t11_essential_math(void) {
    begin("T11-09", "Essential aggregate: count, total seconds, average watts and pwrC match the stored blocks");
    new_device(); on_and_connect(); sim_run_ms(15000);
    t7_cmd(11901, "{\"ty\":\"pu\",\"cid\":11901,\"payloadMode\":\"essential\"}");
    sim_post(fw_set_power, 5); sim_run_ms(2000);
    long secs = 0; double wsum = 0, pc = 0;
    static const int W1[11] = {0, 300, 400, 600, 700, 900, 1100, 1300, 1500, 1600, 0};
    for (int c = 0; c < 4; c++) { int s = 300 + (c % 7) * 10, lv = 1 + (c % 9); secs += s; wsum += W1[lv]; pc += W1[lv] * s / 3600.0; }
    add_sessions(4); sim_run_ms(60000);
    const sim_pub_t *g = sim_last_pub("CookAgg");
    cJSON *r = g ? cJSON_Parse(g->payload) : NULL; cJSON *a = r ? cJSON_GetObjectItem(r, "CookAgg") : NULL;
    CHECKF(a && t11_num(a, "count") == 4 && t11_num(a, "totalSecs") == secs && fabs(t11_num(a, "avgPwrW") - wsum / 4) < 0.6 && fabs(t11_num(a, "pwrC") - pc) < 0.1,
           "matches", DETAIL("expected count 4, %ld s, %.2f W, pwrC %.2f; got %s", secs, wsum / 4, pc, g ? g->payload : "none"));
    CHECKF(fw_session_count() == 0, "store empty after the PUBACK", DETAIL("stored %d", fw_session_count()));
    if (r) cJSON_Delete(r);
}

static void t11_errors(void) {
    begin("T11-10", "Error payload: one entry per error with time and code; cleared only after its PUBACK");
    new_device(); on_and_connect(); sim_run_ms(15000);
    S->m_pub_mode = PUB_LOST_ACK;
    sim_post(fw_add_errors, 3); sim_run_ms(60000);
    CHECKF(fw_nerr() == 3, "PUBACK lost: errors kept", DETAIL("nerr %u", fw_nerr()));
    S->m_pub_mode = PUB_ACK; sim_run_ms(15 * 60000);
    const sim_pub_t *e = sim_last_pub("\"errC\":");
    cJSON *r = e ? cJSON_Parse(e->payload) : NULL; cJSON *a = r ? cJSON_GetObjectItem(r, "errC") : NULL;
    int good = a && cJSON_GetArraySize(a) == 3;
    for (int i = 0; good && i < 3; i++) { cJSON *x = cJSON_GetArrayItem(a, i); if (!t11_str(x, "ts") || !t11_str(x, "err") || atol(t11_str(x, "ts")) < 1735689600L) good = 0; }
    CHECKF(good && fw_nerr() == 0, "3 entries {ts, err}, cleared after the PUBACK", DETAIL("nerr %u, %s", fw_nerr(), e ? e->payload : "none"));
    if (r) cJSON_Delete(r);
}

static void t11_cem_switches(void) {
    begin("T11-11", "sendCookingSessions / sendErrors off: nothing of that kind published and nothing deleted");
    new_device(); on_and_connect(); sim_run_ms(15000);
    t7_cmd(11111, "{\"ty\":\"pu\",\"cid\":11111,\"sendCookingSessions\":false,\"sendErrors\":false}");
    sim_post(fw_set_power, 5); sim_run_ms(2000);
    add_sessions(4); sim_post(fw_add_errors, 3); sim_run_ms(5 * 60000);   /* on_demand sends errors in batches of 3 */
    CHECKF(count_cook() == 0 && sim_count_pubs("\"errC\":", 0) == 0, "no Cook and no errC published", DETAIL("cook %d, errC %d", count_cook(), sim_count_pubs("\"errC\":", 0)));
    CHECKF(fw_session_count() == 4 && fw_nerr() == 3, "blocks and errors kept", DETAIL("stored %d, nerr %u", fw_session_count(), fw_nerr()));
    t7_cmd(11112, "{\"ty\":\"pu\",\"cid\":11112,\"sendCookingSessions\":true,\"sendErrors\":true}");
    sim_run_ms(3 * 60000);
    CHECKF(fw_session_count() == 0 && fw_nerr() == 0, "switched back on: everything goes up", DETAIL("stored %d, nerr %u", fw_session_count(), fw_nerr()));
}

/* ---------------------------------------------------------------- retrieval (factory CLI) */
static void t11_cli_read(void) {
    begin("T11-12", "Factory CLI read-outs: cook -n, cook -m, cook -p, meta -s, meta -i");
    offline_device(1); key(EV_ONOFF);
    for (int i = 1; i <= 5; i++) { key(EV_K0 + i); sim_run_ms(10000); }
    key(EV_K0);
    t11_factory();
    CHECKF(fw_state() == SS_FACTORY, "factory mode", DETAIL("state %d", fw_state()));
    const char *o = t11_cli("cook -n");
    CHECKF(strstr(o, "Cooking sessions stored in EEPROM: 5") != NULL, "cook -n prints 5", "");
    char mx[80]; snprintf(mx, sizeof mx, "Max cooking sessions flash can store: %d", fw_max_sessions());
    o = t11_cli("cook -m");
    CHECKF(strstr(o, mx) != NULL, "cook -m prints the capacity", mx);
    o = t11_cli("cook -p");
    int entries = t11_count(o, "{\"pan\":");
    int lv_ok = 1; for (int l = 1; l <= 5; l++) { static const int W[] = {0, 300, 400, 600, 700, 900}; char k[24]; snprintf(k, sizeof k, "\"pwr\":%d,", W[l]); if (!strstr(o, k)) lv_ok = 0; }
    CHECKF(entries == 5 && lv_ok, "cook -p prints all 5 blocks with their watts", DETAIL("%d entries", entries));
    CHECKF(strstr(o, "Type y to confirm") != NULL, "cook -p asks before erasing", "");
    t11_cli("n");
    CHECKF(fw_session_count() == 5, "answer n: nothing erased", DETAIL("stored %d", fw_session_count()));
    o = t11_cli("meta -s");
    CHECKF(strstr(o, "542530001") != NULL, "meta -s prints the serial", DETAIL("output \"%.80s\"", o));
}

/* ---------------------------------------------------------------- erasing */
static void t11_cli_erase(void) {
    begin("T11-13", "CLI erase needs cook -p then y; any other input cancels; y on its own does nothing");
    offline_device(1); key(EV_ONOFF);
    for (int i = 1; i <= 4; i++) { key(EV_K0 + i); sim_run_ms(10000); }
    key(EV_K0); t11_factory();
    t11_cli("y");
    CHECKF(fw_session_count() == 4, "y without cook -p: nothing erased", DETAIL("stored %d", fw_session_count()));
    t11_cli("cook -p"); t11_cli("cook -n"); t11_cli("y");
    CHECKF(fw_session_count() == 4, "cook -p, another command, then y: nothing erased", DETAIL("stored %d", fw_session_count()));
    t11_cli("cook -p"); const char *o = t11_cli("y");
    CHECKF(fw_session_count() == 0 && strstr(o, "All cooking sessions erased"), "cook -p then y: all erased", DETAIL("stored %d", fw_session_count()));
    sim_post(fw_key, EV_ONOFF); sim_run_ms(1000); sim_post(fw_key, EV_ONOFF); sim_run_ms(500); sim_post(fw_key, EV_K0 + 3); sim_run_ms(10000); sim_post(fw_key, EV_K0); sim_run_ms(500);
    CHECKF(fw_session_count() == 1, "store works normally after the erase", DETAIL("stored %d", fw_session_count()));
}

static void t11_factory_reset_key(void) {
    begin("T11-14", "Factory long-R: erases all blocks, parameters to defaults, keeps serial and key, MCU reset");
    new_device(); on_and_connect(); sim_run_ms(10000);
    t7_cmd(11141, "{\"ty\":\"pu\",\"cid\":11141,\"keepAlive\":300}");
    S->m_pub_mode = PUB_FAIL_URC; add_sessions(3); sim_run_ms(20000); S->m_pub_mode = PUB_ACK;
    uint32_t serial = sim_flash_word(0x2C00), key0 = sim_flash_word(0x2C04); int r0 = S->resets;
    t11_factory();
    sim_post(fw_key, EV_R_L); sim_run_ms(6000);
    CHECKF(S->resets == r0 + 1, "MCU reset", DETAIL("resets +%d", S->resets - r0));
    CHECKF(fw_session_count() == 0 && sim_flash_word(0x2C20) == 600, "blocks erased, keepAlive back to 600", DETAIL("stored %d, ka %u", fw_session_count(), sim_flash_word(0x2C20)));
    CHECKF(sim_flash_word(0x2C00) == serial && sim_flash_word(0x2C04) == key0, "serial and key unchanged", "");
}

static void t11_dummy(void) {
    begin("T11-15", "CLI cook -d N writes N bench records; past the store capacity they fold into the aggregate");
    offline_device(1); t11_factory();
    t11_cli("cook -d 7");
    CHECKF(fw_session_count() == 7, "7 records written", DETAIL("stored %d", fw_session_count()));
    t11_cli("cook -d 5000"); sim_run_ms(20000);
    long agg = 0; int has = fw_has_agg(&agg);
    CHECKF(has && fw_session_count() == fw_store_capacity() + 1 && agg == 5007 - fw_store_capacity() && S->hardfaults == 0,
           "store filled with raw records, the rest folded into the aggregate, no fault",
           DETAIL("stored %d (raw capacity %d), aggregate %ld", fw_session_count(), fw_store_capacity(), has ? agg : -1L));
    CHECKF(sim_log_has("folding the rest into the aggregate") && sim_log_has("folded into the aggregate (aggregate holds"), "CLI reports the fold", "");
    CHECKF(S->nor_violations_store == 0, "no write onto non-erased flash in the store", DETAIL("%u", S->nor_violations_store));
}

static int t11_agg_written(void) { return sim_count_pubs("CookAgg", 0) >= 1; }
static void t11_essential_race(void) {
    begin("T11-16", "Essential: a session that closes while the aggregate waits for its PUBACK is not erased");
    new_device(); on_and_connect(); sim_run_ms(15000);
    t7_cmd(11161, "{\"ty\":\"pu\",\"cid\":11161,\"payloadMode\":\"essential\"}");
    sim_post(fw_key, EV_K0 + 4); sim_run_ms(10000);   /* the level-4 session is already long enough to be stored */
    S->ack_delay_ms = 20000;
    add_sessions(3);
    sim_run_until(t11_agg_written, 30000);
    sim_post(fw_key, EV_K0 + 6); sim_run_ms(3000);     /* level change: the level-4 session closes and is stored now */
    int during = fw_session_count();
    sim_run_ms(30000); S->ack_delay_ms = 0;
    CHECKF(during >= 4, "new block stored while the aggregate is in flight", DETAIL("stored %d", during));
    CHECKF(fw_session_count() >= 1, "it survives the PUBACK of the aggregate", DETAIL("stored %d", fw_session_count()));
    sim_run_ms(120000);
    int agg = 0; delivered_sessions(&agg);
    printf("  %-11s afterwards: stored %d, aggregates delivered %d\n", "info", fw_session_count(), sim_count_pubs("CookAgg", 1));
}
static void t11_current_whole_amps(void) {
    begin("T11-17", "Measured current of exactly 4.00 A (fraction byte 0) is averaged as 4 A, not 0 A");
    offline_device(1); S->ag = 4.0f; key(EV_ONOFF); key(EV_K0 + 5); sim_run_ms(30000); key(EV_K0);
    float ag = 0; fw_record(0, NULL, NULL, NULL, &ag, NULL);
    CHECKF(ag > 3.9f && ag < 4.1f, "Ag about 4 A", DETAIL("Ag %.2f A  (main.c tests only I2C_Rx_Data[5], the fraction byte)", ag));
}
#endif

/* 1.1.4: g_cook_blocks_stored (EEPROM.c), a global to watch the stored-block count in the Keil debugger. It must
 * equal Emulated_EEPROM_Read_Cooking_Session_Num() after every change to the store, without anyone calling that. */
extern volatile uint16_t g_cook_blocks_stored;
void fw_add_agg(int unused); void fw_wr_cycle(int n); void fw_wr_delete_newest(int n); void fw_wr_delete_oldest(int n);
static int t11_watch_ok(void) { int w = (int)g_cook_blocks_stored; return w == fw_session_count(); }
static void t11_blocks_watch(void) {
    int ok = 1, w;
    char where[80] = "";
#define T11W(step) do { w = (int)g_cook_blocks_stored; if (ok && !t11_watch_ok()) { ok = 0; snprintf(where, sizeof where, "%s: watch %d, stored %d", step, w, fw_session_count()); } } while (0)
    begin("T11-18", "g_cook_blocks_stored equals the stored-block count after every change (debugger watch variable)");
    offline_device(1);
    T11W("new device");
    key(EV_ONOFF); for (int i = 1; i <= 3; i++) { key(EV_K0 + i); sim_run_ms(10000); } key(EV_K0);
    T11W("3 cooked sessions");
    add_sessions(40);                                    T11W("40 more added");
    sim_post(fw_add_agg, 0);                             T11W("aggregate written");
    sim_post(fw_wr_delete_oldest, 5);                    T11W("5 oldest deleted (upload)");
    sim_post(fw_wr_delete_newest, 1);                    T11W("newest (aggregate) deleted");
    sim_power_cycle(); sim_run_ms(3000);                 T11W("after a power cycle (boot scan)");
    sim_post(fw_wr_cycle, 30);                           T11W("30 written and uploaded one by one");
    sim_post(fw_erase_all, 0);                           T11W("erase all");
    add_sessions(2);                                     T11W("2 after the erase");
    CHECKF(ok && fw_session_count() == 2, "watch variable right at every step", DETAIL("%s", ok ? "all steps" : where));
#undef T11W
}
