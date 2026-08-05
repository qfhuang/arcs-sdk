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

#ifdef CONFIG_ACMF_CARD_ADC_GAIN_ANALOG_MIC0
#define ADC_MIC0_GAIN_ANALOG CONFIG_ACMF_CARD_ADC_GAIN_ANALOG_MIC0
#elif defined(CONFIG_ACMF_CARD_ADC_GAIN_ANALOG)
#define ADC_MIC0_GAIN_ANALOG CONFIG_ACMF_CARD_ADC_GAIN_ANALOG
#else
#define ADC_MIC0_GAIN_ANALOG 36
#endif

#ifdef CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL_MIC0
#define ADC_MIC0_GAIN_DIGITAL CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL_MIC0
#elif defined(CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL)
#define ADC_MIC0_GAIN_DIGITAL CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL
#else
#define ADC_MIC0_GAIN_DIGITAL 0
#endif

#ifdef CONFIG_ACMF_CARD_ADC_GAIN_ANALOG_MIC1
#define ADC_MIC1_GAIN_ANALOG CONFIG_ACMF_CARD_ADC_GAIN_ANALOG_MIC1
#elif defined(CONFIG_ACMF_CARD_ADC_GAIN_ANALOG)
#define ADC_MIC1_GAIN_ANALOG CONFIG_ACMF_CARD_ADC_GAIN_ANALOG
#else
#define ADC_MIC1_GAIN_ANALOG 36
#endif

#ifdef CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL_MIC1
#define ADC_MIC1_GAIN_DIGITAL CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL_MIC1
#elif defined(CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL)
#define ADC_MIC1_GAIN_DIGITAL CONFIG_ACMF_CARD_ADC_GAIN_DIGITAL
#else
#define ADC_MIC1_GAIN_DIGITAL 0
#endif

#if defined(CONFIG_LISA_AUDIO_RECORD_MIC0_ENABLE) && defined(CONFIG_LISA_AUDIO_RECORD_MIC1_ENABLE)
#define ADC_HW_CHANNELS 2
#define ADC_RECORD_CHANNELS LISA_AUDIO_CH_STEREO
#elif defined(CONFIG_LISA_AUDIO_RECORD_MIC0_ENABLE)
#define ADC_HW_CHANNELS 1
#define ADC_RECORD_CHANNELS LISA_AUDIO_CH_LEFT
#elif defined(CONFIG_LISA_AUDIO_RECORD_MIC1_ENABLE)
#define ADC_HW_CHANNELS 1
#define ADC_RECORD_CHANNELS LISA_AUDIO_CH_RIGHT
#else
#define ADC_HW_CHANNELS 1
#define ADC_RECORD_CHANNELS LISA_AUDIO_CH_LEFT
#endif

#define ADC_RING_SIZE 4096

typedef enum {
    ADC_CLEANUP_IDLE = 0,
    ADC_CLEANUP_PENDING,
    ADC_CLEANUP_RELEASING,
} adc_cleanup_state_t;

struct adc_ctx {
    lisa_device_t *dev;
    int16_t *ring_buf;
    int ring_size;
    volatile int ring_head;
    volatile int ring_tail;
    lisa_mutex_t *lock;
    bool active;
    bool callback_registered;
    bool record_started;
    adc_cleanup_state_t cleanup_state;
    unsigned int callbacks_in_flight;
    acmf_card_capture_cb_t capture_cb;
    void *capture_arg;
};

static struct adc_ctx s_adc_ctx;

static void adc_release_resources(struct adc_ctx *c);
static void adc_audio_cb(const lisa_audio_event_t *event, void *user_data);

static void adc_release_resources(struct adc_ctx *c)
{
    if (__atomic_load_n(&c->record_started, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&c->callback_registered, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&c->callbacks_in_flight, __ATOMIC_ACQUIRE) != 0) {
        __atomic_store_n(&c->cleanup_state, ADC_CLEANUP_PENDING,
                         __ATOMIC_RELEASE);
        return;
    }

    if (c->lock) {
        lisa_mutex_delete(c->lock);
        c->lock = NULL;
    }
    if (c->ring_buf) {
        lisa_mem_free(c->ring_buf);
        c->ring_buf = NULL;
    }
    c->ring_size = 0;
    __atomic_store_n(&c->ring_head, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&c->ring_tail, 0, __ATOMIC_RELEASE);
    c->dev = NULL;
    __atomic_store_n(&c->cleanup_state, ADC_CLEANUP_IDLE, __ATOMIC_RELEASE);
}

static void adc_request_cleanup(struct adc_ctx *c)
{
    int ret;
    adc_cleanup_state_t expected = ADC_CLEANUP_IDLE;

    __atomic_store_n(&c->active, false, __ATOMIC_RELEASE);
    (void)__atomic_compare_exchange_n(&c->cleanup_state, &expected,
                                      ADC_CLEANUP_PENDING, false,
                                      __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);

    /* record_stop() serializes with lisa_audio's dispatcher.  Do not wait for
     * it while an ADC callback may be blocked in an upper-layer lock held by
     * the close path.  The last callback completes cleanup from dispatcher
     * context, where record_stop() and unregister_callback() are re-entrant. */
    if (__atomic_load_n(&c->callbacks_in_flight, __ATOMIC_ACQUIRE) != 0) {
        return;
    }

    expected = ADC_CLEANUP_PENDING;
    if (!__atomic_compare_exchange_n(&c->cleanup_state, &expected,
                                     ADC_CLEANUP_RELEASING, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return;
    }

    if (__atomic_load_n(&c->record_started, __ATOMIC_ACQUIRE) && c->dev) {
        ret = lisa_audio_record_stop(c->dev);
        if (ret == LISA_DEVICE_OK) {
            __atomic_store_n(&c->record_started, false, __ATOMIC_RELEASE);
        } else {
            LISA_LOGE(TAG, "record stop failed: %d", ret);
        }
    }
    if (__atomic_load_n(&c->callback_registered, __ATOMIC_ACQUIRE) && c->dev) {
        ret = lisa_audio_unregister_callback(c->dev, adc_audio_cb);
        if (ret == LISA_DEVICE_OK) {
            __atomic_store_n(&c->callback_registered, false,
                             __ATOMIC_RELEASE);
        } else {
            LISA_LOGE(TAG, "unregister callback failed: %d", ret);
        }
    }

    adc_release_resources(c);
}

static void adc_audio_cb(const lisa_audio_event_t *event, void *user_data)
{
    struct adc_ctx *c = user_data;
    acmf_card_capture_cb_t capture_cb;
    void *capture_arg;

    /* lisa_audio_arcs dispatches record callbacks from audio_dispatch_thread.
     * ACMF capture also requires task context. Defensively drop any callback
     * delivered from an ISR before touching lifecycle or ring state. */
    if (xPortIsInsideInterrupt()) {
        return;
    }

    __atomic_add_fetch(&c->callbacks_in_flight, 1, __ATOMIC_ACQ_REL);
    if (!__atomic_load_n(&c->active, __ATOMIC_ACQUIRE) ||
        !event->record_buffer || event->record_samples == 0) {
        goto done;
    }

    if (!c->ring_buf || c->ring_size <= 0) {
        goto done;
    }

    const int16_t *src = (const int16_t *)event->record_buffer;
    int head = __atomic_load_n(&c->ring_head, __ATOMIC_RELAXED);
    int tail = __atomic_load_n(&c->ring_tail, __ATOMIC_ACQUIRE);

    /* lisa_audio has one callback producer. Readers are serialized by lock,
     * so release/acquire ring indices implement the SPSC handoff without an
     * ISR-unsafe mutex in the writer. */
    for (uint32_t i = 0; i < event->record_samples; i++) {
        int next = (head + 1) % c->ring_size;
        if (next == tail) {
            break;
        }
        c->ring_buf[head] = src[i];
        head = next;
    }
    __atomic_store_n(&c->ring_head, head, __ATOMIC_RELEASE);

    capture_cb = __atomic_load_n(&c->capture_cb, __ATOMIC_ACQUIRE);
    capture_arg = __atomic_load_n(&c->capture_arg, __ATOMIC_ACQUIRE);
    if (capture_cb) {
        acmf_card_capture_event_t cap_event = {
            .mic_data = src,
            .mic_samples = (int)event->record_samples,
            .echo_data = (event->echo_buffer) ? (const int16_t *)event->echo_buffer : NULL,
            .echo_samples = (int)event->echo_samples,
        };
        capture_cb(&cap_event, capture_arg);
    }

done:
    if (__atomic_sub_fetch(&c->callbacks_in_flight, 1, __ATOMIC_ACQ_REL) == 0 &&
        __atomic_load_n(&c->cleanup_state, __ATOMIC_ACQUIRE) ==
            ADC_CLEANUP_PENDING) {
        adc_request_cleanup(c);
    }
}

static inline int ring_available(const struct adc_ctx *c)
{
    int head = __atomic_load_n(&c->ring_head, __ATOMIC_ACQUIRE);
    int tail = __atomic_load_n(&c->ring_tail, __ATOMIC_RELAXED);
    int avail = head - tail;
    if (avail < 0) {
        avail += c->ring_size;
    }
    return avail;
}

static int ring_read(struct adc_ctx *c, int16_t *dst, int count)
{
    int avail = ring_available(c);
    if (count > avail) {
        count = avail;
    }
    int tail = __atomic_load_n(&c->ring_tail, __ATOMIC_RELAXED);
    for (int i = 0; i < count; i++) {
        dst[i] = c->ring_buf[tail];
        tail = (tail + 1) % c->ring_size;
    }
    __atomic_store_n(&c->ring_tail, tail, __ATOMIC_RELEASE);
    return count;
}

static int adc_open(void *ctx)
{
    struct adc_ctx *c = ctx;
    lisa_audio_record_config_t record_config = {
        .format = {
            .sample_rate = ADC_HW_RATE,
            .channels = ADC_RECORD_CHANNELS,
            .sample_bits = LISA_AUDIO_BIT_16,
        },
        .gain = {
            .analog_gain = ADC_MIC0_GAIN_ANALOG,
            .digital_gain = ADC_MIC0_GAIN_DIGITAL,
        },
        .enable_hpf = true,
        .differential_input = true,
    };
    lisa_audio_record_channel_gain_t channel_gain = {
        .left = {
            .analog_gain = ADC_MIC0_GAIN_ANALOG,
            .digital_gain = ADC_MIC0_GAIN_DIGITAL,
        },
        .right = {
            .analog_gain = ADC_MIC1_GAIN_ANALOG,
            .digital_gain = ADC_MIC1_GAIN_DIGITAL,
        },
    };
    lisa_audio_phase_compensation_t phase_compensation = {
        .record_skip_samples = 0,
        .echo_skip_samples = 0,
    };
    int ret;

    adc_cleanup_state_t cleanup_state =
        __atomic_load_n(&c->cleanup_state, __ATOMIC_ACQUIRE);
    if (cleanup_state == ADC_CLEANUP_RELEASING) {
        return -EBUSY;
    }
    if (cleanup_state == ADC_CLEANUP_PENDING) {
        adc_request_cleanup(c);
        cleanup_state = __atomic_load_n(&c->cleanup_state, __ATOMIC_ACQUIRE);
        if (cleanup_state != ADC_CLEANUP_IDLE) {
            return -EBUSY;
        }
    }
    if (c->dev || c->ring_buf || c->lock ||
        __atomic_load_n(&c->record_started, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&c->callback_registered, __ATOMIC_ACQUIRE)) {
        adc_request_cleanup(c);
        cleanup_state = __atomic_load_n(&c->cleanup_state, __ATOMIC_ACQUIRE);
        if (cleanup_state != ADC_CLEANUP_IDLE) {
            return -EBUSY;
        }
        if (c->dev || c->ring_buf || c->lock ||
            __atomic_load_n(&c->callbacks_in_flight, __ATOMIC_ACQUIRE) != 0) {
            return -EBUSY;
        }
    }

    c->dev = lisa_device_get("audio0");
    if (!c->dev) {
        LISA_LOGE(TAG, "failed to get audio0 device");
        return -ENODEV;
    }

    c->ring_size = ADC_RING_SIZE;
    c->ring_buf = lisa_mem_alloc(c->ring_size * sizeof(int16_t));
    if (!c->ring_buf) {
        LISA_LOGE(TAG, "failed to alloc ring buffer");
        c->dev = NULL;
        return -ENOMEM;
    }
    __atomic_store_n(&c->ring_head, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&c->ring_tail, 0, __ATOMIC_RELEASE);

    c->lock = lisa_mutex_create();
    if (!c->lock) {
        LISA_LOGE(TAG, "failed to create mutex");
        ret = -ENOMEM;
        goto fail;
    }

    ret = lisa_audio_record_config(c->dev, &record_config);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "record config failed: %d", ret);
        goto fail;
    }

    ret = lisa_audio_record_set_channel_gain(c->dev, &channel_gain);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "record channel gain failed: %d", ret);
        goto fail;
    }

    ret = lisa_audio_register_callback(c->dev, adc_audio_cb, c);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "register callback failed: %d", ret);
        goto fail;
    }
    __atomic_store_n(&c->callback_registered, true, __ATOMIC_RELEASE);

    ret = lisa_audio_record_start(c->dev);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "record start failed: %d", ret);
        goto fail;
    }
    __atomic_store_n(&c->record_started, true, __ATOMIC_RELEASE);

    ret = lisa_audio_set_phase_compensation(c->dev, &phase_compensation);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "phase compensation failed: %d", ret);
        goto fail;
    }

    __atomic_store_n(&c->active, true, __ATOMIC_RELEASE);

    LISA_LOGI(TAG, "opened");
    return 0;

