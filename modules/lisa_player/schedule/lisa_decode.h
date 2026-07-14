/**
 * @brief Decode模块
 * @version 0.1
 * @date 2022-05-11
 *
 * Copyright (C) 2022 ANHUI LISTENAI Co., LTD All Rights Reserved
 */
#ifndef __LISTENAI_PLAYER_DECODE_H__
#define __LISTENAI_PLAYER_DECODE_H__

#include <stdint.h>
#include <stdbool.h>
#include "flow_base.h"
#include "lisa_track.h"
#include "queue_buffer.h"

#ifndef DECODE_DATA_QUE_COUNT
#define DECODE_DATA_QUE_COUNT (10)
#endif

#ifndef DECODE_DATA_QUE_SIZE
#define DECODE_DATA_QUE_SIZE (64 * 1024)
#endif

#ifndef DECODE_DATA_TD_PRIORITY
#define DECODE_DATA_TD_PRIORITY (LISA_OS_PRIORITY_HIGH)
#endif

#ifndef DECODE_DATA_TD_STACK_SIZE
#define DECODE_DATA_TD_STACK_SIZE (48 * 1024)
#endif

#ifndef DECODE_DATA_YIELD_MAX
#define DECODE_DATA_YIELD_MAX (1)
#endif

typedef struct lisa_decode_t {
	flow_base_t base;
	struct URLContext *m_url_ctx;
	// Track句柄
	ls_track_t *m_track;
	// Lisa Demux句柄
	struct lisa_demux_t *m_lisa_demux;
	// Audio Track Init Flag
	bool m_format_ready;
	// Format
	int format;
	// 需不需要丢掉数据
	bool m_is_need_throw;
	// 丢掉多少毫秒的数据
	int m_throw_time_ms;
	// 需要丢掉的数据长度
	int m_need_throw_len;
	// 已经丢掉的数据长度
	int m_thrown_len;
	// 数据采样率
	uint32_t sample_rate;
	// 数据通道数
	uint8_t channel;
	// 采样深度
	uint8_t bits;
	// 实际解码上下文
	const struct DecodeContext *m_decode_ctx;
	// 实际解码句柄
	void *m_decode_h;
	// 从QueueBuffer中取数据的参数
	que_buf_get_param_t *m_get_param;
	// 缓存块数量
	uint32_t m_dec_count;
	// 解码长度
	uint32_t m_dec_len;
	// 重采样句柄
	struct ResampleContext *m_resample_ctx;
	// 标记重采样初始化完成
	bool m_resample_init;
	// 重采样的数据长度比例
	uint8_t m_resample_multi;
	// 模块事件回调
	flow_evt_callback m_cb;
	// 用户参数
	void *m_arg;
	// Decode Complete Flag
	bool m_complete;
	// Will exit decode
	bool m_will_exit;
	// 设备配置
	struct dev_config_s *m_dev_cfg;
	// 混音或者复制后的数据缓冲区
	int8_t *m_mixer_buf;
	uint32_t m_mixer_buf_size;
	// 重采样后的数据缓冲区
	int8_t *m_resample_buf;
	uint32_t m_resample_buf_size;
} lisa_decode_t;

/**
 * @brief Lisa Decode实例创建
 * @param id 实例ID
 * @param url_ctx URL上下文
 * @param demux	Lisa Demux句柄(需要从Demux获取数据然后Decode)
 * @param format 探测格式
 * @param throw_time_ms 丢掉数据时间
 * @param track Track句柄
 * @param cb 事件回调函数
 * @param quebuf_mem 队列缓存内存
 * @param task_mem 线程内存
 * @param quebuf_param 解码使用的预申请内存参数
 * @param arg 用户参数
 * @return Lias Decode句柄
 */
lisa_decode_t *lisa_decode_create(int id,
								struct URLContext *url_ctx,
								struct lisa_demux_t *demux,
								int format,
								int throw_time_ms,
								ls_track_t *track,
								flow_evt_callback cb,
								void *quebuf_mem,
								void *task_mem,
								que_buf_get_param_t *quebuf_param,
								void *arg);

/**
 * @brief Lisa Decode销毁
 * @param h Lisa Decode句柄
 */
void lisa_decode_destory(lisa_decode_t *h);

/**
 * @brief 停止数据解析
 * @param h Lisa Decode句柄
 */
int lisa_decode_stop_decode(lisa_decode_t *h);

/**
 * @brief 退出数据链路
 * @param h Lisa Decode句柄
 */
int lisa_decode_exit_data_link(lisa_decode_t *h);

#endif