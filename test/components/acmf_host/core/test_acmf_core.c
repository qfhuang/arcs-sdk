#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "acmf.h"
#include "acmf_test_support.h"
#include "fake_card.h"
#include "fake_runtime.h"
#include "lisa_thread.h"
#include "unity.h"

static const acmf_config_t s_mono_16k = {
    .sample_rate = 16000,
    .channels = 1,
    .bits_per_sample = 16,
};

#define SCRIPTED_OUTPUT_MAX_RESULTS 8
#define SCRIPTED_OUTPUT_MAX_SAMPLES 32

typedef struct {
    uint32_t sample_rate;
    uint8_t channels;
    int results[SCRIPTED_OUTPUT_MAX_RESULTS];
    uint32_t result_delay_ms[SCRIPTED_OUTPUT_MAX_RESULTS];
    int result_count;
    int call_count;
    int16_t written[SCRIPTED_OUTPUT_MAX_SAMPLES];
    int written_samples;
    bool synchronize_writes;
    bool first_zero_seen;
    bool allow_second_write;
    bool require_tracked_data;
    bool data_was_tracked;
    int set_hw_config_calls;
    int set_hw_config_result;
    int reset_output_calls;
    int reset_output_result;
    pthread_mutex_t sync_mutex;
    pthread_cond_t sync_cond;
} scripted_output_card_t;

static int scripted_output_open(void *ctx)
{
    (void)ctx;
    return 0;
}

static void scripted_output_close(void *ctx)
{
    (void)ctx;
}

static int scripted_output_get_hw_config(void *ctx, acmf_hw_config_t *cfg)
{
    scripted_output_card_t *card = ctx;

    *cfg = (acmf_hw_config_t){
        .sample_rate = card->sample_rate,
        .channels = card->channels,
        .bits_per_sample = 16,
    };
    return 0;
}

static int scripted_output_write(void *ctx, const int16_t *data, int samples)
{
    scripted_output_card_t *card = ctx;
    int call_index;
    int result;
    uint32_t delay_ms;

    if (card->call_count >= card->result_count) {
        return -EIO;
    }

    call_index = card->call_count;
    result = card->results[call_index];
    delay_ms = card->result_delay_ms[call_index];
    card->call_count++;

    if (card->synchronize_writes) {
        pthread_mutex_lock(&card->sync_mutex);
        if (call_index == 0) {
            card->first_zero_seen = true;
            pthread_cond_broadcast(&card->sync_cond);
        } else if (call_index == 1) {
            while (!card->allow_second_write) {
                pthread_cond_wait(&card->sync_cond, &card->sync_mutex);
            }
        }
        pthread_mutex_unlock(&card->sync_mutex);
    }

    if (delay_ms > 0U && lisa_thread_mdelay(delay_ms) != LISA_OK) {
        return -EAGAIN;
    }
    if (result > 0 && card->require_tracked_data) {
        card->data_was_tracked = fake_runtime_is_allocation_tracked(data);
        if (!card->data_was_tracked) {
            return -EIO;
        }
    }
    if (result > 0 && result <= samples &&
        result <= SCRIPTED_OUTPUT_MAX_SAMPLES - card->written_samples) {
        memcpy(card->written + card->written_samples, data,
               (size_t)result * sizeof(*data));
        card->written_samples += result;
    }
    return result;
}

static int scripted_output_set_hw_config(void *ctx, const acmf_hw_config_t *cfg)
{
    scripted_output_card_t *card = ctx;

    card->set_hw_config_calls++;
    if (card->set_hw_config_result != 0) {
        return card->set_hw_config_result;
    }
    card->sample_rate = cfg->sample_rate;
    card->channels = cfg->channels;
    return 0;
}

static int scripted_output_reset_output(void *ctx, uint32_t fade_ms)
{
    scripted_output_card_t *card = ctx;

    (void)fade_ms;
    card->reset_output_calls++;
    return card->reset_output_result;
}

static const acmf_ops_t s_scripted_output_ops = {
    .open = scripted_output_open,
    .close = scripted_output_close,
    .write = scripted_output_write,
    .get_hw_config = scripted_output_get_hw_config,
    .set_hw_config = scripted_output_set_hw_config,
    .reset_output = scripted_output_reset_output,
};

typedef struct {
    acmf_handle_t *handle;
    const int16_t *data;
    int samples;
    int result;
    pthread_mutex_t *start_mutex;
    pthread_cond_t *start_cond;
    bool *started;
    pthread_mutex_t *result_mutex;
    pthread_cond_t *result_cond;
    bool *finished;
} frame_write_thread_t;

typedef struct {
    acmf_handle_t *handle;
    int result;
    pthread_mutex_t *start_mutex;
    pthread_cond_t *start_cond;
    bool *started;
    pthread_mutex_t *result_mutex;
    pthread_cond_t *result_cond;
    bool *finished;
} reset_output_thread_t;

static void *write_frame_timeout_thread(void *arg)
{
    frame_write_thread_t *request = arg;

    if (request->start_mutex != NULL && request->start_cond != NULL &&
        request->started != NULL) {
        pthread_mutex_lock(request->start_mutex);
        *request->started = true;
        pthread_cond_broadcast(request->start_cond);
        pthread_mutex_unlock(request->start_mutex);
    }
    request->result = acmf_handle_write_frame_timeout(
        request->handle, request->data, request->samples, 20U);
    if (request->result_mutex != NULL && request->result_cond != NULL &&
        request->finished != NULL) {
        pthread_mutex_lock(request->result_mutex);
        *request->finished = true;
        pthread_cond_broadcast(request->result_cond);
        pthread_mutex_unlock(request->result_mutex);
    }
    return NULL;
}

static void *reset_output_thread(void *arg)
{
    reset_output_thread_t *request = arg;

    pthread_mutex_lock(request->start_mutex);
    *request->started = true;
    pthread_cond_broadcast(request->start_cond);
    pthread_mutex_unlock(request->start_mutex);
    request->result = acmf_handle_reset_output(request->handle, 1U);
    if (request->result_mutex != NULL && request->result_cond != NULL &&
        request->finished != NULL) {
        pthread_mutex_lock(request->result_mutex);
        *request->finished = true;
        pthread_cond_broadcast(request->result_cond);
        pthread_mutex_unlock(request->result_mutex);
    }
    return NULL;
}

static bool scripted_output_first_zero_seen(void *ctx)
{
    scripted_output_card_t *card = ctx;
    bool seen;

    pthread_mutex_lock(&card->sync_mutex);
    seen = card->first_zero_seen;
    pthread_mutex_unlock(&card->sync_mutex);
    return seen;
}

static void scripted_output_release_second_write(scripted_output_card_t *card)
{
    pthread_mutex_lock(&card->sync_mutex);
    card->allow_second_write = true;
    pthread_cond_broadcast(&card->sync_cond);
    pthread_mutex_unlock(&card->sync_mutex);
}

static bool frame_write_thread_started(void *ctx)
{
    frame_write_thread_t *request = ctx;
    bool started;

    pthread_mutex_lock(request->start_mutex);
    started = *request->started;
    pthread_mutex_unlock(request->start_mutex);
    return started;
}

static bool reset_output_thread_started(void *ctx)
{
    reset_output_thread_t *request = ctx;
    bool started;

    pthread_mutex_lock(request->start_mutex);
    started = *request->started;
    pthread_mutex_unlock(request->start_mutex);
    return started;
}

static bool frame_write_thread_finished(void *ctx)
{
    frame_write_thread_t *request = ctx;
    bool finished;

    pthread_mutex_lock(request->result_mutex);
    finished = *request->finished;
    pthread_mutex_unlock(request->result_mutex);
    return finished;
}

static bool reset_output_thread_finished(void *ctx)
{
    reset_output_thread_t *request = ctx;
    bool finished;

    pthread_mutex_lock(request->result_mutex);
    finished = *request->finished;
    pthread_mutex_unlock(request->result_mutex);
    return finished;
}

static void noop_capture(const acmf_capture_event_t *event, void *user_data)
{
    (void)event;
    (void)user_data;
}

bool acmf_core_track_handle(acmf_handle_t *handle);
void acmf_core_untrack_handle(acmf_handle_t *handle);
bool acmf_core_track_card(acmf_card_t *card);
void acmf_core_untrack_card(acmf_card_t *card);
bool acmf_core_track_fake(fake_card_t *fake);
void acmf_core_untrack_fake(fake_card_t *fake);
void acmf_core_track_caps_callback(bool registered);

static void tracked_fake_reset(fake_card_t *fake, const char *name,
                               acmf_cap_t caps, uint32_t rate,
                               uint8_t channels)
{
    bool reset = fake_card_try_reset(fake, name, caps, rate, channels);
    bool tracked = !reset || acmf_core_track_fake(fake);

    if (reset && !tracked) {
        (void)fake_card_deinit(fake);
    }
    TEST_ASSERT_TRUE_MESSAGE(reset, "fake card reset failed");
    TEST_ASSERT_TRUE_MESSAGE(tracked, "fake tracker capacity exhausted");
}

static acmf_card_t *tracked_card_register(const char *name, acmf_cap_t caps,
                                          int input_priority,
                                          int output_priority,
                                          const acmf_ops_t *ops, void *ctx)
{
    acmf_card_t *card = acmf_card_register(name, caps, input_priority,
                                           output_priority, ops, ctx);

    if (card != NULL && !acmf_core_track_card(card)) {
        (void)acmf_card_unregister(card);
        TEST_FAIL_MESSAGE("card tracker capacity exhausted");
    }
    return card;
}

static acmf_card_t *tracked_fake_register(fake_card_t *fake,
                                          int input_priority,
                                          int output_priority)
{
    acmf_card_t *card = fake_card_register(fake, input_priority,
                                           output_priority);

    if (card != NULL && !acmf_core_track_card(card)) {
        (void)acmf_card_unregister(card);
        TEST_FAIL_MESSAGE("card tracker capacity exhausted");
    }
    return card;
}

static acmf_handle_t *tracked_handle_open(const char *name, acmf_cap_t caps,
                                          const acmf_config_t *format)
{
    acmf_handle_t *handle = acmf_handle_open(name, caps, format);

    if (handle != NULL && !acmf_core_track_handle(handle)) {
        (void)acmf_handle_close(handle);
        TEST_FAIL_MESSAGE("handle tracker capacity exhausted");
    }
    return handle;
}

static int tracked_handle_close(acmf_handle_t *handle)
{
    int result = acmf_handle_close(handle);

    if (result == 0 || result == -ENODEV) {
        acmf_core_untrack_handle(handle);
    }
    return result;
}

static int tracked_card_unregister(acmf_card_t *card)
{
    int result = acmf_card_unregister(card);

    if (result == 0 || result == -ENODEV) {
        acmf_core_untrack_card(card);
    }
    return result;
}

