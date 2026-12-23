#include "Payload.h"
#include "ota_backup.h"
#include "dbg_log.h"
#include "UART0.h"
#include <string.h>
#include <stdlib.h>
#include "Utils.h"
#include "EEPROM.h"
#include "BFTM0.h"
#include "cli.h"
#include "LEDC.h"
#include "eCooker.h"
#include "RTC.h"
#include "FSM.h"
#include "CRC.h"
#include "stove_stats.h"
#include "ota_commands.h"
#include "buzzer.h"
#include "gsm.h"
#include <stdio.h>

#define EVERY_10_SEC 10
#define EVERY_MIN 60
#define EVERY_15_MIN (60*15)
#define EVERY_30_MIN (60*30)
#define EVERY_6_HRS (60*60*6)
#define EVERY_12_HRS (60*60*12)
#define EVERY_24_HRS (60*60*24)

#define MAX_RETRY 5
#define CHECK_INTERVAL 20
#define MAX_SESSION_DURATION_SEC 7200U
#define MAX_MQTT_PUBLISH_RETRIES 5

#define GSM_APN_ONOMONDO "onomondo"
#define GSM_APN_AERIS "iot-eu.aer.net"
#define ONOMONDO_ICCID_PREFIX "894573"
#define NETWORK_INIT_STEP_RETRY_MAX 5
#define NETWORK_INIT_STEP_DELAY_S 2
#define NETWORK_INIT_ATTACH_BACKOFF_S 30
#define NETWORK_RADIO_RESET_MAX 2
/* 1.1.4: after NETWORK_RADIO_RESET_MAX resets in a row, at most one more per this period until the network is up. */
#define NETWORK_RADIO_RESET_PERIOD_S 600U
/* 1.1.4: an MQTT connect with no result after this long counts as failed. */
#define MQTT_CONNECT_TIMEOUT_S 90U

void MQTT_CheckPublishCook(void);
/* 1.1.4 safe upload: why a cook publish is not confirmed. */
#define COOK_FAIL_NOT_WRITTEN  0U   /* AT+CMQTTPUB never written: no result line can follow */
#define COOK_FAIL_ERROR        1U   /* our own +CMQTTPUB: 0,<err>, or PUBACK without a live session */
#define COOK_FAIL_UNKNOWN      2U   /* no result, or more than one result line: outcome unknown */
static void cookPublishFailed(uint8_t why);
static void cookPublishAcked(void);
static bool cookUploadStateOk(void);
static void mqttSessionReset(void);

/* One cook attempt: do not republish if OK is missing. */
static bool publish_cook_once = false;
static uint16_t g_cook_chunk_size = 0;
/* 1.1.4: first flash index of the chunk in flight (upload is newest-first, so this is not 0),
 * and a copy of the store-full aggregate if that is what was sent. */
static uint16_t g_cook_chunk_start = 0;
static bool g_sent_is_agg = false;
static CookSession g_sent_agg;
static uint16_t g_essential_sent_count = 0;
extern uint32_t g_cook_publish_check_start_time;
/* gsm_mqtt_pub_seq just before the cook AT+CMQTTPUB; any later +CMQTTPUB line is this publish's result. */
static uint16_t cook_pub_seq = 0;

/* ---- 1.1.4: every payload type is marked sent only on its own +CMQTTPUB result ----
 * Only one publish is in flight at a time (cook chunk, or one "aux" publish: meta, error, command
 * response), so the next +CMQTTPUB line always belongs to the publish that is waiting. */
#define AUX_PUB_TIMEOUT_S   65U     /* the modem's own publish timer is 60 s */
#define PUB_RETRY_FIRST_S   5UL
#define PUB_RETRY_SECOND_S  60UL
#define PUB_RETRY_MAX_S     600UL
#ifndef MAX_ERRC
#define MAX_ERRC 8
#endif
static uint8_t aux_pub_kind = AUX_PUB_NONE;
static uint16_t aux_pub_seq = 0;
static unsigned long aux_pub_devt = 0;
/* gsm_mqtt_pub_seq read just before the last AT+CMQTTPUB was written. */
static uint16_t pub_seq_mark = 0;
/* Meta: wait between attempts (grows after a failed publish), and counters as sent. */
static unsigned long last_meta_attempt_devt = 0;
static unsigned long meta_retry_s = PUB_RETRY_FIRST_S;
static bool meta_attempt_done = false;
static uint32_t meta_snap_nconn = 0;
static uint16_t meta_snap_ntimer = 0;
static uint16_t meta_snap_nlock = 0;
static uint32_t meta_snap_stvcnt = 0;
/* 1.1.4 mid: a meta report is frozen at its first attempt (ts and counters) and kept until its
 * +CMQTTPUB: 0,0, so a resend after a lost PUBACK has the same content and the same "mid". */
static bool meta_frozen = false;
static unsigned long meta_frozen_ts = 0;
/* Errors: how many queued entries the publish in flight carries, and its retry wait. */
static uint8_t err_sent_n = 0;
/* 1.1.4 mid: entries in the error payload not yet acked; a resend carries exactly these (same "mid"). */
static uint8_t err_batch_n = 0;
static unsigned long err_retry_s = 0;
static unsigned long err_last_attempt_devt = 0;

/* After MAX_RETRY_PUBLISH_RESP misses, leave the head in flash and wait before trying again. */
#define COOK_UPLOAD_BACKOFF_S 600UL
static bool cook_upload_stopped = false;
static unsigned long cook_upload_stop_devt = 0;
/* 1.1.4 (KI-03): resends were rate-limited (5 tries per 600 s) but never slowed down: 19 resends an hour
 * for as long as the PUBACK was missing. Now the wait doubles after each stop without an acknowledged
 * publish: 10, 20, 40, 80, 160 min, then 320 min (about 5 h) at most; it goes back to 10 min after the
 * next PUBACK. About 25 resends a day instead of 450; nothing is deleted. */
#define COOK_STOPS_DOUBLING_MAX 5U
static uint8_t cook_stops = 0;
static unsigned long cook_upload_backoff_s = COOK_UPLOAD_BACKOFF_S;

/* 1.1.4: the modem's MQTT session can end without the firmware noticing (+CMQTTCONNLOST lost in a
 * drained reply, or never reported). The modem then answers AT+CMQTTTOPIC with ERROR. */
static void mqttSessionLost(void) {
    DLOGW(DC_MQTT, "session lost, conn %s", connStateName((int)currentConnState));
    mqtt_service_started = false;
    isSubscribedTopic = false;
    if (currentConnState == CONNECTED) {
        enterConnState(NETWORK_READY);
        if (mqttConnectAllowed()) {
            connDelay(5);   /* stove on: reconnect; stove off: wait for the next stove-on */
        }
    }
}

/* Ask the modem whether the MQTT session is up. False only when the modem says it is not
 * (no "tcp://" in the reply, or ERROR); no reply at all is not taken as a lost session. */
bool mqttSessionCheck(void) {
    GSMResponse q = GSMsendATCommand("AT+CMQTTCONNECT?");
    if (q.response != NULL && strstr(q.response, "tcp://") != NULL) {
        return true;
    }
    if (q.success || (q.response != NULL && strstr(q.response, "ERROR") != NULL)) {
        mqttSessionLost();
        return false;
    }
    return true;
}

/* Debug log helpers: what a payload is, its "mid", and when its AT+CMQTTPUB went out. */
static uint32_t pub_t0_ms = 0;
static const char *pubKindName(const char *payload) {
    if (strstr(payload, "\"CookAgg\"") != NULL) return "agg";
    if (strstr(payload, "\"Cook\"") != NULL) return "cook";
    if (strstr(payload, "\"errC\"") != NULL) return "err";
    if (strstr(payload, "\"stat\"") != NULL) return "meta";
    if (strstr(payload, "\"cid\"") != NULL) return "resp";
    return "other";
}
static const char *auxKindName(uint8_t kind) {
    return (kind == AUX_PUB_META) ? "meta" : (kind == AUX_PUB_ERR) ? "err" : "resp";
}
static void dlogPub(const char *payload, int len, int qos, int attempt) {
    char mid[21];
    const char *m;
    uint8_t i = 0;
    if (!g_debug_mode) {
        return;
    }
    m = strstr(payload, "\"mid\":\"");
    if (m != NULL) {
        m += 7;
        while (i < sizeof(mid) - 1U && m[i] >= '0' && m[i] <= '9') {
            mid[i] = m[i];
            i++;
        }
    }
    mid[i] = '\0';
    DLOG(DC_MQTT, "pub %s len=%d mid=%s qos=%d try=%d", pubKindName(payload), len, i ? mid : "-", qos, attempt);
}

static bool publishMQTTWithRetry(const char* payload, int payload_len) {
    int retry_count = 0;
    bool success = false;
    int max_tries = publish_cook_once ? 1 : MAX_MQTT_PUBLISH_RETRIES;
    bool cook = publish_cook_once;
    
    while (retry_count < max_tries && !success) {
        if (currentConnState != CONNECTED) {
            break;
        }
        UART0_ClearRxBuffer();
        if (!sendToGSMAndPrintResponse(HT_USART1, "AT+CMQTTTOPIC=0,25", ">")) {
            DLOGW(DC_MQTT, "AT+CMQTTTOPIC no prompt, try %d", retry_count + 1);
            /* ERROR here means no MQTT session on the modem: do not repeat into it. */
            if (!mqttSessionCheck()) {
                break;
            }
            retry_count++;
            continue;
        }
        if (!sendToGSMAndPrintResponse(HT_USART1, "usage-raw-data-topic-prod", "OK")) {
            DLOGW(DC_MQTT, "topic not accepted, try %d", retry_count + 1);
            retry_count++;
            continue;
        }
        char command[30];
        snprintf(command, sizeof(command), "AT+CMQTTPAYLOAD=0,%d", payload_len);
        if (!sendToGSMAndPrintResponse(HT_USART1, command, ">")) {
            DLOGW(DC_MQTT, "AT+CMQTTPAYLOAD no prompt, try %d", retry_count + 1);
            retry_count++;
            continue;
        }
        if (!sendToGSMAndPrintResponse(HT_USART1, payload, "OK")) {
            DLOGW(DC_MQTT, "payload not accepted, try %d", retry_count + 1);
            retry_count++;
            continue;
        }
        pub_seq_mark = gsm_mqtt_pub_seq;
        if (cook) {
            cook_pub_seq = pub_seq_mark;
        }
        /* The publish command is written once and never repeated, whatever the payload type.
         * "OK" only means the modem accepted the command; the result is the +CMQTTPUB line. */
        {
            /* 1.1.4: QoS is a runtime parameter (default 1). */
            char pubcmd[24];
            int qos = g_params.mqtt_qos;
            if (qos < 0 || qos > 2) {
                qos = DEFAULT_MQTT_QOS;
            }
            /* 1.1.4 safe upload: cooking data is erased on its +CMQTTPUB result, which only means the
             * broker has it at QoS 1 or 2 (at QoS 0 it only means the modem took it). */
            if (cook && qos < 1) {
                qos = 1;
            }
            snprintf(pubcmd, sizeof(pubcmd), "AT+CMQTTPUB=0,%d,60", qos);
            dlogPub(payload, payload_len, qos, retry_count + 1);
            pub_t0_ms = bftm0_ct;
            (void)sendToGSMAndPrintResponse(HT_USART1, pubcmd, "OK");
        }
        success = true;
    }
    if (!success) {
        DLOGE(DC_MQTT, "pub %s not written (%d tries, conn %s)", pubKindName(payload), retry_count,
              connStateName((int)currentConnState));
    }
    
    return success;
}

static bool publishCookMQTT(const char* payload, int payload_len) {
    bool ok;
    publish_cook_once = true;
    ok = publishMQTTWithRetry(payload, payload_len);
    publish_cook_once = false;
    /* The modem's 60 s publish timer starts at AT+CMQTTPUB, not at chunk build. */
    g_cook_publish_check_start_time = device_time;
    return ok;
}

char fw_url_buf[256] = "";
const char* fw_url = fw_url_buf;

#define STL_BUF_SIZE 32
static char global_payload_stl_buf[STL_BUF_SIZE];

const u16 POWER_LEVEL[2][11] = {{0, 300, 400, 600, 700, 900, 1100, 1300, 1500, 1600, 0},
													{0, 300, 400, 500, 600, 700, 800, 860, 940, 1000, 1650}};

uint32_t ncook = 0;
uint32_t nerr = 0;
Payload globalPayload;

bool payloadTriggered = false;
static uint32_t payload_bftm0 = 0;
int payloadOffset=0;
bool payloadSent = false;

/* Drop a scheduled cook upload without counting a failed publish; it is armed again on connect. */
static void payloadCancelPending(void) {
    payloadTriggered = true;
    payload_bftm0 = 0;
    payloadSent = false;
}

/* 1.1.4 safe upload: cooking data is only ever uploaded while the stove is on (Idle, Cooking or
 * Error), in every payload mode and connection strategy. Nothing new starts once it heads for OFF. */
static bool cookUploadStateOk(void) {
    /* 1.1.4: stored sessions wait while a pre-update backup may still have to be restored (ota_backup.c). */
    return (bool)((currentState == STATE_IDLE || currentState == STATE_COOKING || currentState == STATE_ERROR) &&
                  !otaRestoreHold());
}

/* Called by enterState() on entering STATE_ONOFF: a chunk queued by payloadDelay() but not yet
 * written to the modem is dropped (its sessions stay in flash). A publish already written keeps
 * going; its result is handled as usual and its handler tears the link down afterwards. */
void cookUploadStoveOff(void) {
    if (!payloadTriggered && payload_bftm0 > 0) {
        DLOG(DC_COOK, "stove off: queued upload cancelled, %d stay stored",
             (int)Emulated_EEPROM_Read_Cooking_Session_Num());
        payloadCancelPending();
    }
}

																										
unsigned long last_rtc_minute = 0;
unsigned long last_rtc_6hrs = 0;
unsigned long last_rtc_24hrs = 0;

unsigned long send_last_rtc_30minute = 0;
unsigned long send_last_rtc_30minute_err = 0;

unsigned long send_last_rtc_6hrs = 0;
unsigned long send_last_rtc_12hrs = 0;
unsigned long send_last_rtc_meta = 0;

int connect_bftm0_ct = 0;
void connect(void);
void freeCookSessions(void);
void freeErr(void);
unsigned char CRC_RX[11] = {0};
unsigned int CRC_RX_value = 0;

enum PayloadFSMState {
    PAYLOAD_IDLE,
    PAYLOAD_SEND_24HRS,
    PAYLOAD_SEND_ERRORS,
    PAYLOAD_SEND_SESSIONS,
    PAYLOAD_DONE
};

enum PayloadFSMState payloadState = PAYLOAD_IDLE;

bool connTriggered = false;
//static uint32_t conn_bftm0 = 0;

bool isSubscribedTopic = false;

bool mqtt_service_started = false;

bool downloadInProgress = false;

uint32_t conn_devt = 0;
uint32_t conn_devt_delay = 5;
uint32_t connStartTime = 0;
uint32_t connRetryCount = 0;

bool resetmodem = false;

/* Set by OTA "mr" to force an immediate meta send (does not wait for interval). */
static bool meta_force_request = false;

static bool metaIntervalElapsed(void)
{
	/* 0 means never sent this boot — first meta is due immediately. */
	if (send_last_rtc_meta == 0UL) {
		return true;
	}
	return ((device_time - send_last_rtc_meta) >= (unsigned long)g_params.meta_payload_interval_s) ? TRUE : FALSE;
}

