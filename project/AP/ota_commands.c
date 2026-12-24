#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "cJSON.h"
#include "Utils.h"
#include "Payload.h"
#include "ota_commands.h"
#include "FSM.h"
#include "LEDC.h"
#include "RTC.h"
#include "EEPROM.h"
#include "dbg_log.h"
#include "gsm.h"
#include "BFTM0.h"
#include "ht32_board_config.h"

typedef struct {
    const char* name;
    bool (*apply)(cJSON* value, void* ctx, char* err, size_t err_sz);
    bool required;
} OptionSpec;

typedef struct {
    const char* name;
    bool (*handle)(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz);
} CommandSpec;

static cJSON* json_get_opt(cJSON* data, cJSON* root, const char* key) {
    cJSON* v = data ? cJSON_GetObjectItemCaseSensitive(data, key) : NULL;
    if (!v && root) v = cJSON_GetObjectItemCaseSensitive(root, key);
    return v;
}

static bool json_get_bool(cJSON* node, bool* out) {
    if (!node) return false;
    if (cJSON_IsBool(node)) { *out = (bool)cJSON_IsTrue(node); return true; }
    if (cJSON_IsNumber(node)) { *out = (bool)(node->valuedouble != 0); return true; }
    if (cJSON_IsString(node) && node->valuestring) {
        const char* s = node->valuestring;
        if (!strcmp(s, "true") || !strcmp(s, "TRUE") || !strcmp(s, "1")) { *out = true; return true; }
        if (!strcmp(s, "false")|| !strcmp(s, "FALSE")|| !strcmp(s, "0")) { *out = false; return true; }
    }
    return false;
}

static bool json_get_int(cJSON* node, int* out) {
    if (!node) return false;
    /* 1.1.4 (PU-02): whole numbers only. 600.9, "abc" and "5x" used to become 600, 0 and 5 and be reported ok. */
    if (cJSON_IsNumber(node)) {
        double d = node->valuedouble;
        if (!(d >= -2147483647.0 && d <= 2147483647.0) || d != (double)(int)d) return false;
        *out = (int)d; return true;
    }
    if (cJSON_IsString(node) && node->valuestring) {
        char *end;
        long v = strtol(node->valuestring, &end, 10);
        if (end == node->valuestring || *end != '\0') return false;
        *out = (int)v; return true;
    }
    return false;
}
static bool json_get_str(cJSON* node, const char** out) {
    if (!node || !cJSON_IsString(node) || !node->valuestring) return false;
    *out = node->valuestring; return true;
}
static bool apply_options(const OptionSpec* specs, size_t n_specs,
                          cJSON* root, cJSON* data, void* ctx,
                          bool* any_applied, char* err, size_t err_sz) {
    bool ok = true; *any_applied = false;
    for (size_t i = 0; i < n_specs; i++) {
        const OptionSpec* s = &specs[i];
        cJSON* v = json_get_opt(data, root, s->name);
        if (!v) {
            if (s->required) {
                snprintf(err, err_sz, "missing required option '%s'", s->name);
                return false;
            }
            continue;
        }
        if (!s->apply(v, ctx, err, err_sz)) {
            ok = false;
            break;
        }
        *any_applied = true;
    }
    return ok;
}
													
// ---------- 1.1.4: firmware update status ----------
static const char *const fwst_name[] = { "", "queued", "no_url", "dl_fail", "file_bad", "bk_fail", "updated", "iap_fail" };
static uint8_t g_fw_st = FWST_NONE;
static int g_fw_cid = 0;
static bool g_fw_st_pending = false;

const char *fwStatusName(void) {
    return fwst_name[g_fw_st];
}

/* The update stopped before the reboot: report it with the command's cid once connected. */
void fwStatusSet(uint8_t st) {
    g_fw_st = st;
    g_fw_st_pending = true;
}

/* Last step before the bootloader: the RAM is lost, so the cid goes to flash for the new image.
 * The marker in the application area tells the next boot whether the bootloader erased it (see EEPROM.h). */
void fwStatusBeforeReboot(void) {
    g_params.fw_cid = (uint32_t)g_fw_cid + 1U;
    (void)Emulated_EEPROM_Write_RuntimeParams();
    if (rw(FW_PENDING_ADDRESS) == 0xFFFFFFFFu) {         /* left set by an earlier failed update: keep it */
        (void)FLASH_ProgramWordData(FW_PENDING_ADDRESS, FW_PENDING_MAGIC);
    }
}

void fwStatusService(void) {
    if (g_fw_st == FWST_NONE && g_params.fw_cid != 0U) {
        g_fw_cid = (int)(g_params.fw_cid - 1U);       /* first boot after the reboot into the bootloader */
        if (rw(FW_PENDING_ADDRESS) == FW_PENDING_MAGIC) {
            /* application area never erased: the bootloader gave up (or the reboot did not reach it), old image */
            DLOGE(DC_OTA, "fw cid %d: bootloader did not apply the update, old image running", g_fw_cid);
            fwStatusSet(FWST_IAP_FAIL);
        } else {
            fwStatusSet(FWST_UPDATED);
        }
    }
    if (!g_fw_st_pending || currentConnState != CONNECTED || cookPublishBusy()) {
        return;
    }
    if (mqtt_send_action_response("fw", g_fw_cid, (bool)(g_fw_st == FWST_QUEUED || g_fw_st == FWST_UPDATED), 1)) {
        g_fw_st_pending = false;
        if (g_fw_st == FWST_UPDATED || g_fw_st == FWST_IAP_FAIL) {
            g_params.fw_cid = 0U;
            (void)Emulated_EEPROM_Write_RuntimeParams();
        }
    }
}

