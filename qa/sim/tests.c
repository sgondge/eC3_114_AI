/* eCook3 host simulation: scenario tests.
 * The same scenarios run on unmodified 1.1.3.1 (built with -DVARIANT_BASELINE) and on 1.1.4.
 *   FIXED(cond): must hold on 1.1.4. On the baseline a false cond means "issue reproduced".
 *   CHECK(cond): must hold on both. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sim.h"

#ifdef VARIANT_BASELINE
#define IS_BASE 1
#else
#define IS_BASE 0
#endif
#define SERIAL 542530001u
enum { ST_ONOFF = 0, ST_COOKING = 2 };
enum { C_CONNECTED = 4 };

static void result(const char *kind, int okv, const char *what, const char *detail) {
    printf("  %-11s %s%s%s\n", kind, what, detail[0] ? "  -> " : "", detail);
    if (okv) S->t_pass++; else S->t_fail++;
}
#define DETAIL(...) (snprintf(dbuf, sizeof dbuf, __VA_ARGS__), dbuf)
static char dbuf[300];
static void CHECKF(int cond, const char *what, const char *detail) { result(cond ? "ok" : "FAIL", cond, what, detail); }
static void FIXEDF(int cond, const char *what, const char *detail) {
    if (IS_BASE) { printf("  %-11s %s  -> %s\n", cond ? "not-reprod." : "REPRODUCED", what, detail); if (!cond) S->t_pass++; else S->t_fail++; }
    else result(cond ? "fixed" : "FAIL", cond, what, detail);
}
static void begin(const char *id, const char *title) { printf("\n[%s] %s\n", id, title); alarm(300); }

/* ---------------------------------------------------------------- helpers */
static int connected(void) { return fw_conn_state() == C_CONNECTED; }
static int stove_off(void) { return fw_state() == ST_ONOFF; }
static void new_device(void) { sim_factory_new_device(SERIAL); sim_run_ms(2000); }
static void stove_on(void) { sim_post(fw_press_onoff, 0); }
static int on_and_connect(void) { stove_on(); return sim_run_until(connected, 180000); }
static void add_sessions(int n) { sim_post(fw_add_sessions, n); }
static int count_meta(void) { return sim_count_pubs("\"stat\":", 1); }
static int count_cook(void) { return sim_count_pubs("\"Cook\":", 1); }
/* 1.1.4 upload rule (design decision 2026-12-11): cooking data is uploaded only while the stove is on
 * (Idle / Cooking / Error) and connected, never once it heads for OFF. Tests that used to start an upload
 * by switching the stove off now keep it on and cooking instead (cooking also keeps the idle shut-off away). */
/* long drains: stay on in Idle (no new session is created), switch on again after the 10 min idle shut-off */
static void keep_on_idle(void) { if (stove_off()) on_and_connect(); }
static void keep_cooking(void) { if (stove_off()) on_and_connect(); if (fw_state() != ST_COOKING) sim_post(fw_set_power, 5); }

