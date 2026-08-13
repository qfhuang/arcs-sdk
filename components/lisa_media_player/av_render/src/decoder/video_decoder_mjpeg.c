/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "av_render_internal.h"

#include <errno.h>
#include <limits.h>
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include <lisa_log.h>
#include <lisa_mem.h>
#include <lisa_queue.h>
#include <lisa_thread.h>
#include <lisa_time.h>

#if defined(__has_include)
#if __has_include(<jpeglib.h>)
#include <jpeglib.h>
#define AV_RENDER_HAVE_JPEGLIB 1
#else
#define AV_RENDER_HAVE_JPEGLIB 0
#endif
#else
#include <jpeglib.h>
#define AV_RENDER_HAVE_JPEGLIB 1
#endif

#ifndef LOG_TAG
#define LOG_TAG "av_vdec"
#endif

typedef struct {
    uint8_t *jpeg;
    uint32_t size;
    uint32_t pts_ms;

    av_render_free_fn_t free_fn;
    void *free_user;
} mjpeg_pkt_t;

#if AV_RENDER_HAVE_JPEGLIB
typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jump_buffer;
} mjpeg_jpeg_error_t;

static void mjpeg_jpeg_error_exit(j_common_ptr cinfo)
{
    mjpeg_jpeg_error_t *err = (mjpeg_jpeg_error_t *)cinfo->err;

    longjmp(err->jump_buffer, 1);
}
#endif

/* weak 符号不能靠 static 的定义顺序被前面的代码看到，在第一次使用
 * （vdec_thread_entry 里的调用点）之前补一份前置声明。函数本身的
 * weak 化和 _local 拆分在下面完成。 */
#if defined(CONFIG_AVI_PLAYER_MJPEG_DECODE_OVERRIDABLE)
int decode_mjpeg_to_rgb565(av_render_t *r, const uint8_t *jpeg_data,
                           uint32_t jpeg_size, uint32_t pts_ms,
                           uint8_t **out_rgb, uint16_t *out_w, uint16_t *out_h,
                           bool *out_from_pool,
                           av_render_free_fn_t *out_release_fn,
                           void **out_release_user);
#endif

static void rgb565_pool_release(void *data, void *user)
{
    av_render_t *r = (av_render_t *)user;

    if (!data || !r || !r->video_rgb_pool_q || r->should_stop) {
        return;
    }

    void *ptr = data;
    if (lisa_queue_push(r->video_rgb_pool_q, &ptr, sizeof(ptr), 0) != LISA_OK) {
        /* 缓存池溢出（重复释放或竞态）：静默丢弃 */
    }
}

