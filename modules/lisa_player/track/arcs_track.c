#include "lisa_mem.h"
#include <string.h>
#include "lisa_time.h"
#include "lisa_mutex.h"
#include "player_log.h"
#include "ring_buffer.h"
#include "lisa_thread.h"
#include "lisa_typedef.h"
#include "lisa_semaphore.h"
#include "arcs_track_fade.h"
#include "schedule/track/platform_track.h"

#define TAG "arcs-track"

extern void audio_play_send_pcm(char *data, int size);
extern int audio_play_reset_for_seek(uint32_t fade_out_ms);

// pcm play thread name
#define ARCS_TRACK_THREAD_NAME ("pcm_play")
// pcm play thread priority
#define ARCS_TRACK_THREAD_PRIO (LISA_OS_PRIORITY_NORMAL + 1)
// pcm play thread stack size
#ifndef ARCS_TRACK_THREAD_STACK_SIZE
#define ARCS_TRACK_THREAD_STACK_SIZE (2048)
#endif

typedef struct track_play_config
{
	// one frame size
	uint16_t one_frame_size;
	// two frame size
	uint16_t two_frame_size;
	// three frame size
	uint16_t three_frame_size;
	// four frame size
	uint16_t four_frame_size;
	// five frame size
	uint16_t five_frame_size;
	// ringbuffer size
	uint32_t ringbuffer_size;
	// ring buffer play size 4K - one frame size
	uint32_t play_size;
} track_play_config_t;

typedef struct arcs_track_ctx {
	// 播放相关配置
	track_play_config_t play_cfg;
	// module start flag
	bool has_start;
	// Wait stop module flag
	bool wait_stop;
	// send buffer
	uint8_t *buffer;
	lisa_thread_t *thread;
	// ring buffer
	uint8_t *bufaddr;
	// ring buffer handle
	struct ring_buffer *ringbuf;
	// thread running flag
	bool running;
	// wait stop sem
	lisa_semaphore_t *wait_stop_sem;
	lisa_semaphore_t *flush_sem;
	// stop lock
	lisa_mutex_t *stop_lock;
	lisa_mutex_t *ring_lock;
	// Max size when play
	uint32_t play_buf_max_size;
	uint32_t configured_play_buf_max_size;
	uint32_t sample_rate;
	volatile uint32_t generation;
	volatile uint32_t flushed_generation;
	int flush_result;
	uint32_t fade_in_samples;
	uint32_t fade_in_samples_left;
} arcs_track_ctx;

#define ARCS_DAC_USE_LITE_DAC 	(0)
#define ARCS_DACE_USE_AP_DAC	(1)
#define ARCS_DAC_SYNC_AUDIO_PLAY (0)

#if ARCS_DAC_USE_LITE_DAC
#include "lite_dac.h"
#endif

#if !ARCS_DACE_USE_AP_DAC
#include "listen_spk.h"
#endif

#define ARCS_DEFAULT_RB_LEFT_SHIFT_BIT 		(12)
#define ARCS_DEFAULT_ONE_FRAME_SIZE 		(512)
#define ARCS_TRACK_DEFAULT_SAMPLERATE 		(16000)
#define ARCS_TRACK_DEFAULT_SAMPLERATE_ENUM 	(0)
#if defined(CONFIG_APP_PLAYER_FADE_ENABLE) && CONFIG_APP_PLAYER_FADE_ENABLE
	#define ARCS_TRACK_FADE_MS \
		((uint32_t)CONFIG_APP_PLAYER_FADE_DURATION_MS)
#elif defined(CONFIG_APP_PLAYER) && CONFIG_APP_PLAYER
	#define ARCS_TRACK_FADE_MS 			(0U)
#else
	/* Preserve the legacy Seek ramp for standalone lisa_player users. */
	#define ARCS_TRACK_FADE_MS 			(10U)
#endif
#define ARCS_TRACK_FLUSH_TIMEOUT_MS 		(3000)
/**
 * 返回采样率
 */
