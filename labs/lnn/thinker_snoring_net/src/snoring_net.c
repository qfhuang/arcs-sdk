/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "snoring_net"

#include "snoring_net.h"

#include <ClockManager.h>
#include <arcs_ap.h>
#include <cache.h>
#include <dma_cpy.h>
#include <lisa_log.h>
#include <lisa_time.h>
#include <luna/luna.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sysutils.h>
#include <thinker/thinker.h>
#include <thinker/thinker_status.h>

#define SNORING_INPUT_BATCH       (1U)
#define SNORING_INPUT_CHANNELS    (1U)
#define SNORING_INPUT_HEIGHT      (64U)
#define SNORING_INPUT_WIDTH       (64U)
#define SNORING_INPUT_BYTES       (SNORING_INPUT_BATCH * SNORING_INPUT_CHANNELS * SNORING_INPUT_HEIGHT * SNORING_INPUT_WIDTH)
#define SNORING_CLASS_COUNT       (2U)
#define SNORING_MODEL_ALIGN       (32U)
#define SNORING_MEMORY_ALIGN      (64U)
#define SNORING_MEMORY_PLAN_COUNT (8U)
#define DTYPE_SIZE(dtype)         ((uint32_t)((dtype) & 0xFU))

static uint8_t s_model_data[CONFIG_THINKER_SNORING_NET_MODEL_SIZE] __psram_noinit__
    __attribute__((aligned(SNORING_MODEL_ALIGN)));
static int8_t s_input_data[SNORING_INPUT_BYTES] __psram_noinit__ __attribute__((aligned(SNORING_MEMORY_ALIGN)));
static uint8_t s_psram_pool[CONFIG_THINKER_SNORING_NET_PSRAM_POOL_SIZE] __psram_noinit__
    __attribute__((aligned(SNORING_MEMORY_ALIGN)));
static uint8_t s_share_pool[CONFIG_THINKER_SNORING_NET_SHARE_POOL_SIZE]
    __attribute__((section(".thinker.snoring.apram.noinit"), aligned(SNORING_MEMORY_ALIGN)));
static tMemory s_memory_list[SNORING_MEMORY_PLAN_COUNT];
static int32_t s_num_memory;
static tModelHandle s_model;
static tExecHandle s_executor;
static bool s_initialized;
static bool s_dma_ready;

static const char *const s_labels[SNORING_CLASS_COUNT] = {"no_snoring", "snoring"};

static uint32_t snoring_align_up(uint32_t value, uint32_t alignment)
{
    return (value + alignment - 1U) & ~(alignment - 1U);
}

static bool snoring_status_ok(tStatus status, const char *operation)
{
    if (status != T_SUCCESS) {
        LOGE("%s failed: %d", operation, status);
        return false;
    }

    return true;
}

