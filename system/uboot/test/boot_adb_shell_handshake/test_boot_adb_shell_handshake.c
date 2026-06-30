#include "unity.h"

#ifdef RUN_TEST
#undef RUN_TEST
#endif
#define RUN_TEST(TestFunc, TestLineNum) UnityDefaultTestRun(TestFunc, #TestFunc, TestLineNum)

#include <stdint.h>

#include "adb_shell_handshake.h"

void setUp(void)
{
}

void tearDown(void)
{
}

void test_rejects_empty_device_code(void)
{
    TEST_ASSERT_FALSE(boot_adb_shell_handshake_arg_match((const uint8_t *)"anything", ""));
}

void test_rejects_empty_shell_argument(void)
{
    TEST_ASSERT_FALSE(boot_adb_shell_handshake_arg_match((const uint8_t *)"", "abc123"));
}

void test_rejects_missing_inputs(void)
{
    TEST_ASSERT_FALSE(boot_adb_shell_handshake_arg_match(NULL, "abc123"));
    TEST_ASSERT_FALSE(boot_adb_shell_handshake_arg_match((const uint8_t *)"abc123", NULL));
}

void test_accepts_matching_device_code(void)
{
    TEST_ASSERT_TRUE(boot_adb_shell_handshake_arg_match((const uint8_t *)"abc123", "abc123"));
}

void test_rejects_wrong_device_code(void)
{
    TEST_ASSERT_FALSE(boot_adb_shell_handshake_arg_match((const uint8_t *)"abc123", "def456"));
}

int main(void)
{
    UnityBegin("system/uboot/test/boot_adb_shell_handshake/test_boot_adb_shell_handshake.c");

    RUN_TEST(test_rejects_empty_device_code, __LINE__);
    RUN_TEST(test_rejects_empty_shell_argument, __LINE__);
    RUN_TEST(test_rejects_missing_inputs, __LINE__);
    RUN_TEST(test_accepts_matching_device_code, __LINE__);
    RUN_TEST(test_rejects_wrong_device_code, __LINE__);

    return UnityEnd();
}
