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

/* Invoked from task context only (never ISR).  The callback runs under the
 * global ACMF mutex and must not synchronously call ACMF APIs or unregister/
 * close its handle.  Card adapters may retain ISR-originated audio for
 * acmf_handle_read() while skipping capture callbacks; consumers that require
 * every frame must use task-context reads. */
typedef void (*acmf_card_capture_cb_t)(const acmf_card_capture_event_t *event, void *ctx);

/* Capture event delivered to user callbacks */
typedef struct acmf_capture_event {
    const int16_t *mic_data;
    int mic_samples;
    const int16_t *echo_data;
    int echo_samples;
} acmf_capture_event_t;

/* User-level capture callback (registered per handle) */
/* Invoked from task context only (never ISR).  The callback runs under the
 * global ACMF mutex and must not synchronously call ACMF APIs or unregister/
 * close its handle.  ISR-originated card events may be omitted; consumers
 * that require every frame must use acmf_handle_read() from task context. */
typedef void (*acmf_capture_cb_t)(const acmf_capture_event_t *event, void *user_data);

/* ================================================================== */
/*  Card operations interface                                         */
/* ================================================================== */

/* Card operations execute while the global ACMF lock is held.  Drivers must
 * not synchronously re-enter ACMF APIs from an operation callback. */
typedef struct acmf_ops {
    int (*open)(void *ctx);
    void (*close)(void *ctx);
    /* Release card-lifetime resources when the card is unregistered. */
    void (*deinit)(void *ctx);
    int (*write)(void *ctx, const int16_t *data, int samples);
    int (*read)(void *ctx, int16_t *buf, int samples, int timeout_ms);
    int (*get_hw_config)(void *ctx, acmf_hw_config_t *cfg);
    int (*set_hw_config)(void *ctx, const acmf_hw_config_t *cfg);
    int (*set_capture_cb)(void *ctx, acmf_card_capture_cb_t cb, void *cb_ctx);
    int (*reset_output)(void *ctx, uint32_t fade_ms);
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