fail:
    adc_request_cleanup(c);
    return ret;
}

static void adc_close(void *ctx)
{
    struct adc_ctx *c = ctx;
    adc_request_cleanup(c);
    if (__atomic_load_n(&c->cleanup_state, __ATOMIC_ACQUIRE) !=
        ADC_CLEANUP_IDLE) {
        LISA_LOGW(TAG, "cleanup pending");
    } else {
        LISA_LOGI(TAG, "record resources released");
    }
}

static int adc_read(void *ctx, int16_t *buf, int samples, int timeout_ms)
{
    struct adc_ctx *c = ctx;
    int ret;

    if (!__atomic_load_n(&c->active, __ATOMIC_ACQUIRE) || !c->ring_buf) {
        return -EINVAL;
    }
    ret = lisa_mutex_lock(c->lock, timeout_ms);
    if (ret != LISA_OK) {
        return ret;
    }
    int got = ring_read(c, buf, samples);
    ret = lisa_mutex_unlock(c->lock);
    return ret == LISA_OK ? got : ret;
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
    if (cb == NULL) {
        __atomic_store_n(&c->capture_cb, NULL, __ATOMIC_RELEASE);
        __atomic_store_n(&c->capture_arg, NULL, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&c->capture_arg, arg, __ATOMIC_RELEASE);
        __atomic_store_n(&c->capture_cb, cb, __ATOMIC_RELEASE);
    }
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