static bool command_fw(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    (void)err; (void)err_sz;
    cJSON* d = data ? data : cJSON_GetObjectItemCaseSensitive(root, "data");

    ParsedPayload parsed = (ParsedPayload){0};
    strlcpy0(parsed.ty, "fw", sizeof(parsed.ty));
    parsed.cid = cid;
    parsed.success = false;  // Default to false, set true only if we have valid data
    parsed.xapi = 0;  // Default to 0 (no API key)
    parsed.usageBackup = true;  /* 1.1.4: absent = back up the stored cooking blocks before the update */
    
    cJSON* xapi_node = json_get_opt(data, root, "xapi");
    if (xapi_node) {
        int xapi_val;
        if (json_get_int(xapi_node, &xapi_val)) {
            if (xapi_val == 0 || xapi_val == 1) {
                parsed.xapi = xapi_val;
            }
        }
    }
    
    /* 1.1.4: "usageBackup": true/false, 1/0 or "true"/"false"/"1"/"0". false = no backup of the stored
     * cooking blocks before the reboot: the bootloader erases them (pre-1.1.4 behaviour). Absent or not
     * readable as a bool: true (keep the data). */
    cJSON* ub_node = json_get_opt(data, root, "usageBackup");
    if (ub_node) {
        bool ub_val;
        if (json_get_bool(ub_node, &ub_val)) {
            parsed.usageBackup = ub_val;
        } else {
            DLOGW(DC_OTA, "fw usageBackup not a bool, backup stays on");
        }
    }

    // Copy URL from JSON directly to parsed.data first (safer)
    if (d && cJSON_IsString(d) && d->valuestring && d->valuestring[0] != '\0') {
        // Copy directly to parsed.data first
        strlcpy0(parsed.data, d->valuestring, sizeof(parsed.data));
        // Then copy to fw_url_buf for later use
        strlcpy0(fw_url_buf, d->valuestring, sizeof(fw_url_buf));
        parsed.success = true;
    } else {
        // No URL provided - clear both
        parsed.data[0] = '\0';
        fw_url_buf[0] = '\0';
    }

    fwUpdate = parsed;
    fotaAvailable = false;  /* fwUpdate no longer holds FOTA data */
    updateAvailable = true;
    if (parsed.success) {
        /* the URL is printed up to '?' only */
        size_t q = strcspn(parsed.data, "?");
        char shown[64];
        strlcpy0(shown, parsed.data, (q + 1U < sizeof(shown)) ? (q + 1U) : sizeof(shown));
        DLOG(DC_OTA, "fw url %s%s xapi=%d usageBackup=%d, waiting for stove OFF", shown,
             parsed.data[q] ? "?<cut>" : "", parsed.xapi, (int)parsed.usageBackup);
    } else {
        DLOGE(DC_OTA, "fw without URL");
    }

    g_fw_cid = cid;
    g_fw_st = parsed.success ? (uint8_t)FWST_QUEUED : (uint8_t)FWST_NO_URL;
    g_fw_st_pending = (bool)!mqtt_send_action_response("fw", cid, parsed.success, 1);

    return parsed.success;
}

// ---------- "pu": parameter update ----------
typedef struct {
    int changes;
} PUContext;

static bool pu_apply_sendCookingSessions(cJSON* node, void* ctx, char* err, size_t err_sz) {
    bool v; if (!json_get_bool(node, &v)) { snprintf(err, err_sz, "sendCookingSessions must be bool"); return false; }
    g_params.send_cooking_sessions = v; ((PUContext*)ctx)->changes++; return true;
}
static bool pu_apply_sendErrors(cJSON* node, void* ctx, char* err, size_t err_sz) {
    bool v; if (!json_get_bool(node, &v)) { snprintf(err, err_sz, "sendErrors must be bool"); return false; }
    g_params.send_error_payloads = v; ((PUContext*)ctx)->changes++; return true;
}
static bool pu_apply_sendMeta(cJSON* node, void* ctx, char* err, size_t err_sz) {
    bool v; if (!json_get_bool(node, &v)) { snprintf(err, err_sz, "sendMeta must be bool"); return false; }
    g_params.send_meta_payloads = v; ((PUContext*)ctx)->changes++; return true;
}
bool keep_alive_changed = false;
bool persistent_flag_changed = false;

static bool pu_apply_keepAlive(cJSON* node, void* ctx, char* err, size_t err_sz) {
    int v;
    if (!json_get_int(node, &v)) { snprintf(err, err_sz, "keepAlive must be int or string"); return false; }
    /* 1.1.4: 10..1200, the range the connection really uses (AWS IoT allows at most 1200 s). Before, up to
     * 86400 was accepted and reported by rp while connect() silently used 1200. */
    if (v < 10 || v > 1200)      { snprintf(err, err_sz, "keepAlive must be 10..1200");   return false; }
    ((PUContext*)ctx)->changes++;
    if (g_params.keep_alive_s != v) {
        g_params.keep_alive_s = v;
        keep_alive_changed = true;   /* applied on the live connection, Payload.c */
    }
    return true;
}

