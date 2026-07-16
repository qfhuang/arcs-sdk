#ifndef ACMF_HOST_PROJDEFS_H
#define ACMF_HOST_PROJDEFS_H

#include <stdint.h>

typedef void (*TaskFunction_t)(void *arg);

#define pdFALSE ((BaseType_t)0)
#define pdTRUE ((BaseType_t)1)
#define pdFAIL pdFALSE
#define pdPASS pdTRUE

#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define pdTICKS_TO_MS(ticks) ((TickType_t)(ticks))

#endif