__attribute__((weak)) int lisaplayer_track_samplerate_hook(unsigned char *samplerate_enum, uint16_t *one_frame_size, uint16_t *ringbuffer_shift_bit)
{
	LISA_PLY_LOGI(TAG, "Builtin samplerate: %d, index: %d, one frame size: %d",
					ARCS_TRACK_DEFAULT_SAMPLERATE, ARCS_TRACK_DEFAULT_SAMPLERATE_ENUM, ARCS_DEFAULT_ONE_FRAME_SIZE);
	*samplerate_enum = ARCS_TRACK_DEFAULT_SAMPLERATE_ENUM;
	*one_frame_size = ARCS_DEFAULT_ONE_FRAME_SIZE;
	*ringbuffer_shift_bit = ARCS_DEFAULT_RB_LEFT_SHIFT_BIT;
	return ARCS_TRACK_DEFAULT_SAMPLERATE;
}

/**
 * @brief 	start cp play module
 * @param  	ctx		ARCS track handle
 */
static void __arcs_module_start(arcs_track_ctx *ctx)
{
	if (!ctx) return;

	if (!ctx->has_start) {
		LISA_PLY_LOGD(TAG, "ARCS track ready start");
		ctx->has_start = true;
		ctx->play_buf_max_size = ctx->configured_play_buf_max_size;
	}
}

/**
 * @brief 	stop cp play module
 * @param  	ctx		ARCS track handle
 */
static void __arcs_module_stop(arcs_track_ctx *ctx)
{
	if (!ctx) return;

	if (ctx->has_start) {
		LISA_PLY_LOGD(TAG, "ARCS track ready stop");
		ctx->has_start = false;
	}
}

static void __arcs_ring_clear(arcs_track_ctx *ctx)
{
	lisa_mutex_lock(ctx->ring_lock, LISA_OS_WAIT_FOREVER);
	ring_buffer_clear(ctx->ringbuf);
	lisa_mutex_unlock(ctx->ring_lock);
}

static bool __arcs_ring_put_if_current(arcs_track_ctx *ctx, uint32_t generation,
		const uint8_t *pcm, int len)
{
	bool accepted = false;

	lisa_mutex_lock(ctx->ring_lock, LISA_OS_WAIT_FOREVER);
	if (!ctx->wait_stop &&
		generation == __atomic_load_n(&ctx->generation, __ATOMIC_ACQUIRE) &&
		generation == __atomic_load_n(&ctx->flushed_generation, __ATOMIC_ACQUIRE)) {
		ring_buffer_put(ctx->ringbuf, (uint8_t *)pcm, len);
		accepted = true;
	}
	lisa_mutex_unlock(ctx->ring_lock);
	return accepted;
}

/**
 * @brief 	停止并重置
 * @param  	ctx		context
 */
static void __arcs_logic_stop(arcs_track_ctx *ctx)
{
	// Stop Module
	__arcs_module_stop(ctx);
	// Reset flag
	ctx->wait_stop = false;
	// Clear RingBuffer
	__arcs_ring_clear(ctx);
	// Give wait sem
	lisa_semaphore_give(ctx->wait_stop_sem);
}

static void __arcs_apply_fade_in(arcs_track_ctx *ctx, int bytes)
{
	uint32_t count;
	uint32_t done;

	if (ctx == NULL || bytes <= 0 || ctx->fade_in_samples_left == 0U ||
		ctx->fade_in_samples == 0U) {
		return;
	}

	count = (uint32_t)bytes / sizeof(int16_t);
	done = ctx->fade_in_samples - ctx->fade_in_samples_left;
	count = arcs_track_apply_fade_in((int16_t *)ctx->buffer, count,
			ctx->fade_in_samples, done);
	ctx->fade_in_samples_left -= count;
}

/* Arm the same PCM ramp for a normal start and a seek restart. */
static void __arcs_arm_fade_in(arcs_track_ctx *ctx)
{
	if (ctx == NULL) {
		return;
	}

	ctx->fade_in_samples = arcs_track_fade_samples(ctx->sample_rate,
			ARCS_TRACK_FADE_MS);
	ctx->fade_in_samples_left = ctx->fade_in_samples;
}

/**
 * @brief 	play thread func
 * @param  	arg		arcs_track_ctx
 */