static bool pu_apply_numCookBlock(cJSON* node, void* ctx, char* err, size_t err_sz) {
    int v;
    if (!json_get_int(node, &v)) { snprintf(err, err_sz, "numCookBlock must be int or string"); return false; }
    if (v < 1 || v > 10)   { snprintf(err, err_sz, "numCookBlock must be 1..10");   return false; }
    g_params.num_cooking_blocks = v;   ((PUContext*)ctx)->changes++;
    return true;
}

/* 1.1.4: MQTT QoS for telemetry publishes */
static bool pu_apply_qos(cJSON* node, void* ctx, char* err, size_t err_sz) {
    int v;
    if (!json_get_int(node, &v)) { snprintf(err, err_sz, "qos must be int"); return false; }
    if (v < 0 || v > 2)          { snprintf(err, err_sz, "qos must be 0..2"); return false; }
    g_params.mqtt_qos = v;   ((PUContext*)ctx)->changes++;
    return true;
}

static bool pu_apply_persistentFlag(cJSON* node, void* ctx, char* err, size_t err_sz) {
    int v;
    if (!json_get_int(node, &v)) {
        snprintf(err, err_sz, "persistent must be 0 or 1");
        return false;
    }
    if (v != 0 && v != 1) {
        snprintf(err, err_sz, "persistent must be 0 or 1");
        return false;
    }

    if ((int)g_params.persistent_flag != v) {
        g_params.persistent_flag = (uint8_t)v;
        ((PUContext*)ctx)->changes++;
        persistent_flag_changed = true;
    }
    return true;
}

static bool pu_apply_payloadMode(cJSON* node, void* ctx, char* err, size_t err_sz) {
    const char* s;
    if (!json_get_str(node, &s)) { snprintf(err, err_sz, "payloadMode must be string"); return false; }
    if (!strcmp(s, "all"))        g_params.payload_mode = PAYLOAD_ALL;
    else if (!strcmp(s, "essential")) g_params.payload_mode = PAYLOAD_ESSENTIAL;
    else { snprintf(err, err_sz, "payloadMode invalid"); return false; }
    ((PUContext*)ctx)->changes++; return true;
}
static bool pu_apply_connStrategy(cJSON* node, void* ctx, char* err, size_t err_sz) {
    const char* s;
    if (!json_get_str(node, &s)) { snprintf(err, err_sz, "connStrategy must be string"); return false; }
    if (!strcmp(s, "always_on"))  g_params.conn_strategy = CONN_ALWAYS_ON;
    else if (!strcmp(s, "on_demand")) g_params.conn_strategy = CONN_ON_DEMAND;
		else if (!strcmp(s, "once")) g_params.conn_strategy = CONN_ONCE;
    else { snprintf(err, err_sz, "connStrategy invalid"); return false; }
    ((PUContext*)ctx)->changes++; return true;
}

static bool pu_apply_metaIntervalS(cJSON* node, void* ctx, char* err, size_t err_sz) {
    int v;
    if (!json_get_int(node, &v)) { snprintf(err, err_sz, "metaIntervalS must be int"); return false; }
    if (v < 1 || v > 24*3600)    { snprintf(err, err_sz, "metaIntervalS 1..86400");   return false; }
    g_params.meta_payload_interval_s = v;
    ((PUContext*)ctx)->changes++; return true;
}
static bool pu_apply_metaFreqHz(cJSON* node, void* ctx, char* err, size_t err_sz) {
    double hz = 0.0;
    if (cJSON_IsNumber(node)) {
        hz = node->valuedouble;
    } else if (cJSON_IsString(node) && node->valuestring) {
        hz = strtod(node->valuestring, NULL);   /* 1.1.4: was atof (same result) */
    } else {
        snprintf(err, err_sz, "metaFreqHz must be number or string");
        return false;
    }
    /* 1.1.4: at most 1 Hz. Above that the whole-second interval became 0 and meta was sent on every check. */
    if (!(hz > 0.0 && hz <= 1.0)) { snprintf(err, err_sz, "metaFreqHz must be (0,1]"); return false; }
    double interval_s = (1.0 / hz) + 0.5;
    if (interval_s > (double)(24*3600)) interval_s = (double)(24*3600);   /* same limit as metaIntervalS */
    g_params.meta_payload_interval_s = (int)interval_s;
    ((PUContext*)ctx)->changes++; return true;
}

