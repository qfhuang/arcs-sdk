/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef WEBRTC_VIDEO_CHUNK_H
#define WEBRTC_VIDEO_CHUNK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VIDEO_CHUNK_MAGIC 0x4d4a5047UL
#define VIDEO_CHUNK_VERSION 1U
#define VIDEO_CHUNK_HEADER_SIZE 24U
#define VIDEO_CHUNK_PAYLOAD_SIZE 960U
#define VIDEO_CHUNK_FLAG_START 0x01U
#define VIDEO_CHUNK_FLAG_END 0x02U
#define VIDEO_CHUNK_FLAG_MASK (VIDEO_CHUNK_FLAG_START | VIDEO_CHUNK_FLAG_END)

typedef struct {
    uint8_t flags;
    uint32_t frame_id;
    uint32_t frame_size;
    uint32_t offset;
    uint16_t payload_size;
    const uint8_t *payload;
} video_chunk_view_t;

typedef struct {
    uint8_t *buffer;
    size_t capacity;
    uint32_t frame_id;
    uint32_t frame_size;
    uint32_t next_offset;
    uint32_t completed_frames;
    uint32_t invalid_chunks;
    uint32_t incomplete_frames;
    uint8_t active;
} video_chunk_reassembler_t;

size_t video_chunk_encode(uint8_t *output, size_t output_size,
                          uint8_t flags, uint32_t frame_id,
                          uint32_t frame_size, uint32_t offset,
                          const uint8_t *payload, uint16_t payload_size);

int video_chunk_parse(const uint8_t *message, size_t message_size,
                      size_t max_frame_size, video_chunk_view_t *view);

void video_chunk_reassembler_init(video_chunk_reassembler_t *ctx,
                                  uint8_t *buffer, size_t capacity);
void video_chunk_reassembler_reset(video_chunk_reassembler_t *ctx);

/* Returns 1 for a complete frame, 0 for an accepted partial frame, and -1 on error. */
int video_chunk_reassembler_push(video_chunk_reassembler_t *ctx,
                                 const uint8_t *message, size_t message_size,
                                 const uint8_t **frame, size_t *frame_size);

int video_chunk_is_jpeg(const uint8_t *frame, size_t frame_size);

#ifdef __cplusplus
}
#endif

#endif /* WEBRTC_VIDEO_CHUNK_H */