static bool metaPayloadDue(void)
{
	/* OTA "mr" forces a send even if sendMeta was disabled. */
	if (meta_force_request) {
		return true;
	}
	if (!g_params.send_meta_payloads) {
		return false;
	}
	/* Interval is always device_time-based (works with or without epoch sync). */
	return metaIntervalElapsed();
}

/** Advance meta timer only after a successful publish. */
static void metaMarkSent(void)
{
	send_last_rtc_meta = device_time;
	meta_force_request = false;
}

/* ---- 1.1.4: connection strategy "once" = one completed upload per day, independent of meta ----
 * The day's connection is made at the first stove ON. It sends meta (only if due), queued errors and
 * every stored cooking block. The day counts as done at the moment the last stored block is
 * acknowledged (once_drained); if the stove went off, the link dropped or publishes kept failing
 * before that, the next stove ON connects again. After the day's upload the link is kept open while
 * the stove stays on, so OTA commands still arrive, and is closed at stove OFF; nothing more is
 * uploaded in it. Sessions closed after the upload wait for the next day's connection.
 *
 * When the upload completes, the UTC day is recorded if the epoch is valid, and always the moment
 * as mono_time (seconds since boot, deep sleep included):
 *   - valid epoch now, completed with a valid epoch: blocked for the rest of that UTC day;
 *   - valid epoch now, completed on device time (epoch synced later): the completion day is worked
 *     out as now - (mono_time - once_done_mono), then the same rule;
 *   - no valid epoch now (device time): blocked for 24 h after completion.
 * RAM only: after an MCU reset the next stove ON connects again (as meta, once per boot). */
static bool once_done = false;
static unsigned long once_done_mono = 0;
static uint32_t once_done_day = 0;          /* UTC day of completion; 0 = completed without a valid epoch */
static bool once_drained = false;

static bool epochValidNow(void)
{
	return (bool)(__init_sync_time__ && epoch_time >= 1735689600UL && epoch_time <= 4102444800UL);
}

static bool onceBlocksConnect(void)
{
	unsigned long since;
	if (g_params.conn_strategy != CONN_ONCE || !once_done) {
		return false;
	}
	since = mono_time - once_done_mono;
	if (epochValidNow()) {
		uint32_t today = (uint32_t)(epoch_time / 86400UL);
		if (once_done_day != 0U) {
			return (bool)(once_done_day == today);
		}
		return (bool)(since < 86400UL && (uint32_t)((epoch_time - since) / 86400UL) == today);
	}
	return (bool)(since < 86400UL);         /* device time only: 24 h window */
}

/* Called when the day's upload has completed (every stored block acknowledged). */
static void onceMarkDone(void)
{
	once_done = true;
	once_done_mono = mono_time;
	once_done_day = epochValidNow() ? (uint32_t)(epoch_time / 86400UL) : 0U;
	DLOG(DC_MQTT, "once: done for today (%s)", epochValidNow() ? "UTC day" : "24 h, no epoch");
}

bool mqttConnectAllowed(void)
{
	if (g_debug_mode && currentState != STATE_ONOFF && currentState != STATE_FACTORY && onceBlocksConnect()) {
		static unsigned long once_logged_mono = 0;
		if (once_logged_mono != once_done_mono) {
			once_logged_mono = once_done_mono;
			DLOG(DC_MQTT, "once: already connected today, connect blocked");
		}
	}
	/* Never start MQTT while stove is off or in factory — meta must piggyback. */
	return (bool)(currentState != STATE_ONOFF && currentState != STATE_FACTORY && !onceBlocksConnect());
}

void factoryConnHold(void)
{
	/* Local freeze only — do not send CMQTT/CFUN teardown ATs in factory. */
	connTriggered = true;
	conn_devt = 0;
	connRetryCount = 0;
	mqtt_service_started = false;
	isSubscribedTopic = false;
	payloadTriggered = true;
	meta_force_request = false;
	aux_pub_kind = AUX_PUB_NONE;
	networkInitRestart();
	enterConnState(DISCONNECTED);
}

void connDelay(uint32_t delay_s){
	if (currentState == STATE_FACTORY) {
		return;
	}
	connTriggered = false;
	conn_devt = device_time;
	conn_devt_delay = delay_s;
}

void payloadDelay(void){
	payloadSent = true;
	payloadTriggered = false;
	payload_bftm0 = bftm0_ct;
}

/* A cook chunk is queued, or any publish is waiting for +CMQTTPUB. No other publish/AT may run. */
bool cookPublishBusy(void){
	return (bool)(g_check_cook_publish || aux_pub_kind != AUX_PUB_NONE ||
								(!payloadTriggered && payload_bftm0 > 0));
}

bool mqttPubWaiting(void){
	return (bool)(g_check_cook_publish || aux_pub_kind != AUX_PUB_NONE);
}

void mqttAuxPubBegin(uint8_t kind, uint16_t seq_before){
	aux_pub_seq = seq_before;
	aux_pub_devt = device_time;
	aux_pub_kind = kind;
}

static bool metaAttemptAllowed(void){
	return (bool)(last_meta_attempt_devt == 0UL ||
								(device_time - last_meta_attempt_devt) >= meta_retry_s);
}

static bool errAttemptAllowed(void){
	return (bool)(err_retry_s == 0UL ||
								(device_time - err_last_attempt_devt) >= err_retry_s);
}

/* ---- 1.1.4 message id: FNV-1a 64-bit, fields fed little-endian in a fixed order. Never reorder. ---- */
#define FNV1A64_SEED  0xCBF29CE484222325ULL
#define FNV1A64_PRIME 0x100000001B3ULL

static uint64_t fnv1a64_le(uint64_t h, uint64_t value, uint8_t nbytes) {
	uint8_t i;
	for (i = 0; i < nbytes; i++) {
		h ^= (uint64_t)((uint8_t)(value >> (8U * i)));
		h *= FNV1A64_PRIME;
	}
	return h;
}

/* Every mid starts with: serial u32, stored ICCID fold u64 (0 if never read). */
static uint64_t midDeviceSeed(void) {
	uint64_t h = FNV1A64_SEED;
	uint64_t iccid_fold = ((uint64_t)g_params.iccid_fold_hi << 32) | (uint64_t)g_params.iccid_fold_lo;
	h = fnv1a64_le(h, (uint64_t)Emulated_EEPROM_Read_Serial_ID(), 4);
	h = fnv1a64_le(h, iccid_fold, 8);
	return h;
}

/* serial u32, stored ICCID fold u64 (0 if never read), onT u32, offT u32, power in watts u16, pan u8. */
static uint64_t cookSessionMid(const CookSession *s, uint16_t pwr_watts) {
	uint64_t h = midDeviceSeed();
	h = fnv1a64_le(h, (uint64_t)(uint32_t)s->onT, 4);
	h = fnv1a64_le(h, (uint64_t)(uint32_t)s->offT, 4);
	h = fnv1a64_le(h, (uint64_t)pwr_watts, 2);
	h = fnv1a64_le(h, (uint64_t)(uint8_t)s->pan, 1);
	return h;
}

/* mid of a store-full aggregate record: the session formula on its fields, plus both energy sums. */
static uint64_t cookAggMid(const CookSession *a) {
	uint64_t h = cookSessionMid(a, a->pwr);
	uint32_t w;
	memcpy(&w, &a->Ag, sizeof(w)); h = fnv1a64_le(h, (uint64_t)w, 4);
	memcpy(&w, &a->Vg, sizeof(w)); h = fnv1a64_le(h, (uint64_t)w, 4);
	return h;
}

/* Meta: serial, ICCID fold, 'M' u8, ts u32, nconn u32, ntimer u16, nlock u16, stvcnt u32
 * (the values printed in "ts", "STL" = nconnXntimerXnlock and "stvcnt"). BatV/loc/sid are not included. */
#define MID_TAG_META 0x4DU   /* 'M' */
#define MID_TAG_ERR  0x45U   /* 'E' */
static uint64_t metaMid(uint32_t ts, uint32_t c_conn, uint16_t c_timer, uint16_t c_lock, uint32_t c_stv) {
	uint64_t h = midDeviceSeed();
	h = fnv1a64_le(h, (uint64_t)MID_TAG_META, 1);
	h = fnv1a64_le(h, (uint64_t)ts, 4);
	h = fnv1a64_le(h, (uint64_t)c_conn, 4);
	h = fnv1a64_le(h, (uint64_t)c_timer, 2);
	h = fnv1a64_le(h, (uint64_t)c_lock, 2);
	h = fnv1a64_le(h, (uint64_t)c_stv, 4);
	return h;
}

/* Errors: serial, ICCID fold, 'E' u8, entry count u8, then per entry in payload order ts u32, err u8. */
static uint64_t errMid(const errC *e, uint8_t n) {
	uint64_t h = midDeviceSeed();
	uint8_t i;
	h = fnv1a64_le(h, (uint64_t)MID_TAG_ERR, 1);
	h = fnv1a64_le(h, (uint64_t)n, 1);
	for (i = 0; i < n; i++) {
		h = fnv1a64_le(h, (uint64_t)(uint32_t)e[i].ts, 4);
		h = fnv1a64_le(h, (uint64_t)(uint8_t)e[i].err, 1);
	}
	return h;
}

static bool cookRecordValid(const CookSession *r) {
	return (bool)(r->pan == 'L' || r->pan == 'R' || r->pan == COOK_AGG_PAN);
}

static uint32_t cookSecs(long onT, long offT) {
	uint32_t span = (offT > onT) ? (uint32_t)(offT - onT) : 0U;
	return (span > MAX_SESSION_DURATION_SEC) ? MAX_SESSION_DURATION_SEC : span;
}

/* Totals of one stored record, whether it is a normal session or the aggregate. */
static void cookRecordTotals(const CookSession *r, uint32_t *count, uint32_t *secs, double *sum_w, double *pwrC_wh, double *pg_wh) {
	if (r->pan == COOK_AGG_PAN) {
		*count = (uint32_t)r->offT;
		*secs = (uint32_t)r->onT;
		*sum_w = (double)r->pwr * (double)(uint32_t)r->offT;
		*pwrC_wh = (double)r->Ag;
		*pg_wh = (double)r->Vg;
	} else {
		uint16_t idx = (r->pwr <= 10U) ? r->pwr : 0U;
		double w = (double)POWER_LEVEL[eCooker.numberOfPlates - 1][idx];
		double cap = (eCooker.numberOfPlates == SINGLE_STOVE) ? 3200.0 : 3300.0;
		uint32_t s = cookSecs(r->onT, r->offT);
		double e = ((double)s * w) / 3600.0;
		*count = 1U;
		*secs = s;
		*sum_w = w;
		*pwrC_wh = (e > cap) ? cap : e;
		*pg_wh = ((double)r->Ag * (double)r->Vg * (double)s) / 3600.0;
	}
}

void cookStoreFullFold(char pan, long onT, long offT, uint16_t pwr_level, float Ag, float Vg) {
	CookSession last;
	CookSession add;
	uint32_t c1, s1, c2, s2, count;
	double w1, e1, p1, w2, e2, p2;

	add.pan = pan; add.onT = onT; add.offT = offT; add.pwr = pwr_level; add.Ag = Ag; add.Vg = Vg; add.PwrC = 0.0f;
	/* 1.1.4 (D-16): the aggregate lives in the journal page; no raw record is touched. The first session
	 * that does not fit starts it. */
	if (Emulated_EEPROM_Read_Aggregate(&last)) {
		cookRecordTotals(&last, &c1, &s1, &w1, &e1, &p1);
	} else {
		c1 = 0U; s1 = 0U; w1 = 0.0; e1 = 0.0; p1 = 0.0;
	}
	cookRecordTotals(&add, &c2, &s2, &w2, &e2, &p2);
	count = c1 + c2;
	if (count == 0U) {
		return;
	}
	if (Emulated_EEPROM_Write_Aggregate((long)(s1 + s2), (long)count,
		(uint16_t)((w1 + w2) / (double)count), (float)(e1 + e2), (float)(p1 + p2)) != SUCCESS) {
		DLOGE(DC_COOK, "full: fold of %c failed (flash write)", pan);
		return;
	}
	DLOG(DC_COOK, "full: %c %ld-%ld folded into agg count=%u secs=%u", pan, onT, offT,
	     (unsigned int)count, (unsigned int)(s1 + s2));
}

/* The aggregate grew while its publish was waiting for the ack: keep only what was not in the payload. */
static bool cookAggKeepRemainder(void) {
	CookSession cur;
	uint32_t count;
	double sum_w;
	if (!Emulated_EEPROM_Read_Aggregate(&cur) || (uint32_t)cur.offT <= (uint32_t)g_sent_agg.offT) {
		return false;
	}
	count = (uint32_t)cur.offT - (uint32_t)g_sent_agg.offT;
	DLOG(DC_COOK, "agg acked, %u folded during the wait kept", (unsigned int)count);
	sum_w = ((double)cur.pwr * (double)(uint32_t)cur.offT) - ((double)g_sent_agg.pwr * (double)(uint32_t)g_sent_agg.offT);
	if (sum_w < 0.0) {
		sum_w = 0.0;
	}
	(void)Emulated_EEPROM_Write_Aggregate(
		(long)((uint32_t)cur.onT - (uint32_t)g_sent_agg.onT), (long)count,
		(uint16_t)(sum_w / (double)count), cur.Ag - g_sent_agg.Ag, cur.Vg - g_sent_agg.Vg);
	return true;
}

/* Stove-off AT that main.c skipped while a cook publish was in flight. */
static void cookUploadIdleOff(bool teardown){
	if (currentState != STATE_ONOFF) {
		return;
	}
	if (teardown) {
		mqttFullTeardown();
	}
	Deepsleep_Start_Flag = sendToGSMAndPrintResponse(HT_USART1, "AT+CSCLK=2", "OK");
}


// Initialize globalPayload structure to prevent hardfaults
void initGlobalPayload(void) {
    globalPayload.errC = NULL;
    globalPayload.Cook = NULL;
    globalPayload.status = NULL;
    globalPayload.devID.sn = 0;
    globalPayload.devID.pt = 0;
    globalPayload.devID.mc = 0;
    globalPayload.devID.sid = NULL;
    globalPayload.devID.loc = NULL;
    globalPayload.devID.FW = NULL;
    globalPayload.ts = 0;
    globalPayload.stat.Vg = 0;
    globalPayload.stat.Ag = 0.0f;
    globalPayload.stat.Pg = 0.0f;
    globalPayload.stat.BatV = 0.0f;
    memset(global_payload_stl_buf, 0, sizeof(global_payload_stl_buf));
    globalPayload.stat.STL = global_payload_stl_buf;
    globalPayload.stat.stvcnt = 0;
    globalPayload.GSMsignalStrength = 0;
}

//void connCheck(void){
//					if (!connTriggered && conn_bftm0 > 0) { 
//            if ((bftm0_ct >= conn_bftm0 + 6500)) {
//							connTriggered = true;
//							if(PayloadOption == 0)
//								sendToGSMAndPrintResponse(HT_USART1, "AT+CMQTTCONNECT?","tcp://a3b6socfqdtpq4-ats.iot.ap-southeast-1.amazonaws.com:8883") ? (currentState==STATE_ONOFF?(void)0: (handleSyncLED(LED_STEADY, 'g'), subscribeTopic())) : ((currentState==STATE_ONOFF?(void)0: handleSyncLED(LED_BLINK, 'r')),handleConnect(CONNECT));
//							else
//								sendToGSMAndPrintResponse(HT_USART1, "AT+CMQTTCONNECT?","tcp://a3b6socfqdtpq4-ats.iot.ap-southeast-1.amazonaws.com:8883") ? (currentState==STATE_ONOFF?(void)0: (handleSyncLED(LED_STEADY, 'g'), subscribeTopic())) : ((currentState==STATE_ONOFF?(void)0: handleSyncLED(LED_STEADY, 'g')),handleConnect(CONNECT));
//            }
//        }
//}


