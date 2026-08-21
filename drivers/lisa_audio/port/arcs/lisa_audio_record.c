/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "lisa_audio_record"

#include <string.h>
#include "lisa_audio_internal.h"
#include "lisa_audio_completion.h"
#include "audio_adc_init.h"
#include "lisa_log.h"
#include "lisa_mem.h"
#include "Driver_ADC_PDM.h"
#include "Driver_Common.h"
#include "dma.h"
#include "cache.h"
#include "systick.h"
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
#include "lisa_audio_diag.h"
#endif

/* DMA 通道定义 (通过 Kconfig 配置) */
#define GPDMA_ADC0_CHN  CONFIG_LISA_AUDIO_RECORD_DMA_CHN_LEFT
#define GPDMA_ADC1_CHN  CONFIG_LISA_AUDIO_RECORD_DMA_CHN_RIGHT

/* 前向声明 */
static void record_event_callback(uint32_t event, uint32_t user);
static void record_release_allocated_pool(lisa_audio_record_priv_t *priv);

#define RECORD_SAMPLE_BITS 16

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

static uint32_t record_required_buffer_size(
    const lisa_audio_record_config_t *config)
{
    return CONFIG_LISA_AUDIO_RECORD_BUFFER_SAMPLES *
           channel_count(config->format.channels) * (RECORD_SAMPLE_BITS / 8);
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

static int record_apply_channel_gain(
    lisa_audio_record_priv_t *priv,
    const lisa_audio_record_channel_gain_t *gain)
{
    if (priv == NULL || gain == NULL) {
        return LISA_DEVICE_ERR_INVALID;
    }

    uint32_t gain_a = 0;
    uint32_t gain_d = 0;
    uint32_t vol_flag = 0;
    lisa_audio_channel_t channels = priv->config.format.channels;

    if (channels & LISA_AUDIO_CH_LEFT) {
        gain_a |= ADC_PDM_GAIN_A_VAL(gain->left.analog_gain);
        gain_d |= ADC_PDM_GAIN_D_VAL(gain->left.digital_gain);
        vol_flag |= ADC_PDM_VOL_FLAG_A_LEFT | ADC_PDM_VOL_FLAG_D_LEFT;
    }
    if (channels & LISA_AUDIO_CH_RIGHT) {
        gain_a |= ADC_PDM_GAIN_A_VAL(gain->right.analog_gain) << 16;
        gain_d |= ADC_PDM_GAIN_D_VAL(gain->right.digital_gain) << 16;
        vol_flag |= ADC_PDM_VOL_FLAG_A_RIGHT | ADC_PDM_VOL_FLAG_D_RIGHT;
    }

    if (vol_flag == 0) {
        return LISA_DEVICE_ERR_INVALID;
    }

    return ADC_PDM_SetVolume(priv->hdrv, gain_a, gain_d, vol_flag);
}

/* ===== Record 事件回调 ===== */

#ifndef DMA_CHANNEL_ANY
#define DMA_CHANNEL_ANY (0xFF)
#endif

static uint8_t record_queue_depth(UBaseType_t depth)
{
    return depth > UINT8_MAX ? UINT8_MAX : (uint8_t)depth;
}

static void record_capture_ownership_from_isr(
    lisa_audio_record_priv_t *priv, lisa_audio_ownership_site_t site,
    void *completed, void *replacement, uint32_t event)
{
    (void)lisa_audio_ownership_diag_capture(
        &priv->ownership_diag, site, &priv->buffer_owner,
        completed, replacement, event,
        audio_event_queue_depth_from_isr(AUDIO_EVENT_TYPE_RECORD),
        record_queue_depth(
            uxQueueMessagesWaitingFromISR(priv->record_free_queue)));
}

static void record_capture_ownership(
    lisa_audio_record_priv_t *priv, lisa_audio_ownership_site_t site,
    void *completed, void *replacement)
{
    (void)lisa_audio_ownership_diag_capture(
        &priv->ownership_diag, site, &priv->buffer_owner,
        completed, replacement, 0,
        0, record_queue_depth(
               uxQueueMessagesWaiting(priv->record_free_queue)));
}

static bool record_return_free_from_isr(lisa_audio_record_priv_t *priv,
                                        void *buffer,
                                        uint32_t event,
                                        BaseType_t *yield)
{
    if (!lisa_audio_buffer_transition(&priv->buffer_owner, buffer,
                                      LISA_AUDIO_BUFFER_READY,
                                      LISA_AUDIO_BUFFER_FREE)) {
        RECORD_DIAG_STATE_ERROR(priv);
        record_capture_ownership_from_isr(
            priv, LISA_AUDIO_OWNERSHIP_RETURN_STATE, buffer, NULL, event);
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
        return false;
    }
    if (xQueueSendToBackFromISR(priv->record_free_queue, &buffer, yield) != pdPASS) {
        RECORD_DIAG_STATE_ERROR(priv);
        record_capture_ownership_from_isr(
            priv, LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
            buffer, NULL, event);
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
        return false;
    }
    return true;
}

static void record_event_callback(uint32_t event, uint32_t user)
{
    lisa_audio_record_priv_t *priv = (lisa_audio_record_priv_t *)user;
    BaseType_t yield = pdFALSE;
    const uint64_t completion_timestamp = lisa_audio_timestamp_us();
    uint32_t completed_samples = priv->buffer_samples;

    if (event & (CSK_ADCPDM_EVENT_RECEIVE_COMPLETE | CSK_ADCPDM_EVENT_BLOCK_COMPLETE)) {
        uint32_t dev_bitmap = channel_to_bitmap(priv->config.format.channels);
        void *completed_buf = NULL;
        void *replacement = NULL;
        bool short_block = false;
        bool completion_ambiguous = false;
#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
        completion_ambiguous =
            (event & CSK_ADCPDM_EVENT_RX_PING_DONE) != 0u &&
            (event & CSK_ADCPDM_EVENT_RX_PONG_DONE) != 0u;
#endif
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        uint8_t diag_flags = 0;
        if (completion_ambiguous) {
            diag_flags |= LISA_AUDIO_DIAG_FLAG_BOTH_DONE;
        }
        uintptr_t diag_reported_addr = 0u;
        int32_t diag_xfer_ret = 1;
#endif
#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
        PIPO_IN_BLOCK completed_block = {0};
        int32_t xfer_ret = 0;
        if (!completion_ambiguous) {
            xfer_ret = ADC_PDM_PiPo_Xferred_Blocks(
                priv->hdrv, &completed_block, 1, dev_bitmap);
        }
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        diag_xfer_ret = xfer_ret;
#endif
        if (!completion_ambiguous && xfer_ret != 1) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            priv->dma_xfer_query_fail_count++;
#endif
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_RECORD_XFER_QUERY);
        } else {
            completed_buf = completed_block.sample_data;
            completed_samples = completed_block.sample_cnt;
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            diag_reported_addr = (uintptr_t)completed_block.sample_data;
#endif
        }
        if (completed_buf != NULL && completed_samples != priv->buffer_samples) {
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            diag_flags |= LISA_AUDIO_DIAG_FLAG_SHORT_BLOCK;
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            priv->dma_short_block_count++;
#endif
            short_block = true;
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_RECORD_SHORT_BLOCK);
        }