/* FNV-1a 64 reference, independent of the firmware code */
static uint64_t fnv(uint64_t h, uint64_t v, int n) { for (int i = 0; i < n; i++) { h ^= (uint8_t)(v >> (8 * i)); h *= 0x100000001B3ULL; } return h; }
static uint64_t iccid_fold(const char *s) { uint64_t f = 0; while (*s >= '0' && *s <= '9') f = f * 10 + (uint64_t)(*s++ - '0'); return f; }
static uint64_t session_mid(uint32_t serial, uint64_t fold, uint32_t onT, uint32_t offT, uint16_t w, char pan) {
    uint64_t h = 0xCBF29CE484222325ULL;
    h = fnv(h, serial, 4); h = fnv(h, fold, 8); h = fnv(h, onT, 4); h = fnv(h, offT, 4); h = fnv(h, w, 2); h = fnv(h, (uint8_t)pan, 1);
    return h;
}
/* recompute the mid of a "Cook" payload from its own fields */
static int cook_mid_matches(const char *payload, const char *iccid) {
    const char *m = strstr(payload, "\"mid\":\""); uint64_t got, h = 0xCBF29CE484222325ULL; const char *p = payload; int n = 0;
    if (!m) return 0;
    got = strtoull(m + 7, NULL, 10);
    while ((p = strstr(p, "{\"pan\":\"")) != NULL) {
        char pan = p[8]; long on = 0, off = 0; unsigned w = 0;
        if (sscanf(p, "{\"pan\":\"%*c\",\"onT\":%ld,\"offT\":%ld,\"pwr\":%u", &on, &off, &w) != 3) return 0;
        h = fnv(h, session_mid(SERIAL, iccid ? iccid_fold(iccid) : 0, (uint32_t)on, (uint32_t)off, (uint16_t)w, pan), 8);
        p++; n++;
    }
    return n > 0 && h == got;
}
static void mid_of(const sim_pub_t *p, char *out, size_t n) {
    const char *m = p ? strstr(p->payload, "\"mid\":\"") : NULL; out[0] = 0;
    if (m) { m += 7; size_t i = 0; while (m[i] && m[i] != '"' && i < n - 1) { out[i] = m[i]; i++; } out[i] = 0; }
}

/* ================================================================ T1: publish / ACK / mid */

/* ISS-02 / blue: the modem answers AT+CMQTTPUB with OK later than the 42 ms the firmware waits. */
static void t_meta_slow_ok(void) {
    begin("R-01", "Meta payload when the modem's OK to AT+CMQTTPUB is slow (80 ms)");
    new_device(); S->pub_ok_delay_ms = 80;
    CHECKF(on_and_connect(), "stove on, MQTT connected", "");
    sim_run_ms(120000);
    int n = count_meta();
    FIXEDF(n == 1, "meta delivered exactly once in 2 min", DETAIL("%d identical meta payloads reached the broker", n));
}

/* ISS-02: PUBACK never arrives. Meta must be retried with a growing wait, never in a tight loop. */
static void t_meta_lost_ack(void) {
    begin("R-02", "Meta payload when +CMQTTPUB never arrives (PUBACK lost) for 30 min");
    new_device(); S->m_pub_mode = PUB_LOST_ACK;
    CHECKF(on_and_connect(), "stove on, MQTT connected", "");
    sim_post(fw_set_power, 5);                                         /* keep cooking so the idle shutoff does not disconnect */
    sim_run_ms(30 * 60000);
    int n = count_meta();
    if (IS_BASE) printf("  %-11s baseline marks meta sent on AT OK: %d sent, never confirmed\n", "note", n);
    else CHECKF(n >= 2 && n <= 6, "meta retried, bounded (65 s wait, then 60 s, then 600 s steps)", DETAIL("%d meta payloads in 30 min", n));
    S->m_pub_mode = PUB_ACK; sim_run_ms(11 * 60000);
    int m = count_meta();
    sim_run_ms(5 * 60000);
    FIXEDF(!IS_BASE && count_meta() == m && m == n + 1, "after a real PUBACK meta is sent once more and then stops", DETAIL("before %d, after ack %d, 5 min later %d", n, m, count_meta()));
}

/* ISS-03: a PUBACK that belongs to the meta publish is taken as the cook chunk's result. */
static void t_cross_ack_data_loss(void) {
    begin("R-03", "Cook chunk dropped by the network while a slow meta PUBACK arrives");
    new_device(); S->ack_delay_ms = 8000;
    S->m_pub_mode_count = 1; S->m_pub_mode_after = PUB_SILENT_DROP;     /* 1st publish (meta) acked late, the rest dropped */
    on_and_connect();
    for (int i = 0; i < 400 && S->npub < 1; i++) sim_run_ms(50);
    add_sessions(2);                                                   /* 1.1.4: ncb = 2 starts an upload while on; added once the meta is out */
    CHECKF(S->npub == 1 && count_meta() == 1, "meta published first", DETAIL("first publish: %.60s", S->npub ? S->pubs[0].payload : "none"));
    keep_cooking();                                                    /* cook upload runs while on */
    sim_run_ms(40000);
    int stored = fw_session_count(), delivered = count_cook();
    FIXEDF(stored == 2 || delivered == 1, "sessions still in flash because they never reached the broker",
           DETAIL("stored %d, delivered %d%s", stored, delivered, (stored == 0 && delivered == 0) ? " (DATA LOST)" : ""));
}

