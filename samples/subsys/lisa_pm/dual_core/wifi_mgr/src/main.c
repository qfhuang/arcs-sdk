/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file main.c
 * @brief lisa_pm dual-core WiFi manager keep-alive sample (CP core)
 *
 * This sample keeps the dual-core PM topology from dual_core/basic and replaces
 * the direct wifi_sta_connect() path with wifi_manager.  It is intended to
 * verify the correct init order before porting the same pattern to products.
 */

#define LOG_TAG "lisa_pm_dc_wmgr"
#include <lisa_log.h>

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "IOMuxManager.h"

#include "lisa_kv.h"
#include "lisa_pm.h"
#include "lisa_wifi.h"
#include "mac_manager.h"
#include "mac_manager_ops.h"
#include "net_al.h"
#include "net_def.h"
#include "net_ip.h"
#include "wifi_api.h"
#include "wifi_manager/wifi_manager.h"

#define TARGET_WIFI_SSID            "YOUR_WIFI_SSID"
#define TARGET_WIFI_PWD             "YOUR_WIFI_PASSWORD"

#define WIFI_PS_LISTEN_INTERVAL        10
#define WIFI_WAIT_TIMEOUT_S            30
#define CP_CONTEXT_LOG_MS              5000
#define AP_PM_LOCK_TEST_TASK_STACK_SIZE 1024
#define AP_PM_LOCK_TEST_TASK_PRIORITY   3
#define CP_CONTEXT_MAGIC               0x574D4752U
#define CP_CONTEXT_SEED                0x6D677200U

#ifndef EXPECTED_CP_FLASH_BASE
#define EXPECTED_CP_FLASH_BASE         0x30100000U
#endif

#ifndef EXPECTED_CP_PSRAM_BASE
#define EXPECTED_CP_PSRAM_BASE         0x28400000U
#endif

#ifndef EXPECTED_CP_PSRAM_SIZE
#define EXPECTED_CP_PSRAM_SIZE         0x00400000U
#endif

_Static_assert(CONFIG_MEM_FLASH_BASE == EXPECTED_CP_FLASH_BASE,
               "CP flash base must match top-level CMake/remote memap");
_Static_assert(CONFIG_MEM_PSRAM_BASE == EXPECTED_CP_PSRAM_BASE,
               "CP PSRAM base must be 0x28400000");
_Static_assert(CONFIG_MEM_PSRAM_SIZE == EXPECTED_CP_PSRAM_SIZE,
               "CP PSRAM size must be 4M");

static mac_manager_t *g_mac_manager;
static volatile bool g_wifi_connected;
static volatile bool g_ip_ready;
static bool g_low_power_enabled;
static volatile uint32_t g_cp_magic;
static volatile uint32_t g_cp_counter;
static volatile uint32_t g_cp_checksum;
static volatile uint32_t g_cp_failed;

void lisa_uart1_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 4, CSK_IOMUX_FUNC_ALTER3);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 5, CSK_IOMUX_FUNC_ALTER3);
}

static const char *wakeup_cause_str(lisa_pm_wakeup_cause_t cause)
{
    switch (cause) {
    case LISA_PM_WAKEUP_TIMER:   return "TIMER";
    case LISA_PM_WAKEUP_RTC:     return "RTC";
    case LISA_PM_WAKEUP_BT:      return "BT";
    case LISA_PM_WAKEUP_WIFI:    return "WIFI";
    case LISA_PM_WAKEUP_GPIO:    return "GPIO";
    default:                     return "UNKNOWN";
    }
}

static uint32_t cp_checksum(uint32_t counter)
{
    return CP_CONTEXT_SEED ^ (counter * 2246822519UL) ^ (counter << 7);
}

static void cp_context_init(void)
{
    g_cp_magic = CP_CONTEXT_MAGIC;
    g_cp_counter = 0;
    g_cp_checksum = cp_checksum(0);
    g_cp_failed = 0;
}

static void cp_context_step(void)
{
    uint32_t counter = g_cp_counter;
    uint32_t expected = cp_checksum(counter);

    if ((g_cp_magic != CP_CONTEXT_MAGIC) || (g_cp_checksum != expected)) {
        g_cp_failed = 1;
        LOGE("CP CTX CHECK FAILED: magic=0x%08lx counter=%lu checksum=0x%08lx expected=0x%08lx",
             (unsigned long)g_cp_magic,
             (unsigned long)counter,
             (unsigned long)g_cp_checksum,
             (unsigned long)expected);
        return;
    }

    counter++;
    g_cp_counter = counter;
    g_cp_checksum = cp_checksum(counter);
    LOGI("CP ctx alive: counter=%lu wifi=%d ip=%d lp=%d wake=%s checksum=0x%08lx",
         (unsigned long)counter,
         (int)g_wifi_connected,
         (int)g_ip_ready,
         (int)g_low_power_enabled,
         wakeup_cause_str(lisa_pm_get_wakeup_cause()),
         (unsigned long)g_cp_checksum);
}