#else
        completed_buf = priv->record_dma_buffer;
        priv->record_dma_buffer = NULL;
#endif
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        lisa_audio_diag_token_t diag_token = lisa_audio_diag_event_begin(
            LISA_AUDIO_DIAG_STREAM_RECORD, completion_timestamp, event,
            (uintptr_t)completed_buf, (uint16_t)priv->buffer_samples, diag_flags);
        lisa_audio_diag_transfer_result(diag_token, diag_xfer_ret,
                                        diag_reported_addr,
                                        (uint16_t)completed_samples, diag_flags);
#endif

        if (completion_ambiguous) {
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            lisa_audio_diag_drop(
                diag_token, LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID);
#endif
            lisa_audio_completion_result_t completion =
                lisa_audio_prepare_completion(
                    &priv->buffer_owner, NULL, NULL, true, true);
            if (completion.action == LISA_AUDIO_COMPLETION_RECOVER) {
                lisa_audio_request_recovery(&priv->recovery_pending,
                                            &priv->recovery_reasons,
                                            LISA_AUDIO_RECOVERY_RECORD_DUAL_DONE);
            }
            RECORD_DIAG_STATE_ERROR(priv);
            goto record_complete;
        }

        if (!priv->is_running || completed_buf == NULL ||
            lisa_audio_buffer_index(&priv->buffer_owner, completed_buf) < 0) {
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            lisa_audio_diag_drop(
                diag_token, LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID);
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            if (completed_buf == NULL ||
                lisa_audio_buffer_index(&priv->buffer_owner, completed_buf) < 0) {
                priv->dma_buffer_address_mismatch_count++;
            }
#endif
            RECORD_DIAG_STATE_ERROR(priv);
            lisa_audio_ownership_site_t site =
                !priv->is_running
                    ? LISA_AUDIO_OWNERSHIP_COMPLETED_WHILE_STOPPED
                    : (completed_buf == NULL
                           ? LISA_AUDIO_OWNERSHIP_COMPLETED_NULL
                           : LISA_AUDIO_OWNERSHIP_COMPLETED_OUTSIDE_POOL);
            record_capture_ownership_from_isr(
                priv, site, completed_buf, NULL, event);
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
            goto record_complete;
        }

        if (!short_block) {
            (void)xQueueReceiveFromISR(priv->record_free_queue, &replacement,
                                       &yield);
        }
        lisa_audio_completion_result_t completion =
            lisa_audio_prepare_completion(
                &priv->buffer_owner, completed_buf, replacement,
                !short_block, false);

        if (completion.action == LISA_AUDIO_COMPLETION_REUSE_CURRENT) {
            RECORD_DIAG_DROP(priv);
            if (!short_block) {
                RECORD_DIAG_FREE_EMPTY(priv);
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                lisa_audio_diag_drop(
                    diag_token, LISA_AUDIO_DIAG_EVENT_FREE_EXHAUSTION);
#endif
            }
            replacement = completion.reload_buffer;
        } else if (completion.action == LISA_AUDIO_COMPLETION_RECOVER) {
            RECORD_DIAG_STATE_ERROR(priv);
            lisa_audio_ownership_site_t site =
                replacement != NULL &&
                        lisa_audio_ownership_buffer_state(
                            &priv->buffer_owner, replacement) !=
                            LISA_AUDIO_BUFFER_FREE
                    ? LISA_AUDIO_OWNERSHIP_REPLACEMENT_NOT_FREE
                    : LISA_AUDIO_OWNERSHIP_COMPLETED_NOT_DMA;
            record_capture_ownership_from_isr(
                priv, site, completed_buf, replacement, event);
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            lisa_audio_diag_drop(
                diag_token, LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID);
#endif
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
            if (completion.return_to_free != NULL &&
                xQueueSendToBackFromISR(priv->record_free_queue,
                                        &completion.return_to_free,
                                        &yield) != pdPASS) {
                RECORD_DIAG_STATE_ERROR(priv);
            }
            goto record_complete;
        } else {
            replacement = completion.reload_buffer;
            dcache_invalidate_range((uint32_t)completed_buf,
                                    (uint32_t)completed_buf + priv->buffer_size);
            internal_audio_event_t new_event = {
                .type = AUDIO_EVENT_TYPE_RECORD,
                .buffer = completed_buf,
                .samples = completed_samples,
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                .timestamp = completion_timestamp,
                .diag_sequence = diag_token.sequence,
                .diag_trace_slot = diag_token.slot,
#else
                .timestamp = completion_timestamp,
#endif
            };
            if (audio_submit_event_from_isr(&new_event) != AUDIO_EVENT_RETAINED) {
                RECORD_DIAG_DROP(priv);
                (void)record_return_free_from_isr(
                    priv, completed_buf, event, &yield);
            }
        }

        if (replacement == NULL) {
            goto record_complete;
        }