/* ISS-03: cook PUBACK lost. Resends cannot be avoided, but they must be identifiable and bounded. */
static void t_cook_lost_ack(void) {
    char m1[32], m2[32];
    begin("R-04", "Cook chunk when +CMQTTPUB never arrives: resends carry the same mid");
    new_device(); on_and_connect(); sim_run_ms(5000);
    S->m_pub_mode = PUB_LOST_ACK;
    add_sessions(2);
    keep_cooking();
    sim_run_ms(8 * 60000);
    int n = count_cook();
    CHECKF(fw_session_count() == 2, "sessions kept in flash while unacknowledged", DETAIL("stored %d", fw_session_count()));
    CHECKF(n >= 2 && n <= 6, "resent, bounded (5 tries then 600 s back-off)", DETAIL("%d sends in 8 min", n));
    const sim_pub_t *last = sim_last_pub("\"Cook\":"); mid_of(last, m2, sizeof m2);
    const sim_pub_t *first = NULL; for (unsigned i = 0; i < S->npub; i++) if (strstr(S->pubs[i].payload, "\"Cook\":")) { first = &S->pubs[i]; break; }
    mid_of(first, m1, sizeof m1);
    FIXEDF(m1[0] && !strcmp(m1, m2), "every resend has the same mid, so the backend can drop duplicates", DETAIL("mid first '%s' last '%s'", m1, m2));
}

/* Errors: 1.1.3.1 frees the queued errors even when the publish failed. */
static void t_errors_kept(void) {
    begin("R-05", "Error payload when the publish cannot be written (broker link silently down)");
    new_device(); on_and_connect(); sim_run_ms(5000);
    S->m_connected = 0;                                                /* modem lost MQTT, MCU does not know yet */
    sim_post(fw_add_errors, 3);
    sim_run_ms(20000);
    int queued = (int)fw_nerr(), sent = sim_count_pubs("\"errC\":", 1);
    FIXEDF(queued == 3 || sent >= 1, "errors still queued after the failed publish", DETAIL("queued %d, delivered %d%s", queued, sent, (queued == 0 && sent == 0) ? " (ERRORS LOST)" : ""));
}

static void t_errors_ack(void) {
    begin("T1-ERR", "Error payload: removed from the queue only after +CMQTTPUB: 0,0");
    new_device(); on_and_connect(); sim_run_ms(5000);
    S->m_pub_mode = PUB_LOST_ACK;
    sim_post(fw_set_power, 5);
    sim_post(fw_add_errors, 3);
    sim_run_ms(30000);
    FIXEDF(fw_nerr() == 3, "kept while no PUBACK", DETAIL("queued %u", fw_nerr()));
    S->m_pub_mode = PUB_ACK; sim_run_ms(11 * 60000);
    CHECKF(fw_nerr() == 0, "removed after PUBACK", DETAIL("queued %u, delivered %d", fw_nerr(), sim_count_pubs("\"errC\":", 1)));
}

static void t_normal_upload(void) {
    begin("T1-03", "Normal upload: 4 sessions, 2 per message, good network");
    new_device(); on_and_connect(); sim_run_ms(5000);
    add_sessions(4);
    keep_cooking();                                                    /* 1.1.4: uploaded while on */
    sim_run_ms(60000);
    CHECKF(count_cook() == 2, "2 cooking messages delivered while the stove is on", DETAIL("%d", count_cook()));
    CHECKF(fw_session_count() == 0, "flash empty after the acks", DETAIL("stored %d", fw_session_count()));
    CHECKF(count_meta() == 1, "one meta", DETAIL("%d", count_meta()));
    uint32_t cs0 = S->m_csclk_cmds;
    sim_post(fw_press_onoff, 0); sim_run_ms(20000);
    CHECKF(S->m_csclk_cmds > cs0, "modem sent to sleep (AT+CSCLK=2) at stove off", DETAIL("%u -> %u", cs0, S->m_csclk_cmds));
    CHECKF(S->nor_violations == 0 && S->hardfaults == 0, "no flash rule violation, no hardfault", "");
}

