/* JPEG硬件编码实现
 * 参考ls_jpeg.c但直接调用Driver_JPEG.h和DMA2D原生函数
 * 避免每次编码都重复初始化硬件和DMA
 */

#include <stdlib.h>
#include "Driver_DMA2D.h"
#include "Driver_GPDMA.h"
#include "Driver_JPEG.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "lisa_jpeg_internal.h"
#include "arcs_ap.h"
#include "cache.h"
#include "lisa_log.h"
#include "log_print.h"
#include "sysheap.h"

#define CSK_JPEG_GPDMA_ADDR_ALIGNMENT    32
#define CSK_JPEG_BLOCK_ALIGN(a,b)        ((((a)+(b)-1)/(b))*(b))

/* 使用软件MCU格式转换或硬件DMA2D转换。*/
#ifdef CONFIG_LISA_JPEG_ENCODER_SOFTWARE_MCU_CONVERSION
#define USE_SOFTWARE_MCU_CONVERSION      1
#else
#define USE_SOFTWARE_MCU_CONVERSION      0
#endif

struct lisa_jpeg_encoder_tables {
    uint32_t qtable[LISA_JPEG_ENCODER_QTABLE_WORDS];
    uint8_t dqt_luma[LISA_JPEG_ENCODER_DQT_SIZE];
    uint8_t dqt_chroma[LISA_JPEG_ENCODER_DQT_SIZE];
};

/* JPEG编码哈夫曼表 */
static const uint32_t jpeg_enc_htable_golden[384] = {
    0x100, 0x101, 0x204, 0x30b, 0x41a, 0x678, 0x7f8, 0x9f6, 0xf82, 0xf83,
    0x30c, 0x41b, 0x679, 0x8f6, 0xaf6, 0xf84, 0xf85, 0xf86, 0xf87, 0xf88,
    0x41c, 0x7f9, 0x9f7, 0xbf4, 0xf89, 0xf8a, 0xf8b, 0xf8c, 0xf8d, 0xf8e,
    0x53a, 0x8f7, 0xbf5, 0xf8f, 0xf90, 0xf91, 0xf92, 0xf93, 0xf94, 0xf95,
    0x53b, 0x9f8, 0xf96, 0xf97, 0xf98, 0xf99, 0xf9a, 0xf9b, 0xf9c, 0xf9d,
    0x67a, 0xaf7, 0xf9e, 0xf9f, 0xfa0, 0xfa1, 0xfa2, 0xfa3, 0xfa4, 0xfa5,
    0x67b, 0xbf6, 0xfa6, 0xfa7, 0xfa8, 0xfa9, 0xfaa, 0xfab, 0xfac, 0xfad,
    0x7fa, 0xbf7, 0xfae, 0xfaf, 0xfb0, 0xfb1, 0xfb2, 0xfb3, 0xfb4, 0xfb5,
    0x8f8, 0xec0, 0xfb6, 0xfb7, 0xfb8, 0xfb9, 0xfba, 0xfbb, 0xfbc, 0xfbd,
    0x8f9, 0xfbe, 0xfbf, 0xfc0, 0xfc1, 0xfc2, 0xfc3, 0xfc4, 0xfc5, 0xfc6,
    0x8fa, 0xfc7, 0xfc8, 0xfc9, 0xfca, 0xfcb, 0xfcc, 0xfcd, 0xfce, 0xfcf,
    0x9f9, 0xfd0, 0xfd1, 0xfd2, 0xfd3, 0xfd4, 0xfd5, 0xfd6, 0xfd7, 0xfd8,
    0x9fa, 0xfd9, 0xfda, 0xfdb, 0xfdc, 0xfdd, 0xfde, 0xfdf, 0xfe0, 0xfe1,
    0xaf8, 0xfe2, 0xfe3, 0xfe4, 0xfe5, 0xfe6, 0xfe7, 0xfe8, 0xfe9, 0xfea,
    0xfeb, 0xfec, 0xfed, 0xfee, 0xfef, 0xff0, 0xff1, 0xff2, 0xff3, 0xff4,
    0xff5, 0xff6, 0xff7, 0xff8, 0xff9, 0xffa, 0xffb, 0xffc, 0xffd, 0xffe,
    0x30a, 0xaf9, 0xfff, 0xfff, 0xfff, 0xfff, 0xfff, 0xfff, 0xfd0, 0xfd1,
    0xfd2, 0xfd3, 0xfd4, 0xfd5, 0xfd6, 0xfd7, 0x101, 0x204, 0x30a, 0x418,
    0x419, 0x538, 0x678, 0x8f4, 0x9f6, 0xbf4, 0x30b, 0x539, 0x7f6, 0x8f5,
    0xaf6, 0xbf5, 0xf88, 0xf89, 0xf8a, 0xf8b, 0x41a, 0x7f7, 0x9f7, 0xbf6,
    0xec2, 0xf8c, 0xf8d, 0xf8e, 0xf8f, 0xf90, 0x41b, 0x7f8, 0x9f8, 0xbf7,
    0xf91, 0xf92, 0xf93, 0xf94, 0xf95, 0xf96, 0x53a, 0x8f6, 0xf97, 0xf98,
    0xf99, 0xf9a, 0xf9b, 0xf9c, 0xf9d, 0xf9e, 0x53b, 0x9f9, 0xf9f, 0xfa0,
    0xfa1, 0xfa2, 0xfa3, 0xfa4, 0xfa5, 0xfa6, 0x679, 0xaf7, 0xfa7, 0xfa8,
    0xfa9, 0xfaa, 0xfab, 0xfac, 0xfad, 0xfae, 0x67a, 0xaf8, 0xfaf, 0xfb0,
    0xfb1, 0xfb2, 0xfb3, 0xfb4, 0xfb5, 0xfb6, 0x7f9, 0xfb7, 0xfb8, 0xfb9,
    0xfba, 0xfbb, 0xfbc, 0xfbd, 0xfbe, 0xfbf, 0x8f7, 0xfc0, 0xfc1, 0xfc2,
    0xfc3, 0xfc4, 0xfc5, 0xfc6, 0xfc7, 0xfc8, 0x8f8, 0xfc9, 0xfca, 0xfcb,
    0xfcc, 0xfcd, 0xfce, 0xfcf, 0xfd0, 0xfd1, 0x8f9, 0xfd2, 0xfd3, 0xfd4,
    0xfd5, 0xfd6, 0xfd7, 0xfd8, 0xfd9, 0xfda, 0x8fa, 0xfdb, 0xfdc, 0xfdd,
    0xfde, 0xfdf, 0xfe0, 0xfe1, 0xfe2, 0xfe3, 0xaf9, 0xfe4, 0xfe5, 0xfe6,
    0xfe7, 0xfe8, 0xfe9, 0xfea, 0xfeb, 0xfec, 0xde0, 0xfed, 0xfee, 0xfef,
    0xff0, 0xff1, 0xff2, 0xff3, 0xff4, 0xff5, 0xec3, 0xff6, 0xff7, 0xff8,
    0xff9, 0xffa, 0xffb, 0xffc, 0xffd, 0xffe, 0x100, 0x9fa, 0xfff, 0xfff,
    0xfff, 0xfff, 0xfff, 0xfff, 0xfd0, 0xfd1, 0xfd2, 0xfd3, 0xfd4, 0xfd5,
    0xfd6, 0xfd7, 0x100, 0x202, 0x203, 0x204, 0x205, 0x206, 0x30e, 0x41e,
    0x53e, 0x67e, 0x7fe, 0x8fe, 0xfff, 0xfff, 0xfff, 0xfff, 0x100, 0x101,
    0x102, 0x206, 0x30e, 0x41e, 0x53e, 0x67e, 0x7fe, 0x8fe, 0x9fe, 0xafe,
    0xfff, 0xfff, 0xfff, 0xfff
};

/* JPEG编码量化表 */
static const uint32_t jpeg_enc_qtable_golden[128] = {
    0x0100, 0x0155, 0x0155, 0x0a49, 0x0155, 0x0b33, 0x0100, 0x0a49,
    0x0a49, 0x0a49, 0x09c7, 0x09c7, 0x0100, 0x00cd, 0x0955, 0x08cd,
    0x093b, 0x0955, 0x12e9, 0x12e9, 0x0955, 0x251f, 0x11c7, 0x11af,
    0x0911, 0x08cd, 0x1a35, 0x113b, 0x2421, 0x1111, 0x1a35, 0x113b,
    0x1a49, 0x1a49, 0x0880, 0x19c7, 0x10b2, 0x10d2, 0x0880, 0x10f1,
    0x10ba, 0x10ea, 0x1a49, 0x1a49, 0x10cd, 0x1095, 0x231f, 0x10ba,
    0x1955, 0x229d, 0x193b, 0x193b, 0x193b, 0x2421, 0x10d2, 0x223f,
    0x2219, 0x2249, 0x10a4, 0x1911, 0x10b2, 0x2d05, 0x193b, 0x10a4,
    0x09c7, 0x09c7, 0x09c7, 0x0955, 0x12e9, 0x0955, 0x1155, 0x093b,
    0x093b, 0x1155, 0x10a4, 0x23e1, 0x1a49, 0x23e1, 0x10a4, 0x10a4,
    0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4,
    0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4,
    0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4,
    0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4,
    0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4,
    0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4, 0x10a4
};

static const uint8_t jpeg_dqt_luma_q75[LISA_JPEG_ENCODER_DQT_SIZE] = {
    0xff, 0xdb, 0x00, 0x43, 0x00,
    0x08, 0x06, 0x06, 0x07, 0x06, 0x05, 0x08, 0x07,
    0x07, 0x07, 0x09, 0x09, 0x08, 0x0a, 0x0c, 0x14,
    0x0d, 0x0c, 0x0b, 0x0b, 0x0c, 0x19, 0x12, 0x13,
    0x0f, 0x14, 0x1d, 0x1a, 0x1f, 0x1e, 0x1d, 0x1a,
    0x1c, 0x1c, 0x20, 0x24, 0x2e, 0x27, 0x20, 0x22,
    0x2c, 0x23, 0x1c, 0x1c, 0x28, 0x37, 0x29, 0x2c,
    0x30, 0x31, 0x34, 0x34, 0x34, 0x1f, 0x27, 0x39,
    0x3d, 0x38, 0x32, 0x3c, 0x2e, 0x33, 0x34, 0x32,
};

static const uint8_t jpeg_dqt_chroma_q75[LISA_JPEG_ENCODER_DQT_SIZE] = {
    0xff, 0xdb, 0x00, 0x43, 0x01,
    0x09, 0x09, 0x09, 0x0c, 0x0b, 0x0c, 0x18, 0x0d,
    0x0d, 0x18, 0x32, 0x21, 0x1c, 0x21, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
    0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32, 0x32,
};

static const uint8_t jpeg_standard_qt_luma[64] = {
    16, 11, 10, 16, 24, 40, 51, 61,
    12, 12, 14, 19, 26, 58, 60, 55,
    14, 13, 16, 24, 40, 57, 69, 56,
    14, 17, 22, 29, 51, 87, 80, 62,
    18, 22, 37, 56, 68, 109, 103, 77,
    24, 35, 55, 64, 81, 104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103, 99,
};

static const uint8_t jpeg_standard_qt_chroma[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
};

