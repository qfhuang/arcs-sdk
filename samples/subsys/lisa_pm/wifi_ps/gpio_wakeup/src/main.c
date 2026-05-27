/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief wifi_ps + GPIO 唤醒示例
 *
 * 在 basic 子工程的 WiFi 自动轻睡眠基础上，把 PB6（板载 KEY1，pull-up，按下
 * 拉低）注册为 PMU 唤醒源，演示按键唤醒 + 唤醒原因读取。
 *
 * 仅 GPIOB_00..GPIOB_09 可作 PMU 唤醒源。
 */

#define LOG_TAG "wifi_ps_gpio_wakeup"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "IOMuxManager.h"

#include "lisa_pm.h"
#include "lisa_device.h"
#include "lisa_gpio.h"

#include "mac_manager.h"
#include "mac_manager_ops.h"
#include "lisa_wifi.h"
#include "wifi_api.h"
#include "net_al.h"
#include "net_def.h"
#include "ls_event.h"

#define TARGET_WIFI_SSID            "YOUR_WIFI_SSID"
#define TARGET_WIFI_PWD             "YOUR_WIFI_PASSWORD"

#define WIFI_PS_LISTEN_INTERVAL     10

#define WAKEUP_GPIO_DEV_NAME        "gpiob"
#define WAKEUP_GPIO_PIN             6   /* PB6 = 板载 KEY1 */

static mac_manager_t *m_mac_manager;
static volatile bool g_ip_ready = false;

void lisa_uart1_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 4, CSK_IOMUX_FUNC_ALTER3);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 5, CSK_IOMUX_FUNC_ALTER3);
}

static const char *wakeup_cause_str(lisa_pm_wakeup_cause_t c)
{
    switch (c) {
    case LISA_PM_WAKEUP_TIMER:   return "TIMER";
    case LISA_PM_WAKEUP_RTC:     return "RTC";
    case LISA_PM_WAKEUP_BT:      return "BT";
    case LISA_PM_WAKEUP_WIFI:    return "WIFI";
    case LISA_PM_WAKEUP_GPIO:    return "GPIO";
    default:                     return "UNKNOWN";
    }
}

/* ============================================================
 * 重点：把 PB6 注册为 PMU 唤醒源
 * ============================================================ */

static void pb6_irq_callback(uint32_t pin, void *user_data)
{
    (void)user_data;
    /* 运行态按下走 IRQ；sleep 唤醒走 PMU wakeup_ops，由框架记录 cause */
    LOGI("PB%lu IRQ (runtime press)", (unsigned long)pin);
}

static int setup_pb6_wakeup_source(void)
{
    lisa_device_t *gpiob = lisa_device_get(WAKEUP_GPIO_DEV_NAME);
    if (!lisa_device_ready(gpiob) || !lisa_device_wakeup_is_capable(gpiob)) {
        LOGE("gpiob not ready or not wakeup-capable");
        return -1;
    }

    int ret = lisa_gpio_configure(gpiob, WAKEUP_GPIO_PIN,
                                  LISA_GPIO_INPUT | LISA_GPIO_PULL_UP);
    if (ret != 0) return ret;

    /* IRQ 与 wakeup 是独立硬件路径：
     *   - IRQ 走 GPIO controller + NVIC，sleep 时下电
     *   - wakeup 走 AON PMU，sleep 期间常通电
     */
    lisa_gpio_configure_irq(gpiob, WAKEUP_GPIO_PIN,
                            LISA_GPIO_IRQ_EDGE_FALLING,
                            pb6_irq_callback, NULL);
    lisa_gpio_enable_irq(gpiob, WAKEUP_GPIO_PIN);

    /* pull-up 按钮：未按下=高，按下=低 → LEVEL_LOW 触发唤醒。
     * 注意：进 sleep 前 pin 必须处于相反电平（高），否则会立即"唤醒"。
     */
    ret = lisa_gpio_configure_wakeup(gpiob, WAKEUP_GPIO_PIN,
                                     LISA_GPIO_WAKEUP_LEVEL_LOW);
    if (ret != 0) return ret;

    ret = lisa_device_wakeup_enable(gpiob, true);
    if (ret != 0) return ret;

    LOGI("PB%d configured as wakeup source (LEVEL_LOW)", WAKEUP_GPIO_PIN);
    return 0;
}

