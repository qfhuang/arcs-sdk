#include "unity.h"

#ifdef RUN_TEST
#undef RUN_TEST
#endif
#define RUN_TEST(TestFunc, TestLineNum) UnityDefaultTestRun(TestFunc, #TestFunc, TestLineNum)

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "arcs_ap.h"
#include "drv_sdc.h"
#include "FreeRTOS.h"
#include "lib_sdc.h"

#define SDMMC_SCAN_DELAY_MS 100U

#if defined(CONFIG_BOOT_ADB) && !defined(TEST_EXPECTED_SCAN_TIMEOUT_MS)
#define TEST_EXPECTED_SCAN_TIMEOUT_MS 1000U
#endif

int sdmmc_hard_init(void);
int sdmmc_platform_init(void);

test_ap_cfg_t g_test_ap_cfg;
test_sdioh_t g_test_sdioh;

static uint32_t g_ticks;
static uint32_t g_card_scan_calls;
static uint32_t g_delay_calls;
static uint32_t g_init_calls;
static uint32_t g_adma_calls;
static uint32_t g_reset_calls;
static uint32_t g_bus_width_calls;
static uint32_t g_card_scan_elapsed_ms;
static uint32_t g_platform_option;
static u32 g_card_exist_result;
static u32 g_card_scan_result;

void HAL_CRM_SetSdio_hClkDiv(uint32_t n, uint32_t m)
{
    (void)n;
    (void)m;
}

void HAL_CRM_SetSdio_hClkSrc(uint32_t src)
{
    (void)src;
}

TickType_t xTaskGetTickCount(void)
{
    return g_ticks;
}

void vTaskDelay(TickType_t ticks)
{
    g_delay_calls++;
    g_ticks += ticks;
}

u32 gm_api_sdc_platform_init(u32 sdc0_option,
                             u32 sdc1_option,
                             sdc_platform_setting_t hw_setting,
                             u32 card_buffer)
{
    (void)sdc1_option;
    (void)card_buffer;

    g_platform_option = sdc0_option;
    if (hw_setting != NULL) {
        hw_setting();
    }

    return ERR_SD_NO_ERROR;
}

u32 gm_sdc_api_action(uint8_t ip_idx, u32 type, void *in, void *out)
{
    (void)ip_idx;
    (void)in;
    (void)out;

    switch (type) {
    case GM_SDC_ACTION_INIT:
        g_init_calls++;
        return ERR_SD_NO_ERROR;
    case GM_SDC_ACTION_SET_ADMA_BUFER:
        g_adma_calls++;
        return ERR_SD_NO_ERROR;
    case GM_SDC_ACTION_SOFT_RESET:
        g_reset_calls++;
        return ERR_SD_NO_ERROR;
    case GM_SDC_ACTION_IS_CARD_EXIST:
        return g_card_exist_result;
    case GM_SDC_ACTION_CARD_SCAN:
        g_card_scan_calls++;
        g_ticks += g_card_scan_elapsed_ms;
        return g_card_scan_result;
    case GM_SDC_ACTION_SET_BUS_WIDTH:
        g_bus_width_calls++;
        return ERR_SD_NO_ERROR;
    default:
        return ERR_SD_OTHER_ERROR;
    }
}

void setUp(void)
{
    memset(&g_test_ap_cfg, 0, sizeof(g_test_ap_cfg));
    memset(&g_test_sdioh, 0, sizeof(g_test_sdioh));
    g_ticks = 0;
    g_card_scan_calls = 0;
    g_delay_calls = 0;
    g_init_calls = 0;
    g_adma_calls = 0;
    g_reset_calls = 0;
    g_bus_width_calls = 0;
    g_card_scan_elapsed_ms = 3500;
    g_platform_option = 0;
    g_card_exist_result = ERR_SD_NO_ERROR;
    g_card_scan_result = ERR_SD_OTHER_ERROR;
}

void tearDown(void)
{
}

