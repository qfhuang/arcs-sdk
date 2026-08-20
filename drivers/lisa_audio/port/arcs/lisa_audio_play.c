/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "lisa_audio_play"

#include <string.h>
#include "lisa_audio_internal.h"
#include "lisa_audio_completion.h"
#include "lisa_audio_padding.h"
#include "audio_dac_init.h"
#include "lisa_log.h"
#include "Driver_DAC.h"
#include "Driver_Common.h"
#include "dma.h"
#include "cache.h"
#include "IOMuxManager.h"
#include "systick.h"
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
#include "lisa_audio_diag.h"
#endif
#include "lisa_mem.h"
#ifdef CONFIG_LISA_AUDIO_PLAY_PA_ENABLE
#include "lisa_gpio.h"
#endif

/* DMA 通道定义 (通过 Kconfig 配置) */
#define GPDMA_DAC0_CHN  CONFIG_LISA_AUDIO_PLAY_DMA_CHN
#ifdef CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE
#define GPDMA_ECHO_CHN        CONFIG_LISA_AUDIO_PLAY_ECHO_DMA_CHN
#endif

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
#define ECHO_BUFFER_COUNT     CONFIG_LISA_AUDIO_RECORD_BUFFER_COUNT
#define ECHO_BUFFER_SAMPLES   CONFIG_LISA_AUDIO_RECORD_BUFFER_SAMPLES
#endif

/* PA 控制配置 */
#ifdef CONFIG_LISA_AUDIO_PLAY_PA_ENABLE
#if CONFIG_LISA_AUDIO_PLAY_PA_PAD == 0
#define PA_GPIO_PAD     CSK_IOMUX_PAD_A
#else
#define PA_GPIO_PAD     CSK_IOMUX_PAD_B
#endif

#define PA_PIN_NUM      CONFIG_LISA_AUDIO_PLAY_PA_PIN
#define PA_PULSE_COUNT  CONFIG_LISA_AUDIO_PLAY_PA_PULSE_COUNT
#define PA_PULSE_US     CONFIG_LISA_AUDIO_PLAY_PA_PULSE_US
#if CONFIG_LISA_AUDIO_PLAY_PA_PAD == 0
#define PA_GPIO_DEV_NAME "gpioa"
#else
#define PA_GPIO_DEV_NAME "gpiob"
#endif

static bool pa_initialized = false;
static lisa_device_t *pa_gpio_dev = NULL;
#endif

/* Play 事件标志 */
#define PLAY_EVT_DONE    (1 << 0)

/* 音频格式常量 */
#define STEREO_CHANNELS     (2)
#define MONO_CHANNELS       (1)
#define BYTES_PER_SAMPLE_16 (2)
#define PLAY_QUEUE_WAIT_SLICE_MS (10U)

/* 前向声明 */
static void play_event_callback(uint32_t event, uint32_t user);

static inline uint32_t channel_to_bitmap(lisa_audio_channel_t channels)
{
    return (uint32_t)channels;
}

/* DAC 采样率转换（支持 8K/16K/24K/32K/48K/96K） */
static uint32_t play_sample_rate_to_ctrl(lisa_audio_rate_t rate)
{
    switch (rate) {
    case LISA_AUDIO_RATE_8K:  return CSK_DAC_SR_8KHZ;
    case LISA_AUDIO_RATE_16K: return CSK_DAC_SR_16KHZ;
    case LISA_AUDIO_RATE_24K: return CSK_DAC_SR_24KHZ;
    case LISA_AUDIO_RATE_32K: return CSK_DAC_SR_32KHZ;
    case LISA_AUDIO_RATE_48K: return CSK_DAC_SR_48KHZ;
    case LISA_AUDIO_RATE_96K: return CSK_DAC_SR_96KHZ;
    default: return CSK_DAC_SR_16KHZ;
    }
}

static uint32_t play_get_osr_for_rate(lisa_audio_rate_t rate)
{
    /* ≤24kHz 使用 OSR_250, >24kHz 使用 OSR_125 */
    if (rate <= LISA_AUDIO_RATE_24K) {
        return CSK_DAC_OSR_250;
    } else {
        return CSK_DAC_OSR_125;
    }
}

/* ===== PA 控制 ===== */

#ifdef CONFIG_LISA_AUDIO_PLAY_PA_ENABLE
static void play_pa_control(bool enable)
{
    /* 初始化GPIO(仅一次) */
    if (!pa_initialized) {
        IOMuxManager_PinConfigure(PA_GPIO_PAD, PA_PIN_NUM, CSK_IOMUX_FUNC_DEFAULT);
        pa_gpio_dev = lisa_device_get(PA_GPIO_DEV_NAME);
        if (!pa_gpio_dev) {
            LOGE("PA GPIO device not found: %s", PA_GPIO_DEV_NAME);
            return;
        }
        if (lisa_gpio_configure(pa_gpio_dev,
                                PA_PIN_NUM,
                                LISA_GPIO_OUTPUT | LISA_GPIO_OUTPUT_INIT_LOW) != LISA_DEVICE_OK) {
            LOGE("PA GPIO configure failed: dev=%s pin=%d", PA_GPIO_DEV_NAME, PA_PIN_NUM);
            return;
        }
        pa_initialized = true;
    }
    if (!pa_gpio_dev) {
        return;
    }

    if (enable) {
        /* PA使能:发送脉冲序列(如果配置) */
        if (PA_PULSE_COUNT > 0) {
            for (volatile int i = 0; i < PA_PULSE_COUNT; i++) {
                lisa_gpio_write_pin(pa_gpio_dev, PA_PIN_NUM, LISA_GPIO_LOW);
                SysTick_Delay_Us(PA_PULSE_US);
                lisa_gpio_write_pin(pa_gpio_dev, PA_PIN_NUM, LISA_GPIO_HIGH);
                SysTick_Delay_Us(PA_PULSE_US);
            }
        } else {
            /* 无脉冲模式:直接拉高 */
            lisa_gpio_write_pin(pa_gpio_dev, PA_PIN_NUM, LISA_GPIO_HIGH);
        }
    } else {
        /* PA关闭:拉低并延迟 */
        lisa_gpio_write_pin(pa_gpio_dev, PA_PIN_NUM, LISA_GPIO_LOW);
        SysTick_Delay_Us(PA_PULSE_US);
    }
}
#endif

/* ===== Play 事件回调辅助函数 ===== */

static inline bool get_next_play_buffer(lisa_audio_play_priv_t *priv,
                                        play_item_t *item,
                                        BaseType_t *yield)
{
    if (xQueueReceiveFromISR(priv->play_queue, item, yield) == pdPASS) {
        if (!lisa_audio_buffer_transition(
                &priv->play_buffer_owner, item->addr,
                LISA_AUDIO_BUFFER_READY, LISA_AUDIO_BUFFER_DMA)) {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
            item->addr = NULL;
            return false;
        }
        return true;
    }

    /* 队列空，使用空闲 buffer 填充诊断标记或静音。 */
    if (xQueueReceiveFromISR(priv->free_queue, item, yield) == pdPASS) {
        if (!lisa_audio_buffer_transition(
                &priv->play_buffer_owner, item->addr,
                LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA)) {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
            item->addr = NULL;
            return false;
        }
        lisa_audio_pad_buffer(item->addr, 0, priv->buffer_size);
        return true;
    }

    /* 极端情况：无可用 buffer (buffer_count 配置过小) */
    item->addr = NULL;
    return false;
}

static inline int32_t submit_buffer_to_dac(lisa_audio_play_priv_t *priv,
                                           const play_item_t *item)
{
    HAL_FlushDCache_by_Addr(item->addr, priv->buffer_size);

    PIPO_OUT_BLOCK block = {
        .sample_data = item->addr,
        .sample_cnt = priv->buffer_samples,
        .flags = 0
    };

    uint8_t block_count = 1;
    uint32_t channel_bitmap = channel_to_bitmap(priv->config.format.channels);

    return DAC_Send_PiPo(priv->hdrv, &block, &block_count,
                         channel_bitmap, DAC_TX_FLAG_START_NOW);
}

static inline void recycle_completed_buffer(lisa_audio_play_priv_t *priv,
                                           void *completed_addr,
                                           BaseType_t *yield)
{
    if (completed_addr) {
        play_item_t recycled = {.addr = completed_addr, .size = 0};
        if (!lisa_audio_buffer_transition(
                &priv->play_buffer_owner, completed_addr,
                LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE) ||
            xQueueSendToBackFromISR(priv->free_queue, &recycled, yield) != pdPASS) {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
        }
    }
}