static bool command_pu(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
		static const OptionSpec pu_specs[] = {
				{ "keepAlive",        pu_apply_keepAlive,     false },
				{ "persistentFlag",   pu_apply_persistentFlag,     false },
				{ "payloadMode",      pu_apply_payloadMode,   false },
				{ "connStrategy",     pu_apply_connStrategy,  false },
				{ "metaIntervalS",    pu_apply_metaIntervalS, false },
				{ "metaFreqHz",       pu_apply_metaFreqHz,    false },
				{ "sendCookingSessions", pu_apply_sendCookingSessions, false },
				{ "sendErrors",          pu_apply_sendErrors,          false },
				{ "sendMeta",            pu_apply_sendMeta,            false },
				{ "numCookBlock",            pu_apply_numCookBlock,            false },
				{ "qos",                     pu_apply_qos,                     false },
		};

    PUContext ctx = {0};
    bool applied = false;
    /* 1.1.4 (PU-01): all or nothing. Options are applied one by one, so a rejected one used to leave the
     * earlier ones changed in RAM (not in flash) and could still trigger a reconnect for keepAlive. */
    const RuntimeParams before = g_params;
    const bool ka_before = keep_alive_changed;
    const bool pf_before = persistent_flag_changed;
    bool ok = apply_options(pu_specs, sizeof(pu_specs)/sizeof(pu_specs[0]),
                            root, data, &ctx, &applied, err, err_sz);

 //    printf("pu: cid=%d, applied=%s (keepAlive=%d, payloadMode=%d, connStrategy=%d, metaIntervalS=%d)\n",
 //          cid, (ok && applied) ? "true" : "false",
 //          g_params.keep_alive_s, (int)g_params.payload_mode,
 //          (int)g_params.conn_strategy, g_params.meta_payload_interval_s);

    if (ok && applied && Emulated_EEPROM_Write_RuntimeParams() != SUCCESS) {
        snprintf(err, err_sz, "params not stored");
        ok = false;
    }
    if (!ok) {
        g_params = before;
        keep_alive_changed = ka_before;
        persistent_flag_changed = pf_before;
    }
    DLOG(DC_CMD, "pu now ka=%d ps=%d pm=%d cs=%d mpi=%d ncb=%d qos=%d send c/e/m=%d/%d/%d",
         g_params.keep_alive_s, g_params.persistent_flag, (int)g_params.payload_mode,
         (int)g_params.conn_strategy, g_params.meta_payload_interval_s, g_params.num_cooking_blocks,
         g_params.mqtt_qos, (int)g_params.send_cooking_sessions, (int)g_params.send_error_payloads,
         (int)g_params.send_meta_payloads);
    
    mqtt_send_action_response("pu", cid, (bool)(ok && applied), 1);
    return ok;
}

// ---------- "lb": load balancer / max power ----------
//typedef struct { int new_max; } LBContext;
typedef struct { int new_max; int duration_s; bool has_duration; } LBContext;

static bool lb_apply_durationS(cJSON* node, void* ctx, char* err, size_t err_sz) {
    int v;
    if (!json_get_int(node, &v)) { snprintf(err, err_sz, "durationS must be int/string"); return false; }
    if (v < 0) { snprintf(err, err_sz, "durationS must be >= 0"); return false; }
    ((LBContext*)ctx)->duration_s = v;
    ((LBContext*)ctx)->has_duration = true;
    return true;
}

static bool lb_apply_maxPower(cJSON* node, void* ctx, char* err, size_t err_sz) {
    int v;
    if (!json_get_int(node, &v)) { snprintf(err, err_sz, "maxPower must be int/string"); return false; }
    if (v < 0 || v > 10)         { snprintf(err, err_sz, "invalid maxPower (0-10)");   return false; }
    ((LBContext*)ctx)->new_max = v;
    return true;
}

static bool command_lb(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
		static const OptionSpec specs[] = {
				{ "maxPower",  lb_apply_maxPower,  false },
				{ "max_power", lb_apply_maxPower,  false },
				{ "duration",  lb_apply_durationS, false },
		};
		
    LBContext ctx = { .new_max = -1, .duration_s = 0, .has_duration = false };
    bool applied = false;
    bool ok = apply_options(specs, sizeof(specs)/sizeof(specs[0]),
                            root, data, &ctx, &applied, err, err_sz);

    if (!applied) {
        int v;
        if ((data && json_get_int(data, &v))) { ctx.new_max = v; applied = true; ok = true; }
        else if (!ok) { /* keep err */ }
        else { snprintf(err, err_sz, "no usable maxPower"); ok = false; }
    }

    if (ok && ctx.new_max >= 0) {
        g_params.max_power_w = ctx.new_max;
			
						if (ctx.has_duration) {
				if (ctx.duration_s > 0) {
						g_params.lb_cap_until_epoch = (uint32_t)device_time + (uint32_t)ctx.duration_s;
				} else {
						g_params.lb_cap_until_epoch = (uint32_t)device_time + (uint32_t)DEFAULT_LOAD_BALANCER_DURATION;
				}
		}
				else {
						g_params.lb_cap_until_epoch = (uint32_t)device_time + (uint32_t)DEFAULT_LOAD_BALANCER_DURATION;
				}

       Emulated_EEPROM_Write_RuntimeParams();

        // --- NEW: enforce cap immediately ---
        int cap = g_params.max_power_w;
        bool any = false;

        // Disable boost if new cap < 10
        if (cap < 10) {
            if (left.boost)  { BoostMode(0, false); any = true; }
            if (right.boost) { BoostMode(1, false); any = true; }
        }

        // Clamp running power to the new cap
        if (left.power  > cap)  { startSessionForSelectedPan(0, cap); any = true; }
        if (right.power > cap)  { startSessionForSelectedPan(1, cap); any = true; }

        // Refresh LEDs/display if anything changed
        if (any) {
            writePowerLevel(left.power, right.power);
            if (selectedPan == 0)      LEDC_setSingleRedLED(left.power  <= 9 ? left.power  : 9);
            else if (selectedPan == 1) LEDC_setSingleRedLED(right.power <= 9 ? right.power : 9);
        }
        // ------------------------------------

//        printf("lb: cid=%d, max_power_w set to %d\n", cid, g_params.max_power_w);
        mqtt_send_action_response("lb", cid, true, 1);
        return true;
    }

//    printf("lb: cid=%d, %s\n", cid, err);
    mqtt_send_action_response("lb", cid, false, 1);
    return false;
}


// ---------- "so": shutoff ----------
static bool command_so(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    (void)root; (void)data; (void)err; (void)err_sz;
    DLOG(DC_FSM, "so: shutoff");
    shutoff_func();
    mqtt_send_action_response("so", cid, true, 1);
    return true;
}

