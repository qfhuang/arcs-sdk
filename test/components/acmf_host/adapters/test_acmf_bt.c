#include "acmf.h"
#include "acmf_bt.h"
#include "bt_audio_interface_virtual.h"
#include "fake_card.h"
#include "lisa_thread.h"
#include "unity.h"

#include <errno.h>
#include <pthread.h>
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
    bool observe_profile;
    int observed_profile;
    int reenter_result;
    bool register_card;
    int register_result;
    bool unregister_card;
    int unregister_result;
} bt_caps_fixture_t;

typedef struct {
    unsigned int calls;
    uint32_t generation;
    int status;
    void *user_data;
    bool reenter_lifecycle;
    int profile_result;
    int profile_caps_result;
    int register_result;
    int unregister_result;
} bt_prepare_fixture_t;

static bt_caps_fixture_t s_caps_fixture;
static bt_prepare_fixture_t s_prepare_fixture;
static unsigned int s_route_lost_calls;
static int s_route_lost_status;
static void *s_route_lost_user_data;
static bool s_route_lost_reenter_profile;
static int s_route_lost_reenter_result;
static fake_card_t s_default_input_card;
static fake_card_t s_duplicate_card;
static const acmf_config_t s_hfp_format = {8000, 1, 16};

typedef struct {
    pthread_t thread;
    bool active;
    volatile bool done;
    int result;
} bt_lifecycle_fixture_t;

static bt_lifecycle_fixture_t s_prepare_thread;
static bt_lifecycle_fixture_t s_unregister_thread;
static bt_lifecycle_fixture_t s_register_thread;
static bt_lifecycle_fixture_t s_profile_thread;
static bt_lifecycle_fixture_t s_stop_thread;
static bt_lifecycle_fixture_t s_cancel_thread;

extern void acmf_bt_test_set_block_register(bool block);
extern bool acmf_bt_test_is_register_blocked(void);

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
    if (s_caps_fixture.observe_profile) {
        s_caps_fixture.observed_profile = acmf_bt_get_profile();
        s_caps_fixture.reenter_result =
            acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP);
    }
    if (s_caps_fixture.unregister_card) {
        s_caps_fixture.unregister_result = acmf_bt_unregister();
    }
    if (s_caps_fixture.register_card) {
        s_caps_fixture.register_result = acmf_bt_register();
    }
}

static void prepare_complete(uint32_t generation, int status, void *user_data)
{
    s_prepare_fixture.calls++;
    s_prepare_fixture.generation = generation;
    s_prepare_fixture.status = status;
    s_prepare_fixture.user_data = user_data;
    if (s_prepare_fixture.reenter_lifecycle) {
        s_prepare_fixture.profile_result =
            acmf_bt_set_profile(ACMF_BT_PROFILE_HFP);
        s_prepare_fixture.profile_caps_result = acmf_bt_set_profile_caps(0U);
        s_prepare_fixture.register_result = acmf_bt_register();
        s_prepare_fixture.unregister_result = acmf_bt_unregister();
    }
}

static void route_lost(int status, void *user_data)
{
    s_route_lost_calls++;
    s_route_lost_status = status;
    s_route_lost_user_data = user_data;
    if (s_route_lost_reenter_profile) {
        s_route_lost_reenter_result =
            acmf_bt_set_profile(ACMF_BT_PROFILE_HFP);
    }
}

static void register_a2dp_for_prepare(void)
{
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(0,
                          acmf_bt_set_profile_caps(ACMF_BT_PROFILE_CAP_A2DP));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
}

static void *prepare_a2dp_thread(void *arg)
{
    bt_lifecycle_fixture_t *fixture = arg;

    fixture->result = acmf_bt_prepare_a2dp_async(
        40U, prepare_complete, &s_prepare_fixture);
    __atomic_store_n(&fixture->done, true, __ATOMIC_RELEASE);
    return NULL;
}

static void *unregister_bt_thread(void *arg)
{
    bt_lifecycle_fixture_t *fixture = arg;

    fixture->result = acmf_bt_unregister();
    __atomic_store_n(&fixture->done, true, __ATOMIC_RELEASE);
    return NULL;
}

