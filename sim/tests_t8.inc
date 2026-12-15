/* ================================================================ T8: upload rule (1.1.4 design decision 2026-12-11)
 * Cooking data is uploaded only while the stove is on (Idle / Cooking / Error) and connected, in every payload mode
 * and connection strategy. Nothing new starts once the stove heads for OFF; a publish already written finishes and
 * its PUBACK still erases its blocks. Blocks are only ever deleted after their own PUBACK. */
#ifndef VARIANT_BASELINE

static int t8_cook_written(void) { return sim_count_pubs("Cook", 0) >= 1; }
static int t8_cook_pubs(void) { return sim_count_pubs("Cook", 0); }   /* Cook and CookAgg, delivered or not */

/* Idle (on, not cooking) is an upload state too and adds no session of its own at OFF. Second batches use a new
 * salt: add_sessions() derives start times from the store count, and delivered_sessions() counts distinct times. */
static void t8_upload_while_on(int payload_mode, int strategy, const char *id, const char *title) {
    begin(id, title);
    new_device(); on_and_connect(); sim_run_ms(8000);
    sim_post(fw_set_payload_mode, payload_mode); sim_post(fw_set_strategy, strategy);
    add_sessions(4);
    sim_run_ms(60000);
    int agg = 0, single = delivered_sessions(&agg);
    CHECKF(fw_session_count() == 0 && single + agg == 4, "4 stored blocks uploaded while on (Idle), store empty",
           DETAIL("delivered %d single + %d aggregated, stored %d", single, agg, fw_session_count()));
    sim_post(fw_press_onoff, 0); sim_run_ms(2000);
    int n0 = t8_cook_pubs();
    S->salt = 100000; add_sessions(3);              /* blocks stored while the stove is off */
    sim_run_ms(5 * 60000);
    CHECKF(t8_cook_pubs() == n0, "nothing published while off (5 min)", DETAIL("%d publish(es) while off", t8_cook_pubs() - n0));
    CHECKF(fw_session_count() == 3, "blocks stay in flash", DETAIL("stored %d", fw_session_count()));
    on_and_connect(); sim_run_ms(60000);
    single = delivered_sessions(&agg);
    CHECKF(fw_session_count() == 0 && single + agg == 7, "uploaded at the next stove ON", DETAIL("delivered %d, stored %d", single + agg, fw_session_count()));
    CHECKF(S->nor_violations == 0 && S->hardfaults == 0, "no flash rule violation, no fault", "");
}
static void t8_all_on_demand(void)   { t8_upload_while_on(0, 1, "T8-01", "Upload rule, payload 'all', strategy on_demand"); }
static void t8_ess_on_demand(void)   { t8_upload_while_on(1, 1, "T8-02", "Upload rule, payload 'essential', strategy on_demand"); }
static void t8_all_always_on(void)   { t8_upload_while_on(0, 0, "T8-03", "Upload rule, payload 'all', strategy always_on"); }
static void t8_ess_always_on(void)   { t8_upload_while_on(1, 0, "T8-04", "Upload rule, payload 'essential', strategy always_on"); }