static const uint8_t jpeg_zigzag_order[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

static const uint16_t jpeg_quant_hw_lookup[256] = {
    0x0000, 0x0001, 0x0400, 0x02ab, 0x0200, 0x0b33, 0x0155, 0x0a49,
    0x0100, 0x09c7, 0x00cd, 0x12e9, 0x0955, 0x093b, 0x1249, 0x0911,
    0x0080, 0x08f1, 0x11c7, 0x11af, 0x08cd, 0x08c3, 0x08ba, 0x08b2,
    0x1155, 0x251f, 0x113b, 0x1a5f, 0x1a49, 0x1a35, 0x1111, 0x2421,
    0x0880, 0x23e1, 0x10f1, 0x10ea, 0x19c7, 0x19bb, 0x19af, 0x10d2,
    0x10cd, 0x231f, 0x10c3, 0x197d, 0x10ba, 0x10b6, 0x10b2, 0x22b9,
    0x1955, 0x229d, 0x10a4, 0x2d05, 0x193b, 0x1935, 0x225f, 0x1095,
    0x2249, 0x223f, 0x2235, 0x2c57, 0x1911, 0x2219, 0x1084, 0x1082,
    0x1080, 0x18fc, 0x18f8, 0x21e9, 0x18f1, 0x21db, 0x18ea, 0x2b9b,
    0x21c7, 0x21c1, 0x21bb, 0x21b5, 0x21af, 0x2b53, 0x18d2, 0x367b,
    0x18cd, 0x2b29, 0x18c8, 0x218b, 0x18c3, 0x2b03, 0x217d, 0x2af1,
    0x18ba, 0x18b8, 0x18b6, 0x18b4, 0x18b2, 0x2ac1, 0x2ab9, 0x2159,
    0x2155, 0x3547, 0x2a9d, 0x214b, 0x18a4, 0x2a89, 0x2141, 0x189f,
    0x213b, 0x189c, 0x2135, 0x34c9, 0x2a5f, 0x2a59, 0x1895, 0x349d,
    0x2a49, 0x1891, 0x2a3f, 0x211d, 0x2a35, 0x188c, 0x2a2b, 0x344d,
    0x2111, 0x343b, 0x2a19, 0x2a15, 0x1884, 0x3419, 0x1882, 0x1881,
    0x1880, 0x20fe, 0x20fc, 0x33e9, 0x20f8, 0x3fb3, 0x29e9, 0x33cb,
    0x20f1, 0x33bd, 0x29db, 0x33af, 0x20ea, 0x29d1, 0x20e7, 0x3395,
    0x29c7, 0x20e2, 0x29c1, 0x20df, 0x29bb, 0x20dc, 0x29b5, 0x20d9,
    0x29af, 0x3359, 0x3353, 0x29a7, 0x20d2, 0x3343, 0x299f, 0x20ce,
    0x20cd, 0x2997, 0x3329, 0x20c9, 0x20c8, 0x298d, 0x298b, 0x3311,
    0x20c3, 0x3e0f, 0x3303, 0x3dfd, 0x297d, 0x297b, 0x2979, 0x32ed,
    0x20ba, 0x3dc9, 0x20b8, 0x20b7, 0x20b6, 0x20b5, 0x20b4, 0x20b3,
    0x20b2, 0x3d89, 0x20b0, 0x32bd, 0x295d, 0x3d6b, 0x2959, 0x2957,
    0x2955, 0x32a7, 0x20a9, 0x20a8, 0x20a7, 0x3299, 0x294b, 0x3293,
    0x20a4, 0x20a3, 0x3289, 0x2943, 0x2941, 0x3cff, 0x209f, 0x3279,
    0x293b, 0x3273, 0x209c, 0x326d, 0x2935, 0x3ccf, 0x2099, 0x3cc3,
    0x325f, 0x2097, 0x3259, 0x3cad, 0x2095, 0x3251, 0x2927, 0x2093,
    0x3249, 0x3c8d, 0x2091, 0x3c83, 0x323f, 0x3c79, 0x291d, 0x3c6f,
    0x3235, 0x3c65, 0x208c, 0x2917, 0x208b, 0x3229, 0x3227, 0x3c49,
    0x2911, 0x2088, 0x290f, 0x3c37, 0x3219, 0x3217, 0x3215, 0x3c25,
    0x2084, 0x3c1d, 0x2083, 0x2905, 0x2082, 0x2903, 0x2081, 0x2901,
};

/* 全局变量用于跟踪DMA完成状态 */
static SemaphoreHandle_t jpeg_dma_sem = NULL;
static SemaphoreHandle_t jpeg_transfer_sem = NULL;
static SemaphoreHandle_t jpeg_hw_mutex = NULL;
static volatile uint8_t jpeg_hw_dirty = 0U;

static int jpeg_dma2d_channel_is_valid(csk_dma2d_ch_t ch)
{
    return (ch >= dma_2d_ch6) && (ch <= dma_2d_ch9);
}

static int jpeg_encoder_dma2d_channels_valid(csk_dma2d_ch_t in_ch,
                                             csk_dma2d_ch_t transfer_ch,
                                             csk_dma2d_ch_t out_ch,
                                             uint8_t use_input_channel)
{
    if (!jpeg_dma2d_channel_is_valid(transfer_ch) ||
        !jpeg_dma2d_channel_is_valid(out_ch) || transfer_ch == out_ch) {
        return 0;
    }

    if (use_input_channel &&
        (!jpeg_dma2d_channel_is_valid(in_ch) || in_ch == transfer_ch || in_ch == out_ch)) {
        return 0;
    }

    return 1;
}

static void jpeg_dma2d_stop_if_valid(csk_dma2d_ch_t ch)
{
    if (jpeg_dma2d_channel_is_valid(ch)) {
        DMA2D_Stop(ch);
    }
}

/* DMA2D输出完成回调 */
static void jpeg_dma_output_callback(uint32_t event, void* workspace)
{
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;

    (void)event;
    (void)workspace;

    xSemaphoreGiveFromISR(jpeg_dma_sem, &xHigherPriorityTaskWoken);
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

/* DMA2D像素输入完成回调 */
static void jpeg_dma_transfer_callback(uint32_t event, void* workspace)
{
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;

    (void)event;
    (void)workspace;

    if (jpeg_transfer_sem != NULL) {
        xSemaphoreGiveFromISR(jpeg_transfer_sem, &xHigherPriorityTaskWoken);
        portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    }
}

int32_t lisa_jpeg_hw_lock(uint32_t timeout_ms)
{
    if (jpeg_hw_mutex == NULL) {
        jpeg_hw_mutex = xSemaphoreCreateMutex();
        if (jpeg_hw_mutex == NULL) {
            LOGE("[%s:%d] create jpeg hw mutex failed", __func__, __LINE__);
            return -1;
        }
    }

    if (xSemaphoreTake(jpeg_hw_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        LOGE("[%s:%d] take jpeg hw mutex timeout", __func__, __LINE__);
        return -1;
    }

    return 0;
}

void lisa_jpeg_hw_unlock(void)
{
    if (jpeg_hw_mutex != NULL) {
        xSemaphoreGive(jpeg_hw_mutex);
    }
}

void lisa_jpeg_encoder_hw_mark_dirty(void)
{
    jpeg_hw_dirty = 1U;
}

/* 发送Huffman表到JPEG硬件 */
static void lisa_jpeg_encoder_send_huffman_table(const uint32_t *htable, uint32_t size_word)
{
    const uint32_t *src = htable;
    uint32_t *dst = (uint32_t *)Jpeg0_EncodeHuffBuf();
    for (uint32_t i = 0; i < size_word; i++) {
        *dst++ = *src++;
    }
}

/* 发送量化表到JPEG硬件 */
static void lisa_jpeg_encoder_send_quantization_table(const uint32_t *qtable, uint32_t size_word)
{
    const uint32_t *src = qtable;
    uint32_t *dst = (uint32_t *)Jpeg0_EncodeQuanBuf();
    for (uint32_t i = 0; i < size_word; i++) {
        *dst++ = *src++;
    }
}

static uint8_t jpeg_encoder_normalize_quality(uint8_t quality)
{
    if (quality == 0U) {
        quality = LISA_JPEG_ENCODER_QUALITY_DEFAULT;
    }
    if (quality < 1U) {
        quality = 1U;
    }
    if (quality > 99U) {
        quality = 99U;
    }
    return quality;
}

static uint8_t jpeg_encoder_cfg_quality(const lisa_jpeg_encoder_cfg_t *cfg)
{
    if (cfg == NULL) {
        return LISA_JPEG_ENCODER_QUALITY_DEFAULT;
    }

    return (cfg->quality != 0U) ? cfg->quality : LISA_JPEG_ENCODER_QUALITY_DEFAULT;
}

static uint8_t jpeg_encoder_scale_quant_value(uint8_t value, uint16_t scaler)
{
    uint32_t scaled = ((uint32_t)value * scaler + 50U) / 100U;

    if (scaled < 1U) {
        scaled = 1U;
    } else if (scaled > 255U) {
        scaled = 255U;
    }

    return (uint8_t)scaled;
}

static int32_t jpeg_encoder_alloc_tables(lisa_jpeg_encoder_t *ctx)
{
    if (ctx == NULL) {
        return -1;
    }

    ctx->tables = (lisa_jpeg_encoder_tables_t *)psram_malloc(sizeof(*ctx->tables));
    if (ctx->tables == NULL) {
        LOGE("[%s:%d] alloc encoder tables in PSRAM failed: size=%u",
             __func__, __LINE__, (unsigned int)sizeof(*ctx->tables));
        return -1;
    }

    return 0;
}

static void jpeg_encoder_free_tables(lisa_jpeg_encoder_t *ctx)
{
    if (ctx != NULL && ctx->tables != NULL) {
        psram_free(ctx->tables);
        ctx->tables = NULL;
    }
}

static void jpeg_encoder_prepare_quant_tables(lisa_jpeg_encoder_t *ctx, uint8_t quality)
{
    uint16_t scaler;
    uint32_t qtable_index = 0;

    if (ctx == NULL || ctx->tables == NULL) {
        return;
    }

    ctx->quality = jpeg_encoder_normalize_quality(quality);
    memcpy(ctx->tables->dqt_luma, jpeg_dqt_luma_q75, sizeof(ctx->tables->dqt_luma));
    memcpy(ctx->tables->dqt_chroma, jpeg_dqt_chroma_q75, sizeof(ctx->tables->dqt_chroma));

    if (ctx->quality == LISA_JPEG_ENCODER_QUALITY_DEFAULT) {
        memcpy(ctx->tables->qtable, jpeg_enc_qtable_golden, sizeof(ctx->tables->qtable));
        return;
    }

    if (ctx->quality < 50U) {
        scaler = (uint16_t)(5000U / ctx->quality);
    } else {
        scaler = (uint16_t)(200U - 2U * ctx->quality);
    }

    for (uint32_t i = 0; i < 64U; i++) {
        uint8_t value = jpeg_encoder_scale_quant_value(
            jpeg_standard_qt_luma[jpeg_zigzag_order[i]], scaler);
        ctx->tables->dqt_luma[5U + i] = value;
        ctx->tables->qtable[qtable_index++] = jpeg_quant_hw_lookup[value];
    }

    for (uint32_t i = 0; i < 64U; i++) {
        uint8_t value = jpeg_encoder_scale_quant_value(
            jpeg_standard_qt_chroma[jpeg_zigzag_order[i]], scaler);
        ctx->tables->dqt_chroma[5U + i] = value;
        ctx->tables->qtable[qtable_index++] = jpeg_quant_hw_lookup[value];
    }
}

static void jpeg_encoder_clear_hw_status(void)
{
    IP_JPEG->REG_INT_ST_CLR.all = (1U << 3) | (1U << 2) | (1U << 0);
}

static int32_t jpeg_encoder_config_hw(lisa_jpeg_encoder_t *ctx)
{
    int32_t ret;

    if (ctx == NULL || ctx->tables == NULL) {
        return -1;
    }

    ctx->hw_configured = 0U;
    ret = Jpeg_Initialize(Jpeg0(), NULL, &ctx->jpeg_cfg);
    if (ret != 0) {
        LOGE("[%s:%d] Jpeg_Initialize failed: %d", __func__, __LINE__, ret);
        return ret;
    }

    lisa_jpeg_encoder_send_huffman_table(jpeg_enc_htable_golden, sizeof(jpeg_enc_htable_golden) / sizeof(uint32_t));
    lisa_jpeg_encoder_send_quantization_table(ctx->tables->qtable,
                                              sizeof(ctx->tables->qtable) / sizeof(ctx->tables->qtable[0]));
    ctx->hw_configured = 1U;
    jpeg_hw_dirty = 0U;

    return 0;
}

/* 计算图像大小 */
static uint32_t jpeg_image_size(uint16_t width, uint16_t height, Jpeg_emFormatIn format)
{
    uint32_t size;
    switch(format) {
        case JPEG_DECODE_IN_FORMAT_YUV444:
            size = width * height * 3;
            break;
        case JPEG_DECODE_IN_FORMAT_YUV422:
            size = width * height * 2;
            break;
        case JPEG_DECODE_IN_FORMAT_YUV420:
        case JPEG_DECODE_IN_FORMAT_YUV411:
            size = width * height * 3 / 2;
            break;
        case JPEG_DECODE_IN_FORMAT_GRAY:
            size = width * height;
            break;
        default:
            size = width * height * 3 / 2;
            break;
    }
    return size;
}

static uint32_t jpeg_encoder_get_ecs_buffer_size(const Jpeg_InitTypeDef *jpeg_cfg)
{
    uint32_t raw_frame_size;

    if (jpeg_cfg == NULL) {
        return LISA_JPEG_ENCODER_ECS_OUTPUT_BUFFER_SIZE;
    }

    raw_frame_size = jpeg_cfg->pixel_size;
    if (raw_frame_size < LISA_JPEG_ENCODER_ECS_OUTPUT_BUFFER_SIZE) {
        return raw_frame_size;
    }

    return LISA_JPEG_ENCODER_ECS_OUTPUT_BUFFER_SIZE;
}

static uint8_t jpeg_clip_u8(int32_t value)
{
    if (value < 0) {
        return 0U;
    }
    if (value > 255) {
        return 255U;
    }
    return (uint8_t)value;
}

static uint16_t jpeg_read_rgb565(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}

static void jpeg_rgb565_to_yuv(uint16_t rgb565, uint8_t *y, uint8_t *u, uint8_t *v)
{
    int32_t r = (int32_t)((rgb565 >> 11) & 0x1FU);
    int32_t g = (int32_t)((rgb565 >> 5) & 0x3FU);
    int32_t b = (int32_t)(rgb565 & 0x1FU);

    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);

    *y = jpeg_clip_u8((77 * r + 150 * g + 29 * b) / 256);
    *u = jpeg_clip_u8(((-43 * r - 85 * g + 128 * b) / 256) + 128);
    *v = jpeg_clip_u8(((128 * r - 107 * g - 21 * b) / 256) + 128);
}

/* 图像格式转换辅助函数 */
static void jpeg_img_format_switch(csk_dma_2d_image_cfg_t *img_cfg, uint8_t input_format)
{
    switch (input_format) {
        case LISA_JPEG_PIXEL_FORMAT_YUV422:
            img_cfg->img_input_format = csk_image_format_yuv422;
            img_cfg->img_yuv422_format = csk_image_yuv422_format_y0cby1cr;
            break;
        case LISA_JPEG_PIXEL_FORMAT_YUV420:
        case LISA_JPEG_PIXEL_FORMAT_YUV411:
            img_cfg->img_input_format = csk_image_format_yuv420;
            img_cfg->img_yuv420_format = csk_image_yuv420_format_y0cby1;
            break;
        case LISA_JPEG_PIXEL_FORMAT_YUV444:
            img_cfg->img_input_format = csk_image_format_yuv444;
            break;
        case LISA_JPEG_PIXEL_FORMAT_RGB888:
            img_cfg->img_input_format = csk_image_format_xrgb;
            img_cfg->img_rgb888_format = csk_image_rgb888_format;
            break;
        case LISA_JPEG_PIXEL_FORMAT_RGB565:
            break;
        default:
            LOGW("[%s:%d] unsupport pixel format=%d", __func__, __LINE__, input_format);
            break;
    }
}

#if USE_SOFTWARE_MCU_CONVERSION
/**
 * @brief 将 packed YUV422 格式转换为 JPEG MCU 块格式（优化版，无中间缓冲区）
 *
 * MCU 输出布局 (YUV422, sampling 16x8):
 *   Y0[64] | Y1[64] | Cb[64] | Cr[64] = 256 bytes per MCU
 *   Y0 = 左半 8x8, Y1 = 右半 8x8
 *   Cb/Cr = 水平 2:1 下采样后的 8x8
 *
 * 直接从 packed YUV422 源数据计算目标偏移写入 mcu_data，省去中间数组。
 */
static void yuyv_to_jpeg_mcu(const uint8_t *yuv422_data, int width, int height,
                             int width_align, int height_align,
                             int sampling_h, int sampling_v,
                             uint8_t *mcu_data)
{
    int w, h, row;
    uint32_t mcu_base = 0;
    /* MCU 内各分量的字节偏移 */
    const uint32_t off_y0 = 0;
    const uint32_t off_y1 = 64;
    const uint32_t off_cb = 128;
    const uint32_t off_cr = 192;
    const uint32_t mcu_bytes = 256; /* 每个 MCU 总字节数 */
    const int src_stride = width * 2; /* packed YUV422 每行字节数 */

    for (h = 0; h < height_align; h += sampling_v) {
        for (w = 0; w < width_align; w += sampling_h) {
            uint8_t *mcu = mcu_data + mcu_base;
            int last_valid_row = -1;

            for (row = 0; row < sampling_v; row++) {
                int src_row = h + row;
                int col;
                const uint8_t *src_line;
                /* MCU 行内偏移：row * 8 (每行 8 个 Y/Cb/Cr 样本) */
                uint32_t row_off = (uint32_t)row * 8;

                if (src_row >= height) {
                    /* 垂直 padding：复制上一有效行 */
                    if (last_valid_row >= 0) {
                        uint32_t prev_off = (uint32_t)last_valid_row * 8;
                        memcpy(mcu + off_y0 + row_off, mcu + off_y0 + prev_off, 8);
                        memcpy(mcu + off_y1 + row_off, mcu + off_y1 + prev_off, 8);
                        memcpy(mcu + off_cb + row_off, mcu + off_cb + prev_off, 8);
                        memcpy(mcu + off_cr + row_off, mcu + off_cr + prev_off, 8);
                    }
                    continue;
                }

                last_valid_row = row;
                src_line = yuv422_data + src_row * src_stride + w * 2;

                /* 按 packed YUV422 对处理：每对 4 字节 = 2 像素 */
                for (col = 0; col < sampling_h; col += 2) {
                    uint8_t y0_val, y1_val, u_val, v_val;
                    int src_col = w + col;

                    if (src_col < width) {
                        const uint8_t *p = src_line + col * 2;
                        y0_val = p[0];
                        u_val  = p[1];
                        y1_val = p[2];
                        v_val  = p[3];
                    } else {
                        /* 水平 padding：重复最后有效像素 */
                        y0_val = mcu[off_y0 + row_off + (col > 0 ? col - 1 : 0)];
                        y1_val = y0_val;
                        u_val  = 128;
                        v_val  = 128;
                    }

                    if (col < 8) {
                        /* 左半 Y0 块 */
                        mcu[off_y0 + row_off + col]     = y0_val;
                        mcu[off_y0 + row_off + col + 1] = y1_val;
                    } else {
                        /* 右半 Y1 块 */
                        mcu[off_y1 + row_off + (col - 8)]     = y0_val;
                        mcu[off_y1 + row_off + (col - 8) + 1] = y1_val;
                    }

                    /* Cb/Cr: 每 2 像素一个样本 */
                    mcu[off_cb + row_off + col / 2] = u_val;
                    mcu[off_cr + row_off + col / 2] = v_val;
                }
            }

            mcu_base += mcu_bytes;
        }
    }
}
#endif

static uint32_t yuyv_slice_to_jpeg_mcu(const uint8_t *slice_data, int width, int height,
                                       int start_row, int valid_rows,
                                       int width_align, int height_align,
                                       int sampling_h, int sampling_v,
                                       uint8_t *mcu_data, uint32_t mcu_capacity)
{
    int h;
    int w;
    uint32_t mcu_base = 0;
    const uint32_t off_y0 = 0;
    const uint32_t off_y1 = 64;
    const uint32_t off_cb = 128;
    const uint32_t off_cr = 192;
    const uint32_t mcu_bytes = 256;
    const int src_stride = width * 2;
    int end_row = start_row + valid_rows;
    int feed_end;

    if (slice_data == NULL || mcu_data == NULL || width <= 0 || height <= 0 ||
        valid_rows <= 0 || sampling_h <= 0 || sampling_v <= 0 ||
        start_row < 0 || start_row >= height || end_row > height ||
        (start_row % sampling_v) != 0) {
        return 0;
    }

    if (end_row < height) {
        if ((end_row % sampling_v) != 0) {
            return 0;
        }
        feed_end = end_row;
    } else {
        feed_end = height_align;
    }

    if (feed_end <= start_row || ((feed_end - start_row) % sampling_v) != 0) {
        return 0;
    }

    for (h = start_row; h < feed_end; h += sampling_v) {
        for (w = 0; w < width_align; w += sampling_h) {
            uint8_t *mcu;
            int row;
            int last_valid_row = -1;

            if ((mcu_base + mcu_bytes) > mcu_capacity) {
                return 0;
            }

            mcu = mcu_data + mcu_base;

            for (row = 0; row < sampling_v; row++) {
                int src_row = h + row;
                int col;
                uint32_t row_off = (uint32_t)row * 8;
                const uint8_t *src_line;

                if (src_row >= height) {
                    if (last_valid_row >= 0) {
                        uint32_t prev_off = (uint32_t)last_valid_row * 8;
                        memcpy(mcu + off_y0 + row_off, mcu + off_y0 + prev_off, 8);
                        memcpy(mcu + off_y1 + row_off, mcu + off_y1 + prev_off, 8);
                        memcpy(mcu + off_cb + row_off, mcu + off_cb + prev_off, 8);
                        memcpy(mcu + off_cr + row_off, mcu + off_cr + prev_off, 8);
                    }
                    continue;
                }

                if (src_row < start_row || src_row >= end_row) {
                    return 0;
                }

                last_valid_row = row;
                src_line = slice_data + (src_row - start_row) * src_stride + w * 2;

                for (col = 0; col < sampling_h; col += 2) {
                    uint8_t y0_val;
                    uint8_t y1_val;
                    uint8_t u_val;
                    uint8_t v_val;
                    int src_col = w + col;

                    if (src_col < width) {
                        const uint8_t *p = src_line + col * 2;
                        y0_val = p[0];
                        u_val = p[1];
                        y1_val = p[2];
                        v_val = p[3];
                    } else {
                        y0_val = mcu[off_y0 + row_off + (col > 0 ? col - 1 : 0)];
                        y1_val = y0_val;
                        u_val = 128;
                        v_val = 128;
                    }

                    if (col < 8) {
                        mcu[off_y0 + row_off + col] = y0_val;
                        mcu[off_y0 + row_off + col + 1] = y1_val;
                    } else {
                        mcu[off_y1 + row_off + (col - 8)] = y0_val;
                        mcu[off_y1 + row_off + (col - 8) + 1] = y1_val;
                    }

                    mcu[off_cb + row_off + col / 2] = u_val;
                    mcu[off_cr + row_off + col / 2] = v_val;
                }
            }

            mcu_base += mcu_bytes;
        }
    }

    return mcu_base;
}

static uint32_t rgb565_slice_to_jpeg_mcu(const uint8_t *slice_data, int width, int height,
                                         int start_row, int valid_rows,
                                         int width_align, int height_align,
                                         int sampling_h, int sampling_v,
                                         uint8_t *mcu_data, uint32_t mcu_capacity)
{
    int h;
    int w;
    uint32_t mcu_base = 0;
    const uint32_t off_y0 = 0;
    const uint32_t off_y1 = 64;
    const uint32_t off_cb = 128;
    const uint32_t off_cr = 192;
    const uint32_t mcu_bytes = 256;
    const int src_stride = width * 2;
    int end_row = start_row + valid_rows;
    int feed_end;

    if (slice_data == NULL || mcu_data == NULL || width <= 0 || height <= 0 ||
        valid_rows <= 0 || sampling_h <= 0 || sampling_v <= 0 ||
        start_row < 0 || start_row >= height || end_row > height ||
        (start_row % sampling_v) != 0) {
        return 0;
    }

    if (end_row < height) {
        if ((end_row % sampling_v) != 0) {
            return 0;
        }
        feed_end = end_row;
    } else {
        feed_end = height_align;
    }

    if (feed_end <= start_row || ((feed_end - start_row) % sampling_v) != 0) {
        return 0;
    }

    for (h = start_row; h < feed_end; h += sampling_v) {
        for (w = 0; w < width_align; w += sampling_h) {
            uint8_t *mcu;
            int row;
            int last_valid_row = -1;

            if ((mcu_base + mcu_bytes) > mcu_capacity) {
                return 0;
            }

            mcu = mcu_data + mcu_base;

            for (row = 0; row < sampling_v; row++) {
                int src_row = h + row;
                int col;
                uint32_t row_off = (uint32_t)row * 8;
                const uint8_t *src_line;

                if (src_row >= height) {
                    if (last_valid_row >= 0) {
                        uint32_t prev_off = (uint32_t)last_valid_row * 8;
                        memcpy(mcu + off_y0 + row_off, mcu + off_y0 + prev_off, 8);
                        memcpy(mcu + off_y1 + row_off, mcu + off_y1 + prev_off, 8);
                        memcpy(mcu + off_cb + row_off, mcu + off_cb + prev_off, 8);
                        memcpy(mcu + off_cr + row_off, mcu + off_cr + prev_off, 8);
                    }
                    continue;
                }

                if (src_row < start_row || src_row >= end_row) {
                    return 0;
                }

                last_valid_row = row;
                src_line = slice_data + (src_row - start_row) * src_stride + w * 2;

                for (col = 0; col < sampling_h; col += 2) {
                    uint8_t y0_val;
                    uint8_t y1_val;
                    uint8_t u0_val;
                    uint8_t u1_val;
                    uint8_t v0_val;
                    uint8_t v1_val;
                    int src_col = w + col;

                    if (src_col < width) {
                        const uint8_t *p0 = src_line + col * 2;
                        uint16_t rgb0 = jpeg_read_rgb565(p0);
                        uint16_t rgb1 = rgb0;

                        if ((src_col + 1) < width) {
                            rgb1 = jpeg_read_rgb565(p0 + 2);
                        }

                        jpeg_rgb565_to_yuv(rgb0, &y0_val, &u0_val, &v0_val);
                        jpeg_rgb565_to_yuv(rgb1, &y1_val, &u1_val, &v1_val);
                    } else {
                        y0_val = mcu[off_y0 + row_off + (col > 0 ? col - 1 : 0)];
                        y1_val = y0_val;
                        u0_val = 128;
                        u1_val = 128;
                        v0_val = 128;
                        v1_val = 128;
                    }

                    if (col < 8) {
                        mcu[off_y0 + row_off + col] = y0_val;
                        mcu[off_y0 + row_off + col + 1] = y1_val;
                    } else {
                        mcu[off_y1 + row_off + (col - 8)] = y0_val;
                        mcu[off_y1 + row_off + (col - 8) + 1] = y1_val;
                    }

                    mcu[off_cb + row_off + col / 2] = (uint8_t)(((uint16_t)u0_val + u1_val + 1U) / 2U);
                    mcu[off_cr + row_off + col / 2] = (uint8_t)(((uint16_t)v0_val + v1_val + 1U) / 2U);
                }
            }

            mcu_base += mcu_bytes;
        }
    }

    return mcu_base;
}

/**
 * @brief 初始化JPEG编码器
 */
int32_t lisa_jpeg_encoder_init(lisa_jpeg_encoder_t *ctx, const lisa_jpeg_encoder_cfg_t *cfg)
{
    int32_t ret = 0;
#if !USE_SOFTWARE_MCU_CONVERSION
    uint8_t pixel_bw = 3;
#endif

    if (!ctx || !cfg) {
        LOGE("[%s:%d] Invalid parameters", __func__, __LINE__);
        return -1;
    }

    memset(ctx, 0, sizeof(lisa_jpeg_encoder_t));
    if (jpeg_encoder_alloc_tables(ctx) != 0) {
        return -1;
    }
    ctx->input_format = cfg->input_format;
    ctx->timeout_ms = cfg->timeout_ms != 0U
                          ? cfg->timeout_ms
                          : LISA_JPEG_ENCODER_TIMEOUT_DEFAULT_MS;
    jpeg_encoder_prepare_quant_tables(ctx, jpeg_encoder_cfg_quality(cfg));

    if (jpeg_dma_sem == NULL) {
        jpeg_dma_sem = xSemaphoreCreateBinary();
        if (jpeg_dma_sem == NULL) {
            LOGE("[%s:%d] Failed to create semaphore", __func__, __LINE__);
            goto error_cleanup;
        }
    }

    /* 配置JPEG参数 */
    ctx->jpeg_cfg.mode = JPEG_MODE_ENCODE;
    ctx->jpeg_cfg.format_in = JPEG_DECODE_IN_FORMAT_YUV420;
    ctx->jpeg_cfg.rst_enable = 0;
    ctx->jpeg_cfg.rst_num = 0;
    ctx->jpeg_cfg.sampling_h = 2 * CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
    ctx->jpeg_cfg.sampling_v = 2 * CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
    ctx->jpeg_cfg.qt_index[0] = 0x00;
    ctx->jpeg_cfg.qt_index[1] = 0x01;
    ctx->jpeg_cfg.qt_index[2] = 0x01;
    ctx->jpeg_cfg.qt_index[3] = 0x00;
    ctx->jpeg_cfg.ht_index[0] = 0x00;
    ctx->jpeg_cfg.ht_index[1] = 0x11;
    ctx->jpeg_cfg.ht_index[2] = 0x11;
    ctx->jpeg_cfg.ht_index[3] = 0x00;

    /* 根据输入格式调整参数 */
    if (cfg->input_format == LISA_JPEG_PIXEL_FORMAT_GRAY) {
        ctx->jpeg_cfg.format_in = JPEG_DECODE_IN_FORMAT_GRAY;
        ctx->jpeg_cfg.sampling_h = CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
        ctx->jpeg_cfg.sampling_v = CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
#if !USE_SOFTWARE_MCU_CONVERSION
        pixel_bw = 1;
#endif
    } else if (cfg->input_format == LISA_JPEG_PIXEL_FORMAT_YUV422 ||
               cfg->input_format == LISA_JPEG_PIXEL_FORMAT_RGB565) {
        ctx->jpeg_cfg.format_in = JPEG_DECODE_IN_FORMAT_YUV422;
        ctx->jpeg_cfg.sampling_h = 2 * CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
        ctx->jpeg_cfg.sampling_v = CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
#if !USE_SOFTWARE_MCU_CONVERSION
        pixel_bw = 2;
#endif
    } else if (cfg->input_format == LISA_JPEG_PIXEL_FORMAT_YUV444) {
        ctx->jpeg_cfg.format_in = JPEG_DECODE_IN_FORMAT_YUV444;
        ctx->jpeg_cfg.sampling_h = CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
        ctx->jpeg_cfg.sampling_v = CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
#if !USE_SOFTWARE_MCU_CONVERSION
        pixel_bw = 3;
#endif
    }

    ctx->jpeg_cfg.img_width = cfg->width;
    ctx->jpeg_cfg.img_height = cfg->height;
    ctx->jpeg_cfg.img_width_align = CSK_JPEG_BLOCK_ALIGN(ctx->jpeg_cfg.img_width, ctx->jpeg_cfg.sampling_h);
    ctx->jpeg_cfg.img_height_align = CSK_JPEG_BLOCK_ALIGN(ctx->jpeg_cfg.img_height, ctx->jpeg_cfg.sampling_v);
    ctx->jpeg_cfg.pixel_size = jpeg_image_size(ctx->jpeg_cfg.img_width_align,
                                                     ctx->jpeg_cfg.img_height_align,
                                                     ctx->jpeg_cfg.format_in);
    ctx->jpeg_cfg.src_size = ctx->jpeg_cfg.pixel_size;
    /* Keep the first ECS cap software-side only; do not tighten hardware config. */
    ctx->ecs_len = jpeg_encoder_get_ecs_buffer_size(&ctx->jpeg_cfg);

    LOGI("[%s:%d] JPEG config: %dx%d, align=%dx%d, format=%d, quality=%u, pixel_size=%u",
          __func__, __LINE__, cfg->width, cfg->height,
          ctx->jpeg_cfg.img_width_align, ctx->jpeg_cfg.img_height_align,
          ctx->jpeg_cfg.format_in, ctx->quality, ctx->jpeg_cfg.pixel_size);
    LOGI("[%s:%d] ECS output is compressed data; software cap only: raw_upper_bound=%u cap=%u",
          __func__, __LINE__, ctx->jpeg_cfg.pixel_size, ctx->ecs_len);

#if !USE_SOFTWARE_MCU_CONVERSION
    /* 硬件模式：分配PIPO缓冲区 */
    ctx->pipo_buf_len = ctx->jpeg_cfg.img_width_align * pixel_bw * ctx->jpeg_cfg.sampling_v;
    for (uint8_t i = 0; i < 2; i++) {
        ctx->pipo_buf_ori[i] = (uint8_t*)malloc(ctx->pipo_buf_len + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1);
        if (!ctx->pipo_buf_ori[i]) {
            LOGE("[%s:%d] malloc pipo_buf[%d] failed: size=%u", __func__, __LINE__, i, ctx->pipo_buf_len);
            goto error_cleanup;
        }
        ctx->pipo_buf[i] = (uint8_t*)(((size_t)ctx->pipo_buf_ori[i] + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1) &
                                       ~(CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1));
        memset(ctx->pipo_buf[i], 0, ctx->pipo_buf_len);
    }
#endif

    /* 分配ECS输出缓冲区。原始帧大小是安全上界，这里先保守压到固定 cap。 */
    ctx->ecs_output_buffer_ori = (uint8_t*)malloc(ctx->ecs_len + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1);
    if (!ctx->ecs_output_buffer_ori) {
        LOGE("[%s:%d] malloc ecs_output_buffer failed: size=%u", __func__, __LINE__, ctx->ecs_len);
        goto error_cleanup;
    }
    ctx->ecs_output_buffer = (uint8_t*)(((size_t)ctx->ecs_output_buffer_ori + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1) &
                                         ~(CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1));
    memset(ctx->ecs_output_buffer, 0, ctx->ecs_len);

#if USE_SOFTWARE_MCU_CONVERSION
    /* 软件模式：分配MCU块转换缓冲区 */
    ctx->mcu_buffer_ori = (uint8_t*)malloc(ctx->jpeg_cfg.pixel_size + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1);
    if (!ctx->mcu_buffer_ori) {
        LOGE("[%s:%d] malloc mcu_buffer failed: size=%u", __func__, __LINE__, ctx->jpeg_cfg.pixel_size);
        goto error_cleanup;
    }
    ctx->mcu_buffer = (uint8_t*)(((size_t)ctx->mcu_buffer_ori + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1) &
                                  ~(CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1));
    memset(ctx->mcu_buffer, 0, ctx->jpeg_cfg.pixel_size);
    LOGI("[%s:%d] 软件模式：已分配MCU转换缓冲区: %u bytes", __func__, __LINE__, ctx->jpeg_cfg.pixel_size);
#else
    /* 硬件模式：分配YUV平面格式缓冲区 */
    ctx->planar_buffer_ori = (uint8_t*)malloc(ctx->jpeg_cfg.pixel_size + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1);
    if (!ctx->planar_buffer_ori) {
        LOGE("[%s:%d] malloc planar_buffer failed: size=%u", __func__, __LINE__, ctx->jpeg_cfg.pixel_size);
        goto error_cleanup;
    }
    ctx->planar_buffer = (uint8_t*)(((size_t)ctx->planar_buffer_ori + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1) &
                                     ~(CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1));
    memset(ctx->planar_buffer, 0, ctx->jpeg_cfg.pixel_size);
    LOGI("[%s:%d] 硬件模式：已分配YUV平面转换缓冲区: %u bytes", __func__, __LINE__, ctx->jpeg_cfg.pixel_size);
#endif

    ctx->transfer_ch = LISA_JPEG_ENCODE_EXT_DMA2D_TRANSFER_CH;
    ctx->out_ch = LISA_JPEG_ENCODE_EXT_DMA2D_OUT_CH;

#if !USE_SOFTWARE_MCU_CONVERSION
    /* 配置DMA2D通道 */
    ctx->in_ch = LISA_JPEG_ENCODE_EXT_DMA2D_IN_CH;
#endif

    if (!jpeg_encoder_dma2d_channels_valid(ctx->in_ch, ctx->transfer_ch, ctx->out_ch,
                                           !USE_SOFTWARE_MCU_CONVERSION)) {
        LOGE("[%s:%d] invalid encoder DMA2D channels: input=%u transfer=%u output=%u hardware_mcu=%u",
             __func__, __LINE__, (unsigned int)ctx->in_ch, (unsigned int)ctx->transfer_ch,
             (unsigned int)ctx->out_ch, (unsigned int)!USE_SOFTWARE_MCU_CONVERSION);
        goto error_cleanup;
    }

    /* 初始化DMA2D */
    ret = DMA2D_Initialize();
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Initialize failed: %d", __func__, __LINE__, ret);
        goto error_cleanup;
    }

#if !USE_SOFTWARE_MCU_CONVERSION
    /* 配置DMA2D输入通道 */
    csk_dma2d_init_t jpeg_enc_input = {
        .dma_ch = ctx->in_ch,
        .burst_len = dma2d_burst_len_2spl,
        .src_mode = address_mode_normal,
        .dst_mode = address_mode_pipo,
        .tfr_mode = tfr_mode_m2m,
        .src_inc_mode = inc_mode_increase,
        .dst_inc_mode = inc_mode_increase,
        .prio_lvl = prio_mode_vhigh,
        .sample_unit = dma2d_sample_unit_word,
        .handshake = qspi_hs_num0,
        .rd_done_ack = read_done_ack_enable,
    };

    csk_dma_2d_image_cfg_t jpeg_enc_input_img = {
        .img_output_fromat_transfer = csk_image_format_transfer_bypass,
        .image_yuv422_rotate_mode = csk_image_yuv422_no_rotate,
        .img_zoom_scale = csk_image_zoom_scale_1_to_1,
        .img_jpeg_2d_type = csk_jpeg_enc_unpack,
        .img_width = ctx->jpeg_cfg.img_width,
        .img_height = ctx->jpeg_cfg.img_height,
    };
    jpeg_img_format_switch(&jpeg_enc_input_img, cfg->input_format);

    /* 硬件模式：配置DMA2D输入通道用于格式转换 */
    ret = DMA2D_Config(&jpeg_enc_input, NULL, NULL);
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Config input failed: %d", __func__, __LINE__, ret);
        goto error_cleanup;
    }

    ret = DMA2D_Image_Config_Extend(ctx->in_ch, &jpeg_enc_input_img);
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Image_Config_Extend input failed: %d", __func__, __LINE__, ret);
        goto error_cleanup;
    }
