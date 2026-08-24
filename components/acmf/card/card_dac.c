/**
 * Copyright (c) 2026, LISTENAI
 *
 * ACMF card adapter — Internal DAC (output only).
 * Wraps lisa_audio play APIs by default. When CONFIG_ACMF_CARD_DAC_USE_TUNNER
 * is enabled, routes playback through the tunner audio engine instead.
 * Sample rate may be reconfigured at runtime via set_hw_config.
 */

#include "acmf.h"

#include <string.h>
#include <errno.h>
#include <stdbool.h>

#ifdef CONFIG_ACMF_CARD_DAC_USE_TUNNER
#include "tunner_audio_play.h"
#else
#include <lisa_device.h>
#include <lisa_audio.h>
#include <lisa_thread.h>
#endif

#define TAG "acmf_dac"
#include <lisa_log.h>

#define DAC_HW_RATE_DEFAULT 16000
#define DAC_HW_CHANNELS     1
#define DAC_HW_BITS         16
#define DAC_BUFFER_COUNT    12U
#define DAC_BUFFER_MS       16U
#define DAC_FADE_MAX_STEPS  10U
#define DAC_MUTE_DIGITAL    (-113)
#ifdef CONFIG_ACMF_CARD_DAC_GAIN_ANALOG
#define DAC_GAIN_ANALOG     CONFIG_ACMF_CARD_DAC_GAIN_ANALOG
#else
#define DAC_GAIN_ANALOG     6
#endif

#ifdef CONFIG_ACMF_CARD_DAC_GAIN_DIGITAL
#define DAC_GAIN_DIGITAL    CONFIG_ACMF_CARD_DAC_GAIN_DIGITAL
#else
#define DAC_GAIN_DIGITAL    (-20)
#endif

struct dac_ctx {
    uint32_t rate;
#ifdef CONFIG_ACMF_CARD_DAC_USE_TUNNER
    bool initialized;
    bool prepared;
    bool first_write_logged;
#else
    lisa_device_t *dev;
    bool playback_active;
    bool playback_started;
    bool fade_in_pending;
    uint32_t fade_in_ms;
#endif
};

static struct dac_ctx s_dac_ctx;

#ifndef CONFIG_ACMF_CARD_DAC_USE_TUNNER
static lisa_audio_rate_t dac_rate_to_lisa(uint32_t rate)
{
    switch (rate) {
    case 8000U:  return LISA_AUDIO_RATE_8K;
    case 16000U: return LISA_AUDIO_RATE_16K;
    case 24000U: return LISA_AUDIO_RATE_24K;
    case 32000U: return LISA_AUDIO_RATE_32K;
    case 48000U: return LISA_AUDIO_RATE_48K;
    case 96000U: return LISA_AUDIO_RATE_96K;
    default:     return LISA_AUDIO_RATE_16K;
    }
}

static uint16_t dac_buffer_samples(uint32_t rate)
{
    uint32_t samples = (rate * DAC_BUFFER_MS) / 1000U;

    if (samples == 0U) {
        samples = 1U;
    } else if (samples > 0xFFFFU) {
        samples = 0xFFFFU;
    }

    return (uint16_t)samples;
}

static int dac_prepare_lisa_audio(struct dac_ctx *c)
{
    lisa_audio_status_t status = LISA_AUDIO_STATUS_IDLE;
    lisa_audio_play_config_t play_config = {
        .format = {
            .sample_rate = dac_rate_to_lisa(c->rate),
            .channels = LISA_AUDIO_CH_LEFT,
            .sample_bits = LISA_AUDIO_BIT_16,
        },
        .gain = {
            .analog_gain = DAC_GAIN_ANALOG,
            .digital_gain = DAC_GAIN_DIGITAL,
        },
        .buffer_count = DAC_BUFFER_COUNT,
        .buffer_samples = dac_buffer_samples(c->rate),
    };
    int ret;

    ret = lisa_audio_ioctl(c->dev, LISA_AUDIO_IOCTL_PLAY_GET_STATUS, &status);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "get play status failed: %d", ret);
        return ret;
    }

    if (status != LISA_AUDIO_STATUS_IDLE) {
        LISA_LOGI(TAG, "reuse running lisa_audio playback, status=%d", status);
        c->playback_active = true;
        return 0;
    }

    ret = lisa_audio_play_config(c->dev, &play_config);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(TAG, "play config failed: %d", ret);
        return ret;
    }

    /* Do not start the physical stream here. The ACMF DAC card is also used
     * as the wakeup echo-reference owner; starting it before any real PCM
     * arrives can leave the shared DAC running on its zero-fill path. */
    c->playback_active = false;
    c->playback_started = false;
    return 0;
}

static int dac_set_digital_gain(struct dac_ctx *c, int8_t digital_gain)
{
    lisa_audio_gain_t gain = {
        .analog_gain = DAC_GAIN_ANALOG,
        .digital_gain = digital_gain,
    };

    return lisa_audio_play_set_gain(c->dev, &gain);
}