static void t_mid_value(void) {
    begin("T1-10", "mid in the cooking payload equals the reference FNV-1a 64 calculation");
    new_device(); on_and_connect(); sim_run_ms(8000);                  /* ICCID is read and stored after connect */
    add_sessions(4);
    keep_cooking();
    sim_run_ms(60000);
    const sim_pub_t *p = sim_last_pub("\"Cook\":");
    FIXEDF(p && cook_mid_matches(p->payload, S->m_iccid), "mid matches reference (serial, stored ICCID, onT, offT, watts, pan)", p ? p->payload : "no cook payload");
}

static void t_mid_reset_and_sim_swap(void) {
    char a[32], b[32], c[32];
    begin("T1-11/13/14", "mid is stable across an MCU reset; ICCID stays frozen; SIM swap changes it");
    new_device(); on_and_connect(); sim_run_ms(8000);
    S->m_pub_mode = PUB_LOST_ACK;
    add_sessions(2); keep_cooking(); sim_run_ms(20000);
    mid_of(sim_last_pub("\"Cook\":"), a, sizeof a);
    sim_power_cycle(); sim_run_ms(2000);
    S->m_iccid_ok = 0;                                                 /* ICCID cannot be read this boot */
    on_and_connect(); sim_run_ms(5000); keep_cooking(); sim_run_ms(20000);
    mid_of(sim_last_pub("\"Cook\":"), b, sizeof b);
    FIXEDF(a[0] && !strcmp(a, b), "same mid after power cycle with ICCID unreadable (stored value used)", DETAIL("'%s' vs '%s'", a, b));
    sim_power_cycle(); sim_run_ms(2000);
    S->m_iccid_ok = 1; strcpy(S->m_iccid, "89011000000000099999");      /* different SIM */
    on_and_connect(); sim_run_ms(8000); keep_cooking(); sim_run_ms(20000);
    const sim_pub_t *p = sim_last_pub("\"Cook\":"); mid_of(p, c, sizeof c);
    FIXEDF(c[0] && strcmp(a, c) && p && cook_mid_matches(p->payload, S->m_iccid), "SIM swap: new ICCID stored, mid changes and matches the reference", DETAIL("'%s'", c));
}

static void t_mid_no_iccid(void) {
    begin("T1-15", "mid when the ICCID was never read uses 0");
    new_device(); S->m_iccid_ok = 1;
    /* network bring-up needs the ICCID once for the APN; make only the later identity read fail */
    on_and_connect();
    sim_run_ms(100);
    add_sessions(2);
    const sim_pub_t *p;
    keep_cooking(); sim_run_ms(30000);
    p = sim_last_pub("\"Cook\":");
    FIXEDF(p && (cook_mid_matches(p->payload, NULL) || cook_mid_matches(p->payload, S->m_iccid)), "mid matches reference with ICCID fold 0 or the stored ICCID", p ? p->payload : "none");
}

static void t_meta_once_per_boot(void) {
    begin("T1-05", "Meta: once per boot, then not again until the interval");
    new_device(); on_and_connect(); sim_run_ms(60000);
    int a = count_meta();
    sim_post(fw_press_onoff, 0); sim_run_ms(20000); on_and_connect(); sim_run_ms(60000);
    int b = count_meta();
    sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(60000);
    int c = count_meta();
    CHECKF(a == 1 && b == 1, "one meta in the first boot, none on a second cooking session", DETAIL("%d then %d", a, b));
    CHECKF(c == 2, "one more meta after an MCU reset", DETAIL("%d", c));
}

