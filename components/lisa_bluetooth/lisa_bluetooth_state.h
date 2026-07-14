#ifndef LISA_BLUETOOTH_STATE_H
#define LISA_BLUETOOTH_STATE_H

#include <stdbool.h>

typedef enum {
    LISA_BT_STATE_CLOSED = 0,
    LISA_BT_STATE_OPENING,
    LISA_BT_STATE_OPENED,
    LISA_BT_STATE_CLOSING,
} lisa_bluetooth_state_t;

bool lisa_bluetooth_state_adopt_opened(
    volatile lisa_bluetooth_state_t *state, volatile bool *opened,
    bool stack_opened);

#endif /* LISA_BLUETOOTH_STATE_H */
