/**
 * Copyright (c) 2026, LISTENAI
 *
 * Audio Card Management Framework (ACMF) -- core implementation.
 *
 * Handle-based API with per-handle resampling.  Cards are opened once
 * (reference counted) and each handle carries its own desired format.
 * When the handle format differs from the card's hardware format,
 * transparent resampling is inserted on read/write/capture paths.
 */

#include "acmf.h"
#include "utils/audio_resample.h"

#include <string.h>
#include <errno.h>

#include <lisa_log.h>
#include <lisa_mem.h>
#include <lisa_mutex.h>
#include <lisa_thread.h>
#include <lisa_time.h>

#define TAG "acmf"

#define ACMF_FRAME_WRITE_RETRY_DELAY_MS   1U
#define ACMF_FRAME_WRITE_RETRY_TIMEOUT_MS 500U

/* ------------------------------------------------------------------ */
/*  Internal card structure                                           */
/* ------------------------------------------------------------------ */

struct acmf_card {
    char name[32];
    acmf_cap_t caps;
    int input_priority;
    int output_priority;
    const acmf_ops_t *ops;
    void *ctx;
    int ref_count;
    int io_ref_count;
    bool close_pending;
    bool pending_free;
    bool in_use;

    /* Linked list of handles attached to this card */
    acmf_handle_t *handles;
};

/* ------------------------------------------------------------------ */
/*  Handle structure                                                  */
/* ------------------------------------------------------------------ */

struct acmf_handle {
    acmf_card_t *card;
    acmf_config_t format;        /* user-requested format */
    acmf_hw_config_t hw_config;  /* card's hardware format */

    /* Resamplers (NULL when rates match) */
    audio_resampler_t *wr_resampler;   /* user rate -> hw rate (write path) */
    audio_resampler_t *wr_resampler_r; /* right channel when stereo is resampled */
    audio_resampler_t *rd_resampler;   /* hw rate -> user rate (read path) */
    audio_resampler_t *rd_resampler_r; /* right channel when stereo is resampled */
    int16_t *resample_buf;
    int resample_buf_samples;

    /* Scratch buffer for mono<->stereo conversion and stereo resampling. */
    int16_t *channel_buf;
    int channel_buf_samples;

    /* Capture */
    acmf_capture_cb_t capture_cb;
    void *capture_user_data;
    audio_resampler_t *capture_resampler;
    audio_resampler_t *capture_resampler_r;
    int16_t *capture_resample_buf;
    int capture_resample_buf_samples;
    int16_t *capture_channel_buf;
    int capture_channel_buf_samples;

    /* Proxy handle for ACMF_DEFAULT */
    bool is_proxy;
    acmf_cap_t required_caps;

    /* I/O lifetime state, protected by the ACMF registry lock. */
    int io_ref_count;
    bool teardown_pending;
    bool close_pending;
    bool proxy_refresh_pending;
    int io_error;
    bool in_use;
    acmf_handle_t *next;   /* card->handles linked list */
};

/* ------------------------------------------------------------------ */
/*  Module-global state                                               */
/* ------------------------------------------------------------------ */

static struct {
    acmf_card_t cards[CONFIG_ACMF_MAX_CARDS];
    acmf_handle_t handles[CONFIG_ACMF_MAX_HANDLES];

    /* Callbacks */
    acmf_caps_changed_cb_t caps_changed_cb;

    /* Loopback */
    volatile bool loopback_active;
    volatile bool loopback_exited;
    acmf_handle_t *loopback_input;
    acmf_handle_t *loopback_outputs[CONFIG_ACMF_MAX_OUTPUTS];
    int loopback_output_count;
    lisa_thread_t *loopback_thread;

    /* Thread safety */
    lisa_mutex_t *mutex;
    lisa_mutex_t *io_mutex;
    bool initialized;
} s_acmf;

/* ------------------------------------------------------------------ */
/*  Forward declarations                                              */
/* ------------------------------------------------------------------ */

static int open_card(acmf_card_t *card);
static void close_card(acmf_card_t *card);
static void complete_card_io_unlocked(acmf_card_t *card);
static acmf_card_t *find_slot(void);
static acmf_handle_t *find_handle_slot(void);
static acmf_card_t *find_card_by_name_unlocked(const char *name);
static acmf_card_t *resolve_default_unlocked(acmf_cap_t required_caps);
static void refresh_default_proxies_unlocked(void);
static int handle_setup_resampler(acmf_handle_t *h);
static void handle_teardown_resampler(acmf_handle_t *h);
static int handle_reset_write_resampler(acmf_handle_t *h);
static bool complete_handle_io_unlocked(acmf_handle_t *h);
static void defer_handle_teardown_unlocked(acmf_handle_t *h);
static int rebuild_card_handles_unlocked(acmf_card_t *card);
static void link_handle(acmf_card_t *card, acmf_handle_t *h);
static void unlink_handle(acmf_card_t *card, acmf_handle_t *h);
static void card_capture_dispatch(const acmf_card_capture_event_t *event, void *ctx);
static int count_capture_handles_on_card(acmf_card_t *card);

/* ------------------------------------------------------------------ */
/*  Mutex helpers                                                     */
/* ------------------------------------------------------------------ */

#define ACMF_LOCK()   lisa_mutex_lock(s_acmf.mutex, -1)
#define ACMF_UNLOCK() lisa_mutex_unlock(s_acmf.mutex)

/* ------------------------------------------------------------------ */
/*  Channel conversion (mono <-> stereo, 16-bit interleaved)          */
/* ------------------------------------------------------------------ */

/* Upmix mono samples to interleaved stereo (each sample duplicated to L/R).
 * src_samples is the count of mono int16 samples; dst receives 2*src_samples
 * int16 samples. src and dst must not alias. */
static int upmix_mono_to_stereo(const int16_t *src, int src_samples,
                                int16_t *dst, int dst_cap)
{
    if (dst_cap < src_samples * 2) {
        return -ENOMEM;
    }
    for (int i = src_samples - 1; i >= 0; --i) {
        int16_t s = src[i];
        dst[i * 2] = s;
        dst[i * 2 + 1] = s;
    }
    return src_samples * 2;
}

/* Downmix interleaved stereo to mono via L/R average.
 * src_samples is the total count of int16 (must be even); dst receives
 * src_samples/2 mono int16 samples. */
static int downmix_stereo_to_mono(const int16_t *src, int src_samples,
                                  int16_t *dst, int dst_cap)
{
    int frames = src_samples / 2;
    if (dst_cap < frames) {
        return -ENOMEM;
    }
    for (int i = 0; i < frames; ++i) {
        int32_t l = src[i * 2];
        int32_t r = src[i * 2 + 1];
        dst[i] = (int16_t)((l + r) / 2);
    }
    return frames;
}

static int resample_stereo_interleaved(audio_resampler_t *left_rs,
                                       audio_resampler_t *right_rs,
                                       const int16_t *src,
                                       int src_samples,
                                       int16_t *dst,
                                       int dst_cap,
                                       int16_t *scratch,
                                       int scratch_cap)
{
    int frames = src_samples / 2;
    int out_cap_frames;
    int needed_scratch;
    int16_t *left_in;
    int16_t *right_in;
    int16_t *left_out;
    int16_t *right_out;
    int left_samples;
    int right_samples;
    int out_frames;

    if (!left_rs || !right_rs || !src || !dst || frames <= 0 ||
        (src_samples & 1) != 0) {
        return -EINVAL;
    }

    out_cap_frames = audio_resample_get_out_samples(left_rs, frames);
    if (out_cap_frames <= 0) {
        out_cap_frames = frames;
    }
    if (dst_cap < out_cap_frames * 2) {
        return -ENOMEM;
    }

    needed_scratch = (frames * 2) + (out_cap_frames * 2);
    if (!scratch || scratch_cap < needed_scratch) {
        return -ENOMEM;
    }

    left_in = scratch;
    right_in = left_in + frames;
    left_out = right_in + frames;
    right_out = left_out + out_cap_frames;

    for (int i = 0; i < frames; i++) {
        left_in[i] = src[i * 2];
        right_in[i] = src[i * 2 + 1];
    }

    left_samples = audio_resample_process(left_rs, left_in, frames,
                                          left_out, out_cap_frames);
    right_samples = audio_resample_process(right_rs, right_in, frames,
                                           right_out, out_cap_frames);
    if (left_samples < 0 || right_samples < 0) {
        return (left_samples < right_samples) ? left_samples : right_samples;
    }
    if (left_samples == 0 || right_samples == 0) {
        return 0;
    }

    out_frames = left_samples < right_samples ? left_samples : right_samples;
    for (int i = 0; i < out_frames; i++) {
        dst[i * 2] = left_out[i];
        dst[i * 2 + 1] = right_out[i];
    }

    return out_frames * 2;
}

/* ------------------------------------------------------------------ */
/*  Initialisation                                                    */
/* ------------------------------------------------------------------ */

