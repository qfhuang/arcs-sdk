/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "av_render_internal.h"

#include <errno.h>
#include <string.h>

#include <lisa_log.h>
#include <lisa_mem.h>
#include <lisa_queue.h>
#include <lisa_thread.h>
#include <lisa_time.h>

#ifndef LOG_TAG
#define LOG_TAG "av_adec"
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

typedef struct {
    uint8_t *data;
    uint32_t size;
    uint32_t pts_ms;

    av_render_free_fn_t free_fn;
    void *free_user;
} mp3_pkt_t;

#if defined(CONFIG_AVI_PLAYER_AUDIO_MP3)
#include <mp3dec.h>

#define MP3_PCM_POOL_SLOT_BYTES 4608U

#if (MAX_NSAMP * MAX_NGRAN * MAX_NCHAN * 2) > MP3_PCM_POOL_SLOT_BYTES
#error "MP3 PCM pool slot is smaller than the decoder maximum output"
#endif

typedef struct {
    HMP3Decoder dec;

    /* 跨 AVI chunk 累积 bitstream（适配流式输入，chunk 不一定按帧对齐）。 */
    uint8_t *bs;
    size_t bs_cap;
    size_t bs_len;

    bool pts_inited;
    uint32_t base_pts_ms;
    uint64_t decoded_frames_total; /* 以“每声道采样帧”为单位累计 */
} mp3_state_t;

#define MP3_FRAME_HEADER_SIZE 4U

static void mp3_consume_bytes(mp3_state_t *st, size_t count)
{
    if (!st || count == 0U) {
        return;
    }
    if (count >= st->bs_len) {
        st->bs_len = 0U;
        return;
    }
    memmove(st->bs, &st->bs[count], st->bs_len - count);
    st->bs_len -= count;
}

static int mp3_get_frame_length(const uint8_t *data, size_t length,
                                size_t *frame_length)
{
    static const uint16_t mpeg1_l3_bitrates[] = {
        0U, 32U, 40U, 48U, 56U, 64U, 80U, 96U,
        112U, 128U, 160U, 192U, 224U, 256U, 320U,
    };
    static const uint16_t mpeg2_l3_bitrates[] = {
        0U, 8U, 16U, 24U, 32U, 40U, 48U, 56U,
        64U, 80U, 96U, 112U, 128U, 144U, 160U,
    };
    static const uint32_t mpeg1_sample_rates[] = {44100U, 48000U, 32000U};
    uint32_t header;
    uint32_t version;
    uint32_t layer;
    uint32_t bitrate_index;
    uint32_t sample_rate_index;
    uint32_t bitrate_kbps;
    uint32_t sample_rate;
    uint32_t coefficient;
    uint32_t padding;

    if (!data || !frame_length) {
        return -EINVAL;
    }
    if (length < MP3_FRAME_HEADER_SIZE) {
        return -EAGAIN;
    }

    header = ((uint32_t)data[0] << 24U) | ((uint32_t)data[1] << 16U) |
             ((uint32_t)data[2] << 8U) | (uint32_t)data[3];
    version = (header >> 19U) & 0x03U;
    layer = (header >> 17U) & 0x03U;
    bitrate_index = (header >> 12U) & 0x0FU;
    sample_rate_index = (header >> 10U) & 0x03U;
    padding = (header >> 9U) & 0x01U;

    /* Free-format Layer III (bitrate index 0) has no derivable frame length
     * and is intentionally unsupported by this streaming decoder. */
    if ((header & 0xFFE00000U) != 0xFFE00000U || version == 1U ||
        layer != 1U || bitrate_index == 0U || bitrate_index == 15U ||
        sample_rate_index == 3U) {
        return -EINVAL;
    }

    if (version == 3U) {
        bitrate_kbps = mpeg1_l3_bitrates[bitrate_index];
        sample_rate = mpeg1_sample_rates[sample_rate_index];
        coefficient = 144000U;
    } else {
        bitrate_kbps = mpeg2_l3_bitrates[bitrate_index];
        sample_rate = mpeg1_sample_rates[sample_rate_index] /
                      (version == 2U ? 2U : 4U);
        coefficient = 72000U;
    }
    if (bitrate_kbps == 0U || sample_rate == 0U) {
        return -EINVAL;
    }

    *frame_length = ((size_t)coefficient * bitrate_kbps) / sample_rate +
                    padding;
    return *frame_length >= MP3_FRAME_HEADER_SIZE ? 0 : -EINVAL;
}

