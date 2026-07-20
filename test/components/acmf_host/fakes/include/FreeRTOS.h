#ifndef ACMF_HOST_FREERTOS_H
#define ACMF_HOST_FREERTOS_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef uint32_t TickType_t;
typedef uint32_t StackType_t;

typedef struct FakeSemaphore *SemaphoreHandle_t;
typedef struct FakeTask *TaskHandle_t;

typedef struct {
    max_align_t alignment;
    unsigned char storage[256];
} StaticSemaphore_t;

#define portMAX_DELAY ((TickType_t)UINT32_MAX)
#define portTICK_PERIOD_MS ((TickType_t)1U)

#include "projdefs.h"

extern bool g_fake_inside_interrupt;

static inline BaseType_t xPortIsInsideInterrupt(void)
{
    return g_fake_inside_interrupt ? pdTRUE : pdFALSE;
}

#endif