// ---------- "pg": paygo placeholder ----------
static bool command_pg(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    (void)root; (void)data; (void)err; (void)err_sz;
    mqtt_send_action_response("pg", cid, false, 1);
    return false;
}

static bool command_mr(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    (void)root; (void)data; (void)err; (void)err_sz;
    /* Queue through sendPayload → send24Hrs(); do not publish from here. */
    metaForceRequest();
    mqtt_send_action_response("mr", cid, true, 1);
    return true;
}

static bool command_rd(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    (void)root; (void)data; (void)err; (void)err_sz;
		params_reset_to_defaults();
		Emulated_EEPROM_Write_RuntimeParams();
    mqtt_send_action_response("rd", cid, true, 1);
    return false;
}

// ---------- "rp": read runtime parameters from EEPROM ----------
static bool command_rp(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    (void)root; (void)data; (void)err; (void)err_sz;
    
   ErrStatus status = Emulated_EEPROM_Read_RuntimeParams();
    
   mqtt_send_action_response("rp", cid, (bool)(status == SUCCESS), 1);
   return (bool)(status == SUCCESS);
}

// ---------- "qos": set the MQTT QoS of telemetry publishes (1.1.4) ----------
// {"ty":"qos","cid":<n>,"qos":<0|1|2>}   (the value may also be sent as "data")
// Response on resp/<serial>: cid, ok, sid and the full parameter set, where "qos" is the value in use.
static bool command_qos(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    cJSON* node = json_get_opt(data, root, "qos");
    int v = -1;
    bool ok;
    (void)err; (void)err_sz;
    if (node == NULL) {
        node = data;
    }
    ok = (bool)(node != NULL && json_get_int(node, &v) && v >= 0 && v <= 2);
    if (ok && g_params.mqtt_qos != v) {
        g_params.mqtt_qos = v;
        Emulated_EEPROM_Write_RuntimeParams();
    }
    mqtt_send_action_response("qos", cid, ok, 1);
    return ok;
}

// ---------- "gr" / "fr": remote GSM reboot and MCU reset (1.1.4) ----------
// {"ty":"gr","cid":<n>}   GSM module power cycle (PWRKEY), same as the factory long left-plate hold
// {"ty":"fr","cid":<n>}   factory reset: erase all stored cooking blocks, runtime parameters to
//                         defaults, then MCU reset. Serial ID, secret key and ICCID fold are kept.
// Response ok:true = accepted and queued. Like "fw", the action runs at the next stove OFF:
// the response gets its +CMQTTPUB first, no cooking is interrupted, and no cook upload or
// firmware/modem update is using the modem. RAM only: any MCU reset drops a queued request
// (an OTA reboot resets the modem anyway). When both are queued, "gr" runs first.
#define REMOTE_RESET_OFF_SETTLE_MS  5000U   /* let the stove-off teardown and CSCLK finish first */

static bool gsm_reboot_pending = false;
static bool mcu_reset_pending  = false;

void remoteGsmRebootRequest(void) { gsm_reboot_pending = true; }
void remoteMcuResetRequest(void)  { mcu_reset_pending  = true; }

static bool remote_reset_can_run(void) {
    static uint32_t off_since_ms = 0U;
    if (currentState != STATE_ONOFF) {
        off_since_ms = 0U;
        return false;
    }
    if (off_since_ms == 0U) {
        off_since_ms = (uint32_t)bftm0_ct | 1U;
        DLOG(DC_CMD, "stove OFF, %s%s%s in %u ms", gsm_reboot_pending ? "gr" : "",
             (gsm_reboot_pending && mcu_reset_pending) ? "+" : "", mcu_reset_pending ? "fr" : "",
             (unsigned int)REMOTE_RESET_OFF_SETTLE_MS);
        return false;
    }
    if ((uint32_t)((uint32_t)bftm0_ct - off_since_ms) < REMOTE_RESET_OFF_SETTLE_MS) {
        return false;
    }
    if (mqttPubWaiting() || cookPublishBusy()) {
        return false;
    }
    /* A firmware or modem update owns the modem; it ends in a reboot or gives the modem back. */
    if (updateAvailable || fotaAvailable || updateAnimationActive || downloadInProgress) {
        return false;
    }
    return true;
}

