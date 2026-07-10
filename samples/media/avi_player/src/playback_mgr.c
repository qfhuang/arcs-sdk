/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "playback_mgr.h"
#include "bt_audio_route.h"
#include "avi_player.h"
#include "av_render.h"
#include "av_render_internal.h"
#include "lisa_thread.h"
#include "lisa_mem.h"
#include "FreeRTOS.h"
#include "task.h"

#include <stdint.h>
#include <string.h>

#ifdef LOG_TAG
#undef LOG_TAG
#endif
#define LOG_TAG "playback_mgr"
#include <lisa_log.h>

#define PLAYBACK_TASK_STACK_SIZE  (8 * 1024)
#define PLAYBACK_TASK_PRIORITY    (configMAX_PRIORITIES - 3)

typedef struct {
    playback_type_t type;
    char path_or_url[256];
    lisa_device_t *display_dev;
    lisa_device_t *audio_dev;
    const av_render_video_renderer_ops_t *video_ops;
    void *video_user;
} playback_params_t;

typedef struct {
    volatile bool bt_enabled;
    volatile bool bt_pending;
    volatile bool speaker_fallback;
    volatile bool bt_recovering;
    bool bt_format_logged;
    uint32_t bt_failures;
    int16_t *bt_pcm;
    uint32_t bt_pcm_cap_samples;
    int16_t *bt_stage;
    uint32_t bt_stage_cap_samples;
    uint32_t bt_stage_len_samples;
    TickType_t bt_next_wake;
    bool bt_clock_started;
} playback_audio_route_t;

static volatile bool s_active;
static avi_player_ctrl_t *s_ctrl;
static TaskHandle_t s_task_handle;
static playback_done_cb_t s_done_cb;
static void *s_done_user;
static playback_params_t s_params;

static const char *playback_type_name(playback_type_t type)
{
    switch (type) {
    case PLAYBACK_TYPE_LOCAL_FILE:
        return "local";
    case PLAYBACK_TYPE_HTTP_URL:
        return "online";
    default:
        return "unknown";
    }
}


static void playback_audio_route_free_bt_buffers(playback_audio_route_t *route)
{
    if (!route) {
        return;
    }

    if (route->bt_pcm) {
        lisa_mem_free(route->bt_pcm);
        route->bt_pcm = NULL;
    }
    route->bt_pcm_cap_samples = 0;

    if (route->bt_stage) {
        lisa_mem_free(route->bt_stage);
        route->bt_stage = NULL;
    }
    route->bt_stage_cap_samples = 0;
    route->bt_stage_len_samples = 0;
    route->bt_clock_started = false;
    route->bt_next_wake = 0;
}

static int playback_bt_write_framed(playback_audio_route_t *route,
                                    const av_render_audio_renderer_ops_t *bt_ops,
                                    av_render_t *render,
                                    const int16_t *samples,
                                    uint32_t sample_count,
                                    uint32_t frame_samples,
                                    uint32_t pts_ms)
{
    if (!route || !bt_ops || !bt_ops->write_pcm_s16le ||
        !samples || sample_count == 0U || frame_samples == 0U) {
        return -1;
    }

    if (route->bt_stage_cap_samples < frame_samples) {
        int16_t *new_buf = (int16_t *)lisa_mem_alloc((size_t)frame_samples * sizeof(int16_t));
        if (!new_buf) {
            return -1;
        }
        if (route->bt_stage) {
            lisa_mem_free(route->bt_stage);
        }
        route->bt_stage = new_buf;
        route->bt_stage_cap_samples = frame_samples;
        route->bt_stage_len_samples = 0;
    }

    while (sample_count > 0U) {
        uint32_t need = frame_samples - route->bt_stage_len_samples;
        uint32_t copy = (sample_count < need) ? sample_count : need;

        memcpy(&route->bt_stage[route->bt_stage_len_samples],
               samples,
               (size_t)copy * sizeof(int16_t));
        route->bt_stage_len_samples += copy;
        samples += copy;
        sample_count -= copy;

        if (route->bt_stage_len_samples == frame_samples) {
            if (!route->bt_clock_started) {
                route->bt_next_wake = xTaskGetTickCount();
                route->bt_clock_started = true;
            } else {
                vTaskDelayUntil(&route->bt_next_wake, pdMS_TO_TICKS(10));
            }

            int ret = bt_ops->write_pcm_s16le(render,
                                             (const uint8_t *)route->bt_stage,
                                             frame_samples * (uint32_t)sizeof(int16_t),
                                             pts_ms,
                                             NULL);
            if (ret != 0) {
                return ret;
            }
            route->bt_stage_len_samples = 0;
        }
    }

    return 0;
}

