#include <stdint.h>
#include <string.h>

#include "lisa_camera.h"

#include "lisa_camera_bus.h"
#include "lisa_dvp.h"
#include "board.h"

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"
#include "cache.h"
#include "esp_heap_caps.h"
#include "lisa_jpeg.h"
#endif

#define TAG "camera_bus_dvp"
#include "lisa_log.h"

/* 定义是否使用 PingPong DMA 模式，默认使用普通模式 */
// #define DVP_USE_PINGPONG_DMA

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
#ifndef CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_SLICE_COUNT
#define CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_SLICE_COUNT 4
#endif

#ifndef CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_RAW_BUFFER_COUNT
#define CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_RAW_BUFFER_COUNT 3
#endif

#ifndef CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_QUALITY
#define CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_QUALITY 50
#endif

#ifndef CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_TASK_STACK
#define CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_TASK_STACK 4096
#endif

#ifndef CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_TASK_PRIORITY
#define CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_TASK_PRIORITY 6
#endif

#define DVP_STREAM_JPEG_RAW_BUFFER_MAX 4
#define DVP_STREAM_JPEG_MCU_ROWS       8
#define DVP_STREAM_JPEG_OUTPUT_MARGIN  2048U

static uint32_t dvp_stream_default_jpeg_output_size(uint16_t width, uint16_t height)
{
    uint32_t pixels = (uint32_t)width * (uint32_t)height;

    return ((pixels + 1U) / 2U) + DVP_STREAM_JPEG_OUTPUT_MARGIN;
}

static uint32_t dvp_stream_jpeg_output_max_size(const lisa_camera_bus_config_t *bus_config)
{
    const lisa_camera_bus_dvp_config_t *dvp_config = &bus_config->config.dvp;

    if (dvp_config->stream_jpeg_output_max_size != 0U) {
        return dvp_config->stream_jpeg_output_max_size;
    }

    return dvp_stream_default_jpeg_output_size(bus_config->width, bus_config->height);
}

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_RAW_BUFFER_PSRAM
#define DVP_STREAM_JPEG_RAW_DMA_CAPS \
    (MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA | MALLOC_CAP_8BIT)
#define DVP_STREAM_JPEG_RAW_DMA_SOURCE "psram_heap"
#else
#define DVP_STREAM_JPEG_RAW_DMA_CAPS \
    (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT)
#define DVP_STREAM_JPEG_RAW_DMA_SOURCE "sram_heap"
#endif

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_STATIC_RAW_BUFFER && \
    !CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_RAW_BUFFER_PSRAM
#define DVP_STREAM_JPEG_STATIC_RAW_BUFFER_COUNT \
    CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_STATIC_RAW_BUFFER_COUNT
#define DVP_STREAM_JPEG_STATIC_RAW_SLOT_SIZE \
    (((CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_STATIC_RAW_BUFFER_SIZE + 31) / 32) * 32)

static uint8_t g_dvp_stream_jpeg_static_raw_buf[DVP_STREAM_JPEG_STATIC_RAW_BUFFER_COUNT]
                                                 [DVP_STREAM_JPEG_STATIC_RAW_SLOT_SIZE]
    __attribute__((section(".noinit"), aligned(32)));
#endif
#endif

/**
 * @brief 将 lisa_camera 像素格式转换为 DVP 输入格式
 */
static inline lisa_dvp_input_format_t convert_to_dvp_pixel_format(lisa_camera_pixel_format_t format)
{
    switch (format) {
    case LISA_CAMERA_PIXFMT_GRAY:
        return LISA_DVP_INPUT_FORM_LUMINA_8BIT;
    case LISA_CAMERA_PIXFMT_RGB565:
    case LISA_CAMERA_PIXFMT_YUV422:
    default:
        return LISA_DVP_INPUT_FORM_YUV422_Y0CBY1CR;
    }
}

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
typedef enum {
    DVP_STREAM_MSG_SLICE = 0,
    DVP_STREAM_MSG_STOP,
} dvp_stream_msg_type_t;

typedef struct {
    dvp_stream_msg_type_t type;
    uint8_t *buf;
    uint16_t start_row;
    uint16_t rows;
    uint32_t len;
    uint32_t frame_id;
    uint8_t last;
} dvp_stream_msg_t;
#endif