static int rgb565_pool_init_if_needed(av_render_t *r, uint16_t w, uint16_t h)
{
    if (!r || w == 0 || h == 0) {
        return -EINVAL;
    }

    if (r->video_rgb_pool_q && r->video_rgb_pool_mem) {
        /* 已初始化：要求单块大小一致（对齐口径需与下面的分配逻辑一致，
         * 否则同一分辨率复用时会被误判为不一致）。 */
        uint32_t need = (uint32_t)w * (uint32_t)h * 2U;
        need = (need + 31U) & ~31U;
        return (need == r->video_rgb_pool_slot_size) ? 0 : -ENOTSUP;
    }

    /*
    * 缓存池的块数量建议覆盖：
     * - video 线程在等待 PTS 时暂存的 pending frame
     * - video_q 中排队的帧
     * - 少量安全余量
     *
    * 如果块数太小，当 video 线程在同步等待阶段暂时“占住”buffer 时，
    * 解码器可能因为拿不到空闲块而丢帧（返回 -EAGAIN）。
     */
    uint16_t slots = 3; /* 最小值 */
    if (r && r->cfg.video_queue_depth > 0) {
        uint32_t want = r->cfg.video_queue_depth + 2U;
        if (want > 8U) {
            want = 8U;
        }
        if (want > slots) {
            slots = (uint16_t)want;
        }
    }
    /* 跨核共享时每个 slot 必须独占整数条 cache line：flush/invalidate 的粒度
     * 是 32 字节，slot 边界落在半条 line 上会波及相邻 slot（AP flush 自己的
     * slot 时连带把邻居 slot 那半条 line 的脏数据一起写回/丢弃）。 */
    size_t required_slot_size = (size_t)w * (size_t)h * 2U;
    required_slot_size = (required_slot_size + 31U) & ~(size_t)31U;
    if (required_slot_size > UINT32_MAX ||
        required_slot_size > UINT32_MAX / slots) {
        return -EMSGSIZE;
    }
    const uint32_t slot_size = (uint32_t)required_slot_size;
    const uint32_t pool_size = (uint32_t)slots * slot_size;

    /* 多申请 31 字节，把基址向上对齐到 32 字节边界，这样每个 slot（大小已
     * 对齐）也都落在 cache line 边界上。raw 是 lisa_mem_alloc 的原始指针，
     * 必须原样存起来供释放路径使用；对外使用的 mem 从对齐后的地址起算。 */
    uint8_t *raw = (uint8_t *)lisa_mem_alloc(pool_size + 31U);
    if (!raw) {
        return -ENOMEM;
    }
    uint8_t *mem = (uint8_t *)(((uint32_t)raw + 31U) & ~(uint32_t)31U);

    lisa_queue_t *q = lisa_queue_create(slots, (uint8_t *)"av_vrgb", sizeof(void *));
    if (!q) {
        lisa_mem_free(raw);
        return -ENOMEM;
    }

    r->video_rgb_pool_mem = raw;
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

/* 定义必须在 qstat_maybe_log() 之前：该调用点在 POOL_STATS_LOG 配置下才参与
 * 编译，此前一直没编到，隐式声明推导出的 int(...) 与真实定义冲突而报错。 */
static bool should_log_every(uint64_t *last_ms, uint32_t period_ms)
{
    uint64_t now = lisa_os_get_tick_ms();
    if (*last_ms == 0 || (now - *last_ms) >= period_ms) {
        *last_ms = now;
        return true;
    }
    return false;
}

#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
static uint64_t s_qstat_last_ms;
static uint32_t s_qstat_push_ok;
static uint32_t s_qstat_evict_ok;
static uint32_t s_qstat_drop;

static void qstat_maybe_log(av_render_t *render)
{
    if (!render) {
        return;
    }
    if (should_log_every(&s_qstat_last_ms, 2000)) {
        LISA_LOGI(LOG_TAG,
                  "mjpeg qstat: push_ok=%u evict=%u drop=%u q_wait=%u",
                  (unsigned)s_qstat_push_ok,
                  (unsigned)s_qstat_evict_ok,
                  (unsigned)s_qstat_drop,
                  (unsigned)(render->video_codec_q ? lisa_queue_waiting(render->video_codec_q) : 0));
        s_qstat_push_ok = 0;
        s_qstat_evict_ok = 0;
        s_qstat_drop = 0;
    }
}
#endif

static int renderer_acquire_rgb565(av_render_t *render,
                                   uint32_t size,
                                   uint16_t width,
                                   uint16_t height,
                                   uint32_t pts_ms,
                                   uint8_t **rgb565,
                                   av_render_free_fn_t *release_fn,
                                   void **release_user)
{
    const av_render_video_renderer_ops_t *ops = NULL;
    void *user = NULL;

    if (!render || !rgb565 || !release_fn || !release_user) {
        return -EINVAL;
    }

    if (render->state_lock) {
        lisa_mutex_lock(render->state_lock, LISA_WAIT_FOREVER);
        ops = render->video_renderer_ops;
        user = render->video_renderer_user;
        lisa_mutex_unlock(render->state_lock);
    }
    if (!ops || !ops->acquire_rgb565) {
        return -ENOTSUP;
    }

    *rgb565 = NULL;
    *release_fn = NULL;
    *release_user = NULL;
    int ret = ops->acquire_rgb565(render, size, width, height, pts_ms,
                                  rgb565, release_fn, release_user, user);
    if (ret != 0) {
        return ret;
    }
    return *rgb565 != NULL && *release_fn != NULL ? 0 : -EINVAL;
}

#if defined(CONFIG_AV_RENDER_GT_METRICS) && AV_RENDER_HAVE_JPEGLIB
static uint64_t s_gt_win_start;
static uint32_t s_gt_p, s_gt_s, s_gt_d, s_gt_tot, s_gt_n, s_gt_fail;

/* [GT-DEC] 的 1Hz 窗口打印/清零逻辑，抽成独立函数供成功路径和全部提前
 * return 的失败分支共用。不这样做的话，持续解码失败时这一行只挂在成功
 * 路径上，永远不会被打印——而另外两条可见性通道同样在这种场景下失效
 * （mjpeg stat 那行走的是本工程未开启的 CONFIG_AVI_PLAYER_STATS_LOG，
 * 根本没编进固件；[GT-FPS] 的 write 计数只在解码成功入队后才自增，全失败
 * 时也是静默的），三条通道全哑会让人无法分辨"没在播放"和"每帧都解码失败"。 */
static void gt_dec_tick(void)
{
    uint64_t now = lisa_os_get_tick_ms();
    if ((now - s_gt_win_start) < 1000ULL) {
        return;
    }
    uint32_t n = (s_gt_n != 0U) ? s_gt_n : 1U;
    printf("[GT-DEC] parse=%ums setup=%ums decode=%ums total=%ums n=%u fail=%u\n",
           (unsigned int)(s_gt_p / n), (unsigned int)(s_gt_s / n),
           (unsigned int)(s_gt_d / n), (unsigned int)(s_gt_tot / n),
           (unsigned int)s_gt_n, (unsigned int)s_gt_fail);
    s_gt_p = 0U; s_gt_s = 0U; s_gt_d = 0U; s_gt_tot = 0U; s_gt_n = 0U; s_gt_fail = 0U;
    s_gt_win_start = now;
}
#endif

/* 本地 CP 解码实现，始终可用。应用层的强符号在需要回落时直接调它。 */
int decode_mjpeg_to_rgb565_local(av_render_t *r,
                                 const uint8_t *jpeg_data,
                                 uint32_t jpeg_size,
                                 uint32_t pts_ms,
                                 uint8_t **out_rgb,
                                 uint16_t *out_w,
                                 uint16_t *out_h,
                                 bool *out_from_pool,
                                 av_render_free_fn_t *out_release_fn,
                                 void **out_release_user)
{
#if !AV_RENDER_HAVE_JPEGLIB
    (void)jpeg_data;
    (void)jpeg_size;
    (void)pts_ms;
    (void)r;
    (void)out_rgb;
    (void)out_w;
    (void)out_h;
    (void)out_from_pool;
    (void)out_release_fn;
    (void)out_release_user;
    return -ENOTSUP;
#else
    struct jpeg_decompress_struct cinfo;
#if defined(CONFIG_AV_RENDER_GT_METRICS)
    uint64_t gt_t0 = lisa_os_get_tick_ms();
    uint64_t gt_t_parse = gt_t0, gt_t_setup = gt_t0, gt_t_decode = gt_t0;
#endif
    mjpeg_jpeg_error_t jerr;
    JSAMPROW row_pointer[16];
    uint8_t *volatile rgb = NULL;
    bool volatile from_pool = false;
    av_render_free_fn_t volatile release_fn = NULL;
    void *volatile release_user = NULL;
    bool volatile decompressor_created = false;

    if (out_from_pool) {
        *out_from_pool = false;
    }
    if (out_release_fn) {
        *out_release_fn = NULL;
    }
    if (out_release_user) {
        *out_release_user = NULL;
    }

    memset(&cinfo, 0, sizeof(cinfo));
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = mjpeg_jpeg_error_exit;
    if (setjmp(jerr.jump_buffer) != 0) {
        if (decompressor_created) {
            jpeg_destroy_decompress(&cinfo);
        }
        if (rgb) {
            if (release_fn) {
                release_fn((void *)rgb, (void *)release_user);
            } else if (from_pool) {
                rgb565_pool_release((uint8_t *)rgb, r);
            } else {
                lisa_mem_free((uint8_t *)rgb);
            }
        }
#if defined(CONFIG_AV_RENDER_GT_METRICS)
        /* longjmp 落地点：libjpeg 内部错误统一从这里回来，计数放这里而不是
         * mjpeg_jpeg_error_exit() 的抛出点。失败路径没有走完三段耗时采样，
         * 只自增失败计数、调用 tick() 让 1Hz 打印仍然按时触发，不把不完整的
         * 耗时累加进 s_gt_p/s_gt_s/s_gt_d/s_gt_tot 污染均值。 */
        s_gt_fail++;
        gt_dec_tick();
#endif
        return -EBADMSG;
    }
    jpeg_create_decompress(&cinfo);
    decompressor_created = true;
    jpeg_mem_src(&cinfo, jpeg_data, jpeg_size);

    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
#if defined(CONFIG_AV_RENDER_GT_METRICS)
        s_gt_fail++;
        gt_dec_tick();
#endif
        return -EINVAL;
    }
#if defined(CONFIG_AV_RENDER_GT_METRICS)
    gt_t_parse = lisa_os_get_tick_ms();
#endif

    /* 快速解码参数（按常见调参方式关闭部分高质量但耗时的选项） */
    cinfo.out_color_space = JCS_RGB565;
    cinfo.dither_mode = JDITHER_NONE;
    cinfo.do_fancy_upsampling = FALSE;
    cinfo.do_block_smoothing = FALSE;
    cinfo.two_pass_quantize = FALSE;
    cinfo.dct_method = JDCT_IFAST;

    /* 在开始解压前先计算输出尺寸 */
    jpeg_calc_output_dimensions(&cinfo);

    if (cinfo.output_width == 0U || cinfo.output_height == 0U ||
        cinfo.output_width > UINT16_MAX || cinfo.output_height > UINT16_MAX ||
        (size_t)cinfo.output_width >
            SIZE_MAX / (size_t)cinfo.output_height / 2U) {
        jpeg_destroy_decompress(&cinfo);
#if defined(CONFIG_AV_RENDER_GT_METRICS)
        s_gt_fail++;
        gt_dec_tick();
#endif
        return -EMSGSIZE;
    }
    uint16_t w = (uint16_t)cinfo.output_width;
    uint16_t h = (uint16_t)cinfo.output_height;
    size_t out_size = (size_t)w * (size_t)h * 2;
    if (out_size == 0U || out_size > UINT32_MAX) {
        jpeg_destroy_decompress(&cinfo);
#if defined(CONFIG_AV_RENDER_GT_METRICS)
        s_gt_fail++;
        gt_dec_tick();
#endif
        return out_size == 0U ? -EINVAL : -EOVERFLOW;
    }

    uint8_t *renderer_rgb = NULL;
    av_render_free_fn_t renderer_release_fn = NULL;
    void *renderer_release_user = NULL;
    int acquire_ret = renderer_acquire_rgb565(
        r, (uint32_t)out_size, w, h, pts_ms, &renderer_rgb,
        &renderer_release_fn, &renderer_release_user);
    if (acquire_ret == 0) {
        rgb = renderer_rgb;
        release_fn = renderer_release_fn;
        release_user = renderer_release_user;
    } else if (acquire_ret != -ENOTSUP) {
        jpeg_destroy_decompress(&cinfo);
#if defined(CONFIG_AV_RENDER_GT_METRICS)
        s_gt_fail++;
        gt_dec_tick();
#endif
        return acquire_ret;
    }

    /* 优先使用缓存池 buffer，避免每帧分配/释放 */
    if (!rgb && r && r->video_stream_set && r->video_info.width == w && r->video_info.height == h) {
        int pool_ret = rgb565_pool_init_if_needed(r, w, h);
        if (pool_ret == 0 && r->video_rgb_pool_q) {
            rgb = (uint8_t *)rgb565_pool_take(r);
            if (rgb) {
                from_pool = true;
            }
        }
    }

    /* A temporarily exhausted pool must not drop an otherwise decodable frame. */
    if (!rgb) {
        rgb = (uint8_t *)lisa_mem_alloc(out_size);
    }

    if (!rgb) {
        jpeg_destroy_decompress(&cinfo);
#if defined(CONFIG_AV_RENDER_GT_METRICS)
        s_gt_fail++;
        gt_dec_tick();
#endif
        return -ENOMEM;
    }
#if defined(CONFIG_AV_RENDER_GT_METRICS)
    gt_t_setup = lisa_os_get_tick_ms();
#endif

    jpeg_start_decompress(&cinfo);

    int row_stride = (int)w * 2;
    while (cinfo.output_scanline < cinfo.output_height) {
        JDIMENSION lines = cinfo.output_height - cinfo.output_scanline;
        if (lines > (JDIMENSION)(sizeof(row_pointer) / sizeof(row_pointer[0]))) {
            lines = (JDIMENSION)(sizeof(row_pointer) / sizeof(row_pointer[0]));
        }
        for (JDIMENSION i = 0; i < lines; i++) {
            row_pointer[i] = &rgb[(cinfo.output_scanline + i) * row_stride];
        }
        (void)jpeg_read_scanlines(&cinfo, row_pointer, lines);
    }

    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
#if defined(CONFIG_AV_RENDER_GT_METRICS)
    gt_t_decode = lisa_os_get_tick_ms();
#endif

#if defined(CONFIG_AV_RENDER_GT_METRICS)
    {
        uint64_t gt_t1 = lisa_os_get_tick_ms();

        s_gt_p += (uint32_t)(gt_t_parse - gt_t0);
        s_gt_s += (uint32_t)(gt_t_setup - gt_t_parse);
        s_gt_d += (uint32_t)(gt_t_decode - gt_t_setup);
        s_gt_tot += (uint32_t)(gt_t1 - gt_t0);
        s_gt_n++;
        gt_dec_tick();
    }
#endif

    *out_rgb = (uint8_t *)rgb;
    *out_w = w;
    *out_h = h;
    if (out_from_pool) {
        *out_from_pool = from_pool;
    }
    if (out_release_fn) {
        *out_release_fn = release_fn;
    }
    if (out_release_user) {
        *out_release_user = release_user;
    }
    return 0;
#endif
}

