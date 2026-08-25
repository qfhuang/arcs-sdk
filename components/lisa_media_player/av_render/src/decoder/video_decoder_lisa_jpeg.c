/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "av_render_internal.h"

#include <errno.h>
#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#if defined(CONFIG_AVI_PLAYER_LISA_JPEG_SOFT_FALLBACK)
#if defined(__has_include)
#if __has_include(<jpeglib.h>)
#include <jpeglib.h>
#define AV_RENDER_HW_FALLBACK_HAVE_JPEGLIB 1
#else
#define AV_RENDER_HW_FALLBACK_HAVE_JPEGLIB 0
#endif
#else
#include <jpeglib.h>
#define AV_RENDER_HW_FALLBACK_HAVE_JPEGLIB 1
#endif
#endif
#if defined(CONFIG_AVI_PLAYER_VIDEO_DECODER_LISA_JPEG)
#include <lisa_jpeg.h>
#endif
#include <lisa_log.h>
#include <lisa_mem.h>
#include <lisa_queue.h>
#include <lisa_thread.h>
#include <lisa_time.h>

#ifndef LOG_TAG
#define LOG_TAG "av_vdec_hw"
#endif

#if defined(CONFIG_AVI_PLAYER_VIDEO_DECODER_LISA_JPEG)

#if defined(CONFIG_AVI_PLAYER_LISA_JPEG_SOFT_FALLBACK) && AV_RENDER_HW_FALLBACK_HAVE_JPEGLIB
typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jump_buffer;
} lisa_jpeg_fallback_error_t;

static void lisa_jpeg_fallback_error_exit(j_common_ptr cinfo)
{
    lisa_jpeg_fallback_error_t *err =
        (lisa_jpeg_fallback_error_t *)cinfo->err;

    longjmp(err->jump_buffer, 1);
}
#endif

#if defined(CONFIG_LISA_JPEG_DECODE_GPDMA_IN_CH)
#define AV_RENDER_LISA_JPEG_DECODE_GPDMA_IN_CH ((csk_gpdma_ch_t)CONFIG_LISA_JPEG_DECODE_GPDMA_IN_CH)
#else
#define AV_RENDER_LISA_JPEG_DECODE_GPDMA_IN_CH gp_dma_ch2
#endif

#if defined(CONFIG_LISA_JPEG_DECODE_GPDMA_OUT_CH)
#define AV_RENDER_LISA_JPEG_DECODE_GPDMA_OUT_CH ((csk_gpdma_ch_t)CONFIG_LISA_JPEG_DECODE_GPDMA_OUT_CH)
#else
#define AV_RENDER_LISA_JPEG_DECODE_GPDMA_OUT_CH gp_dma_ch3
#endif

#if defined(CONFIG_LISA_JPEG_DECODE_DMA2D_CH)
#define AV_RENDER_LISA_JPEG_DECODE_DMA2D_CH ((csk_dma2d_ch_t)CONFIG_LISA_JPEG_DECODE_DMA2D_CH)
#else
#define AV_RENDER_LISA_JPEG_DECODE_DMA2D_CH dma_2d_ch9
#endif

typedef struct {
    uint8_t *jpeg;
    uint32_t size;
    uint32_t pts_ms;

    av_render_free_fn_t free_fn;
    void *free_user;
} lisa_jpeg_pkt_t;

/* 硬件解码输出经 GPDMA 搬运，目的地址必须 32 字节对齐（与 lisa_jpeg_decoder.c
 * 的 JPEG_DEC_GPDMA_ADDR_ALIGNMENT 一致）。lisa_mem_alloc 只保证 4 字节，
 * 因此凡是要交给硬件写入的 RGB565 buffer 都必须显式按此对齐分配。 */
#define AV_RENDER_JPEG_DEC_ALIGN 32U

