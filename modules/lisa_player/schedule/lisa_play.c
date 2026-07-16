#include <string.h>
#include "lisa_play.h"
#include "lisa_player.h"
#include "flow_base.h"
#include "stream/url.h"
#include "lisa_track.h"
#include "lisa_decode.h"
#include "utils/player_utils.h"
#include "lisa_mem.h"
#include "player_log.h"
#include "lisa_typedef.h"
#include "lisa_semaphore.h"
#include "lisa_mutex.h"
#include "mempool_util.h"

#define TAG "play"

flow_ret play_proc_data_hook(void *h);
flow_ret play_proc_data(void *h);
flow_ret play_proc_hook(void *h, flow_ctl_state state);
int play_clear_data(void *h);

static uint32_t play_calc_play_ms(lisa_play_t *h)
{
	struct dev_config_s *dev_cfg = lisa_track_get_dev_cfg(h->m_track);
	const uint32_t sample_rate = dev_cfg->sample_rate;
	const uint8_t channel = dev_cfg->channel;
	const uint8_t bits = 16;

	if (sample_rate == 0 || channel == 0) return 0;

	uint64_t len_ms = h->proc_len * 1000U;
	uint64_t play_ms = (len_ms * 8U) /
			((uint64_t)sample_rate * (uint64_t)channel * (uint64_t)bits);
	return play_ms > INT32_MAX ? INT32_MAX : (uint32_t)play_ms;
}

static void play_update_progress(lisa_play_t *h, uint32_t processed_len, bool force,
		bool completed, bool allow_paused)
{
	if (!h || !h->m_progress_lock) return;

	uint32_t position_ms;
	uint32_t interval_ms;
	bool should_report = false;

	lisa_mutex_lock((lisa_mutex_t *)h->m_progress_lock, LISA_OS_WAIT_FOREVER);
	h->proc_len += processed_len;
	interval_ms = h->m_progress_interval_ms;
	if (interval_ms == 0 || (!force && !h->m_progress_active)) {
		if (completed) {
			h->m_progress_active = false;
		}
		lisa_mutex_unlock((lisa_mutex_t *)h->m_progress_lock);
		return;
	}

	position_ms = h->m_progress_base_ms + play_calc_play_ms(h);
	if (position_ms < h->m_progress_base_ms || position_ms > INT32_MAX) {
		position_ms = INT32_MAX;
	}
	if (completed && h->m_progress_duration_ms > 0) {
		position_ms = h->m_progress_duration_ms;
	} else if (h->m_progress_duration_ms > 0 && position_ms > h->m_progress_duration_ms) {
		position_ms = h->m_progress_duration_ms;
	}
	if (position_ms > INT32_MAX) position_ms = INT32_MAX;

	bool interval_reached = !h->m_progress_reported ||
			position_ms < h->m_last_progress_ms ||
			position_ms - h->m_last_progress_ms >= interval_ms;
	if (interval_ms > 0 && (force || (h->m_progress_active && interval_reached))) {
		h->m_last_progress_ms = position_ms;
		h->m_progress_reported = true;
		should_report = true;
	}
	if (completed) {
		h->m_progress_active = false;
	}
	lisa_mutex_unlock((lisa_mutex_t *)h->m_progress_lock);

	if (should_report && h->m_cb) {
		h->m_cb(FLOW_PLAY,
				completed ? FLOW_EVT_AUDIO_PROGRESS_COMPLETE :
				allow_paused ? FLOW_EVT_AUDIO_PROGRESS_SEEK : FLOW_EVT_AUDIO_PROGRESS,
				(int)position_ms, h->m_arg);
	}
}