void remoteResetService(void) {
    if (!gsm_reboot_pending && !mcu_reset_pending) {
        return;
    }
    if (!remote_reset_can_run()) {
        return;
    }

    if (gsm_reboot_pending) {
        bool ok;
        gsm_reboot_pending = false;
        DLOG(DC_GSM, "gr: GSM reboot (PWRKEY)");
        /* GSMreboot() blocks for up to ~45 s. The flag keeps the ON key ignored and the FSM in
         * OFF meanwhile (as during "fw"); GSMpoweron() shows the loading animation. */
        updateAnimationActive = true;
        ok = GSMreboot();
        updateAnimationActive = false;
        clearSevenSegDisplay();

        /* Same clean state as after a power loss: bring the network up again from the start. */
        gsmRestartBringUp();
        if (ok) {
            DLOG(DC_GSM, "gr: done, AT OK, network init in 5 s");
        } else {
            DLOGE(DC_GSM, "gr: modem not answering AT after reboot");
        }
    }

    if (mcu_reset_pending) {
        /* Same as the factory long right-plate hold. The runtime parameters share a flash page with
         * the serial ID and secret key; write_runtime_params() copies the page, erases it and writes
         * it back, so both are compared before and after. */
        uint32_t sid_before = Emulated_EEPROM_Read_Serial_ID();
        uint8_t key_before[16];
        ErrStatus er, wr;
        u8 i;
        mcu_reset_pending = false;
        memcpy(key_before, (const void *)SECRET_KEY_ADDRESS, sizeof(key_before));

        DLOG(DC_SYS, "fr: factory reset, %d sessions erased", (int)Emulated_EEPROM_Read_Cooking_Session_Num());
        clearSevenSegDisplay();
        er = Emulated_EEPROM_Erase_All_Cook_Sessions();
        params_reset_to_defaults();     /* keeps the ICCID fold (payload "mid") */
        wr = Emulated_EEPROM_Write_RuntimeParams();
        if (er != SUCCESS || wr != SUCCESS) {
            DLOGE(DC_SYS, "fr: erase %s, params %s", er == SUCCESS ? "ok" : "FAILED", wr == SUCCESS ? "ok" : "FAILED");
        }
        if (Emulated_EEPROM_Read_Serial_ID() != sid_before ||
            memcmp(key_before, (const void *)SECRET_KEY_ADDRESS, sizeof(key_before)) != 0) {
            DLOGE(DC_SYS, "fr: serial/key changed by the params write");
        }
        for (i = 0; i < 2; i++) {       /* same signal as the factory erase */
            LEDC_allRedLEDs(true);
            BFTM0_Delay_ms(500);
            LEDC_allRedLEDs(false);
            BFTM0_Delay_ms(500);
        }
        DLOG(DC_SYS, "fr: MCU reset");
        dlog_drain(30);
        BOOT_MODE = BOOT_MODE_AP;   /* restart the application, never the bootloader */
        NVIC_SystemReset();
    }
}

static bool command_gr(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    (void)root; (void)data; (void)err; (void)err_sz;
    remoteGsmRebootRequest();
    DLOG(DC_CMD, "gr queued, runs at stove OFF");
    mqtt_send_action_response("gr", cid, true, 1);
    return true;
}

static bool command_fr(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    (void)root; (void)data; (void)err; (void)err_sz;
    remoteMcuResetRequest();
    DLOG(DC_CMD, "fr queued, runs at stove OFF");
    mqtt_send_action_response("fr", cid, true, 1);
    return true;
}

// ---------- SMS commands: "ATEC <PIN> GR" / "ATEC <PIN> FR" (1.1.4) ----------
// Read in PDU mode on purpose: the UART0 ISR treats any '{'...'}' on the line as an MQTT command,
// so SMS text must never cross the UART in clear (an SMS holding {"ty":"fr",...} would skip the PIN).
// Hex PDUs contain no braces. Every SMS read is deleted, command or not.
#define SMS_POLL_INTERVAL_MS  (5UL * 60UL * 1000UL)
#define SMS_MAX_PER_SWEEP     5U
#define SMS_PDU_HEX_MAX       200U   /* the AT response buffer is 256 B; longer SMS are not commands */
#define SMS_TEXT_MAX          31U
#define SMS_PIN_MAX_BAD       5U     /* wrong PINs before SMS commands are refused until MCU reset */

static uint8_t sms_bad_pin = 0U;

/* PIN = FNV-1a 64 over "SMS1", serial ID (4 B little-endian), secret key (16 B as stored), mod 10^6.
 * Mirrors utilities/sms_pin.py; never reorder. */
static uint32_t sms_pin(void) {
    uint8_t buf[24];
    uint32_t sid = Emulated_EEPROM_Read_Serial_ID();
    uint64_t h = 0xCBF29CE484222325ULL;
    u8 i;
    buf[0] = 'S'; buf[1] = 'M'; buf[2] = 'S'; buf[3] = '1';
    for (i = 0; i < 4U; i++) {
        buf[4U + i] = (uint8_t)(sid >> (8U * i));
    }
    memcpy(&buf[8], (const void *)SECRET_KEY_ADDRESS, 16U);
    for (i = 0; i < sizeof(buf); i++) {
        h ^= buf[i];
        h *= 0x100000001B3ULL;
    }
    return (uint32_t)(h % 1000000ULL);
}

static int sms_hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Byte at octet position 'pos' of the hex PDU, -1 past the end or on a bad digit. */
static int sms_pdu_byte(const char *hex, size_t nhex, size_t pos) {
    int hi, lo;
    if ((pos * 2U + 1U) >= nhex) return -1;
    hi = sms_hex_nibble(hex[pos * 2U]);
    lo = sms_hex_nibble(hex[pos * 2U + 1U]);
    return (hi < 0 || lo < 0) ? -1 : ((hi << 4) | lo);
}

/* SMS-DELIVER PDU -> plain text (GSM 7-bit or UCS2; only ASCII letters, digits and space matter).
 * Returns the text length, 0 when the PDU is not a usable short text. */
