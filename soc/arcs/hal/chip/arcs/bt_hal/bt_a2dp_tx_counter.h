#ifndef __BT_A2DP_TX_COUNTER_H__
#define __BT_A2DP_TX_COUNTER_H__

#include <stdbool.h>
#include <stdint.h>

static inline bool bt_a2dp_tx_counter_reserve(uint16_t *pending, uint16_t limit)
{
    if (pending == NULL || *pending >= limit) {
        return false;
    }

    (*pending)++;
    return true;
}

static inline bool bt_a2dp_tx_counter_release(uint16_t *pending)
{
    if (pending == NULL || *pending == 0) {
        return false;
    }

    (*pending)--;
    return true;
}

#endif /* __BT_A2DP_TX_COUNTER_H__ */
