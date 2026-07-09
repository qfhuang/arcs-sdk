/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file lisa_touch_ft6236.c
 * @brief FT6236 触摸芯片的 LISA Touch 设备驱动
 */

#include "lisa_touch.h"
#include "lisa_i2c.h"
#include "lisa_gpio.h"
#include "lisa_thread.h"
#include <stddef.h>
#include <string.h>
#include <lisa_mutex.h>
#include "FreeRTOS.h"
#include "task.h"
#include "portmacro.h"

#define LOG_TAG "lisa_touch_ft6236" /* 驱动日志标签。 */
#include <lisa_log.h>

#define FT6236_I2C_SLAVE_ADDRESS 0x38 /* 7 位 I2C 从机地址。 */

#define FT6236_REG_GEST_ID      0x01 /* 手势标识寄存器。 */
#define FT6236_REG_TD_STATUS    0x02 /* 有效触摸点数量寄存器。 */
#define FT6236_REG_THRESHOLD    0x80 /* 触摸检测阈值寄存器。 */
#define FT6236_REG_CTRL         0x86 /* Active 与 Monitor 模式控制寄存器。 */
#define FT6236_REG_PERIODACTIVE 0x88 /* Active 模式报点周期寄存器。 */
#define FT6236_REG_CIPHER       0xA3 /* 芯片型号标识寄存器。 */
#define FT6236_REG_G_MODE       0xA4 /* 中断输出模式寄存器。 */

#define FT6236_TOUCH_DATA_LEN 14 /* 0x01 至 0x0E 寄存器的总长度。 */
#define FT6236_POINT_DATA_LEN 6  /* 单个触摸点占用的字节数。 */

#define FT6236_EVENT_PRESS_DOWN 0x00 /* 新触摸按下事件。 */
#define FT6236_EVENT_LIFT_UP    0x01 /* 触摸抬起事件。 */
#define FT6236_EVENT_CONTACT    0x02 /* 持续触摸事件。 */
#define FT6236_EVENT_NO_EVENT   0x03 /* 无效或无触摸事件。 */

#define FT6236_GESTURE_NONE       0x00 /* 未检测到手势。 */
#define FT6236_GESTURE_MOVE_UP    0x10 /* 向上滑动手势。 */
#define FT6236_GESTURE_MOVE_RIGHT 0x14 /* 向右滑动手势。 */
#define FT6236_GESTURE_MOVE_DOWN  0x18 /* 向下滑动手势。 */
#define FT6236_GESTURE_MOVE_LEFT  0x1C /* 向左滑动手势。 */
#define FT6236_GESTURE_ZOOM_IN    0x48 /* 双指缩小手势。 */
#define FT6236_GESTURE_ZOOM_OUT   0x49 /* 双指放大手势。 */

#define FT6236_G_MODE_POLLING        0x00 /* 触摸有效期间 INT 保持低电平。 */
#define FT6236_G_MODE_TRIGGER        0x01 /* 每次数据更新时由 INT 输出脉冲。 */
#define FT6236_CTRL_KEEP_ACTIVE      0x00 /* 空闲时保持串行接口可访问。 */
#define FT6236_CTRL_AUTO_MONITOR     0x01 /* 空闲时自动进入 Monitor 模式。 */
#define FT6236_DEFAULT_THRESHOLD     128  /* 参考驱动使用的默认触摸阈值。 */
#define FT6236_DEFAULT_ACTIVE_PERIOD 10   /* 参考驱动使用的默认报点周期。 */

#define FT6236_MAX_X      CONFIG_LISA_TOUCH_ARCS_FT6236_MAX_X /* X 坐标上限，不包含该值。 */
#define FT6236_MAX_Y      CONFIG_LISA_TOUCH_ARCS_FT6236_MAX_Y /* Y 坐标上限，不包含该值。 */
#define FT6236_MAX_POINTS 2                                   /* FT6236 支持的最大触摸点数。 */

#define DEVICE_LOCK(priv)                                                                                              \
    do {                                                                                                               \
        if ((priv)->mutex) {                                                                                           \
            lisa_mutex_lock((priv)->mutex, LISA_OS_WAIT_FOREVER);                                                      \
        }                                                                                                              \
    } while (0)