static size_t sms_pdu_text(const char *hex, size_t nhex, char *out, size_t out_sz) {
    size_t pos = 0U, n = 0U, k;
    int b, fo, oa_len, dcs, udl, udhl = 0;
    bool udhi;

    if ((b = sms_pdu_byte(hex, nhex, pos)) < 0) return 0U;              /* SMSC length */
    pos += 1U + (size_t)b;
    if ((fo = sms_pdu_byte(hex, nhex, pos++)) < 0 || (fo & 0x03) != 0) return 0U;  /* SMS-DELIVER */
    udhi = (bool)((fo & 0x40) != 0);
    if ((oa_len = sms_pdu_byte(hex, nhex, pos)) < 0) return 0U;         /* sender, in digits */
    pos += 2U + ((size_t)oa_len + 1U) / 2U;                             /* length, type, digits */
    pos += 1U;                                                          /* PID */
    if ((dcs = sms_pdu_byte(hex, nhex, pos++)) < 0) return 0U;
    pos += 7U;                                                          /* time stamp */
    if ((udl = sms_pdu_byte(hex, nhex, pos++)) < 0) return 0U;
    if (udhi && (udhl = sms_pdu_byte(hex, nhex, pos)) < 0) return 0U;

    if ((dcs & 0x0C) == 0x00) {                                         /* GSM 7-bit, packed */
        size_t skip = udhi ? (((size_t)udhl + 1U) * 8U + 6U) / 7U : 0U;
        for (k = skip; k < (size_t)udl && n + 1U < out_sz; k++) {
            size_t bit = k * 7U;
            int lo = sms_pdu_byte(hex, nhex, pos + bit / 8U);
            int hi = ((bit % 8U) > 1U) ? sms_pdu_byte(hex, nhex, pos + bit / 8U + 1U) : 0;
            uint8_t c;
            if (lo < 0 || hi < 0) return 0U;
            c = (uint8_t)((((unsigned)hi << 8) | (unsigned)lo) >> (bit % 8U)) & 0x7FU;
            out[n++] = (char)((isalnum(c) || c == ' ') ? c : '?');      /* same codes as ASCII here */
        }
    } else if ((dcs & 0x0C) == 0x08) {                                  /* UCS2 */
        size_t start = udhi ? (size_t)udhl + 1U : 0U;
        for (k = start; k + 1U < (size_t)udl && n + 1U < out_sz; k += 2U) {
            int hi = sms_pdu_byte(hex, nhex, pos + k), lo = sms_pdu_byte(hex, nhex, pos + k + 1U);
            if (hi < 0 || lo < 0) return 0U;
            out[n++] = (char)((hi == 0 && (isalnum(lo) || lo == ' ')) ? lo : '?');
        }
    } else {
        return 0U;
    }
    out[n] = '\0';
    return n;
}

/* "ATEC <6-digit PIN> GR|FR|QOS <0..2>", any case, any spacing. */
static void sms_handle_text(char *t) {
    char *p = t;
    char cmd[4];
    uint32_t pin = 0U;
    int arg = -1;
    u8 digits = 0U, n = 0U, i;
    bool qos;

    for (i = 0U; t[i] != '\0'; i++) t[i] = (char)toupper((unsigned char)t[i]);
    while (*p == ' ') p++;
    if (strncmp(p, "ATEC", 4) != 0) { DLOG(DC_CMD, "sms: not a command, deleted"); return; }
    p += 4;
    while (*p == ' ') p++;
    while (*p >= '0' && *p <= '9') { pin = pin * 10U + (uint32_t)(*p - '0'); p++; digits++; }
    while (*p == ' ') p++;
    while (n < 3U && *p >= 'A' && *p <= 'Z') cmd[n++] = *p++;
    cmd[n] = '\0';
    while (*p == ' ') p++;
    if (*p >= '0' && *p <= '9') {
        arg = *p++ - '0';
        while (*p == ' ') p++;
    }
    /* 1.1.4: QOS takes one digit 0..2; GR and FR take none. */
    qos = (bool)(strcmp(cmd, "QOS") == 0);
    if (digits != 6U || *p != '\0' ||
        (qos ? (arg < 0 || arg > 2) : (arg >= 0 || (strcmp(cmd, "GR") != 0 && strcmp(cmd, "FR") != 0)))) {
        DLOGW(DC_CMD, "sms: bad format, deleted");
        return;
    }
    if (sms_bad_pin >= SMS_PIN_MAX_BAD) {
        DLOGW(DC_CMD, "sms %s refused: locked after %u wrong PINs", cmd, (unsigned int)SMS_PIN_MAX_BAD);
        return;
    }
    if (pin != sms_pin()) {
        sms_bad_pin++;
        DLOGW(DC_CMD, "sms %s: wrong PIN (%u/%u)", cmd, (unsigned int)sms_bad_pin, (unsigned int)SMS_PIN_MAX_BAD);
        return;
    }
    if (qos) {
        /* Same effect as the MQTT "qos" command: applies to the next publish, stored in flash. */
        g_params.mqtt_qos = arg;
        (void)Emulated_EEPROM_Write_RuntimeParams();
        DLOG(DC_CMD, "sms QOS %d applied", arg);
        return;
    }
    if (cmd[0] == 'G') {
        remoteGsmRebootRequest();
    } else {
        remoteMcuResetRequest();
    }
    DLOG(DC_CMD, "sms %s queued, runs at stove OFF", cmd);
}

/* SMS-08: the A76XX factory default is AT+CPMS "SM","SM","SM" (AUTO_SAVE). An SMS that arrived before the first 1.1.4
 * sweep (new unit, or field unit just updated from 1.1.3.x) sits on the SIM, so read memory "SM" first, then "ME".
 * Storage (mem2/mem3) is "ME" in both passes, so every new SMS lands in modem memory. A SIM without SMS storage
 * answers ERROR to the first CPMS: that pass is skipped. Both passes share the per-sweep budget (SMS_MAX_PER_SWEEP). */
static const char *const sms_cpms[2] = {
    "AT+CPMS=\"SM\",\"ME\",\"ME\"",
    "AT+CPMS=\"ME\",\"ME\",\"ME\""
};

