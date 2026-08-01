#ifndef FAKE_CARD_H
#define FAKE_CARD_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "acmf.h"

#define FAKE_CARD_NAME_MAX 32
#define FAKE_CARD_READ_SAMPLES_MAX 4096
#define FAKE_CARD_WRITE_SAMPLES_MAX 8192
#define FAKE_CARD_READ_RESULTS_MAX 8
#define FAKE_CARD_RESULT_AUTO INT_MIN
#define FAKE_CARD_REGISTRY_MAX 32
#define FAKE_CARD_CALLBACK_WATCHDOG_MS 5000U

/* State is private to fake_card.c; the object address identifies one card. */
typedef struct {
    unsigned char opaque;
} fake_card_t;

typedef void (*fake_card_registration_hook_t)(void *ctx);

typedef enum {
    FAKE_CARD_OPEN_RESULT,
    FAKE_CARD_READ_RESULT,
    FAKE_CARD_WRITE_RESULT,
    FAKE_CARD_GET_HW_CONFIG_RESULT,
    FAKE_CARD_SET_HW_CONFIG_RESULT,
    FAKE_CARD_SET_CAPTURE_CB_RESULT,
} fake_card_result_t;

typedef struct {
    char name[FAKE_CARD_NAME_MAX];
    acmf_cap_t caps;
    acmf_hw_config_t hw_config;
    acmf_hw_config_t last_set_hw_config;
    int open_result;
    int read_result;
    int write_result;
    int get_hw_config_result;
    int set_hw_config_result;
    int set_capture_cb_result;
    int read_data_samples;
    int read_data_offset;
    int written_samples;
    bool write_overflow;
    int open_calls;
    int close_calls;
    int read_calls;
    int write_calls;
    int get_hw_config_calls;
    int set_hw_config_calls;
    int set_capture_cb_calls;
    int capture_injections;
    int last_read_samples;
    int last_read_timeout_ms;
    int last_write_samples;
    bool capture_registered;
    size_t capture_callbacks_in_flight;
    bool registration_in_flight;
    uint64_t generation;
    acmf_card_t *registered_card;
} fake_card_snapshot_t;

/* Reset is for an unregistered owner; after registration, unregister then deinit. */
bool fake_card_try_reset(fake_card_t *card, const char *name, acmf_cap_t caps,
                         uint32_t rate, uint8_t channels);
void fake_card_reset(fake_card_t *card, const char *name, acmf_cap_t caps,
                     uint32_t rate, uint8_t channels);
bool fake_card_deinit(fake_card_t *card);
bool fake_card_wait_callbacks_idle(fake_card_t *card, uint32_t timeout_ms);
/* Hooks may return, be cancelled, or call pthread_exit; they must not longjmp. */
bool fake_card_set_registration_hook(fake_card_t *card,
                                     fake_card_registration_hook_t hook,
                                     void *ctx);
acmf_card_t *fake_card_register(fake_card_t *card, int input_priority,
                                int output_priority);

/* Configuration and observation remain synchronized while I/O is active. */
bool fake_card_set_result(fake_card_t *card, fake_card_result_t operation,
                          int result);
int fake_card_set_read_data(fake_card_t *card, const int16_t *data,
                            int samples);
bool fake_card_set_read_results(fake_card_t *card, const int *results,
                                int count);
bool fake_card_set_hw_config(fake_card_t *card,
                             const acmf_hw_config_t *config);
bool fake_card_get_snapshot(fake_card_t *card, fake_card_snapshot_t *snapshot);
int fake_card_copy_written(fake_card_t *card, int16_t *data, int capacity);

void fake_card_inject_capture(fake_card_t *card, const int16_t *mic,
                              int mic_samples, const int16_t *echo,
                              int echo_samples);

#endif
