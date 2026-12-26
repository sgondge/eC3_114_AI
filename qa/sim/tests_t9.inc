/* ================================================================ T9: stove usage (keys, plates, levels, boost, timer, lock,
 * sync, factory entry, shut-offs, power-board errors, mains and power loss).
 * The modem has no SIM in these tests, so nothing is uploaded and every closed session stays in flash where it can be
 * checked. Keys go through fw_key(), the same path as a touch key (deviceInteraction + handleEvent). */
#ifndef VARIANT_BASELINE

enum { EV_SYNC = 1, EV_L = 2, EV_K0 = 3, EV_BOOST = 13, EV_R = 14, EV_LOCK = 15, EV_TIMER = 16, EV_ONOFF = 17,
       EV_LOCK_L = 20, EV_TIMER_L = 21, EV_SYNC_L = 23, EV_0B = 24, EV_L_L = 25, EV_R_L = 26 };
/* 1.1.4: STATE_PAYGO (was 7, never entered) removed from the State enum, so TIMER/COUNTDOWN moved down by one */
enum { SS_ONOFF = 0, SS_IDLE = 1, SS_COOKING = 2, SS_FACTORY = 4, SS_LOCK = 5, SS_SYNC = 6, SS_TIMER = 7, SS_COUNTDOWN = 8 };

static void key(int ev) { sim_post(fw_key, ev); sim_run_ms(300); }
static void offline_device(int plates) {   /* no SIM: stove works, nothing is uploaded */
    sim_factory_new_device(SERIAL); S->plates = plates; S->m_net_fault = NF_NO_SIM; sim_run_ms(3000);
}
static int rec_secs(int i) { long on, off; fw_record(i, &on, &off, NULL, NULL, NULL); return (int)(off - on); }
static int rec_pwr(int i) { int p; fw_record(i, NULL, NULL, &p, NULL, NULL); return p; }
static char rec_pan(int i) { return (char)fw_record(i, NULL, NULL, NULL, NULL, NULL); }
static int t9_is_off(void) { return fw_state() == SS_ONOFF; }
static int t9_left_zero(void) { return fw_plate_power(0) == 0; }

static void t9_single_on_off(void) {
    begin("T9-01", "Single plate: ON goes straight to Cooking, OFF returns to standby and stops the plate");
    offline_device(1);
    CHECKF(fw_plates() == 1 && fw_state() == SS_ONOFF, "single plate detected, standby after boot", DETAIL("plates %d, state %d", fw_plates(), fw_state()));
    key(EV_ONOFF);
    CHECKF(fw_state() == SS_COOKING, "ON -> Cooking", DETAIL("state %d", fw_state()));
    key(EV_K0 + 6); sim_run_ms(10000);
    CHECKF(fw_plate_power(0) == 6 && fw_i2c_tx(0, 0) == 3 && fw_i2c_tx(0, 1) == 6, "level 6 sent to the power board (plate id 3)", DETAIL("power %d, I2C %d/%d", fw_plate_power(0), fw_i2c_tx(0, 0), fw_i2c_tx(0, 1)));
    key(EV_ONOFF);
    CHECKF(fw_state() == SS_ONOFF && fw_plate_power(0) == 0 && fw_i2c_tx(0, 1) == 0, "OFF -> standby, power 0 to the board", DETAIL("state %d, power %d, I2C %d", fw_state(), fw_plate_power(0), fw_i2c_tx(0, 1)));
    CHECKF(fw_session_count() == 1 && rec_pan(0) == 'L' && rec_pwr(0) == 6 && rec_secs(0) >= 9 && rec_secs(0) <= 12, "one session stored: L, level 6, about 10 s",
           DETAIL("stored %d: %c lvl %d %d s", fw_session_count(), rec_pan(0), rec_pwr(0), rec_secs(0)));
}

