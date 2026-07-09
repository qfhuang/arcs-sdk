/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file lisa_rgb_venusa.c
 * @brief Venusa 平台 LISA RGB (并口) LCD 设备驱动实现
 *
 * 本文件在不改变公共 lisa_rgb API / lisa_display_bus_rgb_config_t 的前提下，
 * 将 RGB 控制器适配到 Venusa HAL RGB + DMA2D 通路
 *
 * Venusa 默认通过 DMA2D 从 PSRAM 整帧 M2P 喂 RGB FIFO；
 * 当bounce_buffer_size > 0 时，启用内部 SRAM,
 * bounce buffer 分块喂 FIFO。两种模式都会在 start 时连续两次
 * DMA2D_Start_Normal 排入 2 深度 shadow 队列，保证 RGB 连续刷新不断流
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "lisa_device.h"
#include "lisa_rgb.h"

#include "Driver_RGB.h"
#include "Driver_DMA2D.h"
#include "cache.h"
#include "lisa_semaphore.h"
#include "lisa_mutex.h"
#include "lisa_mem.h"
#include "sysheap.h"
#include "esp_heap_caps.h"
#include "board.h"
#include "venusa_ap.h"

#define LOG_TAG "lisa_rgb"
#include "lisa_log.h"

#if CONFIG_LISA_PM
#include "lisa_pm.h"
#endif

/* ========================================================================
 * 常量
 * ======================================================================== */

/* RGB565 输入时 DMA 突发阈值，取值 2/4/8/16（见 venusa HAL RGB_Initialize）*/
#define VENUSA_RGB_BURST_THRESHOLD 8

/* 帧缓冲 32 字节对齐，兼顾 DMA 与 DCache line 对齐 */
#define VENUSA_RGB_FB_ALIGN 32U

/* DMA2D shadow 队列深度为 2，这里用固定索引跟踪正在/即将被 DMA 读取的 buffer */
#define VENUSA_RGB_DMA_QUEUE_DEPTH 2U
#define VENUSA_RGB_INVALID_IDX    0xFFU

/* heap_caps aligned alloc 失败会触发全局 trap，分配前预留少量 allocator 元数据余量 */
#define VENUSA_RGB_ALLOC_GUARD_BYTES 128U

/* ========================================================================
 * 私有数据结构
 * ======================================================================== */

typedef struct {
    void *hal_rgb;                     /**< HAL RGB 驱动句柄 */
    lisa_mutex_t *lock;                /**< 互斥锁 */
    lisa_semaphore_t *done_sem;        /**< 传输完成信号量（保留用于 wait_done API） */
    lisa_semaphore_t *write_sem;       /**< 写入信号量（防止重复写入） */

    /* DMA2D 配置 */
    csk_dma2d_ch_t dma2d_ch;           /**< DMA2D 通道号 */

    /* 帧缓冲配置（PSRAM 帧级双缓冲） */
    uint8_t *fb_buf[2];                /**< 双缓冲：一块显示、一块写入 */
    uint32_t fb_size;                  /**< 单个帧缓冲区大小（字节） */

    /* Bounce Buffer 配置（可选，内部 SRAM Ping/Pong） */
    bool use_bounce_buffer;            /**< 是否启用 bounce buffer 模式 */
    uint8_t *bounce_buffer[2];         /**< 内部 SRAM bounce buffer（Ping/Pong） */
    uint32_t bb_size;                  /**< 单个 bounce buffer 大小（字节） */
    uint32_t bounce_pos;               /**< 当前在帧缓冲中的填充位置（字节） */
    volatile uint8_t bounce_dma_idx;   /**< 下一次 DMA2D 完成的 bounce buffer 索引 */
    volatile uint8_t bounce_frame_end[2]; /**< 对应 bounce buffer 是否承载当前帧最后一块 */

    /* 双缓冲管理 */
    volatile uint8_t display_idx;      /**< 当前 DMA 正在显示的帧缓冲索引 (0 or 1) */
    volatile uint8_t write_idx;        /**< 当前应用层写入的帧缓冲索引 (0 or 1) */
    volatile uint8_t swap_pending;     /**< 是否有新帧待切换 (0 or 1) */
    volatile uint8_t dma_fb_idx[VENUSA_RGB_DMA_QUEUE_DEPTH]; /**< whole-frame 模式队列中的 fb */
    volatile uint8_t dma_done_idx;      /**< whole-frame 模式下一次完成的 shadow 队列槽位 */
    volatile uint8_t release_pending;   /**< 旧 fb 仍在 DMA 队列中，暂不能释放给写端 */
    volatile uint8_t release_idx;       /**< 等待从 DMA 队列中退出的旧 fb 索引 */

    /* 传输状态 */
    bool configured;                    /**< setup 成功后才允许 start */
    uint32_t config_seq;                /**< setup 成功后递增，用于发现等待期间重配 */
    bool is_running;                   /**< 是否正在运行 */
    volatile uint8_t reload_enabled;    /**< ISR 是否允许继续重装载 DMA2D */
} lisa_rgb_priv_t;

/* ========================================================================
 * 辅助宏定义
 * ======================================================================== */

#define RGB_LOCK(priv)                                      \
    do {                                                    \
        if ((priv)->lock) {                                 \
            lisa_mutex_lock((priv)->lock, LISA_OS_WAIT_FOREVER); \
        }                                                   \
    } while (0)

#define RGB_UNLOCK(priv)                                    \
    do {                                                    \
        if ((priv)->lock) {                                 \
            lisa_mutex_unlock((priv)->lock);                \
        }                                                   \
    } while (0)

/* ========================================================================
 * HAL 层映射函数
 * ======================================================================== */

