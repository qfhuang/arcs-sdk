#ifndef ACMF_TYPES_H
#define ACMF_TYPES_H

#include <stdint.h>
#include <stdbool.h>

/* ================================================================== */
/*  Capability flags                                                  */
/* ================================================================== */

/* Card capability bitmask -- may change at runtime */
typedef enum {
    ACMF_CAP_INPUT  = (1 << 0),   /* can record / capture */
    ACMF_CAP_OUTPUT = (1 << 1),   /* can play / output */
} acmf_cap_t;

/* ================================================================== */
/*  Audio format / hardware config                                    */
/* ================================================================== */

/* Audio format requested by user when opening a handle */
typedef struct acmf_config {
    uint32_t sample_rate;
    uint8_t channels;
    uint8_t bits_per_sample;
} acmf_config_t;

/* Hardware configuration reported by the card driver */
typedef struct acmf_hw_config {
    uint32_t sample_rate;
    uint8_t channels;
    uint8_t bits_per_sample;
} acmf_hw_config_t;

/* ================================================================== */
/*  Callback types                                                    */
/* ================================================================== */

/* Driver -> framework capture callback (set via set_capture_cb) */
typedef struct acmf_card_capture_event {
    const int16_t *mic_data;
    int mic_samples;
    const int16_t *echo_data;
    int echo_samples;
} acmf_card_capture_event_t;

typedef void (*acmf_card_capture_cb_t)(const acmf_card_capture_event_t *event, void *ctx);

/* Capture event delivered to user callbacks */
typedef struct acmf_capture_event {
    const int16_t *mic_data;
    int mic_samples;
    const int16_t *echo_data;
    int echo_samples;
} acmf_capture_event_t;

/* User-level capture callback (registered per handle) */
typedef void (*acmf_capture_cb_t)(const acmf_capture_event_t *event, void *user_data);

/* ================================================================== */
/*  Card operations interface                                         */
/* ================================================================== */

typedef struct acmf_ops {
    int (*open)(void *ctx);
    void (*close)(void *ctx);
    int (*write)(void *ctx, const int16_t *data, int samples);
    int (*read)(void *ctx, int16_t *buf, int samples, int timeout_ms);
    int (*get_hw_config)(void *ctx, acmf_hw_config_t *cfg);
    int (*set_hw_config)(void *ctx, const acmf_hw_config_t *cfg);
    int (*set_capture_cb)(void *ctx, acmf_card_capture_cb_t cb, void *cb_ctx);
} acmf_ops_t;

/* ================================================================== */
/*  Forward declarations                                              */
/* ================================================================== */

/* Default card name (resolved by priority) */
#define ACMF_DEFAULT "default"

typedef struct acmf_card acmf_card_t;
typedef struct acmf_handle acmf_handle_t;

/* Card capability change callback */
typedef void (*acmf_caps_changed_cb_t)(acmf_card_t *card,
                                      acmf_cap_t old_caps,
                                      acmf_cap_t new_caps);

#endif /* ACMF_TYPES_H */
