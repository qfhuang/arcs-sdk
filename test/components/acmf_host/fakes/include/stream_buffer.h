#ifndef ACMF_HOST_STREAM_BUFFER_H
#define ACMF_HOST_STREAM_BUFFER_H

#include <stdbool.h>
#include <pthread.h>
#include <time.h>

#include "FreeRTOS.h"

typedef struct StreamBufferDef_t {
    pthread_mutex_t lock;
    pthread_cond_t can_read;
    pthread_cond_t can_write;
    clockid_t clock_id;
    uint8_t *storage;
    size_t capacity;
    size_t trigger_level;
    size_t head;
    size_t tail;
    size_t used;
    size_t waiters;
    bool initialized;
    bool deleting;
} StaticStreamBuffer_t;

typedef StaticStreamBuffer_t *StreamBufferHandle_t;

StreamBufferHandle_t xStreamBufferCreateStatic(
    size_t buffer_size_bytes, size_t trigger_level_bytes,
    uint8_t *storage_area, StaticStreamBuffer_t *stream_buffer);
size_t xStreamBufferSend(StreamBufferHandle_t stream_buffer,
                         const void *data, size_t data_length,
                         TickType_t ticks_to_wait);
size_t xStreamBufferReceive(StreamBufferHandle_t stream_buffer,
                            void *data, size_t buffer_length,
                            TickType_t ticks_to_wait);
BaseType_t xStreamBufferReset(StreamBufferHandle_t stream_buffer);
size_t xStreamBufferBytesAvailable(StreamBufferHandle_t stream_buffer);
void vStreamBufferDelete(StreamBufferHandle_t stream_buffer);

#endif