static rgb_emFormatIn to_hal_input_format(lisa_rgb_input_format_t fmt)
{
    switch (fmt) {
    case LISA_RGB_INPUT_FORMAT_RGB888:
        return RGB_INPUT_FORMAT_RGB888;
    case LISA_RGB_INPUT_FORMAT_XRGB8888:
        return RGB_INPUT_FORMAT_XRGB8888;
    case LISA_RGB_INPUT_FORMAT_RGB565:
    default:
        return RGB_INPUT_FORMAT_RGB565;
    }
}

static rgb_emFormatOut to_hal_output_format(lisa_rgb_output_format_t fmt)
{
    switch (fmt) {
    case LISA_RGB_OUTPUT_FORMAT_RGB888:
        return RGB_OUTPUT_FORMAT_RGB888;
    case LISA_RGB_OUTPUT_FORMAT_RGB666:
        return RGB_OUTPUT_FORMAT_RGB666;
    case LISA_RGB_OUTPUT_FORMAT_BGR888:
        return RGB_OUTPUT_FORMAT_BGR888;
    case LISA_RGB_OUTPUT_FORMAT_BGR666:
        return RGB_OUTPUT_FORMAT_BGR666;
    case LISA_RGB_OUTPUT_FORMAT_BGR565:
        return RGB_OUTPUT_FORMAT_BGR565;
    case LISA_RGB_OUTPUT_FORMAT_RGB565:
    default:
        return RGB_OUTPUT_FORMAT_RGB565;
    }
}

/**
 * @brief 转换成hal库中的极性定义
 *  注意: hal库中的极性定义和传统一般display说的含义不一致, 和一般语意正好相反
 *      RGB_POLARITY_POSITIVE — hal中的意思是 实际波形是高电平期间传输图像数据, 一般在display中指 同步信号 的电平
 *      RGB_POLARITY_NEGATIVE - hal中的意思是 实际波形是低电平期间传输图像数据, 一般在display中指 同步信号 的电平
 * @param pol
 * @return rgb_emPol
 */
static rgb_emPol to_hal_polarity(lisa_rgb_polarity_t pol)
{
    return (pol == LISA_RGB_POLARITY_POSITIVE) ? RGB_POLARITY_NEGATIVE : RGB_POLARITY_POSITIVE;
}

static uint32_t venusa_rgb_input_bpp(lisa_rgb_input_format_t fmt)
{
    switch (fmt) {
    case LISA_RGB_INPUT_FORMAT_RGB565:
        return 16;
    case LISA_RGB_INPUT_FORMAT_RGB888:
        return 24;
    case LISA_RGB_INPUT_FORMAT_XRGB8888:
        return 32;
    default:
        return 0;
    }
}

/* ========================================================================
 * Cache 辅助
 * ======================================================================== */

/**
 * @brief 将帧缓冲写回内存，确保 DMA2D 从 PSRAM 读到最新数据
 */
static inline void venusa_rgb_flush_fb(void *buf, uint32_t len)
{
#if CONFIG_DCACHE_ENABLE
    if (buf && len) {
        HAL_FlushDCache_by_Addr((uint32_t *)(uintptr_t)buf, len);
    }
#else
    (void)buf;
    (void)len;
#endif
}

/* ========================================================================
 * 状态与同步辅助
 * ======================================================================== */

static void venusa_rgb_restore_write_sem(lisa_rgb_priv_t *priv)
{
    if (!priv->write_sem) {
        return;
    }

    /* stop/setup/start 失败后统一恢复为“允许写一帧”的状态，避免遗留 pending 导致卡死 */
    lisa_semaphore_clear(priv->write_sem);
    lisa_semaphore_give(priv->write_sem);
}

static void venusa_rgb_clear_runtime_state(lisa_rgb_priv_t *priv)
{
    priv->reload_enabled = 0;
    priv->swap_pending = 0;
    priv->display_idx = 0;
    priv->write_idx = 0;
    priv->bounce_pos = 0;
    priv->bounce_dma_idx = 0;
    priv->bounce_frame_end[0] = 0;
    priv->bounce_frame_end[1] = 0;
    priv->dma_done_idx = 0;
    priv->release_pending = 0;
    priv->release_idx = VENUSA_RGB_INVALID_IDX;

    for (uint32_t i = 0; i < VENUSA_RGB_DMA_QUEUE_DEPTH; i++) {
        priv->dma_fb_idx[i] = VENUSA_RGB_INVALID_IDX;
    }
}

static void venusa_rgb_signal_frame_done(lisa_rgb_priv_t *priv)
{
    if (priv->done_sem) {
        lisa_semaphore_give(priv->done_sem);
    }
}

static bool venusa_rgb_fb_in_dma_queue(lisa_rgb_priv_t *priv, uint8_t fb_idx)
{
    for (uint32_t i = 0; i < VENUSA_RGB_DMA_QUEUE_DEPTH; i++) {
        if (priv->dma_fb_idx[i] == fb_idx) {
            return true;
        }
    }

    return false;
}

static void venusa_rgb_release_writer_if_safe(lisa_rgb_priv_t *priv)
{
    if (!priv->release_pending || venusa_rgb_fb_in_dma_queue(priv, priv->release_idx)) {
        return;
    }

    priv->release_pending = 0;
    priv->release_idx = VENUSA_RGB_INVALID_IDX;
    if (priv->write_sem) {
        lisa_semaphore_give(priv->write_sem);
    }
}

static int venusa_rgb_check_heap_block(uint32_t caps, uint32_t size, const char *name, int idx)
{
    size_t need = (size_t)size + VENUSA_RGB_FB_ALIGN + VENUSA_RGB_ALLOC_GUARD_BYTES;
    size_t largest = heap_caps_get_largest_free_block(caps);
    size_t free_size = heap_caps_get_free_size(caps);

    if (largest < need || free_size < need) {
        LISA_LOGE(LOG_TAG,
                  "not enough %s heap for block %d: need~%lu, largest=%lu, free=%lu",
                  name, idx, (unsigned long)need, (unsigned long)largest,
                  (unsigned long)free_size);
        return LISA_DEVICE_ERR_NO_MEM;
    }

    return LISA_DEVICE_OK;
}

