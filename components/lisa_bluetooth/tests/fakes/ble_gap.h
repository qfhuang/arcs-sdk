#ifndef TEST_BLE_GAP_H
#define TEST_BLE_GAP_H

#include <stdint.h>

typedef struct {
    uint8_t addr[6];
    uint8_t addr_type;
} gap_bdaddr_t;

#endif /* TEST_BLE_GAP_H */