void connCheck(void){
					if (currentState == STATE_FACTORY) {
						return;
					}
					if (!connTriggered && conn_devt > 0) { 
            uint32_t elapsed = device_time - conn_devt;
            if (elapsed >= conn_devt_delay) {
									connTriggered = true;
									connStartTime = device_time;
									handleConnect(CONNECT);
							}
						}
			/* CONNECTING is completed by checkMQTTConnection(); do not CFUN or restart NETWORK_INIT here. */
}

typedef enum {
	NET_STEP_BOOT_QUIET,
	NET_STEP_AT_PROBE,
	NET_STEP_CPIN,
	NET_STEP_ICCID,
	NET_STEP_FPLMN, /* every network init after ICCID */
	NET_STEP_CSQ,
	NET_STEP_APN,
	NET_STEP_CGATT_SET, /* skipped: AT+CGATT=1 blocks the AT channel */
	NET_STEP_CGATT_CHECK,
	NET_STEP_CREG,
	NET_STEP_CPSI,
	NET_STEP_PDP_ACTIVE,
	NET_STEP_PDP_VERIFY,
	NET_STEP_NETOPEN,
	/* Best-effort CLBS after NETOPEN — not in parallel with registration AT cmds. */
	NET_STEP_CLBS
} NetworkInitStep;

static NetworkInitStep network_init_step = NET_STEP_BOOT_QUIET;
static uint8_t network_init_retry = 0;
static uint32_t network_init_last_attempt = 0;
static uint32_t network_init_step_delay_s = NETWORK_INIT_STEP_DELAY_S;
static uint8_t network_radio_reset_count = 0;
static uint32_t network_radio_reset_devt = 0;
static bool network_boot_quiet_done = false;
static char gsm_selected_apn[16] = GSM_APN_ONOMONDO;

static bool network_step_is_attach_failure(NetworkInitStep step) {
	/* Attach is polled with CGATT? / CREG. Do not treat CGATT=1 as attach
	 * failure — that command holds the AT channel for ~75s and blocked CREG. */
	return (bool)(step == NET_STEP_CGATT_CHECK ||
	              step == NET_STEP_CREG);
}

/* 1.1.4: radio resets are budgeted. Before, every failed attach pass (no coverage, registration
 * denied) did CFUN 0/1 at once: 127 resets in 30 min. Now NETWORK_RADIO_RESET_MAX in a row, then one
 * per NETWORK_RADIO_RESET_PERIOD_S; the passes in between wait NETWORK_INIT_ATTACH_BACKOFF_S. */
static bool network_radio_reset_allowed(void) {
	return (bool)(network_radio_reset_count < NETWORK_RADIO_RESET_MAX ||
	              (device_time - network_radio_reset_devt) >= NETWORK_RADIO_RESET_PERIOD_S);
}

static void network_radio_reset(void) {
	DLOGW(DC_NET, "radio reset (CFUN 0/1), step %d", (int)network_init_step);
	if (network_radio_reset_count < 255U) {
		network_radio_reset_count++;
	}
	network_radio_reset_devt = device_time;
	gsmCfun0Then1();
	resetmodem = true;
	mqtt_service_started = false;
	networkInitRestart();
}

static void network_attach_backoff(void) {
	DLOGW(DC_NET, "attach backoff %d s", (int)NETWORK_INIT_ATTACH_BACKOFF_S);
	network_init_retry = 0;
	network_init_step_delay_s = NETWORK_INIT_ATTACH_BACKOFF_S;
}

void networkInitRestart(void) {
	network_init_step = NET_STEP_BOOT_QUIET;
	network_init_retry = 0;
	network_init_last_attempt = 0;
	network_init_step_delay_s = NETWORK_INIT_STEP_DELAY_S;
	network_boot_quiet_done = false;
	strlcpy0(gsm_selected_apn, GSM_APN_ONOMONDO, sizeof(gsm_selected_apn));
}

void networkAllowFplmnAfterStoveOn(void) {
	/* Allow another EF_FPLMN CRSM write this GSM cycle if needed. */
	gsmAllowFplmnWriteAfterGsmReboot();
}

static bool network_parse_csq(const char *resp, uint32_t *rssi_out) {
	const char *p = strstr(resp, "+CSQ:");
	if (!p) {
		return false;
	}
	int rssi = 99;
	int ber = 99;
	if (strScan(p, "+CSQ: %d,%d", &rssi, &ber) != 2) {
		return false;
	}
	if (rssi_out) {
		*rssi_out = (uint32_t)rssi;
	}
	return (rssi != 99) ? true : false;
}

static bool network_parse_reg_stat(const char *resp, int *stat_out) {
	const char *p = strstr(resp, "+CREG:");
	if (!p) {
		p = strstr(resp, "+CGREG:");
	}
	if (!p) {
		return false;
	}
	int n = 0;
	int stat = -1;
	if (strScan(p, "+CREG: %d,%d", &n, &stat) != 2 &&
	    strScan(p, "+CGREG: %d,%d", &n, &stat) != 2) {
		return false;
	}
	if (stat_out) {
		*stat_out = stat;
	}
	return (stat >= 0) ? true : false;
}

static bool network_parse_reg(const char *resp) {
	int stat = -1;
	if (!network_parse_reg_stat(resp, &stat)) {
		return false;
	}
	return (stat == 1 || stat == 5) ? true : false;
}

static bool network_parse_cgatt(const char *resp) {
	const char *p = strstr(resp, "+CGATT:");
	if (!p) {
		return false;
	}
	int att = 0;
	return ((strScan(p, "+CGATT: %d", &att) == 1) && att == 1) ? true : false;
}

static bool network_run_init_step(void) {
	GSMResponse res = {.success = false, .response = NULL};
	bool step_ok = false;

	switch (network_init_step) {
		case NET_STEP_BOOT_QUIET:
			if (!network_boot_quiet_done) {
				/* After CFUN/power-on: wait for a real AT OK, not a cached probe. */
				if (gsmWaitForAtHandshake()) {
					network_boot_quiet_done = true;
					step_ok = true;
				}
			} else {
				step_ok = true;
			}
			break;

		case NET_STEP_AT_PROBE:
			res = GSMsendATCommand("AT");
			step_ok = res.success;
			break;

		case NET_STEP_CPIN:
			res = GSMsendATCommand("AT+CPIN?");
			step_ok = (res.success && res.response &&
			          strstr(res.response, "READY") != NULL) ? true : false;
			break;

		case NET_STEP_ICCID: {
			/* Wait until SIM ICCID is readable, then pick APN by issuer prefix. */
			char *iccid = geticcid();
			if (iccid == NULL || iccid[0] == '\0') {
				DLOGW(DC_NET, "ICCID not readable");
				step_ok = false;
				break;
			}
			if (strncmp(iccid, ONOMONDO_ICCID_PREFIX, strlen(ONOMONDO_ICCID_PREFIX)) == 0) {
				strlcpy0(gsm_selected_apn, GSM_APN_ONOMONDO, sizeof(gsm_selected_apn));
			} else {
				strlcpy0(gsm_selected_apn, GSM_APN_AERIS, sizeof(gsm_selected_apn));
			}
			DLOG(DC_NET, "ICCID %s, APN %s", iccid, gsm_selected_apn);
			step_ok = true;
			break;
		}

		case NET_STEP_FPLMN:
			/* Handled in networkInitCheck before this switch. */
			step_ok = true;
			break;

		case NET_STEP_CSQ: {
			uint32_t rssi = 99;
			res = GSMsendATCommand("AT+CSQ");
			step_ok = (res.success && network_parse_csq(res.response, &rssi)) ? true : false;
			if (step_ok) {
				globalPayload.GSMsignalStrength = rssi;
			}
			DLOG(DC_NET, "csq %u", (unsigned int)rssi);
			break;
		}

		case NET_STEP_APN: {
			/* AT+CGDCONT defines PDP context / APN before attach & activation. */
			char apn_cmd[48];
			snprintf(apn_cmd, sizeof(apn_cmd), "AT+CGDCONT=1,\"IP\",\"%s\"", gsm_selected_apn);
			res = GSMsendATCommand(apn_cmd);
			step_ok = res.success;
			break;
		}

		case NET_STEP_CGATT_SET:
			/* Skip blocking AT+CGATT=1 (modem holds AT until attach, ~75s).
			 * LTE auto-attaches after CFUN/SIM/APN; poll with CGATT?. */
			step_ok = true;
			break;

		case NET_STEP_CGATT_CHECK:
			res = GSMsendATCommand("AT+CGATT?");
			step_ok = (res.success && network_parse_cgatt(res.response)) ? true : false;
			break;

		case NET_STEP_CREG:
			res = GSMsendATCommand("AT+CREG?");
			step_ok = (res.success && network_parse_reg(res.response)) ? true : false;
			if (!step_ok) {
				GSMResponse cgreg = GSMsendATCommand("AT+CGREG?");
				step_ok = (cgreg.success && network_parse_reg(cgreg.response)) ? true : false;
			}
			break;

		case NET_STEP_CPSI:
			res = GSMsendATCommand("AT+CPSI?");
			/* Best-effort: CGACT/NETOPEN verify the data path if CPSI is slow. */
			step_ok = res.success;
			break;

		case NET_STEP_PDP_ACTIVE:
			/*
			 * A76XX manual: in LTE mode, activating/deactivating default bearer
			 * (cid 1) is prohibited — Aeris returns CME #33 ("not subscribed").
			 * After CGATT the default bearer is already up; AT+NETOPEN starts
			 * the TCP/IP service and activates PDP as needed. Skip CGACT write.
			 */
			step_ok = true;
			break;

		case NET_STEP_PDP_VERIFY:
			res = GSMsendATCommand("AT+CGACT?");
			/* If already active, great; otherwise continue to NETOPEN. */
			step_ok = true;
			(void)res;
			break;

		case NET_STEP_NETOPEN: {
			/* AT+NETOPEN starts TCP/IP socket service (activates PDP if needed). */
			GSMResponse q = GSMsendATCommand("AT+NETOPEN?");
			if (q.success && q.response && strstr(q.response, "+NETOPEN: 1") != NULL) {
				step_ok = true;
				break;
			}
			res = GSMsendATCommand("AT+NETOPEN");
			/* Simcom: already-open returns +IP ERROR then ERROR; treat as success. */
			step_ok = (res.success ||
			          (res.response && strstr(res.response, "already opened") != NULL)) ? true : false;
			break;
		}

		case NET_STEP_CLBS: {
			/* Up to CLBS_MAX_MODEM_ATTEMPTS via network_init_retry; failure does not block bring-up. */
			bool ok = fetchCLBSEpochTime();
			CLBSResult r = extractCoordinatesFromCLBS();
			if (r.success && r.coordinates != NULL) {
				globalPayload.devID.loc = r.coordinates;
				clbs = r;   /* 1.1.4: main.c reset loc to "NA" while its own clbs was not yet successful */
			}
			if (ok && g_clbs_epoch_valid && g_clbs_epoch > 0) {
				epoch_time = g_clbs_epoch;
				DLOG(DC_NET, "epoch synced %lu (CLBS)", (unsigned long)g_clbs_epoch);
			} else {
				DLOGW(DC_NET, "CLBS epoch not received");
			}
			if (r.success && r.coordinates != NULL) {
				DLOG(DC_NET, "location %s", r.coordinates);
			}
			step_ok = ok;
			break;
		}
	}

	return step_ok;
}

/* 1.1.4: MQTT connect back-off after refused or unanswered connects: 30, 60, 120, then 240 s. */
static uint32_t connBackoffS(void) {
	uint32_t n = (connRetryCount != 0U) ? (connRetryCount - 1U) : 0U;
	return 30UL << ((n < 3U) ? n : 3U);
}

/* Cellular is up. MQTT starts now unless it is not allowed or an earlier connect failed (then after the back-off). */
static void network_ready_next(void) {
	network_radio_reset_count = 0;
	networkInitRestart();
	if (!mqttConnectAllowed() || connRetryCount != 0U) {
		enterConnState(NETWORK_READY);
		if (connRetryCount != 0U) {
			connDelay(connBackoffS());
		}
	} else {
		enterConnState(CONNECTING);
		connect();
	}
}

/* 1.1.4: the broker refused the connect (or never answered). Before, this re-ran the whole network
 * bring-up and connected again at once: 65 connects in 30 min. Now the cellular link is kept and the
 * next connect waits connBackoffS(); every 4th failure re-checks the network from the start first. */
static void mqttConnectFailed(void) {
	connRetryCount++;
	mqtt_service_started = false;
	DLOGW(DC_MQTT, "connect failed %u, retry in %u s", (unsigned int)connRetryCount, (unsigned int)connBackoffS());
	/* Both callers run in CONNECTING (checkMQTTConnection). The state test is explicit so the fwqa FSM model sees
	 * CONNECTING -> NETWORK_INIT (golden table), not NETWORK_INIT from any state. */
	if (currentConnState == CONNECTING && (connRetryCount & 3U) == 0U) {
		enterConnState(NETWORK_INIT);
		return;
	}
	enterConnState(NETWORK_READY);
	connDelay(connBackoffS());
}

/* 1.1.4: after a GSM power cycle (remote "gr" or the modem watchdog): bring the network up from the start. */
void gsmRestartBringUp(void) {
	mqtt_service_started = false;
	isSubscribedTopic = false;
	resetCGSNRetryCountOnGSMReset();
	resetEpochRetryStateOnGSMReset();
	networkInitRestart();
	enterConnState(DISCONNECTED);
	connDelay(5);
}