/* ========================================================================
 * Bounce Buffer 管理
 * ======================================================================== */

/**
 * @brief 填充指定 bounce buffer
 *
 * 从当前 display_idx 指向的 PSRAM 帧缓冲复制下一块数据到内部 SRAM
 * bounce buffer，并刷 cache 确保 DMA2D 读到最新数据
 *
 * @return 1 表示已填充到帧尾并回到帧首，0 表示当前帧尚未填充完成
 */
static int venusa_rgb_bounce_buffer_fill(lisa_rgb_priv_t *priv, uint8_t bb_idx)
{
    uint8_t *src = priv->fb_buf[priv->display_idx];
    uint8_t *dst = priv->bounce_buffer[bb_idx];
    uint32_t copy_size = priv->bb_size;

    priv->bounce_frame_end[bb_idx] = 0;

    if (!src || !dst || !copy_size || !priv->fb_size) {
        return 0;
    }

    if (priv->bounce_pos + copy_size > priv->fb_size) {
        copy_size = priv->fb_size - priv->bounce_pos;
    }

    memcpy(dst, src + priv->bounce_pos, copy_size);
    venusa_rgb_flush_fb(dst, copy_size);

    priv->bounce_pos += copy_size;
    if (priv->bounce_pos >= priv->fb_size) {
        priv->bounce_pos = 0;
        priv->bounce_frame_end[bb_idx] = 1;
        return 1;
    }

    return 0;
}

/* ========================================================================
 * RGB 事件回调
 * ======================================================================== */

static void rgb_event_handler(RGB_emIrqEvent event, uint32_t param)
{
    (void)param;

    switch (event) {
    case RGB_IRQ_EVENT_SOF:
    case RGB_IRQ_EVENT_EOF:
        break;
    case RGB_IRQ_EVENT_FIFO_RD_EMPTY:
        LISA_LOGW(LOG_TAG, "RGB_IRQ_EVENT_FIFO_RD_EMPTY");
        break;
    case RGB_IRQ_EVENT_FIFO_RD_FULL:
        LISA_LOGW(LOG_TAG, "RGB_IRQ_EVENT_FIFO_RD_FULL");
        break;
    default:
        break;
    }
}

/* ========================================================================
 * DMA2D 事件回调
 * ======================================================================== */

/**
 * @brief DMA2D 整帧传输完成回调
 *
 * direct 模式下每次 BLOCK_DONE 表示整帧完成；bounce 模式下每次
 * BLOCK_DONE 表示一个 bounce buffer 块完成，回调会填充刚完成的
 * bounce buffer 并重新排队
 */
static void dma2d_event_callback(uint32_t event, void *workspace)
{
    lisa_rgb_priv_t *priv = (lisa_rgb_priv_t *)workspace;
    if (!priv) {
        return;
    }

    /* 每帧整帧传输结束时回调必带 BLOCK_DONE；TRANSFER_DONE 仅在通道空闲时
     * 附加，而 shadow(深度2) 预排队会让通道保持忙碌 => TRANSFER_DONE 常常不
     * 触发。必须按 BLOCK_DONE 判定帧结束并重装载，否则流会退化到深度1、每帧
     * 出现 RGB FIFO 欠载（细横条纹） */
    if (!(event & CSK_DMA2D_EVENT_BLOCK_DONE)) {
        return;
    }

    /* bounce 模式：BLOCK_DONE 表示一个 SRAM 分块传输完成，而不是整帧完成 */
    if (priv->use_bounce_buffer) {
        if (!priv->reload_enabled) {
            return;
        }

        /* shadow 队列按 0/1 交替出队；先处理刚传完的块，再复用该块填下一段 */
        uint8_t completed_bb = priv->bounce_dma_idx & 0x1U;
        uint8_t frame_done = priv->bounce_frame_end[completed_bb];

        /* 当前帧最后一块真正传完后才切 display_idx，避免帧尾仍在 DMA 时提前写旧 fb */
        if (frame_done && priv->swap_pending) {
            priv->display_idx = priv->write_idx;
            priv->swap_pending = 0;

            if (priv->write_sem) {
                lisa_semaphore_give(priv->write_sem);
            }
        }
        if (frame_done) {
            venusa_rgb_signal_frame_done(priv);
        }

        venusa_rgb_bounce_buffer_fill(priv, completed_bb);

        /* 将刚填好的 SRAM 分块重新排入 DMA2D shadow 队列，维持 2 深度连续供数 */
        int ret = DMA2D_Start_Normal(priv->dma2d_ch, priv->bounce_buffer[completed_bb],
                                     (void *)RGB0_Buf(), priv->bb_size);
        if (ret != CSK_DRIVER_OK) {
            LISA_LOGE(LOG_TAG, "DMA2D_Start_Normal(bounce reload) failed (%d)", ret);
            /* 不清 is_running：硬件可能仍在消耗 shadow 中的另一块，必须由 stop() 收尾 */
            priv->reload_enabled = 0;
            return;
        }

        priv->bounce_dma_idx = 1U - completed_bb;
        return;
    }

    /* whole-frame 模式：BLOCK_DONE 就是一整帧传输完成，可直接检查是否切帧 */
    if (!priv->reload_enabled) {
        return;
    }

    uint8_t completed_slot = priv->dma_done_idx & 0x1U;
    uint8_t next_fb = priv->display_idx;

    if (priv->swap_pending) {
        uint8_t old_fb = priv->display_idx;
        next_fb = priv->write_idx & 0x1U;
        priv->display_idx = next_fb;
        priv->swap_pending = 0;
        priv->release_idx = old_fb;
        priv->release_pending = 1;
    }

    /* whole-frame 模式下 fb 可能仍在另一个 shadow 槽中，重装载后再判断能否释放写端 */
    int ret = DMA2D_Start_Normal(priv->dma2d_ch, priv->fb_buf[next_fb],
                                 (void *)RGB0_Buf(), priv->fb_size);
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "DMA2D_Start_Normal(whole reload) failed (%d)", ret);
        /* 不清 is_running，避免 setup() 误以为可释放可能仍在 DMA 队列里的 fb */
        priv->reload_enabled = 0;
        return;
    }

    priv->dma_fb_idx[completed_slot] = next_fb;
    priv->dma_done_idx = 1U - completed_slot;
    venusa_rgb_signal_frame_done(priv);
    venusa_rgb_release_writer_if_safe(priv);
}