#if defined(CONFIG_AVI_PLAYER_LISA_JPEG_MAX_INPUT_BYTES)
#define AV_RENDER_LISA_JPEG_MAX_INPUT_BYTES ((uint32_t)CONFIG_AVI_PLAYER_LISA_JPEG_MAX_INPUT_BYTES)
#else
#define AV_RENDER_LISA_JPEG_MAX_INPUT_BYTES 65536U
#endif

static inline bool rgb565_buf_aligned(const void *p)
{
    return ((uintptr_t)p & (AV_RENDER_JPEG_DEC_ALIGN - 1U)) == 0U;
}

/* 与 av_render.c 的 release_buf() 同一套约定：free_fn 为空表示 buffer 来自
 * lisa_mem_alloc，由调用方直接 free。 */
static inline void release_frame_buf(uint8_t *data, av_render_free_fn_t free_fn, void *free_user)
{
    if (!data) {
        return;
    }
    if (free_fn) {
        free_fn(data, free_user);
    } else {
        lisa_mem_free(data);
    }
}

static int rgb565_layout(uint16_t w, uint16_t h, uint16_t slots,
                         uint32_t *slot_size, uint32_t *pool_size)
{
    uint64_t one_slot;

    if (w == 0U || h == 0U || slots == 0U || slot_size == NULL) {
        return -EINVAL;
    }

    one_slot = (uint64_t)w * (uint64_t)h * 2U;
    /* 槽间距也要向上对齐，否则池里只有第一个槽满足 GPDMA 对齐要求。 */
    one_slot = (one_slot + (AV_RENDER_JPEG_DEC_ALIGN - 1U)) &
               ~(uint64_t)(AV_RENDER_JPEG_DEC_ALIGN - 1U);
    if (one_slot > UINT32_MAX || one_slot > UINT32_MAX / slots) {
        return -EMSGSIZE;
    }

    *slot_size = (uint32_t)one_slot;
    if (pool_size != NULL) {
        *pool_size = (uint32_t)one_slot * slots;
    }
    return 0;
}

static inline void free_lisa_jpeg_pkt(lisa_jpeg_pkt_t *pkt)
{
    if (!pkt || !pkt->jpeg) {
        return;
    }
    if (pkt->free_fn) {
        pkt->free_fn(pkt->jpeg, pkt->free_user);
    } else {
        lisa_mem_free(pkt->jpeg);
    }
    pkt->jpeg = NULL;
}

static bool should_log_every(uint64_t *last_ms, uint32_t period_ms)
{
    uint64_t now = lisa_os_get_tick_ms();
    if (*last_ms == 0 || (now - *last_ms) >= period_ms) {
        *last_ms = now;
        return true;
    }
    return false;
}

static void rgb565_pool_release(void *data, void *user)
{
    av_render_t *r = (av_render_t *)user;
    if (!data) {
        return;
    }
    if (!r || !r->video_rgb_pool_q) {
        return;
    }

    void *ptr = data;
    (void)lisa_queue_push(r->video_rgb_pool_q, &ptr, sizeof(ptr), 0);
}

