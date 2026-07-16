#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "acmf.h"
#include "acmf_test_support.h"
#include "fake_card.h"
#include "unity.h"

#define TRACKED_HANDLES_MAX CONFIG_ACMF_MAX_HANDLES
#define TRACKED_CARDS_MAX CONFIG_ACMF_MAX_CARDS
#define TRACKED_FAKES_MAX (CONFIG_ACMF_MAX_CARDS + 4)
#define TRACKED_MUTEXES_MAX 4

typedef struct {
    void *handles[TRACKED_HANDLES_MAX];
    void *cards[TRACKED_CARDS_MAX];
    /* fake_card_t owners are opaque registry keys; cleanup never dereferences them. */
    void *fakes[TRACKED_FAKES_MAX];
    void *mutexes[TRACKED_MUTEXES_MAX];
    bool caps_callback_registered;
} acmf_core_tracker_t;

static acmf_core_tracker_t s_tracker;

static bool track_pointer(void **slots, size_t count, void *pointer)
{
    size_t empty = count;

    if (pointer == NULL) {
        return true;
    }
    for (size_t i = 0; i < count; ++i) {
        if (slots[i] == pointer) {
            return true;
        }
        if (empty == count && slots[i] == NULL) {
            empty = i;
        }
    }
    if (empty == count) {
        return false;
    }
    slots[empty] = pointer;
    return true;
}

static void untrack_pointer(void **slots, size_t count, const void *pointer)
{
    for (size_t i = 0; i < count; ++i) {
        if (slots[i] == pointer) {
            slots[i] = NULL;
            return;
        }
    }
}

static bool tracker_empty(void)
{
    for (size_t i = 0; i < TRACKED_HANDLES_MAX; ++i) {
        if (s_tracker.handles[i] != NULL) {
            return false;
        }
    }
    for (size_t i = 0; i < TRACKED_CARDS_MAX; ++i) {
        if (s_tracker.cards[i] != NULL) {
            return false;
        }
    }
    for (size_t i = 0; i < TRACKED_FAKES_MAX; ++i) {
        if (s_tracker.fakes[i] != NULL) {
            return false;
        }
    }
    for (size_t i = 0; i < TRACKED_MUTEXES_MAX; ++i) {
        if (s_tracker.mutexes[i] != NULL) {
            return false;
        }
    }
    return !s_tracker.caps_callback_registered && !acmf_loopback_active();
}

bool acmf_core_tracker_begin(void)
{
    if (!tracker_empty()) {
        return false;
    }
    memset(&s_tracker, 0, sizeof(s_tracker));
    return true;
}

bool acmf_core_track_handle(acmf_handle_t *handle)
{
    return track_pointer(s_tracker.handles, TRACKED_HANDLES_MAX, handle);
}

void acmf_core_untrack_handle(acmf_handle_t *handle)
{
    untrack_pointer(s_tracker.handles, TRACKED_HANDLES_MAX, handle);
}

bool acmf_core_track_card(acmf_card_t *card)
{
    return track_pointer(s_tracker.cards, TRACKED_CARDS_MAX, card);
}

void acmf_core_untrack_card(acmf_card_t *card)
{
    untrack_pointer(s_tracker.cards, TRACKED_CARDS_MAX, card);
}

bool acmf_core_track_fake(fake_card_t *fake)
{
    return track_pointer(s_tracker.fakes, TRACKED_FAKES_MAX, fake);
}

void acmf_core_untrack_fake(fake_card_t *fake)
{
    untrack_pointer(s_tracker.fakes, TRACKED_FAKES_MAX, fake);
}

bool acmf_core_track_mutex(pthread_mutex_t *mutex)
{
    return track_pointer(s_tracker.mutexes, TRACKED_MUTEXES_MAX, mutex);
}

void acmf_core_untrack_mutex(pthread_mutex_t *mutex)
{
    untrack_pointer(s_tracker.mutexes, TRACKED_MUTEXES_MAX, mutex);
}

void acmf_core_track_caps_callback(bool registered)
{
    s_tracker.caps_callback_registered = registered;
}

static int acmf_core_tracker_cleanup(void)
{
    int errors = 0;

    if (acmf_loopback_active() && acmf_loopback_stop() != 0) {
        errors++;
    }

    if (s_tracker.caps_callback_registered) {
        if (acmf_on_caps_changed(NULL) == 0) {
            s_tracker.caps_callback_registered = false;
        } else {
            errors++;
        }
    }

    /* Drain driver callbacks before handle close frees capture buffers. */
    for (size_t i = 0; i < TRACKED_FAKES_MAX; ++i) {
        fake_card_t *fake = s_tracker.fakes[i];

        if (fake != NULL && !fake_card_wait_callbacks_idle(fake, 1000)) {
            errors++;
        }
    }

    for (size_t i = 0; i < TRACKED_HANDLES_MAX; ++i) {
        acmf_handle_t *handle = s_tracker.handles[i];
        int capture_result;
        int close_result;

        if (handle == NULL) {
            continue;
        }
        capture_result = acmf_handle_capture_unregister(handle);
        if (capture_result != 0 && capture_result != -ENODEV) {
            errors++;
        }
        close_result = acmf_handle_close(handle);
        if (close_result == 0 || close_result == -ENODEV) {
            s_tracker.handles[i] = NULL;
        } else {
            errors++;
        }
    }

    for (size_t i = 0; i < TRACKED_CARDS_MAX; ++i) {
        acmf_card_t *card = s_tracker.cards[i];
        int result;

        if (card == NULL) {
            continue;
        }
        result = acmf_card_unregister(card);
        if (result == 0 || result == -ENODEV) {
            s_tracker.cards[i] = NULL;
        } else {
            errors++;
        }
    }

    for (size_t i = 0; i < TRACKED_FAKES_MAX; ++i) {
        fake_card_t *fake = s_tracker.fakes[i];

        if (fake == NULL) {
            continue;
        }
        if (!fake_card_wait_callbacks_idle(fake, 1000)) {
            errors++;
        }
        if (fake_card_deinit(fake)) {
            s_tracker.fakes[i] = NULL;
        } else {
            errors++;
        }
    }

    for (size_t i = 0; i < TRACKED_MUTEXES_MAX; ++i) {
        pthread_mutex_t *mutex = s_tracker.mutexes[i];

        if (mutex == NULL) {
            continue;
        }
        if (pthread_mutex_destroy(mutex) == 0) {
            s_tracker.mutexes[i] = NULL;
        } else {
            errors++;
        }
    }

    if (errors != 0) {
        fprintf(stderr, "acmf core tracker cleanup errors: %d\n", errors);
    }
    return errors;
}

void setUp(void)
{
    TEST_ASSERT_TRUE_MESSAGE(acmf_core_tracker_begin(),
                             "previous ACMF test cleanup incomplete");
    acmf_test_reset();
}

void tearDown(void)
{
    int cleanup_errors = acmf_core_tracker_cleanup();

    acmf_test_assert_clean();
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, cleanup_errors,
                                  "ACMF tracker cleanup failures");
}

int main(void)
{
    UNITY_BEGIN();
    run_acmf_core_tests();
    run_acmf_capture_tests();
    run_acmf_loopback_tests();
    run_audio_resample_tests();
    return UNITY_END();
}
