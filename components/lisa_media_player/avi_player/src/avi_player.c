/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "avi_player.h"

#include <errno.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>

#include <lisa_log.h>
#include <lisa_mem.h>
#include <lisa_mutex.h>
#include <lisa_queue.h>
#include <lisa_semaphore.h>
#include <lisa_thread.h>
#include <lisa_time.h>

#include "sysutils.h"
#include "av_render.h"
#include "avifile.h"

#ifndef LOG_TAG
#define LOG_TAG "avi_player"
#endif

#define AVI_SEEK_CACHE_ANCHOR_INTERVAL 16U
#define AVI_SEEK_CACHE_BLOCK_ANCHORS   256U
#define AVI_SEEK_CACHE_MAX_BLOCKS      8U
#define AVI_IDX1_ANCHOR_SCAN_MAX_ENTRIES 512U
#define AVI_SEEK_CACHE_FORMAT_VERSION 2U

typedef struct {
    uint32_t offset;
    uint32_t size;
} avi_seek_chunk_t;

typedef struct {
    uint32_t frame;
    uint32_t idx1_entry;
    uint32_t chunk_id;
    avi_seek_chunk_t chunk;
} avi_seek_anchor_t;

typedef struct {
    char *key;
    uint32_t format_version;
    avi_io_identity_t identity;
    bool identity_valid;
    avi_file_info_t info;
    bool metadata_valid;
    avi_seek_anchor_t *anchor_blocks[AVI_SEEK_CACHE_MAX_BLOCKS];
    uint32_t anchor_count;
    uint32_t video_count;
    uint32_t idx1_entries_scanned;
    uint32_t idx1_entry_count;
    bool index_valid;
    bool anchor_append_disabled;
} avi_seek_cache_t;

struct avi_player_ctrl {
    lisa_mutex_t *lock;
    lisa_semaphore_t *resume_sem;
    avi_seek_cache_t seek_cache;
    /* Bound only while a play_* call owns the render instance. */
    av_render_t *render;
    bool paused;
    volatile bool stop;
    bool session_active;
    uint32_t session_generation;
    uint32_t stop_generation;
    uint32_t duration_ms;
    uint32_t position_ms;
};

static void avi_seek_cache_release(avi_seek_cache_t *cache);

avi_player_ctrl_t *avi_player_ctrl_create(void)
{
    avi_player_ctrl_t *ctrl = (avi_player_ctrl_t *)lisa_mem_alloc(sizeof(*ctrl));
    if (!ctrl) {
        return NULL;
    }
    memset(ctrl, 0, sizeof(*ctrl));

    ctrl->lock = lisa_mutex_create();
    if (!ctrl->lock) {
        lisa_mem_free(ctrl);
        return NULL;
    }

    ctrl->resume_sem = lisa_semaphore_create(1);
    if (!ctrl->resume_sem) {
        lisa_mutex_delete(ctrl->lock);
        lisa_mem_free(ctrl);
        return NULL;
    }
    return ctrl;
}

void avi_player_ctrl_destroy(avi_player_ctrl_t *ctrl)
{
    if (!ctrl) {
        return;
    }
    avi_seek_cache_release(&ctrl->seek_cache);
    if (ctrl->resume_sem) {
        lisa_semaphore_delete(ctrl->resume_sem);
        ctrl->resume_sem = NULL;
    }
    if (ctrl->lock) {
        lisa_mutex_delete(ctrl->lock);
        ctrl->lock = NULL;
    }
    lisa_mem_free(ctrl);
}

static void avi_seek_cache_clear_index(avi_seek_cache_t *cache)
{
    if (!cache) {
        return;
    }
    for (uint32_t i = 0; i < AVI_SEEK_CACHE_MAX_BLOCKS; i++) {
        if (cache->anchor_blocks[i]) {
            lisa_mem_free(cache->anchor_blocks[i]);
            cache->anchor_blocks[i] = NULL;
        }
    }
    cache->anchor_count = 0U;
    cache->video_count = 0U;
    cache->idx1_entries_scanned = 0U;
    cache->index_valid = false;
    cache->anchor_append_disabled = false;
}

static void avi_seek_cache_release(avi_seek_cache_t *cache)
{
    if (!cache) {
        return;
    }
    avi_seek_cache_clear_index(cache);
    if (cache->key) {
        lisa_mem_free(cache->key);
        cache->key = NULL;
    }
    cache->metadata_valid = false;
    cache->idx1_entry_count = 0U;
    cache->identity_valid = false;
    memset(&cache->identity, 0, sizeof(cache->identity));
    cache->format_version = 0U;
}

static bool avi_seek_cache_identity_matches(const avi_io_identity_t *left,
                                            const avi_io_identity_t *right)
{
    if (!left || !right || left->kind == AVI_IO_IDENTITY_NONE ||
        left->kind != right->kind) {
        return false;
    }

    if (left->kind == AVI_IO_IDENTITY_HTTP_ETAG) {
        return strcmp(left->token, right->token) == 0;
    }
    if (left->kind == AVI_IO_IDENTITY_HTTP_LAST_MODIFIED) {
        return strcmp(left->token, right->token) == 0 &&
               (left->size == 0U || right->size == 0U ||
                left->size == right->size);
    }
    return left->size == right->size &&
           left->fingerprint == right->fingerprint;
}

static bool avi_seek_cache_key_matches(const avi_seek_cache_t *cache,
                                       const char *key)
{
    return cache != NULL && key != NULL && cache->key != NULL &&
           cache->metadata_valid && cache->identity_valid &&
           cache->format_version == AVI_SEEK_CACHE_FORMAT_VERSION &&
           strcmp(cache->key, key) == 0;
}

static bool avi_seek_cache_get_metadata(avi_seek_cache_t *cache, avi_io_t *io,
                                        const char *key,
                                        avi_file_info_t *info)
{
    if (!cache || !io || !info || !key ||
        !avi_seek_cache_key_matches(cache, key)) {
        return false;
    }

    avi_io_identity_t current;
    int identity_ret = avi_io_get_identity(io, &current);
    if (identity_ret == 0) {
        if (!avi_seek_cache_identity_matches(&cache->identity,
                                             &current)) {
            avi_seek_cache_release(cache);
            return false;
        }
        *info = cache->info;
        return true;
    }

    if (identity_ret == -EAGAIN &&
        avi_io_set_expected_identity(io, &cache->identity) == 0) {
        *info = cache->info;
        return true;
    }

    avi_seek_cache_release(cache);
    return false;
}

static bool avi_seek_cache_store_metadata(avi_seek_cache_t *cache,
                                          const char *key,
                                          const avi_file_info_t *info,
                                          const avi_io_identity_t *identity,
                                          uint32_t frame_interval_ms)
{
    (void)frame_interval_ms;
    if (!cache || !key || !info || !identity ||
        identity->kind == AVI_IO_IDENTITY_NONE) {
        avi_seek_cache_release(cache);
        return false;
    }

    size_t key_len = strlen(key);
    char *new_key = (char *)lisa_mem_alloc(key_len + 1U);
    if (!new_key) {
        /* Never let an old URL's index be reused with the new stream. */
        avi_seek_cache_release(cache);
        LISA_LOGW(LOG_TAG, "AVI seek metadata cache key allocation failed");
        return false;
    }
    memcpy(new_key, key, key_len + 1U);

    avi_seek_cache_release(cache);
    cache->key = new_key;
    cache->format_version = AVI_SEEK_CACHE_FORMAT_VERSION;
    cache->identity = *identity;
    cache->identity_valid = true;
    cache->info = *info;
    cache->metadata_valid = true;
    return true;
}

static bool avi_seek_cache_prepare_index(const avi_seek_cache_t *cache)
{
    return cache != NULL && cache->metadata_valid && cache->identity_valid &&
           cache->format_version == AVI_SEEK_CACHE_FORMAT_VERSION &&
           cache->key != NULL;
}

static int avi_seek_cache_validate_identity(const avi_seek_cache_t *cache,
                                            avi_io_t *io)
{
    if (!cache || !io || !cache->identity_valid ||
        cache->format_version != AVI_SEEK_CACHE_FORMAT_VERSION) {
        return -ESTALE;
    }

    avi_io_identity_t current;
    if (avi_io_get_identity(io, &current) != 0 ||
        !avi_seek_cache_identity_matches(&cache->identity, &current)) {
        return -ESTALE;
    }
    return 0;
}

static bool avi_seek_cache_append_anchor(avi_seek_cache_t *cache,
                                         uint32_t frame,
                                         uint32_t idx1_entry,
                                         uint32_t chunk_id,
                                         uint32_t offset,
                                         uint32_t size)
{
    if ((frame % AVI_SEEK_CACHE_ANCHOR_INTERVAL) != 0U) {
        return true;
    }

    if (!cache || !cache->metadata_valid) {
        return false;
    }

    /* Keep the exact prefix and existing anchors usable when the bounded
     * sparse index cannot grow any further. The caller can continue scanning
     * and reuse the prefix for later seeks. */
    if (cache->anchor_append_disabled) {
        return true;
    }
    if (cache->anchor_count >=
        AVI_SEEK_CACHE_BLOCK_ANCHORS * AVI_SEEK_CACHE_MAX_BLOCKS) {
        cache->anchor_append_disabled = true;
        return true;
    }

    uint32_t block = cache->anchor_count / AVI_SEEK_CACHE_BLOCK_ANCHORS;
    uint32_t slot = cache->anchor_count % AVI_SEEK_CACHE_BLOCK_ANCHORS;
    if (!cache->anchor_blocks[block]) {
        cache->anchor_blocks[block] =
            (avi_seek_anchor_t *)lisa_mem_alloc(
                AVI_SEEK_CACHE_BLOCK_ANCHORS * sizeof(avi_seek_anchor_t));
        if (!cache->anchor_blocks[block]) {
            cache->anchor_append_disabled = true;
            return true;
        }
    }
    cache->anchor_blocks[block][slot].frame = frame;
    cache->anchor_blocks[block][slot].idx1_entry = idx1_entry;
    cache->anchor_blocks[block][slot].chunk.offset = offset;
    cache->anchor_blocks[block][slot].chunk.size = size;
    cache->anchor_blocks[block][slot].chunk_id = chunk_id;
    cache->anchor_count++;
    return true;
}

static void avi_seek_cache_finish_index(avi_seek_cache_t *cache)
{
    if (cache && cache->anchor_count > 0U) {
        cache->index_valid = true;
    }
}

static bool avi_seek_cache_get_anchor(const avi_seek_cache_t *cache,
                                      uint32_t frame,
                                      avi_seek_anchor_t *anchor)
{
    if (!cache || !cache->index_valid || frame >= cache->video_count ||
        cache->anchor_count == 0U || !anchor) {
        return false;
    }

    uint32_t index = frame / AVI_SEEK_CACHE_ANCHOR_INTERVAL;
    if (index >= cache->anchor_count) {
        index = cache->anchor_count - 1U;
    }
    uint32_t block = index / AVI_SEEK_CACHE_BLOCK_ANCHORS;
    uint32_t slot = index % AVI_SEEK_CACHE_BLOCK_ANCHORS;
    if (block >= AVI_SEEK_CACHE_MAX_BLOCKS ||
        !cache->anchor_blocks[block] ||
        cache->anchor_blocks[block][slot].frame > frame) {
        return false;
    }
    *anchor = cache->anchor_blocks[block][slot];
    return true;
}

int avi_player_pause(avi_player_ctrl_t *ctrl)
{
    if (!ctrl || !ctrl->lock || !ctrl->resume_sem) {
        return -EINVAL;
    }
    lisa_mutex_lock(ctrl->lock, LISA_WAIT_FOREVER);
    ctrl->paused = true;
    (void)lisa_semaphore_clear(ctrl->resume_sem);
    lisa_mutex_unlock(ctrl->lock);
    return 0;
}

int avi_player_resume(avi_player_ctrl_t *ctrl)
{
    if (!ctrl || !ctrl->lock || !ctrl->resume_sem) {
        return -EINVAL;
    }
    int ret = 0;
    lisa_mutex_lock(ctrl->lock, LISA_WAIT_FOREVER);
    ctrl->paused = false;
    if (ctrl->render != NULL) {
        /* The play exit path uses this lock before unbinding the render. */
        ret = av_render_reset_sync_clock(ctrl->render);
    }
    lisa_mutex_unlock(ctrl->lock);

    (void)lisa_semaphore_give(ctrl->resume_sem);
    return ret;
}

