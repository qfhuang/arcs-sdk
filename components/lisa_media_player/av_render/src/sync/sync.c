/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "../av_render_internal.h"

#include <errno.h>

#include <lisa_time.h>

int av_render_reset_sync_clock(av_render_t *render)
{
    if (!render) {
        return -EINVAL;
    }

    if (render->state_lock) {
        lisa_mutex_lock(render->state_lock, LISA_WAIT_FOREVER);
    }
    render->audio_start_tick_ms = 0U;
    render->audio_start_pts_ms = 0U;
    render->audio_clock_initialized = false;
    if (render->state_lock) {
        lisa_mutex_unlock(render->state_lock);
    }
    return 0;
}

void av_render_sync_on_audio_frame(av_render_t *render, uint32_t audio_pts_ms)
{
    if (!render) {
        return;
    }

    if (render->state_lock) {
        lisa_mutex_lock(render->state_lock, LISA_WAIT_FOREVER);
    }
    if (!render->audio_clock_initialized) {
        render->audio_start_tick_ms = lisa_os_get_tick_ms();
        render->audio_start_pts_ms = audio_pts_ms;
        render->audio_clock_initialized = true;
    }
    if (render->state_lock) {
        lisa_mutex_unlock(render->state_lock);
    }
}

bool av_render_sync_get_audio_clock_ms(av_render_t *render, uint32_t *audio_clock_ms)
{
    if (!render || !audio_clock_ms) {
        return false;
    }

    if (render->state_lock) {
        lisa_mutex_lock(render->state_lock, LISA_WAIT_FOREVER);
    }
    bool ready = render->cfg.sync_mode == AV_RENDER_SYNC_AUDIO &&
                 render->audio_started && render->audio_clock_initialized;
    uint64_t start_tick_ms = render->audio_start_tick_ms;
    uint32_t start_pts_ms = render->audio_start_pts_ms;
    if (render->state_lock) {
        lisa_mutex_unlock(render->state_lock);
    }

    uint64_t now = lisa_os_get_tick_ms();
    if (!ready || now < start_tick_ms) {
        return false;
    }

    uint64_t clock_ms = (uint64_t)start_pts_ms + (now - start_tick_ms);
    *audio_clock_ms = clock_ms > UINT32_MAX ? UINT32_MAX : (uint32_t)clock_ms;
    return true;
}

void av_render_sync_wait_video(av_render_t *render, uint32_t video_pts_ms)
{
    if (!render) {
        return;
    }

    uint32_t audio_clock_ms = 0;
    if (!av_render_sync_get_audio_clock_ms(render, &audio_clock_ms)) {
        return;
    }

    if (audio_clock_ms < video_pts_ms &&
        video_pts_ms - audio_clock_ms > 2U) {
        lisa_thread_mdelay(video_pts_ms - audio_clock_ms);
    }
}
