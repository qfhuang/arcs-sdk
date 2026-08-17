/* JPEG hardware decode helper
 * The JPEG0 hardware decodes ECS data into block-ordered YUV data. This file
 * rebuilds that block data directly into a scaled YUY2 frame for UVC.
 */

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#include "arcs_ap.h"
#include "cache.h"
#include "lisa_jpeg_internal.h"

#include "lisa_time.h"
#include "lisa_log.h"
#include "lisa_mem.h"
#include "systick.h"
#include "sysheap.h"

#define TAG "lisa_jpeg_decoder"

#define JPEG_DEC_GPDMA_ADDR_ALIGNMENT  32U
#define JPEG_DEC_BLOCK_BASIC_PIXELS    8U
#define JPEG_DEC_BLOCK_ALIGN(a, b)     ((((a) + (b) - 1U) / (b)) * (b))
#define JPEG_DEC_DEFAULT_TIMEOUT_US    1000000U
#define JPEG_DEC_HW_LOCK_TIMEOUT_MS    1000U

/* One byte-stuffed 0xFF fill byte is appended immediately before EOI. */
enum { JPEG_DEC_ECS_TAIL_FILL_BYTES = 2U };

static volatile uint32_t jpeg_dec_gpdma_in_done;
static volatile uint32_t jpeg_dec_gpdma_out_done;
static volatile uint32_t jpeg_dec_dma2d_done;

typedef struct {
    uint8_t y;
    uint8_t u;
    uint8_t v;
} jpeg_yuv_sample_t;

typedef struct {
    uint8_t *linear_buf;
    uint32_t linear_cap;
    uint16_t start_mcu_row;
    uint16_t mcu_rows;
    uint32_t linear_bytes;
    uint32_t flush_count;
} jpeg_dma2d_strip_t;

typedef struct {
    uint8_t busy;
    uint8_t slot;
    uint8_t *dst;
    uint32_t dst_bytes;
} jpeg_dma2d_pending_t;

#if defined(CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT)
/* 等待 DMA 完成时让出 CPU 用的信号量。三条通道各一个，惰性创建；创建失败
 * 或调度器未运行时，等待函数自动退回忙等，功能不受影响。
 *
 * 这里只把信号量当作"可能完成了"的唤醒提示，真正的判据始终是上面那三个
 * volatile 计数器。因此不需要在每个启动 DMA 的位置精确清空信号量——遗留的
 * 陈旧信号最多让等待方空转一次循环，随即重新检查计数器继续等。 */
static SemaphoreHandle_t jpeg_dec_in_sem;
static SemaphoreHandle_t jpeg_dec_out_sem;
static SemaphoreHandle_t jpeg_dec_dma2d_sem;

static void jpeg_dec_sem_give_from_isr(SemaphoreHandle_t sem)
{
    BaseType_t woken = pdFALSE;

    if (sem == NULL) {
        return;
    }
    xSemaphoreGiveFromISR(sem, &woken);
    portYIELD_FROM_ISR(woken);
}
#endif

static void jpeg_dec_gpdma_input_callback(uint32_t event, void *workspace)
{
    (void)event;
    (void)workspace;
    jpeg_dec_gpdma_in_done++;
#if defined(CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT)
    jpeg_dec_sem_give_from_isr(jpeg_dec_in_sem);
#endif
}

static void jpeg_dec_gpdma_output_callback(uint32_t event, void *workspace)
{
    (void)workspace;

    if ((event & CSK_GPDMA_EVENT_TRANSFER_DONE) != 0U) {
        jpeg_dec_gpdma_out_done++;
#if defined(CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT)
        jpeg_dec_sem_give_from_isr(jpeg_dec_out_sem);
#endif
    }
}

static void jpeg_dec_dma2d_callback(uint32_t event, void *workspace)
{
    (void)workspace;

    if ((event & CSK_DMA2D_EVENT_TRANSFER_DONE) != 0U) {
        jpeg_dec_dma2d_done++;
#if defined(CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT)
        jpeg_dec_sem_give_from_isr(jpeg_dec_dma2d_sem);
#endif
    }
}

static bool jpeg_decoder_scale_to_denom(lisa_jpeg_scale_t scale, uint8_t *denom)
{
    uint8_t scale_value = (uint8_t)scale;

    if (denom == NULL) {
        return false;
    }

    switch (scale_value) {
    case LISA_JPEG_SCALE_NONE:
    case 1U:
        *denom = 1U;
        return true;
    case LISA_JPEG_SCALE_1_2:
        *denom = 2U;
        return true;
    case LISA_JPEG_SCALE_1_3:
        *denom = 3U;
        return true;
    case LISA_JPEG_SCALE_1_4:
        *denom = 4U;
        return true;
    default:
        return false;
    }
}

static bool jpeg_decoder_dma2d_channel_valid(csk_dma2d_ch_t ch)
{
    return ch >= dma_2d_ch6 && ch <= dma_2d_ch9;
}

static bool jpeg_decoder_gpdma_channel_valid(csk_gpdma_ch_t ch)
{
    return ch >= gp_dma_ch0 && ch <= gp_dma_ch5;
}

static bool jpeg_decoder_dma2d_scale_valid(uint8_t scale)
{
    return scale == 1U ||
           scale == LISA_JPEG_SCALE_1_2 ||
           scale == LISA_JPEG_SCALE_1_3 ||
           scale == LISA_JPEG_SCALE_1_4;
}

static int32_t jpeg_decoder_dma2d_zoom(uint8_t scale, csk_image_zoom_scale_t *zoom)
{
    if (zoom == NULL) {
        return -1;
    }

    switch (scale) {
    case 1U:
        *zoom = csk_image_zoom_scale_1_to_1;
        return 0;
    case LISA_JPEG_SCALE_1_2:
        *zoom = csk_image_zoom_scale_1_to_2;
        return 0;
    case LISA_JPEG_SCALE_1_3:
        *zoom = csk_image_zoom_scale_1_to_3;
        return 0;
    case LISA_JPEG_SCALE_1_4:
        *zoom = csk_image_zoom_scale_1_to_4;
        return 0;
    default:
        return -1;
    }
}

static uint32_t jpeg_decoder_image_size(uint16_t width, uint16_t height, Jpeg_emFormatIn format)
{
    switch (format) {
    case JPEG_DECODE_IN_FORMAT_YUV444:
        return (uint32_t)width * height * 3U;
    case JPEG_DECODE_IN_FORMAT_YUV422:
        return (uint32_t)width * height * 2U;
    case JPEG_DECODE_IN_FORMAT_YUV420:
    case JPEG_DECODE_IN_FORMAT_YUV411:
        return (uint32_t)width * height * 3U / 2U;
    case JPEG_DECODE_IN_FORMAT_GRAY:
        return (uint32_t)width * height;
    default:
        return 0U;
    }
}

static void jpeg_decoder_send_base_table(const uint32_t *table, uint32_t words)
{
    uint32_t *dst = (uint32_t *)Jpeg0_DecodeBaseBuf();

    for (uint32_t i = 0; i < words; i++) {
        *dst++ = *table++;
    }
}

static void jpeg_decoder_send_min_table(const uint32_t *table, uint32_t words)
{
    uint32_t *dst = (uint32_t *)Jpeg0_DecodeMinBuf();

    for (uint32_t i = 0; i < words; i++) {
        *dst++ = *table++;
    }
}

static void jpeg_decoder_send_symbol_table(const uint32_t *table, uint32_t words)
{
    uint32_t *dst = (uint32_t *)Jpeg0_DecodeSymBuf();

    for (uint32_t i = 0; i < words; i++) {
        *dst++ = *table++;
    }
}

static void jpeg_decoder_send_quantization_table(const uint32_t *table, uint32_t words)
{
    uint32_t *dst = (uint32_t *)Jpeg0_EncodeQuanBuf();

    for (uint32_t i = 0; i < words; i++) {
        *dst++ = *table++;
    }
}

static int32_t jpeg_decoder_reserve_psram(uint8_t **buf, uint32_t *cap, uint32_t need)
{
    uint8_t *new_buf;

    if (buf == NULL || cap == NULL || need == 0U) {
        return -1;
    }

    if (*buf != NULL && *cap >= need) {
        return 0;
    }

    new_buf = (uint8_t *)lisa_mem_align_try_alloc(
        JPEG_DEC_GPDMA_ADDR_ALIGNMENT, need);
    if (new_buf == NULL) {
        LOGE("alloc psram buffer failed: need=%u", (unsigned int)need);
        return -1;
    }

    if (*buf != NULL) {
        psram_free(*buf);
    }

    *buf = new_buf;
    *cap = need;
    return 0;
}

static int32_t jpeg_decoder_config_dma(lisa_jpeg_decoder_t *ctx)
{
    int32_t ret;
    csk_gpdma_init_t jpeg_dec_input = {
        .dma_ch = ctx->in_ch,
        .burst_len = gpdma_burst_len_8spl,
        .src_mode = address_mode_normal,
        .dst_mode = address_mode_normal,
        .tfr_mode = tfr_mode_m2p,
        .src_inc_mode = inc_mode_increase,
        .dst_inc_mode = inc_mode_fix,
        .prio_lvl = prio_mode_vhigh,
        .sample_unit = gpdma_sample_unit_word,
        .handshake = jpg_e_hs_num6,
    };
    csk_gpdma_init_t jpeg_dec_output = {
        .dma_ch = ctx->out_ch,
        .burst_len = gpdma_burst_len_8spl,
        .src_mode = address_mode_normal,
        .dst_mode = address_mode_normal,
        .tfr_mode = tfr_mode_p2m,
        .src_inc_mode = inc_mode_fix,
        .dst_inc_mode = inc_mode_increase,
        .prio_lvl = prio_mode_vhigh,
        .sample_unit = gpdma_sample_unit_word,
        .handshake = jpg_p_hs_num7,
    };

    if (!ctx->dma_configured) {
        ret = GPDMA_Initialize();
        if (ret != 0) {
            LOGE("GPDMA_Initialize failed:%d", ret);
            return ret;
        }
        ctx->dma_configured = 1U;
    }

    ret = GPDMA_Config(&jpeg_dec_input, jpeg_dec_gpdma_input_callback, NULL);
    if (ret != 0) {
        LOGE("GPDMA_Config decode input failed:%d", ret);
        return ret;
    }

    ret = GPDMA_Config(&jpeg_dec_output, jpeg_dec_gpdma_output_callback, NULL);
    if (ret != 0) {
        LOGE("GPDMA_Config decode output failed:%d", ret);
        return ret;
    }

    return 0;
}

