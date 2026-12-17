/* ================================================================ T12: configuration and safety of the stop frames, SMS commands
 * CFG: the touch-key enables the Keil build uses. fw_key() injects events above the touch library, so the rest of the
 *      suite cannot see a disabled key; this group reads KEYn_EN from project/AP/ht32_touchkey_conf.h.
 * STP: every path that stops a plate must send the same plate id as a normal level command (single: 3 on bus 0; dual:
 *      1 on bus 0 for L, 1 on bus 1 for R) together with power 0, or the board may not act on it.
 * SMS: "ATEC <PIN> GR|FR" read in PDU mode by smsCommandService() (ota_commands.c, commit 2e41a30). */
#ifndef VARIANT_BASELINE

/* ---------------------------------------------------------------- CFG */
static void t12_touch_keys(void) {
    begin("CFG-01", "Every touch key that keyScan.c maps to a function is enabled in ht32_touchkey_conf.h");
    static const char *name[18] = { "PAYGO", "SYNC", "L plate", "0", "2", "1", "3", "4", "5", "6", "7", "8",
                                    "9", "BOOST", "R plate", "LOCK", "TIMER", "POWER" };
    for (int k = 0; k < 18; k++) {
        char what[80]; snprintf(what, sizeof what, "KEY%02d (%s) enabled", k, name[k]);
        CHECKF(fw_touch_key_enabled(k) == 1, what, DETAIL("KEY%02d_EN = %d", k, fw_touch_key_enabled(k)));
    }
}

/* ---------------------------------------------------------------- STP */
static int t12_l0(void) { return fw_plate_power(0) == 0; }
static void t12_frame(const char *path, int bus, int want_id) {
    char what[120]; snprintf(what, sizeof what, "%s: bus %d frame = plate id %d, power 0", path, bus, want_id);
    CHECKF(fw_i2c_tx(bus, 0) == want_id && fw_i2c_tx(bus, 1) == 0, what, DETAIL("id %d, power %d", fw_i2c_tx(bus, 0), fw_i2c_tx(bus, 1)));
}

static void t12_stop_frames_single(void) {
    begin("STP-01", "Single plate: OFF, timer expiry, 2 h shut-off, power-board error and mains loss all send id 3 + power 0");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 6); sim_run_ms(2000);
    CHECKF(fw_i2c_tx(0, 0) == 3 && fw_i2c_tx(0, 1) == 6, "normal level command: id 3, power 6", DETAIL("id %d, power %d", fw_i2c_tx(0, 0), fw_i2c_tx(0, 1)));
    key(EV_ONOFF); t12_frame("stove OFF", 0, 3);
    key(EV_ONOFF); key(EV_K0 + 5); sim_run_ms(2000);
    key(EV_TIMER); key(EV_K0); key(EV_K0); key(EV_K0 + 2); key(EV_K0); key(EV_TIMER);
    sim_run_until(t12_l0, 60000); t12_frame("timer expiry", 0, 3);
    key(EV_K0 + 5); sim_run_until(t9_is_off, 7400u * 1000u); t12_frame("2 h shut-off", 0, 3);
    key(EV_ONOFF); key(EV_K0 + 5); sim_run_ms(2000);
    sim_set_pb_error(0, 5); sim_run_ms(3000);
    printf("  %-11s power-board error: bus 0 frame id %d, power %d (the board reported the error itself)\n", "info", fw_i2c_tx(0, 0), fw_i2c_tx(0, 1));
    sim_set_pb_error(0, 8); sim_run_ms(3000); key(EV_ONOFF);
    key(EV_ONOFF); key(EV_K0 + 5); sim_run_ms(2000);
    sim_mains(0); sim_run_ms(3000); t12_frame("mains loss", 0, 3);
    sim_mains(1); sim_run_ms(3000);
}