int avi_player_stop(avi_player_ctrl_t *ctrl)
{
    if (!ctrl || !ctrl->lock || !ctrl->resume_sem) {
        return -EINVAL;
    }
    lisa_mutex_lock(ctrl->lock, LISA_WAIT_FOREVER);
    if (ctrl->session_active) {
        ctrl->stop = true;
        ctrl->stop_generation = ctrl->session_generation;
    } else {
        /* stop() has no session to cancel after natural playback
         * completion; do not poison the next session with a stale request. */
        ctrl->stop = false;
    }
    ctrl->paused = false;
    lisa_mutex_unlock(ctrl->lock);
    (void)lisa_semaphore_give(ctrl->resume_sem);
    return 0;
}

bool avi_player_stop_requested(avi_player_ctrl_t *ctrl)
{
    bool stop;

    if (!ctrl || !ctrl->lock) {
        return true;
    }
    lisa_mutex_lock(ctrl->lock, LISA_WAIT_FOREVER);
    stop = ctrl->stop;
    lisa_mutex_unlock(ctrl->lock);
    return stop;
}

int avi_player_prepare_play(avi_player_ctrl_t *ctrl)
{
    if (!ctrl || !ctrl->lock) {
        return -EINVAL;
    }
    lisa_mutex_lock(ctrl->lock, LISA_WAIT_FOREVER);
    ctrl->stop = false;
    ctrl->paused = false;
    lisa_mutex_unlock(ctrl->lock);
    return 0;
}

int avi_player_get_progress(avi_player_ctrl_t *ctrl, uint32_t *position_ms, uint32_t *duration_ms)
{
    if (!ctrl) {
        return -EINVAL;
    }
    if (position_ms) {
        *position_ms = ctrl->position_ms;
    }
    if (duration_ms) {
        *duration_ms = ctrl->duration_ms;
    }
    return 0;
}

static int ctrl_wait_if_paused_or_stopped(avi_player_ctrl_t *ctrl)
{
    if (!ctrl || !ctrl->lock || !ctrl->resume_sem) {
        return 0;
    }

    while (1) {
        bool paused = false;
        bool stop = false;

        lisa_mutex_lock(ctrl->lock, LISA_WAIT_FOREVER);
        paused = ctrl->paused;
        stop = ctrl->stop;
        lisa_mutex_unlock(ctrl->lock);

        if (stop) {
            return -ECANCELED;
        }
        if (!paused) {
            return 0;
        }

        /*
         * Wait for resume/stop.
         * Use finite timeout to re-check stop flag even if give is lost.
         */
        (void)lisa_semaphore_take(ctrl->resume_sem, 200);
    }
}

/* WAVEFORMATEX 的 wFormatTag 取值（AVI 音频流）。 */
#define AVI_WAVE_FORMAT_PCM        0x0001
#define AVI_WAVE_FORMAT_MPEGLAYER3 0x0055

#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
typedef struct {
    uint32_t mjpeg_pool_hit;
    uint32_t mjpeg_pool_miss_no_slot;
    uint32_t mjpeg_fallback_no_pool;
    uint32_t mjpeg_fallback_too_big;
    uint32_t mjpeg_heap_alloc_ok;
    uint64_t mjpeg_bytes_pool;
    uint64_t mjpeg_bytes_heap;

    uint32_t audio_pool_hit;
    uint32_t audio_pool_miss_no_slot;
    uint32_t audio_fallback_no_pool;
    uint32_t audio_fallback_too_big;
    uint32_t audio_heap_alloc_ok;
    uint64_t audio_bytes_pool;
    uint64_t audio_bytes_heap;
} avi_pool_stats_t;

static avi_pool_stats_t s_pool_stats;

static void pool_stats_log_and_reset(void)
{
    LISA_LOGI(LOG_TAG,
              "pool stat: mjpeg hit=%u miss=%u fb_no_pool=%u fb_big=%u heap_ok=%u bytes(pool/heap)=%llu/%llu; "
              "pcm hit=%u miss=%u fb_no_pool=%u fb_big=%u heap_ok=%u bytes(pool/heap)=%llu/%llu",
              (unsigned)s_pool_stats.mjpeg_pool_hit,
              (unsigned)s_pool_stats.mjpeg_pool_miss_no_slot,
              (unsigned)s_pool_stats.mjpeg_fallback_no_pool,
              (unsigned)s_pool_stats.mjpeg_fallback_too_big,
              (unsigned)s_pool_stats.mjpeg_heap_alloc_ok,
              (unsigned long long)s_pool_stats.mjpeg_bytes_pool,
              (unsigned long long)s_pool_stats.mjpeg_bytes_heap,
              (unsigned)s_pool_stats.audio_pool_hit,
              (unsigned)s_pool_stats.audio_pool_miss_no_slot,
              (unsigned)s_pool_stats.audio_fallback_no_pool,
              (unsigned)s_pool_stats.audio_fallback_too_big,
              (unsigned)s_pool_stats.audio_heap_alloc_ok,
              (unsigned long long)s_pool_stats.audio_bytes_pool,
              (unsigned long long)s_pool_stats.audio_bytes_heap);
    memset(&s_pool_stats, 0, sizeof(s_pool_stats));
}
#endif

static const char *avi_video_codec_str(avi_video_format_t fmt)
{
    switch (fmt) {
    case AVI_VIDEO_FORMAT_MJPEG:
        return "MJPEG";
    default:
        return "UNKNOWN";
    }
}

static const char *avi_audio_codec_str(uint16_t format_tag)
{
    switch (format_tag) {
    case AVI_WAVE_FORMAT_PCM:
        return "PCM";
    case AVI_WAVE_FORMAT_MPEGLAYER3:
        return "MP3";
    default:
        return "UNKNOWN";
    }
}

static void heap_free_cb(void *data, void *user)
{
    (void)user;
    if (data) {
        lisa_mem_free(data);
    }
}

/*
 * 定长块内存池（可选）
 * - 目标：减少 malloc/free 抖动，并支持 demux->render 的零拷贝传递。
 * - 所有权：由 av_render 通过 free_fn 释放。
 */
/* 槽位数组的编译期上限，由应用层通过 CONFIG_AVI_PLAYER_POOL_MAX_SLOTS 配置。
 * 它只决定 buf[]/used[] 两个数组的长度；实际启用几个槽仍由
 * CONFIG_AVI_PLAYER_MJPEG_POOL_SLOTS / CONFIG_AVI_PLAYER_AUDIO_POOL_SLOTS
 * 决定，下面的 init 还会再夹一次，越界配置不会写坏数组。
 * 未定义时（不走 Kconfig 的构建）退回改动前的 16，保持行为不变。 */
#if defined(CONFIG_AVI_PLAYER_POOL_MAX_SLOTS)
#define AVI_POOL_MAX_SLOTS CONFIG_AVI_PLAYER_POOL_MAX_SLOTS
#else
#define AVI_POOL_MAX_SLOTS 16
#endif

typedef enum {
    AVI_POOL_INIT_UNINITIALIZED = 0,
    AVI_POOL_INIT_IN_PROGRESS,
    AVI_POOL_INIT_READY,
    AVI_POOL_INIT_DISABLED,
} avi_pool_init_state_t;

typedef struct {
    /* init_state publishes lock/buffer fields before other threads use them. */
    volatile uint32_t init_state;
    lisa_mutex_t *lock;
    uint8_t *buf[AVI_POOL_MAX_SLOTS];
    bool used[AVI_POOL_MAX_SLOTS];
    uint32_t slot_bytes;
    uint32_t slots;
    bool inited;
    bool disabled;
} avi_fixed_pool_t;