static int32_t jpeg_decoder_config_dma2d_channel(lisa_jpeg_decoder_t *ctx)
{
    int32_t ret;
    csk_dma2d_init_t dma2d_scale = {
        .dma_ch = ctx->dma2d_ch,
        .burst_len = dma2d_burst_len_8spl,
        .src_mode = address_mode_normal,
        .dst_mode = address_mode_normal,
        .tfr_mode = tfr_mode_m2m,
        .src_inc_mode = inc_mode_increase,
        .dst_inc_mode = inc_mode_increase,
        .prio_lvl = prio_mode_vhigh,
        .sample_unit = dma2d_sample_unit_word,
        .rd_done_ack = read_done_ack_enable,
        .handshake = hs_none,
        .flow_ctrl = dma2d_flow_ctrl_dma,
    };

    if (!jpeg_decoder_dma2d_channel_valid(ctx->dma2d_ch)) {
        LOGE("invalid DMA2D scale channel:%u", (unsigned int)ctx->dma2d_ch);
        return -1;
    }

    if (!ctx->dma2d_configured) {
        ret = DMA2D_Initialize();
        if (ret != 0) {
            LOGE("DMA2D_Initialize failed:%d", ret);
            return ret;
        }

        ret = DMA2D_Config(&dma2d_scale, jpeg_dec_dma2d_callback, NULL);
        if (ret != 0) {
            LOGE("DMA2D_Config scale failed:%d", ret);
            return ret;
        }

        ctx->dma2d_configured = 1U;
    }

    return 0;
}

static int32_t jpeg_decoder_config_dma2d_scale(lisa_jpeg_decoder_t *ctx,
                                               uint16_t width,
                                               uint16_t height)
{
    csk_image_zoom_scale_t zoom;
    csk_dma_2d_image_cfg_t img_cfg;
    int32_t ret;

    if ((width == 0U) || (height == 0U) || ((width & 1U) != 0U)) {
        return -1;
    }

    ret = jpeg_decoder_dma2d_zoom(ctx->scale_denom, &zoom);
    if (ret != 0) {
        LOGE("DMA2D scaler does not support scale 1/%u", ctx->scale_denom);
        return ret;
    }

    ret = jpeg_decoder_config_dma2d_channel(ctx);
    if (ret != 0) {
        return ret;
    }

    memset(&img_cfg, 0, sizeof(img_cfg));
    img_cfg.img_input_format = csk_image_format_yuv422;
    img_cfg.img_height = height;
    img_cfg.img_width = width;
    img_cfg.img_yuv422_format = csk_image_yuv422_format_y0cby1cr;
    img_cfg.img_output_fromat_transfer = csk_image_format_transfer_bypass;
    img_cfg.image_yuv422_rotate_mode = csk_image_yuv422_no_rotate;
    img_cfg.img_zoom_scale = zoom;
    img_cfg.img_jpeg_2d_type = csk_jpeg_enc_bypass;

    ret = DMA2D_Image_Config_Extend(ctx->dma2d_ch, &img_cfg);
    if (ret != 0) {
        LOGE("DMA2D_Image_Config_Extend scale failed:%d", ret);
        return ret;
    }

    return 0;
}

static int32_t jpeg_decoder_start_output_row(lisa_jpeg_decoder_t *ctx, uint32_t row_bytes)
{
    int32_t ret;

    if (ctx == NULL || row_bytes == 0U || ((row_bytes & 3U) != 0U)) {
        return -1;
    }

    jpeg_dec_gpdma_out_done = 0U;
    HAL_InvalidateDCache_by_Addr((uint32_t *)ctx->row_buf[0], row_bytes);

    ret = GPDMA_Start_Normal(ctx->out_ch,
                             (uint32_t *)Jpeg0_PixelBuf(),
                             (uint32_t *)ctx->row_buf[0],
                             row_bytes / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("GPDMA_Start_Normal decode output row failed:%d", ret);
    }

    return ret;
}

static int32_t jpeg_decoder_dma_start_row_pause(lisa_jpeg_decoder_t *ctx, uint32_t row_bytes)
{
    int32_t ret;

    jpeg_dec_gpdma_in_done = 0U;
    jpeg_dec_gpdma_out_done = 0U;

    ret = jpeg_decoder_start_output_row(ctx, row_bytes);
    if (ret != 0) {
        return ret;
    }

    ret = GPDMA_Start_Normal(ctx->in_ch,
                             (uint32_t *)ctx->ecs_buf,
                             (uint32_t *)Jpeg0_ECSBuf(),
                             (ctx->jpeg_cfg.ecs_size + sizeof(uint32_t) - 1U) / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("GPDMA_Start_Normal decode input failed:%d", ret);
        (void)GPDMA_Stop(ctx->out_ch);
        return ret;
    }

    return 0;
}

#if defined(CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT)

#if defined(CONFIG_LISA_JPEG_DECODE_SPIN_US)
#define JPEG_DEC_SPIN_US ((uint32_t)CONFIG_LISA_JPEG_DECODE_SPIN_US)
#else
#define JPEG_DEC_SPIN_US 150U
#endif

/* 阻塞等待只在任务上下文里成立，两种情况都必须退回忙等：
 *   - 调度器没起来（SYS_INIT 早期），xSemaphoreTake 不能用；
 *   - 身处 ISR。注意此时 xTaskGetSchedulerState() 仍返回 RUNNING，单靠它判断
 *     不出来，会让中断里调用解码时阻塞在信号量上，触发 FreeRTOS 断言。 */
static bool jpeg_dec_can_block(void)
{
    if (xPortIsInsideInterrupt() != pdFALSE) {
        return false;
    }
    return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
}

static SemaphoreHandle_t jpeg_dec_sem_ensure(SemaphoreHandle_t *slot)
{
    if (*slot == NULL) {
        *slot = xSemaphoreCreateBinary();
    }
    return *slot;
}
#endif /* CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT */

/* 等 flag 变非零。
 *
 * 默认（未开 LISA_JPEG_DECODE_BLOCKING_WAIT）是全程 SysTick 忙等，与历史行为
 * 完全一致。开启后先自旋 JPEG_DEC_SPIN_US 微秒兜住短传输，再阻塞到信号量上把
 * CPU 让出去；任何一步不可用都会平滑退回忙等，不改变可见语义。 */
static int32_t jpeg_dec_wait_flag(volatile uint32_t *flag,
                                  SemaphoreHandle_t *sem_slot,
                                  uint32_t timeout_us,
                                  const char *what)
{
#if defined(CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT)
    uint32_t spin = JPEG_DEC_SPIN_US;

    while (*flag == 0U && spin > 0U) {
        SysTick_Delay_Us(1);
        spin--;
        if (timeout_us-- == 0U) {
            LOGE("%s timeout", what);
            return -1;
        }
    }
    if (*flag != 0U) {
        return 0;
    }

    if (jpeg_dec_can_block()) {
        SemaphoreHandle_t sem = jpeg_dec_sem_ensure(sem_slot);

        if (sem != NULL) {
            /* 超时按毫秒向上取整；剩余不足 1ms 也至少给 1 tick，避免 0 超时
             * 退化成轮询。 */
            uint32_t remain_ms = (timeout_us + 999U) / 1000U;
            TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(remain_ms + 1U);

            while (*flag == 0U) {
                TickType_t now = xTaskGetTickCount();

                if ((int32_t)(deadline - now) <= 0) {
                    LOGE("%s timeout", what);
                    return -1;
                }
                (void)xSemaphoreTake(sem, deadline - now);
            }
            return 0;
        }
    }
#else
    (void)sem_slot;
#endif

    while (*flag == 0U) {
        SysTick_Delay_Us(1);
        if (timeout_us-- == 0U) {
            LOGE("%s timeout", what);
            return -1;
        }
    }

    return 0;
}

static int32_t jpeg_decoder_wait_output_done(uint32_t timeout_us)
{
#if defined(CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT)
    return jpeg_dec_wait_flag(&jpeg_dec_gpdma_out_done, &jpeg_dec_out_sem,
                              timeout_us, "decode output DMA");
#else
    return jpeg_dec_wait_flag(&jpeg_dec_gpdma_out_done, NULL,
                              timeout_us, "decode output DMA");
#endif
}

static int32_t jpeg_decoder_wait_input_done(uint32_t timeout_us)
{
#if defined(CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT)
    return jpeg_dec_wait_flag(&jpeg_dec_gpdma_in_done, &jpeg_dec_in_sem,
                              timeout_us, "decode input DMA");
#else
    return jpeg_dec_wait_flag(&jpeg_dec_gpdma_in_done, NULL,
                              timeout_us, "decode input DMA");
#endif
}

static int32_t jpeg_decoder_wait_dma2d_done(uint32_t timeout_us)
{
    int32_t ret;

#if defined(CONFIG_LISA_JPEG_DECODE_BLOCKING_WAIT)
    ret = jpeg_dec_wait_flag(&jpeg_dec_dma2d_done, &jpeg_dec_dma2d_sem,
                             timeout_us, "DMA2D scale");
#else
    ret = jpeg_dec_wait_flag(&jpeg_dec_dma2d_done, NULL,
                             timeout_us, "DMA2D scale");
#endif
    if (ret != 0) {
        return ret;
    }

    /* 保持原语义：dma2d 完成计数是累加的，取走一次就减一次。 */
    jpeg_dec_dma2d_done--;
    return 0;
}

static int32_t jpeg_decoder_parse_dqt(lisa_jpeg_decoder_t *ctx,
                                      const uint8_t *jpeg,
                                      uint32_t len,
                                      uint32_t *index)
{
    uint32_t pos;
    uint32_t end;

    if (*index + 2U >= len) {
        return -1;
    }

    uint32_t segment_len = ((uint32_t)jpeg[*index + 1U] << 8) | jpeg[*index + 2U];
    if (segment_len < 2U || segment_len > len - (*index + 1U)) {
        return -1;
    }
    end = *index + 1U + segment_len;

    pos = *index + 3U;
    while (pos < end) {
        uint8_t pq_tq = jpeg[pos++];
        uint8_t pq = (pq_tq >> 4) & 0x0FU;
        uint8_t tq = pq_tq & 0x0FU;
        uint32_t q_offset;

        if (tq >= 2U || pq > 1U) {
            return -1;
        }
        q_offset = (uint32_t)tq * 64U;

        for (uint32_t i = 0; i < 64U; i++) {
            if (pq == 0U) {
                if (pos >= end) {
                    return -1;
                }
                ctx->qtable[q_offset + i] = jpeg[pos++];
            } else {
                if (pos + 1U >= end) {
                    return -1;
                }
                ctx->qtable[q_offset + i] = ((uint32_t)jpeg[pos] << 8) | jpeg[pos + 1U];
                pos += 2U;
            }
        }
    }

    *index = end;
    return 0;
}

