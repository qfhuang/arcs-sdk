/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "semphr.h"
#include "task.h"

#define LOG_TAG "ap_sta_switch"
#include <lisa_log.h>

#include "lisa_kv.h"
#include "lisa_wifi.h"
#include "ls_wifi_type.h"
#include "mac_manager.h"
#include "mac_manager_ops.h"
#include "net_al.h"
#include "net_ip.h"
#include "wifi_manager/wifi_manager.h"

#define TEST_STA_SSID       "listenai"
#define TEST_STA_PASSWORD   "listenai"
#define TEST_AP_SSID        "ARCS_SWITCH_AP"
#define TEST_AP_PASSWORD    "12345678"
#define TEST_AP_CHANNEL     6
#define TEST_AP_MAX_STA     4
#define TEST_WIFI_TIMEOUT   pdMS_TO_TICKS(20000)

static mac_manager_t *s_mac_manager;
static SemaphoreHandle_t s_wifi_ready;
static SemaphoreHandle_t s_sta_connected;
static SemaphoreHandle_t s_sta_disconnected;
static SemaphoreHandle_t s_ap_started;
static SemaphoreHandle_t s_ap_stopped;
static bool s_test_failed;

static void test_fail(const char *step, int ret)
{
    s_test_failed = true;
    LOGE("[FAIL] %s ret=%d", step, ret);
}

static void test_pass(const char *step)
{
    LOGI("[PASS] %s", step);
}

static int8_t custom_get_wifi_mac(uint8_t mac[6])
{
    if (mac == NULL || s_mac_manager == NULL) {
        return -1;
    }

    return mac_manager_get(s_mac_manager, mac, 6);
}

static void wifi_init_done_cb(void)
{
    LOGI("lisa_wifi_init_done");
    xSemaphoreGive(s_wifi_ready);
}

static void sta_connection_cb(wifi_mgr_connection_info_t *info, void *arg)
{
    (void)arg;

    if (info == NULL) {
        return;
    }

    switch (info->status) {
    case WIFI_MGR_STA_CONNECTED:
        LOGI("STA connected");
        net_if_up(net_if_get(WIFI_VIF_STA_IDX));
        (void)ls_dhcpc_start(WIFI_VIF_STA_IDX);
        xSemaphoreGive(s_sta_connected);
        break;
    case WIFI_MGR_STA_DISCONNECTED:
        LOGI("STA disconnected");
        ls_dhcpc_stop(WIFI_VIF_STA_IDX);
        net_if_down(net_if_get(WIFI_VIF_STA_IDX));
        xSemaphoreGive(s_sta_disconnected);
        break;
    case WIFI_MGR_STA_CONNECT_FAILED:
        LOGE("STA connect failed reason=%d", info->reason);
        xSemaphoreGive(s_sta_disconnected);
        break;
    case WIFI_MGR_STA_CONNECTING:
        LOGI("STA connecting");
        break;
    default:
        break;
    }
}

static void ap_event_cb(wifi_mgr_ap_event_info_t *info, void *arg)
{
    (void)arg;

    if (info == NULL) {
        return;
    }

    switch (info->event) {
    case WIFI_MGR_AP_EVT_STARTED:
        if (info->ap_info != NULL) {
            LOGI("AP started ssid=%s bssid=%s channel=%u",
                 info->ap_info->ssid, info->ap_info->bssid, info->ap_info->channel);
        } else {
            LOGI("AP started");
        }
        net_if_up(net_if_get(WIFI_VIF_AP_IDX));
        LOGI("DHCPS start ret=%d", ls_dhcps_start(WIFI_VIF_AP_IDX));
        xSemaphoreGive(s_ap_started);
        break;
    case WIFI_MGR_AP_EVT_STOPPED:
        LOGI("AP stopped");
        ls_dhcps_stop();
        net_if_down(net_if_get(WIFI_VIF_AP_IDX));
        xSemaphoreGive(s_ap_stopped);
        break;
    default:
        break;
    }
}

static int wait_for_sem(SemaphoreHandle_t sem, const char *step)
{
    if (xSemaphoreTake(sem, TEST_WIFI_TIMEOUT) != pdTRUE) {
        test_fail(step, -ETIMEDOUT);
        return -ETIMEDOUT;
    }

    test_pass(step);
    return 0;
}

static int start_ap(void)
{
    wifi_mgr_ap_config_t cfg = {
        .ssid = TEST_AP_SSID,
        .pwd = TEST_AP_PASSWORD,
        .channel = TEST_AP_CHANNEL,
        .max_sta_num = TEST_AP_MAX_STA,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };

    int ret = wifi_mgr_ap_start(&cfg, false);
    if (ret != 0) {
        test_fail("wifi_mgr_ap_start", ret);
        return ret;
    }

    return wait_for_sem(s_ap_started, "AP started");
}

static int stop_ap(void)
{
    int ret = wifi_mgr_ap_stop(false);
    if (ret != 0) {
        test_fail("wifi_mgr_ap_stop", ret);
        return ret;
    }

    return wait_for_sem(s_ap_stopped, "AP stopped");
}