#define DEVICE_UNLOCK(priv)                                                                                            \
    do {                                                                                                               \
        if ((priv)->mutex) {                                                                                           \
            lisa_mutex_unlock((priv)->mutex);                                                                          \
        }                                                                                                              \
    } while (0)

typedef struct {
    lisa_device_t *i2c_dev;         /* 已挂接的 I2C 控制器。 */
    lisa_device_t *int_gpio;        /* INT 引脚所属的 GPIO 控制器。 */
    lisa_device_t *rst_gpio;        /* RSTN 引脚所属的 GPIO 控制器。 */
    uint32_t int_pin;               /* 中断引脚编号。 */
    uint32_t rst_pin;               /* 低电平有效的复位引脚编号。 */
    lisa_touch_callback_t callback; /* 中断模式下的用户回调。 */
    void *callback_user_data;       /* 传递给回调的用户数据。 */
    lisa_mutex_t *mutex;            /* 保护驱动的可变状态。 */
    bool initialized;               /* 驱动私有数据初始化标记。 */
    bool enabled;                   /* 触摸事件采集使能标记。 */
    TaskHandle_t read_task_handle;  /* 延迟执行 I2C 读取的任务句柄。 */
    bool interrupt_mode_active;     /* 中断模式已生效标记。 */
    uint8_t chip_id;                /* 缓存的 CIPHER 寄存器值。 */
} lisa_touch_ft6236_priv_t;

static lisa_touch_ft6236_priv_t touch_ft6236_priv; /* 单例设备状态。 */

static int ft6236_touch_read_event_internal(lisa_touch_ft6236_priv_t *priv, lisa_touch_event_t *event);


/**
 * @brief 连续读取一段 FT6236 寄存器。
 *
 * @param i2c_dev 已挂接的 I2C 控制器。
 * @param reg 起始寄存器地址。
 * @param data 接收寄存器数据的缓冲区。
 * @param len 需要读取的字节数。
 * @return 成功返回 LISA_DEVICE_OK，否则返回参数或 I2C 错误码。
 */
static int ft6236_read_reg(lisa_device_t *i2c_dev, uint8_t reg, uint8_t *data, uint32_t len)
{
    if (!i2c_dev || !data || len == 0) {
        return LISA_DEVICE_ERR_INVALID;
    }

    uint8_t reg_buf = reg; /* 读事务前写入的寄存器地址。 */
    lisa_i2c_msg_t msgs[2] = {
        {.addr = FT6236_I2C_SLAVE_ADDRESS, .flags = LISA_I2C_FLAG_NONE, .len = sizeof(reg_buf), .buf = &reg_buf},
        {.addr = FT6236_I2C_SLAVE_ADDRESS, .flags = LISA_I2C_FLAG_READ, .len = len, .buf = data},
    };

    int ret = lisa_i2c_transfer(i2c_dev, msgs, 2);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "I2C read failed: %d", ret);
        return ret;
    }
    return LISA_DEVICE_OK;
}

/**
 * @brief 向 FT6236 寄存器写入一个字节。
 *
 * @param i2c_dev 已挂接的 I2C 控制器。
 * @param reg 目标寄存器地址。
 * @param data 要写入的寄存器值。
 * @return 成功返回 LISA_DEVICE_OK，否则返回参数或 I2C 错误码。
 */
static int ft6236_write_reg(lisa_device_t *i2c_dev, uint8_t reg, uint8_t data)
{
    if (!i2c_dev) {
        return LISA_DEVICE_ERR_INVALID;
    }

    uint8_t buf[2] = {reg, data}; /* 寄存器地址及其写入值。 */
    int ret = lisa_i2c_write(i2c_dev, FT6236_I2C_SLAVE_ADDRESS, buf, sizeof(buf));
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "I2C write failed: %d", ret);
        return ret;
    }
    return LISA_DEVICE_OK;
}

/**
 * @brief 将 FT6236 手势标识转换为 LISA Touch 手势类型。
 *
 * @param gesture_id GEST_ID 寄存器的原始值。
 * @return 匹配的 LISA 手势，无法识别时返回 LISA_TOUCH_GESTURE_NONE。
 */