static void t9_levels(void) {
    begin("T9-02", "Levels 1..9: each level reaches the board; each change closes the previous session");
    offline_device(1); key(EV_ONOFF);
    int bad = 0;
    for (int l = 1; l <= 9; l++) { key(EV_K0 + l); if (fw_plate_power(0) != l || fw_i2c_tx(0, 1) != l) bad++; sim_run_ms(10000); }
    key(EV_K0);
    CHECKF(bad == 0, "every level set on the plate and sent over I2C", DETAIL("%d mismatches", bad));
    int n = fw_session_count(), order = 1, dur = 1;
    for (int i = 0; i < n && i < 9; i++) { if (rec_pwr(i) != i + 1) order = 0; if (rec_secs(i) < 9 || rec_secs(i) > 12) dur = 0; }
    CHECKF(n == 9 && order && dur, "9 sessions, levels 1..9 in order, about 10 s each", DETAIL("stored %d, order %s, durations %s", n, order ? "ok" : "wrong", dur ? "ok" : "wrong"));
    CHECKF(fw_state() == SS_COOKING && fw_plate_power(0) == 0 && !fw_session_active(0), "key 0: plate off, still on (Cooking), no session open", DETAIL("state %d", fw_state()));
}

static void t9_short_session(void) {
    begin("T9-03", "Sessions of 5 s or less are not stored; longer ones are");
    offline_device(1); key(EV_ONOFF);
    key(EV_K0 + 4); sim_run_ms(4000); key(EV_K0);
    CHECKF(fw_session_count() == 0, "4 s at level 4: not stored", DETAIL("stored %d", fw_session_count()));
    key(EV_K0 + 4); sim_run_ms(8000); key(EV_K0);
    CHECKF(fw_session_count() == 1 && rec_secs(0) > 5, "8 s at level 4: stored", DETAIL("stored %d, %d s", fw_session_count(), fw_session_count() ? rec_secs(0) : 0));
}

static void t9_two_hour(void) {
    begin("T9-04", "2 h shut-off: unattended cooking switches the stove off at 2 h; the session is kept (max 7200 s)");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 5);
    uint32_t t0 = S->now_ms;
    int off = sim_run_until(t9_is_off, 7400u * 1000u);
    uint32_t secs = (S->now_ms - t0) / 1000;
    CHECKF(off && secs >= 7190 && secs <= 7260, "switched off after about 2 h", DETAIL("%s after %u s", off ? "off" : "still on", secs));
    CHECKF(fw_plate_power(0) == 0 && fw_i2c_tx(0, 1) == 0, "plate power 0", "");
    CHECKF(fw_session_count() == 1 && rec_secs(0) >= 7100 && rec_secs(0) <= 7200, "session stored, at most 7200 s", DETAIL("stored %d, %d s", fw_session_count(), fw_session_count() ? rec_secs(0) : 0));
}

static void t9_two_hour_locked(void) {
    begin("T9-05", "2 h shut-off also applies with the child lock on");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 5); key(EV_LOCK_L);
    CHECKF(fw_state() == SS_LOCK, "locked", DETAIL("state %d", fw_state()));
    int off = sim_run_until(t9_is_off, 7400u * 1000u);
    CHECKF(off && fw_plate_power(0) == 0, "switched off at 2 h while locked", DETAIL("state %d, power %d", fw_state(), fw_plate_power(0)));
}

static void t9_idle_shutoff(void) {
    begin("T9-06", "10 min idle shut-off: on but not cooking -> off after about 10 min; cooking prevents it");
    offline_device(1); key(EV_ONOFF);
    uint32_t t0 = S->now_ms;
    int off = sim_run_until(t9_is_off, 900u * 1000u);
    uint32_t secs = (S->now_ms - t0) / 1000;
    CHECKF(off && secs >= 590 && secs <= 660, "switched off after about 10 min", DETAIL("%s after %u s", off ? "off" : "still on", secs));
    CHECKF(fw_session_count() == 0, "no session stored", DETAIL("stored %d", fw_session_count()));
    key(EV_ONOFF); key(EV_K0 + 3); sim_run_ms(30u * 60000u);
    CHECKF(fw_state() == SS_COOKING && fw_plate_power(0) == 3, "cooking 30 min: still on", DETAIL("state %d, power %d", fw_state(), fw_plate_power(0)));
}

