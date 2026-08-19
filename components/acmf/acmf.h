#ifndef ACMF_H
#define ACMF_H

#include "acmf_types.h"

/* ================================================================== */
/*  Framework -- init / global callback                               */
/* ================================================================== */

int acmf_init(void);

int acmf_on_caps_changed(acmf_caps_changed_cb_t cb);

/* ================================================================== */
/*  Card -- register / unregister / query                             */
/* ================================================================== */

acmf_card_t *acmf_card_register(const char *name, acmf_cap_t caps,
                              int input_priority, int output_priority,
                              const acmf_ops_t *ops, void *ctx);
int acmf_card_unregister(acmf_card_t *card);

acmf_card_t *acmf_card_find(const char *name);
int acmf_card_list(acmf_card_t **cards, int max_count);
const char *acmf_card_get_name(acmf_card_t *card);
acmf_cap_t acmf_card_get_caps(acmf_card_t *card);

/* All transaction callbacks run with ACMF's registry lock held, after the
 * card and every attached handle have been verified to have no active I/O.
 * prepare stages a driver configuration for the target caps; commit publishes
 * it after every handle rebuild succeeds; abort restores the previous driver
 * configuration before ACMF rebuilds every handle back to its old state. */
typedef int (*acmf_card_caps_prepare_cb_t)(void *ctx);
typedef void (*acmf_card_caps_commit_cb_t)(void *ctx);
typedef void (*acmf_card_caps_abort_cb_t)(void *ctx);

int acmf_card_update_caps(acmf_card_t *card, acmf_cap_t new_caps);
int acmf_card_update_caps_transaction(
    acmf_card_t *card, acmf_cap_t new_caps,
    acmf_card_caps_prepare_cb_t prepare,
    acmf_card_caps_commit_cb_t commit,
    acmf_card_caps_abort_cb_t abort,
    void *ctx);

int acmf_card_set_priority(const char *names[], int count, bool is_input);

/* ================================================================== */
/*  Handle -- open / close / I/O                                      */
/* ================================================================== */

/**
 * Open a handle to a named card (or ACMF_DEFAULT for auto-selection).
 * @param name       Card name or ACMF_DEFAULT
 * @param caps       Required capabilities (ACMF_CAP_INPUT/OUTPUT)
 * @param fmt        Desired audio format for this handle
 * @return           Handle pointer, or NULL on failure
 */
acmf_handle_t *acmf_handle_open(const char *name, acmf_cap_t caps,
                                const acmf_config_t *fmt);

int acmf_handle_close(acmf_handle_t *handle);
const char *acmf_handle_get_card_name(acmf_handle_t *handle);
int acmf_handle_get_hw_config(acmf_handle_t *handle, acmf_hw_config_t *cfg);

/**
 * Request the underlying card to switch its hardware configuration.
 * If the card supports it, the resampler is rebuilt to match the new
 * hw rate. Returns -ENOTSUP if the card driver does not implement
 * set_hw_config, or a card-specific error otherwise.
 */
int acmf_handle_set_hw_config(acmf_handle_t *handle, const acmf_hw_config_t *cfg);

/**
 * End the current output stream at a discontinuity and discard queued audio.
 * The handle remains open and may accept a new stream after this call.
 */
int acmf_handle_reset_output(acmf_handle_t *handle, uint32_t fade_ms);

/**
 * Write audio data through a handle (resampled to hw rate if needed).
 * @return hardware/output samples accepted, 0 when conversion buffered the
 *         input without producing hardware samples, or a negative errno.
 *         This return value is not an input-buffer offset when conversion is
 *         enabled; use acmf_handle_write_frame() for frame callbacks.
 */
int acmf_handle_write(acmf_handle_t *handle, const int16_t *data, int samples);

/**
 * Write one complete application frame.  Conversion and card-side partial
 * writes are handled internally; a non-negative result means the complete
 * input frame was accepted (it may still be buffered by the resampler).
 */
int acmf_handle_write_frame(acmf_handle_t *handle, const int16_t *data,
                            int samples);

/**
 * Write one complete application frame, retrying literal zero-length card
 * writes until the timeout expires. The retry window starts with the first
 * literal zero; partial positive writes do not reset it. A zero timeout is
 * non-blocking and a timeout returns -EAGAIN.
 * @return 0 when the complete input frame was accepted (it may still be
 *         buffered by the resampler), or a negative errno.
 */
int acmf_handle_write_frame_timeout(acmf_handle_t *handle,
                                    const int16_t *data,
                                    int samples,
                                    uint32_t timeout_ms);

/**
 * Read audio data through a handle (resampled from hw rate if needed).
 */
int acmf_handle_read(acmf_handle_t *handle, int16_t *buf, int samples,
                     int timeout_ms);

/**
 * Register a capture callback on a handle.
 * Data is resampled from hw rate to handle's format before delivery.
 */
int acmf_handle_capture_register(acmf_handle_t *handle, acmf_capture_cb_t cb,
                                 void *user_data);
int acmf_handle_capture_unregister(acmf_handle_t *handle);

/* ================================================================== */
/*  Loopback                                                          */
/* ================================================================== */

int acmf_loopback_start(acmf_handle_t *input,
                       acmf_handle_t **outputs, int count);
int acmf_loopback_stop(void);
bool acmf_loopback_active(void);

/* ================================================================== */
/*  Built-in card adapters                                            */
/* ================================================================== */

#if defined(CONFIG_ACMF_CARD_DAC)
acmf_card_t *acmf_card_dac_init(void);
#endif
#if defined(CONFIG_ACMF_CARD_ADC)
acmf_card_t *acmf_card_adc_init(void);
#endif
#if defined(CONFIG_ACMF_CARD_I2S)
acmf_card_t *acmf_card_i2s_init(void);
#endif
/* BT card: managed dynamically via acmf_bt.h register/unregister */

#endif /* ACMF_H */
