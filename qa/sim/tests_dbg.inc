/* 1.1.4 debug mode (dbg -1 / dbg -0, categorised lines, drop report) and "mid" on meta and error
 * payloads. Included from tests.c for the 1.1.4 build only. */

void dlog_gsm(const char *text, uint8_t dir);

/* Every debug line: "[<ms>][<CAT>]" optional "[E]"/"[W]", a space, text; at most 120 characters
 * before "\r\n". A debug tag that does not start a line means two outputs were mixed. */
static int dbg_check_lines(int *n_lines, char *bad, size_t badn) {
    static const char *const cats[] = {"SYS", "FSM", "COOK", "MQTT", "NET", "GSM", "CMD", "OTA", "PWR", "DBG"};
    const char *p = S->log;
    int lines = 0, tags = 0;
    bad[0] = 0;
    for (const char *q = S->log; (q = strstr(q, "][")) != NULL; q += 2) {
        for (unsigned c = 0; c < sizeof cats / sizeof cats[0]; c++) {
            size_t l = strlen(cats[c]);
            if (!strncmp(q + 2, cats[c], l) && q[2 + l] == ']') { tags++; break; }
        }
    }
    while (*p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (p[0] == '[' && p[1] >= '0' && p[1] <= '9') {
            const char *x = p + 1;
            int ok = 1;
            while (*x >= '0' && *x <= '9') x++;
            if (x[0] != ']' || x[1] != '[') ok = 0;
            if (ok) {
                unsigned c; x += 2;
                for (c = 0; c < sizeof cats / sizeof cats[0]; c++) {
                    size_t l = strlen(cats[c]);
                    if (!strncmp(x, cats[c], l) && x[l] == ']') { x += l + 1; break; }
                }
                if (c == sizeof cats / sizeof cats[0]) ok = 0;
            }
            if (ok && x[0] == '[' && (x[1] == 'E' || x[1] == 'W') && x[2] == ']') x += 3;
            if (ok && x[0] != ' ') ok = 0;
            if (ok && (len < 2 || p[len - 1] != '\r' || len - 1 > 120)) ok = 0;   /* "\r\n" ending, length */
            if (!ok && !bad[0]) snprintf(bad, badn, "%.*s", (int)(len < 100 ? len : 100), p);
            lines++;
        }
        if (!e) break;
        p = e + 1;
    }
    *n_lines = lines;
    if (!bad[0] && tags != lines) snprintf(bad, badn, "%d debug tags but %d debug lines (output mixed)", tags, lines);
    return bad[0] == 0;
}

static void t_dbg_banner_format(void) {
    char bad[160]; int n;
    begin("DBG-01", "Debug on: banner, categorised lines for cook / MQTT / GSM, every line well formed");
    new_device(); on_and_connect(); sim_run_ms(5000);
    sim_log_clear();
    sim_post(fw_debug, 1);
    CHECKF(sim_log_has("][SYS] debug on, fw ") && sim_log_has("][SYS] params ka="), "banner printed", "");
    sim_post(fw_set_power, 5); sim_run_ms(20000);
    add_sessions(1);
    sim_post(fw_set_power, 0);                                          /* 1.1.4: closes the session (Idle); 2 stored -> upload while on */
    sim_run_ms(60000);
    sim_post(fw_press_onoff, 0); sim_run_ms(5000);                      /* 1.1.4: the link is torn down at OFF */
    CHECKF(sim_log_has("][COOK] stored #"), "cook block stored", "");
    CHECKF(sim_log_has("][MQTT] pub cook len=") && sim_log_has(" mid="), "publish line with mid", "");
    CHECKF(sim_log_has("][MQTT] puback cook ok"), "PUBACK line", "");
    CHECKF(sim_log_has("][COOK] deleted #"), "blocks deleted after PUBACK", "");
    CHECKF(sim_log_has("][GSM] > AT+CMQTTPUB=0,1,60"), "AT command printed", "");
    CHECKF(sim_log_has("][MQTT] conn "), "connection state changes printed", "");
    if (getenv("SIM_DUMP")) printf("%s\n", S->log);
    { int ok = dbg_check_lines(&n, bad, sizeof bad);
      CHECKF(ok, "every debug line well formed", DETAIL("%d lines%s%s", n, bad[0] ? ", bad: " : "", bad)); }
    CHECKF(fw_session_count() == 0, "upload still completes", DETAIL("stored %d", fw_session_count()));
    sim_post(fw_debug, 0);
    sim_log_clear(); sim_run_ms(5000);
    CHECKF(!sim_log_has("]["), "dbg -0: no more debug lines", "");
}