static int playback_audio_write_pcm_s16le(av_render_t *render,
                                          const uint8_t *pcm,
                                          uint32_t size,
                                          uint32_t pts_ms,
                                          void *user)
{
    playback_audio_route_t *route = (playback_audio_route_t *)user;

    if (!route || !pcm || size == 0U) {
        return -1;
    }

    while (route->bt_recovering) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (route->bt_pending) {
        route->bt_pending = false;
        if (bt_audio_route_open(5000) == 0) {
            route->bt_enabled = true;
            LISA_LOGI(LOG_TAG, "A2DP opened after HTTP startup");
        } else {
            route->speaker_fallback = true;
            LISA_LOGW(LOG_TAG, "A2DP open failed after HTTP startup, fallback to speaker");
        }
    }

    if (route->bt_enabled) {
        const av_render_audio_renderer_ops_t *bt_ops = bt_audio_route_renderer_ops();
        bt_audio_format_t bt_format;
        int ret = -1;

        if (render && bt_audio_route_get_format(&bt_format)) {
            uint32_t src_rate = render->audio_info.sample_rate;
            uint32_t src_ch = render->audio_info.channels;
            uint32_t dst_rate = bt_format.sample_rate;
            uint32_t dst_ch = bt_format.channels;

            if (src_rate == 0U) {
                src_rate = dst_rate;
            }
            if (src_ch != 2U) {
                src_ch = 1U;
            }
            if (dst_ch != 2U) {
                dst_ch = 1U;
            }

            uint32_t src_frames = size / (uint32_t)(sizeof(int16_t) * src_ch);
            uint32_t dst_frames = (uint32_t)(((uint64_t)src_frames * dst_rate + src_rate - 1U) / src_rate);
            uint32_t dst_samples = dst_frames * dst_ch;
            uint32_t dst_frame_samples = (dst_rate / 100U) * dst_ch;

            if (!route->bt_format_logged) {
                LISA_LOGI(LOG_TAG,
                          "BT PCM route: src=%uHz/%uch -> dst=%uHz/%uch frame=%u samples",
                          (unsigned)src_rate,
                          (unsigned)src_ch,
                          (unsigned)dst_rate,
                          (unsigned)dst_ch,
                          (unsigned)dst_frame_samples);
                route->bt_format_logged = true;
            }

            if (src_frames > 0U && dst_samples > 0U && dst_frame_samples > 0U) {
                if (route->bt_pcm_cap_samples < dst_samples) {
                    int16_t *new_buf = (int16_t *)lisa_mem_alloc((size_t)dst_samples * sizeof(int16_t));
                    if (new_buf) {
                        if (route->bt_pcm) {
                            lisa_mem_free(route->bt_pcm);
                        }
                        route->bt_pcm = new_buf;
                        route->bt_pcm_cap_samples = dst_samples;
                    }
                }

                if (route->bt_pcm && route->bt_pcm_cap_samples >= dst_samples) {
                    const int16_t *src = (const int16_t *)pcm;
                    for (uint32_t i = 0; i < dst_frames; i++) {
                        uint32_t si = (uint32_t)(((uint64_t)i * src_rate) / dst_rate);
                        if (si >= src_frames) {
                            si = src_frames - 1U;
                        }

                        int16_t left = src[si * src_ch];
                        int16_t right = (src_ch == 2U) ? src[si * src_ch + 1U] : left;
                        if (dst_ch == 2U) {
                            route->bt_pcm[i * 2U] = left;
                            route->bt_pcm[i * 2U + 1U] = right;
                        } else {
                            route->bt_pcm[i] = (int16_t)(((int32_t)left + (int32_t)right) / 2);
                        }
                    }

                    /* Keep A2DP encoder timing stable: feed fixed 10ms frames. */
                    ret = playback_bt_write_framed(route,
                                                   bt_ops,
                                                   render,
                                                   route->bt_pcm,
                                                   dst_samples,
                                                   dst_frame_samples,
                                                   pts_ms);
                } else {
                    LISA_LOGW(LOG_TAG, "BT PCM convert alloc failed, fallback to speaker");
                    route->bt_enabled = false;
                    route->speaker_fallback = true;
                }
            }
        } else {
            LISA_LOGW(LOG_TAG, "BT format unavailable, fallback to speaker");
            route->bt_enabled = false;
            route->speaker_fallback = true;
        }

        if (ret == 0) {
            return 0;
        }

        route->bt_failures++;
        LISA_LOGW(LOG_TAG, "Bluetooth audio write failed: %d, fallback to speaker", ret);
        bt_audio_route_close();
        route->bt_enabled = false;
        route->speaker_fallback = true;
        if (render) {
            /* Custom BT writes mark audio_started in av_render; reset it so
             * the built-in speaker renderer really calls lisa_audio_play_start().
             */
            render->audio_started = false;
        }
    }

    av_render_audio_frame_t frame = {
        .data = (uint8_t *)pcm,
        .size = size,
        .pts_ms = pts_ms,
    };
    return audio_render_write_pcm_s16le(render, &frame);
}