static int32_t jpeg_decoder_parse_dht(lisa_jpeg_decoder_t *ctx,
                                      const uint8_t *jpeg,
                                      uint32_t len,
                                      uint32_t *index)
{
    uint32_t pos;
    uint32_t end;

    if (*index + 2U >= len) {
        return -1;
    }

    uint32_t segment_len = ((uint32_t)jpeg[*index + 1U] << 8) | jpeg[*index + 2U];
    if (segment_len < 2U || segment_len > len - (*index + 1U)) {
        return -1;
    }
    end = *index + 1U + segment_len;

    pos = *index + 3U;
    while (pos < end) {
        uint32_t huffmin_tmp[16] = {0};
        uint32_t l[16] = {0};
        uint32_t abase;
        uint32_t bbase;
        uint32_t dc;
        uint32_t ht;
        uint32_t code = 0U;

        if (pos >= end) {
            return -1;
        }

        uint8_t table_class = jpeg[pos] >> 4;

        ht = jpeg[pos] & 0x0FU;
        if (table_class > 1U || ht > 1U) {
            return -1;
        }
        abase = (table_class != 0U) ? 0U : 1U;
        dc = abase;
        pos++;
        abase |= ht << 1;

        switch (abase) {
        case 1U:
        case 3U:
            bbase = 162U;
            break;
        case 2U:
            bbase = 174U;
            break;
        default:
            bbase = 0U;
            break;
        }

        if (pos + 16U > end) {
            return -1;
        }

        for (uint32_t i = 0; i < 16U; i++) {
            l[i] = jpeg[pos++];
        }

        uint32_t hbi = abase << 4;
        for (uint32_t i = 0; i < 16U; i++) {
            huffmin_tmp[i] = code;
            ctx->base_table[hbi + i] = (bbase - code) & 0x1FFU;
            for (uint32_t j = 0; j < l[i]; j++) {
                uint32_t v;

                if (pos >= end || bbase >= (sizeof(ctx->symbol_table) / sizeof(ctx->symbol_table[0]))) {
                    return -1;
                }

                v = jpeg[pos++];
                if (dc) {
                    if (ht) {
                        ctx->symbol_table[bbase] =
                            (ctx->symbol_table[bbase] & 0x0FU) | ((v & 0x0FU) << 4);
                    } else {
                        ctx->symbol_table[bbase] =
                            (ctx->symbol_table[bbase] & 0xF0U) | (v & 0x0FU);
                    }
                } else {
                    ctx->symbol_table[bbase] = v & 0xFFU;
                }
                bbase++;
                code++;
            }
            code <<= 1;
        }

        uint32_t hmi = abase << 2;
        ctx->min_table[hmi + 3U] =
            ((((huffmin_tmp[0] & 0x1U) << 2) | (huffmin_tmp[1] & 0x3U)) << 3) |
            (huffmin_tmp[2] & 0x7U);
        ctx->min_table[hmi + 2U] =
            (((((((((ctx->min_table[hmi + 3U] << 4) | (huffmin_tmp[3] & 0xFU)) << 5) |
                   (huffmin_tmp[4] & 0x1FU)) << 6) |
                 (huffmin_tmp[5] & 0x3FU)) << 7) |
               (huffmin_tmp[6] & 0x7FU)) << 8) |
            (huffmin_tmp[7] & 0xFFU);
        ctx->min_table[hmi + 3U] >>= 2;
        ctx->min_table[hmi + 1U] =
            ((((((huffmin_tmp[8] & 0xFFU) << 8) | (huffmin_tmp[9] & 0xFFU)) << 8) |
              (huffmin_tmp[10] & 0xFFU)) << 8) |
            (huffmin_tmp[11] & 0xFFU);
        ctx->min_table[hmi] =
            ((((((huffmin_tmp[12] & 0xFFU) << 8) | (huffmin_tmp[13] & 0xFFU)) << 8) |
              (huffmin_tmp[14] & 0xFFU)) << 8) |
            (huffmin_tmp[15] & 0xFFU);
    }

    *index = end;
    return 0;
}

static int32_t jpeg_decoder_parse_sof0(Jpeg_InitTypeDef *jpeg_cfg,
                                       const uint8_t *jpeg,
                                       uint32_t len,
                                       uint32_t *index)
{
    uint32_t pos;
    uint32_t end;
    uint8_t color_num;
    uint8_t sampling_factor[4] = {0};

    if (*index + 8U >= len) {
        return -1;
    }

    end = *index + 1U + (((uint32_t)jpeg[*index + 1U] << 8) | jpeg[*index + 2U]);
    if (end > len) {
        return -1;
    }

    pos = *index + 4U;
    jpeg_cfg->img_height = ((uint16_t)jpeg[pos] << 8) | jpeg[pos + 1U];
    pos += 2U;
    jpeg_cfg->img_width = ((uint16_t)jpeg[pos] << 8) | jpeg[pos + 1U];
    pos += 2U;
    color_num = jpeg[pos++];

    if (color_num == 0U || color_num > 4U || pos + (uint32_t)color_num * 3U > end) {
        return -1;
    }

    for (uint8_t i = 0; i < color_num; i++) {
        pos++;
        sampling_factor[i] = jpeg[pos++];
        jpeg_cfg->qt_index[i] = jpeg[pos++];
    }

    jpeg_cfg->sampling_v = (sampling_factor[0] & 0x0FU) * JPEG_DEC_BLOCK_BASIC_PIXELS;
    jpeg_cfg->sampling_h = ((sampling_factor[0] >> 4) & 0x0FU) * JPEG_DEC_BLOCK_BASIC_PIXELS;

    if (!((jpeg_cfg->sampling_h == JPEG_DEC_BLOCK_BASIC_PIXELS) ||
          (jpeg_cfg->sampling_h == 2U * JPEG_DEC_BLOCK_BASIC_PIXELS)) ||
        !((jpeg_cfg->sampling_v == JPEG_DEC_BLOCK_BASIC_PIXELS) ||
          (jpeg_cfg->sampling_v == 2U * JPEG_DEC_BLOCK_BASIC_PIXELS))) {
        LOGE("unsupported sampling factor: h=%u v=%u",
             jpeg_cfg->sampling_h, jpeg_cfg->sampling_v);
        return -1;
    }

    if (color_num == 1U) {
        jpeg_cfg->format_in = JPEG_DECODE_IN_FORMAT_GRAY;
    } else if (jpeg_cfg->sampling_h == JPEG_DEC_BLOCK_BASIC_PIXELS &&
               jpeg_cfg->sampling_v == JPEG_DEC_BLOCK_BASIC_PIXELS) {
        jpeg_cfg->format_in = JPEG_DECODE_IN_FORMAT_YUV444;
    } else if (jpeg_cfg->sampling_h == 2U * JPEG_DEC_BLOCK_BASIC_PIXELS &&
               jpeg_cfg->sampling_v == 2U * JPEG_DEC_BLOCK_BASIC_PIXELS) {
        jpeg_cfg->format_in = JPEG_DECODE_IN_FORMAT_YUV420;
    } else {
        jpeg_cfg->format_in = JPEG_DECODE_IN_FORMAT_YUV422;
    }

    jpeg_cfg->img_width_align = JPEG_DEC_BLOCK_ALIGN(jpeg_cfg->img_width, jpeg_cfg->sampling_h);
    jpeg_cfg->img_height_align = JPEG_DEC_BLOCK_ALIGN(jpeg_cfg->img_height, jpeg_cfg->sampling_v);
    *index = end;

    return 0;
}

static int32_t jpeg_decoder_parse_sos(lisa_jpeg_decoder_t *ctx,
                                      const uint8_t *jpeg,
                                      uint32_t len,
                                      uint32_t *index,
                                      uint32_t *ecs_index)
{
    uint32_t pos;
    uint32_t ecs_pos;
    uint32_t ecs_end;
    uint32_t end;
    uint8_t color_num;
    bool complete = false;

    if (*index + 3U >= len) {
        return -1;
    }

    end = *index + 1U + (((uint32_t)jpeg[*index + 1U] << 8) | jpeg[*index + 2U]);
    if (end > len) {
        return -1;
    }

    pos = *index + 3U;
    color_num = jpeg[pos++];
    if (color_num == 0U || color_num > 4U || pos + (uint32_t)color_num * 2U + 3U > end) {
        return -1;
    }

    for (uint8_t i = 0; i < color_num; i++) {
        pos++;
        ctx->jpeg_cfg.ht_index[i] = jpeg[pos++];
    }

    ecs_pos = end;
    ecs_end = ecs_pos;
    for (pos = ecs_pos; pos + 1U < len; pos++) {
        uint32_t marker_pos;
        uint8_t marker;

        if (jpeg[pos] != 0xFFU) {
            continue;
        }
        marker_pos = pos + 1U;
        while (marker_pos < len && jpeg[marker_pos] == 0xFFU) {
            marker_pos++;
        }
        if (marker_pos >= len) {
            break;
        }

        marker = jpeg[marker_pos];
        if (marker == 0x00U || (marker >= 0xD0U && marker <= 0xD7U)) {
            pos = marker_pos;
            continue;
        }
        if (marker == 0xD9U) {
            ecs_end = marker_pos + 1U;
            complete = true;
        }
        break;
    }
    if (!complete) {
        LOGE("incomplete JPEG entropy data");
        return -1;
    }

    if ((ecs_end - ecs_pos) + JPEG_DEC_ECS_TAIL_FILL_BYTES >
        (ctx->ecs_cap - *ecs_index)) {
        LOGE("JPEG ECS buffer overflow: need=%u cap=%u",
             (unsigned int)(*ecs_index + (ecs_end - ecs_pos) +
                            JPEG_DEC_ECS_TAIL_FILL_BYTES),
             (unsigned int)ctx->ecs_cap);
        return -1;
    }

    /*
     * Keep the entropy-coded segment exactly as it appears after SOS. The
     * common lisa_jpeg decoder also feeds the hardware with this raw tail
     * instead of scanning markers inside ECS. Rewriting 0xFF00 or stopping at
     * an apparent marker can truncate valid camera JPEG data. Add a legal
     * byte-stuffed 0xFF fill byte before EOI so the JPEG IP can prefetch the
     * final MCU without interpreting the fill as a marker.
     */
    memcpy(ctx->ecs_buf + *ecs_index, jpeg + ecs_pos, ecs_end - ecs_pos - 2U);
    *ecs_index += ecs_end - ecs_pos - 2U;
    ctx->ecs_buf[(*ecs_index)++] = 0xFFU;
    ctx->ecs_buf[(*ecs_index)++] = 0x00U;
    ctx->ecs_buf[(*ecs_index)++] = 0xFFU;
    ctx->ecs_buf[(*ecs_index)++] = 0xD9U;
    *index = len;
    return 0;
}