#if defined(CONFIG_AVI_PLAYER_MJPEG_POOL) || defined(CONFIG_AVI_PLAYER_AUDIO_POOL)
static bool avi_pool_init_begin(avi_fixed_pool_t *pool)
{
    uint32_t state;
    uint32_t expected;

    state = __atomic_load_n(&pool->init_state, __ATOMIC_ACQUIRE);
    if (state == AVI_POOL_INIT_READY || state == AVI_POOL_INIT_DISABLED) {
        return false;
    }

    expected = AVI_POOL_INIT_UNINITIALIZED;
    if (__atomic_compare_exchange_n(&pool->init_state, &expected,
                                    AVI_POOL_INIT_IN_PROGRESS, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return true;
    }

    /* Wait for the owner to publish READY or DISABLED before falling back. */
    while (__atomic_load_n(&pool->init_state, __ATOMIC_ACQUIRE) ==
           AVI_POOL_INIT_IN_PROGRESS) {
        (void)lisa_thread_mdelay(1);
    }
    return false;
}

static void avi_pool_disable(avi_fixed_pool_t *pool)
{
    for (uint32_t i = 0; i < pool->slots; i++) {
        if (pool->buf[i]) {
            lisa_mem_free(pool->buf[i]);
            pool->buf[i] = NULL;
        }
        pool->used[i] = false;
    }
    if (pool->lock) {
        lisa_mutex_delete(pool->lock);
        pool->lock = NULL;
    }
    pool->inited = false;
    pool->disabled = true;
    __atomic_store_n(&pool->init_state, AVI_POOL_INIT_DISABLED,
                     __ATOMIC_RELEASE);
}

static void avi_pool_init_ready(avi_fixed_pool_t *pool)
{
    pool->inited = true;
    __atomic_store_n(&pool->init_state, AVI_POOL_INIT_READY,
                     __ATOMIC_RELEASE);
}
#endif

#if defined(CONFIG_AVI_PLAYER_MJPEG_POOL)
static avi_fixed_pool_t s_mjpeg_pool;

static void mjpeg_pool_free_cb(void *data, void *user)
{
    (void)data;
    if (!s_mjpeg_pool.inited || s_mjpeg_pool.disabled || !s_mjpeg_pool.lock) {
        return;
    }
    uintptr_t idx = (uintptr_t)user;
    if (idx >= s_mjpeg_pool.slots) {
        return;
    }
    lisa_mutex_lock(s_mjpeg_pool.lock, LISA_WAIT_FOREVER);
    s_mjpeg_pool.used[idx] = false;
    lisa_mutex_unlock(s_mjpeg_pool.lock);
}

static void mjpeg_pool_init_if_needed(void)
{
    if (!avi_pool_init_begin(&s_mjpeg_pool)) {
        return;
    }

    s_mjpeg_pool.lock = lisa_mutex_create();
    if (!s_mjpeg_pool.lock) {
        avi_pool_disable(&s_mjpeg_pool);
        return;
    }

    uint32_t slots = 2;
#if defined(CONFIG_AVI_PLAYER_MJPEG_POOL_SLOTS)
    slots = (uint32_t)CONFIG_AVI_PLAYER_MJPEG_POOL_SLOTS;
#endif
    if (slots == 0 || slots > AVI_POOL_MAX_SLOTS) {
        slots = AVI_POOL_MAX_SLOTS;
    }
    s_mjpeg_pool.slots = slots;

    s_mjpeg_pool.slot_bytes = (uint32_t)CONFIG_AVI_PLAYER_MJPEG_POOL_SLOT_BYTES;
    if (s_mjpeg_pool.slot_bytes < 4096) {
        s_mjpeg_pool.slot_bytes = 4096;
    }

    for (uint32_t i = 0; i < s_mjpeg_pool.slots; i++) {
        /* 32 字节对齐：硬件 JPEG 解码的 GPDMA 直接从这块读码流，
         * CSK_JPEG_GPDMA_ADDR_ALIGNMENT 要求 32；而 lisa_mem_alloc 走
         * psram_malloc，只有 4 字节对齐（见 sysheap.c 的 psram_malloc）。
         * 未对齐时 DMA 不搬运，硬件静默挂死：输出缓冲一个字节都不写、
         * 无异常、无超时日志。软解码不受影响，故此前一直没暴露。
         * 下面几条 fallback 路径同理，一处都不能漏。 */
        s_mjpeg_pool.buf[i] = (uint8_t *)lisa_mem_align_alloc(32U, s_mjpeg_pool.slot_bytes);
        s_mjpeg_pool.used[i] = false;
        if (!s_mjpeg_pool.buf[i]) {
            avi_pool_disable(&s_mjpeg_pool);
            return;
        }
    }

    avi_pool_init_ready(&s_mjpeg_pool);
}

static uint8_t *mjpeg_alloc(size_t size, av_render_free_fn_t *out_free_fn, void **out_free_user)
{
    if (out_free_fn) {
        *out_free_fn = heap_free_cb;
    }
    if (out_free_user) {
        *out_free_user = NULL;
    }

    mjpeg_pool_init_if_needed();
    if (!s_mjpeg_pool.inited || s_mjpeg_pool.disabled || !s_mjpeg_pool.lock) {
        uint8_t *p = (uint8_t *)lisa_mem_align_alloc(32U, size);  /* 32 字节对齐：硬件 JPEG 解码的 GPDMA 直接读这块码流 */
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
        s_pool_stats.mjpeg_fallback_no_pool++;
        if (p) {
            s_pool_stats.mjpeg_heap_alloc_ok++;
            s_pool_stats.mjpeg_bytes_heap += (uint64_t)size;
        }
#endif
        return p;
    }
    if (size == 0 || size > s_mjpeg_pool.slot_bytes) {
        uint8_t *p = (uint8_t *)lisa_mem_align_alloc(32U, size);  /* 32 字节对齐：硬件 JPEG 解码的 GPDMA 直接读这块码流 */
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
        s_pool_stats.mjpeg_fallback_too_big++;
        if (p) {
            s_pool_stats.mjpeg_heap_alloc_ok++;
            s_pool_stats.mjpeg_bytes_heap += (uint64_t)size;
        }
#endif
        return p;
    }

    lisa_mutex_lock(s_mjpeg_pool.lock, LISA_WAIT_FOREVER);
    for (uintptr_t i = 0; i < s_mjpeg_pool.slots; i++) {
        if (!s_mjpeg_pool.used[i] && s_mjpeg_pool.buf[i]) {
            s_mjpeg_pool.used[i] = true;
            lisa_mutex_unlock(s_mjpeg_pool.lock);
            if (out_free_fn) {
                *out_free_fn = mjpeg_pool_free_cb;
            }
            if (out_free_user) {
                *out_free_user = (void *)i;
            }
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
            s_pool_stats.mjpeg_pool_hit++;
            s_pool_stats.mjpeg_bytes_pool += (uint64_t)size;
#endif
            return s_mjpeg_pool.buf[i];
        }
    }
    lisa_mutex_unlock(s_mjpeg_pool.lock);

#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
    s_pool_stats.mjpeg_pool_miss_no_slot++;
#endif
    uint8_t *p = (uint8_t *)lisa_mem_align_alloc(32U, size);  /* 32 字节对齐：硬件 JPEG 解码的 GPDMA 直接读这块码流 */
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
    if (p) {
        s_pool_stats.mjpeg_heap_alloc_ok++;
        s_pool_stats.mjpeg_bytes_heap += (uint64_t)size;
    }
#endif
    return p;
}
#endif

#if defined(CONFIG_AVI_PLAYER_AUDIO_POOL)
static avi_fixed_pool_t s_audio_pool;

#define AVI_AUDIO_POOL_PACKET_HEADROOM 128U
#define AVI_AUDIO_POOL_SLOT_BYTES_MAX  65536U

static void audio_pool_free_cb(void *data, void *user)
{
    (void)data;
    if (!s_audio_pool.inited || s_audio_pool.disabled || !s_audio_pool.lock) {
        return;
    }
    uintptr_t idx = (uintptr_t)user;
    if (idx >= s_audio_pool.slots) {
        return;
    }
    lisa_mutex_lock(s_audio_pool.lock, LISA_WAIT_FOREVER);
    s_audio_pool.used[idx] = false;
    lisa_mutex_unlock(s_audio_pool.lock);
}

static void audio_pool_init_if_needed(size_t first_packet_size)
{
    if (!avi_pool_init_begin(&s_audio_pool)) {
        return;
    }

    s_audio_pool.lock = lisa_mutex_create();
    if (!s_audio_pool.lock) {
        avi_pool_disable(&s_audio_pool);
        return;
    }

    uint32_t slots = (uint32_t)CONFIG_AVI_PLAYER_AUDIO_POOL_SLOTS;
    if (slots == 0 || slots > AVI_POOL_MAX_SLOTS) {
        slots = AVI_POOL_MAX_SLOTS;
    }
    s_audio_pool.slots = slots;

    s_audio_pool.slot_bytes = (uint32_t)CONFIG_AVI_PLAYER_AUDIO_POOL_SLOT_BYTES;
    if (s_audio_pool.slot_bytes < 512) {
        s_audio_pool.slot_bytes = 512;
    }

    if (first_packet_size <= (size_t)AVI_AUDIO_POOL_SLOT_BYTES_MAX) {
        size_t first_packet_slot_size =
            first_packet_size + AVI_AUDIO_POOL_PACKET_HEADROOM;
        uint32_t first_packet_slot =
            first_packet_slot_size > AVI_AUDIO_POOL_SLOT_BYTES_MAX
                ? AVI_AUDIO_POOL_SLOT_BYTES_MAX
                : (uint32_t)first_packet_slot_size;
        if (first_packet_slot > s_audio_pool.slot_bytes) {
            s_audio_pool.slot_bytes = first_packet_slot;
        }
    }

    for (uint32_t i = 0; i < s_audio_pool.slots; i++) {
        s_audio_pool.buf[i] = (uint8_t *)lisa_mem_alloc(s_audio_pool.slot_bytes);
        s_audio_pool.used[i] = false;
        if (!s_audio_pool.buf[i]) {
            avi_pool_disable(&s_audio_pool);
            return;
        }
    }

    avi_pool_init_ready(&s_audio_pool);
}

static uint8_t *audio_alloc(size_t size, av_render_free_fn_t *out_free_fn, void **out_free_user)
{
    if (out_free_fn) {
        *out_free_fn = heap_free_cb;
    }
    if (out_free_user) {
        *out_free_user = NULL;
    }

    audio_pool_init_if_needed(size);
    if (!s_audio_pool.inited || s_audio_pool.disabled || !s_audio_pool.lock) {
        uint8_t *p = (uint8_t *)lisa_mem_alloc(size);
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
        s_pool_stats.audio_fallback_no_pool++;
        if (p) {
            s_pool_stats.audio_heap_alloc_ok++;
            s_pool_stats.audio_bytes_heap += (uint64_t)size;
        }
#endif
        return p;
    }
    if (size == 0 || size > s_audio_pool.slot_bytes) {
        uint8_t *p = (uint8_t *)lisa_mem_alloc(size);
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
        s_pool_stats.audio_fallback_too_big++;
        if (p) {
            s_pool_stats.audio_heap_alloc_ok++;
            s_pool_stats.audio_bytes_heap += (uint64_t)size;
        }
#endif
        return p;
    }

    lisa_mutex_lock(s_audio_pool.lock, LISA_WAIT_FOREVER);
    for (uintptr_t i = 0; i < s_audio_pool.slots; i++) {
        if (!s_audio_pool.used[i] && s_audio_pool.buf[i]) {
            s_audio_pool.used[i] = true;
            lisa_mutex_unlock(s_audio_pool.lock);
            if (out_free_fn) {
                *out_free_fn = audio_pool_free_cb;
            }
            if (out_free_user) {
                *out_free_user = (void *)i;
            }
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
            s_pool_stats.audio_pool_hit++;
            s_pool_stats.audio_bytes_pool += (uint64_t)size;
#endif
            return s_audio_pool.buf[i];
        }
    }
    lisa_mutex_unlock(s_audio_pool.lock);

#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
    s_pool_stats.audio_pool_miss_no_slot++;
#endif
    uint8_t *p = (uint8_t *)lisa_mem_alloc(size);
#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
    if (p) {
        s_pool_stats.audio_heap_alloc_ok++;
        s_pool_stats.audio_bytes_heap += (uint64_t)size;
    }
#endif
    return p;
}
#endif

static bool should_log_every(uint64_t *last_ms, uint32_t period_ms)
{
    uint64_t now = lisa_os_get_tick_ms();
    if (*last_ms == 0 || (now - *last_ms) >= period_ms) {
        *last_ms = now;
        return true;
    }
    return false;
}

static int io_read_exact(avi_io_t *io, void *buf, size_t size)
{
    uint8_t *p = (uint8_t *)buf;
    size_t left = size;
    while (left > 0) {
        size_t got = 0;
        int ret = avi_io_read(io, p, left, &got);
        if (ret != 0) {
            return ret;
        }
        if (got == 0) {
            return -EIO;
        }
        p += got;
        left -= got;
    }
    return 0;
}

static int io_read_some(avi_io_t *io, void *buf, size_t size, size_t *out_got)
{
    if (out_got) {
        *out_got = 0;
    }
    size_t got = 0;
    int ret = avi_io_read(io, buf, size, &got);
    if (ret != 0) {
        return ret;
    }
    if (out_got) {
        *out_got = got;
    }
    return 0;
}

#define AVI_IDX1_ID MAKEFOURCC('i', 'd', 'x', '1')
#define AVI_IDX1_ENTRY_SIZE 16U

static uint32_t read_le32(const uint8_t *data)
{
    return (uint32_t)data[0] |
           ((uint32_t)data[1] << 8U) |
           ((uint32_t)data[2] << 16U) |
           ((uint32_t)data[3] << 24U);
}

static bool is_video_chunk_id(uint32_t id)
{
    return ((id >> 16U) & 0xFFU) == (uint32_t)'d' &&
           ((id >> 24U) & 0xFFU) == (uint32_t)'c';
}

static int seek_to_indexed_chunk(avi_io_t *io,
                                 const avi_file_info_t *info,
                                 uint64_t movi_end,
                                 uint32_t chunk_id,
                                 uint32_t chunk_size,
                                 uint32_t chunk_offset,
                                 uint8_t *chunk_header)
{
    if (!chunk_header) {
        return -EINVAL;
    }

    uint64_t bases[] = {
        (uint64_t)info->movi_start - 4U,
        (uint64_t)info->movi_start,
        0U,
    };

    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
        uint64_t position = bases[i] + chunk_offset;
        if (position < info->movi_start || position + 8U > movi_end ||
            position > INT64_MAX) {
            continue;
        }

        int ret = avi_io_seek(io, (int64_t)position, AVI_IO_SEEK_SET);
        if (ret != 0) {
            continue;
        }

        uint8_t header[8];
        ret = io_read_exact(io, header, sizeof(header));
        if (ret == 0 && read_le32(header) == chunk_id &&
            read_le32(&header[4]) == chunk_size) {
            memcpy(chunk_header, header, sizeof(header));
            return 0;
        }
    }

    return -EBADMSG;
}

static int seek_idx1_anchor_window(avi_io_t *io,
                                   const avi_file_info_t *info,
                                   uint64_t movi_end,
                                   uint32_t entry_count,
                                   uint32_t target_frame,
                                   const avi_seek_anchor_t *anchor,
                                   uint32_t *selected_frame,
                                   uint8_t *prefetched_header)
{
    if (!io || !info || !anchor || !selected_frame || !prefetched_header ||
        anchor->frame > target_frame || anchor->idx1_entry >= entry_count) {
        return -EINVAL;
    }

    uint64_t entry_position = (uint64_t)movi_end + 8U +
                              (uint64_t)anchor->idx1_entry *
                                  AVI_IDX1_ENTRY_SIZE;
    if (entry_position > INT64_MAX) {
        return -ERANGE;
    }

    int ret = avi_io_seek(io, (int64_t)entry_position, AVI_IO_SEEK_SET);
    if (ret != 0) {
        return ret;
    }

    uint32_t selected_id = anchor->chunk_id;
    uint32_t selected_offset = anchor->chunk.offset;
    uint32_t selected_size = anchor->chunk.size;
    uint32_t frame = anchor->frame;
    if (frame == target_frame) {
        *selected_frame = frame;
        ret = seek_to_indexed_chunk(io, info, movi_end, selected_id,
                                    selected_size, selected_offset,
                                    prefetched_header);
        return ret == 0 ? 0 : -ESTALE;
    }

    for (uint32_t i = anchor->idx1_entry; i < entry_count; i++) {
        if (i - anchor->idx1_entry >= AVI_IDX1_ANCHOR_SCAN_MAX_ENTRIES) {
            return -ENOTSUP;
        }

        uint8_t entry[AVI_IDX1_ENTRY_SIZE];
        ret = io_read_exact(io, entry, sizeof(entry));
        if (ret != 0) {
            return ret;
        }

        uint32_t id = read_le32(entry);
        if (i == anchor->idx1_entry) {
            if (!is_video_chunk_id(id) || id != anchor->chunk_id ||
                read_le32(&entry[8]) != anchor->chunk.offset ||
                read_le32(&entry[12]) != anchor->chunk.size) {
                return -ESTALE;
            }
            continue;
        }
        if (!is_video_chunk_id(id)) {
            continue;
        }

        frame++;
        if (frame > target_frame) {
            break;
        }
        selected_id = id;
        selected_offset = read_le32(&entry[8]);
        selected_size = read_le32(&entry[12]);
        *selected_frame = frame;
        if (frame == target_frame) {
            ret = seek_to_indexed_chunk(io, info, movi_end, selected_id,
                                        selected_size, selected_offset,
                                        prefetched_header);
            return ret == 0 ? 0 : -ESTALE;
        }
    }

    return -ENOTSUP;
}