void networkInitCheck(void) {
	/* Cellular bring-up is independent of stove state (ONOFF/IDLE/COOKING).
	 * Only factory holds the modem; MQTT remains gated by mqttConnectAllowed(). */
	if (currentState == STATE_FACTORY) {
		return;
	}
	if (currentConnState != NETWORK_INIT) {
		return;
	}
	if (!isGSMpoweredUp()) {
		return;
	}

	if (network_init_last_attempt != 0 &&
	    (device_time - network_init_last_attempt) < network_init_step_delay_s) {
		return;
	}
	network_init_last_attempt = device_time;
	network_init_step_delay_s = NETWORK_INIT_STEP_DELAY_S;

	/* FPLMN list check on every network init (after ICCID). */
	if (network_init_step == NET_STEP_FPLMN) {
		GsmFplmnStatus fplmn = gsm_clear_fplmn();
		DLOG(DC_NET, "FPLMN %s", (fplmn == GSM_FPLMN_CLEARED) ? "cleared, modem restarts" : "unchanged");
		if (fplmn == GSM_FPLMN_CLEARED) {
			/* gsm_clear_fplmn already did CFUN=0/1 after writing FPLMN. */
			network_boot_quiet_done = false;
			network_init_step = NET_STEP_BOOT_QUIET;
			network_init_retry = 0;
			network_init_step_delay_s = NETWORK_INIT_STEP_DELAY_S;
			return;
		}
		/* Empty, skipped, or failed write: continue to CSQ without CFUN. */
		network_init_retry = 0;
		network_init_step = NET_STEP_CSQ;
		return;
	}

	if (network_run_init_step()) {
		network_init_retry = 0;
		DLOG(DC_NET, "step %d ok", (int)network_init_step);
		if (network_init_step >= NET_STEP_CLBS) {
			DLOG(DC_NET, "network ready");
			network_ready_next();
			return;
		}
		if (network_init_step == NET_STEP_BOOT_QUIET && !network_boot_quiet_done) {
			return;
		}
		/* ICCID → FPLMN → CSQ … ; skip CGATT=1 (APN → CGATT?). */
		if (network_init_step == NET_STEP_APN) {
			network_init_step = NET_STEP_CGATT_CHECK;
		} else {
			network_init_step = (NetworkInitStep)(network_init_step + 1);
		}
		return;
	}

	network_init_retry++;
	DLOGW(DC_NET, "step %d failed, try %d", (int)network_init_step, (int)network_init_retry);
	{
		/* One pass of CGATT?/CREG per sequence, then CFUN. Other steps keep 5 tries. */
		uint8_t retry_max = network_step_is_attach_failure(network_init_step)
		                    ? (uint8_t)1
		                    : (uint8_t)NETWORK_INIT_STEP_RETRY_MAX;
		if (network_init_retry >= retry_max) {
			network_init_retry = 0;
			if (network_init_step <= NET_STEP_AT_PROBE) {
				network_boot_quiet_done = false;
				network_init_step = NET_STEP_BOOT_QUIET;
			} else if (network_init_step == NET_STEP_CLBS) {
				/* Best-effort: finish bring-up even if CLBS failed after max retries. */
				network_ready_next();
				return;
			} else if (network_init_step == NET_STEP_CSQ) {
				/* CSQ 99 is "RF not ready yet" after CFUN; do not radio-reset on that. */
				network_init_step = NET_STEP_AT_PROBE;
				network_boot_quiet_done = true;
			} else if (network_radio_reset_allowed()) {
				network_radio_reset();
			} else {
				network_init_step = NET_STEP_AT_PROBE;
				network_boot_quiet_done = true;
				network_attach_backoff();
			}
		}
	}
}

static uint32_t mqttcheck_bftm0 = 0;
bool mqttcheckTriggered = false;

void mqttcheckDelay(void){
	mqttcheckTriggered = false;
	mqttcheck_bftm0 = bftm0_ct;
}

void payloadSend(void){
					if (currentState == STATE_FACTORY) {
						return;
					}
					if (!payloadTriggered && payload_bftm0 > 0) { 
            if ((bftm0_ct >= payload_bftm0 + 3000)) {
							if (aux_pub_kind != AUX_PUB_NONE) {
								return; /* meta/error/response still waiting for its +CMQTTPUB */
							}
							if (!cookUploadStateOk()) {
								/* 1.1.4: stove off (or not Idle/Cooking/Error): nothing is published; data stays. */
								payloadCancelPending();
								cookUploadIdleOff((g_params.conn_strategy != CONN_ALWAYS_ON) ? TRUE : FALSE);
								return;
							}
							if (currentConnState != CONNECTED) {
								/* 1.1.4: no MQTT session; sessions stay in flash for the next connection. */
								payloadCancelPending();
								return;
							}
							payloadTriggered = true;
							if(Emulated_EEPROM_Read_Cooking_Session_Num() <= 0){
							int32_t remaining;
							payloadOffset=0;
							remaining = Emulated_EEPROM_Read_Cooking_Session_Num();
							payloadState = PAYLOAD_IDLE;
							if (remaining <= 0) {
								payloadSent = false;
								cookUploadIdleOff(true);
							}
								return;
							}
							else{
								sendCookingSessionsChunk(payloadOffset);
								if (!g_check_cook_publish) {
									if (currentConnState == CONNECTED) {
										cookPublishFailed(COOK_FAIL_NOT_WRITTEN);
									} else {
										payloadCancelPending();   /* session found lost: not a publish failure */
									}
								}
							}
            }
        }
}

void mqttcheckStart(void){
					if (currentState == STATE_FACTORY) {
						return;
					}
					if (!mqttcheckTriggered && mqttcheck_bftm0 > 0) { 
            if ((bftm0_ct >= mqttcheck_bftm0 + 6000)) {
							MQTT_CheckPublishCook();
							mqttcheckTriggered = true;
            }
        }
}

void update6Hrs(void) {
		//functionStatus = 62;
    globalPayload.devID.sn = Emulated_EEPROM_Read_Serial_ID();
    globalPayload.devID.pt = eCooker.numberOfPlates;
		/* Do not clear __init_sync_time__ here — that blocked periodic meta sends. */
		
		for(int i=0;i<11;i++)
			CRC_RX[i] = I2C_Rx_Data[i];
		
//		CRC_RX_value = CRC_GetModbus16(CRC_RX, sizeof(CRC_RX));
		CRC_RX_value = CRC_16(seed, CRC_RX, sizeof(CRC_RX));
		if( (((CRC_RX_value >> 8) & 0xFF) == I2C_Rx_Data[11]) && ((CRC_RX_value & 0xFF) == I2C_Rx_Data[12]))
			globalPayload.devID.mc = I2C_Rx_Data[0];

}

void update1Min(void) {
    snprintf(globalPayload.stat.STL, STL_BUF_SIZE, "%uX%dX%d", (unsigned int)nconn, ntimer, nlock);
}

void updatePayload(void) {
    if (device_time - last_rtc_minute >= EVERY_MIN) {
        last_rtc_minute = device_time;  
        update1Min();  
    }

    if (device_time - last_rtc_6hrs >= EVERY_6_HRS) {
        last_rtc_6hrs = device_time; 
        update6Hrs();  
    }
}

/* Returns true when the meta publish was started. It is marked sent only on its +CMQTTPUB result. */
bool send24Hrs(void) {
	const unsigned long MIN_VALID_EPOCH = 1735689600UL; // Jan 1, 2025 00:00:00 UTC
	const unsigned long MAX_VALID_EPOCH = 4102444800UL; // Jan 1, 2100 00:00:00 UTC
	unsigned long ts;

	if (mqttPubWaiting()) {
		return false;
	}

	/* Prefer CLBS-synced epoch; otherwise send with device_time (seconds since boot). */
	if (__init_sync_time__ &&
			epoch_time >= MIN_VALID_EPOCH && epoch_time <= MAX_VALID_EPOCH) {
		ts = epoch_time;
	} else {
		ts = device_time;
	}

	/* 1.1.4 mid: freeze this report at its first attempt; a resend keeps ts and counters. */
	if (!meta_frozen) {
		meta_frozen = true;
		meta_frozen_ts = ts;
		meta_snap_nconn = nconn;
		meta_snap_ntimer = ntimer;
		meta_snap_nlock = nlock;
		meta_snap_stvcnt = globalPayload.stat.stvcnt;
		DLOG(DC_MQTT, "meta new ts=%lu STL=%uX%uX%u stvcnt=%u", ts, (unsigned int)meta_snap_nconn,
		     (unsigned int)meta_snap_ntimer, (unsigned int)meta_snap_nlock, (unsigned int)meta_snap_stvcnt);
	} else {
		DLOG(DC_MQTT, "meta resend ts=%lu (same mid)", meta_frozen_ts);
	}
	ts = meta_frozen_ts;

		UART0_reset_tx_buffer(true);
		char batvStr[16];
    char stlStr[32];
    char stvcntStr[16];
	
		globalPayload.devID.sn = Emulated_EEPROM_Read_Serial_ID();
		globalPayload.devID.mc = I2C_Rx_Data[0];
	
		getBatV();
		Bat_CHG = GPIO_ReadInBit(HT_GPIOD, GPIO_PIN_0);							// check battery charging status
				 
    if (globalPayload.stat.BatV >= 0.0f && globalPayload.stat.BatV <= 4.2f) {
        snprintf(batvStr, sizeof(batvStr), "%.2fX%d", globalPayload.stat.BatV, Bat_CHG);
    } else {
        strncpy(batvStr, "NA", sizeof(batvStr));
				batvStr[sizeof(batvStr)-1] = '\0';
    }
		
		snprintf(stlStr, sizeof(stlStr), "%uX%dX%d", (unsigned int)meta_snap_nconn, meta_snap_ntimer, meta_snap_nlock);
    snprintf(stvcntStr, sizeof(stvcntStr), "%u", (unsigned int)meta_snap_stvcnt);

    // Build JSON without heap allocation (heap corruption was causing hardfaults)
    char payload[512];
    int written = snprintf(payload, sizeof(payload),
        "{\"devID\":{\"sn\":\"%u\",\"FW\":\"%s\",\"pt\":\"%u\",\"mc\":\"%u\",\"sid\":\"%s\",\"loc\":\"%s\"},"
        "\"ts\":%lu,\"mid\":\"%llu\","
        "\"stat\":{\"BatV\":\"%s\",\"STL\":\"%s\",\"stvcnt\":\"%s\"}}",
        (unsigned int)globalPayload.devID.sn,
        globalPayload.devID.FW ? globalPayload.devID.FW : "",
        (unsigned int)globalPayload.devID.pt,
        (unsigned int)globalPayload.devID.mc,
        globalPayload.devID.sid ? globalPayload.devID.sid : "",
        globalPayload.devID.loc ? globalPayload.devID.loc : "",
        ts,
        (unsigned long long)metaMid((uint32_t)ts, (uint32_t)meta_snap_nconn, (uint16_t)meta_snap_ntimer,
                                    (uint16_t)meta_snap_nlock, (uint32_t)meta_snap_stvcnt),
        batvStr,
        stlStr,
        stvcntStr);
    if (written <= 0 || written >= (int)sizeof(payload)) {
        return false;
    }
	
    sendToGSMAndPrintResponse(HT_USART1, "AT", "OK");

    if (!publishMQTTWithRetry(payload, written)) {
        return false; // publish command could not be written
    }

    /* 1.1.4: not marked sent here. auxPubCheck() marks it, subtracts the frozen counters and sends
     * AT+CSCLK=2 when +CMQTTPUB: 0,0 arrives; counts added meanwhile go into the next report. */
    mqttAuxPubBegin(AUX_PUB_META, pub_seq_mark);
		return true;
}

/** OTA "mr": mark meta due; sendPayload sends on next existing MQTT session (no new connect). */
void metaForceRequest(void)
{
	DLOG(DC_CMD, "mr: meta due now");
	meta_force_request = true;
}

//bool sendCookingSessions(void){
//    size_t totalCookingTime = 0;
//    for (int i = 0; i < Emulated_EEPROM_Read_Cooking_Session_Num(); i++) {
//        CookSession session = Emulated_EEPROM_Read_Cook_Session(i);
//        totalCookingTime += (session.offT - session.onT);
//    }

//    float Pg = globalPayload.stat.Ag * globalPayload.stat.Vg * totalCookingTime;
//		
//		char batvStr[5];

//		if (globalPayload.stat.BatV >= 0.0f && globalPayload.stat.BatV <= 4.2f) {
//				snprintf(batvStr, sizeof(batvStr), "%.2f", globalPayload.stat.BatV);
//		} else {
//				strncpy(batvStr, "\"NA\"", sizeof(batvStr));
//		}

//    size_t size = snprintf(NULL, 0, 
//        "{\"devID\":{\"sn\":\"%u\",\"FW\":\"%s\"},\"ts\":%d,\"stat\":{\"Vg\":%u,\"Ag\":%.1f,\"BatV\":%s,\"Pg\":%.2f}",
//        Emulated_EEPROM_Read_Serial_ID(),     
//        globalPayload.devID.FW, 
//        getEpochTimeRTC(),         
//        globalPayload.stat.Vg,
//        globalPayload.stat.Ag,
//        batvStr,
//        Pg/3600
//    );

//    size += snprintf(NULL, 0, ",\"Cook\":[");
//    for (int i = 0; i < Emulated_EEPROM_Read_Cooking_Session_Num(); i++) {
//        CookSession session = Emulated_EEPROM_Read_Cook_Session(i);
//        size += snprintf(NULL, 0, 
//            "{\"pan\":\"%c\",\"onT\":%ld,\"offT\":%ld,\"pwr\":%u,\"pwrC\":%.2f}%s", 
//            session.pan,  
//            session.onT,  
//            session.offT, 
//            POWER_LEVEL[eCooker.numberOfPlates-1][session.pwr],
//            ((float)(session.offT - session.onT) * POWER_LEVEL[eCooker.numberOfPlates-1][session.pwr]) / 3600, 
//            (i < Emulated_EEPROM_Read_Cooking_Session_Num() - 1) ? "," : "" 
//        );
//    }

//    size += snprintf(NULL, 0, "]}");

//    char *payload = (char *)malloc(size + 1);

//    if (payload == NULL) {
//        return false;
//    }

//    int offset = snprintf(payload, size + 1, 
//        "{\"devID\":{\"sn\":\"%u\",\"FW\":\"%s\"},\"ts\":%d,\"stat\":{\"Vg\":%u,\"Ag\":%.1f,\"BatV\":%s,\"Pg\":%.2f}",
//        Emulated_EEPROM_Read_Serial_ID(),    
//        globalPayload.devID.FW, 
//        getEpochTimeRTC(),          
//        globalPayload.stat.Vg,   
//        globalPayload.stat.Ag,   
//        batvStr, 
//        Pg/3600
//    );

//    offset += snprintf(payload + offset, size + 1 - offset, ",\"Cook\":[");
//    for (int i = 0; i < Emulated_EEPROM_Read_Cooking_Session_Num(); i++) {
//        CookSession session = Emulated_EEPROM_Read_Cook_Session(i);
//        offset += snprintf(payload + offset, size + 1 - offset, 
//            "{\"pan\":\"%c\",\"onT\":%ld,\"offT\":%ld,\"pwr\":%u,\"pwrC\":%.2f}%s", 
//            session.pan, 
//            session.onT, 
//            session.offT, 
//            POWER_LEVEL[eCooker.numberOfPlates-1][session.pwr],   
//            ((float)(session.offT - session.onT) * POWER_LEVEL[eCooker.numberOfPlates-1][session.pwr]) / 3600, 
//            (i < Emulated_EEPROM_Read_Cooking_Session_Num() - 1) ? "," : ""  
//        );
//    }

//    snprintf(payload + offset, size + 1 - offset, "]}\r\n");
//    
//    char command[30];
//    snprintf(command, sizeof(command), "AT+CMQTTPAYLOAD=0,%d", size);
//                        
//    sendToGSMAndPrintResponse(HT_USART1, "AT+CMQTTTOPIC=0,25",">");
//    sendToGSMAndPrintResponse(HT_USART1, "usage-raw-data-topic-prod","OK");
//    sendToGSMAndPrintResponse(HT_USART1, command,">");
//    sendToGSMAndPrintResponse(HT_USART1, payload,"OK");
//    sendToGSMAndPrintResponse(HT_USART1, "AT+CMQTTPUB=0,1,60","OK");
//    
//    free(payload);
//    Emulated_EEPROM_Erase_All_Cook_Sessions();
//		
//		return true;
//}

//void sendCookingSessionsChunk(int offset) {
//    int totalSessions = Emulated_EEPROM_Read_Cooking_Session_Num();
//    if (offset >= totalSessions) return;

//    int chunkSize = (totalSessions - offset >= 2) ? 2 : (totalSessions - offset);
//    size_t totalCookingTime = 0;

//    for (int i = 0; i < chunkSize; i++) {
//        CookSession session = Emulated_EEPROM_Read_Cook_Session(offset + i);
//        totalCookingTime += (session.offT - session.onT);
//    }

//    float Pg = globalPayload.stat.Ag * globalPayload.stat.Vg * totalCookingTime;