/* ========================================================================
 * RGB API 实现
 * ======================================================================== */

static int venusa_rgb_start(lisa_device_t *dev)
{
    if (!dev || !dev->priv_data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_rgb_priv_t *priv = (lisa_rgb_priv_t *)dev->priv_data;

    RGB_LOCK(priv);

    if (priv->is_running) {
        LISA_LOGW(LOG_TAG, "RGB already running, stop first");
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_BUSY;
    }

    if (!priv->configured || !priv->fb_buf[0] || !priv->fb_buf[1] || !priv->fb_size) {
        LISA_LOGE(LOG_TAG, "RGB not setup");
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_NOT_READY;
    }

    if (priv->done_sem) {
        lisa_semaphore_clear(priv->done_sem);
    }
    venusa_rgb_restore_write_sem(priv);
    priv->swap_pending = 0;
    priv->release_pending = 0;
    priv->release_idx = VENUSA_RGB_INVALID_IDX;
    priv->reload_enabled = 1;
    priv->is_running = true;

    /* 默认 whole-frame 模式直接用当前显示帧缓冲；bounce 模式会改成 SRAM ping/pong */
    void *first_buf = priv->fb_buf[priv->display_idx];
    void *second_buf = priv->fb_buf[priv->display_idx];
    uint32_t dma_size = priv->fb_size;

    if (priv->use_bounce_buffer) {
        if (!priv->bounce_buffer[0] || !priv->bounce_buffer[1] || !priv->bb_size) {
            LISA_LOGE(LOG_TAG, "RGB bounce buffer not setup");
            priv->reload_enabled = 0;
            priv->is_running = false;
            venusa_rgb_restore_write_sem(priv);
            RGB_UNLOCK(priv);
            return LISA_DEVICE_ERR_NOT_READY;
        }

        priv->bounce_pos = 0;
        priv->bounce_dma_idx = 0;
        /* 预填两个分块后再启动 DMA，避免 RGB 刚启动时 FIFO 断流 */
        venusa_rgb_bounce_buffer_fill(priv, 0);
        venusa_rgb_bounce_buffer_fill(priv, 1);

        first_buf = priv->bounce_buffer[0];
        second_buf = priv->bounce_buffer[1];
        dma_size = priv->bb_size;
    } else {
        priv->dma_done_idx = 0;
        priv->dma_fb_idx[0] = priv->display_idx;
        priv->dma_fb_idx[1] = priv->display_idx;
    }

    /* 连续两次 DMA2D_Start_Normal：一次真实传输 + 一次 shadow 排队，
     * 形成 2 深度队列，保证回调重装载前 RGB 不断流 */
    int ret = DMA2D_Start_Normal(priv->dma2d_ch, first_buf, (void *)RGB0_Buf(), dma_size);
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "DMA2D_Start_Normal failed (%d)", ret);
        priv->reload_enabled = 0;
        priv->is_running = false;
        venusa_rgb_restore_write_sem(priv);
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_IO;
    }
    ret = DMA2D_Start_Normal(priv->dma2d_ch, second_buf, (void *)RGB0_Buf(), dma_size);
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "DMA2D_Start_Normal(shadow) failed (%d)", ret);
        DMA2D_Stop(priv->dma2d_ch);
        priv->reload_enabled = 0;
        priv->is_running = false;
        venusa_rgb_restore_write_sem(priv);
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_IO;
    }

    /* 启动 RGB 传输 */
    ret = RGB_Start(priv->hal_rgb);
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "RGB_Start failed (%d)", ret);
        DMA2D_Stop(priv->dma2d_ch);
        priv->reload_enabled = 0;
        priv->is_running = false;
        venusa_rgb_restore_write_sem(priv);
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_IO;
    }

    if (priv->use_bounce_buffer) {
        LISA_LOGI(LOG_TAG, "RGB transmission started (DMA2D bounce, fb_size: %lu, bb_size: %lu)",
                  (unsigned long)priv->fb_size, (unsigned long)priv->bb_size);
    } else {
        LISA_LOGI(LOG_TAG, "RGB transmission started (DMA2D whole-frame, fb_size: %lu)",
                  (unsigned long)priv->fb_size);
    }

    RGB_UNLOCK(priv);
    return LISA_DEVICE_OK;
}

static int venusa_rgb_stop(lisa_device_t *dev)
{
    if (!dev || !dev->priv_data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_rgb_priv_t *priv = (lisa_rgb_priv_t *)dev->priv_data;

    RGB_LOCK(priv);

    if (!priv->is_running) {
        priv->reload_enabled = 0;
        priv->swap_pending = 0;
        priv->release_pending = 0;
        priv->release_idx = VENUSA_RGB_INVALID_IDX;
        venusa_rgb_restore_write_sem(priv);
        RGB_UNLOCK(priv);
        return LISA_DEVICE_OK;
    }

    /* 先禁止 ISR 重装载，再停止 RGB/DMA；若停止失败，保持 is_running 阻止 setup 释放 buffer */
    priv->reload_enabled = 0;
    priv->bounce_pos = 0;
    priv->bounce_dma_idx = 0;

    int rgb_ret = RGB_Stop(priv->hal_rgb);
    int dma_ret = DMA2D_Stop(priv->dma2d_ch);
    if (rgb_ret != CSK_DRIVER_OK || dma_ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "RGB/DMA stop failed (rgb=%d, dma=%d)", rgb_ret, dma_ret);
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_IO;
    }

    priv->is_running = false;
    priv->swap_pending = 0;
    priv->release_pending = 0;
    priv->release_idx = VENUSA_RGB_INVALID_IDX;
    for (uint32_t i = 0; i < VENUSA_RGB_DMA_QUEUE_DEPTH; i++) {
        priv->dma_fb_idx[i] = VENUSA_RGB_INVALID_IDX;
    }
    venusa_rgb_restore_write_sem(priv);

    RGB_UNLOCK(priv);
    return LISA_DEVICE_OK;
}

