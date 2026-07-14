#ifndef TEST_BTOS_AL_H
#define TEST_BTOS_AL_H

#include "btos_def.h"

void *btos_malloc(uint32_t size);
uint8_t btos_send_event(btos_task_id task_id, btos_event_t *event,
                        TickType_t timeout);

#endif /* TEST_BTOS_AL_H */
