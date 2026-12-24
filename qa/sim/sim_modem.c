/* eCook3 host simulation: SIMCom A7682E model (only the AT traffic the firmware uses). */
#define _GNU_SOURCE
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sim.h"

enum { D_NONE = 0, D_TOPIC, D_PAYLOAD, D_SUB };

void modem_reset_defaults(void) {
    memset(S->sms_used, 0, sizeof S->sms_used); S->m_sms_default_me = 1; S->m_sms_read_me = S->m_sms_store_me = 1;
    S->m_cmgl = S->m_cmgd = S->m_cmgs = S->m_cpms = 0;
    S->m_powered = 1; S->m_mqtt_started = 0; S->m_connected = 0; S->m_connect_ok = 1; S->m_connects = 0;
    S->m_pub_mode = PUB_ACK; S->ack_delay_ms = 300; S->fail_delay_ms = 60000; S->m_pub_err_code = 11;
    S->m_pub_mode_count = -1; S->m_pub_mode_after = PUB_ACK;
    S->m_clbs_ok = 1; S->m_epoch = 1796553000u;   /* 2026-12-06 */
    strcpy(S->m_iccid, "89457300000000012345"); S->m_iccid_ok = 1;
    S->m_csclk_cmds = 0; S->m_resets = 0; S->m_data_expect = 0; S->m_line_len = 0; S->m_swallow_crlf = 0;
    S->m_http_status = 200; S->m_at_count = 0; S->m_qos_last = -1; S->pub_ok_delay_ms = 0;
    S->wire_rd = S->wire_wr = 0;
    S->m_rx_left = 0; S->m_cftranrx_fail = 0; S->m_cftranrx_fail_n = 0; S->m_cftrantx_fail_n = 0; S->m_cftrantx_drop_n = 0; S->m_fsrename_unsupported = 0;
    S->m_readfile_fail_n = S->m_readfile_short_n = S->m_readfile_silent_n = 0; S->m_readfile_cmds = 0;
    S->m_cftranrx_cmds = S->m_cftrantx_cmds = 0;
    memset(S->urc, 0, sizeof(S->urc));
    for (int i = 0; i < SIM_MAX_FILES; i++) { free(S->files[i].data); memset(&S->files[i], 0, sizeof(sim_file_t)); }
}

void modem_urc(uint32_t delay_ms, const char *text) {
    for (int i = 0; i < SIM_MAX_URC; i++) if (!S->urc[i].used) {
        S->urc[i].used = 1; S->urc[i].due_ms = S->now_ms + delay_ms;
        snprintf(S->urc[i].text, sizeof(S->urc[i].text), "%s", text); return;
    }
}
void modem_tick(void) {
    for (int i = 0; i < SIM_MAX_URC; i++) if (S->urc[i].used && S->now_ms >= S->urc[i].due_ms) {
        S->urc[i].used = 0;
        if (S->m_powered) wire_puts(S->urc[i].text);
    }
}
void modem_mqtt_lost(int with_urc) {
    S->m_connected = 0;
    if (with_urc) modem_urc(0, "\r\n+CMQTTCONNLOST: 0,1\r\n");
}

void modem_inject_downlink(const char *json) {
    char b[1400];   /* room for oversize-command tests */
    snprintf(b, sizeof b, "\r\n+CMQTTRXSTART: 0,9,%u\r\n+CMQTTRXTOPIC: 0,9\r\ncmd/topic\r\n+CMQTTRXPAYLOAD: 0,%u\r\n%s\r\n+CMQTTRXEND: 0\r\n",
             (unsigned)strlen(json), (unsigned)strlen(json), json);
    modem_urc(0, b);
}

sim_file_t *modem_file(const char *name) {
    for (int i = 0; i < SIM_MAX_FILES; i++) if (S->files[i].used && !strcmp(S->files[i].name, name)) return &S->files[i];
    return NULL;
}
static sim_file_t *file_create(const char *name) {
    sim_file_t *f = modem_file(name);
    if (!f) for (int i = 0; i < SIM_MAX_FILES; i++) if (!S->files[i].used) { f = &S->files[i]; break; }
    if (!f) return NULL;
    free(f->data); memset(f, 0, sizeof *f); f->used = 1; snprintf(f->name, sizeof f->name, "%s", name);
    f->data = sim_harness_malloc(SIM_FILE_MAX);
    return f;
}
static void file_delete(const char *name) { sim_file_t *f = modem_file(name); if (f) { free(f->data); memset(f, 0, sizeof *f); } }
sim_file_t *modem_file_put(const char *name, const uint8_t *data, uint32_t len) {
    sim_file_t *f = file_create(name);
    if (f) { memcpy(f->data, data, len); f->len = len; }
    return f;
}
static int knob(int *n) { if (*n == 0) return 0; if (*n > 0) (*n)--; return 1; }   /* fault applies this time? */
void modem_serve_file(const char *name, const uint8_t *data, uint32_t len) {
    snprintf(S->served_name, sizeof S->served_name, "%s", name);
    free(S->served_data); S->served_data = sim_harness_malloc(len ? len : 1); memcpy(S->served_data, data, len); S->served_len = len;
}

static void ok(void) { wire_puts("\r\nOK\r\n"); }
static void err(void) { wire_puts("\r\nERROR\r\n"); }
static int starts(const char *l, const char *p) { return strncmp(l, p, strlen(p)) == 0; }

static void record_pub(int delivered, int mode) {
    if (S->npub < SIM_MAX_PUB) {
        sim_pub_t *p = &S->pubs[S->npub++];
        snprintf(p->topic, sizeof p->topic, "%s", S->m_topic);
        snprintf(p->payload, sizeof p->payload, "%s", S->m_data);
        p->t_ms = S->now_ms; p->delivered = delivered; p->mode = mode; p->qos = S->m_qos_last;
    }
}

static void data_done(void) {
    S->m_data[S->m_data_got] = 0;
    if (S->m_data_kind == D_TOPIC) snprintf(S->m_topic, sizeof S->m_topic, "%s", S->m_data);
    /* D_PAYLOAD stays in m_data until AT+CMQTTPUB */
    S->m_data_expect = 0; S->m_swallow_crlf = 2;
    ok();
}

void modem_sms_arrive(const char *pdu) {
    for (int i = 0; i < 16; i++) if (!S->sms_used[i]) {
        snprintf(S->sms_pdu[i], sizeof S->sms_pdu[i], "%s", pdu); S->sms_mem[i] = S->m_sms_store_me; S->sms_used[i] = 1; return;
    }
}
int modem_sms_count(int mem) { int n = 0; for (int i = 0; i < 16; i++) if (S->sms_used[i] && (mem < 0 || S->sms_mem[i] == mem)) n++; return n; }

static void handle_line(char *l) {
    char b[512];
    S->m_at_count++;
    for (int k = 0; k < 6; k++) if (S->ki_pat[k][0] && starts(l, S->ki_pat[k])) S->ki_cnt[k]++;
    if (!S->m_powered) return;
    /* SMS store: AT+CPMS selects memories (AUTO_SAVE), CMGL lists the first PDU, CMGD deletes, CMGS counts replies */
    if (starts(l, "AT+CPMS=")) { S->m_cpms++; S->m_sms_read_me = strstr(l + 8, "\"ME\"") == l + 8;
        const char *third = strrchr(l, ','); S->m_sms_store_me = third && strstr(third, "\"ME\"") != NULL; ok(); return; }
    if (starts(l, "AT+CMGL=")) {
        S->m_cmgl++;
        for (int i = 0; i < 16; i++) if (S->sms_used[i] && S->sms_mem[i] == S->m_sms_read_me) {
            snprintf(b, sizeof b, "\r\n+CMGL: %d,0,,%u\r\n%s\r\n", i, (unsigned)strlen(S->sms_pdu[i]) / 2, S->sms_pdu[i]); wire_puts(b); break;
        }
        ok(); return;
    }
    if (starts(l, "AT+CMGD=")) { int i = atoi(l + 8); S->m_cmgd++;
        if (i >= 0 && i < 16 && S->sms_used[i] && S->sms_mem[i] == S->m_sms_read_me) { S->sms_used[i] = 0; ok(); } else err(); return; }
    if (starts(l, "AT+CMGS") || starts(l, "AT+CMSS")) { S->m_cmgs++; err(); return; }
    if (!strcmp(l, "AT") || !strcmp(l, "ATE0") || !strcmp(l, "ATE1")) { ok(); return; }
    if (starts(l, "AT+CPIN?")) { if (S->m_net_fault == NF_NO_SIM) { wire_puts("\r\n+CME ERROR: SIM not inserted\r\n"); return; } wire_puts("\r\n+CPIN: READY\r\n"); ok(); return; }
    if (starts(l, "AT+CICCID")) { if (S->m_iccid_ok) { snprintf(b, sizeof b, "\r\n+ICCID: %s\r\n", S->m_iccid); wire_puts(b); ok(); } else err(); return; }
    if (starts(l, "AT+CGSN")) { wire_puts("\r\n861234567890123\r\n"); ok(); return; }
    if (starts(l, "AT+CRSM=176")) { wire_puts("\r\n+CRSM: 144,0,\"FFFFFFFFFFFFFFFFFFFFFFFF\"\r\n"); ok(); return; }
    if (starts(l, "AT+CSQ")) { wire_puts(S->m_net_fault == NF_NO_SIGNAL ? "\r\n+CSQ: 99,99\r\n" : "\r\n+CSQ: 20,99\r\n"); ok(); return; }
    if (starts(l, "AT+CGATT?")) { wire_puts(S->m_net_fault >= NF_NOT_REGISTERED && S->m_net_fault <= NF_NO_SIGNAL ? "\r\n+CGATT: 0\r\n" : "\r\n+CGATT: 1\r\n"); ok(); return; }
    if (starts(l, "AT+CREG?") || starts(l, "AT+CGREG?") || starts(l, "AT+CEREG?")) {
        const char *st = (S->m_net_fault == NF_NOT_REGISTERED || S->m_net_fault == NF_NO_SIGNAL) ? "2" : S->m_net_fault == NF_REG_DENIED ? "3" : "1";
        snprintf(b, sizeof b, "\r\n+%s: 0,%s\r\n", starts(l, "AT+CREG") ? "CREG" : starts(l, "AT+CGREG") ? "CGREG" : "CEREG", st); wire_puts(b); ok(); return;
    }
    if (starts(l, "AT+CGATT=1")) { if (S->m_net_fault >= NF_NOT_REGISTERED && S->m_net_fault <= NF_NO_SIGNAL) err(); else ok(); return; }
    if (starts(l, "AT+CGDCONT=1,")) { S->m_cgdcont_cmds++; const char *q = strrchr(l, ','); if (q) { snprintf(S->m_apn, sizeof S->m_apn, "%s", q + 1); char *e = S->m_apn; if (*e == '"') memmove(e, e + 1, strlen(e)); e = strchr(S->m_apn, '"'); if (e) *e = 0; } ok(); return; }
    if (starts(l, "AT+NETOPEN") && !starts(l, "AT+NETOPEN?")) { S->m_netopen_cmds++; if (S->m_net_fault != NF_NONE) { err(); } else { ok(); modem_urc(300, "\r\n+NETOPEN: 0\r\n"); } return; }
    if (starts(l, "AT+CFUN=1")) { S->m_cfun_cycles++; ok(); return; }
    if (starts(l, "AT+CPSI?")) { wire_puts("\r\n+CPSI: LTE,Online,404-45,0x1,1,EUTRAN-BAND3,1300,3,3,-90,-900,-600,15\r\n"); ok(); return; }
    if (starts(l, "AT+CGACT?")) { wire_puts("\r\n+CGACT: 1,1\r\n"); ok(); return; }
    if (starts(l, "AT+NETOPEN?")) { wire_puts(S->m_net_fault != NF_NONE ? "\r\n+NETOPEN: 0\r\n" : "\r\n+NETOPEN: 1\r\n"); ok(); return; }
    if (starts(l, "AT+CLBS=4")) {
        if (S->m_clbs_ok && S->m_net_fault == NF_NONE) {
            time_t t = (time_t)(S->m_epoch + S->now_ms / 1000); struct tm tm_; gmtime_r(&t, &tm_);
            snprintf(b, sizeof b, "\r\n+CLBS: 0,12.971600,77.594600,550,%04d/%02d/%02d,%02d:%02d:%02d\r\n",
                     tm_.tm_year + 1900, tm_.tm_mon + 1, tm_.tm_mday, tm_.tm_hour, tm_.tm_min, tm_.tm_sec);
            wire_puts(b); ok();
        } else { wire_puts("\r\n+CLBS: 1\r\n"); ok(); }
        return;
    }
    if (starts(l, "AT+CSCLK=2")) { S->m_csclk_cmds++; ok(); return; }
    if (starts(l, "AT+CRESET")) { S->m_resets++; S->m_connected = 0; S->m_mqtt_started = 0; ok(); return; }
    if (starts(l, "AT+CFUN=0")) { S->m_connected = 0; S->m_mqtt_started = 0; ok(); return; }

    /* ---- MQTT ---- */
    if (starts(l, "AT+CMQTTSTART")) { S->m_mqtt_started = 1; ok(); wire_puts("\r\n+CMQTTSTART: 0\r\n"); return; }
    if (starts(l, "AT+CMQTTSTOP")) { S->m_mqtt_started = 0; S->m_connected = 0; ok(); return; }
    if (starts(l, "AT+CMQTTDISC")) { S->m_connected = 0; ok(); return; }
    if (starts(l, "AT+CMQTTCONNECT?")) {
        if (S->m_connected) wire_puts("\r\n+CMQTTCONNECT: 0,\"tcp://a3b6socfqdtpq4-ats.iot.ap-southeast-1.amazonaws.com:8883\",600,0\r\n");
        else wire_puts("\r\n+CMQTTCONNECT: 0\r\n");
        ok(); return;
    }
    if (starts(l, "AT+CMQTTACCQ=")) { snprintf(S->m_accq_cmd, sizeof S->m_accq_cmd, "%s", l); ok(); return; }
    if (starts(l, "AT+CMQTTCONNECT=")) {
        snprintf(S->m_connect_cmd, sizeof S->m_connect_cmd, "%s", l);
        if (S->m_net_fault != NF_NONE) { ok(); S->m_connects++; modem_urc(2000, "\r\n+CMQTTCONNECT: 0,6\r\n"); return; }
        ok(); S->m_connects++;
        if (S->m_connect_ok) { S->m_connected = 1; modem_urc(500, "\r\n+CMQTTCONNECT: 0,0\r\n"); }
        else modem_urc(500, "\r\n+CMQTTCONNECT: 0,3\r\n");
        return;
    }
    if (starts(l, "AT+CMQTTTOPIC=0,") || starts(l, "AT+CMQTTPAYLOAD=0,") || starts(l, "AT+CMQTTSUBTOPIC=0,") || starts(l, "AT+CMQTTSUB=0,")) {
        if (!S->m_connected) { if (starts(l, "AT+CMQTTTOPIC=0,")) S->m_topic_err++; err(); return; }
        S->m_data_kind = starts(l, "AT+CMQTTTOPIC") ? D_TOPIC : starts(l, "AT+CMQTTPAYLOAD") ? D_PAYLOAD : D_SUB;
        S->m_data_expect = atoi(strchr(l, ',') + 1); S->m_data_got = 0;
        if (S->m_data_expect <= 0 || S->m_data_expect >= (int)sizeof(S->m_data)) { S->m_data_expect = 0; err(); return; }
        wire_puts("\r\n>");
        return;
    }
    if (starts(l, "AT+CMQTTPUB=0,")) {
        int mode = S->m_pub_mode;
        S->m_qos_last = atoi(l + strlen("AT+CMQTTPUB=0,"));
        if (!S->m_connected) { err(); return; }
        if (S->pub_ok_delay_ms) modem_urc(S->pub_ok_delay_ms, "\r\nOK\r\n"); else ok();
        if (S->m_pub_mode_count > 0 && --S->m_pub_mode_count == 0) { S->m_pub_mode = S->m_pub_mode_after; S->m_pub_mode_count = -1; }
        if (S->m_qos_last == 0) { record_pub(mode == PUB_ACK || mode == PUB_LOST_ACK, mode); if (mode != PUB_SILENT_DROP && mode != PUB_LOST_ACK) modem_urc(50, "\r\n+CMQTTPUB: 0,0\r\n"); return; }
        switch (mode) {
            case PUB_ACK:         record_pub(1, mode); modem_urc(S->ack_delay_ms, "\r\n+CMQTTPUB: 0,0\r\n"); break;
            case PUB_LOST_ACK:    record_pub(1, mode); break;
            case PUB_FAIL_URC:    record_pub(0, mode); snprintf(b, sizeof b, "\r\n+CMQTTPUB: 0,%d\r\n", S->m_pub_err_code); modem_urc(S->fail_delay_ms, b); break;
            default:              record_pub(0, mode); break;
        }
        return;
    }

    /* ---- file system / HTTP (firmware download) ---- */
    if (starts(l, "AT+FSLS")) {
        wire_puts("\r\n+FSLS: FILES:\r\n");
        for (int i = 0; i < SIM_MAX_FILES; i++) if (S->files[i].used) { wire_puts(S->files[i].name); wire_puts("\r\n"); }
        ok(); return;
    }
    if (starts(l, "AT+FSDEL=")) { char *n = l + 9; if (*n == '"') { n++; char *q = strchr(n, '"'); if (q) *q = 0; } file_delete(n); ok(); return; }
    if (starts(l, "AT+FSRENAME=")) {
        char a[64]; snprintf(a, sizeof a, "%s", l + 12); char *c = strchr(a, ',');
        sim_file_t *f = c ? (*c = 0, modem_file(a)) : NULL;
        if (S->m_fsrename_unsupported || !f || modem_file(c + 1)) { err(); return; }
        snprintf(f->name, sizeof f->name, "%s", c + 1); ok(); return;
    }
    if (starts(l, "AT+CFTRANRX=\"")) {
        char n[64]; unsigned len = 0; char *q;
        S->m_cftranrx_cmds++; S->m_cftranrx_ms = S->now_ms;
        snprintf(n, sizeof n, "%s", l + 13); q = strchr(n, '"'); if (q) *q = 0;
        q = strchr(l + 13, '"'); if (q) sscanf(q + 1, ",%u", &len);
        if (S->m_cftranrx_fail == 1 && knob(&S->m_cftranrx_fail_n)) { err(); return; }
        sim_file_t *f = file_create(strncmp(n, "C:/", 3) == 0 ? n + 3 : n);
        if (!f || len == 0 || len > SIM_FILE_MAX) { err(); return; }
        S->m_rx_file = (int)(f - S->files); S->m_rx_left = len; S->m_rx_skip_lf = 1;
        wire_puts("\r\n>"); return;
    }
    if (starts(l, "AT+FSATTRI=")) {
        sim_file_t *f = modem_file(l + 11);
        if (f) { snprintf(b, sizeof b, "\r\n+FSATTRI: %u, -, 2026/12/06 10:00:00\r\n", (unsigned)f->len); wire_puts(b); ok(); } else err();
        return;
    }
    if (starts(l, "AT+HTTPPARA=\"URL\",\"")) { snprintf(S->m_http_url, sizeof S->m_http_url, "%s", l + 19); char *q = strrchr(S->m_http_url, '"'); if (q) *q = 0; ok(); return; }
    if (starts(l, "AT+HTTPACTION=0")) { ok(); snprintf(b, sizeof b, "\r\n+HTTPACTION: 0,%d,%u\r\n", S->m_http_status, (unsigned)S->served_len); modem_urc(1500, b); return; }
    if (starts(l, "AT+HTTPREADFILE=\"")) {
        char n[48]; snprintf(n, sizeof n, "%s", l + 17); char *q = strchr(n, '"'); if (q) *q = 0;
        S->m_readfile_cmds++;
        if (knob(&S->m_readfile_fail_n)) { ok(); modem_urc(500, "\r\n+HTTPREADFILE: 702\r\n"); return; }
        int shortn = knob(&S->m_readfile_short_n), silent = knob(&S->m_readfile_silent_n);
        if (S->m_http_status == 200 && S->served_data) {
            sim_file_t *f = file_create(n);
            if (f) { f->len = shortn ? S->served_len * 6 / 10 : S->served_len; memcpy(f->data, S->served_data, f->len); }
        }
        ok(); if (!silent) modem_urc(500, "\r\n+HTTPREADFILE: 0\r\n");
        return;
    }
    if (starts(l, "AT+CFTRANTX=\"")) {
        char n[64]; unsigned off = 0, len = 0; char *q;
        snprintf(n, sizeof n, "%s", l + 13); q = strchr(n, '"'); if (q) *q = 0;
        unsigned mode = 0; q = strchr(l + 13, '"'); if (q) sscanf(q + 1, ",%u,%u,%u", &off, &len, &mode);
        sim_file_t *f = modem_file(strncmp(n, "C:/", 3) == 0 ? n + 3 : n);
        S->m_cftrantx_cmds++;
        if (!f || off > f->len || knob(&S->m_cftrantx_fail_n)) { err(); return; }
        if (off + len > f->len) len = f->len - off;
        if (mode == 1) {   /* 4-parameter form: ">" and the raw bytes, then OK; no "+CFTRANTX:" lines (A7682E, bench 2026-12-22) */
            wire_puts("\r\n>");
            for (unsigned i = 0; i < len; i++) { S->wire[S->wire_wr] = f->data[off + i]; S->wire_wr = (S->wire_wr + 1) % SIM_WIRE_SIZE; }
            ok(); return;
        }
        snprintf(b, sizeof b, "\r\n+CFTRANTX: DATA,%u\r\n", len); wire_puts(b);
        unsigned drop = (len > 0 && knob(&S->m_cftrantx_drop_n)) ? len / 2 : 0xFFFFFFFFu;   /* the modem sent it, the MCU never saw it */
        for (unsigned i = 0; i < len; i++) { if (i == drop) continue; S->wire[S->wire_wr] = f->data[off + i]; S->wire_wr = (S->wire_wr + 1) % SIM_WIRE_SIZE; }
        wire_puts("\r\n+CFTRANTX: 0\r\n"); ok(); return;
    }
    ok();   /* every other command: accepted */
}