static void __arcs_pcm_play_td(void *arg)
{
	LISA_PLY_LOGI(TAG, "enter pcm play...");
	arcs_track_ctx *ctx = (arcs_track_ctx *)arg;
	track_play_config_t *play_cfg = &(ctx->play_cfg);

	int remain_len = 0;
	int rlen = 0;
	int w_ret = 0;
	while (ctx->running) {
		uint32_t generation = __atomic_load_n(&ctx->generation, __ATOMIC_ACQUIRE);
		if (generation !=
			__atomic_load_n(&ctx->flushed_generation, __ATOMIC_ACQUIRE)) {
			__arcs_module_stop(ctx);
			ctx->flush_result =
				audio_play_reset_for_seek(ARCS_TRACK_FADE_MS);
			lisa_mutex_lock(ctx->ring_lock, LISA_OS_WAIT_FOREVER);
			ring_buffer_clear(ctx->ringbuf);
			memset(ctx->buffer, 0, ctx->play_cfg.one_frame_size);
			ctx->play_buf_max_size = arcs_track_seek_prebuffer_bytes(
					ctx->configured_play_buf_max_size,
					ctx->play_cfg.two_frame_size);
			__arcs_arm_fade_in(ctx);
			__atomic_store_n(&ctx->flushed_generation, generation, __ATOMIC_RELEASE);
			lisa_mutex_unlock(ctx->ring_lock);
			lisa_semaphore_give(ctx->flush_sem);
			continue;
		}

		remain_len = ring_buffer_len(ctx->ringbuf);

		if (remain_len >= ctx->play_buf_max_size) {
			// Start Module
			__arcs_module_start(ctx);
		}

		// not start, then need stop
		// clear buffer and continue
		if (!ctx->has_start && ctx->wait_stop) {
			LISA_PLY_LOGW(TAG, "track not start, need stop");
			__arcs_logic_stop(ctx);
			lisa_thread_mdelay(10);
			continue;
		}

		if (ctx->has_start) {
			rlen = 0;
			if (remain_len >= play_cfg->one_frame_size) {
				rlen = ring_buffer_get(ctx->ringbuf, ctx->buffer, play_cfg->one_frame_size);
				if (rlen < play_cfg->one_frame_size) {
					memset(ctx->buffer + rlen, 0, play_cfg->one_frame_size - rlen);
					if (ctx->has_start) {
						LISA_PLY_LOGV(TAG, "pcm underrun with full exception ...");
					}

					// maybe need stop when less than one frame data
					if (ctx->wait_stop) {  // need stop
						__arcs_logic_stop(ctx);
						continue;
					}
				}
			} else if (remain_len > 0) {
				rlen = ring_buffer_get(ctx->ringbuf, ctx->buffer, play_cfg->one_frame_size);
				if (rlen < play_cfg->one_frame_size) {
					memset(ctx->buffer + rlen, 0, play_cfg->one_frame_size - rlen);
					if (ctx->has_start) {
						LISA_PLY_LOGV(TAG, "pcm underrun with not enough %d ...", play_cfg->one_frame_size - rlen);
					}
				}
			} else if (remain_len == 0) {
				if (ctx->wait_stop) {  // need stop
					__arcs_logic_stop(ctx);
					continue;
				} else {
					if (ctx->has_start) {
						LISA_PLY_LOGV(TAG, "pcm underrun ...");
					}
					memset(ctx->buffer, 0, play_cfg->one_frame_size);
				}
			} else {
				LISA_PLY_LOGE(TAG, "unknow error!!!");
			}

			/* Start/flush may re-arm the ramp from another task. */
			lisa_mutex_lock(ctx->ring_lock, LISA_OS_WAIT_FOREVER);
			__arcs_apply_fade_in(ctx, rlen);
			lisa_mutex_unlock(ctx->ring_lock);

			// Send PCM Data to CP
			// LISA_PLY_LOGV(TAG, "send pcm s");
		#if ARCS_DAC_USE_LITE_DAC
			uint8_t *play_buf = NULL;
			int buf_sample = lite_dac_get_buf(&play_buf, (uint32_t)portMAX_DELAY);
			if (buf_sample) {
				memcpy(play_buf, ctx->buffer, play_cfg->one_frame_size);
				w_ret = lite_dac_write(play_buf, (play_cfg->one_frame_size >> 1), (uint32_t)portMAX_DELAY);
			}
		#else
			#if ARCS_DACE_USE_AP_DAC
				audio_play_send_pcm((char *)ctx->buffer, play_cfg->one_frame_size);
				#if ARCS_DAC_SYNC_AUDIO_PLAY
				w_ret = play_cfg->one_frame_size;
				#endif
			
			#else
				w_ret = listen_spk_write(ctx->buffer, play_cfg->one_frame_size);
				// w_ret = lite_dac_write(ctx->buffer, play_cfg->one_frame_size, poxMAX_DELAY);
			#endif
		#endif
			if (w_ret != play_cfg->one_frame_size) {
				LISA_PLY_LOGV(TAG, "send pcm error %d !!!", w_ret);
				lisa_thread_mdelay(10);
			} else {
				// LISA_PLY_LOGV(TAG, "send pcm e");
			}
		} else {
			lisa_thread_mdelay(10);
		}
	}

	LISA_PLY_LOGI(TAG, "exit pcm play...");
}

