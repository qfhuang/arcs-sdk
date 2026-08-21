/**
 * Copyright (c) 2026, LISTENAI
 *
 * ACMF card adapter — Bluetooth unified card.
 * No resampling or channel conversion — handled by ACMF handle layer.
 */

#include "acmf.h"
#include "acmf_bt.h"
#include "bt_audio_interface_virtual.h"

#include <string.h>
#include <errno.h>

#include <lisa_mem.h>
#include <lisa_semaphore.h>
#include <lisa_thread.h>

#define TAG "acmf_bt"
#include <lisa_log.h>

#define BT_A2DP_RATE 48000
#define BT_HFP_RATE  8000

#define HFP_RING_SIZE        3200
#define VINTF_OPEN_TIMEOUT_MS 5000
#define VINTF_ABORT_OPEN_TIMEOUT_MS 500
#define VINTF_DRAIN_TIMEOUT_MS 500
#define VINTF_DISCARD_TIMEOUT_MS 500
#define VINTF_OPEN_POLL_MS 10
#define BT_FADE_MAX_STEPS 10U

extern bt_audio_error_t bt_vintf_set_encode_mode(bool encode_pcm);

typedef enum {
    BT_OPEN_CLOSED = 0,
    BT_OPEN_STARTING,
    BT_OPEN_LAUNCHING,
    BT_OPEN_OPENING,
    BT_OPEN_COMPLETING,
    BT_OPEN_CANCELING,
    BT_OPEN_OPENED,
} bt_open_state_t;

struct bt_ctx {
    int profile;
    uint32_t open_lifecycle;
    /* Set after the remote side stops the stream.  Keep the ACMF handle
     * alive for route management, but do not reopen A2DP from every PCM
     * callback until the card is explicitly opened again after reconnect. */
    bool stream_stopped;
    int bt_channels;
    int bt_sample_rate;
    uint32_t prepare_generation;
    acmf_bt_prepare_cb_t prepare_callback;
    void *prepare_user_data;
    acmf_card_capture_cb_t capture_cb;
    void *capture_arg;
    bool fade_in_pending;
    uint8_t fade_restore_volume;
    uint32_t fade_in_ms;

    /* HFP capture ring buffer */
    int16_t *hfp_ring;
    volatile int hfp_head;
    volatile int hfp_tail;
    int hfp_ring_size;
    lisa_semaphore_t *hfp_sem;
};

static struct bt_ctx s_bt_ctx;
static uint32_t s_bt_request_sequence;

static int bt_current_profile(void)
{
#if defined(CONFIG_ACMF_BT_PROFILE)
    return acmf_bt_get_profile();
#else
    return ACMF_BT_PROFILE_A2DP;
#endif
}

static int bt_open_profile(struct bt_ctx *c, int profile);
static void bt_close_profile(struct bt_ctx *c);
static void bt_ramp_volume(uint8_t start_volume, uint8_t end_volume,
                           uint32_t fade_ms, const char *direction);

#define BT_OPEN_STATE_BITS 3U
#define BT_OPEN_STATE_MASK ((1U << BT_OPEN_STATE_BITS) - 1U)
#define BT_OPEN_REQUEST_MASK (UINT32_MAX >> BT_OPEN_STATE_BITS)

static uint32_t bt_open_lifecycle_value(uint32_t request_id,
                                        bt_open_state_t state)
{
    return ((request_id & BT_OPEN_REQUEST_MASK) << BT_OPEN_STATE_BITS) |
           (uint32_t)state;
}

static uint32_t bt_open_lifecycle(const struct bt_ctx *c)
{
    return __atomic_load_n(&c->open_lifecycle, __ATOMIC_ACQUIRE);
}

static bt_open_state_t bt_lifecycle_state(uint32_t lifecycle)
{
    return (bt_open_state_t)(lifecycle & BT_OPEN_STATE_MASK);
}

static uint32_t bt_lifecycle_request_id(uint32_t lifecycle)
{
    return (uint32_t)(lifecycle >> BT_OPEN_STATE_BITS);
}

static bt_open_state_t bt_open_state(const struct bt_ctx *c)
{
    return bt_lifecycle_state(bt_open_lifecycle(c));
}