lisa_play_t *lisa_play_create(int id,
								struct lisa_decode_t *decode,
								int format,
								ls_track_t *track,
								flow_evt_callback cb,
								void *task_mem,
								void *arg)
{
	LISA_PLY_LOGI(TAG, "lisa play create [in]");

	lisa_play_t *handle = lisa_mem_calloc(1, sizeof(lisa_play_t));
	if (!handle) return NULL;

	handle->m_track = track;
	handle->m_track_id = lisa_track_gen_id(handle->m_track);
	if (handle->m_track_id == 0) {
		LISA_PLY_LOGE(TAG, "generate audio track id fail");
		goto LISA_PLAY_ERR_ID;
	}

	handle->m_thread_start_sem = (struct lisa_semaphore_t *)lisa_semaphore_create(1);
	if (!handle->m_thread_start_sem) {
		LISA_PLY_LOGE(TAG, "create thread start semaphore fail");
		goto LISA_PLAY_ERR_SEM;
	}

	handle->m_progress_lock = (struct lisa_mutex_t *)lisa_mutex_create();
	if (!handle->m_progress_lock) {
		LISA_PLY_LOGE(TAG, "create progress mutex fail");
		goto LISA_PLAY_ERR_PROGRESS_LOCK;
	}

	handle->m_lisa_decode = decode;
	handle->m_cb = cb;
	handle->m_arg = arg;
	handle->proc_len = 0;
	handle->m_first_pause = true;
	handle->m_first_data_hook = true;
	handle->m_complete = false;
	handle->m_progress_interval_ms = 0;

	LISA_PLY_LOGI(TAG, "Play Param [ %d %d %u ]",
						PLAY_DATA_TD_PRIORITY,
						PLAY_DATA_TD_STACK_SIZE,
						PLAY_DATA_YIELD_MAX);

	handle->m_get_param.user_buf_size = 2048;
#if defined(VENUSA_PLATFORM)
	handle->m_get_param.user_buf = lisa_mem_sram_alloc(handle->m_get_param.user_buf_size);
	handle->m_get_param.user_realloc = lisa_mem_sram_realloc;
#else
	handle->m_get_param.user_buf = lisa_mem_alloc(handle->m_get_param.user_buf_size);
	handle->m_get_param.user_realloc = lisa_mem_realloc;
#endif
	if (!(handle->m_get_param.user_buf)) {
		LISA_PLY_LOGE(TAG, "malloc get param buf %d fail", handle->m_get_param.user_buf_size);
		goto LISA_PLAY_ERR_GET_PARAM;
	}

	flow_func_t func = {0};
	func.proc_func.proc_data_hook = play_proc_data_hook;
	func.proc_func.proc_data = play_proc_data;
	func.proc_func.proc_hook = play_proc_hook;
	func.data_func.clear_data = play_clear_data;

	char play_thread_name[32] = {0};
	snprintf(play_thread_name, sizeof(play_thread_name), "%s_%d", "play", id);
	flow_attr_t attr = {
			.name = play_thread_name,
			.yield_max = PLAY_DATA_YIELD_MAX,
			.que_addr = NULL,  // 不需要Queue
			.que_buf_size = 0,
			.que_cap = 0,
			.td_priority = PLAY_DATA_TD_PRIORITY,
			.td_stack = task_mem,
			.td_stack_size = PLAY_DATA_TD_STACK_SIZE,
			.arg = (void *)handle,
	};
	int ret = flow_base_init(&handle->base, &func, &attr);
	if (ret != 0) {
		LISA_PLY_LOGE(TAG, "flow base init fail");
		goto LISA_PLAY_ERR_FLOW;
	}

	LISA_PLY_LOGI(TAG, "lisa play create [out]");
	return handle;

LISA_PLAY_ERR_FLOW:
#if defined(VENUSA_PLATFORM)
	lisa_mem_sram_free(handle->m_get_param.user_buf);
#else
	lisa_mem_free(handle->m_get_param.user_buf);
#endif
LISA_PLAY_ERR_GET_PARAM:
	if (handle->m_progress_lock) lisa_mutex_delete((lisa_mutex_t *)handle->m_progress_lock);
LISA_PLAY_ERR_PROGRESS_LOCK:
	lisa_semaphore_delete((lisa_semaphore_t *)(handle->m_thread_start_sem));
LISA_PLAY_ERR_SEM:
	handle->m_track_id = 0;
LISA_PLAY_ERR_ID:
	if (handle) lisa_mem_free(handle);
	LISA_PLY_LOGI(TAG, "lisa play create [err]");
	return NULL;
}

void lisa_play_destory(lisa_play_t *h)
{
	LISA_PLY_LOGI(TAG, "lisa play destory [in]");
	if (!h) return;

	if (h->m_thread_start_sem) {
		lisa_semaphore_give((lisa_semaphore_t *)(h->m_thread_start_sem));
		lisa_semaphore_delete((lisa_semaphore_t *)(h->m_thread_start_sem));
		h->m_thread_start_sem = NULL;
	}

	flow_base_uninit(&h->base);
	if (h->m_progress_lock) {
		lisa_mutex_delete((lisa_mutex_t *)h->m_progress_lock);
		h->m_progress_lock = NULL;
	}

	if (h->m_get_param.user_buf) {
#if defined(VENUSA_PLATFORM)
		lisa_mem_sram_free(h->m_get_param.user_buf);
#else
		lisa_mem_free(h->m_get_param.user_buf);
#endif
	}

	// 释放播放权限
	lisa_track_give_owner(h->m_track, h->m_track_id);
	// 归还ID
	lisa_track_free_id(h->m_track, h->m_track_id);
	lisa_mem_free(h);
	LISA_PLY_LOGI(TAG, "lisa play destory [out]");
}

