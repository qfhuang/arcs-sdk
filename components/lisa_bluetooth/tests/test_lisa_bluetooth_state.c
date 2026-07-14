#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include "lisa_bluetooth_state.h"

static void test_adopts_already_open_stack(void)
{
    volatile lisa_bluetooth_state_t state = LISA_BT_STATE_OPENING;
    volatile bool opened = false;

    assert(lisa_bluetooth_state_adopt_opened(&state, &opened, true));
    assert(state == LISA_BT_STATE_OPENED);
    assert(opened);
}

static void test_does_not_adopt_stack_that_is_not_open(void)
{
    volatile lisa_bluetooth_state_t state = LISA_BT_STATE_OPENING;
    volatile bool opened = false;

    assert(!lisa_bluetooth_state_adopt_opened(&state, &opened, false));
    assert(state == LISA_BT_STATE_OPENING);
    assert(!opened);
}

int main(void)
{
    test_adopts_already_open_stack();
    test_does_not_adopt_stack_that_is_not_open();
    puts("lisa_bluetooth_state: 2 tests passed");
    return 0;
}