int acmf_init(void)
{
    static bool s_init_done = false;
    if (s_init_done) {
        LISA_LOGW(TAG, "already initialized");
        return 0;
    }

    memset(&s_acmf, 0, sizeof(s_acmf));

    s_acmf.mutex = lisa_mutex_create();
    if (!s_acmf.mutex) {
        LISA_LOGE(TAG, "mutex create failed");
        return -ENOMEM;
    }

    s_acmf.io_mutex = lisa_mutex_create();
    if (!s_acmf.io_mutex) {
        lisa_mutex_delete(s_acmf.mutex);
        s_acmf.mutex = NULL;
        LISA_LOGE(TAG, "io mutex create failed");
        return -ENOMEM;
    }

    s_acmf.initialized = true;
    s_init_done = true;

    LISA_LOGI(TAG, "init ok");
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Card registration                                                 */
/* ------------------------------------------------------------------ */

acmf_card_t *acmf_card_register(const char *name, acmf_cap_t caps,
                              int input_priority, int output_priority,
                              const acmf_ops_t *ops, void *ctx)
{
    if (!s_acmf.initialized || !name || !ops) {
        return NULL;
    }

    ACMF_LOCK();

    /* Duplicate name check */
    if (find_card_by_name_unlocked(name)) {
        LISA_LOGW(TAG, "card '%s' already registered", name);
        ACMF_UNLOCK();
        return NULL;
    }

    acmf_card_t *card = find_slot();
    if (!card) {
        LISA_LOGE(TAG, "no free slot for '%s'", name);
        ACMF_UNLOCK();
        return NULL;
    }

    strncpy(card->name, name, sizeof(card->name) - 1);
    card->name[sizeof(card->name) - 1] = '\0';
    card->caps = caps;
    card->input_priority = input_priority;
    card->output_priority = output_priority;
    card->ops = ops;
    card->ctx = ctx;
    card->ref_count = 0;
    card->in_use = true;
    card->handles = NULL;

    LISA_LOGI(TAG, "registered '%s' caps=0x%x in_pri=%d out_pri=%d",
              name, caps, input_priority, output_priority);

    /* Re-evaluate default proxies after a new card becomes available. */
    refresh_default_proxies_unlocked();

    ACMF_UNLOCK();
    return card;
}

int acmf_card_unregister(acmf_card_t *card)
{
    if (!s_acmf.initialized || !card) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!card->in_use) {
        ACMF_UNLOCK();
        return -ENODEV;
    }

    LISA_LOGI(TAG, "unregister '%s'", card->name);

    /* Force close if still open (ignore ref_count on unregister).  A write
     * already in flight keeps the card storage alive until it exits. */
    if (card->ref_count > 0) {
        card->ref_count = 1;
        close_card(card);
    }

    /* Detach all handles from this card */
    acmf_handle_t *h = card->handles;
    while (h) {
        acmf_handle_t *next = h->next;
        h->card = NULL;
        h->next = NULL;
        defer_handle_teardown_unlocked(h);
        h = next;
    }
    card->handles = NULL;

    card->in_use = false;
    card->pending_free = (card->io_ref_count > 0);
    if (!card->pending_free) {
        if (card->ops && card->ops->deinit) {
            card->ops->deinit(card->ctx);
        }
        memset(card, 0, sizeof(*card));
    }

    /* Re-evaluate default proxies that may have targeted this card */
    refresh_default_proxies_unlocked();

    ACMF_UNLOCK();
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Runtime capability update                                         */
/* ------------------------------------------------------------------ */

static int acmf_card_update_caps_internal(acmf_card_t *card,
                                          acmf_cap_t new_caps,
                                          acmf_card_caps_prepare_cb_t prepare,
                                          acmf_card_caps_commit_cb_t commit,
                                          acmf_card_caps_abort_cb_t abort,
                                          void *ctx)
{
    if (!s_acmf.initialized || !card) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!card->in_use) {
        ACMF_UNLOCK();
        return -ENODEV;
    }

    /* A detached closing handle may still be using this card. */
    if (card->io_ref_count > 0) {
        ACMF_UNLOCK();
        return -EBUSY;
    }

    for (acmf_handle_t *h = card->handles; h; h = h->next) {
        if (h->io_ref_count > 0) {
            ACMF_UNLOCK();
            return -EBUSY;
        }
    }

    if (prepare != NULL) {
        int ret = prepare(ctx);

        if (ret != 0) {
            ACMF_UNLOCK();
            return ret;
        }
    }

    acmf_cap_t old_caps = card->caps;
    card->caps = new_caps;
    LISA_LOGI(TAG, "'%s' caps 0x%x -> 0x%x", card->name, old_caps, new_caps);

    /* Refresh hw_config and rebuild resamplers for all handles on this card */
    for (acmf_handle_t *h = card->handles; h; h = h->next) {
        int ret;

        handle_teardown_resampler(h);
        ret = handle_setup_resampler(h);
        if (ret != 0) {
            int restore_ret;

            card->caps = old_caps;
            if (abort != NULL) {
                abort(ctx);
            }
            restore_ret = rebuild_card_handles_unlocked(card);
            LISA_LOGE(TAG, "target rebuild failed for '%s': %d (rollback=%d)",
                      card->name, ret, restore_ret);
            if (restore_ret != 0) {
                LISA_LOGE(TAG, "rollback rebuild failed for '%s': %d",
                          card->name, restore_ret);
            }
            ACMF_UNLOCK();
            return ret;
        }
        h->io_error = 0;
    }

    if (commit != NULL) {
        commit(ctx);
    }

    /* Auto-switch any default proxies whose best target may have changed */
    refresh_default_proxies_unlocked();

    acmf_caps_changed_cb_t cb = s_acmf.caps_changed_cb;
    ACMF_UNLOCK();

    /* Invoke callback outside lock to avoid deadlock */
    if (cb) {
        cb(card, old_caps, new_caps);
    }

    return 0;
}

int acmf_card_update_caps(acmf_card_t *card, acmf_cap_t new_caps)
{
    return acmf_card_update_caps_internal(card, new_caps, NULL, NULL, NULL,
                                          NULL);
}

int acmf_card_update_caps_transaction(
    acmf_card_t *card, acmf_cap_t new_caps,
    acmf_card_caps_prepare_cb_t prepare,
    acmf_card_caps_commit_cb_t commit,
    acmf_card_caps_abort_cb_t abort,
    void *ctx)
{
    return acmf_card_update_caps_internal(card, new_caps, prepare, commit,
                                          abort, ctx);
}

/* ------------------------------------------------------------------ */
/*  Card query                                                        */
/* ------------------------------------------------------------------ */

acmf_card_t *acmf_card_find(const char *name)
{
    if (!s_acmf.initialized || !name) {
        return NULL;
    }

    ACMF_LOCK();
    acmf_card_t *card = find_card_by_name_unlocked(name);
    ACMF_UNLOCK();
    return card;
}

acmf_cap_t acmf_card_get_caps(acmf_card_t *card)
{
    if (!card) {
        return 0;
    }
    return card->caps;
}

const char *acmf_card_get_name(acmf_card_t *card)
{
    if (!card) {
        return NULL;
    }
    return card->name;
}

int acmf_card_list(acmf_card_t **cards, int max_count)
{
    if (!s_acmf.initialized || !cards || max_count <= 0) {
        return -EINVAL;
    }

    ACMF_LOCK();

    int count = 0;
    for (int i = 0; i < CONFIG_ACMF_MAX_CARDS && count < max_count; i++) {
        if (s_acmf.cards[i].in_use) {
            cards[count++] = &s_acmf.cards[i];
        }
    }

    ACMF_UNLOCK();
    return count;
}

/* ------------------------------------------------------------------ */
/*  Runtime priority adjustment                                       */
/* ------------------------------------------------------------------ */

int acmf_card_set_priority(const char *names[], int count, bool is_input)
{
    if (!s_acmf.initialized || !names || count <= 0) {
        return -EINVAL;
    }

    ACMF_LOCK();

    for (int i = 0; i < count; i++) {
        if (!names[i]) {
            continue;
        }
        acmf_card_t *card = find_card_by_name_unlocked(names[i]);
        if (!card) {
            LISA_LOGW(TAG, "set priority: card '%s' not found", names[i]);
            continue;
        }
        /* Priority = count - index, first in array gets highest priority */
        int pri = count - i;
        if (is_input) {
            LISA_LOGI(TAG, "'%s' input_priority %d -> %d",
                      card->name, card->input_priority, pri);
            card->input_priority = pri;
        } else {
            LISA_LOGI(TAG, "'%s' output_priority %d -> %d",
                      card->name, card->output_priority, pri);
            card->output_priority = pri;
        }
    }

    /* Re-evaluate default proxies after priority change */
    refresh_default_proxies_unlocked();

    ACMF_UNLOCK();
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Handle open / close                                               */
/* ------------------------------------------------------------------ */

acmf_handle_t *acmf_handle_open(const char *name, acmf_cap_t caps,
                                const acmf_config_t *fmt)
{
    if (!s_acmf.initialized || !name || !fmt) {
        return NULL;
    }

    ACMF_LOCK();

    acmf_card_t *card = NULL;
    bool is_proxy = false;

    if (strcmp(name, ACMF_DEFAULT) == 0) {
        card = resolve_default_unlocked(caps);
        if (!card) {
            LISA_LOGW(TAG, "no card available for default (caps=0x%x)", caps);
            ACMF_UNLOCK();
            return NULL;
        }
        is_proxy = true;
    } else {
        card = find_card_by_name_unlocked(name);
        if (!card) {
            LISA_LOGW(TAG, "card '%s' not found", name);
            ACMF_UNLOCK();
            return NULL;
        }
        if (caps && (card->caps & caps) != caps) {
            LISA_LOGW(TAG, "card '%s' caps=0x%x lacks required 0x%x",
                      card->name, card->caps, caps);
            ACMF_UNLOCK();
            return NULL;
        }
    }

    /* Open card (ref-counted) */
    int ret = open_card(card);
    if (ret != 0) {
        ACMF_UNLOCK();
        return NULL;
    }

    /* Allocate handle */
    acmf_handle_t *h = find_handle_slot();
    if (!h) {
        LISA_LOGE(TAG, "no free handle slot");
        close_card(card);
        ACMF_UNLOCK();
        return NULL;
    }

    memset(h, 0, sizeof(*h));
    h->card = card;
    h->format = *fmt;
    h->is_proxy = is_proxy;
    h->required_caps = caps;
    h->in_use = true;

    /* Setup resampler (queries hw_config from driver) */
    ret = handle_setup_resampler(h);
    if (ret != 0) {
        LISA_LOGE(TAG, "resampler setup failed for '%s': %d",
                  card->name, ret);
        handle_teardown_resampler(h);
        memset(h, 0, sizeof(*h));
        close_card(card);
        ACMF_UNLOCK();
        return NULL;
    }

    /* Link handle to card */
    link_handle(card, h);

    LISA_LOGI(TAG, "handle opened on '%s' fmt=%uHz/%uch/%ubit%s",
              card->name, h->format.sample_rate, h->format.channels,
              h->format.bits_per_sample,
              is_proxy ? " (proxy)" : "");

    ACMF_UNLOCK();
    return h;
}

int acmf_handle_close(acmf_handle_t *handle)
{
    if (!s_acmf.initialized || !handle) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!handle->in_use) {
        ACMF_UNLOCK();
        return -ENODEV;
    }

    acmf_card_t *card = handle->card;

    /* Unregister capture callback if active */
    if (handle->capture_cb && card && card->ops && card->ops->set_capture_cb) {
        if (count_capture_handles_on_card(card) <= 1) {
            card->ops->set_capture_cb(card->ctx, NULL, NULL);
        }
    }

    if (card) {
        unlink_handle(card, handle);
        const char *card_name = card->name;
        close_card(card);
        LISA_LOGI(TAG, "handle closed on '%s'", card_name);
    }

    handle->in_use = false;
    handle->close_pending = true;
    defer_handle_teardown_unlocked(handle);

    ACMF_UNLOCK();
    return 0;
}

