#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void luna_platform_init(void);
void luna_platform_configure_tensor_arena(void *address, size_t size);
#ifdef __cplusplus
}
#endif