#define RETURN_IF_THINKER_FAILED(expression)                                                                           \
    do {                                                                                                               \
        if (!snoring_status_ok((expression), #expression)) {                                                           \
            return -1;                                                                                                 \
        }                                                                                                              \
    } while (0)

static void snoring_flush_cache_region(const void *pointer, uint32_t size)
{
    if (pointer == NULL || size == 0U) {
        return;
    }

    uintptr_t start = (uintptr_t)pointer;
    uintptr_t aligned_start = start & ~(uintptr_t)(HAL_DCACHE_CFG_LINE_SIZE - 1U);
    uintptr_t aligned_end =
        (start + size + HAL_DCACHE_CFG_LINE_SIZE - 1U) & ~(uintptr_t)(HAL_DCACHE_CFG_LINE_SIZE - 1U);

    HAL_FlushDCache_by_Addr((uint32_t *)aligned_start, (uint32_t)(aligned_end - aligned_start));
}

static uint32_t snoring_tensor_elements(const tData *tensor)
{
    uint32_t elements = 1U;

    if (tensor == NULL || tensor->shape_.ndim_ == 0U || tensor->shape_.ndim_ > 7U) {
        return 0U;
    }
    for (uint32_t index = 0U; index < tensor->shape_.ndim_; index++) {
        uint32_t dimension = tensor->shape_.dims_[index];
        if (dimension == 0U || elements > UINT32_MAX / dimension) {
            return 0U;
        }
        elements *= dimension;
    }

    return elements;
}

static bool snoring_tensor_matches(const tData *tensor, tDType dtype, const uint32_t *dimensions,
                                   uint32_t dimension_count)
{
    if (tensor == NULL || dimensions == NULL || tensor->dtype_ != dtype || tensor->shape_.ndim_ != dimension_count) {
        return false;
    }
    for (uint32_t index = 0U; index < dimension_count; index++) {
        if (tensor->shape_.dims_[index] != dimensions[index]) {
            return false;
        }
    }

    return true;
}

static int snoring_prepare_memory_plan(const int8_t *model_data, uint64_t model_size)
{
    uint32_t psram_used = 0U;
    uint32_t share_used = 0U;

    memset(s_memory_list, 0, sizeof(s_memory_list));
    s_num_memory = 0;
    RETURN_IF_THINKER_FAILED(tGetMemoryPlan(s_memory_list, &s_num_memory, model_data, model_size));

    if (s_num_memory < 0 || s_num_memory > (int32_t)SNORING_MEMORY_PLAN_COUNT) {
        LOGE("invalid memory plan entry count: %d", s_num_memory);
        return -1;
    }

    for (int32_t index = 0; index < s_num_memory; index++) {
        uint32_t size = snoring_align_up(s_memory_list[index].size_, SNORING_MEMORY_ALIGN);

        if (s_memory_list[index].dptr_ != 0U) {
            continue;
        }

        if (s_memory_list[index].dev_type_ == PSRAM || s_memory_list[index].dev_type_ == UNCERTAIN) {
            if (psram_used > sizeof(s_psram_pool) || size > sizeof(s_psram_pool) - psram_used) {
                LOGE("PSRAM pool too small: need=%u configured=%u", psram_used + size, (uint32_t)sizeof(s_psram_pool));
                return -1;
            }
            s_memory_list[index].dptr_ = (addr_type)(uintptr_t)&s_psram_pool[psram_used];
            psram_used += size;
        } else if (s_memory_list[index].dev_type_ == SHARE_MEM) {
            if (share_used > sizeof(s_share_pool) || size > sizeof(s_share_pool) - share_used) {
                LOGE("share pool too small: need=%u configured=%u", share_used + size, (uint32_t)sizeof(s_share_pool));
                return -1;
            }
            s_memory_list[index].dptr_ = (addr_type)(uintptr_t)&s_share_pool[share_used];
            share_used += size;
        } else {
            LOGE("unsupported memory plan entry: index=%d device=%u size=%u", index, s_memory_list[index].dev_type_,
                 s_memory_list[index].size_);
            return -1;
        }

        LOGI("memory[%d]: device=%u type=%u size=%u ptr=0x%08x", index, s_memory_list[index].dev_type_,
             s_memory_list[index].mem_type_, s_memory_list[index].size_, (uint32_t)s_memory_list[index].dptr_);
    }

    if (psram_used > 0U) {
        memset(s_psram_pool, 0, psram_used);
        snoring_flush_cache_region(s_psram_pool, psram_used);
    }
    if (share_used > 0U) {
        memset(s_share_pool, 0, share_used);
        snoring_flush_cache_region(s_share_pool, share_used);
    }

    LOGI("memory plan: entries=%d psram=%u share=%u", s_num_memory, psram_used, share_used);
    return 0;
}

static void snoring_release_dma(void)
{
    if (s_dma_ready) {
        dma_uninit(ALG_DMA_CH);
        s_dma_ready = false;
    }
}

int snoring_net_init(void)
{
    const int8_t *model_flash_data = (const int8_t *)(uintptr_t)CONFIG_THINKER_SNORING_NET_MODEL_ADDR;
    uint64_t model_size = CONFIG_THINKER_SNORING_NET_MODEL_SIZE;

    if (s_initialized) {
        return 0;
    }
    if (model_size == 0U || model_size > sizeof(s_model_data)) {
        LOGE("invalid model size: %llu", (unsigned long long)model_size);
        return -1;
    }

    LOGI("Thinker version: %s", tGetVersion(0));
    __HAL_CRM_LUNA_CLK_ENABLE();
    enable_GINT();
    luna_init();
    LOGI("Luna version: 0x%08x freq=%u", luna_version(), CRM_GetLunaFreq());

    s_dma_ready = dma_init(ALG_DMA_CH);
    if (!s_dma_ready) {
        LOGE("dma_init failed");
        return -1;
    }
    if (!snoring_status_ok(tInitialize(), "tInitialize")) {
        snoring_release_dma();
        return -1;
    }

    memcpy(s_model_data, model_flash_data, (size_t)model_size);
    snoring_flush_cache_region(s_model_data, (uint32_t)model_size);
    LOGI("model loaded: flash=0x%08x psram=0x%08x size=%llu", (uint32_t)(uintptr_t)model_flash_data,
         (uint32_t)(uintptr_t)s_model_data, (unsigned long long)model_size);

    if (snoring_prepare_memory_plan((const int8_t *)s_model_data, model_size) != 0) {
        goto fail_runtime;
    }
    if (!snoring_status_ok(tModelInit(&s_model, (const int8_t *)s_model_data, model_size, s_memory_list, s_num_memory),
                           "tModelInit")) {
        goto fail_runtime;
    }
    if (!snoring_status_ok(tCreateExecutor(s_model, &s_executor, s_memory_list, s_num_memory), "tCreateExecutor")) {
        goto fail_model;
    }

    LOGI("model ready: inputs=%d outputs=%d", tGetInputCount(s_model), tGetOutputCount(s_model));
    s_initialized = true;
    return 0;

fail_model:
    (void)tModelFini(s_model);
    s_model = 0U;
fail_runtime:
    (void)tUninitialize();
    snoring_release_dma();
    return -1;
}

int snoring_net_process(const int8_t *input_data, size_t input_size, const char **result_label, int8_t *result_score)
{
    const uint32_t input_dimensions[] = {SNORING_INPUT_BATCH, SNORING_INPUT_CHANNELS, SNORING_INPUT_HEIGHT,
                                         SNORING_INPUT_WIDTH};
    const uint32_t output_dimensions[] = {SNORING_INPUT_BATCH, SNORING_CLASS_COUNT};
    tData input;
    tData output;

    if (!s_initialized || input_data == NULL || input_size != sizeof(s_input_data) || result_label == NULL ||
        result_score == NULL) {
        return -1;
    }

    memcpy(s_input_data, input_data, sizeof(s_input_data));
    snoring_flush_cache_region(s_input_data, sizeof(s_input_data));

    RETURN_IF_THINKER_FAILED(tGetInputInfo(s_executor, 0, &input));
    uint32_t input_bytes = snoring_tensor_elements(&input) * DTYPE_SIZE(input.dtype_);
    if (!snoring_tensor_matches(&input, Int8, input_dimensions,
                                sizeof(input_dimensions) / sizeof(input_dimensions[0])) ||
        input_bytes != sizeof(s_input_data)) {
        LOGE("unexpected input: dtype=0x%x ndim=%u bytes=%u", input.dtype_, input.shape_.ndim_, input_bytes);
        return -1;
    }

    if (input.dptr_ != NULL) {
        memcpy(input.dptr_, s_input_data, sizeof(s_input_data));
        snoring_flush_cache_region(input.dptr_, sizeof(s_input_data));
    } else {
        input.dptr_ = s_input_data;
        input.dev_type_ = PSRAM;
    }
    RETURN_IF_THINKER_FAILED(tSetInput(s_executor, 0, &input));

    uint64_t start = lisa_os_get_tick_ms();
    RETURN_IF_THINKER_FAILED(tForward(s_executor));
    LOGI("forward cost: %llu ms", (unsigned long long)(lisa_os_get_tick_ms() - start));

    RETURN_IF_THINKER_FAILED(tGetOutput(s_executor, 0, &output));
    uint32_t output_elements = snoring_tensor_elements(&output);
    if (output.dptr_ == NULL ||
        !snoring_tensor_matches(&output, Int8, output_dimensions,
                                sizeof(output_dimensions) / sizeof(output_dimensions[0])) ||
        output_elements != SNORING_CLASS_COUNT) {
        LOGE("unexpected output: ptr=%p dtype=0x%x ndim=%u elements=%u", output.dptr_, output.dtype_,
             output.shape_.ndim_, output_elements);
        return -1;
    }

    const int8_t *scores = (const int8_t *)output.dptr_;
    uint32_t best_index = scores[1] > scores[0] ? 1U : 0U;
    LOGI("scores: no_snoring=%d snoring=%d", scores[0], scores[1]);

    *result_label = s_labels[best_index];
    *result_score = scores[best_index];
    return 0;
}

int snoring_net_deinit(void)
{
    if (!s_initialized) {
        return 0;
    }

    (void)tReleaseExecutor(s_executor);
    (void)tModelFini(s_model);
    (void)tUninitialize();
    snoring_release_dma();

    s_executor = 0U;
    s_model = 0U;
    s_initialized = false;
    return 0;
}