static lisa_touch_gesture_t ft6236_map_gesture(uint8_t gesture_id)
{
    switch (gesture_id) {
    case FT6236_GESTURE_MOVE_UP:
        return LISA_TOUCH_GESTURE_SWIPE_UP;
    case FT6236_GESTURE_MOVE_DOWN:
        return LISA_TOUCH_GESTURE_SWIPE_DOWN;
    case FT6236_GESTURE_MOVE_LEFT:
        return LISA_TOUCH_GESTURE_SWIPE_LEFT;
    case FT6236_GESTURE_MOVE_RIGHT:
        return LISA_TOUCH_GESTURE_SWIPE_RIGHT;
    case FT6236_GESTURE_ZOOM_IN:
        return LISA_TOUCH_GESTURE_PINCH_IN;
    case FT6236_GESTURE_ZOOM_OUT:
        return LISA_TOUCH_GESTURE_PINCH_OUT;
    case FT6236_GESTURE_NONE:
    default:
        return LISA_TOUCH_GESTURE_NONE;
    }
}

/**
 * @brief 在任务上下文中处理触摸中断。
 *
 * @param pvParameters 指向 lisa_touch_ft6236_priv_t 的指针。
 *
 * @note 在设备互斥锁保护下获取回调及用户数据的快照，并在释放互斥锁后
 *       调用回调，从而允许回调安全调用其他设备 API。
 */
static void ft6236_read_task(void *pvParameters)
{
    lisa_touch_ft6236_priv_t *priv = (lisa_touch_ft6236_priv_t *)pvParameters;

    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        DEVICE_LOCK(priv);
        if (!priv->enabled || !priv->interrupt_mode_active) {
            DEVICE_UNLOCK(priv);
            continue;
        }
        DEVICE_UNLOCK(priv);

        lisa_touch_event_t event = {0}; /* 事件存储在回调执行期间保持有效。 */
        int ret = ft6236_touch_read_event_internal(priv, &event);

        lisa_touch_callback_t callback = NULL; /* 稳定的回调函数快照。 */
        void *callback_user_data = NULL;       /* 与回调函数配对的用户数据快照。 */
        DEVICE_LOCK(priv);
        if (ret == LISA_DEVICE_OK && priv->enabled && priv->interrupt_mode_active && priv->callback) {
            callback = priv->callback;
            callback_user_data = priv->callback_user_data;
        }
        DEVICE_UNLOCK(priv);

        if (callback) {
            callback(&event, callback_user_data);
        }
    }
}

/**
 * @brief 将 GPIO 中断延迟到 FT6236 读取任务中处理。
 *
 * @param pin 触发中断的 GPIO 引脚。
 * @param user_data 指向 lisa_touch_ft6236_priv_t 的指针。
 */
static void ft6236_gpio_irq_callback(uint32_t pin, void *user_data)
{
    (void)pin;
    lisa_touch_ft6236_priv_t *priv = (lisa_touch_ft6236_priv_t *)user_data;

    if (!priv || !priv->interrupt_mode_active || priv->read_task_handle == NULL) {
        return;
    }

    BaseType_t xHigherPriorityTaskWoken = pdFALSE; /* 标记退出 ISR 时是否需要切换上下文。 */
    vTaskNotifyGiveFromISR(priv->read_task_handle, &xHigherPriorityTaskWoken);
    portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

/**
 * @brief 通过可选的低电平有效 RSTN 引脚复位 FT6236。
 *
 * @param priv 包含复位 GPIO 配置的驱动私有状态。
 * @return 复位成功或未提供复位 GPIO 时返回 LISA_DEVICE_OK，否则返回 GPIO 错误码。
 */
static int ft6236_hardware_reset(lisa_touch_ft6236_priv_t *priv)
{
    if (!priv->rst_gpio || !lisa_device_ready(priv->rst_gpio)) {
        LISA_LOGW(LOG_TAG, "Reset GPIO not available, skip reset");
        return LISA_DEVICE_OK;
    }

    int ret = lisa_gpio_configure(priv->rst_gpio, priv->rst_pin, LISA_GPIO_OUTPUT);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "Failed to configure reset pin: %d", ret);
        return ret;
    }

    ret = lisa_gpio_write_pin(priv->rst_gpio, priv->rst_pin, 1);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(10);
    ret = lisa_gpio_write_pin(priv->rst_gpio, priv->rst_pin, 0);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(10);
    ret = lisa_gpio_write_pin(priv->rst_gpio, priv->rst_pin, 1);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }
    lisa_thread_mdelay(300);

    LISA_LOGI(LOG_TAG, "FT6236 hardware reset completed");
    return LISA_DEVICE_OK;
}

