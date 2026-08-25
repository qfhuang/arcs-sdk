/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "offline_translation"

#include "offline_translation.h"

#include <ClockManager.h>
#include <arcs_ap.h>
#include <cache.h>
#include <ctype.h>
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

#include "translation_vocab.h"

#define TRANSLATION_SEQUENCE_LENGTH      (32U)
#define TRANSLATION_ATTENTION_HEADS      (8U)
#define TRANSLATION_ENCODER_FEATURES     (256U)
#define TRANSLATION_ENCODER_MEMORY_BYTES (TRANSLATION_SEQUENCE_LENGTH * TRANSLATION_ENCODER_FEATURES)
#define TRANSLATION_CAUSAL_MASK_BYTES                                                                            \
    (TRANSLATION_ATTENTION_HEADS * TRANSLATION_SEQUENCE_LENGTH * TRANSLATION_SEQUENCE_LENGTH)
#define TRANSLATION_MODEL_BUFFER_SIZE    (CONFIG_THINKER_TRANSLATION_ENCODER_MODEL_SIZE)
#define TRANSLATION_MAX_SENTENCE_BYTES   (256U)
#define TRANSLATION_MEMORY_ALIGN         (64U)
#define TRANSLATION_MODEL_ALIGN          (32U)
#define TRANSLATION_MEMORY_PLAN_ENTRIES  (8U)
#define TRANSLATION_UNK_ID               (0U)
#define TRANSLATION_PAD_ID               (1U)
#define TRANSLATION_BOS_ID               (2U)
#define TRANSLATION_EOS_ID               (3U)
#define DTYPE_SIZE(dtype)                ((uint32_t)((dtype) & 0xFU))

typedef struct {
    tModelHandle model;
    tExecHandle executor;
    bool open;
} translation_model_t;

static uint8_t s_model_data[TRANSLATION_MODEL_BUFFER_SIZE] __psram_noinit__
    __attribute__((aligned(TRANSLATION_MODEL_ALIGN)));
static uint8_t s_psram_pool[CONFIG_THINKER_TRANSLATION_PSRAM_POOL_SIZE] __psram_noinit__
    __attribute__((aligned(TRANSLATION_MEMORY_ALIGN)));
static uint8_t s_share_pool[CONFIG_THINKER_TRANSLATION_SHARE_POOL_SIZE]
    __attribute__((section(".thinker.translation.apram.noinit"), aligned(TRANSLATION_MEMORY_ALIGN)));
static int8_t s_encoder_memory[TRANSLATION_ENCODER_MEMORY_BYTES] __psram_noinit__
    __attribute__((aligned(TRANSLATION_MEMORY_ALIGN)));
static int64_t s_token_ids[TRANSLATION_SEQUENCE_LENGTH] __psram_noinit__
    __attribute__((aligned(TRANSLATION_MEMORY_ALIGN)));
static int8_t s_causal_mask[TRANSLATION_CAUSAL_MASK_BYTES] __psram_noinit__
    __attribute__((aligned(TRANSLATION_MEMORY_ALIGN)));
static tMemory s_memory_list[TRANSLATION_MEMORY_PLAN_ENTRIES];
static int32_t s_num_memory;
static bool s_initialized;
static bool s_dma_ready;

static uint32_t translation_align_up(uint32_t value, uint32_t alignment)
{
    return (value + alignment - 1U) & ~(alignment - 1U);
}

static bool translation_status_ok(tStatus status, const char *operation)
{
    if (status != T_SUCCESS) {
        LOGE("%s failed: %d", operation, status);
        return false;
    }

    return true;
}