const char *acmf_handle_get_card_name(acmf_handle_t *handle)
{
    if (!s_acmf.initialized || !handle) {
        return NULL;
    }

    ACMF_LOCK();

    if (!handle->in_use || !handle->card || !handle->card->in_use) {
        ACMF_UNLOCK();
        return NULL;
    }
    const char *name = handle->card->name;
    ACMF_UNLOCK();
    return name;
}

int acmf_handle_get_hw_config(acmf_handle_t *handle, acmf_hw_config_t *cfg)
{
    if (!s_acmf.initialized || !handle || !cfg) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!handle->in_use || !handle->card || !handle->card->in_use) {
        ACMF_UNLOCK();
        return -ENODEV;
    }
    if (handle->io_error != 0) {
        int error = handle->io_error;
        ACMF_UNLOCK();
        return error;
    }

    *cfg = handle->hw_config;
    ACMF_UNLOCK();
    return 0;
}

int acmf_handle_set_hw_config(acmf_handle_t *handle, const acmf_hw_config_t *cfg)
{
    if (!s_acmf.initialized || !handle || !cfg) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!handle->in_use || !handle->card || !handle->card->in_use) {
        ACMF_UNLOCK();
        return -ENODEV;
    }
    if (handle->io_error != 0) {
        int error = handle->io_error;
        ACMF_UNLOCK();
        return error;
    }

    acmf_card_t *card = handle->card;
    if (!card->ops || !card->ops->set_hw_config) {
        ACMF_UNLOCK();
        return -ENOTSUP;
    }
    if (handle->io_ref_count > 0 || card->io_ref_count > 0) {
        ACMF_UNLOCK();
        return -EBUSY;
    }

    int ret = card->ops->set_hw_config(card->ctx, cfg);
    if (ret != 0) {
        ACMF_UNLOCK();
        return ret;
    }

    /* Rebuild resampler chain to reflect new hw rate */
    handle_teardown_resampler(handle);
    ret = handle_setup_resampler(handle);
    if (ret != 0) {
        LISA_LOGW(TAG, "resampler rebuild after set_hw_config failed: %d", ret);
    }

    ACMF_UNLOCK();
    return 0;
}

int acmf_handle_reset_output(acmf_handle_t *handle, uint32_t fade_ms)
{
    bool refresh_proxy;

    if (!s_acmf.initialized || !handle) {
        return -EINVAL;
    }

    ACMF_LOCK();
    if (!handle->in_use || !handle->card || !handle->card->in_use) {
        ACMF_UNLOCK();
        return -ENODEV;
    }
    if (handle->io_error != 0) {
        int error = handle->io_error;
        ACMF_UNLOCK();
        return error;
    }

    acmf_card_t *card = handle->card;
    if (!card->ops || !card->ops->reset_output) {
        ACMF_UNLOCK();
        return -ENOTSUP;
    }
    if (handle->io_ref_count > 0 || card->io_ref_count > 0) {
        ACMF_UNLOCK();
        return -EBUSY;
    }

    int (*reset_fn)(void *, uint32_t) = card->ops->reset_output;
    void *ctx = card->ctx;
    handle->io_ref_count++;
    card->io_ref_count++;
    ACMF_UNLOCK();

    lisa_mutex_lock(s_acmf.io_mutex, -1);
    int ret = reset_fn(ctx, fade_ms);
    lisa_mutex_unlock(s_acmf.io_mutex);

    ACMF_LOCK();
    if (ret == 0 && handle->in_use && handle->card == card && card->in_use) {
        ret = handle_reset_write_resampler(handle);
        if (ret != 0) {
            LISA_LOGW(TAG, "write resampler rebuild after output reset failed: %d", ret);
        }
    }
    card->io_ref_count--;
    complete_card_io_unlocked(card);
    handle->io_ref_count--;
    refresh_proxy = complete_handle_io_unlocked(handle);
    if (refresh_proxy) {
        refresh_default_proxies_unlocked();
    }
    ACMF_UNLOCK();
    return ret;
}

/* ------------------------------------------------------------------ */
/*  Handle I/O                                                        */
/* ------------------------------------------------------------------ */