static void mp3_state_reset_pts(mp3_state_t *st)
{
    if (!st) {
        return;
    }
    st->pts_inited = false;
    st->base_pts_ms = 0;
    st->decoded_frames_total = 0;
}

static void mp3_state_free(mp3_state_t *st)
{
    if (!st) {
        return;
    }
    if (st->dec) {
        MP3FreeDecoder(st->dec);
        st->dec = NULL;
    }
    if (st->bs) {
        lisa_mem_free(st->bs);
        st->bs = NULL;
    }
    st->bs_cap = 0;
    st->bs_len = 0;
}

static int mp3_state_init(mp3_state_t *st)
{
    if (!st) {
        return -EINVAL;
    }
    memset(st, 0, sizeof(*st));

    st->dec = MP3InitDecoder();
    if (!st->dec) {
        return -ENOMEM;
    }

    /* 16KB 通常足够容纳若干 MP3 帧 + main data。 */
    st->bs_cap = 16 * 1024;
    st->bs = (uint8_t *)lisa_mem_alloc(st->bs_cap);
    if (!st->bs) {
        mp3_state_free(st);
        return -ENOMEM;
    }
    st->bs_len = 0;

    mp3_state_reset_pts(st);
    return 0;
}

static bool mp3_pcm_pool_ptr_valid(const av_render_t *r, const void *data)
{
    uintptr_t start;
    uintptr_t end;
    uintptr_t ptr;

    if (!r || !data || !r->audio_pcm_pool_mem ||
        r->audio_pcm_pool_slot_size == 0U || r->audio_pcm_pool_slots == 0U) {
        return false;
    }

    start = (uintptr_t)r->audio_pcm_pool_mem;
    end = start + (uintptr_t)r->audio_pcm_pool_slot_size *
                  r->audio_pcm_pool_slots;
    ptr = (uintptr_t)data;
    return ptr >= start && ptr < end &&
           ((ptr - start) % r->audio_pcm_pool_slot_size) == 0U;
}

static void mp3_pcm_pool_release(void *data, void *user)
{
    av_render_t *r = (av_render_t *)user;
    static uint64_t last_return_err_log_ms;

    if (!mp3_pcm_pool_ptr_valid(r, data) || !r->audio_pcm_pool_q) {
        if (should_log_every(&last_return_err_log_ms, 1000U)) {
            LISA_LOGE(LOG_TAG, "invalid pcm pool return: data=%p", data);
        }
        return;
    }

    void *slot = data;
    uint32_t previous = __atomic_fetch_sub(&r->audio_pcm_pool_outstanding, 1U,
                                           __ATOMIC_RELAXED);
    if (previous == 0U) {
        __atomic_store_n(&r->audio_pcm_pool_outstanding, 0U, __ATOMIC_RELAXED);
        if (should_log_every(&last_return_err_log_ms, 1000U)) {
            LISA_LOGE(LOG_TAG, "duplicate pcm pool return: data=%p", data);
        }
        return;
    }
    if (lisa_queue_push(r->audio_pcm_pool_q, &slot, sizeof(slot), 0) !=
        LISA_OK) {
        (void)__atomic_add_fetch(&r->audio_pcm_pool_outstanding, 1U,
                                 __ATOMIC_RELAXED);
        if (should_log_every(&last_return_err_log_ms, 1000U)) {
            LISA_LOGE(LOG_TAG, "pcm pool return failed: data=%p", data);
        }
        return;
    }
}