#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
        int32_t ret = ADC_PDM_Receive_PiPo(
            priv->hdrv,
            &(PIPO_IN_BLOCK){
                .sample_data = replacement,
                .sample_cnt = priv->buffer_samples,
                .flags = 0,
            },
            &(uint8_t){1}, dev_bitmap, ADC_PDM_RX_FLAG_START_NOW);
#else
        int32_t ret = ADC_PDM_Receive(priv->hdrv, replacement,
                                      priv->buffer_samples, dev_bitmap,
                                      ADC_PDM_RX_FLAG_START_NOW);
        if (ret == CSK_DRIVER_OK) {
            priv->record_dma_buffer = replacement;
        }
#endif

        if (lisa_audio_reload_requires_recovery(ret == CSK_DRIVER_OK)) {
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            lisa_audio_diag_transfer_result(
                diag_token, 1, diag_reported_addr,
                (uint16_t)completed_samples,
                diag_flags | LISA_AUDIO_DIAG_FLAG_RELOAD_FAIL);
#endif
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_RECORD_RELOAD);
        }
record_complete:
        if (priv->recovery_pending) {
            audio_dispatch_recovery_from_isr(&yield);
        }
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        lisa_audio_diag_event_complete(diag_token);
#endif
    }

    if (event & CSK_ADCPDM_EVENT_RX_FIFO_FULL) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
        priv->fifo_full_count++;