static bool tracked_fake_deinit(fake_card_t *fake)
{
    bool result = fake_card_deinit(fake);

    if (result) {
        acmf_core_untrack_fake(fake);
    }
    return result;
}

static int tracked_caps_callback(acmf_caps_changed_cb_t callback)
{
    int result = acmf_on_caps_changed(callback);

    if (result == 0) {
        acmf_core_track_caps_callback(callback != NULL);
    }
    return result;
}

static int direct_open(void *ctx)
{
    (void)ctx;
    return 0;
}

static bool s_direct_reset_in_callback;
static bool s_direct_close_during_reset;
static int s_direct_close_calls;
static uint32_t s_direct_hw_rate = 16000U;

static void direct_close(void *ctx)
{
    (void)ctx;
    s_direct_close_calls++;
    s_direct_close_during_reset |= s_direct_reset_in_callback;
}

static int direct_get_hw_config(void *ctx, acmf_hw_config_t *cfg)
{
    (void)ctx;
    *cfg = (acmf_hw_config_t){
        .sample_rate = s_direct_hw_rate,
        .channels = 1,
        .bits_per_sample = 16,
    };
    return 0;
}

typedef struct {
    int zero_writes_remaining;
    int write_calls;
    int written_samples;
    int16_t written[4];
} transient_write_ctx_t;

static int transient_write(void *ctx, const int16_t *data, int samples)
{
    transient_write_ctx_t *write_ctx = ctx;

    write_ctx->write_calls++;
    if (write_ctx->zero_writes_remaining > 0) {
        write_ctx->zero_writes_remaining--;
        return 0;
    }
    if (samples > (int)(sizeof(write_ctx->written) /
                        sizeof(write_ctx->written[0])) -
                      write_ctx->written_samples) {
        return -ENOMEM;
    }
    memcpy(&write_ctx->written[write_ctx->written_samples], data,
           (size_t)samples * sizeof(data[0]));
    write_ctx->written_samples += samples;
    return samples;
}

static int transient_write_get_hw_config(void *ctx, acmf_hw_config_t *cfg)
{
    (void)ctx;
    *cfg = (acmf_hw_config_t){
        .sample_rate = 16000U,
        .channels = 1U,
        .bits_per_sample = 16U,
    };
    return 0;
}

static const acmf_ops_t s_transient_write_ops = {
    .open = direct_open,
    .write = transient_write,
    .get_hw_config = transient_write_get_hw_config,
};

static uint32_t s_direct_reset_fade_ms;
static int s_direct_reset_calls;
static acmf_card_t *s_direct_reset_unregister_card;
static int s_direct_reset_unregister_result;

static int direct_reset_output(void *ctx, uint32_t fade_ms)
{
    (void)ctx;
    s_direct_reset_in_callback = true;
    s_direct_reset_calls++;
    s_direct_reset_fade_ms = fade_ms;
    if (s_direct_reset_unregister_card != NULL) {
        s_direct_reset_unregister_result =
            tracked_card_unregister(s_direct_reset_unregister_card);
    }
    s_direct_reset_in_callback = false;
    return 0;
}

static const acmf_ops_t s_ops_without_hw_set = {
    .open = direct_open,
    .close = direct_close,
    .get_hw_config = direct_get_hw_config,
};

static const acmf_ops_t s_ops_with_output_reset = {
    .open = direct_open,
    .close = direct_close,
    .get_hw_config = direct_get_hw_config,
    .reset_output = direct_reset_output,
};

static acmf_card_t *register_card(fake_card_t *fake, const char *name,
                                  acmf_cap_t caps, uint32_t rate,
                                  uint8_t channels, int input_priority,
                                  int output_priority)
{
    tracked_fake_reset(fake, name, caps, rate, channels);
    acmf_card_t *card = tracked_fake_register(fake, input_priority,
                                              output_priority);
    TEST_ASSERT_NOT_NULL(card);
    return card;
}

static void cleanup_card(acmf_card_t *card, fake_card_t *fake)
{
    if (card != NULL) {
        TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
    }
    TEST_ASSERT_TRUE(tracked_fake_deinit(fake));
}

static acmf_card_t *register_scripted_output_card(scripted_output_card_t *fake,
                                                   const char *name,
                                                   uint32_t sample_rate,
                                                   uint8_t channels)
{
    acmf_card_t *card;

    fake->sample_rate = sample_rate;
    fake->channels = channels;
    card = tracked_card_register(name, ACMF_CAP_OUTPUT, 0, 0,
                                 &s_scripted_output_ops, fake);
    TEST_ASSERT_NOT_NULL(card);
    return card;
}

void test_acmf_init_reports_mutex_allocation_failure(void)
{
    fake_runtime_fail_allocation(1);
    TEST_ASSERT_EQUAL_INT(-ENOMEM, acmf_init());
}

void test_acmf_rejects_api_before_init(void)
{
    acmf_card_t *cards[1] = {NULL};
    int16_t sample = 1;

    TEST_ASSERT_NULL(tracked_card_register("pre-init", ACMF_CAP_OUTPUT, 0, 0,
                                           &s_ops_without_hw_set, NULL));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_card_unregister(NULL));
    TEST_ASSERT_NULL(acmf_card_find("pre-init"));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_card_list(cards, 1));
    TEST_ASSERT_NULL(tracked_handle_open("pre-init", ACMF_CAP_OUTPUT,
                                         &s_mono_16k));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_write(NULL, &sample, 1));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_read(NULL, &sample, 1, 0));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_loopback_stop());
    TEST_ASSERT_EQUAL_INT(-EINVAL, tracked_caps_callback(NULL));
}

void test_acmf_init_succeeds_and_is_idempotent(void)
{
    TEST_ASSERT_EQUAL_INT(0, acmf_init());
    fake_runtime_capture_baseline();
    TEST_ASSERT_EQUAL_INT(0, acmf_init());
}

void test_acmf_registration_rejects_null_inputs_and_duplicates(void)
{
    static fake_card_t fake = {0};
    acmf_card_t *card;

    TEST_ASSERT_NULL(tracked_card_register(NULL, ACMF_CAP_OUTPUT, 0, 0,
                                           &s_ops_without_hw_set, NULL));
    TEST_ASSERT_NULL(tracked_card_register("null-ops", ACMF_CAP_OUTPUT, 0, 0,
                                           NULL, NULL));
    card = register_card(&fake, "duplicate", ACMF_CAP_OUTPUT, 16000, 1,
                         0, 0);
    TEST_ASSERT_NULL(tracked_card_register("duplicate", ACMF_CAP_OUTPUT,
                                           0, 0, &s_ops_without_hw_set, NULL));
    cleanup_card(card, &fake);
}

void test_acmf_card_slots_are_bounded_and_reusable(void)
{
    static fake_card_t fakes[CONFIG_ACMF_MAX_CARDS + 1] = {0};
    acmf_card_t *cards[CONFIG_ACMF_MAX_CARDS] = {0};
    char names[CONFIG_ACMF_MAX_CARDS + 1][16];

    for (int i = 0; i < CONFIG_ACMF_MAX_CARDS + 1; ++i) {
        (void)snprintf(names[i], sizeof(names[i]), "slot-%d", i);
        tracked_fake_reset(&fakes[i], names[i], ACMF_CAP_OUTPUT, 16000, 1);
        acmf_card_t *card = tracked_fake_register(&fakes[i], 0, 0);
        if (i < CONFIG_ACMF_MAX_CARDS) {
            TEST_ASSERT_NOT_NULL(card);
            cards[i] = card;
        } else {
            TEST_ASSERT_NULL(card);
        }
    }

    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(cards[0]));
    cards[0] = tracked_fake_register(&fakes[CONFIG_ACMF_MAX_CARDS], 0, 0);
    TEST_ASSERT_NOT_NULL(cards[0]);
    for (int i = 0; i < CONFIG_ACMF_MAX_CARDS; ++i) {
        TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(cards[i]));
    }
    for (int i = 0; i < CONFIG_ACMF_MAX_CARDS + 1; ++i) {
        TEST_ASSERT_TRUE(tracked_fake_deinit(&fakes[i]));
    }
}

static int s_caps_callback_calls;
static acmf_card_t *s_caps_callback_card;
static acmf_cap_t s_caps_callback_old;
static acmf_cap_t s_caps_callback_new;

static void caps_changed(acmf_card_t *card, acmf_cap_t old_caps,
                         acmf_cap_t new_caps)
{
    s_caps_callback_calls++;
    s_caps_callback_card = card;
    s_caps_callback_old = old_caps;
    s_caps_callback_new = new_caps;
}

void test_acmf_card_queries_and_caps_callback_report_updates(void)
{
    static fake_card_t fake = {0};
    acmf_card_t *listed[2] = {NULL, NULL};
    acmf_card_t *card = register_card(&fake, "query", ACMF_CAP_INPUT,
                                      16000, 1, 0, 0);

    s_caps_callback_calls = 0;
    s_caps_callback_card = NULL;
    TEST_ASSERT_EQUAL_INT(0, tracked_caps_callback(caps_changed));
    TEST_ASSERT_EQUAL_PTR(card, acmf_card_find("query"));
    TEST_ASSERT_NULL(acmf_card_find("missing"));
    TEST_ASSERT_EQUAL_STRING("query", acmf_card_get_name(card));
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT, acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_INT(1, acmf_card_list(listed, 2));
    TEST_ASSERT_EQUAL_PTR(card, listed[0]);
    TEST_ASSERT_EQUAL_INT(0, acmf_card_update_caps(
                                 card, ACMF_CAP_INPUT | ACMF_CAP_OUTPUT));
    TEST_ASSERT_EQUAL_INT(1, s_caps_callback_calls);
    TEST_ASSERT_EQUAL_PTR(card, s_caps_callback_card);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT, s_caps_callback_old);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          s_caps_callback_new);
    TEST_ASSERT_EQUAL_INT(ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
                          acmf_card_get_caps(card));
    TEST_ASSERT_EQUAL_INT(0, tracked_caps_callback(NULL));
    cleanup_card(card, &fake);
}

void test_acmf_card_query_and_priority_validate_arguments(void)
{
    acmf_card_t *cards[1] = {NULL};
    const char *names[] = {"missing"};

    TEST_ASSERT_NULL(acmf_card_get_name(NULL));
    TEST_ASSERT_EQUAL_INT(0, acmf_card_get_caps(NULL));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_card_list(NULL, 1));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_card_list(cards, 0));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_card_update_caps(NULL, ACMF_CAP_INPUT));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_card_set_priority(NULL, 1, true));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_card_set_priority(names, 0, false));
    TEST_ASSERT_EQUAL_INT(0, acmf_card_set_priority(names, 1, false));
}

