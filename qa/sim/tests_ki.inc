/* ================================================================ KI: re-check of the fleet known issues KI-01 to KI-06
 * (handover brief section 4, REQ-24). The sim counts AT lines by prefix (ki_pat / ki_cnt in sim.h).
 * What the sim cannot show: DNS packets (KI-05) and TCP/TLS on the air (KI-02, KI-04); those need a PCAP. */
#ifndef VARIANT_BASELINE

static void ki_count(int i, const char *prefix) { snprintf(S->ki_pat[i], sizeof S->ki_pat[i], "%s", prefix); S->ki_cnt[i] = 0; }
static void ki_reset(void) { for (int i = 0; i < 6; i++) S->ki_cnt[i] = 0; }
static uint32_t ki_stay_on(uint32_t minutes) {   /* keeps the stove on: switched on again after the 10 min idle shut-off; returns how often */
    uint32_t ons = 0;
    for (uint32_t m = 0; m < minutes; m++) { if (stove_off()) { stove_on(); ons++; } sim_run_ms(60000); }
    return ons;
}

static void ki_01_clbs_storm(void) {
    begin("KI-01", "CLBS retry storm: AT+CLBS where the modem never gets a location"); alarm(1800);
    ki_count(0, "AT+CLBS=4"); ki_count(1, "AT+CRESET"); ki_count(2, "AT+CMQTTCONNECT=");
    new_device(); S->m_clbs_ok = 0; ki_reset();
    on_and_connect(); uint32_t ons = 1 + ki_stay_on(3 * 60);
    uint32_t n3 = S->ki_cnt[0];
    printf("  %-11s 3 h with the stove switched on again after each idle shut-off (%u stove-ons): %u AT+CLBS=4, %u AT+CRESET, %u MQTT connects\n", "info", ons, n3, S->ki_cnt[1], S->ki_cnt[2]);
    CHECKF(n3 <= 5 * 3 + (ons > 3 ? ons - 3 : 0), "1.1.4: 5 per stove-on for the first 3 failing stove-ons, then 1 per stove-on", DETAIL("%u AT+CLBS=4 for %u stove-ons", n3, ons));
    /* daily use: 10 short ON/OFF cycles */
    ki_reset();
    for (int c = 0; c < 10; c++) { sim_post(fw_press_onoff, 0); sim_run_ms(60000); on_and_connect(); sim_run_ms(5 * 60000); }
    printf("  %-11s 10 stove ON/OFF cycles: %u AT+CLBS=4 (%.1f per cycle)\n", "info", S->ki_cnt[0], S->ki_cnt[0] / 10.0);
    CHECKF(S->ki_cnt[0] <= 10, "CLBS never answered here: 1 per cycle", DETAIL("%u in 10 cycles", S->ki_cnt[0]));
    /* coverage comes back: the first answer restores the full budget */
    S->m_clbs_ok = 1; ki_reset(); sim_post(fw_press_onoff, 0); sim_run_ms(60000); on_and_connect(); sim_run_ms(60000);
    CHECKF(strstr(fw_meta_loc(), "12.97") != NULL, "coverage back: the single try gets the location (meta loc)", DETAIL("%u AT+CLBS=4, loc \"%s\"", S->ki_cnt[0], fw_meta_loc()));
    S->m_clbs_ok = 0;
    /* MCU resets (power cuts): the budget restarts each boot */
    ki_reset();
    for (int c = 0; c < 5; c++) { sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(5 * 60000); }
    printf("  %-11s 5 MCU resets: %u AT+CLBS=4 (%.1f per boot); the 'never answered' streak is kept in RAM, so a reset starts with 5 again\n", "info", S->ki_cnt[0], S->ki_cnt[0] / 5.0);
    S->m_clbs_ok = 1;
}

static void ki_02_mss_clamp(void) {
    begin("KI-02", "TCP ACK stall in the TLS certificate: MSS clamp sent before every MQTT start"); alarm(1800);
    ki_count(0, "AT+CSOC=\"Mss\",1240"); ki_count(1, "AT+CMQTTSTART"); ki_count(2, "AT+CSSLCFG=\"sslversion\"");
    new_device(); ki_reset();
    for (int c = 0; c < 4; c++) { on_and_connect(); sim_run_ms(3 * 60000); sim_post(fw_press_onoff, 0); sim_run_ms(60000); }
    CHECKF(S->ki_cnt[1] > 0 && S->ki_cnt[0] >= S->ki_cnt[1], "AT+CSOC=\"Mss\",1240 at least once per AT+CMQTTSTART",
           DETAIL("%u clamps, %u MQTT starts, %u TLS setups", S->ki_cnt[0], S->ki_cnt[1], S->ki_cnt[2]));
}

