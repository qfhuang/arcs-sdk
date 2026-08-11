#ifndef TUNNER_AUDIO_OUTPUT_POLICY_H
#define TUNNER_AUDIO_OUTPUT_POLICY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline uint16_t tunner_audio_buffer_samples(uint32_t sample_rate,
                                                   uint32_t buffer_ms)
{
    uint64_t samples = ((uint64_t)sample_rate * buffer_ms) / 1000U;

    if (samples == 0U) {
        samples = 1U;
    } else if (samples > UINT16_MAX) {
        samples = UINT16_MAX;
    }

    return (uint16_t)samples;
}

static inline int8_t tunner_audio_fade_gain_db(int8_t start_db,
                                               int8_t mute_db,
                                               uint32_t step,
                                               uint32_t steps)
{
    if (steps == 0U || step >= steps) {
        return mute_db;
    }
    if (step == 0U) {
        return start_db;
    }

    int32_t delta = (int32_t)mute_db - (int32_t)start_db;
    return (int8_t)((int32_t)start_db +
                    (delta * (int32_t)step) / (int32_t)steps);
}

static inline size_t tunner_audio_output_flush_bytes(size_t buffered_bytes,
                                                     bool playback_started,
                                                     size_t prebuffer_bytes,
                                                     bool force_flush)
{
    if (buffered_bytes == 0U) {
        return 0U;
    }

    if (force_flush || playback_started || buffered_bytes >= prebuffer_bytes) {
        return buffered_bytes;
    }

    return 0U;
}

static inline size_t tunner_audio_output_flush_budget_bytes(size_t buffered_bytes,
                                                            bool playback_started,
                                                            size_t prebuffer_bytes,
                                                            size_t max_flush_bytes,
                                                            size_t flush_quantum_bytes,
                                                            bool force_flush,
                                                            bool flush_all)
{
    size_t flush_bytes = tunner_audio_output_flush_bytes(buffered_bytes,
                                                         playback_started,
                                                         prebuffer_bytes,
                                                         force_flush);

    if (flush_bytes == 0U) {
        return 0U;
    }

    if (flush_all || max_flush_bytes == 0U || flush_bytes <= max_flush_bytes) {
        /* keep current flush_bytes */
    } else {
        flush_bytes = max_flush_bytes;
    }

    if (!flush_all && flush_quantum_bytes > 1U) {
        flush_bytes -= (flush_bytes % flush_quantum_bytes);
    }

    return flush_bytes;
}

static inline bool tunner_audio_should_bypass_stall(bool has_inflight,
                                                    bool rx_started,
                                                    bool has_output_pending,
                                                    uint32_t elapsed_ms,
                                                    uint32_t stall_ms)
{
    if (!has_inflight || !rx_started || has_output_pending) {
        return false;
    }

    return elapsed_ms > stall_ms;
}

#endif