/**
 * @brief 写入轮询模式使用的控制器默认配置。
 *
 * @param priv 包含已挂接 I2C 控制器的驱动私有状态。
 * @return 成功返回 LISA_DEVICE_OK，否则返回首个寄存器写入错误码。
 *
 * @note 芯片处于 Monitor 模式时无法访问 I2C，因此轮询模式下保持 Active 状态。
 */
static int ft6236_config_defaults(lisa_touch_ft6236_priv_t *priv)
{
    int ret = ft6236_write_reg(priv->i2c_dev, FT6236_REG_THRESHOLD, FT6236_DEFAULT_THRESHOLD);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = ft6236_write_reg(priv->i2c_dev, FT6236_REG_PERIODACTIVE, FT6236_DEFAULT_ACTIVE_PERIOD);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = ft6236_write_reg(priv->i2c_dev, FT6236_REG_CTRL, FT6236_CTRL_KEEP_ACTIVE);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    return ft6236_write_reg(priv->i2c_dev, FT6236_REG_G_MODE, FT6236_G_MODE_POLLING);
}

/**
 * @brief 获取 FT6236 的触摸能力信息。
 *
 * @param dev FT6236 触摸设备。
 * @param caps 用于接收能力信息的结构体。
 * @return 成功返回 LISA_DEVICE_OK，参数无效时返回 LISA_DEVICE_ERR_INVALID。
 */
static int ft6236_touch_get_capabilities(lisa_device_t *dev, lisa_touch_capabilities_t *caps)
{
    if (!lisa_device_is_initialized(dev) || !caps) {
        return LISA_DEVICE_ERR_INVALID;
    }

    memset(caps, 0, sizeof(*caps));
    caps->max_x = FT6236_MAX_X;
    caps->max_y = FT6236_MAX_Y;
    caps->max_points = FT6236_MAX_POINTS;
    caps->has_pressure = true;
    caps->has_gesture = true;
    caps->supported_gestures = LISA_TOUCH_GESTURE_MASK_SWIPE_UP | LISA_TOUCH_GESTURE_MASK_SWIPE_DOWN |
                               LISA_TOUCH_GESTURE_MASK_SWIPE_LEFT | LISA_TOUCH_GESTURE_MASK_SWIPE_RIGHT |
                               LISA_TOUCH_GESTURE_MASK_PINCH_IN | LISA_TOUCH_GESTURE_MASK_PINCH_OUT;

    return LISA_DEVICE_OK;
}

/**
 * @brief 读取并解析一帧完整的 FT6236 触摸事件。
 *
 * @param priv 驱动私有状态。
 * @param event 用于接收解析结果的事件结构体。
 * @return 成功返回 LISA_DEVICE_OK，否则返回参数、设备状态、I2C 或数据错误码。
 */