static int acmf_handle_write_internal(acmf_handle_t *handle,
                                       const int16_t *data, int samples,
                                       bool complete_frame,
                                       uint32_t timeout_ms)
{
    int ret;
    bool refresh_proxy = false;

    if (!s_acmf.initialized || !handle || !data || samples <= 0) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!handle->in_use || !handle->card) {
        ACMF_UNLOCK();
        return -ENODEV;
    }
    if (handle->io_error != 0) {
        int error = handle->io_error;
        ACMF_UNLOCK();
        return error;
    }

    acmf_card_t *card = handle->card;
    if (!card->in_use || !card->ops || !card->ops->write) {
        ACMF_UNLOCK();
        return -ENODEV;
    }
    if (handle->io_ref_count > 0) {
        ACMF_UNLOCK();
        return -EBUSY;
    }

    /* Keep handle-owned conversion storage alive after dropping the registry
     * lock for card I/O. close/unregister/proxy refresh defer teardown while
     * this reference is held. */
    handle->io_ref_count++;

    /* Keep the ACMF lock through conversion.  The card I/O reference below
     * keeps the driver context alive while the blocking write runs unlocked. */
    int (*write_fn)(void *, const int16_t *, int) = card->ops->write;
    void *ctx = card->ctx;
    audio_resampler_t *rs = handle->wr_resampler;
    audio_resampler_t *rs_r = handle->wr_resampler_r;
    int16_t *rs_buf = handle->resample_buf;
    int rs_buf_cap = handle->resample_buf_samples;
    int16_t *ch_buf = handle->channel_buf;
    int ch_buf_cap = handle->channel_buf_samples;
    int user_ch = handle->format.channels;
    int hw_ch = handle->hw_config.channels;
    /* Pipeline: stereo->mono downmix (if needed) -> resample -> mono->stereo upmix
     * (if needed) -> card. Resampler operates on mono samples only. */
    const int16_t *src = data;
    int src_samples = samples;
    int16_t *temp_alloc1 = NULL;
    int16_t *temp_alloc2 = NULL;

    /* Phase A: stereo input downmix to mono before resample */
    if (user_ch == 2 && hw_ch == 1) {
        int frames = src_samples / 2;
        int16_t *dst = ch_buf;
        int dst_cap = ch_buf_cap;
        if (dst == NULL || frames > dst_cap) {
            dst = (int16_t *)lisa_mem_alloc((size_t)frames * sizeof(int16_t));
            if (!dst) {
                LISA_LOGE(TAG, "downmix buf alloc failed (%d samples)", frames);
                ret = -ENOMEM;
                goto write_done;
            }
            dst_cap = frames;
            temp_alloc1 = dst;
        }
        int n = downmix_stereo_to_mono(src, src_samples, dst, dst_cap);
        if (n < 0) {
            LISA_LOGE(TAG, "downmix failed: %d", n);
            ret = n;
            goto write_done;
        }
        src = dst;
        src_samples = n;
    }

    /* Phase B: rate convert */
    if (rs) {
        int resample_input_samples = (user_ch == 2 && hw_ch == 2 && rs_r) ?
                                     (src_samples / 2) : src_samples;
        int needed_out_samples = audio_resample_get_out_samples(rs, resample_input_samples);
        int16_t *dst = rs_buf;
        int dst_cap = rs_buf_cap;
        int out_samples;

        if (needed_out_samples <= 0) {
            needed_out_samples = resample_input_samples;
        }
        if (user_ch == 2 && hw_ch == 2 && rs_r) {
            needed_out_samples *= 2;
        }

        if (dst == NULL || needed_out_samples > dst_cap) {
            dst = (int16_t *)lisa_mem_alloc((size_t)needed_out_samples * sizeof(int16_t));
            if (!dst) {
                LISA_LOGE(TAG, "write temp resample buf alloc failed (%d samples)",
                          needed_out_samples);
                ret = -ENOMEM;
                goto write_done;
            }
            dst_cap = needed_out_samples;
            temp_alloc2 = dst;
        }

        if (user_ch == 2 && hw_ch == 2 && rs_r) {
            int frames = src_samples / 2;
            int out_cap_frames = needed_out_samples / 2;
            int needed_scratch = (frames * 2) + (out_cap_frames * 2);
            int16_t *scratch = ch_buf;
            int scratch_cap = ch_buf_cap;

            if (scratch == NULL || needed_scratch > scratch_cap) {
                scratch = (int16_t *)lisa_mem_alloc((size_t)needed_scratch * sizeof(int16_t));
                if (!scratch) {
                    LISA_LOGE(TAG, "write stereo scratch buf alloc failed (%d samples)",
                              needed_scratch);
                    ret = -ENOMEM;
                    goto write_done;
                }
                scratch_cap = needed_scratch;
                temp_alloc1 = scratch;
            }

            out_samples = resample_stereo_interleaved(rs, rs_r, src, src_samples,
                                                      dst, dst_cap,
                                                      scratch, scratch_cap);
        } else {
            out_samples = audio_resample_process(rs, src, src_samples, dst, dst_cap);
        }
        if (out_samples < 0) {
            LISA_LOGE(TAG, "write resample failed: %d", out_samples);
            ret = out_samples;
            goto write_done;
        }
        if (out_samples == 0) {
            /* Resampler has buffered the chunk but does not emit yet. */
            ret = 0;
            goto write_done;
        }
        src = dst;
        src_samples = out_samples;
    }

    /* Phase C: mono input upmix to stereo for hw */
    if (user_ch == 1 && hw_ch == 2) {
        int needed = src_samples * 2;
        int16_t *dst = ch_buf;
        int dst_cap = ch_buf_cap;
        /* ch_buf may already hold downmix output, but Phase A is exclusive
         * with Phase C so it's free here. */
        if (dst == NULL || needed > dst_cap) {
            dst = (int16_t *)lisa_mem_alloc((size_t)needed * sizeof(int16_t));
            if (!dst) {
                LISA_LOGE(TAG, "upmix buf alloc failed (%d samples)", needed);
                ret = -ENOMEM;
                goto write_done;
            }
            dst_cap = needed;
            /* track for free; reuse temp_alloc1 slot since Phase A didn't run */
            temp_alloc1 = dst;
        }
        int n = upmix_mono_to_stereo(src, src_samples, dst, dst_cap);
        if (n < 0) {
            LISA_LOGE(TAG, "upmix failed: %d", n);
            ret = n;
            goto write_done;
        }
        src = dst;
        src_samples = n;
    }

    /* Keep card lifetime protected, but do not hold the registry lock while
     * the driver may block waiting for a playback DMA buffer. */
    card->io_ref_count++;
    ACMF_UNLOCK();

    lisa_mutex_lock(s_acmf.io_mutex, -1);
    if (!complete_frame) {
        ret = write_fn(ctx, src, src_samples);
    } else {
        int written = 0;
        bool retry_started = false;
        uint64_t retry_start_ms = 0U;
        while (written < src_samples) {
            int n = write_fn(ctx, src + written, src_samples - written);
            if (n < 0) {
                ret = n;
                break;
            }
            if (n > src_samples - written) {
                ret = -EIO;
                break;
            }
            if (n == 0) {
                uint64_t now_ms;

                if (timeout_ms == 0U) {
                    ret = -EAGAIN;
                    break;
                }

                now_ms = lisa_os_get_tick_ms();
                if (!retry_started) {
                    retry_start_ms = now_ms;
                    retry_started = true;
                } else if (now_ms < retry_start_ms ||
                           now_ms - retry_start_ms >= timeout_ms) {
                    ret = -EAGAIN;
                    break;
                }

                if (lisa_thread_mdelay(1U) != LISA_OK) {
                    ret = -EAGAIN;
                    break;
                }
                continue;
            }
            written += n;
            ret = written;
        }
    }
    lisa_mutex_unlock(s_acmf.io_mutex);

    ACMF_LOCK();
    card->io_ref_count--;
    complete_card_io_unlocked(card);

write_done:
    if (temp_alloc1) lisa_mem_free(temp_alloc1);
    if (temp_alloc2) lisa_mem_free(temp_alloc2);
    handle->io_ref_count--;
    refresh_proxy = complete_handle_io_unlocked(handle);
    if (refresh_proxy) {
        refresh_default_proxies_unlocked();
    }
    ACMF_UNLOCK();
    return ret;
}

int acmf_handle_write_frame(acmf_handle_t *handle, const int16_t *data,
                            int samples)
{
    return acmf_handle_write_frame_timeout(handle, data, samples,
                                           ACMF_FRAME_WRITE_RETRY_TIMEOUT_MS);
}

int acmf_handle_write_frame_timeout(acmf_handle_t *handle,
                                    const int16_t *data, int samples,
                                    uint32_t timeout_ms)
{
    int ret = acmf_handle_write_internal(handle, data, samples, true,
                                         timeout_ms);
    return ret < 0 ? ret : 0;
}

int acmf_handle_write(acmf_handle_t *handle, const int16_t *data, int samples)
{
    return acmf_handle_write_internal(handle, data, samples, false, 0U);
}

int acmf_handle_read(acmf_handle_t *handle, int16_t *buf, int samples,
                     int timeout_ms)
{
    int ret;

    if (!s_acmf.initialized || !handle || !buf || samples <= 0) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!handle->in_use || !handle->card) {
        ACMF_UNLOCK();
        return -ENODEV;
    }
    if (handle->io_error != 0) {
        int error = handle->io_error;
        ACMF_UNLOCK();
        return error;
    }

    acmf_card_t *card = handle->card;
    if (!card->in_use || !card->ops || !card->ops->read) {
        ACMF_UNLOCK();
        return -ENODEV;
    }

    /* Keep the ACMF lock through driver read and resampling.  Proxy migration
     * can otherwise close the card or free rd_resampler/resample_buf. */
    int (*read_fn)(void *, int16_t *, int, int) = card->ops->read;
    void *ctx = card->ctx;
    audio_resampler_t *rs = handle->rd_resampler;
    audio_resampler_t *rs_r = handle->rd_resampler_r;
    int16_t *rs_buf = handle->resample_buf;
    int rs_buf_cap = handle->resample_buf_samples;
    int16_t *ch_buf = handle->channel_buf;
    int ch_buf_cap = handle->channel_buf_samples;
    int user_ch = handle->format.channels;
    int hw_ch = handle->hw_config.channels;
    if (user_ch <= 0 || hw_ch <= 0 || handle->format.sample_rate == 0 ||
        handle->hw_config.sample_rate == 0) {
        ACMF_UNLOCK();
        return -EINVAL;
    }

    int user_frames = samples / user_ch;
    bool rate_match = handle->format.sample_rate == handle->hw_config.sample_rate;
    if (user_frames <= 0) {
        ACMF_UNLOCK();
        return -EINVAL;
    }

    if (rate_match && user_ch == hw_ch) {
        ret = read_fn(ctx, buf, samples, timeout_ms);
        ACMF_UNLOCK();
        return ret;
    }

    int16_t *raw_buf = rs ? rs_buf : ch_buf;
    int raw_buf_cap = rs ? rs_buf_cap : ch_buf_cap;
    int raw_frame_cap = raw_buf_cap / hw_ch;
    if (!raw_buf || raw_frame_cap <= 0) {
        ACMF_UNLOCK();
        return -ENOMEM;
    }

    int total = 0;
    int zero_output_frames = 0;
    while (total < samples) {
        int remaining_samples = samples - total;
        int remaining_frames = remaining_samples / user_ch;
        int raw_frames;

        if (remaining_frames <= 0) {
            break;
        }
        if (rate_match) {
            raw_frames = remaining_frames;
        } else {
            uint64_t requested_raw_frames =
                ((uint64_t)remaining_frames *
                 handle->hw_config.sample_rate) /
                handle->format.sample_rate;
            /* A sub-frame remainder cannot be returned without buffering
             * converted output beyond this call. */
            if (requested_raw_frames == 0) {
                break;
            }
            raw_frames = requested_raw_frames > (uint64_t)raw_frame_cap
                             ? raw_frame_cap
                             : (int)requested_raw_frames;
        }
        if (raw_frames > raw_frame_cap) {
            raw_frames = raw_frame_cap;
        }

        int raw_samples = raw_frames * hw_ch;
        int n = read_fn(ctx, raw_buf, raw_samples, timeout_ms);
        if (n <= 0) {
            ret = total > 0 ? total : n;
            ACMF_UNLOCK();
            return ret;
        }
        if (n > raw_samples) {
            ret = total > 0 ? total : -EIO;
            ACMF_UNLOCK();
            return ret;
        }

        bool partial = n < raw_samples;
        int aligned_samples = n - (n % hw_ch);
        if (aligned_samples <= 0) {
            ret = total > 0 ? total : -EIO;
            ACMF_UNLOCK();
            return ret;
        }

        const int16_t *src = raw_buf;
        int src_samples = aligned_samples;
        int16_t *out_buf = buf + total;

        if (hw_ch == 2 && user_ch == 1) {
            int16_t *downmix_buf = rs ? ch_buf : out_buf;
            int downmix_cap = rs ? ch_buf_cap : remaining_samples;
            int converted = downmix_stereo_to_mono(
                src, src_samples, downmix_buf, downmix_cap);
            if (converted < 0) {
                ret = total > 0 ? total : converted;
                ACMF_UNLOCK();
                return ret;
            }
            src = downmix_buf;
            src_samples = converted;
        }

        int converted;
        if (rs) {
            if (hw_ch == 2 && user_ch == 2) {
                converted = resample_stereo_interleaved(
                    rs, rs_r, src, src_samples, out_buf, remaining_samples,
                    ch_buf, ch_buf_cap);
            } else if (hw_ch == 1 && user_ch == 2) {
                int mono_cap = remaining_frames;
                converted = audio_resample_process(
                    rs, src, src_samples, ch_buf, mono_cap);
                if (converted > 0) {
                    converted = upmix_mono_to_stereo(
                        ch_buf, converted, out_buf, remaining_samples);
                }
            } else {
                converted = audio_resample_process(
                    rs, src, src_samples, out_buf, remaining_samples);
            }
        } else if (hw_ch == 1 && user_ch == 2) {
            converted = upmix_mono_to_stereo(
                src, src_samples, out_buf, remaining_samples);
        } else {
            converted = src_samples;
        }

        if (converted < 0) {
            ret = total > 0 ? total : converted;
            ACMF_UNLOCK();
            return ret;
        }
        total += converted;

        if (partial || aligned_samples != n) {
            break;
        }
        if (converted == 0) {
            zero_output_frames += aligned_samples / hw_ch;
            int zero_limit = (int)(
                ((uint64_t)handle->hw_config.sample_rate +
                 handle->format.sample_rate - 1U) /
                handle->format.sample_rate) + 1;
            if (zero_output_frames > zero_limit) {
                ret = total > 0 ? total : -EIO;
                ACMF_UNLOCK();
                return ret;
            }
        } else {
            zero_output_frames = 0;
        }
    }

    ret = total;

    ACMF_UNLOCK();
    return ret;
}