static int mp3_pcm_pool_init(av_render_t *r)
{
    uint32_t slots = 16U;
    uint32_t pool_bytes;

    if (!r) {
        return -EINVAL;
    }
    if (r->audio_pcm_pool_q && r->audio_pcm_pool_mem) {
        return 0;
    }
    if (r->audio_pcm_pool_q || r->audio_pcm_pool_mem) {
        return -EIO;
    }

#if defined(CONFIG_AVI_PLAYER_MP3_PCM_POOL_SLOTS)
    slots = (uint32_t)CONFIG_AVI_PLAYER_MP3_PCM_POOL_SLOTS;
#endif
    if (slots == 0U || slots > UINT16_MAX ||
        slots > (UINT32_MAX / MP3_PCM_POOL_SLOT_BYTES)) {
        return -EINVAL;
    }
    pool_bytes = slots * MP3_PCM_POOL_SLOT_BYTES;

    r->audio_pcm_pool_mem = (uint8_t *)lisa_mem_align_try_alloc(4U, pool_bytes);
    if (!r->audio_pcm_pool_mem) {
        return -ENOMEM;
    }
    r->audio_pcm_pool_q = lisa_queue_create(slots, (uint8_t *)"av_apcm",
                                             sizeof(void *));
    if (!r->audio_pcm_pool_q) {
        lisa_mem_free(r->audio_pcm_pool_mem);
        r->audio_pcm_pool_mem = NULL;
        return -ENOMEM;
    }

    r->audio_pcm_pool_slot_size = MP3_PCM_POOL_SLOT_BYTES;
    r->audio_pcm_pool_slots = (uint16_t)slots;
    r->audio_pcm_pool_outstanding = 0U;
    for (uint32_t i = 0U; i < slots; i++) {
        void *slot = r->audio_pcm_pool_mem + i * MP3_PCM_POOL_SLOT_BYTES;
        if (lisa_queue_push(r->audio_pcm_pool_q, &slot, sizeof(slot), 0) !=
            LISA_OK) {
            av_render_mp3_pcm_pool_close(r);
            return -EIO;
        }
    }

    LISA_LOGI(LOG_TAG, "pcm pool ready: slots=%u slot_bytes=%u total=%u",
              (unsigned)slots, (unsigned)MP3_PCM_POOL_SLOT_BYTES,
              (unsigned)pool_bytes);
    return 0;
}

static int16_t *mp3_pcm_pool_take(av_render_t *r, uint64_t *last_log_ms)
{
    if (!r || !last_log_ms) {
        return NULL;
    }

    while (!r->should_stop) {
        void *slot = NULL;
        if (r->audio_pcm_pool_q &&
            lisa_queue_pop(r->audio_pcm_pool_q, &slot, sizeof(slot), 50) ==
                LISA_OK) {
            (void)__atomic_add_fetch(&r->audio_pcm_pool_outstanding, 1U,
                                     __ATOMIC_RELAXED);
            return (int16_t *)slot;
        }
        if (should_log_every(last_log_ms, 1000U)) {
            LISA_LOGW(LOG_TAG, "pcm pool exhausted: outstanding=%u slots=%u",
                      (unsigned)__atomic_load_n(
                          &r->audio_pcm_pool_outstanding, __ATOMIC_RELAXED),
                      (unsigned)r->audio_pcm_pool_slots);
        }
    }
    return NULL;
}

static uint32_t calc_pcm_pts_ms(const av_render_t *r, const mp3_state_t *st)
{
    if (!r || !st || !st->pts_inited) {
        return 0;
    }
    const uint32_t sr = r->audio_info.sample_rate;
    const uint16_t ch = r->audio_info.channels;
    if (sr == 0 || ch == 0) {
        return st->base_pts_ms;
    }

    uint64_t ms = (st->decoded_frames_total * 1000ULL) / (uint64_t)sr;
    return st->base_pts_ms + (uint32_t)ms;
}