static void dac_ramp_digital_gain(struct dac_ctx *c, int8_t start_gain,
                                  int8_t end_gain, uint32_t fade_ms,
                                  const char *direction)
{
    uint32_t steps;
    uint32_t step_ms;

    if (c == NULL || c->dev == NULL || fade_ms == 0U) {
        return;
    }

    steps = fade_ms < DAC_FADE_MAX_STEPS ? fade_ms : DAC_FADE_MAX_STEPS;
    if (steps == 0U) {
        steps = 1U;
    }
    step_ms = fade_ms / steps;
    if (step_ms == 0U) {
        step_ms = 1U;
    }

    for (uint32_t step = 1U; step <= steps; ++step) {
        int32_t delta = (int32_t)end_gain - (int32_t)start_gain;
        int8_t gain = (int8_t)((int32_t)start_gain +
                (delta * (int32_t)step) / (int32_t)steps);
        int ret = dac_set_digital_gain(c, gain);

        if (ret != LISA_DEVICE_OK) {
            LISA_LOGW(TAG, "fade-%s gain failed: step=%u ret=%d",
                      direction, (unsigned int)step, ret);
        }
        lisa_thread_mdelay(step_ms);
    }
}
#endif

static int dac_open(void *ctx)
{
    struct dac_ctx *c = ctx;

    if (c->rate == 0) {
        c->rate = DAC_HW_RATE_DEFAULT;
    }

#ifdef CONFIG_ACMF_CARD_DAC_USE_TUNNER
    if (!c->initialized) {
        int ret = tunner_audio_play_init();
        if (ret) {
            LISA_LOGE(TAG, "tunner_audio_play_init failed: %d", ret);
            return ret;
        }
        c->initialized = true;
    }
    c->prepared = false;
    c->first_write_logged = false;
    LISA_LOGI(TAG, "opened (tunner deferred) %uHz", c->rate);
#else
    c->dev = lisa_device_get("audio0");
    if (!c->dev) {
        LISA_LOGE(TAG, "failed to get audio0 device");
        return -ENODEV;
    }
    int ret = dac_prepare_lisa_audio(c);
    if (ret != 0) {
        c->dev = NULL;
        return ret;
    }
    c->fade_in_pending = false;
    c->fade_in_ms = 0U;
    LISA_LOGI(TAG, "opened (lisa_audio) %uHz", c->rate);
#endif
    return 0;
}

static void dac_close(void *ctx)
{
    struct dac_ctx *c = ctx;

#ifdef CONFIG_ACMF_CARD_DAC_USE_TUNNER
    if (c->initialized) {
        if (c->prepared) {
            (void)tunner_audio_play_drain(1000);
        }
        int stop_ret = tunner_audio_play_stop_sync();
        if (stop_ret != 0) {
            LISA_LOGE(TAG, "tunner sync stop on close failed: %d", stop_ret);
        }
        c->prepared = false;
    }
#else
    if (c->playback_started && c->dev) {
        lisa_audio_play_stop(c->dev);
        c->playback_started = false;
    }
    c->playback_active = false;
    c->fade_in_pending = false;
    c->fade_in_ms = 0U;
    c->dev = NULL;
#endif
    LISA_LOGI(TAG, "closed");
}

static void dac_deinit(void *ctx)
{
#ifdef CONFIG_ACMF_CARD_DAC_USE_TUNNER
    struct dac_ctx *c = ctx;

    if (c->initialized) {
        tunner_audio_play_deinit();
        c->initialized = false;
    }
    c->prepared = false;
    c->first_write_logged = false;
#else
    (void)ctx;
#endif
}

static int dac_write(void *ctx, const int16_t *data, int samples)
{
    struct dac_ctx *c = ctx;
    int ret;

#ifdef CONFIG_ACMF_CARD_DAC_USE_TUNNER
    if (!c->initialized) return -EINVAL;
    if (!c->first_write_logged) {
        LISA_LOGI(TAG, "first PCM write: samples=%d rate=%u",
                  samples, c->rate);
    }
    if (!c->prepared) {
        ret = tunner_audio_direct_prepare(c->rate);
        if (ret != 0) {
            LISA_LOGE(TAG, "tunner prepare on first write failed: %d", ret);
            return ret;
        }
        c->prepared = true;
        LISA_LOGI(TAG, "tunner prepared on first PCM write: rate=%u", c->rate);
    }
    ret = tunner_audio_direct_write(data, (uint32_t)samples * sizeof(int16_t),
                                    c->rate);
    if (ret < 0) {
        LISA_LOGE(TAG, "tunner write failed: ret=%d samples=%d rate=%u",
                  ret, samples, c->rate);
    } else if (!c->first_write_logged) {
        LISA_LOGI(TAG, "first tunner write accepted: bytes=%u ret=%d",
                  (unsigned)((uint32_t)samples * sizeof(int16_t)), ret);
    }
    c->first_write_logged = true;
    if (ret < 0) {
        return ret;
    }
    if ((ret % (int)sizeof(int16_t)) != 0) {
        LISA_LOGW(TAG, "tunner write returned partial sample: bytes=%d", ret);
    }
    return ret / (int)sizeof(int16_t);
#else
    if (!c->dev) return -EINVAL;
    if (!c->playback_active) {
        if (c->fade_in_pending) {
            (void)dac_set_digital_gain(c, DAC_MUTE_DIGITAL);
        }
        ret = lisa_audio_play_start(c->dev);
        if (ret != LISA_DEVICE_OK) {
            LISA_LOGE(TAG, "play start failed on first write: %d", ret);
            return ret;
        }
        c->playback_active = true;
        c->playback_started = true;
    }
    ret = lisa_audio_play_write(c->dev, data, (uint32_t)samples);
    if (ret < 0) {
        LISA_LOGE(TAG, "lisa_audio_play_write failed: ret=%d samples=%d rate=%u",
                  ret, samples, c->rate);
    }
    if (ret >= 0 && c->fade_in_pending) {
        dac_ramp_digital_gain(c, DAC_MUTE_DIGITAL, DAC_GAIN_DIGITAL,
                              c->fade_in_ms, "in");
        c->fade_in_pending = false;
        c->fade_in_ms = 0U;
    }
    return ret;
#endif
}

