#ifndef ACMF_HOST_ACOMP_TUNER_H
#define ACMF_HOST_ACOMP_TUNER_H

#include <stdint.h>

/*
 * Host ABI mirror of components/acomp/tuner/acomp_tuner.h. Keep public types,
 * constants and prototypes aligned with production; this include root is added
 * only to acmf_tuner_host_tests so other host suites cannot shadow production.
 */

#ifdef __cplusplus
extern "C" {
#endif

#ifndef BIT
#define BIT(x) (1U << (x))
#endif

#define TUNER_CB_EVENT_STATUS BIT(0)
#define TUNER_CB_EVENT_STREAM_UPDATE BIT(1)

typedef enum {
    ACOMP_STREAM_DIRECTION_M2R = 0,
    ACOMP_STREAM_DIRECTION_R2M,
} acomp_stream_direction_e;

typedef struct {
    const char *cname;
    acomp_stream_direction_e direction;
    uint32_t index;
    uint32_t buffer_size;
    uint32_t num_descs;
    uint32_t kick_policy;
} acomp_stream_chn_create_desc_t;

typedef void (*tuner_event_cb_t)(uint32_t event, void *event_data,
                                 uint32_t event_data_len, void *priv);

int acomp_tuner_init(void);
int acomp_tuner_start(void);
int acomp_tuner_stop(void);
int acomp_tuner_cleanup(void);
int acomp_tuner_enable(uint8_t en);
int acomp_tuner_set_samplerate(float sr);
int acomp_tuner_set_param(void *param, uint32_t len);
int acomp_tuner_set_limiter(void *param, uint32_t len);
int acomp_tuner_set_volume(float vol);
int acomp_tuner_add_callback(uint32_t events, tuner_event_cb_t cb, void *priv);
int acomp_tuner_remove_callback(tuner_event_cb_t cb);
int acomp_tuner_stream_ch_enable(int chn,
                                 acomp_stream_chn_create_desc_t *desc);
int acomp_tuner_stream_ch_disable(int chn);
void *acomp_tuner_stream_tx_buffer_alloc(int chn, uint32_t *len,
                                         uint16_t *desc_idx);
int acomp_tuner_stream_tx_buffer_submit(int chn, void *buffer, uint32_t len,
                                        uint16_t desc_idx);
int acomp_tuner_stream_kick(int chn);
void *acomp_tuner_stream_rx_buffer_get(int chn, uint32_t *len,
                                       uint16_t *desc_idx);
int acomp_tuner_stream_rx_buffer_release(int chn, uint16_t desc_idx,
                                         uint32_t len, void *buffer);

#ifdef __cplusplus
}
#endif

#endif