static int ft6236_touch_read_event_internal(lisa_touch_ft6236_priv_t *priv, lisa_touch_event_t *event)
{
    if (!priv || !event) {
        return LISA_DEVICE_ERR_INVALID;
    }

    if (!priv->i2c_dev || !lisa_device_ready(priv->i2c_dev)) {
        return LISA_DEVICE_ERR_NOT_READY;
    }

    DEVICE_LOCK(priv);
    if (!priv->enabled) {
        DEVICE_UNLOCK(priv);
        return LISA_DEVICE_ERR_INVALID;
    }

    uint8_t buf[FT6236_TOUCH_DATA_LEN] = {0}; /* 从 GEST_ID 开始读取的原始触摸数据帧。 */
    int ret = ft6236_read_reg(priv->i2c_dev, FT6236_REG_GEST_ID, buf, sizeof(buf));
    if (ret != LISA_DEVICE_OK) {
        DEVICE_UNLOCK(priv);
        return ret;
    }

    uint8_t point_num = buf[FT6236_REG_TD_STATUS - FT6236_REG_GEST_ID] & 0x0F; /* TD_STATUS 在数据帧中的相对偏移。 */
    if (point_num > FT6236_MAX_POINTS) {
        DEVICE_UNLOCK(priv);
        LISA_LOGW(LOG_TAG, "Invalid touch point count: %u", point_num);
        return LISA_DEVICE_ERR_IO;
    }

    memset(event, 0, sizeof(*event));
    event->gesture = ft6236_map_gesture(buf[0]);

    uint8_t active_points = 0;  /* 已写入事件结构体的有效触摸点数。 */
    uint8_t invalid_points = 0; /* ID 或坐标无效的触摸点数。 */
    for (uint8_t i = 0; i < point_num; i++) {
        uint8_t offset = 2 + (i * FT6236_POINT_DATA_LEN); /* 当前触摸点在原始数据帧中的起始偏移。 */
        uint8_t evt = (buf[offset] >> 6) & 0x03;          /* 当前触摸点的事件标志。 */

        if (evt == FT6236_EVENT_LIFT_UP || evt == FT6236_EVENT_NO_EVENT) {
            continue;
        }

        uint8_t point_id = (buf[offset + 2] >> 4) & 0x0F; /* 控制器分配的触摸点跟踪 ID。 */
        if (point_id == 0x0F) {
            invalid_points++;
            LISA_LOGD(LOG_TAG, "Ignore touch point with invalid ID at slot %u", i);
            continue;
        }

        uint16_t x = (((uint16_t)(buf[offset] & 0x0F)) << 8) | buf[offset + 1];
        uint16_t y = (((uint16_t)(buf[offset + 2] & 0x0F)) << 8) | buf[offset + 3];
        if (x >= FT6236_MAX_X || y >= FT6236_MAX_Y) {
            invalid_points++;
            LISA_LOGD(LOG_TAG, "Ignore out-of-range touch point: id=%u, x=%u, y=%u", point_id, x, y);
            continue;
        }

        lisa_touch_point_t *point = &event->points[active_points];
        point->x = x;
        point->y = y;
        point->id = point_id;
        point->state = (evt == FT6236_EVENT_CONTACT) ? LISA_TOUCH_POINT_CONTACT : LISA_TOUCH_POINT_PRESSED;
        point->pressure = buf[offset + 4];
        point->area = (buf[offset + 5] >> 4) & 0x0F;

        active_points++;
    }

    if (point_num > 0 && active_points == 0 && invalid_points > 0) {
        DEVICE_UNLOCK(priv);
        return LISA_DEVICE_ERR_IO;
    }

    if (event->gesture != LISA_TOUCH_GESTURE_NONE) {
        event->type = LISA_TOUCH_EVENT_GESTURE;
        event->point_count = active_points;
    } else if (active_points > 0) {
        event->type = LISA_TOUCH_EVENT_PRESS;
        event->point_count = active_points;
        LISA_LOGD(LOG_TAG, "Touch points=%d, gesture=0x%x", active_points, buf[0]);
    } else {
        event->type = LISA_TOUCH_EVENT_RELEASE;
        event->point_count = 0;
    }

    DEVICE_UNLOCK(priv);
    return LISA_DEVICE_OK;
}

/**
 * @brief 在轮询模式下读取一帧触摸事件。
 *
 * @param dev FT6236 触摸设备。
 * @param event 用于接收触摸事件的结构体。
 * @return 成功返回 LISA_DEVICE_OK，否则返回参数、模式或读取错误码。
 */
static int ft6236_touch_read_event(lisa_device_t *dev, lisa_touch_event_t *event)
{
    if (!lisa_device_is_initialized(dev) || !event) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_touch_ft6236_priv_t *priv = (lisa_touch_ft6236_priv_t *)dev->priv_data;
    if (priv->interrupt_mode_active) {
        LISA_LOGW(LOG_TAG, "Cannot read_event in interrupt mode, use callback instead");
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    return ft6236_touch_read_event_internal(priv, event);
}

/**
 * @brief 使能 FT6236 触摸事件采集。
 *
 * @param dev FT6236 触摸设备。
 * @return 成功返回 LISA_DEVICE_OK，设备无效时返回 LISA_DEVICE_ERR_INVALID。
 */
static int ft6236_touch_enable(lisa_device_t *dev)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_touch_ft6236_priv_t *priv = (lisa_touch_ft6236_priv_t *)dev->priv_data;
    DEVICE_LOCK(priv);
    priv->enabled = true;
    DEVICE_UNLOCK(priv);

    LISA_LOGI(LOG_TAG, "FT6236 touch device enabled");
    return LISA_DEVICE_OK;
}