/* DVP 驱动上下文结构体 */
typedef struct {
    lisa_device_t *dvp_dev;                              /* DVP 设备句柄 */
    uint8_t gpdma_ch;                                    /* DMA 通道 */
    lisa_camera_frame_callback_t callback;               /* 帧完成回调 */
    lisa_camera_get_free_fb_t get_free_fb;               /* 获取空闲帧回调 */
    lisa_camera_get_free_fb_from_isr_t get_free_fb_isr;  /* 获取空闲帧回调(ISR) */
    void *user_data;                                     /* 用户数据 */
    volatile uint8_t stop_flag;                          /* 停止标志 */
    lisa_camera_fb_t *ping_fb;                           /* Ping 缓冲区 */
    lisa_camera_fb_t *pong_fb;                           /* Pong 缓冲区 */
    lisa_camera_fb_t *current_fb;                        /* 当前帧缓冲区 */
#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
    uint16_t width;
    uint16_t height;
    uint32_t stride;
    uint8_t stream_jpeg_enable;
    uint16_t stream_slice_count;
    uint8_t stream_raw_buffer_count;
    uint8_t stream_input_format;
    uint16_t stream_slice_rows;
    uint32_t stream_slice_len;
    uint32_t stream_output_max_size;
    uint8_t *stream_raw_buf[DVP_STREAM_JPEG_RAW_BUFFER_MAX];
    uint8_t stream_raw_buf_static[DVP_STREAM_JPEG_RAW_BUFFER_MAX];
    QueueHandle_t stream_free_q;
    QueueHandle_t stream_ready_q;
    TaskHandle_t stream_task;
    lisa_jpeg_encoder_t stream_jpeg;
    volatile uint8_t stream_worker_stop;
    volatile uint8_t stream_abort_pending;
    volatile uint32_t stream_abort_frame_id;
    uint8_t *stream_dma_buf;
    uint16_t stream_dma_start_row;
    uint16_t stream_dma_rows;
    uint32_t stream_frame_id;
    lisa_camera_fb_t *stream_out_fb;
#endif
} camera_bus_dvp_priv_t;

static camera_bus_dvp_priv_t camera_bus_dvp_priv = {
    .dvp_dev = NULL,
    .gpdma_ch = 0,
    .callback = NULL,
    .get_free_fb = NULL,
    .get_free_fb_isr = NULL,
    .user_data = NULL,
    .stop_flag = 1,
#ifdef DVP_USE_PINGPONG_DMA
    .ping_fb = NULL,
    .pong_fb = NULL,
#else
    .current_fb = NULL,
#endif
};

static void camera_bus_dvp_release_fb(camera_bus_dvp_priv_t *priv, lisa_camera_fb_t *fb)
{
    if ((priv == NULL) || (fb == NULL) || (priv->user_data == NULL)) {
        return;
    }

    lisa_camera_release_fb((lisa_device_t *)priv->user_data, fb);
}

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
static uint16_t camera_bus_dvp_align_up_u16(uint16_t value, uint16_t align)
{
    return (uint16_t)(((uint32_t)value + align - 1U) / align * align);
}

static uint16_t camera_bus_dvp_stream_next_rows(camera_bus_dvp_priv_t *priv, uint16_t start_row)
{
    uint16_t remaining;

    if (start_row >= priv->height) {
        return 0;
    }

    remaining = priv->height - start_row;
    if (remaining > priv->stream_slice_rows) {
        return priv->stream_slice_rows;
    }

    return remaining;
}

static void camera_bus_dvp_stream_release_raw(camera_bus_dvp_priv_t *priv, uint8_t *buf)
{
    if (priv == NULL || buf == NULL || priv->stream_free_q == NULL || priv->stream_worker_stop) {
        return;
    }

    (void)xQueueSend(priv->stream_free_q, &buf, pdMS_TO_TICKS(10));
}

static void camera_bus_dvp_stream_release_output(camera_bus_dvp_priv_t *priv)
{
    if (priv != NULL && priv->stream_out_fb != NULL) {
        camera_bus_dvp_release_fb(priv, priv->stream_out_fb);
        priv->stream_out_fb = NULL;
    }
}

static uint8_t *camera_bus_dvp_stream_alloc_raw(camera_bus_dvp_priv_t *priv, uint8_t index)
{
    priv->stream_raw_buf_static[index] = 0U;

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_STATIC_RAW_BUFFER && \
    !CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_RAW_BUFFER_PSRAM
    if (index < DVP_STREAM_JPEG_STATIC_RAW_BUFFER_COUNT) {
        if (priv->stream_slice_len > DVP_STREAM_JPEG_STATIC_RAW_SLOT_SIZE) {
            LOGE("static SRAM raw buffer too small: index=%u need=%lu slot=%u",
                 index, (unsigned long)priv->stream_slice_len,
                 DVP_STREAM_JPEG_STATIC_RAW_SLOT_SIZE);
            return NULL;
        }

        priv->stream_raw_buf_static[index] = 1U;
        return g_dvp_stream_jpeg_static_raw_buf[index];
    }
#endif

    return (uint8_t *)heap_caps_aligned_alloc(32, priv->stream_slice_len,
                                             DVP_STREAM_JPEG_RAW_DMA_CAPS);
}