static void playback_audio_stop(av_render_t *render, void *user)
{
    playback_audio_route_t *route = (playback_audio_route_t *)user;

    if (route && route->bt_enabled) {
        bt_audio_route_close();
        route->bt_enabled = false;
    }
    if (route) {
        route->bt_pending = false;
    }
    if (route && route->speaker_fallback) {
        audio_render_stop(render);
        route->speaker_fallback = false;
    }
    playback_audio_route_free_bt_buffers(route);
}

static void playback_http_recovery_cb(void *user)
{
    playback_audio_route_t *route = (playback_audio_route_t *)user;

    LISA_LOGW(LOG_TAG, "HTTP+A2DP recovery: close A2DP and fallback to speaker");

    if (route) {
        route->bt_recovering = true;
    }

    bt_audio_route_close_fast();

    if (route) {
        route->bt_enabled = false;
        route->speaker_fallback = true;
        route->bt_clock_started = false;
        route->bt_stage_len_samples = 0;
        route->bt_recovering = false;
    }

#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)
    avi_player_set_http_low_bandwidth_mode(false);
#endif

    bt_audio_route_request_close_stack();
}

static const av_render_audio_renderer_ops_t s_playback_audio_route_ops = {
    .write_pcm_s16le = playback_audio_write_pcm_s16le,
    .stop = playback_audio_stop,
};

static void playback_task(void *param)
{
    playback_params_t *p = (playback_params_t *)param;
    const av_render_audio_renderer_ops_t *audio_ops = NULL;
    playback_audio_route_t audio_route = {0};
    lisa_device_t *audio_dev = p->audio_dev;
    bool using_bt_audio = false;

    bool allow_bt_audio = true;
#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE) && !defined(CONFIG_AVI_PLAYER_ONLINE_BT_AUDIO)
    if (p->type == PLAYBACK_TYPE_HTTP_URL) {
        allow_bt_audio = false;
    }
#endif

    if (allow_bt_audio && bt_audio_route_is_ready()) {
        if (p->type == PLAYBACK_TYPE_HTTP_URL) {
            audio_ops = &s_playback_audio_route_ops;
            audio_route.bt_pending = true;
            using_bt_audio = true;
            LISA_LOGI(LOG_TAG, "Audio route[%s]: Bluetooth A2DP pending HTTP startup",
                      playback_type_name(p->type));
        } else if (bt_audio_route_open(5000) == 0) {
            audio_ops = &s_playback_audio_route_ops;
            audio_route.bt_enabled = true;
            using_bt_audio = true;
            LISA_LOGI(LOG_TAG, "Audio route[%s]: Bluetooth A2DP",
                      playback_type_name(p->type));
        } else {
            LISA_LOGW(LOG_TAG,
                      "Audio route[%s]: Bluetooth open failed, fallback to speaker",
                      playback_type_name(p->type));
        }
    } else {
        LISA_LOGI(LOG_TAG, "Audio route[%s]: speaker",
                  playback_type_name(p->type));
    }

#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)
    avi_player_set_http_low_bandwidth_mode(false);
    avi_player_set_http_recovery_callback(NULL, NULL);
    if (p->type == PLAYBACK_TYPE_HTTP_URL && !allow_bt_audio &&
        bt_audio_route_is_ready()) {
        LISA_LOGW(LOG_TAG,
                  "Audio route[online]: speaker (Bluetooth connected, A2DP disabled to keep HTTP video moving)");
    }
    if (p->type == PLAYBACK_TYPE_HTTP_URL && using_bt_audio) {
        LISA_LOGI(LOG_TAG, "Audio route[online]: Bluetooth A2DP priority");
    }
#endif

    uint16_t video_fps_limit = 0;
#if defined(CONFIG_AVI_PLAYER_FIXED_FPS)
    video_fps_limit = (uint16_t)CONFIG_AVI_PLAYER_FIXED_FPS_VALUE;
#endif
#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)
    if (p->type == PLAYBACK_TYPE_HTTP_URL) {
        video_fps_limit = (uint16_t)CONFIG_AVI_PLAYER_HTTP_TARGET_FPS;
    }
#endif

    av_render_cfg_t cfg = {
        .display_dev = (void *)p->display_dev,
        .audio_dev = (void *)audio_dev,
        .sync_mode = AV_RENDER_SYNC_AUDIO,
        .rotate_mode = AV_RENDER_ROTATE_NONE, /* LVGL handles rotation */
        .video_fps_limit = video_fps_limit,
        .max_video_ahead_ms = (uint32_t)CONFIG_AVI_PLAYER_MAX_VIDEO_AHEAD_MS,
        .video_queue_depth = 6,
        .audio_queue_depth = 24,
    };

    av_render_t *render = NULL;
    if (av_render_open(&cfg, &render) != 0 || !render) {
        LISA_LOGE(LOG_TAG, "av_render_open failed");
        if (using_bt_audio) {
            bt_audio_route_close();
        }
        goto done;
    }

    if (p->video_ops) {
        av_render_register_video_renderer(render, p->video_ops, p->video_user);
    }

    if (audio_ops) {
        if (av_render_register_audio_renderer(render, audio_ops, &audio_route) != 0) {
            LISA_LOGE(LOG_TAG, "av_render_register_audio_renderer failed");
            bt_audio_route_close();
            av_render_close(render);
            goto done;
        }
    }

    s_ctrl = avi_player_ctrl_create();
    if (!s_ctrl) {
        LISA_LOGE(LOG_TAG, "avi_player_ctrl_create failed");
        av_render_close(render);
        goto done;
    }

    int ret = 0;
    if (p->type == PLAYBACK_TYPE_LOCAL_FILE) {
        LISA_LOGI(LOG_TAG, "Playing file: %s", p->path_or_url);
        ret = avi_player_play_file_ex(p->path_or_url, render, 0, s_ctrl);
    }
#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)
    else if (p->type == PLAYBACK_TYPE_HTTP_URL) {
        LISA_LOGI(LOG_TAG, "Playing URL: %s", p->path_or_url);
        ret = avi_player_play_url_ex(p->path_or_url, render, 0, s_ctrl);
    }
#endif

    LISA_LOGI(LOG_TAG, "Playback finished: ret=%d", ret);

#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)
    avi_player_set_http_low_bandwidth_mode(false);
    avi_player_set_http_recovery_callback(NULL, NULL);
#endif

    av_render_close(render);
    playback_audio_route_free_bt_buffers(&audio_route);
    avi_player_ctrl_destroy(s_ctrl);
    s_ctrl = NULL;

done:
#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)
    avi_player_set_http_low_bandwidth_mode(false);
    avi_player_set_http_recovery_callback(NULL, NULL);
#endif
    s_active = false;
    s_task_handle = NULL;

    /* Notify done (only if not stopped externally) */
    if (s_done_cb) {
        s_done_cb(s_done_user);
    }

    vTaskDelete(NULL);
}