static int venusa_rgb_wait_done(lisa_device_t *dev, uint32_t timeout_ms)
{
    if (!dev || !dev->priv_data) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_rgb_priv_t *priv = (lisa_rgb_priv_t *)dev->priv_data;

    if (!priv->done_sem) {
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    if (!priv->configured || !priv->is_running) {
        return LISA_DEVICE_ERR_NOT_READY;
    }

    if (lisa_semaphore_take(priv->done_sem, timeout_ms) != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "wait_done timeout");
        return LISA_DEVICE_ERR_TIMEOUT;
    }

    return LISA_DEVICE_OK;
}

/**
 * @brief 更新图像数据（双缓冲模式）
 *
 * @note 将新图像数据拷贝到非显示缓冲区，刷 cache 后标记待切换；
 *       DMA2D 回调在下一帧结束时自动切换显示缓冲
 * @note 函数会等待上一帧显示完成后才允许写入
 */
static int venusa_rgb_update_framebuffer(lisa_device_t *dev, const void *buf, uint32_t size)
{
    if (!dev || !dev->priv_data || !buf || size == 0) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_rgb_priv_t *priv = (lisa_rgb_priv_t *)dev->priv_data;

    RGB_LOCK(priv);

    if (!priv->configured || !priv->fb_buf[0] || !priv->fb_buf[1] || !priv->fb_size) {
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_NOT_READY;
    }

    if (size > priv->fb_size) {
        LISA_LOGW(LOG_TAG, "input size %lu exceeds fb size %lu", (unsigned long)size,
                  (unsigned long)priv->fb_size);
        size = priv->fb_size;
    }
    uint32_t update_config_seq = priv->config_seq;

    if (!priv->is_running) {
        /* 未 start 时直接更新启动后会显示的 fb，不设置 pending，避免 write_sem 永久占用 */
        memcpy(priv->fb_buf[priv->display_idx], buf, size);
        venusa_rgb_flush_fb(priv->fb_buf[priv->display_idx], size);
        RGB_UNLOCK(priv);
        return LISA_DEVICE_OK;
    }

    RGB_UNLOCK(priv);

    /* 1. 等待写入信号量（确保不与上一次写入冲突） */
    if (!priv->write_sem || lisa_semaphore_take(priv->write_sem, 1000) != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "write_sem timeout");
        return LISA_DEVICE_ERR_TIMEOUT;
    }

    RGB_LOCK(priv);

    if (priv->config_seq != update_config_seq) {
        /* 等 write_sem 期间发生了 stop/setup/start，旧图像尺寸不能继续写入新 fb */
        lisa_semaphore_give(priv->write_sem);
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_BUSY;
    }

    if (!priv->configured || !priv->is_running) {
        if (priv->configured && priv->fb_buf[priv->display_idx]) {
            memcpy(priv->fb_buf[priv->display_idx], buf, size);
            venusa_rgb_flush_fb(priv->fb_buf[priv->display_idx], size);
        }
        lisa_semaphore_give(priv->write_sem);
        RGB_UNLOCK(priv);
        return priv->configured ? LISA_DEVICE_OK : LISA_DEVICE_ERR_NOT_READY;
    }

    /* 2. 选择写缓冲区（非显示缓冲区） */
    uint8_t write_idx = 1 - priv->display_idx;

    /* 3. 拷贝数据到写缓冲区，并刷 cache 让 DMA2D 读到最新数据 */
    memcpy(priv->fb_buf[write_idx], buf, size);
    venusa_rgb_flush_fb(priv->fb_buf[write_idx], size);

    /* 4. 标记待切换（DMA2D 回调中会检测并切换） */
    priv->write_idx = write_idx;
    priv->swap_pending = 1;

    RGB_UNLOCK(priv);
    return LISA_DEVICE_OK;
}

/* ========================================================================
 * 帧缓冲分配
 * ======================================================================== */

static void venusa_rgb_free_framebuffers(lisa_rgb_priv_t *priv)
{
    for (int i = 0; i < 2; i++) {
        if (priv->fb_buf[i]) {
            lisa_mem_free(priv->fb_buf[i]);
            priv->fb_buf[i] = NULL;
        }
    }
}

static void venusa_rgb_free_bounce_buffers(lisa_rgb_priv_t *priv)
{
    for (int i = 0; i < 2; i++) {
        if (priv->bounce_buffer[i]) {
            inram_free(priv->bounce_buffer[i]);
            priv->bounce_buffer[i] = NULL;
        }
    }
}

/* ========================================================================
 * 设备初始化
 * ======================================================================== */