/**
 * @brief 禁用 FT6236 触摸事件采集。
 *
 * @param dev FT6236 触摸设备。
 * @return 成功返回 LISA_DEVICE_OK，设备无效时返回 LISA_DEVICE_ERR_INVALID。
 */
static int ft6236_touch_disable(lisa_device_t *dev)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_touch_ft6236_priv_t *priv = (lisa_touch_ft6236_priv_t *)dev->priv_data;
    DEVICE_LOCK(priv);
    priv->enabled = false;
    DEVICE_UNLOCK(priv);

    LISA_LOGI(LOG_TAG, "FT6236 touch device disabled");
    return LISA_DEVICE_OK;
}

/**
 * @brief 挂接并配置 FT6236 使用的 I2C 与 GPIO 设备。
 *
 * @param dev FT6236 触摸设备。
 * @param bus_config I2C 总线、复位引脚和中断引脚配置。
 * @return 成功返回 LISA_DEVICE_OK，否则返回参数、设备状态或底层设备错误码。
 */
static int ft6236_touch_attach_bus(lisa_device_t *dev, const lisa_touch_bus_config_t *bus_config)
{
    if (!lisa_device_is_initialized(dev) || !bus_config) {
        return LISA_DEVICE_ERR_INVALID;
    }

    if (bus_config->bus_type != LISA_TOUCH_BUS_I2C) {
        LISA_LOGE(LOG_TAG, "FT6236 only supports I2C bus");
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    lisa_touch_ft6236_priv_t *priv = (lisa_touch_ft6236_priv_t *)dev->priv_data;
    DEVICE_LOCK(priv);

    priv->i2c_dev = bus_config->config.i2c.i2c_dev;
    priv->int_gpio = bus_config->config.i2c.int_gpio;
    priv->rst_gpio = bus_config->config.i2c.rst_gpio;
    priv->int_pin = bus_config->config.i2c.int_pin;
    priv->rst_pin = bus_config->config.i2c.rst_pin;

    if (!priv->i2c_dev || !lisa_device_ready(priv->i2c_dev)) {
        DEVICE_UNLOCK(priv);
        LISA_LOGE(LOG_TAG, "I2C device not ready");
        return LISA_DEVICE_ERR_NOT_READY;
    }

    lisa_i2c_config_t i2c_config = {
        /* FT6236 使用的标准速率 I2C 主机配置。 */
        .speed = LISA_I2C_SPEED_STANDARD,
        .master_mode = true,
        .slave_addr = 0,
    };
    int ret = lisa_i2c_configure(priv->i2c_dev, &i2c_config);
    if (ret != LISA_DEVICE_OK) {
        DEVICE_UNLOCK(priv);
        LISA_LOGE(LOG_TAG, "I2C configuration failed: %d", ret);
        return ret;
    }

    ret = ft6236_hardware_reset(priv);
    if (ret != LISA_DEVICE_OK) {
        DEVICE_UNLOCK(priv);
        return ret;
    }

    if (priv->int_gpio && lisa_device_ready(priv->int_gpio)) {
        ret = lisa_gpio_configure(priv->int_gpio, priv->int_pin, LISA_GPIO_INPUT | LISA_GPIO_PULL_UP);
        if (ret != LISA_DEVICE_OK) {
            DEVICE_UNLOCK(priv);
            LISA_LOGE(LOG_TAG, "Failed to configure interrupt pin: %d", ret);
            return ret;
        }
    }

    ret = ft6236_config_defaults(priv);
    if (ret != LISA_DEVICE_OK) {
        DEVICE_UNLOCK(priv);
        return ret;
    }

    uint8_t chip_id = 0; /* 首次挂接总线时读取并缓存的芯片标识。 */
    ret = ft6236_read_reg(priv->i2c_dev, FT6236_REG_CIPHER, &chip_id, sizeof(chip_id));
    if (ret == LISA_DEVICE_OK) {
        priv->chip_id = chip_id;
        LISA_LOGI(LOG_TAG, "FT6236 cipher=0x%x", chip_id);
    } else {
        LISA_LOGW(LOG_TAG, "Failed to read cipher: %d", ret);
    }

    DEVICE_UNLOCK(priv);
    LISA_LOGI(LOG_TAG, "FT6236 touch bus attached successfully");
    return LISA_DEVICE_OK;
}

/**
 * @brief 设置中断模式使用的触摸事件回调。
 *
 * @param dev FT6236 触摸设备。
 * @param callback 触摸事件回调，传入 NULL 可清除回调。
 * @param user_data 回调的用户数据。
 * @return 成功返回 LISA_DEVICE_OK，设备无效时返回 LISA_DEVICE_ERR_INVALID。
 */
static int ft6236_touch_set_callback(lisa_device_t *dev, lisa_touch_callback_t callback, void *user_data)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_touch_ft6236_priv_t *priv = (lisa_touch_ft6236_priv_t *)dev->priv_data;
    DEVICE_LOCK(priv);
    priv->callback = callback;
    priv->callback_user_data = user_data;
    DEVICE_UNLOCK(priv);

    return LISA_DEVICE_OK;
}

