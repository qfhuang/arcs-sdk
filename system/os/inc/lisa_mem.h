#ifndef __LISA_MEM__
#define __LISA_MEM__

#include <stddef.h>
#include <stdint.h>

/**
 * @brief malloc
 * @param  size             
 * @return void* 
 */
void *lisa_mem_alloc(uint32_t size);

void *lisa_mem_align_alloc(uint32_t align,uint32_t size);

/**
 * @brief 尝试分配对齐 PSRAM 内存，失败仅返回 NULL，不触发全局分配失败钩子
 *
 * 仅用于调用方可恢复的一次性可选预分配，例如 AVI 播放启动时的 JPEG 输入、
 * RGB565 与 PCM 固定池。不足时调用方应返回 -ENOMEM、拒绝启动或丢帧，而不是让
 * 全局失败钩子导致整机崩溃。普通业务分配请使用 lisa_mem_align_alloc()，保留
 * 全局失败诊断与处理策略。
 */
void *lisa_mem_align_try_alloc(uint32_t align, uint32_t size);
/**
 * @brief realloc
 * @param  ptr              
 * @param  size             
 * @return void* 
 */
void *lisa_mem_realloc(void *ptr, uint32_t size);

/**
 * @brief calloc
 * @param  count            
 * @param  size             
 * @return void* 
 */
void *lisa_mem_calloc(uint32_t count, uint32_t size);

/**
 * @brief free
 * @param  ptr              
 */
void lisa_mem_free(void *ptr);

/**
 * @brief sram malloc
 * @param size
 * @return void*
 */
void *lisa_mem_sram_alloc(uint32_t size);

/**
 * @brief sram calloc
 * @param  count
 * @param  size
 * @return void*
 */
void *lisa_mem_sram_calloc(uint32_t count, uint32_t size);

/**
 * @brief sram realloc
 * @param  ptr
 * @param  size
 * @return void*
 */
void *lisa_mem_sram_realloc(void *ptr, uint32_t size);

/**
 * @brief sram free
 * @param  ptr
 */
void lisa_mem_sram_free(void *ptr);

#endif  // __LISA_MEM__