#if defined(CONFIG_BOOT_ADB)
void test_scan_timeout_uses_real_elapsed_time_instead_of_fixed_retry_count(void)
{
    TEST_ASSERT_EQUAL_INT(-EIO, sdmmc_hard_init());
    TEST_ASSERT_EQUAL_UINT32(1, g_init_calls);
    TEST_ASSERT_EQUAL_UINT32(1, g_adma_calls);
    TEST_ASSERT_EQUAL_UINT32(1, g_reset_calls);
    TEST_ASSERT_EQUAL_UINT32(1, g_card_scan_calls);
    TEST_ASSERT_EQUAL_UINT32(0, g_delay_calls);
    TEST_ASSERT_EQUAL_UINT32(0, g_bus_width_calls);
}

void test_scan_retries_match_the_configured_timeout(void)
{
    const uint32_t expected_attempts =
        (TEST_EXPECTED_SCAN_TIMEOUT_MS + SDMMC_SCAN_DELAY_MS - 1U) / SDMMC_SCAN_DELAY_MS;

    g_card_scan_elapsed_ms = 0;

    TEST_ASSERT_EQUAL_INT(-EIO, sdmmc_hard_init());
    TEST_ASSERT_EQUAL_UINT32(expected_attempts, g_card_scan_calls);
    TEST_ASSERT_EQUAL_UINT32(expected_attempts, g_delay_calls);
    TEST_ASSERT_EQUAL_UINT32(0, g_bus_width_calls);
}

void test_boot_platform_does_not_force_fixed_card_insert(void)
{
    TEST_ASSERT_EQUAL_UINT32(ERR_SD_NO_ERROR, sdmmc_platform_init());
    TEST_ASSERT_TRUE((g_platform_option & SDC_OPTION_ENABLE) != 0U);
    TEST_ASSERT_TRUE((g_platform_option & SDC_OPTION_SDIO_STD_FUNC) != 0U);
    TEST_ASSERT_FALSE((g_platform_option & SDC_OPTION_FIXED) != 0U);
}

void test_no_card_returns_before_starting_command_scan(void)
{
    g_card_exist_result = ERR_SD_CARD_NOT_EXIST;

    TEST_ASSERT_EQUAL_INT(-EIO, sdmmc_hard_init());
    TEST_ASSERT_EQUAL_UINT32(1, g_init_calls);
    TEST_ASSERT_EQUAL_UINT32(1, g_adma_calls);
    TEST_ASSERT_EQUAL_UINT32(1, g_reset_calls);
    TEST_ASSERT_EQUAL_UINT32(0, g_card_scan_calls);
    TEST_ASSERT_EQUAL_UINT32(0, g_delay_calls);
    TEST_ASSERT_EQUAL_UINT32(0, g_bus_width_calls);
}
#else
void test_app_platform_keeps_legacy_fixed_card_sequence(void)
{
    TEST_ASSERT_EQUAL_UINT32(ERR_SD_NO_ERROR, sdmmc_platform_init());
    TEST_ASSERT_TRUE((g_platform_option & SDC_OPTION_ENABLE) != 0U);
    TEST_ASSERT_TRUE((g_platform_option & SDC_OPTION_SDIO_STD_FUNC) != 0U);
    TEST_ASSERT_TRUE((g_platform_option & SDC_OPTION_SDIO_FORCE_3_3_V) != 0U);
    TEST_ASSERT_TRUE((g_platform_option & SDC_OPTION_FIXED) != 0U);
    TEST_ASSERT_EQUAL_UINT32(1, g_adma_calls);
}
#endif

int main(void)
{
    UnityBegin("drivers/lisa_sdmmc/test/sdmmc_init/test_sdmmc_init.c");

#if defined(CONFIG_BOOT_ADB)
    RUN_TEST(test_scan_timeout_uses_real_elapsed_time_instead_of_fixed_retry_count, __LINE__);
    RUN_TEST(test_scan_retries_match_the_configured_timeout, __LINE__);
    RUN_TEST(test_boot_platform_does_not_force_fixed_card_insert, __LINE__);
    RUN_TEST(test_no_card_returns_before_starting_command_scan, __LINE__);
#else
    RUN_TEST(test_app_platform_keeps_legacy_fixed_card_sequence, __LINE__);
#endif

    return UnityEnd();
}