/**
 * @brief 配置 FT6236 使用中断模式或轮询模式。
 *
 * @param dev FT6236 触摸设备。
 * @param mode 需要启用的触摸事件获取模式。
 * @return 成功返回 LISA_DEVICE_OK，否则返回设备状态或底层设备错误码。
 */
static int ft6236_touch_set_int_mode(lisa_device_t *dev, lisa_touch_int_mode_t mode)
{
    if (!lisa_device_is_initialized(dev)) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_touch_ft6236_priv_t *priv = (lisa_touch_ft6236_priv_t *)dev->priv_data;
    if (!priv->i2c_dev || !lisa_device_ready(priv->i2c_dev)) {
        return LISA_DEVICE_ERR_NOT_READY;
    }

    DEVICE_LOCK(priv);
    int ret = LISA_DEVICE_OK;

    if (mode == LISA_TOUCH_INT_MODE_INTERRUPT) {
        if (!priv->int_gpio || !lisa_device_ready(priv->int_gpio)) {
            DEVICE_UNLOCK(priv);
            return LISA_DEVICE_ERR_NOT_READY;
        }

        if (priv->read_task_handle == NULL) {
            UBaseType_t task_priority =
                tskIDLE_PRIORITY + CONFIG_LISA_TOUCH_ARCS_FT6236_READ_TASK_PRIORITY; /* 中断读取任务优先级。 */
            xTaskCreate(ft6236_read_task, "ft6236_read", 1024, priv, task_priority, &priv->read_task_handle);
            if (priv->read_task_handle == NULL) {
                DEVICE_UNLOCK(priv);
                LISA_LOGE(LOG_TAG, "Failed to create read task");
                return LISA_DEVICE_ERR_INIT_FAIL;
            }
        }

        ret = ft6236_write_reg(priv->i2c_dev, FT6236_REG_CTRL, FT6236_CTRL_AUTO_MONITOR);
        if (ret == LISA_DEVICE_OK) {
            ret = ft6236_write_reg(priv->i2c_dev, FT6236_REG_G_MODE, FT6236_G_MODE_TRIGGER);
        }
        if (ret == LISA_DEVICE_OK) {
            ret = lisa_gpio_configure_irq(priv->int_gpio, priv->int_pin, LISA_GPIO_IRQ_EDGE_FALLING,
                                          ft6236_gpio_irq_callback, priv);
        }
        if (ret == LISA_DEVICE_OK) {
            ret = lisa_gpio_enable_irq(priv->int_gpio, priv->int_pin);
            if (ret == LISA_DEVICE_OK) {
                priv->interrupt_mode_active = true;
                LISA_LOGI(LOG_TAG, "FT6236 interrupt mode enabled");
            }
        }
    } else {
        priv->interrupt_mode_active = false;
        if (priv->int_gpio && lisa_device_ready(priv->int_gpio)) {
            lisa_gpio_disable_irq(priv->int_gpio, priv->int_pin);
        }

        ret = ft6236_write_reg(priv->i2c_dev, FT6236_REG_CTRL, FT6236_CTRL_KEEP_ACTIVE);
        if (ret == LISA_DEVICE_OK) {
            ret = ft6236_write_reg(priv->i2c_dev, FT6236_REG_G_MODE, FT6236_G_MODE_POLLING);
        }
        if (ret == LISA_DEVICE_OK) {
            LISA_LOGI(LOG_TAG, "FT6236 polling mode enabled");
        }
    }

    DEVICE_UNLOCK(priv);
    return ret;
}