#ifdef ACMF_HOST_TEST
int acmf_test_card_open_direct(acmf_card_t *card)
{
    if (!card || !card->ops || !card->ops->open) {
        return -EINVAL;
    }
    return card->ops->open(card->ctx);
}

void acmf_test_card_close_direct(acmf_card_t *card)
{
    if (card && card->ops && card->ops->close) {
        card->ops->close(card->ctx);
    }
}

int acmf_test_card_set_capture_direct(acmf_card_t *card,
                                      acmf_card_capture_cb_t cb, void *ctx)
{
    if (!card || !card->ops || !card->ops->set_capture_cb) {
        return -EINVAL;
    }
    return card->ops->set_capture_cb(card->ctx, cb, ctx);
}

void acmf_test_card_dispatch_capture_direct(acmf_card_t *card,
                                            const int16_t *data, int samples)
{
    acmf_card_capture_event_t event = {
        .mic_data = data,
        .mic_samples = samples,
    };

    if (card != NULL && data != NULL && samples > 0) {
        card_capture_dispatch(&event, card);
    }
}
#endif

/* ------------------------------------------------------------------ */
/*  Handle capture                                                    */
/* ------------------------------------------------------------------ */

int acmf_handle_capture_register(acmf_handle_t *handle, acmf_capture_cb_t cb,
                                 void *user_data)
{
    if (!s_acmf.initialized || !handle || !cb) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!handle->in_use || !handle->card) {
        ACMF_UNLOCK();
        return -ENODEV;
    }
    if (handle->io_error != 0) {
        int error = handle->io_error;
        ACMF_UNLOCK();
        return error;
    }

    acmf_card_t *card = handle->card;
    if (!card->in_use || !card->ops) {
        ACMF_UNLOCK();
        return -ENODEV;
    }

    handle->capture_cb = cb;
    handle->capture_user_data = user_data;

    /* Register driver callback on first capture handle for this card */
    if (card->ops->set_capture_cb && count_capture_handles_on_card(card) == 1) {
        int ret = card->ops->set_capture_cb(card->ctx, card_capture_dispatch, card);
        if (ret != 0) {
            LISA_LOGE(TAG, "'%s' set_capture_cb failed: %d", card->name, ret);
            handle->capture_cb = NULL;
            handle->capture_user_data = NULL;
            ACMF_UNLOCK();
            return ret;
        }
    }

    LISA_LOGI(TAG, "capture registered on '%s'", card->name);

    ACMF_UNLOCK();
    return 0;
}

int acmf_handle_capture_unregister(acmf_handle_t *handle)
{
    if (!s_acmf.initialized || !handle) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!handle->in_use) {
        ACMF_UNLOCK();
        return -ENODEV;
    }

    handle->capture_cb = NULL;
    handle->capture_user_data = NULL;

    acmf_card_t *card = handle->card;

    /* Unregister driver callback when last capture handle on card */
    if (card && card->in_use && card->ops && card->ops->set_capture_cb) {
        if (count_capture_handles_on_card(card) == 0) {
            card->ops->set_capture_cb(card->ctx, NULL, NULL);
        }
    }

    LISA_LOGI(TAG, "capture unregistered on '%s'",
              card ? card->name : "(detached)");

    ACMF_UNLOCK();
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Loopback                                                          */
/* ------------------------------------------------------------------ */

static void loopback_thread_entry(void *arg)
{
    (void)arg;
    int16_t buf[CONFIG_ACMF_LOOPBACK_BUF_SAMPLES];

    LISA_LOGI(TAG, "loopback thread started");

    while (s_acmf.loopback_active) {
        /* Snapshot shared state under lock */
        ACMF_LOCK();
        acmf_handle_t *input = s_acmf.loopback_input;
        int out_count = s_acmf.loopback_output_count;
        acmf_handle_t *outputs[CONFIG_ACMF_MAX_OUTPUTS];
        for (int i = 0; i < out_count; i++) {
            outputs[i] = s_acmf.loopback_outputs[i];
        }
        ACMF_UNLOCK();

        if (!input || !input->in_use || !input->card) {
            lisa_thread_mdelay(10);
            continue;
        }

        int n = acmf_handle_read(input, buf, CONFIG_ACMF_LOOPBACK_BUF_SAMPLES, 100);
        if (n <= 0) {
            continue;
        }

        for (int i = 0; i < out_count; i++) {
            if (outputs[i] && outputs[i]->in_use && outputs[i]->card) {
                acmf_handle_write(outputs[i], buf, n);
            }
        }
    }

    LISA_LOGI(TAG, "loopback thread stopped");
    s_acmf.loopback_exited = true;
}

int acmf_loopback_start(acmf_handle_t *input, acmf_handle_t **outputs, int count)
{
    if (!s_acmf.initialized || !input || !outputs || count <= 0) {
        return -EINVAL;
    }
    if (count > CONFIG_ACMF_MAX_OUTPUTS) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (s_acmf.loopback_active) {
        LISA_LOGW(TAG, "loopback already active");
        ACMF_UNLOCK();
        return -EBUSY;
    }

    if (!input->in_use || !input->card ||
        !(input->card->caps & ACMF_CAP_INPUT)) {
        ACMF_UNLOCK();
        return -ENOTSUP;
    }

    /* Validate outputs */
    s_acmf.loopback_output_count = 0;
    for (int i = 0; i < count; i++) {
        if (!outputs[i] || !outputs[i]->in_use || !outputs[i]->card ||
            !(outputs[i]->card->caps & ACMF_CAP_OUTPUT)) {
            LISA_LOGW(TAG, "loopback: output[%d] not ready, skip", i);
            continue;
        }
        s_acmf.loopback_outputs[s_acmf.loopback_output_count++] = outputs[i];
    }

    if (s_acmf.loopback_output_count == 0) {
        LISA_LOGE(TAG, "loopback: no valid outputs");
        ACMF_UNLOCK();
        return -ENODEV;
    }

    s_acmf.loopback_input = input;
    s_acmf.loopback_active = true;
    s_acmf.loopback_exited = false;

    lisa_thread_attr_t attr = {
        .name = (uint8_t *)"acmf_loopback",
        .stack_size = CONFIG_ACMF_LOOPBACK_STACK_SIZE,
        .priority = 5,
    };

    s_acmf.loopback_thread = lisa_thread_create(&attr, loopback_thread_entry, NULL);
    if (!s_acmf.loopback_thread) {
        LISA_LOGE(TAG, "loopback thread create failed");
        s_acmf.loopback_active = false;
        ACMF_UNLOCK();
        return -ENOMEM;
    }

    LISA_LOGI(TAG, "loopback started: %d outputs", s_acmf.loopback_output_count);

    ACMF_UNLOCK();
    return 0;
}