static int enable_auto_light_sleep(void)
{
    if (g_low_power_enabled) {
        return 0;
    }

    if (net_enable_keep_alive() != 0) {
        LOGE("net_enable_keep_alive failed");
        return -1;
    }

    if (lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP) != 0) {
        LOGE("set AUTO_LIGHT_SLEEP failed");
        net_disable_keep_alive();
        return -1;
    }

    g_low_power_enabled = true;
    LOGI("AUTO_LIGHT_SLEEP enabled by wifi_mgr path, listen interval=%d",
         WIFI_PS_LISTEN_INTERVAL);
    return 0;
}

static void disable_auto_light_sleep(void)
{
    if (!g_low_power_enabled) {
        return;
    }

    lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_ACTIVE);
    net_disable_keep_alive();
    g_low_power_enabled = false;
    LOGI("AUTO_LIGHT_SLEEP disabled");
}

static int8_t custom_get_wifi_mac(uint8_t mac[6])
{
    int8_t ret;

    if ((mac == NULL) || (g_mac_manager == NULL)) {
        return -1;
    }

    ret = mac_manager_get(g_mac_manager, mac, 6);
    LOGI("custom MAC ret=%d %02X:%02X:%02X:%02X:%02X:%02X",
         ret, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return ret;
}

static void dhcp_status_callback(int vif, bool success, uint32_t ip,
                                 uint32_t mask, uint32_t gw, void *arg)
{
    (void)mask;
    (void)gw;
    (void)arg;

    if (success) {
        g_ip_ready = true;
        LOGI("DHCP success on VIF-%d: %d.%d.%d.%d",
             vif,
             ip & 0xff,
             (ip >> 8) & 0xff,
             (ip >> 16) & 0xff,
             (ip >> 24) & 0xff);
        enable_auto_light_sleep();
    } else {
        g_ip_ready = false;
        disable_auto_light_sleep();
        LOGI("DHCP failed on VIF-%d", vif);
    }
}

static void wifi_mgr_connection_cb(wifi_mgr_connection_info_t *connection_info,
                                   void *arg)
{
    net_if_t *nif;

    (void)arg;

    if (connection_info == NULL) {
        return;
    }

    LOGI("wifi_mgr connection status=%d reason=%d",
         connection_info->status, connection_info->reason);

    switch (connection_info->status) {
    case WIFI_MGR_STA_CONNECTED:
        g_wifi_connected = true;
        LOGI("WiFi connected, starting network interface");
        nif = net_if_get(WIFI_VIF_STA_IDX);
        net_if_up(nif);
        if (!nif->static_ip) {
            ls_dhcpc_start(WIFI_VIF_STA_IDX);
        } else {
            g_ip_ready = true;
            enable_auto_light_sleep();
        }
        break;

    case WIFI_MGR_STA_CONNECT_FAILED:
        LOGE("WiFi manager connect failed, reason=%d", connection_info->reason);
        disable_auto_light_sleep();
        g_wifi_connected = false;
        g_ip_ready = false;
        break;

    case WIFI_MGR_STA_DISCONNECTED:
        LOGI("WiFi disconnected, stopping network interface");
        disable_auto_light_sleep();
        g_wifi_connected = false;
        g_ip_ready = false;
        ls_dhcpc_stop(WIFI_VIF_STA_IDX);
        net_if_down(net_if_get(WIFI_VIF_STA_IDX));
        break;

    case WIFI_MGR_STA_CONNECTING:
        LOGI("WiFi connecting...");
        break;

    default:
        break;
    }
}

static int wifi_mgr_connect_target_ap(void)
{
    wifi_mgr_sta_config_t cfg = {
        .ssid = TARGET_WIFI_SSID,
        .pwd = TARGET_WIFI_PWD,
    };
    int ret;

    ret = wifi_mgr_sta_connect(&cfg, false);
    if (ret != 0) {
        LOGE("wifi_mgr_sta_connect failed: %d", ret);
        return ret;
    }

    LOGI("wifi_mgr_sta_connect done: ssid=%s", TARGET_WIFI_SSID);
    return 0;
}

static void cb_lisa_wifi_init_done(void)
{
    int32_t ret;
    lisa_pm_wifi_ps_config_t ps_cfg = {
        .listen_interval = WIFI_PS_LISTEN_INTERVAL,
    };
    LOGI("lisa_wifi init done");

    lisa_kv_init();

    wifi_mgr_init(wifi_mgr_ops_get());
    wifi_mgr_sta_enable();
    wifi_mgr_sta_add_connection_cb(wifi_mgr_connection_cb, NULL);

    /* LISTEN mode must be configured before the station connects. */
    ret = lisa_pm_wifi_set_ps_mode(LISA_PM_WIFI_PS_LISTEN, &ps_cfg);
    if (ret != 0) {
        LOGE("set WiFi LISTEN power save failed: %ld", (long)ret);
    }

    if (wifi_mgr_connect_target_ap() != 0) {
        return;
    }
}

static int wait_for_wifi_ready(void)
{
    int timeout = WIFI_WAIT_TIMEOUT_S;

    LOGI("Waiting for WiFi + IP...");
    while (timeout > 0) {
        if (g_wifi_connected && g_ip_ready) {
            LOGI("WiFi connected and IP obtained");
            return 0;
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
        timeout--;
        if ((timeout % 5) == 0) {
            LOGI("Waiting... wifi=%d ip=%d timeout=%d",
                 (int)g_wifi_connected, (int)g_ip_ready, timeout);
        }
    }

    LOGE("WiFi/IP wait timeout");
    return -1;
}

static void log_ap_pm_lock_state(const char *tag)
{
    lisa_pm_remote_lock_state_t state;
    int32_t ret;

    ret = lisa_pm_remote_lock_get_state(&state);
    if (ret != 0) {
        LOGE("lisa_pm remote lock state %s failed: %ld", tag, (long)ret);
        return;
    }

    LOGI("lisa_pm remote lock state %s: locked=%lu",
         tag,
         (unsigned long)state.locked);
}

static void ap_pm_lock_test_task(void *arg)
{
    int32_t ret;

    (void)arg;

    vTaskDelay(pdMS_TO_TICKS(8000));

    while (1) {
        ret = lisa_pm_remote_lock_acquire();
        LOGI("lisa_pm remote lock acquire normal ret=%ld", (long)ret);
        log_ap_pm_lock_state("after normal acquire");
        vTaskDelay(pdMS_TO_TICKS(1000));

        ret = lisa_pm_remote_lock_release();
        LOGI("lisa_pm remote lock release normal ret=%ld", (long)ret);
        log_ap_pm_lock_state("after normal release");
        vTaskDelay(pdMS_TO_TICKS(3000));

        ret = lisa_pm_remote_lock_acquire();
        LOGI("lisa_pm remote lock acquire reentry-1 ret=%ld", (long)ret);
        vTaskDelay(pdMS_TO_TICKS(1000));
        ret = lisa_pm_remote_lock_acquire();
        LOGI("lisa_pm remote lock acquire reentry-2 ret=%ld", (long)ret);
        log_ap_pm_lock_state("after reentry refresh");
        ret = lisa_pm_remote_lock_release();
        LOGI("lisa_pm remote lock release reentry ret=%ld", (long)ret);
        log_ap_pm_lock_state("after reentry release");

        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}

int main(int argc, char **argv)
{
    lisa_wifi_ops_t ops = {
        .init_done = cb_lisa_wifi_init_done,
        .custom_mac = custom_get_wifi_mac,
    };
    mac_manager_config_t mcfg = {
        .random_mac_if_mac_invalid = false,
    };

    (void)argc;
    (void)argv;

    LOGI("=== lisa_pm dual_core wifi_mgr CP ===");

    if (lisa_pm_init() != 0) {
        LOGE("lisa_pm_init failed");
        return -1;
    }

    cp_context_init();

    g_mac_manager = mac_manager_init(mac_manager_ops_get()->mem_ops,
                                     mac_manager_ops_get()->content_ops,
                                     &mcfg);
    if (g_mac_manager == NULL) {
        LOGE("mac_manager_init failed");
        return -1;
    }

    net_dhcp_register_status_callback(dhcp_status_callback, NULL);

    if (lisa_wifi_init(&ops) != 0) {
        LOGE("lisa_wifi_init failed");
        return -1;
    }

    (void)wait_for_wifi_ready();

    if (xTaskCreate(ap_pm_lock_test_task,
                    "ap_pm_lock_test",
                    AP_PM_LOCK_TEST_TASK_STACK_SIZE,
                    NULL,
                    AP_PM_LOCK_TEST_TASK_PRIORITY,
                    NULL) != pdPASS) {
        LOGE("AP pm lock test task create failed");
        return -1;
    }

    while (1) {
        if (g_wifi_connected && g_ip_ready && !g_low_power_enabled) {
            enable_auto_light_sleep();
        }

        cp_context_step();
        vTaskDelay(pdMS_TO_TICKS(CP_CONTEXT_LOG_MS));
    }

    return 0;
}
