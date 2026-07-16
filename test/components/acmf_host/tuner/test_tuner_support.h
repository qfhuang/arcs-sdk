#ifndef ACMF_HOST_TEST_TUNER_SUPPORT_H
#define ACMF_HOST_TEST_TUNER_SUPPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "fake_acomp_tuner.h"

void tuner_test_reset_fakes(void);
bool tuner_test_shutdown_production(void);
bool tuner_test_runtime_model_is_clean(void);
bool tuner_test_wait_for_acomp_calls(fake_acomp_tuner_operation_t operation,
                                     unsigned calls, uint32_t timeout_ms);
bool tuner_test_wait_for_audio_writes(unsigned calls, uint32_t timeout_ms);
bool tuner_test_wait_for_audio_stops(unsigned calls, uint32_t timeout_ms);
void tuner_test_wake_worker(void);

#endif