/* Consumes the PCM pool slot on every return path. */
static int push_pcm_to_audio_q(av_render_t *r, int16_t *pcm,
                               uint32_t samples, uint32_t pts_ms)
{
    if (!r || !r->audio_q || !pcm || samples == 0) {
        mp3_pcm_pool_release(pcm, r);
        return -EINVAL;
    }

    size_t bytes = (size_t)samples * sizeof(int16_t);
    av_render_audio_frame_t frame = {
        .data = (uint8_t *)pcm,
        .size = (uint32_t)bytes,
        .pts_ms = pts_ms,
        .free_fn = mp3_pcm_pool_release,
        .free_user = r,
    };

    /* 行为与 PCM push 类似：允许短暂等待，降低音频 underrun 概率。 */
    lisa_err_t err = lisa_queue_push(r->audio_q, &frame, sizeof(frame), 200);
    if (err != LISA_OK) {
        mp3_pcm_pool_release(pcm, r);
        return -EAGAIN;
    }
    return 0;
}

static void adec_thread_entry(void *arg)
{
    av_render_t *r = (av_render_t *)arg;

    mp3_state_t st;
    int init_ret = mp3_state_init(&st);
    if (init_ret != 0) {
        LISA_LOGE(LOG_TAG, "mp3 state init failed: %d", init_ret);
        if (r->state_lock) {
            lisa_mutex_lock(r->state_lock, LISA_WAIT_FOREVER);
            r->audio_codec_thread_exited = true;
            r->audio_codec_thread = NULL;
            lisa_mutex_unlock(r->state_lock);
        } else {
            r->audio_codec_thread_exited = true;
            r->audio_codec_thread = NULL;
        }
        return;
    }

    uint64_t last_err_log_ms = 0;
    uint64_t last_pool_log_ms = 0;

    while (!r->should_stop) {
        mp3_pkt_t pkt = {0};
        if (!r->audio_codec_q) {
            lisa_thread_mdelay(10);
            continue;
        }

        lisa_err_t err = lisa_queue_pop(r->audio_codec_q, &pkt, sizeof(pkt), 50);
        if (err != LISA_OK) {
            continue;
        }

        if (!pkt.data || pkt.size == 0) {
            if (pkt.free_fn) {
                pkt.free_fn(pkt.data, pkt.free_user);
            }
            continue;
        }

        /*
         * PTS 锚定：用第一包的 pts_ms 作为起点；后续根据“已解码输出的采样数”推进（对 VBR 更可靠）。
         */
        if (!st.pts_inited) {
            st.pts_inited = true;
            st.base_pts_ms = pkt.pts_ms;
            st.decoded_frames_total = 0;
        }

        /* 追加 bitstream 字节 */
        if ((st.bs_len + pkt.size) > st.bs_cap) {
            /* 尝试腾挪空间：仅保留末尾 4KB（作为“兜底”缓存），丢弃更早的数据。 */
            if (st.bs_len > 4096) {
                memmove(st.bs, &st.bs[st.bs_len - 4096], 4096);
                st.bs_len = 4096;
            }
            if ((st.bs_len + pkt.size) > st.bs_cap) {
                LISA_LOGW(LOG_TAG, "mp3 bitstream overflow, drop packet (len=%u add=%u)",
                          (unsigned)st.bs_len, (unsigned)pkt.size);
                if (pkt.free_fn) {
                    pkt.free_fn(pkt.data, pkt.free_user);
                } else {
                    lisa_mem_free(pkt.data);
                }
                continue;
            }
        }
        memcpy(&st.bs[st.bs_len], pkt.data, pkt.size);
        st.bs_len += pkt.size;

        /* 立即释放 encoded buffer（push 成功后由此处接管并释放） */
        if (pkt.free_fn) {
            pkt.free_fn(pkt.data, pkt.free_user);
        } else {
            lisa_mem_free(pkt.data);
        }
        pkt.data = NULL;

        /* 尽可能多地解码输出 */
        while (!r->should_stop && st.bs_len > 0) {
            int sync_offset = MP3FindSyncWord((unsigned char *)st.bs,
                                              (int)st.bs_len);
            if (sync_offset < 0) {
                /* Keep enough tail bytes for a header split across packets. */
                if (st.bs_len > MP3_FRAME_HEADER_SIZE - 1U) {
                    size_t keep = MP3_FRAME_HEADER_SIZE - 1U;

                    memmove(st.bs, &st.bs[st.bs_len - keep], keep);
                    st.bs_len = keep;
                }
                break;
            }
            if (sync_offset > 0) {
                mp3_consume_bytes(&st, (size_t)sync_offset);
            }

            size_t frame_length = 0U;
            int header_ret = mp3_get_frame_length(st.bs, st.bs_len,
                                                  &frame_length);
            if (header_ret == -EAGAIN ||
                (header_ret == 0 && st.bs_len < frame_length)) {
                break;
            }
            if (header_ret != 0) {
                mp3_consume_bytes(&st, 1U);
                continue;
            }

            unsigned char *inbuf = (unsigned char *)st.bs;
            int bytes_left = (int)frame_length;

            const size_t max_output_samples =
                (size_t)MAX_NSAMP * MAX_NGRAN * MAX_NCHAN;
            size_t output_samples = max_output_samples;
            MP3FrameInfo next_fi = {0};
            if (MP3GetNextFrameInfo(st.dec, &next_fi, inbuf) ==
                    ERR_MP3_NONE &&
                next_fi.outputSamps > 0 &&
                (size_t)next_fi.outputSamps <= max_output_samples) {
                output_samples = (size_t)next_fi.outputSamps;
            }

            if ((output_samples * sizeof(int16_t)) >
                r->audio_pcm_pool_slot_size) {
                if (should_log_every(&last_err_log_ms, 1000U)) {
                    LISA_LOGE(LOG_TAG, "mp3 pcm output too large: bytes=%u slot=%u",
                              (unsigned)(output_samples * sizeof(int16_t)),
                              (unsigned)r->audio_pcm_pool_slot_size);
                }
                mp3_consume_bytes(&st, frame_length);
                continue;
            }
            int16_t *pcm = mp3_pcm_pool_take(r, &last_pool_log_ms);
            if (pcm == NULL) {
                break;
            }
            int dec_ret = MP3Decode(st.dec, &inbuf, &bytes_left, pcm, 0);

            if (dec_ret == ERR_MP3_INDATA_UNDERFLOW) {
                mp3_pcm_pool_release(pcm, r);
                if (should_log_every(&last_err_log_ms, 1000)) {
                    LISA_LOGW(LOG_TAG,
                              "mp3 frame underflow len=%u left=%d",
                              (unsigned)frame_length, bytes_left);
                }
                /* A complete frame was supplied, so waiting for more bytes
                 * would retry the same invalid header forever. Resynchronize
                 * from the next byte instead. */
                mp3_consume_bytes(&st, 1U);
                continue;
            }
            if (dec_ret == ERR_MP3_MAINDATA_UNDERFLOW) {
                mp3_pcm_pool_release(pcm, r);
                /* A complete frame can still lack reservoir data at stream start. */
                mp3_consume_bytes(&st, frame_length);
                if (should_log_every(&last_err_log_ms, 1000)) {
                    LISA_LOGW(LOG_TAG,
                              "mp3 reservoir underflow, skipped frame len=%u",
                              (unsigned)frame_length);
                }
                continue;
            }

            if (dec_ret != ERR_MP3_NONE) {
                mp3_pcm_pool_release(pcm, r);
                if (should_log_every(&last_err_log_ms, 1000)) {
                    LISA_LOGW(LOG_TAG,
                              "mp3 decode err=%d frame_len=%u bs_len=%u",
                              dec_ret, (unsigned)frame_length,
                              (unsigned)st.bs_len);
                }
                mp3_consume_bytes(&st, frame_length);
                continue;
            }

            MP3FrameInfo fi;
            MP3GetLastFrameInfo(st.dec, &fi);

            if (fi.outputSamps <= 0 ||
                (uint32_t)fi.outputSamps >
                    (r->audio_pcm_pool_slot_size / sizeof(int16_t))) {
                mp3_pcm_pool_release(pcm, r);
                /* The decoder accepted this complete frame but produced no
                 * PCM.  Consume it so the next packet cannot retry forever. */
                mp3_consume_bytes(&st, frame_length);
                continue;
            }

            /* 若缺少流信息，尝试从解码出的帧信息中补全 */
            if (r->audio_info.sample_rate == 0 && fi.samprate > 0) {
                r->audio_info.sample_rate = (uint32_t)fi.samprate;
            }
            if (r->audio_info.channels == 0 && fi.nChans > 0) {
                r->audio_info.channels = (uint16_t)fi.nChans;
            }

            mp3_consume_bytes(&st, frame_length);

            /* 计算本次输出 PCM chunk 的 PTS */
            uint32_t pcm_pts = calc_pcm_pts_ms(r, &st);

            /* 更新累计已解码的采样帧数（按“每声道采样帧”计） */
            uint16_t ch = r->audio_info.channels;
            if (ch == 0) {
                ch = (fi.nChans > 0) ? (uint16_t)fi.nChans : 1;
            }
            uint32_t frames = (uint32_t)fi.outputSamps / (uint32_t)ch;
            st.decoded_frames_total += (uint64_t)frames;
            /* Queue success transfers pcm ownership to the audio renderer. */
            (void)push_pcm_to_audio_q(r, pcm, (uint32_t)fi.outputSamps, pcm_pts);

            /* Continue decoding if there are remaining bytes */
            if (st.bs_len == 0) {
                break;
            }
        }
    }

    mp3_state_free(&st);

    if (r) {
        if (r->state_lock) {
            lisa_mutex_lock(r->state_lock, LISA_WAIT_FOREVER);
            r->audio_codec_thread_exited = true;
            r->audio_codec_thread = NULL;
            lisa_mutex_unlock(r->state_lock);
        } else {
            r->audio_codec_thread_exited = true;
            r->audio_codec_thread = NULL;
        }
    }
}

