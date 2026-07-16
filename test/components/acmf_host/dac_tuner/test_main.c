#include "acmf_test_support.h"
#include "acmf.h"
#include "fake_runtime.h"
#include "fake_tunner_api.h"
#include "unity.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#define DAC_TUNER_TRACK_MAX 8U

static void *s_handles[DAC_TUNER_TRACK_MAX];
static void *s_cards[DAC_TUNER_TRACK_MAX];

static void *track(void **items, void *item)
{
    if (item == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < DAC_TUNER_TRACK_MAX; ++i) {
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

acmf_card_t *acmf_dac_tuner_track_card(acmf_card_t *card)
{
    acmf_card_t *tracked = track(s_cards, card);

    if (card != NULL && tracked == NULL) {
        (void)acmf_card_unregister(card);
    }
    return tracked;
}

acmf_handle_t *acmf_dac_tuner_track_handle(acmf_handle_t *handle)
{
    acmf_handle_t *tracked = track(s_handles, handle);

    if (handle != NULL && tracked == NULL) {
        (void)acmf_handle_close(handle);
    }
    return tracked;
}

int acmf_dac_tuner_close_handle(acmf_handle_t *handle)
{
    int result = acmf_handle_close(handle);

    if (result == 0 || result == -ENODEV) {
        for (size_t i = 0; i < DAC_TUNER_TRACK_MAX; ++i) {
            if (s_handles[i] == handle) {
                s_handles[i] = NULL;
                break;
            }
        }
    }
    return result;
}

int acmf_dac_tuner_unregister_card(acmf_card_t *card)
{
    int result = acmf_card_unregister(card);

    if (result == 0 || result == -ENODEV) {
        for (size_t i = 0; i < DAC_TUNER_TRACK_MAX; ++i) {
            if (s_cards[i] == card) {
                s_cards[i] = NULL;
                break;
            }
        }
    }
    return result;
}

void setUp(void)
{
    acmf_test_reset();
    fake_tunner_reset();
}

void tearDown(void)
{
    int errors = 0;

    for (size_t i = 0; i < DAC_TUNER_TRACK_MAX; ++i) {
        if (s_handles[i] != NULL) {
            int result = acmf_handle_close(s_handles[i]);

            if (result != 0 && result != -ENODEV) {
                errors++;
            }
            s_handles[i] = NULL;
        }
    }
    for (size_t i = 0; i < DAC_TUNER_TRACK_MAX; ++i) {
        if (s_cards[i] != NULL) {
            int result = acmf_card_unregister(s_cards[i]);

            if (result != 0 && result != -ENODEV) {
                errors++;
            }
            s_cards[i] = NULL;
        }
    }
    if (errors != 0) {
        fprintf(stderr, "DAC tuner teardown failures: %d\n", errors);
        abort();
    }
    fake_tunner_reset();
    acmf_test_assert_clean();
}

int main(void)
{
    if (acmf_init() != 0) {
        return 2;
    }
    fake_runtime_capture_baseline();
    UNITY_BEGIN();
    run_card_dac_tuner_tests();
    return UNITY_END();
}