//    char batvStr[6]; // Enough for "4.20\0" or "\"NA\"\0"
//    if (globalPayload.stat.BatV >= 0.0f && globalPayload.stat.BatV <= 4.2f) {
//        snprintf(batvStr, sizeof(batvStr), "%.2f", globalPayload.stat.BatV);
//    } else {
//        strncpy(batvStr, "\"NA\"", sizeof(batvStr));
//        batvStr[sizeof(batvStr) - 1] = '\0';
//    }

//    char cookPayload[256];  // Adjust size based on real worst-case estimates
//    int payloadOffset = snprintf(cookPayload, sizeof(cookPayload),
//        "{\"devID\":{\"sn\":\"%u\",\"FW\":\"%s\"},\"ts\":%d,\"stat\":{\"Vg\":%u,\"Ag\":%.1f,\"BatV\":%s,\"Pg\":%.2f},\"Cook\":[",
//        Emulated_EEPROM_Read_Serial_ID(),
//        globalPayload.devID.FW,
//        getEpochTimeRTC(),
//        globalPayload.stat.Vg,
//        globalPayload.stat.Ag,
//        batvStr,
//        Pg / 3600.0f
//    );

//    for (int i = 0; i < chunkSize; i++) {
//        CookSession session = Emulated_EEPROM_Read_Cook_Session(offset + i);
//        payloadOffset += snprintf(cookPayload + payloadOffset, sizeof(cookPayload) - payloadOffset,
//            "{\"pan\":\"%c\",\"onT\":%ld,\"offT\":%ld,\"pwr\":%u,\"pwrC\":%.2f}%s",
//            session.pan,
//            session.onT,
//            session.offT,
//            POWER_LEVEL[eCooker.numberOfPlates - 1][session.pwr],
//            ((float)(session.offT - session.onT) * POWER_LEVEL[eCooker.numberOfPlates - 1][session.pwr]) / 3600.0f,
//            (i < chunkSize - 1) ? "," : ""
//        );
//    }

//    snprintf(cookPayload + payloadOffset, sizeof(cookPayload) - payloadOffset, "]}\r\n");

//    char command[40];
//    snprintf(command, sizeof(command), "AT+CMQTTPAYLOAD=0,%d", strlen(cookPayload));

//    sendToGSMAndPrintResponse(HT_USART1, "AT+CMQTTTOPIC=0,25", ">");
//    sendToGSMAndPrintResponse(HT_USART1, "usage-raw-data-topic-prod", "OK");
//    sendToGSMAndPrintResponse(HT_USART1, command, ">");
//    sendToGSMAndPrintResponse(HT_USART1, cookPayload, "OK");
//    sendToGSMAndPrintResponse(HT_USART1, "AT+CMQTTPUB=0,1,60", "OK");
//}


//*******************************************************************************************************************************

// Accurate energy using averaged Ag/Vg over a duration (Wh).
//static inline uint64_t session_seconds(long onT, long offT) {
//    return (offT > onT) ? (uint64_t)(offT - onT) : 0ULL;
//}
//static inline double energy_wh_from_avg(double ag_avg, double vg_avg, uint64_t secs) {
//    return (ag_avg * vg_avg) * ((double)secs / 3600.0);
//}

// Accurate energy using measured average power (Wh).
static inline uint64_t secs_between(long onT, long offT) {
  return (offT > onT) ? (uint64_t)(offT - onT) : 0ULL;
}

static inline uint32_t clamped_session_secs(long onT, long offT) {
  uint64_t span = secs_between(onT, offT);
  return (span > MAX_SESSION_DURATION_SEC) ? MAX_SESSION_DURATION_SEC : (uint32_t)span;
}
//static inline double energy_wh_from_avgP(double avgP_watts, uint64_t secs) {
//  return avgP_watts * ((double)secs / 3600.0);
//}

// Union of two intervals (for 2-session chunks).
//static inline uint64_t union_secs2(long on1, long off1, long on2, long off2) {
//  uint64_t s1 = secs_between(on1, off1);
//  uint64_t s2 = secs_between(on2, off2);
//  long start_max = (on1 > on2) ? on1 : on2;
//  long end_min   = (off1 < off2) ? off1 : off2;
//  uint64_t overlap = (end_min > start_max) ? (uint64_t)(end_min - start_max) : 0ULL;
//  return s1 + s2 - overlap;
//}

// Union of N (chronological) sessions across EEPROM.
static uint64_t union_seconds_all_sessions(void) {
  int n = Emulated_EEPROM_Read_Cooking_Session_Num();
  if (n <= 0) return 0ULL;

  CookSession first = Emulated_EEPROM_Read_Cook_Session(0);
  long cur_on  = first.onT;
  long cur_off = first.offT;
  uint64_t total = 0ULL;

  for (int i = 1; i < n; i++) {
    CookSession s = Emulated_EEPROM_Read_Cook_Session(i);
    if (s.onT <= cur_off) {
      // Overlaps / touches current union range: extend it
      if (s.offT > cur_off) cur_off = s.offT;
    } else {
      // Disjoint: close current range and start a new one
      total += secs_between(cur_on, cur_off);
      cur_on  = s.onT;
      cur_off = s.offT;
    }
  }
  total += secs_between(cur_on, cur_off);
  return total;
}

bool sendRetryDetails(void) {
    UART0_reset_tx_buffer(true);
    uint32_t serial = Emulated_EEPROM_Read_Serial_ID();

    char payload[160];
    int written = snprintf(payload, sizeof(payload),
        "{\"devID\":{\"sn\":\"%u\"},\"ts\":%lu,\"retry\":%u}",
        (unsigned int)serial,
        (unsigned long)getEpochTimeRTC(),
        (unsigned int)connRetryCount);
    if (written <= 0 || written >= (int)sizeof(payload)) {
        return false;
    }

    char command[40];
    snprintf(command, sizeof(command), "AT+CMQTTPAYLOAD=0,%d", written);

    sendToGSM("AT+CMQTTTOPIC=0,20");
    sendToGSM("device-retry-topic");
    sendToGSM(command);
    sendToGSM(payload);
    sendToGSM("AT+CMQTTPUB=0,1,60");

    return true;
}

bool sendCookingSessions(void){
    // Use the chunked sender (heap-free) to avoid allocator hardfaults.
    if (Emulated_EEPROM_Read_Cooking_Session_Num() == 0) {
        return false;
    }
    payloadOffset = 0;
    payloadDelay();
    return true;
}


bool sendCookingSessionsAggregated(void){
    uint64_t agg_mid = FNV1A64_SEED;

    if (aux_pub_kind != AUX_PUB_NONE) {
        return false;
    }
    UART0_reset_tx_buffer(true);
    UART0_ClearRxBuffer();
    (void)union_seconds_all_sessions(); // retained call; result not used but kept for parity

    int count = Emulated_EEPROM_Read_Cooking_Session_Num();
    uint64_t sum_secs = 0;
    double sum_pwr_w = 0.0;
    double sum_pwrC_Wh = 0.0;
    double PgWh_total = 0.0;

    int included_count = 0;

    g_essential_sent_count = (uint16_t)((count > 0) ? count : 0);
    for (int i = 0; i < count; i++) {
        CookSession s = Emulated_EEPROM_Read_Cook_Session(i);

        if (s.pan == COOK_AGG_PAN) {
            /* store-full aggregate record: add its totals as they are */
            uint32_t c, secs; double w, e, p;
            cookRecordTotals(&s, &c, &secs, &w, &e, &p);
            sum_secs += (uint64_t)secs;
            sum_pwr_w += w;
            sum_pwrC_Wh += e;
            PgWh_total += p;
            agg_mid = fnv1a64_le(agg_mid, cookAggMid(&s), 8);
            included_count += (int)c;
            continue;
        }

        /* 1.1.4 fix: every stored session is counted, as in the "Cook" chunk path. Before, s.pwr indexed
         * POWER_LEVEL unchecked (a level above 10 read unrelated flash as watts) and a session whose
         * energy came out above the cap was skipped, yet the ack still erased it: count 2 of 17 stored.
         * cookRecordTotals() guards the level and clamps the energy to the cap instead of dropping it. */
        if (!cookRecordValid(&s)) {
            continue;
        }
        {
            uint32_t c, secs; double w, e, p;
            cookRecordTotals(&s, &c, &secs, &w, &e, &p);
            sum_secs    += (uint64_t)secs;
            sum_pwr_w   += w;
            sum_pwrC_Wh += e;
            PgWh_total  += p;
            agg_mid = fnv1a64_le(agg_mid, cookSessionMid(&s, (uint16_t)w), 8);
            included_count += (int)c;
        }
    }

    double avg_pwr_w = (included_count > 0) ? (sum_pwr_w / (double)included_count) : 0.0;

    char payload[256];
    int written = snprintf(payload, sizeof(payload),
        "{\"devID\":{\"sn\":\"%u\",\"FW\":\"%s\"},\"ts\":%lu,\"mid\":\"%llu\","
        "\"CookAgg\":{\"count\":%d,\"avgPwrW\":%.2f,\"totalSecs\":%llu,\"pwrC\":%.2f,\"PgWh\":%.2f}}",
        Emulated_EEPROM_Read_Serial_ID(),
        globalPayload.devID.FW ? globalPayload.devID.FW : "",
        (unsigned long)getEpochTimeRTC(),
        (unsigned long long)agg_mid,
        included_count,
        avg_pwr_w,
        (unsigned long long)sum_secs,
        sum_pwrC_Wh,
        PgWh_total);
    if (written <= 0 || written >= (int)sizeof(payload)) {
        return false;
    }

    /* 1.1.4 safe upload: if the newest record is the store-full aggregate, keep a copy so that sessions
     * folded into it while this publish waits are not erased with it. */
    g_sent_is_agg = false;
    if (count > 0) {
        CookSession last;
        /* D-16: only the journal aggregate; a stray 'A' record in the store is deleted by index */
        if (Emulated_EEPROM_Read_Aggregate(&last)) {
            g_sent_agg = last;
            g_sent_is_agg = true;
            g_cook_chunk_start = (uint16_t)(count - 1);
        }
    }
    MQTT_CheckPublishCook();
    if (!publishCookMQTT(payload, written)) {
        g_check_cook_publish = false;
        g_cook_chunk_size = 0;
        g_sent_is_agg = false;
        return false;
    }

    return true;
}


/* 1.1.4: upload is newest-first (LIFO). The chunk is the last num_cooking_blocks records in flash,
 * listed newest to oldest. If the newest record is the store-full aggregate it is sent alone in the
 * essential ("CookAgg") format, after which normal chunks continue. "offset" is no longer used. */
void sendCookingSessionsChunk(int offset) {
    // Build payload without heap allocations to avoid allocator hardfaults.
    (void)offset;
    if (aux_pub_kind != AUX_PUB_NONE) {
        return;
    }
    UART0_reset_tx_buffer(true);
    int totalSessions = Emulated_EEPROM_Read_Cooking_Session_Num();
		if (totalSessions <= 0) return;

    /* A record that is not a session or the aggregate (erased or damaged slot, for example after a
     * power cut during a flash update) cannot be published: drop it so the upload cannot stall on it. */
    CookSession newest = Emulated_EEPROM_Read_Cook_Session(totalSessions - 1);
    for (int guard = 0; guard < 64 && !cookRecordValid(&newest); guard++) {
        if (Emulated_EEPROM_Delete_Cook_Sessions_Range((uint32_t)(totalSessions - 1), 1) != SUCCESS) {
            return;
        }
        totalSessions--;
        if (totalSessions <= 0) {
            g_cook_chunk_size = 0;
            return;
        }
        newest = Emulated_EEPROM_Read_Cook_Session(totalSessions - 1);
    }
    if (!cookRecordValid(&newest)) return;

    int chunkSize = (totalSessions >= g_params.num_cooking_blocks)
                        ? g_params.num_cooking_blocks
                        : totalSessions;
    if (chunkSize < 1) {
        chunkSize = 1;
    }
    /* Only the run of normal sessions at the newest end goes into one "Cook" message. */
    for (int k = 1; k < chunkSize; k++) {
        CookSession r = Emulated_EEPROM_Read_Cook_Session(totalSessions - 1 - k);
        if (!cookRecordValid(&r) || r.pan == COOK_AGG_PAN) {
            chunkSize = k;
            break;
        }
    }
    int start = totalSessions - chunkSize;
    char buf[1024];
    int written;

    if (newest.pan == COOK_AGG_PAN) {
        chunkSize = 1;
        start = totalSessions - 1;
        written = snprintf(buf, sizeof(buf),
            "{\"devID\":{\"sn\":\"%u\",\"FW\":\"%s\"},\"ts\":%lu,\"mid\":\"%llu\","
            "\"CookAgg\":{\"count\":%lu,\"avgPwrW\":%.2f,\"totalSecs\":%lu,\"pwrC\":%.2f,\"PgWh\":%.2f}}",
            Emulated_EEPROM_Read_Serial_ID(),
            globalPayload.devID.FW ? globalPayload.devID.FW : "",
            (unsigned long)getEpochTimeRTC(),
            (unsigned long long)cookAggMid(&newest),
            (unsigned long)newest.offT,
            (double)newest.pwr,
            (unsigned long)newest.onT,
            (double)newest.Ag,
            (double)newest.Vg);
        if (written <= 0 || written >= (int)sizeof(buf)) return;
        g_sent_agg = newest;
        g_sent_is_agg = Emulated_EEPROM_Read_Aggregate(&g_sent_agg) ? true : false;   /* D-16: see above */
    } else {
        g_sent_is_agg = false;

        /* mid of the chunk: each session's mid, 8 bytes each, newest first (the order in "Cook"). */
        uint64_t chunk_mid = FNV1A64_SEED;
        for (int i = chunkSize - 1; i >= 0; i--) {
            CookSession s = Emulated_EEPROM_Read_Cook_Session(start + i);
            uint16_t idx = (s.pwr <= 10U) ? s.pwr : 0U;
            chunk_mid = fnv1a64_le(chunk_mid,
                cookSessionMid(&s, POWER_LEVEL[eCooker.numberOfPlates - 1][idx]), 8);
        }

        written = snprintf(buf, sizeof(buf),
            "{\"devID\":{\"sn\":\"%u\",\"FW\":\"%s\"},\"ts\":%lu,\"mid\":\"%llu\",\"Cook\":[",
            Emulated_EEPROM_Read_Serial_ID(),
            globalPayload.devID.FW ? globalPayload.devID.FW : "",
            (unsigned long)getEpochTimeRTC(),
            (unsigned long long)chunk_mid);
        if (written <= 0 || written >= (int)sizeof(buf)) return;

        for (int i = chunkSize - 1; i >= 0; i--) {
            CookSession s = Emulated_EEPROM_Read_Cook_Session(start + i);
            uint16_t idx = (s.pwr <= 10U) ? s.pwr : 0U;

            uint32_t session_secs = clamped_session_secs(s.onT, s.offT);

            double Pg = ((double)s.Ag * (double)s.Vg * (double)session_secs) / 3600.0;

            float pwr_wh = ((float)session_secs *
                            POWER_LEVEL[eCooker.numberOfPlates - 1][idx]) / 3600.0f;
            float max_pwr_wh = (eCooker.numberOfPlates == SINGLE_STOVE) ? 3200.0f : 3300.0f;
            if (pwr_wh > max_pwr_wh) {
                pwr_wh = max_pwr_wh;
            }

            int remain = (int)sizeof(buf) - written;
            if (remain <= 0) return;

            int n = snprintf(buf + written, remain,
                "{\"pan\":\"%c\",\"onT\":%ld,\"offT\":%ld,\"pwr\":%u,\"pwrC\":%.2f,\"Pg\":%.2f}%s",
                s.pan,
                s.onT,
                s.offT,
                POWER_LEVEL[eCooker.numberOfPlates - 1][idx],
                pwr_wh,
                Pg,
                (i > 0) ? "," : "");
            if (n <= 0 || n >= remain) return;
            written += n;
        }

        if (written + 2 >= (int)sizeof(buf)) return;
        buf[written++] = ']';
        buf[written++] = '}';
        buf[written] = '\0';
    }

    g_cook_chunk_start = (uint16_t)start;
    g_cook_chunk_size = (uint16_t)chunkSize;
    DLOG(DC_COOK, "upload %s #%d..#%d (%d) of %d", g_sent_is_agg ? "agg" : "chunk", start,
         start + chunkSize - 1, chunkSize, totalSessions);
    MQTT_CheckPublishCook();
    if (!publishCookMQTT(buf, written)) {
        g_check_cook_publish = false;
        g_cook_chunk_size = 0;
    }
}




