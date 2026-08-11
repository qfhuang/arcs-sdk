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

#define TAG "acmf_bt"
#include <lisa_log.h>

#define BT_A2DP_RATE 48000
#define BT_HFP_RATE  8000

#define HFP_RING_SIZE        3200
#define VINTF_OPEN_TIMEOUT_MS 5000
#define VINTF_ABORT_OPEN_TIMEOUT_MS 500
#define VINTF_DRAIN_TIMEOUT_MS 500
#define VINTF_DISCARD_TIMEOUT_MS 500

extern bt_audio_error_t bt_vintf_set_encode_mode(bool encode_pcm);

struct bt_ctx {
    int profile;
    bool vintf_opened;
    /* Set after the remote side stops the stream.  Keep the ACMF handle
     * alive for route management, but do not reopen A2DP from every PCM
     * callback until the card is explicitly opened again after reconnect. */
    bool stream_stopped;
    int bt_channels;
    int bt_sample_rate;
    lisa_semaphore_t *open_sem;
    acmf_card_capture_cb_t capture_cb;
    void *capture_arg;

    /* HFP capture ring buffer */
    int16_t *hfp_ring;
    volatile int hfp_head;
    volatile int hfp_tail;
    int hfp_ring_size;
    lisa_semaphore_t *hfp_sem;
};

static struct bt_ctx s_bt_ctx;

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

static void on_vintf_open_complete(bt_audio_format_t format)
{
    LISA_LOGI(TAG, "vintf opened: rate=%u ch=%u", format.sample_rate, format.channels);
    s_bt_ctx.bt_channels = format.channels;
    s_bt_ctx.bt_sample_rate = format.sample_rate;
    s_bt_ctx.vintf_opened = true;
    s_bt_ctx.stream_stopped = false;
    if (s_bt_ctx.open_sem) lisa_semaphore_give(s_bt_ctx.open_sem);
}

static int bt_open_profile(struct bt_ctx *c, int profile)
{
    int ret;

    c->profile = profile;
    c->stream_stopped = false;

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

    c->open_sem = lisa_semaphore_create(1);
    if (!c->open_sem) { ret = -ENOMEM; goto fail_hfp; }

    c->vintf_opened = false;

    if (c->profile == ACMF_BT_PROFILE_HFP) {
        vintf_open_info_t info = {
            .type = VINTF_PROFILE_CAPTURE,
            .open_complete_callback = on_vintf_open_complete,
            .audio_data_callback = hfp_capture_cb,
            .user_data = c,
        };
        bt_audio_error_t err = vintf_profile_open(&info);
        if (err != BT_AUDIO_OK) { ret = -EIO; goto fail_sem; }
    } else {
        bt_vintf_set_encode_mode(true);
        vintf_open_info_t info = {
            .type = VINTF_PROFILE_PLAYBACK,
            .open_complete_callback = on_vintf_open_complete,
        };
        bt_audio_error_t err = vintf_profile_open(&info);
        if (err != BT_AUDIO_OK) { ret = -EIO; goto fail_sem; }
    }

    lisa_err_t sem_ret = lisa_semaphore_take(c->open_sem, VINTF_OPEN_TIMEOUT_MS);
    if (sem_ret != 0 || !c->vintf_opened) {
        bt_audio_error_t abort_err =
            vintf_profile_abort_open(VINTF_ABORT_OPEN_TIMEOUT_MS);
        lisa_semaphore_delete(c->open_sem);
        c->open_sem = NULL;
        LISA_LOGE(TAG, "vintf open timeout");
        if (abort_err != BT_AUDIO_OK) {
            LISA_LOGW(TAG, "vintf open abort failed: %d", abort_err);
        }
        ret = -ETIMEDOUT;
        goto fail_hfp;
    }

    lisa_semaphore_delete(c->open_sem);
    c->open_sem = NULL;

    LISA_LOGI(TAG, "opened (rate=%d, ch=%d, profile=%s)",
              c->bt_sample_rate, c->bt_channels,
              c->profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP");
    return 0;

fail_sem:
    lisa_semaphore_delete(c->open_sem);
    c->open_sem = NULL;
fail_hfp:
    if (c->hfp_sem) { lisa_semaphore_delete(c->hfp_sem); c->hfp_sem = NULL; }
    if (c->hfp_ring) { lisa_mem_free(c->hfp_ring); c->hfp_ring = NULL; }
fail:
    return ret;
}

static void bt_close_profile(struct bt_ctx *c)
{
    if (c->vintf_opened) {
        if (c->profile != ACMF_BT_PROFILE_HFP && vintf_profile_is_opened()) {
            bt_audio_error_t drain_err = vintf_playback_drain(VINTF_DRAIN_TIMEOUT_MS);
            if (drain_err != BT_AUDIO_OK) {
                LISA_LOGW(TAG, "vintf playback drain failed: %d", drain_err);
            }
        }
        vintf_profile_close();
        c->vintf_opened = false;
    }
    c->bt_channels = 0;
    c->bt_sample_rate = 0;
    c->stream_stopped = false;
    c->capture_cb = NULL;
    c->capture_arg = NULL;

    if (c->hfp_sem) { lisa_semaphore_delete(c->hfp_sem); c->hfp_sem = NULL; }
    if (c->hfp_ring) {
        lisa_mem_free(c->hfp_ring);
        c->hfp_ring = NULL;
        c->hfp_ring_size = 0;
        c->hfp_head = 0;
        c->hfp_tail = 0;
    }
}

static int bt_sync_profile(struct bt_ctx *c)
{
    int target_profile = bt_current_profile();

    if (!c) {
        return -EINVAL;
    }

    if (c->stream_stopped) {
        return -EAGAIN;
    }

    if (!c->vintf_opened) {
        return bt_open_profile(c, target_profile);
    }

    if (c->profile == target_profile) {
        return 0;
    }

    LISA_LOGI(TAG, "profile switch reopen: %s -> %s",
              c->profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP",
              target_profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP");

    bt_close_profile(c);
    return bt_open_profile(c, target_profile);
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

int acmf_bt_stop_stream(void)
{
    bt_close_profile(&s_bt_ctx);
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
    if (c->vintf_opened && !vintf_profile_is_opened()) {
        c->vintf_opened = false;
        c->stream_stopped = true;
        c->bt_channels = 0;
        c->bt_sample_rate = 0;
        return -EAGAIN;
    }

    int ret = bt_sync_profile(c);
    if (ret != 0) return ret;
    if (!c->vintf_opened) return -EIO;

    ret = vintf_playback_write(data, (size_t)samples * sizeof(int16_t));
    if (ret < 0) {
        LISA_LOGE(TAG, "vintf_playback_write failed: ret=%d samples=%d profile=%s",
                  ret, samples,
                  c->profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP");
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

    ret = bt_sync_profile(c);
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

static int bt_reset_output(void *ctx, uint32_t fade_ms)
{
    struct bt_ctx *c = ctx;

    (void)fade_ms;
    if (c == NULL) {
        return -EINVAL;
    }
    if (bt_current_profile() == ACMF_BT_PROFILE_HFP) {
        return -ENOTSUP;
    }
    if (!c->vintf_opened || !vintf_profile_is_opened()) {
        return -EAGAIN;
    }

    return bt_audio_error_to_errno(
        vintf_playback_discard(VINTF_DISCARD_TIMEOUT_MS));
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