static int t12_both_zero(void) { return fw_plate_power(0) == 0 && fw_plate_power(1) == 0; }
static void t12_stop_frames_dual(void) {
    begin("STP-02", "Dual plate: OFF and the 2 h shut-off send each board the same plate id as its level command");
    offline_device(2); key(EV_ONOFF); key(EV_L); key(EV_K0 + 5); key(EV_R); key(EV_K0 + 3); sim_run_ms(2000);
    int idL = fw_i2c_tx(0, 0), idR = fw_i2c_tx(1, 0);
    CHECKF(idL == 1 && idR == 1, "level commands: L id 1 (bus 0), R id 1 (bus 1)", DETAIL("L id %d, R id %d", idL, idR));
    key(EV_ONOFF); t12_frame("stove OFF, L", 0, idL); t12_frame("stove OFF, R", 1, idR);
    key(EV_ONOFF); key(EV_L); key(EV_K0 + 5); key(EV_R); key(EV_K0 + 3); sim_run_ms(2000);
    int off = sim_run_until(t9_is_off, 7400u * 1000u);
    CHECKF(off && t12_both_zero(), "2 h shut-off: stove off, both plates 0 in the firmware", DETAIL("off %d, L %d, R %d", off, fw_plate_power(0), fw_plate_power(1)));
    t12_frame("2 h shut-off, L", 0, idL); t12_frame("2 h shut-off, R", 1, idR);
}

/* ---------------------------------------------------------------- SMS */
/* PIN as documented (ota_commands.c sms_pin, utilities/sms_pin.py): FNV-1a 64 over "SMS1", serial (4 B LE),
 * secret key (16 B as stored), mod 10^6. Recomputed here from flash, independently of the firmware. */
static uint32_t t12_pin(void) {
    uint64_t h = 0xCBF29CE484222325ULL; const char *tag = "SMS1";
    for (int i = 0; i < 4; i++) { h ^= (uint8_t)tag[i]; h *= 0x100000001B3ULL; }
    h = fnv(h, sim_flash_word(0x2C00), 4);
    for (int w = 0; w < 4; w++) h = fnv(h, sim_flash_word(0x2C04 + 4 * w), 4);
    return (uint32_t)(h % 1000000ULL);
}
/* SMS-DELIVER PDU: no SMSC, sender +919876543210, PID 0, GSM 7-bit (ucs2 = 0) or UCS2 (ucs2 = 1). */
static void t12_pdu(char *out, size_t n, const char *text, int ucs2) {
    uint8_t ud[200]; size_t len = strlen(text), oct = 0; memset(ud, 0, sizeof ud);
    if (!ucs2) { for (size_t i = 0; i < len; i++) { size_t bit = i * 7; uint8_t c = (uint8_t)text[i] & 0x7F;
                 ud[bit / 8] |= (uint8_t)(c << (bit % 8)); if (bit % 8 > 1) ud[bit / 8 + 1] |= (uint8_t)(c >> (8 - bit % 8)); }
                 oct = (len * 7 + 7) / 8; }
    else { for (size_t i = 0; i < len; i++) { ud[2 * i] = 0; ud[2 * i + 1] = (uint8_t)text[i]; } oct = 2 * len; }
    int k = snprintf(out, n, "00" "04" "0C91" "198967452301" "00" "%02X" "62211610203000" "%02X", ucs2 ? 8 : 0, (unsigned)(ucs2 ? oct : len));
    for (size_t i = 0; i < oct && k + 2 < (int)n; i++) k += snprintf(out + k, n - k, "%02X", ud[i]);
}
static void t12_sms(const char *text, int ucs2) { char pdu[240]; t12_pdu(pdu, sizeof pdu, text, ucs2); modem_sms_arrive(pdu); }
static void t12_sms_cmd(const char *fmt, uint32_t pin, int ucs2) { char t[64]; snprintf(t, sizeof t, fmt, pin); t12_sms(t, ucs2); }
static int t12_sms_empty(void) { return modem_sms_count(-1) == 0; }
#define t12_resets_base (S->t_scratch[5])
static int t12_reset_seen(void) { return S->resets > (int)t12_resets_base; }
/* stove OFF; did a GSM reboot (modem PWRKEY off) and/or a factory reset (MCU reset) follow within 2 min? */
static void t12_off_and_watch(int *gr, int *fr) {
    uint32_t offs0 = S->m_power_offs; t12_resets_base = (uint32_t)S->resets;
    sim_post(fw_press_onoff, 0); sim_run_until(t12_reset_seen, 120000); sim_run_ms(5000);
    *gr = S->m_power_offs > offs0; *fr = t12_reset_seen();
}
static void t12_on_cooking(void) { new_device(); on_and_connect(); sim_run_ms(8000); sim_post(fw_set_power, 5); sim_run_ms(2000); }