#endif

    /* 配置DMA2D传输通道 */
    csk_dma2d_init_t jpeg_enc_transfer = {
        .dma_ch = ctx->transfer_ch,
        .burst_len = dma2d_burst_len_8spl,
        .src_mode = address_mode_normal,
        .dst_mode = address_mode_normal,
        .tfr_mode = tfr_mode_m2p,
        .src_inc_mode = inc_mode_increase,
        .dst_inc_mode = inc_mode_fix,
        .prio_lvl = prio_mode_vhigh,
        .sample_unit = dma2d_sample_unit_word,
        .handshake = jpg_p_hs_num7,
#if !USE_SOFTWARE_MCU_CONVERSION
        .flow_ctrl = dma2d_flow_ctrl_peripheral,
        .rd_done_ack = read_done_ack_enable,
        .trigger_ch = ctx->in_ch,
#endif
    };

    csk_dma_2d_image_cfg_t jpeg_enc_transfer_img = {
        .img_output_fromat_transfer = csk_image_format_transfer_bypass,
        .image_yuv422_rotate_mode = csk_image_yuv422_no_rotate,
        .img_zoom_scale = csk_image_zoom_scale_1_to_1,
        .img_jpeg_2d_type = csk_jpeg_enc_2d_transfer,
        .img_width = ctx->jpeg_cfg.img_width,
        .img_height = ctx->jpeg_cfg.img_height,
    };
    jpeg_img_format_switch(&jpeg_enc_transfer_img, cfg->input_format);

    ret = DMA2D_Config(&jpeg_enc_transfer, NULL, NULL);
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Config transfer failed: %d", __func__, __LINE__, ret);
        goto error_cleanup;
    }

