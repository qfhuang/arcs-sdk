#ifndef FAKE_TUNNER_API_H
#define FAKE_TUNNER_API_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FAKE_TUNNER_HISTORY_MAX 64U
#define FAKE_TUNNER_WRITE_DATA_MAX 256U

typedef enum {
    FAKE_TUNNER_OP_INIT = 1,
    FAKE_TUNNER_OP_PREPARE,
    FAKE_TUNNER_OP_WRITE,
    FAKE_TUNNER_OP_DRAIN,
    FAKE_TUNNER_OP_STOP,
    FAKE_TUNNER_OP_RESET_FOR_SEEK,
    FAKE_TUNNER_OP_DEINIT,
} fake_tunner_op_t;

typedef struct {
    fake_tunner_op_t op;
    uint32_t arg0;
    uint32_t arg1;
} fake_tunner_call_t;

typedef struct {
    unsigned int init_calls;
    unsigned int prepare_calls;
    unsigned int write_calls;
    unsigned int drain_calls;
    unsigned int stop_calls;
    unsigned int reset_for_seek_calls;
    unsigned int deinit_calls;
    unsigned int write_auto_recovery_calls;
    unsigned int rejected_write_calls;
    uint32_t last_prepare_rate;
    uint32_t last_write_bytes;
    uint32_t last_write_rate;
    uint32_t last_drain_timeout_ms;
    uint32_t last_reset_fade_ms;
    uint32_t prepared_rate;
    uint8_t write_data[FAKE_TUNNER_WRITE_DATA_MAX];
    size_t write_data_size;
    bool write_overflow;
    bool initialized;
    bool prepared;
    fake_tunner_call_t history[FAKE_TUNNER_HISTORY_MAX];
    size_t history_count;
    bool history_overflow;
} fake_tunner_snapshot_t;

void fake_tunner_reset(void);
void fake_tunner_get_snapshot(fake_tunner_snapshot_t *snapshot);
void fake_tunner_set_init_result(int result);
void fake_tunner_set_prepare_result(int result);
void fake_tunner_set_write_result(int result);
void fake_tunner_set_drain_result(int result);
void fake_tunner_set_stop_result(int result);

#endif