static void *register_bt_thread(void *arg)
{
    bt_lifecycle_fixture_t *fixture = arg;

    fixture->result = acmf_bt_register();
    __atomic_store_n(&fixture->done, true, __ATOMIC_RELEASE);
    return NULL;
}

static void *set_hfp_profile_thread(void *arg)
{
    bt_lifecycle_fixture_t *fixture = arg;

    fixture->result = acmf_bt_set_profile(ACMF_BT_PROFILE_HFP);
    __atomic_store_n(&fixture->done, true, __ATOMIC_RELEASE);
    return NULL;
}

static void *stop_bt_thread(void *arg)
{
    bt_lifecycle_fixture_t *fixture = arg;

    fixture->result = acmf_bt_stop_stream();
    __atomic_store_n(&fixture->done, true, __ATOMIC_RELEASE);
    return NULL;
}

static void *cancel_bt_thread(void *arg)
{
    bt_lifecycle_fixture_t *fixture = arg;

    fixture->result = acmf_bt_cancel_a2dp_prepare(40U);
    __atomic_store_n(&fixture->done, true, __ATOMIC_RELEASE);
    return NULL;
}

static bool wait_for_lifecycle_done(const bt_lifecycle_fixture_t *fixture,
                                    unsigned int timeout_ms)
{
    for (unsigned int waited = 0U; waited < timeout_ms; ++waited) {
        if (__atomic_load_n(&fixture->done, __ATOMIC_ACQUIRE)) {
            return true;
        }
        (void)lisa_thread_mdelay(1U);
    }
    return __atomic_load_n(&fixture->done, __ATOMIC_ACQUIRE);
}

int acmf_bt_test_cleanup_concurrency(void)
{
    int result = 0;

    acmf_bt_test_set_block_register(false);
    fake_bt_set_block_open(false);
    if (s_prepare_thread.active) {
        result |= pthread_join(s_prepare_thread.thread, NULL);
        s_prepare_thread.active = false;
    }
    if (s_unregister_thread.active) {
        result |= pthread_join(s_unregister_thread.thread, NULL);
        s_unregister_thread.active = false;
    }
    if (s_register_thread.active) {
        result |= pthread_join(s_register_thread.thread, NULL);
        s_register_thread.active = false;
    }
    if (s_profile_thread.active) {
        result |= pthread_join(s_profile_thread.thread, NULL);
        s_profile_thread.active = false;
    }
    if (s_stop_thread.active) {
        result |= pthread_join(s_stop_thread.thread, NULL);
        s_stop_thread.active = false;
    }
    if (s_cancel_thread.active) {
        result |= pthread_join(s_cancel_thread.thread, NULL);
        s_cancel_thread.active = false;
    }
    return result == 0 ? 0 : -1;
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

void test_acmf_bt_unregister_notifies_route_lost_observer(void)
{
    int marker;

    s_route_lost_calls = 0U;
    s_route_lost_status = 0;
    s_route_lost_user_data = NULL;
    s_route_lost_reenter_profile = false;
    register_a2dp_for_prepare();
    TEST_ASSERT_EQUAL_INT(
        0, acmf_bt_set_route_lost_callback(route_lost, &marker));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_unregister());

    TEST_ASSERT_EQUAL_UINT(1, s_route_lost_calls);
    TEST_ASSERT_EQUAL_INT(-ENODEV, s_route_lost_status);
    TEST_ASSERT_EQUAL_PTR(&marker, s_route_lost_user_data);
}