static int venusa_rgb_setup(lisa_device_t *dev, const lisa_display_bus_rgb_config_t *config)
{
    if (!dev || !dev->priv_data || !config) {
        return LISA_DEVICE_ERR_INVALID;
    }
    lisa_rgb_priv_t *priv = (lisa_rgb_priv_t *)dev->priv_data;

    RGB_LOCK(priv);

    if (priv->is_running) {
        LISA_LOGW(LOG_TAG, "RGB is running, stop before setup");
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_BUSY;
    }

    uint32_t bpp = venusa_rgb_input_bpp(config->input_format);
    uint32_t bytes_per_pixel = bpp / 8U;
    uint32_t w = config->timings.h_res;
    uint32_t h = config->timings.v_res;

    if (!bpp || !w || !h) {
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_INVALID;
    }

    uint64_t fb_size64 = (uint64_t)w * h * bytes_per_pixel;
    if (!fb_size64 || fb_size64 > UINT32_MAX) {
        LISA_LOGE(LOG_TAG, "invalid fb size (%lux%lu, bpp=%lu)",
                  (unsigned long)w, (unsigned long)h, (unsigned long)bpp);
        RGB_UNLOCK(priv);
        return LISA_DEVICE_ERR_INVALID;
    }

    bool use_bounce_buffer = (config->bounce_buffer_size > 0);
    uint32_t fb_size = (uint32_t)fb_size64;
    uint32_t bb_size = 0;
    int ret = CSK_DRIVER_OK;
    RGB_InitTypeDef rgb_init = {0};
    csk_dma2d_init_t dma2d_cfg = {0};

    /* bounce_buffer_size：单位为像素数，这里按 bpp 换算成字节 */
    if (use_bounce_buffer) {
        uint64_t bb_size64 = (uint64_t)config->bounce_buffer_size * bytes_per_pixel;
        if (!bb_size64 || bb_size64 > UINT32_MAX) {
            LISA_LOGE(LOG_TAG, "invalid bounce buffer size (%lu pixels, bpp=%lu)",
                      (unsigned long)config->bounce_buffer_size, (unsigned long)bpp);
            RGB_UNLOCK(priv);
            return LISA_DEVICE_ERR_INVALID;
        }

        bb_size = (uint32_t)bb_size64;
        /* DMA2D 按 word 传输；整帧必须能被 bounce 分块整除，避免帧尾残块长度变化 */
        if ((bb_size % sizeof(uint32_t)) != 0U || (fb_size % bb_size) != 0U) {
            LISA_LOGE(LOG_TAG, "fb_size(%lu) must be multiple of word-aligned bb_size(%lu)",
                      (unsigned long)fb_size, (unsigned long)bb_size);
            RGB_UNLOCK(priv);
            return LISA_DEVICE_ERR_INVALID;
        }
    }

    /* 进入重配置窗口：旧配置停止使用，后续任何失败都不会让 start 误用旧硬件状态 */
    bool was_configured = priv->configured;
    priv->configured = false;
    venusa_rgb_clear_runtime_state(priv);
    venusa_rgb_restore_write_sem(priv);

    if (was_configured) {
        DMA2D_Stop(priv->dma2d_ch);
        RGB_DisableClockout();
        RGB_Uninitialize(priv->hal_rgb);
    }

    /* 先释放旧缓冲再做 heap 预检查，避免因旧缓冲占用导致误判；此时已拒绝 running 重配 */
    venusa_rgb_free_framebuffers(priv);
    venusa_rgb_free_bounce_buffers(priv);
    priv->fb_size = fb_size;
    priv->use_bounce_buffer = use_bounce_buffer;
    priv->bb_size = bb_size;

    for (int i = 0; i < 2; i++) {
        int mem_ret = venusa_rgb_check_heap_block(MALLOC_CAP_DEFAULT | MALLOC_CAP_SPIRAM,
                                                  priv->fb_size, "PSRAM framebuffer", i);
        if (mem_ret != LISA_DEVICE_OK) {
            goto fail_no_mem;
        }

        priv->fb_buf[i] = (uint8_t *)lisa_mem_align_alloc(VENUSA_RGB_FB_ALIGN, priv->fb_size);
        if (!priv->fb_buf[i]) {
            LISA_LOGE(LOG_TAG, "alloc fb %d failed (%lu bytes)", i, (unsigned long)priv->fb_size);
            goto fail_no_mem;
        }
        /* 初始化为黑色背景并刷回 PSRAM */
        memset(priv->fb_buf[i], 0x00, priv->fb_size);
        venusa_rgb_flush_fb(priv->fb_buf[i], priv->fb_size);
        LISA_LOGI(LOG_TAG, "alloc fb%d addr: %p (PSRAM)", i, priv->fb_buf[i]);
    }

    /* 仅在显式配置 bounce_buffer_size 时占用内部 SRAM；未配置时保留 whole-frame 路径 */
    if (priv->use_bounce_buffer) {
        for (int i = 0; i < 2; i++) {
            int mem_ret = venusa_rgb_check_heap_block(MALLOC_CAP_DEFAULT | MALLOC_CAP_INTERNAL,
                                                      priv->bb_size, "Internal bounce", i);
            if (mem_ret != LISA_DEVICE_OK) {
                goto fail_no_mem;
            }

            priv->bounce_buffer[i] = (uint8_t *)inram_malloc(VENUSA_RGB_FB_ALIGN, priv->bb_size);
            if (!priv->bounce_buffer[i]) {
                LISA_LOGE(LOG_TAG, "alloc bounce buffer %d failed (%lu bytes)",
                          i, (unsigned long)priv->bb_size);
                goto fail_no_mem;
            }
            memset(priv->bounce_buffer[i], 0x00, priv->bb_size);
            venusa_rgb_flush_fb(priv->bounce_buffer[i], priv->bb_size);
            LISA_LOGI(LOG_TAG, "alloc bounce_buffer[%d] addr: %p (Internal RAM)",
                      i, priv->bounce_buffer[i]);
        }
    }

    /* 配置 RGB 初始化参数 */
    rgb_init = (RGB_InitTypeDef){0};
    rgb_init.frms = RGB_FRAME_CONTINUE;
    rgb_init.wires = RGB_OUTPUT_WIRES_24;
    rgb_init.sync = RGB_SYNC_MODE_SYNC_DE;
    rgb_init.de_continue = false;
    rgb_init.format_in = to_hal_input_format(config->input_format);
    rgb_init.format_out = to_hal_output_format(config->output_format);
    rgb_init.out_lsb = config->output_lsb_first;
    rgb_init.BurstThreshold = VENUSA_RGB_BURST_THRESHOLD;

    /* 时序参数 */
    rgb_init.img_width = config->timings.h_res;
    rgb_init.img_height = config->timings.v_res;
    rgb_init.h_pulse_width = config->timings.h_pulse_width;
    rgb_init.v_pulse_width = config->timings.v_pulse_width;
    rgb_init.h_front_blanking = config->timings.h_front_blanking;
    rgb_init.h_back_blanking = config->timings.h_back_blanking;
    rgb_init.v_front_blanking = config->timings.v_front_blanking;
    rgb_init.v_back_blanking = config->timings.v_back_blanking;

    /* 信号极性 */
    rgb_init.VSPolarity = to_hal_polarity(config->vsync_polarity);
    rgb_init.HSPolarity = to_hal_polarity(config->hsync_polarity);
    rgb_init.DEPolarity = to_hal_polarity(config->de_polarity);
    rgb_init.CLKPolarity = to_hal_polarity(config->pclk_polarity);

    /* 时钟频率 */
    rgb_init.clk_hz = config->pclk_hz;

    ret = RGB_Initialize(priv->hal_rgb, rgb_event_handler, &rgb_init);
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "RGB_Initialize failed (%d)", ret);
        goto fail_init;
    }

    /* 启用时钟输出 */
    ret = RGB_EnableClockout(config->pclk_hz);
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "RGB_EnableClockout failed (%d)", ret);
        RGB_Uninitialize(priv->hal_rgb);
        goto fail_init;
    }

    /* 初始化 DMA2D（整帧 M2P 喂 RGB FIFO） */
    ret = DMA2D_Initialize();
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "DMA2D_Initialize failed (%d)", ret);
        RGB_DisableClockout();
        RGB_Uninitialize(priv->hal_rgb);
        goto fail_init;
    }

    /* 配置 DMA2D：内存(PSRAM) → RGB 外设，源递增、目的固定 */
    dma2d_cfg = (csk_dma2d_init_t){
        .dma_ch = priv->dma2d_ch,
        .tfr_mode = tfr_mode_m2p,
        .src_basic_unit = dma2d_sample_unit_word,
        .dst_basic_unit = dma2d_sample_unit_word,
        .src_inc_mode = inc_mode_increase,
        .dst_inc_mode = inc_mode_fix,
        .src_burst_len = dma2d_burst_len_8spl,
        .dst_burst_len = dma2d_burst_len_8spl,
        .flow_ctrl = dma2d_flow_ctrl_dma,
        .prio_lvl = prio_mode_vhigh,
        .handshake = rgb_hs_num0,
        .rd_max_len = dma2d_ahb_burst_len_default,
        .wr_max_len = dma2d_ahb_burst_len_default,
        .src_gather = { .enable = csk_func_disable },
        .dst_scatter = { .enable = csk_func_disable },
        .trigger = {
            .mode = csk_trigger_null,
            .triggered_en = csk_func_disable,
        },
    };

    ret = DMA2D_Config(&dma2d_cfg, dma2d_event_callback, priv);
    if (ret != CSK_DRIVER_OK) {
        LISA_LOGE(LOG_TAG, "DMA2D_Config failed (%d)", ret);
        RGB_DisableClockout();
        RGB_Uninitialize(priv->hal_rgb);
        goto fail_init;
    }

    /* 配置 RGB → DMA 硬件握手路由 */
    IP_SYSCTRL->REG_DMA_HS.bit.DMA_HS_SEL_00 = 0;
    IP_SYSCTRL->REG_DMA_HS.bit.DMA_HS_SEL_16 = 0;

    priv->display_idx = 0;
    priv->write_idx = 0;
    priv->swap_pending = 0;
    priv->bounce_pos = 0;
    priv->bounce_dma_idx = 0;
    priv->dma_done_idx = 0;
    priv->release_pending = 0;
    priv->release_idx = VENUSA_RGB_INVALID_IDX;
    priv->configured = true;
    priv->config_seq++;
    if (priv->config_seq == 0) {
        priv->config_seq = 1;
    }

    if (priv->use_bounce_buffer) {
        LISA_LOGI(LOG_TAG, "Bounce buffer mode enabled: bb_size=%lu, transfers_per_frame=%lu",
                  (unsigned long)priv->bb_size, (unsigned long)(priv->fb_size / priv->bb_size));
    } else {
        LISA_LOGI(LOG_TAG, "Whole-frame mode enabled: fb_size=%lu", (unsigned long)priv->fb_size);
    }

    LISA_LOGI(LOG_TAG, "RGB device initialized (resolution: %dx%d, pclk: %lu Hz, fb_size: %lu)",
              config->timings.h_res, config->timings.v_res, (unsigned long)config->pclk_hz,
              (unsigned long)priv->fb_size);

    RGB_UNLOCK(priv);
    return LISA_DEVICE_OK;