static int mp3_open(av_render_t *r)
{
    if (!r) {
        return -EINVAL;
    }

    if (r->audio_codec_q || r->audio_codec_thread) {
        return 0;
    }

    int pool_ret = mp3_pcm_pool_init(r);
    if (pool_ret != 0) {
        return pool_ret;
    }

    uint32_t q_depth = 8;
#if defined(CONFIG_AVI_PLAYER_MP3_DECODE_QUEUE_DEPTH)
    q_depth = (uint32_t)CONFIG_AVI_PLAYER_MP3_DECODE_QUEUE_DEPTH;
#endif

    uint32_t stack_size = 6 * 1024;
#if defined(CONFIG_AVI_PLAYER_MP3_DECODE_THREAD_STACK_SIZE)
    stack_size = (uint32_t)CONFIG_AVI_PLAYER_MP3_DECODE_THREAD_STACK_SIZE;
#endif

    uint32_t priority = 4;
#if defined(CONFIG_AVI_PLAYER_MP3_DECODE_THREAD_PRIORITY)
    priority = (uint32_t)CONFIG_AVI_PLAYER_MP3_DECODE_THREAD_PRIORITY;
#endif

    r->audio_codec_thread_exited = false;
    r->audio_codec_q = lisa_queue_create(q_depth, (uint8_t *)"av_mp3", sizeof(mp3_pkt_t));
    if (!r->audio_codec_q) {
        av_render_mp3_pcm_pool_close(r);
        return -ENOMEM;
    }

    lisa_thread_attr_t attr = {
        .name = (uint8_t *)"av_mp3dec",
        .stack_size = stack_size,
        .priority = priority,
    };

    r->audio_codec_thread = lisa_thread_create(&attr, adec_thread_entry, r);
    if (!r->audio_codec_thread) {
        lisa_queue_delete(r->audio_codec_q);
        r->audio_codec_q = NULL;
        av_render_mp3_pcm_pool_close(r);
        return -ENOMEM;
    }

    return 0;
}

