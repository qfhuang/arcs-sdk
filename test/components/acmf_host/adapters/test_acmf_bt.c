#include "acmf.h"
#include "acmf_bt.h"
#include "fake_card.h"
#include "unity.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

acmf_card_t *acmf_adapter_track_card(acmf_card_t *card);
acmf_handle_t *acmf_adapter_track_handle(acmf_handle_t *handle);
int acmf_adapter_close_handle(acmf_handle_t *handle);
int acmf_adapter_unregister_card(acmf_card_t *card);

typedef struct {
    unsigned int calls;
    acmf_card_t *card;
    acmf_cap_t old_caps;
    acmf_cap_t new_caps;
} bt_caps_fixture_t;

static bt_caps_fixture_t s_caps_fixture;
static fake_card_t s_default_input_card;
static fake_card_t s_duplicate_card;
static const acmf_config_t s_hfp_format = {8000, 1, 16};

extern int acmf_bt_a2dp_set_profile(int profile);
extern int acmf_bt_a2dp_get_profile(void);
extern int acmf_bt_a2dp_set_profile_caps(uint32_t caps);
extern uint32_t acmf_bt_a2dp_get_profile_caps(void);
extern int acmf_bt_a2dp_register(void);
extern int acmf_bt_a2dp_unregister(void);

static void caps_changed(acmf_card_t *card, acmf_cap_t old_caps,
                         acmf_cap_t new_caps)
{
    s_caps_fixture.calls++;
    s_caps_fixture.card = card;
    s_caps_fixture.old_caps = old_caps;
    s_caps_fixture.new_caps = new_caps;
}

void test_acmf_bt_profile_and_profile_caps_validate_and_round_trip(void)
{
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_get_profile());
    TEST_ASSERT_EQUAL_INT(-1, acmf_bt_set_profile(-1));
    TEST_ASSERT_EQUAL_INT(-1, acmf_bt_set_profile(2));
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_get_profile());
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_HFP, acmf_bt_get_profile());
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile_caps(
                                 ACMF_BT_PROFILE_CAP_A2DP |
                                 ACMF_BT_PROFILE_CAP_HFP));
    TEST_ASSERT_EQUAL_UINT32(ACMF_BT_PROFILE_CAP_A2DP |
                                 ACMF_BT_PROFILE_CAP_HFP,
                             acmf_bt_get_profile_caps());
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile_caps(0));
    TEST_ASSERT_EQUAL_UINT32(0, acmf_bt_get_profile_caps());
}

void test_acmf_bt_dynamic_register_and_unregister_are_idempotent(void)
{
    acmf_card_t *card;

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);
    TEST_ASSERT_EQUAL_STRING("bluetooth", acmf_card_get_name(card));
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    TEST_ASSERT_EQUAL_PTR(card, acmf_card_find("bluetooth"));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_unregister());
    TEST_ASSERT_NULL(acmf_card_find("bluetooth"));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_unregister());
}

void test_acmf_bt_register_failure_does_not_claim_duplicate_card(void)
{
    acmf_card_t *duplicate;

    fake_card_reset(&s_duplicate_card, "bluetooth", ACMF_CAP_OUTPUT,
                    48000, 2);
    duplicate = acmf_adapter_track_card(
        fake_card_register(&s_duplicate_card, 0, 1));
    TEST_ASSERT_NOT_NULL(duplicate);
    TEST_ASSERT_EQUAL_INT(-1, acmf_bt_register());
    TEST_ASSERT_EQUAL_PTR(duplicate, acmf_card_find("bluetooth"));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_unregister());
    TEST_ASSERT_EQUAL_PTR(duplicate, acmf_card_find("bluetooth"));
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_unregister_card(duplicate));
    TEST_ASSERT_TRUE(fake_card_deinit(&s_duplicate_card));
}

void test_acmf_bt_profile_updates_real_card_caps_and_callback(void)
{
    acmf_card_t *card;

    memset(&s_caps_fixture, 0, sizeof(s_caps_fixture));
    TEST_ASSERT_EQUAL_INT(0, acmf_on_caps_changed(caps_changed));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_UINT(1, s_caps_fixture.calls);
    TEST_ASSERT_EQUAL_PTR(card, s_caps_fixture.card);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, s_caps_fixture.old_caps);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          s_caps_fixture.new_caps);

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_UINT(2, s_caps_fixture.calls);
}

void test_acmf_bt_cap_update_reroutes_default_proxy_both_directions(void)
{
    acmf_card_t *input_card;
    acmf_handle_t *proxy;

    fake_card_reset(&s_default_input_card, "fallback-input", ACMF_CAP_INPUT,
                    8000, 1);
    input_card = acmf_adapter_track_card(
        fake_card_register(&s_default_input_card, 10, 0));
    TEST_ASSERT_NOT_NULL(input_card);
    proxy = acmf_adapter_track_handle(acmf_handle_open(
        ACMF_DEFAULT, ACMF_CAP_INPUT, &s_hfp_format));
    TEST_ASSERT_NOT_NULL(proxy);
    TEST_ASSERT_EQUAL_STRING("fallback-input",
                             acmf_handle_get_card_name(proxy));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    TEST_ASSERT_EQUAL_STRING("fallback-input",
                             acmf_handle_get_card_name(proxy));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_STRING("bluetooth", acmf_handle_get_card_name(proxy));
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          acmf_card_get_caps(acmf_card_find("bluetooth")));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_STRING("fallback-input",
                             acmf_handle_get_card_name(proxy));
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_close_handle(proxy));
    TEST_ASSERT_EQUAL_INT(0, acmf_adapter_unregister_card(input_card));
    TEST_ASSERT_TRUE(fake_card_deinit(&s_default_input_card));
}

void test_acmf_bt_a2dp_only_rejects_hfp_and_clamps_caps(void)
{
    acmf_card_t *card;

    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_a2dp_get_profile());
    TEST_ASSERT_EQUAL_INT(-ENOTSUP,
                          acmf_bt_a2dp_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_a2dp_get_profile());

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_a2dp_set_profile_caps(
                                 ACMF_BT_PROFILE_CAP_A2DP |
                                 ACMF_BT_PROFILE_CAP_HFP));
    TEST_ASSERT_EQUAL_UINT32(ACMF_BT_PROFILE_CAP_A2DP,
                             acmf_bt_a2dp_get_profile_caps());
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_a2dp_get_profile());

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_a2dp_set_profile_caps(
                                 ACMF_BT_PROFILE_CAP_HFP));
    TEST_ASSERT_EQUAL_UINT32(0, acmf_bt_a2dp_get_profile_caps());
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_a2dp_get_profile());

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_a2dp_register());
    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_a2dp_unregister());
    TEST_ASSERT_NULL(acmf_card_find("bluetooth"));
}

void run_acmf_bt_tests(void)
{
    RUN_TEST(test_acmf_bt_profile_and_profile_caps_validate_and_round_trip);
    RUN_TEST(test_acmf_bt_dynamic_register_and_unregister_are_idempotent);
    RUN_TEST(test_acmf_bt_register_failure_does_not_claim_duplicate_card);
    RUN_TEST(test_acmf_bt_profile_updates_real_card_caps_and_callback);
    RUN_TEST(test_acmf_bt_cap_update_reroutes_default_proxy_both_directions);
    RUN_TEST(test_acmf_bt_a2dp_only_rejects_hfp_and_clamps_caps);
}