static int32_t jpeg_decoder_parse_jpeg(lisa_jpeg_decoder_t *ctx,
                                       const uint8_t *jpeg,
                                       uint32_t len)
{
    uint32_t index = 0U;
    uint32_t ecs_index = 0U;
    int32_t ret;

    if (ctx == NULL || jpeg == NULL || len == 0U) {
        return -1;
    }

    ret = jpeg_decoder_reserve_psram(&ctx->ecs_buf, &ctx->ecs_cap, len + 8U);
    if (ret != 0) {
        return ret;
    }

    memset(&ctx->jpeg_cfg, 0, sizeof(ctx->jpeg_cfg));
    memset(ctx->qtable, 0, sizeof(ctx->qtable));
    memset(ctx->min_table, 0, sizeof(ctx->min_table));
    memset(ctx->base_table, 0, sizeof(ctx->base_table));
    memset(ctx->symbol_table, 0, sizeof(ctx->symbol_table));

    while (index < len) {
        uint8_t marker;

        if (jpeg[index] != 0xFFU) {
            index++;
            continue;
        }

        do {
            index++;
        } while (index < len && jpeg[index] == 0xFFU);

        if (index >= len) {
            break;
        }

        marker = jpeg[index];
        if (marker == 0x00U) {
            index++;
            continue;
        }

        switch (marker) {
        case 0xC0U:
            ret = jpeg_decoder_parse_sof0(&ctx->jpeg_cfg, jpeg, len, &index);
            break;
        case 0xDAU:
            ret = jpeg_decoder_parse_sos(ctx, jpeg, len, &index, &ecs_index);
            marker = (index < len) ? jpeg[index] : 0U;
            break;
        case 0xDBU:
            ret = jpeg_decoder_parse_dqt(ctx, jpeg, len, &index);
            break;
        case 0xC4U:
            ret = jpeg_decoder_parse_dht(ctx, jpeg, len, &index);
            break;
        case 0xDDU:
            if (index + 4U >= len) {
                ret = -1;
                break;
            }
            ctx->jpeg_cfg.rst_num = ((uint16_t)jpeg[index + 3U] << 8) | jpeg[index + 4U];
            ctx->jpeg_cfg.rst_enable = (ctx->jpeg_cfg.rst_num != 0U) ? 1U : 0U;
            index = index + 1U + (((uint32_t)jpeg[index + 1U] << 8) | jpeg[index + 2U]);
            ret = (index <= len) ? 0 : -1;
            break;
        case 0xD8U:
        case 0xD9U:
        case 0xD0U:
        case 0xD1U:
        case 0xD2U:
        case 0xD3U:
        case 0xD4U:
        case 0xD5U:
        case 0xD6U:
        case 0xD7U:
            index++;
            ret = 0;
            break;
        default:
            if ((marker >= 0xC1U && marker <= 0xCFU) ||
                (marker >= 0xE0U && marker <= 0xEFU) ||
                (marker >= 0xF0U && marker <= 0xFEU)) {
                if (index + 2U >= len) {
                    ret = -1;
                    break;
                }
                index = index + 1U + (((uint32_t)jpeg[index + 1U] << 8) | jpeg[index + 2U]);
                ret = (index <= len) ? 0 : -1;
            } else {
                LOGE("unknown JPEG marker: 0x%02x", marker);
                index++;
                ret = 0;
            }
            break;
        }

        if (ret != 0) {
            LOGE("parse JPEG marker 0x%02x failed", marker);
            return ret;
        }

    }

    if (ctx->jpeg_cfg.img_width == 0U || ctx->jpeg_cfg.img_height == 0U || ecs_index == 0U) {
        LOGE("invalid JPEG header: %ux%u ecs=%u",
             ctx->jpeg_cfg.img_width, ctx->jpeg_cfg.img_height, (unsigned int)ecs_index);
        return -1;
    }

    uint32_t tail = (4U - (ecs_index & 3U)) & 3U;
    if (ecs_index + tail > ctx->ecs_cap) {
        return -1;
    }
    if (tail != 0U) {
        memset(ctx->ecs_buf + ecs_index, 0, tail);
    }

    ctx->jpeg_cfg.mode = JPEG_MODE_DECODE;
    ctx->jpeg_cfg.format_out = JPEG_DECODE_OUT_FORMAT_YUV422;
    ctx->jpeg_cfg.ecs_size = ecs_index;
    ctx->jpeg_cfg.src_size = ecs_index;
    ctx->jpeg_cfg.pixel_size = jpeg_decoder_image_size(ctx->jpeg_cfg.img_width_align,
                                                       ctx->jpeg_cfg.img_height_align,
                                                       ctx->jpeg_cfg.format_in);
    if (ctx->jpeg_cfg.pixel_size == 0U) {
        return -1;
    }

    HAL_FlushDCache_by_Addr((uint32_t *)ctx->ecs_buf, ecs_index + tail);

    return 0;
}

static jpeg_yuv_sample_t jpeg_decoder_sample_yuv444(const uint8_t *pix,
                                                    const Jpeg_InitTypeDef *cfg,
                                                    uint16_t sx,
                                                    uint16_t sy)
{
    uint32_t mcu_per_row = cfg->img_width_align / 8U;
    uint32_t mcu_x = sx / 8U;
    uint32_t mcu_y = sy / 8U;
    uint32_t lx = sx & 7U;
    uint32_t ly = sy & 7U;
    uint32_t base = (mcu_y * mcu_per_row + mcu_x) * 192U;
    uint32_t idx = ly * 8U + lx;

    return (jpeg_yuv_sample_t) {
        .y = pix[base + idx],
        .u = pix[base + 64U + idx],
        .v = pix[base + 128U + idx],
    };
}

static jpeg_yuv_sample_t jpeg_decoder_sample_yuv422(const uint8_t *pix,
                                                    const Jpeg_InitTypeDef *cfg,
                                                    uint16_t sx,
                                                    uint16_t sy)
{
    uint32_t mcu_per_row = cfg->img_width_align / 16U;
    uint32_t mcu_x = sx / 16U;
    uint32_t mcu_y = sy / 8U;
    uint32_t lx = sx & 15U;
    uint32_t ly = sy & 7U;
    uint32_t base = (mcu_y * mcu_per_row + mcu_x) * 256U;
    uint32_t y_idx = (lx < 8U) ? (ly * 8U + lx) : (64U + ly * 8U + (lx - 8U));
    uint32_t c_idx = ly * 8U + (lx >> 1);

    return (jpeg_yuv_sample_t) {
        .y = pix[base + y_idx],
        .u = pix[base + 128U + c_idx],
        .v = pix[base + 192U + c_idx],
    };
}

static jpeg_yuv_sample_t jpeg_decoder_sample_yuv420(const uint8_t *pix,
                                                    const Jpeg_InitTypeDef *cfg,
                                                    uint16_t sx,
                                                    uint16_t sy)
{
    uint32_t mcu_per_row = cfg->img_width_align / 16U;
    uint32_t mcu_x = sx / 16U;
    uint32_t mcu_y = sy / 16U;
    uint32_t lx = sx & 15U;
    uint32_t ly = sy & 15U;
    uint32_t base = (mcu_y * mcu_per_row + mcu_x) * 384U;
    uint32_t y_idx;
    uint32_t c_idx = (ly >> 1) * 8U + (lx >> 1);

    if (ly < 8U) {
        y_idx = (lx < 8U) ? (ly * 8U + lx) : (64U + ly * 8U + (lx - 8U));
    } else {
        y_idx = (lx < 8U) ? (128U + (ly - 8U) * 8U + lx) :
                            (192U + (ly - 8U) * 8U + (lx - 8U));
    }

    return (jpeg_yuv_sample_t) {
        .y = pix[base + y_idx],
        .u = pix[base + 256U + c_idx],
        .v = pix[base + 320U + c_idx],
    };
}

static jpeg_yuv_sample_t jpeg_decoder_sample_gray(const uint8_t *pix,
                                                  const Jpeg_InitTypeDef *cfg,
                                                  uint16_t sx,
                                                  uint16_t sy)
{
    uint32_t mcu_per_row = cfg->img_width_align / 8U;
    uint32_t mcu_x = sx / 8U;
    uint32_t mcu_y = sy / 8U;
    uint32_t lx = sx & 7U;
    uint32_t ly = sy & 7U;
    uint32_t base = (mcu_y * mcu_per_row + mcu_x) * 64U;

    return (jpeg_yuv_sample_t) {
        .y = pix[base + ly * 8U + lx],
        .u = 128U,
        .v = 128U,
    };
}

static jpeg_yuv_sample_t jpeg_decoder_sample_yuv(const uint8_t *pix,
                                                 const Jpeg_InitTypeDef *cfg,
                                                 uint16_t sx,
                                                 uint16_t sy)
{
    switch (cfg->format_in) {
    case JPEG_DECODE_IN_FORMAT_YUV444:
        return jpeg_decoder_sample_yuv444(pix, cfg, sx, sy);
    case JPEG_DECODE_IN_FORMAT_YUV422:
        return jpeg_decoder_sample_yuv422(pix, cfg, sx, sy);
    case JPEG_DECODE_IN_FORMAT_YUV420:
    case JPEG_DECODE_IN_FORMAT_YUV411:
        return jpeg_decoder_sample_yuv420(pix, cfg, sx, sy);
    case JPEG_DECODE_IN_FORMAT_GRAY:
    default:
        return jpeg_decoder_sample_gray(pix, cfg, sx, sy);
    }
}

static uint32_t jpeg_decoder_mcu_row_bytes(const Jpeg_InitTypeDef *cfg)
{
    if (cfg == NULL || cfg->sampling_v == 0U) {
        return 0U;
    }

    return jpeg_decoder_image_size(cfg->img_width_align, cfg->sampling_v, cfg->format_in);
}