#endif
    }

    if (event & CSK_ADCPDM_EVENT_RX_FIFO_OVERRUN) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
        priv->fifo_overrun_count++;
#endif
    }

    portYIELD_FROM_ISR(yield);
}

/* ===== Record API 实现 ===== */

int arcs_audio_record_config(lisa_audio_record_priv_t *priv, const lisa_audio_record_config_t *config)
{
    int ret = 0;

    if (!config) {
        return LISA_DEVICE_ERR_INVALID;
    }

    uint32_t required_buffer_size = record_required_buffer_size(config);
    if (priv->buffers != NULL &&
        (priv->allocated_buffer_size != required_buffer_size ||
         priv->allocated_buffer_count != CONFIG_LISA_AUDIO_RECORD_BUFFER_COUNT)) {
        if (priv->is_running || priv->record_free_queue == NULL ||
            lisa_audio_buffer_count_state(&priv->buffer_owner,
                                          LISA_AUDIO_BUFFER_FREE) !=
                priv->allocated_buffer_count ||
            uxQueueMessagesWaiting(priv->record_free_queue) !=
                priv->allocated_buffer_count) {
            return LISA_DEVICE_ERR_BUSY;
        }
        record_release_allocated_pool(priv);
    }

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

    uint32_t gain_a = ADC_PDM_GAIN_A_VAL(config->gain.analog_gain);
    uint32_t gain_d = ADC_PDM_GAIN_D_VAL(config->gain.digital_gain);
    uint32_t vol_flag = 0;

    if (config->format.channels & LISA_AUDIO_CH_LEFT) {
        vol_flag |= ADC_PDM_VOL_FLAG_A_LEFT | ADC_PDM_VOL_FLAG_D_LEFT;
    }
    if (config->format.channels & LISA_AUDIO_CH_RIGHT) {
        gain_a |= ADC_PDM_GAIN_A_VAL(config->gain.analog_gain) << 16;
        gain_d |= ADC_PDM_GAIN_D_VAL(config->gain.digital_gain) << 16;
        vol_flag |= ADC_PDM_VOL_FLAG_A_RIGHT | ADC_PDM_VOL_FLAG_D_RIGHT;
    }

    ret = ADC_PDM_SetVolume(priv->hdrv, gain_a, gain_d, vol_flag);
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

    priv->status = LISA_AUDIO_STATUS_IDLE;

    LOGI("Record configured: rate=%d, gain=%d/%d dB",
         config->format.sample_rate,
         config->gain.analog_gain,
         config->gain.digital_gain);

exit:
    return ret;
}