/* CONFIG_AVI_PLAYER_MJPEG_DECODE_OVERRIDABLE 打开时导出为 weak 符号，允许
 * 应用层提供强符号接管整条解码（例如卸载到第二个核）；关闭时保持原来的
 * static 单实现，行为完全不变。默认实现只是原样转调本地解码。 */
#if defined(CONFIG_AVI_PLAYER_MJPEG_DECODE_OVERRIDABLE)
__attribute__((weak))
#else
static
#endif
int decode_mjpeg_to_rgb565(av_render_t *r,
                           const uint8_t *jpeg_data,
                           uint32_t jpeg_size,
                           uint32_t pts_ms,
                           uint8_t **out_rgb,
                           uint16_t *out_w,
                           uint16_t *out_h,
                           bool *out_from_pool,
                           av_render_free_fn_t *out_release_fn,
                           void **out_release_user)
{
    return decode_mjpeg_to_rgb565_local(r, jpeg_data, jpeg_size, pts_ms,
                                        out_rgb, out_w, out_h, out_from_pool,
                                        out_release_fn, out_release_user);
}

static void vdec_thread_entry(void *arg)
{
    av_render_t *r = (av_render_t *)arg;

    uint64_t stat_last_ms = 0;
    uint32_t decoded = 0;
    uint32_t dropped = 0;
    uint32_t drop_decode_err = 0;
    uint32_t drop_vq_full = 0;

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
    uint64_t prof_last_ms = 0;
    uint64_t prof_decode_ms_sum = 0;
    uint32_t prof_decode_ms_max = 0;
    uint32_t prof_decode_cnt = 0;
#endif

    while (!r->should_stop) {
        mjpeg_pkt_t pkt = {0};
        lisa_err_t err = lisa_queue_pop(r->video_codec_q, &pkt, sizeof(pkt), 50);
        if (err != LISA_OK) {
            continue;
        }

        if (!pkt.jpeg || pkt.size == 0) {
            if (pkt.jpeg) {
                if (pkt.free_fn) {
                    pkt.free_fn(pkt.jpeg, pkt.free_user);
                } else {
                    lisa_mem_free(pkt.jpeg);
                }
            }
            continue;
        }

        uint8_t *rgb565 = NULL;
        uint16_t w = 0, h = 0;
        bool from_pool = false;
        av_render_free_fn_t release_fn = NULL;
        void *release_user = NULL;
    #if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
        uint64_t t0 = lisa_os_get_tick_ms();
    #endif
        int ret = decode_mjpeg_to_rgb565(
            r, pkt.jpeg, pkt.size, pkt.pts_ms, &rgb565, &w, &h,
            &from_pool, &release_fn, &release_user);
    #if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
        uint64_t t1 = lisa_os_get_tick_ms();
        uint32_t dms = (t1 >= t0) ? (uint32_t)(t1 - t0) : 0;
        prof_decode_ms_sum += dms;
        if (dms > prof_decode_ms_max) {
            prof_decode_ms_max = dms;
        }
        prof_decode_cnt++;
    #endif
        if (pkt.free_fn) {
            pkt.free_fn(pkt.jpeg, pkt.free_user);
        } else {
            lisa_mem_free(pkt.jpeg);
        }
        pkt.jpeg = NULL;

        if (ret != 0) {
            if (rgb565) {
                if (release_fn) {
                    release_fn(rgb565, release_user);
                } else if (from_pool) {
                    rgb565_pool_release(rgb565, r);
                } else {
                    lisa_mem_free(rgb565);
                }
            }
            dropped++;
            drop_decode_err++;
            continue;
        }

        /* 入队解码后的帧（如果渲染太慢，可能会丢帧） */
        av_render_video_frame_t frame = {
            .data = rgb565,
            .size = (uint32_t)((size_t)w * (size_t)h * 2),
            .width = w,
            .height = h,
            .pts_ms = pkt.pts_ms,
            .free_fn = release_fn ? release_fn
                                  : (from_pool ? rgb565_pool_release : NULL),
            .free_user = release_fn ? release_user
                                    : (from_pool ? (void *)r : NULL),
        };
        /*
         * 当 A/V 同步暂存 pending frame 时，video_q 可能会在一段时间内保持满。
         * 用一个有界等待替代“立即丢弃”，以避免浪费已完成的解码工作。
         */
        lisa_err_t qerr = lisa_queue_push(r->video_q, &frame, sizeof(frame), 30);
        if (qerr != LISA_OK) {
            if (release_fn) {
                release_fn(rgb565, release_user);
            } else if (from_pool) {
                rgb565_pool_release(rgb565, r);
            } else {
                lisa_mem_free(rgb565);
            }
            dropped++;
            drop_vq_full++;
        } else {
            decoded++;
        }

        if (should_log_every(&stat_last_ms, 1000)) {
    #if defined(CONFIG_AVI_PLAYER_STATS_LOG)
                LISA_LOGI(LOG_TAG, "mjpeg stat: decoded=%u drop=%u (decode=%u vq=%u) q_wait=%u",
                      (unsigned)decoded,
                      (unsigned)dropped,
                          (unsigned)drop_decode_err,
                          (unsigned)drop_vq_full,
                      (unsigned)lisa_queue_waiting(r->video_codec_q));
#endif

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            uint64_t nowp = lisa_os_get_tick_ms();
            if (prof_last_ms == 0) {
                prof_last_ms = nowp;
            }
            if ((nowp - prof_last_ms) >= 1000) {
                uint32_t avg = (prof_decode_cnt > 0) ? (uint32_t)(prof_decode_ms_sum / prof_decode_cnt) : 0;
                LISA_LOGI(LOG_TAG,
                          "prof: decode avg=%ums max=%ums cnt=%u enq=%u drop=%u vq_wait=%u pool_wait=%u",
                          (unsigned)avg,
                          (unsigned)prof_decode_ms_max,
                          (unsigned)prof_decode_cnt,
                          (unsigned)decoded,
                          (unsigned)dropped,
                          (unsigned)(r->video_q ? lisa_queue_waiting(r->video_q) : 0),
                          (unsigned)(r->video_rgb_pool_q ? lisa_queue_waiting(r->video_rgb_pool_q) : 0));
                prof_last_ms = nowp;
                prof_decode_ms_sum = 0;
                prof_decode_ms_max = 0;
                prof_decode_cnt = 0;
            }
#endif
            decoded = 0;
            dropped = 0;
            drop_decode_err = 0;
            drop_vq_full = 0;
        }
    }

    while (r->video_codec_q && lisa_queue_waiting(r->video_codec_q) > 0) {
        mjpeg_pkt_t pkt = {0};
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

static int mjpeg_push(av_render_t *render,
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
        /* 尚未初始化 */
        return -EIO;
    }

    mjpeg_pkt_t pkt = {
        .jpeg = jpeg,
        .size = (uint32_t)size,
        .pts_ms = pts_ms,
        .free_fn = free_fn,
        .free_user = free_user,
    };

    /* 最新包策略：队列满则淘汰一个旧包后重试 */
    if (lisa_queue_push(render->video_codec_q, &pkt, sizeof(pkt), 0) != LISA_OK) {
        mjpeg_pkt_t old = {0};
        if (lisa_queue_pop(render->video_codec_q, &old, sizeof(old), 0) == LISA_OK) {
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
            s_qstat_evict_ok++;
#endif
            if (old.jpeg) {
                if (old.free_fn) {
                    old.free_fn(old.jpeg, old.free_user);
                } else {
                    lisa_mem_free(old.jpeg);
                }
            }
        }

        if (lisa_queue_push(render->video_codec_q, &pkt, sizeof(pkt), 0) != LISA_OK) {
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
            s_qstat_drop++;
            qstat_maybe_log(render);
#endif
            return -EAGAIN;
        }
    }

#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
    s_qstat_push_ok++;
    qstat_maybe_log(render);
#endif

    return 0;
}

static int mjpeg_open(av_render_t *r)
{
#if !AV_RENDER_HAVE_JPEGLIB
    (void)r;
    return -ENOTSUP;
#else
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

    r->video_codec_q = lisa_queue_create(q_depth, (uint8_t *)"av_mjpeg", sizeof(mjpeg_pkt_t));
    if (!r->video_codec_q) {
        return -ENOMEM;
    }

    lisa_thread_attr_t attr = {
        .name = (uint8_t *)"av_vdec",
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
#endif
}

void av_render_mjpeg_close(av_render_t *r)
{
    if (!r) {
        return;
    }
    if (r->video_codec_q) {
        while (lisa_queue_waiting(r->video_codec_q) > 0) {
            mjpeg_pkt_t pkt = {0};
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

int av_render_mjpeg_push(av_render_t *render,
                         uint8_t *jpeg,
                         size_t size,
                         uint32_t pts_ms,
                         av_render_free_fn_t free_fn,
                         void *free_user)
{
#if !AV_RENDER_HAVE_JPEGLIB
    (void)render;
    (void)jpeg;
    (void)size;
    (void)pts_ms;
    (void)free_fn;
    (void)free_user;
    return -ENOTSUP;
#else
    if (!render || !jpeg || size == 0) {
        return -EINVAL;
    }

    if (!render->video_codec_q || !render->video_codec_thread) {
        int ret = mjpeg_open(render);
        if (ret != 0) {
            return ret;
        }
    }

    return mjpeg_push(render, jpeg, size, pts_ms, free_fn, free_user);
#endif
}
