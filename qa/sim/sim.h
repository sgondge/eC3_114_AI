/* eCook3 host simulation: shared state and test API. Host builds only. */
#ifndef SIM_H
#define SIM_H
#include <stdint.h>
#include <stddef.h>

#define SIM_STATE_ADDR   0x50000000u
#define SIM_LOG_SIZE     (512 * 1024)
#define SIM_WIRE_SIZE    (64 * 1024)
#define SIM_MAX_PUB      2000
#define SIM_MAX_URC      64
#define SIM_MAX_FILES    8
#define SIM_FILE_MAX     (300 * 1024)

enum { PUB_ACK = 0,        /* delivered, +CMQTTPUB: 0,0 after ack_delay_ms                  */
       PUB_LOST_ACK,       /* delivered to broker, no +CMQTTPUB line at all                  */
       PUB_FAIL_URC,       /* not delivered, +CMQTTPUB: 0,<err> after fail_delay_ms          */
       PUB_SILENT_DROP };  /* not delivered, no line                                         */

typedef struct { char topic[40]; char payload[1100]; uint32_t t_ms; int delivered; int mode; int qos; } sim_pub_t;
typedef struct { uint32_t due_ms; char text[400]; int used; } sim_urc_t;
typedef struct { char name[48]; uint32_t len; uint8_t *data; int used; } sim_file_t;

