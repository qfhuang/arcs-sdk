/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lisa_audio_diag.h"

#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "sysutils.h"
#include "shell.h"

#define LISA_AUDIO_DIAG_HARD_INTERVAL_MIN_US  8000u
#define LISA_AUDIO_DIAG_HARD_INTERVAL_MAX_US 24000u

static lisa_audio_diag_entry_t s_record_trace[256] __psram_bss__
    __attribute__((aligned(32)));
static lisa_audio_diag_entry_t s_echo_trace[256] __psram_bss__
    __attribute__((aligned(32)));

_Static_assert(sizeof(s_record_trace) + sizeof(s_echo_trace) == 16384u,
               "audio flight recorder must reserve exactly 16 KiB");

static lisa_audio_diag_core_t s_trace_core;
static bool s_trace_initialized;
static uint32_t s_run_epoch;

static int16_t saturate_delta(int64_t delta)
{
    if (delta > INT16_MAX) {
        return INT16_MAX;
    }
    if (delta < INT16_MIN) {
        return INT16_MIN;
    }
    return (int16_t)delta;
}

void lisa_audio_diag_init(void)
{
    lisa_audio_diag_core_init(&s_trace_core, s_record_trace, s_echo_trace);
    s_run_epoch = 0;
    s_trace_initialized = true;
}

lisa_audio_diag_token_t lisa_audio_diag_event_begin(lisa_audio_diag_stream_t stream,
                                                    uint64_t timestamp_us,
                                                    uint32_t event_bits,
                                                    uintptr_t expected_addr,
                                                    uint16_t samples,
                                                    uint8_t flags)
{
    if (!s_trace_initialized) {
        return (lisa_audio_diag_token_t){
            .stream = LISA_AUDIO_DIAG_STREAM_COUNT,
            .slot = UINT16_MAX,
            .sequence = 0,
        };
    }
    lisa_audio_diag_token_t token = lisa_audio_diag_begin(
        &s_trace_core, stream, timestamp_us, event_bits,
        (uint32_t)expected_addr, samples, flags);
    if (!lisa_audio_diag_token_valid(token)) {
        return token;
    }

    const lisa_audio_diag_entry_t *entry =
        &s_trace_core.stream[token.stream].storage[token.slot];
    if ((flags & LISA_AUDIO_DIAG_FLAG_BOTH_DONE) != 0u) {
        (void)lisa_audio_diag_trigger_event(LISA_AUDIO_DIAG_TRIGGER_BOTH_DONE,
                                            token);
    } else if (entry->interval_us != 0u &&
               (entry->interval_us < LISA_AUDIO_DIAG_HARD_INTERVAL_MIN_US ||
                entry->interval_us > LISA_AUDIO_DIAG_HARD_INTERVAL_MAX_US)) {
        (void)lisa_audio_diag_trigger_event(LISA_AUDIO_DIAG_TRIGGER_TIMING,
                                            token);
    }
    return token;
}

void lisa_audio_diag_event_complete(lisa_audio_diag_token_t token)
{
    if (!s_trace_initialized) {
        return;
    }

    UBaseType_t saved_interrupt_status = taskENTER_CRITICAL_FROM_ISR();
    lisa_audio_diag_complete(&s_trace_core, token);
    taskEXIT_CRITICAL_FROM_ISR(saved_interrupt_status);
}

bool lisa_audio_diag_trigger_event(lisa_audio_diag_trigger_reason_t reason,
                                   lisa_audio_diag_token_t token)
{
    if (!s_trace_initialized) {
        return false;
    }

    UBaseType_t saved_interrupt_status = taskENTER_CRITICAL_FROM_ISR();
    bool first_trigger = lisa_audio_diag_trigger(
        &s_trace_core, reason, token, LISA_AUDIO_DIAG_DEFAULT_POST_EVENTS);
    taskEXIT_CRITICAL_FROM_ISR(saved_interrupt_status);
    return first_trigger;
}