/**
 * @brief 读取 FT6236 芯片标识。
 *
 * @param dev FT6236 触摸设备。
 * @param chip_id 用于接收芯片标识的变量。
 * @return 成功返回 LISA_DEVICE_OK，否则返回参数、设备状态或 I2C 错误码。
 */
static int ft6236_touch_read_chip_id(lisa_device_t *dev, uint32_t *chip_id)
{
    if (!lisa_device_is_initialized(dev) || !chip_id) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_touch_ft6236_priv_t *priv = (lisa_touch_ft6236_priv_t *)dev->priv_data;
    if (priv->chip_id != 0) {
        *chip_id = priv->chip_id;
        return LISA_DEVICE_OK;
    }

    if (!priv->i2c_dev || !lisa_device_ready(priv->i2c_dev)) {
        return LISA_DEVICE_ERR_NOT_READY;
    }

    DEVICE_LOCK(priv);
    uint8_t id = 0; /* 从 CIPHER 寄存器读取的芯片标识。 */
    int ret = ft6236_read_reg(priv->i2c_dev, FT6236_REG_CIPHER, &id, sizeof(id));
    if (ret == LISA_DEVICE_OK) {
        priv->chip_id = id;
        *chip_id = id;
    }
    DEVICE_UNLOCK(priv);

    return ret;
}

/* FT6236 对 LISA Touch 通用接口的实现映射表。 */
static const lisa_touch_api_t ft6236_api = {
    .get_capabilities = ft6236_touch_get_capabilities,
    .read_event = ft6236_touch_read_event,
    .enable = ft6236_touch_enable,
    .disable = ft6236_touch_disable,
    .attach_bus = ft6236_touch_attach_bus,
    .set_callback = ft6236_touch_set_callback,
    .set_int_mode = ft6236_touch_set_int_mode,
    .read_chip_id = ft6236_touch_read_chip_id,
};

/**
 * @brief 初始化 FT6236 驱动私有状态。
 *
 * @return 成功返回 LISA_DEVICE_OK，互斥锁创建失败时返回 LISA_DEVICE_ERR_INIT_FAIL。
 */
static int lisa_touch_ft6236_init(void)
{
    memset(&touch_ft6236_priv, 0, sizeof(touch_ft6236_priv));

    touch_ft6236_priv.mutex = lisa_mutex_create();
    if (!touch_ft6236_priv.mutex) {
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    touch_ft6236_priv.enabled = false;
    touch_ft6236_priv.initialized = true;

    LISA_LOGI(LOG_TAG, "FT6236 touch device initialized");
    return LISA_DEVICE_OK;
}

/**
 * @brief 释放 FT6236 驱动使用的任务、互斥锁和私有状态。
 *
 * @return 始终返回 LISA_DEVICE_OK。
 */
static int lisa_touch_ft6236_deinit(void)
{
    lisa_touch_ft6236_priv_t *priv = &touch_ft6236_priv;

    DEVICE_LOCK(priv);
    bool disable_irq = priv->interrupt_mode_active && priv->int_gpio; /* 解锁后是否需要关闭 GPIO 中断。 */
    priv->enabled = false;
    priv->interrupt_mode_active = false;
    priv->callback = NULL;
    priv->callback_user_data = NULL;
    DEVICE_UNLOCK(priv);

    if (disable_irq) {
        lisa_gpio_disable_irq(priv->int_gpio, priv->int_pin);
    }
    if (priv->read_task_handle) {
        vTaskDelete(priv->read_task_handle);
    }
    if (priv->mutex) {
        lisa_mutex_delete(priv->mutex);
    }

    memset(&touch_ft6236_priv, 0, sizeof(lisa_touch_ft6236_priv_t));
    return LISA_DEVICE_OK;
}

/* clang-format off */
LISA_DEVICE_REGISTER_DEINIT(touch_ft6236,
                            &ft6236_api,
                            &touch_ft6236_priv,
                            NULL,
                            lisa_touch_ft6236_init,
                            lisa_touch_ft6236_deinit,
                            LISA_DEVICE_LEVEL_NORMAL,
                            LISA_DEVICE_PRIORITY_NORMAL);
/* clang-format on */