#define RETURN_IF_THINKER_FAILED(expression)                                                                           \
    do {                                                                                                               \
        if (!translation_status_ok((expression), #expression)) {                                                       \
            return -1;                                                                                                 \
        }                                                                                                              \
    } while (0)

static void translation_flush_cache_region(const void *pointer, uint32_t size)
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

static void translation_log_int8_range(const char *name, const int8_t *data, uint32_t count)
{
    int8_t minimum;
    int8_t maximum;
    uint32_t nonzero = 0U;

    if (name == NULL || data == NULL || count == 0U) {
        return;
    }

    minimum = data[0];
    maximum = data[0];
    for (uint32_t index = 0; index < count; index++) {
        if (data[index] < minimum) {
            minimum = data[index];
        }
        if (data[index] > maximum) {
            maximum = data[index];
        }
        if (data[index] != 0) {
            nonzero++;
        }
    }

    LOGD("%s range: min=%d max=%d nonzero=%u/%u", name, minimum, maximum, nonzero, count);
}

static uint32_t translation_tensor_elements(const tData *tensor)
{
    uint32_t elements = 1U;

    if (tensor == NULL || tensor->shape_.ndim_ == 0U || tensor->shape_.ndim_ > 7U) {
        return 0U;
    }
    for (uint32_t index = 0; index < tensor->shape_.ndim_; index++) {
        if (tensor->shape_.dims_[index] == 0U || elements > UINT32_MAX / tensor->shape_.dims_[index]) {
            return 0U;
        }
        elements *= tensor->shape_.dims_[index];
    }

    return elements;
}

static bool translation_tensor_matches(const tData *tensor, tDType dtype, const uint32_t *dimensions,
                                       uint32_t dimension_count)
{
    if (tensor == NULL || tensor->dtype_ != dtype || tensor->shape_.ndim_ != dimension_count) {
        return false;
    }
    for (uint32_t index = 0; index < dimension_count; index++) {
        if (tensor->shape_.dims_[index] != dimensions[index]) {
            return false;
        }
    }

    return true;
}

static int translation_prepare_memory_plan(const int8_t *model_data, uint64_t model_size)
{
    uint32_t psram_used = 0U;
    uint32_t share_used = 0U;

    memset(s_memory_list, 0, sizeof(s_memory_list));
    s_num_memory = 0;
    RETURN_IF_THINKER_FAILED(tGetMemoryPlan(s_memory_list, &s_num_memory, model_data, model_size));

    if (s_num_memory < 0 || s_num_memory > (int32_t)TRANSLATION_MEMORY_PLAN_ENTRIES) {
        LOGE("invalid memory plan entry count: %d", s_num_memory);
        return -1;
    }

    for (int32_t index = 0; index < s_num_memory; index++) {
        uint32_t size = translation_align_up(s_memory_list[index].size_, TRANSLATION_MEMORY_ALIGN);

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
        translation_flush_cache_region(s_psram_pool, psram_used);
    }
    if (share_used > 0U) {
        memset(s_share_pool, 0, share_used);
        translation_flush_cache_region(s_share_pool, share_used);
    }

    LOGI("memory plan: entries=%d psram=%u share=%u", s_num_memory, psram_used, share_used);
    return 0;
}

static void translation_model_close(translation_model_t *context)
{
    if (context == NULL || !context->open) {
        return;
    }

    (void)tReleaseExecutor(context->executor);
    (void)tModelFini(context->model);
    context->executor = 0U;
    context->model = 0U;
    context->open = false;
}

static int translation_model_open(translation_model_t *context, uintptr_t flash_address, uint32_t model_size,
                                  const char *name)
{
    if (context == NULL || name == NULL || model_size == 0U || model_size > sizeof(s_model_data)) {
        LOGE("invalid %s model size: %u", name == NULL ? "translation" : name, model_size);
        return -1;
    }

    const int8_t *model_flash_data = (const int8_t *)flash_address;
    memcpy(s_model_data, model_flash_data, model_size);
    translation_flush_cache_region(s_model_data, model_size);
    LOGI("%s model loaded: flash=0x%08x psram=0x%08x size=%u", name, (uint32_t)flash_address,
         (uint32_t)(uintptr_t)s_model_data, model_size);

    if (translation_prepare_memory_plan((const int8_t *)s_model_data, model_size) != 0) {
        return -1;
    }
    if (!translation_status_ok(
            tModelInit(&context->model, (const int8_t *)s_model_data, model_size, s_memory_list, s_num_memory),
            "tModelInit")) {
        return -1;
    }
    if (!translation_status_ok(tCreateExecutor(context->model, &context->executor, s_memory_list, s_num_memory),
                               "tCreateExecutor")) {
        (void)tModelFini(context->model);
        context->model = 0U;
        return -1;
    }

    context->open = true;
    LOGI("%s model ready: inputs=%d outputs=%d", name, tGetInputCount(context->model), tGetOutputCount(context->model));
    return 0;
}

static int translation_set_input(tExecHandle executor, int32_t input_index, const void *data, uint32_t data_size,
                                 tDType expected_dtype, const uint32_t *dimensions, uint32_t dimension_count)
{
    tData input;

    if (data == NULL || dimensions == NULL || dimension_count == 0U || dimension_count > 7U) {
        LOGE("invalid input[%d] arguments", input_index);
        return -1;
    }

    RETURN_IF_THINKER_FAILED(tGetInputInfo(executor, input_index, &input));

    if (input.dtype_ != expected_dtype || input.shape_.ndim_ != dimension_count) {
        LOGE("unexpected input[%d]: dtype=0x%x ndim=%u expected_dtype=0x%x expected_ndim=%u", input_index,
             input.dtype_, input.shape_.ndim_, expected_dtype, dimension_count);
        return -1;
    }

    uint32_t elements = 1U;
    for (uint32_t index = 0U; index < dimension_count; index++) {
        if (dimensions[index] == 0U || elements > UINT32_MAX / dimensions[index]) {
            LOGE("invalid input[%d] dimension[%u]=%u", input_index, index, dimensions[index]);
            return -1;
        }
        elements *= dimensions[index];
        input.shape_.dims_[index] = dimensions[index];
    }
    uint32_t element_size = DTYPE_SIZE(input.dtype_);
    if (element_size == 0U || elements > UINT32_MAX / element_size || elements * element_size != data_size) {
        LOGE("unexpected input[%d] bytes: elements=%u element_size=%u expected_bytes=%u", input_index, elements,
             element_size, data_size);
        return -1;
    }

    if (input.dptr_ != NULL) {
        memcpy(input.dptr_, data, data_size);
        translation_flush_cache_region(input.dptr_, data_size);
    } else {
        input.dptr_ = (void *)data;
        input.dev_type_ = PSRAM;
        translation_flush_cache_region(data, data_size);
    }

    RETURN_IF_THINKER_FAILED(tSetInput(executor, input_index, &input));
    return 0;
}

static int translation_encode_sentence(const char *sentence, uint32_t *unknown_count, uint32_t *source_length)
{
    char normalized[TRANSLATION_MAX_SENTENCE_BYTES];
    const char *begin = sentence;
    const char *end;
    uint32_t encoded_count = 1U;

    if (sentence == NULL || unknown_count == NULL || source_length == NULL) {
        return -1;
    }

    while (*begin != '\0' && isspace((unsigned char)*begin)) {
        begin++;
    }
    end = begin + strlen(begin);
    while (end > begin && isspace((unsigned char)end[-1])) {
        end--;
    }
    if (end == begin) {
        LOGE("translation sentence is empty");
        return -1;
    }

    /* Keep the training-side lower()[:-1].split() preprocessing exactly. */
    end--;
    size_t normalized_size = (size_t)(end - begin);
    if (normalized_size == 0U || normalized_size >= sizeof(normalized)) {
        LOGE("translation sentence length is invalid: %u", (uint32_t)normalized_size);
        return -1;
    }
    for (size_t index = 0; index < normalized_size; index++) {
        normalized[index] = (char)tolower((unsigned char)begin[index]);
    }
    normalized[normalized_size] = '\0';

    for (uint32_t index = 0; index < TRANSLATION_SEQUENCE_LENGTH; index++) {
        s_token_ids[index] = TRANSLATION_PAD_ID;
    }
    s_token_ids[0] = TRANSLATION_BOS_ID;
    *unknown_count = 0U;

    char *cursor = normalized;
    while (*cursor != '\0') {
        while (*cursor != '\0' && isspace((unsigned char)*cursor)) {
            cursor++;
        }
        if (*cursor == '\0') {
            break;
        }

        char *token = cursor;
        while (*cursor != '\0' && !isspace((unsigned char)*cursor)) {
            cursor++;
        }
        if (*cursor != '\0') {
            *cursor++ = '\0';
        }

        if (encoded_count >= TRANSLATION_SEQUENCE_LENGTH - 1U) {
            LOGE("translation sentence exceeds %u source tokens", TRANSLATION_SEQUENCE_LENGTH - 2U);
            return -1;
        }

        uint16_t token_id = TRANSLATION_UNK_ID;
        if (translation_vocab_source_id(token, &token_id) != 0) {
            (*unknown_count)++;
            LOGW("source token is not in vocabulary: %s", token);
        }
        s_token_ids[encoded_count++] = token_id;
    }

    s_token_ids[encoded_count++] = TRANSLATION_EOS_ID;
    *source_length = encoded_count;
    translation_flush_cache_region(s_token_ids, encoded_count * sizeof(s_token_ids[0]));
    LOGI("source encoded: sequence=%u unknown=%u", encoded_count, *unknown_count);
    return 0;
}

static int translation_run_encoder(uint32_t source_length)
{
    uint32_t input_dimensions[] = {1U, source_length};
    uint32_t output_dimensions[] = {1U, source_length, TRANSLATION_ENCODER_FEATURES};
    uint32_t input_bytes = source_length * sizeof(s_token_ids[0]);
    uint32_t output_bytes = source_length * TRANSLATION_ENCODER_FEATURES;
    translation_model_t encoder = {0};
    tData output;
    int result = -1;

    if (translation_model_open(&encoder, CONFIG_THINKER_TRANSLATION_ENCODER_MODEL_ADDR,
                               CONFIG_THINKER_TRANSLATION_ENCODER_MODEL_SIZE, "encoder") != 0) {
        return -1;
    }
    if (translation_set_input(encoder.executor, 0, s_token_ids, input_bytes, Int64, input_dimensions,
                              sizeof(input_dimensions) / sizeof(input_dimensions[0])) != 0 ||
        !translation_status_ok(tUpdateShape(encoder.executor, NULL, NULL, 0), "encoder tUpdateShape")) {
        goto out;
    }

    uint64_t start = lisa_os_get_tick_ms();
    if (!translation_status_ok(tForward(encoder.executor), "encoder tForward")) {
        goto out;
    }
    LOGI("encoder forward cost: %llu ms", (unsigned long long)(lisa_os_get_tick_ms() - start));

    if (!translation_status_ok(tGetOutput(encoder.executor, 0, &output), "encoder tGetOutput")) {
        goto out;
    }
    if (output.dptr_ == NULL ||
        !translation_tensor_matches(&output, Int8, output_dimensions,
                                    sizeof(output_dimensions) / sizeof(output_dimensions[0])) ||
        translation_tensor_elements(&output) != output_bytes) {
        LOGE("unexpected encoder output: ptr=%p dtype=0x%x ndim=%u elements=%u", output.dptr_, output.dtype_,
             output.shape_.ndim_, translation_tensor_elements(&output));
        goto out;
    }

    translation_log_int8_range("encoder output", (const int8_t *)output.dptr_, output_bytes);
    memcpy(s_encoder_memory, output.dptr_, output_bytes);
    translation_flush_cache_region(s_encoder_memory, output_bytes);
    result = 0;

out:
    translation_model_close(&encoder);
    return result;
}

static int translation_append_token(char *result, size_t result_size, size_t *result_length, uint16_t token_id)
{
    const char *token = translation_vocab_target_token(token_id);
    if (token == NULL) {
        LOGE("target token ID is out of range: %u", token_id);
        return -1;
    }

    size_t token_length = strlen(token);
    if (*result_length >= result_size || token_length >= result_size - *result_length) {
        LOGE("translation result buffer is too small");
        return -1;
    }
    memcpy(result + *result_length, token, token_length);
    *result_length += token_length;
    result[*result_length] = '\0';
    return 0;
}

static void translation_prepare_causal_mask(uint32_t sequence_length)
{
    for (uint32_t head = 0U; head < TRANSLATION_ATTENTION_HEADS; head++) {
        for (uint32_t row = 0U; row < sequence_length; row++) {
            for (uint32_t column = 0U; column < sequence_length; column++) {
                uint32_t index = (head * sequence_length + row) * sequence_length + column;
                s_causal_mask[index] = column > row ? INT8_MIN : 0;
            }
        }
    }
}

static int translation_run_decoder(uint32_t source_length, char *result, size_t result_size)
{
    uint32_t memory_dimensions[] = {1U, source_length, TRANSLATION_ENCODER_FEATURES};
    uint32_t memory_bytes = source_length * TRANSLATION_ENCODER_FEATURES;
    translation_model_t decoder = {0};
    uint32_t generated_count = 1U;
    size_t result_length = 0U;
    int status = -1;

    if (result == NULL || result_size == 0U) {
        return -1;
    }
    result[0] = '\0';

    for (uint32_t index = 0; index < TRANSLATION_SEQUENCE_LENGTH; index++) {
        s_token_ids[index] = TRANSLATION_PAD_ID;
    }
    s_token_ids[0] = TRANSLATION_BOS_ID;

    if (translation_model_open(&decoder, CONFIG_THINKER_TRANSLATION_DECODER_MODEL_ADDR,
                               CONFIG_THINKER_TRANSLATION_DECODER_MODEL_SIZE, "decoder") != 0) {
        return -1;
    }
    uint64_t total_start = lisa_os_get_tick_ms();
    while (generated_count < TRANSLATION_SEQUENCE_LENGTH) {
        tData output;
        uint32_t token_dimensions[] = {1U, generated_count};
        uint32_t mask_dimensions[] = {1U, TRANSLATION_ATTENTION_HEADS, generated_count, generated_count};
        uint32_t output_dimensions[] = {1U, generated_count, TRANSLATION_TARGET_VOCAB_SIZE};
        uint32_t token_bytes = generated_count * sizeof(s_token_ids[0]);
        uint32_t mask_bytes = TRANSLATION_ATTENTION_HEADS * generated_count * generated_count;

        translation_prepare_causal_mask(generated_count);
        if (translation_set_input(decoder.executor, 1, s_encoder_memory, memory_bytes, Int8, memory_dimensions,
                                  sizeof(memory_dimensions) / sizeof(memory_dimensions[0])) != 0) {
            goto out;
        }

        if (translation_set_input(decoder.executor, 0, s_token_ids, token_bytes, Int64, token_dimensions,
                                  sizeof(token_dimensions) / sizeof(token_dimensions[0])) != 0) {
            goto out;
        }
        if (translation_set_input(decoder.executor, 2, s_causal_mask, mask_bytes, Int8, mask_dimensions,
                                  sizeof(mask_dimensions) / sizeof(mask_dimensions[0])) != 0) {
            goto out;
        }
        if (!translation_status_ok(tUpdateShape(decoder.executor, NULL, NULL, 0), "decoder tUpdateShape") ||
            !translation_status_ok(tForward(decoder.executor), "decoder tForward") ||
            !translation_status_ok(tGetOutput(decoder.executor, 0, &output), "decoder tGetOutput")) {
            goto out;
        }
        if (output.dptr_ == NULL ||
            !translation_tensor_matches(&output, Int8, output_dimensions,
                                        sizeof(output_dimensions) / sizeof(output_dimensions[0]))) {
            LOGE("unexpected decoder output: ptr=%p dtype=0x%x ndim=%u elements=%u", output.dptr_, output.dtype_,
                 output.shape_.ndim_, translation_tensor_elements(&output));
            goto out;
        }

        const int8_t *scores = (const int8_t *)output.dptr_;
        const int8_t *step_scores = scores + (generated_count - 1U) * TRANSLATION_TARGET_VOCAB_SIZE;
        if (generated_count == 1U) {
            translation_log_int8_range("decoder first step", step_scores, TRANSLATION_TARGET_VOCAB_SIZE);
        }
        uint16_t best_id = 0U;
        int8_t best_score = step_scores[0];
        for (uint16_t token_id = 1U; token_id < TRANSLATION_TARGET_VOCAB_SIZE; token_id++) {
            if (step_scores[token_id] > best_score) {
                best_score = step_scores[token_id];
                best_id = token_id;
            }
        }

        LOGD("decoder step=%u token=%u score=%d", generated_count, best_id, best_score);
        if (best_id == TRANSLATION_EOS_ID) {
            status = 0;
            break;
        }
        if (translation_append_token(result, result_size, &result_length, best_id) != 0) {
            goto out;
        }
        s_token_ids[generated_count++] = best_id;
    }

    if (generated_count == TRANSLATION_SEQUENCE_LENGTH) {
        LOGW("decoder reached the maximum output length without EOS");
        status = 0;
    }
    LOGI("decoder forward total cost: %llu ms steps=%u", (unsigned long long)(lisa_os_get_tick_ms() - total_start),
         generated_count);

out:
    translation_model_close(&decoder);
    return status;
}

int offline_translation_init(void)
{
    if (s_initialized) {
        return 0;
    }

    if (translation_vocab_init() != 0) {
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
    if (!translation_status_ok(tInitialize(), "tInitialize")) {
        dma_uninit(ALG_DMA_CH);
        s_dma_ready = false;
        return -1;
    }

    s_initialized = true;
    return 0;
}

int offline_translation_translate(const char *sentence, char *result, size_t result_size)
{
    uint32_t unknown_count = 0U;
    uint32_t source_length = 0U;

    if (!s_initialized || result == NULL || result_size == 0U) {
        return -1;
    }
    if (translation_encode_sentence(sentence, &unknown_count, &source_length) != 0 ||
        translation_run_encoder(source_length) != 0 ||
        translation_run_decoder(source_length, result, result_size) != 0) {
        return -1;
    }

    if (unknown_count > 0U) {
        LOGW("translation completed with %u unknown source tokens", unknown_count);
    }
    return 0;
}

int offline_translation_deinit(void)
{
    if (!s_initialized) {
        return 0;
    }

    (void)tUninitialize();
    if (s_dma_ready) {
        dma_uninit(ALG_DMA_CH);
        s_dma_ready = false;
    }
    s_initialized = false;
    return 0;
}