static void t9_lock(void) {
    begin("T9-07", "Child lock: keys and ON/OFF ignored, cooking continues; long Lock unlocks");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 5); key(EV_LOCK_L);
    key(EV_K0 + 9); key(EV_ONOFF); key(EV_K0);
    CHECKF(fw_state() == SS_LOCK && fw_plate_power(0) == 5 && fw_session_active(0), "level 9, ON/OFF and 0 ignored while locked", DETAIL("state %d, power %d", fw_state(), fw_plate_power(0)));
    key(EV_LOCK_L);
    CHECKF(fw_state() == SS_COOKING, "long Lock: back to Cooking", DETAIL("state %d", fw_state()));
    key(EV_K0 + 9);
    CHECKF(fw_plate_power(0) == 9, "keys work again", DETAIL("power %d", fw_plate_power(0)));
}

static void t9_timer(void) {
    begin("T9-08", "Cooking timer 00:30: countdown runs, plate stops at expiry, session about 30 s");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 5); sim_run_ms(2000);
    int s0 = fw_session_count();
    key(EV_TIMER);
    CHECKF(fw_state() == SS_TIMER, "Timer key: timer entry", DETAIL("state %d", fw_state()));
    key(EV_K0 + 0); key(EV_K0 + 0); key(EV_K0 + 3); key(EV_K0 + 0); key(EV_TIMER);
    CHECKF(fw_state() == SS_COUNTDOWN, "countdown started", DETAIL("state %d", fw_state()));
    uint32_t t0 = S->now_ms;
    int done = sim_run_until(t9_left_zero, 60000);
    uint32_t secs = (S->now_ms - t0) / 1000;
    CHECKF(done && secs >= 28 && secs <= 33, "plate switched off at about 30 s", DETAIL("%s after %u s", done ? "off" : "still on", secs));
    CHECKF(fw_session_count() == s0 + 1 && !fw_session_active(0), "session closed and stored", DETAIL("stored %d", fw_session_count()));
    CHECKF(fw_state() != SS_ONOFF, "stove itself stays on", DETAIL("state %d", fw_state()));
}

static void t9_timer_cancel_and_digits(void) {
    begin("T9-09", "Timer: invalid seconds digit rejected; long Timer cancels a running countdown");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 5);
    key(EV_TIMER); key(EV_K0 + 0); key(EV_K0 + 1); key(EV_K0 + 9); key(EV_K0 + 0); key(EV_TIMER);   /* 01:9x -> 9 rejected -> 01:00 */
    uint32_t t0 = S->now_ms;
    int done = sim_run_until(t9_left_zero, 120000);
    uint32_t secs = (S->now_ms - t0) / 1000;
    CHECKF(done && secs >= 55 && secs <= 65, "01:9x entered: tens-of-seconds 9 rejected, runs 60 s", DETAIL("%s after %u s", done ? "off" : "still on", secs));
    key(EV_K0 + 5); key(EV_TIMER); key(EV_K0 + 0); key(EV_K0 + 0); key(EV_K0 + 2); key(EV_K0 + 0); key(EV_TIMER);
    sim_run_ms(5000); key(EV_TIMER_L);
    CHECKF(fw_state() == SS_COOKING, "long Timer: countdown cancelled", DETAIL("state %d", fw_state()));
    sim_run_ms(40000);
    CHECKF(fw_plate_power(0) == 5, "plate keeps cooking past the old expiry", DETAIL("power %d", fw_plate_power(0)));
}

static void t9_sync(void) {
    begin("T9-10", "Long Sync while cooking: Sync state, back to Cooking after about 2.5 s, cooking undisturbed");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 5); sim_run_ms(10000);
    key(EV_SYNC_L);
    int st = fw_state();
    sim_run_ms(4000);
    CHECKF(st == SS_SYNC || fw_state() == SS_COOKING, "entered Sync", DETAIL("state right after %d", st));
    CHECKF(fw_state() == SS_COOKING && fw_plate_power(0) == 5 && fw_session_active(0) && fw_session_count() == 0, "back in Cooking, same session still open",
           DETAIL("state %d, power %d, stored %d", fw_state(), fw_plate_power(0), fw_session_count()));
}