void test_acmf_default_routes_and_reroutes_by_output_priority(void)
{
    static fake_card_t low = {0};
    static fake_card_t high = {0};
    fake_card_snapshot_t low_state;
    fake_card_snapshot_t high_state;
    acmf_card_t *low_card = register_card(&low, "route-low", ACMF_CAP_OUTPUT,
                                          16000, 1, 0, 10);
    acmf_card_t *high_card = register_card(&high, "route-high", ACMF_CAP_OUTPUT,
                                           16000, 1, 0, 20);
    acmf_handle_t *handle = tracked_handle_open(ACMF_DEFAULT, ACMF_CAP_OUTPUT,
                                                &s_mono_16k);
    const char *priority[] = {"route-low", "route-high"};

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_STRING("route-high", acmf_handle_get_card_name(handle));
    TEST_ASSERT_EQUAL_INT(0, acmf_card_set_priority(priority, 2, false));
    TEST_ASSERT_EQUAL_STRING("route-low", acmf_handle_get_card_name(handle));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&low, &low_state));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&high, &high_state));
    TEST_ASSERT_EQUAL_INT(1, high_state.open_calls);
    TEST_ASSERT_EQUAL_INT(1, high_state.close_calls);
    TEST_ASSERT_EQUAL_INT(1, low_state.open_calls);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(high_card, &high);
    cleanup_card(low_card, &low);
}

void test_acmf_default_proxy_reroutes_when_higher_priority_card_registers(void)
{
    static fake_card_t low = {0};
    static fake_card_t high = {0};
    fake_card_snapshot_t low_state;
    fake_card_snapshot_t high_state;
    acmf_card_t *low_card = register_card(&low, "register-low",
                                          ACMF_CAP_OUTPUT, 16000, 1, 0, 10);
    acmf_handle_t *handle = tracked_handle_open(ACMF_DEFAULT, ACMF_CAP_OUTPUT,
                                                &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_STRING("register-low", acmf_handle_get_card_name(handle));

    acmf_card_t *high_card = register_card(&high, "register-high",
                                           ACMF_CAP_OUTPUT, 16000, 1, 0, 20);

    TEST_ASSERT_EQUAL_STRING("register-high", acmf_handle_get_card_name(handle));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&low, &low_state));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&high, &high_state));
    TEST_ASSERT_EQUAL_INT(1, low_state.open_calls);
    TEST_ASSERT_EQUAL_INT(1, low_state.close_calls);
    TEST_ASSERT_EQUAL_INT(1, high_state.open_calls);
    TEST_ASSERT_EQUAL_INT(0, high_state.close_calls);

    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(high_card, &high);
    cleanup_card(low_card, &low);
}

void test_acmf_default_proxy_keeps_old_card_when_new_card_open_fails(void)
{
    static fake_card_t low = {0};
    static fake_card_t high = {0};
    fake_card_snapshot_t low_state;
    fake_card_snapshot_t high_state;
    acmf_card_t *low_card = register_card(&low, "open-fail-low",
                                          ACMF_CAP_OUTPUT, 16000, 1, 0, 10);
    acmf_handle_t *handle = tracked_handle_open(ACMF_DEFAULT, ACMF_CAP_OUTPUT,
                                                &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_STRING("open-fail-low", acmf_handle_get_card_name(handle));

    tracked_fake_reset(&high, "open-fail-high", ACMF_CAP_OUTPUT,
                       16000, 1);
    TEST_ASSERT_TRUE(fake_card_set_result(&high, FAKE_CARD_OPEN_RESULT, -EIO));
    acmf_card_t *high_card = tracked_fake_register(&high, 0, 20);

    TEST_ASSERT_NOT_NULL(high_card);
    TEST_ASSERT_EQUAL_STRING("open-fail-low", acmf_handle_get_card_name(handle));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&low, &low_state));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&high, &high_state));
    TEST_ASSERT_EQUAL_INT(1, low_state.open_calls);
    TEST_ASSERT_EQUAL_INT(0, low_state.close_calls);
    TEST_ASSERT_EQUAL_INT(1, high_state.open_calls);
    TEST_ASSERT_EQUAL_INT(0, high_state.close_calls);

    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(high_card, &high);
    cleanup_card(low_card, &low);
}

void test_acmf_default_proxy_keeps_old_capture_when_new_callback_fails(void)
{
    static fake_card_t low = {0};
    static fake_card_t high = {0};
    fake_card_snapshot_t low_state;
    fake_card_snapshot_t high_state;
    acmf_card_t *low_card = register_card(&low, "capture-fail-low",
                                          ACMF_CAP_INPUT, 16000, 1, 10, 0);
    acmf_handle_t *handle = tracked_handle_open(ACMF_DEFAULT, ACMF_CAP_INPUT,
                                                &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_register(handle, noop_capture,
                                                          NULL));

    tracked_fake_reset(&high, "capture-fail-high", ACMF_CAP_INPUT,
                       16000, 1);
    TEST_ASSERT_TRUE(fake_card_set_result(&high,
                                          FAKE_CARD_SET_CAPTURE_CB_RESULT,
                                          -EIO));
    acmf_card_t *high_card = tracked_fake_register(&high, 20, 0);

    TEST_ASSERT_NOT_NULL(high_card);
    TEST_ASSERT_EQUAL_STRING("capture-fail-low", acmf_handle_get_card_name(handle));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&low, &low_state));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&high, &high_state));
    TEST_ASSERT_TRUE(low_state.capture_registered);
    TEST_ASSERT_EQUAL_INT(1, low_state.set_capture_cb_calls);
    TEST_ASSERT_FALSE(high_state.capture_registered);
    TEST_ASSERT_EQUAL_INT(1, high_state.set_capture_cb_calls);

    TEST_ASSERT_EQUAL_INT(0, acmf_handle_capture_unregister(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(high_card, &high);
    cleanup_card(low_card, &low);
}

void test_acmf_stereo_input_proxy_migrates_without_reusing_old_resampler(void)
{
    static const int16_t input[] = {1, 10, 2, 20};
    int16_t output[4] = {0};
    static fake_card_t low = {0};
    static fake_card_t high = {0};
    acmf_config_t stereo_16k = {
        .sample_rate = 16000,
        .channels = 2,
        .bits_per_sample = 16,
    };
    acmf_card_t *low_card = register_card(&low, "stereo-migrate-low",
                                          ACMF_CAP_INPUT, 8000, 2, 10, 0);
    acmf_handle_t *handle = tracked_handle_open(
        ACMF_DEFAULT, ACMF_CAP_INPUT, &stereo_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_STRING("stereo-migrate-low",
                             acmf_handle_get_card_name(handle));

    acmf_card_t *high_card = register_card(&high, "stereo-migrate-high",
                                           ACMF_CAP_INPUT, 16000, 2, 20, 0);

    TEST_ASSERT_EQUAL_STRING("stereo-migrate-high",
                             acmf_handle_get_card_name(handle));
    TEST_ASSERT_EQUAL_INT(4, fake_card_set_read_data(&high, input, 4));
    TEST_ASSERT_EQUAL_INT(4, acmf_handle_read(handle, output, 4, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(input, output, 4);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(high_card, &high);
    cleanup_card(low_card, &low);
}

void test_acmf_stereo_input_proxy_setup_oom_keeps_old_resamplers(void)
{
    static const int16_t input[] = {1, 10, 2, 20};
    static const int16_t expected[] = {1, 10, 1, 10, 2, 20, 2, 20};
    int16_t output[8] = {0};
    static fake_card_t low = {0};
    static fake_card_t high = {0};
    acmf_config_t stereo_16k = {
        .sample_rate = 16000,
        .channels = 2,
        .bits_per_sample = 16,
    };
    acmf_card_t *low_card = register_card(&low, "stereo-oom-low",
                                          ACMF_CAP_INPUT, 8000, 2, 10, 0);
    acmf_handle_t *handle = tracked_handle_open(
        ACMF_DEFAULT, ACMF_CAP_INPUT, &stereo_16k);

    TEST_ASSERT_NOT_NULL(handle);
    fake_runtime_fail_allocation(1);
    acmf_card_t *high_card = register_card(&high, "stereo-oom-high",
                                           ACMF_CAP_INPUT, 8000, 2, 20, 0);

    TEST_ASSERT_EQUAL_STRING("stereo-oom-low",
                             acmf_handle_get_card_name(handle));
    TEST_ASSERT_EQUAL_INT(4, fake_card_set_read_data(&low, input, 4));
    TEST_ASSERT_EQUAL_INT(8, acmf_handle_read(handle, output, 8, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, 8);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(high_card, &high);
    cleanup_card(low_card, &low);
}

void test_acmf_input_priority_and_named_route_are_independent(void)
{
    static fake_card_t first = {0};
    static fake_card_t second = {0};
    acmf_card_t *first_card = register_card(&first, "input-first",
                                            ACMF_CAP_INPUT, 16000, 1, 1, 0);
    acmf_card_t *second_card = register_card(&second, "input-second",
                                             ACMF_CAP_INPUT, 16000, 1, 2, 0);
    const char *priority[] = {"input-first", "input-second"};
    acmf_handle_t *named = tracked_handle_open("input-second", ACMF_CAP_INPUT,
                                               &s_mono_16k);
    acmf_handle_t *proxy;

    TEST_ASSERT_NOT_NULL(named);
    TEST_ASSERT_EQUAL_STRING("input-second", acmf_handle_get_card_name(named));
    TEST_ASSERT_EQUAL_INT(0, acmf_card_set_priority(priority, 2, true));
    proxy = tracked_handle_open(ACMF_DEFAULT, ACMF_CAP_INPUT, &s_mono_16k);
    TEST_ASSERT_NOT_NULL(proxy);
    TEST_ASSERT_EQUAL_STRING("input-first", acmf_handle_get_card_name(proxy));
    TEST_ASSERT_EQUAL_STRING("input-second", acmf_handle_get_card_name(named));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(proxy));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(named));
    cleanup_card(second_card, &second);
    cleanup_card(first_card, &first);
}

void test_acmf_open_rejects_caps_and_propagates_card_open_failure(void)
{
    static fake_card_t fake = {0};
    fake_card_snapshot_t state;
    acmf_card_t *card = register_card(&fake, "open-fail", ACMF_CAP_OUTPUT,
                                      16000, 1, 0, 0);

    TEST_ASSERT_NULL(tracked_handle_open("open-fail", ACMF_CAP_INPUT,
                                         &s_mono_16k));
    TEST_ASSERT_TRUE(fake_card_set_result(&fake, FAKE_CARD_OPEN_RESULT, -EIO));
    TEST_ASSERT_NULL(tracked_handle_open("open-fail", ACMF_CAP_OUTPUT,
                                         &s_mono_16k));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &state));
    TEST_ASSERT_EQUAL_INT(1, state.open_calls);
    TEST_ASSERT_EQUAL_INT(0, state.close_calls);
    cleanup_card(card, &fake);
}

void test_acmf_handle_slots_are_bounded(void)
{
    static fake_card_t fake = {0};
    fake_card_snapshot_t state;
    acmf_handle_t *handles[CONFIG_ACMF_MAX_HANDLES] = {0};
    acmf_card_t *card = register_card(&fake, "handles", ACMF_CAP_OUTPUT,
                                      16000, 1, 0, 0);

    for (int i = 0; i < CONFIG_ACMF_MAX_HANDLES; ++i) {
        handles[i] = tracked_handle_open("handles", ACMF_CAP_OUTPUT,
                                         &s_mono_16k);
        TEST_ASSERT_NOT_NULL(handles[i]);
    }
    TEST_ASSERT_NULL(tracked_handle_open("handles", ACMF_CAP_OUTPUT,
                                         &s_mono_16k));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &state));
    TEST_ASSERT_EQUAL_INT(1, state.open_calls);
    for (int i = 0; i < CONFIG_ACMF_MAX_HANDLES; ++i) {
        TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handles[i]));
    }
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &state));
    TEST_ASSERT_EQUAL_INT(1, state.close_calls);
    cleanup_card(card, &fake);
}

