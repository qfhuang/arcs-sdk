/*
 * LISA I2S Slave RX & TX 示例
 * 演示从模式同时发送和接收音频数据
 * 从设备需要连接到主设备，由主设备提供时钟信号
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "FreeRTOS.h"
#include "task.h"

#include "lisa_device.h"
#include "lisa_i2s.h"

#include "IOMuxManager.h"

#define TAG "main"
#include <lisa_log.h>


#if CONFIG_LISA_I2S0
#define I2S_DEVICE  "i2s0"
#endif

#if CONFIG_LISA_I2S1
#define I2S_DEVICE  "i2s1"
#endif

#define BLOCK_SIZE     1024

/* TX/RX 任务各固定执行 3 次，每次 write/read 超时 100 ms */
#define TX_RX_ROUNDS       3
#define TX_RX_TIMEOUT_MS   100
#define TASK_STACK_SIZE    4096
#define TASK_PRIORITY      (tskIDLE_PRIORITY + 1)

/* 任务完成通知位：TX 与 RX 任务各置一个 bit，主任务聚合两个 bit */
#define TX_TASK_DONE_BIT   (1UL << 0)
#define RX_TASK_DONE_BIT   (1UL << 1)
#define TASK_DONE_ALL_BITS (TX_TASK_DONE_BIT | RX_TASK_DONE_BIT)


static uint8_t tx_buffer[BLOCK_SIZE];

/* TX_DONE 回调与主任务共享：ISR 中递增，主任务等待循环中读取 */
static volatile uint32_t tx_done_count = 0;

/* 成功入队的 TX 块数：预加载阶段由主任务统计，运行阶段由 TX 任务统计 */
static volatile uint32_t tx_queued_count = 0;

/* 主任务句柄：TX/RX 任务结束后向其发送完成通知 */
static TaskHandle_t main_task_handle = NULL;

/**
 * @brief 为满足不同板型示例场景，重定向i2s设备的pinmux配置
 */
#ifdef CONFIG_BOARD_ARCS_EVB
#define I2S1_BCK    CSK_IOMUX_PAD_A, 12, 10
#define I2S1_LRCK   CSK_IOMUX_PAD_A, 13, 10
#define I2S1_DIN    CSK_IOMUX_PAD_A, 14, 10
#define I2S1_DOUT   CSK_IOMUX_PAD_A, 15, 10
void lisa_i2s1_pinmux()
{
    IOMuxManager_PinConfigure(I2S1_LRCK);   // LRCK (FS, WS)
    IOMuxManager_PinConfigure(I2S1_BCK);    // BCK
    IOMuxManager_PinConfigure(I2S1_DOUT);   // DOUT
    IOMuxManager_PinConfigure(I2S1_DIN);    // DIN
}
#endif
#ifdef CONFIG_BOARD_VENUSA_RD_EVB
#define I2S0_BCK    CSK_IOMUX_PAD_A, 4, 9
#define I2S0_LRCK   CSK_IOMUX_PAD_A, 5, 9
#define I2S0_DIN    CSK_IOMUX_PAD_A, 6, 9
#define I2S0_DOUT   CSK_IOMUX_PAD_A, 7, 9

void lisa_i2s0_pinmux()
{
    IOMuxManager_PinConfigure(I2S0_LRCK);   // LRCK (FS, WS)
    IOMuxManager_PinConfigure(I2S0_BCK);    // BCK
    IOMuxManager_PinConfigure(I2S0_DOUT);   // DOUT
    IOMuxManager_PinConfigure(I2S0_DIN);    // DIN
}
#endif


/**
 * @brief I2S事件回调函数
 * @param event 事件类型（TX完成、TX下溢、RX完成、RX溢出等）
 * @param user_data 用户数据指针
 */
static void i2s_event_callback(lisa_i2s_event_t event, void *user_data)
{
    if (event & LISA_I2S_EVENT_TX_DONE) {
        tx_done_count++;
        LISA_LOGI(TAG, "TX completed");
    }

    if (event & LISA_I2S_EVENT_TX_UNDERRUN) {
        LISA_LOGI(TAG, "TX underrun error");
    }

    if (event & LISA_I2S_EVENT_RX_DONE) {
        LISA_LOGI(TAG, "RX completed");
    }
    if (event & LISA_I2S_EVENT_RX_OVERRUN) {
        LISA_LOGI(TAG, "RX overrun error");
    }
}

/**
 * @brief 初始化发送缓冲区
 * @note 填充递增的uint8_t序列：0, 1, 2, 3, ...
 */