static int seek_to_start_position(avi_io_t *io,
                                  const avi_file_info_t *info,
                                  uint32_t frame_interval_ms,
                                  uint32_t start_position_ms,
                                  avi_player_ctrl_t *ctrl,
                                  avi_seek_cache_t *cache,
                                  uint32_t *actual_position_ms,
                                  uint8_t *prefetched_header,
                                  bool *header_ready)
{
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
    uint64_t profile_start_ms = lisa_os_get_tick_ms();
#endif

    if (actual_position_ms == NULL || prefetched_header == NULL ||
        header_ready == NULL) {
        return -EINVAL;
    }
    *actual_position_ms = 0U;
    *header_ready = false;

    if (start_position_ms == 0U) {
        return avi_io_seek(io, (int64_t)info->movi_start,
                           AVI_IO_SEEK_SET);
    }
    if (info->movi_start < 4U || info->movi_size < 4U ||
        frame_interval_ms == 0U) {
        return -EBADMSG;
    }

    uint64_t movi_end = (uint64_t)info->movi_start + info->movi_size - 4U;
    if (movi_end > INT64_MAX) {
        return -ERANGE;
    }

    int ret = 0;
    uint32_t target_frame = start_position_ms / frame_interval_ms;
    if (info->total_frames > 0U && target_frame >= info->total_frames) {
        target_frame = info->total_frames - 1U;
    }

    uint32_t selected_id = 0U;
    uint32_t selected_size = 0U;
    uint32_t selected_offset = 0U;
    uint32_t selected_frame = 0U;
    bool selected = false;
    bool cache_building = avi_seek_cache_prepare_index(cache);
    uint32_t entry_count = 0U;

    /* The idx1 header is immutable for a cache key. Reusing its entry count
     * avoids reopening the AVI tail before every incremental scan. */
    if (cache_building && cache->idx1_entry_count > 0U) {
        entry_count = cache->idx1_entry_count;
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
        LISA_LOGI(LOG_TAG,
                  "AVI_SEEK_PROFILE stage=idx1_header_cache_hit entries=%u",
                  (unsigned)entry_count);
#endif
    } else {
        ret = avi_io_seek(io, (int64_t)movi_end, AVI_IO_SEEK_SET);
        if (ret != 0) {
            return ret;
        }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
        LISA_LOGI(LOG_TAG,
                  "AVI_SEEK_PROFILE stage=idx1_tail_seek_done target=%ums elapsed=%llums",
                  (unsigned)start_position_ms,
                  (unsigned long long)(lisa_os_get_tick_ms() - profile_start_ms));
#endif

        uint8_t index_header[8];
        ret = io_read_exact(io, index_header, sizeof(index_header));
        if (ret != 0) {
            return ret;
        }
        uint32_t index_size = read_le32(&index_header[4]);
        if (read_le32(index_header) != AVI_IDX1_ID ||
            index_size < AVI_IDX1_ENTRY_SIZE ||
            (index_size % AVI_IDX1_ENTRY_SIZE) != 0U) {
            return -ENOTSUP;
        }
        entry_count = index_size / AVI_IDX1_ENTRY_SIZE;
        if (cache_building) {
            cache->idx1_entry_count = entry_count;
        }
    }

    avi_seek_anchor_t anchor;
    if (cache_building && cache->index_valid &&
        avi_seek_cache_get_anchor(cache, target_frame, &anchor)) {
        ret = seek_idx1_anchor_window(io, info, movi_end, entry_count,
                                      target_frame, &anchor, &selected_frame,
                                      prefetched_header);
        if (ret == 0) {
            *header_ready = true;
            uint64_t position = (uint64_t)selected_frame * frame_interval_ms;
            *actual_position_ms = position > UINT32_MAX
                                      ? UINT32_MAX
                                      : (uint32_t)position;
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            LISA_LOGI(LOG_TAG,
                      "AVI_SEEK_PROFILE stage=idx1_anchor_window_hit target_frame=%u anchor_frame=%u window=%u anchors=%u",
                      (unsigned)target_frame, (unsigned)anchor.frame,
                      (unsigned)(target_frame - anchor.frame),
                      (unsigned)cache->anchor_count);
#endif
            return 0;
        }
        if (ret == -ESTALE) {
            avi_seek_cache_clear_index(cache);
            return ret;
        }
    }

    uint32_t scan_entry = 0U;
    uint32_t video_frame = 0U;
    bool cache_target_before_scanned = false;

    if (cache_building && cache->index_valid &&
        target_frame >= cache->video_count) {
        scan_entry = cache->idx1_entries_scanned;
        video_frame = cache->video_count;
        if (scan_entry > entry_count) {
            avi_seek_cache_clear_index(cache);
            scan_entry = 0U;
            video_frame = 0U;
        }
    } else if (cache_building && cache->index_valid) {
        cache_target_before_scanned = true;
    }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
    uint64_t scan_start_ms = lisa_os_get_tick_ms();
    LISA_LOGI(LOG_TAG,
              "AVI_SEEK_PROFILE stage=idx1_scan_begin target_frame=%u entries=%u start_entry=%u cached_video=%u",
              (unsigned)target_frame, (unsigned)entry_count,
              (unsigned)scan_entry, (unsigned)cache->video_count);
#endif

    /* Exact scanning is the cache-building path. Never validate an estimated
     * candidate by rereading the idx1 prefix over HTTP. */
    {
        uint64_t entry_position = (uint64_t)movi_end + 8U +
                                  (uint64_t)scan_entry * AVI_IDX1_ENTRY_SIZE;
        if (entry_position > INT64_MAX) {
            return -ERANGE;
        }
        ret = avi_io_seek(io, (int64_t)entry_position, AVI_IO_SEEK_SET);
        if (ret != 0) {
            return ret;
        }
    }

    /* A sparse cache cannot provide an exact fallback for a target before the
     * scanned prefix without scanning from the beginning. Clear only the
     * anchors; metadata and the cached idx1 entry count remain reusable. */
    if (cache_target_before_scanned) {
        avi_seek_cache_clear_index(cache);
        cache_building = avi_seek_cache_prepare_index(cache);
    }

    for (uint32_t i = scan_entry; i < entry_count; i++) {
        uint8_t entry[AVI_IDX1_ENTRY_SIZE];
        ret = io_read_exact(io, entry, sizeof(entry));
        if (ret != 0) {
            return ret;
        }

        if ((i % 64U) == 0U) {
            ret = ctrl_wait_if_paused_or_stopped(ctrl);
            if (ret != 0) {
                return ret;
            }
        }

        uint32_t id = read_le32(entry);
        if (!is_video_chunk_id(id)) {
            if (cache_building) {
                cache->idx1_entries_scanned = i + 1U;
            }
            continue;
        }

        uint32_t offset = read_le32(&entry[8]);
        uint32_t size = read_le32(&entry[12]);
        if (cache_building &&
            !avi_seek_cache_append_anchor(cache, video_frame, i, id, offset,
                                          size)) {
            avi_seek_cache_clear_index(cache);
            cache_building = false;
        }

        if (cache_building) {
            cache->video_count = video_frame + 1U;
            cache->idx1_entries_scanned = i + 1U;
        }

        if (!selected || video_frame <= target_frame) {
            selected_id = id;
            selected_offset = offset;
            selected_size = size;
            selected_frame = video_frame;
            selected = true;
        }
        if (video_frame >= target_frame) {
            break;
        }
        video_frame++;
    }

    if (!selected) {
        return -ENOTSUP;
    }

    if (cache_building) {
        avi_seek_cache_finish_index(cache);
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
        LISA_LOGI(LOG_TAG,
                  "AVI_SEEK_PROFILE stage=idx1_cache_built anchors=%u video_entries=%u idx1_entries=%u",
                  (unsigned)cache->anchor_count,
                  (unsigned)cache->video_count,
                  (unsigned)cache->idx1_entries_scanned);
#endif
    }

    ret = seek_to_indexed_chunk(io, info, movi_end, selected_id,
                                selected_size, selected_offset,
                                prefetched_header);
    if (ret != 0) {
        return ret;
    }
    *header_ready = true;

    uint64_t position = (uint64_t)selected_frame * frame_interval_ms;
    *actual_position_ms = position > UINT32_MAX
                              ? UINT32_MAX
                              : (uint32_t)position;

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
    LISA_LOGI(LOG_TAG,
              "AVI_SEEK_PROFILE stage=idx1_scan_done target_frame=%u selected_frame=%u elapsed=%llums total=%llums",
              (unsigned)target_frame, (unsigned)selected_frame,
              (unsigned long long)(lisa_os_get_tick_ms() - scan_start_ms),
              (unsigned long long)(lisa_os_get_tick_ms() - profile_start_ms));
#endif
    return 0;
}