static bool play_return_buffer(lisa_audio_play_priv_t *priv,
                               void *buffer,
                               lisa_audio_buffer_state_t expected)
{
    if (!lisa_audio_buffer_transition(&priv->play_buffer_owner, buffer,
                                      expected, LISA_AUDIO_BUFFER_FREE)) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
        return false;
    }

    play_item_t item = {.addr = buffer, .size = 0};
    if (xQueueSendToBack(priv->free_queue, &item, 0) != pdPASS) {
        (void)lisa_audio_buffer_transition(&priv->play_buffer_owner, buffer,
                                           LISA_AUDIO_BUFFER_FREE, expected);
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
        return false;
    }
    return true;
}

static bool play_return_borrowed_buffer(lisa_audio_play_priv_t *priv,
                                        void *buffer)
{
    return play_return_buffer(priv, buffer, LISA_AUDIO_BUFFER_BORROWED);
}

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
static uint8_t echo_queue_depth(UBaseType_t depth)
{
    return depth > UINT8_MAX ? UINT8_MAX : (uint8_t)depth;
}

static void echo_capture_ownership_from_isr(
    lisa_audio_play_priv_t *priv, lisa_audio_ownership_site_t site,
    void *completed, void *replacement, uint32_t event)
{
    (void)lisa_audio_ownership_diag_capture(
        &priv->echo_ownership_diag, site, &priv->echo_buffer_owner,
        completed, replacement, event,
        audio_event_queue_depth_from_isr(AUDIO_EVENT_TYPE_ECHO),
        echo_queue_depth(
            uxQueueMessagesWaitingFromISR(priv->echo_free_queue)));
}

static void echo_capture_ownership(
    lisa_audio_play_priv_t *priv, lisa_audio_ownership_site_t site,
    void *completed, void *replacement)
{
    (void)lisa_audio_ownership_diag_capture(
        &priv->echo_ownership_diag, site, &priv->echo_buffer_owner,
        completed, replacement, 0, 0,
        echo_queue_depth(uxQueueMessagesWaiting(priv->echo_free_queue)));
}

static bool echo_return_free_from_isr(lisa_audio_play_priv_t *priv,
                                      void *buffer,
                                      uint32_t event,
                                      BaseType_t *yield)
{
    if (!lisa_audio_buffer_transition(&priv->echo_buffer_owner, buffer,
                                      LISA_AUDIO_BUFFER_READY,
                                      LISA_AUDIO_BUFFER_FREE)) {
        PLAY_DIAG_ECHO_STATE_ERROR(priv);
        echo_capture_ownership_from_isr(
            priv, LISA_AUDIO_OWNERSHIP_RETURN_STATE,
            buffer, NULL, event);
        lisa_audio_request_recovery(&priv->echo_recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
        return false;
    }
    if (xQueueSendToBackFromISR(priv->echo_free_queue, &buffer, yield) != pdPASS) {
        PLAY_DIAG_ECHO_STATE_ERROR(priv);
        echo_capture_ownership_from_isr(
            priv, LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
            buffer, NULL, event);
        lisa_audio_request_recovery(&priv->echo_recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
        return false;
    }
    return true;
}
#endif

/* ===== Play 事件回调 ===== */

static void play_event_callback(uint32_t event, uint32_t user)
{
    lisa_audio_play_priv_t *priv = (lisa_audio_play_priv_t *)user;
    BaseType_t yield = pdFALSE;
    const uint64_t completion_timestamp = lisa_audio_timestamp_us();
    lisa_audio_tx_completion_action_t tx_action =
        lisa_audio_tx_completion_action(
            (event & CSK_DAC_EVENT_TX_PING_DONE) != 0u,
            (event & CSK_DAC_EVENT_TX_PONG_DONE) != 0u);

    if (tx_action == LISA_AUDIO_TX_COMPLETION_RECOVER) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_PLAY_DUAL_DONE);
        goto tx_complete;
    }

    if (event & CSK_DAC_EVENT_SEND_COMPLETE) {
        priv->state = PLAY_STATE_IDLE;
        xEventGroupSetBitsFromISR(priv->event, PLAY_EVT_DONE, &yield);
    }

    /* 处理 Ping-Pong buffer 切换事件 */
    if ((event & (CSK_DAC_EVENT_BLOCK_COMPLETE | CSK_DAC_EVENT_SEND_COMPLETE)) &&
        tx_action == LISA_AUDIO_TX_COMPLETION_ADVANCE) {
        play_item_t next_item = {.addr = NULL, .size = 0};
        void *completed_addr = NULL;

        if (priv->state == PLAY_STATE_PLAY_REQ) {
#ifdef CONFIG_LISA_AUDIO_PLAY_PA_ENABLE
            /* 第一个静音块完成，DAC 输出稳定，启用 PA */
            play_pa_control(true);
#endif
            priv->state = PLAY_STATE_PLAY_RUN;
        }

        if (priv->state == PLAY_STATE_PLAY_RUN) {
            if (get_next_play_buffer(priv, &next_item, &yield)) {
                if (next_item.addr) {
                    int32_t submit_ret = submit_buffer_to_dac(priv, &next_item);
                    if (lisa_audio_reload_requires_recovery(
                            submit_ret == CSK_DRIVER_OK)) {
                        lisa_audio_request_recovery(
                            &priv->recovery_pending, &priv->recovery_reasons,
                            LISA_AUDIO_RECOVERY_PLAY_RELOAD);
                    }
                }
            }
        }

        if (event & CSK_DAC_EVENT_TX_PING_DONE) {
            completed_addr = priv->ping_addr;
            priv->ping_addr = next_item.addr;
        } else if (event & CSK_DAC_EVENT_TX_PONG_DONE) {
            completed_addr = priv->pong_addr;
            priv->pong_addr = next_item.addr;
        }

#ifdef CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO
        /* Software echo: copy completed play buffer as echo reference */
        if (completed_addr && priv->state == PLAY_STATE_PLAY_RUN) {
            void *echo_buf = NULL;
            if (xQueueReceiveFromISR(priv->echo_free_queue, &echo_buf,
                                     &yield) != pdPASS) {
                PLAY_DIAG_ECHO_FREE_EMPTY(priv);
                PLAY_DIAG_ECHO_DROP(priv);
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                lisa_audio_diag_token_t diag_token = lisa_audio_diag_event_begin(
                    LISA_AUDIO_DIAG_STREAM_ECHO, completion_timestamp, event,
                    (uintptr_t)completed_addr,
                    (uint16_t)priv->echo_buffer_samples, 0);
                lisa_audio_diag_drop(
                    diag_token, LISA_AUDIO_DIAG_EVENT_FREE_EXHAUSTION);
                lisa_audio_diag_event_complete(diag_token);
#endif
            } else if (!lisa_audio_buffer_transition(
                           &priv->echo_buffer_owner, echo_buf,
                           LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA)) {
                PLAY_DIAG_ECHO_STATE_ERROR(priv);
                echo_capture_ownership_from_isr(
                    priv, LISA_AUDIO_OWNERSHIP_REPLACEMENT_NOT_FREE,
                    NULL, echo_buf, event);
                lisa_audio_request_recovery(
                    &priv->echo_recovery_pending, &priv->recovery_reasons,
                    LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                lisa_audio_diag_token_t diag_token = lisa_audio_diag_event_begin(
                    LISA_AUDIO_DIAG_STREAM_ECHO, completion_timestamp, event,
                    (uintptr_t)echo_buf,
                    (uint16_t)priv->echo_buffer_samples, 0);
                lisa_audio_diag_drop(
                    diag_token, LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID);
                lisa_audio_diag_event_complete(diag_token);
#endif
                int echo_index = lisa_audio_buffer_index(
                    &priv->echo_buffer_owner, echo_buf);
                if (echo_index >= 0 &&
                    priv->echo_buffer_states[echo_index] == LISA_AUDIO_BUFFER_FREE &&
                    xQueueSendToBackFromISR(priv->echo_free_queue, &echo_buf,
                                            &yield) != pdPASS) {
                    PLAY_DIAG_ECHO_STATE_ERROR(priv);
                }
            } else {
                uint32_t copy_size =
                    (priv->buffer_size < priv->echo_buffer_size)
                        ? priv->buffer_size
                        : priv->echo_buffer_size;
                memcpy(echo_buf, completed_addr, copy_size);
                if (copy_size < priv->echo_buffer_size) {
                    memset((uint8_t *)echo_buf + copy_size, 0,
                           priv->echo_buffer_size - copy_size);
                }

#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                lisa_audio_diag_token_t diag_token = lisa_audio_diag_event_begin(
                    LISA_AUDIO_DIAG_STREAM_ECHO, completion_timestamp, event,
                    (uintptr_t)echo_buf,
                    (uint16_t)priv->echo_buffer_samples, 0);
#endif

                if (!lisa_audio_buffer_transition(
                        &priv->echo_buffer_owner, echo_buf,
                        LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_READY)) {
                    PLAY_DIAG_ECHO_STATE_ERROR(priv);
                    echo_capture_ownership_from_isr(
                        priv, LISA_AUDIO_OWNERSHIP_COMPLETED_NOT_DMA,
                        echo_buf, NULL, event);
                    lisa_audio_request_recovery(
                        &priv->echo_recovery_pending, &priv->recovery_reasons,
                        LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                    lisa_audio_diag_drop(
                        diag_token, LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID);
#endif
                } else {
                    internal_audio_event_t echo_event = {
                        .type = AUDIO_EVENT_TYPE_ECHO,
                        .buffer = echo_buf,
                        .samples = priv->echo_buffer_samples,
                        .timestamp = completion_timestamp,
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                        .diag_sequence = diag_token.sequence,
                        .diag_trace_slot = diag_token.slot,
#endif
                    };
                    if (audio_submit_event_from_isr(&echo_event) !=
                        AUDIO_EVENT_RETAINED) {
                        PLAY_DIAG_ECHO_DROP(priv);
                        (void)echo_return_free_from_isr(
                            priv, echo_buf, event, &yield);
                    }
                }
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                lisa_audio_diag_event_complete(diag_token);
#endif
            }
        }
#endif

        recycle_completed_buffer(priv, completed_addr, &yield);
    }

    if (event & CSK_DAC_EVENT_TX_FIFO_EMPTY) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
        priv->tx_fifo_empty_count++;
#endif
    }

    if (event & CSK_DAC_EVENT_TX_FIFO_UNDERRUN) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
        priv->tx_fifo_underrun_count++;
#endif
    }

