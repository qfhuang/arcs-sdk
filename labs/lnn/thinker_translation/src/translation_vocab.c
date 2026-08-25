/*
 * Copyright (c) 2026 Anhui Listenai Co., Ltd.
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "translation_vocab"

#include "translation_vocab.h"

#include <lisa_log.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VOCAB_RESOURCE_VERSION (1U)

typedef struct {
    uint8_t magic[8];
    uint32_t version;
    uint32_t total_size;
    uint32_t source_count;
    uint32_t target_count;
    uint32_t source_offsets_offset;
    uint32_t source_ids_offset;
    uint32_t source_strings_offset;
    uint32_t target_offsets_offset;
    uint32_t target_strings_offset;
    uint32_t payload_crc32;
} vocab_resource_header_t;

_Static_assert(sizeof(vocab_resource_header_t) == 48U, "unexpected vocabulary header layout");

static const uint8_t s_vocab_magic[8] = {'L', 'N', 'N', 'V', 'O', 'C', '1', '\0'};
static const vocab_resource_header_t *s_header;
static const uint32_t *s_source_offsets;
static const uint16_t *s_source_ids;
static const char *s_source_strings;
static const uint32_t *s_target_offsets;
static const char *s_target_strings;

static bool vocab_range_valid(uint32_t offset, uint32_t size, uint32_t total_size)
{
    return offset <= total_size && size <= total_size - offset;
}

static uint32_t vocab_crc32(const uint8_t *data, uint32_t size)
{
    uint32_t crc = UINT32_MAX;

    for (uint32_t i = 0; i < size; i++) {
        crc ^= data[i];
        for (uint32_t bit = 0; bit < 8U; bit++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1U) ^ (0xEDB88320U & mask);
        }
    }

    return ~crc;
}

int translation_vocab_init(void)
{
    const uint8_t *resource = (const uint8_t *)(uintptr_t)CONFIG_THINKER_TRANSLATION_VOCAB_ADDR;
    const vocab_resource_header_t *header = (const vocab_resource_header_t *)resource;

    if (s_header != NULL) {
        return 0;
    }

    if (CONFIG_THINKER_TRANSLATION_VOCAB_SIZE < sizeof(*header)) {
        LOGE("vocabulary resource is too small: %u", (uint32_t)CONFIG_THINKER_TRANSLATION_VOCAB_SIZE);
        return -1;
    }
    if (memcmp(header->magic, s_vocab_magic, sizeof(s_vocab_magic)) != 0 || header->version != VOCAB_RESOURCE_VERSION) {
        LOGE("invalid vocabulary header at 0x%08x", (uint32_t)CONFIG_THINKER_TRANSLATION_VOCAB_ADDR);
        return -1;
    }
    if (header->total_size != CONFIG_THINKER_TRANSLATION_VOCAB_SIZE) {
        LOGE("vocabulary size mismatch: header=%u config=%u", header->total_size,
             (uint32_t)CONFIG_THINKER_TRANSLATION_VOCAB_SIZE);
        return -1;
    }
    if (header->source_count != TRANSLATION_SOURCE_VOCAB_SIZE ||
        header->target_count != TRANSLATION_TARGET_VOCAB_SIZE) {
        LOGE("vocabulary count mismatch: source=%u target=%u", header->source_count, header->target_count);
        return -1;
    }

    uint32_t source_offsets_size = (header->source_count + 1U) * sizeof(uint32_t);
    uint32_t source_ids_size = header->source_count * sizeof(uint16_t);
    uint32_t target_offsets_size = (header->target_count + 1U) * sizeof(uint32_t);
    if (!vocab_range_valid(header->source_offsets_offset, source_offsets_size, header->total_size) ||
        !vocab_range_valid(header->source_ids_offset, source_ids_size, header->total_size) ||
        !vocab_range_valid(header->source_strings_offset, 1U, header->total_size) ||
        !vocab_range_valid(header->target_offsets_offset, target_offsets_size, header->total_size) ||
        !vocab_range_valid(header->target_strings_offset, 1U, header->total_size)) {
        LOGE("vocabulary table offset is out of range");
        return -1;
    }

    uint32_t actual_crc = vocab_crc32(resource + sizeof(*header), header->total_size - sizeof(*header));
    if (actual_crc != header->payload_crc32) {
        LOGE("vocabulary CRC mismatch: expected=0x%08x actual=0x%08x", header->payload_crc32, actual_crc);
        return -1;
    }

    const uint32_t *source_offsets = (const uint32_t *)(resource + header->source_offsets_offset);
    const uint32_t *target_offsets = (const uint32_t *)(resource + header->target_offsets_offset);
    uint32_t source_string_bytes = header->target_offsets_offset - header->source_strings_offset;
    uint32_t target_string_bytes = header->total_size - header->target_strings_offset;
    if (source_offsets[header->source_count] > source_string_bytes ||
        target_offsets[header->target_count] > target_string_bytes) {
        LOGE("vocabulary string table is out of range");
        return -1;
    }

    s_header = header;
    s_source_offsets = source_offsets;
    s_source_ids = (const uint16_t *)(resource + header->source_ids_offset);
    s_source_strings = (const char *)(resource + header->source_strings_offset);
    s_target_offsets = target_offsets;
    s_target_strings = (const char *)(resource + header->target_strings_offset);

    LOGI("vocabulary ready: source=%u target=%u size=%u", header->source_count, header->target_count,
         header->total_size);
    return 0;
}

int translation_vocab_source_id(const char *token, uint16_t *token_id)
{
    if (s_header == NULL || token == NULL || token_id == NULL) {
        return -1;
    }

    uint32_t low = 0U;
    uint32_t high = s_header->source_count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2U;
        const char *candidate = s_source_strings + s_source_offsets[middle];
        int comparison = strcmp(token, candidate);

        if (comparison == 0) {
            *token_id = s_source_ids[middle];
            return 0;
        }
        if (comparison < 0) {
            high = middle;
        } else {
            low = middle + 1U;
        }
    }

    return -1;
}

const char *translation_vocab_target_token(uint16_t token_id)
{
    if (s_header == NULL || token_id >= s_header->target_count) {
        return NULL;
    }

    return s_target_strings + s_target_offsets[token_id];
}