int arcs_audio_record_rebuild_free_pool(lisa_audio_record_priv_t *priv)
{
    if (priv == NULL || priv->buffers == NULL || priv->buffer_states == NULL ||
        priv->record_free_queue == NULL || priv->buffer_count == 0) {
        if (priv != NULL) {
            RECORD_DIAG_REBUILD_FAILURE(priv);
        }
        return LISA_DEVICE_ERR_INVALID;
    }

    xQueueReset(priv->record_free_queue);
    if (!lisa_audio_buffer_owner_init(&priv->buffer_owner, priv->buffers,
                                      priv->buffer_states,
                                      priv->buffer_count)) {
        RECORD_DIAG_STATE_ERROR(priv);
        RECORD_DIAG_REBUILD_FAILURE(priv);
        return LISA_DEVICE_ERR_INVALID;
    }

    for (uint8_t i = 0; i < priv->buffer_count; ++i) {
        void *buffer = priv->buffers[i];
        if (xQueueSendToBack(priv->record_free_queue, &buffer, 0) != pdPASS) {
            RECORD_DIAG_STATE_ERROR(priv);
            record_capture_ownership(
                priv, LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
                buffer, NULL);
            RECORD_DIAG_REBUILD_FAILURE(priv);
            return LISA_DEVICE_ERR_NO_MEM;
        }
    }

    if (uxQueueMessagesWaiting(priv->record_free_queue) != priv->buffer_count) {
        RECORD_DIAG_REBUILD_FAILURE(priv);
        return LISA_DEVICE_ERR_IO;
    }
    priv->recovery_pending = false;
    return LISA_DEVICE_OK;
}

bool arcs_audio_record_mark_reading(lisa_audio_record_priv_t *priv,
                                    void *buffer)
{
    if (priv == NULL || !lisa_audio_buffer_transition(
                            &priv->buffer_owner, buffer,
                            LISA_AUDIO_BUFFER_READY,
                            LISA_AUDIO_BUFFER_READING)) {
        if (priv != NULL) {
            RECORD_DIAG_STATE_ERROR(priv);
            record_capture_ownership(
                priv, LISA_AUDIO_OWNERSHIP_DISPATCH_NOT_READY,
                buffer, NULL);
            LOGE("Record READY->READING ownership failure: buffer=%p", buffer);
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
        }
        return false;
    }
    return true;
}

bool arcs_audio_record_release_buffer(lisa_audio_record_priv_t *priv,
                                      void *buffer)
{
    if (priv == NULL || !lisa_audio_buffer_transition(
                            &priv->buffer_owner, buffer,
                            LISA_AUDIO_BUFFER_READING,
                            LISA_AUDIO_BUFFER_FREE)) {
        if (priv != NULL) {
            RECORD_DIAG_STATE_ERROR(priv);
            record_capture_ownership(
                priv, LISA_AUDIO_OWNERSHIP_DISPATCH_NOT_READING,
                buffer, NULL);
            LOGE("Record READING->FREE ownership failure: buffer=%p", buffer);
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
        }
        return false;
    }
    if (xQueueSendToBack(priv->record_free_queue, &buffer, 0) != pdPASS) {
        RECORD_DIAG_STATE_ERROR(priv);
        record_capture_ownership(
            priv, LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
            buffer, NULL);
        LOGE("Record READING->FREE queue failure: buffer=%p", buffer);
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
        return false;
    }
    return true;
}