static void t_dbg_drop(void) {
    char bad[160]; int n;
    begin("DBG-02", "Debug port cannot keep up: whole lines dropped, '[DBG] n bytes dropped', nothing garbled");
    new_device(); on_and_connect(); sim_run_ms(5000);
    sim_post(fw_debug, 1);
    add_sessions(4);
    sim_log_clear();
    S->usart1_stall = 1;                                                /* ring fills, nothing goes out */
    keep_cooking();                                                     /* 1.1.4: upload runs while on */
    sim_run_ms(3000);
    S->usart1_stall = 0;
    sim_run_ms(60000);
    CHECKF(sim_log_has("][DBG] ") && sim_log_has(" bytes dropped"), "drop reported", "");
    { int ok = dbg_check_lines(&n, bad, sizeof bad);
      CHECKF(ok, "no half-written or mixed line", DETAIL("%d lines%s%s", n, bad[0] ? ", bad: " : "", bad)); }
    CHECKF(fw_session_count() == 0 && count_cook() == 2, "upload unaffected", DETAIL("stored %d, delivered %d", fw_session_count(), count_cook()));
}

static void post_secret_lines(int u) {
    (void)u;
    dlog_gsm("AT+HTTPPARA=\"USERDATA\",\"X-API-Key: skdjf384urj934ur39hr\"", 0);
    dlog_gsm("AT+HTTPPARA=\"URL\",\"https://ota.example.com/fw/eCook3.hex?sig=abc123\"", 0);
    dlog_gsm("OK\r\n\r\n+CMQTTPUB: 0,0\r\n", 1);
}
static void t_dbg_secrets(void) {
    begin("DBG-03", "Debug lines never show the X-API-Key value or a URL query string; replies split per line");
    new_device(); sim_run_ms(1000);
    sim_post(fw_debug, 1); sim_log_clear();
    sim_post(post_secret_lines, 0);
    CHECKF(sim_log_has("X-API-Key: <hidden>") && !sim_log_has("skdjf384"), "API key hidden", "");
    CHECKF(sim_log_has("eCook3.hex?<cut>") && !sim_log_has("sig=abc123"), "query string cut", "");
    CHECKF(sim_log_has("][GSM] < OK\r\n") && sim_log_has("][GSM] < +CMQTTPUB: 0,0\r\n"), "one line per reply line", "");
}

static void t_dbg_off_quiet(void) {
    begin("DBG-04", "Debug off: no debug lines during connect and upload");
    new_device(); on_and_connect(); sim_run_ms(5000);
    add_sessions(2); keep_cooking(); sim_run_ms(60000);
    CHECKF(count_cook() == 1 && !sim_log_has("][MQTT]") && !sim_log_has("][GSM]") && !sim_log_has("][COOK]"),
           "nothing printed by the logger", DETAIL("delivered %d", count_cook()));
}

/* ---------------------------------------------------------------- mid on meta and error payloads */

static uint64_t meta_ref(uint32_t sn, uint64_t fold, uint32_t ts, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    uint64_t h = 0xCBF29CE484222325ULL;
    h = fnv(h, sn, 4); h = fnv(h, fold, 8); h = fnv(h, 'M', 1); h = fnv(h, ts, 4);
    h = fnv(h, a, 4); h = fnv(h, b, 2); h = fnv(h, c, 2); h = fnv(h, d, 4);
    return h;
}
/* Recompute a meta payload's mid from its own fields. */
static int meta_mid_matches(const char *pl, uint64_t fold) {
    unsigned sn, a, b, c, d; unsigned long ts; char mid[24];
    const char *m = strstr(pl, "\"mid\":\""), *s = strstr(pl, "\"sn\":\""), *t = strstr(pl, "\"ts\":");
    const char *stl = strstr(pl, "\"STL\":\""), *sv = strstr(pl, "\"stvcnt\":\"");
    if (!m || !s || !t || !stl || !sv) return 0;
    if (sscanf(s, "\"sn\":\"%u\"", &sn) != 1 || sscanf(t, "\"ts\":%lu", &ts) != 1 ||
        sscanf(stl, "\"STL\":\"%uX%uX%u\"", &a, &b, &c) != 3 || sscanf(sv, "\"stvcnt\":\"%u\"", &d) != 1 ||
        sscanf(m, "\"mid\":\"%23[0-9]\"", mid) != 1) return 0;
    return strtoull(mid, NULL, 10) == meta_ref(sn, fold, (uint32_t)ts, a, b, c, d);
}
static int err_mid_matches(const char *pl, uint64_t fold) {
    unsigned sn; char mid[24]; uint64_t h = 0xCBF29CE484222325ULL; int n = 0;
    const char *s = strstr(pl, "\"sn\":\""), *m = strstr(pl, "\"mid\":\""), *p;
    long ts[16]; int er[16];
    if (!s || !m || sscanf(s, "\"sn\":\"%u\"", &sn) != 1 || sscanf(m, "\"mid\":\"%23[0-9]\"", mid) != 1) return 0;
    for (p = pl; (p = strstr(p, "{\"ts\":\"")) != NULL && n < 16; p++) {
        if (sscanf(p, "{\"ts\":\"%ld\",\"err\":\"%d\"}", &ts[n], &er[n]) != 2) return 0;
        n++;
    }
    h = fnv(h, sn, 4); h = fnv(h, fold, 8); h = fnv(h, 'E', 1); h = fnv(h, (uint64_t)n, 1);
    for (int i = 0; i < n; i++) { h = fnv(h, (uint32_t)ts[i], 4); h = fnv(h, (uint8_t)er[i], 1); }
    return n > 0 && strtoull(mid, NULL, 10) == h;
}
static int count_entries(const char *pl) { int n = 0; for (const char *p = pl; (p = strstr(p, "{\"ts\":")) != NULL; p++) n++; return n; }

