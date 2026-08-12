#include "bt_audio_interface_virtual.h"
#include "aud_common.h"
#include "fake_vintf_dependencies.h"
#include "unity.h"

#include <stdint.h>

static unsigned int s_old_completions;
static unsigned int s_new_completions;

static void old_complete(bt_audio_format_t format, void *user_data)
{
    (void)format;
    (void)user_data;
    s_old_completions++;
}

static void new_complete(bt_audio_format_t format, void *user_data)
{
    (void)format;
    (void)user_data;
    s_new_completions++;
}

void setUp(void)
{
    fake_vintf_dependencies_reset();
    s_old_completions = 0U;
    s_new_completions = 0U;
    TEST_ASSERT_EQUAL_INT(BT_AUDIO_OK, vintf_test_reset());
}

void tearDown(void)
{
    vintf_test_cleanup();
}

void test_abort_timeout_quarantines_late_start_before_next_open(void)
{
    vintf_open_info_t old_open = {
        .type = VINTF_PROFILE_PLAYBACK,
        .open_complete_callback = old_complete,
        .open_user_data = (void *)(uintptr_t)1U,
    };
    vintf_open_info_t new_open = {
        .type = VINTF_PROFILE_PLAYBACK,
        .open_complete_callback = new_complete,
        .open_user_data = (void *)(uintptr_t)2U,
    };

    TEST_ASSERT_EQUAL_INT(BT_AUDIO_OK, vintf_profile_open(&old_open));
    TEST_ASSERT_EQUAL_UINT(1, fake_vintf_start_calls());
    TEST_ASSERT_EQUAL_INT(BT_AUDIO_OK, vintf_profile_abort_open(1U));
    TEST_ASSERT_EQUAL_UINT(1, fake_vintf_stop_calls());

    TEST_ASSERT_EQUAL_INT(BT_AUDIO_ERR_INVALID_STATE,
                          vintf_profile_open(&new_open));
    vintf_test_on_bt_start(6U, AUD_TYPE_SBC, 2U, 48000U);
    TEST_ASSERT_EQUAL_UINT(0, s_old_completions);
    TEST_ASSERT_EQUAL_UINT(0, s_new_completions);

    vintf_test_on_bt_stop(6U, 0U);
    TEST_ASSERT_EQUAL_INT(BT_AUDIO_OK, vintf_profile_open(&new_open));
    vintf_test_on_bt_start(6U, AUD_TYPE_SBC, 2U, 48000U);
    TEST_ASSERT_EQUAL_UINT(1, s_new_completions);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_abort_timeout_quarantines_late_start_before_next_open);
    return UNITY_END();
}