static int connect_sta(void)
{
    wifi_mgr_sta_config_t cfg = {
        .ssid = TEST_STA_SSID,
        .pwd = TEST_STA_PASSWORD,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_AUTO,
    };

    int ret = wifi_mgr_sta_connect(&cfg, false);
    if (ret != 0) {
        test_fail("wifi_mgr_sta_connect", ret);
        return ret;
    }

    return wait_for_sem(s_sta_connected, "STA connected");
}

static int disconnect_sta(void)
{
    int ret = wifi_mgr_sta_disconnect(false);
    if (ret != 0) {
        test_fail("wifi_mgr_sta_disconnect", ret);
        return ret;
    }

    return wait_for_sem(s_sta_disconnected, "STA disconnected");
}

static int expect_sta_blocked_while_ap_active(void)
{
    wifi_mgr_sta_config_t cfg = {
        .ssid = TEST_STA_SSID,
        .pwd = TEST_STA_PASSWORD,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_AUTO,
    };

    int ret = wifi_mgr_sta_connect(&cfg, false);
    if (ret != -EBUSY) {
        test_fail("STA blocked while AP active", ret);
        return -EINVAL;
    }

    test_pass("STA blocked while AP active");
    return 0;
}

static int expect_ap_blocked_while_sta_active(void)
{
    wifi_mgr_ap_config_t cfg = {
        .ssid = TEST_AP_SSID,
        .pwd = TEST_AP_PASSWORD,
        .channel = TEST_AP_CHANNEL,
        .max_sta_num = TEST_AP_MAX_STA,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };

    int ret = wifi_mgr_ap_start(&cfg, false);
    if (ret != -EBUSY) {
        test_fail("AP blocked while STA active", ret);
        return -EINVAL;
    }

    test_pass("AP blocked while STA active");
    return 0;
}

static int run_switch_test(void)
{
    int ret;

    ret = start_ap();
    if (ret != 0) {
        return ret;
    }
    ret = expect_sta_blocked_while_ap_active();
    if (ret != 0) {
        return ret;
    }
    ret = stop_ap();
    if (ret != 0) {
        return ret;
    }

    ret = wifi_mgr_sta_enable();
    if (ret != 0) {
        test_fail("wifi_mgr_sta_enable", ret);
        return ret;
    }
    test_pass("STA enabled");

    ret = connect_sta();
    if (ret != 0) {
        return ret;
    }
    ret = expect_ap_blocked_while_sta_active();
    if (ret != 0) {
        return ret;
    }
    ret = disconnect_sta();
    if (ret != 0) {
        return ret;
    }

    ret = start_ap();
    if (ret != 0) {
        return ret;
    }
    ret = stop_ap();
    if (ret != 0) {
        return ret;
    }

    return 0;
}

static void test_task(void *arg)
{
    (void)arg;

    int ret = wait_for_sem(s_wifi_ready, "WiFi init done");
    if (ret != 0) {
        goto out;
    }

    ret = wifi_mgr_init(wifi_mgr_ops_get());
    if (ret != 0) {
        test_fail("wifi_mgr_init", ret);
        goto out;
    }

    ret = wifi_mgr_sta_add_connection_cb(sta_connection_cb, NULL);
    if (ret != 0) {
        test_fail("wifi_mgr_sta_add_connection_cb", ret);
        goto out;
    }

    ret = wifi_mgr_ap_add_event_cb(ap_event_cb, NULL);
    if (ret != 0) {
        test_fail("wifi_mgr_ap_add_event_cb", ret);
        goto out;
    }

    ret = run_switch_test();

out:
    if (ret == 0 && !s_test_failed) {
        LOGI("AP STA switch test PASSED");
    } else {
        LOGE("AP STA switch test FAILED ret=%d", ret);
    }

    vTaskDelete(NULL);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LOGI("=== WiFi Manager AP/STA switch test ===");

    s_wifi_ready = xSemaphoreCreateBinary();
    s_sta_connected = xSemaphoreCreateBinary();
    s_sta_disconnected = xSemaphoreCreateBinary();
    s_ap_started = xSemaphoreCreateBinary();
    s_ap_stopped = xSemaphoreCreateBinary();
    if (s_wifi_ready == NULL || s_sta_connected == NULL ||
        s_sta_disconnected == NULL || s_ap_started == NULL ||
        s_ap_stopped == NULL) {
        LOGE("create semaphore failed");
        return -1;
    }

    mac_manager_config_t mac_cfg = {
        .random_mac_if_mac_invalid = false,
    };
    s_mac_manager = mac_manager_init(mac_manager_ops_get()->mem_ops,
                                     mac_manager_ops_get()->content_ops,
                                     &mac_cfg);
    if (s_mac_manager == NULL) {
        LOGE("mac_manager_init failed");
        return -1;
    }

    lisa_kv_init();

    lisa_wifi_ops_t wifi_ops = {
        .custom_mac = custom_get_wifi_mac,
        .init_done = wifi_init_done_cb,
    };
    int ret = lisa_wifi_init(&wifi_ops);
    if (ret != 0) {
        LOGE("lisa_wifi_init failed: %d", ret);
        return ret;
    }

    if (xTaskCreate(test_task, "ap_sta_switch", 4096, NULL,
                    tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        LOGE("create test task failed");
        return -1;
    }

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    return 0;
}