static int32_t jpeg_decoder_get_scaled_size(lisa_jpeg_decoder_t *ctx,
                                            uint8_t *out_buf,
                                            uint32_t out_len,
                                            uint16_t *width,
                                            uint16_t *height)
{
    Jpeg_InitTypeDef *cfg = &ctx->jpeg_cfg;
    uint16_t scaled_width = cfg->img_width / ctx->scale_denom;
    uint16_t scaled_height = cfg->img_height / ctx->scale_denom;
    uint32_t needed;

    if (out_buf == NULL || width == NULL || height == NULL) {
        return -1;
    }

    if (scaled_width == 0U || scaled_height == 0U || (scaled_width & 1U) != 0U) {
        return -1;
    }

    needed = (uint32_t)scaled_width * scaled_height * 2U;
    if (out_len < needed) {
        LOGE("YUY2 output buffer too small: %u < %u", (unsigned int)out_len, (unsigned int)needed);
        return -1;
    }

    *width = scaled_width;
    *height = scaled_height;
    return 0;
}

static int32_t jpeg_decoder_get_full_frame_alloc_limit(lisa_jpeg_decoder_t *ctx,
                                                       uint32_t out_len,
                                                       uint32_t *limit)
{
    uint32_t scale_area;

    if (ctx == NULL || limit == NULL || out_len == 0U) {
        return -1;
    }

    scale_area = (uint32_t)ctx->scale_denom * ctx->scale_denom;
    if (scale_area == 0U || out_len > (UINT32_MAX / scale_area)) {
        return -1;
    }

    *limit = out_len * scale_area;
    if (*limit > (UINT32_MAX / 2U)) {
        return -1;
    }

    *limit *= 2U;
    return 0;
}

static int32_t jpeg_decoder_prepare_scaled_yuy2_full_frame(lisa_jpeg_decoder_t *ctx,
                                                           uint8_t *out_buf,
                                                           uint32_t out_len,
                                                           uint16_t *width,
                                                           uint16_t *height,
                                                           uint32_t *pixel_bytes)
{
    Jpeg_InitTypeDef *cfg = &ctx->jpeg_cfg;
    uint32_t old_pixel_cap;
    uint32_t old_linear_cap;
    uint32_t alloc_limit;
    uint32_t linear_bytes;
    int32_t ret;

    if ((ctx == NULL) || (width == NULL) || (height == NULL) || (pixel_bytes == NULL)) {
        return -1;
    }

    ret = jpeg_decoder_get_scaled_size(ctx, out_buf, out_len, width, height);
    if (ret != 0) {
        return ret;
    }

    ret = jpeg_decoder_get_full_frame_alloc_limit(ctx, out_len, &alloc_limit);
    if (ret != 0) {
        return ret;
    }

    *pixel_bytes = ctx->jpeg_cfg.pixel_size;
    if ((*pixel_bytes == 0U) || ((*pixel_bytes & 3U) != 0U)) {
        return -1;
    }

    if (*pixel_bytes > alloc_limit) {
        LOGE("full-frame decode pixel buffer too large: need=%u limit=%u",
             (unsigned int)*pixel_bytes,
             (unsigned int)alloc_limit);
        return -1;
    }

    old_pixel_cap = ctx->pixel_cap;
    if (jpeg_decoder_reserve_psram(&ctx->pixel_buf, &ctx->pixel_cap, *pixel_bytes) != 0) {
        return -1;
    }

    if (!jpeg_decoder_dma2d_scale_valid(ctx->scale_denom)) {
        LOGE("DMA2D scaler supports scale 1/1, 1/2, 1/3 and 1/4, not 1/%u",
             ctx->scale_denom);
        return -1;
    }
    if ((cfg->img_width & 1U) != 0U) {
        return -1;
    }

    linear_bytes = (uint32_t)cfg->img_width * cfg->img_height * 2U;
    if (linear_bytes == 0U || ((linear_bytes & 3U) != 0U)) {
        return -1;
    }
    if (linear_bytes > alloc_limit) {
        LOGE("full-frame decode linear buffer too large: need=%u limit=%u",
             (unsigned int)linear_bytes,
             (unsigned int)alloc_limit);
        return -1;
    }

    old_linear_cap = ctx->linear_row_cap;
    if (jpeg_decoder_reserve_psram(&ctx->linear_row_buf,
                                   &ctx->linear_row_cap,
                                   linear_bytes) != 0) {
        return -1;
    }

    if (old_linear_cap < linear_bytes) {
        LOGI("JPEG decode full-frame linear YUY2 buffer: size=%u img=%ux%u",
             (unsigned int)linear_bytes,
             (unsigned int)cfg->img_width,
             (unsigned int)cfg->img_height);
    }

    if (old_pixel_cap < *pixel_bytes) {
        LOGI("JPEG decode full-frame buffer: size=%u img=%ux%u align=%ux%u fmt=%u",
             (unsigned int)*pixel_bytes,
             (unsigned int)cfg->img_width,
             (unsigned int)cfg->img_height,
             (unsigned int)cfg->img_width_align,
             (unsigned int)cfg->img_height_align,
             (unsigned int)cfg->format_in);
    }

    return 0;
}

static int32_t jpeg_decoder_full_frame_dma_start(lisa_jpeg_decoder_t *ctx, uint32_t pixel_bytes)
{
    int32_t ret;

    if ((ctx == NULL) || (ctx->pixel_buf == NULL) ||
        (pixel_bytes == 0U) || ((pixel_bytes & 3U) != 0U)) {
        return -1;
    }

    jpeg_dec_gpdma_in_done = 0U;
    jpeg_dec_gpdma_out_done = 0U;

    HAL_InvalidateDCache_by_Addr((uint32_t *)ctx->pixel_buf, pixel_bytes);

    ret = GPDMA_Start_Normal(ctx->out_ch,
                             (uint32_t *)Jpeg0_PixelBuf(),
                             (uint32_t *)ctx->pixel_buf,
                             pixel_bytes / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("GPDMA_Start_Normal decode full-frame output failed:%d", ret);
        return ret;
    }

    ret = GPDMA_Start_Normal(ctx->in_ch,
                             (uint32_t *)ctx->ecs_buf,
                             (uint32_t *)Jpeg0_ECSBuf(),
                             (ctx->jpeg_cfg.ecs_size + sizeof(uint32_t) - 1U) / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("GPDMA_Start_Normal decode input failed:%d", ret);
        (void)GPDMA_Stop(ctx->out_ch);
        return ret;
    }

    return 0;
}

static int32_t jpeg_decoder_scale_full_frame_dma2d(lisa_jpeg_decoder_t *ctx,
                                                   uint8_t *out_buf,
                                                   uint16_t width,
                                                   uint16_t height,
                                                   uint16_t *out_width,
                                                   uint16_t *out_height);

static int32_t jpeg_decoder_build_scaled_yuy2_full_frame(lisa_jpeg_decoder_t *ctx,
                                                         uint8_t *out_buf,
                                                         uint16_t width,
                                                         uint16_t height,
                                                         uint32_t pixel_bytes,
                                                         uint16_t *out_width,
                                                         uint16_t *out_height)
{
    int32_t ret;

    ret = jpeg_decoder_full_frame_dma_start(ctx, pixel_bytes);
    if (ret != 0) {
        return ret;
    }

    ret = jpeg_decoder_wait_output_done(JPEG_DEC_DEFAULT_TIMEOUT_US);
    if (ret != 0) {
        return ret;
    }

    ret = jpeg_decoder_wait_input_done(JPEG_DEC_DEFAULT_TIMEOUT_US);
    if (ret != 0) {
        return ret;
    }

    HAL_InvalidateDCache_by_Addr((uint32_t *)ctx->pixel_buf, pixel_bytes);

    return jpeg_decoder_scale_full_frame_dma2d(ctx,
                                               out_buf,
                                               width,
                                               height,
                                               out_width,
                                               out_height);
}

static int32_t jpeg_decoder_build_linear_yuy2_full_frame(lisa_jpeg_decoder_t *ctx,
                                                         uint32_t *linear_bytes)
{
    Jpeg_InitTypeDef *cfg = &ctx->jpeg_cfg;
    uint16_t width = cfg->img_width;
    uint16_t height = cfg->img_height;
    uint32_t needed;

    if (ctx == NULL || ctx->pixel_buf == NULL || ctx->linear_row_buf == NULL ||
        linear_bytes == NULL || width == 0U || height == 0U || (width & 1U) != 0U) {
        return -1;
    }

    needed = (uint32_t)width * height * 2U;
    if (needed == 0U || (needed & 3U) != 0U || needed > ctx->linear_row_cap) {
        return -1;
    }

    for (uint16_t y = 0U; y < height; y++) {
        uint8_t *dst = ctx->linear_row_buf + (uint32_t)y * width * 2U;

        for (uint16_t x = 0U; x < width; x += 2U) {
            jpeg_yuv_sample_t p0 = jpeg_decoder_sample_yuv(ctx->pixel_buf, cfg, x, y);
            jpeg_yuv_sample_t p1 = jpeg_decoder_sample_yuv(ctx->pixel_buf, cfg, x + 1U, y);

            *dst++ = p0.y;
            *dst++ = (uint8_t)(((uint16_t)p0.u + p1.u) >> 1);
            *dst++ = p1.y;
            *dst++ = (uint8_t)(((uint16_t)p0.v + p1.v) >> 1);
        }
    }

    *linear_bytes = needed;
    HAL_FlushDCache_by_Addr((uint32_t *)ctx->linear_row_buf, needed);
    return 0;
}