static int camera_bus_dvp_stream_begin_frame(camera_bus_dvp_priv_t *priv)
{
    int ret;

    if (priv->stream_out_fb != NULL) {
        return 0;
    }

    if (priv->get_free_fb == NULL) {
        return -1;
    }

    priv->stream_out_fb = priv->get_free_fb(priv->user_data);
    if (priv->stream_out_fb == NULL) {
        LOGW("No free JPEG output fb, drop stream frame");
        return -1;
    }

    priv->stream_out_fb->len = priv->stream_output_max_size;
    priv->stream_out_fb->width = priv->width;
    priv->stream_out_fb->height = priv->height;
    priv->stream_out_fb->format = LISA_CAMERA_PIXFMT_JPEG;

    ret = lisa_jpeg_encoder_stream_begin(&priv->stream_jpeg, priv->stream_out_fb->buf, priv->stream_out_fb->len);
    if (ret != 0) {
        LOGE("jpeg stream begin failed: %d", ret);
        camera_bus_dvp_stream_release_output(priv);
        return -1;
    }

    return 0;
}

static void camera_bus_dvp_stream_abort_frame(camera_bus_dvp_priv_t *priv)
{
    lisa_jpeg_encoder_stream_abort(&priv->stream_jpeg);
    camera_bus_dvp_stream_release_output(priv);
}