void test_acmf_bt_route_lost_profile_reentry_fails_without_deadlock(void)
{
    bool completed;

    s_route_lost_calls = 0U;
    s_route_lost_reenter_profile = true;
    s_route_lost_reenter_result = 0;
    memset(&s_unregister_thread, 0, sizeof(s_unregister_thread));
    register_a2dp_for_prepare();
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_route_lost_callback(route_lost, NULL));
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_unregister_thread.thread, NULL,
                                             unregister_bt_thread,
                                             &s_unregister_thread));
    s_unregister_thread.active = true;
    completed = wait_for_lifecycle_done(&s_unregister_thread, 500U);
    if (!completed) {
        (void)pthread_cancel(s_unregister_thread.thread);
        (void)pthread_join(s_unregister_thread.thread, NULL);
        s_unregister_thread.active = false;
        TEST_FAIL_MESSAGE("route-lost profile reentry timed out");
    }
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_unregister_thread.thread, NULL));
    s_unregister_thread.active = false;

    TEST_ASSERT_EQUAL_INT(0, s_unregister_thread.result);
    TEST_ASSERT_EQUAL_UINT(1, s_route_lost_calls);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_route_lost_reenter_result);
    TEST_ASSERT_NULL(acmf_card_find("bluetooth"));
    s_route_lost_reenter_profile = false;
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

    s_caps_fixture.observe_profile = true;
    s_caps_fixture.observed_profile = -1;
    s_caps_fixture.reenter_result = 0;
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_UINT(1, s_caps_fixture.calls);
    TEST_ASSERT_EQUAL_PTR(card, s_caps_fixture.card);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, s_caps_fixture.old_caps);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          s_caps_fixture.new_caps);
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_HFP,
                          s_caps_fixture.observed_profile);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_caps_fixture.reenter_result);

    s_caps_fixture.observe_profile = false;
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_UINT(2, s_caps_fixture.calls);
}

void test_acmf_bt_caps_callback_lifecycle_reentry_fails_without_deadlock(void)
{
    bool completed;
    acmf_card_t *card;

    memset(&s_caps_fixture, 0, sizeof(s_caps_fixture));
    memset(&s_profile_thread, 0, sizeof(s_profile_thread));
    TEST_ASSERT_EQUAL_INT(0, acmf_on_caps_changed(caps_changed));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());

    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);
    s_caps_fixture.register_card = true;
    s_caps_fixture.register_result = 0;
    s_caps_fixture.unregister_card = true;
    s_caps_fixture.unregister_result = -EIO;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_profile_thread.thread, NULL,
                                             set_hfp_profile_thread,
                                             &s_profile_thread));
    s_profile_thread.active = true;
    completed = wait_for_lifecycle_done(&s_profile_thread, 500U);
    if (!completed) {
        (void)pthread_cancel(s_profile_thread.thread);
        (void)pthread_join(s_profile_thread.thread, NULL);
        s_profile_thread.active = false;
        TEST_FAIL_MESSAGE("profile callback lifecycle reentry timed out");
    }
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_profile_thread.thread, NULL));
    s_profile_thread.active = false;

    TEST_ASSERT_EQUAL_INT(0, s_profile_thread.result);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_caps_fixture.register_result);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_caps_fixture.unregister_result);
    TEST_ASSERT_EQUAL_PTR(card, acmf_card_find("bluetooth"));
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          acmf_card_get_caps(card));
}

void test_acmf_bt_profile_change_reconciles_card_after_concurrent_register(void)
{
    acmf_card_t *card;

    memset(&s_register_thread, 0, sizeof(s_register_thread));
    memset(&s_profile_thread, 0, sizeof(s_profile_thread));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP));
    acmf_bt_test_set_block_register(true);
    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&s_register_thread.thread, NULL,
                          register_bt_thread, &s_register_thread));
    s_register_thread.active = true;
    for (unsigned int waited = 0U;
         waited < 500U && !acmf_bt_test_is_register_blocked(); ++waited) {
        (void)lisa_thread_mdelay(1U);
    }
    TEST_ASSERT_TRUE(acmf_bt_test_is_register_blocked());

    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&s_profile_thread.thread, NULL,
                          set_hfp_profile_thread, &s_profile_thread));
    s_profile_thread.active = true;
    (void)lisa_thread_mdelay(20U);
    TEST_ASSERT_FALSE(__atomic_load_n(&s_profile_thread.done,
                                      __ATOMIC_ACQUIRE));

    acmf_bt_test_set_block_register(false);
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_register_thread.thread, NULL));
    s_register_thread.active = false;
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_profile_thread.thread, NULL));
    s_profile_thread.active = false;
    TEST_ASSERT_EQUAL_INT(0, s_register_thread.result);
    TEST_ASSERT_EQUAL_INT(0, s_profile_thread.result);
    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          acmf_card_get_caps(card));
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