static void record_release_allocated_pool(lisa_audio_record_priv_t *priv)
{
    if (priv->record_free_queue != NULL) {
        vQueueDelete(priv->record_free_queue);
        priv->record_free_queue = NULL;
    }
    if (priv->buffer_states != NULL) {
        lisa_mem_free(priv->buffer_states);
        priv->buffer_states = NULL;
    }
    if (priv->buffers != NULL) {
        for (uint8_t i = 0; i < priv->buffer_count; ++i) {
            if (priv->buffers[i] != NULL) {
                lisa_mem_free(priv->buffers[i]);
            }
        }
        lisa_mem_free(priv->buffers);
        priv->buffers = NULL;
    }
    priv->allocated_buffer_count = 0;
    priv->allocated_buffer_size = 0;
    priv->buffer_owner.buffers = NULL;
    priv->buffer_owner.states = NULL;
    priv->buffer_owner.count = 0;
}

static int record_allocate_pool(lisa_audio_record_priv_t *priv)
{
    priv->buffers = lisa_mem_alloc(sizeof(void *) * priv->buffer_count);
    if (priv->buffers == NULL) {
        return LISA_DEVICE_ERR_NO_MEM;
    }
    memset(priv->buffers, 0, sizeof(void *) * priv->buffer_count);

    for (uint8_t i = 0; i < priv->buffer_count; ++i) {
        priv->buffers[i] = lisa_mem_align_alloc(32, priv->buffer_size);
        if (priv->buffers[i] == NULL) {
            record_release_allocated_pool(priv);
            return LISA_DEVICE_ERR_NO_MEM;
        }
    }

    priv->buffer_states = lisa_mem_alloc(priv->buffer_count);
    priv->record_free_queue = xQueueCreate(priv->buffer_count, sizeof(void *));
    if (priv->buffer_states == NULL || priv->record_free_queue == NULL) {
        record_release_allocated_pool(priv);
        return LISA_DEVICE_ERR_NO_MEM;
    }

    int ret = arcs_audio_record_rebuild_free_pool(priv);
    if (ret != LISA_DEVICE_OK) {
        record_release_allocated_pool(priv);
    } else {
        priv->allocated_buffer_count = priv->buffer_count;
        priv->allocated_buffer_size = priv->buffer_size;
    }
    return ret;
}

static int record_abort_dma(lisa_audio_record_priv_t *priv)
{
    int32_t abort_ret = ADC_PDM_Abort(
        priv->hdrv, channel_to_bitmap(priv->config.format.channels));
    /* A successful HAL abort guarantees no later callback can reload DMA. */
    if (!lisa_audio_abort_releases_dma(abort_ret == CSK_DRIVER_OK)) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_CONTROL);
        return LISA_DEVICE_ERR_IO;
    }
    return LISA_DEVICE_OK;
}