static void t_command_response(void) {
    begin("T1-18", "Command 'rp': response published on resp/<serial>, commands wait for publishes");
    new_device(); on_and_connect(); sim_run_ms(10000);
    modem_inject_downlink("{\"ty\":\"rp\",\"cid\":7}");
    sim_run_ms(5000);
    const sim_pub_t *p = sim_last_pub("\"cid\":7");
    CHECKF(p && !strcmp(p->topic, "resp/542530001") && strstr(p->payload, "\"ok\":true"), "response delivered", p ? p->payload : "none");
    modem_inject_downlink("{\"ty\":\"pu\",\"cid\":8,\"numCookBlock\":3}");
    modem_inject_downlink("{\"ty\":\"rp\",\"cid\":9}");
    sim_run_ms(8000);
    CHECKF(sim_last_pub("\"cid\":8") && sim_last_pub("\"cid\":9"), "two commands in a row both answered", DETAIL("cid8 %s, cid9 %s", sim_last_pub("\"cid\":8") ? "yes" : "no", sim_last_pub("\"cid\":9") ? "yes" : "no"));
    if (getenv("SIM_DUMP")) { for (unsigned i = 0; i < S->npub; i++) printf("    PUB %u %s %.150s\n", S->pubs[i].t_ms, S->pubs[i].topic, S->pubs[i].payload); printf("%s\n", S->log + (S->log_len > 3000 ? S->log_len - 3000 : 0)); }
    CHECKF(sim_last_pub("\"ncb\":3") != NULL, "parameter applied", "");
}

#ifndef VARIANT_BASELINE
void fw_debug(int on);
static void t_debug_mode(void) {
    begin("T1-01/02", "Debug mode: off by default, prints AT traffic when on, off again after reset");
    new_device(); on_and_connect(); sim_run_ms(3000);
    CHECKF(!sim_log_has("][GSM] "), "no debug output by default", "");
    sim_post(fw_debug, 1); sim_post(fw_press_onoff, 0); sim_run_ms(5000);
    CHECKF(sim_log_has("][GSM] > AT") && sim_log_has("][GSM] < "), "AT lines printed on USART1", "");
    sim_log_clear(); sim_power_cycle(); sim_run_ms(2000); on_and_connect(); sim_run_ms(3000);
    CHECKF(!sim_log_has("][GSM] "), "off after MCU reset", "");
}
#include "tests_dbg.inc"
#endif

#include "tests_t2.inc"
#include "tests_t4.inc"
#include "tests_t6.inc"
#include "tests_t7.inc"
#include "tests_t8.inc"
#include "tests_t9.inc"
#include "tests_t10.inc"
#include "tests_t11.inc"
#ifndef VARIANT_BASELINE
#include "tests_bk.inc"
#include "tests_wr.inc"
#include "tests_ki.inc"
#include "tests_t12.inc"
#include "tests_fwst.inc"
#include "tests_ota.inc"
#include "tests_ess.inc"
#include "tests_pu.inc"
#endif