typedef struct {
    /* time */
    uint32_t now_ms; uint32_t run_until_ms; int last_main_line;
    /* cpu */
    int primask; int nvic_uart0; int nvic_usart1; int uart0_txirq; int usart1_txirq; int in_pump;
    int fw_alive; int resets; int hardfaults; int power_cuts; char fault_reason[80];
    /* bootloader hand-over (the IAP itself is not simulated; its effect on flash is) */
    int iap_entries; int iap_entry_sessions; int iap_file_complete; int bricked;
    /* flash */
    int ob_protect; uint32_t nor_violations; uint32_t opt_page_erases; uint32_t opt_page_writes;
    uint32_t page_erases[128]; long flash_ops_until_powercut; uint32_t erase_ops; uint32_t program_ops;
    /* ground truth: every session record the firmware wrote to flash (start time), seen at the flash driver */
    uint32_t appended[6000]; uint32_t n_appended; int salt;
    /* board */
    int mains_on; int plates; int pb_err[2]; uint16_t vg; float ag; int pb2_present; int chg_pin; uint32_t bat_adc;
    uint32_t pb3_set_ms; int pb3_high;
    /* ui */
    int err_shown; uint32_t err_shown_ms; uint32_t buzz_count; uint32_t last_buzz_ms; uint32_t sleep_calls;
    /* modem */
    int m_powered; int m_mqtt_started; int m_connected; int m_connect_ok; uint32_t m_connects;
    int m_pub_mode; uint32_t pub_ok_delay_ms; uint32_t ack_delay_ms; uint32_t fail_delay_ms; int m_pub_err_code; int m_pub_mode_count; int m_pub_mode_after;
    int m_clbs_ok; uint32_t m_epoch; char m_iccid[24]; int m_iccid_ok; uint32_t m_csclk_cmds; uint32_t m_resets;
    int m_data_expect; int m_data_kind; int m_data_got; char m_data[1200]; char m_topic[64]; char m_line[1400]; int m_line_len;
    char m_http_url[300]; int m_http_status; int m_swallow_crlf; uint32_t m_at_count; int m_qos_last; uint32_t m_topic_err;
    sim_urc_t urc[SIM_MAX_URC];
    sim_file_t files[SIM_MAX_FILES];
    char served_name[48]; uint8_t *served_data; uint32_t served_len;
    /* wire modem -> mcu */
    uint8_t wire[SIM_WIRE_SIZE]; uint32_t wire_rd, wire_wr;
    /* broker record */
    sim_pub_t *pubs; uint32_t npub;
    /* USART1 / printf capture */
    char *log; uint32_t log_len; int echo_log;
    /* posted action (runs in firmware context at the top of the main loop) */
    void (*post_fn)(int); int post_arg; int post_pending;
    /* test bookkeeping (survives firmware resets) */
    int t_pass, t_fail; const char *t_name; int variant_baseline;
    int usart1_stall;   /* tests: USART1 (debug port) sends nothing while set, so its ring fills */
    uint32_t m_power_offs; uint32_t m_power_off_ms; uint32_t m_power_ons;   /* PWRKEY-driven modem power transitions */
    uint32_t t_scratch[8];   /* tests: values that must survive a firmware reset (statics in tests.c do not) */
    /* network faults the modem can show (tests set these; 0 = healthy) */
    int m_net_fault;          /* NF_* below */
    char m_apn[64];           /* last APN from AT+CGDCONT=1,"IP","<apn>" */
    char m_connect_cmd[200];  /* last AT+CMQTTCONNECT=... line */
    char m_accq_cmd[100];     /* last AT+CMQTTACCQ=... line (client ID) */
    uint32_t m_cgdcont_cmds, m_cfun_cycles, m_netopen_cmds;
    uint32_t page_programs[128];   /* flash word writes per 1 KB page */
    /* 1.1.4 OTA backup: modem file writes, test knobs, display */
    int m_rx_file; uint32_t m_rx_left; int m_rx_skip_lf;   /* AT+CFTRANRX body in progress */
    int m_cftranrx_fail; int m_cftranrx_fail_n;   /* 1 ERROR, 2 one stored char corrupted, 3 half stored; _n uses (-1 = always) */
    int m_cftrantx_fail_n;                         /* AT+CFTRANTX answers ERROR this many times (-1 = always) */
    int m_cftrantx_drop_n;                         /* one data byte of a "+CFTRANTX: DATA" answer lost on the way to the MCU
                                                    * (UART0 RX overrun, bench log 2026-12-23) this many times (-1 = always) */
    int m_fsrename_unsupported;                    /* AT+FSRENAME answers ERROR */
    uint32_t m_cftranrx_cmds, m_cftrantx_cmds;
    int m_readfile_fail_n;                         /* AT+HTTPREADFILE: "+HTTPREADFILE: 702", nothing saved (-1 = always) */
    int m_readfile_short_n;                        /* ... saves only 60 % of the body but reports 0 */
    int m_readfile_silent_n;                       /* ... saves the file but never prints "+HTTPREADFILE:" */
    uint32_t m_readfile_cmds;
    int iap_no_erase;                              /* bootloader gives up before erasing and starts the old application */
    char seg_text[8]; uint32_t seg_erb_ms; uint32_t seg_erb_shows;
    /* OTA loading animation: frame steps (150 ms throttle as in LEDC.c) and the longest pause between two
     * steps once a backup write has started (AT+CFTRANRX seen), up to the reboot */
    uint32_t anim_frames, anim_last_ms, anim_bk_gap_max_ms;
    uint32_t anim_rev, anim_fwd_in_bk, anim_rev_before_bk;   /* reversed frames; forward frames after the backup write started; reversed before it */
    uint32_t iap_entry_ms, m_cftranrx_ms;
    uint32_t nor_violations_store;   /* nor_violations at 0x19000 and above (session store) */
    /* OTA backup tests: session snapshot (test statics are reset with the firmware's .bss) */
    struct { int pan; long on, off; int pwr; float ag, vg; } bk_snap[1400]; int bk_snap_n; int bk_iap_n;
    /* KI re-check: AT lines counted by prefix (tests set ki_pat; empty = unused) */
    char ki_pat[6][28]; uint32_t ki_cnt[6];
    /* 1.1.4 battery: cell voltage at PA7 (before the 2:1 divider), VDDA, RSTCU reset flags (bit = RSTCU_FLAG_x) */
    uint32_t bat_mv; uint32_t vdda_mv; uint32_t rst_flags; uint32_t adc_conversions;
    /* runtime monitor (sim_mon.c); kept here because a firmware reset restores every static in the binary */
    uint32_t mon_live, mon_peak, mon_allocs, mon_frees, mon_last_main_ms, mon_max_stall_ms; int mon_resets0, mon_faults0;
    /* SMS store (1.1.4 SMS GR/FR). mem: 0 = SIM ("SM"), 1 = modem ("ME"); follows AT+CPMS, AUTO_SAVE like the A76XX */
    char sms_pdu[16][240]; int sms_mem[16]; int sms_used[16];
    int m_sms_default_me; int m_sms_read_me; int m_sms_store_me;
    uint32_t m_cmgl, m_cmgd, m_cmgs, m_cpms;
} sim_state_t;

