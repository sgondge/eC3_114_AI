/* eCOOK3 1.1.4: encrypted backup of the stored cooking blocks to the modem before an "fw" update, and
 * restore after the new application boots. Spec: docs/eCook3_1.1.4_ota_backup_spec.md (approved 2026-12-11). */
#ifndef OTA_BACKUP_H
#define OTA_BACKUP_H
#include "ht32.h"   /* the project's bool */

/* Before the reboot into the bootloader (fileSwitch). Deletes old backup files, writes eC3_bk.bin and
 * verifies it (size, then a full read-back with both CRCs). Two attempts.
 * Returns true when it is safe to reboot: no stored blocks, or a verified backup on the modem.
 * Returns false otherwise: the partial file is deleted and nothing in flash is touched.
 * 1.1.4: useBackup false ("fw" with "usageBackup":false): old backup files are still deleted, nothing is
 * written and it returns true. The bootloader then erases the stored blocks. */
bool otaBackupBeforeUpdate(bool useBackup);

/* 1.1.4: size of the "fw" download on the modem (AT+FSATTRI): 0 = no file, 0xFFFFFFFF = no answer. */
uint32_t otaFileSize(void);

/* "Er-b" blinking for 5 s and three beeps, then the display is cleared. */
void otaBackupFailUi(void);

/* Main loop, every pass. Once per boot: looks for eC3_bk.done / eC3_bk.bin when the modem answers,
 * restores eC3_bk.bin into the session store in STATE_ONOFF, renames it to eC3_bk.done.
 * Afterwards deletes eC3_bk.done once the store is empty (everything published and acknowledged). */
void otaBackupService(void);

/* True while a backup may still have to be restored this boot: stored-session uploads wait. */
bool otaRestoreHold(void);

#endif
