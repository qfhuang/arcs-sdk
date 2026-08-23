#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void luna_platform_init(void);
uint32_t luna_platform_clock_hz(void);
#ifdef __cplusplus
}
#endif