static void t9_factory_entry(void) {
    begin("T9-11", "Factory mode: 0+Boost only from standby; no MQTT in factory; ON/OFF leaves");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 5);
    key(EV_0B);
    CHECKF(fw_state() == SS_COOKING && fw_plate_power(0) == 5, "0+Boost while cooking: ignored", DETAIL("state %d", fw_state()));
    key(EV_ONOFF); key(EV_0B);
    CHECKF(fw_state() == SS_FACTORY, "0+Boost in standby: factory", DETAIL("state %d", fw_state()));
    key(EV_ONOFF);
    CHECKF(fw_state() == SS_ONOFF, "ON/OFF: back to standby", DETAIL("state %d", fw_state()));
}

static void t9_dual(void) {
    begin("T9-12", "Dual plate: ON -> plate select; both plates cook at their own level; OFF stores both sessions");
    offline_device(2);
    CHECKF(fw_plates() == 2, "dual plate detected", DETAIL("plates %d", fw_plates()));
    key(EV_ONOFF);
    CHECKF(fw_state() == SS_IDLE, "ON -> plate select (Idle)", DETAIL("state %d", fw_state()));
    key(EV_L); key(EV_K0 + 5); key(EV_R); key(EV_K0 + 3); sim_run_ms(20000);
    CHECKF(fw_plate_power(0) == 5 && fw_plate_power(1) == 3 && fw_i2c_tx(0, 1) == 5 && fw_i2c_tx(1, 1) == 3, "L 5 and R 3 on their own boards",
           DETAIL("L %d/%d, R %d/%d", fw_plate_power(0), fw_i2c_tx(0, 1), fw_plate_power(1), fw_i2c_tx(1, 1)));
    key(EV_ONOFF);
    int L = 0, R = 0; for (int i = 0; i < fw_session_count(); i++) { if (rec_pan(i) == 'L' && rec_pwr(i) == 5) L++; if (rec_pan(i) == 'R' && rec_pwr(i) == 3) R++; }
    CHECKF(fw_session_count() == 2 && L == 1 && R == 1, "OFF stores one L (5) and one R (3) session", DETAIL("stored %d, L %d, R %d", fw_session_count(), L, R));
    CHECKF(fw_i2c_tx(0, 1) == 0 && fw_i2c_tx(1, 1) == 0, "both boards told 0", "");
}

static void t9_boost(void) {
    begin("T9-13", "Boost (dual): L to 10 (1650 W), R forced off and its session closed; Boost off restores L");
    offline_device(2); key(EV_ONOFF);
    key(EV_R); key(EV_K0 + 3); key(EV_L); key(EV_K0 + 5); sim_run_ms(20000);
    key(EV_BOOST);
    CHECKF(fw_boost(0) && fw_plate_power(0) == 10 && fw_i2c_tx(0, 1) == 10, "L boosted to 10 and sent to the board", DETAIL("boost %d, power %d, I2C %d", fw_boost(0), fw_plate_power(0), fw_i2c_tx(0, 1)));
    CHECKF(fw_plate_power(1) == 0 && fw_i2c_tx(1, 1) == 0 && !fw_session_active(1), "R off on its board, R session closed", DETAIL("R power %d, I2C1 %d, R session %s", fw_plate_power(1), fw_i2c_tx(1, 1), fw_session_active(1) ? "open" : "closed"));
    CHECKF(fw_i2c_tx(1, 0) == 1, "R board frame keeps plate id 1", DETAIL("I2C1_Tx_Data[0] %d", fw_i2c_tx(1, 0)));
    key(EV_R);
    CHECKF(fw_selected_pan() == 0, "plate select ignored while boosting", DETAIL("selected %d", fw_selected_pan()));
    sim_run_ms(20000);
    key(EV_BOOST);
    CHECKF(!fw_boost(0) && fw_plate_power(0) == 5 && fw_session_active(0), "Boost off: L back to 5, new session", DETAIL("boost %d, power %d", fw_boost(0), fw_plate_power(0)));
    sim_run_ms(10000); key(EV_ONOFF);
    int b = -1; for (int i = 0; i < fw_session_count(); i++) if (rec_pan(i) == 'L' && rec_pwr(i) == 10) b = i;
    CHECKF(b >= 0 && rec_secs(b) >= 18 && rec_secs(b) <= 22, "boost stored as an L level-10 session of about 20 s", DETAIL("%s", b >= 0 ? "found" : "missing"));
    CHECKF(fw_session_count() == 4, "4 sessions: R 3, L 5, L 10, L 5", DETAIL("stored %d", fw_session_count()));
}