int arcs_track_init(struct audio_track_s *h, dev_config_t *out_cfg)
{
	LISA_PLY_LOGD(TAG, "arcs track init [in]");
	platform_track_t *handle = (platform_track_t *)h;

	unsigned char samplerate_index = ARCS_TRACK_DEFAULT_SAMPLERATE_ENUM;
	uint16_t one_frame_size = ARCS_DEFAULT_ONE_FRAME_SIZE;
	uint16_t left_shift_bit = ARCS_DEFAULT_RB_LEFT_SHIFT_BIT;
	int samplerate = lisaplayer_track_samplerate_hook(&samplerate_index, &one_frame_size, &left_shift_bit);

	arcs_track_ctx *ctx = NULL;
	ctx = (arcs_track_ctx *)lisa_mem_sram_calloc(1, sizeof(arcs_track_ctx));
	if (!ctx) {
		goto ERR_INIT;
	}
	ctx->has_start = false;

	ctx->play_cfg.one_frame_size = one_frame_size;
	ctx->play_cfg.two_frame_size = one_frame_size << 1;
	ctx->play_cfg.three_frame_size = one_frame_size << 2;
	ctx->play_cfg.four_frame_size = one_frame_size << 3;
	ctx->play_cfg.five_frame_size = one_frame_size << 4;
	ctx->play_cfg.ringbuffer_size = (1 << left_shift_bit);
	ctx->play_cfg.play_size = ctx->play_cfg.ringbuffer_size - one_frame_size;

	LISA_PLY_LOGD(TAG, "arcs track param, track buf: %d, play buf: %d, track td stack: %d",
						ctx->play_cfg.ringbuffer_size, ctx->play_cfg.play_size, ARCS_TRACK_THREAD_STACK_SIZE);
	
	ctx->buffer = lisa_mem_sram_alloc(ctx->play_cfg.one_frame_size);
	if (!(ctx->buffer)) {
		goto ERR_INIT;
	}

	// malloc ring buffer momory
	ctx->bufaddr = (uint8_t *)lisa_mem_sram_alloc(ctx->play_cfg.ringbuffer_size);
	if (!ctx->bufaddr) {
		goto ERR_INIT;
	}
	// create ring buffer object
	ctx->ringbuf = ring_buffer_init(ctx->bufaddr, ctx->play_cfg.ringbuffer_size);
	if (!ctx->ringbuf) {
		goto ERR_INIT;
	}

#if ARCS_DAC_USE_LITE_DAC
	int dac_ret = -1;
	if (lite_dac_init() != 0) {
		LISA_PLY_LOGE(TAG, "dac init fail");
		goto ERR_INIT;
	}

	dac_aud_t aud = { .rate = samplerate };

	if (lite_dac_ctrl(ADAC_CTRL_AUD_CFG, &aud) != 0) {
		LISA_PLY_LOGE(TAG, "dac config fail");
		goto ERR_INIT;
	}

	if (lite_dac_ctrl(ADAC_CTRL_START, NULL) != 0) {
		LISA_PLY_LOGE(TAG, "dac start fail");
		goto ERR_INIT;
	}
#else
	#if ARCS_DACE_USE_AP_DAC
		// use AP ADC, nothing
	#else
		// cp play module config
		if (listen_spk_config(samplerate) != 0) {
			LISA_PLY_LOGE(TAG, "play module config fail");
			goto ERR_INIT;
		}

		// start dac
		listen_spk_start();
	#endif
#endif

	ctx->wait_stop_sem = lisa_semaphore_create(1);
	if(!ctx->wait_stop_sem) {
		goto ERR_INIT;
	}

	ctx->stop_lock = lisa_mutex_create();
	if(!ctx->stop_lock) {
		goto ERR_INIT;
	}
	ctx->ring_lock = lisa_mutex_create();
	if(!ctx->ring_lock) {
		goto ERR_INIT;
	}
	ctx->flush_sem = lisa_semaphore_create(1);
	if(!ctx->flush_sem) {
		goto ERR_INIT;
	}

	ctx->play_buf_max_size = ctx->play_cfg.play_size;
	ctx->configured_play_buf_max_size = ctx->play_cfg.play_size;
	ctx->sample_rate = (uint32_t)samplerate;

	// create pcm play thread
	ctx->running = true;
	lisa_thread_attr_t attr = {
			.name = (uint8_t *)ARCS_TRACK_THREAD_NAME,
			.priority = ARCS_TRACK_THREAD_PRIO,
			.stack_size = ARCS_TRACK_THREAD_STACK_SIZE,
	};
	ctx->thread = lisa_thread_create(&attr, __arcs_pcm_play_td, ctx);
	if (ctx->thread == NULL) {
		ctx->running = false;
		goto ERR_INIT;
	}

	// assign out param
	out_cfg->sample_rate = samplerate;
	out_cfg->channel = 1;
	out_cfg->quality = 0;
	handle->usr_ctx = (void *)ctx;

	LISA_PLY_LOGD(TAG, "arcs track init [out]");
	return 0;

ERR_INIT:
	if (ctx) {
		if (ctx->buffer) lisa_mem_sram_free(ctx->buffer);
		if (ctx->ringbuf) ring_buffer_free(ctx->ringbuf);
		if (ctx->bufaddr) lisa_mem_sram_free(ctx->bufaddr);
		if (ctx->wait_stop_sem) lisa_semaphore_delete(ctx->wait_stop_sem);
		if (ctx->stop_lock) lisa_mutex_delete(ctx->stop_lock);
		if (ctx->ring_lock) lisa_mutex_delete(ctx->ring_lock);
		if (ctx->flush_sem) lisa_semaphore_delete(ctx->flush_sem);
		lisa_mem_sram_free(ctx);
	}
	LISA_PLY_LOGE(TAG, "arcs_track_init failed");
	return -1;
}