void lisa_audio_diag_transfer_result(lisa_audio_diag_token_t token,
                                     int32_t transfer_result,
                                     uintptr_t reported_addr,
                                     uint16_t samples,
                                     uint8_t flags)
{
    if (!s_trace_initialized) {
        return;
    }
    if (transfer_result != 1) {
        flags |= LISA_AUDIO_DIAG_FLAG_TRANSFER_FAIL;
    }
    lisa_audio_diag_update_transfer(&s_trace_core, token, (uint32_t)reported_addr,
                                    samples, flags);

    if (transfer_result != 1) {
        (void)lisa_audio_diag_trigger_event(
            LISA_AUDIO_DIAG_TRIGGER_TRANSFER_FAILURE, token);
    } else if ((flags & LISA_AUDIO_DIAG_FLAG_SHORT_BLOCK) != 0u) {
        (void)lisa_audio_diag_trigger_event(LISA_AUDIO_DIAG_TRIGGER_SHORT_BLOCK,
                                            token);
    } else if ((flags & LISA_AUDIO_DIAG_FLAG_ADDRESS_MISMATCH) != 0u) {
        (void)lisa_audio_diag_trigger_event(
            LISA_AUDIO_DIAG_TRIGGER_ADDRESS_MISMATCH, token);
    } else if ((flags & LISA_AUDIO_DIAG_FLAG_RELOAD_FAIL) != 0u) {
        (void)lisa_audio_diag_trigger_event(
            LISA_AUDIO_DIAG_TRIGGER_RELOAD_FAILURE, token);
    }
}

void lisa_audio_diag_queue_result(lisa_audio_diag_token_t token,
                                  uint8_t queue_depth,
                                  int32_t submit_result,
                                  uint8_t flags)
{
    if (!s_trace_initialized) {
        return;
    }
    if (submit_result != 0) {
        flags |= LISA_AUDIO_DIAG_FLAG_SUBMIT_FAIL;
    }
    lisa_audio_diag_update_submit(&s_trace_core, token, queue_depth, flags);
    if ((flags & LISA_AUDIO_DIAG_FLAG_QUEUE_FULL) != 0u) {
        (void)lisa_audio_diag_trigger_event(LISA_AUDIO_DIAG_TRIGGER_QUEUE_FULL,
                                            token);
    }
}

void lisa_audio_diag_pairing(lisa_audio_diag_token_t record_token,
                             lisa_audio_diag_token_t echo_token)
{
    if (!s_trace_initialized || !lisa_audio_diag_token_valid(record_token) ||
        !lisa_audio_diag_token_valid(echo_token)) {
        return;
    }

    int16_t record_delta = saturate_delta((int64_t)echo_token.sequence -
                                          (int64_t)record_token.sequence);
    int16_t echo_delta = saturate_delta((int64_t)record_token.sequence -
                                        (int64_t)echo_token.sequence);
    lisa_audio_diag_update_peer_delta(&s_trace_core, record_token, record_delta);
    lisa_audio_diag_update_peer_delta(&s_trace_core, echo_token, echo_delta);
}

void lisa_audio_diag_drop(lisa_audio_diag_token_t token, uint32_t drop_event)
{
    if (!s_trace_initialized) {
        return;
    }
    lisa_audio_diag_update_event_bits(&s_trace_core, token, drop_event);
}

lisa_audio_diag_token_t lisa_audio_diag_marker(lisa_audio_diag_stream_t stream,
                                               lisa_audio_diag_marker_t marker,
                                               uint64_t timestamp_us,
                                               uint32_t run_epoch)
{
    s_run_epoch = run_epoch;
    return lisa_audio_diag_add_marker(&s_trace_core, stream, timestamp_us,
                                      (uint32_t)marker, run_epoch);
}

void lisa_audio_diag_clear_trace(void)
{
    if (!s_trace_initialized) {
        lisa_audio_diag_init();
        return;
    }
    taskENTER_CRITICAL();
    lisa_audio_diag_freeze(&s_trace_core);
    taskEXIT_CRITICAL();
    lisa_audio_diag_clear(&s_trace_core);
    s_run_epoch = 0;
}

void lisa_audio_diag_arm_trace(void)
{
    if (!s_trace_initialized) {
        lisa_audio_diag_init();
        return;
    }
    taskENTER_CRITICAL();
    lisa_audio_diag_arm(&s_trace_core);
    taskEXIT_CRITICAL();
}