void test_acmf_close_is_reference_counted(void)
{
    static fake_card_t fake = {0};
    fake_card_snapshot_t state;
    acmf_card_t *card = register_card(&fake, "ref-count", ACMF_CAP_OUTPUT,
                                      16000, 1, 0, 0);
    acmf_handle_t *first = tracked_handle_open("ref-count", ACMF_CAP_OUTPUT,
                                               &s_mono_16k);
    acmf_handle_t *second = tracked_handle_open("ref-count", ACMF_CAP_OUTPUT,
                                                &s_mono_16k);

    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(first));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &state));
    TEST_ASSERT_EQUAL_INT(0, state.close_calls);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(second));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &state));
    TEST_ASSERT_EQUAL_INT(1, state.close_calls);
    cleanup_card(card, &fake);
}

void test_acmf_hardware_config_get_update_and_failure(void)
{
    static fake_card_t fake = {0};
    fake_card_snapshot_t state;
    acmf_hw_config_t config;
    acmf_hw_config_t updated = {
        .sample_rate = 8000,
        .channels = 1,
        .bits_per_sample = 16,
    };
    acmf_card_t *card = register_card(&fake, "hw-config", ACMF_CAP_OUTPUT,
                                      16000, 1, 0, 0);
    acmf_handle_t *handle = tracked_handle_open("hw-config", ACMF_CAP_OUTPUT,
                                                &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(16000, config.sample_rate);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_set_hw_config(handle, &updated));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_get_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_UINT32(8000, config.sample_rate);
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &state));
    TEST_ASSERT_EQUAL_UINT32(8000, state.last_set_hw_config.sample_rate);
    TEST_ASSERT_TRUE(fake_card_set_result(&fake, FAKE_CARD_SET_HW_CONFIG_RESULT,
                                          -EIO));
    updated.sample_rate = 48000;
    TEST_ASSERT_EQUAL_INT(-EIO, acmf_handle_set_hw_config(handle, &updated));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &state));
    TEST_ASSERT_EQUAL_UINT32(8000, state.hw_config.sample_rate);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_hardware_config_set_reports_not_supported(void)
{
    acmf_hw_config_t config = {
        .sample_rate = 8000,
        .channels = 1,
        .bits_per_sample = 16,
    };
    acmf_card_t *card = tracked_card_register("no-hw-set", ACMF_CAP_OUTPUT,
                                              0, 0, &s_ops_without_hw_set,
                                              NULL);
    acmf_handle_t *handle;

    TEST_ASSERT_NOT_NULL(card);
    handle = tracked_handle_open("no-hw-set", ACMF_CAP_OUTPUT, &s_mono_16k);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(-ENOTSUP,
                          acmf_handle_set_hw_config(handle, &config));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void test_acmf_unregister_active_card_detaches_handle_and_releases_buffers(void)
{
    static fake_card_t fake = {0};
    fake_card_snapshot_t state;
    int16_t sample = 1;
    acmf_config_t user = s_mono_16k;
    acmf_card_t *card = register_card(&fake, "active", ACMF_CAP_OUTPUT,
                                      8000, 2, 0, 0);
    acmf_handle_t *handle = tracked_handle_open("active", ACMF_CAP_OUTPUT,
                                                &user);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &state));
    TEST_ASSERT_EQUAL_INT(1, state.close_calls);
    TEST_ASSERT_NULL(acmf_handle_get_card_name(handle));
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_write(handle, &sample, 1));
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_read(handle, &sample, 1, 0));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_TRUE(tracked_fake_deinit(&fake));
}

void test_acmf_write_passthrough_and_channel_conversion(void)
{
    static const int16_t mono[] = {2, -4};
    static const int16_t upmixed[] = {2, 2, -4, -4};
    static const int16_t stereo[] = {2, 4, -4, 2};
    static const int16_t downmixed[] = {3, -1};
    int16_t written[8] = {0};
    static fake_card_t stereo_fake = {0};
    static fake_card_t mono_fake = {0};
    acmf_config_t stereo_user = s_mono_16k;
    acmf_card_t *stereo_card = register_card(
        &stereo_fake, "stereo-hw", ACMF_CAP_OUTPUT, 16000, 2, 0, 0);
    acmf_card_t *mono_card = register_card(
        &mono_fake, "mono-hw", ACMF_CAP_OUTPUT, 16000, 1, 0, 0);
    acmf_handle_t *mono_handle = tracked_handle_open(
        "stereo-hw", ACMF_CAP_OUTPUT, &s_mono_16k);

    stereo_user.channels = 2;
    acmf_handle_t *stereo_handle = tracked_handle_open(
        "mono-hw", ACMF_CAP_OUTPUT, &stereo_user);
    TEST_ASSERT_NOT_NULL(mono_handle);
    TEST_ASSERT_NOT_NULL(stereo_handle);
    TEST_ASSERT_EQUAL_INT(4, acmf_handle_write(mono_handle, mono, 2));
    TEST_ASSERT_EQUAL_INT(4, fake_card_copy_written(&stereo_fake, written, 8));
    TEST_ASSERT_EQUAL_INT16_ARRAY(upmixed, written, 4);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(stereo_handle, stereo, 4));
    TEST_ASSERT_EQUAL_INT(2, fake_card_copy_written(&mono_fake, written, 8));
    TEST_ASSERT_EQUAL_INT16_ARRAY(downmixed, written, 2);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(stereo_handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(mono_handle));
    cleanup_card(mono_card, &mono_fake);
    cleanup_card(stereo_card, &stereo_fake);
}

void test_acmf_write_resamples_between_8k_and_16k(void)
{
    static const int16_t up_input[] = {3, -5};
    static const int16_t up_expected[] = {3, 3, -5, -5};
    static const int16_t down_input[] = {2, 4, 6, 8};
    static const int16_t down_expected[] = {3, 7};
    int16_t written[8] = {0};
    static fake_card_t up_fake = {0};
    static fake_card_t down_fake = {0};
    acmf_config_t user_8k = s_mono_16k;
    acmf_card_t *up_card = register_card(&up_fake, "up-rate",
                                         ACMF_CAP_OUTPUT, 16000, 1, 0, 0);
    acmf_card_t *down_card = register_card(&down_fake, "down-rate",
                                           ACMF_CAP_OUTPUT, 8000, 1, 0, 0);
    acmf_handle_t *up_handle;
    acmf_handle_t *down_handle;

    user_8k.sample_rate = 8000;
    up_handle = tracked_handle_open("up-rate", ACMF_CAP_OUTPUT, &user_8k);
    down_handle = tracked_handle_open("down-rate", ACMF_CAP_OUTPUT,
                                      &s_mono_16k);
    TEST_ASSERT_NOT_NULL(up_handle);
    TEST_ASSERT_NOT_NULL(down_handle);
    TEST_ASSERT_EQUAL_INT(4, acmf_handle_write(up_handle, up_input, 2));
    TEST_ASSERT_EQUAL_INT(4, fake_card_copy_written(&up_fake, written, 8));
    TEST_ASSERT_EQUAL_INT16_ARRAY(up_expected, written, 4);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(down_handle, down_input, 4));
    TEST_ASSERT_EQUAL_INT(2, fake_card_copy_written(&down_fake, written, 8));
    TEST_ASSERT_EQUAL_INT16_ARRAY(down_expected, written, 2);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(down_handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(up_handle));
    cleanup_card(down_card, &down_fake);
    cleanup_card(up_card, &up_fake);
}

void test_acmf_write_returns_zero_before_downsample_has_enough_input(void)
{
    static const int16_t first[] = {2};
    static const int16_t second[] = {4};
    static const int16_t expected[] = {3};
    int16_t written[4] = {0};
    static fake_card_t fake = {0};
    acmf_card_t *card = register_card(&fake, "downsample-zero",
                                      ACMF_CAP_OUTPUT, 8000, 1, 0, 0);
    acmf_handle_t *handle = tracked_handle_open(
        "downsample-zero", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_write(handle, first, 1));
    TEST_ASSERT_EQUAL_INT(0, fake_card_copy_written(&fake, written, 4));
    TEST_ASSERT_EQUAL_INT(1, acmf_handle_write(handle, second, 1));
    TEST_ASSERT_EQUAL_INT(1, fake_card_copy_written(&fake, written, 4));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, written, 1);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_write_frame_downmixes_and_downsamples_48k_stereo_to_16k_mono(void)
{
    static const int16_t input[] = {
        2, 4, 6, 8, 10, 12,
        14, 16, 18, 20, 22, 24,
    };
    static const int16_t expected[] = {7, 19};
    int16_t written[4] = {0};
    static fake_card_t fake = {0};
    acmf_config_t user = {
        .sample_rate = 48000,
        .channels = 2,
        .bits_per_sample = 16,
    };
    acmf_card_t *card = register_card(&fake, "video-rate",
                                      ACMF_CAP_OUTPUT, 16000, 1, 0, 0);
    acmf_handle_t *handle = tracked_handle_open("video-rate",
                                                  ACMF_CAP_OUTPUT, &user);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_write_frame(handle, input,
                                                     (int)(sizeof(input) /
                                                           sizeof(input[0]))));
    TEST_ASSERT_EQUAL_INT(2, fake_card_copy_written(&fake, written, 4));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, written, 2);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_write_frame_handles_partial_card_writes(void)
{
    static const int16_t input[] = {1, 2, 3, 4};
    int16_t written[4] = {0};
    static fake_card_t fake = {0};
    acmf_card_t *card = register_card(&fake, "partial-write",
                                      ACMF_CAP_OUTPUT, 16000, 1, 0, 0);
    acmf_handle_t *handle = tracked_handle_open("partial-write",
                                                  ACMF_CAP_OUTPUT,
                                                  &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_TRUE(fake_card_set_result(&fake, FAKE_CARD_WRITE_RESULT, 2));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_write_frame(handle, input, 4));
    TEST_ASSERT_EQUAL_INT(4, fake_card_copy_written(&fake, written, 4));
    TEST_ASSERT_EQUAL_INT16_ARRAY(input, written, 4);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_write_frame_waits_for_transient_card_backpressure(void)
{
    static const int16_t input[] = {1, 2, 3, 4};
    transient_write_ctx_t ctx = {
        .zero_writes_remaining = 2,
    };
    acmf_card_t *card = tracked_card_register(
        "transient-write", ACMF_CAP_OUTPUT, 0, 0,
        &s_transient_write_ops, &ctx);
    acmf_handle_t *handle = tracked_handle_open(
        "transient-write", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(card);
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_write_frame(handle, input, 4));
    TEST_ASSERT_EQUAL_INT(3, ctx.write_calls);
    TEST_ASSERT_EQUAL_INT(4, ctx.written_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(input, ctx.written, 4);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void test_acmf_write_frame_timeout_zero_returns_eagain_after_one_zero(void)
{
    static const int16_t input[] = {1, 2};
    scripted_output_card_t fake = {
        .results = {0, 0},
        .result_count = 2,
    };
    acmf_card_t *card = register_scripted_output_card(
        &fake, "frame-timeout-zero", 16000U, 1U);
    acmf_handle_t *handle = tracked_handle_open(
        "frame-timeout-zero", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(-EAGAIN,
                          acmf_handle_write_frame_timeout(handle, input, 2, 0U));
    TEST_ASSERT_EQUAL_INT(1, fake.call_count);
    TEST_ASSERT_EQUAL_INT(0, fake.written_samples);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void test_acmf_write_frame_timeout_defers_close_until_retry_finishes(void)
{
    static const int16_t input[] = {2, 4, 6, 8};
    static const int16_t expected[] = {3, 7};
    scripted_output_card_t fake = {
        .results = {0, 2},
        .result_count = 2,
        .synchronize_writes = true,
        .require_tracked_data = true,
    };
    acmf_config_t user = s_mono_16k;
    frame_write_thread_t request;
    pthread_t thread;
    bool saw_zero;
    bool handle_closed = false;
    acmf_card_t *card = register_scripted_output_card(
        &fake, "frame-timeout-close", 8000U, 1U);
    acmf_handle_t *handle = tracked_handle_open(
        "frame-timeout-close", ACMF_CAP_OUTPUT, &user);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, pthread_mutex_init(&fake.sync_mutex, NULL));
    TEST_ASSERT_EQUAL_INT(0, pthread_cond_init(&fake.sync_cond, NULL));

    request = (frame_write_thread_t){
        .handle = handle,
        .data = input,
        .samples = (int)(sizeof(input) / sizeof(input[0])),
        .result = -EIO,
    };
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL,
                                             write_frame_timeout_thread,
                                             &request));

    saw_zero = acmf_test_wait_until(scripted_output_first_zero_seen, &fake,
                                    1000U);
    if (saw_zero) {
        handle_closed = tracked_handle_close(handle) == 0;
    }
    scripted_output_release_second_write(&fake);
    TEST_ASSERT_EQUAL_INT(0, pthread_join(thread, NULL));

    if (!handle_closed) {
        (void)tracked_handle_close(handle);
    }
    TEST_ASSERT_TRUE(saw_zero);
    TEST_ASSERT_TRUE(handle_closed);
    TEST_ASSERT_EQUAL_INT(0, request.result);
    TEST_ASSERT_TRUE(fake.data_was_tracked);
    TEST_ASSERT_EQUAL_INT(2, fake.written_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, fake.written, 2);
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
    TEST_ASSERT_EQUAL_INT(0, pthread_cond_destroy(&fake.sync_cond));
    TEST_ASSERT_EQUAL_INT(0, pthread_mutex_destroy(&fake.sync_mutex));
}

void test_acmf_card_update_caps_rejects_closed_handle_active_write(void)
{
    static const int16_t input[] = {2, 4, 6, 8};
    static const int16_t expected[] = {3, 7, 3, 7};
    scripted_output_card_t fake = {
        .results = {0, 2, 2},
        .result_count = 3,
        .synchronize_writes = true,
        .require_tracked_data = true,
    };
    acmf_config_t user = s_mono_16k;
    frame_write_thread_t request;
    pthread_t thread;
    bool saw_zero;
    bool first_closed = false;
    int update_result;
    int allocation_attempts;
    acmf_cap_t caps_after;
    acmf_card_t *card = register_scripted_output_card(
        &fake, "frame-timeout-caps-close", 8000U, 1U);
    acmf_handle_t *first = tracked_handle_open(
        "frame-timeout-caps-close", ACMF_CAP_OUTPUT, &user);
    acmf_handle_t *second = tracked_handle_open(
        "frame-timeout-caps-close", ACMF_CAP_OUTPUT, &user);

    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL_INT(0, pthread_mutex_init(&fake.sync_mutex, NULL));
    TEST_ASSERT_EQUAL_INT(0, pthread_cond_init(&fake.sync_cond, NULL));

    request = (frame_write_thread_t){
        .handle = first,
        .data = input,
        .samples = (int)(sizeof(input) / sizeof(input[0])),
        .result = -EIO,
    };
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&thread, NULL,
                                             write_frame_timeout_thread,
                                             &request));
    saw_zero = acmf_test_wait_until(scripted_output_first_zero_seen, &fake,
                                    1000U);
    if (saw_zero) {
        first_closed = tracked_handle_close(first) == 0;
    }

    fake_runtime_fail_allocation(1);
    update_result = saw_zero && first_closed
                        ? acmf_card_update_caps(card, ACMF_CAP_INPUT)
                        : -EIO;
    allocation_attempts = g_fake_runtime.allocation_attempts;
    fake_runtime_fail_allocation(-1);

    scripted_output_release_second_write(&fake);
    TEST_ASSERT_EQUAL_INT(0, pthread_join(thread, NULL));
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_write_frame(second, input, 4));
    caps_after = acmf_card_get_caps(card);

    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(second));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
    TEST_ASSERT_EQUAL_INT(0, pthread_cond_destroy(&fake.sync_cond));
    TEST_ASSERT_EQUAL_INT(0, pthread_mutex_destroy(&fake.sync_mutex));

    TEST_ASSERT_TRUE(saw_zero);
    TEST_ASSERT_TRUE(first_closed);
    TEST_ASSERT_EQUAL_INT(-EBUSY, update_result);
    TEST_ASSERT_EQUAL_INT(0, allocation_attempts);
    TEST_ASSERT_EQUAL_UINT32(ACMF_CAP_OUTPUT, caps_after);
    TEST_ASSERT_EQUAL_INT(0, request.result);
    TEST_ASSERT_TRUE(fake.data_was_tracked);
    TEST_ASSERT_EQUAL_INT(4, fake.written_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, fake.written, 4);
}

void test_acmf_write_frame_timeout_rejects_concurrent_handle_operations(void)
{
    static const int16_t first_input[] = {2, 4, 6, 8};
    static const int16_t second_input[] = {20, 40, 60, 80};
    static const int16_t expected[] = {3, 7};
    acmf_config_t user = s_mono_16k;
    acmf_hw_config_t config = {
        .sample_rate = 8000,
        .channels = 1,
        .bits_per_sample = 16,
    };

    for (int iteration = 0; iteration < 30; iteration++) {
        scripted_output_card_t fake = {
            .results = {0, 2},
            .result_count = 2,
            .synchronize_writes = true,
            .require_tracked_data = true,
        };
        frame_write_thread_t first = {
            .data = first_input,
            .samples = (int)(sizeof(first_input) / sizeof(first_input[0])),
            .result = -EIO,
        };
        frame_write_thread_t second = {
            .data = second_input,
            .samples = (int)(sizeof(second_input) / sizeof(second_input[0])),
            .result = -EIO,
        };
        reset_output_thread_t reset = {
            .result = -EIO,
        };
        pthread_t first_thread;
        pthread_t second_thread;
        pthread_t reset_thread;
        pthread_mutex_t second_start_mutex;
        pthread_cond_t second_start_cond;
        pthread_mutex_t reset_start_mutex;
        pthread_cond_t reset_start_cond;
        pthread_mutex_t result_mutex;
        pthread_cond_t result_cond;
        bool second_started = false;
        bool reset_started = false;
        bool second_finished = false;
        bool reset_finished = false;
        bool saw_zero;
        bool saw_second_start;
        bool saw_reset_start;
        bool saw_second_finish;
        bool saw_reset_finish;
        int update_result;
        int set_result;
        int set_calls_during_write;
        int reset_calls_during_write;
        int post_set_result;
        int post_reset_result;
        acmf_card_t *card = register_scripted_output_card(
            &fake, "frame-timeout-concurrent", 8000U, 1U);
        acmf_handle_t *handle = tracked_handle_open(
            "frame-timeout-concurrent", ACMF_CAP_OUTPUT, &user);

        TEST_ASSERT_NOT_NULL(handle);
        TEST_ASSERT_EQUAL_INT(0, pthread_mutex_init(&fake.sync_mutex, NULL));
        TEST_ASSERT_EQUAL_INT(0, pthread_cond_init(&fake.sync_cond, NULL));
        TEST_ASSERT_EQUAL_INT(0, pthread_mutex_init(&second_start_mutex, NULL));
        TEST_ASSERT_EQUAL_INT(0, pthread_cond_init(&second_start_cond, NULL));
        TEST_ASSERT_EQUAL_INT(0, pthread_mutex_init(&reset_start_mutex, NULL));
        TEST_ASSERT_EQUAL_INT(0, pthread_cond_init(&reset_start_cond, NULL));
        TEST_ASSERT_EQUAL_INT(0, pthread_mutex_init(&result_mutex, NULL));
        TEST_ASSERT_EQUAL_INT(0, pthread_cond_init(&result_cond, NULL));

        first.handle = handle;
        TEST_ASSERT_EQUAL_INT(0, pthread_create(&first_thread, NULL,
                                                 write_frame_timeout_thread,
                                                 &first));
        saw_zero = acmf_test_wait_until(scripted_output_first_zero_seen, &fake,
                                        1000U);
        update_result = saw_zero ? acmf_card_update_caps(card, ACMF_CAP_OUTPUT)
                                 : -EIO;
        set_result = saw_zero ? acmf_handle_set_hw_config(handle, &config) : -EIO;

        reset.handle = handle;
        reset.start_mutex = &reset_start_mutex;
        reset.start_cond = &reset_start_cond;
        reset.started = &reset_started;
        reset.result_mutex = &result_mutex;
        reset.result_cond = &result_cond;
        reset.finished = &reset_finished;
        TEST_ASSERT_EQUAL_INT(0, pthread_create(&reset_thread, NULL,
                                                 reset_output_thread, &reset));
        saw_reset_start = acmf_test_wait_until(reset_output_thread_started,
                                               &reset, 1000U);

        second.handle = handle;
        second.start_mutex = &second_start_mutex;
        second.start_cond = &second_start_cond;
        second.started = &second_started;
        second.result_mutex = &result_mutex;
        second.result_cond = &result_cond;
        second.finished = &second_finished;
        TEST_ASSERT_EQUAL_INT(0, pthread_create(&second_thread, NULL,
                                                 write_frame_timeout_thread,
                                                 &second));
        saw_second_start = acmf_test_wait_until(frame_write_thread_started,
                                                &second, 1000U);
        saw_second_finish = acmf_test_wait_until(frame_write_thread_finished,
                                                 &second, 1000U);
        saw_reset_finish = acmf_test_wait_until(reset_output_thread_finished,
                                                &reset, 1000U);
        TEST_ASSERT_TRUE(saw_second_finish);
        TEST_ASSERT_TRUE(saw_reset_finish);
        TEST_ASSERT_EQUAL_INT(-EBUSY, second.result);
        TEST_ASSERT_EQUAL_INT(-EBUSY, reset.result);
        scripted_output_release_second_write(&fake);
        TEST_ASSERT_EQUAL_INT(0, pthread_join(first_thread, NULL));
        TEST_ASSERT_EQUAL_INT(0, pthread_join(second_thread, NULL));
        TEST_ASSERT_EQUAL_INT(0, pthread_join(reset_thread, NULL));

        set_calls_during_write = fake.set_hw_config_calls;
        reset_calls_during_write = fake.reset_output_calls;
        post_set_result = acmf_handle_set_hw_config(handle, &config);
        post_reset_result = acmf_handle_reset_output(handle, 1U);

        TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
        TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
        TEST_ASSERT_EQUAL_INT(0, pthread_cond_destroy(&second_start_cond));
        TEST_ASSERT_EQUAL_INT(0, pthread_mutex_destroy(&second_start_mutex));
        TEST_ASSERT_EQUAL_INT(0, pthread_cond_destroy(&reset_start_cond));
        TEST_ASSERT_EQUAL_INT(0, pthread_mutex_destroy(&reset_start_mutex));
        TEST_ASSERT_EQUAL_INT(0, pthread_cond_destroy(&result_cond));
        TEST_ASSERT_EQUAL_INT(0, pthread_mutex_destroy(&result_mutex));
        TEST_ASSERT_EQUAL_INT(0, pthread_cond_destroy(&fake.sync_cond));
        TEST_ASSERT_EQUAL_INT(0, pthread_mutex_destroy(&fake.sync_mutex));

        TEST_ASSERT_TRUE(saw_zero);
        TEST_ASSERT_TRUE(saw_second_start);
        TEST_ASSERT_TRUE(saw_reset_start);
        TEST_ASSERT_EQUAL_INT(-EBUSY, update_result);
        TEST_ASSERT_EQUAL_INT(-EBUSY, set_result);
        TEST_ASSERT_EQUAL_INT(-EBUSY, reset.result);
        TEST_ASSERT_EQUAL_INT(0, set_calls_during_write);
        TEST_ASSERT_EQUAL_INT(0, reset_calls_during_write);
        TEST_ASSERT_EQUAL_INT(0, post_set_result);
        TEST_ASSERT_EQUAL_INT(0, post_reset_result);
        TEST_ASSERT_EQUAL_INT(1, fake.set_hw_config_calls);
        TEST_ASSERT_EQUAL_INT(1, fake.reset_output_calls);
        TEST_ASSERT_EQUAL_INT(0, first.result);
        TEST_ASSERT_EQUAL_INT(-EBUSY, second.result);
        TEST_ASSERT_TRUE(fake.data_was_tracked);
        TEST_ASSERT_EQUAL_INT(2, fake.written_samples);
        TEST_ASSERT_EQUAL_INT16_ARRAY(expected, fake.written, 2);
    }
}