static int32_t jpeg_decoder_scale_full_frame_dma2d(lisa_jpeg_decoder_t *ctx,
                                                   uint8_t *out_buf,
                                                   uint16_t width,
                                                   uint16_t height,
                                                   uint16_t *out_width,
                                                   uint16_t *out_height)
{
    Jpeg_InitTypeDef *cfg = &ctx->jpeg_cfg;
    uint32_t linear_bytes = 0U;
    uint32_t dst_bytes;
    int32_t ret;

    if (out_buf == NULL ||
        width != (cfg->img_width / ctx->scale_denom) ||
        height != (cfg->img_height / ctx->scale_denom)) {
        return -1;
    }

    ret = jpeg_decoder_build_linear_yuy2_full_frame(ctx, &linear_bytes);
    if (ret != 0) {
        return ret;
    }

    dst_bytes = (uint32_t)width * height * 2U;
    HAL_InvalidateDCache_by_Addr((uint32_t *)out_buf, dst_bytes);

    jpeg_dec_dma2d_done = 0U;
    ret = jpeg_decoder_config_dma2d_scale(ctx, cfg->img_width, cfg->img_height);
    if (ret != 0) {
        return ret;
    }

    ret = DMA2D_Start_Normal(ctx->dma2d_ch,
                             ctx->linear_row_buf,
                             out_buf,
                             linear_bytes / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("DMA2D_Start_Normal full-frame scale failed:%d", ret);
        return ret;
    }

    ret = jpeg_decoder_wait_dma2d_done(JPEG_DEC_DEFAULT_TIMEOUT_US);
    if (ret != 0) {
        (void)DMA2D_Stop(ctx->dma2d_ch);
        return ret;
    }

    HAL_InvalidateDCache_by_Addr((uint32_t *)out_buf, dst_bytes);

    if (out_width != NULL) {
        *out_width = width;
    }
    if (out_height != NULL) {
        *out_height = height;
    }

    LOGI("JPEG decoded by full-frame DMA2D: linear=%u out=%ux%u",
         (unsigned int)linear_bytes,
         (unsigned int)width,
         (unsigned int)height);

    return 0;
}

static void jpeg_decoder_build_linear_yuy2_strip_yuv422(const uint8_t *row_buf,
                                                        const Jpeg_InitTypeDef *cfg,
                                                        uint8_t *linear_buf,
                                                        uint16_t input_rows)
{
    uint16_t mcu_per_row = cfg->img_width_align / 16U;
    uint16_t width = cfg->img_width;

    for (uint16_t ly = 0U; ly < input_rows; ly++) {
        uint8_t *dst = linear_buf + (uint32_t)ly * width * 2U;

        for (uint16_t mcu_x = 0U; mcu_x < mcu_per_row; mcu_x++) {
            uint32_t base = (uint32_t)mcu_x * 256U;
            uint16_t mcu_pixel_x = mcu_x * 16U;

            if (mcu_pixel_x >= width) {
                break;
            }

            for (uint16_t pair = 0U; pair < 8U; pair++) {
                uint16_t lx = pair * 2U;
                uint16_t x = mcu_pixel_x + lx;
                uint32_t y_base;
                uint8_t y0;
                uint8_t y1;
                uint8_t u;
                uint8_t v;

                if ((x + 1U) >= width) {
                    break;
                }

                if (lx < 8U) {
                    y_base = base + (uint32_t)ly * 8U + lx;
                } else {
                    y_base = base + 64U + (uint32_t)ly * 8U + (lx - 8U);
                }

                y0 = row_buf[y_base];
                y1 = row_buf[y_base + 1U];
                u = row_buf[base + 128U + (uint32_t)ly * 8U + pair];
                v = row_buf[base + 192U + (uint32_t)ly * 8U + pair];

                *dst++ = y0;
                *dst++ = u;
                *dst++ = y1;
                *dst++ = v;
            }
        }
    }
}

static int32_t jpeg_decoder_build_linear_yuy2_strip_to(lisa_jpeg_decoder_t *ctx,
                                                       const uint8_t *row_buf,
                                                       uint8_t *linear_buf,
                                                       uint16_t input_rows)
{
    Jpeg_InitTypeDef *cfg = &ctx->jpeg_cfg;
    uint16_t width = cfg->img_width;

    if (row_buf == NULL || linear_buf == NULL || input_rows == 0U || (width & 1U) != 0U) {
        return -1;
    }

    if (cfg->format_in == JPEG_DECODE_IN_FORMAT_YUV422 &&
        cfg->sampling_h == 2U * JPEG_DEC_BLOCK_BASIC_PIXELS &&
        cfg->sampling_v == JPEG_DEC_BLOCK_BASIC_PIXELS) {
        jpeg_decoder_build_linear_yuy2_strip_yuv422(row_buf, cfg, linear_buf, input_rows);
    } else {
        for (uint16_t local_y = 0U; local_y < input_rows; local_y++) {
            uint8_t *dst = linear_buf + (uint32_t)local_y * width * 2U;
            uint16_t sy = local_y;

            for (uint16_t x = 0U; x < width; x += 2U) {
                jpeg_yuv_sample_t p0 = jpeg_decoder_sample_yuv(row_buf, cfg, x, sy);
                jpeg_yuv_sample_t p1 = jpeg_decoder_sample_yuv(row_buf, cfg, x + 1U, sy);

                *dst++ = p0.y;
                *dst++ = (uint8_t)(((uint16_t)p0.u + p1.u) >> 1);
                *dst++ = p1.y;
                *dst++ = (uint8_t)(((uint16_t)p0.v + p1.v) >> 1);
            }
        }
    }

    return 0;
}

static int32_t jpeg_decoder_append_dma2d_strip(lisa_jpeg_decoder_t *ctx,
                                               jpeg_dma2d_strip_t *strip,
                                               const uint8_t *row_buf,
                                               uint16_t mcu_row)
{
    Jpeg_InitTypeDef *cfg = &ctx->jpeg_cfg;
    uint32_t row_start;
    uint32_t row_linear_bytes;
    uint32_t offset;

    if (ctx == NULL || strip == NULL || row_buf == NULL || strip->linear_buf == NULL ||
        cfg->sampling_v == 0U) {
        return -1;
    }

    if (strip->mcu_rows == 0U) {
        strip->start_mcu_row = mcu_row;
        strip->linear_bytes = 0U;
    } else if (mcu_row != (uint16_t)(strip->start_mcu_row + strip->mcu_rows)) {
        LOGE("non-contiguous DMA2D strip row: start=%u count=%u row=%u",
             (unsigned int)strip->start_mcu_row,
             (unsigned int)strip->mcu_rows,
             (unsigned int)mcu_row);
        return -1;
    }

    row_start = (uint32_t)mcu_row * cfg->sampling_v;
    if ((row_start + cfg->sampling_v) > cfg->img_height) {
        LOGE("DMA2D strip requires full MCU rows: row_start=%u sampling_v=%u height=%u",
             (unsigned int)row_start,
             (unsigned int)cfg->sampling_v,
             (unsigned int)cfg->img_height);
        return -1;
    }

    row_linear_bytes = (uint32_t)cfg->img_width * cfg->sampling_v * 2U;
    offset = strip->linear_bytes;
    if (row_linear_bytes == 0U || (offset + row_linear_bytes) > strip->linear_cap) {
        LOGE("DMA2D strip buffer too small: offset=%u row=%u cap=%u",
             (unsigned int)offset,
             (unsigned int)row_linear_bytes,
             (unsigned int)strip->linear_cap);
        return -1;
    }

    if (jpeg_decoder_build_linear_yuy2_strip_to(ctx,
                                                row_buf,
                                                strip->linear_buf + offset,
                                                cfg->sampling_v) != 0) {
        return -1;
    }

    strip->mcu_rows++;
    strip->linear_bytes += row_linear_bytes;

    return 0;
}

static int32_t jpeg_decoder_start_dma2d_strip(lisa_jpeg_decoder_t *ctx,
                                              jpeg_dma2d_strip_t *strip,
                                              uint8_t slot,
                                              uint8_t *out_buf,
                                              uint16_t width,
                                              uint16_t height,
                                              jpeg_dma2d_pending_t *pending)
{
    Jpeg_InitTypeDef *cfg = &ctx->jpeg_cfg;
    uint32_t row_start;
    uint16_t input_rows;
    uint16_t output_rows;
    uint16_t dst_y;
    uint8_t *dst;
    uint32_t expected_bytes;
    uint32_t dst_bytes;
    int32_t ret;

    if (ctx == NULL || strip == NULL || out_buf == NULL || pending == NULL) {
        return -1;
    }
    if (pending->busy != 0U) {
        LOGE("DMA2D strip start while previous transfer busy");
        return -1;
    }
    if (strip->mcu_rows == 0U) {
        return 0;
    }

    input_rows = strip->mcu_rows * cfg->sampling_v;
    row_start = (uint32_t)strip->start_mcu_row * cfg->sampling_v;
    output_rows = input_rows / ctx->scale_denom;
    dst_y = (uint16_t)(row_start / ctx->scale_denom);
    expected_bytes = (uint32_t)cfg->img_width * input_rows * 2U;

    if ((input_rows == 0U) ||
        ((input_rows % ctx->scale_denom) != 0U) ||
        (strip->linear_bytes != expected_bytes) ||
        ((strip->linear_bytes & 3U) != 0U) ||
        (output_rows == 0U) ||
        ((row_start + input_rows) > cfg->img_height) ||
        (dst_y + output_rows > height) ||
        (width != (cfg->img_width / ctx->scale_denom))) {
        LOGE("invalid DMA2D strip scale: start=%u mcu_rows=%u input_rows=%u bytes=%u/%u out=%ux%u dst_y=%u",
             (unsigned int)strip->start_mcu_row,
             (unsigned int)strip->mcu_rows,
             (unsigned int)input_rows,
             (unsigned int)strip->linear_bytes,
             (unsigned int)expected_bytes,
             (unsigned int)width,
             (unsigned int)height,
             (unsigned int)dst_y);
        return -1;
    }

    HAL_FlushDCache_by_Addr((uint32_t *)strip->linear_buf, strip->linear_bytes);

    dst = out_buf + (uint32_t)dst_y * width * 2U;
    dst_bytes = (uint32_t)width * output_rows * 2U;
    HAL_InvalidateDCache_by_Addr((uint32_t *)dst, dst_bytes);

    jpeg_dec_dma2d_done = 0U;
    ret = jpeg_decoder_config_dma2d_scale(ctx, cfg->img_width, input_rows);
    if (ret != 0) {
        return ret;
    }

    ret = DMA2D_Start_Normal(ctx->dma2d_ch,
                             strip->linear_buf,
                             dst,
                             strip->linear_bytes / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("DMA2D_Start_Normal strip scale failed:%d", ret);
        return ret;
    }

    pending->busy = 1U;
    pending->slot = slot;
    pending->dst = dst;
    pending->dst_bytes = dst_bytes;

    strip->mcu_rows = 0U;
    strip->linear_bytes = 0U;
    strip->flush_count++;

    return 0;
}