#endif /* CONFIG_AVI_PLAYER_AUDIO_MP3 */

void av_render_mp3_pcm_pool_close(av_render_t *render)
{
    if (!render) {
        return;
    }

    if (render->audio_pcm_pool_q) {
        uint32_t outstanding = __atomic_load_n(
            &render->audio_pcm_pool_outstanding, __ATOMIC_RELAXED);
        if (outstanding != 0U) {
            LISA_LOGW(LOG_TAG, "closing pcm pool with outstanding slots: %u",
                      (unsigned)outstanding);
        }
        while (lisa_queue_waiting(render->audio_pcm_pool_q) > 0U) {
            void *slot = NULL;
            if (lisa_queue_pop(render->audio_pcm_pool_q, &slot, sizeof(slot),
                               0) != LISA_OK) {
                break;
            }
        }
        lisa_queue_delete(render->audio_pcm_pool_q);
        render->audio_pcm_pool_q = NULL;
    }
    if (render->audio_pcm_pool_mem) {
        lisa_mem_free(render->audio_pcm_pool_mem);
        render->audio_pcm_pool_mem = NULL;
    }
    render->audio_pcm_pool_slot_size = 0U;
    render->audio_pcm_pool_slots = 0U;
    render->audio_pcm_pool_outstanding = 0U;
}