static void init_tx_buffer(void)
{
    for (int i = 0; i < BLOCK_SIZE; i++) {
        tx_buffer[i] = i;
    }
}

/**
 * @brief I2S 发送任务
 * @param pvParameters I2S 设备指针
 * @note 固定执行 3 次写后结束，write 返回 0 时统计入队块数
 */
static void i2s_tx_task(void *pvParameters)
{
    lisa_device_t *i2s_dev = (lisa_device_t *)pvParameters;

    /* 启动门闩：等待主任务在 TX/RX 都创建成功后放行，避免创建失败时误跑 */
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    for (int i = 0; i < TX_RX_ROUNDS; i++) {
        int ret = lisa_i2s_write(i2s_dev, (uint32_t *)tx_buffer,
                                 BLOCK_SIZE / sizeof(uint32_t), TX_RX_TIMEOUT_MS);
        if (ret < 0) {
            LISA_LOGE(TAG, "Failed to send data: %d", ret);
        } else {
            /* write 返回 0 表示入队成功，与主任务预加载阶段共享计数 */
            tx_queued_count++;
        }
    }

    /* 置 TX 完成位并自删，主任务聚合完成位后继续 */
    xTaskNotify(main_task_handle, TX_TASK_DONE_BIT, eSetBits);
    vTaskDelete(NULL);
}

/**
 * @brief I2S 接收任务
 * @param pvParameters I2S 设备指针
 * @note 固定执行 3 次读后结束，仅在缓冲区和长度有效时打印数据
 */
static void i2s_rx_task(void *pvParameters)
{
    lisa_device_t *i2s_dev = (lisa_device_t *)pvParameters;
    uint8_t *rx_buffer = NULL;
    uint32_t len = 0;

    /* 启动门闩：等待主任务在 TX/RX 都创建成功后放行，避免创建失败时误跑 */
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    for (int i = 0; i < TX_RX_ROUNDS; i++) {
        int ret = lisa_i2s_read(i2s_dev, &rx_buffer, &len, TX_RX_TIMEOUT_MS);
        if (ret < 0) {
            LISA_LOGE(TAG, "Failed to receive data: %d", ret);
        } else {
            LISA_LOGI(TAG, "Received %d bytes data", len);
            if (rx_buffer != NULL && len >= 8) {
                LISA_LOGI(TAG, "[0] %x [1] %x [2] %x [3] %x\n[4] %x [5] %x [6] %x [7] %x\n",
                        rx_buffer[0], rx_buffer[1], rx_buffer[2], rx_buffer[3],
                        rx_buffer[4], rx_buffer[5], rx_buffer[6], rx_buffer[7]);
            }
        }
    }

    /* 置 RX 完成位并自删，主任务聚合完成位后继续 */
    xTaskNotify(main_task_handle, RX_TASK_DONE_BIT, eSetBits);
    vTaskDelete(NULL);
}