#if !USE_SOFTWARE_MCU_CONVERSION
    /* 硬件模式：配置DMA2D传输通道的图像处理 */
    ret = DMA2D_Image_Config_Extend(ctx->transfer_ch, &jpeg_enc_transfer_img);
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Image_Config_Extend transfer failed: %d", __func__, __LINE__, ret);
        goto error_cleanup;
    }
#endif

    /* 配置DMA2D输出通道 */
    csk_dma2d_init_t jpeg_enc_output = {
        .dma_ch = ctx->out_ch,
        .burst_len = dma2d_burst_len_8spl,
        .src_mode = address_mode_normal,
        .dst_mode = address_mode_normal,
        .tfr_mode = tfr_mode_p2m,
        .src_inc_mode = inc_mode_fix,
        .dst_inc_mode = inc_mode_increase,
        .prio_lvl = prio_mode_vhigh,
        .sample_unit = dma2d_sample_unit_word,
        .handshake = jpg_e_hs_num6,
        .flow_ctrl = dma2d_flow_ctrl_peripheral,
    };

    ret = DMA2D_Config(&jpeg_enc_output, jpeg_dma_output_callback, NULL);
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Config output failed: %d", __func__, __LINE__, ret);
        goto error_cleanup;
    }

    ctx->initialized = 1;
    LOGI("[%s:%d] JPEG encoder initialized successfully", __func__, __LINE__);
    return 0;