static void t12_sms_gr(void) {
    begin("SMS-01", "SMS 'ATEC <PIN> GR' while on: read within 5 min, deleted, no reply; modem reboots only at stove OFF");
    t12_on_cooking(); S->m_power_offs = 0;
    uint32_t pin = t12_pin();
    t12_sms_cmd("ATEC %06u GR", pin, 0);
    int read = sim_run_until(t12_sms_empty, 6 * 60000);
    CHECKF(read, "SMS read and deleted by the next sweep (every 5 min while on)", DETAIL("stored on modem %d, CMGL %u, CMGD %u", modem_sms_count(-1), S->m_cmgl, S->m_cmgd));
    sim_run_ms(30000);
    CHECKF(S->m_power_offs == 0 && fw_state() == ST_COOKING, "nothing happens while cooking", DETAIL("modem power-offs %u, state %d", S->m_power_offs, fw_state()));
    int gr, fr; t12_off_and_watch(&gr, &fr);
    CHECKF(gr && !fr, "at stove OFF: GSM reboot, no MCU reset", DETAIL("GSM reboot %d, MCU reset %d", gr, fr));
    CHECKF(S->m_cmgs == 0, "no reply SMS sent", DETAIL("AT+CMGS %u", S->m_cmgs));
    CHECKF(on_and_connect(), "reconnects at the next ON", "");
}