int main(int argc, char **argv)
{
    LISA_LOGI(TAG, "========================================");
    LISA_LOGI(TAG, "  LISA I2S SLAVE TX RX Example");
    LISA_LOGI(TAG, "========================================");

    /* 初始化发送缓冲区 */
    init_tx_buffer();

    /* 1. 获取 I2S 设备 */
    lisa_device_t *i2s_dev = lisa_device_get(I2S_DEVICE);
    if (!i2s_dev) {
        LISA_LOGI(TAG, "Failed to get I2S device");
        return -1;
    }

    /* 计数复位：tx_done_count 与 ISR 回调共享，须在 START 前清零 */
    tx_done_count = 0;
    /* 成功入队的 TX 块数：预加载阶段由主任务统计，运行阶段由 TX 任务统计 */
    tx_queued_count = 0;
    /* 记录主任务句柄，供 TX/RX 任务结束后发送完成通知 */
    main_task_handle = xTaskGetCurrentTaskHandle();

    /* 2. 配置 I2S: 使用默认配置并设置为从模式双向模式（同时TX和RX） */
    lisa_i2s_config_t config = LISA_I2S_DEFAULT_CONFIG_TX();
    config.mode = LISA_I2S_MODE_SLAVE;
    config.direction = LISA_I2S_DIRECTION_BOTH;

    /* 对应(16位，16kHz，立体声)16ms的音频数据，即一次性传输16ms的音频数据
     * 注意config.block_size一定要是32的倍数
     */
    config.block_size = BLOCK_SIZE;
    int ret = lisa_i2s_configure(i2s_dev, &config);
    if (ret != 0) {
        LISA_LOGE(TAG, "Failed to configure I2S: %d", ret);
        return -1;
    }

    /* 3. 设置回调函数 */
    ret = lisa_i2s_set_callback(i2s_dev, (lisa_i2s_event_callback_t)i2s_event_callback, NULL);
    if (ret != 0) {
        LISA_LOGE(TAG, "Failed to set callback: %d", ret);
        return -1;
    }

    /* 4. 预先加载要发送的数据, (建议write的次数最多CONFIG_LISA_I2S_BLOCK_COUNT，最少1个) */
    for(int i = 0; i < CONFIG_LISA_I2S_BLOCK_COUNT - 1; i++) {
        ret = lisa_i2s_write(i2s_dev, (uint32_t *)tx_buffer, BLOCK_SIZE / sizeof(uint32_t), 0);
        if (ret < 0) {
            LISA_LOGE(TAG, "Failed to send data: %d", ret);
            return -1;
        }
        /* write 返回 0 表示入队成功，预加载阶段不会触发 TX_DONE 回调 */
        tx_queued_count++;
    }

    /* 5. 启动 I2S 收发 */
    ret = lisa_i2s_trigger(i2s_dev, LISA_I2S_DIRECTION_BOTH, LISA_I2S_CMD_START);
    if (ret != 0) {
        LISA_LOGE(TAG, "Failed to start I2S: %d", ret);
        return -1;
    }

    /* 6. 创建 TX/RX 任务：两任务并发，各固定执行 3 次后结束 */
    TaskHandle_t tx_task_handle = NULL;
    if (xTaskCreate(i2s_tx_task, "i2s tx", TASK_STACK_SIZE, i2s_dev,
                    TASK_PRIORITY, &tx_task_handle) != pdPASS) {
        LISA_LOGE(TAG, "Failed to create TX task");
        /* START 已成功，创建失败须回滚 STOP，且不输出成功 marker */
        ret = lisa_i2s_trigger(i2s_dev, LISA_I2S_DIRECTION_BOTH, LISA_I2S_CMD_STOP);
        if (ret != 0) {
            LISA_LOGE(TAG, "Failed to stop I2S: %d", ret);
        }
        return -1;
    }

    TaskHandle_t rx_task_handle = NULL;
    if (xTaskCreate(i2s_rx_task, "i2s rx", TASK_STACK_SIZE, i2s_dev,
                    TASK_PRIORITY, &rx_task_handle) != pdPASS) {
        LISA_LOGE(TAG, "Failed to create RX task");
        /* TX 仍阻塞在启动门闩上，删除安全；再回滚 STOP，且不输出成功 marker */
        vTaskDelete(tx_task_handle);
        ret = lisa_i2s_trigger(i2s_dev, LISA_I2S_DIRECTION_BOTH, LISA_I2S_CMD_STOP);
        if (ret != 0) {
            LISA_LOGE(TAG, "Failed to stop I2S: %d", ret);
        }
        return -1;
    }

    /* 两个任务都创建成功后才放行启动门闩，随后各自开始 3 次 I/O */
    xTaskNotifyGive(tx_task_handle);
    xTaskNotifyGive(rx_task_handle);

    /* 7. 等待 TX/RX 任务完成：任务结束用 eSetBits 置位，主任务循环聚合避免覆盖 */
    uint32_t task_done_bits = 0;
    while ((task_done_bits & TASK_DONE_ALL_BITS) != TASK_DONE_ALL_BITS) {
        uint32_t notified = 0;
        xTaskNotifyWait(0x00, UINT32_MAX, &notified, portMAX_DELAY);
        task_done_bits |= notified;
    }

    /* 8. 有界等待 TX_DONE 排空：有主时钟时等回调，无主时钟时最多 500 ms 超时 */
    TickType_t wait_start = xTaskGetTickCount();
    while (tx_done_count < tx_queued_count &&
           (xTaskGetTickCount() - wait_start) < pdMS_TO_TICKS(500)) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    if (tx_done_count >= tx_queued_count) {
        LISA_LOGI(TAG, "TX drained: done=%u queued=%u",
                  (unsigned int)tx_done_count, (unsigned int)tx_queued_count);
    } else {
        LISA_LOGW(TAG, "TX not drained in 500 ms: done=%u queued=%u",
                  (unsigned int)tx_done_count, (unsigned int)tx_queued_count);
    }

    /* 9. 停止 I2S 收发 */
    ret = lisa_i2s_trigger(i2s_dev, LISA_I2S_DIRECTION_BOTH, LISA_I2S_CMD_STOP);
    if (ret != 0) {
        LISA_LOGE(TAG, "Failed to stop I2S: %d", ret);
        return -1;
    }

    LISA_LOGI(TAG, "LISA I2S SLAVE RX TX stopped");

    return 0;
}