/* ============================================================
 * WiFi 起来 → 进 AUTO_LIGHT_SLEEP（与 basic 一致）
 * ============================================================ */

static int8_t custom_get_wifi_mac(uint8_t mac[6])
{
    return mac_manager_get(m_mac_manager, mac, 6);
}

static void dhcp_status_callback(int vif, bool success, uint32_t ip,
                                  uint32_t mask, uint32_t gw, void *arg)
{
    (void)vif; (void)mask; (void)gw; (void)arg;
    if (success) {
        LOGI("DHCP success: %d.%d.%d.%d",
             ip & 0xff, (ip >> 8) & 0xff, (ip >> 16) & 0xff, (ip >> 24) & 0xff);
        g_ip_ready = true;
    } else {
        g_ip_ready = false;
    }
}

static int app_wifi_event_handler(void *arg, event_module_t mod, int id, void *data)
{
    (void)arg; (void)mod; (void)data;
    net_if_t *nif;
    switch (id) {
    case EVENT_WIFI_CONNECTED:
        LOGI("WiFi connected");
        nif = net_if_get(WIFI_VIF_STA_IDX);
        net_if_up(nif);
        if (!nif->static_ip) ls_dhcpc_start(WIFI_VIF_STA_IDX);
        else g_ip_ready = true;
        break;
    case EVENT_WIFI_DISCONNECT:
    case EVENT_WIFI_STA_CONNECT_FAIL:
        LOGI("WiFi disconnected (event=%d)", id);
        g_ip_ready = false;
        ls_dhcpc_stop(WIFI_VIF_STA_IDX);
        net_if_down(net_if_get(WIFI_VIF_STA_IDX));
        break;
    default:
        break;
    }
    return 0;
}

static void cb_lisa_wifi_init_done(void)
{
    ls_event_register_cb(EVENT_WIFI, EVENT_ID_ALL, app_wifi_event_handler, NULL);
    wifi_sta_mode_enable();
    wifi_sta_auto_reconnect_enable();

    lisa_pm_wifi_ps_config_t cfg = { .listen_interval = WIFI_PS_LISTEN_INTERVAL };
    lisa_pm_wifi_set_ps_mode(LISA_PM_WIFI_PS_LISTEN, &cfg);

    wifi_connect_cfg_t conn = {0};
    strncpy((char *)conn.ssid, TARGET_WIFI_SSID, WIFI_SSID_LEN);
    strncpy((char *)conn.key,  TARGET_WIFI_PWD,  WIFI_PASSWORD_LEN);
    conn.dhcp_mode = DHCP_CLIENT;
    conn.sec = WIFI_SEC_AUTO;
    wifi_sta_connect(&conn);
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;

    LOGI("=== lisa_pm wifi_ps + GPIO wakeup ===");

    if (lisa_pm_init() != 0) {
        LOGE("lisa_pm_init failed");
        return -1;
    }

    if (setup_pb6_wakeup_source() != 0) {
        return -1;
    }

    mac_manager_config_t mcfg = { .random_mac_if_mac_invalid = false };
    m_mac_manager = mac_manager_init(mac_manager_ops_get()->mem_ops,
                                     mac_manager_ops_get()->content_ops, &mcfg);
    net_dhcp_register_status_callback(dhcp_status_callback, NULL);

    lisa_wifi_ops_t ops = {
        .init_done  = cb_lisa_wifi_init_done,
        .custom_mac = custom_get_wifi_mac,
    };
    lisa_wifi_init(&ops);

    LOGI("Waiting for WiFi + IP...");
    while (!g_ip_ready) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    net_enable_keep_alive();
    if (lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP) != 0) {
        LOGE("set AUTO_LIGHT_SLEEP failed");
        return -1;
    }
    LOGI("AUTO_LIGHT_SLEEP enabled, press PB%d to wake", WAKEUP_GPIO_PIN);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        LOGI("tick: last wakeup cause = %s",
             wakeup_cause_str(lisa_pm_get_wakeup_cause()));
    }
    return 0;
}
