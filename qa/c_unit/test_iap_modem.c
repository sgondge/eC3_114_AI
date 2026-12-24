// covers: RISK-13, RISK-10
// kind: fault
//
// Runs the REAL modem bring-up of the bootloader (project/IAP/iap_modem.h) against a simulated A7682E:
// PWRKEY, STATUS pin and AT answers. Bench 2026-12-24: power cut during an update after the erase; on the next
// power-up the modem was off, the bootloader read STATUS as "on" (PB6 input never enabled), never pressed PWRKEY,
// and looped on "----" with no application. What must hold: from every modem state the bootloader reaches a modem
// that answers AT, so the update can be applied again, and it gives up in bounded time on a modem that is dead.
#include "unity_lite.h"
#include "../../project/IAP/iap_modem.h"

/* ---- simulated modem ---- */
static uint32_t t_ms;                /* simulated clock */
static int m_on;                     /* modem powered */
static uint32_t m_on_since;          /* when it powered up */
static int m_hung;                   /* on, but answers nothing until power-cycled */
static int m_dead;                   /* never powers up */
static int status_stuck_low;         /* STATUS reads "on" whatever the modem does (input function off, 1.1.4 bug) */
static int n_pwrkey_short, n_pwrkey_long, n_at;
static uint32_t at_ok_at;            /* time of the first AT that was answered (0 = none) */

#define M_BOOT_MS   12000u           /* *ATREADY ... SMS DONE: AT answered this long after power-up */
#define M_STATUS_MS 2000u            /* STATUS goes active this long after power-up */

static uint32_t s_now(void) { return t_ms++; }
static int s_status(void) {
    if (status_stuck_low) return 1;
    return m_on && (t_ms - m_on_since) >= M_STATUS_MS;
}
static void s_pwrkey(uint16_t ms) {
    t_ms += ms;
    if (ms >= 2500u) n_pwrkey_long++; else n_pwrkey_short++;
    if (m_dead) return;
    if (!m_on && ms >= 50u) { m_on = 1; m_on_since = t_ms; m_hung = 0; return; }   /* power on */
    if (m_on && ms >= 2500u) { m_on = 0; m_hung = 0; }                             /* power off */
}
static void s_quiet(uint32_t quiet_ms, uint32_t max_ms) {
    /* URCs until the modem has booted; then quiet */
    uint32_t end = t_ms + max_ms;
    if (m_on && !m_hung) { uint32_t boot = m_on_since + M_BOOT_MS; if (boot > t_ms) t_ms = (boot < end) ? boot : end; }
    if (t_ms + quiet_ms <= end) t_ms += quiet_ms; else t_ms = end;
}
static int s_at(const char *cmd) {
    (void)cmd;
    n_at++;
    t_ms += 750u;                    /* 3 tries of IAP_SendATWithRetry */
    if (m_on && !m_hung && (t_ms - m_on_since) >= M_BOOT_MS) { if (!at_ok_at) at_ok_at = t_ms; return 1; }
    return 0;
}
static const iap_modem_port_t port = { s_status, s_pwrkey, s_now, s_quiet, s_at };

static void reset(void) {
    t_ms = 100000u; m_on = 0; m_on_since = 0; m_hung = 0; m_dead = 0; status_stuck_low = 0;
    n_pwrkey_short = n_pwrkey_long = n_at = 0; at_ok_at = 0;
}

static void test_power_cut_modem_off_is_switched_on(void) {
    reset();                                          /* fresh power-up after a cut: modem off */
    TEST_ASSERT_TRUE(iap_modem_up(&port));
    TEST_ASSERT_TRUE(m_on && at_ok_at != 0);
    TEST_ASSERT_EQUAL_INT(1, n_pwrkey_short);
    TEST_ASSERT_EQUAL_INT(0, n_pwrkey_long);
}
static void test_modem_already_on_soft_reset_from_the_application(void) {
    reset(); m_on = 1; m_on_since = 0;                /* (on since long ago) normal OTA: the application reset into the bootloader */
    TEST_ASSERT_TRUE(iap_modem_up(&port));
    TEST_ASSERT_EQUAL_INT(0, n_pwrkey_short + n_pwrkey_long);   /* not touched */
    TEST_ASSERT_EQUAL_INT(1, n_at);
}
static void test_status_reads_on_but_modem_off_bench_2026_12_24(void) {
    /* the bench failure: STATUS always reads "on", modem off. AT gets no answer, the modem is power-cycled */
    reset(); status_stuck_low = 1;
    TEST_ASSERT_TRUE(iap_modem_up(&port));
    TEST_ASSERT_TRUE(m_on && at_ok_at != 0);
    TEST_ASSERT_TRUE(n_pwrkey_short + n_pwrkey_long >= 1);
}
static void test_hung_modem_is_power_cycled(void) {
    reset(); m_on = 1; m_on_since = 0; m_hung = 1;    /* STATUS on, AT silent */
    TEST_ASSERT_TRUE(iap_modem_up(&port));
    TEST_ASSERT_EQUAL_INT(1, n_pwrkey_long);          /* switched off ... */
    TEST_ASSERT_TRUE(n_pwrkey_short >= 1);            /* ... and on again */
    TEST_ASSERT_TRUE(at_ok_at != 0);
}
static void test_dead_modem_gives_up_in_bounded_time(void) {
    uint32_t t0;
    reset(); m_dead = 1; t0 = t_ms;
    TEST_ASSERT_FALSE(iap_modem_up(&port));
    TEST_ASSERT_TRUE((t_ms - t0) < 150000u);          /* then IAP_FailAndRetry() shows "----" and starts over */
    reset(); m_dead = 1; status_stuck_low = 1; t0 = t_ms;
    TEST_ASSERT_FALSE(iap_modem_up(&port));
    TEST_ASSERT_TRUE((t_ms - t0) < 150000u);
}
static void test_every_retry_round_recovers_an_off_modem(void) {
    /* IAP_FailAndRetry() resets and comes back here: whatever state the last round left, the next one works */
    int i;
    reset();
    for (i = 0; i < 5; i++) {
        m_on = (i & 1); m_on_since = t_ms; m_hung = (i == 3); status_stuck_low = (i >= 2);
        n_pwrkey_short = n_pwrkey_long = 0; at_ok_at = 0;
        TEST_ASSERT_TRUE(iap_modem_up(&port));
        TEST_ASSERT_TRUE(at_ok_at != 0);
    }
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_power_cut_modem_off_is_switched_on);
    RUN_TEST(test_modem_already_on_soft_reset_from_the_application);
    RUN_TEST(test_status_reads_on_but_modem_off_bench_2026_12_24);
    RUN_TEST(test_hung_modem_is_power_cycled);
    RUN_TEST(test_dead_modem_gives_up_in_bounded_time);
    RUN_TEST(test_every_retry_round_recovers_an_off_modem);
    return UNITY_END();
}