void lisa_audio_diag_status(void)
{
    if (!s_trace_initialized) {
        printf("audio_trace,state=uninitialized\n");
        return;
    }

    const lisa_audio_diag_stream_state_t *record =
        &s_trace_core.stream[LISA_AUDIO_DIAG_STREAM_RECORD];
    const lisa_audio_diag_stream_state_t *echo =
        &s_trace_core.stream[LISA_AUDIO_DIAG_STREAM_ECHO];
    printf("audio_trace,state=%u,reason=%u,run_epoch=%" PRIu32
           ",trigger_stream=%u,trigger_seq=%" PRIu32
           ",post=%" PRIu32 ",record_seq=%" PRIu32 ",record_count=%u"
           ",record_interval_count=%" PRIu32 ",record_min_us=%" PRIu32
           ",record_max_us=%" PRIu32 ",record_total_us=%" PRIu64
           ",echo_seq=%" PRIu32 ",echo_count=%u,echo_interval_count=%" PRIu32
           ",echo_min_us=%" PRIu32 ",echo_max_us=%" PRIu32
           ",echo_total_us=%" PRIu64 "\n",
           (unsigned int)s_trace_core.state,
           (unsigned int)s_trace_core.trigger_reason,
           s_run_epoch,
           (unsigned int)s_trace_core.trigger_stream,
           s_trace_core.trigger_sequence, s_trace_core.post_trigger_remaining,
           record->next_sequence, (unsigned int)record->count,
           record->interval_count, record->interval_min_us,
           record->interval_max_us, record->interval_total_us,
           echo->next_sequence, (unsigned int)echo->count, echo->interval_count,
           echo->interval_min_us, echo->interval_max_us, echo->interval_total_us);
}

static void dump_stream(lisa_audio_diag_stream_t stream_id, const char *name)
{
    const lisa_audio_diag_stream_state_t *stream = &s_trace_core.stream[stream_id];
    uint16_t oldest = stream->count == LISA_AUDIO_DIAG_TRACE_CAPACITY
                          ? stream->write_index
                          : 0u;
    for (uint16_t i = 0; i < stream->count; ++i) {
        const lisa_audio_diag_entry_t *entry =
            &stream->storage[(oldest + i) % LISA_AUDIO_DIAG_TRACE_CAPACITY];
        printf("%s,%" PRIu64 ",%" PRIu32 ",0x%08" PRIx32
               ",0x%08" PRIx32 ",0x%08" PRIx32 ",%u,%u,%d,%u,0x%02x\n",
               name, entry->timestamp_us, entry->sequence, entry->event_bits,
               entry->reported_addr, entry->expected_addr,
               (unsigned int)entry->interval_us, (unsigned int)entry->samples,
               (int)entry->peer_sequence_delta,
               (unsigned int)entry->queue_depth, (unsigned int)entry->flags);
    }
}

void lisa_audio_diag_dump(void)
{
    if (!s_trace_initialized) {
        printf("audio_trace,state=uninitialized\n");
        return;
    }
    taskENTER_CRITICAL();
    lisa_audio_diag_freeze(&s_trace_core);
    taskEXIT_CRITICAL();

    printf("stream,timestamp_us,sequence,event_bits,reported_addr,expected_addr,"
           "interval_us,samples,peer_sequence_delta,queue_depth,flags\n");
    dump_stream(LISA_AUDIO_DIAG_STREAM_RECORD, "record");
    dump_stream(LISA_AUDIO_DIAG_STREAM_ECHO, "echo");
}

static int audio_trace_command(int argc, char **argv)
{
    if (argc < 2) {
        printf("audio_trace status\n");
        printf("audio_trace dump\n");
        printf("audio_trace clear\n");
        printf("audio_trace arm\n");
        return -1;
    }
    if (strcmp(argv[1], "status") == 0) {
        lisa_audio_diag_status();
    } else if (strcmp(argv[1], "dump") == 0) {
        lisa_audio_diag_dump();
    } else if (strcmp(argv[1], "clear") == 0) {
        lisa_audio_diag_clear_trace();
    } else if (strcmp(argv[1], "arm") == 0) {
        lisa_audio_diag_arm_trace();
    } else {
        printf("unknown audio_trace operation: %s\n", argv[1]);
        return -1;
    }
    return 0;
}

SHELL_EXPORT_CMD(SHELL_CMD_PERMISSION(0) | SHELL_CMD_TYPE(SHELL_TYPE_CMD_MAIN),
                 audio_trace, audio_trace_command, ARCS audio DMA flight recorder);

#endif /* CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER */
