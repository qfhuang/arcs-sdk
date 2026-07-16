#ifndef __LISA_MEM__
#define __LISA_MEM__

#include <stdint.h>

void *lisa_mem_alloc(uint32_t size);
void *lisa_mem_align_alloc(uint32_t align, uint32_t size);
void *lisa_mem_realloc(void *ptr, uint32_t size);
void *lisa_mem_calloc(uint32_t count, uint32_t size);
void lisa_mem_free(void *ptr);

void *lisa_mem_sram_alloc(uint32_t size);
void *lisa_mem_sram_calloc(uint32_t count, uint32_t size);
void *lisa_mem_sram_realloc(void *ptr, uint32_t size);
void lisa_mem_sram_free(void *ptr);

#endif