fail_init:
fail_no_mem:
    venusa_rgb_free_bounce_buffers(priv);
    venusa_rgb_free_framebuffers(priv);
    priv->fb_size = 0;
    priv->bb_size = 0;
    priv->use_bounce_buffer = false;
    priv->configured = false;
    venusa_rgb_clear_runtime_state(priv);
    venusa_rgb_restore_write_sem(priv);
    RGB_UNLOCK(priv);
    return (ret == CSK_DRIVER_OK) ? LISA_DEVICE_ERR_NO_MEM : LISA_DEVICE_ERR_INIT_FAIL;
}

/* ========================================================================
 * 设备 API 和注册
 * ======================================================================== */

static const lisa_rgb_api_t venusa_rgb_api = {
    .stop               = venusa_rgb_stop,
    .setup              = venusa_rgb_setup,
    .start              = venusa_rgb_start,
    .wait_done          = venusa_rgb_wait_done,
    .update_framebuffer = venusa_rgb_update_framebuffer,
};

static lisa_rgb_priv_t rgb_priv;

/**
 * @brief 创建 RGB 设备 OS 资源
 *
 * 仅创建 mutex / semaphore；fb_buf / bounce_buffer 等堆缓冲依赖 setup()
 * 提供的分辨率/格式，由 venusa_rgb_setup 在业务侧分配
 */