int acmf_loopback_stop(void)
{
    if (!s_acmf.initialized) {
        return -EINVAL;
    }

    ACMF_LOCK();

    if (!s_acmf.loopback_active) {
        ACMF_UNLOCK();
        return 0;
    }

    LISA_LOGI(TAG, "stopping loopback");

    s_acmf.loopback_active = false;

    ACMF_UNLOCK();

    if (s_acmf.loopback_thread) {
        for (int i = 0; i < 50 && !s_acmf.loopback_exited; i++) {
            lisa_thread_mdelay(10);
        }
        if (!s_acmf.loopback_exited) {
            LISA_LOGW(TAG, "loopback thread did not exit in time");
        }
        lisa_thread_delete(s_acmf.loopback_thread);
        s_acmf.loopback_thread = NULL;
    }

    ACMF_LOCK();
    s_acmf.loopback_input = NULL;
    s_acmf.loopback_output_count = 0;
    ACMF_UNLOCK();

    return 0;
}

bool acmf_loopback_active(void)
{
    return s_acmf.loopback_active;
}

/* ------------------------------------------------------------------ */
/*  Callback registration                                             */
/* ------------------------------------------------------------------ */

int acmf_on_caps_changed(acmf_caps_changed_cb_t cb)
{
    if (!s_acmf.initialized) {
        return -EINVAL;
    }

    ACMF_LOCK();
    s_acmf.caps_changed_cb = cb;
    ACMF_UNLOCK();
    return 0;
}

/* ------------------------------------------------------------------ */
/*  Internal helpers                                                  */
/* ------------------------------------------------------------------ */

static acmf_card_t *find_slot(void)
{
    for (int i = 0; i < CONFIG_ACMF_MAX_CARDS; i++) {
        if (!s_acmf.cards[i].in_use && !s_acmf.cards[i].pending_free) {
            return &s_acmf.cards[i];
        }
    }
    return NULL;
}

static acmf_handle_t *find_handle_slot(void)
{
    for (int i = 0; i < CONFIG_ACMF_MAX_HANDLES; i++) {
        if (!s_acmf.handles[i].in_use && !s_acmf.handles[i].close_pending) {
            return &s_acmf.handles[i];
        }
    }
    return NULL;
}

static acmf_card_t *find_card_by_name_unlocked(const char *name)
{
    for (int i = 0; i < CONFIG_ACMF_MAX_CARDS; i++) {
        if (s_acmf.cards[i].in_use && strcmp(s_acmf.cards[i].name, name) == 0) {
            return &s_acmf.cards[i];
        }
    }
    return NULL;
}

static int open_card(acmf_card_t *card)
{
    if (card->ref_count > 0) {
        card->ref_count++;
        LISA_LOGD(TAG, "'%s' ref_count++ -> %d", card->name, card->ref_count);
        return 0;
    }

    /* A previous handle dropped the last reference while a write was still
     * using the card.  The driver remains open until that write completes,
     * so reuse the live card instead of reopening it concurrently. */
    if (card->close_pending && card->io_ref_count > 0) {
        card->close_pending = false;
        card->ref_count = 1;
        LISA_LOGD(TAG, "'%s' close cancelled by new handle", card->name);
        return 0;
    }

    if (!card->ops->open) {
        return -ENOTSUP;
    }

    int ret = card->ops->open(card->ctx);
    if (ret == 0) {
        card->ref_count = 1;
        LISA_LOGI(TAG, "'%s' opened (ref_count=1)", card->name);
    } else {
        LISA_LOGE(TAG, "'%s' open failed: %d", card->name, ret);
    }
    return ret;
}

static void close_card(acmf_card_t *card)
{
    if (card->ref_count <= 0) {
        return;
    }

    card->ref_count--;
    LISA_LOGD(TAG, "'%s' ref_count-- -> %d", card->name, card->ref_count);

    if (card->ref_count > 0) {
        return;
    }

    if (card->io_ref_count > 0) {
        card->close_pending = true;
        LISA_LOGD(TAG, "'%s' close deferred (%d I/O active)",
                  card->name, card->io_ref_count);
        return;
    }

    if (card->ops->close) {
        card->ops->close(card->ctx);
    }
    LISA_LOGI(TAG, "'%s' last reference released", card->name);
}

/* Must be called with ACMF_LOCK held. */
static void complete_card_io_unlocked(acmf_card_t *card)
{
    if (!card || card->io_ref_count != 0) {
        return;
    }

    if (card->close_pending && card->ref_count == 0) {
        if (card->ops && card->ops->close) {
            card->ops->close(card->ctx);
        }
        card->close_pending = false;
        LISA_LOGI(TAG, "'%s' last reference released", card->name);
    }

    if (card->pending_free) {
        if (card->ops && card->ops->deinit) {
            card->ops->deinit(card->ctx);
        }
        memset(card, 0, sizeof(*card));
    }
}

/**
 * Resolve "default" to the highest-priority card matching required_caps.
 */
static acmf_card_t *resolve_default_unlocked(acmf_cap_t required_caps)
{
    acmf_card_t *best = NULL;
    int best_pri = -1;

    for (int i = 0; i < CONFIG_ACMF_MAX_CARDS; i++) {
        acmf_card_t *c = &s_acmf.cards[i];
        if (!c->in_use || c->caps == 0) {
            continue;
        }
        /* Filter by required capabilities */
        if (required_caps && (c->caps & required_caps) != required_caps) {
            continue;
        }

        int pri;
        if (required_caps & ACMF_CAP_INPUT) {
            pri = c->input_priority;
        } else if (required_caps & ACMF_CAP_OUTPUT) {
            pri = c->output_priority;
        } else {
            pri = (c->input_priority > c->output_priority)
                      ? c->input_priority
                      : c->output_priority;
        }
        if (pri > best_pri) {
            best_pri = pri;
            best = c;
        }
    }
    return best;
}

/**
 * Query hw_config from driver and set up resamplers if rates differ.
 * Must be called under ACMF_LOCK.
 */