static int dac_reset_output(void *ctx, uint32_t fade_ms)
{
    struct dac_ctx *c = ctx;
    int ret = 0;

#ifdef CONFIG_ACMF_CARD_DAC_USE_TUNNER
    if (c->prepared) {
        ret = tunner_audio_play_reset_for_seek(fade_ms);
        if (ret == 0) {
            c->prepared = false;
            c->first_write_logged = false;
        }
    }
#else
    if (c->playback_started && c->dev) {
        if (fade_ms > 0U) {
            dac_ramp_digital_gain(c, DAC_GAIN_DIGITAL, DAC_MUTE_DIGITAL,
                                  fade_ms, "out");
        }
        ret = lisa_audio_play_stop(c->dev);
        if (ret == LISA_DEVICE_OK) {
            c->playback_started = false;
            c->playback_active = false;
            c->fade_in_pending = fade_ms > 0U;
            c->fade_in_ms = fade_ms;
        } else if (fade_ms > 0U) {
            /* Keep a still-running stream audible if stop failed. */
            (void)dac_set_digital_gain(c, DAC_GAIN_DIGITAL);
        }
    }
#endif
    return ret;
}

static int dac_get_hw_config(void *ctx, acmf_hw_config_t *cfg)
{
    struct dac_ctx *c = ctx;
    cfg->sample_rate = c->rate ? c->rate : DAC_HW_RATE_DEFAULT;
    cfg->channels = DAC_HW_CHANNELS;
    cfg->bits_per_sample = DAC_HW_BITS;
    return 0;
}

static int dac_set_hw_config(void *ctx, const acmf_hw_config_t *cfg)
{
    struct dac_ctx *c = ctx;

    if (cfg->channels != DAC_HW_CHANNELS || cfg->bits_per_sample != DAC_HW_BITS) {
        LISA_LOGW(TAG, "set_hw_config: unsupported ch=%u bits=%u",
                  cfg->channels, cfg->bits_per_sample);
        return -EINVAL;
    }

    if (cfg->sample_rate == 0 || c->rate == cfg->sample_rate) {
        return 0;
    }

#ifdef CONFIG_ACMF_CARD_DAC_USE_TUNNER
    if (!tunner_audio_play_supports_sample_rate(cfg->sample_rate)) {
        LISA_LOGW(TAG, "set_hw_config: unsupported rate=%u",
                  cfg->sample_rate);
        return -ENOTSUP;
    }
    if (c->prepared) {
        (void)tunner_audio_play_drain(200);
        int stop_ret = tunner_audio_play_stop_sync();

        if (stop_ret != 0) {
            LISA_LOGE(TAG, "tunner sync stop before rate change failed: %d", stop_ret);
            return stop_ret;
        }
        c->prepared = false;
    }
    c->rate = cfg->sample_rate;
    LISA_LOGI(TAG, "hw rate set to %uHz", c->rate);
    return 0;
#else
    /* lisa_audio backend: rate is fixed at device level. */
    (void)cfg;
    return -ENOTSUP;
#endif
}

static const acmf_ops_t s_dac_ops = {
    .open = dac_open,
    .close = dac_close,
    .deinit = dac_deinit,
    .write = dac_write,
    .reset_output = dac_reset_output,
    .get_hw_config = dac_get_hw_config,
    .set_hw_config = dac_set_hw_config,
};

acmf_card_t *acmf_card_dac_init(void)
{
    memset(&s_dac_ctx, 0, sizeof(s_dac_ctx));
    s_dac_ctx.rate = DAC_HW_RATE_DEFAULT;
    return acmf_card_register("dac", ACMF_CAP_OUTPUT, 0, 10, &s_dac_ops, &s_dac_ctx);
}
