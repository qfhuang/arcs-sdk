/**
 * Copyright (c) 2026, LISTENAI
 *
 * ACMF card adapter — I2S Slave RX/TX (input + output).
 * No resampling — handled by ACMF handle layer.
 */

#include "acmf.h"

#include <string.h>
#include <errno.h>

#include <lisa_device.h>
#include <lisa_i2s.h>

#define TAG "acmf_i2s"
#include <lisa_log.h>

#define I2S_HW_RATE          16000
#define I2S_HW_CHANNELS      1
#define I2S_HW_BITS          16
#define I2S_WRITE_TIMEOUT_MS 100

extern lisa_device_t *i2s_slave_get_device(void);

struct i2s_ctx {
    lisa_device_t *dev;
};

static struct i2s_ctx s_i2s_ctx;

static int i2s_open(void *ctx)
{
    struct i2s_ctx *c = ctx;
    c->dev = i2s_slave_get_device();
    if (!c->dev) {
        LISA_LOGE(TAG, "failed to get I2S slave device");
        return -ENODEV;
    }
    LISA_LOGI(TAG, "opened");
    return 0;
}

static void i2s_close(void *ctx)
{
    struct i2s_ctx *c = ctx;
    c->dev = NULL;
    LISA_LOGI(TAG, "closed");
}

static int i2s_write(void *ctx, const int16_t *data, int samples)
{
    struct i2s_ctx *c = ctx;
    if (!c->dev) return -EINVAL;

    uint32_t bytes = (uint32_t)samples * sizeof(int16_t);
    uint32_t cnt = (bytes + sizeof(uint32_t) - 1) / sizeof(uint32_t);
    int ret = lisa_i2s_write(c->dev, (uint32_t *)data, cnt, I2S_WRITE_TIMEOUT_MS);
    return (ret == 0) ? samples : ret;
}

static int i2s_read(void *ctx, int16_t *buf, int samples, int timeout_ms)
{
    struct i2s_ctx *c = ctx;
    if (!c->dev) return -EINVAL;

    uint8_t *dma_buf = NULL;
    uint32_t dma_len = 0;
    int ret = lisa_i2s_read(c->dev, &dma_buf, &dma_len, (uint32_t)timeout_ms);
    if (ret != 0 || dma_buf == NULL || dma_len == 0) {
        return (ret != 0) ? ret : 0;
    }

    int raw_samples = (int)(dma_len / sizeof(int16_t));
    int to_copy = (raw_samples < samples) ? raw_samples : samples;
    memcpy(buf, dma_buf, to_copy * sizeof(int16_t));
    return to_copy;
}

static int i2s_get_hw_config(void *ctx, acmf_hw_config_t *cfg)
{
    (void)ctx;
    cfg->sample_rate = I2S_HW_RATE;
    cfg->channels = I2S_HW_CHANNELS;
    cfg->bits_per_sample = I2S_HW_BITS;
    return 0;
}

static const acmf_ops_t s_i2s_ops = {
    .open = i2s_open,
    .close = i2s_close,
    .write = i2s_write,
    .read = i2s_read,
    .get_hw_config = i2s_get_hw_config,
};

acmf_card_t *acmf_card_i2s_init(void)
{
    memset(&s_i2s_ctx, 0, sizeof(s_i2s_ctx));
    return acmf_card_register("i2s", ACMF_CAP_INPUT | ACMF_CAP_OUTPUT, 5, 5,
                              &s_i2s_ops, &s_i2s_ctx);
}