static int avi_player_play_io_from_ex_impl(avi_io_t *io, av_render_t *render,
                                           uint32_t max_frames,
                                           uint32_t start_position_ms,
                                           avi_player_ctrl_t *ctrl,
                                           avi_seek_cache_t *cache,
                                           const char *cache_key)
{
    if (!io || !render) {
        return -EINVAL;
    }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
    uint64_t profile_start_ms = lisa_os_get_tick_ms();
    bool profile_first_video = false;
    bool profile_first_audio = false;
    if (start_position_ms != 0U) {
        LISA_LOGI(LOG_TAG,
                  "AVI_SEEK_PROFILE stage=play_io_begin target=%ums",
                  (unsigned)start_position_ms);
    }
#endif

    int cret = ctrl_wait_if_paused_or_stopped(ctrl);
    if (cret != 0) {
        return cret;
    }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
    uint64_t prof_last_ms = 0;
    uint64_t prof_hdr_ms = 0;
    uint64_t prof_io_ms_sum = 0;
    uint32_t prof_io_ms_max = 0;
    uint64_t prof_push_ms_sum = 0;
    uint32_t prof_push_ms_max = 0;
    uint32_t prof_chunks = 0;
    /* 诊断用：把音频 push 从合计里拆出来。原本音视频两处 av_render_push()
     * 都累加进 prof_push_ms_sum，分不清 22ms 均值是谁贡献的。 */
    uint64_t prof_apush_ms_sum = 0;
    uint32_t prof_apush_ms_max = 0;
    uint32_t prof_apush_cnt = 0;
#endif

    avi_file_info_t info;
    int ret = 0;
    bool metadata_cache_hit =
        avi_seek_cache_get_metadata(cache, io, cache_key, &info);
    if (!metadata_cache_hit && cache_key == NULL) {
        /* IO callers without a stable key must never inherit a prior stream's
         * metadata or sparse index from this controller. */
        avi_seek_cache_release(cache);
    }
    if (metadata_cache_hit) {
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
        if (start_position_ms != 0U) {
            LISA_LOGI(LOG_TAG,
                      "AVI_SEEK_PROFILE stage=metadata_cache_hit total=%llums",
                      (unsigned long long)(lisa_os_get_tick_ms() - profile_start_ms));
        }
#endif
    } else {
        const uint32_t header_read = 64 * 1024;
        uint8_t *header_buf = (uint8_t *)lisa_mem_alloc(header_read);
        if (!header_buf) {
            return -ENOMEM;
        }
        memset(header_buf, 0, header_read);

        size_t got_total = 0;
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
        uint64_t t_hdr0 = lisa_os_get_tick_ms();
#endif
        while (got_total < header_read) {
            cret = ctrl_wait_if_paused_or_stopped(ctrl);
            if (cret != 0) {
                lisa_mem_free(header_buf);
                return cret;
            }
            size_t got = 0;
            int r = io_read_some(io, header_buf + got_total,
                                 header_read - got_total, &got);
            if (r != 0) {
                lisa_mem_free(header_buf);
                return r;
            }
            if (got == 0) {
                break;
            }
            got_total += got;
        }
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
        prof_hdr_ms = lisa_os_get_tick_ms() - t_hdr0;
        if (start_position_ms != 0U) {
            LISA_LOGI(LOG_TAG,
                      "AVI_SEEK_PROFILE stage=header_read_done bytes=%u elapsed=%llums total=%llums",
                      (unsigned)got_total,
                      (unsigned long long)prof_hdr_ms,
                      (unsigned long long)(lisa_os_get_tick_ms() - profile_start_ms));
        }
#endif
        if (got_total == 0) {
            lisa_mem_free(header_buf);
            return -EIO;
        }

        int parse_ret = avi_parse(&info, header_buf, (uint32_t)got_total);
        lisa_mem_free(header_buf);
        if (parse_ret != 0) {
            LISA_LOGE(LOG_TAG, "AVI parse failed: %d", parse_ret);
            return parse_ret;
        }
    }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
    if (start_position_ms != 0U) {
        LISA_LOGI(LOG_TAG,
                  "AVI_SEEK_PROFILE stage=avi_parse_done total=%llums",
                  (unsigned long long)(lisa_os_get_tick_ms() - profile_start_ms));
    }
#endif

    /* 打印音视频编码格式，便于播放时验证解析结果。 */
    LISA_LOGI(LOG_TAG,
              "AVI stream: video=%s %ux%u fps=%u; audio=%s tag=0x%04x %uHz %uch %ubits",
              avi_video_codec_str(info.vids_format),
              (unsigned)info.vids_width,
              (unsigned)info.vids_height,
              (unsigned)info.vids_fps,
              avi_audio_codec_str(info.auds_format_tag),
              (unsigned)info.auds_format_tag,
              (unsigned)info.auds_sample_rate,
              (unsigned)info.auds_channels,
              (unsigned)info.auds_bits);

    if (info.vids_format != AVI_VIDEO_FORMAT_MJPEG) {
        LISA_LOGE(LOG_TAG, "Only support MJPEG video currently");
        return -ENOTSUP;
    }

    /*
     * 视频时序：
     * 有些 AVI 的 STRH rate/scale 不可靠，优先使用 AVIH 的 us_per_frame（若存在）。
     */
    uint32_t video_frame_interval_ms = 40;
    uint32_t effective_fps = 0;
    if (info.avih_us_per_frame > 0) {
        video_frame_interval_ms = (info.avih_us_per_frame + 500U) / 1000U;
        if (video_frame_interval_ms == 0) {
            video_frame_interval_ms = 1;
        }
        effective_fps =
            (1000U + video_frame_interval_ms / 2U) /
            video_frame_interval_ms;
        if (effective_fps == 0) {
            effective_fps = 1;
        }
    } else if (info.vids_fps > 0) {
        video_frame_interval_ms = 1000U / info.vids_fps;
        if (video_frame_interval_ms == 0) {
            video_frame_interval_ms = 1;
        }
        effective_fps = info.vids_fps;
    }
    if (effective_fps == 0) {
        effective_fps = 25;
    }

    if (!metadata_cache_hit && cache_key != NULL) {
        avi_io_identity_t identity;
        if (avi_io_get_identity(io, &identity) == 0) {
            (void)avi_seek_cache_store_metadata(cache, cache_key, &info,
                                                &identity,
                                                video_frame_interval_ms);
        } else {
            (void)avi_seek_cache_store_metadata(cache, cache_key, &info, NULL,
                                                video_frame_interval_ms);
        }
    }

    if (ctrl) {
        ctrl->duration_ms = (uint32_t)((uint64_t)info.total_frames * video_frame_interval_ms);
        ctrl->position_ms = 0;
    }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
    LISA_LOGI(LOG_TAG,
              "AVI video: %ux%u fps(strh)=%u rate/scale=%u/%u avih_uspf=%u -> use fps=%u interval=%ums",
              (unsigned)info.vids_width,
              (unsigned)info.vids_height,
              (unsigned)info.vids_fps,
              (unsigned)info.vids_strh_rate,
              (unsigned)info.vids_strh_scale,
              (unsigned)info.avih_us_per_frame,
              (unsigned)effective_fps,
              (unsigned)video_frame_interval_ms);
#endif

    av_render_video_stream_info_t vinfo = {
        .width = info.vids_width,
        .height = info.vids_height,
        .fps = (uint16_t)effective_fps,
    };
    ret = av_render_add_video_stream(render, &vinfo);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "video renderer prepare failed: %d", ret);
        return ret;
    }

    uint64_t vstat_last_ms = 0;
    uint32_t vstat_enq = 0;
    uint32_t vstat_drop = 0;
    uint32_t vstat_replace = 0;
    uint32_t vstat_inline = 0;
    uint32_t vstat_skip = 0;

    /* 视频平均帧率统计：以“成功 push 到 render”的帧为基准（更接近实际播放）。 */
    uint64_t vfps_start_ms = 0;
    uint32_t vfps_total_enq = 0;

#if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
    uint64_t pstat_last_ms = 0;
#endif

    /* demux 侧音频统计：用于判断 SD/I/O 带宽是否导致音频“吃不饱” */
    uint64_t astat_last_ms = 0;
    uint64_t astat_last_window_ms = 0;
    uint64_t astat_bytes_window = 0;
    uint32_t astat_chunks_window = 0;
    uint8_t drop_video_for_audio = 0;
    uint32_t expected_audio_bps = 0;
    uint32_t adaptive_audio_bps_ref = 0;
    uint32_t adaptive_audio_bps_windows = 0;
    int drop_low_streak = 0;
    int drop_good_streak = 0;

    /* 视频解码由 av_render 内部处理（mjpeg decoder）。 */

    if (info.auds_sample_rate != 0) {
        /* 支持 PCM（WAVE_FORMAT_PCM）与 MP3（WAVE_FORMAT_MPEGLAYER3）。 */
        if (info.auds_format_tag == AVI_WAVE_FORMAT_PCM) {
            if (info.auds_bits != 16) {
                LISA_LOGW(LOG_TAG,
                          "AVI PCM audio not supported: bits=%u (only PCM s16le supported). Audio will be muted.",
                          (unsigned)info.auds_bits);
                info.auds_sample_rate = 0;
            }
        } else if (info.auds_format_tag == AVI_WAVE_FORMAT_MPEGLAYER3) {
            /* MP3 在 av_render 侧解码为 PCM s16le（内置或运行期注册）。 */
            info.auds_bits = 16;
        } else {
            LISA_LOGW(LOG_TAG,
                      "AVI audio not supported: format_tag=0x%04x bits=%u. Audio will be muted.",
                      (unsigned)info.auds_format_tag,
                      (unsigned)info.auds_bits);
            info.auds_sample_rate = 0;
        }
    }

    if (info.auds_sample_rate != 0) {
        uint32_t effective_sample_rate = info.auds_sample_rate;
        uint32_t derived_by_strf = 0;
        uint32_t derived_by_strh = 0;

        if (info.auds_avg_bytes_per_sec && info.auds_block_align) {
            derived_by_strf = info.auds_avg_bytes_per_sec / info.auds_block_align;
        }
        if (info.auds_strh_rate && info.auds_strh_scale) {
            derived_by_strh = info.auds_strh_rate / info.auds_strh_scale;
        }

        uint32_t preferred = 0;
        if (derived_by_strf > 0) {
            preferred = derived_by_strf;
        } else if (derived_by_strh > 0) {
            preferred = derived_by_strh;
        }

        const bool header_rate_valid = (info.auds_sample_rate >= 8000U && info.auds_sample_rate <= 96000U);
        const bool derived_rate_valid = (preferred >= 8000U && preferred <= 96000U);

        if (!header_rate_valid && derived_rate_valid) {
            effective_sample_rate = preferred;
        } else if (header_rate_valid && derived_rate_valid) {
            uint32_t hi = (effective_sample_rate > preferred) ? effective_sample_rate : preferred;
            uint32_t lo = (effective_sample_rate > preferred) ? preferred : effective_sample_rate;
            if (lo != 0 && (hi - lo) <= (hi / 20)) { /* 差异 <=5% */
                effective_sample_rate = preferred;
            }
        }

        if (!header_rate_valid && !derived_rate_valid) {
            effective_sample_rate = 16000U;
        }

        LISA_LOGI(LOG_TAG,
              "AVI audio: %s %u Hz, %u ch, %u bits (tag=0x%04x align=%u avgBps=%u strh=%u/%u eff=%u)",
              avi_audio_codec_str(info.auds_format_tag),
                  (unsigned)info.auds_sample_rate,
                  (unsigned)info.auds_channels,
                  (unsigned)info.auds_bits,
                  (unsigned)info.auds_format_tag,
                  (unsigned)info.auds_block_align,
                  (unsigned)info.auds_avg_bytes_per_sec,
                  (unsigned)info.auds_strh_rate,
                  (unsigned)info.auds_strh_scale,
                  (unsigned)effective_sample_rate);

        av_render_audio_stream_info_t ainfo = {
            .channels = info.auds_channels,
            .sample_rate = effective_sample_rate,
            /* MP3 会解码为 PCM s16le；PCM 则保持其原始位宽（当前仅支持 16bit） */
            .bits_per_sample = 16,
        };
        av_render_add_audio_stream(render, &ainfo);

        /* 把最终采用的采样率写回，供后续 audio_pts 计算使用 */
        info.auds_sample_rate = effective_sample_rate;

        /* 期望 bytes/sec：用于 demux 吞吐诊断 */
        if (info.auds_format_tag == AVI_WAVE_FORMAT_PCM) {
            uint32_t bytes_per_frame = info.auds_block_align;
            if (bytes_per_frame == 0) {
                bytes_per_frame = (info.auds_bits / 8U) * info.auds_channels;
            }
            if (bytes_per_frame && info.auds_sample_rate) {
                expected_audio_bps = info.auds_sample_rate * bytes_per_frame;
            }
        } else if (info.auds_format_tag == AVI_WAVE_FORMAT_MPEGLAYER3) {
            /* MP3：avg_bytes_per_sec 基本是我们能拿到的最好线索 */
            expected_audio_bps = info.auds_avg_bytes_per_sec;
        }
    } else {
        LISA_LOGW(LOG_TAG, "AVI has no audio stream info; audio will be ignored");
    }

    uint32_t actual_start_position_ms = 0U;
    uint8_t prefetched_header[8];
    bool header_ready = false;
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
    if (start_position_ms != 0U) {
        LISA_LOGI(LOG_TAG,
                  "AVI_SEEK_PROFILE stage=seek_index_begin target=%ums",
                  (unsigned)start_position_ms);
    }
#endif
    ret = seek_to_start_position(io, &info, video_frame_interval_ms,
                                 start_position_ms, ctrl, cache,
                                 &actual_start_position_ms,
                                 prefetched_header, &header_ready);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "seek start %ums failed: %d",
                  (unsigned)start_position_ms, ret);
        return ret;
    }

    bool cache_identity_checked = !metadata_cache_hit;
    if (metadata_cache_hit && header_ready) {
        ret = avi_seek_cache_validate_identity(cache, io);
        if (ret != 0) {
            return ret;
        }
        cache_identity_checked = true;
    }

    if (ctrl) {
        ctrl->position_ms = actual_start_position_ms;
    }
    if (start_position_ms != 0U) {
        LISA_LOGI(LOG_TAG, "AVI start position: requested=%ums actual=%ums",
                  (unsigned)start_position_ms,
                  (unsigned)actual_start_position_ms);
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
        LISA_LOGI(LOG_TAG,
                  "AVI_SEEK_PROFILE stage=seek_index_done actual=%ums total=%llums",
                  (unsigned)actual_start_position_ms,
                  (unsigned long long)(lisa_os_get_tick_ms() - profile_start_ms));
#endif
    }

    uint32_t frame_no = 0;
    uint32_t video_pts = actual_start_position_ms;
    uint32_t audio_pts = actual_start_position_ms;

