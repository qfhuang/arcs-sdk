#include "lisa_bluetooth_state.h"

#include <stddef.h>

bool lisa_bluetooth_state_adopt_opened(
    volatile lisa_bluetooth_state_t *state, volatile bool *opened,
    bool stack_opened)
{
    if (state == NULL || opened == NULL || !stack_opened) {
        return false;
    }

    *opened = true;
    *state = LISA_BT_STATE_OPENED;
    return true;
}