static int rgb565_pool_init_if_needed(av_render_t *r, uint16_t w, uint16_t h)
{
    if (!r || w == 0 || h == 0) {
        return -EINVAL;
    }

    if (r->video_rgb_pool_q && r->video_rgb_pool_mem) {
        uint32_t need;
        if (rgb565_layout(w, h, 1U, &need, NULL) != 0) {
            return -EMSGSIZE;
        }
        return (need == r->video_rgb_pool_slot_size) ? 0 : -ENOTSUP;
    }

    uint16_t slots = 3;
    if (r->cfg.video_queue_depth > 0) {
        uint32_t want = r->cfg.video_queue_depth + 2U;
        if (want > 8U) {
            want = 8U;
        }
        if (want > slots) {
            slots = (uint16_t)want;
        }
    }

    uint32_t slot_size;
    uint32_t pool_size;
    int layout_ret = rgb565_layout(w, h, slots, &slot_size, &pool_size);
    if (layout_ret != 0) {
        return layout_ret;
    }

    uint8_t *mem = (uint8_t *)lisa_mem_align_try_alloc(
        AV_RENDER_JPEG_DEC_ALIGN, pool_size);
    if (!mem) {
        return -ENOMEM;
    }

    lisa_queue_t *q = lisa_queue_create(slots, (uint8_t *)"av_vrgb", sizeof(void *));
    if (!q) {
        lisa_mem_free(mem);
        return -ENOMEM;
    }

    r->video_rgb_pool_mem = mem;
    r->video_rgb_pool_q = q;
    r->video_rgb_pool_slot_size = slot_size;
    r->video_rgb_pool_slots = slots;

    for (uint16_t i = 0; i < slots; i++) {
        void *ptr = (void *)(mem + (uint32_t)i * slot_size);
        (void)lisa_queue_push(q, &ptr, sizeof(ptr), 0);
    }

    return 0;
}

static void *rgb565_pool_take(av_render_t *r)
{
    if (!r || !r->video_rgb_pool_q) {
        return NULL;
    }
    void *ptr = NULL;
    if (lisa_queue_pop(r->video_rgb_pool_q, &ptr, sizeof(ptr), 0) != LISA_OK) {
        return NULL;
    }
    return ptr;
}

