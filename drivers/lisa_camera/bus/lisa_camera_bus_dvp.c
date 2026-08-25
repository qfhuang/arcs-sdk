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
#include "nmsis_core.h"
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

/* 4 块对高分辨率不够用：1280x960 按 16 行/片切成 60 片，编码器一旦有抖动，
 * 空闲队列就会在中断里耗尽，而耗尽分支会把"刚填满、正被编码器读取"的那块直接
 * 拿去接收下一片（见 camera_bus_dvp_stream_handle_done），产出撕裂的图像。
 * 放宽到 8 让缓冲能吸收抖动；实际用几块由调用方的
 * bus_config.config.dvp.stream_jpeg_raw_buffer_count 决定。 */
#define DVP_STREAM_JPEG_RAW_BUFFER_MAX 8

/* 分片裸缓冲的 DMA 对齐要求。堆路径用 heap_caps_aligned_alloc() 保证，外部缓冲
 * 路径靠 init 时校验基址——分片偏移虽按本值取整，但基址不对齐则每一片都不对齐。 */
#define DVP_STREAM_JPEG_RAW_DMA_ALIGN 32U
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
    void (*stream_slice_cb)(const uint8_t *, uint16_t, uint16_t, uint16_t, void *);
    void *stream_slice_user;
    uint32_t stream_raw_ext_addr;
    uint32_t stream_raw_ext_size;
    uint16_t stream_skip_frames;
    volatile uint32_t stream_starve;       /* 诊断：空闲队列耗尽次数（会导致覆写） */
    /* 诊断：相邻两次分片完成中断的间隔统计，单位 CPU 周期（CSR_MCYCLE，自由
     * 运行，读一次几个周期）。tick 只有 1ms 分辨率，而理论间隔约 1.7ms，太粗。
     * 用于区分"采集本身慢"和"偶尔错过一帧要等下一轮"。 */
    volatile uint32_t stream_last_us;
    volatile uint32_t stream_gap_min;
    volatile uint32_t stream_gap_max;
    volatile uint32_t stream_gap_sum;
    volatile uint32_t stream_gap_cnt;
    volatile uint32_t stream_slice_done;   /* 诊断：分片 DMA 完成次数 */
    volatile uint32_t stream_frame_done;   /* 诊断：整帧完成次数 */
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

    if (priv->stream_raw_ext_addr != 0U) {
        /* 外部指定的连续区域，按索引等分。不做 cache 维护：这条路径的用途就是
         * 放在不经 D-Cache 的片上内存上（见 stream_raw_buffer_addr 的说明）。 */
        uint32_t slot = ((priv->stream_slice_len + DVP_STREAM_JPEG_RAW_DMA_ALIGN - 1U) /
                         DVP_STREAM_JPEG_RAW_DMA_ALIGN) * DVP_STREAM_JPEG_RAW_DMA_ALIGN;

        if ((uint32_t)(index + 1U) * slot > priv->stream_raw_ext_size) {
            LOGE("ext raw buffer too small: need=%lu have=%lu",
                 (unsigned long)((uint32_t)(index + 1U) * slot),
                 (unsigned long)priv->stream_raw_ext_size);
            return NULL;
        }
        return (uint8_t *)(priv->stream_raw_ext_addr + (uint32_t)index * slot);
    }

    {
        uint8_t *p = (uint8_t *)heap_caps_aligned_alloc(DVP_STREAM_JPEG_RAW_DMA_ALIGN, priv->stream_slice_len,
                                                       DVP_STREAM_JPEG_RAW_DMA_CAPS);

        /* 丢弃这块地址上可能残留的脏 cache 行。缓冲来自堆，上一个使用者写过的
         * 脏行若在 DVP 用 DMA 写入之后才被回写，就会用陈旧数据覆盖掉刚采集的
         * 像素——PSRAM 上尤其明显，成图表现为几段来自不同帧的画面拼接。 */
        if (p != NULL) {
            HAL_InvalidateDCache_by_Addr((uint32_t *)p, priv->stream_slice_len);
        }
        return p;
    }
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
        /* portMAX_DELAY：停止时由 camera_bus_dvp_stream_cleanup() 投递
         * DVP_STREAM_MSG_STOP 唤醒，不会因无限等待而无法退出。
         * 曾改成 20ms 超时，是为了让本循环能周期性调用 kick() 续跑帧边界暂停后的
         * DMA；暂停机制已移除，这个超时随之失去意义。 */
        if (xQueueReceive(priv->stream_ready_q, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if (msg.type == DVP_STREAM_MSG_STOP) {
            break;
        }

        /* 跳帧：只归还缓冲，不编码也不回调。放在 abort 判断之前——跳过的帧
         * 本来就不产出，没有需要中止的在途帧。 */
        if (msg.frame_id < (uint32_t)priv->stream_skip_frames) {
            camera_bus_dvp_stream_release_raw(priv, msg.buf);
            continue;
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

        /* 分片旁路：在同一份已 invalidate 的数据上顺带给调用方一次机会，
         * 省掉再解一次 JPEG 或另开一路 DMA。 */
        if (priv->stream_slice_cb != NULL) {
            priv->stream_slice_cb(msg.buf, msg.start_row, msg.rows, priv->width,
                                  priv->stream_slice_user);
        }

        int32_t feed_ret = lisa_jpeg_encoder_stream_feed(&priv->stream_jpeg, msg.buf, msg.start_row, msg.rows);

        /* 读完立刻丢弃该块的 cache 行：它马上会被归还到空闲队列供 DVP 再次 DMA
         * 写入，残留的行若在那之后被回写就会覆盖新采集的像素。放在任务上下文做，
         * 中断里做同样的事会拖垮 DMA 时序。 */
        HAL_InvalidateDCache_by_Addr((uint32_t *)msg.buf, msg.len);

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
    /* 诊断：一行汇总本次流式会话的 DMA 进展。串口日志在本工程会被并发撕裂，
     * 分散的多行日志不可靠，这里用单行承载判据。slices=0 表示分片 DMA 从未
     * 完成过一次，问题在 DVP 到目标内存的通路上；slices>0 而 frames=0 表示
     * 分片在跑但整帧never收尾。 */
    /* 极短一行：串口日志会被并发输出撕碎，长行必丢。
     * starve = 空闲队列耗尽次数，每次都意味着正被编码器读取的缓冲被覆写。 */
    LOGI("PTX %u/%u", (unsigned int)priv->stream_starve,
         (unsigned int)priv->stream_slice_done);
    /* 分片间隔统计：min/avg/max，单位千周期(kcyc)。理论间隔 = 16 行 x HTS / PCLK；
     * 均值接近理论值说明采集顺畅，max 达到一个 sensor 帧周期说明错过后在等下一轮。 */
    LOGI("PTG %u %u %u",
         (unsigned int)(priv->stream_gap_min / 1000U),
         (unsigned int)(priv->stream_gap_cnt ? (priv->stream_gap_sum / priv->stream_gap_cnt) / 1000U : 0U),
         (unsigned int)(priv->stream_gap_max / 1000U));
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
            if (!priv->stream_raw_buf_static[i] && priv->stream_raw_ext_addr == 0U) {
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
    priv->stream_slice_done = 0;
    priv->stream_frame_done = 0;
    priv->stream_starve = 0;
    priv->stream_last_us = 0;
    priv->stream_gap_min = 0;
    priv->stream_gap_max = 0;
    priv->stream_gap_sum = 0;
    priv->stream_gap_cnt = 0;
    priv->stream_abort_pending = 0;
    priv->stream_abort_frame_id = 0;

    HAL_InvalidateDCache_by_Addr((uint32_t *)first_buf,
                                 (uint32_t)priv->stream_dma_rows * priv->stride);
    ret = lisa_dvp_start(priv->dvp_dev, first_buf, (uint32_t)priv->stream_dma_rows * priv->stride);
    if (ret != 0) {
        LOGE("lisa_dvp_start stream failed %d", ret);
        camera_bus_dvp_stream_release_raw(priv, first_buf);
        camera_bus_dvp_stream_cleanup(priv);
        return -1;
    }

    LOGI("PTB %u", priv->stream_raw_buffer_count);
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
    uint8_t starved = 0U;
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

    /* ===== 有时限的部分：尽快把 DMA 重新挂上 =====
     * 本函数里唯一赶时间的动作就是 lisa_dvp_reload()。DVP 硬件不会因为 GPDMA
     * 没挂好而停下，重挂之前它一直在往 FIFO 写；FIFO 装不下就丢字节，软件行计数
     * 随之落后于 sensor，欠账攒够一个分片就凑不满，只能等下一帧补齐——那一片于是
     * 横跨两帧，而编码器只校验 start_row 连续、查不出内容跨帧，照常产出一张结构完整
     * 但带接缝的 JPEG（2026-08-25 板上实测：分片间隔最大值多出一整个帧周期）。
     * 因此下面只做"决定目标缓冲 + 算行数 + 重挂"，计数、间隔统计、投递 ready 队列
     * 全部挪到重挂之后。 */
    if (xQueueReceiveFromISR(priv->stream_free_q, &next_buf, &xHigherPriorityTaskWoken) != pdTRUE ||
        next_buf == NULL) {
        /* 没有空闲缓冲：复用刚完成的这块继续接收，本帧作废。msg 不投递。 */
        priv->stream_starve++;
        priv->stream_abort_pending = 1;
        priv->stream_abort_frame_id = frame_id;
        next_buf = done_buf;
        starved = 1U;
    }

    if (last) {
        priv->stream_frame_id++;
        priv->stream_dma_start_row = 0;
    } else {
        priv->stream_dma_start_row = next_row;
    }

    priv->stream_dma_rows = camera_bus_dvp_stream_next_rows(priv, priv->stream_dma_start_row);
    priv->stream_dma_buf = next_buf;

    /* 帧边界不暂停 DMA，直接续跑下一帧。
     *
     * 曾经在这里暂停、改由流式任务的 kick() 重启，本意是防止帧间分片重叠导致覆写。
     * 但那个假设是错的：撕裂的真因是 cache 一致性（分片缓冲在 PSRAM 上脏行回写覆盖
     * DMA 数据），改用 APRAM 后才消失，暂停逻辑当时没起任何作用。
     * 而暂停本身有害——它只停 GPDMA，DVP 硬件仍在持续往 FIFO 写：等任务调度到 kick
     * 的毫秒级空窗里数据不断积压（约 2.4 行/ms），FIFO 装不下就丢，导致下一帧整体
     * 偏移，最后一片跨进再下一帧，成像表现为"底部几行是下一帧的顶部几行"
     * （2026-08-24 板上实测）。 */
    if (priv->stream_dma_rows != 0U) {
        /* 这里是中断上下文，不能做 40KB 级的 cache 维护——实测会拖垮 DMA 时序、
         * 导致整帧永远等不到（capture 返回 -7）。改在流式任务里读完分片后立刻
         * invalidate（见 stream_task 中 feed 之后），那时同样能保证下一轮 DMA
         * 写入前该块无脏行，且不占中断时间。 */
        (void)lisa_dvp_reload(priv->dvp_dev, next_buf, (uint32_t)priv->stream_dma_rows * priv->stride);
    }

    /* ===== 以下不再有时限 ===== */
    priv->stream_slice_done++;
    if (last) {
        priv->stream_frame_done++;
    }

    {
        uint32_t now = (uint32_t)__RV_CSR_READ(CSR_MCYCLE);

        if (priv->stream_last_us != 0U) {
            uint32_t gap = now - priv->stream_last_us;

            if (priv->stream_gap_cnt == 0U || gap < priv->stream_gap_min) {
                priv->stream_gap_min = gap;
            }
            if (gap > priv->stream_gap_max) {
                priv->stream_gap_max = gap;
            }
            priv->stream_gap_sum += gap;
            priv->stream_gap_cnt++;
        }
        priv->stream_last_us = now;
    }

    if (!starved &&
        xQueueSendFromISR(priv->stream_ready_q, &msg, &xHigherPriorityTaskWoken) != pdTRUE) {
        /* ready 队列满：本帧作废。done_buf 的 msg 已经丢了，流式任务不会替我们
         * 归还它，直接还回空闲队列，否则这块缓冲永久泄漏。
         * （原实现是把 next_buf 退回队列、改用 done_buf 继续 DMA；现在 DMA 已经
         *   挂在 next_buf 上了，等价的做法就是把 done_buf 还回去。） */
        priv->stream_abort_pending = 1;
        priv->stream_abort_frame_id = frame_id;
        (void)xQueueSendFromISR(priv->stream_free_q, &done_buf, &xHigherPriorityTaskWoken);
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
    priv->stream_slice_cb = dvp_config->stream_slice_cb;
    priv->stream_slice_user = dvp_config->stream_slice_user;
    if (dvp_config->stream_raw_buffer_addr != 0U) {
        /* 外部缓冲：基址必须满足 DMA 对齐，否则 lisa_dvp_start/reload 会失败或
         * 写坏数据。分片偏移是基址加上按 ALIGN 取整的槽位，基址不对齐则每一片
         * 都不对齐，取整救不回来，因此必须在这里拒绝而不是等 DMA 出错。 */
        if ((dvp_config->stream_raw_buffer_addr % DVP_STREAM_JPEG_RAW_DMA_ALIGN) != 0U) {
            LOGE("ext raw buffer addr 0x%08lx not %u-byte aligned",
                 (unsigned long)dvp_config->stream_raw_buffer_addr,
                 (unsigned int)DVP_STREAM_JPEG_RAW_DMA_ALIGN);
            return -1;
        }
        if (dvp_config->stream_raw_buffer_size == 0U) {
            LOGE("ext raw buffer addr given but size is 0");
            return -1;
        }
    }
    priv->stream_raw_ext_addr = dvp_config->stream_raw_buffer_addr;
    priv->stream_raw_ext_size = dvp_config->stream_raw_buffer_size;
    priv->stream_skip_frames = dvp_config->stream_jpeg_skip_frames;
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

int lisa_camera_dvp_get_stream_stats(lisa_camera_dvp_stream_stats_t *out)
{
#if CONFIG_LISA_CAMERA_DVP_STREAM_JPEG
    camera_bus_dvp_priv_t *priv = &camera_bus_dvp_priv;

    if (out == NULL) {
        return -1;
    }
    out->starve     = priv->stream_starve;
    out->slice_done = priv->stream_slice_done;
    out->frame_done = priv->stream_frame_done;
    out->gap_min    = priv->stream_gap_min;
    out->gap_avg    = priv->stream_gap_cnt ? (priv->stream_gap_sum / priv->stream_gap_cnt) : 0U;
    out->gap_max    = priv->stream_gap_max;
    out->raw_bufs   = priv->stream_raw_buffer_count;
    return 0;
#else
    (void)out;
    return -1;
#endif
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