static int32_t jpeg_decoder_wait_dma2d_strip(lisa_jpeg_decoder_t *ctx,
                                             jpeg_dma2d_pending_t *pending)
{
    int32_t ret;

    if (ctx == NULL || pending == NULL) {
        return -1;
    }
    if (pending->busy == 0U) {
        return 0;
    }

    ret = jpeg_decoder_wait_dma2d_done(JPEG_DEC_DEFAULT_TIMEOUT_US);
    if (ret != 0) {
        (void)DMA2D_Stop(ctx->dma2d_ch);
        return ret;
    }

    HAL_InvalidateDCache_by_Addr((uint32_t *)pending->dst, pending->dst_bytes);
    pending->busy = 0U;
    pending->dst = NULL;
    pending->dst_bytes = 0U;

    return 0;
}

static int32_t jpeg_decoder_flush_dma2d_strip(lisa_jpeg_decoder_t *ctx,
                                              jpeg_dma2d_strip_t *strip,
                                              uint8_t *out_buf,
                                              uint16_t width,
                                              uint16_t height)
{
    jpeg_dma2d_pending_t pending = {0};
    int32_t ret;

    ret = jpeg_decoder_start_dma2d_strip(ctx, strip, 0U, out_buf, width, height, &pending);
    if (ret != 0) {
        return ret;
    }

    return jpeg_decoder_wait_dma2d_strip(ctx, &pending);
}

static int32_t jpeg_decoder_build_scaled_yuy2_stream_paused(lisa_jpeg_decoder_t *ctx,
                                                            uint8_t *out_buf,
                                                            uint16_t width,
                                                            uint16_t height,
                                                            uint32_t row_bytes,
                                                            uint16_t row_count,
                                                            uint16_t *out_width,
                                                            uint16_t *out_height)
{
    Jpeg_InitTypeDef *cfg = &ctx->jpeg_cfg;
    jpeg_dma2d_strip_t strip = {0};
    uint32_t strip_slot_bytes;
    uint16_t processed_rows = 0U;
    int32_t ret;

    if (ctx == NULL || out_buf == NULL || ctx->linear_row_buf == NULL ||
        ctx->dma2d_strip_mcu_rows == 0U) {
        return -1;
    }

    strip_slot_bytes = (uint32_t)cfg->img_width * cfg->sampling_v *
                       ctx->dma2d_strip_mcu_rows * 2U;
    if (strip_slot_bytes == 0U || strip_slot_bytes > ctx->linear_row_cap) {
        LOGE("invalid paused DMA2D strip: slot=%u cap=%u",
             (unsigned int)strip_slot_bytes,
             (unsigned int)ctx->linear_row_cap);
        return -1;
    }

    strip.linear_buf = ctx->linear_row_buf;
    strip.linear_cap = strip_slot_bytes;

    LOGI("JPEG decode paused row mode: strip_mcu_rows=%u strip_rows=%u row_bytes=%u rows=%u",
         (unsigned int)ctx->dma2d_strip_mcu_rows,
         (unsigned int)(ctx->dma2d_strip_mcu_rows * cfg->sampling_v),
         (unsigned int)row_bytes,
         (unsigned int)row_count);

    ret = jpeg_decoder_dma_start_row_pause(ctx, row_bytes);
    if (ret != 0) {
        return ret;
    }

    while (processed_rows < row_count) {
        ret = jpeg_decoder_wait_output_done(JPEG_DEC_DEFAULT_TIMEOUT_US);
        if (ret != 0) {
            LOGE("paused decode output row timeout: row=%u/%u",
                 (unsigned int)processed_rows,
                 (unsigned int)row_count);
            return ret;
        }

        HAL_InvalidateDCache_by_Addr((uint32_t *)ctx->row_buf[0], row_bytes);

        ret = jpeg_decoder_append_dma2d_strip(ctx,
                                              &strip,
                                              ctx->row_buf[0],
                                              processed_rows);
        if (ret != 0) {
            return ret;
        }

        processed_rows++;

        if (strip.mcu_rows >= ctx->dma2d_strip_mcu_rows || processed_rows == row_count) {
            ret = jpeg_decoder_flush_dma2d_strip(ctx, &strip, out_buf, width, height);
            if (ret != 0) {
                return ret;
            }
        }

        if (processed_rows < row_count) {
            ret = jpeg_decoder_start_output_row(ctx, row_bytes);
            if (ret != 0) {
                return ret;
            }
        }
    }

    ret = jpeg_decoder_wait_input_done(JPEG_DEC_DEFAULT_TIMEOUT_US);
    if (ret != 0) {
        return ret;
    }

    if (out_width != NULL) {
        *out_width = width;
    }
    if (out_height != NULL) {
        *out_height = height;
    }

    LOGD("JPEG decoded by paused MCU rows: strip_mcu_rows=%u strip_flush=%u row_bytes=%u rows=%u out=%ux%u",
         (unsigned int)ctx->dma2d_strip_mcu_rows,
         (unsigned int)strip.flush_count,
         (unsigned int)row_bytes,
         (unsigned int)row_count,
         (unsigned int)width,
         (unsigned int)height);

    return 0;
}

static int32_t jpeg_decoder_prepare_scaled_yuy2_stream(lisa_jpeg_decoder_t *ctx,
                                                       uint8_t *out_buf,
                                                       uint32_t out_len,
                                                       uint16_t *width,
                                                       uint16_t *height,
                                                       uint32_t *row_bytes,
                                                       uint16_t *row_count)
{
    Jpeg_InitTypeDef *cfg = &ctx->jpeg_cfg;
    uint32_t old_row_cap0;
    uint32_t old_linear_cap;
    uint32_t linear_row_bytes;
    uint32_t linear_alloc_bytes;
    uint16_t strip_mcu_rows;
    uint16_t strip_rows;
    uint8_t strip_slots;
    int32_t ret;

    if (width == NULL || height == NULL || row_bytes == NULL || row_count == NULL) {
        return -1;
    }

    ret = jpeg_decoder_get_scaled_size(ctx, out_buf, out_len, width, height);
    if (ret != 0) {
        return ret;
    }

    *row_bytes = jpeg_decoder_mcu_row_bytes(cfg);
    if (*row_bytes == 0U || ((*row_bytes & 3U) != 0U) || cfg->sampling_v == 0U) {
        return -1;
    }

    *row_count = cfg->img_height_align / cfg->sampling_v;
    if (*row_count == 0U) {
        return -1;
    }

    old_row_cap0 = ctx->row_cap[0];
    old_linear_cap = ctx->linear_row_cap;

    if (jpeg_decoder_reserve_psram(&ctx->row_buf[0], &ctx->row_cap[0], *row_bytes) != 0) {
        return -1;
    }

    strip_mcu_rows = ctx->dma2d_strip_mcu_rows;

    if (!jpeg_decoder_dma2d_scale_valid(ctx->scale_denom)) {
        LOGE("DMA2D scaler supports scale 1/1, 1/2, 1/3 and 1/4, not 1/%u",
             ctx->scale_denom);
        return -1;
    }
    if ((cfg->img_width & 1U) != 0U ||
        (cfg->sampling_v % ctx->scale_denom) != 0U ||
        (cfg->img_height % cfg->sampling_v) != 0U) {
        LOGE("unsupported DMA2D row scale geometry: img=%ux%u sampling_v=%u scale=1/%u",
             cfg->img_width, cfg->img_height, cfg->sampling_v, ctx->scale_denom);
        return -1;
    }

    if (strip_mcu_rows == 0U) {
        strip_mcu_rows = 1U;
    }
    if (strip_mcu_rows > *row_count) {
        strip_mcu_rows = *row_count;
    }
    ctx->dma2d_strip_mcu_rows = strip_mcu_rows;

    strip_rows = strip_mcu_rows * cfg->sampling_v;
    linear_row_bytes = (uint32_t)cfg->img_width * strip_rows * 2U;
    if (linear_row_bytes == 0U || ((linear_row_bytes & 3U) != 0U)) {
        return -1;
    }
    strip_slots = 1U;
    linear_alloc_bytes = linear_row_bytes * strip_slots;
    if (jpeg_decoder_reserve_psram(&ctx->linear_row_buf,
                                   &ctx->linear_row_cap,
                                   linear_alloc_bytes) != 0) {
        return -1;
    }

    if (old_linear_cap < linear_alloc_bytes) {
        LOGI("JPEG decode DMA2D linear strip buffer: mcu_rows=%u rows=%u slot=%u count=%u total=%u",
             (unsigned int)strip_mcu_rows,
             (unsigned int)strip_rows,
             (unsigned int)linear_row_bytes,
             (unsigned int)strip_slots,
             (unsigned int)linear_alloc_bytes);
    }

    if (old_row_cap0 < *row_bytes) {
        LOGI("JPEG decode MCU-row buffer: count=1 row=%u total=%u rows=%u",
             (unsigned int)*row_bytes,
             (unsigned int)*row_bytes,
             (unsigned int)*row_count);
    }

    return 0;
}

static int32_t jpeg_decoder_build_scaled_yuy2_stream(lisa_jpeg_decoder_t *ctx,
                                                     uint8_t *out_buf,
                                                     uint16_t width,
                                                     uint16_t height,
                                                     uint32_t row_bytes,
                                                     uint16_t row_count,
                                                     uint16_t *out_width,
                                                     uint16_t *out_height)
{
    return jpeg_decoder_build_scaled_yuy2_stream_paused(ctx,
                                                        out_buf,
                                                        width,
                                                        height,
                                                        row_bytes,
                                                        row_count,
                                                        out_width,
                                                        out_height);
}

