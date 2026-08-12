#include "acmf_test_support.h"
#include "acmf.h"
#include "fake_runtime.h"
#include "bt_audio_interface_virtual.h"
#include "acmf_bt.h"
#include "lisa_audio.h"
#include "lisa_device.h"
#include "lisa_i2s.h"
#include "unity.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ADAPTER_TRACK_MAX 8
#define ADAPTER_DRAIN_SLICE_MS 100U
#define ADAPTER_DRAIN_BUDGET_MS 8000U

int card_adc_test_cleanup_concurrency(void);
int card_bt_test_cleanup_concurrency(void);
int acmf_bt_test_cleanup_concurrency(void);

static void *s_handles[ADAPTER_TRACK_MAX];
static void *s_cards[ADAPTER_TRACK_MAX];

static void *track(void **items, void *item)
{
    if (item == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < ADAPTER_TRACK_MAX; ++i) {
        if (items[i] == item) {
            return item;
        }
        if (items[i] == NULL) {
            items[i] = item;
            return item;
        }
    }
    return NULL;
}

acmf_card_t *acmf_adapter_track_card(acmf_card_t *card)
{
    acmf_card_t *tracked = track(s_cards, card);

    if (card != NULL && tracked == NULL) {
        (void)acmf_card_unregister(card);
    }
    return tracked;
}

acmf_handle_t *acmf_adapter_track_handle(acmf_handle_t *handle)
{
    acmf_handle_t *tracked = track(s_handles, handle);

    if (handle != NULL && tracked == NULL) {
        (void)acmf_handle_close(handle);
    }
    return tracked;
}

int acmf_adapter_close_handle(acmf_handle_t *handle)
{
    int result = acmf_handle_close(handle);

    if (result == 0 || result == -ENODEV) {
        for (size_t i = 0; i < ADAPTER_TRACK_MAX; ++i) {
            if (s_handles[i] == handle) {
                s_handles[i] = NULL;
                break;
            }
        }
    }
    return result;
}

int acmf_adapter_unregister_card(acmf_card_t *card)
{
    int result = acmf_card_unregister(card);

    if (result == 0 || result == -ENODEV) {
        for (size_t i = 0; i < ADAPTER_TRACK_MAX; ++i) {
            if (s_cards[i] == card) {
                s_cards[i] = NULL;
                break;
            }
        }
    }
    return result;
}

bool acmf_adapter_drain_audio_callbacks(unsigned int total_budget_ms)
{
    unsigned int remaining = total_budget_ms;

    fake_lisa_audio_clear_callback();
    for (;;) {
        unsigned int slice = remaining < ADAPTER_DRAIN_SLICE_MS ?
                             remaining : ADAPTER_DRAIN_SLICE_MS;

        if (fake_lisa_audio_wait_callbacks_idle(slice)) {
            return true;
        }
        if (remaining <= slice) {
            return false;
        }
        remaining -= slice;
    }
}

void acmf_adapter_require_audio_callbacks_drained(unsigned int total_budget_ms)
{
    if (acmf_adapter_drain_audio_callbacks(total_budget_ms)) {
        return;
    }
    fprintf(stderr,
            "adapter teardown: audio callbacks still active after %u ms; "
            "resources were not released\n",
            total_budget_ms);
    abort();
}

void setUp(void)
{
    acmf_test_reset();
    fake_lisa_device_reset();
    fake_lisa_audio_reset();
    fake_lisa_i2s_reset();
    fake_bt_reset();
    (void)acmf_bt_set_route_lost_callback(NULL, NULL);
    (void)acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP);
    (void)acmf_bt_set_profile_caps(0);
    (void)acmf_on_caps_changed(NULL);
}

void tearDown(void)
{
    int errors = 0;

    if (card_adc_test_cleanup_concurrency() != 0) {
        fputs("adapter teardown: callback fixture thread join failed\n", stderr);
        abort();
    }
    if (card_bt_test_cleanup_concurrency() != 0) {
        fputs("adapter teardown: BT helper thread join failed\n", stderr);
        abort();
    }
    if (acmf_bt_test_cleanup_concurrency() != 0) {
        fputs("adapter teardown: BT lifecycle thread join failed\n", stderr);
        abort();
    }
    if (!fake_bt_disable_callbacks_and_wait(ADAPTER_DRAIN_BUDGET_MS)) {
        fputs("adapter teardown: BT callbacks failed to drain\n", stderr);
        abort();
    }
    acmf_adapter_require_audio_callbacks_drained(ADAPTER_DRAIN_BUDGET_MS);
    for (size_t i = 0; i < ADAPTER_TRACK_MAX; ++i) {
        if (s_handles[i] != NULL) {
            acmf_handle_t *handle = s_handles[i];
            int result = acmf_handle_capture_unregister(handle);
            if (result != 0 && result != -ENODEV) {
                errors++;
            }
            result = acmf_handle_close(handle);
            if (result != 0 && result != -ENODEV) {
                errors++;
            }
            s_handles[i] = NULL;
        }
    }
    if (acmf_bt_unregister() != 0) {
        errors++;
    }
    for (size_t i = 0; i < ADAPTER_TRACK_MAX; ++i) {
        if (s_cards[i] != NULL) {
            int result = acmf_card_unregister(s_cards[i]);
            if (result != 0 && result != -ENODEV) {
                errors++;
            }
            s_cards[i] = NULL;
        }
    }
    acmf_test_assert_clean();
    (void)acmf_on_caps_changed(NULL);
    (void)acmf_bt_set_profile(ACMF_BT_PROFILE_A2DP);
    (void)acmf_bt_set_profile_caps(0);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, errors, "adapter cleanup failures");
}

int main(void)
{
    if (acmf_init() != 0) {
        return 2;
    }
    fake_runtime_capture_baseline();
    UNITY_BEGIN();
    run_card_adc_tests();
    run_card_dac_tests();
    run_card_i2s_tests();
    run_card_bt_tests();
    run_acmf_bt_tests();
    return UNITY_END();
}