int arcs_track_uninit(struct audio_track_s *h)
{
	LISA_PLY_LOGD(TAG, "arcs track uninit [in]");
	platform_track_t *handle = (platform_track_t *)h;
	if (!handle || !(handle->usr_ctx)) return -1;

	arcs_track_ctx *ctx = (arcs_track_ctx *)(handle->usr_ctx);
	if (!ctx) return -1;

	// Quit Thread
	ctx->running = false;
	// Wait Thread Quit
	lisa_thread_mdelay(100);
	// Stop Moduele
	__arcs_module_stop(ctx);
	if (ctx->buffer) lisa_mem_sram_free(ctx->buffer);
	if (ctx->ringbuf) ring_buffer_free(ctx->ringbuf);
	if (ctx->bufaddr) lisa_mem_sram_free(ctx->bufaddr);
	if (ctx->wait_stop_sem) lisa_semaphore_delete(ctx->wait_stop_sem);
	if (ctx->stop_lock) lisa_mutex_delete(ctx->stop_lock);
	if (ctx->ring_lock) lisa_mutex_delete(ctx->ring_lock);
	if (ctx->flush_sem) lisa_semaphore_delete(ctx->flush_sem);
	lisa_mem_sram_free(ctx);
	return 0;
}

int arcs_track_write_generation(struct audio_track_s *h, const uint8_t *pcm,
		int len, uint32_t generation)
{
	platform_track_t *handle = (platform_track_t *)h;
	if (!handle || !handle->usr_ctx) return -1;

	// filter invalid data
	if (len <= 0) return 0;

	arcs_track_ctx *ctx = (arcs_track_ctx *)(handle->usr_ctx);
	track_play_config_t *play_cfg = &(ctx->play_cfg);
	while (!ctx->wait_stop && ctx->running &&
		generation == __atomic_load_n(&ctx->generation, __ATOMIC_ACQUIRE) &&
		generation != __atomic_load_n(&ctx->flushed_generation, __ATOMIC_ACQUIRE)) {
		lisa_thread_mdelay(1);
	}
	if (ctx->wait_stop ||
		generation != __atomic_load_n(&ctx->generation, __ATOMIC_ACQUIRE) ||
		generation != __atomic_load_n(&ctx->flushed_generation, __ATOMIC_ACQUIRE)) {
		LISA_PLY_LOGD(TAG, "track wait stop, ignore write audio");
		return 0;
	}

	if (ctx && ctx->ringbuf) {
		if(!ctx->has_start) {
			LISA_PLY_LOGV(TAG, "play module not start");
		}

#if 1
		// 剩余空间
		int remain_len = ctx->play_cfg.ringbuffer_size - ring_buffer_len(ctx->ringbuf);
		if (len <= remain_len) {
			(void)__arcs_ring_put_if_current(ctx, generation, pcm, len);
		} else {
			int left = len;
			int index = 0;
			while (left > 0) {
				if (ctx->wait_stop ||
					generation != __atomic_load_n(&ctx->generation, __ATOMIC_ACQUIRE) ||
					generation != __atomic_load_n(&ctx->flushed_generation, __ATOMIC_ACQUIRE)) {
					LISA_PLY_LOGW(TAG, "play wait stop, break write data");
					break;
				}
				if (left <= remain_len) {
					(void)__arcs_ring_put_if_current(ctx, generation,
							pcm + index, left);
					break;
				} else {
					if (remain_len >= play_cfg->five_frame_size) {
						(void)__arcs_ring_put_if_current(ctx, generation,
								pcm + index, play_cfg->five_frame_size);
						left -= play_cfg->five_frame_size;
						index += play_cfg->five_frame_size;
					} else if (remain_len >= play_cfg->four_frame_size) {
						(void)__arcs_ring_put_if_current(ctx, generation,
								pcm + index, play_cfg->four_frame_size);
						left -= play_cfg->four_frame_size;
						index += play_cfg->four_frame_size;
					} else if (remain_len >= play_cfg->three_frame_size) {
						(void)__arcs_ring_put_if_current(ctx, generation,
								pcm + index, play_cfg->three_frame_size);
						left -= play_cfg->three_frame_size;
						index += play_cfg->three_frame_size;
					} else if (remain_len >= play_cfg->two_frame_size) {
						(void)__arcs_ring_put_if_current(ctx, generation,
								pcm + index, play_cfg->two_frame_size);
						left -= play_cfg->two_frame_size;
						index += play_cfg->two_frame_size;
					} else if (remain_len >= play_cfg->one_frame_size) {
						(void)__arcs_ring_put_if_current(ctx, generation,
								pcm + index, play_cfg->one_frame_size);
						left -= play_cfg->one_frame_size;
						index += play_cfg->one_frame_size;
					} else {
						lisa_thread_mdelay(10);
					}
				}
				remain_len = ctx->play_cfg.ringbuffer_size - ring_buffer_len(ctx->ringbuf);
			}
		}
#else
		int remain_len = ring_buffer_len(ctx->ringbuf);
		while ((remain_len + len) > ctx->play_cfg.ringbuffer_size) {
			lisa_thread_mdelay(10);
			remain_len = ring_buffer_len(ctx->ringbuf);
		}

		(void)__arcs_ring_put_if_current(ctx, generation, pcm, len);
#endif
	}

	return 0;
}

