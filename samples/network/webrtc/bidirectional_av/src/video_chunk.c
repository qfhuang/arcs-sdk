/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "video_chunk.h"

#include <string.h>

static uint16_t read_be16(const uint8_t *data)
{
    return (uint16_t)(((uint16_t)data[0] << 8) | data[1]);
}

static uint32_t read_be32(const uint8_t *data)
{
    return ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
           ((uint32_t)data[2] << 8) | data[3];
}

static void write_be16(uint8_t *data, uint16_t value)
{
    data[0] = (uint8_t)(value >> 8);
    data[1] = (uint8_t)value;
}

static void write_be32(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)(value >> 24);
    data[1] = (uint8_t)(value >> 16);
    data[2] = (uint8_t)(value >> 8);
    data[3] = (uint8_t)value;
}

size_t video_chunk_encode(uint8_t *output, size_t output_size,
                          uint8_t flags, uint32_t frame_id,
                          uint32_t frame_size, uint32_t offset,
                          const uint8_t *payload, uint16_t payload_size)
{
    size_t message_size = VIDEO_CHUNK_HEADER_SIZE + (size_t)payload_size;

    if (output == NULL || payload == NULL || payload_size == 0U ||
        payload_size > VIDEO_CHUNK_PAYLOAD_SIZE || output_size < message_size ||
        (flags & ~VIDEO_CHUNK_FLAG_MASK) != 0U || frame_size == 0U ||
        offset > frame_size || (uint32_t)payload_size > frame_size - offset ||
        (((flags & VIDEO_CHUNK_FLAG_START) != 0U) != (offset == 0U)) ||
        (((flags & VIDEO_CHUNK_FLAG_END) != 0U) !=
         (offset + (uint32_t)payload_size == frame_size))) {
        return 0U;
    }

    write_be32(output, VIDEO_CHUNK_MAGIC);
    output[4] = VIDEO_CHUNK_VERSION;
    output[5] = flags;
    write_be16(output + 6, VIDEO_CHUNK_HEADER_SIZE);
    write_be32(output + 8, frame_id);
    write_be32(output + 12, frame_size);
    write_be32(output + 16, offset);
    write_be16(output + 20, payload_size);
    write_be16(output + 22, 0U);
    memcpy(output + VIDEO_CHUNK_HEADER_SIZE, payload, payload_size);
    return message_size;
}

int video_chunk_parse(const uint8_t *message, size_t message_size,
                      size_t max_frame_size, video_chunk_view_t *view)
{
    uint32_t frame_size;
    uint32_t offset;
    uint16_t payload_size;
    uint8_t flags;

    if (message == NULL || view == NULL ||
        message_size < VIDEO_CHUNK_HEADER_SIZE) {
        return -1;
    }

    flags = message[5];
    frame_size = read_be32(message + 12);
    offset = read_be32(message + 16);
    payload_size = read_be16(message + 20);

    if (read_be32(message) != VIDEO_CHUNK_MAGIC ||
        message[4] != VIDEO_CHUNK_VERSION ||
        (flags & ~VIDEO_CHUNK_FLAG_MASK) != 0U ||
        read_be16(message + 6) != VIDEO_CHUNK_HEADER_SIZE ||
        read_be16(message + 22) != 0U || payload_size == 0U ||
        payload_size > VIDEO_CHUNK_PAYLOAD_SIZE ||
        message_size != VIDEO_CHUNK_HEADER_SIZE + (size_t)payload_size ||
        frame_size == 0U || frame_size > max_frame_size ||
        offset > frame_size || (uint32_t)payload_size > frame_size - offset ||
        (((flags & VIDEO_CHUNK_FLAG_START) != 0U) != (offset == 0U)) ||
        (((flags & VIDEO_CHUNK_FLAG_END) != 0U) !=
         (offset + (uint32_t)payload_size == frame_size))) {
        return -1;
    }

    view->flags = flags;
    view->frame_id = read_be32(message + 8);
    view->frame_size = frame_size;
    view->offset = offset;
    view->payload_size = payload_size;
    view->payload = message + VIDEO_CHUNK_HEADER_SIZE;
    return 0;
}

void video_chunk_reassembler_init(video_chunk_reassembler_t *ctx,
                                  uint8_t *buffer, size_t capacity)
{
    if (ctx == NULL) {
        return;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->buffer = buffer;
    ctx->capacity = capacity;
}

void video_chunk_reassembler_reset(video_chunk_reassembler_t *ctx)
{
    if (ctx == NULL) {
        return;
    }
    ctx->active = 0U;
    ctx->frame_size = 0U;
    ctx->next_offset = 0U;
}

int video_chunk_reassembler_push(video_chunk_reassembler_t *ctx,
                                 const uint8_t *message, size_t message_size,
                                 const uint8_t **frame, size_t *frame_size)
{
    video_chunk_view_t chunk;

    if (ctx == NULL || ctx->buffer == NULL || frame == NULL || frame_size == NULL) {
        return -1;
    }
    *frame = NULL;
    *frame_size = 0U;

    if (video_chunk_parse(message, message_size, ctx->capacity, &chunk) != 0) {
        ctx->invalid_chunks++;
        return -1;
    }

    if (ctx->active && chunk.frame_id != ctx->frame_id) {
        ctx->incomplete_frames++;
        video_chunk_reassembler_reset(ctx);
    }

    if ((chunk.flags & VIDEO_CHUNK_FLAG_START) != 0U) {
        if (ctx->active) {
            ctx->incomplete_frames++;
        }
        ctx->active = 1U;
        ctx->frame_id = chunk.frame_id;
        ctx->frame_size = chunk.frame_size;
        ctx->next_offset = 0U;
    } else if (!ctx->active) {
        ctx->invalid_chunks++;
        return -1;
    }

    if (chunk.frame_id != ctx->frame_id || chunk.frame_size != ctx->frame_size ||
        chunk.offset != ctx->next_offset) {
        ctx->invalid_chunks++;
        if (ctx->active) {
            ctx->incomplete_frames++;
        }
        video_chunk_reassembler_reset(ctx);
        return -1;
    }

    memcpy(ctx->buffer + chunk.offset, chunk.payload, chunk.payload_size);
    ctx->next_offset += chunk.payload_size;

    if ((chunk.flags & VIDEO_CHUNK_FLAG_END) == 0U) {
        return 0;
    }

    if (ctx->next_offset != ctx->frame_size) {
        ctx->invalid_chunks++;
        ctx->incomplete_frames++;
        video_chunk_reassembler_reset(ctx);
        return -1;
    }

    *frame = ctx->buffer;
    *frame_size = ctx->frame_size;
    ctx->completed_frames++;
    video_chunk_reassembler_reset(ctx);
    return 1;
}

int video_chunk_is_jpeg(const uint8_t *frame, size_t frame_size)
{
    return frame != NULL && frame_size >= 4U &&
           frame[0] == 0xffU && frame[1] == 0xd8U &&
           frame[frame_size - 2U] == 0xffU &&
           frame[frame_size - 1U] == 0xd9U;
}
