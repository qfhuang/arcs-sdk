/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <stdio.h>
#include "lisa_device.h"
#include "lisa_display.h"
#include "lisa_display_panel.h"
#include "lisa_display_bus.h"
#include "lisa_gpio.h"
#include <lisa_mutex.h>
#include <lisa_mem.h>
#include <lisa_semaphore.h>

#define LOG_TAG "lisa_display"
#include <lisa_log.h>

/* 前向声明静态变量（用于锁共享判断）*/
typedef struct lisa_display_priv lisa_display_priv_t;

struct lisa_display_priv {
    lisa_mutex_t *mutex;
    lisa_display_panel_t *panel;
    lisa_device_t *te_gpio;
    uint32_t te_pin;
    lisa_semaphore_t *te_sync_sem;
    bool sleeping;
    uint8_t display_inst;
};

/* 静态变量前向声明 */
static lisa_display_priv_t display_priv0;
#ifdef CONFIG_LISA_DUAL_DISPLAY
static lisa_display_priv_t display_priv1;
#endif

#define DEVICE_LOCK(priv) if ((priv)->mutex) { lisa_mutex_lock((priv)->mutex, LISA_OS_WAIT_FOREVER); }
#define DEVICE_UNLOCK(priv) if ((priv)->mutex) { lisa_mutex_unlock((priv)->mutex); }

static void te_gpio_irq_handler(uint32_t pin, void *arg)
{
    lisa_display_priv_t *priv = (lisa_display_priv_t *)arg;
    if (!priv || !priv->te_sync_sem) {
        return;
    }

    lisa_semaphore_give(priv->te_sync_sem);
}

static void display_configure_te(lisa_display_priv_t *priv)
{
    if (!priv || !priv->te_gpio || !priv->te_sync_sem) {
        return;
    }

    lisa_gpio_configure(priv->te_gpio, priv->te_pin, LISA_GPIO_INPUT);
    lisa_gpio_configure_irq(priv->te_gpio, priv->te_pin, LISA_GPIO_IRQ_EDGE_RISING, te_gpio_irq_handler, priv);
    lisa_gpio_enable_irq(priv->te_gpio, priv->te_pin);
}

static lisa_device_t *display_get_bus_hw_ref(const lisa_display_config_t *config)
{
    switch (config->bus_type) {
    case LISA_DISPLAY_BUS_SPI_4WIRE:
        return config->bus_config.spi_4wire.spi_dev;
    case LISA_DISPLAY_BUS_QSPI:
        return config->bus_config.qspi.qspi_dev;
    case LISA_DISPLAY_BUS_RGB:
        return config->bus_config.rgb.rgb_dev;
    default:
        return NULL;
    }
}

static const char *display_get_default_panel_name(void)
{
#if defined(CONFIG_LISA_DISPLAY_PANEL_ST7789P3)
    return "st7789p3";
#elif defined(CONFIG_LISA_DISPLAY_PANEL_AXS15231B)
    return "axs15231b";
#elif defined(CONFIG_LISA_DISPLAY_PANEL_ST7701S)
    return "st7701s";
#elif defined(CONFIG_LISA_DISPLAY_PANEL_NV3003A)
    return "nv3003a";
#elif defined(CONFIG_LISA_DISPLAY_PANEL_NV3006A)
    return "nv3006a";
#elif defined(CONFIG_LISA_DISPLAY_PANEL_NV3030B)
    return "nv3030b";
#elif defined(CONFIG_LISA_DISPLAY_PANEL_GC9307)
    return "gc9307";
#else
    return NULL;
#endif
}

static void display_reset_attached_panel(lisa_display_panel_t *panel)
{
    if (!panel) {
        return;
    }

    panel->panel_dev = NULL;
    panel->bus_dev = NULL;
    panel->cmd_bus_dev = NULL;
    panel->bus_hw_ref = NULL;
    panel->rst_gpio = NULL;
    panel->rst_pin = 0;
    memset(&panel->backlight, 0, sizeof(panel->backlight));
    memset(&panel->caps, 0, sizeof(panel->caps));
    panel->bus_mutex = NULL;
    panel->bus_mutex_owner = false;
    panel->priv_data = NULL;
}