//*******************************************************************************************************************************

/* Returns true when the error publish was started. The queued errors are removed only when its
 * +CMQTTPUB: 0,0 arrives (auxPubCheck); on a failed publish they stay queued and are sent again. */
bool sendMultipleErrorPayload(void) {
    errC local[MAX_ERRC];
    size_t local_nerr;
    uint32_t serial;

    if (mqttPubWaiting()) {
        return false;
    }
	  UART0_reset_tx_buffer(true);
	  __disable_irq();
    if (globalPayload.errC == NULL || nerr == 0) {
        __enable_irq();
        return false;
    }
    local_nerr = (nerr > MAX_ERRC) ? MAX_ERRC : nerr;
    /* 1.1.4 mid: a resend after a failed or unconfirmed publish carries the same entries. */
    if (err_batch_n != 0U && err_batch_n <= local_nerr) {
        local_nerr = err_batch_n;
        DLOG(DC_MQTT, "errors resend n=%u (same mid)", (unsigned int)local_nerr);
    } else {
        err_batch_n = (uint8_t)local_nerr;
        DLOG(DC_MQTT, "errors new n=%u", (unsigned int)local_nerr);
    }
    memcpy(local, globalPayload.errC, local_nerr * sizeof(errC));
    __enable_irq();
		serial = Emulated_EEPROM_Read_Serial_ID();

    char payload[768];
    int written = snprintf(payload, sizeof(payload),
        "{\"devID\":{\"sn\":\"%u\"},\"mid\":\"%llu\",\"errC\":[",
        (unsigned int)serial,
        (unsigned long long)errMid(local, (uint8_t)local_nerr));
    if (written <= 0 || written >= (int)sizeof(payload)) {
        return false;
    }

    for (size_t i = 0; i < local_nerr; i++) {
        int remain = (int)sizeof(payload) - written;
        if (remain <= 0) return false;
        int n = snprintf(payload + written, remain,
            "{\"ts\":\"%ld\",\"err\":\"%d\"}%s",
            local[i].ts,
            local[i].err,
            (i < local_nerr - 1) ? "," : "");
        if (n <= 0 || n >= remain) {
            return false;
        }
        written += n;
    }

    if (written + 2 >= (int)sizeof(payload)) {
        return false;
    }
    payload[written++] = ']';
    payload[written++] = '}';
    payload[written] = '\0';

    sendToGSMAndPrintResponse(HT_USART1,"AT", "OK");
    if (!publishMQTTWithRetry(payload, written)) {
        return false; // publish command could not be written; errors stay queued
    }

    err_sent_n = (uint8_t)local_nerr;
    mqttAuxPubBegin(AUX_PUB_ERR, pub_seq_mark);
		return true;
}

bool connRun = false;
bool startUpPending = true;

void sendPayload(void){
	if (currentState == STATE_FACTORY) {
		return;
	}
	// Guard: Cap cooking time monitor values at 7200 seconds before sending payload
	if (cookingTimeMonitor.left_seconds > 7200U) {
		cookingTimeMonitor.left_seconds = 7200U;
	}
	if (cookingTimeMonitor.right_seconds > 7200U) {
		cookingTimeMonitor.right_seconds = 7200U;
	}
	
	if (cook_upload_stopped && !cookPublishBusy() &&
			(device_time - cook_upload_stop_devt) >= cook_upload_backoff_s) {
		cook_upload_stopped = false;
		payloadSent = false;
	}

	switch(g_params.conn_strategy){
		case CONN_ALWAYS_ON:
		case CONN_ON_DEMAND:
				/* 1.1.4 (ESS-01/02, decision 2026-12-17): numCookBlock is the chunk size of "all" mode. One CookAgg
				 * covers every stored block, so essential mode sends as soon as one is stored, like "once" does. */
				if (g_params.send_cooking_sessions &&
					 Emulated_EEPROM_Read_Cooking_Session_Num() >=
						((g_params.payload_mode == PAYLOAD_ESSENTIAL) ? 1 : g_params.num_cooking_blocks) &&
					 /* 1.1.4: any payload mode uploads only while the stove is on (Idle / Cooking / Error) */
					 cookUploadStateOk() && !cook_upload_stopped &&
						!payloadSent && !mqttPubWaiting() && currentConnState == CONNECTED) {
						payloadSent = true;
						switch(g_params.payload_mode)
						{
							case PAYLOAD_ALL:
								payloadDelay();
								break;
							case PAYLOAD_ESSENTIAL:
								if (!sendCookingSessionsAggregated()) {
									cookPublishFailed(COOK_FAIL_NOT_WRITTEN);
								}
								break;
						}
						
						
				}

				/* Errors stay queued until their +CMQTTPUB: 0,0; after a failed publish wait before retrying. */
				if (!cookPublishBusy() &&
						g_params.send_error_payloads &&
						nerr >= 3 && currentConnState == CONNECTED && errAttemptAllowed()) {
						err_last_attempt_devt = device_time;
						(void)sendMultipleErrorPayload();
				}

				/* First meta each boot / every metaIntervalS — piggyback only; never open MQTT for meta alone.
				 * If due while stove off / disconnected, wait until next natural session.
				 * The meta timer advances in auxPubCheck() when +CMQTTPUB: 0,0 arrives, not here. */
				if (metaPayloadDue() && currentConnState == CONNECTED &&
						!cookPublishBusy() && metaAttemptAllowed()) {
						last_meta_attempt_devt = device_time;
						(void)send24Hrs();
				}
		break;
		case CONN_ONCE:
				switch (payloadState) {
						case PAYLOAD_IDLE:
								/* 1.1.4: the day's sequence starts as soon as the day's connection is up, whether
								 * or not meta is due (meta is sent in it only if due). */
								if (currentConnState == CONNECTED) {
											meta_attempt_done = false;
											once_drained = false;
											payloadState = PAYLOAD_SEND_24HRS;
								}
								break;

						case PAYLOAD_SEND_24HRS:
								if (cookPublishBusy()) {
										break; /* a publish is in flight, including the meta itself */
								}
								if (meta_attempt_done || !metaPayloadDue() || !metaAttemptAllowed()) {
										/* Meta acked, or its attempt failed, or it is backing off: carry on with
										 * errors and sessions. A failed meta stays due and goes with a later session. */
										meta_attempt_done = false;
										startUpPending = false;
										payloadState = PAYLOAD_SEND_ERRORS;
										break;
								}
								last_meta_attempt_devt = device_time;
								if (!send24Hrs()) {
										if (currentConnState != CONNECTED) {
												/* Lost link — reconnect and retry; do not advance interval. */
												payloadState = PAYLOAD_IDLE;
												connRun = false;
										} else {
												meta_attempt_done = true;
										}
								}
								break;

						case PAYLOAD_SEND_ERRORS:
								if (cookPublishBusy()) {
									break;
								}
								if (nerr > 0 && errAttemptAllowed()) {
									err_last_attempt_devt = device_time;
									(void)sendMultipleErrorPayload();
								}
								payloadState = PAYLOAD_SEND_SESSIONS;
								payloadSent = false;
								break;

						case PAYLOAD_SEND_SESSIONS:
								if (currentConnState != CONNECTED && !cookPublishBusy()) {
									payloadState = PAYLOAD_DONE;   /* link lost: sessions wait in flash */
									connRun = false;
									break;
								}
								if (!cookUploadStateOk() && !cookPublishBusy()) {
									/* 1.1.4: stove went off: no upload now; sessions wait for the next connection. */
									payloadState = PAYLOAD_DONE;
								}
								else if (!cookUploadStateOk()) {
									/* a publish already written finishes first */
								}
								else if (Emulated_EEPROM_Read_Cooking_Session_Num() > 0) {
									if (cook_upload_stopped) {
										if (!cookPublishBusy()) {
											payloadState = PAYLOAD_DONE;   /* publishes failing: not done for today */
										}
									}
									else if (!payloadSent && !cookPublishBusy()) {
										if (g_params.payload_mode == PAYLOAD_ESSENTIAL) {
											payloadSent = true;
											if (!sendCookingSessionsAggregated()) {
												cookPublishFailed(COOK_FAIL_NOT_WRITTEN);
											}
										} else {
											payloadDelay();
										}
									}
								}
								else if (!cookPublishBusy()) {
									once_drained = true;               /* every stored block sent: the day's upload is complete */
									onceMarkDone();
									payloadState = PAYLOAD_DONE;
								}
								connRun = false;
								break;

						case PAYLOAD_DONE:
								if (mqttPubWaiting()) {
									break;
								}
								if (once_drained && currentConnState == CONNECTED &&
										(currentState == STATE_IDLE || currentState == STATE_COOKING || currentState == STATE_ERROR)) {
									break;   /* 1.1.4: day's upload done; keep the link for commands until stove OFF */
								}
								if (currentConnState == CONNECTED) {
									mqttFullTeardown();
								}
								once_drained = false;
								payloadState = PAYLOAD_IDLE;
								break;
				}
				break;

	}
}
uint32_t nconn = 0;
static uint32_t mqtt_connect_wait_devt = 0;
static uint32_t mqtt_connect_t0 = 0;

ConnState currentConnState = DISCONNECTED;

void enterConnState(ConnState state) {
    if (currentConnState != state) {
        DLOG(DC_MQTT, "conn %s -> %s", connStateName((int)currentConnState), connStateName((int)state));
    }
    currentConnState = state;
    switch (state) {
        case NETWORK_INIT:
            networkInitRestart();
            break;
        case NETWORK_READY:
            break;
        case CONNECTED:
					connRetryCount = 0;
					mqtt_connect_wait_devt = 0;
					if (!mqttConnectAllowed()) {
						mqtt_service_started = false;
						isSubscribedTopic = false;
						currentConnState = (currentState == STATE_FACTORY) ? DISCONNECTED : NETWORK_READY;
						DLOGW(DC_MQTT, "connected but not allowed now, conn %s", connStateName((int)currentConnState));
						break;
					}
					handleSyncLED(LED_STEADY, 'g');
					subscribeTopic();
            break;
        case DISCONNECTED:
						isSubscribedTopic = false;
						mqtt_connect_wait_devt = 0;
            break;
				case CONNECTING:
						mqtt_connect_wait_devt = device_time;
						mqtt_connect_t0 = device_time;
            break;
        case DISCONNECTING:
            break;
    }
}

void handleConnect(ConnEvent event) {
    if (currentState == STATE_FACTORY) {
        return;
    }
    switch (currentConnState) {
        case DISCONNECTED:
            /* Cellular NETWORK_INIT is independent of stove state. */
            if (event == CONNECT && isGSMpoweredUp()) {
                enterConnState(NETWORK_INIT);
            }
            break;

        case NETWORK_INIT:
            if (event == DISCONNECT) {
                networkInitRestart();
                enterConnState(DISCONNECTED);
            }
            break;

        case NETWORK_READY:
            if (event == CONNECT && mqttConnectAllowed()) {
                enterConnState(CONNECTING);
                connect();
            } else if (event == DISCONNECT) {
                enterConnState(DISCONNECTED);
            }
            break;

        case CONNECTING:
            if (event == CONNECT) {
            } else if (event == DISCONNECT) {
                enterConnState(DISCONNECTED);
            }
            break;

        case CONNECTED:
            if (event == DISCONNECT) {
                enterConnState(DISCONNECTING);
                gracefulDisconnect();
            }
            break;

        case DISCONNECTING:
            if (event == DISCONNECT) {
            } else if (event == CONNECT) {
            }
            break;
    }
}

void connect(void){
    /* Hard gate: never start MQTT while stove is off or in factory. */
    if (currentState == STATE_ONOFF || onceBlocksConnect()) {
        enterConnState(NETWORK_READY);
        return;
    }
    if (currentState == STATE_FACTORY) {
        enterConnState(DISCONNECTED);
        return;
    }

    isSubscribedTopic = false;
    nconn++;
    DLOG(DC_MQTT, "connect #%u ka=%d ps=%d %s", (unsigned int)nconn, g_params.keep_alive_s,
         g_params.persistent_flag, mqtt_service_started ? "(service up)" : "(full setup)");
    char accqCmd[64];
    sprintf(accqCmd, "AT+CMQTTACCQ=0,\"%u\",1", (unsigned int)Emulated_EEPROM_Read_Serial_ID());

    int ka = g_params.keep_alive_s;
    if (ka < 10)      ka = 10;
    if (ka > 1200)   ka = 1200;
	
		int ps = g_params.persistent_flag;
    if (ps <= 0)   ps = 0;
    if (ps >= 1)   ps = 1;

    char connectCmd[128];
    snprintf(connectCmd, sizeof(connectCmd),
             "AT+CMQTTCONNECT=0,\"tcp://a3b6socfqdtpq4-ats.iot.ap-southeast-1.amazonaws.com:8883\",%d,%d",
             ka, ps);
		keep_alive_changed = false;
		persistent_flag_changed = false;

	/* Drop stale URCs so checkMQTTConnection cannot re-enter NETWORK_INIT mid-connect. */
		UART0_ClearRxBuffer();

		/* 1.1.4: SMS are stored in the modem and read in PDU mode by smsCommandService(). Text-mode
		 * direct delivery (CMGF=1, CNMI=2,2) put SMS text on the UART, where '{...}' parsed as an MQTT command. */
		sendToGSM("AT+CMGF=0");
		sendToGSM("AT+CNMI=2,0,0,0,0");

    if (!mqtt_service_started) {
        sendToGSM("AT+CMQTTDISC=0");
        sendToGSM("AT+CMQTTREL=0");
        sendToGSM("AT+CMQTTSTOP");
				Systick_Delay_us(100000);  /* 100ms for cleanup */
	
				gsmApplyA7682eUpstreamTcpMssClamp();
			
        sendToGSM("AT+CSSLCFG=\"sslversion\",0,4");
        sendToGSM("AT+CSSLCFG=\"authmode\",0,2");
        sendToGSM("AT+CSSLCFG=\"cacert\",0,\"cacert.pem\"");
        sendToGSM("AT+CSSLCFG=\"clientcert\",0,\"clientcert.pem\"");
        sendToGSM("AT+CSSLCFG=\"clientkey\",0,\"clientkey.pem\"");
			
				sendToGSM("AT+CSSLCFG=\"ignorertctime\",0,1");
				sendToGSM("AT+CSSLCFG=\"enableSNI\",0,1");
				Systick_Delay_us(50000);  /* 50ms for TLS config */

        sendToGSM("AT+CMQTTSTART");
				Systick_Delay_us(100000);  /* 100ms for MQTT init */

        sendToGSM(accqCmd);
        sendToGSM("AT+CMQTTCFG=\"checkUTF8\",0,0");
        sendToGSM("AT+CMQTTCFG=\"version\",0,4");
        sendToGSM("AT+CMQTTSSLCFG=0,0");
				Systick_Delay_us(50000);  /* 50ms before connect */
        mqtt_service_started = true;
    }

	/* Drop setup OK spam so +CMQTTCONNECT URC is not lost when the RX ring fills. */
		UART0_ClearRxBuffer();
    sendToGSM(connectCmd);

    // connDelay(); // if you still use this
}