uint32_t lisa_play_get_play_ms(lisa_play_t *h)
{
	if (!h || !h->m_progress_lock) return 0;

	lisa_mutex_lock((lisa_mutex_t *)h->m_progress_lock, LISA_OS_WAIT_FOREVER);
	uint32_t play_ms = play_calc_play_ms(h);
	lisa_mutex_unlock((lisa_mutex_t *)h->m_progress_lock);
	return play_ms;
}

void lisa_play_set_progress_interval(lisa_play_t *h, uint32_t interval_ms)
{
	if (!h || !h->m_progress_lock) return;

	lisa_mutex_lock((lisa_mutex_t *)h->m_progress_lock, LISA_OS_WAIT_FOREVER);
	h->m_progress_interval_ms = interval_ms;
	h->m_progress_reported = false;
	lisa_mutex_unlock((lisa_mutex_t *)h->m_progress_lock);
}

void lisa_play_set_progress_context(lisa_play_t *h, uint32_t base_ms, uint32_t duration_ms)
{
	if (!h || !h->m_progress_lock) return;

	lisa_mutex_lock((lisa_mutex_t *)h->m_progress_lock, LISA_OS_WAIT_FOREVER);
	h->m_progress_base_ms = base_ms;
	h->m_progress_duration_ms = duration_ms;
	h->m_last_progress_ms = base_ms;
	h->m_progress_reported = false;
	lisa_mutex_unlock((lisa_mutex_t *)h->m_progress_lock);
}

void lisa_play_set_progress_active(lisa_play_t *h, bool active)
{
	if (!h || !h->m_progress_lock) return;

	lisa_mutex_lock((lisa_mutex_t *)h->m_progress_lock, LISA_OS_WAIT_FOREVER);
	h->m_progress_active = active;
	lisa_mutex_unlock((lisa_mutex_t *)h->m_progress_lock);
}

void lisa_play_report_progress(lisa_play_t *h, bool completed)
{
	play_update_progress(h, 0, true, completed, false);
}

void lisa_play_report_seek_progress(lisa_play_t *h)
{
	play_update_progress(h, 0, true, false, true);
}

uint32_t lisa_play_get_progress_duration(lisa_play_t *h)
{
	if (!h || !h->m_progress_lock) return 0;

	lisa_mutex_lock((lisa_mutex_t *)h->m_progress_lock, LISA_OS_WAIT_FOREVER);
	uint32_t duration_ms = h->m_progress_duration_ms;
	lisa_mutex_unlock((lisa_mutex_t *)h->m_progress_lock);
	return duration_ms;
}

int lisa_play_wait_thread_start(lisa_play_t *h)
{
	if (h && h->m_thread_start_sem) {
		if (h->m_first_data_hook) {
			LISA_PLY_LOGI(TAG, "wait play td start...");
			lisa_semaphore_take((lisa_semaphore_t *)(h->m_thread_start_sem), LISA_OS_WAIT_FOREVER);
			LISA_PLY_LOGI(TAG, "wait play td start success");
		}
	} else {
		LISA_PLY_LOGE(TAG, "play handle is null");
		return -1;
	}
	return 0;
}

uint32_t lisa_play_clear_data(lisa_play_t *h)
{
	return play_clear_data(h);
}

flow_ret play_proc_data_hook(void *h)
{
	lisa_play_t *handle = (lisa_play_t *)h;
	if (handle->m_first_data_hook) {
		lisa_semaphore_give((lisa_semaphore_t *)(handle->m_thread_start_sem));
		handle->m_first_data_hook = false;
	}
	return FLOW_RET_OK;
}

