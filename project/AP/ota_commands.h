#include "ht32.h"
#include "cJSON.h"

// Dispatch a parsed command to its handler.
// ty  : command name (e.g., "pu", "fw", ...)
// cid : correlation id
// root: full JSON object
// data: "data" field (may be NULL)
extern bool keep_alive_changed;
extern bool persistent_flag_changed;
extern bool updateAvailable;
extern bool updateAnimationActive;

extern char fw_url_buf[256];

extern bool fotaAvailable;

bool gsmFotaDownload(const char *atCmd);

bool dispatch_command(const char* ty, int cid, cJSON* root, cJSON* data);

/* 1.1.4: remote GSM reboot ("gr") and firmware factory reset ("fr": erase sessions, default params, MCU reset).
 * The OTA command (and later the SMS command) only queues the request; remoteResetService()
 * runs it from the main loop at the next stove OFF, once no publish or update owns the modem. */
void remoteGsmRebootRequest(void);
void remoteMcuResetRequest(void);
void remoteResetService(void);

/* 1.1.4: SMS "ATEC <PIN> GR" / "ATEC <PIN> FR". SMS are kept in the modem (ME) and read in PDU mode
 * while the stove is on and the network is up (on each stove ON, then every 5 min). The PIN is
 * per stove, from the serial ID and secret key (see utilities/sms_pin.py). No reply SMS. */
void smsCommandService(void);

/* 1.1.4: firmware update status in the "fw" response: {"cid":..,"ok":..,"sid":..,"st":"<status>","FW":"<running>"}.
 * At the command: "queued" (ok) or "no_url". Later, with the same cid, once connected: "dl_fail", "file_bad",
 * "bk_fail" (ok false) or, after the reboot into the new image, "updated" (ok true, FW = new version). */
enum { FWST_NONE = 0, FWST_QUEUED, FWST_NO_URL, FWST_DL_FAIL, FWST_FILE_BAD, FWST_BK_FAIL, FWST_UPDATED, FWST_IAP_FAIL };
const char *fwStatusName(void);
void fwStatusSet(uint8_t st);
void fwStatusBeforeReboot(void);
void fwStatusService(void);
