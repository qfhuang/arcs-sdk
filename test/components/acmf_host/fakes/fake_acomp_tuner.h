#ifndef ACMF_HOST_FAKE_ACOMP_TUNER_H
#define ACMF_HOST_FAKE_ACOMP_TUNER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "tuner/acomp_tuner.h"

#define FAKE_ACOMP_CALL_HISTORY_MAX 128U
#define FAKE_ACOMP_PARAM_SNAPSHOT_MAX 512U
#define FAKE_ACOMP_BUFFER_SNAPSHOT_MAX 8192U

typedef enum {
    FAKE_ACOMP_OP_INIT = 0,
    FAKE_ACOMP_OP_START,
    FAKE_ACOMP_OP_STOP,
    FAKE_ACOMP_OP_CLEANUP,
    FAKE_ACOMP_OP_ENABLE,
    FAKE_ACOMP_OP_SET_SAMPLERATE,
    FAKE_ACOMP_OP_SET_PARAM,
    FAKE_ACOMP_OP_SET_LIMITER,
    FAKE_ACOMP_OP_SET_VOLUME,
    FAKE_ACOMP_OP_ADD_CALLBACK,
    FAKE_ACOMP_OP_REMOVE_CALLBACK,
    FAKE_ACOMP_OP_STREAM_ENABLE,
    FAKE_ACOMP_OP_STREAM_DISABLE,
    FAKE_ACOMP_OP_TX_ALLOC,
    FAKE_ACOMP_OP_TX_SUBMIT,
    FAKE_ACOMP_OP_STREAM_KICK,
    FAKE_ACOMP_OP_RX_GET,
    FAKE_ACOMP_OP_RX_RELEASE,
    FAKE_ACOMP_OP_COUNT,
} fake_acomp_tuner_operation_t;

typedef struct {
    fake_acomp_tuner_operation_t ordered_calls[FAKE_ACOMP_CALL_HISTORY_MAX];
    size_t ordered_call_count;
    unsigned call_count[FAKE_ACOMP_OP_COUNT];
    uint8_t last_enable;
    float last_samplerate;
    float last_volume;
    uint8_t last_param[FAKE_ACOMP_PARAM_SNAPSHOT_MAX];
    uint32_t last_param_length;
    const void *last_param_pointer;
    uint32_t last_callback_events;
    tuner_event_cb_t last_callback;
    void *last_callback_priv;
    tuner_event_cb_t last_removed_callback;
    int last_stream_channel;
    acomp_stream_chn_create_desc_t last_stream_desc;
    char last_stream_name[64];
    int last_tx_alloc_channel;
    int last_tx_channel;
    const void *last_tx_buffer;
    uint16_t last_tx_descriptor;
    uint32_t last_tx_length;
    uint8_t last_tx_data[FAKE_ACOMP_BUFFER_SNAPSHOT_MAX];
    int last_rx_get_channel;
    int last_rx_channel;
    const void *last_rx_buffer;
    uint16_t last_rx_descriptor;
    uint32_t last_rx_length;
    size_t outstanding_tx_buffers;
    size_t queued_rx_buffers;
    size_t checked_out_rx_buffers;
    unsigned duplicate_rx_releases;
    unsigned duplicate_tx_submissions;
    unsigned invalid_tx_submissions;
    size_t registered_callbacks;
} fake_acomp_tuner_state_t;

void fake_acomp_tuner_reset(void);
void fake_acomp_tuner_force_cleanup(void);
size_t fake_acomp_tuner_release_abandoned_buffers(void);
void fake_acomp_tuner_set_result(fake_acomp_tuner_operation_t operation,
                                 int result);
void fake_acomp_tuner_fail_on_call(fake_acomp_tuner_operation_t operation,
                                   unsigned nth_call, int result);
void fake_acomp_tuner_set_tx_buffer_size(uint32_t size);
void fake_acomp_tuner_get_state(fake_acomp_tuner_state_t *state);
bool fake_acomp_tuner_inject_event(uint32_t event, void *event_data,
                                   uint32_t event_data_len);
bool fake_acomp_tuner_inject_rx(int channel, const void *data, uint32_t length,
                                uint16_t descriptor);

#endif
