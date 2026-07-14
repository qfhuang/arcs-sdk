#ifndef TEST_BTOS_DEF_H
#define TEST_BTOS_DEF_H

#include <stdint.h>

#define pdFALSE 0
#define pdTRUE 1
#define BTOS_TASK_MAX_DELAY UINT32_MAX

typedef uint32_t TickType_t;

typedef enum {
    OS_TASK_ID_IDLE = 0,
    OS_TASK_ID_APP,
    OS_TASK_ID_BT,
} btos_task_id;

typedef struct {
    uint16_t msg_id;
    uint16_t param_len;
    uint8_t param[];
} btos_msg_t;

typedef struct {
    btos_msg_t *msg_body;
} btos_event_t;

#endif /* TEST_BTOS_DEF_H */