static void t_mid_meta(void) {
    begin("MID-01", "mid in the meta payload equals the reference FNV-1a 64 calculation");
    new_device(); on_and_connect(); sim_run_ms(30000);
    const sim_pub_t *p = sim_last_pub("\"stat\":");
    int ok = p && (meta_mid_matches(p->payload, 0) || meta_mid_matches(p->payload, iccid_fold(S->m_iccid)));
    CHECKF(ok, "mid matches reference (serial, ICCID fold, 'M', ts, STL, stvcnt)", p ? p->payload : "no meta");
}

static void t_mid_meta_resend(void) {
    char m0[32], mi[32]; int same = 1, sends = 0; const sim_pub_t *first = NULL;
    begin("MID-02", "Meta resent after a lost PUBACK keeps ts, counters and mid; next report gets a new mid");
    new_device(); S->m_pub_mode = PUB_LOST_ACK;
    on_and_connect();
    sim_post(fw_set_power, 5);
    sim_run_ms(15 * 60000);
    S->m_pub_mode = PUB_ACK; sim_run_ms(11 * 60000);
    for (unsigned i = 0; i < S->npub; i++) {
        if (!strstr(S->pubs[i].payload, "\"stat\":")) continue;
        sends++;
        if (!first) { first = &S->pubs[i]; mid_of(first, m0, sizeof m0); continue; }
        mid_of(&S->pubs[i], mi, sizeof mi);
        const char *a = strstr(first->payload, "\"ts\":"), *b = strstr(S->pubs[i].payload, "\"ts\":");
        const char *sa = strstr(first->payload, "\"STL\":"), *sb = strstr(S->pubs[i].payload, "\"STL\":");
        if (strcmp(m0, mi) || !a || !b || strncmp(a, b, 16) || !sa || !sb || strncmp(sa, sb, 16)) same = 0;
    }
    CHECKF(sends >= 3, "meta resent while unacknowledged, then acked", DETAIL("%d meta publishes", sends));
    CHECKF(same, "every resend has the first attempt's ts, STL and mid", DETAIL("mid %s", m0));
    CHECKF(first && (meta_mid_matches(first->payload, 0) || meta_mid_matches(first->payload, iccid_fold(S->m_iccid))),
           "mid matches reference", first ? first->payload : "none");
    sim_post(fw_force_meta, 0); sim_run_ms(30000);
    const sim_pub_t *next = sim_last_pub("\"stat\":"); mid_of(next, mi, sizeof mi);
    CHECKF(next && next != first && strcmp(mi, m0) != 0, "next report (mr) has a new mid", DETAIL("%s vs %s", mi, m0));
}

static void t_mid_err(void) {
    char m0[32], mi[32]; int same = 1, sends = 0, n3 = 1; const sim_pub_t *first = NULL, *last = NULL;
    begin("MID-03", "Error payload: mid matches reference; resends carry the same entries and mid");
    new_device(); on_and_connect(); sim_run_ms(30000);
    S->m_pub_mode = PUB_LOST_ACK;
    sim_post(fw_set_power, 5);
    sim_post(fw_add_errors, 3);
    sim_run_ms(150000);
    sim_post(fw_add_errors, 2);                                         /* queued during the retries */
    sim_run_ms(11 * 60000);
    S->m_pub_mode = PUB_ACK; sim_run_ms(11 * 60000);
    for (unsigned i = 0; i < S->npub; i++) {
        if (!strstr(S->pubs[i].payload, "\"errC\":")) continue;
        sends++; last = &S->pubs[i];
        if (count_entries(S->pubs[i].payload) != 3) n3 = 0;
        if (!first) { first = &S->pubs[i]; mid_of(first, m0, sizeof m0); continue; }
        mid_of(&S->pubs[i], mi, sizeof mi);
        if (strcmp(m0, mi)) same = 0;
    }
    CHECKF(sends >= 3, "error payload resent, then acked", DETAIL("%d error publishes", sends));
    CHECKF(n3 && same, "every resend carries the same 3 entries and mid", DETAIL("mid %s", m0));
    CHECKF(first && (err_mid_matches(first->payload, 0) || err_mid_matches(first->payload, iccid_fold(S->m_iccid))),
           "mid matches reference (serial, ICCID fold, 'E', n, ts/err per entry)", first ? first->payload : "none");
    CHECKF(fw_nerr() == 2, "the 2 newer errors stay queued for the next payload", DETAIL("queued %u", fw_nerr()));
    (void)last;
}
