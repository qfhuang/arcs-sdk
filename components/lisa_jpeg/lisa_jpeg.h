/* Define to prevent recursive inclusion -------------------------------------*/
#ifndef __LISA_JPEG_H__
#define __LISA_JPEG_H__

#ifdef __cplusplus
extern "C" {
#endif

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "chip.h"
#include "mmio.h"
#include "cache.h"
#include "IOMuxManager.h"
#include "ClockManager.h"
#include "PSRAMManager.h"
#include "Driver_GPDMA.h"
#include "Driver_DMA2D.h"
#include "Driver_JPEG.h"
#include "log_print.h"
//#include "csk_timer.h"
#include "systick.h"
//#include "csk_driver.h"

//#include "csk_clk_reset.h"
//#include "check.h"

typedef enum {
    LISA_JPEG_PIXEL_FORMAT_YUV422 = 0x00U,
    LISA_JPEG_PIXEL_FORMAT_YUV420 = 0x01U,
    LISA_JPEG_PIXEL_FORMAT_YUV444 = 0x02U,
    LISA_JPEG_PIXEL_FORMAT_YUV411 = 0x03U,
    LISA_JPEG_PIXEL_FORMAT_GRAY   = 0x04U,
    LISA_JPEG_PIXEL_FORMAT_RGB888 = 0x05U,
    LISA_JPEG_PIXEL_FORMAT_RGB565 = 0x06U,
    LISA_JPEG_PIXEL_FORMAT_YUY2   = 0x07U,

    LISA_JPEG_PIXEL_FORMAT_BUTT
} lisa_jpeg_pixel_format_t;

#define LISA_JPEG_ENCODER_ECS_OUTPUT_BUFFER_SIZE  (384 * 1024)
#define LISA_JPEG_ENCODER_QUALITY_DEFAULT         75U
#define LISA_JPEG_ENCODER_TIMEOUT_DEFAULT_MS      1000U
#define LISA_JPEG_ENCODER_DQT_SIZE                69U
#define LISA_JPEG_ENCODER_QTABLE_WORDS            128U

typedef enum {
    LISA_JPEG_SCALE_NONE = 0x00U,
    LISA_JPEG_SCALE_1_2  = 0x02U,
    LISA_JPEG_SCALE_1_3  = 0x03U,
    LISA_JPEG_SCALE_1_4  = 0x04U,
} lisa_jpeg_scale_t;

typedef enum {
    LISA_JPEG_FULL_FRAME_DMA_ENABLE  = 0x00U,
    LISA_JPEG_FULL_FRAME_DMA_DISABLE = 0x01U,
} lisa_jpeg_full_frame_dma_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t input_format;  /* LISA_JPEG_PIXEL_FORMAT_* */
    uint8_t quality;       /* 1..99, 0 uses LISA_JPEG_ENCODER_QUALITY_DEFAULT */
    uint32_t timeout_ms;   /* 0 uses LISA_JPEG_ENCODER_TIMEOUT_DEFAULT_MS */
} lisa_jpeg_encoder_cfg_t;

typedef struct lisa_jpeg_encoder_tables lisa_jpeg_encoder_tables_t;

typedef struct {
    Jpeg_InitTypeDef jpeg_cfg;
    csk_dma2d_ch_t in_ch;
    csk_dma2d_ch_t transfer_ch;
    csk_dma2d_ch_t out_ch;
    uint8_t *pipo_buf[2];
    uint8_t *pipo_buf_ori[2];
    uint8_t *ecs_output_buffer;
    uint8_t *ecs_output_buffer_ori;
    uint8_t *mcu_buffer;
    uint8_t *mcu_buffer_ori;
    uint8_t *planar_buffer;
    uint8_t *planar_buffer_ori;
    uint32_t pipo_buf_len;
    uint32_t ecs_len;
    uint8_t input_format;
    uint8_t *stream_mcu_buffer;
    uint8_t *stream_mcu_buffer_ori;
    uint32_t stream_mcu_len;
    uint8_t *stream_out_buf;
    uint32_t stream_out_cap;
    uint16_t stream_next_row;
    uint8_t stream_mode;
    uint8_t streaming;
    uint8_t hw_configured;
    uint8_t quality;
    uint32_t timeout_ms;
    lisa_jpeg_encoder_tables_t *tables;
    uint8_t initialized;
} lisa_jpeg_encoder_t;

typedef struct {
    /* Optional scale ratio. 0/LISA_JPEG_SCALE_NONE defaults to 1:1. */
    lisa_jpeg_scale_t scale;
    /* Optional output format. 0 defaults to YUY2. Supports YUY2 and RGB565. RGB565 only supports 1/1 scale. */
    uint8_t out_format;
    /* Required GPDMA channel for feeding JPEG ECS data. Used by YUY2 output. */
    csk_gpdma_ch_t gpdma_in_ch;
    /* Required GPDMA channel for receiving JPEG pixel data. Used by YUY2 output. */
    csk_gpdma_ch_t gpdma_out_ch;
    /* Optional DMA mode. 0/LISA_JPEG_FULL_FRAME_DMA_ENABLE uses full-frame mode. */
    lisa_jpeg_full_frame_dma_t full_frame_dma;
    /* Optional MCU rows per DMA2D strip in YUY2 MCU-row mode. 0 defaults to 1. Keep this name explicit. */
    uint8_t dma2d_strip_mcu_rows;
    /* Required DMA2D channel for YUY2 scaling/output assembly. Must be dma_2d_ch6..dma_2d_ch9 for YUY2. */
    csk_dma2d_ch_t dma2d_ch;
} lisa_jpeg_decode_cfg_t;

