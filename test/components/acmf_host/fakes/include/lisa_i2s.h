#ifndef FAKE_LISA_I2S_H
#define FAKE_LISA_I2S_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lisa_device.h"

#define FAKE_LISA_I2S_DATA_MAX_BYTES 16384U

typedef struct {
    unsigned int write_calls;
    unsigned int read_calls;
    uint32_t write_words;
    size_t write_bytes;
    uint32_t write_timeout_ms;
    uint8_t write_data[FAKE_LISA_I2S_DATA_MAX_BYTES];
    bool write_overflow;
    uint32_t read_timeout_ms;
} fake_lisa_i2s_snapshot_t;

int lisa_i2s_write(lisa_device_t *dev, uint32_t *data, uint32_t cnt,
                   uint32_t timeout_ms);
int lisa_i2s_read(lisa_device_t *dev, uint8_t **data, uint32_t *len,
                  uint32_t timeout_ms);

void fake_lisa_i2s_reset(void);
void fake_lisa_i2s_set_write_result(int result);
void fake_lisa_i2s_set_read_result(int result);
bool fake_lisa_i2s_set_dma(const void *data, size_t bytes);
void fake_lisa_i2s_set_dma_null(size_t bytes);
void fake_lisa_i2s_get_snapshot(fake_lisa_i2s_snapshot_t *snapshot);

#endif