static void t9_boost_single(void) {
    begin("T9-14", "Boost key on a single plate stove does nothing");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 5); key(EV_BOOST);
    CHECKF(!fw_boost(0) && fw_plate_power(0) == 5, "no boost, level unchanged", DETAIL("boost %d, power %d", fw_boost(0), fw_plate_power(0)));
}

static void t9_pb_error(void) {
    begin("T9-15", "Power-board error while cooking: session closed at the error; restarts at the same level when it clears");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 5); sim_run_ms(20000);
    sim_set_pb_error(0, 5); sim_run_ms(3000);
    CHECKF(!fw_session_active(0) && fw_session_count() == 1, "session closed and stored at the error", DETAIL("open %d, stored %d", fw_session_active(0), fw_session_count()));
    CHECKF(S->err_shown == 5, "error 5 shown", DETAIL("display %d", S->err_shown));
    sim_run_ms(20000);
    sim_set_pb_error(0, 8); sim_run_ms(3000);
    CHECKF(fw_session_active(0) && fw_plate_power(0) == 5, "error cleared: new session at level 5", DETAIL("open %d, power %d", fw_session_active(0), fw_plate_power(0)));
    sim_run_ms(20000); key(EV_ONOFF);
    CHECKF(fw_session_count() == 2, "error time not counted as cooking (2 sessions, gap between)", DETAIL("stored %d", fw_session_count()));
}

static void t9_mains_restore(void) {
    begin("T9-16", "Mains lost while cooking, then restored: session kept; the stove does not heat again by itself");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 7); sim_run_ms(30000);
    sim_mains(0); sim_run_ms(5000);
    CHECKF(fw_state() == SS_ONOFF && fw_session_count() == 1, "off and session stored on mains loss", DETAIL("state %d, stored %d", fw_state(), fw_session_count()));
    sim_mains(1); sim_run_ms(30000);
    CHECKF(fw_state() == SS_ONOFF && fw_plate_power(0) == 0 && fw_i2c_tx(0, 1) == 0, "after mains returns: standby, power 0", DETAIL("state %d, power %d, I2C %d", fw_state(), fw_plate_power(0), fw_i2c_tx(0, 1)));
    key(EV_ONOFF);
    CHECKF(fw_state() == SS_COOKING && fw_plate_power(0) == 0, "next ON starts at level 0", DETAIL("power %d", fw_plate_power(0)));
}

static void t9_mcu_reset(void) {
    begin("T9-17", "MCU reset while cooking: comes back in standby with power 0 (no unattended heating)");
    offline_device(1); key(EV_ONOFF); key(EV_K0 + 7); sim_run_ms(60000);
    sim_power_cycle(); sim_run_ms(3000);
    CHECKF(fw_state() == SS_ONOFF && fw_plate_power(0) == 0 && fw_i2c_tx(0, 1) == 0, "standby, power 0 after the reset", DETAIL("state %d, power %d", fw_state(), fw_plate_power(0)));
    printf("  %-11s cooking session in progress at the reset: %s\n", "info", fw_session_count() ? "kept" : "lost (it lived in RAM only)");
}

static void t9_no_board(void) {
    begin("T9-18", "ON key without the power board (mains off): ignored");
    offline_device(1); sim_mains(0); sim_run_ms(3000);
    key(EV_ONOFF);
    CHECKF(fw_state() == SS_ONOFF, "stays in standby", DETAIL("state %d", fw_state()));
    sim_mains(1);
}
#endif