static int lisa_rgb_init_resources(lisa_rgb_priv_t *priv)
{
    priv->lock = lisa_mutex_create();
    if (!priv->lock) {
        LISA_LOGE(LOG_TAG, "Failed to create mutex");
        return LISA_DEVICE_ERR_NO_MEM;
    }

    priv->done_sem = lisa_semaphore_create(1);
    if (!priv->done_sem) {
        LISA_LOGE(LOG_TAG, "Failed to create semaphore");
        lisa_mutex_delete(priv->lock);
        priv->lock = NULL;
        return LISA_DEVICE_ERR_NO_MEM;
    }

    priv->write_sem = lisa_semaphore_create(1);
    if (!priv->write_sem) {
        LISA_LOGE(LOG_TAG, "Failed to create write semaphore");
        lisa_semaphore_delete(priv->done_sem);
        lisa_mutex_delete(priv->lock);
        priv->done_sem = NULL;
        priv->lock = NULL;
        return LISA_DEVICE_ERR_NO_MEM;
    }

    lisa_semaphore_give(priv->write_sem);  /* 初始化为可用状态 */
    return LISA_DEVICE_OK;
}

/**
 * @brief 幂等的 RGB HAL 硬件初始化
 *
 * pinmux 与 hal handle / DMA2D 通道号在此设置；RGB_Initialize / DMA2D_Config
 * 依赖业务侧 setup() 提供的时序与帧格式，不在此处调用。本函数不分配
 * mutex / 堆内存，并复位运行态字段
 */
static int lisa_rgb_init_hw(lisa_rgb_priv_t *priv)
{
    lisa_rgb_pinmux();

    priv->hal_rgb = RGB0();
    priv->dma2d_ch = (csk_dma2d_ch_t)CONFIG_LISA_RGB_GPDMA_CH;
    priv->configured = false;
    priv->is_running = false;
    venusa_rgb_clear_runtime_state(priv);
    return LISA_DEVICE_OK;
}

/**
 * @brief RGB 设备初始化入口函数
 */
int lisa_rgb0_init(void)
{
    memset(&rgb_priv, 0, sizeof(rgb_priv));

    int ret = lisa_rgb_init_resources(&rgb_priv);
    if (ret) {
        return ret;
    }
    return lisa_rgb_init_hw(&rgb_priv);
}

/**
 * @brief 停止并释放 RGB0 设备的全部软硬件资源，恢复到 _init 前状态
 *
 * PM 进入低功耗前由业务 destroy 设备，唤醒后
 * 重新 reinit/setup。deinit 必须彻底回收 setup() 分配的 fb_buf / bounce_buffer
 * 以及 _init 创建的 OS 资源；调用方需保证没有并发业务继续访问本设备
 */
static int lisa_rgb0_deinit(void)
{
    lisa_rgb_priv_t *priv = &rgb_priv;

    /* 先关闭 ISR 重装载，再停硬件，避免 DMA2D 回调继续引用即将释放的缓冲 */
    priv->reload_enabled = 0;
    if (priv->is_running && priv->hal_rgb) {
        RGB_Stop(priv->hal_rgb);
    }
    if (priv->configured || priv->is_running) {
        DMA2D_Stop(priv->dma2d_ch);
    }

    if (priv->configured && priv->hal_rgb) {
        RGB_DisableClockout();
        RGB_Uninitialize(priv->hal_rgb);
    }

    venusa_rgb_free_bounce_buffers(priv);
    venusa_rgb_free_framebuffers(priv);

    if (priv->write_sem) {
        lisa_semaphore_delete(priv->write_sem);
    }
    if (priv->done_sem) {
        lisa_semaphore_delete(priv->done_sem);
    }
    if (priv->lock) {
        lisa_mutex_delete(priv->lock);
    }

    memset(&rgb_priv, 0, sizeof(rgb_priv));
    return LISA_DEVICE_OK;
}

#if CONFIG_LISA_PM
/* ===== System PM 回调 =====
 *
 * 本驱动采用“睡前 destroy / 唤醒后 reinit”模型：
 * 应用在睡眠前调用 lisa_device_destroy(rgb0) 释放全部软硬件资源，唤醒后在
 * PM after_wake 回调中调用 lisa_device_reinit(rgb0)，再由业务重新 setup()
 *
 * prepare_suspend / resume_restore 不再做 HAL 拆卸或堆缓冲保留，避免在 PM
 * 临界区执行重活；这里只保留 check_idle 判断当前 DMA 刷屏是否仍在运行
 */
static int32_t lisa_rgb_pm_check_idle(void *ctx)
{
    lisa_rgb_priv_t *priv = (lisa_rgb_priv_t *)ctx;
    if (priv == NULL) {
        return 1; /* 上下文异常时允许睡眠，不阻塞整机 */
    }
    return priv->is_running ? 0 : 1;
}

static const lisa_pm_system_ops_t venusa_rgb_pm_ops = {
    .check_idle      = lisa_rgb_pm_check_idle,
    .prepare_suspend = NULL,
    .resume_restore  = NULL,
};
#endif /* CONFIG_LISA_PM */

LISA_DEVICE_REGISTER_DEINIT(rgb0, &venusa_rgb_api, &rgb_priv, NULL, lisa_rgb0_init,
                            lisa_rgb0_deinit, LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_NORMAL);
#if CONFIG_LISA_PM
LISA_DEVICE_PM_ATTACH(rgb0, &venusa_rgb_pm_ops, NULL, &rgb_priv);
#endif