void addCookSession(char pan, long onT, long offT, uint16_t pwr) {
		//functionStatus = 71;
    Cook *tmp = (Cook *)realloc(globalPayload.Cook, (ncook + 1) * sizeof(Cook));
    if (tmp == NULL) {
        return;
    }
    globalPayload.Cook = tmp;

    globalPayload.Cook[ncook].pan = pan;
    globalPayload.Cook[ncook].onT = onT;
    globalPayload.Cook[ncook].offT = offT;
    globalPayload.Cook[ncook].pwr = pwr;
		
    globalPayload.Cook[ncook].PwrC = ((float)(offT - onT) * pwr) / 3600;
	//	printf("Added cooking session: pan=%c, onT=%ld, offT=%ld, pwr=%d, PwrC=%f\nnCook: %d\n",
    //       pan, onT, offT, pwr, globalPayload.Cook[ncook].PwrC,ncook);
    ncook++;
}

void freeCookSessions() {
    if (globalPayload.Cook != NULL) {
        free(globalPayload.Cook); 
        globalPayload.Cook = NULL; 
        ncook = 0;            
//        my_fprintf(HT_USART1,"All cooking sessions freed.\n");
    } else {
//        my_fprintf(HT_USART1,"No cooking sessions to free.\n");
    }
}

void freeErr(){
		if (globalPayload.errC != NULL) {
        free(globalPayload.errC);  
        globalPayload.errC = NULL; 
        nerr = 0;            
        err_batch_n = 0;
//        my_fprintf(HT_USART1,"All errors freed.\n");
    } else {
//        my_fprintf(HT_USART1,"No errors to free.\n");
    }
	
}

#define MAX_ERRC 8

void addErrC(long ts, uint8_t err){
	    if (nerr >= MAX_ERRC) {
	        DLOGW(DC_PWR, "error %d not queued, queue full (%d)", (int)err, (int)MAX_ERRC);
	        return;
	    }
	    errC *tmp = (errC *)realloc(globalPayload.errC, (nerr + 1) * sizeof(errC));
    if (tmp == NULL) {
        return;
    }
    globalPayload.errC = tmp;
    globalPayload.errC[nerr].ts = ts;
    globalPayload.errC[nerr].err = err;
    DLOG(DC_PWR, "error %d queued ts=%ld (%u queued)", (int)err, ts, (unsigned int)(nerr + 1U));		
//		my_fprintf(HT_USART1,"Added error: ts= %l, err= %d\n",ts, err);
    nerr++;
}

#define MAX_RETRY_PUBLISH_RESP 5
#define COOK_PUBLISH_ACK_TIMEOUT_S 65U   /* 1.1.4: was 60; lets the modem's own 60 s result arrive first */
bool g_check_cook_publish = false;
uint32_t g_cook_publish_check_start_time = 0;
uint16_t failed_send_count = 0;

void MQTT_CheckPublishCook(void) {
    if (!g_check_cook_publish) {
        g_cook_publish_check_start_time = device_time;
        cook_pub_seq = gsm_mqtt_pub_seq;
    }
    g_check_cook_publish = true;
    /* The 6s mqttcheck timer must not restart this wait or wipe the start time. */
    mqttcheckTriggered = true;
    mqttcheck_bftm0 = 0;
}

/* 1 = PUBACK, 2 = publish error, 0 = no +CMQTTPUB since this cook AT+CMQTTPUB yet. */
static int cookPubResult(void) {
    uint16_t lines = (uint16_t)(gsm_mqtt_pub_seq - cook_pub_seq);
    if (lines == 0U) {
        return 0;
    }
    if (lines > 1U) {
        return 3;   /* 1.1.4: more than one result line since our publish: cannot tell which is ours */
    }
    return gsm_mqtt_pub_ok ? 1 : 2;
}

static void cookPublishStop(void) {
    cook_upload_backoff_s = COOK_UPLOAD_BACKOFF_S << cook_stops;
    if (cook_stops < COOK_STOPS_DOUBLING_MAX) {
        cook_stops++;
    }
    DLOGW(DC_COOK, "upload stopped, next try in %lu s, %d stored", cook_upload_backoff_s,
          (int)Emulated_EEPROM_Read_Cooking_Session_Num());
    g_check_cook_publish = false;
    g_cook_chunk_size = 0;
    failed_send_count = 0;
    payloadTriggered = true;
    payload_bftm0 = 0;
    payloadSent = true;
    cook_upload_stopped = true;
    cook_upload_stop_devt = device_time;
    cookUploadIdleOff((g_params.conn_strategy == CONN_ON_DEMAND || g_params.conn_strategy == CONN_ONCE) ? TRUE : FALSE);
}

static void cookPublishFailed(uint8_t why) {
    g_check_cook_publish = false;
    g_cook_chunk_size = 0;
    g_sent_is_agg = false;
    g_essential_sent_count = 0;
    failed_send_count++;
    DLOGE(DC_MQTT, "cook %s after %u ms, nothing erased, fail %d of %d",
          (why == COOK_FAIL_NOT_WRITTEN) ? "not written" : (why == COOK_FAIL_ERROR) ? "not confirmed" : "result unknown",
          (unsigned int)(bftm0_ct - pub_t0_ms), (int)failed_send_count, (int)MAX_RETRY_PUBLISH_RESP);
    if (why == COOK_FAIL_UNKNOWN && currentConnState == CONNECTED) {
        /* A late +CMQTTPUB line for this publish could otherwise be taken as the result of the next
         * one and erase records the broker never got. A new MQTT session drops it. */
        mqttSessionReset();
    }
    if (failed_send_count >= MAX_RETRY_PUBLISH_RESP) {
        cookPublishStop();
        return;
    }
    if (!cookUploadStateOk()) {
        /* 1.1.4: stove off: no retry now; the records stay for the next stove-on connection. */
        payloadCancelPending();
        cookUploadIdleOff((g_params.conn_strategy != CONN_ALWAYS_ON) ? TRUE : FALSE);
        return;
    }
    if (g_params.payload_mode == PAYLOAD_ALL) {
        payloadDelay();
    } else if (g_params.payload_mode == PAYLOAD_ESSENTIAL) {
        payloadSent = false;
    }
}

/* 1.1.4 safe upload: end the MQTT session without marking the "once" connection as done. Any result
 * still owed by the modem for an earlier publish is dropped with the session. */
static void mqttSessionReset(void) {
    DLOGW(DC_MQTT, "session reset: an earlier publish result is unknown");
    sendToGSM("AT+CMQTTDISC=0");
    sendToGSM("AT+CMQTTREL=0");
    sendToGSM("AT+CMQTTSTOP");
    Systick_Delay_us(100000);
    UART0_ClearRxBuffer();
    mqtt_service_started = false;
    isSubscribedTopic = false;
    enterConnState(NETWORK_READY);
    if (mqttConnectAllowed()) {
        connDelay(5);
    }
}

/* 1.1.4 safe upload: after our PUBACK, the modem must still report a live MQTT session before
 * anything is erased. No reply, ERROR or no "tcp://" means not confirmed. */
static bool cookAckSessionUp(void) {
    GSMResponse q = GSMsendATCommand("AT+CMQTTCONNECT?");
    if (q.response != NULL && strstr(q.response, "tcp://") != NULL) {
        return true;
    }
    DLOGW(DC_MQTT, "PUBACK seen but no live session reported: not confirmed, nothing erased");
    if (q.success || (q.response != NULL && strstr(q.response, "ERROR") != NULL)) {
        mqttSessionLost();
    }
    return false;
}

static void cookPublishAcked(void) {
    failed_send_count = 0;
    cook_stops = 0U;
    DLOG(DC_MQTT, "puback cook ok %u ms", (unsigned int)(bftm0_ct - pub_t0_ms));
    if (g_params.payload_mode == PAYLOAD_ALL) {
        uint16_t n = g_cook_chunk_size;
        int32_t remaining;
        if (n == 0) {
            cookPublishStop();
            return;
        }
        /* 1.1.4: remove exactly the records that were in the acked payload. Sessions stored while
         * the publish was waiting sit after them and are kept (the delete compacts them down). */
        if (g_sent_is_agg) {
            /* 1.1.4 (D-16): the aggregate is handled by itself, not by index: a session appended during
             * the wait cannot be taken for it. If it grew during the wait the unsent part stays. */
            if (!cookAggKeepRemainder() && Emulated_EEPROM_Delete_Aggregate() != SUCCESS) {
                cookPublishStop();
                return;
            }
        } else if (Emulated_EEPROM_Delete_Cook_Sessions_Range((uint32_t)g_cook_chunk_start, n) != SUCCESS) {
            cookPublishStop();
            return;
        }
        g_sent_is_agg = false;
        g_cook_chunk_size = 0;
        g_check_cook_publish = false;
        remaining = Emulated_EEPROM_Read_Cooking_Session_Num();
        DLOG(DC_COOK, "acked %u record(s) from #%u, left %d", (unsigned int)n, (unsigned int)g_cook_chunk_start, (int)remaining);
        if (remaining > 0 && cookUploadStateOk()) {
            payloadDelay();
        } else {
            payloadOffset = 0;
            payloadSent = false;
            payloadTriggered = true;
            payload_bftm0 = 0;
            payloadState = PAYLOAD_IDLE;
            cookUploadIdleOff(true);
        }
    } else if (g_params.payload_mode == PAYLOAD_ESSENTIAL) {
        /* 1.1.4 safe upload: erase exactly the records the aggregate covered. Sessions stored while it
         * was waiting are kept, and so is anything folded into the store-full aggregate meanwhile.
         * Never a blind full erase. */
        uint16_t n = g_essential_sent_count;
        int32_t now = Emulated_EEPROM_Read_Cooking_Session_Num();
        if (n == 0U || now < (int32_t)n) {
            DLOGE(DC_COOK, "essential acked but store changed (%d < %u): nothing erased", (int)now, (unsigned int)n);
        } else if (g_sent_is_agg) {
            /* 1.1.4 (D-16): the n-1 oldest raw records plus the aggregate were covered. Raw records stored
             * during the wait are newer and are kept; so is anything folded into the aggregate meanwhile. */
            if (n > 1U) {
                (void)Emulated_EEPROM_Delete_Cook_Sessions_Range(0, (uint32_t)(n - 1U));
            }
            if (cookAggKeepRemainder()) {
                DLOG(DC_COOK, "essential acked, %u covered erased, aggregate remainder kept", (unsigned int)(n - 1U));
            } else {
                (void)Emulated_EEPROM_Delete_Aggregate();
                DLOG(DC_COOK, "essential acked, %u covered erased with the aggregate", (unsigned int)(n - 1U));
            }
        } else {
            DLOG(DC_COOK, "essential acked, deleting %u covered of %d", (unsigned int)n, (int)now);
            (void)Emulated_EEPROM_Delete_Cook_Sessions_Range(0, n);
        }
        g_sent_is_agg = false;
        g_essential_sent_count = 0;
        g_check_cook_publish = false;
        g_cook_chunk_size = 0;
        payloadSent = false;
        cookUploadIdleOff((g_params.conn_strategy == CONN_ON_DEMAND || g_params.conn_strategy == CONN_ONCE) ? TRUE : FALSE);
    } else {
        g_check_cook_publish = false;
    }
}

/* 1.1.4: result of the meta / error / command-response publish that is in flight. */
static void auxPubCheck(void) {
    uint8_t kind = aux_pub_kind;
    bool ok;

    if (kind == AUX_PUB_NONE) {
        return;
    }
    if (gsm_mqtt_pub_seq != aux_pub_seq) {
        ok = gsm_mqtt_pub_ok ? true : false;      /* its +CMQTTPUB line arrived */
    } else if ((device_time - aux_pub_devt) > AUX_PUB_TIMEOUT_S) {
        ok = false;                               /* no result at all */
    } else {
        return;
    }
    aux_pub_kind = AUX_PUB_NONE;
    if (kind == AUX_PUB_OTHER) {
        respPubResult(ok);
    }
    if (ok) {
        DLOG(DC_MQTT, "puback %s ok %u ms", auxKindName(kind), (unsigned int)(bftm0_ct - pub_t0_ms));
    } else {
        DLOGE(DC_MQTT, "%s %s", auxKindName(kind),
              (gsm_mqtt_pub_seq != aux_pub_seq) ? "publish error" : "puback timeout 65 s");
        if (gsm_mqtt_pub_seq == aux_pub_seq && currentConnState == CONNECTED) {
            mqttSessionReset();   /* 1.1.4: its late result must not be taken for a cook publish */
        }
    }

    if (kind == AUX_PUB_META) {
        meta_attempt_done = true;
        if (ok) {
            metaMarkSent();
            meta_frozen = false;
            nconn = (nconn >= meta_snap_nconn) ? (nconn - meta_snap_nconn) : 0;
            ntimer = (ntimer >= meta_snap_ntimer) ? (uint16_t)(ntimer - meta_snap_ntimer) : 0;
            nlock = (nlock >= meta_snap_nlock) ? (uint16_t)(nlock - meta_snap_nlock) : 0;
            globalPayload.stat.stvcnt = (globalPayload.stat.stvcnt >= meta_snap_stvcnt)
                ? (globalPayload.stat.stvcnt - meta_snap_stvcnt) : 0;
            meta_retry_s = PUB_RETRY_FIRST_S;
        } else {
            /* Meta stays due. Wait longer before the next attempt so it cannot repeat in a loop. */
            meta_retry_s = (meta_retry_s < PUB_RETRY_SECOND_S) ? PUB_RETRY_SECOND_S : PUB_RETRY_MAX_S;
            DLOGW(DC_MQTT, "meta stays due, retry in %u s", (unsigned int)meta_retry_s);
        }
    } else if (kind == AUX_PUB_ERR) {
        if (ok) {
            /* Remove only the entries that were in the acked payload; newer ones stay queued. */
            __disable_irq();
            if (globalPayload.errC != NULL) {
                if (nerr <= err_sent_n) {
                    free(globalPayload.errC);
                    globalPayload.errC = NULL;
                    nerr = 0;
                } else {
                    memmove(globalPayload.errC, globalPayload.errC + err_sent_n,
                            (nerr - err_sent_n) * sizeof(errC));
                    nerr -= err_sent_n;
                }
            }
            __enable_irq();
            err_retry_s = 0;
            err_batch_n = 0;
        } else {
            err_retry_s = (err_retry_s < PUB_RETRY_SECOND_S) ? PUB_RETRY_SECOND_S : PUB_RETRY_MAX_S;
            DLOGW(DC_MQTT, "errors stay queued, retry in %u s", (unsigned int)err_retry_s);
        }
        err_sent_n = 0;
    }

    /* Stove-off work that main/RTC/Utils skipped because this publish was still waiting.
     * Not during a firmware / modem update, which owns the modem, and not in the middle of the
     * "once" sequence, which tears down by itself in PAYLOAD_DONE. */
    if (currentState == STATE_ONOFF && !cookPublishBusy() &&
        !(g_params.conn_strategy == CONN_ONCE && payloadState != PAYLOAD_IDLE) &&
        !updateAvailable && !fotaAvailable && !updateAnimationActive && !downloadInProgress) {
        /* 1.1.4: essential sessions are no longer sent at stove-off; they wait for the next time the
         * stove is on and connected. */
        cookUploadIdleOff((g_params.conn_strategy != CONN_ALWAYS_ON) ? TRUE : FALSE);
    } else if (kind != AUX_PUB_OTHER) {
        /* Was sent right after the publish command before 1.1.4; now after the result. */
        Deepsleep_Start_Flag = sendToGSMAndPrintResponse(HT_USART1, "AT+CSCLK=2", "OK");
    }
}