static int record_start_locked(lisa_audio_record_priv_t *priv)
{
    int ret = LISA_DEVICE_OK;

    if (priv->recovery_pending) {
        return LISA_DEVICE_ERR_BUSY;
    }

    if (!priv->is_running) {
        priv->buffer_count = CONFIG_LISA_AUDIO_RECORD_BUFFER_COUNT;
        priv->buffer_samples = CONFIG_LISA_AUDIO_RECORD_BUFFER_SAMPLES * channel_count(priv->config.format.channels);
        priv->buffer_size = priv->buffer_samples * (RECORD_SAMPLE_BITS / 8);

        if (priv->buffers == NULL && record_allocate_pool(priv) != LISA_DEVICE_OK) {
            LOGE("Failed to allocate record DMA pool");
            return LISA_DEVICE_ERR_NO_MEM;
        }
        if (priv->allocated_buffer_count != priv->buffer_count ||
            priv->allocated_buffer_size != priv->buffer_size) {
            return LISA_DEVICE_ERR_INVALID;
        }

        uint32_t dev_bitmap = channel_to_bitmap(priv->config.format.channels);
        void *first = NULL;
        void *second = NULL;

        if (xQueueReceive(priv->record_free_queue, &first, 0) != pdPASS) {
            return LISA_DEVICE_ERR_NO_MEM;
        }

#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
        if (xQueueReceive(priv->record_free_queue, &second, 0) != pdPASS) {
            xQueueSendToBack(priv->record_free_queue, &first, 0);
            return LISA_DEVICE_ERR_NO_MEM;
        }
        if (first == second) {
            RECORD_DIAG_STATE_ERROR(priv);
            record_capture_ownership(
                priv, LISA_AUDIO_OWNERSHIP_START_DUPLICATE,
                first, second);
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
            xQueueSendToBack(priv->record_free_queue, &first, 0);
            return LISA_DEVICE_ERR_IO;
        }
#endif
        bool first_owned = lisa_audio_buffer_transition(
            &priv->buffer_owner, first,
            LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA);
#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
        bool second_owned = lisa_audio_buffer_transition(
            &priv->buffer_owner, second,
            LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA);
#endif
        if (!first_owned
#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
            || !second_owned
#endif
        ) {
            RECORD_DIAG_STATE_ERROR(priv);
            record_capture_ownership(
                priv, LISA_AUDIO_OWNERSHIP_START_NOT_FREE,
                first_owned ? second : first,
                first_owned ? first : second);
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
            if (first_owned) {
                (void)lisa_audio_buffer_transition(
                    &priv->buffer_owner, first,
                    LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE);
            }
            int first_index = lisa_audio_buffer_index(&priv->buffer_owner, first);
            if (first_index >= 0 &&
                priv->buffer_states[first_index] == LISA_AUDIO_BUFFER_FREE) {
                xQueueSendToBack(priv->record_free_queue, &first, 0);
            }
#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
            if (second_owned) {
                (void)lisa_audio_buffer_transition(
                    &priv->buffer_owner, second,
                    LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE);
            }
            int second_index = lisa_audio_buffer_index(&priv->buffer_owner, second);
            if (second_index >= 0 &&
                priv->buffer_states[second_index] == LISA_AUDIO_BUFFER_FREE) {
                xQueueSendToBack(priv->record_free_queue, &second, 0);
            }
#endif
            return LISA_DEVICE_ERR_IO;
        }

        priv->is_running = true;
#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
        /* PiPo 双缓冲启动 */
        ret = ADC_PDM_Receive_PiPo(priv->hdrv, (PIPO_IN_BLOCK[]){
            { .sample_data = first, .sample_cnt = priv->buffer_samples, .flags = 0 },
            { .sample_data = second, .sample_cnt = priv->buffer_samples, .flags = 0 },
        }, &(uint8_t){2}, dev_bitmap, ADC_PDM_RX_FLAG_START_NOW);
#else
        /* 标准单缓冲启动 */
        ret = ADC_PDM_Receive(priv->hdrv, first, priv->buffer_samples,
                              dev_bitmap, ADC_PDM_RX_FLAG_START_NOW);
        if (ret == CSK_DRIVER_OK) {
            priv->record_dma_buffer = first;
        }
#endif

        if (ret != CSK_DRIVER_OK) {
            LOGE("ADC_PDM_Receive failed: %d", ret);
            if (record_abort_dma(priv) != LISA_DEVICE_OK) {
                return LISA_DEVICE_ERR_IO;
            }

            priv->is_running = false;
            bool first_released = lisa_audio_buffer_transition(
                &priv->buffer_owner, first,
                LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE);
            bool first_queued = first_released &&
                xQueueSendToBack(priv->record_free_queue, &first, 0) == pdPASS;
            if (!first_queued) {
                RECORD_DIAG_STATE_ERROR(priv);
                record_capture_ownership(
                    priv,
                    first_released ? LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN
                                   : LISA_AUDIO_OWNERSHIP_STOP_RETURN,
                    first, NULL);
                lisa_audio_request_recovery(
                    &priv->recovery_pending, &priv->recovery_reasons,
                    LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
            }
#ifdef CONFIG_LISA_AUDIO_RECORD_USE_PIPO
            bool second_released = lisa_audio_buffer_transition(
                &priv->buffer_owner, second,
                LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE);
            bool second_queued = second_released &&
                xQueueSendToBack(priv->record_free_queue, &second, 0) == pdPASS;
            if (!second_queued) {
                RECORD_DIAG_STATE_ERROR(priv);
                record_capture_ownership(
                    priv,
                    second_released ? LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN
                                    : LISA_AUDIO_OWNERSHIP_STOP_RETURN,
                    second, NULL);
                lisa_audio_request_recovery(
                    &priv->recovery_pending, &priv->recovery_reasons,
                    LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
            }
#endif
            return LISA_DEVICE_ERR_IO;
        }
        priv->status = LISA_AUDIO_STATUS_RUNNING;
        LOGI("Record started");
    }

    return ret;
}

static int record_stop_locked(lisa_audio_record_priv_t *priv)
{
    bool needs_stop = priv->is_running ||
                      priv->status == LISA_AUDIO_STATUS_PAUSED ||
                      lisa_audio_buffer_count_state(
                          &priv->buffer_owner, LISA_AUDIO_BUFFER_DMA) != 0;
    if (needs_stop) {
        if (record_abort_dma(priv) != LISA_DEVICE_OK) {
            return LISA_DEVICE_ERR_IO;
        }

        priv->is_running = false;
        priv->status = LISA_AUDIO_STATUS_IDLE;

        for (uint8_t i = 0; i < priv->buffer_count; ++i) {
            if (priv->buffer_states[i] == LISA_AUDIO_BUFFER_DMA) {
                void *buffer = priv->buffers[i];
                bool released = lisa_audio_buffer_transition(
                    &priv->buffer_owner, buffer,
                    LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE);
                bool queued = released &&
                    xQueueSendToBack(priv->record_free_queue, &buffer, 0) == pdPASS;
                if (!queued) {
                    RECORD_DIAG_STATE_ERROR(priv);
                    record_capture_ownership(
                        priv,
                        released ? LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN
                                 : LISA_AUDIO_OWNERSHIP_STOP_RETURN,
                        buffer, NULL);
                    lisa_audio_request_recovery(
                        &priv->recovery_pending, &priv->recovery_reasons,
                        LISA_AUDIO_RECOVERY_RECORD_OWNERSHIP);
                }
            }
        }
        priv->record_dma_buffer = NULL;
    }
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
            lisa_audio_record_config_t *config = &priv->config;
            lisa_audio_gain_t *gain = (lisa_audio_gain_t *)arg;
            uint32_t gain_a = ADC_PDM_GAIN_A_VAL(gain->analog_gain);
            uint32_t gain_d = ADC_PDM_GAIN_D_VAL(gain->digital_gain);
            uint32_t vol_flag = 0;

            if (config->format.channels & LISA_AUDIO_CH_LEFT) {
                vol_flag |= ADC_PDM_VOL_FLAG_A_LEFT | ADC_PDM_VOL_FLAG_D_LEFT;
            }
            if (config->format.channels & LISA_AUDIO_CH_RIGHT) {
                gain_a |= ADC_PDM_GAIN_A_VAL(gain->analog_gain) << 16;
                gain_d |= ADC_PDM_GAIN_D_VAL(gain->digital_gain) << 16;
                vol_flag |= ADC_PDM_VOL_FLAG_A_RIGHT | ADC_PDM_VOL_FLAG_D_RIGHT;
            }

            ret = ADC_PDM_SetVolume(priv->hdrv, gain_a, gain_d, vol_flag);
            LOGI("Record gain set: %d/%d dB", gain->analog_gain, gain->digital_gain);
        }
        break;

    case LISA_AUDIO_IOCTL_RECORD_SET_CHANNEL_GAIN:
        if (arg) {
            ret = record_apply_channel_gain(
                priv, (const lisa_audio_record_channel_gain_t *)arg);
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