error_cleanup:
    /* 清理已分配的资源 */
    for (uint8_t i = 0; i < 2; i++) {
        if (ctx->pipo_buf_ori[i]) {
            free(ctx->pipo_buf_ori[i]);
            ctx->pipo_buf_ori[i] = NULL;
            ctx->pipo_buf[i] = NULL;
        }
    }
    if (ctx->ecs_output_buffer_ori) {
        free(ctx->ecs_output_buffer_ori);
        ctx->ecs_output_buffer_ori = NULL;
        ctx->ecs_output_buffer = NULL;
    }
#if USE_SOFTWARE_MCU_CONVERSION
    if (ctx->mcu_buffer_ori) {
        free(ctx->mcu_buffer_ori);
        ctx->mcu_buffer_ori = NULL;
        ctx->mcu_buffer = NULL;
    }
#else
    if (ctx->planar_buffer_ori) {
        free(ctx->planar_buffer_ori);
        ctx->planar_buffer_ori = NULL;
        ctx->planar_buffer = NULL;
    }
#endif
    jpeg_encoder_free_tables(ctx);
    return -1;
}

static int32_t jpeg_append_byte(uint8_t *out_buf, uint32_t capacity,
                                uint32_t *index, uint8_t value)
{
    if (out_buf == NULL || index == NULL) {
        return -1;
    }

    if (*index >= capacity) {
        (*index)++;
        return -1;
    }

    out_buf[(*index)++] = value;
    return 0;
}

static int32_t jpeg_append_bytes(uint8_t *out_buf, uint32_t capacity,
                                 uint32_t *index, const uint8_t *src,
                                 uint32_t size)
{
    if (out_buf == NULL || index == NULL || src == NULL) {
        return -1;
    }

    if (*index > capacity || size > (capacity - *index)) {
        *index += size;
        return -1;
    }

    memcpy(&out_buf[*index], src, size);
    *index += size;
    return 0;
}

/* JPEG构建函数 - 从ECS数据构建完整的JPEG文件 */
static int32_t jpeg_build_jpeg(const uint8_t *ecs_buf, uint32_t ecs_size,
                               uint8_t *out_buf, uint32_t *out_size,
                               const lisa_jpeg_encoder_t *ctx)
{
    uint32_t jpeg_index = 0;
    uint32_t capacity;
    const Jpeg_InitTypeDef *jpeg_cfg;
    uint8_t app0_jfif[18] = {0xff,0xe0,0x00,0x10,0x4a,0x46,0x49,0x46,0x00,0x01,0x01,0x01,0x00,0x78,0x00,0x78,0x00,0x00};
    uint8_t huffm_dc0[33]={0xff,0xc4,0x00,0x1f,0x00,0x00,0x01,0x05,0x01,0x01,0x01,0x01,0x01,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b};
    uint8_t huffm_dc1[33]={0xff,0xc4,0x00,0x1f,0x01,0x00,0x03,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b};

    if (ecs_buf == NULL || out_buf == NULL || out_size == NULL || ctx == NULL || ctx->tables == NULL) {
        return -1;
    }

    jpeg_cfg = &ctx->jpeg_cfg;
    capacity = *out_size;

#define JPEG_APPEND_BYTE(value) do { \
    if (jpeg_append_byte(out_buf, capacity, &jpeg_index, (uint8_t)(value)) != 0) { \
        goto overflow; \
    } \
} while (0)

