/* eCOOK3 1.1.4 bootloader: bring the modem up so the update file can be read. Called from IAP_Download().
 *
 * Bench 2026-12-24: power cut during an update, after the erase. On the next power-up the modem was off, the
 * bootloader read the STATUS pin (PB6) as "on" because its input function was never enabled (fixed in
 * GPIO_Configuration()), so it never pressed PWRKEY, ATE0 got no answer, and the board looped on "----" with no
 * application. STATUS is now read correctly, and it is no longer trusted on its own:
 *
 *   1. STATUS off: PWRKEY 50 ms (twice if needed), wait up to 10 s for STATUS.
 *   2. Wait for the boot messages to end (3 s quiet, at most 20 s), then ATE0 (3 tries).
 *   3. No answer although STATUS says on (modem hung, or STATUS wrong): PWRKEY 2.5 s (off), wait up to 10 s for
 *      STATUS to drop, 1 s, then steps 1 and 2 once more. If STATUS did not drop it is not believed in that round:
 *      one 50 ms pulse is given anyway (it switches an off modem on and is too short to switch a running one off,
 *      A7682E power-off needs PWRKEY for 2.5 s), and the modem is asked directly.
 *
 * Returns true when the modem answers AT. False after about 2 minutes at most: IAP_FailAndRetry() then shows
 * "----", resets, and this runs again (forever once the application has been erased).
 * Header-only (no new file in IAP.uvprojx). The hardware is reached through iap_modem_port_t so that the same
 * code runs in qa/c_unit/test_iap_modem.c. */
#ifndef IAP_MODEM_H
#define IAP_MODEM_H

#include <stdint.h>

#define IAP_MDM_ON_PULSE_MS     50u     /* PWRKEY to switch on (as GSMpoweron(50) in the application) */
#define IAP_MDM_OFF_PULSE_MS    2500u   /* PWRKEY to switch off (as GSMreboot() in the application) */
#define IAP_MDM_STATUS_MS       10000u  /* STATUS change after a PWRKEY pulse */
#define IAP_MDM_QUIET_MS        3000u   /* boot messages (*ATREADY, +CPIN, SMS DONE, +CGEV) over */
#define IAP_MDM_BOOT_MAX_MS     20000u
#define IAP_MDM_ROUNDS          2u      /* second round after a power cycle */

typedef struct {
    int      (*status_on)(void);                          /* STATUS pin says the modem is powered */
    void     (*pwrkey)(uint16_t ms);                      /* PWRKEY high for ms, then low */
    uint32_t (*now)(void);                                /* milliseconds */
    void     (*wait_quiet)(uint32_t quiet_ms, uint32_t max_ms);
    int      (*at)(const char *cmd);                      /* 1 when the modem answered OK (with retries) */
} iap_modem_port_t;

/* Wait up to ms for STATUS to read `on`. Returns 1 when it does. */
static int iap_mdm_wait_status(const iap_modem_port_t *p, int on, uint32_t ms) {
    uint32_t t = p->now();
    while ((p->status_on() ? 1 : 0) != on) {
        if ((p->now() - t) >= ms) {
            return 0;
        }
    }
    return 1;
}

static int iap_modem_up(const iap_modem_port_t *p) {
    uint8_t round, k, trust = 1u;                         /* trust: STATUS followed the last PWRKEY pulse */
    for (round = 0; round < IAP_MDM_ROUNDS; round++) {
        for (k = 0; k < 2u && (!trust || !p->status_on()); k++) {
            p->pwrkey(IAP_MDM_ON_PULSE_MS);               /* a short pulse does not switch a running modem off */
            (void)iap_mdm_wait_status(p, 1, IAP_MDM_STATUS_MS);
            if (!trust) {
                break;                                    /* STATUS tells nothing: one pulse, then ask the modem */
            }
        }
        if (!trust || p->status_on()) {
            p->wait_quiet(IAP_MDM_QUIET_MS, IAP_MDM_BOOT_MAX_MS);
            if (p->at("ATE0")) {
                return 1;
            }
        }
        if (round + 1u < IAP_MDM_ROUNDS) {                /* silent: power-cycle and try once more */
            uint32_t t;
            p->pwrkey(IAP_MDM_OFF_PULSE_MS);
            trust = (uint8_t)iap_mdm_wait_status(p, 0, IAP_MDM_STATUS_MS);
            t = p->now();
            while ((p->now() - t) < 1000u) {
            }
        }
    }
    return 0;
}

#endif /* IAP_MODEM_H */