uint32_t arcs_track_get_generation(struct audio_track_s *h)
{
	platform_track_t *handle = (platform_track_t *)h;
	if (handle == NULL || handle->usr_ctx == NULL) {
		return 0U;
	}
	return __atomic_load_n(&((arcs_track_ctx *)handle->usr_ctx)->generation,
			__ATOMIC_ACQUIRE);
}

int arcs_track_write(struct audio_track_s *h, const uint8_t *pcm, int len)
{
	return arcs_track_write_generation(h, pcm, len,
			arcs_track_get_generation(h));
}

int arcs_track_flush(struct audio_track_s *h)
{
	platform_track_t *handle = (platform_track_t *)h;
	arcs_track_ctx *ctx;
	uint32_t generation;

	if (handle == NULL || handle->usr_ctx == NULL) {
		return -1;
	}
	ctx = (arcs_track_ctx *)handle->usr_ctx;
	if (!ctx->running) {
		return -1;
	}

	/* Writers capture the generation on entry.  Incrementing it first makes
	 * every pre-seek writer stale, including one already waiting for space. */
	generation = __atomic_add_fetch(&ctx->generation, 1U, __ATOMIC_ACQ_REL);
	if (lisa_semaphore_take(ctx->flush_sem, ARCS_TRACK_FLUSH_TIMEOUT_MS) != LISA_OK) {
		LISA_PLY_LOGE(TAG, "wait track flush timeout");
		return -1;
	}
	if (generation !=
		__atomic_load_n(&ctx->flushed_generation, __ATOMIC_ACQUIRE)) {
		return -1;
	}
	return ctx->flush_result;
}