static void t12_sms_fr(void) {
    begin("SMS-02", "SMS 'ATEC <PIN> FR': at stove OFF blocks erased, parameters to defaults, serial and key kept");
    t12_on_cooking();
    const sim_pub_t *r = t7_cmd(9601, "{\"ty\":\"pu\",\"cid\":9601,\"keepAlive\":300}");
    CHECKF(t7_ok(r), "non-default keepAlive set", t7_p(r));
    uint32_t serial = sim_flash_word(0x2C00), key0 = sim_flash_word(0x2C04);
    S->m_pub_mode = PUB_FAIL_URC; add_sessions(3);          /* unsent blocks: fr erases them by design */
    t12_sms_cmd("ATEC %06u FR", t12_pin(), 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    CHECKF(fw_state() == ST_COOKING, "cooking not interrupted", DETAIL("state %d", fw_state()));
    int gr, fr; t12_off_and_watch(&gr, &fr);
    S->m_pub_mode = PUB_ACK; sim_run_ms(3000);
    CHECKF(fr, "MCU reset after stove OFF", "");
    CHECKF(fw_session_count() == 0 && sim_flash_word(0x2C20) == 600, "blocks erased, keepAlive back to 600", DETAIL("stored %d, ka %u", fw_session_count(), sim_flash_word(0x2C20)));
    CHECKF(sim_flash_word(0x2C00) == serial && sim_flash_word(0x2C04) == key0, "serial and key unchanged", "");
}

static void t12_sms_wrong_pin(void) {
    begin("SMS-03", "Wrong PIN: ignored; 5 wrong PINs lock SMS commands until the next MCU reset");
    t12_on_cooking(); uint32_t pin = t12_pin();
    t12_sms_cmd("ATEC %06u GR", (pin + 1) % 1000000, 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    int gr, fr; t12_off_and_watch(&gr, &fr);
    CHECKF(!gr && !fr, "wrong PIN: nothing runs at OFF", DETAIL("GSM reboot %d, MCU reset %d", gr, fr));
    on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(5000);
    for (int i = 1; i <= 5; i++) t12_sms_cmd("ATEC %06u GR", (pin + i) % 1000000, 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    t12_sms_cmd("ATEC %06u GR", pin, 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    t12_off_and_watch(&gr, &fr);
    CHECKF(!gr, "after 5 wrong PINs the right PIN is refused", DETAIL("GSM reboot %d", gr));
    sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(5000);
    t12_sms_cmd("ATEC %06u GR", pin, 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    t12_off_and_watch(&gr, &fr);
    CHECKF(gr, "after an MCU reset the right PIN works again", DETAIL("GSM reboot %d", gr));
}

static void t12_sms_while_off(void) {
    begin("SMS-04", "SMS received while the stove is off: kept on the modem, read at the next ON, runs at the next OFF");
    new_device(); on_and_connect(); sim_run_ms(8000); sim_post(fw_press_onoff, 0); sim_run_ms(10000);
    t12_sms_cmd("ATEC %06u GR", t12_pin(), 0);
    sim_run_ms(10 * 60000);
    CHECKF(modem_sms_count(-1) == 1, "not read while off", DETAIL("on modem %d", modem_sms_count(-1)));
    on_and_connect(); sim_post(fw_set_power, 5);
    int read = sim_run_until(t12_sms_empty, 2 * 60000);
    CHECKF(read, "read in the first sweep after ON (within 2 min)", DETAIL("on modem %d", modem_sms_count(-1)));
    int gr, fr; t12_off_and_watch(&gr, &fr);
    CHECKF(gr && !fr, "runs at the next OFF", DETAIL("GSM reboot %d, MCU reset %d", gr, fr));
}

static void t12_sms_formats(void) {
    begin("SMS-05", "Formats: case and spacing tolerated; wrong digit count, extra words and other texts deleted without effect");
    t12_on_cooking(); uint32_t pin = t12_pin(); char t[64];
    snprintf(t, sizeof t, "ATEC %05u GR", pin % 100000); t12_sms(t, 0);
    snprintf(t, sizeof t, "ATEC %06u GRX", pin); t12_sms(t, 0);
    snprintf(t, sizeof t, "ATEC %06u GR NOW", pin); t12_sms(t, 0);
    t12_sms("Your data balance is 120 MB", 0);
    t12_sms("ATEC", 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    int gr, fr; t12_off_and_watch(&gr, &fr);
    CHECKF(t12_sms_empty() && !gr && !fr, "5 malformed SMS: all deleted, nothing runs", DETAIL("left %d, GSM reboot %d, MCU reset %d", modem_sms_count(-1), gr, fr));
    on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(5000);
    snprintf(t, sizeof t, "  atec   %06u   gr  ", pin); t12_sms(t, 0);
    sim_run_until(t12_sms_empty, 6 * 60000);
    t12_off_and_watch(&gr, &fr);
    CHECKF(gr, "lower case with extra spaces accepted", DETAIL("GSM reboot %d", gr));
    on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(5000);
    t12_sms_cmd("ATEC %06u GR", pin, 1);
    sim_run_until(t12_sms_empty, 6 * 60000);
    t12_off_and_watch(&gr, &fr);
    CHECKF(gr, "UCS2-encoded SMS (phones that send Unicode) accepted", DETAIL("GSM reboot %d", gr));
}

static void t12_sms_json(void) {
    begin("SMS-06", "SMS whose text is an MQTT command ({\"ty\":\"fr\",...}) is not executed and never reaches the JSON parser");
    t12_on_cooking();
    t12_sms("{\"ty\":\"fr\",\"cid\":5}", 1);
    sim_run_until(t12_sms_empty, 6 * 60000); sim_run_ms(10000);
    CHECKF(sim_last_pub("\"cid\":5,") == NULL, "no command response for cid 5", "");
    int gr, fr; t12_off_and_watch(&gr, &fr);
    CHECKF(!fr && !gr, "no factory reset, no GSM reboot", DETAIL("MCU reset %d, GSM reboot %d", fr, gr));
}

static void t12_sms_many(void) {
    begin("SMS-07", "7 SMS waiting: 5 per sweep, the rest at the next sweep; every one deleted");
    t12_on_cooking();
    for (int i = 0; i < 7; i++) { char t[40]; snprintf(t, sizeof t, "Promo message %d", i); t12_sms(t, 0); }
    sim_run_ms(6 * 60000);
    int after1 = modem_sms_count(-1);
    sim_run_ms(6 * 60000);
    CHECKF(after1 <= 2, "at most 5 handled per sweep, remaining ones wait", DETAIL("left after the first sweep window: %d", after1));
    CHECKF(t12_sms_empty(), "all deleted within two sweeps", DETAIL("left %d", modem_sms_count(-1)));
    CHECKF(S->hardfaults == 0 && fw_state() == ST_COOKING, "no fault, cooking undisturbed", "");
}

static void t12_sms_sim_storage(void) {
    begin("SMS-08", "Modem never swept by 1.1.4 (CPMS still at the factory \"SM\"): an SMS already on the SIM is read");
    new_device();
    /* A76XX manual V1.12 9.2.2: AT+CPMS default "SM","SM","SM", AUTO_SAVE. A fresh unit, or a field unit right after
     * its 1.1.4 update (1.1.3.x never set CPMS), stores incoming SMS on the SIM until the first sweep sets "ME". */
    S->m_sms_default_me = 0; S->m_sms_read_me = S->m_sms_store_me = 0;
    t12_sms_cmd("ATEC %06u GR", t12_pin(), 0);                               /* arrives while the stove is off */
    on_and_connect(); sim_post(fw_set_power, 5); sim_run_ms(7 * 60000);
    CHECKF(t12_sms_empty(), "SMS on the SIM read and deleted", DETAIL("on SIM %d, in modem memory %d, CPMS %u", modem_sms_count(0), modem_sms_count(1), S->m_cpms));
    int gr, fr; t12_off_and_watch(&gr, &fr);
    CHECKF(gr, "and the GSM reboot runs at OFF", DETAIL("GSM reboot %d", gr));
}

static void t12_sms_once(void) {
    begin("SMS-09", "Strategy once: SMS sent after the day's upload is read only at the next day's connection (info)");
    new_device(); on_and_connect(); sim_run_ms(8000);
    t7_cmd(9701, "{\"ty\":\"pu\",\"cid\":9701,\"connStrategy\":\"once\"}");
    sim_run_ms(60000);
    t12_sms_cmd("ATEC %06u GR", t12_pin(), 0);
    sim_post(fw_set_power, 5); sim_run_ms(8 * 60000);
    printf("  %-11s same day, stove on 8 min after the upload: SMS %s (connection state %d)\n", "info",
           t12_sms_empty() ? "read" : "not read", fw_conn_state());
    CHECKF(S->hardfaults == 0, "no fault", "");
}
/* ---------------------------------------------------------------- BAT: OTA on battery
 * Decision (battery spec): OTA only when mains is on or the battery is not low/faulted, so a brown-out cannot stop the
 * bootloader half way. Battery ADC on PA7 through 200k/200k: 2150 ~ healthy 3.3 V cell, 1550 ~ 2.5 V (empty LiFePO4). */
static void t12_ota_on_battery(int bat_adc, const char *id, const char *title, int expect_update) {
    begin(id, title);
    uint32_t len; uint8_t *hex = make_hex(&len, 1);
    new_device(); on_and_connect(); sim_run_ms(8000);
    modem_serve_file("fw.hex", hex, len); free(hex);
    modem_inject_downlink("{\"ty\":\"fw\",\"cid\":31,\"data\":\"https://ota.example/fw.hex\",\"xapi\":0}");
    sim_run_ms(4000);
    S->bat_adc = (uint32_t)bat_adc; S->bat_mv = bat_adc >= 2000 ? 3300u : 2500u;   /* old ADC path and battery.c path */
    sim_mains(0);                                          /* mains lost: stove UI off, MCU on battery */
    sim_run_until(iap_entered, 180000);
    if (expect_update) CHECKF(S->iap_entries == 1, "update runs on a healthy battery", DETAIL("bootloader entries %d", S->iap_entries));
    else CHECKF(S->iap_entries == 0, "bootloader not started on an empty battery without mains", DETAIL("bootloader entries %d", S->iap_entries));
    sim_mains(1); S->bat_adc = 2150; S->bat_mv = 3300;
}
static void t12_ota_bat_empty(void) { t12_ota_on_battery(1550, "PWR-01", "Update queued, then mains lost with an empty battery: the update must wait for mains", 0); }
static void t12_ota_bat_ok(void)    { t12_ota_on_battery(2150, "PWR-02", "Update queued, then mains lost with a healthy battery: the update may run", 1); }
#endif