int32_t lisa_jpeg_decoder_init(lisa_jpeg_decoder_t *ctx, const lisa_jpeg_decode_cfg_t *cfg)
{
    uint8_t scale_denom = 0U;

    if (ctx == NULL || cfg == NULL ||
        !jpeg_decoder_scale_to_denom(cfg->scale, &scale_denom)) {
        return -1;
    }

    memset(ctx, 0, sizeof(*ctx));
    ctx->scale_denom = scale_denom;
    ctx->output_format = (cfg->out_format == 0U) ?
                         LISA_JPEG_PIXEL_FORMAT_YUY2 :
                         cfg->out_format;
    if (ctx->output_format != LISA_JPEG_PIXEL_FORMAT_YUY2 &&
        ctx->output_format != LISA_JPEG_PIXEL_FORMAT_RGB565) {
        LOGE("unsupported JPEG decode output format:%u", (unsigned int)ctx->output_format);
        return -1;
    }
    ctx->in_ch = cfg->gpdma_in_ch;
    ctx->out_ch = cfg->gpdma_out_ch;

    if (ctx->output_format == LISA_JPEG_PIXEL_FORMAT_YUY2 &&
        (!jpeg_decoder_gpdma_channel_valid(ctx->in_ch) ||
         !jpeg_decoder_gpdma_channel_valid(ctx->out_ch) || ctx->in_ch == ctx->out_ch)) {
        LOGE("invalid decode GPDMA channels: input=%u output=%u",
             (unsigned int)ctx->in_ch, (unsigned int)ctx->out_ch);
        return -1;
    }
    switch (cfg->full_frame_dma) {
    case LISA_JPEG_FULL_FRAME_DMA_ENABLE:
        ctx->use_full_frame_dma = 1U;
        break;
    case LISA_JPEG_FULL_FRAME_DMA_DISABLE:
        ctx->use_full_frame_dma = 0U;
        break;
    default:
        LOGE("invalid full_frame_dma:%u", (unsigned int)cfg->full_frame_dma);
        return -1;
    }
    ctx->dma2d_ch = cfg->dma2d_ch;

    if (ctx->output_format == LISA_JPEG_PIXEL_FORMAT_RGB565) {
        if (ctx->scale_denom != 1U) {
            LOGE("RGB565 JPEG decode does not support scale 1/%u", ctx->scale_denom);
            return -1;
        }

        ctx->initialized = 1U;
        return 0;
    }

    ctx->dma2d_strip_mcu_rows =
        (!ctx->use_full_frame_dma && cfg->dma2d_strip_mcu_rows != 0U) ?
            cfg->dma2d_strip_mcu_rows :
            1U;

    if (!jpeg_decoder_dma2d_channel_valid(ctx->dma2d_ch)) {
        LOGE("invalid DMA2D scale channel:%u", (unsigned int)ctx->dma2d_ch);
        return -1;
    }
    if (!jpeg_decoder_dma2d_scale_valid(ctx->scale_denom)) {
        LOGE("DMA2D scaler supports scale 1/1, 1/2, 1/3 and 1/4, not 1/%u",
             ctx->scale_denom);
        return -1;
    }

    if (jpeg_decoder_config_dma(ctx) != 0) {
        lisa_jpeg_decoder_deinit(ctx);
        return -1;
    }

    ctx->initialized = 1U;
    return 0;
}

int32_t lisa_jpeg_decoder_reserve_input(lisa_jpeg_decoder_t *ctx, uint32_t max_jpeg_len)
{
    if (ctx == NULL || !ctx->initialized || max_jpeg_len == 0U ||
        max_jpeg_len > (UINT32_MAX - 8U)) {
        return -1;
    }

    return jpeg_decoder_reserve_psram(&ctx->ecs_buf, &ctx->ecs_cap,
                                      max_jpeg_len + 8U);
}

static int32_t lisa_jpeg_decode_rgb565(lisa_jpeg_decoder_t *ctx,
                                       const uint8_t *jpeg_data,
                                       uint32_t jpeg_len,
                                       uint8_t *out_buf,
                                       uint32_t out_len,
                                       uint16_t *out_width,
                                       uint16_t *out_height)
{
    Jpeg_DecoderCfg dec_cfg = {
        .output_format = JPEG_PIXEL_FORMAT_RGB565,
    };
    uint16_t width = 0U;
    uint16_t height = 0U;
    uint32_t needed;
    uint32_t ret;
    int32_t lock_ret;

    ret = (uint32_t)jpeg_decoder_parse_jpeg(ctx, jpeg_data, jpeg_len);
    if (ret != 0U) {
        return -1;
    }

    if (ctx->jpeg_cfg.img_width == 0U ||
        ctx->jpeg_cfg.img_height == 0U ||
        ctx->jpeg_cfg.img_width > (UINT32_MAX / ctx->jpeg_cfg.img_height / 2U)) {
        return -1;
    }

    needed = (uint32_t)ctx->jpeg_cfg.img_width * ctx->jpeg_cfg.img_height * 2U;
    if (out_len < needed) {
        LOGE("RGB565 output buffer too small: %u < %u",
             (unsigned int)out_len,
             (unsigned int)needed);
        return -1;
    }

    lock_ret = lisa_jpeg_hw_lock(JPEG_DEC_HW_LOCK_TIMEOUT_MS);
    if (lock_ret != 0) {
        return lock_ret;
    }

    ret = jpeg_decoder(jpeg_data, jpeg_len, out_buf, &width, &height, dec_cfg);
    lisa_jpeg_encoder_hw_mark_dirty();
    lisa_jpeg_hw_unlock();
    if (ret != 0U || width == 0U || height == 0U) {
        LOGE("RGB565 JPEG decode failed:%u", (unsigned int)ret);
        return -1;
    }

    if (out_width != NULL) {
        *out_width = width;
    }
    if (out_height != NULL) {
        *out_height = height;
    }

    return 0;
}

int32_t lisa_jpeg_decode(lisa_jpeg_decoder_t *ctx,
                                     const uint8_t *jpeg_data,
                                     uint32_t jpeg_len,
                                     uint8_t *out_buf,
                                     uint32_t out_len,
                                     uint16_t *out_width,
                                     uint16_t *out_height)
{
    int32_t ret;
    bool hw_locked = false;
    bool hw_started = false;
    uint16_t scaled_width = 0U;
    uint16_t scaled_height = 0U;
    uint32_t row_bytes = 0U;
    uint16_t row_count = 0U;
    uint32_t pixel_bytes = 0U;

    if (ctx == NULL || !ctx->initialized || jpeg_data == NULL || jpeg_len == 0U || out_buf == NULL) {
        return -1;
    }

    if (ctx->output_format == LISA_JPEG_PIXEL_FORMAT_RGB565) {
        return lisa_jpeg_decode_rgb565(ctx,
                                       jpeg_data,
                                       jpeg_len,
                                       out_buf,
                                       out_len,
                                       out_width,
                                       out_height);
    }

    ret = lisa_jpeg_hw_lock(JPEG_DEC_HW_LOCK_TIMEOUT_MS);
    if (ret != 0) {
        return ret;
    }
    hw_locked = true;

    ret = jpeg_decoder_parse_jpeg(ctx, jpeg_data, jpeg_len);
    if (ret != 0) {
        goto hw_cleanup;
    }

    if ((ctx->jpeg_cfg.img_width % ctx->scale_denom) != 0U ||
        (ctx->jpeg_cfg.img_height % ctx->scale_denom) != 0U) {
        LOGE("JPEG size %ux%u is not divisible by scale 1/%u",
             ctx->jpeg_cfg.img_width, ctx->jpeg_cfg.img_height, ctx->scale_denom);
        ret = -1;
        goto hw_cleanup;
    }

    if (ctx->use_full_frame_dma) {
        ret = jpeg_decoder_prepare_scaled_yuy2_full_frame(ctx,
                                                          out_buf,
                                                          out_len,
                                                          &scaled_width,
                                                          &scaled_height,
                                                          &pixel_bytes);
        if (ret != 0) {
            goto hw_cleanup;
        }
    } else {
        ret = jpeg_decoder_prepare_scaled_yuy2_stream(ctx,
                                                      out_buf,
                                                      out_len,
                                                      &scaled_width,
                                                      &scaled_height,
                                                      &row_bytes,
                                                      &row_count);
        if (ret != 0) {
            goto hw_cleanup;
        }
    }

    ret = Jpeg_Initialize(Jpeg0(), NULL, &ctx->jpeg_cfg);
    if (ret != 0) {
        LOGE("Jpeg_Initialize decode failed:%d", ret);
        goto hw_cleanup;
    }

    jpeg_decoder_send_base_table(ctx->base_table, sizeof(ctx->base_table) / sizeof(ctx->base_table[0]));
    jpeg_decoder_send_min_table(ctx->min_table, sizeof(ctx->min_table) / sizeof(ctx->min_table[0]));
    jpeg_decoder_send_symbol_table(ctx->symbol_table, sizeof(ctx->symbol_table) / sizeof(ctx->symbol_table[0]));
    jpeg_decoder_send_quantization_table(ctx->qtable, (sizeof(ctx->qtable) / sizeof(ctx->qtable[0])) / 2U);

    ret = jpeg_decoder_config_dma(ctx);
    if (ret != 0) {
        goto hw_cleanup;
    }

    ret = Jpeg_Start(Jpeg0());
    if (ret != 0) {
        LOGE("Jpeg_Start decode failed:%d", ret);
        goto hw_cleanup;
    }
    hw_started = true;

    if (ctx->use_full_frame_dma) {
        ret = jpeg_decoder_build_scaled_yuy2_full_frame(ctx,
                                                        out_buf,
                                                        scaled_width,
                                                        scaled_height,
                                                        pixel_bytes,
                                                        out_width,
                                                        out_height);
    } else {
        ret = jpeg_decoder_build_scaled_yuy2_stream(ctx,
                                                    out_buf,
                                                    scaled_width,
                                                    scaled_height,
                                                    row_bytes,
                                                    row_count,
                                                    out_width,
                                                    out_height);
    }
    (void)GPDMA_Stop(ctx->in_ch);
    (void)GPDMA_Stop(ctx->out_ch);
    if (ctx->dma2d_configured) {
        (void)DMA2D_Stop(ctx->dma2d_ch);
    }
    if (ret != 0) {
        goto hw_cleanup;
    }

hw_cleanup:
    if (hw_started) {
        (void)Jpeg_Stop(Jpeg0());
    }
    (void)Jpeg_Uninitialize(Jpeg0());
    lisa_jpeg_encoder_hw_mark_dirty();
    if (hw_locked) {
        lisa_jpeg_hw_unlock();
    }

    if (ret != 0) {
        return ret;
    }

    return 0;
}

void lisa_jpeg_decoder_deinit(lisa_jpeg_decoder_t *ctx)
{
    if (ctx == NULL) {
        return;
    }

    (void)GPDMA_Stop(ctx->in_ch);
    (void)GPDMA_Stop(ctx->out_ch);
    if (ctx->dma2d_configured && jpeg_decoder_dma2d_channel_valid(ctx->dma2d_ch)) {
        (void)DMA2D_Stop(ctx->dma2d_ch);
    }

    if (ctx->ecs_buf != NULL) {
        psram_free(ctx->ecs_buf);
    }
    if (ctx->pixel_buf != NULL) {
        psram_free(ctx->pixel_buf);
    }
    for (uint32_t i = 0; i < 2U; i++) {
        if (ctx->row_buf[i] != NULL) {
            psram_free(ctx->row_buf[i]);
        }
    }
    if (ctx->linear_row_buf != NULL) {
        psram_free(ctx->linear_row_buf);
    }

    memset(ctx, 0, sizeof(*ctx));
}