#define ARCS_TRACK_START_10MS_COUNT (300)
int arcs_track_start(struct audio_track_s *h)
{
	if (h) {
		platform_track_t *handle = (platform_track_t *)h;
		arcs_track_ctx *ctx = (arcs_track_ctx *)(handle->usr_ctx);
		if (ctx) {
			int wait_count = 0;
			// 前一个等待停止
			while (ctx->wait_stop && wait_count < ARCS_TRACK_START_10MS_COUNT) {
				LISA_PLY_LOGV(TAG, "wait pre track stop...");
				lisa_thread_mdelay(10);
				wait_count++;
			}

			/* First play, resume, and auto-next do not call track_flush. */
			lisa_mutex_lock(ctx->ring_lock, LISA_OS_WAIT_FOREVER);
			__arcs_arm_fade_in(ctx);
			lisa_mutex_unlock(ctx->ring_lock);
		}
	}
	return 0;
}

int arcs_track_stop(struct audio_track_s *h)
{
	if (h) {
		platform_track_t *handle = (platform_track_t *)h;
		arcs_track_ctx *ctx = (arcs_track_ctx *)(handle->usr_ctx);
		lisa_mutex_lock(ctx->stop_lock, LISA_OS_WAIT_FOREVER);

		if (ctx) {
			if (ctx->wait_stop) {
				LISA_PLY_LOGW(TAG, "track is waiting stop");
			} else {
				// set stop flag
				LISA_PLY_LOGD(TAG, "set wait stop flag...");
				ctx->wait_stop = true;
				if(lisa_semaphore_take(ctx->wait_stop_sem, LISA_OS_WAIT_FOREVER) != LISA_OK) {
					LISA_PLY_LOGE(TAG, "wait stop sem timeout");
				} else {
					LISA_PLY_LOGD(TAG, "track stoped");
				}
			}
		}

		ctx->play_buf_max_size = ctx->play_cfg.play_size;
		lisa_mutex_unlock(ctx->stop_lock);
	}
	return 0;
}

int arcs_track_update_running_config(struct audio_track_s *h, dev_running_config_t *config)
{
	if (h) {
		platform_track_t *handle = (platform_track_t *)h;
		arcs_track_ctx *ctx = (arcs_track_ctx *)(handle->usr_ctx);
		ctx->play_buf_max_size = config->ready_play_max_size;
		ctx->configured_play_buf_max_size = config->ready_play_max_size;
	}
	return 0;
}

void ARCS_platform_track_build(platform_track_t *track)
{
	track->base.init = arcs_track_init;
	track->base.uninit = arcs_track_uninit;
	track->base.write = arcs_track_write;
	track->base.get_generation = arcs_track_get_generation;
	track->base.write_generation = arcs_track_write_generation;
	track->base.start = arcs_track_start;
	track->base.stop = arcs_track_stop;
	track->base.flush = arcs_track_flush;
	track->base.update_running_cfg = arcs_track_update_running_config;
	track->usr_ctx = NULL;
}