static int decode_mjpeg_to_rgb565_hw(av_render_t *r,
                                     lisa_jpeg_decoder_t *dec_ctx,
                                     const uint8_t *jpeg_data,
                                     uint32_t jpeg_size,
                                     uint32_t pts_ms,
                                     uint8_t **out_rgb,
                                     uint16_t *out_w,
                                     uint16_t *out_h,
                                     av_render_free_fn_t *out_free_fn,
                                     void **out_free_user,
                                     bool allow_sw_fallback)
{
    if (!r || !dec_ctx || !jpeg_data || jpeg_size == 0 || !out_rgb || !out_w || !out_h ||
        !out_free_fn || !out_free_user) {
        return -EINVAL;
    }

    if (!r->video_stream_set || r->video_info.width == 0 || r->video_info.height == 0) {
        return -EINVAL;
    }

    uint16_t exp_w = r->video_info.width;
    uint16_t exp_h = r->video_info.height;
    uint32_t out_size;
    int layout_ret = rgb565_layout(exp_w, exp_h, 1U, &out_size, NULL);
    if (layout_ret != 0) {
        return layout_ret;
    }

    uint8_t *rgb = NULL;
    av_render_free_fn_t free_fn = NULL;
    void *free_user = NULL;

    /* 优先复用 renderer 提供的帧 buffer。软解路径（video_decoder_mjpeg.c）一直
     * 是这么做的，硬解路径此前直接建自己的池，导致同一份画面在 renderer 帧槽和
     * 解码器私有池里各占一份，PSRAM 被双份帧缓冲吃满后解码整体失败。 */
    uint8_t *renderer_rgb = NULL;
    av_render_free_fn_t renderer_free_fn = NULL;
    void *renderer_free_user = NULL;
    int acquire_ret = av_render_acquire_rgb565(r, (uint32_t)exp_w * (uint32_t)exp_h * 2U, exp_w,
                                               exp_h, pts_ms, &renderer_rgb, &renderer_free_fn,
                                               &renderer_free_user);
    if (acquire_ret == 0) {
        /* renderer 不保证按 GPDMA 对齐分配；不满足就还回去走自有池，
         * 否则硬件会往错位地址写。 */
        if (rgb565_buf_aligned(renderer_rgb)) {
            rgb = renderer_rgb;
            free_fn = renderer_free_fn;
            free_user = renderer_free_user;
        } else {
            release_frame_buf(renderer_rgb, renderer_free_fn, renderer_free_user);
        }
    } else if (acquire_ret != -ENOTSUP) {
        return acquire_ret;
    }

    if (!rgb && rgb565_pool_init_if_needed(r, exp_w, exp_h) == 0) {
        rgb = (uint8_t *)rgb565_pool_take(r);
        if (rgb) {
            free_fn = rgb565_pool_release;
            free_user = (void *)r;
        }
    }

    if (!rgb) {
        return -EAGAIN;
    }

    uint16_t dec_w = 0;
    uint16_t dec_h = 0;
#if defined(CONFIG_AVI_PLAYER_LISA_JPEG_SOFT_FALLBACK) && AV_RENDER_HW_FALLBACK_HAVE_JPEGLIB
    int volatile sw_fallback_ok = 0;
    bool volatile decompressor_created = false;
    struct jpeg_decompress_struct cinfo;
    lisa_jpeg_fallback_error_t jerr;
    JSAMPROW row_pointer[1];
#endif

    int32_t ret;
    dec_w = 0;
    dec_h = 0;
    ret = lisa_jpeg_decode(dec_ctx, jpeg_data, jpeg_size, rgb, out_size,
                           &dec_w, &dec_h);
    if (ret == 0 && dec_w != 0 && dec_h != 0 && (dec_w != exp_w || dec_h != exp_h)) {
        LISA_LOGW(LOG_TAG, "unexpected jpeg decode size %ux%u, expect %ux%u",
                  (unsigned int)dec_w,
                  (unsigned int)dec_h,
                  (unsigned int)exp_w,
                  (unsigned int)exp_h);
        ret = -EIO;
    }
    if (ret != 0 || dec_w == 0 || dec_h == 0) {
#if defined(CONFIG_AVI_PLAYER_LISA_JPEG_SOFT_FALLBACK) && AV_RENDER_HW_FALLBACK_HAVE_JPEGLIB
        if (allow_sw_fallback) {
            memset(&cinfo, 0, sizeof(cinfo));
            cinfo.err = jpeg_std_error(&jerr.pub);
            jerr.pub.error_exit = lisa_jpeg_fallback_error_exit;
            if (setjmp(jerr.jump_buffer) == 0) {
                jpeg_create_decompress(&cinfo);
                decompressor_created = true;
                jpeg_mem_src(&cinfo, jpeg_data, jpeg_size);

                if (jpeg_read_header(&cinfo, TRUE) == JPEG_HEADER_OK) {
                    cinfo.out_color_space = JCS_RGB565;
                    cinfo.dither_mode = JDITHER_NONE;
                    cinfo.do_fancy_upsampling = FALSE;
                    cinfo.do_block_smoothing = FALSE;
                    cinfo.two_pass_quantize = FALSE;
                    cinfo.dct_method = JDCT_IFAST;

                    jpeg_calc_output_dimensions(&cinfo);
                    if (cinfo.output_width == (JDIMENSION)exp_w &&
                        cinfo.output_height == (JDIMENSION)exp_h) {
                        jpeg_start_decompress(&cinfo);
                        while (cinfo.output_scanline < cinfo.output_height) {
                            row_pointer[0] =
                                &rgb[cinfo.output_scanline * ((uint32_t)exp_w * 2U)];
                            (void)jpeg_read_scanlines(&cinfo, row_pointer, 1);
                        }
                        jpeg_finish_decompress(&cinfo);
                        sw_fallback_ok = 1;
                        dec_w = exp_w;
                        dec_h = exp_h;
                    }
                }
            }
            if (decompressor_created) {
                jpeg_destroy_decompress(&cinfo);
            }

            if (sw_fallback_ok) {
                LISA_LOGW(LOG_TAG, "hw jpeg decode failed(ret=%d), fallback to sw decoder", ret);
                *out_rgb = rgb;
                *out_w = dec_w;
                *out_h = dec_h;
                *out_free_fn = free_fn;
                *out_free_user = free_user;
                return 0;
            }
        }
#endif

        LISA_LOGW(LOG_TAG, "hw jpeg decode failed(ret=%d), drop frame", ret);
        release_frame_buf(rgb, free_fn, free_user);
        return -EIO;
    }

    *out_rgb = rgb;
    *out_w = dec_w;
    *out_h = dec_h;
    *out_free_fn = free_fn;
    *out_free_user = free_user;
    return 0;
}

