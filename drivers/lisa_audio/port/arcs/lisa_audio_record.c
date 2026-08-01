/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "lisa_audio_record"

#include <string.h>
#include "lisa_audio_internal.h"
#include "audio_adc_init.h"
#include "lisa_log.h"
#include "lisa_mem.h"
#include "Driver_ADC_PDM.h"
#include "Driver_Common.h"
#include "dma.h"
#include "cache.h"
#include "systick.h"

/* Must be defined in lisa_audio_arcs.c */
extern int audio_submit_event_from_isr(internal_audio_event_t *event);

/* DMA 通道定义 (通过 Kconfig 配置) */
#define GPDMA_ADC0_CHN  CONFIG_LISA_AUDIO_RECORD_DMA_CHN_LEFT
#define GPDMA_ADC1_CHN  CONFIG_LISA_AUDIO_RECORD_DMA_CHN_RIGHT

/* 前向声明 */
static void record_event_callback(uint32_t event, uint32_t user);

#define RECORD_SAMPLE_BITS 16
#define RECORD_CALLBACK_IDLE_TIMEOUT_MS 100U

/* ===== 辅助函数 ===== */

static inline uint32_t channel_to_bitmap(lisa_audio_channel_t channels)
{
    return (uint32_t)channels;
}

static inline uint8_t channel_count(lisa_audio_channel_t channels)
{
    if (channels == LISA_AUDIO_CH_STEREO) return 2;
    return 1;
}

static bool record_callback_enter(lisa_audio_record_priv_t *priv)
{
    UBaseType_t status = taskENTER_CRITICAL_FROM_ISR();
    priv->callback_inflight++;
    bool enabled = priv->callback_enabled;
    taskEXIT_CRITICAL_FROM_ISR(status);
    return enabled;
}

static void record_callback_exit(lisa_audio_record_priv_t *priv)
{
    UBaseType_t status = taskENTER_CRITICAL_FROM_ISR();
    if (priv->callback_inflight > 0U) {
        priv->callback_inflight--;
    }
    taskEXIT_CRITICAL_FROM_ISR(status);
}