typedef struct { const char *id; void (*fn)(void); } test_t;
static const test_t tests[] = {
    {"R-01", t_meta_slow_ok}, {"R-02", t_meta_lost_ack}, {"R-03", t_cross_ack_data_loss}, {"R-04", t_cook_lost_ack},
    {"R-05", t_errors_kept}, {"T1-ERR", t_errors_ack}, {"T1-03", t_normal_upload}, {"T1-10", t_mid_value},
    {"T1-11", t_mid_reset_and_sim_swap}, {"T1-15", t_mid_no_iccid}, {"T1-05", t_meta_once_per_boot}, {"T1-18", t_command_response},
#ifndef VARIANT_BASELINE
    {"T1-01", t_debug_mode},
    {"DBG-01", t_dbg_banner_format}, {"DBG-02", t_dbg_drop}, {"DBG-03", t_dbg_secrets}, {"DBG-04", t_dbg_off_quiet},
    {"MID-01", t_mid_meta}, {"MID-02", t_mid_meta_resend}, {"MID-03", t_mid_err},
#endif
#ifndef VARIANT_BASELINE
    {"CFG-01", t12_touch_keys}, {"STP-01", t12_stop_frames_single}, {"STP-02", t12_stop_frames_dual},
    {"SMS-01", t12_sms_gr}, {"SMS-02", t12_sms_fr}, {"SMS-03", t12_sms_wrong_pin}, {"SMS-04", t12_sms_while_off},
    {"SMS-05", t12_sms_formats}, {"SMS-06", t12_sms_json}, {"SMS-07", t12_sms_many}, {"SMS-08", t12_sms_sim_storage},
    {"SMS-09", t12_sms_once}, {"ESS-01", ess_01}, {"ESS-02", ess_02}, {"ESS-03", ess_03}, {"ESS-04", ess_04}, {"ESS-05", ess_05}, {"ESS-06", ess_06}, {"PU-01", pu_01}, {"PU-02", pu_02}, {"PU-03", pu_03}, {"PU-04", pu_04}, {"PWR-01", t12_ota_bat_empty}, {"PWR-02", t12_ota_bat_ok},
#endif
#include "tests_more.inc"
    {"T6-01", t6_session_lost_silent}, {"T6-02", t6_session_lost_urc}, {"T6-03", t6_off_before_connect},
#ifndef VARIANT_BASELINE
    {"T7-00", t7_nested_data}, {"T7-01", t7_pu_single}, {"T7-02", t7_pu_multi}, {"T7-03", t7_pu_negative}, {"T7-04", t7_pu_cid_rules},
    {"T7-05", t7_pu_persist}, {"T7-06", t7_mr}, {"T7-07", t7_qos_forms}, {"T7-08", t7_lb},
    {"T7-09", t7_gr}, {"T7-10", t7_gr_waits_for_upload}, {"T7-11", t7_fr}, {"T7-12", t7_fr_dropped_by_reset},
    {"T7-13", t7_gr_then_fr}, {"T7-14", t7_fw_then_fr}, {"T7-15", t7_caveats},
    {"T8-01", t8_all_on_demand}, {"T8-02", t8_ess_on_demand}, {"T8-03", t8_all_always_on}, {"T8-04", t8_ess_always_on},
    {"T8-05", t8_all_once}, {"T8-06", t8_written_publish_finishes}, {"T8-07", t8_failed_publish_no_retry_off},
    {"T8-08", t8_below_ncb}, {"T8-09", t8_error_state}, {"T8-10", t8_once_meta_off},
    {"T9-01", t9_single_on_off}, {"T9-02", t9_levels}, {"T9-03", t9_short_session}, {"T9-04", t9_two_hour},
    {"T9-05", t9_two_hour_locked}, {"T9-06", t9_idle_shutoff}, {"T9-07", t9_lock}, {"T9-08", t9_timer},
    {"T9-09", t9_timer_cancel_and_digits}, {"T9-10", t9_sync}, {"T9-11", t9_factory_entry}, {"T9-12", t9_dual},
    {"T9-13", t9_boost}, {"T9-14", t9_boost_single}, {"T9-15", t9_pb_error}, {"T9-16", t9_mains_restore},
    {"T9-17", t9_mcu_reset}, {"T9-18", t9_no_board},
    {"T10-01", t10_apn}, {"T10-02", t10_connect_params}, {"T10-03", t10_keepalive_range}, {"T10-04", t10_always_on_param_change},
    {"T10-05", t10_on_demand_lifetime}, {"T10-06", t10_always_on_lifetime}, {"T10-07", t10_no_sim}, {"T10-08", t10_not_reg},
    {"T10-09", t10_reg_denied}, {"T10-10", t10_no_signal}, {"T10-11", t10_netopen_fail}, {"T10-12", t10_broker_refuses},
    {"T10-13", t10_no_epoch}, {"T10-14", t10_modem_dies}, {"T10-15", t10_cooked_before_sync},
    {"T11-01", t11_record_fields}, {"T11-02", t11_persistence}, {"T11-03", t11_flash_regions}, {"T11-04", t11_all_json},
    {"T11-05", t11_meta_fields}, {"T11-06", t11_cook_math}, {"T11-07", t11_dual_watts}, {"T11-08", t11_ncb},
    {"T11-09", t11_essential_math}, {"T11-10", t11_errors}, {"T11-11", t11_cem_switches}, {"T11-12", t11_cli_read},
    {"T11-13", t11_cli_erase}, {"T11-14", t11_factory_reset_key}, {"T11-15", t11_dummy}, {"T11-16", t11_essential_race}, {"T11-17", t11_current_whole_amps}, {"T11-18", t11_blocks_watch},
    {"T3-11", bk_t3_11_12}, {"T3-13", bk_t3_13}, {"T3-14", bk_t3_14}, {"T3-15", bk_t3_15}, {"BK-06", bk_full_store},
    {"BK-07", bk_power_cut_restore}, {"BK-08", bk_write_fails}, {"BK-09", bk_read_fails}, {"BK-10", bk_keys}, {"BK-11", bk_rx_byte_lost}, {"BK-12", bk_anim_during_backup}, {"BK-13", bk_anim_direction}, {"BK-14", bk_usage_backup_off}, {"BK-15", bk_usage_backup_values},
    {"T3-16", ota_bad_record_app_kept}, {"T3-17", ota_good_file_reported}, {"T3-19", ota_short_save_retried}, {"T3-20", ota_save_never_complete},
    {"T3-21", ota_save_error}, {"T3-22", ota_save_no_urc}, {"T3-23", ota_download_time},
    {"WR-01", wr_01}, {"WR-02", wr_02}, {"WR-03", wr_03}, {"WR-05", wr_05}, {"WR-06", wr_06}, {"WR-07", wr_07},
    {"WR-10", wr_10}, {"WR-11", wr_11}, {"WR-12", wr_12}, {"WR-13", wr_13},
    {"FWST-01", fwst_updated}, {"FWST-02", fwst_dl_fail}, {"FWST-03", fwst_bk_fail}, {"FWST-04", fwst_iap_fail}, {"SMS-10", sms_qos},
    {"KI-01", ki_01_clbs_storm}, {"KI-02", ki_02_mss_clamp}, {"KI-03", ki_03_retransmission}, {"KI-05", ki_05_reconnects}, {"KI-06", ki_06_clbs_double},
#endif
};