int av_render_mp3_push(av_render_t *render,
                       uint8_t *data,
                       size_t size,
                       uint32_t pts_ms,
                       av_render_free_fn_t free_fn,
                       void *free_user)
{
    if (!render || !data || size == 0) {
        return -EINVAL;
    }

#if !defined(CONFIG_AVI_PLAYER_AUDIO_MP3)
    (void)free_fn;
    (void)free_user;
    return -ENOTSUP;
#else
    /* av_render_push() retains ownership unless this function succeeds. */
    int oret = mp3_open(render);
    if (oret != 0) {
        return oret;
    }

    if (!render->audio_codec_q) {
        return -EIO;
    }

    mp3_pkt_t pkt = {
        .data = data,
        .size = (uint32_t)size,
        .pts_ms = pts_ms,
        .free_fn = free_fn,
        .free_user = free_user,
    };

    /* Prefer not to drop audio; allow some waiting. */
    lisa_err_t err = lisa_queue_push(render->audio_codec_q, &pkt, sizeof(pkt), 200);
    if (err != LISA_OK) {
        return -EAGAIN;
    }

    return 0;
#endif
}
void av_render_mp3_close(av_render_t *render)
{
    if (!render) {
        return;
    }

#if defined(CONFIG_AVI_PLAYER_AUDIO_MP3)
    if (render->audio_codec_q) {
        while (lisa_queue_waiting(render->audio_codec_q) > 0) {
            mp3_pkt_t pkt = {0};
            if (lisa_queue_pop(render->audio_codec_q, &pkt, sizeof(pkt), 0) != LISA_OK) {
                break;
            }
            if (pkt.data) {
                if (pkt.free_fn) {
                    pkt.free_fn(pkt.data, pkt.free_user);
                } else {
                    lisa_mem_free(pkt.data);
                }
                pkt.data = NULL;
            }
        }
        lisa_queue_delete(render->audio_codec_q);
        render->audio_codec_q = NULL;
    }
#else
    (void)render;
#endif
}