static int record_callback_wait_idle(lisa_audio_record_priv_t *priv)
{
    TickType_t start = xTaskGetTickCount();
    TickType_t timeout = pdMS_TO_TICKS(RECORD_CALLBACK_IDLE_TIMEOUT_MS);

    while (priv->callback_inflight != 0U) {
        if ((xTaskGetTickCount() - start) >= timeout) {
            LOGE("Timed out waiting for record callback: inflight=%u",
                 priv->callback_inflight);
            return LISA_DEVICE_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
    return LISA_DEVICE_OK;
}

static int record_stop_dma_and_wait(lisa_audio_record_priv_t *priv)
{
    int ret = record_callback_wait_idle(priv);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    if (priv->dma_active && !priv->adc_initialized) {
        LOGE("Record DMA is active without an initialized ADC");
        return LISA_DEVICE_ERR_IO;
    }

    if (priv->dma_active) {
        ret = ADC_PDM_Abort(priv->hdrv,
                            channel_to_bitmap(priv->config.format.channels));
        if (ret != CSK_DRIVER_OK) {
            LOGE("ADC_PDM_Abort failed: %d", ret);
            return LISA_DEVICE_ERR_IO;
        }

        taskENTER_CRITICAL();
        priv->dma_active = false;
        taskEXIT_CRITICAL();
    }

    return record_callback_wait_idle(priv);
}

/* ADC 采样率转换（仅支持 8K/16K/48K） */
static uint32_t record_sample_rate_to_ctrl(lisa_audio_rate_t rate)
{
    switch (rate) {
    case LISA_AUDIO_RATE_8K:  return CSK_ADCPDM_SR_8KHZ;
    case LISA_AUDIO_RATE_16K: return CSK_ADCPDM_SR_16KHZ;
    case LISA_AUDIO_RATE_48K: return CSK_ADCPDM_SR_48KHZ;
    /* 不支持的采样率映射到 16K */
    default:
        LOGW("Record unsupported rate %d, fallback to 16K", rate);
        return CSK_ADCPDM_SR_16KHZ;
    }
}

static uint32_t record_get_osr_for_rate(lisa_audio_rate_t rate)
{
    /* SR * OSR 必须是 4M 或 12M */
    switch (rate) {
    case LISA_AUDIO_RATE_8K:
        /* 8000 * 500 = 4M */
        return CSK_ADCPDM_OSR_500;
    case LISA_AUDIO_RATE_16K:
    case LISA_AUDIO_RATE_24K:
        /* 16000 * 250 = 4M, 24000 * 250 = 6M */
        return CSK_ADCPDM_OSR_250;
    case LISA_AUDIO_RATE_48K:
        /* 48000 * 250 = 12M */
        return CSK_ADCPDM_OSR_250;
    default:
        /* 默认使用 OSR_250 */
        return CSK_ADCPDM_OSR_250;
    }
}

static int record_clamp_gain_db(int gain_db, int min_db, int max_db)
{
    if (gain_db < min_db) {
        return min_db;
    }
    if (gain_db > max_db) {
        return max_db;
    }
    return gain_db;
}

static uint32_t record_analog_gain_val(int8_t gain_db)
{
    return ADC_PDM_GAIN_A_VAL(record_clamp_gain_db(gain_db,
                                                   ADC_PDM_GAIN_A_MIN_DB,
                                                   ADC_PDM_GAIN_A_MAX_DB));
}

static uint32_t record_digital_gain_val(int8_t gain_db)
{
    return ADC_PDM_GAIN_D_VAL(record_clamp_gain_db(gain_db,
                                                   ADC_PDM_GAIN_D_MIN_DB,
                                                   ADC_PDM_GAIN_D_MAX_DB));
}

static int record_apply_uniform_gain(lisa_audio_record_priv_t *priv, const lisa_audio_gain_t *gain)
{
    uint32_t gain_a = 0;
    uint32_t gain_d = 0;
    uint32_t vol_flag = 0;
    lisa_audio_channel_t channels = priv->config.format.channels;

    if (channels & LISA_AUDIO_CH_LEFT) {
        gain_a |= record_analog_gain_val(gain->analog_gain);
        gain_d |= record_digital_gain_val(gain->digital_gain);
        vol_flag |= ADC_PDM_VOL_FLAG_A_LEFT | ADC_PDM_VOL_FLAG_D_LEFT;
    }
    if (channels & LISA_AUDIO_CH_RIGHT) {
        gain_a |= record_analog_gain_val(gain->analog_gain) << 16;
        gain_d |= record_digital_gain_val(gain->digital_gain) << 16;
        vol_flag |= ADC_PDM_VOL_FLAG_A_RIGHT | ADC_PDM_VOL_FLAG_D_RIGHT;
    }

    return ADC_PDM_SetVolume(priv->hdrv, gain_a, gain_d, vol_flag);
}

static int record_apply_channel_gain(lisa_audio_record_priv_t *priv,
                                     const lisa_audio_record_channel_gain_t *gain)
{
    uint32_t gain_a = record_analog_gain_val(gain->left.analog_gain) |
                      (record_analog_gain_val(gain->right.analog_gain) << 16);
    uint32_t gain_d = record_digital_gain_val(gain->left.digital_gain) |
                      (record_digital_gain_val(gain->right.digital_gain) << 16);
    uint32_t vol_flag = ADC_PDM_VOL_FLAG_A_LEFT | ADC_PDM_VOL_FLAG_A_RIGHT |
                        ADC_PDM_VOL_FLAG_D_LEFT | ADC_PDM_VOL_FLAG_D_RIGHT;

    return ADC_PDM_SetVolume(priv->hdrv, gain_a, gain_d, vol_flag);
}

static void record_release_buffers(lisa_audio_record_priv_t *priv)
{
    if (priv == NULL || priv->buffers == NULL) {
        return;
    }

    /* Callers must stop DMA and drain callbacks before releasing buffers. */

    for (int i = 0; i < priv->buffer_count; i++) {
        if (priv->buffers[i] != NULL) {
            lisa_mem_free(priv->buffers[i]);
        }
    }
    lisa_mem_free(priv->buffers);
    priv->buffers = NULL;
}

static int record_cleanup_failed_operation(lisa_audio_record_priv_t *priv)
{
    taskENTER_CRITICAL();
    priv->callback_enabled = false;
    priv->is_running = false;
    taskEXIT_CRITICAL();

    int stop_ret = record_stop_dma_and_wait(priv);
    if (stop_ret != LISA_DEVICE_OK) {
        /* DMA ownership is still uncertain.  Keep the buffers attached to the
         * instance so a later STOP/deinit can retry without risking a UAF. */
        priv->status = LISA_AUDIO_STATUS_ERROR;
        LOGE("Record cleanup deferred after stop failure: %d", stop_ret);
        return stop_ret;
    }

    record_release_buffers(priv);
    priv->status = LISA_AUDIO_STATUS_IDLE;
    return LISA_DEVICE_OK;
}

/* ===== Record 事件回调 ===== */

#ifndef DMA_CHANNEL_ANY
#define DMA_CHANNEL_ANY (0xFF)
#endif

static void record_event_callback(uint32_t event, uint32_t user)
{
    lisa_audio_record_priv_t *priv = (lisa_audio_record_priv_t *)user;
    int32_t ret;
    int submit_ret = -1;

    if (priv == NULL) {
        return;
    }

    if (!record_callback_enter(priv)) {
        record_callback_exit(priv);
        return;
    }

    if (priv->buffers == NULL) {
        goto exit;
    }

    if (event & (CSK_ADCPDM_EVENT_RECEIVE_COMPLETE | CSK_ADCPDM_EVENT_BLOCK_COMPLETE)) {
        bool transfer_complete = (event & CSK_ADCPDM_EVENT_RECEIVE_COMPLETE) != 0U;
        /* 获取已完成的缓冲区 */
        void *completed_buf = priv->buffers[priv->current_index];

        /* Invalidate cache to ensure CPU reads fresh data from DMA */
        dcache_invalidate_range((uint32_t)completed_buf, (uint32_t)completed_buf + priv->buffer_size);

        /* 先尝试提交事件，只有成功时才更新索引，避免数据错乱 */
        
        if (priv->is_running) {
            internal_audio_event_t new_event = {
                .type = AUDIO_EVENT_TYPE_RECORD,
                .buffer = completed_buf,
                .samples = priv->buffer_samples,
                .timestamp = SysTimeMsGet() * 1000000ULL,
            };
            submit_ret = audio_submit_event_from_isr(&new_event);
        }

        /* DMA completion order advances even when the dispatcher drops a
         * frame; keeping the old index would identify the next PiPo buffer as
         * the wrong allocation. */
        if (++priv->current_index >= priv->buffer_count) {
            priv->current_index = 0;
        }
        if (submit_ret != 0 && priv->is_running) {
            LOGW("Event submit failed, dropped buffer before index %d",
                 priv->current_index);
        }

        /* 计算下一个用于 DMA 的 buffer 索引 */
        int next_index = priv->current_index;
        if (++next_index >= priv->buffer_count) {
            next_index = 0;
        }

        uint32_t dev_bitmap = channel_to_bitmap(priv->config.format.channels);
        void *next_buffer = NULL;
        UBaseType_t critical_status = taskENTER_CRITICAL_FROM_ISR();
        bool can_resubmit = priv->callback_enabled && priv->is_running &&
                            priv->adc_initialized && priv->buffers != NULL;
        if (can_resubmit) {
            next_buffer = priv->buffers[next_index];
        }
        taskEXIT_CRITICAL_FROM_ISR(critical_status);

        if (can_resubmit) {
#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
            /* PiPo 模式 */
            ret = ADC_PDM_Receive_PiPo(priv->hdrv,
                                 &(PIPO_IN_BLOCK){
                                     .sample_data = next_buffer,
                                     .sample_cnt = priv->buffer_samples,
                                     .flags = 0
                                 },
                                 &(uint8_t){1},
                                 dev_bitmap,
                                 ADC_PDM_RX_FLAG_START_NOW);
#else
            /* 标准模式 */
            ret = ADC_PDM_Receive(priv->hdrv,
                           next_buffer,
                           priv->buffer_samples,
                           dev_bitmap,
                           ADC_PDM_RX_FLAG_START_NOW);
#endif
        }

        if (can_resubmit && ret != CSK_DRIVER_OK) {
            CLOG("record_event_callback ADC_PDM_Receive ret:%d", ret);
        }

        if (transfer_complete && (!can_resubmit || ret != CSK_DRIVER_OK)) {
            critical_status = taskENTER_CRITICAL_FROM_ISR();
            priv->dma_active = false;
            taskEXIT_CRITICAL_FROM_ISR(critical_status);
        }
    }

    if (event & CSK_ADCPDM_EVENT_RX_FIFO_FULL) {
        LOGW("Record FIFO full");
    }

    if (event & CSK_ADCPDM_EVENT_RX_FIFO_OVERRUN) {
        LOGE("Record FIFO overrun");
    }

exit:
    record_callback_exit(priv);
}

/* ===== Record API 实现 ===== */

static int arcs_audio_record_config_impl(lisa_audio_record_priv_t *priv,
                                         const lisa_audio_record_config_t *config,
                                         bool restore_on_error)
{
    int ret = 0;
    lisa_audio_record_config_t old_config = priv->config;
    bool restore_old = restore_on_error && priv->adc_initialized;

    if (!config) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* Configuration is a pre-start operation.  Refuse to tear down an active
     * stream here; callers must stop it first so a failed reconfiguration
     * cannot leave the previous capture state partially reconstructed. */
    if (priv->status != LISA_AUDIO_STATUS_IDLE || priv->is_running) {
        LOGE("Cannot reconfigure record while active");
        return LISA_DEVICE_ERR_INVALID;
    }

    /* Reconfiguration can race the ADC completion callback.  Stop the DMA
     * stream and drain callbacks before uninitializing the driver or touching
     * buffers owned by the previous configuration. */
    taskENTER_CRITICAL();
    priv->callback_enabled = false;
    priv->is_running = false;
    taskEXIT_CRITICAL();

    ret = record_stop_dma_and_wait(priv);
    if (ret != LISA_DEVICE_OK) {
        priv->status = LISA_AUDIO_STATUS_ERROR;
        return ret;
    }
    record_release_buffers(priv);
    priv->status = LISA_AUDIO_STATUS_IDLE;

    memcpy(&priv->config, config, sizeof(lisa_audio_record_config_t));

    /* 配置 DMA 通道 */
    ADC_PDM_DMA_CHS dmach = {
        .dma_ch_in_left = DMA_CHANNEL_ANY,
        .dma_ch_in_right = DMA_CHANNEL_ANY
    };

    if (config->format.channels & LISA_AUDIO_CH_LEFT) {
        dmach.dma_ch_in_left = GPDMA_ADC0_CHN;
    }
    if (config->format.channels & LISA_AUDIO_CH_RIGHT) {
        dmach.dma_ch_in_right = GPDMA_ADC1_CHN;
    }

    /* 初始化 ADC 驱动 */
    uint32_t flags = ADC_PDM_BMP_FLAG_USE_16BITS | channel_to_bitmap(config->format.channels);
    #if CONFIG_LISA_AUDIO_RECORD_USE_DMIC
    flags |= ADC_PDM_BMP_FLAG_USE_PDM;
    #endif

    if (priv->adc_initialized) {
        ADC_PDM_Uninitialize(priv->hdrv);
        priv->adc_initialized = false;
    }

    ret = ADC_PDM_Initialize(priv->hdrv,
                             record_event_callback,
                             (uint32_t)priv,
                             flags,
                             &dmach);
    if (ret != 0) {
        LOGE("ADC_PDM_Initialize failed: %d", ret);
        goto exit;
    }

    priv->adc_initialized = true;

    ret = ADC_PDM_PowerControl(priv->hdrv, CSK_POWER_FULL);
    if (ret != 0) {
        LOGE("ADC_PDM_PowerControl failed: %d", ret);
        goto exit;
    }

    /* 采样率和 OSR */
    uint32_t sr_ctrl = record_sample_rate_to_ctrl(config->format.sample_rate);
    uint32_t osr_ctrl = record_get_osr_for_rate(config->format.sample_rate);
    ret = ADC_PDM_Control(priv->hdrv, sr_ctrl | osr_ctrl, 0);
    if (ret != 0) {
        LOGE("ADC_PDM_Control SR/OSR failed: %d", ret);
        goto exit;
    }

    uint32_t rxcfg = (config->format.channels == LISA_AUDIO_CH_STEREO) ?
                     CSK_ADCPDM_RXCFG_MIXED : CSK_ADCPDM_RXCFG_SEPA;
    ret = ADC_PDM_Control(priv->hdrv, rxcfg, 0);
    if (ret != 0) {
        LOGE("ADC_PDM_Control RXCFG failed: %d", ret);
        goto exit;
    }

    /* HPF 配置 */
    if (config->enable_hpf) {
        ret = ADC_PDM_Control(priv->hdrv,
                              CSK_ADCPDM_HPF_SET,
                              CSK_ADCPDM_ARG_HPF1_EN | CSK_ADCPDM_ARG_HPF2_EN | CSK_ADCPDM_ARG_HPF2_CUT(3));
        if (ret != 0) {
            LOGE("ADC_PDM_Control HPF failed: %d", ret);
            goto exit;
        }
    }

    /* PGA 输入模式 */
    uint32_t pga_mode;
    if (config->differential_input) {
        pga_mode = (CSK_ADCPDM_ARG_LPGA_INPUT_DIFFER | CSK_ADCPDM_ARG_RPGA_INPUT_DIFFER);
    } else {
        pga_mode = (CSK_ADCPDM_ARG_LPGA_INPUT_SINGLE | CSK_ADCPDM_ARG_RPGA_INPUT_SINGLE);
    }

    ret = ADC_PDM_Control(priv->hdrv, CSK_ADCPDM_PGA_INPUT_SET, pga_mode);
    if (ret != 0) {
        LOGE("ADC_PDM_Control PGA failed: %d", ret);
        goto exit;
    }

    ret = record_apply_uniform_gain(priv, &config->gain);
    if (ret != 0) {
        LOGE("ADC_PDM_SetVolume failed: %d", ret);
        goto exit;
    }

    /* Unmute configured channels */
    uint32_t mute_channels = channel_to_bitmap(config->format.channels);

    ret = ADC_PDM_SetMute(priv->hdrv, 0, mute_channels);
    if (ret != 0) {
        LOGE("ADC_PDM_SetMute failed: %d", ret);
        ret = LISA_DEVICE_ERR_INIT_FAIL;
        goto exit;
    }

    priv->current_index = 0;
    priv->status = LISA_AUDIO_STATUS_IDLE;

    LOGI("Record configured: rate=%d, gain=%d/%d dB",
         config->format.sample_rate,
         config->gain.analog_gain,
         config->gain.digital_gain);

exit:
    if (ret != 0) {
        int cleanup_ret = record_cleanup_failed_operation(priv);
        if (cleanup_ret != LISA_DEVICE_OK) {
            return cleanup_ret;
        }
        if (priv->adc_initialized) {
            ADC_PDM_PowerControl(priv->hdrv, CSK_POWER_OFF);
            ADC_PDM_Uninitialize(priv->hdrv);
            priv->adc_initialized = false;
        }

        if (restore_old) {
            int restore_ret = arcs_audio_record_config_impl(priv, &old_config, false);
            if (restore_ret != LISA_DEVICE_OK) {
                LOGE("Failed to restore previous record config: %d", restore_ret);
            }
        }
    }
    return ret;
}

int arcs_audio_record_config(lisa_audio_record_priv_t *priv,
                             const lisa_audio_record_config_t *config)
{
    if (!priv || !config) {
        return LISA_DEVICE_ERR_INVALID;
    }
    return arcs_audio_record_config_impl(priv, config, true);
}

static int record_start_locked(lisa_audio_record_priv_t *priv)
{
    int ret = LISA_DEVICE_OK;

    if (priv->status == LISA_AUDIO_STATUS_ERROR) {
        LOGE("Record cleanup is pending; stop before restarting");
        return LISA_DEVICE_ERR_BUSY;
    }

    if (!priv->is_running) {
        priv->buffer_count = CONFIG_LISA_AUDIO_RECORD_BUFFER_COUNT;
        priv->buffer_samples = CONFIG_LISA_AUDIO_RECORD_BUFFER_SAMPLES * channel_count(priv->config.format.channels);
        priv->buffer_size = priv->buffer_samples * (RECORD_SAMPLE_BITS / 8);

        if (!priv->buffers) {
            priv->buffers = lisa_mem_calloc(priv->buffer_count,
                                            sizeof(void *));
            if (!priv->buffers) {
                LOGE("Failed to allocate buffer array, size: %d", sizeof(void *) * priv->buffer_count);
                return LISA_DEVICE_ERR_NO_MEM;
            }

            for (int i = 0; i < priv->buffer_count; i++) {
                priv->buffers[i] = lisa_mem_align_alloc(32, priv->buffer_size);
                if (!priv->buffers[i]) {
                    LOGE("Failed to allocate buffer %d", i);
                    record_release_buffers(priv);
                    return LISA_DEVICE_ERR_NO_MEM;
                }
            }
        }

        priv->current_index = 0;

        uint32_t dev_bitmap = channel_to_bitmap(priv->config.format.channels);

        taskENTER_CRITICAL();
        priv->is_running = true;
        priv->callback_enabled = true;
        priv->dma_active = true;
        taskEXIT_CRITICAL();

        #ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
        /* PiPo 双缓冲启动 */
        ret = ADC_PDM_Receive_PiPo(priv->hdrv, (PIPO_IN_BLOCK[]){
            { .sample_data = priv->buffers[0], .sample_cnt = priv->buffer_samples, .flags = 0 },
            { .sample_data = priv->buffers[1], .sample_cnt = priv->buffer_samples, .flags = 0 },
        }, &(uint8_t){2}, dev_bitmap, ADC_PDM_RX_FLAG_START_NOW);
        #else
        /* 标准单缓冲启动 */
        ret = ADC_PDM_Receive(priv->hdrv,
                                priv->buffers[0],
                                priv->buffer_samples,
                                dev_bitmap,
                                ADC_PDM_RX_FLAG_START_NOW);
        #endif

        if (ret == 0) {
            priv->status = LISA_AUDIO_STATUS_RUNNING;
            LOGI("Record started");
        } else {
            LOGE("ADC_PDM_Receive failed: %d", ret);
            taskENTER_CRITICAL();
            priv->dma_active = false;
            taskEXIT_CRITICAL();
            int cleanup_ret = record_cleanup_failed_operation(priv);
            return cleanup_ret == LISA_DEVICE_OK
                       ? LISA_DEVICE_ERR_IO
                       : cleanup_ret;
        }
    }

    return ret;
}

static int record_stop_locked(lisa_audio_record_priv_t *priv)
{
    /* The ADC callback runs in interrupt context and contributes to
     * callback_inflight.  A synchronous stop there cannot wait for itself,
     * and must not release DMA buffers until the callback has returned. */
    if (xPortIsInsideInterrupt() == pdTRUE) {
        LOGW("Record stop requested from ADC callback; retry from task context");
        return LISA_DEVICE_ERR_BUSY;
    }

    taskENTER_CRITICAL();
    priv->callback_enabled = false;
    priv->is_running = false;
    taskEXIT_CRITICAL();

    int ret = record_stop_dma_and_wait(priv);
    if (ret != LISA_DEVICE_OK) {
        priv->status = LISA_AUDIO_STATUS_ERROR;
        return ret;
    }
    priv->status = LISA_AUDIO_STATUS_IDLE;

    record_release_buffers(priv);
    return LISA_DEVICE_OK;
}

int arcs_audio_record_control(lisa_audio_record_priv_t *priv, uint32_t cmd, void *arg)
{
    int ret = 0;

    switch (cmd) {
    case LISA_AUDIO_IOCTL_RECORD_START:
        ret = record_start_locked(priv);
        break;

    case LISA_AUDIO_IOCTL_RECORD_STOP:
        ret = record_stop_locked(priv);
        break;

    case LISA_AUDIO_IOCTL_RECORD_PAUSE:
        if (priv->is_running) {
            priv->is_running = false;
            ADC_PDM_Disable(priv->hdrv, channel_to_bitmap(priv->config.format.channels));
            priv->status = LISA_AUDIO_STATUS_PAUSED;
            LOGI("Record paused");
        }
        break;

    case LISA_AUDIO_IOCTL_RECORD_RESUME:
        if (!priv->is_running && priv->status == LISA_AUDIO_STATUS_PAUSED) {
            priv->is_running = true;
            ADC_PDM_Enable(priv->hdrv, channel_to_bitmap(priv->config.format.channels));
            priv->status = LISA_AUDIO_STATUS_RUNNING;
            LOGI("Record resumed");
        }
        break;

    case LISA_AUDIO_IOCTL_RECORD_RESET:
        LOGI("Record queue reset");
        break;

    case LISA_AUDIO_IOCTL_RECORD_SET_GAIN:
        if (arg) {
            lisa_audio_gain_t *gain = (lisa_audio_gain_t *)arg;

            ret = record_apply_uniform_gain(priv, gain);
            LOGI("Record gain set: %d/%d dB", gain->analog_gain, gain->digital_gain);
        }
        break;

    case LISA_AUDIO_IOCTL_RECORD_SET_CHANNEL_GAIN:
        if (arg) {
            lisa_audio_record_channel_gain_t *gain = (lisa_audio_record_channel_gain_t *)arg;

            ret = record_apply_channel_gain(priv, gain);
            LOGI("Record channel gain set: L=%d/%d dB, R=%d/%d dB",
                 gain->left.analog_gain,
                 gain->left.digital_gain,
                 gain->right.analog_gain,
                 gain->right.digital_gain);
        } else {
            ret = LISA_DEVICE_ERR_INVALID;
        }
        break;

    case LISA_AUDIO_IOCTL_RECORD_GET_STATUS:
        if (arg) {
            *(lisa_audio_status_t *)arg = priv->status;
        }
        break;

    default:
        ret = LISA_DEVICE_ERR_NOT_SUPPORT;
        break;
    }

    return ret;
}

int arcs_audio_record_init(lisa_audio_record_priv_t *priv)
{
    memset(priv, 0, sizeof(lisa_audio_record_priv_t));

    audio_adc_platform_init();

    priv->hdrv = ADC_PDM01();
    priv->status = LISA_AUDIO_STATUS_IDLE;
    priv->is_running = false;

    priv->initialized = true;

    LOGI("LISA Audio Record initialized");

    return LISA_DEVICE_OK;
}

int arcs_audio_record_deinit(lisa_audio_record_priv_t *priv)
{
    if (priv == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }
    if (!priv->initialized) {
        return LISA_DEVICE_OK;
    }

    /* 停止采集并释放运行期 buffer。record_stop_locked 仅在 DMA 实际持有
     * buffer 时 Abort，随后释放 buffers 数组与各 buffer。 */
    int ret = record_stop_locked(priv);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    /* 关闭 ADC PDM：先 PowerControl(OFF) 再 Uninitialize，使硬件回到上电初始态 */
    if (priv->hdrv) {
        ADC_PDM_PowerControl(priv->hdrv, CSK_POWER_OFF);
        ADC_PDM_Uninitialize(priv->hdrv);
    }

    priv->status = LISA_AUDIO_STATUS_IDLE;
    priv->is_running = false;
    priv->adc_initialized = false;
    priv->initialized = false;

    LOGI("LISA Audio Record deinitialized");

    return LISA_DEVICE_OK;
}