#define S ((sim_state_t *)SIM_STATE_ADDR)
enum { NF_NONE = 0, NF_NO_SIM, NF_NOT_REGISTERED, NF_REG_DENIED, NF_NO_ATTACH, NF_NO_SIGNAL, NF_NETOPEN_FAIL };

/* lifecycle */
void sim_init(void);                 /* once per process */
void sim_factory_new_device(uint32_t serial);  /* blank flash + serial, modem defaults, power cycle */
void sim_power_cycle(void);          /* MCU + SRAM lost, flash kept */
void sim_boot(void);                 /* (re)start firmware from reset */
void sim_run_ms(uint32_t ms);
int  sim_run_until(int (*cond)(void), uint32_t timeout_ms);
void sim_post(void (*fn)(int), int arg);   /* run fn(arg) inside the firmware main loop, then return */

/* board */
void sim_mains(int on);
void sim_set_pb_error(int plate, int code);   /* 8 = none */

/* modem */
void modem_reset_defaults(void);
void modem_rx_byte(uint8_t b);
void modem_tick(void);
void modem_inject_downlink(const char *json);
void modem_urc(uint32_t delay_ms, const char *text);
void modem_mqtt_lost(int with_urc);   /* broker/link drops the MQTT session; +CMQTTCONNLOST URC optional */
void modem_serve_file(const char *name, const uint8_t *data, uint32_t len);
sim_file_t *modem_file_put(const char *name, const uint8_t *data, uint32_t len);
sim_file_t *modem_file(const char *name);
void wire_puts(const char *s);

/* queries */
int  sim_count_pubs(const char *needle, int delivered_only);
const sim_pub_t *sim_last_pub(const char *needle);
int  sim_log_has(const char *needle);
void sim_log_clear(void);
uint32_t sim_flash_word(uint32_t addr);

/* firmware-side helpers the tests use (thin wrappers so tests need no firmware headers) */
void fw_press_onoff(int unused);
void fw_set_power(int level);
void fw_add_sessions(int n);
void fw_add_errors(int n);
void fw_set_strategy(int s);      /* 0 always_on, 1 on_demand, 2 once */
void fw_set_payload_mode(int m);  /* 0 all, 1 essential */
uint32_t fw_nerr(void);
void fw_force_meta(int unused);   /* OTA "mr" */
uint32_t fw_param_word(int index);
void fw_erase_all(int unused);
int  fw_max_sessions(void);
int  fw_store_capacity(void);      /* raw records a blank store takes before the aggregate starts (D-16) */
int  fw_store_full(void);
int  fw_ring_head(void);
int  fw_has_agg(long *count);
int  fw_record(int index, long *onT, long *offT, int *pwr, float *ag, float *vg);
int  fw_session_count(void);
const char *fw_meta_loc(void);
int  fw_state(void);
int  fw_conn_state(void);
uint32_t fw_device_time(void);
void fw_set_epoch(uint32_t e);
void fw_key(int event);            /* any FSM Event (see FSM.h), handled as a key press */
void fw_cli(const char *line);     /* type a line into the factory CLI on USART1 (adds CR) */
int  fw_i2c_tx(int bus, int idx);  /* bus 0: I2C_Tx_Data[idx], bus 1: I2C1_Tx_Data[idx] */
int  fw_session_active(int right); /* RAM cooking session open on that pan */
int  fw_plates(void);              /* eCooker.numberOfPlates */
int  fw_selected_pan(void);
int  fw_boost(int right);
int  fw_plate_power(int right);
void modem_sms_arrive(const char *pdu_hex);   /* network delivers an SMS: stored in the current store memory */
int  modem_sms_count(int mem);                /* -1 = all memories */
int  fw_touch_key_enabled(int n);             /* KEYn_EN from project/AP/ht32_touchkey_conf.h */   /* 0 left, 1 right: current power level on the plate */
#endif

void *sim_harness_malloc(size_t n);
int sim_anim_reverse(void);   /* the firmware's loadingAnimReverse */
