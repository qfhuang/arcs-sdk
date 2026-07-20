/**
 * Copyright (c) 2026, LISTENAI
 *
 * ACMF card adapter — Internal ADC (input only).
 * No resampling — handled by ACMF handle layer.
 */

#include "acmf.h"
#include "FreeRTOS.h"

#include <string.h>
#include <errno.h>

#include <lisa_device.h>
#include <lisa_audio.h>
#include <lisa_mem.h>
#include <lisa_mutex.h>

#define TAG "acmf_adc"
#include <lisa_log.h>

#define ADC_HW_RATE     16000
#define ADC_HW_BITS     16

#if defined(CONFIG_LISA_AUDIO_RECORD_MIC0_ENABLE) && defined(CONFIG_LISA_AUDIO_RECORD_MIC1_ENABLE)
#define ADC_HW_CHANNELS 2
#elif defined(CONFIG_LISA_AUDIO_RECORD_MIC0_ENABLE) || defined(CONFIG_LISA_AUDIO_RECORD_MIC1_ENABLE)
#define ADC_HW_CHANNELS 1
#else
#define ADC_HW_CHANNELS 1
#endif

#define ADC_RING_SIZE 4096

struct adc_ctx {
    lisa_device_t *dev;
    int16_t *ring_buf;
    int ring_size;
    volatile int ring_head;
    volatile int ring_tail;
    lisa_mutex_t *lock;
    bool active;
    acmf_card_capture_cb_t capture_cb;
    void *capture_arg;
};

static struct adc_ctx s_adc_ctx;

static void adc_audio_cb(const lisa_audio_event_t *event, void *user_data)
{
    struct adc_ctx *c = user_data;
    if (!c->active || !event->record_buffer || event->record_samples == 0) {
        return;
    }

    const int16_t *src = (const int16_t *)event->record_buffer;
    uint32_t frames = event->record_samples / ADC_HW_CHANNELS;
    int head = c->ring_head;

    for (uint32_t i = 0; i < frames; i++) {
        int next = (head + 1) % c->ring_size;
        if (next == c->ring_tail) break;
        c->ring_buf[head] = src[i * ADC_HW_CHANNELS];
        head = next;
    }
    c->ring_head = head;

    if (c->capture_cb && !xPortIsInsideInterrupt()) {
        /* ACMF capture dispatch takes a mutex and must stay in task context;
         * retain the ring-buffer write above but drop ISR-originated callbacks.
         * Consumers requiring every frame must use acmf_handle_read(). */
        acmf_card_capture_event_t cap_event = {
            .mic_data = src,
            .mic_samples = (int)event->record_samples,
            .echo_data = (event->echo_buffer) ? (const int16_t *)event->echo_buffer : NULL,
            .echo_samples = (int)event->echo_samples,
        };
        c->capture_cb(&cap_event, c->capture_arg);
    }
}

static inline int ring_available(const struct adc_ctx *c)
{
    int avail = c->ring_head - c->ring_tail;
    if (avail < 0) avail += c->ring_size;
    return avail;
}

static int ring_read(struct adc_ctx *c, int16_t *dst, int count)
{
    int avail = ring_available(c);
    if (count > avail) count = avail;
    int tail = c->ring_tail;
    for (int i = 0; i < count; i++) {
        dst[i] = c->ring_buf[tail];
        tail = (tail + 1) % c->ring_size;
    }
    c->ring_tail = tail;
    return count;
}

static int adc_open(void *ctx)
{
    struct adc_ctx *c = ctx;

    if (!c->dev) {
        c->dev = lisa_device_get("audio0");
        if (!c->dev) {
            LISA_LOGE(TAG, "failed to get audio0 device");
            return -ENODEV;
        }
    }

    c->ring_size = ADC_RING_SIZE;
    c->ring_buf = lisa_mem_alloc(c->ring_size * sizeof(int16_t));
    if (!c->ring_buf) {
        LISA_LOGE(TAG, "failed to alloc ring buffer");
        return -ENOMEM;
    }
    c->ring_head = 0;
    c->ring_tail = 0;

    c->lock = lisa_mutex_create();
    if (!c->lock) {
        LISA_LOGE(TAG, "failed to create mutex");
        lisa_mem_free(c->ring_buf);
        c->ring_buf = NULL;
        return -ENOMEM;
    }

    c->active = true;
    int ret = lisa_audio_register_callback(c->dev, adc_audio_cb, c);
    if (ret != 0) {
        LISA_LOGE(TAG, "register callback failed: %d", ret);
        c->active = false;
        lisa_mutex_delete(c->lock);
        c->lock = NULL;
        lisa_mem_free(c->ring_buf);
        c->ring_buf = NULL;
        return ret;
    }

    LISA_LOGI(TAG, "opened");
    return 0;
}

static void adc_close(void *ctx)
{
    struct adc_ctx *c = ctx;
    c->active = false;

    if (c->dev) {
        lisa_audio_unregister_callback(c->dev, adc_audio_cb);
    }
    if (c->lock) {
        lisa_mutex_delete(c->lock);
        c->lock = NULL;
    }
    if (c->ring_buf) {
        lisa_mem_free(c->ring_buf);
        c->ring_buf = NULL;
    }
    LISA_LOGI(TAG, "closed");
}

static int adc_read(void *ctx, int16_t *buf, int samples, int timeout_ms)
{
    struct adc_ctx *c = ctx;
    if (!c->active || !c->ring_buf) return -EINVAL;
    lisa_mutex_lock(c->lock, timeout_ms);
    int got = ring_read(c, buf, samples);
    lisa_mutex_unlock(c->lock);
    return got;
}

static int adc_get_hw_config(void *ctx, acmf_hw_config_t *cfg)
{
    (void)ctx;
    cfg->sample_rate = ADC_HW_RATE;
    cfg->channels = ADC_HW_CHANNELS;
    cfg->bits_per_sample = ADC_HW_BITS;
    return 0;
}

static int adc_set_capture_cb(void *ctx, acmf_card_capture_cb_t cb, void *arg)
{
    struct adc_ctx *c = ctx;
    c->capture_cb = cb;
    c->capture_arg = arg;
    return 0;
}

static const acmf_ops_t s_adc_ops = {
    .open = adc_open,
    .close = adc_close,
    .read = adc_read,
    .get_hw_config = adc_get_hw_config,
    .set_capture_cb = adc_set_capture_cb,
};

acmf_card_t *acmf_card_adc_init(void)
{
    memset(&s_adc_ctx, 0, sizeof(s_adc_ctx));
    return acmf_card_register("adc", ACMF_CAP_INPUT, 10, 0, &s_adc_ops, &s_adc_ctx);
}
