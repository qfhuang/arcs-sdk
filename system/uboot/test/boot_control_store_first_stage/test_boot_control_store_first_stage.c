#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <unity.h>

/* Host-side test sector backs CONFIG_BOOT_CONTROL_STORE_BASE_ADDR. The macro
 * is evaluated at each call site inside the inline first-stage readers, so
 * pointing it at g_sector lets the readers operate on bytes we control. The
 * cast is uintptr_t to mirror the on-target macro shape. */
static uint8_t g_sector[0x1000] __attribute__((aligned(4)));
#define CONFIG_BOOT_CONTROL_STORE_BASE_ADDR ((uintptr_t)g_sector)

#include "boot_control_store.h"

#ifdef RUN_TEST
#undef RUN_TEST
#endif
#define RUN_TEST(TestFunc, TestLineNum) UnityDefaultTestRun(TestFunc, #TestFunc, TestLineNum)

static boot_control_store_flash_t *as_v4(void)
{
    return (boot_control_store_flash_t *)g_sector;
}

static void build_valid_v4(uint8_t recovery_enabled, uint8_t req,
                           uint8_t recover_reason, uint8_t reboot_cnt)
{
    memset(g_sector, 0xFF, sizeof(g_sector));
    boot_control_store_flash_t *s = as_v4();
    s->magic = BOOT_CONTROL_STORE_MAGIC;
    s->version = BOOT_CONTROL_STORE_VERSION;
    memset(&s->ota_request, 0, sizeof(s->ota_request));
    memset(&s->ota_failure_info, 0, sizeof(s->ota_failure_info));
    s->recovery.enabled = recovery_enabled;
    s->recovery.req = req;
    s->recovery.recover_reason = recover_reason;
    s->recovery.reboot_cnt = reboot_cnt;
    memset(&s->flags, 0, sizeof(s->flags));
    s->boot_mode = 0u;
    memset(s->reserved_pad, 0, sizeof(s->reserved_pad));
    s->crc32 = boot_control_store_calc_crc32(
        s, offsetof(boot_control_store_flash_t, crc32));
}

static void build_valid_v3(uint8_t recovery_enabled)
{
    memset(g_sector, 0xFF, sizeof(g_sector));
    boot_control_store_flash_v3_t *v3 = (boot_control_store_flash_v3_t *)g_sector;
    v3->magic = BOOT_CONTROL_STORE_MAGIC;
    v3->version = 3U;
    memset(&v3->ota_request, 0, sizeof(v3->ota_request));
    memset(&v3->ota_failure_info, 0, sizeof(v3->ota_failure_info));
    v3->recovery.enabled = recovery_enabled;
    memset(v3->recovery.reserved, 0, sizeof(v3->recovery.reserved));
    v3->crc32 = boot_control_store_calc_crc32(
        v3, offsetof(boot_control_store_flash_v3_t, crc32));
}

void setUp(void)
{
    memset(g_sector, 0xFF, sizeof(g_sector));
}

void tearDown(void)
{
}

/* Blank (post-erase) sector is the most common torn-write residue. Must
 * collapse to "no recovery, raw=0" — magic mismatch already handles it. */
void test_blank_sector_yields_no_recovery_and_zero_raw(void)
{
    TEST_ASSERT_FALSE(boot_control_store_first_stage_persistent_recovery());
    TEST_ASSERT_EQUAL_UINT32(0u, boot_control_store_first_stage_get_boot_info_raw());
}

void test_valid_v4_blank_state_passes(void)
{
    build_valid_v4(0u, 0u, 0u, 0u);
    TEST_ASSERT_FALSE(boot_control_store_first_stage_persistent_recovery());
    TEST_ASSERT_EQUAL_UINT32(0u, boot_control_store_first_stage_get_boot_info_raw());
}

void test_valid_v4_with_recovery_enabled_reports_true(void)
{
    build_valid_v4(1u, 0u, 0u, 0u);
    TEST_ASSERT_TRUE(boot_control_store_first_stage_persistent_recovery());
}

