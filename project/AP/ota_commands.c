#include <stdio.h>
#include <string.h>
#include <stdlib.h>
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
    if (cJSON_IsNumber(node)) { *out = (int)node->valuedouble; return true; }
    if (cJSON_IsString(node) && node->valuestring) { *out = atoi(node->valuestring); return true; }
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
													
typedef struct {
    int _unused;
} FWContext;

static bool command_fw(int cid, cJSON* root, cJSON* data, char* err, size_t err_sz) {
    (void)err; (void)err_sz;
    cJSON* d = data ? data : cJSON_GetObjectItemCaseSensitive(root, "data");

    ParsedPayload parsed = (ParsedPayload){0};
    strlcpy0(parsed.ty, "fw", sizeof(parsed.ty));
    parsed.cid = cid;
    parsed.success = false;  // Default to false, set true only if we have valid data
    parsed.xapi = 0;  // Default to 0 (no API key)
    
    cJSON* xapi_node = json_get_opt(data, root, "xapi");
    if (xapi_node) {
        int xapi_val;
        if (json_get_int(xapi_node, &xapi_val)) {
            if (xapi_val == 0 || xapi_val == 1) {
                parsed.xapi = xapi_val;
            }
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
        DLOG(DC_OTA, "fw url %s%s xapi=%d, waiting for stove OFF and empty store", shown,
             parsed.data[q] ? "?<cut>" : "", parsed.xapi);
    } else {
        DLOGE(DC_OTA, "fw without URL");
    }

    mqtt_send_action_response("fw", cid, parsed.success, 1);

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
    if (v < 10 || v > 24*3600)   { snprintf(err, err_sz, "keepAlive must be 10..86400");   return false; }
    g_params.keep_alive_s = v;   ((PUContext*)ctx)->changes++;
		keep_alive_changed = true;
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
        hz = atof(node->valuestring);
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
    bool ok = apply_options(pu_specs, sizeof(pu_specs)/sizeof(pu_specs[0]),
                            root, data, &ctx, &applied, err, err_sz);

 //    printf("pu: cid=%d, applied=%s (keepAlive=%d, payloadMode=%d, connStrategy=%d, metaIntervalS=%d)\n",
 //          cid, (ok && applied) ? "true" : "false",
 //          g_params.keep_alive_s, (int)g_params.payload_mode,
 //          (int)g_params.conn_strategy, g_params.meta_payload_interval_s);

    if (ok && applied) {
        Emulated_EEPROM_Write_RuntimeParams();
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
        mqtt_service_started = false;
        isSubscribedTopic = false;
        resetCGSNRetryCountOnGSMReset();
        resetEpochRetryStateOnGSMReset();
        networkInitRestart();
        enterConnState(DISCONNECTED);
        connDelay(5);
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