static void bt_clear_prepare_metadata(struct bt_ctx *c)
{
    __atomic_store_n(&c->prepare_user_data, NULL, __ATOMIC_RELAXED);
    __atomic_store_n(&c->prepare_callback, NULL, __ATOMIC_RELAXED);
    __atomic_store_n(&c->prepare_generation, 0U, __ATOMIC_RELAXED);
}

static uint32_t bt_next_request_id(void)
{
    uint32_t request_id =
        __atomic_add_fetch(&s_bt_request_sequence, 1U, __ATOMIC_RELAXED) &
        BT_OPEN_REQUEST_MASK;

    if (request_id == 0U) {
        request_id =
            __atomic_add_fetch(&s_bt_request_sequence, 1U, __ATOMIC_RELAXED) &
            BT_OPEN_REQUEST_MASK;
    }
    return request_id;
}

static bool bt_claim_open_cancel(struct bt_ctx *c,
                                 uint32_t request_id,
                                 bt_open_state_t *previous_state,
                                 uint32_t *claimed_request_id)
{
    uint32_t lifecycle = bt_open_lifecycle(c);

    for (;;) {
        bt_open_state_t state = bt_lifecycle_state(lifecycle);
        uint32_t active_request_id = bt_lifecycle_request_id(lifecycle);
        uint32_t expected = lifecycle;
        uint32_t canceling;

        if ((request_id != 0U && active_request_id != request_id) ||
            (state != BT_OPEN_STARTING && state != BT_OPEN_LAUNCHING &&
             state != BT_OPEN_OPENING && state != BT_OPEN_COMPLETING)) {
            return false;
        }
        canceling = bt_open_lifecycle_value(active_request_id,
                                             BT_OPEN_CANCELING);
        if (__atomic_compare_exchange_n(&c->open_lifecycle, &expected,
                                        canceling, false,
                                        __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            if (previous_state != NULL) {
                *previous_state = state;
            }
            if (claimed_request_id != NULL) {
                *claimed_request_id = active_request_id;
            }
            return true;
        }
        lifecycle = expected;
    }
}

static bt_audio_error_t bt_finish_open_cancel(
    struct bt_ctx *c, bt_open_state_t previous_state, uint32_t request_id)
{
    bt_audio_error_t abort_err = BT_AUDIO_OK;
    uint32_t canceling = bt_open_lifecycle_value(request_id,
                                                  BT_OPEN_CANCELING);

    if (previous_state == BT_OPEN_STARTING ||
        previous_state == BT_OPEN_LAUNCHING) {
        for (uint32_t waited_ms = 0U;
             waited_ms < VINTF_ABORT_OPEN_TIMEOUT_MS;
             waited_ms++) {
            if (bt_open_lifecycle(c) != canceling) {
                return BT_AUDIO_OK;
            }
            (void)lisa_thread_mdelay(1U);
        }
        return BT_AUDIO_ERR_TIMEOUT;
    }

    bt_clear_prepare_metadata(c);
    abort_err = vintf_profile_abort_open(VINTF_ABORT_OPEN_TIMEOUT_MS);
    if (abort_err != BT_AUDIO_OK && vintf_profile_is_opened()) {
        abort_err = vintf_profile_close();
    }
    __atomic_store_n(&c->open_lifecycle,
                     bt_open_lifecycle_value(0U, BT_OPEN_CLOSED),
                     __ATOMIC_RELEASE);
    return abort_err;
}

/* Ring buffer helpers */
static inline int ring_avail(const struct bt_ctx *c)
{
    int avail = c->hfp_head - c->hfp_tail;
    if (avail < 0) avail += c->hfp_ring_size;
    return avail;
}

static inline int ring_free(const struct bt_ctx *c)
{
    return c->hfp_ring_size - 1 - ring_avail(c);
}

static void hfp_capture_cb(const void *buffer, size_t size, void *user_data)
{
    struct bt_ctx *c = user_data;
    if (!c || !buffer || size == 0) {
        return;
    }

    int samples = (int)(size / sizeof(int16_t));
    const int16_t *src = buffer;

    if (c->hfp_ring) {
        int ring_samples = samples;
        int free_cnt = ring_free(c);
        if (ring_samples > free_cnt) {
            ring_samples = free_cnt;
        }

        int head = c->hfp_head;
        for (int i = 0; i < ring_samples; i++) {
            c->hfp_ring[head] = src[i];
            if (++head >= c->hfp_ring_size) {
                head = 0;
            }
        }
        c->hfp_head = head;

        if (c->hfp_sem) {
            lisa_semaphore_give(c->hfp_sem);
        }
    }

    if (c->capture_cb) {
        acmf_card_capture_event_t event = {
            .mic_data = src,
            .mic_samples = samples,
            .echo_data = NULL,
            .echo_samples = 0,
        };
        c->capture_cb(&event, c->capture_arg);
    }
}

static void on_vintf_open_complete(bt_audio_format_t format,
                                   void *open_user_data)
{
    acmf_bt_prepare_cb_t callback;
    void *user_data;
    uint32_t generation;
    uint32_t request_id = (uint32_t)(uintptr_t)open_user_data;
    uint32_t expected;

    if (request_id == 0U) {
        return;
    }
    expected = bt_open_lifecycle(&s_bt_ctx);
    for (;;) {
        bt_open_state_t state = bt_lifecycle_state(expected);
        uint32_t current = expected;

        if (bt_lifecycle_request_id(expected) != request_id ||
            (state != BT_OPEN_LAUNCHING && state != BT_OPEN_OPENING)) {
            return;
        }
        if (__atomic_compare_exchange_n(
                &s_bt_ctx.open_lifecycle, &current,
                bt_open_lifecycle_value(request_id, BT_OPEN_COMPLETING),
                false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            break;
        }
        expected = current;
    }

    __atomic_store_n(&s_bt_ctx.bt_channels, format.channels, __ATOMIC_RELAXED);
    __atomic_store_n(&s_bt_ctx.bt_sample_rate, format.sample_rate,
                     __ATOMIC_RELAXED);
    callback = __atomic_load_n(&s_bt_ctx.prepare_callback, __ATOMIC_RELAXED);
    user_data = __atomic_load_n(&s_bt_ctx.prepare_user_data, __ATOMIC_RELAXED);
    generation = __atomic_load_n(&s_bt_ctx.prepare_generation,
                                 __ATOMIC_RELAXED);
    __atomic_store_n(&s_bt_ctx.stream_stopped, false, __ATOMIC_RELAXED);
    bt_clear_prepare_metadata(&s_bt_ctx);

    expected = bt_open_lifecycle_value(request_id, BT_OPEN_COMPLETING);
    if (!__atomic_compare_exchange_n(
            &s_bt_ctx.open_lifecycle, &expected,
            bt_open_lifecycle_value(request_id, BT_OPEN_OPENED), false,
                                     __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
        return;
    }

    LISA_LOGI(TAG, "vintf opened: rate=%u ch=%u", format.sample_rate, format.channels);
    if (callback != NULL) {
        acmf_bt_callback_enter();
        callback(generation, 0, user_data);
        acmf_bt_callback_exit();
    }
}

static bool bt_begin_profile_launch(struct bt_ctx *c, uint32_t request_id)
{
    uint32_t expected = bt_open_lifecycle_value(request_id, BT_OPEN_STARTING);

    if (__atomic_compare_exchange_n(
            &c->open_lifecycle, &expected,
            bt_open_lifecycle_value(request_id, BT_OPEN_LAUNCHING), false,
                                     __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
        return true;
    }
    if (expected ==
        bt_open_lifecycle_value(request_id, BT_OPEN_CANCELING)) {
        bt_clear_prepare_metadata(c);
        __atomic_store_n(&c->open_lifecycle,
                         bt_open_lifecycle_value(0U, BT_OPEN_CLOSED),
                         __ATOMIC_RELEASE);
    }
    return false;
}

static int bt_finish_profile_launch(struct bt_ctx *c, uint32_t request_id,
                                    bt_audio_error_t err)
{
    uint32_t expected =
        bt_open_lifecycle_value(request_id, BT_OPEN_LAUNCHING);

    if (err == BT_AUDIO_OK) {
        if (__atomic_compare_exchange_n(
                &c->open_lifecycle, &expected,
                bt_open_lifecycle_value(request_id, BT_OPEN_OPENING), false,
                                         __ATOMIC_RELEASE,
                                         __ATOMIC_ACQUIRE)) {
            return ACMF_BT_PREPARE_PENDING;
        }
    } else if (__atomic_compare_exchange_n(
                   &c->open_lifecycle, &expected,
                   bt_open_lifecycle_value(request_id, BT_OPEN_CANCELING),
                   false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        bt_clear_prepare_metadata(c);
        __atomic_store_n(&c->open_lifecycle,
                         bt_open_lifecycle_value(0U, BT_OPEN_CLOSED),
                         __ATOMIC_RELEASE);
        return -EIO;
    }

    if (expected ==
        bt_open_lifecycle_value(request_id, BT_OPEN_CANCELING)) {
        bt_audio_error_t abort_err = BT_AUDIO_OK;

        bt_clear_prepare_metadata(c);
        if (err == BT_AUDIO_OK) {
            abort_err = vintf_profile_abort_open(
                VINTF_ABORT_OPEN_TIMEOUT_MS);
            if (abort_err != BT_AUDIO_OK && vintf_profile_is_opened()) {
                (void)vintf_profile_close();
            }
        }
        __atomic_store_n(&c->open_lifecycle,
                         bt_open_lifecycle_value(0U, BT_OPEN_CLOSED),
                         __ATOMIC_RELEASE);
        return -ECANCELED;
    }
    if (bt_lifecycle_request_id(expected) == request_id &&
        (bt_lifecycle_state(expected) == BT_OPEN_COMPLETING ||
         bt_lifecycle_state(expected) == BT_OPEN_OPENED)) {
        return ACMF_BT_PREPARE_PENDING;
    }
    return err == BT_AUDIO_OK ? -ECANCELED : -EIO;
}

static int bt_start_a2dp_prepare(struct bt_ctx *c, uint32_t generation,
                                 acmf_bt_prepare_cb_t callback,
                                 void *user_data,
                                 uint32_t *started_request_id)
{
    vintf_open_info_t info;
    uint32_t request_id;
    uint32_t expected;
    bt_audio_error_t err;
    int launch_result;

    if (bt_open_state(c) == BT_OPEN_OPENED) {
        return c->profile == ACMF_BT_PROFILE_A2DP ?
               ACMF_BT_PREPARE_READY : -EBUSY;
    }
    request_id = bt_next_request_id();
    expected = bt_open_lifecycle_value(0U, BT_OPEN_CLOSED);
    if (!__atomic_compare_exchange_n(
            &c->open_lifecycle, &expected,
            bt_open_lifecycle_value(request_id, BT_OPEN_STARTING), false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return -EBUSY;
    }
    if (started_request_id != NULL) {
        *started_request_id = request_id;
    }

    c->profile = ACMF_BT_PROFILE_A2DP;
    __atomic_store_n(&c->stream_stopped, false, __ATOMIC_RELAXED);
    __atomic_store_n(&c->prepare_generation, generation, __ATOMIC_RELAXED);
    __atomic_store_n(&c->prepare_callback, callback, __ATOMIC_RELAXED);
    __atomic_store_n(&c->prepare_user_data, user_data, __ATOMIC_RELAXED);
    info = (vintf_open_info_t) {
        .type = VINTF_PROFILE_PLAYBACK,
        .open_complete_callback = on_vintf_open_complete,
        .open_user_data = (void *)(uintptr_t)request_id,
    };
    if (!bt_begin_profile_launch(c, request_id)) {
        return -ECANCELED;
    }

    err = bt_vintf_set_encode_mode(true);
    if (err == BT_AUDIO_OK) {
        err = vintf_profile_open(&info);
    }
    launch_result = bt_finish_profile_launch(c, request_id, err);
    if (launch_result != ACMF_BT_PREPARE_PENDING) {
        return launch_result;
    }
    expected = bt_open_lifecycle(c);
    if (bt_lifecycle_request_id(expected) != request_id ||
        (bt_lifecycle_state(expected) != BT_OPEN_OPENING &&
         bt_lifecycle_state(expected) != BT_OPEN_COMPLETING &&
         bt_lifecycle_state(expected) != BT_OPEN_OPENED)) {
        return -ECANCELED;
    }

    return ACMF_BT_PREPARE_PENDING;
}

static int bt_open_profile(struct bt_ctx *c, int profile)
{
    bt_open_state_t state;
    uint32_t request_id = 0U;
    int ret;

    state = bt_open_state(c);
    if (state == BT_OPEN_OPENED) {
        return c->profile == profile ? 0 : -EBUSY;
    }
    if (state != BT_OPEN_CLOSED) {
        return -EINPROGRESS;
    }

    c->profile = profile;
    c->stream_stopped = false;
    c->fade_in_pending = false;
    c->fade_restore_volume = 0U;
    c->fade_in_ms = 0U;

    if (c->profile == ACMF_BT_PROFILE_HFP) {
        c->hfp_ring_size = HFP_RING_SIZE;
        c->hfp_ring = lisa_mem_alloc(c->hfp_ring_size * sizeof(int16_t));
        if (!c->hfp_ring) {
            ret = -ENOMEM;
            goto fail;
        }
        c->hfp_head = 0;
        c->hfp_tail = 0;
        c->hfp_sem = lisa_semaphore_create(1);
        if (!c->hfp_sem) {
            lisa_mem_free(c->hfp_ring);
            c->hfp_ring = NULL;
            ret = -ENOMEM;
            goto fail;
        }
    }

    if (c->profile == ACMF_BT_PROFILE_HFP) {
        vintf_open_info_t info;
        uint32_t expected;

        request_id = bt_next_request_id();
        expected = bt_open_lifecycle_value(0U, BT_OPEN_CLOSED);
        if (!__atomic_compare_exchange_n(
                &c->open_lifecycle, &expected,
                bt_open_lifecycle_value(request_id, BT_OPEN_STARTING), false,
                                         __ATOMIC_ACQ_REL,
                                         __ATOMIC_ACQUIRE)) {
            ret = -EINPROGRESS;
            goto fail_hfp;
        }
        if (!bt_begin_profile_launch(c, request_id)) {
            ret = -ECANCELED;
            goto fail;
        }
        info = (vintf_open_info_t) {
            .type = VINTF_PROFILE_CAPTURE,
            .open_complete_callback = on_vintf_open_complete,
            .open_user_data = (void *)(uintptr_t)request_id,
            .audio_data_callback = hfp_capture_cb,
            .user_data = c,
        };
        bt_audio_error_t err = vintf_profile_open(&info);
        ret = bt_finish_profile_launch(c, request_id, err);
        if (ret != ACMF_BT_PREPARE_PENDING) {
            if (ret == -ECANCELED) {
                goto fail;
            }
            goto fail_hfp;
        }
    } else {
        ret = bt_start_a2dp_prepare(c, 0U, NULL, NULL, &request_id);
        if (ret == ACMF_BT_PREPARE_READY) {
            return 0;
        }
        if (ret != ACMF_BT_PREPARE_PENDING) goto fail_hfp;
    }

    for (int waited_ms = 0;
         waited_ms < VINTF_OPEN_TIMEOUT_MS;
         waited_ms += VINTF_OPEN_POLL_MS) {
        uint32_t lifecycle = bt_open_lifecycle(c);

        state = bt_lifecycle_state(lifecycle);
        if (bt_lifecycle_request_id(lifecycle) != request_id ||
            state == BT_OPEN_OPENED || state == BT_OPEN_CLOSED) {
            break;
        }
        (void)lisa_thread_mdelay(VINTF_OPEN_POLL_MS);
    }
    if (bt_open_lifecycle(c) !=
        bt_open_lifecycle_value(request_id, BT_OPEN_OPENED)) {
        bt_open_state_t previous_state = BT_OPEN_CLOSED;
        uint32_t claimed_request_id = 0U;
        bool cancel_owner = bt_claim_open_cancel(
            c, request_id, &previous_state, &claimed_request_id);
        bt_audio_error_t abort_err = BT_AUDIO_OK;

        if (cancel_owner) {
            abort_err = bt_finish_open_cancel(c, previous_state,
                                              claimed_request_id);
        } else if (bt_open_lifecycle(c) ==
                   bt_open_lifecycle_value(request_id, BT_OPEN_OPENED)) {
            goto open_succeeded;
        }
        LISA_LOGE(TAG, "vintf open timeout");
        if (abort_err != BT_AUDIO_OK) {
            LISA_LOGW(TAG, "vintf open abort failed: %d", abort_err);
        }
        ret = -ETIMEDOUT;
        goto fail_hfp;
    }

open_succeeded:
    LISA_LOGI(TAG, "opened (rate=%d, ch=%d, profile=%s)",
              c->bt_sample_rate, c->bt_channels,
              c->profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP");
    return 0;

fail_hfp:
    if (c->hfp_sem) { lisa_semaphore_delete(c->hfp_sem); c->hfp_sem = NULL; }
    if (c->hfp_ring) { lisa_mem_free(c->hfp_ring); c->hfp_ring = NULL; }
fail:
    return ret;
}

static void bt_close_profile(struct bt_ctx *c)
{
    bt_open_state_t previous_state = BT_OPEN_CLOSED;
    uint32_t request_id = 0U;
    bool profile_opened;

    if (bt_claim_open_cancel(c, 0U, &previous_state, &request_id)) {
        (void)bt_finish_open_cancel(c, previous_state, request_id);
    }

    profile_opened = vintf_profile_is_opened();
    if (bt_open_state(c) == BT_OPEN_OPENED || profile_opened) {
        if (c->profile != ACMF_BT_PROFILE_HFP && profile_opened) {
            bt_audio_error_t drain_err = vintf_playback_drain(VINTF_DRAIN_TIMEOUT_MS);
            if (drain_err != BT_AUDIO_OK) {
                LISA_LOGW(TAG, "vintf playback drain failed: %d", drain_err);
            }
        }
        vintf_profile_close();
        __atomic_store_n(&c->open_lifecycle,
                         bt_open_lifecycle_value(0U, BT_OPEN_CLOSED),
                         __ATOMIC_RELEASE);
    }
    __atomic_store_n(&c->bt_channels, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&c->bt_sample_rate, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&c->stream_stopped, false, __ATOMIC_RELAXED);
    c->capture_cb = NULL;
    c->capture_arg = NULL;
    c->fade_in_pending = false;
    c->fade_restore_volume = 0U;
    c->fade_in_ms = 0U;

    if (c->hfp_sem) { lisa_semaphore_delete(c->hfp_sem); c->hfp_sem = NULL; }
    if (c->hfp_ring) {
        lisa_mem_free(c->hfp_ring);
        c->hfp_ring = NULL;
        c->hfp_ring_size = 0;
        c->hfp_head = 0;
        c->hfp_tail = 0;
    }
}

static int bt_sync_profile_target(struct bt_ctx *c, int target_profile)
{
    acmf_card_capture_cb_t capture_cb;
    void *capture_arg;
    int ret;

    if (!c) {
        return -EINVAL;
    }

    if (c->stream_stopped) {
        return -EAGAIN;
    }

    if (bt_open_state(c) != BT_OPEN_CLOSED &&
        bt_open_state(c) != BT_OPEN_OPENED) {
        return -EINPROGRESS;
    }

    if (bt_open_state(c) != BT_OPEN_OPENED) {
        return bt_open_profile(c, target_profile);
    }

    if (c->profile == target_profile) {
        return 0;
    }

    LISA_LOGI(TAG, "profile switch reopen: %s -> %s",
              c->profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP",
              target_profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP");

    capture_cb = c->capture_cb;
    capture_arg = c->capture_arg;
    bt_close_profile(c);
    ret = bt_open_profile(c, target_profile);
    c->capture_cb = capture_cb;
    c->capture_arg = capture_arg;
    return ret;
}

static int bt_sync_profile(struct bt_ctx *c)
{
    return bt_sync_profile_target(c, bt_current_profile());
}

static int bt_open(void *ctx)
{
    return bt_open_profile((struct bt_ctx *)ctx, bt_current_profile());
}

static void bt_close(void *ctx)
{
    bt_close_profile((struct bt_ctx *)ctx);
    LISA_LOGI(TAG, "closed");
}

int acmf_card_bt_stop_stream(void)
{
    bt_close_profile(&s_bt_ctx);
    return 0;
}

int acmf_card_bt_prepare_a2dp_async(uint32_t generation,
                                    acmf_bt_prepare_cb_t callback,
                                    void *user_data)
{
    if (generation == 0U || callback == NULL) {
        return -EINVAL;
    }

    return bt_start_a2dp_prepare(&s_bt_ctx, generation, callback, user_data,
                                 NULL);
}

int acmf_card_bt_cancel_a2dp_prepare(uint32_t generation)
{
    bt_open_state_t previous_state = BT_OPEN_CLOSED;
    uint32_t active_generation;
    uint32_t request_id;

    for (;;) {
        uint32_t lifecycle = bt_open_lifecycle(&s_bt_ctx);
        bt_open_state_t state = bt_lifecycle_state(lifecycle);

        if (state != BT_OPEN_STARTING && state != BT_OPEN_LAUNCHING &&
            state != BT_OPEN_OPENING && state != BT_OPEN_COMPLETING) {
            return 0;
        }
        request_id = bt_lifecycle_request_id(lifecycle);
        active_generation =
            __atomic_load_n(&s_bt_ctx.prepare_generation, __ATOMIC_ACQUIRE);
        if (generation != 0U && active_generation == 0U &&
            (state == BT_OPEN_STARTING || state == BT_OPEN_COMPLETING)) {
            (void)lisa_thread_mdelay(1U);
            continue;
        }
        if (generation != 0U && active_generation != generation) {
            return 0;
        }
        if (bt_claim_open_cancel(&s_bt_ctx, request_id, &previous_state,
                                 &request_id)) {
            break;
        }
    }

    bt_audio_error_t cancel_err = bt_finish_open_cancel(
        &s_bt_ctx, previous_state, request_id);
    if (cancel_err != BT_AUDIO_OK) {
        LISA_LOGW(TAG, "vintf open cancel failed: %d", cancel_err);
        return cancel_err == BT_AUDIO_ERR_TIMEOUT ? -ETIMEDOUT : -EIO;
    }
    return 0;
}

static int bt_write(void *ctx, const int16_t *data, int samples)
{
    struct bt_ctx *c = ctx;
    if (!c || !data || samples <= 0) {
        return -EINVAL;
    }

    /* AUD_OS_STOP_EVT can make the virtual profile IDLE before the ACMF
     * handle is rerouted/closed.  Observe that transition here and latch it
     * so the pcm writer stops submitting the same dead frame every 10 ms. */
    if (bt_open_state(c) == BT_OPEN_OPENED && !vintf_profile_is_opened()) {
        __atomic_store_n(&c->open_lifecycle,
                         bt_open_lifecycle_value(0U, BT_OPEN_CLOSED),
                         __ATOMIC_RELEASE);
        c->stream_stopped = true;
        c->bt_channels = 0;
        c->bt_sample_rate = 0;
        return -EAGAIN;
    }

    int ret = bt_sync_profile(c);
    if (ret != 0) return ret;
    if (bt_open_state(c) != BT_OPEN_OPENED) return -EIO;

    ret = vintf_playback_write(data, (size_t)samples * sizeof(int16_t));
    if (ret < 0) {
        LISA_LOGE(TAG, "vintf_playback_write failed: ret=%d samples=%d profile=%s",
                  ret, samples,
                  c->profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP");
    }
    if (ret >= 0 && c->fade_in_pending) {
        bt_ramp_volume(0U, c->fade_restore_volume, c->fade_in_ms, "in");
        c->fade_in_pending = false;
        c->fade_in_ms = 0U;
    }
    return (ret < 0) ? ret : samples;
}

static int bt_read(void *ctx, int16_t *buf, int samples, int timeout_ms)
{
    struct bt_ctx *c = ctx;
    int ret = bt_sync_profile(c);
    if (ret != 0) return ret;
    if (c->profile != ACMF_BT_PROFILE_HFP || !c->hfp_ring) return -ENOTSUP;

    int avail = ring_avail(c);
    if (avail == 0) {
        lisa_semaphore_take(c->hfp_sem, timeout_ms);
        avail = ring_avail(c);
        if (avail == 0) return 0;
    }

    int to_read = (samples < avail) ? samples : avail;
    int tail = c->hfp_tail;
    for (int i = 0; i < to_read; i++) {
        buf[i] = c->hfp_ring[tail];
        if (++tail >= c->hfp_ring_size) tail = 0;
    }
    c->hfp_tail = tail;
    return to_read;
}

static int bt_get_hw_config(void *ctx, acmf_hw_config_t *cfg)
{
    struct bt_ctx *c = ctx;
    int ret;

    if (!c || !cfg) {
        return -EINVAL;
    }

    ret = bt_sync_profile_target(c, acmf_bt_get_profile_for_reconfigure());
    if (ret != 0) {
        return ret;
    }

    if (c->bt_sample_rate > 0) {
        cfg->sample_rate = c->bt_sample_rate;
        cfg->channels = c->bt_channels;
    } else {
        /* Fallback before vintf negotiation */
        cfg->sample_rate = (c->profile == ACMF_BT_PROFILE_HFP) ? BT_HFP_RATE : BT_A2DP_RATE;
        cfg->channels = (c->profile == ACMF_BT_PROFILE_HFP) ? 1 : 2;
    }
    cfg->bits_per_sample = 16;
    return 0;
}

static int bt_audio_error_to_errno(bt_audio_error_t err)
{
    switch (err) {
    case BT_AUDIO_OK:
        return 0;
    case BT_AUDIO_ERR_INVALID_PARAM:
        return -EINVAL;
    case BT_AUDIO_ERR_NOT_INITIALIZED:
    case BT_AUDIO_ERR_NOT_FOUND:
        return -ENODEV;
    case BT_AUDIO_ERR_NOT_SUPPORTED:
        return -ENOTSUP;
    case BT_AUDIO_ERR_BUSY:
        return -EBUSY;
    case BT_AUDIO_ERR_TIMEOUT:
        return -ETIMEDOUT;
    case BT_AUDIO_ERR_INVALID_STATE:
        return -EAGAIN;
    default:
        return -EIO;
    }
}

static void bt_ramp_volume(uint8_t start_volume, uint8_t end_volume,
                           uint32_t fade_ms, const char *direction)
{
    uint32_t steps;
    uint32_t step_ms;

    if (fade_ms == 0U) {
        return;
    }

    steps = fade_ms < BT_FADE_MAX_STEPS ? fade_ms : BT_FADE_MAX_STEPS;
    if (steps == 0U) {
        steps = 1U;
    }
    step_ms = fade_ms / steps;
    if (step_ms == 0U) {
        step_ms = 1U;
    }

    for (uint32_t step = 1U; step <= steps; ++step) {
        int32_t delta = (int32_t)end_volume - (int32_t)start_volume;
        uint8_t volume = (uint8_t)((int32_t)start_volume +
                (delta * (int32_t)step) / (int32_t)steps);
        bt_audio_error_t err = vintf_set_volume(volume);

        if (err != BT_AUDIO_OK) {
            LISA_LOGW(TAG, "fade-%s volume failed: step=%u ret=%d",
                      direction, (unsigned int)step, err);
        }
        lisa_thread_mdelay(step_ms);
    }
}

static int bt_reset_output(void *ctx, uint32_t fade_ms)
{
    struct bt_ctx *c = ctx;
    uint8_t volume = 0U;
    bool volume_faded = false;
    int ret;

    if (c == NULL) {
        return -EINVAL;
    }
    if (bt_current_profile() == ACMF_BT_PROFILE_HFP) {
        return -ENOTSUP;
    }
    if (bt_open_state(c) != BT_OPEN_OPENED ||
        !vintf_profile_is_opened()) {
        return -EAGAIN;
    }

    if (fade_ms > 0U && vintf_get_volume(&volume) == BT_AUDIO_OK) {
        c->fade_restore_volume = volume;
        c->fade_in_ms = fade_ms;
        c->fade_in_pending = volume > 0U;
        bt_ramp_volume(volume, 0U, fade_ms, "out");
        volume_faded = true;
    }

    ret = bt_audio_error_to_errno(
        vintf_playback_discard(VINTF_DISCARD_TIMEOUT_MS));
    if (ret != 0 && volume_faded) {
        (void)vintf_set_volume(volume);
        c->fade_in_pending = false;
    }
    return ret;
}

static int bt_set_capture_cb(void *ctx, acmf_card_capture_cb_t cb, void *cb_ctx)
{
    struct bt_ctx *c = ctx;
    int ret;
    if (!c) {
        return -EINVAL;
    }

    ret = bt_sync_profile(c);
    if (ret != 0) {
        return ret;
    }

    if (c->profile != ACMF_BT_PROFILE_HFP) {
        return -ENOTSUP;
    }

    c->capture_cb = cb;
    c->capture_arg = cb_ctx;
    return 0;
}

static const acmf_ops_t s_bt_ops = {
    .open = bt_open,
    .close = bt_close,
    .write = bt_write,
    .read = bt_read,
    .get_hw_config = bt_get_hw_config,
    .set_capture_cb = bt_set_capture_cb,
    .reset_output = bt_reset_output,
};

void acmf_card_bt_init(void)
{
    memset(&s_bt_ctx, 0, sizeof(s_bt_ctx));
}

acmf_card_t *acmf_card_bt_register(acmf_cap_t caps)
{
    return acmf_card_register("bluetooth", caps, 20, 20, &s_bt_ops, &s_bt_ctx);
}