void test_acmf_bt_prepare_a2dp_returns_pending_and_completes_generation(void)
{
    const uint32_t generation = 0x12345678U;
    fake_bt_snapshot_t snapshot;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);

    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_bt_prepare_a2dp_async(generation, prepare_complete,
                                   &s_prepare_fixture));
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.open_calls);
    TEST_ASSERT_EQUAL_UINT(0, s_prepare_fixture.calls);

    fake_bt_complete_open(48000, 2);

    TEST_ASSERT_EQUAL_UINT(1, s_prepare_fixture.calls);
    TEST_ASSERT_EQUAL_UINT32(generation, s_prepare_fixture.generation);
    TEST_ASSERT_EQUAL_INT(0, s_prepare_fixture.status);
    TEST_ASSERT_EQUAL_PTR(&s_prepare_fixture, s_prepare_fixture.user_data);
}

void test_acmf_bt_prepare_completion_makes_handle_open_immediate(void)
{
    const acmf_config_t format = {16000, 1, 16};
    fake_bt_snapshot_t snapshot;
    acmf_handle_t *handle;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);
    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_bt_prepare_a2dp_async(7U, prepare_complete, NULL));
    fake_bt_complete_open(48000, 2);

    handle = acmf_adapter_track_handle(
        acmf_handle_open("bluetooth", ACMF_CAP_OUTPUT, &format));
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.open_calls);
}

void test_acmf_bt_prepare_returns_ready_when_a2dp_is_already_open(void)
{
    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    register_a2dp_for_prepare();
    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_bt_prepare_a2dp_async(1U, prepare_complete, NULL));
    TEST_ASSERT_EQUAL_UINT(1, s_prepare_fixture.calls);

    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_READY,
        acmf_bt_prepare_a2dp_async(2U, prepare_complete, NULL));
    TEST_ASSERT_EQUAL_UINT(1, s_prepare_fixture.calls);
}

void test_acmf_bt_prepare_completion_lifecycle_reentry_fails_without_deadlock(void)
{
    bool completed;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    memset(&s_prepare_thread, 0, sizeof(s_prepare_thread));
    register_a2dp_for_prepare();
    s_prepare_fixture.reenter_lifecycle = true;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&s_prepare_thread.thread, NULL,
                                             prepare_a2dp_thread,
                                             &s_prepare_thread));
    s_prepare_thread.active = true;
    completed = wait_for_lifecycle_done(&s_prepare_thread, 500U);
    if (!completed) {
        (void)pthread_cancel(s_prepare_thread.thread);
        (void)pthread_join(s_prepare_thread.thread, NULL);
        s_prepare_thread.active = false;
        TEST_FAIL_MESSAGE("prepare completion lifecycle reentry timed out");
    }
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_prepare_thread.thread, NULL));
    s_prepare_thread.active = false;

    TEST_ASSERT_EQUAL_INT(ACMF_BT_PREPARE_PENDING, s_prepare_thread.result);
    TEST_ASSERT_EQUAL_UINT(1, s_prepare_fixture.calls);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_prepare_fixture.profile_result);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_prepare_fixture.profile_caps_result);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_prepare_fixture.register_result);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_prepare_fixture.unregister_result);
    TEST_ASSERT_NOT_NULL(acmf_card_find("bluetooth"));
}

