/**
 * @brief Play模块
 * @version 0.1
 * @date 2022-05-11
 *
 * Copyright (C) 2022 ANHUI LISTENAI Co., LTD All Rights Reserved
 */
#ifndef __LISTENAI_PLAYER_PLAY_H__
#define __LISTENAI_PLAYER_PLAY_H__

#include <stdint.h>
#include <stdbool.h>
#include "flow_base.h"
#include "lisa_track.h"
#include "queue_buffer.h"

// TODO 精度后期判断
#define PLAY_DATA_LEN_UNIT uint32_t

#ifndef PLAY_DATA_TD_PRIORITY
#define PLAY_DATA_TD_PRIORITY (LISA_OS_PRIORITY_HIGH)
#endif

#ifndef PLAY_DATA_TD_STACK_SIZE
#define PLAY_DATA_TD_STACK_SIZE (4 * 1024)
#endif

#ifndef PLAY_DATA_YIELD_MAX
#define PLAY_DATA_YIELD_MAX (FLOW_YIELD_MAX_COUNT)
#endif

#ifndef PLAY_DATA_PRIORITY_MIN_SIZE
#define PLAY_DATA_PRIORITY_MIN_SIZE (2)
#endif

typedef struct lisa_play_t {
	flow_base_t base;
	// Track句柄
	ls_track_t *m_track;
	// Lisa Decode句柄
	struct lisa_decode_t *m_lisa_decode;
	// Track ID
	uint32_t m_track_id;
	// 已经处理的数据
	PLAY_DATA_LEN_UNIT proc_len;
	// 模块事件回调
	flow_evt_callback m_cb;
	// 用户参数
	void *m_arg;
	// 播放帧数
	bool m_first_pause;
	/** play线程开始执行信号量 */
	struct lisa_semaphore_t *m_thread_start_sem;
	bool m_first_data_hook;
	// Play Complete Flag
	bool m_complete;
	// 从QueueBuffer中取数据的参数
	que_buf_get_param_t m_get_param;
} lisa_play_t;

/**
 * @brief Lisa Play实例创建
 * @param id 实例ID
 * @param demux	Lisa Decode句柄(需要从Decode获取数据然后Play)
 * @param format 格式
 * @param track Track句柄
 * @param cb 模块事件回调函数
 * @param arg 用户参数
 * @return LiasPlay句柄
 */
lisa_play_t *lisa_play_create(int id,
								struct lisa_decode_t *decode,
								int format,
								ls_track_t *track,
								flow_evt_callback cb,
								void *task_mem,
								void *arg);

/**
 * @brief Lisa Play销毁
 * @param h Lisa Play句柄
 */
void lisa_play_destory(lisa_play_t *h);

/**
 * @brief 获取已经播放的长度
 * @param h Lisa Play句柄
 * @return 播放时长
 */
uint32_t lisa_play_get_play_ms(lisa_play_t *h);

/**
 * @brief 清除缓存的数据
 * @param h Lisa Play句柄
 * @return uint32_t
 */
uint32_t lisa_play_clear_data(lisa_play_t *h);

/**
 * @brief 等待play线程开始执行成功, 否则阻塞
 * @param h	Lisa Play句柄
 * @return 0 线程开始执行成功
 * @return -1 线程开始执行失败
 */
int lisa_play_wait_thread_start(lisa_play_t *h);

#endif