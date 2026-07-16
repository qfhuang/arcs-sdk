#ifndef __LISA_JPEG_INTERNAL_H__
#define __LISA_JPEG_INTERNAL_H__

#include "lisa_jpeg.h"

#define CSK_JPEG_BLOCK_BASIC_PIXEL_NUM 8U

#define LISA_JPEG_ENCODE_GPDMA_IN_CH ((csk_gpdma_ch_t)CONFIG_LISA_JPEG_ENCODE_GPDMA_IN_CH)
#define LISA_JPEG_ENCODE_DMA2D_OUT_CH ((csk_dma2d_ch_t)CONFIG_LISA_JPEG_ENCODE_DMA2D_OUT_CH)
#define LISA_JPEG_ENCODE_EXT_DMA2D_IN_CH ((csk_dma2d_ch_t)CONFIG_LISA_JPEG_ENCODE_EXT_DMA2D_IN_CH)
#define LISA_JPEG_ENCODE_EXT_DMA2D_TRANSFER_CH \
    ((csk_dma2d_ch_t)CONFIG_LISA_JPEG_ENCODE_EXT_DMA2D_TRANSFER_CH)
#define LISA_JPEG_ENCODE_EXT_DMA2D_OUT_CH ((csk_dma2d_ch_t)CONFIG_LISA_JPEG_ENCODE_EXT_DMA2D_OUT_CH)
#define LISA_JPEG_STREAM_DMA2D_TRANSFER_CH ((csk_dma2d_ch_t)CONFIG_LISA_JPEG_STREAM_DMA2D_TRANSFER_CH)
#define LISA_JPEG_STREAM_DMA2D_OUT_CH ((csk_dma2d_ch_t)CONFIG_LISA_JPEG_STREAM_DMA2D_OUT_CH)
#define LISA_JPEG_DECODE_GPDMA_IN_CH ((csk_gpdma_ch_t)CONFIG_LISA_JPEG_DECODE_GPDMA_IN_CH)
#define LISA_JPEG_DECODE_GPDMA_OUT_CH ((csk_gpdma_ch_t)CONFIG_LISA_JPEG_DECODE_GPDMA_OUT_CH)
#define LISA_JPEG_DECODE_DMA2D_CH ((csk_dma2d_ch_t)CONFIG_LISA_JPEG_DECODE_DMA2D_CH)

typedef enum {
    JPEG_PIXEL_FORMAT_YUV422 = LISA_JPEG_PIXEL_FORMAT_YUV422,
    JPEG_PIXEL_FORMAT_YUV420 = LISA_JPEG_PIXEL_FORMAT_YUV420,
    JPEG_PIXEL_FORMAT_YUV444 = LISA_JPEG_PIXEL_FORMAT_YUV444,
    JPEG_PIXEL_FORMAT_YUV411 = LISA_JPEG_PIXEL_FORMAT_YUV411,
    JPEG_PIXEL_FORMAT_GRAY   = LISA_JPEG_PIXEL_FORMAT_GRAY,
    JPEG_PIXEL_FORMAT_RGB888 = LISA_JPEG_PIXEL_FORMAT_RGB888,
    JPEG_PIXEL_FORMAT_RGB565 = LISA_JPEG_PIXEL_FORMAT_RGB565,
    JPEG_PIXEL_FORMAT_YUY2   = LISA_JPEG_PIXEL_FORMAT_YUY2,

    JPEG_PIXEL_FORMAT_BUTT = LISA_JPEG_PIXEL_FORMAT_BUTT
} Jpeg_emPixelFormat;

typedef struct {
    Jpeg_emPixelFormat output_format;
} Jpeg_DecoderCfg;

typedef struct {
    uint16_t width;
    uint16_t height;
    uint16_t q_factor;
    Jpeg_emPixelFormat input_format;
} Jpeg_EncoderCfg;

int32_t jpeg_init(Jpeg_InitTypeDef *pcfg);
int32_t jpeg_deinit(void);
int32_t jpeg_start(void);
int32_t jpeg_stop(void);
void jpeg_reg_dump(void);
void jpeg_reset(void);
void jpeg_send_huffman_table(const uint32_t *htable, uint32_t size_word);
void jpeg_send_quantization_table(const uint32_t *qtable, uint32_t size_word);
void jpeg_send_base_table(const uint32_t *base_table, uint32_t size_word);
void jpeg_send_min_table(const uint32_t *min_table, uint32_t size_word);
void jpeg_send_symbol_table(const uint32_t *symbol_table, uint32_t size_word);

int32_t jpeg_encode_gpdma_init(csk_gpdma_ch_t in_ch, csk_dma2d_ch_t out_ch);
int32_t jpeg_encode_gpdma_start(csk_gpdma_ch_t in_ch,
                                void *in_buf,
                                uint32_t in_size_word,
                                csk_dma2d_ch_t out_ch,
                                void *out_buf,
                                uint32_t out_size_word);
int32_t jpeg_encode_gpdma_stop(csk_gpdma_ch_t in_ch, csk_dma2d_ch_t out_ch);
int32_t jpeg_decode_gpdma_init(csk_gpdma_ch_t in_ch, csk_gpdma_ch_t out_ch);
int32_t jpeg_decode_gpdma_start(csk_gpdma_ch_t in_ch,
                                void *in_buf,
                                uint32_t in_size_word,
                                csk_gpdma_ch_t out_ch,
                                void *out_buf,
                                uint32_t out_size_word);
int32_t jpeg_decode_gpdma_stop(csk_gpdma_ch_t in_ch, csk_gpdma_ch_t out_ch);
uint32_t jpeg_gpdma_input_finish_cnt_get(void);
uint32_t jpeg_gpdma_output_finish_cnt_get(void);

uint32_t jpeg_encoder(void *in_buf, void *out_buf, uint32_t *out_size, Jpeg_EncoderCfg enc_cfg);
uint32_t jpeg_encoder_ext(void *in_buf, void *out_buf, uint32_t *out_size, Jpeg_EncoderCfg enc_cfg);
uint32_t jpeg_decoder(const uint8_t *in_buf,
                      uint32_t in_size,
                      uint8_t *out_buf,
                      uint16_t *width,
                      uint16_t *height,
                      Jpeg_DecoderCfg dec_cfg);

int32_t lisa_jpeg_hw_lock(uint32_t timeout_ms);
void lisa_jpeg_hw_unlock(void);
void lisa_jpeg_encoder_hw_mark_dirty(void);

#endif /* __LISA_JPEG_INTERNAL_H__ */