#define JPEG_APPEND_BYTES(src, size) do { \
    if (jpeg_append_bytes(out_buf, capacity, &jpeg_index, (const uint8_t *)(src), (uint32_t)(size)) != 0) { \
        goto overflow; \
    } \
} while (0)

    /* SOI */
    JPEG_APPEND_BYTE(0xff);
    JPEG_APPEND_BYTE(0xd8);

    /* APP0-JFIF */
    JPEG_APPEND_BYTES(app0_jfif, sizeof(app0_jfif));

    /* DQT0 */
    JPEG_APPEND_BYTES(ctx->tables->dqt_luma, sizeof(ctx->tables->dqt_luma));

    /* DQT1 */
    JPEG_APPEND_BYTES(ctx->tables->dqt_chroma, sizeof(ctx->tables->dqt_chroma));

    /* SOF0 - 帧头 */
    if (JPEG_DECODE_IN_FORMAT_GRAY == jpeg_cfg->format_in) {
        uint8_t sof0_gray[13] = {0xff,0xc0,0x00,0x0b,0x08,0x00,0x00,0x00,0x00,0x01,0x01,0x11,0x00};
        sof0_gray[5] = (jpeg_cfg->img_height>>8)&0xff;
        sof0_gray[6] = jpeg_cfg->img_height&0xff;
        sof0_gray[7] = (jpeg_cfg->img_width>>8)&0xff;
        sof0_gray[8] = jpeg_cfg->img_width&0xff;
        JPEG_APPEND_BYTES(sof0_gray, sizeof(sof0_gray));
    } else {
        uint8_t sof0_yuv[19] = {0xff,0xc0,0x00,0x11,0x08,0x00,0x00,0x00,0x00,0x03,0x01,0x22,0x00,0x02,0x11,0x01,0x03,0x11,0x01};
        sof0_yuv[5] = (jpeg_cfg->img_height>>8)&0xff;
        sof0_yuv[6] = jpeg_cfg->img_height&0xff;
        sof0_yuv[7] = (jpeg_cfg->img_width>>8)&0xff;
        sof0_yuv[8] = jpeg_cfg->img_width&0xff;
        if (JPEG_DECODE_IN_FORMAT_YUV444 == jpeg_cfg->format_in) {
            sof0_yuv[11] = 0x11;
        } else if (JPEG_DECODE_IN_FORMAT_YUV422 == jpeg_cfg->format_in) {
            sof0_yuv[11] = 0x21;
        }
        JPEG_APPEND_BYTES(sof0_yuv, sizeof(sof0_yuv));
    }

    /* DHT - Huffman表 */
    JPEG_APPEND_BYTES(huffm_dc0, sizeof(huffm_dc0));
    JPEG_APPEND_BYTES(huffm_dc1, sizeof(huffm_dc1));

    /* AC Huffman表 */
    uint8_t huffm_ac0[183]={0xff,0xc4,0x00,0xb5,0x10,0x00,0x02,0x01,0x03,0x03,0x02,0x04,0x03,0x05,0x05,0x04,0x04,0x00,0x00,0x01,0x7d,0x01,0x02,0x03,0x00,0x04,0x11,0x05,0x12,0x21,0x31,0x41,0x06,0x13,0x51,0x61,0x07,
                            0x22,0x71,0x14,0x32,0x81,0x91,0xa1,0x08,0x23,0x42,0xb1,0xc1,0x15,0x52,0xd1,0xf0,0x24,0x33,0x62,0x72,0x82,0x09,0x0a,0x16,0x17,0x18,0x19,0x1a,0x25,0x26,0x27,0x28,
                            0x29,0x2a,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,0x69,
                            0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,
                            0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xe1,0xe2,
                            0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa};
    uint8_t huffm_ac1[183]={0xff,0xc4,0x00,0xb5,0x11,0x00,0x02,0x01,0x02,0x04,0x04,0x03,0x04,0x07,0x05,0x04,0x04,0x00,0x01,0x02,0x77,0x00,0x01,0x02,0x03,0x11,0x04,0x05,0x21,0x31,0x06,0x12,0x41,0x51,0x07,0x61,0x71,
                            0x13,0x22,0x32,0x81,0x08,0x14,0x42,0x91,0xa1,0xb1,0xc1,0x09,0x23,0x33,0x52,0xf0,0x15,0x62,0x72,0xd1,0x0a,0x16,0x24,0x34,0xe1,0x25,0xf1,0x17,0x18,0x19,0x1a,0x26,
                            0x27,0x28,0x29,0x2a,0x35,0x36,0x37,0x38,0x39,0x3a,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x63,0x64,0x65,0x66,0x67,0x68,
                            0x69,0x6a,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0xa2,0xa3,0xa4,0xa5,
                            0xa6,0xa7,0xa8,0xa9,0xaa,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,
                            0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa};

    JPEG_APPEND_BYTES(huffm_ac0, sizeof(huffm_ac0));
    JPEG_APPEND_BYTES(huffm_ac1, sizeof(huffm_ac1));

    /* SOS - 扫描开始 */
    if (JPEG_DECODE_IN_FORMAT_GRAY == jpeg_cfg->format_in) {
        uint8_t sos_gray[10] = {0xff,0xda,0x00,0x08,0x01,0x01,0x00,0x00,0x3f,0x00};
        JPEG_APPEND_BYTES(sos_gray, sizeof(sos_gray));
    } else {
        uint8_t sos_yuv[14] = {0xff,0xda,0x00,0x0c,0x03,0x01,0x00,0x02,0x11,0x03,0x11,0x00,0x3f,0x00};
        JPEG_APPEND_BYTES(sos_yuv, sizeof(sos_yuv));
    }

    /* ECS数据 */
    JPEG_APPEND_BYTES(ecs_buf, ecs_size);

    /* EOI - 图像结束 */
    JPEG_APPEND_BYTE(0xff);
    JPEG_APPEND_BYTE(0xd9);

    *out_size = jpeg_index;
    return 0;

overflow:
    *out_size = jpeg_index;
    LOGE("[%s:%d] JPEG output overflow: need=%u cap=%u ecs=%u",
         __func__, __LINE__, jpeg_index, capacity, ecs_size);
    return -1;

#undef JPEG_APPEND_BYTE
#undef JPEG_APPEND_BYTES
}

/**
 * @brief 编码一帧图像（快速编码，无重复初始化）
 */
int32_t lisa_jpeg_encode(lisa_jpeg_encoder_t *ctx, void *in_buf, void *out_buf, uint32_t *out_size)
{
    int32_t ret = 0;
    void *jpeg_dev;

    if (!ctx || !ctx->initialized) {
        LOGE("[%s:%d] Context not initialized", __func__, __LINE__);
        return -1;
    }
    if (in_buf == NULL || out_buf == NULL || out_size == NULL || *out_size == 0U) {
        LOGE("[%s:%d] Invalid encode buffer parameters", __func__, __LINE__);
        return -1;
    }

    ret = lisa_jpeg_hw_lock(1000U);
    if (ret != 0) {
        return ret;
    }

    if (!ctx->initialized) {
        ret = -1;
        goto unlock;
    }

    jpeg_dev = Jpeg0();
    if (!ctx->hw_configured || jpeg_hw_dirty) {
        ret = jpeg_encoder_config_hw(ctx);
        if (ret != 0) {
            goto unlock;
        }
    }
    jpeg_encoder_clear_hw_status();

    /* 等待DMA完成 - 改为使用信号量 */
    /* 重置DMA完成计数 - 这里不需要了，直接Reset信号量即可 */
    xSemaphoreTake(jpeg_dma_sem, 0);

#if USE_SOFTWARE_MCU_CONVERSION
    ret = Jpeg_Start(jpeg_dev);
    if (ret != 0) {
        LOGE("[%s:%d] Jpeg_Start failed: %d", __func__, __LINE__, ret);
        Jpeg_Uninitialize(Jpeg0());
        ctx->hw_configured = 0U;
        goto unlock;
    }
    if (ctx->input_format == LISA_JPEG_PIXEL_FORMAT_RGB565) {
        uint32_t mcu_len = rgb565_slice_to_jpeg_mcu((const uint8_t *)in_buf,
                                                    ctx->jpeg_cfg.img_width,
                                                    ctx->jpeg_cfg.img_height,
                                                    0,
                                                    ctx->jpeg_cfg.img_height,
                                                    ctx->jpeg_cfg.img_width_align,
                                                    ctx->jpeg_cfg.img_height_align,
                                                    ctx->jpeg_cfg.sampling_h,
                                                    ctx->jpeg_cfg.sampling_v,
                                                    ctx->mcu_buffer,
                                                    ctx->jpeg_cfg.pixel_size);
        if (mcu_len != ctx->jpeg_cfg.pixel_size) {
            LOGE("[%s:%d] rgb565 frame to mcu failed: len=%u expect=%u",
                 __func__, __LINE__, mcu_len, ctx->jpeg_cfg.pixel_size);
            ret = -1;
            goto cleanup;
        }
    } else {
        /* 软件模式：CPU将 packed YUV422 格式转换为 JPEG MCU 块格式 */
        yuyv_to_jpeg_mcu((const uint8_t *)in_buf,
                         ctx->jpeg_cfg.img_width,
                         ctx->jpeg_cfg.img_height,
                         ctx->jpeg_cfg.img_width_align,
                         ctx->jpeg_cfg.img_height_align,
                         ctx->jpeg_cfg.sampling_h,
                         ctx->jpeg_cfg.sampling_v,
                         ctx->mcu_buffer);
    }

    /* 刷新Cache，确保数据写入内存 */
    HAL_FlushDCache_by_Addr((uint32_t*)ctx->mcu_buffer, ctx->jpeg_cfg.pixel_size);

    /* ECS output is written by DMA, so discard any stale CPU cache before arming DMA. */
    HAL_InvalidateDCache_by_Addr((uint32_t*)ctx->ecs_output_buffer, ctx->ecs_len);

    /* 启动DMA2D传输 - 输出通道 */
    ret = DMA2D_Start_Normal(ctx->out_ch, (void*)(uintptr_t)Jpeg0_ECSBuf(),
                             (void*)ctx->ecs_output_buffer,
                             ctx->ecs_len / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Start_Normal output failed: %d", __func__, __LINE__, ret);
        goto cleanup;
    }

    /* 软件模式：DMA2D直接从MCU缓冲区传输到JPEG编码器 */
    ret = DMA2D_Start_Normal(ctx->transfer_ch, ctx->mcu_buffer,
                             (void*)(uintptr_t)Jpeg0_PixelBuf(),
                             ctx->jpeg_cfg.pixel_size / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Start_Normal transfer failed: %d", __func__, __LINE__, ret);
        goto cleanup;
    }
#else
    /* 硬件模式：DMA2D进行格式转换和MCU重组 */
    /* ECS output is written by DMA, so discard any stale CPU cache before arming DMA. */
    HAL_InvalidateDCache_by_Addr((uint32_t*)ctx->ecs_output_buffer, ctx->ecs_len);

    /* JPEG 核启动与三个 DMA 通道的武装必须一气呵成：若该窗口被中断/调度
     * 拉长，JPEG 与 DMA2D 之间的握手边沿会丢失，流水线楔死且只能靠复位恢复。
     * 临界区内只允许寄存器级启动操作，某步失败则跳过后续步骤，
     * 仅记下失败步骤名，日志与错误处理留到退出临界区之后。 */
    {
        const char *fail_step = "Jpeg_Start";
        int32_t hw_ret;

        taskENTER_CRITICAL();
        hw_ret = Jpeg_Start(jpeg_dev);
        if (hw_ret == 0) {
            fail_step = "DMA2D_Start_PiPo input";
            hw_ret = DMA2D_Start_PiPo(ctx->in_ch, in_buf, NULL,
                                      ctx->pipo_buf[0], ctx->pipo_buf[1],
                                      ctx->jpeg_cfg.pixel_size / sizeof(uint32_t),
                                      ctx->jpeg_cfg.pixel_size / sizeof(uint32_t));
        }
        if (hw_ret == 0) {
            fail_step = "DMA2D_Start_Normal output";
            hw_ret = DMA2D_Start_Normal(ctx->out_ch, (void*)(uintptr_t)Jpeg0_ECSBuf(),
                                        (void*)ctx->ecs_output_buffer,
                                        ctx->ecs_len / sizeof(uint32_t));
        }
        if (hw_ret == 0) {
            fail_step = "DMA2D_Start_PiPo transfer";
            hw_ret = DMA2D_Start_PiPo(ctx->transfer_ch, ctx->pipo_buf[0], ctx->pipo_buf[1],
                                      (void*)(uintptr_t)Jpeg0_PixelBuf(), NULL,
                                      ctx->pipo_buf_len / sizeof(uint32_t),
                                      ctx->pipo_buf_len / sizeof(uint32_t));
        }
        taskEXIT_CRITICAL();

        if (hw_ret != 0) {
            LOGE("[%s:%d] %s failed: %d", __func__, __LINE__, fail_step, hw_ret);
            ret = hw_ret;
            goto cleanup;
        }
    }
#endif

    /* 等待DMA完成 */
    if (xSemaphoreTake(jpeg_dma_sem, pdMS_TO_TICKS(ctx->timeout_ms)) != pdTRUE) {
        LOGE("[%s:%d] DMA timeout", __func__, __LINE__);
        ret = -1;
        goto cleanup;
    }

    /* 获取ECS长度 - 使用chip.h中定义的IP_JPEG */
    uint32_t ecs_len = IP_JPEG->REG_RESULT_DATA_LENGTH.bit.RESULT_LEN;

    if (ecs_len > ctx->ecs_len) {
        LOGE("[%s:%d] ECS output overflow: len=%u cap=%u", __func__, __LINE__, ecs_len, ctx->ecs_len);
        ret = -1;
        goto cleanup;
    }

    /* DMA has updated ECS output, invalidate before CPU reads it. */
    HAL_InvalidateDCache_by_Addr((uint32_t*)ctx->ecs_output_buffer, ecs_len);

    /* 构建完整的JPEG文件 */
    ret = (int32_t)jpeg_build_jpeg(ctx->ecs_output_buffer, ecs_len, out_buf, out_size, ctx);

cleanup:
    /* 每次编码后必须停止JPEG和DMA，硬件状态机需要复位 */
    Jpeg_Stop(jpeg_dev);
    jpeg_dma2d_stop_if_valid(ctx->in_ch);
    jpeg_dma2d_stop_if_valid(ctx->transfer_ch);
    jpeg_dma2d_stop_if_valid(ctx->out_ch);
    ctx->hw_configured = 0U;
unlock:
    lisa_jpeg_hw_unlock();
    return ret;
}