#ifdef CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE
    if (event & (CSK_DAC_EVENT_ECHO_RX_COMPLETE | CSK_DAC_EVENT_ECHO_BLOCK_COMPLETE)) {
        void *recv = NULL;
        void *replacement = NULL;
        uint32_t completed_samples = priv->echo_buffer_samples;
        bool short_block = false;
        bool completion_ambiguous =
            (event & CSK_DAC_EVENT_ECHO_RX_PING_DONE) != 0u &&
            (event & CSK_DAC_EVENT_ECHO_RX_PONG_DONE) != 0u;
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        uint8_t diag_flags = 0;
        if (completion_ambiguous) {
            diag_flags |= LISA_AUDIO_DIAG_FLAG_BOTH_DONE;
        }
        uintptr_t diag_reported_addr = 0u;
        int32_t diag_xfer_ret = 1;
#endif
        PIPO_IN_BLOCK completed_block = {0};
        int32_t xfer_ret = 0;
        if (!completion_ambiguous) {
            xfer_ret = DAC_Echo_PiPo_Xferred_Blocks(
                priv->hdrv, &completed_block, 1,
                channel_to_bitmap(LISA_AUDIO_CH_LEFT));
        }
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        diag_xfer_ret = xfer_ret;
#endif
        if (!completion_ambiguous && xfer_ret != 1) {
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            priv->echo_xfer_query_fail_count++;
#endif
            lisa_audio_request_recovery(
                &priv->echo_recovery_pending, &priv->recovery_reasons,
                LISA_AUDIO_RECOVERY_ECHO_XFER_QUERY);
        } else {
            completed_samples = completed_block.sample_cnt;
            recv = (void *)completed_block.sample_data;
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            diag_reported_addr = (uintptr_t)completed_block.sample_data;
#endif
        }
        if (recv != NULL && completed_samples != priv->echo_buffer_samples) {
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            diag_flags |= LISA_AUDIO_DIAG_FLAG_SHORT_BLOCK;
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            priv->echo_short_block_count++;
#endif
            short_block = true;
            lisa_audio_request_recovery(
                &priv->echo_recovery_pending, &priv->recovery_reasons,
                LISA_AUDIO_RECOVERY_ECHO_SHORT_BLOCK);
        }
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        lisa_audio_diag_token_t diag_token = lisa_audio_diag_event_begin(
            LISA_AUDIO_DIAG_STREAM_ECHO, completion_timestamp, event,
            (uintptr_t)recv, (uint16_t)priv->echo_buffer_samples, diag_flags);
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
                    &priv->echo_buffer_owner, NULL, NULL, true, true);
            if (completion.action == LISA_AUDIO_COMPLETION_RECOVER) {
                lisa_audio_request_recovery(
                    &priv->echo_recovery_pending, &priv->recovery_reasons,
                    LISA_AUDIO_RECOVERY_ECHO_DUAL_DONE);
            }
            PLAY_DIAG_ECHO_STATE_ERROR(priv);
            goto echo_complete;
        }

        if (recv == NULL ||
            lisa_audio_buffer_index(&priv->echo_buffer_owner, recv) < 0) {
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            lisa_audio_diag_drop(
                diag_token, LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID);
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
            priv->echo_buffer_address_mismatch_count++;
#endif
            PLAY_DIAG_ECHO_STATE_ERROR(priv);
            echo_capture_ownership_from_isr(
                priv,
                recv == NULL ? LISA_AUDIO_OWNERSHIP_COMPLETED_NULL
                             : LISA_AUDIO_OWNERSHIP_COMPLETED_OUTSIDE_POOL,
                recv, NULL, event);
            lisa_audio_request_recovery(
                &priv->echo_recovery_pending, &priv->recovery_reasons,
                LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
            goto echo_complete;
        }

        if (!short_block) {
            (void)xQueueReceiveFromISR(priv->echo_free_queue, &replacement,
                                       &yield);
        }
        lisa_audio_completion_result_t completion =
            lisa_audio_prepare_completion(
                &priv->echo_buffer_owner, recv, replacement,
                !short_block, false);

        if (completion.action == LISA_AUDIO_COMPLETION_REUSE_CURRENT) {
            PLAY_DIAG_ECHO_DROP(priv);
            if (!short_block) {
                PLAY_DIAG_ECHO_FREE_EMPTY(priv);
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                lisa_audio_diag_drop(
                    diag_token, LISA_AUDIO_DIAG_EVENT_FREE_EXHAUSTION);
#endif
            }
            replacement = completion.reload_buffer;
        } else if (completion.action == LISA_AUDIO_COMPLETION_RECOVER) {
            PLAY_DIAG_ECHO_STATE_ERROR(priv);
            lisa_audio_ownership_site_t site =
                replacement != NULL &&
                        lisa_audio_ownership_buffer_state(
                            &priv->echo_buffer_owner, replacement) !=
                            LISA_AUDIO_BUFFER_FREE
                    ? LISA_AUDIO_OWNERSHIP_REPLACEMENT_NOT_FREE
                    : LISA_AUDIO_OWNERSHIP_COMPLETED_NOT_DMA;
            echo_capture_ownership_from_isr(
                priv, site, recv, replacement, event);
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
            lisa_audio_diag_drop(
                diag_token, LISA_AUDIO_DIAG_EVENT_OWNERSHIP_INVALID);
#endif
            lisa_audio_request_recovery(
                &priv->echo_recovery_pending, &priv->recovery_reasons,
                LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
            if (completion.return_to_free != NULL &&
                xQueueSendToBackFromISR(priv->echo_free_queue,
                                        &completion.return_to_free,
                                        &yield) != pdPASS) {
                PLAY_DIAG_ECHO_STATE_ERROR(priv);
            }
            goto echo_complete;
        } else {
            replacement = completion.reload_buffer;
            dcache_invalidate_range((uint32_t)recv,
                                    (uint32_t)recv + priv->echo_buffer_size);
            internal_audio_event_t new_event = {
                .type = AUDIO_EVENT_TYPE_ECHO,
                .buffer = recv,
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
                PLAY_DIAG_ECHO_DROP(priv);
                (void)echo_return_free_from_isr(
                    priv, recv, event, &yield);
            }
        }

        if (replacement != NULL) {
            int ret = DAC_Echo_Receive_PiPo(
                priv->hdrv,
                &(PIPO_IN_BLOCK){
                    .sample_data = replacement,
                    .sample_cnt = priv->echo_buffer_samples,
                    .flags = 0,
                },
                &(uint8_t){1}, channel_to_bitmap(LISA_AUDIO_CH_LEFT));
            if (lisa_audio_reload_requires_recovery(ret == CSK_DRIVER_OK)) {
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
                lisa_audio_diag_transfer_result(
                    diag_token, 1, diag_reported_addr,
                    (uint16_t)completed_samples,
                    diag_flags | LISA_AUDIO_DIAG_FLAG_RELOAD_FAIL);
#endif
#if defined(CONFIG_LISA_AUDIO_DIAGNOSTICS)
                priv->echo_reload_fail_count++;
#endif
                lisa_audio_request_recovery(
                    &priv->echo_recovery_pending, &priv->recovery_reasons,
                    LISA_AUDIO_RECOVERY_ECHO_RELOAD);
            }
        }
echo_complete:
#if defined(CONFIG_LISA_AUDIO_DIAG_FLIGHT_RECORDER)
        lisa_audio_diag_event_complete(diag_token);
#endif
    }
#endif

tx_complete:
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (priv->recovery_pending || priv->echo_recovery_pending) {
        audio_dispatch_recovery_from_isr(&yield);
    }
#else
    if (priv->recovery_pending) {
        audio_dispatch_recovery_from_isr(&yield);
    }
#endif
    portYIELD_FROM_ISR(yield);
}