void test_valid_v4_reboot_cnt_propagates_to_raw(void)
{
    build_valid_v4(0u, 0u, 0u, 7u);
    uint32_t raw = boot_control_store_first_stage_get_boot_info_raw();
    TEST_ASSERT_EQUAL_UINT32(7u, raw & 0xFFu);
}

/* Regression for the hardening: magic + version intact but CRC mismatched,
 * exactly what a torn write where the CRC bytes never landed would look
 * like. Pre-hardening this would have been treated as valid; now it must
 * collapse to no-recovery/zero-raw. */
void test_magic_ok_version_ok_crc_bad_rejected(void)
{
    build_valid_v4(1u, 1u, 0x42u, 3u);
    as_v4()->crc32 ^= 0xDEADBEEFu;
    TEST_ASSERT_FALSE(boot_control_store_first_stage_persistent_recovery());
    TEST_ASSERT_EQUAL_UINT32(0u, boot_control_store_first_stage_get_boot_info_raw());
}

/* Same class of bug, but the corruption is in the payload — stored CRC is
 * stale relative to the data. Demonstrates the new check catches byte-level
 * torn writes in addition to missing CRC bytes. */
void test_payload_byte_flip_with_stale_crc_rejected(void)
{
    build_valid_v4(0u, 0u, 0u, 0u);
    as_v4()->recovery.enabled = 1u; /* stored_crc was computed for enabled=0 */
    TEST_ASSERT_FALSE(boot_control_store_first_stage_persistent_recovery());
    TEST_ASSERT_EQUAL_UINT32(0u, boot_control_store_first_stage_get_boot_info_raw());
}

void test_wrong_magic_rejected(void)
{
    build_valid_v4(1u, 0u, 0u, 0u);
    as_v4()->magic = 0xDEADBEEFu;
    TEST_ASSERT_FALSE(boot_control_store_first_stage_persistent_recovery());
    TEST_ASSERT_EQUAL_UINT32(0u, boot_control_store_first_stage_get_boot_info_raw());
}

void test_unknown_version_rejected(void)
{
    build_valid_v4(1u, 0u, 0u, 0u);
    as_v4()->version = 99U;
    TEST_ASSERT_FALSE(boot_control_store_first_stage_persistent_recovery());
    TEST_ASSERT_EQUAL_UINT32(0u, boot_control_store_first_stage_get_boot_info_raw());
}

void test_valid_v3_with_recovery_enabled_passes(void)
{
    build_valid_v3(1u);
    TEST_ASSERT_TRUE(boot_control_store_first_stage_persistent_recovery());
}

void test_v3_with_bad_crc_rejected(void)
{
    build_valid_v3(1u);
    boot_control_store_flash_v3_t *v3 = (boot_control_store_flash_v3_t *)g_sector;
    v3->crc32 = 0xBAD0BAD0u;
    TEST_ASSERT_FALSE(boot_control_store_first_stage_persistent_recovery());
}

int main(void)
{
    UnityBegin("system/uboot/test/boot_control_store_first_stage/"
               "test_boot_control_store_first_stage.c");

    RUN_TEST(test_blank_sector_yields_no_recovery_and_zero_raw, __LINE__);
    RUN_TEST(test_valid_v4_blank_state_passes, __LINE__);
    RUN_TEST(test_valid_v4_with_recovery_enabled_reports_true, __LINE__);
    RUN_TEST(test_valid_v4_reboot_cnt_propagates_to_raw, __LINE__);
    RUN_TEST(test_magic_ok_version_ok_crc_bad_rejected, __LINE__);
    RUN_TEST(test_payload_byte_flip_with_stale_crc_rejected, __LINE__);
    RUN_TEST(test_wrong_magic_rejected, __LINE__);
    RUN_TEST(test_unknown_version_rejected, __LINE__);
    RUN_TEST(test_valid_v3_with_recovery_enabled_passes, __LINE__);
    RUN_TEST(test_v3_with_bad_crc_rejected, __LINE__);

    return UnityEnd();
}
