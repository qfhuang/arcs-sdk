/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief lisa_pm WiFi 自动轻睡眠 —— 最精简示例
 *
 * 演示在 lisa_pm 框架下让系统在 WiFi 连接后自动进入 light sleep：
 *   vrtc_init → lisa_pm_init → WiFi init → 等 STA+IP → WiFi PS LISTEN
 *   → AUTO_LIGHT_SLEEP → 主循环上报最近的唤醒原因
 *
 * 修改 src/main.c 顶部的 TARGET_WIFI_SSID/PWD 为可用的 AP。
 */

#define LOG_TAG "wifi_ps_basic"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "IOMuxManager.h"

#include "lisa_pm.h"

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

static mac_manager_t *m_mac_manager;
static volatile bool g_ip_ready = false;

/* board 默认 lisa_uart1_pinmux 只配了 UART1 TX，控制台收发需要 TX/RX 都上 */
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
        if (!nif->static_ip) {
            ls_dhcpc_start(WIFI_VIF_STA_IDX);
        } else {
            g_ip_ready = true;
        }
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

    /* LISTEN 模式 listen_interval 必须在 connect 前下发，否则不生效 */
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

    LOGI("=== lisa_pm wifi_ps basic ===");

    if (lisa_pm_init() != 0) {
        LOGE("lisa_pm_init failed");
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
    LOGI("AUTO_LIGHT_SLEEP enabled (WiFi LISTEN interval=%d)",
         WIFI_PS_LISTEN_INTERVAL);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        LOGI("tick: last wakeup cause = %s",
             wakeup_cause_str(lisa_pm_get_wakeup_cause()));
    }
    return 0;
}