void test_acmf_bt_async_prepare_completion_restores_lifecycle_apis(void)
{
    acmf_card_t *card;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);
    s_prepare_fixture.reenter_lifecycle = true;

    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_bt_prepare_a2dp_async(42U, prepare_complete,
                                   &s_prepare_fixture));
    TEST_ASSERT_EQUAL_UINT(0, s_prepare_fixture.calls);

    fake_bt_complete_open(48000U, 2U);

    TEST_ASSERT_EQUAL_UINT(1, s_prepare_fixture.calls);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_prepare_fixture.profile_result);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_prepare_fixture.profile_caps_result);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_prepare_fixture.register_result);
    TEST_ASSERT_EQUAL_INT(-EBUSY, s_prepare_fixture.unregister_result);
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_A2DP, acmf_bt_get_profile());
    TEST_ASSERT_EQUAL_UINT32(ACMF_BT_PROFILE_CAP_A2DP,
                             acmf_bt_get_profile_caps());
    card = acmf_card_find("bluetooth");
    TEST_ASSERT_NOT_NULL(card);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_OUTPUT, acmf_card_get_caps(card));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile_caps(0U));
    TEST_ASSERT_EQUAL_UINT32(0U, acmf_bt_get_profile_caps());
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_set_profile(ACMF_BT_PROFILE_HFP));
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PROFILE_HFP, acmf_bt_get_profile());
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    TEST_ASSERT_EQUAL_PTR(card, acmf_card_find("bluetooth"));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_unregister());
    TEST_ASSERT_NULL(acmf_card_find("bluetooth"));
}

void test_acmf_bt_cancel_matching_prepare_aborts_and_suppresses_callback(void)
{
    fake_bt_snapshot_t snapshot;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);
    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_bt_prepare_a2dp_async(10U, prepare_complete, NULL));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_cancel_a2dp_prepare(10U));
    fake_bt_complete_open(48000, 2);

    TEST_ASSERT_EQUAL_UINT(0, s_prepare_fixture.calls);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.abort_calls);
    TEST_ASSERT_FALSE(snapshot.profile_open);
}

void test_acmf_bt_cancel_stale_generation_leaves_prepare_running(void)
{
    fake_bt_snapshot_t snapshot;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);
    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_bt_prepare_a2dp_async(20U, prepare_complete, NULL));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_cancel_a2dp_prepare(19U));
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(0, snapshot.abort_calls);

    fake_bt_complete_open(48000, 2);
    TEST_ASSERT_EQUAL_UINT(1, s_prepare_fixture.calls);
    TEST_ASSERT_EQUAL_UINT32(20U, s_prepare_fixture.generation);
}

void test_acmf_bt_late_completion_from_canceled_request_cannot_complete_next_prepare(void)
{
    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);

    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_bt_prepare_a2dp_async(40U, prepare_complete, NULL));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_cancel_a2dp_prepare(40U));
    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_bt_prepare_a2dp_async(41U, prepare_complete, NULL));

    fake_bt_complete_stale_open(48000, 2);
    TEST_ASSERT_EQUAL_UINT(0, s_prepare_fixture.calls);

    fake_bt_complete_open(48000, 2);
    TEST_ASSERT_EQUAL_UINT(1, s_prepare_fixture.calls);
    TEST_ASSERT_EQUAL_UINT32(41U, s_prepare_fixture.generation);
}

void test_acmf_bt_stop_closes_profile_when_cancel_loses_to_vintf_completion(void)
{
    fake_bt_snapshot_t snapshot;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);
    TEST_ASSERT_EQUAL_INT(
        ACMF_BT_PREPARE_PENDING,
        acmf_bt_prepare_a2dp_async(30U, prepare_complete, NULL));

    /* Model VINTF reaching OPENED just before card_bt observes completion. */
    fake_bt_set_abort_result(BT_AUDIO_ERR_INVALID_STATE);
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_cancel_a2dp_prepare(30U));
    TEST_ASSERT_EQUAL_INT(0, acmf_bt_stop_stream());

    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.abort_calls);
    TEST_ASSERT_EQUAL_UINT(1, snapshot.close_calls);
    TEST_ASSERT_FALSE(snapshot.profile_open);
    TEST_ASSERT_EQUAL_UINT(0, s_prepare_fixture.calls);
}

void test_acmf_bt_prepare_rejects_unavailable_a2dp(void)
{
    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    TEST_ASSERT_EQUAL_INT(
        -ENODEV,
        acmf_bt_prepare_a2dp_async(1U, prepare_complete, NULL));

    TEST_ASSERT_EQUAL_INT(0, acmf_bt_register());
    TEST_ASSERT_EQUAL_INT(
        -ENOTSUP,
        acmf_bt_prepare_a2dp_async(2U, prepare_complete, NULL));
    TEST_ASSERT_EQUAL_UINT(0, s_prepare_fixture.calls);
}