int32_t lisa_jpeg_encoder_stream_init(lisa_jpeg_encoder_t *ctx,
                                      const lisa_jpeg_encoder_cfg_t *cfg,
                                      uint16_t max_feed_rows)
{
    int32_t ret;
    uint32_t stream_rows;

    if (!ctx || !cfg || cfg->width == 0U || cfg->height == 0U) {
        return -1;
    }

    if (cfg->input_format != LISA_JPEG_PIXEL_FORMAT_YUV422 &&
        cfg->input_format != LISA_JPEG_PIXEL_FORMAT_RGB565) {
        LOGE("[%s:%d] stream JPEG only supports YUV422/RGB565 input: %u", __func__, __LINE__, cfg->input_format);
        return -1;
    }

    memset(ctx, 0, sizeof(lisa_jpeg_encoder_t));
    if (jpeg_encoder_alloc_tables(ctx) != 0) {
        return -1;
    }
    ctx->input_format = cfg->input_format;
    ctx->timeout_ms = cfg->timeout_ms != 0U
                          ? cfg->timeout_ms
                          : LISA_JPEG_ENCODER_TIMEOUT_DEFAULT_MS;
    jpeg_encoder_prepare_quant_tables(ctx, jpeg_encoder_cfg_quality(cfg));

    if (jpeg_dma_sem == NULL) {
        jpeg_dma_sem = xSemaphoreCreateBinary();
        if (jpeg_dma_sem == NULL) {
            LOGE("[%s:%d] create output semaphore failed", __func__, __LINE__);
            goto error_cleanup;
        }
    }

    if (jpeg_transfer_sem == NULL) {
        jpeg_transfer_sem = xSemaphoreCreateBinary();
        if (jpeg_transfer_sem == NULL) {
            LOGE("[%s:%d] create transfer semaphore failed", __func__, __LINE__);
            goto error_cleanup;
        }
    }

    ctx->jpeg_cfg.mode = JPEG_MODE_ENCODE;
    ctx->jpeg_cfg.format_in = JPEG_DECODE_IN_FORMAT_YUV422;
    ctx->jpeg_cfg.format_out = JPEG_DECODE_OUT_FORMAT_YUV422;
    ctx->jpeg_cfg.rst_enable = 0;
    ctx->jpeg_cfg.rst_num = 0;
    ctx->jpeg_cfg.sampling_h = 2 * CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
    ctx->jpeg_cfg.sampling_v = CSK_JPEG_BLOCK_BASIC_PIXEL_NUM;
    ctx->jpeg_cfg.qt_index[0] = 0x00;
    ctx->jpeg_cfg.qt_index[1] = 0x01;
    ctx->jpeg_cfg.qt_index[2] = 0x01;
    ctx->jpeg_cfg.qt_index[3] = 0x00;
    ctx->jpeg_cfg.ht_index[0] = 0x00;
    ctx->jpeg_cfg.ht_index[1] = 0x11;
    ctx->jpeg_cfg.ht_index[2] = 0x11;
    ctx->jpeg_cfg.ht_index[3] = 0x00;
    ctx->jpeg_cfg.img_width = cfg->width;
    ctx->jpeg_cfg.img_height = cfg->height;
    ctx->jpeg_cfg.img_width_align = CSK_JPEG_BLOCK_ALIGN(ctx->jpeg_cfg.img_width, ctx->jpeg_cfg.sampling_h);
    ctx->jpeg_cfg.img_height_align = CSK_JPEG_BLOCK_ALIGN(ctx->jpeg_cfg.img_height, ctx->jpeg_cfg.sampling_v);
    ctx->jpeg_cfg.pixel_size = jpeg_image_size(ctx->jpeg_cfg.img_width_align,
                                               ctx->jpeg_cfg.img_height_align,
                                               ctx->jpeg_cfg.format_in);
    ctx->jpeg_cfg.src_size = ctx->jpeg_cfg.pixel_size;
    ctx->ecs_len = jpeg_encoder_get_ecs_buffer_size(&ctx->jpeg_cfg);

    stream_rows = max_feed_rows;
    if (stream_rows == 0U) {
        stream_rows = ctx->jpeg_cfg.sampling_v;
    }
    stream_rows = CSK_JPEG_BLOCK_ALIGN(stream_rows, ctx->jpeg_cfg.sampling_v);
    if (stream_rows > ctx->jpeg_cfg.img_height_align) {
        stream_rows = ctx->jpeg_cfg.img_height_align;
    }
    ctx->stream_mcu_len = ctx->jpeg_cfg.img_width_align * stream_rows * 2U;

    ctx->ecs_output_buffer_ori = (uint8_t *)malloc(ctx->ecs_len + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1);
    if (!ctx->ecs_output_buffer_ori) {
        LOGE("[%s:%d] malloc ecs_output_buffer failed: size=%u", __func__, __LINE__, ctx->ecs_len);
        goto error_cleanup;
    }
    ctx->ecs_output_buffer = (uint8_t *)(((size_t)ctx->ecs_output_buffer_ori + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1) &
                                         ~(CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1));
    memset(ctx->ecs_output_buffer, 0, ctx->ecs_len);

    ctx->stream_mcu_buffer_ori = (uint8_t *)malloc(ctx->stream_mcu_len + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1);
    if (!ctx->stream_mcu_buffer_ori) {
        LOGE("[%s:%d] malloc stream_mcu_buffer failed: size=%u", __func__, __LINE__, ctx->stream_mcu_len);
        goto error_cleanup;
    }
    ctx->stream_mcu_buffer = (uint8_t *)(((size_t)ctx->stream_mcu_buffer_ori + CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1) &
                                         ~(CSK_JPEG_GPDMA_ADDR_ALIGNMENT - 1));
    memset(ctx->stream_mcu_buffer, 0, ctx->stream_mcu_len);

    ctx->transfer_ch = LISA_JPEG_STREAM_DMA2D_TRANSFER_CH;
    ctx->out_ch = LISA_JPEG_STREAM_DMA2D_OUT_CH;
    if (!jpeg_encoder_dma2d_channels_valid(ctx->in_ch, ctx->transfer_ch, ctx->out_ch, 0U)) {
        LOGE("[%s:%d] invalid stream DMA2D channels: transfer=%u output=%u",
             __func__, __LINE__, (unsigned int)ctx->transfer_ch, (unsigned int)ctx->out_ch);
        goto error_cleanup;
    }

    ret = DMA2D_Initialize();
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Initialize failed: %d", __func__, __LINE__, ret);
        goto error_cleanup;
    }

    csk_dma2d_init_t jpeg_enc_transfer = {
        .dma_ch = ctx->transfer_ch,
        .burst_len = dma2d_burst_len_8spl,
        .src_mode = address_mode_normal,
        .dst_mode = address_mode_normal,
        .tfr_mode = tfr_mode_m2p,
        .src_inc_mode = inc_mode_increase,
        .dst_inc_mode = inc_mode_fix,
        .prio_lvl = prio_mode_vhigh,
        .sample_unit = dma2d_sample_unit_word,
        .handshake = jpg_p_hs_num7,
    };

    ret = DMA2D_Config(&jpeg_enc_transfer, jpeg_dma_transfer_callback, NULL);
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Config transfer failed: %d", __func__, __LINE__, ret);
        goto error_cleanup;
    }

    csk_dma2d_init_t jpeg_enc_output = {
        .dma_ch = ctx->out_ch,
        .burst_len = dma2d_burst_len_8spl,
        .src_mode = address_mode_normal,
        .dst_mode = address_mode_normal,
        .tfr_mode = tfr_mode_p2m,
        .src_inc_mode = inc_mode_fix,
        .dst_inc_mode = inc_mode_increase,
        .prio_lvl = prio_mode_vhigh,
        .sample_unit = dma2d_sample_unit_word,
        .handshake = jpg_e_hs_num6,
        .flow_ctrl = dma2d_flow_ctrl_peripheral,
    };

    ret = DMA2D_Config(&jpeg_enc_output, jpeg_dma_output_callback, NULL);
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Config output failed: %d", __func__, __LINE__, ret);
        goto error_cleanup;
    }

    ctx->stream_mode = 1;
    ctx->initialized = 1;
    LOGI("[%s:%d] stream JPEG encoder initialized: %ux%u quality=%u slice_mcu=%u ecs=%u",
         __func__, __LINE__, cfg->width, cfg->height, ctx->quality,
         ctx->stream_mcu_len, ctx->ecs_len);
    return 0;

error_cleanup:
    if (ctx->stream_mcu_buffer_ori) {
        free(ctx->stream_mcu_buffer_ori);
        ctx->stream_mcu_buffer_ori = NULL;
        ctx->stream_mcu_buffer = NULL;
    }
    if (ctx->ecs_output_buffer_ori) {
        free(ctx->ecs_output_buffer_ori);
        ctx->ecs_output_buffer_ori = NULL;
        ctx->ecs_output_buffer = NULL;
    }
    ctx->hw_configured = 0U;
    jpeg_encoder_free_tables(ctx);
    return -1;
}

