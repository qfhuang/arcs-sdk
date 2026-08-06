#ifndef FAKE_LISA_MEM_H
#define FAKE_LISA_MEM_H

#include <stdint.h>

void *lisa_mem_alloc(uint32_t size);
void lisa_mem_free(void *ptr);

#endif