int playback_start(playback_type_t type,
                   const char *path_or_url,
                   lisa_device_t *display_dev,
                   lisa_device_t *audio_dev,
                   const av_render_video_renderer_ops_t *video_ops,
                   void *video_user)
{
    if (s_active) {
        LISA_LOGW(LOG_TAG, "Already playing");
        return -1;
    }

    memset(&s_params, 0, sizeof(s_params));
    s_params.type = type;
    strncpy(s_params.path_or_url, path_or_url, sizeof(s_params.path_or_url) - 1);
    s_params.display_dev = display_dev;
    s_params.audio_dev = audio_dev;
    s_params.video_ops = video_ops;
    s_params.video_user = video_user;

    s_active = true;

    if (xTaskCreate(playback_task, "playback",
                    PLAYBACK_TASK_STACK_SIZE, &s_params,
                    PLAYBACK_TASK_PRIORITY, &s_task_handle) != pdPASS) {
        LISA_LOGE(LOG_TAG, "Failed to create playback task");
        s_active = false;
        return -1;
    }

    return 0;
}

void playback_stop(void)
{
    if (!s_active) {
        return;
    }

    if (s_ctrl) {
        LISA_LOGI(LOG_TAG, "Requesting playback stop...");
        avi_player_stop(s_ctrl);
    }

    /* Wait for task to finish */
    int timeout_ms = 5000;
    while (s_active && timeout_ms > 0) {
        lisa_thread_mdelay(50);
        timeout_ms -= 50;
    }

    if (s_active) {
        LISA_LOGW(LOG_TAG, "Playback task did not exit in time");
    }
}

bool playback_is_active(void)
{
    return s_active;
}

void playback_set_done_callback(playback_done_cb_t cb, void *user)
{
    s_done_cb = cb;
    s_done_user = user;
}

int playback_get_progress(uint32_t *position_ms, uint32_t *duration_ms)
{
    if (!s_active || !s_ctrl) {
        return -1;
    }
    return avi_player_get_progress(s_ctrl, position_ms, duration_ms);
}