static void t8_all_once(void) {
    begin("T8-05", "Upload rule, strategy once: first ON of the day uploads; nothing while off; next day uploads the rest");
    new_device(); sim_post(fw_set_strategy, 2);
    if (getenv("SIM_DUMP")) sim_post(fw_debug, 1);
    add_sessions(4);
    on_and_connect(); sim_run_ms(60000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 4, "first ON of the day: uploaded while on", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
    sim_post(fw_press_onoff, 0); sim_run_ms(2000);
    int n0 = t8_cook_pubs(); uint32_t c0 = S->m_connects;
    S->salt = 100000; add_sessions(3); sim_run_ms(5 * 60000);
    CHECKF(t8_cook_pubs() == n0 && fw_session_count() == 3, "nothing published while off; blocks stay", DETAIL("%d publish(es), stored %d", t8_cook_pubs() - n0, fw_session_count()));
    stove_on(); sim_run_ms(60000);
    CHECKF(S->m_connects == c0 && fw_session_count() == 3, "second ON the same day: no connection, blocks stay", DETAIL("connects %u -> %u, stored %d", c0, S->m_connects, fw_session_count()));
    sim_post(fw_press_onoff, 0); sim_run_ms(2000);
    S->m_epoch += 86400; sim_post((void (*)(int))fw_set_epoch, (int)(S->m_epoch + S->now_ms / 1000));
    stove_on(); sim_run_ms(90000);
    if (getenv("SIM_DUMP")) printf("%s\n", S->log + (S->log_len > 9000 ? S->log_len - 9000 : 0));
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 7, "next day: uploaded while on", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
}

static void t8_written_publish_finishes(void) {
    begin("T8-06", "Stove OFF while a chunk waits for its PUBACK: that chunk completes and is erased, nothing new starts");
    new_device(); on_and_connect(); sim_run_ms(8000);   /* Idle: adds no session of its own at OFF */
    S->ack_delay_ms = 8000;
    add_sessions(6);
    sim_run_until(t8_cook_written, 30000);
    sim_post(fw_press_onoff, 0);
    sim_run_ms(3 * 60000);
    S->ack_delay_ms = 0;
    CHECKF(t8_cook_pubs() == 1, "only the chunk already written went out", DETAIL("%d cook publishes", t8_cook_pubs()));
    CHECKF(delivered_sessions(NULL) == 2 && fw_session_count() == 4, "its PUBACK erased exactly its 2 blocks; 4 stay", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
    on_and_connect(); sim_run_ms(60000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 6, "rest uploaded at the next ON, each block once", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
}

static void t8_failed_publish_no_retry_off(void) {
    begin("T8-07", "Publish fails just after stove OFF: no retry while off, blocks kept, sent at the next ON");
    new_device(); on_and_connect(); sim_run_ms(8000);   /* Idle */
    S->m_pub_mode = PUB_FAIL_URC; S->fail_delay_ms = 4000;
    add_sessions(2);
    sim_run_until(t8_cook_written, 30000);
    sim_post(fw_press_onoff, 0);
    sim_run_ms(15 * 60000);
    CHECKF(t8_cook_pubs() == 1, "no retry while the stove is off (15 min)", DETAIL("%d cook publishes", t8_cook_pubs()));
    CHECKF(fw_session_count() == 2, "blocks kept", DETAIL("stored %d", fw_session_count()));
    S->m_pub_mode = PUB_ACK;
    on_and_connect(); sim_run_ms(60000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 2, "sent at the next ON", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
}

static void t8_below_ncb(void) {
    begin("T8-08", "One block stored (ncb = 2): waits while on; uploads once a second block is stored");
    new_device(); on_and_connect(); sim_run_ms(8000);
    add_sessions(1); sim_run_ms(60000);
    CHECKF(t8_cook_pubs() == 0 && fw_session_count() == 1, "a single block is held back", DETAIL("%d publish(es), stored %d", t8_cook_pubs(), fw_session_count()));
    add_sessions(1); sim_run_ms(60000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 2, "both sent once the second arrives", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
}

/* STATE_ERROR is unreachable in this firmware (nothing raises EVENT_READ_ERROR): a power-board error is shown on
 * the display while the FSM stays in Cooking. So this checks the case that does occur. */
static void t8_error_state(void) {
    begin("T8-09", "Upload continues while a power-board error is shown during cooking");
    new_device(); on_and_connect(); sim_run_ms(8000);
    sim_post(fw_set_power, 5); sim_run_ms(2000);
    S->err_shown = -1; sim_set_pb_error(0, 5); sim_run_ms(3000);
    int shown = S->err_shown, st = fw_state();
    add_sessions(2); sim_run_ms(60000);
    sim_set_pb_error(0, 8);
    printf("  %-11s error 5 on display: %s, FSM state %d (STATE_ERROR = 3 is never entered)\n", "info", shown == 5 ? "yes" : "no", st);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 2, "blocks uploaded while the error is shown", DETAIL("delivered %d, stored %d", delivered_sessions(NULL), fw_session_count()));
}
/* Strategy "once" drives meta -> errors -> sessions from PAYLOAD_IDLE only when metaPayloadDue() (Payload.c, CONN_ONCE).
 * With sendMeta off that is never true, so the sessions step is never reached. Same gate when the meta interval has not
 * elapsed at the first connection of a new day (stove used < 24 h after the last meta): see T8-05. */
static void t8_once_meta_off(void) {
    begin("T8-10", "Strategy once with sendMeta off: stored blocks are uploaded at the first ON of the day");
    new_device(); on_and_connect(); sim_run_ms(20000);    /* on_demand: boot meta goes out, replies are visible */
    modem_inject_downlink("{\"ty\":\"pu\",\"cid\":8101,\"connStrategy\":\"once\",\"sendMeta\":false}"); sim_run_ms(6000);
    const sim_pub_t *r = sim_last_pub("\"cid\":8101,");
    CHECKF(t7_has(r, "\"cs\":\"once\"") && t7_has(r, "\"CEM\":\"1X1X0\""), "once + sendMeta off applied (saved to flash)", t7_p(r));
    sim_post(fw_press_onoff, 0); sim_run_ms(5000);
    add_sessions(4);
    sim_power_cycle(); sim_run_ms(2000);                  /* new boot */
    S->m_epoch += 86400;                                  /* and a new UTC day: the day's one connection is due */
    on_and_connect(); sim_run_ms(120000);
    CHECKF(fw_session_count() == 0 && delivered_sessions(NULL) == 4, "blocks uploaded while on", DETAIL("delivered %d, stored %d, connects %u", delivered_sessions(NULL), fw_session_count(), S->m_connects));
}
#endif