typedef struct {
    Jpeg_InitTypeDef jpeg_cfg;
    csk_gpdma_ch_t in_ch;
    csk_gpdma_ch_t out_ch;
    csk_dma2d_ch_t dma2d_ch;
    uint8_t *ecs_buf;
    uint8_t *pixel_buf;
    uint8_t *row_buf[2];
    uint8_t *linear_row_buf;
    uint32_t ecs_cap;
    uint32_t pixel_cap;
    uint32_t row_cap[2];
    uint32_t linear_row_cap;
    uint32_t qtable[256];
    uint32_t min_table[16];
    uint32_t base_table[64];
    uint32_t symbol_table[336];
    uint8_t scale_denom;
    uint8_t output_format;
    uint8_t dma_configured;
    uint8_t use_full_frame_dma;
    uint8_t dma2d_strip_mcu_rows;
    uint8_t dma2d_configured;
    uint8_t initialized;
} lisa_jpeg_decoder_t;

int32_t lisa_jpeg_encoder_init(lisa_jpeg_encoder_t *ctx, const lisa_jpeg_encoder_cfg_t *cfg);
int32_t lisa_jpeg_encode(lisa_jpeg_encoder_t *ctx, void *in_buf, void *out_buf, uint32_t *out_size);
int32_t lisa_jpeg_encoder_stream_init(lisa_jpeg_encoder_t *ctx,
                                      const lisa_jpeg_encoder_cfg_t *cfg,
                                      uint16_t max_feed_rows);
int32_t lisa_jpeg_encoder_stream_begin(lisa_jpeg_encoder_t *ctx, void *out_buf, uint32_t out_capacity);
int32_t lisa_jpeg_encoder_stream_feed(lisa_jpeg_encoder_t *ctx,
                                      const void *slice_buf,
                                      uint16_t start_row,
                                      uint16_t rows);
int32_t lisa_jpeg_encoder_stream_end(lisa_jpeg_encoder_t *ctx, uint32_t *out_size);
void lisa_jpeg_encoder_stream_abort(lisa_jpeg_encoder_t *ctx);
void *lisa_jpeg_encoder_get_output_buffer(lisa_jpeg_encoder_t *ctx, uint32_t *capacity);
int32_t lisa_jpeg_encoder_deinit(lisa_jpeg_encoder_t *ctx);

/* 色彩转换钩子：返回 0 表示已接管本帧，非 0 则回退 SDK 内置的软件转换。
 * in 为硬件输出的 YUV（MCU 块布局），out 为线性 RGB565（行距 = width*2）。
 *
 * cache 契约（重要）：调用方进入钩子时，SDK **不会**对 in 做 invalidate ——
 * 该缓冲由 GPDMA 写入，SDK 自身不读它，且这块内存跨帧复用，本核 dcache 里
 * 可能残留上一帧的行。因此钩子实现必须自行保证一致性：
 *   - 在本核读 in：读之前自己调用 HAL_InvalidateDCache_by_Addr(in, in_size)；
 *   - 交给另一个核读：由该核在读前 invalidate 自己的 dcache。
 * 对 out 同理，写完后由钩子负责 flush（若后续由硬件或另一个核读取）。 */
typedef int (*lisa_jpeg_pixel_build_fn)(const uint8_t *in, uint32_t in_size,
                                        uint8_t *out,
                                        uint16_t width, uint16_t height,
                                        uint16_t width_align, uint16_t height_align,
                                        uint8_t sampling_h, uint8_t sampling_v);

/* 传 NULL 取消注册。未注册时行为与历史完全一致。 */
void lisa_jpeg_set_pixel_build_hook(lisa_jpeg_pixel_build_fn fn);

int32_t lisa_jpeg_decoder_init(lisa_jpeg_decoder_t *ctx, const lisa_jpeg_decode_cfg_t *cfg);
int32_t lisa_jpeg_decoder_reserve_input(lisa_jpeg_decoder_t *ctx, uint32_t max_jpeg_len);
int32_t lisa_jpeg_decode(lisa_jpeg_decoder_t *ctx,
                         const uint8_t *jpeg_data,
                         uint32_t jpeg_len,
                         uint8_t *out_buf,
                         uint32_t out_len,
                         uint16_t *out_width,
                         uint16_t *out_height);
void lisa_jpeg_decoder_deinit(lisa_jpeg_decoder_t *ctx);

#ifdef __cplusplus
}
#endif

#endif /* __LISA_JPEG_H__ */