void test_acmf_write_frame_timeout_retries_zero_until_complete(void)
{
    static const int16_t input[] = {1, 2};
    scripted_output_card_t fake = {
        .results = {0, 2},
        .result_count = 2,
    };
    acmf_card_t *card = register_scripted_output_card(
        &fake, "frame-timeout-retry", 16000U, 1U);
    acmf_handle_t *handle = tracked_handle_open(
        "frame-timeout-retry", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0,
                          acmf_handle_write_frame_timeout(handle, input, 2, 20U));
    TEST_ASSERT_EQUAL_INT(2, fake.call_count);
    TEST_ASSERT_EQUAL_INT(2, fake.written_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(input, fake.written, 2);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void test_acmf_write_frame_timeout_keeps_partial_write_offset(void)
{
    static const int16_t input[] = {1, 2, 3, 4};
    scripted_output_card_t fake = {
        .results = {2, 0, 2},
        .result_count = 3,
    };
    acmf_card_t *card = register_scripted_output_card(
        &fake, "frame-timeout-partial", 16000U, 1U);
    acmf_handle_t *handle = tracked_handle_open(
        "frame-timeout-partial", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0,
                          acmf_handle_write_frame_timeout(handle, input, 4, 20U));
    TEST_ASSERT_EQUAL_INT(3, fake.call_count);
    TEST_ASSERT_EQUAL_INT(4, fake.written_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(input, fake.written, 4);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void test_acmf_write_frame_timeout_expires_after_continuous_zero(void)
{
    static const int16_t input[] = {1};
    scripted_output_card_t fake = {
        .results = {0, 0, 0, 0, 0, 0, 0, 0},
        .result_count = 8,
    };
    acmf_card_t *card = register_scripted_output_card(
        &fake, "frame-timeout-expire", 16000U, 1U);
    acmf_handle_t *handle = tracked_handle_open(
        "frame-timeout-expire", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(-EAGAIN,
                          acmf_handle_write_frame_timeout(handle, input, 1, 2U));
    TEST_ASSERT_GREATER_THAN(1, fake.call_count);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void test_acmf_write_frame_timeout_progress_does_not_reset_deadline(void)
{
    static const int16_t input[] = {1, 2};
    scripted_output_card_t fake = {
        .results = {0, 1, 0, 1},
        .result_delay_ms = {0U, 3U, 0U, 0U},
        .result_count = 4,
    };
    acmf_card_t *card = register_scripted_output_card(
        &fake, "frame-timeout-deadline", 16000U, 1U);
    acmf_handle_t *handle = tracked_handle_open(
        "frame-timeout-deadline", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(-EAGAIN,
                          acmf_handle_write_frame_timeout(handle, input, 2, 2U));
    TEST_ASSERT_EQUAL_INT(3, fake.call_count);
    TEST_ASSERT_EQUAL_INT(1, fake.written_samples);
    TEST_ASSERT_EQUAL_INT16(1, fake.written[0]);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void test_acmf_write_frame_timeout_propagates_card_error(void)
{
    static const int16_t input[] = {1};
    scripted_output_card_t fake = {
        .results = {-EIO, 1},
        .result_count = 2,
    };
    acmf_card_t *card = register_scripted_output_card(
        &fake, "frame-timeout-error", 16000U, 1U);
    acmf_handle_t *handle = tracked_handle_open(
        "frame-timeout-error", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(-EIO,
                          acmf_handle_write_frame_timeout(handle, input, 1, 20U));
    TEST_ASSERT_EQUAL_INT(1, fake.call_count);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void test_acmf_write_frame_timeout_retries_resampled_frame_once(void)
{
    static const int16_t input[] = {
        2, 4, 6, 8, 10, 12,
        14, 16, 18, 20, 22, 24,
    };
    static const int16_t expected[] = {7, 19};
    scripted_output_card_t fake = {
        .results = {0, 2},
        .result_count = 2,
    };
    acmf_config_t user = {
        .sample_rate = 48000,
        .channels = 2,
        .bits_per_sample = 16,
    };
    acmf_card_t *card = register_scripted_output_card(
        &fake, "frame-timeout-resample", 16000U, 1U);
    acmf_handle_t *handle = tracked_handle_open(
        "frame-timeout-resample", ACMF_CAP_OUTPUT, &user);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_write_frame_timeout(
                                 handle, input,
                                 (int)(sizeof(input) / sizeof(input[0])), 20U));
    TEST_ASSERT_EQUAL_INT(2, fake.call_count);
    TEST_ASSERT_EQUAL_INT(2, fake.written_samples);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, fake.written, 2);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void test_acmf_output_only_rate_conversion_avoids_input_allocations(void)
{
    static fake_card_t fake = {0};
    acmf_card_t *card = register_card(&fake, "output-allocations",
                                      ACMF_CAP_OUTPUT, 8000, 1, 0, 0);
    int attempts_before = g_fake_runtime.allocation_attempts;
    acmf_handle_t *handle = tracked_handle_open(
        "output-allocations", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(2, g_fake_runtime.allocation_attempts - attempts_before);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_output_only_ignores_absent_capture_allocation_slot(void)
{
    static const int16_t input[] = {2, 4, 6, 8};
    static const int16_t expected[] = {3, 7};
    int16_t written[4] = {0};
    static fake_card_t fake = {0};
    acmf_card_t *card = register_card(&fake, "output-capture-oom",
                                      ACMF_CAP_OUTPUT, 8000, 1, 0, 0);

    fake_runtime_fail_allocation(3);
    acmf_handle_t *handle = tracked_handle_open(
        "output-capture-oom", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(2, acmf_handle_write(handle, input, 4));
    TEST_ASSERT_EQUAL_INT(2, fake_card_copy_written(&fake, written, 4));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, written, 2);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_input_capture_buffer_allocation_failure_fails_open(void)
{
    static fake_card_t fake = {0};
    fake_card_snapshot_t state;
    acmf_card_t *card = register_card(&fake, "input-capture-oom",
                                      ACMF_CAP_INPUT, 8000, 1, 0, 0);

    fake_runtime_fail_allocation(4);
    acmf_handle_t *handle = tracked_handle_open(
        "input-capture-oom", ACMF_CAP_INPUT, &s_mono_16k);

    TEST_ASSERT_NULL(handle);
    TEST_ASSERT_TRUE(fake_card_get_snapshot(&fake, &state));
    TEST_ASSERT_EQUAL_INT(1, state.open_calls);
    TEST_ASSERT_EQUAL_INT(1, state.close_calls);
    cleanup_card(card, &fake);
}

void test_acmf_write_resamples_stereo_channels_independently(void)
{
    static const int16_t input[] = {10, 20, 30, 40};
    static const int16_t expected[] = {10, 20, 10, 20, 30, 40, 30, 40};
    int16_t written[8] = {0};
    static fake_card_t fake = {0};
    acmf_config_t user = {
        .sample_rate = 8000,
        .channels = 2,
        .bits_per_sample = 16,
    };
    acmf_card_t *card = register_card(&fake, "stereo-rate",
                                      ACMF_CAP_OUTPUT, 16000, 2, 0, 0);
    acmf_handle_t *handle = tracked_handle_open(
        "stereo-rate", ACMF_CAP_OUTPUT, &user);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(8, acmf_handle_write(handle, input, 4));
    TEST_ASSERT_EQUAL_INT(8, fake_card_copy_written(&fake, written, 8));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, written, 8);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_read_passthrough_and_upsamples_8k_to_16k(void)
{
    static const int16_t passthrough[] = {7, -8, 9};
    static const int16_t low_rate[] = {3, -5};
    static const int16_t up_expected[] = {3, 3, -5, -5};
    int16_t output[8] = {0};
    static fake_card_t pass_fake = {0};
    static fake_card_t rate_fake = {0};
    acmf_card_t *pass_card = register_card(&pass_fake, "read-pass",
                                           ACMF_CAP_INPUT, 16000, 1, 0, 0);
    acmf_card_t *rate_card = register_card(&rate_fake, "read-rate",
                                           ACMF_CAP_INPUT, 8000, 1, 0, 0);
    acmf_handle_t *pass_handle = tracked_handle_open(
        "read-pass", ACMF_CAP_INPUT, &s_mono_16k);
    acmf_handle_t *rate_handle = tracked_handle_open(
        "read-rate", ACMF_CAP_INPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(pass_handle);
    TEST_ASSERT_NOT_NULL(rate_handle);
    TEST_ASSERT_EQUAL_INT(3, fake_card_set_read_data(&pass_fake,
                                                    passthrough, 3));
    TEST_ASSERT_EQUAL_INT(3, acmf_handle_read(pass_handle, output, 3, 17));
    TEST_ASSERT_EQUAL_INT16_ARRAY(passthrough, output, 3);
    TEST_ASSERT_EQUAL_INT(2, fake_card_set_read_data(&rate_fake, low_rate, 2));
    TEST_ASSERT_EQUAL_INT(4, acmf_handle_read(rate_handle, output, 4, 23));
    TEST_ASSERT_EQUAL_INT16_ARRAY(up_expected, output, 4);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(rate_handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(pass_handle));
    cleanup_card(rate_card, &rate_fake);
    cleanup_card(pass_card, &pass_fake);
}

void test_acmf_read_converts_stereo_hardware_to_mono(void)
{
    static const int16_t stereo[] = {2, 4, -4, 2};
    static const int16_t expected[] = {3, -1};
    int16_t output[2] = {0};
    static fake_card_t fake = {0};
    acmf_card_t *card = register_card(&fake, "read-channels",
                                      ACMF_CAP_INPUT, 16000, 2, 0, 0);
    acmf_handle_t *handle = tracked_handle_open("read-channels", ACMF_CAP_INPUT,
                                                &s_mono_16k);
    int result;

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(4, fake_card_set_read_data(&fake, stereo, 4));
    result = acmf_handle_read(handle, output, 2, 19);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);

    TEST_ASSERT_EQUAL_INT(2, result);
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, 2);
}

void test_acmf_read_chunks_large_stereo_to_mono_conversion(void)
{
    enum { OUTPUT_SAMPLES = CONFIG_ACMF_LOOPBACK_BUF_SAMPLES + 1 };
    int16_t input[OUTPUT_SAMPLES * 2];
    int16_t expected[OUTPUT_SAMPLES];
    int16_t output[OUTPUT_SAMPLES];
    static fake_card_t fake = {0};
    acmf_card_t *card = register_card(&fake, "read-large-downmix",
                                      ACMF_CAP_INPUT, 16000, 2, 0, 0);
    acmf_handle_t *handle = tracked_handle_open(
        "read-large-downmix", ACMF_CAP_INPUT, &s_mono_16k);

    for (int i = 0; i < OUTPUT_SAMPLES; ++i) {
        input[i * 2] = (int16_t)i;
        input[i * 2 + 1] = (int16_t)(i + 2);
        expected[i] = (int16_t)(i + 1);
        output[i] = 0;
    }
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(OUTPUT_SAMPLES * 2,
                          fake_card_set_read_data(&fake, input,
                                                  OUTPUT_SAMPLES * 2));
    TEST_ASSERT_EQUAL_INT(OUTPUT_SAMPLES,
                          acmf_handle_read(handle, output, OUTPUT_SAMPLES, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, OUTPUT_SAMPLES);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_read_chunks_large_mono_rate_conversion(void)
{
    enum {
        INPUT_SAMPLES = CONFIG_ACMF_LOOPBACK_BUF_SAMPLES + 1,
        OUTPUT_SAMPLES = INPUT_SAMPLES * 2,
    };
    int16_t input[INPUT_SAMPLES];
    int16_t expected[OUTPUT_SAMPLES];
    int16_t output[OUTPUT_SAMPLES];
    static fake_card_t fake = {0};
    acmf_card_t *card = register_card(&fake, "read-large-rate",
                                      ACMF_CAP_INPUT, 8000, 1, 0, 0);
    acmf_handle_t *handle = tracked_handle_open(
        "read-large-rate", ACMF_CAP_INPUT, &s_mono_16k);

    for (int i = 0; i < INPUT_SAMPLES; ++i) {
        input[i] = (int16_t)(i + 1);
        expected[i * 2] = input[i];
        expected[i * 2 + 1] = input[i];
    }
    memset(output, 0, sizeof(output));
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(INPUT_SAMPLES,
                          fake_card_set_read_data(&fake, input, INPUT_SAMPLES));
    TEST_ASSERT_EQUAL_INT(OUTPUT_SAMPLES,
                          acmf_handle_read(handle, output, OUTPUT_SAMPLES, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, OUTPUT_SAMPLES);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_read_chunks_large_stereo_rate_conversion(void)
{
    enum {
        INPUT_FRAMES = (CONFIG_ACMF_LOOPBACK_BUF_SAMPLES / 2) + 1,
        INPUT_SAMPLES = INPUT_FRAMES * 2,
        OUTPUT_SAMPLES = INPUT_SAMPLES * 2,
    };
    int16_t input[INPUT_SAMPLES];
    int16_t expected[OUTPUT_SAMPLES];
    int16_t output[OUTPUT_SAMPLES];
    static fake_card_t fake = {0};
    acmf_config_t stereo_16k = {
        .sample_rate = 16000,
        .channels = 2,
        .bits_per_sample = 16,
    };
    acmf_card_t *card = register_card(&fake, "read-large-stereo-rate",
                                      ACMF_CAP_INPUT, 8000, 2, 0, 0);
    acmf_handle_t *handle = tracked_handle_open(
        "read-large-stereo-rate", ACMF_CAP_INPUT, &stereo_16k);

    for (int i = 0; i < INPUT_FRAMES; ++i) {
        int out = i * 4;
        input[i * 2] = (int16_t)(i + 1);
        input[i * 2 + 1] = (int16_t)(1000 + i);
        expected[out] = input[i * 2];
        expected[out + 1] = input[i * 2 + 1];
        expected[out + 2] = input[i * 2];
        expected[out + 3] = input[i * 2 + 1];
    }
    memset(output, 0, sizeof(output));
    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(INPUT_SAMPLES,
                          fake_card_set_read_data(&fake, input, INPUT_SAMPLES));
    TEST_ASSERT_EQUAL_INT(OUTPUT_SAMPLES,
                          acmf_handle_read(handle, output, OUTPUT_SAMPLES, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, OUTPUT_SAMPLES);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_chunked_read_returns_converted_partial_driver_data(void)
{
    static const int16_t input[] = {3, 5, 7, 9, 11};
    static const int16_t expected[] = {3, 3, 5, 5, 7, 7};
    int16_t output[16] = {0};
    static fake_card_t fake = {0};
    acmf_card_t *card = register_card(&fake, "read-partial-rate",
                                      ACMF_CAP_INPUT, 8000, 1, 0, 0);
    acmf_handle_t *handle = tracked_handle_open(
        "read-partial-rate", ACMF_CAP_INPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(5, fake_card_set_read_data(&fake, input, 5));
    TEST_ASSERT_TRUE(fake_card_set_result(&fake, FAKE_CARD_READ_RESULT, 3));
    TEST_ASSERT_EQUAL_INT(6, acmf_handle_read(handle, output, 16, 0));
    TEST_ASSERT_EQUAL_INT16_ARRAY(expected, output, 6);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_chunked_read_returns_output_before_zero_or_error(void)
{
    enum {
        INPUT_SAMPLES = CONFIG_ACMF_LOOPBACK_BUF_SAMPLES,
        OUTPUT_SAMPLES = INPUT_SAMPLES * 2,
        REQUEST_SAMPLES = OUTPUT_SAMPLES + 2,
    };
    int16_t input[INPUT_SAMPLES];
    int16_t output[REQUEST_SAMPLES];
    int read_results[] = {INPUT_SAMPLES, -EIO};
    static fake_card_t zero_fake = {0};
    static fake_card_t error_fake = {0};
    acmf_card_t *zero_card = register_card(&zero_fake, "read-zero-after-data",
                                           ACMF_CAP_INPUT, 8000, 1, 0, 0);
    acmf_card_t *error_card = register_card(&error_fake, "read-error-after-data",
                                            ACMF_CAP_INPUT, 8000, 1, 0, 0);
    acmf_handle_t *zero_handle = tracked_handle_open(
        "read-zero-after-data", ACMF_CAP_INPUT, &s_mono_16k);
    acmf_handle_t *error_handle = tracked_handle_open(
        "read-error-after-data", ACMF_CAP_INPUT, &s_mono_16k);

    for (int i = 0; i < INPUT_SAMPLES; ++i) {
        input[i] = (int16_t)(i + 1);
    }
    TEST_ASSERT_NOT_NULL(zero_handle);
    TEST_ASSERT_NOT_NULL(error_handle);
    TEST_ASSERT_EQUAL_INT(INPUT_SAMPLES,
                          fake_card_set_read_data(&zero_fake, input,
                                                  INPUT_SAMPLES));
    TEST_ASSERT_EQUAL_INT(OUTPUT_SAMPLES,
                          acmf_handle_read(zero_handle, output,
                                           REQUEST_SAMPLES, 0));
    for (int i = 0; i < INPUT_SAMPLES; ++i) {
        TEST_ASSERT_EQUAL_INT16(input[i], output[i * 2]);
        TEST_ASSERT_EQUAL_INT16(input[i], output[i * 2 + 1]);
    }

    TEST_ASSERT_EQUAL_INT(INPUT_SAMPLES,
                          fake_card_set_read_data(&error_fake, input,
                                                  INPUT_SAMPLES));
    TEST_ASSERT_TRUE(fake_card_set_read_results(
        &error_fake, read_results,
        (int)(sizeof(read_results) / sizeof(read_results[0]))));
    TEST_ASSERT_EQUAL_INT(OUTPUT_SAMPLES,
                          acmf_handle_read(error_handle, output,
                                           REQUEST_SAMPLES, 0));
    for (int i = 0; i < INPUT_SAMPLES; ++i) {
        TEST_ASSERT_EQUAL_INT16(input[i], output[i * 2]);
        TEST_ASSERT_EQUAL_INT16(input[i], output[i * 2 + 1]);
    }

    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(error_handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(zero_handle));
    cleanup_card(error_card, &error_fake);
    cleanup_card(zero_card, &zero_fake);
}

void test_acmf_io_propagates_driver_errors_and_validates_closed_handles(void)
{
    static fake_card_t fake = {0};
    int16_t sample = 1;
    acmf_card_t *card = register_card(
        &fake, "io-errors", ACMF_CAP_INPUT | ACMF_CAP_OUTPUT,
        16000, 1, 0, 0);
    acmf_handle_t *handle = tracked_handle_open(
        "io-errors", ACMF_CAP_INPUT | ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(handle);
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_write(NULL, &sample, 1));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_write(handle, NULL, 1));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_write(handle, &sample, 0));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_read(NULL, &sample, 1, 0));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_read(handle, NULL, 1, 0));
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_read(handle, &sample, 0, 0));
    TEST_ASSERT_TRUE(fake_card_set_result(&fake, FAKE_CARD_WRITE_RESULT, -EPIPE));
    TEST_ASSERT_TRUE(fake_card_set_result(&fake, FAKE_CARD_READ_RESULT, -ETIMEDOUT));
    TEST_ASSERT_EQUAL_INT(-EPIPE, acmf_handle_write(handle, &sample, 1));
    TEST_ASSERT_EQUAL_INT(-ETIMEDOUT,
                          acmf_handle_read(handle, &sample, 1, 31));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_write(handle, &sample, 1));
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_read(handle, &sample, 1, 0));
    TEST_ASSERT_EQUAL_INT(-ENODEV, tracked_handle_close(handle));
    cleanup_card(card, &fake);
}

void test_acmf_output_reset_validates_support_and_forwards_duration(void)
{
    acmf_card_t *plain_card = tracked_card_register(
        "plain-reset", ACMF_CAP_OUTPUT, 0, 0,
        &s_ops_without_hw_set, NULL);
    acmf_card_t *reset_card = tracked_card_register(
        "with-reset", ACMF_CAP_OUTPUT, 0, 0,
        &s_ops_with_output_reset, NULL);
    acmf_handle_t *plain = tracked_handle_open(
        "plain-reset", ACMF_CAP_OUTPUT, &s_mono_16k);
    acmf_handle_t *reset = tracked_handle_open(
        "with-reset", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(plain_card);
    TEST_ASSERT_NOT_NULL(reset_card);
    TEST_ASSERT_NOT_NULL(plain);
    TEST_ASSERT_NOT_NULL(reset);
    TEST_ASSERT_EQUAL_INT(-EINVAL, acmf_handle_reset_output(NULL, 10U));
    TEST_ASSERT_EQUAL_INT(-ENOTSUP, acmf_handle_reset_output(plain, 10U));

    s_direct_reset_calls = 0;
    s_direct_reset_fade_ms = 0U;
    TEST_ASSERT_EQUAL_INT(0, acmf_handle_reset_output(reset, 10U));
    TEST_ASSERT_EQUAL_INT(1, s_direct_reset_calls);
    TEST_ASSERT_EQUAL_UINT32(10U, s_direct_reset_fade_ms);

    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(reset));
    TEST_ASSERT_EQUAL_INT(-ENODEV, acmf_handle_reset_output(reset, 10U));
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(plain));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(reset_card));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(plain_card));
}

void test_acmf_output_reset_keeps_card_alive_until_callback_returns(void)
{
    acmf_card_t *card = tracked_card_register(
        "reset-lifetime", ACMF_CAP_OUTPUT, 0, 0,
        &s_ops_with_output_reset, NULL);
    acmf_handle_t *handle = tracked_handle_open(
        "reset-lifetime", ACMF_CAP_OUTPUT, &s_mono_16k);

    TEST_ASSERT_NOT_NULL(card);
    TEST_ASSERT_NOT_NULL(handle);
    s_direct_reset_unregister_card = card;
    s_direct_reset_unregister_result = -1;
    s_direct_reset_in_callback = false;
    s_direct_close_during_reset = false;
    s_direct_close_calls = 0;

    TEST_ASSERT_EQUAL_INT(0, acmf_handle_reset_output(handle, 10U));
    TEST_ASSERT_EQUAL_INT(0, s_direct_reset_unregister_result);
    TEST_ASSERT_FALSE(s_direct_close_during_reset);
    TEST_ASSERT_EQUAL_INT(1, s_direct_close_calls);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));

    s_direct_reset_unregister_card = NULL;
}

void test_acmf_output_reset_recreates_write_resampler(void)
{
    int attempts_before;
    int reset_result;
    acmf_card_t *card;
    acmf_handle_t *handle;

    s_direct_hw_rate = 48000U;
    card = tracked_card_register("reset-resampler", ACMF_CAP_OUTPUT, 0, 0,
                                 &s_ops_with_output_reset, NULL);
    handle = tracked_handle_open("reset-resampler", ACMF_CAP_OUTPUT,
                                 &s_mono_16k);

    TEST_ASSERT_NOT_NULL(card);
    TEST_ASSERT_NOT_NULL(handle);
    attempts_before = g_fake_runtime.allocation_attempts;
    reset_result = acmf_handle_reset_output(handle, 10U);
    s_direct_hw_rate = 16000U;

    TEST_ASSERT_EQUAL_INT(0, reset_result);
    TEST_ASSERT_EQUAL_INT(1, g_fake_runtime.allocation_attempts - attempts_before);
    TEST_ASSERT_EQUAL_INT(0, tracked_handle_close(handle));
    TEST_ASSERT_EQUAL_INT(0, tracked_card_unregister(card));
}

void run_acmf_core_tests(void)
{
    RUN_TEST(test_acmf_init_reports_mutex_allocation_failure);
    RUN_TEST(test_acmf_rejects_api_before_init);
    RUN_TEST(test_acmf_init_succeeds_and_is_idempotent);
    RUN_TEST(test_acmf_registration_rejects_null_inputs_and_duplicates);
    RUN_TEST(test_acmf_card_slots_are_bounded_and_reusable);
    RUN_TEST(test_acmf_card_queries_and_caps_callback_report_updates);
    RUN_TEST(test_acmf_card_query_and_priority_validate_arguments);
    RUN_TEST(test_acmf_default_routes_and_reroutes_by_output_priority);
    RUN_TEST(test_acmf_default_proxy_reroutes_when_higher_priority_card_registers);
    RUN_TEST(test_acmf_default_proxy_keeps_old_card_when_new_card_open_fails);
    RUN_TEST(test_acmf_default_proxy_keeps_old_capture_when_new_callback_fails);
    RUN_TEST(test_acmf_stereo_input_proxy_migrates_without_reusing_old_resampler);
    RUN_TEST(test_acmf_stereo_input_proxy_setup_oom_keeps_old_resamplers);
    RUN_TEST(test_acmf_input_priority_and_named_route_are_independent);
    RUN_TEST(test_acmf_open_rejects_caps_and_propagates_card_open_failure);
    RUN_TEST(test_acmf_handle_slots_are_bounded);
    RUN_TEST(test_acmf_close_is_reference_counted);
    RUN_TEST(test_acmf_hardware_config_get_update_and_failure);
    RUN_TEST(test_acmf_hardware_config_set_reports_not_supported);
    RUN_TEST(test_acmf_unregister_active_card_detaches_handle_and_releases_buffers);
    RUN_TEST(test_acmf_write_passthrough_and_channel_conversion);
    RUN_TEST(test_acmf_write_resamples_between_8k_and_16k);
    RUN_TEST(test_acmf_write_returns_zero_before_downsample_has_enough_input);
    RUN_TEST(test_acmf_write_frame_downmixes_and_downsamples_48k_stereo_to_16k_mono);
    RUN_TEST(test_acmf_write_frame_handles_partial_card_writes);
    RUN_TEST(test_acmf_write_frame_waits_for_transient_card_backpressure);
    RUN_TEST(test_acmf_write_frame_timeout_zero_returns_eagain_after_one_zero);
    RUN_TEST(test_acmf_write_frame_timeout_defers_close_until_retry_finishes);
    RUN_TEST(test_acmf_card_update_caps_rejects_closed_handle_active_write);
    RUN_TEST(test_acmf_write_frame_timeout_rejects_concurrent_handle_operations);
    RUN_TEST(test_acmf_write_frame_timeout_retries_zero_until_complete);
    RUN_TEST(test_acmf_write_frame_timeout_keeps_partial_write_offset);
    RUN_TEST(test_acmf_write_frame_timeout_expires_after_continuous_zero);
    RUN_TEST(test_acmf_write_frame_timeout_progress_does_not_reset_deadline);
    RUN_TEST(test_acmf_write_frame_timeout_propagates_card_error);
    RUN_TEST(test_acmf_write_frame_timeout_retries_resampled_frame_once);
    RUN_TEST(test_acmf_output_only_rate_conversion_avoids_input_allocations);
    RUN_TEST(test_acmf_output_only_ignores_absent_capture_allocation_slot);
    RUN_TEST(test_acmf_input_capture_buffer_allocation_failure_fails_open);
    RUN_TEST(test_acmf_write_resamples_stereo_channels_independently);
    RUN_TEST(test_acmf_read_passthrough_and_upsamples_8k_to_16k);
    RUN_TEST(test_acmf_read_converts_stereo_hardware_to_mono);
    RUN_TEST(test_acmf_read_chunks_large_stereo_to_mono_conversion);
    RUN_TEST(test_acmf_read_chunks_large_mono_rate_conversion);
    RUN_TEST(test_acmf_read_chunks_large_stereo_rate_conversion);
    RUN_TEST(test_acmf_chunked_read_returns_converted_partial_driver_data);
    RUN_TEST(test_acmf_chunked_read_returns_output_before_zero_or_error);
    RUN_TEST(test_acmf_io_propagates_driver_errors_and_validates_closed_handles);
    RUN_TEST(test_acmf_output_reset_validates_support_and_forwards_duration);
    RUN_TEST(test_acmf_output_reset_keeps_card_alive_until_callback_returns);
    RUN_TEST(test_acmf_output_reset_recreates_write_resampler);
}