static void vdec_thread_entry(void *arg)
{
    av_render_t *r = (av_render_t *)arg;
    lisa_jpeg_decoder_t dec_ctx;
    lisa_jpeg_decode_cfg_t dec_cfg = {
        .scale = LISA_JPEG_SCALE_NONE,
        .out_format = LISA_JPEG_PIXEL_FORMAT_RGB565,
        .gpdma_in_ch = AV_RENDER_LISA_JPEG_DECODE_GPDMA_IN_CH,
        .gpdma_out_ch = AV_RENDER_LISA_JPEG_DECODE_GPDMA_OUT_CH,
        .dma2d_strip_mcu_rows = 1U,
        .dma2d_ch = AV_RENDER_LISA_JPEG_DECODE_DMA2D_CH,
    };
    bool decoder_initialized = false;

    uint64_t stat_last_ms = 0;
    uint64_t oversize_last_log_ms = 0;
    uint32_t decoded = 0;
    uint32_t dropped = 0;
    uint32_t drop_decode_err = 0;
    uint32_t drop_vq_full = 0;
    uint32_t drop_older_pkt = 0;

    memset(&dec_ctx, 0, sizeof(dec_ctx));
    int32_t init_ret = lisa_jpeg_decoder_init(&dec_ctx, &dec_cfg);
    if (init_ret != 0) {
        LISA_LOGE(LOG_TAG, "jpeg decoder init failed: %d", init_ret);
        goto thread_cleanup;
    }
    decoder_initialized = true;

    init_ret = lisa_jpeg_decoder_reserve_input(
        &dec_ctx, AV_RENDER_LISA_JPEG_MAX_INPUT_BYTES);
    if (init_ret != 0) {
        LISA_LOGE(LOG_TAG, "jpeg input reserve failed: size=%u ret=%d",
                  (unsigned)AV_RENDER_LISA_JPEG_MAX_INPUT_BYTES, init_ret);
        goto thread_cleanup;
    }

    while (!r->should_stop) {
        lisa_jpeg_pkt_t pkt = {0};
        if (lisa_queue_pop(r->video_codec_q, &pkt, sizeof(pkt), 50) != LISA_OK) {
            continue;
        }

        while (r->video_codec_q && lisa_queue_waiting(r->video_codec_q) > 0) {
            lisa_jpeg_pkt_t newer = {0};
            if (lisa_queue_pop(r->video_codec_q, &newer, sizeof(newer), 0) != LISA_OK) {
                break;
            }
            free_lisa_jpeg_pkt(&pkt);
            pkt = newer;
            dropped++;
            drop_older_pkt++;
        }

        if (!pkt.jpeg || pkt.size == 0) {
            free_lisa_jpeg_pkt(&pkt);
            continue;
        }
        if (pkt.size > AV_RENDER_LISA_JPEG_MAX_INPUT_BYTES) {
            if (should_log_every(&oversize_last_log_ms, 1000U)) {
                LISA_LOGW(LOG_TAG, "drop oversized jpeg: size=%u max=%u",
                          (unsigned)pkt.size,
                          (unsigned)AV_RENDER_LISA_JPEG_MAX_INPUT_BYTES);
            }
            free_lisa_jpeg_pkt(&pkt);
            dropped++;
            drop_decode_err++;
            continue;
        }

        uint8_t *rgb565 = NULL;
        uint16_t w = 0;
        uint16_t h = 0;
        av_render_free_fn_t frame_free_fn = NULL;
        void *frame_free_user = NULL;

        bool allow_sw_fallback = true;
    #if defined(CONFIG_AVI_PLAYER_LISA_JPEG_SOFT_FALLBACK)
        uint32_t codec_q_wait = (r->video_codec_q ? lisa_queue_waiting(r->video_codec_q) : 0U);
        uint32_t video_q_wait = (r->video_q ? lisa_queue_waiting(r->video_q) : 0U);
        if (codec_q_wait > 0U || video_q_wait > 1U) {
            allow_sw_fallback = false;
        }
    #else
        allow_sw_fallback = false;
    #endif

        uint32_t frame_pts_ms = pkt.pts_ms;
        int ret = decode_mjpeg_to_rgb565_hw(r, &dec_ctx, pkt.jpeg, pkt.size,
                                            frame_pts_ms, &rgb565, &w, &h,
                                            &frame_free_fn, &frame_free_user,
                                            allow_sw_fallback);
        free_lisa_jpeg_pkt(&pkt);

        if (ret != 0) {
            dropped++;
            drop_decode_err++;
            continue;
        }

        av_render_video_frame_t frame = {
            .data = rgb565,
            .size = (uint32_t)((size_t)w * (size_t)h * 2),
            .width = w,
            .height = h,
            .pts_ms = frame_pts_ms,
            .free_fn = frame_free_fn,
            .free_user = frame_free_user,
        };

        if (lisa_queue_push(r->video_q, &frame, sizeof(frame), 30) != LISA_OK) {
            release_frame_buf(rgb565, frame_free_fn, frame_free_user);
            dropped++;
            drop_vq_full++;
        } else {
            decoded++;
        }

        if (should_log_every(&stat_last_ms, 1000)) {
#if defined(CONFIG_AVI_PLAYER_STATS_LOG)
            LISA_LOGI(LOG_TAG,
                      "hwjpeg stat: decoded=%u drop=%u (decode=%u vq=%u old=%u) q_wait=%u",
                      (unsigned)decoded,
                      (unsigned)dropped,
                      (unsigned)drop_decode_err,
                      (unsigned)drop_vq_full,
                      (unsigned)drop_older_pkt,
                      (unsigned)(r->video_codec_q ? lisa_queue_waiting(r->video_codec_q) : 0));
#endif
            decoded = 0;
            dropped = 0;
            drop_decode_err = 0;
            drop_vq_full = 0;
            drop_older_pkt = 0;
        }
    }

thread_cleanup:
    while (r->video_codec_q && lisa_queue_waiting(r->video_codec_q) > 0) {
        lisa_jpeg_pkt_t pkt = {0};
        if (lisa_queue_pop(r->video_codec_q, &pkt, sizeof(pkt), 0) != LISA_OK) {
            break;
        }
        free_lisa_jpeg_pkt(&pkt);
    }

    if (decoder_initialized) {
        lisa_jpeg_decoder_deinit(&dec_ctx);
    }

    if (r) {
        if (r->state_lock) {
            lisa_mutex_lock(r->state_lock, LISA_WAIT_FOREVER);
            r->video_codec_thread_exited = true;
            r->video_codec_thread = NULL;
            lisa_mutex_unlock(r->state_lock);
        } else {
            r->video_codec_thread_exited = true;
            r->video_codec_thread = NULL;
        }
    }
}