static int display_attach_bus(const lisa_device_t *dev, const lisa_display_config_t *config)
{
    if (!dev || !config) {
        return LISA_DEVICE_ERR_INVALID;
    }

    lisa_display_priv_t *priv = (lisa_display_priv_t *)dev->priv_data;
    lisa_display_panel_t *panel = priv->panel;

    const char *panel_name = config->panel_name ? config->panel_name : display_get_default_panel_name();
    if (!config->panel_name) {
        if (!panel_name) {
            LISA_LOGE(LOG_TAG, "Panel name is NULL and no single-panel default is available");
            return LISA_DEVICE_ERR_INVALID;
        }
        LISA_LOGI(LOG_TAG, "Panel name not specified, fallback to single-panel default: %s", panel_name);
    }

    lisa_device_t *panel_dev = lisa_device_get(panel_name);
    if (!panel_dev) {
        LISA_LOGE(LOG_TAG, "Failed to get panel device: %s", panel_name);
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    panel->panel_dev = panel_dev;

    lisa_device_t *bus_dev = NULL;
    char bus_dev_name[32];

    if (config->bus_type == LISA_DISPLAY_BUS_QSPI) {
        /* QSPI 目前仍为单实例 */
        bus_dev = lisa_device_get("panel_bus_qspi");
    }
    else if (config->bus_type == LISA_DISPLAY_BUS_SPI_4WIRE) {
        /* SPI 4-wire 支持多实例: panel_bus_spi_4wire_0, panel_bus_spi_4wire_1, ... */
        snprintf(bus_dev_name, sizeof(bus_dev_name), "panel_bus_spi_4wire_%d", priv->display_inst);
        bus_dev = lisa_device_get(bus_dev_name);
    }
    else if (config->bus_type == LISA_DISPLAY_BUS_RGB) {
        /* RGB 目前仍为单实例 */
        bus_dev = lisa_device_get("panel_bus_rgb");
    }
    else {
        LISA_LOGE(LOG_TAG, "Unsupported bus type: %d", config->bus_type);
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    if (!bus_dev) {
        LISA_LOGE(LOG_TAG, "Failed to get bus device");
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    panel->bus_dev = bus_dev;
    panel->bus_hw_ref = display_get_bus_hw_ref(config);
    lisa_display_bus_api_t *bus_api = (lisa_display_bus_api_t *)bus_dev->api;
    if (!bus_api || !bus_api->attach) {
        display_reset_attached_panel(panel);
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    lisa_display_panel_driver_t *driver = (lisa_display_panel_driver_t *)panel->panel_dev->api;
    if (!driver) {
        display_reset_attached_panel(panel);
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    panel->rst_gpio  = config->rst_gpio;
    panel->rst_pin   = config->rst_pin;
    panel->backlight = config->backlight;

    /* 处理面板初始化参数（如果由上层传入）——复制到 panel 实例以保证生命周期 */
    if (config->panel_init_params && config->panel_init_params_len > 0) {
        panel->init_params = lisa_mem_alloc(config->panel_init_params_len);
        if (!panel->init_params) {
            LISA_LOGE(LOG_TAG, "Failed to allocate memory for panel init params");
            return LISA_DEVICE_ERR_NO_MEM;
        }
        memcpy(panel->init_params, config->panel_init_params, config->panel_init_params_len);
        panel->init_params_len = config->panel_init_params_len;
    }

    /* 配置命令总线(如果指定了独立命令总线) */
    if (config->cmd_bus_type != LISA_DISPLAY_CMD_BUS_NONE) {
        const lisa_display_cmd_bus_api_t *cmd_bus_api = NULL;
        lisa_device_t *cmd_bus_dev = NULL;

        /* 根据命令总线类型获取对应的 API */
        switch (config->cmd_bus_type) {
        case LISA_DISPLAY_CMD_BUS_SW_SPI:
            cmd_bus_dev = lisa_device_get("cmd_bus_sw_spi");
            if (!cmd_bus_dev) {
                LOGE("Failed to get cmd bus device");
                display_reset_attached_panel(panel);
                return LISA_DEVICE_ERR_INIT_FAIL;
            }
            cmd_bus_api = (lisa_display_cmd_bus_api_t *)cmd_bus_dev->api;
            break;
        default:
            LOGE("Unsupported cmd_bus_type: %d", config->cmd_bus_type);
            display_reset_attached_panel(panel);
            return LISA_DEVICE_ERR_NOT_SUPPORT;
        }

        if (cmd_bus_api && cmd_bus_api->configure) {
            /* 调用配置接口初始化命令总线 */
            int ret = cmd_bus_api->configure(config->cmd_bus_type, &config->cmd_bus_config);
            if (ret != LISA_DEVICE_OK) {
                LOGE("Failed to configure command bus: %d", ret);
                display_reset_attached_panel(panel);
                return ret;
            }
            /* 保存命令总线设备到 Panel（关键：自动路由依赖此指针）*/
            panel->cmd_bus_dev = cmd_bus_dev;
            LOGI("Command bus configured successfully");
        }
    }

    if (panel->rst_gpio) {
        lisa_gpio_configure(panel->rst_gpio, panel->rst_pin, LISA_GPIO_CONFIG_OUTPUT_LOW);
    }

    /* 初始化总线互斥锁：检查是否有其他 Panel 已使用相同的 bus_dev */
    panel->bus_mutex = NULL;
    panel->bus_mutex_owner = false;

    /* 遍历所有已初始化的 Display 实例，查找是否共享总线 */
    if (display_priv0.panel && display_priv0.panel != panel &&
        display_priv0.panel->bus_hw_ref == panel->bus_hw_ref) {
        /* 共享 display0 的总线锁 */
        panel->bus_mutex = display_priv0.panel->bus_mutex;
        LOGI("Sharing bus mutex with display0");
    }
#ifdef CONFIG_LISA_DUAL_DISPLAY
    else if (display_priv1.panel && display_priv1.panel != panel &&
             display_priv1.panel->bus_hw_ref == panel->bus_hw_ref) {
        /* 共享 display1 的总线锁 */
        panel->bus_mutex = display_priv1.panel->bus_mutex;
        LOGI("Sharing bus mutex with display1");
    }
#endif
    else {
        /* 独立总线，创建新锁 */
        panel->bus_mutex = lisa_mutex_create();
        if (!panel->bus_mutex) {
            LOGE("Failed to create bus mutex");
            display_reset_attached_panel(panel);
            return LISA_DEVICE_ERR_NO_MEM;
        }
        panel->bus_mutex_owner = true;
        LOGI("Created new bus mutex for independent bus");
    }

    if (config->te_gpio) {
        priv->te_sync_sem = lisa_semaphore_create(1);
        if (!priv->te_sync_sem) {
            if (panel->bus_mutex_owner) {
                lisa_mutex_delete(panel->bus_mutex);
            }
            display_reset_attached_panel(panel);
            return LISA_DEVICE_ERR_NO_MEM;
        }
        priv->te_gpio = config->te_gpio;
        priv->te_pin = config->te_pin;
        display_configure_te(priv);
    }

    int ret = bus_api->attach(panel->bus_dev, config->bus_type, &config->bus_config);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "Bus attach failed: %d", ret);
        if (priv->te_sync_sem) {
            lisa_semaphore_delete(priv->te_sync_sem);
            priv->te_sync_sem = NULL;
        }
        if (panel->init_params) {
            lisa_mem_free(panel->init_params);
            panel->init_params = NULL;
            panel->init_params_len = 0;
        }
        if (panel->bus_mutex_owner) {
            lisa_mutex_delete(panel->bus_mutex);
        }
        display_reset_attached_panel(panel);
        return ret;
    }

    if (driver->init) {
        ret = driver->init(panel);
        if (ret != LISA_DEVICE_OK) {
            if (priv->te_sync_sem) {
                lisa_semaphore_delete(priv->te_sync_sem);
                priv->te_sync_sem = NULL;
            }
            if (panel->init_params) {
                lisa_mem_free(panel->init_params);
                panel->init_params = NULL;
                panel->init_params_len = 0;
            }
            if (panel->bus_mutex_owner) {
                lisa_mutex_delete(panel->bus_mutex);
            }
            display_reset_attached_panel(panel);
        }
        return ret;
    }

    return LISA_DEVICE_OK;
}

static int display_write(lisa_device_t *dev, uint16_t x, uint16_t y, const lisa_display_buffer_desc_t *desc, const void *buf)
{
    lisa_display_priv_t *priv = (lisa_display_priv_t *)dev->priv_data;
    lisa_display_panel_driver_t *driver = priv->panel->panel_dev->api;
    if (!driver || !driver->write) {
        return LISA_DEVICE_ERR_NOT_READY;
    }

    DEVICE_LOCK(priv);
    if (priv->sleeping) {
        DEVICE_UNLOCK(priv);
        return LISA_DEVICE_ERR_NOT_READY;
    }

    if (priv->te_sync_sem) {
        if (lisa_semaphore_take(priv->te_sync_sem, 100) != LISA_OK) {
            LISA_LOGW(LOG_TAG, "TE signal not received in time");
        }
    }

    int ret = driver->write(priv->panel, x, y, desc, buf);
    DEVICE_UNLOCK(priv);
    return ret;
}

static int display_get_capabilities(lisa_device_t *dev, lisa_display_capabilities_t *caps)
{
    lisa_display_priv_t *priv = (lisa_display_priv_t *)dev->priv_data;
    lisa_display_panel_driver_t *driver = priv->panel->panel_dev->api;
    if (!driver || !driver->get_capabilities) {
        return LISA_DEVICE_ERR_NOT_READY;
    }
    return driver->get_capabilities(priv->panel, caps);
}

static int display_set_orientation(lisa_device_t *dev, lisa_display_orientation_t orientation)
{
    lisa_display_priv_t *priv = (lisa_display_priv_t *)dev->priv_data;
    lisa_display_panel_driver_t *driver = priv->panel->panel_dev->api;
    if (!driver || !driver->set_orientation) {
        return LISA_DEVICE_ERR_NOT_READY;
    }

#if defined(CONFIG_LISA_DISPLAY_ROTATE)
    if (orientation != LISA_DISPLAY_ORIENTATION_0 && orientation != LISA_DISPLAY_ORIENTATION_90
        && orientation != LISA_DISPLAY_ORIENTATION_270) {
#else
    if (orientation != LISA_DISPLAY_ORIENTATION_0) {
#endif
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    DEVICE_LOCK(priv);
    int ret = driver->set_orientation(priv->panel, orientation);
    DEVICE_UNLOCK(priv);
    return ret;
}

static int display_blanking_on(lisa_device_t *dev)
{
    lisa_display_priv_t *priv = (lisa_display_priv_t *)dev->priv_data;
    lisa_display_panel_driver_t *driver = priv->panel->panel_dev->api;
    if (!driver || !driver->blanking_on) {
        return LISA_DEVICE_ERR_NOT_READY;
    }
    DEVICE_LOCK(priv);
    if (priv->sleeping) {
        DEVICE_UNLOCK(priv);
        return LISA_DEVICE_ERR_NOT_READY;
    }
    int ret = driver->blanking_on(priv->panel);
    DEVICE_UNLOCK(priv);
    return ret;
}

static int display_blanking_off(lisa_device_t *dev)
{
    lisa_display_priv_t *priv = (lisa_display_priv_t *)dev->priv_data;
    lisa_display_panel_driver_t *driver = priv->panel->panel_dev->api;
    if (!driver || !driver->blanking_off) {
        return LISA_DEVICE_ERR_NOT_READY;
    }
    DEVICE_LOCK(priv);
    if (priv->sleeping) {
        DEVICE_UNLOCK(priv);
        return LISA_DEVICE_ERR_NOT_READY;
    }
    int ret = driver->blanking_off(priv->panel);
    DEVICE_UNLOCK(priv);
    return ret;
}

static int display_enter_sleep(lisa_device_t *dev)
{
    lisa_display_priv_t *priv = (lisa_display_priv_t *)dev->priv_data;
    lisa_display_panel_driver_t *driver = priv->panel->panel_dev->api;
    if (!driver || !driver->enter_sleep) {
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    DEVICE_LOCK(priv);
    if (priv->sleeping) {
        DEVICE_UNLOCK(priv);
        return LISA_DEVICE_OK;
    }

    int ret = driver->enter_sleep(priv->panel);
    if (ret != LISA_DEVICE_OK) {
        DEVICE_UNLOCK(priv);
        return ret;
    }

    priv->sleeping = true;
    DEVICE_UNLOCK(priv);
    return LISA_DEVICE_OK;
}

static int display_exit_sleep(lisa_device_t *dev)
{
    lisa_display_priv_t *priv = (lisa_display_priv_t *)dev->priv_data;
    lisa_display_panel_driver_t *driver = priv->panel->panel_dev->api;
    if (!driver || !driver->exit_sleep) {
        return LISA_DEVICE_ERR_NOT_SUPPORT;
    }

    DEVICE_LOCK(priv);
    if (!priv->sleeping) {
        DEVICE_UNLOCK(priv);
        return LISA_DEVICE_OK;
    }

    int ret = driver->exit_sleep(priv->panel);
    if (ret != LISA_DEVICE_OK) {
        DEVICE_UNLOCK(priv);
        return ret;
    }

    priv->sleeping = false;
    DEVICE_UNLOCK(priv);
    return LISA_DEVICE_OK;
}

static int display_set_brightness(lisa_device_t *dev, uint8_t brightness)
{
    lisa_display_priv_t *priv = (lisa_display_priv_t *)dev->priv_data;
    lisa_display_panel_driver_t *driver = priv->panel->panel_dev->api;
    if (!driver || !driver->set_brightness) {
        return LISA_DEVICE_ERR_NOT_READY;
    }
    DEVICE_LOCK(priv);
    int ret = driver->set_brightness(priv->panel, brightness);
    DEVICE_UNLOCK(priv);
    return ret;
}

/**
 * @brief 初始化单个 Display 实例
 * @param priv Display 私有数据指针
 * @param inst_id 实例 ID
 * @return LISA_DEVICE_OK 成功, 其他值失败
 */
static int lisa_display_init_instance(lisa_display_priv_t *priv, uint8_t inst_id)
{
    if (!priv) {
        return LISA_DEVICE_ERR_INVALID;
    }

    /* 清零私有数据结构 */
    memset(priv, 0, sizeof(lisa_display_priv_t));

    /* 创建设备级互斥锁 */
    priv->mutex = lisa_mutex_create();
    if (!priv->mutex) {
        LISA_LOGE(LOG_TAG, "Failed to create mutex for display%d", inst_id);
        return LISA_DEVICE_ERR_INIT_FAIL;
    }

    /* 分配 Panel 结构体内存 */
    priv->panel = lisa_mem_alloc(sizeof(lisa_display_panel_t));
    if (!priv->panel) {
        LISA_LOGE(LOG_TAG, "Failed to allocate memory for panel%d", inst_id);
        lisa_mutex_delete(priv->mutex);
        priv->mutex = NULL;
        return LISA_DEVICE_ERR_NO_MEM;
    }

    /* 初始化实例 ID 和 Panel 结构 */
    priv->display_inst = inst_id;
    memset(priv->panel, 0, sizeof(lisa_display_panel_t));

    LISA_LOGI(LOG_TAG, "Display instance %d initialized", inst_id);
    return LISA_DEVICE_OK;
}

/**
 * @brief 清理 Display 实例资源
 * @param priv Display 私有数据指针
 */
static void lisa_display_cleanup_instance(lisa_display_priv_t *priv)
{
    if (!priv) {
        return;
    }

    if (priv->panel) {
        lisa_mem_free(priv->panel);
        priv->panel = NULL;
    }

    if (priv->mutex) {
        lisa_mutex_delete(priv->mutex);
        priv->mutex = NULL;
    }
}

/**
 * @brief 通用单实例初始化逻辑
 * @param priv Display 私有数据指针
 * @param inst_id 实例 ID
 * @return LISA_DEVICE_OK 成功, 其他值失败
 */
static int lisa_display_init_by_idx(lisa_display_priv_t *priv, uint8_t inst_id)
{
    int ret = lisa_display_init_instance(priv, inst_id);
    if (ret != LISA_DEVICE_OK) {
        return ret;
    }

    ret = panel_rotate_init(priv->panel);
    if (ret != LISA_DEVICE_OK) {
        LISA_LOGE(LOG_TAG, "Failed to initialize rotate context for display%d", inst_id);
        lisa_display_cleanup_instance(priv);
        return ret;
    }

    return LISA_DEVICE_OK;
}

/**
 * @brief Display0 初始化入口
 */
static int lisa_display_init_0(void)
{
    return lisa_display_init_by_idx(&display_priv0, 0);
}

#ifdef CONFIG_LISA_DUAL_DISPLAY
/**
 * @brief Display1 初始化入口
 */
static int lisa_display_init_1(void)
{
    return lisa_display_init_by_idx(&display_priv1, 1);
}
#endif

/* ===== 设备反初始化函数 ===== */

/**
 * @brief 停止并释放单个 Display 实例的全部软硬件资源，恢复上电初始状态
 *
 * 由 lisa_device_destroy() 经各实例 deinit 包装调用。释放顺序与 _init / attach 相反：
 *   1) 关闭 TE 中断并释放 attach 阶段按需创建的 te_sync_sem；
 *   2) 释放 attach 阶段分配的 panel 运行期资源 init_params（lisa_mem_free）与
 *      bus_mutex（仅 owner 侧删除，与 detach 一致，避免跨实例共享的二次释放）；
 *   3) lisa_display_cleanup_instance 释放 _init 阶段分配的 panel 结构与设备级 mutex；
 *   4) memset 整个 priv，回到 _init 之前的零初值。
 *
 * 注意：panel_rotate_init 使用按实例的全局 rotate 单例（g_rotate_ctx[]，含 rotate_mutex /
 * cpdma_done_sem），其自身带 initialized 幂等保护、跨 destroy/reinit 保留，本 deinit 不销毁。
 * 约定：调用方需保证此时无并发业务在使用本设备。
 */
static int lisa_display_deinit_instance(lisa_display_priv_t *priv)
{
    if (!priv) {
        return LISA_DEVICE_ERR_INVALID;
    }

    if (priv->te_gpio) {
        lisa_gpio_disable_irq(priv->te_gpio, priv->te_pin);
    }
    if (priv->te_sync_sem) {
        lisa_semaphore_delete(priv->te_sync_sem);
        priv->te_sync_sem = NULL;
    }

    if (priv->panel) {
        if (priv->panel->init_params) {
            lisa_mem_free(priv->panel->init_params);
            priv->panel->init_params = NULL;
            priv->panel->init_params_len = 0;
        }
        if (priv->panel->bus_mutex && priv->panel->bus_mutex_owner) {
            lisa_mutex_delete(priv->panel->bus_mutex);
            priv->panel->bus_mutex = NULL;
            priv->panel->bus_mutex_owner = false;
        }
    }

    lisa_display_cleanup_instance(priv);

    memset(priv, 0, sizeof(lisa_display_priv_t));
    return LISA_DEVICE_OK;
}

/**
 * @brief Display0 反初始化入口
 */
static int lisa_display_deinit_0(void)
{
    return lisa_display_deinit_instance(&display_priv0);
}

#ifdef CONFIG_LISA_DUAL_DISPLAY
/**
 * @brief Display1 反初始化入口
 */
static int lisa_display_deinit_1(void)
{
    return lisa_display_deinit_instance(&display_priv1);
}
#endif

static const lisa_display_api_t display_api = {
    .write            = display_write,
    .attach_bus       = display_attach_bus,
    .blanking_on      = display_blanking_on,
    .blanking_off     = display_blanking_off,
    .enter_sleep      = display_enter_sleep,
    .exit_sleep       = display_exit_sleep,
    .set_brightness   = display_set_brightness,
    .get_capabilities = display_get_capabilities,
    .set_orientation  = display_set_orientation,
};


LISA_DEVICE_REGISTER_DEINIT(display, &display_api, &display_priv0, NULL, lisa_display_init_0, lisa_display_deinit_0, LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_NORMAL);

#ifdef CONFIG_LISA_DUAL_DISPLAY
LISA_DEVICE_REGISTER_DEINIT(display1, &display_api, &display_priv1, NULL, lisa_display_init_1, lisa_display_deinit_1, LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_NORMAL);
#endif
