/* Thin wrappers around firmware internals for the tests. Compiled with the firmware headers. */
#include "ht32.h"
#include "FSM.h"
#include "EEPROM.h"
#include "Payload.h"
#include "Utils.h"
#include "RTC.h"
#include "sim.h"
extern volatile unsigned long device_time, epoch_time;
void fw_press_onoff(int unused) { (void)unused; handleEvent(EVENT_ONOFF_KEY); }
void fw_set_power(int level) { handleEvent((Event)(EVENT_KEY_PRESS_0 + level)); }
int  fw_session_count(void) { return (int)Emulated_EEPROM_Read_Cooking_Session_Num(); }
int  fw_state(void) { return (int)currentState; }
int  fw_conn_state(void) { return (int)currentConnState; }
const char *fw_meta_loc(void) { return globalPayload.devID.loc ? globalPayload.devID.loc : ""; }
uint32_t fw_device_time(void) { return (uint32_t)device_time; }
void fw_set_epoch(uint32_t e) { epoch_time = e; }
int  fw_plate_power(int r) { return (int)(r ? right.power : left.power); }
#include "eCooker.h"
#include "USART1.h"
extern u8 I2C_Tx_Data[8]; extern u8 I2C1_Tx_Data[8];
void fw_key(int event) { deviceInteraction(); handleEvent((Event)event); }   /* same path as a touch key (GPTM0.c) */
int  fw_i2c_tx(int bus, int idx) { return bus ? I2C1_Tx_Data[idx] : I2C_Tx_Data[idx]; }
int  fw_session_active(int r) { return (int)(r ? rightPanSession.active : leftPanSession.active); }
int  fw_plates(void) { return (int)eCooker.numberOfPlates; }
int  fw_selected_pan(void) { return (int)selectedPan; }
int  fw_boost(int r) { return (int)(r ? right.boost : left.boost); }
extern _USART1_STRUCT rxd_scomm1;
void fw_cli(const char *line) {
    for (const char *p = line; ; p++) {
        char c = *p ? *p : '\r';
        rxd_scomm1.buffer[rxd_scomm1.write_pt] = (u8)c;
        rxd_scomm1.write_pt = (rxd_scomm1.write_pt + 1) % USART1_BUF_SIZE; rxd_scomm1.cnt++;
        if (!*p) break;
    }
}
void fw_add_sessions(int n) {
    for (int i = 0; i < n; i++) {
        int32_t c = Emulated_EEPROM_Read_Cooking_Session_Num();
        if (c >= (int32_t)COOK_SESSION_MAX_COUNT || Emulated_EEPROM_Cook_Store_Full()) break;
        long on = 1796500000L + c * 600L + S->salt;
        Emulated_EEPROM_Write_Cook_Session((uint32_t)c, (c & 1) ? 'R' : 'L', on, on + 300 + (c % 7) * 10, (uint16_t)(1 + (c % 9)), 4.0f, 230.0f);
    }
}
extern uint32_t nerr;
void addErrC(long ts, uint8_t err);
void fw_add_errors(int n) { for (int i = 0; i < n; i++) addErrC((long)epoch_time + i, (uint8_t)(i % 8)); }
void fw_set_strategy(int s) { g_params.conn_strategy = (ConnStrategy)s; }
void fw_set_payload_mode(int m) { g_params.payload_mode = (PayloadMode)m; }
uint32_t fw_nerr(void) { return nerr; }
uint32_t fw_param_word(int index) { return ((uint32_t *)&g_params)[index]; }
#ifndef VARIANT_BASELINE
#include "cli.h"
#include "Payload.h"
void fw_debug(int on) { debugModeSet(on ? TRUE : FALSE); }
#endif
#ifndef VARIANT_BASELINE
/* OTA backup tests */
void fw_add_mono(int s) { extern volatile unsigned long mono_time; mono_time += (unsigned long)s; }   /* 1.1.4 once: skip time */
void fw_set_fold(int lo) { g_params.iccid_fold_lo = (uint32_t)lo; g_params.iccid_fold_hi = 0; }
/* D-16 wear tests: session writes straight to the store API. onT keeps rising across resets (t_scratch[7]). */
static long wr_next_on(void) { if (S->t_scratch[7] < 1797000000u) S->t_scratch[7] = 1797000000u; S->t_scratch[7] += 600u; return (long)S->t_scratch[7]; }
void fw_wr_cycle(int n) {        /* n sessions, each uploaded (deleted) at once */
    for (int i = 0; i < n; i++) {
        long on = wr_next_on();
        Emulated_EEPROM_Write_Cook_Session(0, (i & 1) ? 'R' : 'L', on, on + 300, 5, 4.0f, 230.0f);
        int32_t c = Emulated_EEPROM_Read_Cooking_Session_Num();
        if (c > 0) Emulated_EEPROM_Delete_Cook_Sessions_Range(0, (uint32_t)c);
    }
}
void fw_wr_cook(int n) {         /* n sessions, stored as FSM.c does (fold when full) */
    for (int i = 0; i < n; i++) {
        long on = wr_next_on();
        char pan = (i & 1) ? 'R' : 'L';
        if (Emulated_EEPROM_Cook_Store_Full()) cookStoreFullFold(pan, on, on + 300, 5, 4.0f, 230.0f);
        else Emulated_EEPROM_Write_Cook_Session(0, pan, on, on + 300, 5, 4.0f, 230.0f);
    }
}
void fw_wr_delete_newest(int n) { int32_t c = Emulated_EEPROM_Read_Cooking_Session_Num(); if (n > c) n = c; if (n > 0) Emulated_EEPROM_Delete_Cook_Sessions_Range((uint32_t)(c - n), (uint32_t)n); }
void fw_wr_delete_oldest(int n) { int32_t c = Emulated_EEPROM_Read_Cooking_Session_Num(); if (n > c) n = c; if (n > 0) Emulated_EEPROM_Delete_Cook_Sessions_Range(0, (uint32_t)n); }
void fw_add_agg(int unused) { (void)unused; Emulated_EEPROM_Write_Aggregate(7200L, 9L, 450, 12.5f, 13.25f); }
#endif
void fw_force_meta(int unused) { (void)unused; metaForceRequest(); }
#ifndef VARIANT_BASELINE
#endif
void fw_erase_all(int unused) { (void)unused; Emulated_EEPROM_Erase_All_Cook_Sessions(); }
int  fw_max_sessions(void) { return (int)COOK_SESSION_MAX_COUNT; }
int  fw_store_capacity(void) { return (int)COOK_SESSION_MAX_COUNT - 1; }   /* one slot stays FREE (ring head) */
int  fw_store_full(void) { return Emulated_EEPROM_Cook_Store_Full() ? 1 : 0; }
int  fw_ring_head(void) { return (int)Emulated_EEPROM_Cook_Ring_Head(); }
int  fw_has_agg(long *count) { CookSession a; if (!Emulated_EEPROM_Read_Aggregate(&a)) return 0; if (count) *count = a.offT; return 1; }
int  fw_record(int index, long *onT, long *offT, int *pwr, float *ag, float *vg) {
    CookSession s = Emulated_EEPROM_Read_Cook_Session((uint32_t)index);
    if (onT) *onT = s.onT; if (offT) *offT = s.offT; if (pwr) *pwr = s.pwr; if (ag) *ag = s.Ag; if (vg) *vg = s.Vg;
    return (int)(unsigned char)s.pan;
}

/* Touch-key enables as the Keil build sees them (project/AP/ht32_touchkey_conf.h). fw_key() injects events
 * above the touch library, so this is the only place the key configuration is visible to the tests. */
#include "ht32_touchkey_conf.h"
int fw_touch_key_enabled(int n) {
    static const int en[] = { KEY00_EN, KEY01_EN, KEY02_EN, KEY03_EN, KEY04_EN, KEY05_EN, KEY06_EN, KEY07_EN,
                              KEY08_EN, KEY09_EN, KEY10_EN, KEY11_EN, KEY12_EN, KEY13_EN, KEY14_EN, KEY15_EN,
                              KEY16_EN, KEY17_EN };
    return (n >= 0 && n < 18) ? en[n] : 0;
}