static int lisa_jpeg_open(av_render_t *r)
{
    uint32_t q_depth = 2;
#if defined(CONFIG_AVI_PLAYER_MJPEG_DECODE_QUEUE_DEPTH)
    q_depth = (uint32_t)CONFIG_AVI_PLAYER_MJPEG_DECODE_QUEUE_DEPTH;
    if (q_depth == 0) {
        q_depth = 2;
    }
#endif

    uint32_t stack_size = 24 * 1024;
#if defined(CONFIG_AVI_PLAYER_MJPEG_DECODE_THREAD_STACK_SIZE)
    stack_size = (uint32_t)CONFIG_AVI_PLAYER_MJPEG_DECODE_THREAD_STACK_SIZE;
    if (stack_size < 4096) {
        stack_size = 4096;
    }
#endif

    uint32_t priority = 2;
#if defined(CONFIG_AVI_PLAYER_MJPEG_DECODE_THREAD_PRIORITY)
    priority = (uint32_t)CONFIG_AVI_PLAYER_MJPEG_DECODE_THREAD_PRIORITY;
    if (priority == 0) {
        priority = 2;
    }
#endif

    if (!r) {
        return -EINVAL;
    }
    if (r->video_codec_q || r->video_codec_thread) {
        return 0;
    }

    r->video_codec_thread_exited = false;
    r->video_codec_q = lisa_queue_create(q_depth, (uint8_t *)"av_ljpeg", sizeof(lisa_jpeg_pkt_t));
    if (!r->video_codec_q) {
        return -ENOMEM;
    }

    lisa_thread_attr_t attr = {
        .name = (uint8_t *)"av_vdec_hw",
        .stack_size = stack_size,
        .priority = priority,
    };

    r->video_codec_thread = lisa_thread_create(&attr, vdec_thread_entry, r);
    if (!r->video_codec_thread) {
        lisa_queue_delete(r->video_codec_q);
        r->video_codec_q = NULL;
        return -ENOMEM;
    }

    return 0;
}