#if defined(CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS)
    uint32_t adaptive_target_fps = effective_fps;
    uint32_t adaptive_keep_acc = 0;
    int adaptive_demux_low_streak = 0;
    int adaptive_demux_good_streak = 0;
    uint64_t adaptive_fps_last_change_ms = 0;
    uint8_t adaptive_conservative_down_count = 0;
    const uint8_t adaptive_conservative_down_max = 2;
    uint32_t adaptive_vframe_size_ref = 0;
    int adaptive_vframe_big_streak = 0;
#endif

    bool seen_audio_chunk = false;

    /* 基于 wall-clock 的 lead 控制：用于改善音频连续性 */
    uint64_t play_start_ms = 0;
    int lead_low_streak = 0;
    int lead_good_streak = 0;

    while (1) {
        cret = ctrl_wait_if_paused_or_stopped(ctrl);
        if (cret != 0) {
            ret = cret;
            break;
        }

        uint8_t hdr_buf[8];
        size_t hdr_got = 0;
        if (header_ready) {
            memcpy(hdr_buf, prefetched_header, sizeof(hdr_buf));
            hdr_got = sizeof(hdr_buf);
            header_ready = false;
        }
        while (hdr_got < sizeof(hdr_buf)) {
            size_t got = 0;
            ret = io_read_some(io, hdr_buf + hdr_got, sizeof(hdr_buf) - hdr_got, &got);
            if (ret != 0) {
                break;
            }
            if (got == 0) {
                if (hdr_got == 0) {
                    ret = 0;
                } else {
                    ret = -EIO;
                }
                break;
            }
            hdr_got += got;
        }
        if (ret != 0 || hdr_got == 0) {
            break;
        }
        if (hdr_got < sizeof(hdr_buf)) {
            ret = -EIO;
            break;
        }

        if (metadata_cache_hit && !cache_identity_checked) {
            ret = avi_seek_cache_validate_identity(cache, io);
            if (ret != 0) {
                break;
            }
            cache_identity_checked = true;
        }

        uint8_t id[4] = {hdr_buf[0], hdr_buf[1], hdr_buf[2], hdr_buf[3]};
        uint32_t size = (uint32_t)hdr_buf[4] | ((uint32_t)hdr_buf[5] << 8) | ((uint32_t)hdr_buf[6] << 16) |
                        ((uint32_t)hdr_buf[7] << 24);

        if (size == 0) {
            continue;
        }

        /* AVI chunk 以 2 字节对齐 */
        uint32_t padded = (size + 1) & ~1U;

    #if defined(CONFIG_AVI_PLAYER_POOL_STATS_LOG)
        if (should_log_every(&pstat_last_ms, 2000)) {
            pool_stats_log_and_reset();
        }
    #endif

        if (id[2] == 'd' && id[3] == 'c') {
            /* 视频（MJPEG） */

            cret = ctrl_wait_if_paused_or_stopped(ctrl);
            if (cret != 0) {
                ret = cret;
                break;
            }

            /*
             * 注意：丢视频的策略由“音频 chunk 路径”的 demux 带宽检查控制
             *（bps vs expected_audio_bps）。不要在这里再引入基于 wall-clock
             * 的启发式规则，否则可能误触发，导致在音频顺畅时视频也被永久性饿死。
             */

            /*
             * 如果 demux 跟不上音频带宽（通常受限于 SD/I/O），
             * 则跳过读取视频 payload，以优先保障音频连续性。
             */
            if (drop_video_for_audio && info.auds_sample_rate) {
                (void)avi_io_seek(io, (int64_t)padded, AVI_IO_SEEK_CUR);
                vstat_skip++;
                frame_no++;

                /*
                 * 重要：当我们主动跳过视频以保障音频时，不要让 video_pts 持续
                 * 向“遥远的未来”推进。否则视频恢复后，A/V 同步会认为视频严重超前，
                 * 从而等待数百毫秒，导致视觉卡顿。
                 */
                if (audio_pts > 0) {
                    uint32_t target = audio_pts;
                    /* 保持极小的提前量，避免下一帧被判定为“迟到” */
                    if (video_frame_interval_ms > 0) {
                        target += video_frame_interval_ms;
                    }
                    video_pts = target;
                } else {
                    video_pts += video_frame_interval_ms;
                }
                if (ctrl) { ctrl->position_ms = video_pts; }
                continue;
            }

#if defined(CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS)
            {
                uint32_t min_fps = (uint32_t)CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS_MIN;
                uint64_t now_adapt_ms = lisa_os_get_tick_ms();
                bool cooldown_ok = (adaptive_fps_last_change_ms == 0) ||
                                   ((now_adapt_ms - adaptive_fps_last_change_ms) >= 2000U);

                if (adaptive_vframe_size_ref == 0) {
                    adaptive_vframe_size_ref = size;
                } else {
                    uint32_t old_ref = adaptive_vframe_size_ref;
                    adaptive_vframe_size_ref = (old_ref * 7U + size) / 8U;
                    if (adaptive_vframe_size_ref < 1024U) {
                        adaptive_vframe_size_ref = 1024U;
                    }
                }

                bool large_abs = (size >= 9000U);
                bool large_rel = (adaptive_vframe_size_ref > 0U) &&
                                 (size > (adaptive_vframe_size_ref * 17U / 10U));
                bool large_frame = large_abs || large_rel;

                if (large_frame) {
                    adaptive_vframe_big_streak++;
                } else {
                    adaptive_vframe_big_streak = 0;
                }

                if (cooldown_ok && adaptive_vframe_big_streak >= 4 &&
                    adaptive_target_fps > min_fps &&
                    adaptive_conservative_down_count < adaptive_conservative_down_max &&
                    frame_no >= 120U) {
                    uint32_t old = adaptive_target_fps;
                    uint32_t step = (uint32_t)CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS_STEP;
                    if (adaptive_conservative_down_count == 0U) {
                        step *= 2U;
                    }
                    if (step == 0U) {
                        step = 1U;
                    }
                    adaptive_target_fps = (adaptive_target_fps > (min_fps + step)) ? (adaptive_target_fps - step) : min_fps;
                    adaptive_demux_low_streak = 0;
                    adaptive_demux_good_streak = 0;
                    adaptive_fps_last_change_ms = now_adapt_ms;
                    adaptive_keep_acc = 0;
                    adaptive_conservative_down_count++;
                    adaptive_vframe_big_streak = 0;
                    LISA_LOGW(LOG_TAG,
                              "adaptive fps down: %u -> %u (vsz=%u ref=%u mode=oneway n=%u)",
                              (unsigned)old,
                              (unsigned)adaptive_target_fps,
                              (unsigned)size,
                              (unsigned)adaptive_vframe_size_ref,
                              (unsigned)adaptive_conservative_down_count);
                }
            }

            if (adaptive_target_fps == 0) {
                adaptive_target_fps = effective_fps;
            }
            if (effective_fps > 0 && adaptive_target_fps < effective_fps) {
                adaptive_keep_acc += adaptive_target_fps;
                if (adaptive_keep_acc < effective_fps) {
                    (void)avi_io_seek(io, (int64_t)padded, AVI_IO_SEEK_CUR);
                    vstat_skip++;
                    frame_no++;
                    video_pts += video_frame_interval_ms;
                    if (ctrl) { ctrl->position_ms = video_pts; }
                    continue;
                }
                adaptive_keep_acc -= effective_fps;
            }
#endif

            av_render_free_fn_t free_fn = heap_free_cb;
            void *free_user = NULL;

#if defined(CONFIG_AVI_PLAYER_MJPEG_POOL)
            uint8_t *jpeg = mjpeg_alloc(size, &free_fn, &free_user);
#else
            uint8_t *jpeg = (uint8_t *)lisa_mem_align_alloc(32U, size);  /* 32 字节对齐：硬件 JPEG 解码的 GPDMA 直接读这块码流 */
#endif
            if (!jpeg) {
                ret = -ENOMEM;
                break;
            }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            uint64_t t_io0 = lisa_os_get_tick_ms();
#endif
            ret = io_read_exact(io, jpeg, size);
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            uint64_t t_io1 = lisa_os_get_tick_ms();
            uint32_t ioms = (t_io1 >= t_io0) ? (uint32_t)(t_io1 - t_io0) : 0;
            prof_io_ms_sum += ioms;
            if (ioms > prof_io_ms_max) {
                prof_io_ms_max = ioms;
            }
#endif
            if (ret != 0) {
                if (free_fn) {
                    free_fn(jpeg, free_user);
                } else {
                    lisa_mem_free(jpeg);
                }
                break;
            }
            if (padded > size) {
                (void)avi_io_seek(io, 1, AVI_IO_SEEK_CUR);
            }

            /* 把 MJPEG payload 推给 av_render 进行解码 */
            av_render_pkt_t vpkt = {
                .type = AV_RENDER_PKT_VIDEO_MJPEG,
                .pts_ms = video_pts,
                .buf = {
                    .data = jpeg,
                    .size = (uint32_t)size,
                    .free_fn = free_fn,
                    .free_user = free_user,
                },
            };

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG) || defined(CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS)
            uint64_t t_p0 = lisa_os_get_tick_ms();
#endif
            int pret = av_render_push(render, &vpkt);
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG) || defined(CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS)
            uint64_t t_p1 = lisa_os_get_tick_ms();
            uint32_t pms = (t_p1 >= t_p0) ? (uint32_t)(t_p1 - t_p0) : 0;
#endif
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            prof_push_ms_sum += pms;
            if (pms > prof_push_ms_max) {
                prof_push_ms_max = pms;
            }
            prof_chunks++;
#endif
            if (pret != 0) {
                /* 出错时由 av_render 释放 jpeg */
                vstat_drop++;
            } else {
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
                if (start_position_ms != 0U && !profile_first_video) {
                    profile_first_video = true;
                    LISA_LOGI(LOG_TAG,
                              "AVI_SEEK_PROFILE stage=first_video_push pts=%ums total=%llums",
                              (unsigned)video_pts,
                              (unsigned long long)(lisa_os_get_tick_ms() - profile_start_ms));
                }
#endif
                vstat_enq++;
                vfps_total_enq++;
                if (vfps_start_ms == 0) {
                    vfps_start_ms = lisa_os_get_tick_ms();
                }

#if defined(CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS)
                (void)pms;
#endif
            }

            cret = ctrl_wait_if_paused_or_stopped(ctrl);
            if (cret != 0) {
                ret = cret;
                break;
            }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            {
                uint64_t nowp = lisa_os_get_tick_ms();
                if (prof_last_ms == 0) {
                    prof_last_ms = nowp;
                }
                if ((nowp - prof_last_ms) >= 1000) {
                    uint32_t avg_io = (prof_chunks > 0) ? (uint32_t)(prof_io_ms_sum / prof_chunks) : 0;
                    uint32_t avg_p = (prof_chunks > 0) ? (uint32_t)(prof_push_ms_sum / prof_chunks) : 0;
                    uint32_t avg_ap = (prof_apush_cnt > 0)
                                          ? (uint32_t)(prof_apush_ms_sum / prof_apush_cnt)
                                          : 0;
                    LISA_LOGI(LOG_TAG,
                              "prof: hdr=%llums io(avg/max)=%u/%ums push(avg/max)=%u/%ums chunks=%u apush(avg/max)=%u/%ums acnt=%u",
                              (unsigned long long)prof_hdr_ms,
                              (unsigned)avg_io,
                              (unsigned)prof_io_ms_max,
                              (unsigned)avg_p,
                              (unsigned)prof_push_ms_max,
                              (unsigned)prof_chunks,
                              (unsigned)avg_ap,
                              (unsigned)prof_apush_ms_max,
                              (unsigned)prof_apush_cnt);
                    prof_last_ms = nowp;
                    prof_hdr_ms = 0;
                    prof_io_ms_sum = 0;
                    prof_io_ms_max = 0;
                    prof_push_ms_sum = 0;
                    prof_push_ms_max = 0;
                    prof_chunks = 0;
                    prof_apush_ms_sum = 0;
                    prof_apush_ms_max = 0;
                    prof_apush_cnt = 0;
                }
            }
