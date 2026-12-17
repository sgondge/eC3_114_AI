/* ================================================================ ESS: essential payload mode x connection strategy
 * Spec item "Essential mode payload and its connection strategy configuration" (REQ-13): essential mode must work with
 * each connection strategy. Essential sends one CookAgg that covers every stored block, so the numCookBlock chunk
 * size does not apply to it. */
#ifndef VARIANT_BASELINE
static int ess_strategy_cmd(int cid, int strat, int ncb) {
    static const char *const sn[3] = {"always_on", "on_demand", "once"};
    char j[200];
    snprintf(j, sizeof j, "{\"ty\":\"pu\",\"cid\":%d,\"payloadMode\":\"essential\",\"connStrategy\":\"%s\",\"numCookBlock\":%d}", cid, sn[strat], ncb);
    return t7_ok(t7_cmd(cid, j));
}
static void ess_below_ncb(int strat, const char *id, const char *title) {
    int agg = 0;
    begin(id, title);
    new_device(); on_and_connect(); sim_run_ms(8000);
    CHECKF(ess_strategy_cmd(13000 + strat, strat, 10), "pu essential + strategy + numCookBlock 10 applied", "");
    if (strat == 2) {                    /* once: the day's upload is done; blocks go at the next day's connection */
        sim_post(fw_press_onoff, 0); sim_run_ms(2000);
        add_sessions(3);
        S->m_epoch += 86400; sim_post((void (*)(int))fw_set_epoch, (int)(S->m_epoch + S->now_ms / 1000));
        stove_on();
    } else {
        add_sessions(3);
    }
    sim_run_ms(90000);
    delivered_sessions(&agg);
    CHECKF(agg == 3 && fw_session_count() == 0, "3 stored blocks go out as one CookAgg while on; store empty",
           DETAIL("in aggregates %d, stored %d, CookAgg publishes %d", agg, fw_session_count(), sim_count_pubs("CookAgg", 0)));
    CHECKF(S->hardfaults == 0, "no fault", "");
}
static void ess_01(void) { ess_below_ncb(0, "ESS-01", "Essential, always_on, numCookBlock 10, 3 blocks: aggregate sent (ncb does not hold it back)"); }
static void ess_02(void) { ess_below_ncb(1, "ESS-02", "Essential, on_demand, numCookBlock 10, 3 blocks: aggregate sent (ncb does not hold it back)"); }
static void ess_03(void) { ess_below_ncb(2, "ESS-03", "Essential, once, numCookBlock 10, 3 blocks: aggregate sent"); }

static void ess_full(int strat, const char *id, const char *title) {
    long agg0 = 0; int agg = 0;
    begin(id, title);
    wr_offline_device(); wr_fill();
    int raw = fw_session_count();
    sim_post(fw_wr_cook, 7);
    fw_has_agg(&agg0);
    sim_post(fw_set_payload_mode, 1); sim_post(fw_set_strategy, strat);
    S->m_connect_ok = 1; S->npub = 0;
    on_and_connect();
    for (int i = 0; i < 1200 && fw_session_count() > 0; i++) { keep_on_idle(); sim_run_ms(500); }
    delivered_sessions(&agg);
    CHECKF(fw_session_count() == 0 && !fw_has_agg(NULL), "full store with folded aggregate drained in essential mode",
           DETAIL("raw %d + folded %ld; still stored %d, CookAgg publishes %d", raw, agg0, fw_session_count(), sim_count_pubs("CookAgg", 0)));
    const sim_pub_t *g = sim_last_pub("CookAgg");
    printf("  %-11s last CookAgg: %.160s\n", "info", g ? g->payload : "none");
    CHECKF(S->hardfaults == 0 && S->nor_violations_store == 0, "no fault, no flash rule violation in the store", DETAIL("hardfaults %d, store violations %d", S->hardfaults, S->nor_violations_store));
}
static void ess_04(void) { ess_full(1, "ESS-04", "Essential, on_demand: full store + 7 folded drains"); }
static void ess_05(void) { ess_full(2, "ESS-05", "Essential, once: full store + 7 folded drains on the day's connection"); }
static void ess_06(void) { ess_full(0, "ESS-06", "Essential, always_on: full store + 7 folded drains"); }
#endif