void checkMQTTConnection(void) {
    if (currentState == STATE_FACTORY) {
        return;
    }
    auxPubCheck();
    /* 1.1.4: a pu that changed keepAlive or persistentFlag takes effect on the live connection: once
     * nothing is in flight (its response included), reconnect. connect() clears both flags. */
    if ((keep_alive_changed || persistent_flag_changed) && currentConnState == CONNECTED && !cookPublishBusy()) {
        DLOG(DC_MQTT, "ka/ps changed: reconnect to apply");
        mqttFullTeardown();
        connDelay(2);
        return;
    }
    if (g_check_cook_publish) {
        int code = cookPubResult();
        if (code == 1) {
            /* 1.1.4 safe upload: our own PUBACK (QoS >= 1) and the session still up: only then erase. */
            if (cookAckSessionUp()) {
                cookPublishAcked();
            } else {
                cookPublishFailed(COOK_FAIL_ERROR);
            }
            return;
        }
        if (code == 2) {
            cookPublishFailed(COOK_FAIL_ERROR);
            return;
        }
        if (code == 3 ||
            (device_time - g_cook_publish_check_start_time) > COOK_PUBLISH_ACK_TIMEOUT_S) {
            cookPublishFailed(COOK_FAIL_UNKNOWN);
            return;
        }
    }
    /* Snapshot RX ring buffer into a NUL-terminated buffer; strstr() requires it. */
    if (rxd_comm0.cnt == 0) {
        /* URC may have been lost; confirm over AT after connect has had time. */
        if (!g_check_cook_publish &&
            currentConnState == CONNECTING &&
            mqtt_connect_wait_devt != 0 &&
            (device_time - mqtt_connect_wait_devt) >= 5U) {
            mqtt_connect_wait_devt = device_time;
            GSMResponse q = GSMsendATCommand("AT+CMQTTCONNECT?");
            if (q.success && q.response != NULL &&
                strstr(q.response, "tcp://") != NULL) {
                DLOGW(DC_MQTT, "connect URC missed, session found by query");
                enterConnState(CONNECTED);
            } else if ((device_time - mqtt_connect_t0) >= MQTT_CONNECT_TIMEOUT_S) {
                mqttConnectFailed();
            }
        }
        return;
    }
    static char rx_snap[UART0_BUF_SIZE + 1];
    uint16_t n = rxd_comm0.cnt;
    if (n > UART0_BUF_SIZE) n = UART0_BUF_SIZE;
    for (uint16_t i = 0; i < n; i++) {
        uint16_t idx = (rxd_comm0.read_pt + i) % UART0_BUF_SIZE;
        rx_snap[i] = (char)rxd_comm0.buffer[idx];
    }
    rx_snap[n] = '\0';
    const char *rxStr = rx_snap;

    if (strstr(rxStr, "+CMQTTCONNECT: 0,0") != NULL) {
        DLOG(DC_MQTT, "broker accepted connect");
        enterConnState(CONNECTED);
        UART0_ClearRxBuffer();
        return;
    }

    /* 1.1.4: broker or network ended the session. Without this the firmware stays CONNECTED and
     * every publish gets AT+CMQTTTOPIC -> ERROR. */
    if (currentConnState == CONNECTED &&
        (strstr(rxStr, "+CMQTTCONNLOST:") != NULL || strstr(rxStr, "+CMQTTNONET") != NULL)) {
        mqttSessionLost();
        UART0_ClearRxBuffer();
        return;
    }

    /*
     * Fail URC is +CMQTTCONNECT: 0,<err> with err != 0.
     * Do NOT treat AT+CMQTTCONNECT? query lines (+CMQTTCONNECT: 0,"tcp://...")
     * as failures — the old "+CMQTTCONNECT: 0," match falsely re-entered NETWORK_INIT
     * while MQTT connect was still in progress.
     */
    if (currentConnState == CONNECTING) {
        const char *p = rxStr;
        while ((p = strstr(p, "+CMQTTCONNECT: 0,")) != NULL) {
            const char *code = p + 17; /* strlen("+CMQTTCONNECT: 0,") */
            if (code[0] >= '1' && code[0] <= '9') {
                DLOGE(DC_MQTT, "connect refused, code %c%c", code[0], (code[1] >= '0' && code[1] <= '9') ? code[1] : ' ');
                mqttConnectFailed();
                UART0_ClearRxBuffer();
                return;
            }
            p = code;
        }
        /* Make room for a late success URC if setup responses filled the ring. */
        if (rxd_comm0.cnt > (UART0_BUF_SIZE * 3U / 4U)) {
            UART0_ClearRxBuffer();
        }
    }
}

void gracefulDisconnect(void){
		DLOG(DC_MQTT, "disconnect");
		sendToGSM("AT+CMQTTDISC=0");
		isSubscribedTopic = false;
		enterConnState(DISCONNECTED);
}

void mqttFullTeardown(void){
		DLOG(DC_MQTT, "teardown (DISC/REL/STOP)");
		sendToGSM("AT+CMQTTDISC=0");
		sendToGSM("AT+CMQTTREL=0");
		sendToGSM("AT+CMQTTSTOP");
		Systick_Delay_us(100000);
		UART0_ClearRxBuffer();
		mqtt_service_started = false;
		isSubscribedTopic = false;
		/* Keep cellular registration (NETWORK_READY) — do not re-run NETWORK_INIT on turn-off. */
		if (currentState == STATE_FACTORY) {
			enterConnState(DISCONNECTED);
		} else {
			enterConnState(NETWORK_READY);
		}
}

void subscribeSerial(void){
    char formattedCommand[11];           
    snprintf(formattedCommand, sizeof(formattedCommand), "%u", (unsigned int)Emulated_EEPROM_Read_Serial_ID());

    sendToGSM("AT+CMQTTSUBTOPIC=0,9,1");
    sendToGSM(formattedCommand);

    sendToGSM("AT+CMQTTSUB=0");
}

void subscribeTopic(void) {
    GSMResponse res = GSMsendATCommand("AT+CMQTTCONNECT?");
    if (!res.response) {
        isSubscribedTopic = false;
        return;
    }

    if (!isSubscribedTopic && res.success) {
        uint32_t serial = Emulated_EEPROM_Read_Serial_ID();
        char serial_str[11];
        int serial_len = snprintf(serial_str, sizeof(serial_str), "%u", serial);
				static const char at_subtopic_fmt[] = "AT+CMQTTSUBTOPIC=0,%d,1\r";
        static const char at_sub_fmt[]      = "AT+CMQTTSUB=0,%d,1\r";
				char cmd_buf[36];

        snprintf(cmd_buf, sizeof(cmd_buf), at_subtopic_fmt, serial_len);
        sendToGSM(cmd_buf);
        sendToGSMAndPrintResponse(HT_UART0, serial_str, "OK");

        snprintf(cmd_buf, sizeof(cmd_buf), at_sub_fmt, serial_len);
        sendToGSM(cmd_buf);
        sendToGSMAndPrintResponse(HT_UART0, serial_str, "OK");

        isSubscribedTopic = true;
        DLOG(DC_MQTT, "subscribed to %s", serial_str);
    }
}

// Function to get the length of the Serial ID
int get_serial_id_length(void) {
	char serial_id_str[11];
	snprintf(serial_id_str, sizeof(serial_id_str), "%u", (unsigned int)Emulated_EEPROM_Read_Serial_ID());
	return strlen(serial_id_str);
}
    

bool gsmFotaDownload(const char *atCmd) {
    if (atCmd == NULL || atCmd[0] == '\0') {
        return false;
    }

    UART0_ClearRxBuffer();
    sendToGSM(atCmd);

    // Poll for OK/ERROR - the module then manages the download and
    // two automatic reboots entirely on its own. No IAP step needed.
    const char *rxBuf;
    int waitTime = 0;
    const int maxWaitTime  = 15000;
    const int pollInterval = 500;

    while (waitTime < maxWaitTime) {
        BFTM0_Delay_ms(pollInterval);
        waitTime += pollInterval;
        rxBuf = (const char *)rxd_comm0.buffer;
        if (strstr(rxBuf, "OK") || strstr(rxBuf, "ERROR")) {
            break;
        }
    }
    return true;
}

/* 1.1.4: one AT command of the download. Returns as soon as the modem has answered (OK or ERROR), at the
 * latest after max_ms, which is the fixed wait this replaces. The answer stays in rxd_comm0.buffer. */
static void fwAt(const char *cmd, uint16_t max_ms) {
    uint16_t t;
    UART0_ClearRxBuffer();
    sendToGSM(cmd);
    for (t = 0; t < max_ms; t += 20u) {
        BFTM0_Delay_ms(20);
        rxd_comm0.buffer[UART0_BUF_SIZE - 1] = 0;
        if (strstr((const char *)rxd_comm0.buffer, "OK\r") != NULL || strstr((const char *)rxd_comm0.buffer, "ERROR") != NULL) {
            break;
        }
    }
}

/* 1.1.4: store the HTTP body as eCook3_OTA_TEST1.hex and make sure all of it is there.
 * The modem answers OK at once and "+HTTPREADFILE: <err>" when the save has finished; before, the first OK
 * ended the wait and AT+HTTPTERM could cut the save short. Now: wait for that line (60 s), then the size of
 * the file must equal the HTTP length. The size decides; a modem that never prints the line still passes. */
static bool fwSaveDownload(uint32_t http_len) {
    const char *r = NULL;
    uint32_t waited = 0, size = 0;

    UART0_ClearRxBuffer();
    sendToGSM("AT+HTTPREADFILE=\"eCook3_OTA_TEST1.hex\",1");
    while (waited < 60000u && r == NULL) {
        BFTM0_Delay_ms(250);
        waited += 250u;
        rxd_comm0.buffer[UART0_BUF_SIZE - 1] = 0;
        r = strstr((const char *)rxd_comm0.buffer, "+HTTPREADFILE:");
        if (r != NULL && strchr(r, '\n') == NULL) {
            r = NULL;                               /* the line is not complete yet */
        }
    }
    if (r == NULL || strtoul(r + 14, NULL, 10) == 0u) {     /* saved, or no line at all: the size decides */
        size = otaFileSize();
    }
    DLOG(DC_OTA, "saved %lu of %lu", (unsigned long)size, (unsigned long)http_len);
    return (bool)(size == http_len && size != 0u);
}

void fwDownload(char data[]) {
    if (data == NULL || data[0] == '\0') {  // Prevent false OTA if no data received
        handleSyncLED(LED_OFF, 'b');
        fileTriggered = false;
        updateTriggered = false;
        result.success = false;  
        fwUpdate.success = false;
        update_bftm0 = 0;
        file_bftm0 = 0;
        return;
    }

    DLOG(DC_OTA, "download start");
    // Step 1: Delete existing firmware file if it exists
    const char *hex_name = "eCook3_OTA_TEST1.hex";
    const char *header   = "+FSLS: FILES:\r\n";
    const char *rxBuf;

    uint32_t dl_start = bftm0_ct;

    fwAt("AT+FSLS", 1000);
    rxBuf = (const char *)rxd_comm0.buffer;

    const char *p = strstr(rxBuf, header);
    if (p) {
        p += strlen(header);
        if (strstr(p, hex_name)) {
            fwAt("AT+FSDEL=eCook3_OTA_TEST1.hex", 500);
        }
    }

    // Step 2: Retry HTTP download up to 5 times
    char formattedCommand[128];
    int retryCount = 0;
    bool success = false;
    int httpStatus = 0;
		
    while (retryCount < 5 && !success) {
        /* 1.1.4: each set-up command goes on as soon as the modem answers (fwAt), not after a fixed wait */
        fwAt("AT+CSSLCFG=\"sslversion\",1,3", 300);
        fwAt("AT+CSSLCFG=\"ignorertctime\",1,1", 300);
        fwAt("AT+CSSLCFG=\"enableSNI\",1,1", 300);
        fwAt("AT+HTTPINIT", 500);

        sprintf(formattedCommand, "AT+HTTPPARA=\"URL\",\"%s\"", fw_url);
        fwAt(formattedCommand, 500);
        fwAt("AT+HTTPPARA=\"SSLCFG\",1", 500);

         if (fwUpdate.xapi == 1) {
            fwAt("AT+HTTPPARA=\"CONTENT\",\"text/plain\"", 500);
            fwAt("AT+HTTPPARA=\"USERDATA\",\"X-API-Key: skdjf384urj934ur39hr384384uhr384y39euhwrwrf9w84ryh3843843hr3yqodfkj39387rg4r\"", 500);
        }

        UART0_ClearRxBuffer();
        sendToGSM("AT+HTTPACTION=0");

        // Wait for HTTP response (can take several seconds to download)
        const char *httpResp = NULL;
        int waitTime = 0;
        const int maxWaitTime = 120000; // 1.1.4: 120 s (was 30 s): about 225 KB over a weak link
        const int pollInterval = 500;    // Check every 500ms
        
        while (waitTime < maxWaitTime && httpResp == NULL) {
            BFTM0_Delay_ms(pollInterval);
            waitTime += pollInterval;
            rxBuf = (const char *)rxd_comm0.buffer;
            httpResp = strstr(rxBuf, "+HTTPACTION:");
        }
        if (httpResp == NULL) {
            DLOGW(DC_OTA, "http try %d: no +HTTPACTION in 120 s", retryCount + 1);
        }
        if (httpResp) {
            int method, status, length;
            if (strScan(httpResp, "+HTTPACTION: %d,%d,%d", &method, &status, &length) == 3) {
                httpStatus = status;
                if (status == 200) {
                    DLOG(DC_OTA, "http try %d status %d len %d", retryCount + 1, status, length);
                } else {
                    DLOGW(DC_OTA, "http try %d status %d len %d", retryCount + 1, status, length);
                }
                /* 1.1.4: the try counts only when the file is on the modem, complete (fwSaveDownload) */
                if (status == 200 && fwSaveDownload((uint32_t)length)) {
                    success = true;
										fwUpdate.success = true;
                    break;  // Successful download - exit retry loop immediately
                }
            }
        }
        // If download failed, terminate HTTP session before retrying
        if (!success) {
            fwAt("AT+HTTPTERM", 500);
            fwAt("AT+FSDEL=eCook3_OTA_TEST1.hex", 500);   /* 1.1.4: no partial file left for the next try */
        }
        retryCount++;
    }
    (void)httpStatus; /* reserved for future use (e.g. error reporting) */

    if (!success) {
        DLOGE(DC_OTA, "download failed after %d tries, last status %d", retryCount, httpStatus);
        fwStatusSet(FWST_DL_FAIL);
        handleSyncLED(LED_OFF, 'b');        
        fileTriggered = false;
        updateTriggered = false;
        result.success = false;  
        fwUpdate.success = false;
        update_bftm0 = 0;
        file_bftm0 = 0;
        updateAnimationActive = false;
        buzz(3);
        writeLineToSevenSeg();
        BFTM0_Delay_ms(2000);
        clearSevenSegDisplay();
        return;
    }
		
    DLOG(DC_OTA, "download ok: %d tries, %lu s", retryCount + 1, (unsigned long)((bftm0_ct - dl_start) / 1000u));
		sendToGSM("AT+HTTPTERM");
}