void test_acmf_bt_unregister_waits_for_active_prepare(void)
{
    fake_bt_snapshot_t snapshot;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    memset(&s_prepare_thread, 0, sizeof(s_prepare_thread));
    memset(&s_unregister_thread, 0, sizeof(s_unregister_thread));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);
    fake_bt_set_block_open(true);

    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&s_prepare_thread.thread, NULL,
                          prepare_a2dp_thread, &s_prepare_thread));
    s_prepare_thread.active = true;
    TEST_ASSERT_TRUE(fake_bt_wait_for_open_blocked(500));
    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&s_unregister_thread.thread, NULL,
                          unregister_bt_thread, &s_unregister_thread));
    s_unregister_thread.active = true;
    (void)lisa_thread_mdelay(20U);
    TEST_ASSERT_FALSE(__atomic_load_n(&s_unregister_thread.done,
                                      __ATOMIC_ACQUIRE));

    fake_bt_set_block_open(false);
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_prepare_thread.thread, NULL));
    s_prepare_thread.active = false;
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_unregister_thread.thread, NULL));
    s_unregister_thread.active = false;
    TEST_ASSERT_EQUAL_INT(ACMF_BT_PREPARE_PENDING, s_prepare_thread.result);
    TEST_ASSERT_EQUAL_INT(0, s_unregister_thread.result);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_FALSE(snapshot.profile_open);
    TEST_ASSERT_NULL(acmf_card_find("bluetooth"));
}

void test_acmf_bt_stop_during_prepare_launch_returns_canceled(void)
{
    fake_bt_snapshot_t snapshot;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    memset(&s_prepare_thread, 0, sizeof(s_prepare_thread));
    memset(&s_stop_thread, 0, sizeof(s_stop_thread));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);
    fake_bt_set_block_open(true);

    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&s_prepare_thread.thread, NULL,
                          prepare_a2dp_thread, &s_prepare_thread));
    s_prepare_thread.active = true;
    TEST_ASSERT_TRUE(fake_bt_wait_for_open_blocked(500));
    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&s_stop_thread.thread, NULL,
                          stop_bt_thread, &s_stop_thread));
    s_stop_thread.active = true;
    (void)lisa_thread_mdelay(20U);
    TEST_ASSERT_FALSE(__atomic_load_n(&s_stop_thread.done, __ATOMIC_ACQUIRE));
    fake_bt_set_block_open(false);
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_prepare_thread.thread, NULL));
    s_prepare_thread.active = false;
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_stop_thread.thread, NULL));
    s_stop_thread.active = false;

    TEST_ASSERT_EQUAL_INT(-ECANCELED, s_prepare_thread.result);
    TEST_ASSERT_EQUAL_INT(0, s_stop_thread.result);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_FALSE(snapshot.profile_open);
    TEST_ASSERT_EQUAL_UINT(0, s_prepare_fixture.calls);
}

void test_acmf_bt_cancel_during_prepare_launch_aborts_opened_route(void)
{
    fake_bt_snapshot_t snapshot;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    memset(&s_prepare_thread, 0, sizeof(s_prepare_thread));
    memset(&s_cancel_thread, 0, sizeof(s_cancel_thread));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);
    fake_bt_set_block_open(true);

    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&s_prepare_thread.thread, NULL,
                          prepare_a2dp_thread, &s_prepare_thread));
    s_prepare_thread.active = true;
    TEST_ASSERT_TRUE(fake_bt_wait_for_open_blocked(500));
    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&s_cancel_thread.thread, NULL,
                          cancel_bt_thread, &s_cancel_thread));
    s_cancel_thread.active = true;
    (void)lisa_thread_mdelay(20U);
    TEST_ASSERT_FALSE(__atomic_load_n(&s_cancel_thread.done,
                                      __ATOMIC_ACQUIRE));

    fake_bt_set_block_open(false);
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_prepare_thread.thread, NULL));
    s_prepare_thread.active = false;
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_cancel_thread.thread, NULL));
    s_cancel_thread.active = false;

    TEST_ASSERT_EQUAL_INT(-ECANCELED, s_prepare_thread.result);
    TEST_ASSERT_EQUAL_INT(0, s_cancel_thread.result);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.abort_calls);
    TEST_ASSERT_FALSE(snapshot.profile_open);
    TEST_ASSERT_EQUAL_UINT(0, s_prepare_fixture.calls);
}