static void sms_sweep(void) {
    u8 n = 0U;
    u8 m;
    (void)GSMsendATCommand("AT+CMGF=0");                 /* PDU: no SMS text on the UART */
    (void)GSMsendATCommand("AT+CNMI=2,0,0,0,0");         /* store, no URC */
    for (m = 0U; m < 2U; m++) {
        if (!GSMsendATCommand(sms_cpms[m]).success && m == 0U) {
            continue;                                    /* no SMS storage on the SIM; "ME" is read regardless */
        }
        for (; n < SMS_MAX_PER_SWEEP; n++) {
            char pdu[SMS_PDU_HEX_MAX + 1U];
            char text[SMS_TEXT_MAX + 1U];
            char del[20];
            size_t nhex = 0U;
            int idx;
            const char *p;
            GSMResponse r = GSMsendATCommand("AT+CMGL=4");   /* PDU mode: all messages */
            GSMResponse d;

            if (r.response == NULL || (p = strstr(r.response, "+CMGL:")) == NULL) {
                break;
            }
            idx = atoi(p + 6);
            p = strchr(p, '\n');
            if (p != NULL) {
                p++;
                while (nhex < SMS_PDU_HEX_MAX && sms_hex_nibble(p[nhex]) >= 0) {
                    pdu[nhex] = p[nhex];
                    nhex++;
                }
            }
            pdu[nhex] = '\0';
            /* Copied out first: the response buffer is reused by the next AT. */
            snprintf(del, sizeof(del), "AT+CMGD=%d", idx);
            d = GSMsendATCommand(del);

            if (sms_pdu_text(pdu, nhex, text, sizeof(text)) > 0U) {
                sms_handle_text(text);
            } else {
                DLOG(DC_CMD, "sms %d: not a short text, deleted", idx);
            }
            if (!d.success) {
                DLOGW(DC_CMD, "sms %d: delete failed, stop this sweep", idx);
                return;
            }
        }
    }
}

void smsCommandService(void) {
    static uint32_t last_ms = 0U;
    static bool checked_this_on = false;

    if (currentState == STATE_ONOFF || currentState == STATE_FACTORY) {
        checked_this_on = false;     /* modem sleeps at OFF; check again on the next stove ON */
        return;
    }
    if (currentConnState != NETWORK_READY && currentConnState != CONNECTED) {
        return;
    }
    if (!isGSMpoweredUp() || mqttPubWaiting() || cookPublishBusy() ||
        updateAvailable || fotaAvailable || updateAnimationActive || downloadInProgress) {
        return;
    }
    if (checked_this_on && (uint32_t)((uint32_t)bftm0_ct - last_ms) < SMS_POLL_INTERVAL_MS) {
        return;
    }
    checked_this_on = true;
    last_ms = (uint32_t)bftm0_ct;
    sms_sweep();
}

bool fotaAvailable = false;

static bool command_fota(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    cJSON* url_node = json_get_opt(data, root, "data");
    cJSON* usr_node = json_get_opt(data, root, "usr");
    cJSON* pwd_node = json_get_opt(data, root, "pwd");

    const char *url = NULL, *usr = NULL, *pwd = NULL;

    if (!json_get_str(url_node, &url) || url[0] == '\0') {
        snprintf(err, err_sz, "fota: missing or empty 'data' (URL)");
        mqtt_send_action_response("fota", cid, false, 1);
        return false;
    }

    if (!json_get_str(usr_node, &usr)) usr = "";
    if (!json_get_str(pwd_node, &pwd)) pwd = "";

    snprintf(fwUpdate.data, sizeof(fwUpdate.data),
             "AT+CFOTA=0,1,\"%s\",\"%s\",\"%s\"", url, usr, pwd);
    strlcpy0(fwUpdate.ty, "fota", sizeof(fwUpdate.ty));

    fotaAvailable = true;
    DLOG(DC_OTA, "fota queued, runs at stove OFF");
    mqtt_send_action_response("fota", cid, true, 1);

    return true;
}

// ======================= Registry + dispatch ======================
bool dispatch_command(const char* ty, int cid, cJSON* root, cJSON* data) {
    if (ty == NULL) {
        return false;
    }

    char err[128] = {0};
    static const CommandSpec CMDS[] = {
        { "fw",   command_fw   },
        { "fota", command_fota },
        { "pu", command_pu },
        { "lb", command_lb },
        { "so", command_so },
        { "pg", command_pg },
				{ "mr", command_mr },
				{ "rd", command_rd },
				{ "rp", command_rp },
				{ "qos", command_qos },
				{ "gr", command_gr },
				{ "fr", command_fr },
        // add new commands here
    };
    for (size_t i = 0; i < sizeof(CMDS)/sizeof(CMDS[0]); i++) {
        if (strcmp(ty, CMDS[i].name) == 0) {
            bool ok;
            DLOG(DC_CMD, "rx %s cid=%d", ty, cid);
            ok = CMDS[i].handle(cid, root, data, err, sizeof(err));
            if (err[0] != '\0') {
                DLOGW(DC_CMD, "%s cid=%d: %s", ty, cid, err);
            }
            DLOG(DC_CMD, "%s cid=%d %s", ty, cid, ok ? "applied" : "not applied");
            return ok;
        }
    }
    DLOGW(DC_CMD, "rx unknown '%s' cid=%d, rejected", ty, cid);
//    printf("Unknown 'ty': %s (cid=%d)\n", ty, cid);
    mqtt_send_action_response(ty, cid, false, 1);
    return false;
}