int arcs_audio_play_rebuild_free_pool(lisa_audio_play_priv_t *priv)
{
    if (priv == NULL || priv->play_buffers == NULL ||
        priv->play_buffer_states == NULL || priv->play_queue == NULL ||
        priv->free_queue == NULL || priv->buffer_count == 0) {
        if (priv != NULL) {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_POOL_REBUILD);
        }
        return LISA_DEVICE_ERR_INVALID;
    }

    if (!priv->producer_blocked || priv->state != PLAY_STATE_IDLE ||
        priv->ping_addr != NULL || priv->pong_addr != NULL ||
        arcs_audio_play_has_outstanding_borrow(priv)) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_POOL_REBUILD);
        return LISA_DEVICE_ERR_BUSY;
    }

    if (xQueueReset(priv->play_queue) != pdPASS ||
        xQueueReset(priv->free_queue) != pdPASS) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_POOL_REBUILD);
        return LISA_DEVICE_ERR_IO;
    }

    if (!lisa_audio_buffer_owner_init(&priv->play_buffer_owner,
                                      priv->play_buffers,
                                      priv->play_buffer_states,
                                      priv->buffer_count)) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_POOL_REBUILD);
        return LISA_DEVICE_ERR_INVALID;
    }

    for (uint8_t i = 0; i < priv->buffer_count; ++i) {
        play_item_t item = {
            .addr = priv->play_buffers[i],
            .size = 0,
        };
        if (xQueueSendToBack(priv->free_queue, &item, 0) != pdPASS) {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_POOL_REBUILD);
            return LISA_DEVICE_ERR_NO_MEM;
        }
    }

    if (uxQueueMessagesWaiting(priv->play_queue) != 0 ||
        uxQueueMessagesWaiting(priv->free_queue) != priv->buffer_count ||
        lisa_audio_buffer_count_state(
            &priv->play_buffer_owner, LISA_AUDIO_BUFFER_FREE) !=
            priv->buffer_count ||
        lisa_audio_buffer_count_state(
            &priv->play_buffer_owner, LISA_AUDIO_BUFFER_READY) != 0 ||
        lisa_audio_buffer_count_state(
            &priv->play_buffer_owner, LISA_AUDIO_BUFFER_DMA) != 0 ||
        lisa_audio_buffer_count_state(
            &priv->play_buffer_owner, LISA_AUDIO_BUFFER_BORROWED) != 0) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_POOL_REBUILD);
        return LISA_DEVICE_ERR_IO;
    }

    priv->recovery_pending = false;
    return LISA_DEVICE_OK;
}

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
int arcs_audio_echo_rebuild_free_pool(lisa_audio_play_priv_t *priv)
{
    if (priv == NULL || priv->echo_fifo == NULL ||
        priv->echo_buffer_states == NULL || priv->echo_free_queue == NULL ||
        priv->echo_buffer_count == 0) {
        if (priv != NULL) {
            PLAY_DIAG_ECHO_REBUILD_FAILURE(priv);
        }
        return LISA_DEVICE_ERR_INVALID;
    }

    xQueueReset(priv->echo_free_queue);
    if (!lisa_audio_buffer_owner_init(&priv->echo_buffer_owner,
                                      priv->echo_fifo,
                                      priv->echo_buffer_states,
                                      priv->echo_buffer_count)) {
        PLAY_DIAG_ECHO_STATE_ERROR(priv);
        PLAY_DIAG_ECHO_REBUILD_FAILURE(priv);
        return LISA_DEVICE_ERR_INVALID;
    }

    for (uint8_t i = 0; i < priv->echo_buffer_count; ++i) {
        void *buffer = priv->echo_fifo[i];
        if (xQueueSendToBack(priv->echo_free_queue, &buffer, 0) != pdPASS) {
            PLAY_DIAG_ECHO_STATE_ERROR(priv);
            echo_capture_ownership(
                priv, LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
                buffer, NULL);
            PLAY_DIAG_ECHO_REBUILD_FAILURE(priv);
            return LISA_DEVICE_ERR_NO_MEM;
        }
    }

    if (uxQueueMessagesWaiting(priv->echo_free_queue) !=
        priv->echo_buffer_count) {
        PLAY_DIAG_ECHO_REBUILD_FAILURE(priv);
        return LISA_DEVICE_ERR_IO;
    }
    priv->echo_recovery_pending = false;
    return LISA_DEVICE_OK;
}