#endif

            if (should_log_every(&vstat_last_ms, 1000)) {
                if (vfps_start_ms != 0 && vfps_total_enq != 0) {
                    uint64_t now_ms = lisa_os_get_tick_ms();
                    uint64_t elapsed_ms = (now_ms >= vfps_start_ms) ? (now_ms - vfps_start_ms) : 0;
                    if (elapsed_ms == 0) {
                        elapsed_ms = 1;
                    }

                    /* avg_fps_x100 = frames / (elapsed_ms/1000) * 100 */
                    uint64_t avg_fps_x100 = ((uint64_t)vfps_total_enq * 100000ULL) / elapsed_ms;
                    LISA_LOGI(LOG_TAG,
                              "video fps(avg): %u.%02u (target=%u enq=%u elapsed=%llums)",
                              (unsigned)(avg_fps_x100 / 100ULL),
                              (unsigned)(avg_fps_x100 % 100ULL),
#if defined(CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS)
                              (unsigned)adaptive_target_fps,
#else
                              (unsigned)effective_fps,
#endif
                              (unsigned)vfps_total_enq,
                              (unsigned long long)elapsed_ms);
                }
#if defined(CONFIG_AVI_PLAYER_STATS_LOG)
                LISA_LOGI(LOG_TAG,
                          "video stat: enq=%u drop=%u repl=%u skip=%u",
                          (unsigned)vstat_enq,
                          (unsigned)vstat_drop,
                          (unsigned)vstat_replace,
                          (unsigned)vstat_skip);
#endif
            }

            frame_no++;
            video_pts += video_frame_interval_ms;
            if (ctrl) { ctrl->position_ms = video_pts; }

            if (max_frames && frame_no >= max_frames) {
                break;
            }
        } else if (id[2] == 'w' && id[3] == 'b') {
            /* 音频（PCM/MP3） */

            cret = ctrl_wait_if_paused_or_stopped(ctrl);
            if (cret != 0) {
                ret = cret;
                break;
            }
            /*
             * 有些 AVI 会把音频 chunk 插得很晚（例如先出 ~1s 视频才开始音频）。
             * 如果这种情况下 audio_pts 仍从 0 开始，视频会显得“超前 ~1s”，
             * render 侧会等待，直到追平为止，表现为 ~1fps。
             *
             * 因此：把第一包音频 PTS 对齐到当前视频 PTS，保持 A/V 时间轴一致。
             */
            if (!seen_audio_chunk) {
                seen_audio_chunk = true;
                if (video_pts > 0 && audio_pts == 0) {
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
                    LISA_LOGI(LOG_TAG, "AVI A/V align: first audio chunk, shift audio_pts 0 -> %ums", (unsigned)video_pts);
#endif
                    audio_pts = video_pts;
                }
            }

            uint32_t pkt_pts = audio_pts;

            if (info.auds_sample_rate) {
                uint64_t now_ms = lisa_os_get_tick_ms();
                if (play_start_ms == 0) {
                    play_start_ms = now_ms;
                }
            }

            uint32_t bytes_per_frame2 = 0;
            if (info.auds_block_align) {
                bytes_per_frame2 = info.auds_block_align;
            } else if (info.auds_channels && info.auds_bits) {
                bytes_per_frame2 = (info.auds_bits / 8U) * info.auds_channels;
            }

            const bool is_mp3 = (info.auds_format_tag == AVI_WAVE_FORMAT_MPEGLAYER3);
            if (is_mp3) {
                /* MP3 是压缩码流：绝不能 trim/align，否则解码器可能丢同步导致无声。 */
                bytes_per_frame2 = 0;
            }

            size_t push_size = (size_t)size;
            if (!is_mp3) {
                if (bytes_per_frame2) {
                    push_size = (push_size / (size_t)bytes_per_frame2) * (size_t)bytes_per_frame2;
                } else {
                    /* 至少保证 s16 采样对齐 */
                    push_size = (push_size / sizeof(int16_t)) * sizeof(int16_t);
                }
            }

            /* 直接把音频 payload 读到 pool/heap 内存并 push（demux->render 零拷贝）。 */
            av_render_free_fn_t free_fn = heap_free_cb;
            void *free_user = NULL;

#if defined(CONFIG_AVI_PLAYER_AUDIO_POOL)
            uint8_t *pcm = audio_alloc(size, &free_fn, &free_user);
#else
            uint8_t *pcm = (uint8_t *)lisa_mem_alloc(size);
#endif
            if (!pcm) {
                ret = -ENOMEM;
                break;
            }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            uint64_t t_io0 = lisa_os_get_tick_ms();
#endif
            ret = io_read_exact(io, pcm, size);
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            uint64_t t_io1 = lisa_os_get_tick_ms();
            uint32_t ioms = (t_io1 >= t_io0) ? (uint32_t)(t_io1 - t_io0) : 0;
            prof_io_ms_sum += ioms;
            if (ioms > prof_io_ms_max) {
                prof_io_ms_max = ioms;
            }
#endif
            if (ret != 0) {
                if (free_fn) {
                    free_fn(pcm, free_user);
                } else {
                    lisa_mem_free(pcm);
                }
                break;
            }
            if (padded > size) {
                (void)avi_io_seek(io, 1, AVI_IO_SEEK_CUR);
            }

            /* demux 侧带宽统计（真实 1s 窗口；避免首次打印 bps=0） */
            astat_bytes_window += (uint64_t)size;
            astat_chunks_window++;
            uint64_t now_ms = lisa_os_get_tick_ms();
            if (astat_last_window_ms == 0) {
                astat_last_window_ms = now_ms;
            }
            if (astat_last_ms == 0) {
                astat_last_ms = now_ms;
            }
            if ((now_ms - astat_last_ms) >= 1000) {
                uint64_t delta_ms = now_ms - astat_last_window_ms;
                uint32_t bps = 0;
                if (delta_ms > 0) {
                    bps = (uint32_t)((astat_bytes_window * 1000ULL) / delta_ms);
                }

                if (expected_audio_bps == 0 && delta_ms > 0 && astat_chunks_window >= 8 && bps > 0 && !drop_video_for_audio) {
                    if (adaptive_audio_bps_ref == 0) {
                        adaptive_audio_bps_ref = bps;
                    } else if (bps >= adaptive_audio_bps_ref) {
                        uint32_t delta = bps - adaptive_audio_bps_ref;
                        adaptive_audio_bps_ref += (delta / 8U) + 1U;
                    } else {
                        uint32_t delta = adaptive_audio_bps_ref - bps;
                        uint32_t decay = (delta / 4U) + 1U;
                        adaptive_audio_bps_ref = (adaptive_audio_bps_ref > decay) ? (adaptive_audio_bps_ref - decay) : bps;
                    }
                    if (adaptive_audio_bps_ref < 1000U) {
                        adaptive_audio_bps_ref = 1000U;
                    }
                    adaptive_audio_bps_windows++;
                }

                if (expected_audio_bps) {
                    /*
                     * 仅当音频带宽“严重低于”期望值且持续一段时间，才允许丢视频；
                     * 否则视频会抖动过于明显。
                     *
                     * 滞回：
                     * - 连续 2 个低窗口后启用
                     * - 连续 2 个好窗口后关闭
                     */
                    bool low = (delta_ms > 0) && (astat_chunks_window >= 8) && (bps < (expected_audio_bps * 6U / 10U));
                    bool good = (delta_ms > 0) && (astat_chunks_window >= 8) && (bps > (expected_audio_bps * 9U / 10U));

                    if (low) {
                        drop_low_streak++;
                        drop_good_streak = 0;
                    } else if (good) {
                        drop_good_streak++;
                        drop_low_streak = 0;
                    } else {
                        drop_low_streak = 0;
                        drop_good_streak = 0;
                    }

                    if (!drop_video_for_audio && drop_low_streak >= 2) {
                        drop_video_for_audio = 1;
                    } else if (drop_video_for_audio && drop_good_streak >= 2) {
                        drop_video_for_audio = 0;
                    }

#if defined(CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS)
                    {
                        bool fps_low = (delta_ms > 0) && (astat_chunks_window >= 8) && (bps < (expected_audio_bps * 88U / 100U));
                        bool fps_good = (delta_ms > 0) && (astat_chunks_window >= 8) && (bps > (expected_audio_bps * 98U / 100U));
                        uint64_t now_adapt_ms = lisa_os_get_tick_ms();
                        bool cooldown_ok = (adaptive_fps_last_change_ms == 0) ||
                                           ((now_adapt_ms - adaptive_fps_last_change_ms) >= 2000U);

                        if (fps_low) {
                            adaptive_demux_low_streak++;
                            adaptive_demux_good_streak = 0;
                        } else if (fps_good) {
                            adaptive_demux_good_streak++;
                            adaptive_demux_low_streak = 0;
                        } else {
                            adaptive_demux_low_streak = 0;
                            adaptive_demux_good_streak = 0;
                        }

                        if (cooldown_ok && adaptive_demux_low_streak >= 3 &&
                            adaptive_target_fps > (uint32_t)CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS_MIN &&
                            adaptive_conservative_down_count < adaptive_conservative_down_max) {
                            uint32_t old = adaptive_target_fps;
                            uint32_t step = (uint32_t)CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS_STEP;
                            uint32_t min_fps = (uint32_t)CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS_MIN;
                            adaptive_target_fps = (adaptive_target_fps > (min_fps + step)) ? (adaptive_target_fps - step) : min_fps;
                            adaptive_demux_low_streak = 0;
                            adaptive_demux_good_streak = 0;
                            adaptive_fps_last_change_ms = now_adapt_ms;
                            adaptive_keep_acc = 0;
                            adaptive_conservative_down_count++;
                            LISA_LOGW(LOG_TAG,
                                      "adaptive fps down: %u -> %u (demux bps=%u exp=%u mode=oneway n=%u)",
                                      (unsigned)old,
                                      (unsigned)adaptive_target_fps,
                                      (unsigned)bps,
                                      (unsigned)expected_audio_bps,
                                      (unsigned)adaptive_conservative_down_count);
                        }
                    }
#endif

#if defined(CONFIG_AVI_PLAYER_STATS_LOG)
                    LISA_LOGI(LOG_TAG,
                              "audio demux stat: bps=%u exp=%u chunks=%u drop_video=%u",
                              (unsigned)bps,
                              (unsigned)expected_audio_bps,
                              (unsigned)astat_chunks_window,
                              (unsigned)drop_video_for_audio);
#endif
                } else {
                    bool low = false;
                    bool good = false;

                    if (adaptive_audio_bps_windows >= 3 && adaptive_audio_bps_ref > 0) {
                        low = (delta_ms > 0) && (astat_chunks_window >= 8) && (bps < (adaptive_audio_bps_ref * 65U / 100U));
                        good = (delta_ms > 0) && (astat_chunks_window >= 8) && (bps > (adaptive_audio_bps_ref * 90U / 100U));

                        if (low) {
                            drop_low_streak++;
                            drop_good_streak = 0;
                        } else if (good) {
                            drop_good_streak++;
                            drop_low_streak = 0;
                        } else {
                            drop_low_streak = 0;
                            drop_good_streak = 0;
                        }

                        if (!drop_video_for_audio && drop_low_streak >= 2) {
                            drop_video_for_audio = 1;
                        } else if (drop_video_for_audio && drop_good_streak >= 2) {
                            drop_video_for_audio = 0;
                        }

#if defined(CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS)
                        {
                            bool fps_low = (delta_ms > 0) && (astat_chunks_window >= 8) && (bps < (adaptive_audio_bps_ref * 86U / 100U));
                            bool fps_good = (delta_ms > 0) && (astat_chunks_window >= 8) && (bps > (adaptive_audio_bps_ref * 95U / 100U));
                            uint64_t now_adapt_ms = lisa_os_get_tick_ms();
                            bool cooldown_ok = (adaptive_fps_last_change_ms == 0) ||
                                               ((now_adapt_ms - adaptive_fps_last_change_ms) >= 2000U);

                            if (fps_low) {
                                adaptive_demux_low_streak++;
                                adaptive_demux_good_streak = 0;
                            } else if (fps_good) {
                                adaptive_demux_good_streak++;
                                adaptive_demux_low_streak = 0;
                            } else {
                                adaptive_demux_low_streak = 0;
                                adaptive_demux_good_streak = 0;
                            }

                            if (cooldown_ok && adaptive_demux_low_streak >= 3 &&
                                adaptive_target_fps > (uint32_t)CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS_MIN &&
                                adaptive_audio_bps_windows >= 6 &&
                                adaptive_conservative_down_count < adaptive_conservative_down_max) {
                                uint32_t old = adaptive_target_fps;
                                uint32_t step = (uint32_t)CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS_STEP;
                                uint32_t min_fps = (uint32_t)CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS_MIN;
                                adaptive_target_fps = (adaptive_target_fps > (min_fps + step)) ? (adaptive_target_fps - step) : min_fps;
                                adaptive_demux_low_streak = 0;
                                adaptive_demux_good_streak = 0;
                                adaptive_fps_last_change_ms = now_adapt_ms;
                                adaptive_keep_acc = 0;
                                adaptive_conservative_down_count++;
                                LISA_LOGW(LOG_TAG,
                                          "adaptive fps down: %u -> %u (demux bps=%u ref=%u mode=oneway n=%u)",
                                          (unsigned)old,
                                          (unsigned)adaptive_target_fps,
                                          (unsigned)bps,
                                          (unsigned)adaptive_audio_bps_ref,
                                          (unsigned)adaptive_conservative_down_count);
                            }
                        }
#endif
                    }

#if defined(CONFIG_AVI_PLAYER_STATS_LOG)
                    LISA_LOGI(LOG_TAG,
                              "audio demux stat: bps=%u ref=%u w=%u chunks=%u drop_video=%u",
                              (unsigned)bps,
                              (unsigned)adaptive_audio_bps_ref,
                              (unsigned)adaptive_audio_bps_windows,
                              (unsigned)astat_chunks_window,
                              (unsigned)drop_video_for_audio);
#endif
                }

                astat_last_ms = now_ms;
                astat_last_window_ms = now_ms;
                astat_bytes_window = 0;
                astat_chunks_window = 0;
            }

            /* 推送音频 chunk */
            if (push_size > 0) {
                av_render_pkt_t apkt = {
                    .type = is_mp3 ? AV_RENDER_PKT_AUDIO_MP3 : AV_RENDER_PKT_AUDIO_PCM_S16LE,
                    .pts_ms = pkt_pts,
                    .buf = {
                        .data = pcm,
                        .size = (uint32_t)push_size,
                        .free_fn = free_fn,
                        .free_user = free_user,
                    },
                };

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
                uint64_t t_p0 = lisa_os_get_tick_ms();
#endif
                int pret = av_render_push(render, &apkt);
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
                uint64_t t_p1 = lisa_os_get_tick_ms();
                uint32_t pms = (t_p1 >= t_p0) ? (uint32_t)(t_p1 - t_p0) : 0;
                prof_push_ms_sum += pms;
                if (pms > prof_push_ms_max) {
                    prof_push_ms_max = pms;
                }
                prof_chunks++;
                /* 诊断：音频 push 单独再记一份 */
                prof_apush_ms_sum += pms;
                if (pms > prof_apush_ms_max) {
                    prof_apush_ms_max = pms;
                }
                prof_apush_cnt++;
#endif
                if (pret != 0) {
                    /* 出错时由 av_render 释放 pcm */
                } else {
#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
                    if (start_position_ms != 0U && !profile_first_audio) {
                        profile_first_audio = true;
                        LISA_LOGI(LOG_TAG,
                                  "AVI_SEEK_PROFILE stage=first_audio_push pts=%ums total=%llums",
                                  (unsigned)pkt_pts,
                                  (unsigned long long)(lisa_os_get_tick_ms() - profile_start_ms));
                    }
#endif
                }
            } else {
                if (free_fn) {
                    free_fn(pcm, free_user);
                } else {
                    lisa_mem_free(pcm);
                }
            }

            cret = ctrl_wait_if_paused_or_stopped(ctrl);
            if (cret != 0) {
                ret = cret;
                break;
            }

#if defined(CONFIG_AVI_PLAYER_PROFILE_LOG)
            {
                uint64_t nowp = lisa_os_get_tick_ms();
                if (prof_last_ms == 0) {
                    prof_last_ms = nowp;
                }
                if ((nowp - prof_last_ms) >= 1000) {
                    uint32_t avg_io = (prof_chunks > 0) ? (uint32_t)(prof_io_ms_sum / prof_chunks) : 0;
                    uint32_t avg_p = (prof_chunks > 0) ? (uint32_t)(prof_push_ms_sum / prof_chunks) : 0;
                    uint32_t avg_ap = (prof_apush_cnt > 0)
                                          ? (uint32_t)(prof_apush_ms_sum / prof_apush_cnt)
                                          : 0;
                    LISA_LOGI(LOG_TAG,
                              "prof: hdr=%llums io(avg/max)=%u/%ums push(avg/max)=%u/%ums chunks=%u apush(avg/max)=%u/%ums acnt=%u",
                              (unsigned long long)prof_hdr_ms,
                              (unsigned)avg_io,
                              (unsigned)prof_io_ms_max,
                              (unsigned)avg_p,
                              (unsigned)prof_push_ms_max,
                              (unsigned)prof_chunks,
                              (unsigned)avg_ap,
                              (unsigned)prof_apush_ms_max,
                              (unsigned)prof_apush_cnt);
                    prof_last_ms = nowp;
                    prof_hdr_ms = 0;
                    prof_io_ms_sum = 0;
                    prof_io_ms_max = 0;
                    prof_push_ms_sum = 0;
                    prof_push_ms_max = 0;
                    prof_chunks = 0;
                    prof_apush_ms_sum = 0;
                    prof_apush_ms_max = 0;
                    prof_apush_cnt = 0;
                }
            }
#endif

            /* Update demux-side audio pts by estimated chunk duration (monotonic).
             * - PCM: exact by samples
             * - MP3 (CBR/VBR): estimate by avg_bytes_per_sec; decoder will generate accurate PCM pacing by decoded samples.
             */
            if (info.auds_format_tag == AVI_WAVE_FORMAT_PCM) {
                if (info.auds_sample_rate && bytes_per_frame2) {
                    uint32_t frames = (uint32_t)(push_size / (size_t)bytes_per_frame2);
                    uint32_t dur_ms = (uint32_t)((uint64_t)frames * 1000ULL / info.auds_sample_rate);
                    audio_pts += dur_ms;
                }
            } else if (info.auds_format_tag == AVI_WAVE_FORMAT_MPEGLAYER3) {
                if (info.auds_avg_bytes_per_sec) {
                    uint32_t dur_ms = (uint32_t)((uint64_t)push_size * 1000ULL / (uint64_t)info.auds_avg_bytes_per_sec);
                    audio_pts += dur_ms;
                }
            }
        } else {
            /* 未知/忽略的 chunk */
            (void)avi_io_seek(io, (int64_t)padded, AVI_IO_SEEK_CUR);
        }
    }

    /* 播放结束时打印一次总平均帧率（不依赖 CONFIG_AVI_PLAYER_STATS_LOG）。 */
    if (vfps_start_ms != 0 && vfps_total_enq != 0) {
        uint64_t now_ms = lisa_os_get_tick_ms();
        uint64_t elapsed_ms = (now_ms >= vfps_start_ms) ? (now_ms - vfps_start_ms) : 0;
        if (elapsed_ms == 0) {
            elapsed_ms = 1;
        }
        uint64_t avg_fps_x100 = ((uint64_t)vfps_total_enq * 100000ULL) / elapsed_ms;
        LISA_LOGI(LOG_TAG,
                  "video fps(avg total): %u.%02u (target=%u enq=%u elapsed=%llums)",
                  (unsigned)(avg_fps_x100 / 100ULL),
                  (unsigned)(avg_fps_x100 % 100ULL),
    #if defined(CONFIG_AVI_PLAYER_ADAPTIVE_DECODE_SLOW_FPS)
              (unsigned)adaptive_target_fps,
    #else
                  (unsigned)effective_fps,
    #endif
                  (unsigned)vfps_total_enq,
                  (unsigned long long)elapsed_ms);
    }

    return ret;
}