flow_ret play_proc_data(void *h)
{
	// LISA_PLY_LOGV(TAG, "play proc data [S]");

	lisa_play_t *handle = (lisa_play_t *)h;

	// Play模块第一次不需要播放, 先暂停
	if (handle->m_first_pause) {
		handle->m_first_pause = false;
		return FLOW_RET_PAUSE;
	}

	// 从Decode获取数据
	int16_t len = 0;
	memset(handle->m_get_param.user_buf, 0, handle->m_get_param.user_buf_size);

	if (handle && handle->m_lisa_decode) {
		int pick_ret = handle->m_lisa_decode->base.vt.data_func.pick_data(
				&(handle->m_lisa_decode->base), &len, &handle->m_get_param);
		if (pick_ret != 0) {
			// LISA_PLY_LOGE(TAG, "pop data fail from decode");
			// Pop失败时, 返回0, 忽略此次操作
			return FLOW_RET_OK;
		}
	}
	#if defined(CSK6_PLATFORM) || defined(ARCS_PLATFORM) || defined(VENUSA_PLATFORM)
	// int queue_len = handle->base.vt.data_func.data_length(&(handle->m_lisa_decode->base));
	// if (queue_len <= PLAY_DATA_PRIORITY_MIN_SIZE) {
	// 	lisa_thread_set_priority(handle->m_lisa_decode->base.ctx->td, DECODE_DATA_TD_PRIORITY);
	// }
	#endif

	if (len == FLOW_PAUSE_DATA_LEN) {
		// Decode没有数据需要播放了
		LISA_PLY_LOGI(TAG, "play complete, all len %llu", (unsigned long long)handle->proc_len);
		handle->m_complete = true;

		lisa_track_write(handle->m_track, handle->m_track_id, NULL, 0);
		lisa_play_report_progress(handle, true);

		if (handle->m_cb) {
			handle->m_cb(FLOW_PLAY, FLOW_EVT_AUDIO_END,
					handle->proc_len > INT32_MAX ? INT32_MAX : (int)handle->proc_len,
					handle->m_arg);
		}
		// 没有数据了, 暂停Play
		return FLOW_RET_PAUSE;
	} else if (len == FLOW_EXIT_DATA_LEN) {
		LISA_PLY_LOGI(TAG, "play exit, all len %llu", (unsigned long long)handle->proc_len);
		return FLOW_RET_EXIT;
	} else if (len == FLOW_DECODE_ERROR_DATA_LEN) {
		LISA_PLY_LOGE(TAG, "play receive decode error");
		return FLOW_RET_ERR;
	} else if (len == FLOW_CONTINUE_DATA_LEN) {
		LISA_PLY_LOGD(TAG, "play continue");
		return FLOW_RET_OK;
	} else if (len > 0) {
		// 此处将获取的数据直接交给硬件播放
		int w_ret = lisa_track_write(handle->m_track, handle->m_track_id, handle->m_get_param.user_buf, len);
		if (w_ret < 0) {
			LISA_PLY_LOGE(TAG, "track write fail %d", w_ret);
			if (handle->m_cb) {
				handle->m_cb(FLOW_PLAY, FLOW_EVT_AUDIO_ERR, PLAYER_PLAY_WRITE_ERR, handle->m_arg);
			}
			return FLOW_RET_ERR;
		}

		play_update_progress(handle, (uint32_t)len, false, false, false);
	}

	// LISA_PLY_LOGV(TAG, "play proc data [E]");
	return FLOW_RET_OK;
}

flow_ret play_proc_hook(void *h, flow_ctl_state state)
{
	LISA_PLY_LOGI(TAG, "play hook, flow state %d", state);
	lisa_play_t *handle = (lisa_play_t *)h;
	if (handle) {
		switch (state) {
			case FLOW_CTL_PLAY: {
				// 获取播放权限
				lisa_track_take_owner(handle->m_track, handle->m_track_id);
			} break;
			case FLOW_CTL_PAUSE: {
				// 归还播放权限
				lisa_track_give_owner(handle->m_track, handle->m_track_id);
			} break;
			case FLOW_CTL_STOP: {
				// 归还播放权限
				lisa_track_give_owner(handle->m_track, handle->m_track_id);
			} break;
			case FLOW_CTL_EXIT: {
				// 归还播放权限
				lisa_track_give_owner(handle->m_track, handle->m_track_id);
			} break;
			default:
				break;
		}
	}

	return FLOW_RET_OK;
}

int play_clear_data(void *h)
{
	// 重置播放长度数据
	lisa_play_t *handle = (lisa_play_t *)h;
	lisa_mutex_lock((lisa_mutex_t *)handle->m_progress_lock, LISA_OS_WAIT_FOREVER);
	handle->proc_len = 0;
	handle->m_progress_reported = false;
	handle->m_progress_active = false;
	lisa_mutex_unlock((lisa_mutex_t *)handle->m_progress_lock);
	return 0;
}