int32_t lisa_jpeg_encoder_stream_begin(lisa_jpeg_encoder_t *ctx, void *out_buf, uint32_t out_capacity)
{
    int32_t ret;

    if (!ctx || !ctx->initialized || !ctx->stream_mode || ctx->streaming ||
        out_buf == NULL || out_capacity == 0U) {
        return -1;
    }

    ret = lisa_jpeg_hw_lock(1000U);
    if (ret != 0) {
        return ret;
    }

    if (!ctx->initialized || !ctx->stream_mode || ctx->streaming) {
        lisa_jpeg_hw_unlock();
        return -1;
    }

    if (!ctx->hw_configured || jpeg_hw_dirty) {
        ret = jpeg_encoder_config_hw(ctx);
        if (ret != 0) {
            lisa_jpeg_hw_unlock();
            return ret;
        }
    }

    xSemaphoreTake(jpeg_dma_sem, 0);
    xSemaphoreTake(jpeg_transfer_sem, 0);

    ctx->stream_out_buf = (uint8_t *)out_buf;
    ctx->stream_out_cap = out_capacity;
    ctx->stream_next_row = 0;

    jpeg_encoder_clear_hw_status();
    ret = Jpeg_Start(Jpeg0());
    if (ret != 0) {
        LOGE("[%s:%d] Jpeg_Start failed: %d", __func__, __LINE__, ret);
        ctx->hw_configured = 0U;
        ctx->stream_out_buf = NULL;
        ctx->stream_out_cap = 0;
        lisa_jpeg_hw_unlock();
        return ret;
    }

    HAL_InvalidateDCache_by_Addr((uint32_t *)ctx->ecs_output_buffer, ctx->ecs_len);

    ret = DMA2D_Start_Normal(ctx->out_ch, (void *)(uintptr_t)Jpeg0_ECSBuf(),
                             (void *)ctx->ecs_output_buffer,
                             ctx->ecs_len / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Start_Normal output failed: %d", __func__, __LINE__, ret);
        Jpeg_Stop(Jpeg0());
        ctx->hw_configured = 0U;
        ctx->stream_out_buf = NULL;
        ctx->stream_out_cap = 0;
        lisa_jpeg_hw_unlock();
        return ret;
    }

    ctx->streaming = 1;
    return 0;
}

int32_t lisa_jpeg_encoder_stream_feed(lisa_jpeg_encoder_t *ctx, const void *slice_buf, uint16_t start_row, uint16_t rows)
{
    uint16_t end_row;
    uint16_t feed_end;
    uint32_t mcu_len;
    int32_t ret;

    if (!ctx || !ctx->initialized || !ctx->stream_mode || !ctx->streaming ||
        slice_buf == NULL || rows == 0U || start_row != ctx->stream_next_row) {
        return -1;
    }

    end_row = start_row + rows;
    if (end_row > ctx->jpeg_cfg.img_height) {
        return -1;
    }

    if (end_row < ctx->jpeg_cfg.img_height) {
        if ((end_row % ctx->jpeg_cfg.sampling_v) != 0U) {
            return -1;
        }
        feed_end = end_row;
    } else {
        feed_end = ctx->jpeg_cfg.img_height_align;
    }

    mcu_len = ctx->jpeg_cfg.img_width_align * (uint32_t)(feed_end - start_row) * 2U;
    if (mcu_len == 0U || mcu_len > ctx->stream_mcu_len) {
        LOGE("[%s:%d] invalid stream mcu len=%u cap=%u", __func__, __LINE__, mcu_len, ctx->stream_mcu_len);
        return -1;
    }
    if (ctx->input_format == LISA_JPEG_PIXEL_FORMAT_RGB565) {
        // LOGE("[%s:%d] lisa_jpeg_encoder_stream_feed----------------------", __func__, __LINE__);
        mcu_len = rgb565_slice_to_jpeg_mcu((const uint8_t *)slice_buf,
                                           ctx->jpeg_cfg.img_width,
                                           ctx->jpeg_cfg.img_height,
                                           start_row,
                                           rows,
                                           ctx->jpeg_cfg.img_width_align,
                                           ctx->jpeg_cfg.img_height_align,
                                           ctx->jpeg_cfg.sampling_h,
                                           ctx->jpeg_cfg.sampling_v,
                                           ctx->stream_mcu_buffer,
                                           ctx->stream_mcu_len);
    } else {
        // LOGE("[%s:%d] lisa_jpeg_encoder_stream_feed----------------------", __func__, __LINE__);
        mcu_len = yuyv_slice_to_jpeg_mcu((const uint8_t *)slice_buf,
                                         ctx->jpeg_cfg.img_width,
                                         ctx->jpeg_cfg.img_height,
                                         start_row,
                                         rows,
                                         ctx->jpeg_cfg.img_width_align,
                                         ctx->jpeg_cfg.img_height_align,
                                         ctx->jpeg_cfg.sampling_h,
                                         ctx->jpeg_cfg.sampling_v,
                                         ctx->stream_mcu_buffer,
                                         ctx->stream_mcu_len);
    }
    if (mcu_len == 0U) {
        LOGE("[%s:%d] slice to mcu failed: format=%u start=%u rows=%u",
             __func__, __LINE__, ctx->input_format, start_row, rows);
        return -1;
    }

    HAL_FlushDCache_by_Addr((uint32_t *)ctx->stream_mcu_buffer, mcu_len);
    xSemaphoreTake(jpeg_transfer_sem, 0);

    ret = DMA2D_Start_Normal(ctx->transfer_ch, ctx->stream_mcu_buffer,
                             (void *)(uintptr_t)Jpeg0_PixelBuf(),
                             mcu_len / sizeof(uint32_t));
    if (ret != 0) {
        LOGE("[%s:%d] DMA2D_Start_Normal transfer failed: %d", __func__, __LINE__, ret);
        return ret;
    }

    if (xSemaphoreTake(jpeg_transfer_sem, pdMS_TO_TICKS(ctx->timeout_ms)) != pdTRUE) {
        LOGE("[%s:%d] stream transfer timeout", __func__, __LINE__);
        return -1;
    }

    ctx->stream_next_row = end_row;
    return 0;
}

int32_t lisa_jpeg_encoder_stream_end(lisa_jpeg_encoder_t *ctx, uint32_t *out_size)
{
    uint32_t ecs_len;
    uint32_t jpeg_size;
    int32_t ret;

    if (!ctx || !ctx->initialized || !ctx->stream_mode || !ctx->streaming ||
        out_size == NULL || ctx->stream_out_buf == NULL ||
        ctx->stream_next_row != ctx->jpeg_cfg.img_height) {
        return -1;
    }

    if (xSemaphoreTake(jpeg_dma_sem, pdMS_TO_TICKS(ctx->timeout_ms)) != pdTRUE) {
        LOGE("[%s:%d] stream output timeout", __func__, __LINE__);
        lisa_jpeg_encoder_stream_abort(ctx);
        return -1;
    }

    ecs_len = IP_JPEG->REG_RESULT_DATA_LENGTH.bit.RESULT_LEN;
    if (ecs_len > ctx->ecs_len) {
        LOGE("[%s:%d] ECS output overflow: len=%u cap=%u", __func__, __LINE__, ecs_len, ctx->ecs_len);
        lisa_jpeg_encoder_stream_abort(ctx);
        return -1;
    }

    HAL_InvalidateDCache_by_Addr((uint32_t *)ctx->ecs_output_buffer, ecs_len);

    jpeg_size = ctx->stream_out_cap;
    ret = jpeg_build_jpeg(ctx->ecs_output_buffer, ecs_len, ctx->stream_out_buf, &jpeg_size, ctx);
    *out_size = jpeg_size;

    Jpeg_Stop(Jpeg0());
    Jpeg_Uninitialize(Jpeg0());
    jpeg_dma2d_stop_if_valid(ctx->transfer_ch);
    jpeg_dma2d_stop_if_valid(ctx->out_ch);
    ctx->hw_configured = 0U;
    ctx->streaming = 0;
    ctx->stream_out_buf = NULL;
    ctx->stream_out_cap = 0;
    ctx->stream_next_row = 0;
    lisa_jpeg_hw_unlock();
    return ret;
}

void lisa_jpeg_encoder_stream_abort(lisa_jpeg_encoder_t *ctx)
{
    if (!ctx || !ctx->initialized || !ctx->stream_mode) {
        return;
    }

    if (ctx->streaming) {
        Jpeg_Stop(Jpeg0());
        Jpeg_Uninitialize(Jpeg0());
        jpeg_dma2d_stop_if_valid(ctx->transfer_ch);
        jpeg_dma2d_stop_if_valid(ctx->out_ch);
        ctx->hw_configured = 0U;
        lisa_jpeg_hw_unlock();
    }

    ctx->streaming = 0;
    ctx->stream_out_buf = NULL;
    ctx->stream_out_cap = 0;
    ctx->stream_next_row = 0;
}

void *lisa_jpeg_encoder_get_output_buffer(lisa_jpeg_encoder_t *ctx, uint32_t *capacity)
{
    if (!ctx || !ctx->initialized) {
        return NULL;
    }

    if (capacity) {
        *capacity = ctx->jpeg_cfg.pixel_size;
    }

#if USE_SOFTWARE_MCU_CONVERSION
    return ctx->mcu_buffer;
#else
    return ctx->planar_buffer;
#endif
}

/**
 * @brief 停止并释放JPEG编码器资源
 */
int32_t lisa_jpeg_encoder_deinit(lisa_jpeg_encoder_t *ctx)
{
    int32_t ret;
    void *jpeg_dev;

    if (!ctx || !ctx->initialized) {
        LOGE("[%s:%d] Context not initialized", __func__, __LINE__);
        return -1;
    }

    ret = lisa_jpeg_hw_lock(1000U);
    if (ret != 0) {
        return ret;
    }

    jpeg_dev = Jpeg0();

    /* 停止DMA2D通道 */
    jpeg_dma2d_stop_if_valid(ctx->in_ch);
    jpeg_dma2d_stop_if_valid(ctx->transfer_ch);
    jpeg_dma2d_stop_if_valid(ctx->out_ch);

    /* 停止JPEG */
    Jpeg_Stop(jpeg_dev);
    Jpeg_Uninitialize(jpeg_dev);
    ctx->hw_configured = 0U;
    ctx->initialized = 0;
    ctx->stream_mode = 0;
    ctx->streaming = 0;
    lisa_jpeg_hw_unlock();

    /* 释放缓冲区 */
#if !USE_SOFTWARE_MCU_CONVERSION
    for (uint8_t i = 0; i < 2; i++) {
        if (ctx->pipo_buf_ori[i]) {
            free(ctx->pipo_buf_ori[i]);
            ctx->pipo_buf_ori[i] = NULL;
            ctx->pipo_buf[i] = NULL;
        }
    }
#endif

    if (ctx->ecs_output_buffer_ori) {
        free(ctx->ecs_output_buffer_ori);
        ctx->ecs_output_buffer_ori = NULL;
        ctx->ecs_output_buffer = NULL;
    }

#if USE_SOFTWARE_MCU_CONVERSION
    if (ctx->mcu_buffer_ori) {
        free(ctx->mcu_buffer_ori);
        ctx->mcu_buffer_ori = NULL;
        ctx->mcu_buffer = NULL;
    }
#else
    if (ctx->planar_buffer_ori) {
        free(ctx->planar_buffer_ori);
        ctx->planar_buffer_ori = NULL;
        ctx->planar_buffer = NULL;
    }
#endif

    if (ctx->stream_mcu_buffer_ori) {
        free(ctx->stream_mcu_buffer_ori);
        ctx->stream_mcu_buffer_ori = NULL;
        ctx->stream_mcu_buffer = NULL;
    }

    jpeg_encoder_free_tables(ctx);

    LOGD("[%s:%d] JPEG encoder stopped successfully", __func__, __LINE__);

    return 0;
}