static int avi_player_play_io_from_ex(avi_io_t *io, av_render_t *render,
                                      uint32_t max_frames,
                                      uint32_t start_position_ms,
                                      avi_player_ctrl_t *ctrl,
                                      const char *cache_key)
{
    avi_seek_cache_t local_cache;
    avi_seek_cache_t *cache = ctrl ? &ctrl->seek_cache : &local_cache;
    if (!ctrl) {
        memset(&local_cache, 0, sizeof(local_cache));
    }

    if (ctrl != NULL) {
        lisa_mutex_lock(ctrl->lock, LISA_WAIT_FOREVER);
        /* A pending stop belongs to the caller that owns the current session.
         * New sessions clear it explicitly via avi_player_prepare_play(). */
        if (ctrl->stop) {
            lisa_mutex_unlock(ctrl->lock);
            return -ECANCELED;
        }
        ctrl->paused = false;
        ctrl->session_active = true;
        ctrl->render = render;
        io->cancel_flag = &ctrl->stop;
        lisa_mutex_unlock(ctrl->lock);
    }

    int ret = 0;
    for (uint32_t attempt = 0U; attempt < 2U; attempt++) {
        ret = avi_player_play_io_from_ex_impl(io, render, max_frames,
                                              start_position_ms, ctrl,
                                              cache, cache_key);
        if (ret != -ESTALE || attempt != 0U) {
            break;
        }

        LISA_LOGW(LOG_TAG,
                  "AVI seek cache invalidated; rebuilding metadata/index");
        avi_seek_cache_release(cache);
        /* The old HTTP validator belongs to the invalidated cache.  Clear it
         * before retrying so a response without ETag/Last-Modified can seed
         * a new identity instead of being rejected as stale again. */
        (void)avi_io_set_expected_identity(io, NULL);
        (void)av_render_reset(render);
        ret = avi_io_seek(io, 0, AVI_IO_SEEK_SET);
        if (ret != 0) {
            break;
        }
    }

    io->cancel_flag = NULL;
    if (ctrl != NULL) {
        lisa_mutex_lock(ctrl->lock, LISA_WAIT_FOREVER);
        if (ctrl->render == render) {
            ctrl->render = NULL;
        }
        ctrl->session_active = false;
        ctrl->session_generation++;
        lisa_mutex_unlock(ctrl->lock);
    }
    if (!ctrl) {
        avi_seek_cache_release(cache);
    }
    return ret;
}

int avi_player_play_io_ex(avi_io_t *io, av_render_t *render,
                          uint32_t max_frames, avi_player_ctrl_t *ctrl)
{
    return avi_player_play_io_from_ex(io, render, max_frames, 0U, ctrl,
                                      NULL);
}

int avi_player_play_io(avi_io_t *io, av_render_t *render, uint32_t max_frames)
{
    return avi_player_play_io_ex(io, render, max_frames, NULL);
}

int avi_player_play_file_ex(const char *path, av_render_t *render, uint32_t max_frames, avi_player_ctrl_t *ctrl)
{
    if (!path || !render) {
        return -EINVAL;
    }

    avi_io_t io;
    int ret = avi_io_open_lsfs(&io, path);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "Open AVI failed: %s (ret=%d)", path, ret);
        return ret;
    }

    ret = avi_player_play_io_from_ex(&io, render, max_frames, 0U, ctrl,
                                     path);
    (void)avi_io_close(&io);

    if (ret == 0) {
        LISA_LOGI(LOG_TAG, "AVI playback finished: %s", path);
    }
    return ret;
}

int avi_player_play_file(const char *path, av_render_t *render, uint32_t max_frames)
{
    return avi_player_play_file_ex(path, render, max_frames, NULL);
}

#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)
int avi_player_play_url_ex(const char *url, av_render_t *render, uint32_t max_frames, avi_player_ctrl_t *ctrl)
{
    if (!url || !render) {
        return -EINVAL;
    }

    avi_io_t io;
    int ret = avi_io_open_http_range(&io, url);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "Open AVI URL failed: %s (ret=%d)", url, ret);
        return ret;
    }

    ret = avi_player_play_io_from_ex(&io, render, max_frames, 0U, ctrl,
                                     url);
    (void)avi_io_close(&io);
    return ret;
}

int avi_player_play_url_from_ex(const char *url, av_render_t *render,
                                uint32_t start_position_ms,
                                avi_player_ctrl_t *ctrl)
{
    if (!url || !render) {
        return -EINVAL;
    }

    avi_io_t io;
    int ret = avi_io_open_http_range(&io, url);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "Open AVI URL failed: %s (ret=%d)", url, ret);
        return ret;
    }

    ret = avi_player_play_io_from_ex(&io, render, 0U,
                                     start_position_ms, ctrl, url);
    (void)avi_io_close(&io);
    return ret;
}

int avi_player_play_url(const char *url, av_render_t *render, uint32_t max_frames)
{
    return avi_player_play_url_ex(url, render, max_frames, NULL);
}
#endif