static void ki_03_retransmission(void) {
    begin("KI-03", "MQTT block retransmission when +CMQTTPUB never arrives (always_on, 3 h)"); alarm(1800);
    new_device(); on_and_connect(); sim_run_ms(5000);
    sim_post(fw_set_strategy, 0);
    S->m_pub_mode = PUB_LOST_ACK;
    add_sessions(2); sim_run_ms(2000);
    uint32_t p0 = S->npub;
    uint32_t ons = 1 + ki_stay_on(3 * 60);
    int cook = 0; for (uint32_t i = p0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "\"Cook\":")) cook++;
    printf("  %-11s same 2 sessions published %d times in 3 h (%.1f per hour, %u stove-ons); still stored %d\n", "info", cook, cook / 3.0, ons, fw_session_count());
    CHECKF(fw_session_count() == 2, "unacknowledged sessions are kept, not deleted", DETAIL("stored %d", fw_session_count()));
    CHECKF(cook <= 30, "1.1.4: back-off doubles after each stop (10, 20, 40, 80 min ...): at most 30 resends in 3 h", DETAIL("%d in 3 h", cook));
    S->m_pub_mode = PUB_ACK;
    uint32_t mins = 0; while (fw_session_count() > 0 && mins < 330) { ki_stay_on(5); mins += 5; }
    CHECKF(fw_session_count() == 0, "delivered and erased once PUBACKs come back (within the current back-off, at most 320 min)", DETAIL("stored %d after %u min", fw_session_count(), mins));
}

static void ki_05_reconnects(void) {
    begin("KI-05", "DNS storm: MQTT/TLS connects per day (each one resolves the broker name in the modem)"); alarm(1800);
    ki_count(0, "AT+CMQTTCONNECT="); ki_count(1, "AT+NETOPEN"); ki_count(2, "AT+CDNS");
    new_device(); ki_reset();
    /* a cooking day on on_demand: 4 meals, stove off between them */
    for (int meal = 0; meal < 4; meal++) {
        on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(30 * 60000);
        sim_post(fw_press_onoff, 0); sim_run_ms(3600000u);
    }
    printf("  %-11s 4 meals on on_demand: %u MQTT connects, %u NETOPEN, %u DNS commands from the firmware\n", "info", S->ki_cnt[0], S->ki_cnt[1], S->ki_cnt[2]);
    CHECKF(S->ki_cnt[2] == 0, "firmware sends no DNS commands of its own; lookups are the modem's, once per connect", DETAIL("%u", S->ki_cnt[2]));
    CHECKF(S->ki_cnt[0] <= 8, "connects stay near one per stove-on", DETAIL("%u connects for 4 stove-ons", S->ki_cnt[0]));
}

static void ki_06_clbs_double(void) {
    begin("KI-06", "CLBS double call: AT+CLBS per boot with a working location service"); alarm(1800);
    ki_count(0, "AT+CLBS=4");
    new_device(); ki_reset();
    on_and_connect(); sim_run_ms(10 * 60000);
    uint32_t first = S->ki_cnt[0];
    CHECKF(first == 1, "one AT+CLBS=4 from power-on to 10 min connected", DETAIL("%u", first));
    ki_reset(); sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(10 * 60000);
    CHECKF(S->ki_cnt[0] == 1, "one after an MCU reset (secondary boot path)", DETAIL("%u", S->ki_cnt[0]));
    ki_reset(); sim_post(fw_press_onoff, 0); sim_run_ms(60000); on_and_connect(); sim_run_ms(10 * 60000);
    printf("  %-11s stove OFF/ON without reset: %u AT+CLBS=4\n", "info", S->ki_cnt[0]);
    CHECKF(S->ki_cnt[0] <= 1, "at most one after a stove OFF/ON", DETAIL("%u", S->ki_cnt[0]));
}
#endif