static int handle_setup_resampler(acmf_handle_t *h)
{
    if (!h->card || !h->card->ops || !h->card->ops->get_hw_config) {
        return -ENOTSUP;
    }

    acmf_hw_config_t hw = {0};
    int ret = h->card->ops->get_hw_config(h->card->ctx, &hw);
    if (ret != 0) {
        return ret;
    }

    h->hw_config = hw;

    if (h->format.sample_rate == 0) {
        h->format.sample_rate = hw.sample_rate;
    }
    if (h->format.channels == 0) {
        h->format.channels = hw.channels;
    }
    if (h->format.bits_per_sample == 0) {
        h->format.bits_per_sample = hw.bits_per_sample;
    }

    bool rate_match = (hw.sample_rate == h->format.sample_rate);
    bool ch_match = (hw.channels == h->format.channels);
    acmf_cap_t handle_caps = h->required_caps ? h->required_caps : h->card->caps;
    bool needs_input = (handle_caps & ACMF_CAP_INPUT) != 0;
    bool needs_output = (handle_caps & ACMF_CAP_OUTPUT) != 0;

    /* Validate channel conversion is supported (only mono <-> stereo) */
    if (!ch_match) {
        if ((h->format.channels != 1 && h->format.channels != 2) ||
            (hw.channels != 1 && hw.channels != 2)) {
            LISA_LOGE(TAG, "unsupported channel conversion %u->%u",
                      h->format.channels, hw.channels);
            return -ENOTSUP;
        }
        LISA_LOGI(TAG, "channel convert: user=%uch hw=%uch",
                  h->format.channels, hw.channels);
    }

    /* If both rate and channels match, nothing to set up */
    if (rate_match && ch_match) {
        return 0;
    }

    int buf_samples = CONFIG_ACMF_LOOPBACK_BUF_SAMPLES;
    int capture_input_frames = CONFIG_ACMF_CAPTURE_BUF_SAMPLES;

    if (capture_input_frames < CONFIG_ACMF_LOOPBACK_BUF_SAMPLES) {
        capture_input_frames = CONFIG_ACMF_LOOPBACK_BUF_SAMPLES;
    }

    if (!rate_match) {
        LISA_LOGI(TAG, "resampler: user=%uHz hw=%uHz",
                  h->format.sample_rate, hw.sample_rate);

        if (needs_output) {
            h->wr_resampler = audio_resample_create(h->format.sample_rate,
                                                     hw.sample_rate);
            if (!h->wr_resampler) {
                LISA_LOGE(TAG, "wr_resampler create failed %u->%u",
                          h->format.sample_rate, hw.sample_rate);
                return -ENOMEM;
            }

            if (h->format.channels == 2 && hw.channels == 2) {
                h->wr_resampler_r = audio_resample_create(
                    h->format.sample_rate, hw.sample_rate);
                if (!h->wr_resampler_r) {
                    LISA_LOGE(TAG, "wr_resampler_r create failed %u->%u",
                              h->format.sample_rate, hw.sample_rate);
                    handle_teardown_resampler(h);
                    return -ENOMEM;
                }
            }
        }

        if (needs_input) {
            h->rd_resampler = audio_resample_create(hw.sample_rate,
                                                     h->format.sample_rate);
            if (!h->rd_resampler) {
                LISA_LOGE(TAG, "rd_resampler create failed %u->%u",
                          hw.sample_rate, h->format.sample_rate);
                handle_teardown_resampler(h);
                return -ENOMEM;
            }

            if (hw.channels == 2 && h->format.channels == 2) {
                h->rd_resampler_r = audio_resample_create(
                    hw.sample_rate, h->format.sample_rate);
                if (!h->rd_resampler_r) {
                    LISA_LOGE(TAG, "rd_resampler_r create failed %u->%u",
                              hw.sample_rate, h->format.sample_rate);
                    handle_teardown_resampler(h);
                    return -ENOMEM;
                }
            }

            h->capture_resampler = audio_resample_create(
                hw.sample_rate, h->format.sample_rate);
            if (!h->capture_resampler) {
                LISA_LOGE(TAG, "capture_resampler create failed %u->%u",
                          hw.sample_rate, h->format.sample_rate);
                handle_teardown_resampler(h);
                return -ENOMEM;
            }

            if (hw.channels == 2 && h->format.channels == 2) {
                h->capture_resampler_r = audio_resample_create(
                    hw.sample_rate, h->format.sample_rate);
                if (!h->capture_resampler_r) {
                    LISA_LOGE(TAG, "capture_resampler_r create failed %u->%u",
                              hw.sample_rate, h->format.sample_rate);
                    handle_teardown_resampler(h);
                    return -ENOMEM;
                }
            }
        }

        int io_buf_samples = 0;
        if (h->wr_resampler) {
            int wr_out = audio_resample_get_out_samples(
                h->wr_resampler, CONFIG_ACMF_LOOPBACK_BUF_SAMPLES);
            if (h->format.channels == 2 && hw.channels == 2) {
                wr_out *= 2;
            }
            io_buf_samples = wr_out;
        }
        if (h->rd_resampler) {
            int rd_frames = (int)(
                ((uint64_t)CONFIG_ACMF_LOOPBACK_BUF_SAMPLES * hw.sample_rate +
                 h->format.sample_rate - 1U) / h->format.sample_rate);
            int rd_raw_samples = rd_frames * hw.channels;
            if (rd_raw_samples > io_buf_samples) {
                io_buf_samples = rd_raw_samples;
            }
        }
        buf_samples = io_buf_samples;
        if (buf_samples < CONFIG_ACMF_LOOPBACK_BUF_SAMPLES) {
            buf_samples = CONFIG_ACMF_LOOPBACK_BUF_SAMPLES;
        }

        h->resample_buf = (int16_t *)lisa_mem_alloc(buf_samples * sizeof(int16_t));
        if (!h->resample_buf) {
            LISA_LOGE(TAG, "resample buf alloc failed (%d samples)", buf_samples);
            handle_teardown_resampler(h);
            return -ENOMEM;
        }
        h->resample_buf_samples = buf_samples;
    }

    /* Channel conversion buffer:
     *   - upmix mono->stereo doubles sample count, so size = 2 * buf_samples
     *   - downmix stereo->mono halves it, fits within buf_samples
     * One buffer covers both directions. */
    if ((needs_input || needs_output) &&
        (!ch_match ||
         (h->format.channels == 2 && hw.channels == 2 && !rate_match))) {
        int ch_buf_samples = (h->format.channels == 2 && hw.channels == 2 && !rate_match) ?
                             (buf_samples * 4) : (buf_samples * 2);
        h->channel_buf = (int16_t *)lisa_mem_alloc(ch_buf_samples * sizeof(int16_t));
        if (!h->channel_buf) {
            LISA_LOGE(TAG, "channel buf alloc failed (%d samples)", ch_buf_samples);
            handle_teardown_resampler(h);
            return -ENOMEM;
        }
        h->channel_buf_samples = ch_buf_samples;
    }

    /* Capture callbacks cannot allocate. Size all capture buffers from the
     * configured callback frame limit (or loopback limit when larger), then
     * account for rate expansion and interleaved stereo sample counts. */
    int capture_out_frames = capture_input_frames;
    if (needs_input && h->capture_resampler) {
        capture_out_frames = audio_resample_get_out_samples(
            h->capture_resampler, capture_input_frames);
        if (capture_out_frames <= 0) {
            capture_out_frames = capture_input_frames;
        }
        int capture_resample_samples = capture_out_frames;
        if (hw.channels == 2 && h->format.channels == 2) {
            capture_resample_samples *= 2;
        }
        h->capture_resample_buf = (int16_t *)lisa_mem_alloc(
            (size_t)capture_resample_samples * sizeof(int16_t));
        if (!h->capture_resample_buf) {
            LISA_LOGE(TAG, "capture resample buf alloc failed");
            handle_teardown_resampler(h);
            return -ENOMEM;
        }
        h->capture_resample_buf_samples = capture_resample_samples;
    }

    if (needs_input && (!ch_match || h->capture_resampler_r)) {
        int cap_ch_samples;

        if (h->capture_resampler_r) {
            cap_ch_samples = (capture_input_frames * 2) +
                             (capture_out_frames * 2);
        } else if (hw.channels == 1 && h->format.channels == 2) {
            cap_ch_samples = capture_out_frames * 2;
        } else {
            cap_ch_samples = capture_input_frames;
        }
        h->capture_channel_buf = (int16_t *)lisa_mem_alloc(cap_ch_samples * sizeof(int16_t));
        if (!h->capture_channel_buf) {
            LISA_LOGE(TAG, "capture channel buf alloc failed");
            handle_teardown_resampler(h);
            return -ENOMEM;
        }
        h->capture_channel_buf_samples = cap_ch_samples;
    }

    return 0;
}

static int handle_reset_write_resampler(acmf_handle_t *h)
{
    audio_resampler_t *new_left = NULL;
    audio_resampler_t *new_right = NULL;
    acmf_cap_t handle_caps;

    if (h == NULL || h->card == NULL) {
        return -EINVAL;
    }

    handle_caps = h->required_caps ? h->required_caps : h->card->caps;
    if ((handle_caps & ACMF_CAP_OUTPUT) == 0) {
        return -ENOTSUP;
    }

    if (h->format.sample_rate != h->hw_config.sample_rate) {
        new_left = audio_resample_create(h->format.sample_rate,
                                         h->hw_config.sample_rate);
        if (new_left == NULL) {
            return -ENOMEM;
        }

        if (h->format.channels == 2 && h->hw_config.channels == 2) {
            new_right = audio_resample_create(h->format.sample_rate,
                                              h->hw_config.sample_rate);
            if (new_right == NULL) {
                audio_resample_destroy(new_left);
                return -ENOMEM;
            }
        }
    }

    audio_resample_destroy(h->wr_resampler);
    audio_resample_destroy(h->wr_resampler_r);
    h->wr_resampler = new_left;
    h->wr_resampler_r = new_right;

    if (h->resample_buf != NULL && h->resample_buf_samples > 0) {
        memset(h->resample_buf, 0,
               (size_t)h->resample_buf_samples * sizeof(*h->resample_buf));
    }
    if (h->channel_buf != NULL && h->channel_buf_samples > 0) {
        memset(h->channel_buf, 0,
               (size_t)h->channel_buf_samples * sizeof(*h->channel_buf));
    }
    return 0;
}

static void handle_teardown_resampler(acmf_handle_t *h)
{
    if (h->wr_resampler) {
        audio_resample_destroy(h->wr_resampler);
        h->wr_resampler = NULL;
    }
    if (h->wr_resampler_r) {
        audio_resample_destroy(h->wr_resampler_r);
        h->wr_resampler_r = NULL;
    }
    if (h->rd_resampler) {
        audio_resample_destroy(h->rd_resampler);
        h->rd_resampler = NULL;
    }
    if (h->rd_resampler_r) {
        audio_resample_destroy(h->rd_resampler_r);
        h->rd_resampler_r = NULL;
    }
    if (h->capture_resampler) {
        audio_resample_destroy(h->capture_resampler);
        h->capture_resampler = NULL;
    }
    if (h->capture_resampler_r) {
        audio_resample_destroy(h->capture_resampler_r);
        h->capture_resampler_r = NULL;
    }
    if (h->resample_buf) {
        lisa_mem_free(h->resample_buf);
        h->resample_buf = NULL;
        h->resample_buf_samples = 0;
    }
    if (h->capture_resample_buf) {
        lisa_mem_free(h->capture_resample_buf);
        h->capture_resample_buf = NULL;
        h->capture_resample_buf_samples = 0;
    }
    if (h->channel_buf) {
        lisa_mem_free(h->channel_buf);
        h->channel_buf = NULL;
        h->channel_buf_samples = 0;
    }
    if (h->capture_channel_buf) {
        lisa_mem_free(h->capture_channel_buf);
        h->capture_channel_buf = NULL;
        h->capture_channel_buf_samples = 0;
    }
}

/* Must be called with ACMF_LOCK held after the driver has been restored to
 * the configuration represented by card->caps. */
static int rebuild_card_handles_unlocked(acmf_card_t *card)
{
    int first_error = 0;

    for (acmf_handle_t *h = card->handles; h; h = h->next) {
        int ret;

        handle_teardown_resampler(h);
        ret = handle_setup_resampler(h);
        h->io_error = ret;
        if (ret != 0 && first_error == 0) {
            first_error = ret;
        }
    }
    return first_error;
}

/* Must be called with ACMF_LOCK held. Returns whether a deferred proxy
 * re-evaluation is needed after the handle's write has completed. */
static bool complete_handle_io_unlocked(acmf_handle_t *h)
{
    bool refresh_proxy = false;

    if (h == NULL || h->io_ref_count != 0) {
        return false;
    }

    if (h->teardown_pending) {
        handle_teardown_resampler(h);
        h->teardown_pending = false;
    }
    if (h->close_pending) {
        memset(h, 0, sizeof(*h));
        return false;
    }

    refresh_proxy = h->proxy_refresh_pending;
    h->proxy_refresh_pending = false;
    return refresh_proxy;
}