void test_acmf_bt_cancel_during_prepare_launch_is_bounded(void)
{
    fake_bt_snapshot_t snapshot;

    memset(&s_prepare_fixture, 0, sizeof(s_prepare_fixture));
    memset(&s_prepare_thread, 0, sizeof(s_prepare_thread));
    register_a2dp_for_prepare();
    fake_bt_set_auto_complete(false);
    fake_bt_set_block_open(true);

    TEST_ASSERT_EQUAL_INT(
        0, pthread_create(&s_prepare_thread.thread, NULL,
                          prepare_a2dp_thread, &s_prepare_thread));
    s_prepare_thread.active = true;
    TEST_ASSERT_TRUE(fake_bt_wait_for_open_blocked(500));

    TEST_ASSERT_EQUAL_INT(-ETIMEDOUT, acmf_bt_cancel_a2dp_prepare(40U));
    fake_bt_set_block_open(false);
    TEST_ASSERT_EQUAL_INT(0, pthread_join(s_prepare_thread.thread, NULL));
    s_prepare_thread.active = false;

    TEST_ASSERT_EQUAL_INT(-ECANCELED, s_prepare_thread.result);
    TEST_ASSERT_TRUE(fake_bt_get_snapshot(&snapshot));
    TEST_ASSERT_EQUAL_UINT(1, snapshot.abort_calls);
    TEST_ASSERT_FALSE(snapshot.profile_open);
}

void run_acmf_bt_tests(void)
{
    RUN_TEST(test_acmf_bt_profile_and_profile_caps_validate_and_round_trip);
    RUN_TEST(test_acmf_bt_dynamic_register_and_unregister_are_idempotent);
    RUN_TEST(test_acmf_bt_unregister_notifies_route_lost_observer);
    RUN_TEST(test_acmf_bt_route_lost_profile_reentry_fails_without_deadlock);
    RUN_TEST(test_acmf_bt_register_failure_does_not_claim_duplicate_card);
    RUN_TEST(test_acmf_bt_profile_updates_real_card_caps_and_callback);
    RUN_TEST(test_acmf_bt_caps_callback_lifecycle_reentry_fails_without_deadlock);
    RUN_TEST(test_acmf_bt_profile_change_reconciles_card_after_concurrent_register);
    RUN_TEST(test_acmf_bt_cap_update_reroutes_default_proxy_both_directions);
    RUN_TEST(test_acmf_bt_a2dp_only_rejects_hfp_and_clamps_caps);
    RUN_TEST(test_acmf_bt_prepare_a2dp_returns_pending_and_completes_generation);
    RUN_TEST(test_acmf_bt_prepare_completion_makes_handle_open_immediate);
    RUN_TEST(test_acmf_bt_prepare_returns_ready_when_a2dp_is_already_open);
    RUN_TEST(test_acmf_bt_prepare_completion_lifecycle_reentry_fails_without_deadlock);
    RUN_TEST(test_acmf_bt_async_prepare_completion_restores_lifecycle_apis);
    RUN_TEST(test_acmf_bt_cancel_matching_prepare_aborts_and_suppresses_callback);
    RUN_TEST(test_acmf_bt_cancel_stale_generation_leaves_prepare_running);
    RUN_TEST(test_acmf_bt_late_completion_from_canceled_request_cannot_complete_next_prepare);
    RUN_TEST(test_acmf_bt_stop_closes_profile_when_cancel_loses_to_vintf_completion);
    RUN_TEST(test_acmf_bt_prepare_rejects_unavailable_a2dp);
    RUN_TEST(test_acmf_bt_unregister_waits_for_active_prepare);
    RUN_TEST(test_acmf_bt_stop_during_prepare_launch_returns_canceled);
    RUN_TEST(test_acmf_bt_cancel_during_prepare_launch_aborts_opened_route);
    RUN_TEST(test_acmf_bt_cancel_during_prepare_launch_is_bounded);
}