void modem_rx_byte(uint8_t c) {
    if (S->m_rx_left > 0) {                     /* AT+CFTRANRX body */
        sim_file_t *f = &S->files[S->m_rx_file];
        if (S->m_rx_skip_lf) { S->m_rx_skip_lf = 0; if (c == '\n') return; }
        if (f->used && f->len < SIM_FILE_MAX) f->data[f->len++] = c;
        if (--S->m_rx_left == 0) {
            if (S->m_cftranrx_fail >= 2 && knob(&S->m_cftranrx_fail_n)) {
                if (S->m_cftranrx_fail == 2) f->data[f->len / 2] ^= 0x01; else f->len /= 2;
            }
            S->m_swallow_crlf = 0; ok();
        }
        return;
    }
    if (S->m_data_expect > 0) {                 /* raw data after a '>' prompt */
        if (S->m_data_got == 0 && c == '\n') return;   /* LF that ended the command line */
        S->m_data[S->m_data_got++] = (char)c;
        if (S->m_data_got >= S->m_data_expect) data_done();
        return;
    }
    if (S->m_swallow_crlf > 0 && (c == '\r' || c == '\n')) { S->m_swallow_crlf--; return; }
    S->m_swallow_crlf = 0;
    if (c == '\r' || c == '\n') {
        if (S->m_line_len > 0) { S->m_line[S->m_line_len] = 0; S->m_line_len = 0; handle_line(S->m_line); }
        return;
    }
    if (S->m_line_len < (int)sizeof(S->m_line) - 1) S->m_line[S->m_line_len++] = (char)c;
}

int sim_count_pubs(const char *needle, int delivered_only) {
    int n = 0;
    for (uint32_t i = 0; i < S->npub; i++)
        if ((!delivered_only || S->pubs[i].delivered) && (strstr(S->pubs[i].payload, needle) || strstr(S->pubs[i].topic, needle))) n++;
    return n;
}
const sim_pub_t *sim_last_pub(const char *needle) {
    for (int i = (int)S->npub - 1; i >= 0; i--) if (strstr(S->pubs[i].payload, needle) || strstr(S->pubs[i].topic, needle)) return &S->pubs[i];
    return NULL;
}