/* Must be called with ACMF_LOCK held. */
static void defer_handle_teardown_unlocked(acmf_handle_t *h)
{
    h->teardown_pending = true;
    (void)complete_handle_io_unlocked(h);
}

static void link_handle(acmf_card_t *card, acmf_handle_t *h)
{
    h->next = card->handles;
    card->handles = h;
}

static void unlink_handle(acmf_card_t *card, acmf_handle_t *h)
{
    acmf_handle_t **pp = &card->handles;
    while (*pp) {
        if (*pp == h) {
            *pp = h->next;
            h->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

/**
 * Count how many handles on a card have an active capture callback.
 * Must be called under ACMF_LOCK.
 */
static int count_capture_handles_on_card(acmf_card_t *card)
{
    int count = 0;
    for (acmf_handle_t *h = card->handles; h; h = h->next) {
        if (h->capture_cb) {
            count++;
        }
    }
    return count;
}

/**
 * Driver capture callback -- dispatches to all handles on the card.
 * The driver must invoke this from task context, never an ISR.  The global
 * lock remains held while snapshots are consumed and callbacks run.
 */
static void card_capture_dispatch(const acmf_card_capture_event_t *card_event, void *ctx)
{
    acmf_card_t *card = (acmf_card_t *)ctx;
    if (!card || !card_event) {
        return;
    }

    /* Capture runs under lisa_audio's dispatcher lock.  Never wait here for a
     * concurrent ACMF lifecycle operation: the close path may hold the ACMF
     * lock while synchronously stopping lisa_audio, which would invert those
     * two locks and prevent ADC DMA from stopping.  Dropping the frame is safe
     * because lifecycle operations unregister capture before releasing any
     * handle buffers. */
    if (lisa_mutex_lock(s_acmf.mutex, 0) != LISA_OK) {
        return;
    }
    if (!card->in_use) {
        ACMF_UNLOCK();
        return;
    }

    const int16_t *data = card_event->mic_data;
    int samples = card_event->mic_samples;

    /* Snapshot handles with capture callbacks under lock */
    struct {
        acmf_capture_cb_t cb;
        void *user_data;
        audio_resampler_t *rs;
        audio_resampler_t *rs_r;
        int16_t *buf;
        int buf_samples;
        int16_t *channel_buf;
        int channel_buf_samples;
        uint8_t hw_channels;
        uint8_t channels;
    } snap[CONFIG_ACMF_MAX_HANDLES];
    int snap_count = 0;

    for (acmf_handle_t *h = card->handles;
         h && snap_count < CONFIG_ACMF_MAX_HANDLES; h = h->next) {
        if (h->capture_cb && h->io_error == 0) {
            snap[snap_count].cb = h->capture_cb;
            snap[snap_count].user_data = h->capture_user_data;
            snap[snap_count].rs = h->capture_resampler;
            snap[snap_count].rs_r = h->capture_resampler_r;
            snap[snap_count].buf = h->capture_resample_buf;
            snap[snap_count].buf_samples = h->capture_resample_buf_samples;
            snap[snap_count].channel_buf = h->capture_channel_buf;
            snap[snap_count].channel_buf_samples = h->capture_channel_buf_samples;
            snap[snap_count].hw_channels = h->hw_config.channels;
            snap[snap_count].channels = h->format.channels;
            snap_count++;
        }
    }
    /* Use pre-allocated capture buffers while migration is excluded. */
    for (int i = 0; i < snap_count; i++) {
        const int16_t *mic_data = data;
        int mic_samples = samples;

        /* Reduce channels before rate conversion so the resampler receives
         * frames in the handle's mono domain rather than interleaved samples. */
        if (snap[i].hw_channels == 2 && snap[i].channels == 1) {
            int converted = downmix_stereo_to_mono(
                mic_data, mic_samples, snap[i].channel_buf,
                snap[i].channel_buf_samples);
            if (converted < 0) {
                LISA_LOGE(TAG, "capture downmix failed: %d", converted);
                continue;
            }
            if (converted == 0) {
                continue;
            }
            mic_data = snap[i].channel_buf;
            mic_samples = converted;
        }

        if (snap[i].rs && snap[i].buf) {
            int out_n;

            if (snap[i].hw_channels == 2 && snap[i].channels == 2) {
                out_n = resample_stereo_interleaved(
                    snap[i].rs, snap[i].rs_r, mic_data, mic_samples,
                    snap[i].buf, snap[i].buf_samples,
                    snap[i].channel_buf, snap[i].channel_buf_samples);
            } else {
                out_n = audio_resample_process(
                    snap[i].rs, mic_data, mic_samples, snap[i].buf,
                    snap[i].buf_samples);
            }
            if (out_n < 0) {
                LISA_LOGE(TAG, "capture resample failed: %d", out_n);
                continue;
            }
            if (out_n == 0) {
                continue;
            }
            mic_data = snap[i].buf;
            mic_samples = out_n;
        }

        /* Expand channels after rate conversion so duplicated samples match
         * the handle's output rate. */
        if (snap[i].hw_channels == 1 && snap[i].channels == 2) {
            int converted = upmix_mono_to_stereo(
                mic_data, mic_samples, snap[i].channel_buf,
                snap[i].channel_buf_samples);
            if (converted < 0) {
                LISA_LOGE(TAG, "capture upmix failed: %d", converted);
                continue;
            }
            if (converted == 0) {
                continue;
            }
            mic_data = snap[i].channel_buf;
            mic_samples = converted;
        }

        acmf_capture_event_t event = {
            .mic_data = mic_data,
            .mic_samples = mic_samples,
            .echo_data = card_event->echo_data,
            .echo_samples = card_event->echo_samples,
        };
        snap[i].cb(&event, snap[i].user_data);
    }
    ACMF_UNLOCK();
}

/**
 * Re-evaluate all proxy handles.  Called under ACMF_LOCK when
 * a card's capabilities, registration state, or priorities change.
 */
static void refresh_default_proxies_unlocked(void)
{
    for (int i = 0; i < CONFIG_ACMF_MAX_HANDLES; i++) {
        acmf_handle_t *h = &s_acmf.handles[i];
        if (!h->in_use || !h->is_proxy) {
            continue;
        }

        if (h->io_ref_count > 0) {
            h->proxy_refresh_pending = true;
            continue;
        }

        acmf_card_t *new_card = resolve_default_unlocked(h->required_caps);
        if (new_card == h->card) {
            continue; /* best card unchanged */
        }

        acmf_card_t *old_card = h->card;
        acmf_handle_t candidate;
        int ret = 0;

        LISA_LOGI(TAG, "proxy handle switching: %s -> %s",
                  h->card ? h->card->name : "(none)",
                  new_card ? new_card->name : "(none)");

        /* Prepare the new target independently.  This leaves the live handle
         * and its old buffers untouched if open/configuration fails. */
        if (new_card) {
            candidate = *h;
            candidate.card = new_card;
            candidate.next = NULL;
            candidate.wr_resampler = NULL;
            candidate.wr_resampler_r = NULL;
            candidate.rd_resampler = NULL;
            candidate.rd_resampler_r = NULL;
            candidate.capture_resampler = NULL;
            candidate.capture_resampler_r = NULL;
            candidate.resample_buf = NULL;
            candidate.resample_buf_samples = 0;
            candidate.channel_buf = NULL;
            candidate.channel_buf_samples = 0;
            candidate.capture_resample_buf = NULL;
            candidate.capture_resample_buf_samples = 0;
            candidate.capture_channel_buf = NULL;
            candidate.capture_channel_buf_samples = 0;
            candidate.io_ref_count = 0;
            candidate.teardown_pending = false;
            candidate.close_pending = false;
            candidate.proxy_refresh_pending = false;

            ret = open_card(new_card);
            if (ret == 0) {
                ret = handle_setup_resampler(&candidate);
            }
            if (ret != 0) {
                if (new_card->ref_count > 0) {
                    close_card(new_card);
                }
                LISA_LOGW(TAG, "proxy handle: new card '%s' unavailable: %d",
                          new_card->name, ret);
                continue;
            }

            /* Register the new driver callback before touching the old card.
             * A failure leaves both the old handle and its callback intact. */
            if (candidate.capture_cb && new_card->ops &&
                new_card->ops->set_capture_cb &&
                count_capture_handles_on_card(new_card) == 0) {
                ret = new_card->ops->set_capture_cb(new_card->ctx,
                                                    card_capture_dispatch,
                                                    new_card);
                if (ret != 0) {
                    handle_teardown_resampler(&candidate);
                    close_card(new_card);
                    LISA_LOGW(TAG,
                              "proxy handle: new card '%s' capture callback unavailable: %d",
                              new_card->name, ret);
                    continue;
                }
            }
        }

        /* New target is ready.  Now tear down the old target and commit the
         * handle switch. */
        if (old_card) {
            bool had_capture = h->capture_cb != NULL;
            if (had_capture && old_card->ops && old_card->ops->set_capture_cb) {
                if (count_capture_handles_on_card(old_card) <= 1) {
                    old_card->ops->set_capture_cb(old_card->ctx, NULL, NULL);
                }
            }
            handle_teardown_resampler(h);
            unlink_handle(old_card, h);
            close_card(old_card);
        }

        if (new_card) {
            *h = candidate;
            link_handle(new_card, h);

        } else {
            h->card = NULL;
            h->next = NULL;
            LISA_LOGW(TAG, "proxy handle: no valid card available");
        }
    }
}