static void camera_bus_dvp_stream_task(void *arg)
{
    camera_bus_dvp_priv_t *priv = (camera_bus_dvp_priv_t *)arg;
    dvp_stream_msg_t msg;
    uint8_t frame_active = 0;
    uint8_t dropping = 0;
    uint32_t active_frame_id = 0;
    uint32_t drop_frame_id = 0;

    while (!priv->stream_worker_stop) {
        if (xQueueReceive(priv->stream_ready_q, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if (msg.type == DVP_STREAM_MSG_STOP) {
            break;
        }

        if (priv->stream_abort_pending) {
            if (frame_active) {
                camera_bus_dvp_stream_abort_frame(priv);
                frame_active = 0;
            }
            dropping = 1;
            drop_frame_id = priv->stream_abort_frame_id;
            priv->stream_abort_pending = 0;
        }

        if (dropping) {
            if (msg.frame_id == drop_frame_id) {
                camera_bus_dvp_stream_release_raw(priv, msg.buf);
                if (msg.last) {
                    dropping = 0;
                }
                continue;
            } else {
                dropping = 0;
            }
        }

        if (!frame_active) {
            if (camera_bus_dvp_stream_begin_frame(priv) != 0) {
                dropping = 1;
                drop_frame_id = msg.frame_id;
                camera_bus_dvp_stream_release_raw(priv, msg.buf);
                if (msg.last) {
                    dropping = 0;
                }
                continue;
            }
            frame_active = 1;
            active_frame_id = msg.frame_id;
        }

        if (msg.frame_id != active_frame_id) {
            camera_bus_dvp_stream_abort_frame(priv);
            frame_active = 0;
            if (camera_bus_dvp_stream_begin_frame(priv) != 0) {
                dropping = 1;
                drop_frame_id = msg.frame_id;
                camera_bus_dvp_stream_release_raw(priv, msg.buf);
                continue;
            }
            frame_active = 1;
            active_frame_id = msg.frame_id;
        }

        HAL_InvalidateDCache_by_Addr((uint32_t *)msg.buf, msg.len);
        int32_t feed_ret = lisa_jpeg_encoder_stream_feed(&priv->stream_jpeg, msg.buf, msg.start_row, msg.rows);

        if (feed_ret != 0) {
            LOGE("jpeg stream feed failed: frame=%lu row=%u rows=%u len=%lu",
                 (unsigned long)msg.frame_id, msg.start_row, msg.rows,
                 (unsigned long)msg.len);
            camera_bus_dvp_stream_abort_frame(priv);
            frame_active = 0;
            dropping = 1;
            drop_frame_id = msg.frame_id;
            camera_bus_dvp_stream_release_raw(priv, msg.buf);
            continue;
        }

        camera_bus_dvp_stream_release_raw(priv, msg.buf);

        if (msg.last) {
            uint32_t jpeg_len = priv->stream_out_fb->len;
            if (lisa_jpeg_encoder_stream_end(&priv->stream_jpeg, &jpeg_len) == 0 && jpeg_len != 0U) {
                priv->stream_out_fb->len = jpeg_len;
                priv->stream_out_fb->format = LISA_CAMERA_PIXFMT_JPEG;
                HAL_FlushDCache_by_Addr((uint32_t *)priv->stream_out_fb->buf, jpeg_len);
                if (priv->callback) {
                    priv->callback(priv->stream_out_fb, priv->user_data);
                    priv->stream_out_fb = NULL;
                } else {
                    camera_bus_dvp_stream_release_output(priv);
                }
            } else {
                LOGE("jpeg stream end failed");
                camera_bus_dvp_stream_release_output(priv);
            }
            frame_active = 0;
        }
    }

    if (frame_active) {
        camera_bus_dvp_stream_abort_frame(priv);
    }
    if (priv->stream_jpeg.initialized) {
        (void)lisa_jpeg_encoder_deinit(&priv->stream_jpeg);
    }
    priv->stream_task = NULL;
    vTaskDelete(NULL);
}

static void camera_bus_dvp_stream_cleanup(camera_bus_dvp_priv_t *priv)
{
    uint8_t i;

    if (priv->stream_task != NULL) {
        dvp_stream_msg_t stop_msg = {
            .type = DVP_STREAM_MSG_STOP,
        };
        priv->stream_worker_stop = 1;
        (void)xQueueSend(priv->stream_ready_q, &stop_msg, pdMS_TO_TICKS(10));
        for (i = 0; i < 150U && priv->stream_task != NULL; i++) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (priv->stream_task != NULL) {
            LOGW("stream jpeg task did not exit before cleanup");
            return;
        }
    }

    if (priv->stream_jpeg.initialized) {
        (void)lisa_jpeg_encoder_deinit(&priv->stream_jpeg);
    }

    if (priv->stream_ready_q != NULL) {
        vQueueDelete(priv->stream_ready_q);
        priv->stream_ready_q = NULL;
    }
    if (priv->stream_free_q != NULL) {
        vQueueDelete(priv->stream_free_q);
        priv->stream_free_q = NULL;
    }

    for (i = 0; i < DVP_STREAM_JPEG_RAW_BUFFER_MAX; i++) {
        if (priv->stream_raw_buf[i] != NULL) {
            if (!priv->stream_raw_buf_static[i]) {
                heap_caps_free(priv->stream_raw_buf[i]);
            }
            priv->stream_raw_buf[i] = NULL;
        }
        priv->stream_raw_buf_static[i] = 0U;
    }

    priv->stream_dma_buf = NULL;
    priv->stream_dma_start_row = 0;
    priv->stream_dma_rows = 0;
    priv->stream_frame_id = 0;
    priv->stream_abort_pending = 0;
    priv->stream_abort_frame_id = 0;
    camera_bus_dvp_stream_release_output(priv);
}

static int camera_bus_dvp_stream_prepare(camera_bus_dvp_priv_t *priv)
{
    lisa_jpeg_encoder_cfg_t jpeg_cfg;
    uint8_t i;

    priv->stream_free_q = xQueueCreate(priv->stream_raw_buffer_count, sizeof(uint8_t *));
    priv->stream_ready_q = xQueueCreate(priv->stream_raw_buffer_count, sizeof(dvp_stream_msg_t));
    if (priv->stream_free_q == NULL || priv->stream_ready_q == NULL) {
        LOGE("create stream queues failed");
        goto fail;
    }

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_RAW_BUFFER_PSRAM
    LOGI("DVP stream raw DMA buffers use PSRAM heap: count=%u size=%lu total=%lu largest=%lu",
         priv->stream_raw_buffer_count, (unsigned long)priv->stream_slice_len,
         (unsigned long)heap_caps_get_free_size(DVP_STREAM_JPEG_RAW_DMA_CAPS),
         (unsigned long)heap_caps_get_largest_free_block(DVP_STREAM_JPEG_RAW_DMA_CAPS));
#elif CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_STATIC_RAW_BUFFER
    LOGI("DVP stream raw DMA buffers use static SRAM first: count=%u size=%lu static_count=%u static_slot=%u total=%lu largest=%lu",
         priv->stream_raw_buffer_count, (unsigned long)priv->stream_slice_len,
         DVP_STREAM_JPEG_STATIC_RAW_BUFFER_COUNT, DVP_STREAM_JPEG_STATIC_RAW_SLOT_SIZE,
         (unsigned long)heap_caps_get_free_size(DVP_STREAM_JPEG_RAW_DMA_CAPS),
         (unsigned long)heap_caps_get_largest_free_block(DVP_STREAM_JPEG_RAW_DMA_CAPS));
#else
    LOGI("DVP stream raw DMA buffers use SRAM heap: count=%u size=%lu total=%lu largest=%lu",
         priv->stream_raw_buffer_count, (unsigned long)priv->stream_slice_len,
         (unsigned long)heap_caps_get_free_size(DVP_STREAM_JPEG_RAW_DMA_CAPS),
         (unsigned long)heap_caps_get_largest_free_block(DVP_STREAM_JPEG_RAW_DMA_CAPS));
#endif

    for (i = 0; i < priv->stream_raw_buffer_count; i++) {
        priv->stream_raw_buf[i] = camera_bus_dvp_stream_alloc_raw(priv, i);
        if (priv->stream_raw_buf[i] == NULL) {
            LOGE("alloc %s stream raw buffer failed: index=%u size=%lu largest=%lu",
                 DVP_STREAM_JPEG_RAW_DMA_SOURCE,
                 i, (unsigned long)priv->stream_slice_len,
                 (unsigned long)heap_caps_get_largest_free_block(DVP_STREAM_JPEG_RAW_DMA_CAPS));
            goto fail;
        }
        LOGI("DVP stream raw buffer[%u]=%p size=%lu source=%s",
             i, priv->stream_raw_buf[i], (unsigned long)priv->stream_slice_len,
             priv->stream_raw_buf_static[i] ? "static_sram" : DVP_STREAM_JPEG_RAW_DMA_SOURCE);
        if (xQueueSend(priv->stream_free_q, &priv->stream_raw_buf[i], 0) != pdTRUE) {
            goto fail;
        }
    }

    memset(&jpeg_cfg, 0, sizeof(jpeg_cfg));
    jpeg_cfg.width = priv->width;
    jpeg_cfg.height = priv->height;
    jpeg_cfg.input_format = priv->stream_input_format;
    jpeg_cfg.quality = CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_QUALITY;
    if (lisa_jpeg_encoder_stream_init(&priv->stream_jpeg, &jpeg_cfg, priv->stream_slice_rows) != 0) {
        LOGE("jpeg stream init failed");
        goto fail;
    }

    priv->stream_worker_stop = 0;
    if (xTaskCreate(camera_bus_dvp_stream_task, "dvp_jpeg",
                    CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_TASK_STACK,
                    priv, CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_TASK_PRIORITY,
                    &priv->stream_task) != pdPASS) {
        LOGE("create stream jpeg task failed");
        goto fail;
    }

    return 0;

fail:
    camera_bus_dvp_stream_cleanup(priv);
    return -1;
}

static int camera_bus_dvp_stream_start(camera_bus_dvp_priv_t *priv)
{
    int ret;
    uint8_t *first_buf = NULL;

    ret = camera_bus_dvp_stream_prepare(priv);
    if (ret != 0) {
        return ret;
    }

    if (xQueueReceive(priv->stream_free_q, &first_buf, 0) != pdTRUE || first_buf == NULL) {
        LOGE("no stream raw buffer for first DMA slice");
        camera_bus_dvp_stream_cleanup(priv);
        return -1;
    }

    priv->stream_dma_buf = first_buf;
    priv->stream_dma_start_row = 0;
    priv->stream_dma_rows = camera_bus_dvp_stream_next_rows(priv, 0);
    priv->stream_frame_id = 0;
    priv->stream_abort_pending = 0;
    priv->stream_abort_frame_id = 0;

    ret = lisa_dvp_start(priv->dvp_dev, first_buf, (uint32_t)priv->stream_dma_rows * priv->stride);
    if (ret != 0) {
        LOGE("lisa_dvp_start stream failed %d", ret);
        camera_bus_dvp_stream_release_raw(priv, first_buf);
        camera_bus_dvp_stream_cleanup(priv);
        return -1;
    }

    LOGI("DVP stream JPEG capture started: %ux%u slice_rows=%u raw_buf=%u out_max=%lu",
         priv->width, priv->height, priv->stream_slice_rows,
         priv->stream_raw_buffer_count, priv->stream_output_max_size);
    return 0;
}

static void camera_bus_dvp_stream_handle_done(camera_bus_dvp_priv_t *priv)
{
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;
    uint8_t *done_buf = priv->stream_dma_buf;
    uint8_t *next_buf = NULL;
    uint16_t start_row = priv->stream_dma_start_row;
    uint16_t rows = priv->stream_dma_rows;
    uint16_t next_row = start_row + rows;
    uint8_t last = (next_row >= priv->height) ? 1U : 0U;
    uint32_t frame_id = priv->stream_frame_id;
    uint32_t done_len = (uint32_t)rows * priv->stride;
    dvp_stream_msg_t msg = {
        .type = DVP_STREAM_MSG_SLICE,
        .buf = done_buf,
        .start_row = start_row,
        .rows = rows,
        .len = done_len,
        .frame_id = frame_id,
        .last = last,
    };

    if (done_buf == NULL || rows == 0U) {
        return;
    }

    if (xQueueReceiveFromISR(priv->stream_free_q, &next_buf, &xHigherPriorityTaskWoken) != pdTRUE ||
        next_buf == NULL) {
        priv->stream_abort_pending = 1;
        priv->stream_abort_frame_id = frame_id;
        next_buf = done_buf;
    } else if (xQueueSendFromISR(priv->stream_ready_q, &msg, &xHigherPriorityTaskWoken) != pdTRUE) {
        priv->stream_abort_pending = 1;
        priv->stream_abort_frame_id = frame_id;
        (void)xQueueSendFromISR(priv->stream_free_q, &next_buf, &xHigherPriorityTaskWoken);
        next_buf = done_buf;
    }

    if (last) {
        priv->stream_frame_id++;
        priv->stream_dma_start_row = 0;
    } else {
        priv->stream_dma_start_row = next_row;
    }

    priv->stream_dma_rows = camera_bus_dvp_stream_next_rows(priv, priv->stream_dma_start_row);
    priv->stream_dma_buf = next_buf;

    if (priv->stream_dma_rows != 0U) {
        (void)lisa_dvp_reload(priv->dvp_dev, next_buf, (uint32_t)priv->stream_dma_rows * priv->stride);
    }

    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}
#endif

static void dvp_event_callback(lisa_dvp_event_t event, void *user_data)
{
    camera_bus_dvp_priv_t *priv = (camera_bus_dvp_priv_t *)user_data;
    if (priv->stop_flag) {
        return;
    }

    LOGD("%s: event:%d", __func__, event);
#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
    if (priv->stream_jpeg_enable) {
        if (event & LISA_DVP_EVENT_DONE) {
            camera_bus_dvp_stream_handle_done(priv);
        }
        return;
    }
#endif

    lisa_camera_fb_t *completed_fb = NULL;
    lisa_camera_fb_t *next_fb = NULL;

    if (event & LISA_DVP_EVENT_PING_DONE) {
        /* Ping 块完成 */
        completed_fb = priv->ping_fb;

        /* 通过回调获取新的帧缓冲区替换 Ping */
        if (priv->get_free_fb_isr) {
            next_fb = priv->get_free_fb_isr(priv->user_data);
            if (next_fb) {
                /* 有空闲缓冲区,使用新缓冲区替换 Ping */
                priv->ping_fb = next_fb;
                /* 重新加载 Ping 缓冲区 */
                lisa_dvp_reload_pingpong(priv->dvp_dev, next_fb->buf);
            } else {
                /* 没有空闲缓冲区,复用当前 Ping 缓冲区继续接收,丢弃本帧数据 */
                LOGW("No free fb for ping reload, reuse current buffer and drop frame");
                completed_fb = NULL;  /* 不通知上层,丢弃本帧 */
            }
        }
    } else if (event & LISA_DVP_EVENT_PONG_DONE) {
        /* Pong 块完成 */
        completed_fb = priv->pong_fb;

        /* 通过回调获取新的帧缓冲区替换 Pong */
        if (priv->get_free_fb_isr) {
            next_fb = priv->get_free_fb_isr(priv->user_data);
            if (next_fb) {
                /* 有空闲缓冲区,使用新缓冲区替换 Pong */
                priv->pong_fb = next_fb;
                /* 重新加载 Pong 缓冲区 */
                lisa_dvp_reload_pingpong(priv->dvp_dev, next_fb->buf);
            } else {
                /* 没有空闲缓冲区,复用当前 Pong 缓冲区继续接收,丢弃本帧数据 */
                LOGW("No free fb for pong reload, reuse current buffer and drop frame");
                completed_fb = NULL;  /* 不通知上层,丢弃本帧 */
            }
        }
    }
    else if (event & LISA_DVP_EVENT_DONE) {
        /* 普通传输完成 */
        completed_fb = priv->current_fb;

        /* 通过回调获取下一个空闲帧缓冲区并继续接收 */
        if (priv->get_free_fb_isr) {
            next_fb = priv->get_free_fb_isr(priv->user_data);
            if (next_fb) {
                /* 有空闲缓冲区,使用新缓冲区继续接收 */
                priv->current_fb = next_fb;
                lisa_dvp_reload(priv->dvp_dev, priv->current_fb->buf, priv->current_fb->len);
            } else {
                /* 没有空闲缓冲区,复用当前缓冲区继续接收,丢弃本帧数据 */
                LOGW("No free frame buffer available, reuse current buffer and drop frame");
                lisa_dvp_reload(priv->dvp_dev, priv->current_fb->buf, priv->current_fb->len);
                completed_fb = NULL;  /* 不通知上层,丢弃本帧 */
            }
        }
    }

    /* 通知上层帧已完成 (仅当成功获取到新缓冲区时才交付数据) */
    if (completed_fb && priv->callback) {
        priv->callback(completed_fb, priv->user_data);
    }
}

static int lisa_camera_bus_dvp_init(lisa_device_t *dev, const lisa_camera_bus_config_t *bus_config)
{
    int32_t ret = 0;
    const lisa_camera_bus_dvp_config_t *dvp_config = &bus_config->config.dvp;
    camera_bus_dvp_priv_t *priv = (camera_bus_dvp_priv_t *)dev->priv_data;

    priv->gpdma_ch = bus_config->dma_channel;
    priv->dvp_dev = dvp_config->dvp_dev;
#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
    priv->width = bus_config->width;
    priv->height = bus_config->height;
    priv->stride = (uint32_t)bus_config->width * 2U;
    priv->stream_jpeg_enable = dvp_config->stream_jpeg_enable ? 1U : 0U;
    if (priv->stream_jpeg_enable) {
        uint16_t slice_count = dvp_config->stream_jpeg_slice_count;
        uint8_t raw_buffer_count = dvp_config->stream_jpeg_raw_buffer_count;
        uint16_t base_rows;

        if (bus_config->pixel_format == LISA_CAMERA_PIXFMT_YUV422) {
            priv->stream_input_format = LISA_JPEG_PIXEL_FORMAT_YUV422;
        } else if (bus_config->pixel_format == LISA_CAMERA_PIXFMT_RGB565) {
            priv->stream_input_format = LISA_JPEG_PIXEL_FORMAT_RGB565;
        } else {
            LOGE("DVP stream JPEG requires RGB565/YUV422 sensor input, got %d", bus_config->pixel_format);
            return -1;
        }
        if (bus_config->width == 0U || bus_config->height == 0U) {
            return -1;
        }

        if (slice_count == 0U) {
            slice_count = CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_SLICE_COUNT;
        }
        if (slice_count == 0U) {
            slice_count = 1U;
        }

        base_rows = (uint16_t)(((uint32_t)bus_config->height + slice_count - 1U) / slice_count);
        priv->stream_slice_rows = camera_bus_dvp_align_up_u16(base_rows, DVP_STREAM_JPEG_MCU_ROWS);
        if (priv->stream_slice_rows == 0U || priv->stream_slice_rows > bus_config->height) {
            priv->stream_slice_rows = camera_bus_dvp_align_up_u16(bus_config->height, DVP_STREAM_JPEG_MCU_ROWS);
            if (priv->stream_slice_rows > bus_config->height) {
                priv->stream_slice_rows = bus_config->height;
            }
        }

        raw_buffer_count = (raw_buffer_count == 0U) ?
                           CONFIG_LISA_CAMERA_DVP_STREAM_JPEG_RAW_BUFFER_COUNT :
                           raw_buffer_count;
        if (raw_buffer_count < 2U) {
            raw_buffer_count = 2U;
        }
        if (raw_buffer_count > DVP_STREAM_JPEG_RAW_BUFFER_MAX) {
            raw_buffer_count = DVP_STREAM_JPEG_RAW_BUFFER_MAX;
        }
        priv->stream_raw_buffer_count = raw_buffer_count;
        priv->stream_slice_count = slice_count;
        priv->stream_slice_len = (uint32_t)priv->stream_slice_rows * priv->stride;
        priv->stream_output_max_size = dvp_stream_jpeg_output_max_size(bus_config);
    }
#endif

    lisa_dvp_config_t dvp_cfg = {
        .dvp_hal_config = {
            .frame_width    = bus_config->width,
            .frame_height   = bus_config->height,
            .pixel_offset   = dvp_config->pixel_offset,
            .line_offset    = dvp_config->line_offset,
            .input_format   = convert_to_dvp_pixel_format(bus_config->pixel_format),
            .pclk_polarity  = (dvp_config->pclk_polarity == 1) ? LISA_DVP_POL_RISING : LISA_DVP_POL_FALLING,
            .vsync_polarity = (dvp_config->vsync_polarity == 1) ? LISA_DVP_POL_RISING : LISA_DVP_POL_FALLING,
            .hsync_polarity = (dvp_config->hsync_polarity == 1) ? LISA_DVP_POL_RISING : LISA_DVP_POL_FALLING,
            .data_align     = (dvp_config->data_align == 1) ? LISA_DVP_DATA_ALIGN_LEFT : LISA_DVP_DATA_ALIGN_RIGHT,
        },
        .gpdma_ch = bus_config->dma_channel,
    };

    ret = lisa_dvp_setup(priv->dvp_dev, &dvp_cfg, dvp_event_callback, priv);
    if (ret != 0) {
        LOGE("lisa_dvp_setup failed %d", ret);
        return -1;
    }

    ret = lisa_dvp_enable_clockout(priv->dvp_dev, dvp_config->dvp_freq);
    if (ret != 0) {
        LOGE("lisa_dvp_enable_clockout failed %d", ret);
        return -1;
    }

    return 0;
}

static int lisa_camera_bus_dvp_start_capture(lisa_device_t *dev, lisa_camera_frame_callback_t callback,
                                              lisa_camera_get_free_fb_t get_free_fb,
                                              lisa_camera_get_free_fb_from_isr_t get_free_fb_from_isr,
                                              void *data)
{
    int32_t ret = 0;
    camera_bus_dvp_priv_t *priv = (camera_bus_dvp_priv_t *)dev->priv_data;

    if (!priv->stop_flag) {
        LOGW("camera dvp already start.");
        return 0;
    }

    /* 保存回调函数 */
    priv->callback = callback;
    priv->get_free_fb = get_free_fb;
    priv->get_free_fb_isr = get_free_fb_from_isr;
    priv->user_data = data;

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
    if (priv->stream_jpeg_enable) {
        priv->stop_flag = 0;
        ret = camera_bus_dvp_stream_start(priv);
        if (ret != 0) {
            priv->stop_flag = 1;
            return -1;
        }
        return 0;
    }
#endif

#ifdef DVP_USE_PINGPONG_DMA
    /* PingPong 模式：通过回调获取两个缓冲区 */
    priv->ping_fb = get_free_fb ? get_free_fb(data) : NULL;
    if (!priv->ping_fb) {
        LOGE("No free frame buffer for ping");
        return -1;
    }

    priv->pong_fb = get_free_fb ? get_free_fb(data) : NULL;
    if (!priv->pong_fb) {
        LOGE("No free frame buffer for pong");
        camera_bus_dvp_release_fb(priv, priv->ping_fb);
        priv->ping_fb = NULL;
        return -1;
    }

    priv->stop_flag = 0;

    /* 启动 PingPong DVP 传输 */
    ret = lisa_dvp_start_pingpong(priv->dvp_dev, priv->ping_fb->buf, priv->pong_fb->buf, priv->ping_fb->len);
    if (ret != 0) {
        LOGE("lisa_dvp_start_pingpong failed %d", ret);
        priv->stop_flag = 1;
        return -1;
    }

    LOGI("DVP PingPong capture started");
#else
    /* 普通模式：通过回调获取一个缓冲区 */
    priv->current_fb = get_free_fb ? get_free_fb(data) : NULL;
    if (!priv->current_fb) {
        LOGE("No free frame buffer available");
        return -1;
    }

    priv->stop_flag = 0;

    /* 启动普通 DVP 传输 */
    ret = lisa_dvp_start(priv->dvp_dev, priv->current_fb->buf, priv->current_fb->len);
    if (ret != 0) {
        LOGE("lisa_dvp_start failed %d", ret);
        priv->stop_flag = 1;
        return -1;
    }

    LOGI("DVP Normal capture started");
#endif

    return 0;
}

static int lisa_camera_bus_dvp_stop_capture(lisa_device_t *dev)
{
    camera_bus_dvp_priv_t *priv = (camera_bus_dvp_priv_t *)dev->priv_data;

    if (priv->stop_flag) {
        LOGW("camera dvp already stop.");
        return 0;
    }
    priv->stop_flag = 1;

    lisa_dvp_stop(priv->dvp_dev);

#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
    if (priv->stream_jpeg_enable) {
        camera_bus_dvp_stream_cleanup(priv);
        LOGI("DVP stream JPEG capture stopped");
        return 0;
    }
#endif

#ifdef DVP_USE_PINGPONG_DMA
    /* 释放 Ping 缓冲区 */
    if (priv->ping_fb != NULL) {
        camera_bus_dvp_release_fb(priv, priv->ping_fb);
        priv->ping_fb = NULL;
    }

    /* 释放 Pong 缓冲区 */
    if (priv->pong_fb != NULL) {
        camera_bus_dvp_release_fb(priv, priv->pong_fb);
        priv->pong_fb = NULL;
    }

    LOGI("DVP PingPong capture stopped");
#else
    /* 释放当前帧缓冲区 */
    if (priv->current_fb != NULL) {
        camera_bus_dvp_release_fb(priv, priv->current_fb);
        priv->current_fb = NULL;
    }

    LOGI("DVP Normal capture stopped");
#endif

    return 0;
}

const lisa_camera_bus_if_t lisa_camera_bus_dvp_if = {
    .init = lisa_camera_bus_dvp_init,
    .start_capture = lisa_camera_bus_dvp_start_capture,
    .stop_capture  = lisa_camera_bus_dvp_stop_capture,
};

static int camera_bus_dvp_init(void)
{
    return 0;
}
LISA_DEVICE_REGISTER(camera_bus, &lisa_camera_bus_dvp_if, &camera_bus_dvp_priv, NULL, camera_bus_dvp_init, LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_HIGH);
