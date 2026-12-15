/* ================================================================ T6: AT+CMQTTTOPIC -> ERROR
 * Field log: AT+CMQTTTOPIC=0,25 -> ERROR, repeated every ~3.1 s. The modem's MQTT session is gone
 * (or was never up) while the firmware still runs the cook upload: payloadSend() fires 3 s after
 * payloadDelay() without checking the connection, each ERROR counts as a failed publish and
 * cookPublishFailed() re-arms payloadDelay() -> 5 ERRORs, then a 600 s back-off. */

static int t6_done_cook(void) { return count_cook() >= 1; }

static void t6_session_lost_silent(void) {
    begin("T6-01", "MQTT session lost with no URC, then stove off with sessions: no ERROR loop, uploaded on next connect");
    new_device(); CHECKF(on_and_connect(), "stove on, MQTT connected", ""); sim_run_ms(8000);
    add_sessions(2);
    modem_mqtt_lost(0);
    S->m_topic_err = 0;
    sim_post(fw_press_onoff, 0);
    sim_run_ms(60000);
    FIXEDF(S->m_topic_err <= 1, "at most one AT+CMQTTTOPIC ERROR after the session is gone", DETAIL("%u errors", S->m_topic_err));
    CHECKF(fw_session_count() == 2, "sessions kept in flash", DETAIL("stored %d", fw_session_count()));
    CHECKF(fw_conn_state() != C_CONNECTED, "firmware no longer thinks it is connected", DETAIL("state %d", fw_conn_state()));
    CHECKF(on_and_connect(), "reconnects on the next stove-on", "");
    sim_run_until(t6_done_cook, 60000); sim_run_ms(20000);
    FIXEDF(count_cook() >= 1 && fw_session_count() == 0, "sessions delivered after reconnect", DETAIL("cook msgs %d, stored %d", count_cook(), fw_session_count()));
}

static void t6_session_lost_urc(void) {
    begin("T6-02", "+CMQTTCONNLOST while cooking: firmware reconnects, no AT+CMQTTTOPIC ERROR");
    new_device(); CHECKF(on_and_connect(), "stove on, MQTT connected", ""); sim_run_ms(8000);
    uint32_t c0 = S->m_connects;
    S->m_topic_err = 0;
    modem_mqtt_lost(1);
    sim_run_ms(30000);
    FIXEDF(S->m_connects > c0 && connected(), "reconnected while the stove is on", DETAIL("connects %u -> %u, state %d", c0, S->m_connects, fw_conn_state()));
    add_sessions(2);
    keep_cooking();                                                    /* 1.1.4: upload while on */
    sim_run_ms(60000);
    FIXEDF(S->m_topic_err == 0, "no AT+CMQTTTOPIC ERROR", DETAIL("%u errors", S->m_topic_err));
    FIXEDF(fw_session_count() == 0, "sessions delivered", DETAIL("stored %d", fw_session_count()));
}

static void t6_off_before_connect(void) {
    begin("T6-03", "Stove switched off before MQTT connects (sessions in flash): no AT+CMQTTTOPIC sent");
    new_device();
    S->m_connect_ok = 0;                         /* broker refuses: never CONNECTED */
    add_sessions(2);
    stove_on(); sim_run_ms(4000);
    S->m_topic_err = 0;
    sim_post(fw_press_onoff, 0);
    sim_run_ms(60000);
    FIXEDF(S->m_topic_err == 0, "no publish attempted without a connection", DETAIL("%u AT+CMQTTTOPIC errors", S->m_topic_err));
    CHECKF(fw_session_count() == 2, "sessions kept in flash", DETAIL("stored %d", fw_session_count()));
    S->m_connect_ok = 1;
}
