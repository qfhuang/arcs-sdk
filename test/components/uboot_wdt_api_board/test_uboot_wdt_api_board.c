/*
 * Real-board test for uboot_wdt_api on arcs_evb.
 *
 * Strategy:
 *   - uboot_wdt_enable() configures AP_WDT with INTEN=1 / RSTEN=1.
 *     Right after enabling we clear RSTEN by hand so the INT phase
 *     fires but the RST phase does NOT reboot the board. That keeps
 *     the test inside a single main() invocation — no cross-reset
 *     coordination needed.
 *   - We observe wdt firing via WDT_REG_ST.INTEXPIRED (offset 0x1C).
 *   - feed / set_timeout are exercised through their public API.
 *
 * Cases:
 *   1) enable + idle ≤ 6s     → INTEXPIRED must rise (default ~4s window)
 *   2) enable + set_timeout(2,1) + idle ≤ 200ms → INTEXPIRED must rise fast
 *   3) enable + set_timeout(2,1) + periodic feed → INTEXPIRED must stay 0
 */

#define RUN_TEST(TestFunc, TestLineNum) UnityDefaultTestRun(TestFunc, #TestFunc, TestLineNum)

#include "unity.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"

#include "arcs_ap.h"
#include "uboot_wdt_api.h"

#define WDT_UNLOCK_KEY  0x5AA5u
#define WDT_CTRL_RSTEN  0x8u
#define WDT_CTRL_EN     0x1u

static void wdt_unlock(void)
{
    IP_AP_WDT->REG_WREN.all = WDT_UNLOCK_KEY;
}

static void wdt_clear_rsten(void)
{
    /* uboot_wdt_enable() sets RSTEN=1. Clear it so the INT phase still
     * fires (observable via REG_ST.INTEXPIRED) but the RST phase does
     * not reboot the board mid-test. */
    wdt_unlock();
    IP_AP_WDT->REG_CTRL.all &= ~WDT_CTRL_RSTEN;
}

static void wdt_full_disable(void)
{
    wdt_unlock();
    IP_AP_WDT->REG_CTRL.all = 0u;
    /* Writing CTRL with EN=0 also lets the next enable() re-arm a clean
     * timer; the ST.INTEXPIRED latch is cleared on the next enable
     * (CLKSEL/EN write) per the wdt spec. */
}

static bool wdt_int_expired(void)
{
    return IP_AP_WDT->REG_ST.bit.INTEXPIRED != 0u;
}

static bool wait_int_expired_ms(uint32_t timeout_ms)
{
    for (uint32_t i = 0; i < timeout_ms; i++) {
        if (wdt_int_expired()) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    return false;
}

void setUp(void)
{
    wdt_full_disable();
    /* Clear any leftover INTEXPIRED latch from a prior test case.
     * REG_ST is treated as W1C; if the IP rejects the write the next
     * case's pre-condition check catches it. */
    IP_AP_WDT->REG_ST.all = 1u;
    fflush(stdout);
}

void tearDown(void)
{
    wdt_full_disable();
    fflush(stdout);
}

void test_enable_int_expires_with_default_window(void)
{
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, uboot_wdt_enable(),
        "uboot_wdt_enable() returned non-zero");
    wdt_clear_rsten();

    uint32_t ctrl = IP_AP_WDT->REG_CTRL.all;
    printf("[wdt_board] ctrl after enable=0x%08x st=0x%08x\n",
           ctrl, IP_AP_WDT->REG_ST.all);
    fflush(stdout);

    /* Default INTTIME index 8 ≈ 2^17 / 32768 Hz ≈ 4s. Allow up to 6s. */
    TEST_ASSERT_TRUE_MESSAGE(wait_int_expired_ms(6000u),
        "default wdt did not set INTEXPIRED within 6s");
}

void test_set_timeout_shortens_int_window(void)
{
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_enable());
    /* INTTIME=2 → 2^10/32768 ≈ 31 ms. set_timeout RMW preserves
     * EN+INTEN; the wdt counter on this IP keeps running on the
     * pre-change INTTIME until the next restart, so feed() the
     * counter once after rewriting CTRL to arm the new window. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, uboot_wdt_set_timeout(2u, 1u),
        "uboot_wdt_set_timeout returned non-zero");
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_feed());
    wdt_clear_rsten();

    /* Must fire well under 200 ms. */
    TEST_ASSERT_TRUE_MESSAGE(wait_int_expired_ms(200u),
        "wdt with INTTIME=2 did not set INTEXPIRED within 200ms after feed-restart");
}

void test_feed_prevents_int_expiry(void)
{
    /* setUp should have cleared the latch from earlier cases. */
    TEST_ASSERT_FALSE_MESSAGE(wdt_int_expired(),
        "INTEXPIRED still set after setUp; W1C clear sequence is wrong");

    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_enable());
    TEST_ASSERT_EQUAL_INT(0, uboot_wdt_set_timeout(2u, 1u));
    wdt_clear_rsten();

    /* Feed every 5 ms (well inside the 31 ms window) for ~200 ms.
     * If feed() works, INTEXPIRED stays 0 throughout. */
    for (int i = 0; i < 40; i++) {
        TEST_ASSERT_EQUAL_INT(0, uboot_wdt_feed());
        vTaskDelay(pdMS_TO_TICKS(5));
        TEST_ASSERT_FALSE_MESSAGE(wdt_int_expired(),
            "wdt INTEXPIRED set despite periodic uboot_wdt_feed()");
    }
}

int main(void)
{
    /* Let boot + uart settle before printing. */
    vTaskDelay(pdMS_TO_TICKS(300));

    printf("[wdt_board] entering tests, AP_WDT idrev=0x%08x\n",
           IP_AP_WDT->REG_IDREV.all);
    fflush(stdout);

    UnityBegin("test/components/uboot_wdt_api_board/test_uboot_wdt_api_board.c");
    RUN_TEST(test_enable_int_expires_with_default_window, __LINE__);
    RUN_TEST(test_set_timeout_shortens_int_window, __LINE__);
    RUN_TEST(test_feed_prevents_int_expiry, __LINE__);
    return UnityEnd();
}
