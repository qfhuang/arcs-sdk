#ifndef ACMF_TEST_SUPPORT_H
#define ACMF_TEST_SUPPORT_H

#include <stdbool.h>
#include <stdint.h>

typedef bool (*acmf_test_predicate_t)(void *ctx);

bool acmf_test_wait_until(acmf_test_predicate_t predicate, void *ctx,
                          uint32_t timeout_ms);
void acmf_test_reset(void);
void acmf_test_assert_clean(void);

void run_acmf_core_tests(void);
void run_acmf_capture_tests(void);
void run_acmf_loopback_tests(void);
void run_audio_resample_tests(void);
void run_card_adc_tests(void);
void run_card_dac_tests(void);
void run_card_i2s_tests(void);
void run_card_bt_tests(void);
void run_acmf_bt_tests(void);
void run_card_dac_tuner_tests(void);
void run_tuner_lifecycle_tests(void);
void run_tuner_stream_tests(void);
void run_tuner_failure_tests(void);
void run_tuner_policy_tests(void);

#endif
