/* ================================================================ T3-16..: OTA download and bootloader check (1.1.4)
 * Spec: docs/eCook3_1.1.4_ota_improvements_spec.md. The bootloader flow itself (two passes, power cuts,
 * damaged reads) is covered by qa/c_unit/test_iap_update.c; here: the application side and the result that is
 * reported on resp/<serial> after the update. */
static void ota_request(uint8_t *hex, uint32_t len, int cid) {
    char cmd[120];
    new_device(); on_and_connect(); sim_run_ms(8000);
    modem_serve_file("fw.hex", hex, len); free(hex);
    snprintf(cmd, sizeof cmd, "{\"ty\":\"fw\",\"cid\":%d,\"data\":\"https://ota.example/fw.hex\",\"xapi\":0}", cid);
    modem_inject_downlink(cmd);
    sim_run_ms(4000);
    sim_post(fw_press_onoff, 0);                                  /* the download starts once the stove is off */
}
static void ota_bad_record_app_kept(void) {
    uint32_t len; uint8_t *hex = make_hex(&len, 1);
    begin("T3-16", "fw: complete file with one corrupted record: bootloader erases nothing, old application runs, \"iap_fail\" reported");
    hex[len / 2] = (hex[len / 2] == '0') ? '1' : '0';             /* size and end-of-file record are right */
    ota_request(hex, len, 316);
    sim_run_until(iap_entered, 240000);
    CHECKF(S->iap_entries == 1 && !S->iap_file_complete, "bootloader started and refused the file", DETAIL("bootloader entries %d", S->iap_entries));
    CHECKF(sim_flash_word(0x18BFCu) == 0x50465745u && !S->bricked, "application area not erased", DETAIL("marker 0x%08X", sim_flash_word(0x18BFCu)));
    sim_run_ms(20000);
    on_and_connect(); sim_run_ms(30000);
    CHECKF(fwst_seen(316, "iap_fail", 0) && !fwst_seen(316, "updated", 1), "reported after the reboot: ok false, st iap_fail, same cid", fwst_last(316));
    CHECKF(S->hardfaults == 0, "stove keeps working on the old application", DETAIL("hardfaults %d", S->hardfaults));
}
static void ota_good_file_reported(void) {
    uint32_t len; uint8_t *hex = make_hex(&len, 1);
    begin("T3-17", "fw: good file: update runs and \"updated\" is reported on resp/<serial> after the reboot");
    ota_request(hex, len, 317);
    sim_run_until(iap_entered, 240000);
    CHECKF(S->iap_entries == 1 && S->iap_file_complete, "bootloader started with a file that checks", DETAIL("bootloader entries %d", S->iap_entries));
    sim_run_ms(20000);
    on_and_connect(); sim_run_ms(30000);
    CHECKF(fwst_seen(317, "updated", 1), "reported after the reboot: ok true, st updated, same cid", fwst_last(317));
    CHECKF(modem_file("eCook3_OTA_TEST1.hex") == NULL, "firmware file deleted from the modem afterwards", "");
}
static void ota_short_save_retried(void) {
    uint32_t len; uint8_t *hex = make_hex(&len, 1);
    begin("T3-19", "fw: modem saves only part of the download once: the download is repeated, then the update runs");
    ota_request(hex, len, 319);
    S->m_readfile_short_n = 1;                                    /* file size != HTTP length on the first try */
    sim_run_until(iap_entered, 300000);
    CHECKF(S->iap_entries == 1 && S->iap_file_complete, "second download complete, bootloader started with a correct file",
           DETAIL("bootloader entries %d, saves %u", S->iap_entries, (unsigned)S->m_readfile_cmds));
    CHECKF(S->m_readfile_cmds == 2, "exactly one repeat", DETAIL("saves %u", (unsigned)S->m_readfile_cmds));
}
static void ota_save_never_complete(void) {
    uint32_t len; uint8_t *hex = make_hex(&len, 1);
    begin("T3-20", "fw: every save is short: five tries, then dl_fail, no bootloader, no file left");
    ota_request(hex, len, 320);
    S->m_readfile_short_n = -1;
    sim_run_until(iap_entered, 400000);
    CHECKF(S->iap_entries == 0, "no bootloader", DETAIL("entries %d", S->iap_entries));
    CHECKF(S->m_readfile_cmds == 5, "five tries", DETAIL("saves %u", (unsigned)S->m_readfile_cmds));
    CHECKF(modem_file("eCook3_OTA_TEST1.hex") == NULL, "no partial file left on the modem", "");
    S->m_readfile_short_n = 0;
    on_and_connect(); sim_run_ms(30000);
    CHECKF(fwst_seen(320, "dl_fail", 0), "reported: ok false, st dl_fail", fwst_last(320));
}
static void ota_save_error(void) {
    uint32_t len; uint8_t *hex = make_hex(&len, 1);
    begin("T3-21", "fw: modem reports a save error once (+HTTPREADFILE: 702): repeated, then the update runs");
    ota_request(hex, len, 321);
    S->m_readfile_fail_n = 1;                                     /* nothing saved on the first try */
    sim_run_until(iap_entered, 300000);
    CHECKF(S->iap_entries == 1 && S->m_readfile_cmds == 2, "repeated once, update runs", DETAIL("entries %d, saves %u", S->iap_entries, (unsigned)S->m_readfile_cmds));
}
static void ota_save_no_urc(void) {
    uint32_t len; uint8_t *hex = make_hex(&len, 1);
    begin("T3-22", "fw: modem saves the file but never prints +HTTPREADFILE: the size check decides, update runs");
    ota_request(hex, len, 322);
    S->m_readfile_silent_n = -1;                                  /* 60 s wait, then AT+FSATTRI */
    sim_run_until(iap_entered, 400000);
    CHECKF(S->iap_entries == 1 && S->m_readfile_cmds == 1, "update runs after one download", DETAIL("entries %d, saves %u", S->iap_entries, (unsigned)S->m_readfile_cmds));
}
static void ota_download_time(void) {
    uint32_t len; uint8_t *hex = make_hex(&len, 1); uint32_t t0;
    begin("T3-23", "fw: download set-up does not sit out fixed waits");
    ota_request(hex, len, 323);
    sim_post(fw_debug, 1);
    t0 = S->now_ms;
    sim_run_until(iap_entered, 240000);
    CHECKF(S->iap_entries == 1, "update runs", DETAIL("entries %d", S->iap_entries));
    CHECKF(sim_log_has("download ok: 1 tries"), "one try, time logged", "");
    CHECKF(S->iap_entry_ms - t0 < 40000u, "stove off to bootloader in under 40 s (25 s modem restart + 5 s + download)", DETAIL("%u ms", (unsigned)(S->iap_entry_ms - t0)));
}