void av_render_lisa_jpeg_close(av_render_t *r)
{
    if (!r) {
        return;
    }

    if (r->video_codec_q) {
        while (lisa_queue_waiting(r->video_codec_q) > 0) {
            lisa_jpeg_pkt_t pkt = {0};
            if (lisa_queue_pop(r->video_codec_q, &pkt, sizeof(pkt), 0) != LISA_OK) {
                break;
            }
            if (pkt.jpeg) {
                if (pkt.free_fn) {
                    pkt.free_fn(pkt.jpeg, pkt.free_user);
                } else {
                    lisa_mem_free(pkt.jpeg);
                }
            }
        }
        lisa_queue_delete(r->video_codec_q);
        r->video_codec_q = NULL;
    }
}

int av_render_lisa_jpeg_push(av_render_t *render,
                             uint8_t *jpeg,
                             size_t size,
                             uint32_t pts_ms,
                             av_render_free_fn_t free_fn,
                             void *free_user)
{
    if (!render || !jpeg || size == 0) {
        return -EINVAL;
    }

    if (!render->video_codec_q || !render->video_codec_thread) {
        int ret = lisa_jpeg_open(render);
        if (ret != 0) {
            return ret;
        }
    }

    lisa_jpeg_pkt_t pkt = {
        .jpeg = jpeg,
        .size = (uint32_t)size,
        .pts_ms = pts_ms,
        .free_fn = free_fn,
        .free_user = free_user,
    };

    if (lisa_queue_push(render->video_codec_q, &pkt, sizeof(pkt), 0) != LISA_OK) {
        lisa_jpeg_pkt_t old = {0};
        if (lisa_queue_pop(render->video_codec_q, &old, sizeof(old), 0) == LISA_OK && old.jpeg) {
            if (old.free_fn) {
                old.free_fn(old.jpeg, old.free_user);
            } else {
                lisa_mem_free(old.jpeg);
            }
        }

        if (lisa_queue_push(render->video_codec_q, &pkt, sizeof(pkt), 0) != LISA_OK) {
            return -EAGAIN;
        }
    }

    return 0;
}

#else

int av_render_lisa_jpeg_push(av_render_t *render,
                             uint8_t *jpeg,
                             size_t size,
                             uint32_t pts_ms,
                             av_render_free_fn_t free_fn,
                             void *free_user)
{
    (void)render;
    (void)jpeg;
    (void)size;
    (void)pts_ms;
    (void)free_fn;
    (void)free_user;
    return -ENOTSUP;
}

void av_render_lisa_jpeg_close(av_render_t *r)
{
    (void)r;
}

#endif
