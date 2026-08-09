#ifndef AUDIO_RESAMPLE_H
#define AUDIO_RESAMPLE_H

#include <stdint.h>

typedef struct audio_resampler audio_resampler_t;

/**
 * 创建重采样器
 * 自动选择算法：整数倍 → 零插入+LPF / LPF+抽取；
 * 非整数倍 → 线性插值，可通过 CONFIG_ACMF_RESAMPLE_NON_INTEGER_LPF
 * 启用一阶低通滤波
 */
audio_resampler_t *audio_resample_create(uint32_t in_rate, uint32_t out_rate);

/**
 * 执行重采样（mono int16_t）
 * @return 实际输出样本数；0 表示本次暂未产出输出但内部状态已推进，
 *         负值表示错误
 */
int audio_resample_process(audio_resampler_t *rs,
                           const int16_t *in, int in_samples,
                           int16_t *out, int out_capacity);

/** 查询输出样本数（用于预分配缓冲区） */
int audio_resample_get_out_samples(audio_resampler_t *rs, int in_samples);

/** 销毁重采样器 */
void audio_resample_destroy(audio_resampler_t *rs);

#endif /* AUDIO_RESAMPLE_H */