bool arcs_audio_echo_mark_reading(lisa_audio_play_priv_t *priv, void *buffer)
{
    if (priv == NULL || !lisa_audio_buffer_transition(
                            &priv->echo_buffer_owner, buffer,
                            LISA_AUDIO_BUFFER_READY,
                            LISA_AUDIO_BUFFER_READING)) {
        if (priv != NULL) {
            PLAY_DIAG_ECHO_STATE_ERROR(priv);
            echo_capture_ownership(
                priv, LISA_AUDIO_OWNERSHIP_DISPATCH_NOT_READY,
                buffer, NULL);
            LOGE("Echo READY->READING ownership failure: buffer=%p", buffer);
            lisa_audio_request_recovery(
                &priv->echo_recovery_pending, &priv->recovery_reasons,
                LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
        }
        return false;
    }
    return true;
}

bool arcs_audio_echo_release_buffer(lisa_audio_play_priv_t *priv, void *buffer)
{
    if (priv == NULL || !lisa_audio_buffer_transition(
                            &priv->echo_buffer_owner, buffer,
                            LISA_AUDIO_BUFFER_READING,
                            LISA_AUDIO_BUFFER_FREE)) {
        if (priv != NULL) {
            PLAY_DIAG_ECHO_STATE_ERROR(priv);
            echo_capture_ownership(
                priv, LISA_AUDIO_OWNERSHIP_DISPATCH_NOT_READING,
                buffer, NULL);
            LOGE("Echo READING->FREE ownership failure: buffer=%p", buffer);
            lisa_audio_request_recovery(
                &priv->echo_recovery_pending, &priv->recovery_reasons,
                LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
        }
        return false;
    }
    if (xQueueSendToBack(priv->echo_free_queue, &buffer, 0) != pdPASS) {
        PLAY_DIAG_ECHO_STATE_ERROR(priv);
        echo_capture_ownership(
            priv, LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN,
            buffer, NULL);
        LOGE("Echo READING->FREE queue failure: buffer=%p", buffer);
        lisa_audio_request_recovery(&priv->echo_recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
        return false;
    }
    return true;
}

static void echo_return_dma_buffers(lisa_audio_play_priv_t *priv)
{
    for (uint8_t i = 0; i < priv->echo_buffer_count; ++i) {
        if (priv->echo_buffer_states[i] == LISA_AUDIO_BUFFER_DMA) {
            void *buffer = priv->echo_fifo[i];
            bool released = lisa_audio_buffer_transition(
                &priv->echo_buffer_owner, buffer,
                LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE);
            bool queued = released &&
                xQueueSendToBack(priv->echo_free_queue, &buffer, 0) == pdPASS;
            if (!queued) {
                PLAY_DIAG_ECHO_STATE_ERROR(priv);
                echo_capture_ownership(
                    priv,
                    released ? LISA_AUDIO_OWNERSHIP_FREE_QUEUE_RETURN
                             : LISA_AUDIO_OWNERSHIP_STOP_RETURN,
                    buffer, NULL);
                lisa_audio_request_recovery(
                    &priv->echo_recovery_pending, &priv->recovery_reasons,
                    LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
            }
        }
    }
}
#endif

static void arcs_audio_play_release_runtime(lisa_audio_play_priv_t *priv)
{
    if (priv == NULL) {
        return;
    }

    if (priv->play_queue) vQueueDelete(priv->play_queue);
    if (priv->free_queue) vQueueDelete(priv->free_queue);
    if (priv->event) vEventGroupDelete(priv->event);
    if (priv->play_buffer_states) lisa_mem_free(priv->play_buffer_states);
    if (priv->play_buffers) lisa_mem_free(priv->play_buffers);
    if (priv->buffer_pool) lisa_mem_free(priv->buffer_pool);
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    if (priv->echo_free_queue) vQueueDelete(priv->echo_free_queue);
    if (priv->echo_buffer_states) lisa_mem_free(priv->echo_buffer_states);
    if (priv->echo_fifo) {
        if (priv->echo_fifo[0]) {
            lisa_mem_free(priv->echo_fifo[0]);
        }
        lisa_mem_free(priv->echo_fifo);
    }
#endif

    priv->play_queue = NULL;
    priv->free_queue = NULL;
    priv->event = NULL;
    priv->buffer_pool = NULL;
    priv->play_buffers = NULL;
    priv->play_buffer_states = NULL;
    priv->play_buffer_owner = (lisa_audio_buffer_owner_t){0};
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    priv->echo_fifo = NULL;
    priv->echo_free_queue = NULL;
    priv->echo_buffer_states = NULL;
    priv->echo_buffer_owner = (lisa_audio_buffer_owner_t){0};
    priv->echo_buffer_count = 0;
    priv->echo_buffer_samples = 0;
    priv->echo_buffer_size = 0;
    priv->echo_recovery_pending = false;
#endif
}

bool arcs_audio_play_has_outstanding_borrow(lisa_audio_play_priv_t *priv)
{
    return priv != NULL &&
           lisa_audio_buffer_count_state(
               &priv->play_buffer_owner, LISA_AUDIO_BUFFER_BORROWED) != 0;
}

bool arcs_audio_play_is_borrowed_buffer(lisa_audio_play_priv_t *priv,
                                        const void *buffer)
{
    if (priv == NULL || buffer == NULL) {
        return false;
    }

    int index = lisa_audio_buffer_index(&priv->play_buffer_owner, buffer);
    return index >= 0 &&
           priv->play_buffer_states[index] == LISA_AUDIO_BUFFER_BORROWED;
}

bool arcs_audio_play_runtime_quiescent(lisa_audio_play_priv_t *priv)
{
    if (priv == NULL) {
        return false;
    }
    if (priv->play_queue == NULL || priv->free_queue == NULL) {
        return priv->play_queue == NULL && priv->free_queue == NULL &&
               priv->buffer_pool == NULL &&
               !arcs_audio_play_has_outstanding_borrow(priv) &&
               priv->state == PLAY_STATE_IDLE &&
               priv->ping_addr == NULL && priv->pong_addr == NULL;
    }

    return priv->state == PLAY_STATE_IDLE &&
           priv->ping_addr == NULL && priv->pong_addr == NULL &&
           !arcs_audio_play_has_outstanding_borrow(priv) &&
           uxQueueMessagesWaiting(priv->play_queue) == 0 &&
           uxQueueMessagesWaiting(priv->free_queue) == priv->buffer_count;
}

int arcs_audio_play_config(lisa_audio_play_priv_t *priv, const lisa_audio_play_config_t *config)
{
    int ret = 0;
    bool runtime_rebuild_started = false;
    lisa_audio_play_config_t previous_config = priv->config;

    if (!config) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 播放启动后不允许重新配置 */
    if (priv->state != PLAY_STATE_IDLE) {
        LOGE("Cannot reconfigure play after start");
        return LISA_DEVICE_ERR_INVALID;
    }

    memcpy(&priv->config, config, sizeof(lisa_audio_play_config_t));

#ifdef CONFIG_LISA_AUDIO_PLAY_PA_ENABLE
    /* 确保PA处于关闭状态 */
    play_pa_control(false);
#endif

    /* 注意: 即使不启用Echo,也必须设置echo通道,否则会导致杂音 */
    DAC_DMA_CHS dmach = {
        .dma_ch_out_left = GPDMA_DAC0_CHN,
#ifdef CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE
        .dma_ch_echo_left = GPDMA_ECHO_CHN,
#endif
    };

    DAC_Uninitialize(priv->hdrv);

    /* 强制使用单声道配置底层硬件 */
    uint32_t hw_channels = LISA_AUDIO_CH_LEFT;
    uint32_t flags = (channel_to_bitmap(hw_channels) << DAC_BMP_FLAG_OUT_POS) |
                     DAC_BMP_FLAG_USE_16BITS;
#ifdef CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE
    flags |= (channel_to_bitmap(hw_channels) << DAC_BMP_FLAG_ECHO_POS);
#endif

    ret = DAC_Initialize(priv->hdrv,
                         play_event_callback,
                         (uint32_t)priv,
                         flags,
                         &dmach);
    if (ret != 0) {
        LOGE("DAC_Initialize failed: %d", ret);
        goto exit;
    }

    ret = DAC_PowerControl(priv->hdrv, CSK_POWER_FULL);
    if (ret != 0) {
        LOGE("DAC_PowerControl failed: %d", ret);
        goto exit;
    }

    uint32_t sr_ctrl = play_sample_rate_to_ctrl(config->format.sample_rate);
    uint32_t osr_ctrl = play_get_osr_for_rate(config->format.sample_rate);

    ret = DAC_Control(priv->hdrv,
                      sr_ctrl | osr_ctrl | CSK_DAC_SOFT_MUTE_SET,
                      CSK_DAC_ARG_SOFT_MUTE_EN | CSK_DAC_ARG_SOFT_MUTE_SPD(3));
    if (ret != 0) {
        LOGE("DAC_Control failed: %d", ret);
        goto exit;
    }

#ifdef CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE
    ECHO_PARAMS echo_params = { 0 };
    echo_params.echo_mixed = 0; // 1; // only 1 ECHO channel for only 1 DAC channel
    echo_params.samp_rate = config->format.sample_rate;
    echo_params.trim_16bits = 1; // 16bits echo?
    ret = DAC_Control(priv->hdrv, CSK_DAC_SET_ECHO_PARAMS, (uint32_t)&echo_params);
    if (CSK_DRIVER_OK != ret){
        LOGE("DAC_Control for ECHO failed: %d", ret);
        goto exit;
    }
#endif

    uint32_t dev_bitmap = channel_to_bitmap(hw_channels);
    ret = DAC_SetMute(priv->hdrv, dev_bitmap, dev_bitmap);
    if (ret != 0) {
        LOGE("DAC_SetMute failed: %d", ret);
        goto exit;
    }

    uint32_t gain_a = DAC_GAIN_A_VAL(config->gain.analog_gain);
    uint32_t gain_d = DAC_GAIN_D_VAL(config->gain.digital_gain);
    uint32_t vol_flag = 0;
    
    if (hw_channels & LISA_AUDIO_CH_LEFT) {
        vol_flag |= DAC_VOL_FLAG_A_LEFT | DAC_VOL_FLAG_D_LEFT;
    }
    /* 如果硬件只有左声道，忽略右声道增益配置 */

    ret = DAC_SetVolume(priv->hdrv, gain_a, gain_d, vol_flag);
    if (ret != 0) {
        LOGE("DAC_SetVolume failed: %d", ret);
        goto exit;
    }

    /* 计算缓冲区参数 (强制单声道输出) */
    priv->buffer_count = config->buffer_count;
    priv->buffer_samples = config->buffer_samples * MONO_CHANNELS;
    priv->buffer_size = priv->buffer_samples * (uint8_t)config->format.sample_bits;

    runtime_rebuild_started = true;
    arcs_audio_play_release_runtime(priv);

    const uint32_t pool_alignment = 32;
    const uint32_t pool_size = priv->buffer_count * priv->buffer_size;
    priv->buffer_pool = lisa_mem_align_alloc(pool_alignment, pool_size);
    if (!priv->buffer_pool) {
        LOGE("Failed to allocate buffer pool: %u bytes", pool_size);
        ret = LISA_DEVICE_ERR_NO_MEM;
        goto exit;
    }
    priv->play_buffers = lisa_mem_alloc(sizeof(void *) * priv->buffer_count);
    priv->play_buffer_states = lisa_mem_alloc(priv->buffer_count);
    if (priv->play_buffers == NULL || priv->play_buffer_states == NULL) {
        LOGE("Failed to allocate play buffer ownership metadata");
        ret = LISA_DEVICE_ERR_NO_MEM;
        goto exit;
    }

    for (uint8_t i = 0; i < priv->buffer_count; ++i) {
        priv->play_buffers[i] = priv->buffer_pool + i * priv->buffer_size;
    }
    if (!lisa_audio_buffer_owner_init(
            &priv->play_buffer_owner, priv->play_buffers,
            priv->play_buffer_states, priv->buffer_count)) {
        LOGE("Failed to initialize play buffer ownership");
        ret = LISA_DEVICE_ERR_INVALID;
        goto exit;
    }

    priv->play_queue = xQueueCreate(priv->buffer_count, sizeof(play_item_t));
    priv->free_queue = xQueueCreate(priv->buffer_count, sizeof(play_item_t));
    priv->event = xEventGroupCreate();

    if (!priv->play_queue || !priv->free_queue || !priv->event) {
        LOGE("Failed to create queues/events");
        ret = LISA_DEVICE_ERR_NO_MEM;
        goto exit;
    }

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
    priv->echo_buffer_count = ECHO_BUFFER_COUNT;
    priv->echo_buffer_samples = ECHO_BUFFER_SAMPLES;
    priv->echo_buffer_size = priv->echo_buffer_samples * BYTES_PER_SAMPLE_16;

    const uint32_t echo_pool_size = priv->echo_buffer_count * priv->echo_buffer_size;
    void *echo_buffer_pool = lisa_mem_align_alloc(pool_alignment, echo_pool_size);
    if (!echo_buffer_pool) {
        LOGE("Failed to allocate echo buffer pool: %u bytes", echo_pool_size);
        ret = LISA_DEVICE_ERR_NO_MEM;
        goto exit;
    }

    priv->echo_fifo = lisa_mem_alloc(sizeof(void *) * priv->echo_buffer_count);
    if (!priv->echo_fifo) {
        lisa_mem_free(echo_buffer_pool);
        ret = LISA_DEVICE_ERR_NO_MEM;
        goto exit;
    }
    priv->echo_fifo[0] = echo_buffer_pool;
    for (int i = 1; i < priv->echo_buffer_count; i++) {
        priv->echo_fifo[i] = (uint8_t *)echo_buffer_pool + i * priv->echo_buffer_size;
    }
    priv->echo_buffer_states = lisa_mem_alloc(priv->echo_buffer_count);
    priv->echo_free_queue = xQueueCreate(priv->echo_buffer_count, sizeof(void *));
    if (priv->echo_buffer_states == NULL || priv->echo_free_queue == NULL ||
        arcs_audio_echo_rebuild_free_pool(priv) != LISA_DEVICE_OK) {
        LOGE("Failed to create echo free pool");
        ret = LISA_DEVICE_ERR_NO_MEM;
        arcs_audio_play_release_runtime(priv);
        goto exit;
    }
#endif

    for (int i = 0; i < priv->buffer_count; i++) {
        play_item_t item = {
            .addr = priv->play_buffers[i],
            .size = 0
        };
        if (xQueueSendToBack(priv->free_queue, &item, 0) != pdPASS) {
            LOGE("Failed to seed play free pool");
            ret = LISA_DEVICE_ERR_NO_MEM;
            goto exit;
        }
    }

    priv->ping_addr = NULL;
    priv->pong_addr = NULL;
    priv->state = PLAY_STATE_IDLE;
    priv->status = LISA_AUDIO_STATUS_IDLE;

    LOGI("Play configured: rate=%d, gain=%d/%d dB, buffers=%d×%d",
         config->format.sample_rate,
         config->gain.analog_gain,
         config->gain.digital_gain,
         config->buffer_count,
         config->buffer_samples);

exit:
    if (ret != LISA_DEVICE_OK) {
        if (runtime_rebuild_started) {
            arcs_audio_play_release_runtime(priv);
            priv->ping_addr = NULL;
            priv->pong_addr = NULL;
            priv->state = PLAY_STATE_IDLE;
            priv->status = LISA_AUDIO_STATUS_IDLE;
        } else {
            priv->config = previous_config;
        }
    }
    return ret;
}


static void audio_downmix_stereo_to_mono_16bit(const int16_t *src, int16_t *dst, uint32_t frames)
{
    for (uint32_t i = 0; i < frames; i++) {
        int32_t left = src[STEREO_CHANNELS * i];
        int32_t right = src[STEREO_CHANNELS * i + 1];
        dst[i] = (int16_t)((left + right) / 2);
    }
}

static inline uint32_t calc_stereo_process_samples(uint32_t max_mono_samples, uint32_t samples_left)
{
    uint32_t max_stereo_samples = max_mono_samples * STEREO_CHANNELS;
    uint32_t samples = (samples_left > max_stereo_samples) ? max_stereo_samples : samples_left;
    /* 确保采样数为偶数 (左右声道配对) */
    return samples & ~1U;
}

static uint32_t process_stereo_data(const int16_t *input,
                                    void *output_buffer,
                                    uint32_t samples_to_process,
                                    uint32_t buffer_size)
{
    uint32_t frames = samples_to_process / STEREO_CHANNELS;
    audio_downmix_stereo_to_mono_16bit(input, (int16_t *)output_buffer, frames);

    uint32_t used_size = frames * BYTES_PER_SAMPLE_16;
    lisa_audio_pad_buffer(output_buffer, used_size, buffer_size);

    return used_size;
}

static uint32_t process_mono_data(const void *input,
                                  void *output_buffer,
                                  uint32_t samples_to_process,
                                  uint32_t bytes_per_sample,
                                  uint32_t buffer_size)
{
    uint32_t copy_size = samples_to_process * bytes_per_sample;
    memcpy(output_buffer, input, copy_size);
    lisa_audio_pad_buffer(output_buffer, copy_size, buffer_size);

    return copy_size;
}

static BaseType_t play_receive_free_buffer(lisa_audio_play_priv_t *priv,
                                           play_item_t *item,
                                           TickType_t timeout)
{
    TickType_t start = xTaskGetTickCount();
    TickType_t wait_slice = pdMS_TO_TICKS(PLAY_QUEUE_WAIT_SLICE_MS);
    if (wait_slice == 0) {
        wait_slice = 1;
    }

    while (!priv->producer_blocked) {
        TickType_t wait = wait_slice;
        if (timeout == 0) {
            wait = 0;
        } else if (timeout != portMAX_DELAY) {
            TickType_t elapsed = xTaskGetTickCount() - start;
            if (elapsed >= timeout) {
                return pdFAIL;
            }
            TickType_t remaining = timeout - elapsed;
            if (wait > remaining) {
                wait = remaining;
            }
        }

        if (xQueueReceive(priv->free_queue, item, wait) == pdPASS) {
            return pdPASS;
        }
        if (timeout == 0) {
            return pdFAIL;
        }
    }

    return pdFAIL;
}

static BaseType_t play_send_ready_buffer(lisa_audio_play_priv_t *priv,
                                         const play_item_t *item,
                                         TickType_t timeout)
{
    TickType_t start = xTaskGetTickCount();
    TickType_t wait_slice = pdMS_TO_TICKS(PLAY_QUEUE_WAIT_SLICE_MS);
    if (wait_slice == 0) {
        wait_slice = 1;
    }

    while (!priv->producer_blocked) {
        TickType_t wait = wait_slice;
        if (timeout == 0) {
            wait = 0;
        } else if (timeout != portMAX_DELAY) {
            TickType_t elapsed = xTaskGetTickCount() - start;
            if (elapsed >= timeout) {
                return pdFAIL;
            }
            TickType_t remaining = timeout - elapsed;
            if (wait > remaining) {
                wait = remaining;
            }
        }

        if (xQueueSendToBack(priv->play_queue, item, wait) == pdPASS) {
            return pdPASS;
        }
        if (timeout == 0) {
            return pdFAIL;
        }
    }

    return pdFAIL;
}

int arcs_audio_play_write(lisa_audio_play_priv_t *priv, const void *buffer, uint32_t samples)
{
    if (!priv || !buffer) {
        return LISA_DEVICE_ERR_INVALID;
    }

    int play_index = lisa_audio_buffer_index(&priv->play_buffer_owner, buffer);
    bool is_pool_buffer = play_index >= 0;
    bool is_borrowed = is_pool_buffer &&
                       priv->play_buffer_states[play_index] ==
                           LISA_AUDIO_BUFFER_BORROWED;
    if (is_pool_buffer && !is_borrowed) {
        return LISA_DEVICE_ERR_BUSY;
    }

    if (samples == 0) {
        if (is_borrowed && !play_return_borrowed_buffer(priv, (void *)buffer)) {
            return LISA_DEVICE_ERR_IO;
        }
        return LISA_DEVICE_ERR_INVALID;
    }

    if (!priv->free_queue || !priv->play_queue) {
        LOGE("Play runtime is not configured");
        return LISA_DEVICE_ERR_INVALID;
    }

    const TickType_t wait_timeout = portMAX_DELAY;
    const bool is_stereo_input = (priv->config.format.channels == LISA_AUDIO_CH_STEREO);
    const uint32_t input_bytes_per_sample = (uint8_t)priv->config.format.sample_bits;
    const uint32_t max_mono_samples = priv->buffer_size / BYTES_PER_SAMPLE_16;

    if (is_borrowed) {
        if (is_stereo_input || samples > max_mono_samples ||
            samples * input_bytes_per_sample > priv->buffer_size) {
            if (!play_return_borrowed_buffer(priv, (void *)buffer)) {
                return LISA_DEVICE_ERR_IO;
            }
            return is_stereo_input ? LISA_DEVICE_ERR_NOT_SUPPORT
                                   : LISA_DEVICE_ERR_INVALID;
        }
        if (priv->producer_blocked) {
            return play_return_borrowed_buffer(priv, (void *)buffer)
                       ? 0
                       : LISA_DEVICE_ERR_IO;
        }

        uint32_t used_size = samples * input_bytes_per_sample;
        lisa_audio_pad_buffer((void *)buffer, used_size, priv->buffer_size);
        HAL_FlushDCache_by_Addr((void *)buffer, priv->buffer_size);

        if (priv->producer_blocked) {
            return play_return_borrowed_buffer(priv, (void *)buffer)
                       ? 0
                       : LISA_DEVICE_ERR_IO;
        }

        play_item_t item = {
            .addr = (void *)buffer,
            .size = used_size,
        };
        if (!lisa_audio_buffer_transition(
                &priv->play_buffer_owner, buffer,
                LISA_AUDIO_BUFFER_BORROWED, LISA_AUDIO_BUFFER_READY)) {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
            return LISA_DEVICE_ERR_IO;
        }
        if (xQueueSendToBack(priv->play_queue, &item, 0) != pdPASS) {
            (void)play_return_buffer(priv, (void *)buffer,
                                     LISA_AUDIO_BUFFER_READY);
            LOGE("Failed to enqueue borrowed buffer");
            return LISA_DEVICE_ERR_IO;
        }
        return samples;
    }

    const uint8_t *input_ptr = (const uint8_t *)buffer;
    uint32_t remaining_samples = samples;
    uint32_t total_written = 0;

    while (remaining_samples > 0) {
        if (priv->producer_blocked) {
            break;
        }

        play_item_t item;
        if (play_receive_free_buffer(priv, &item, wait_timeout) != pdPASS) {
            if (!priv->producer_blocked) {
                LOGW("Wait free buffer timeout");
            }
            break;
        }
        if (priv->producer_blocked) {
            xQueueSendToBack(priv->free_queue, &item, 0);
            break;
        }

        uint32_t samples_to_process;
        if (is_stereo_input) {
            samples_to_process = calc_stereo_process_samples(max_mono_samples, remaining_samples);
        } else {
            samples_to_process = (remaining_samples > max_mono_samples) ? max_mono_samples : remaining_samples;
        }

        if (samples_to_process == 0) {
            xQueueSendToBack(priv->free_queue, &item, 0);
            break;
        }

        if (is_stereo_input) {
            item.size = process_stereo_data((const int16_t *)input_ptr,
                                           item.addr,
                                           samples_to_process,
                                           priv->buffer_size);
        } else {
            item.size = process_mono_data(input_ptr,
                                         item.addr,
                                         samples_to_process,
                                         input_bytes_per_sample,
                                         priv->buffer_size);
        }

        HAL_FlushDCache_by_Addr(item.addr, priv->buffer_size);

        if (!lisa_audio_buffer_transition(
                &priv->play_buffer_owner, item.addr,
                LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_READY)) {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
            break;
        }

        if (priv->producer_blocked) {
            (void)play_return_buffer(priv, item.addr,
                                     LISA_AUDIO_BUFFER_READY);
            break;
        }

        if (play_send_ready_buffer(priv, &item, wait_timeout) != pdPASS) {
            (void)play_return_buffer(priv, item.addr,
                                     LISA_AUDIO_BUFFER_READY);
            if (!priv->producer_blocked) {
                LOGE("Failed to enqueue buffer");
            }
            break;
        }

        uint32_t consumed_bytes = samples_to_process * input_bytes_per_sample;
        input_ptr += consumed_bytes;
        remaining_samples -= samples_to_process;
        total_written += samples_to_process;
    }

    return total_written;
}

int arcs_audio_play_get_buffer(lisa_audio_play_priv_t *priv, void **buffer, uint32_t timeout_ms)
{
    if (!priv || !buffer || !priv->free_queue) {
        return LISA_DEVICE_ERR_INVALID;
    }

    if (priv->producer_blocked) {
        *buffer = NULL;
        return LISA_DEVICE_ERR_BUSY;
    }

    play_item_t item;
    TickType_t ticks = (timeout_ms == 0xFFFFFFFF) ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);

    if (play_receive_free_buffer(priv, &item, ticks) == pdPASS) {
        if (priv->producer_blocked) {
            xQueueSendToBack(priv->free_queue, &item, 0);
            *buffer = NULL;
            return LISA_DEVICE_ERR_BUSY;
        }
        if (!lisa_audio_buffer_transition(
                &priv->play_buffer_owner, item.addr,
                LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_BORROWED)) {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
            *buffer = NULL;
            return LISA_DEVICE_ERR_IO;
        }
        if (priv->producer_blocked) {
            (void)play_return_borrowed_buffer(priv, item.addr);
            *buffer = NULL;
            return LISA_DEVICE_ERR_BUSY;
        }
        *buffer = item.addr;
        return priv->buffer_samples;
    }

    *buffer = NULL;
    if (priv->producer_blocked) {
        return LISA_DEVICE_ERR_BUSY;
    }
    return 0;
}

static bool play_return_dma_buffers(lisa_audio_play_priv_t *priv)
{
    void *ping_addr = priv->ping_addr;
    void *pong_addr = priv->pong_addr;
    bool returned = true;

    if (ping_addr != NULL && ping_addr == pong_addr) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
        return false;
    }

    if (ping_addr != NULL) {
        if (play_return_buffer(priv, ping_addr, LISA_AUDIO_BUFFER_DMA)) {
            priv->ping_addr = NULL;
        } else {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
            returned = false;
        }
    }

    if (pong_addr != NULL) {
        if (play_return_buffer(priv, pong_addr, LISA_AUDIO_BUFFER_DMA)) {
            priv->pong_addr = NULL;
        } else {
            lisa_audio_request_recovery(&priv->recovery_pending,
                                        &priv->recovery_reasons,
                                        LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
            returned = false;
        }
    }

    return returned;
}

static bool play_release_dma_ownership_after_abort(
    lisa_audio_play_priv_t *priv)
{
    bool returned = play_return_dma_buffers(priv);

    /* HAL abort succeeded, so stale software claims must not prevent the
     * quiesced dispatcher from rebuilding the complete playback pool. */
    priv->ping_addr = NULL;
    priv->pong_addr = NULL;
    return returned;
}

static bool play_take_start_buffer(lisa_audio_play_priv_t *priv,
                                   play_item_t *item)
{
    lisa_audio_buffer_state_t expected;
    if (xQueueReceive(priv->play_queue, item, 0) == pdPASS) {
        expected = LISA_AUDIO_BUFFER_READY;
    } else if (xQueueReceive(priv->free_queue, item, 0) == pdPASS) {
        expected = LISA_AUDIO_BUFFER_FREE;
        lisa_audio_pad_startup_buffer(item->addr, priv->buffer_size);
    } else {
        item->addr = NULL;
        return false;
    }

    if (!lisa_audio_buffer_transition(&priv->play_buffer_owner, item->addr,
                                      expected, LISA_AUDIO_BUFFER_DMA)) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_PLAY_OWNERSHIP);
        item->addr = NULL;
        return false;
    }
    return true;
}

static int play_abort_dma(lisa_audio_play_priv_t *priv,
                          uint32_t dev_bitmap)
{
    uint32_t echo_bitmap = 0;
#ifdef CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE
    echo_bitmap = dev_bitmap;
#endif
    int32_t abort_ret = DAC_Abort(priv->hdrv, dev_bitmap, echo_bitmap);
    /* A successful HAL abort guarantees no later callback can reload DMA. */
    if (!lisa_audio_abort_releases_dma(abort_ret == CSK_DRIVER_OK)) {
        lisa_audio_request_recovery(&priv->recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_CONTROL);
        priv->producer_blocked = true;
        return LISA_DEVICE_ERR_IO;
    }
    return LISA_DEVICE_OK;
}

#ifdef CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE
static int echo_start_hardware(lisa_audio_play_priv_t *priv,
                               uint32_t dev_bitmap)
{
    void *first = NULL;
    void *second = NULL;

    if (xQueueReceive(priv->echo_free_queue, &first, 0) != pdPASS ||
        xQueueReceive(priv->echo_free_queue, &second, 0) != pdPASS) {
        if (first != NULL) {
            xQueueSendToBack(priv->echo_free_queue, &first, 0);
        }
        return LISA_DEVICE_ERR_NO_MEM;
    }
    if (first == second) {
        PLAY_DIAG_ECHO_STATE_ERROR(priv);
        echo_capture_ownership(
            priv, LISA_AUDIO_OWNERSHIP_START_DUPLICATE,
            first, second);
        lisa_audio_request_recovery(&priv->echo_recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
        xQueueSendToBack(priv->echo_free_queue, &first, 0);
        return LISA_DEVICE_ERR_IO;
    }

    bool first_owned = lisa_audio_buffer_transition(
        &priv->echo_buffer_owner, first,
        LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA);
    bool second_owned = lisa_audio_buffer_transition(
        &priv->echo_buffer_owner, second,
        LISA_AUDIO_BUFFER_FREE, LISA_AUDIO_BUFFER_DMA);
    if (!first_owned || !second_owned) {
        PLAY_DIAG_ECHO_STATE_ERROR(priv);
        echo_capture_ownership(
            priv, LISA_AUDIO_OWNERSHIP_START_NOT_FREE,
            first_owned ? second : first,
            first_owned ? first : second);
        lisa_audio_request_recovery(&priv->echo_recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_ECHO_OWNERSHIP);
        if (first_owned) {
            (void)lisa_audio_buffer_transition(
                &priv->echo_buffer_owner, first,
                LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE);
        }
        if (second_owned) {
            (void)lisa_audio_buffer_transition(
                &priv->echo_buffer_owner, second,
                LISA_AUDIO_BUFFER_DMA, LISA_AUDIO_BUFFER_FREE);
        }
        int first_index = lisa_audio_buffer_index(&priv->echo_buffer_owner, first);
        int second_index = lisa_audio_buffer_index(&priv->echo_buffer_owner, second);
        if (first_index >= 0 &&
            priv->echo_buffer_states[first_index] == LISA_AUDIO_BUFFER_FREE) {
            xQueueSendToBack(priv->echo_free_queue, &first, 0);
        }
        if (second_index >= 0 &&
            priv->echo_buffer_states[second_index] == LISA_AUDIO_BUFFER_FREE) {
            xQueueSendToBack(priv->echo_free_queue, &second, 0);
        }
        return LISA_DEVICE_ERR_IO;
    }

    int ret = DAC_Echo_Receive_PiPo(priv->hdrv, (PIPO_IN_BLOCK[]){
        { .sample_data = first, .sample_cnt = priv->echo_buffer_samples, .flags = 0 },
        { .sample_data = second, .sample_cnt = priv->echo_buffer_samples, .flags = 0 },
    }, &(uint8_t){2}, dev_bitmap);
    if (ret != CSK_DRIVER_OK) {
        lisa_audio_request_recovery(&priv->echo_recovery_pending,
                                    &priv->recovery_reasons,
                                    LISA_AUDIO_RECOVERY_ECHO_RELOAD);
        return LISA_DEVICE_ERR_IO;
    }

    return LISA_DEVICE_OK;
}
#endif


int arcs_audio_play_control(lisa_audio_play_priv_t *priv, uint32_t cmd, void *arg)
{
    int ret = 0;

    switch (cmd) {
    case LISA_AUDIO_IOCTL_PLAY_START:
        if (priv->recovery_pending
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            || priv->echo_recovery_pending
#endif
        ) {
            return LISA_DEVICE_ERR_BUSY;
        }
        if (priv->state == PLAY_STATE_IDLE) {
            priv->state = PLAY_STATE_PLAY_REQ;

            uint32_t dev_bitmap = channel_to_bitmap(LISA_AUDIO_CH_LEFT);
            play_item_t item1 = {0}, item2 = {0};

            (void)play_take_start_buffer(priv, &item1);
            if (item1.addr) {
                (void)play_take_start_buffer(priv, &item2);
            }

            if (item1.addr && item2.addr) {
                HAL_FlushDCache_by_Addr(item1.addr, priv->buffer_size);
                HAL_FlushDCache_by_Addr(item2.addr, priv->buffer_size);

                PIPO_OUT_BLOCK pipo[] = {
                    [0] = { .sample_data = item1.addr, .sample_cnt = priv->buffer_samples, .flags = 0 },
                    [1] = { .sample_data = item2.addr, .sample_cnt = priv->buffer_samples, .flags = 0 },
                };
                priv->ping_addr = item1.addr;
                priv->pong_addr = item2.addr;

                ret = DAC_Send_PiPo(priv->hdrv, pipo, &(uint8_t){2}, dev_bitmap, DAC_TX_FLAG_START_NOW);
                if (ret != CSK_DRIVER_OK) {
                    LOGE("DAC_Send_PiPo failed: %d", ret);
                    if (play_abort_dma(priv, dev_bitmap) != LISA_DEVICE_OK) {
                        ret = LISA_DEVICE_ERR_IO;
                        break;
                    }
                    priv->state = PLAY_STATE_IDLE;
                    (void)play_return_dma_buffers(priv);
                    ret = LISA_DEVICE_ERR_IO;
                } else {
#ifdef CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE
                    ret = echo_start_hardware(priv, dev_bitmap);
                    if (ret != LISA_DEVICE_OK) {
                        LOGE("DAC_Echo_Receive_PiPo failed: %d", ret);
                        if (play_abort_dma(priv, dev_bitmap) != LISA_DEVICE_OK) {
                            ret = LISA_DEVICE_ERR_IO;
                            break;
                        }
                        priv->state = PLAY_STATE_IDLE;
                        echo_return_dma_buffers(priv);
                        (void)play_return_dma_buffers(priv);
                        break;
                    }
#endif
                    DAC_SetMute(priv->hdrv, 0, dev_bitmap);
                    priv->status = LISA_AUDIO_STATUS_RUNNING;
                    LOGI("Play started");
                }
            } else {
                LOGE("Failed to get start buffers");
                priv->state = PLAY_STATE_IDLE;
                ret = LISA_DEVICE_ERR_NO_MEM;
                if (item1.addr && !play_return_buffer(
                        priv, item1.addr, LISA_AUDIO_BUFFER_DMA)) {
                    ret = LISA_DEVICE_ERR_IO;
                }
            }
        }

        break;

    case LISA_AUDIO_IOCTL_PLAY_STOP: {
        bool dma_buffers_returned = true;
        bool needs_stop = priv->state != PLAY_STATE_IDLE;
        needs_stop = needs_stop || priv->ping_addr != NULL ||
                     priv->pong_addr != NULL || priv->recovery_pending;
#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
        needs_stop = needs_stop ||
                     lisa_audio_buffer_count_state(
                         &priv->echo_buffer_owner,
                         LISA_AUDIO_BUFFER_DMA) != 0;
#endif
        if (needs_stop) {
            uint32_t dev_bitmap = channel_to_bitmap(LISA_AUDIO_CH_LEFT);

            DAC_SetMute(priv->hdrv, dev_bitmap, dev_bitmap);
#ifdef CONFIG_LISA_AUDIO_PLAY_PA_ENABLE
            play_pa_control(false);
#endif
            if (play_abort_dma(priv, dev_bitmap) != LISA_DEVICE_OK) {
                return LISA_DEVICE_ERR_IO;
            }
            priv->state = PLAY_STATE_IDLE;

#if defined(CONFIG_LISA_AUDIO_PLAY_ECHO_ENABLE) || defined(CONFIG_LISA_AUDIO_PLAY_SOFT_ECHO)
            echo_return_dma_buffers(priv);
#endif

            if (!play_release_dma_ownership_after_abort(priv)) {
                dma_buffers_returned = false;
            }

        }

        play_item_t item;
        if (priv->play_queue != NULL && priv->free_queue != NULL) {
            while (xQueueReceive(priv->play_queue, &item, 0) == pdPASS) {
                if (!play_return_buffer(priv, item.addr,
                                        LISA_AUDIO_BUFFER_READY)) {
                    dma_buffers_returned = false;
                }
            }

        }

        priv->status = LISA_AUDIO_STATUS_IDLE;
        if (!dma_buffers_returned) {
            LOGE("Playback ownership dirty after HAL abort; forcing pool rebuild");
        }
        priv->recovery_pending = false;
        break;
    }

    case LISA_AUDIO_IOCTL_PLAY_SET_GAIN:
        if (arg) {
            lisa_audio_gain_t *gain = (lisa_audio_gain_t *)arg;
            uint32_t gain_a = DAC_GAIN_A_VAL(gain->analog_gain);
            uint32_t gain_d = DAC_GAIN_D_VAL(gain->digital_gain);
            uint32_t vol_flag = DAC_VOL_FLAG_A_LEFT | DAC_VOL_FLAG_D_LEFT;

            ret = DAC_SetVolume(priv->hdrv, gain_a, gain_d, vol_flag);
            LOGI("Play gain set: %d/%d dB", gain->analog_gain, gain->digital_gain);
        }
        break;

    case LISA_AUDIO_IOCTL_PLAY_FLUSH:
        if (priv->state == PLAY_STATE_PLAY_RUN) {
            while (uxQueueMessagesWaiting(priv->play_queue) > 0) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            /* 等待最后一个buffer播完 (估算时间) */
            uint32_t buffer_ms = priv->buffer_samples * 1000 / priv->config.format.sample_rate;
            vTaskDelay(pdMS_TO_TICKS(buffer_ms + 10));
        }
        break;

    case LISA_AUDIO_IOCTL_PLAY_GET_STATUS:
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

int arcs_audio_play_init(lisa_audio_play_priv_t *priv)
{
    memset(priv, 0, sizeof(lisa_audio_play_priv_t));

    priv->hdrv = DAC01();
    priv->status = LISA_AUDIO_STATUS_IDLE;
    priv->state = PLAY_STATE_IDLE;

    priv->initialized = true;

    LOGI("LISA Audio Play initialized");

    return LISA_DEVICE_OK;
}