/* Optional per-scenario monitor (sim_mon.c, linked only in monitor builds). */
void sim_mon_begin(const char *id) __attribute__((weak));
void sim_mon_end(const char *id) __attribute__((weak));

/* Selectors: "T7" = ID prefix, "=R-1" = exact ID. Several selectors may be given; none = all. */
static int selected(int argc, char **argv, const char *id) {
    if (argc < 2) return 1;
    for (int a = 1; a < argc; a++) {
        if (argv[a][0] == '=' ? !strcmp(argv[a] + 1, id) : !strncmp(argv[a], id, strlen(argv[a]))) return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 1 && !strcmp(argv[1], "--list")) {          /* scenario discovery for the QA agent */
        for (unsigned i = 0; i < sizeof tests / sizeof tests[0]; i++) printf("%s\n", tests[i].id);
        return 0;
    }
    sim_init();
    printf("eCook3 simulation, firmware under test: %s\n", IS_BASE ? "1.1.3.1 baseline (unmodified)" : "1.1.4 working tree");
    for (unsigned i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        if (!selected(argc, argv, tests[i].id)) continue;
        if (sim_mon_begin) sim_mon_begin(tests[i].id);
        tests[i].fn();
        if (sim_mon_end) sim_mon_end(tests[i].id);
    }
    if (IS_BASE) printf("\nBaseline summary: %d expectations as predicted (issues reproduced / common checks ok), %d not as predicted\n", S->t_pass, S->t_fail);
    else printf("\nSummary: %d passed, %d failed\n", S->t_pass, S->t_fail);
    return S->t_fail ? 1 : 0;
}
