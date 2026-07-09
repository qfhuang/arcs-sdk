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
#define TEST_AUTO_CONNECT_INTERVAL_MS  1000
#define TEST_STORAGE_AP_MAX    16

static mac_manager_t *s_mac_manager;
static SemaphoreHandle_t s_wifi_ready;
static SemaphoreHandle_t s_sta_connected;
static SemaphoreHandle_t s_sta_disconnected;
static SemaphoreHandle_t s_ap_started;
static SemaphoreHandle_t s_ap_stopped;
static wifi_mgr_sta_config_t s_saved_aps[TEST_STORAGE_AP_MAX];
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

static int wait_for_sta_disconnected(const char *step)
{
    if (xSemaphoreTake(s_sta_disconnected, TEST_WIFI_TIMEOUT) == pdTRUE) {
        test_pass(step);
        return 0;
    }

    test_fail(step, -ETIMEDOUT);
    return -ETIMEDOUT;
}

static int clear_target_ap(void)
{
    memset(s_saved_aps, 0, sizeof(s_saved_aps));
    int count = wifi_mgr_storage_search_ap(s_saved_aps, TEST_STORAGE_AP_MAX,
                                           SEARCH_BY_SSID, (void *)TEST_STA_SSID);
    if (count < 0) {
        test_fail("wifi_mgr_storage_search_ap", count);
        return count;
    }

    int delete_count = (count < TEST_STORAGE_AP_MAX) ? count : TEST_STORAGE_AP_MAX;
    for (int idx = 0; idx < delete_count; idx++) {
        int ret = wifi_mgr_storage_delete_ap(&s_saved_aps[idx]);
        if (ret != 0 && ret != -ENOENT) {
            test_fail("wifi_mgr_storage_delete_ap", ret);
            return ret;
        }
    }

    test_pass("Target AP storage cleared");
    return 0;
}

static int save_target_ap(void)
{
    wifi_mgr_sta_config_t cfg = {
        .ssid = TEST_STA_SSID,
        .pwd = TEST_STA_PASSWORD,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_AUTO,
    };

    int ret = wifi_mgr_storage_save_ap(&cfg);
    if (ret != 0) {
        test_fail("wifi_mgr_storage_save_ap", ret);
        return ret;
    }

    test_pass("Target AP saved");
    return 0;
}

static int verify_connected_ssid(const char *step)
{
    wifi_mgr_sta_config_t connected = {0};
    int ret = wifi_mgr_sta_get_connected_info(&connected);
    if (ret != 0) {
        test_fail("wifi_mgr_sta_get_connected_info", ret);
        return ret;
    }

    if (strcmp(connected.ssid, TEST_STA_SSID) != 0) {
        LOGE("connected unexpected ssid=%s expected=%s", connected.ssid, TEST_STA_SSID);
        test_fail(step, -EINVAL);
        return -EINVAL;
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

static int connect_sta_by_auto_connect(void)
{
    wifi_mgr_autoconn_config_t cfg = {
        .interval_ms = TEST_AUTO_CONNECT_INTERVAL_MS,
        .max_interval_ms = TEST_AUTO_CONNECT_INTERVAL_MS,
    };

    (void)xSemaphoreTake(s_sta_connected, 0);
    (void)xSemaphoreTake(s_sta_disconnected, 0);

    int ret = wifi_mgr_auto_connect_start(&cfg);
    if (ret != 0) {
        test_fail("wifi_mgr_auto_connect_start", ret);
        return ret;
    }

    ret = wait_for_sem(s_sta_connected, "STA connected by auto connect");
    if (ret != 0) {
        (void)wifi_mgr_auto_connect_stop();
        return ret;
    }

    return verify_connected_ssid("Connected target SSID");
}

static int enter_ap_mode(void)
{
    (void)xSemaphoreTake(s_sta_disconnected, 0);

    int ret = wifi_mgr_set_mode(WIFI_MGR_MODE_AP);
    if (ret != 0) {
        test_fail("wifi_mgr_set_mode AP", ret);
        return ret;
    }

    return wait_for_sta_disconnected("STA disconnected before AP");
}

static int run_switch_test(void)
{
    int ret;

    ret = clear_target_ap();
    if (ret != 0) {
        return ret;
    }
    ret = save_target_ap();
    if (ret != 0) {
        return ret;
    }

    ret = wifi_mgr_sta_enable();
    if (ret != 0) {
        test_fail("wifi_mgr_sta_enable", ret);
        return ret;
    }
    test_pass("STA enabled");

    ret = connect_sta_by_auto_connect();
    if (ret != 0) {
        return ret;
    }
    test_pass("Sta mode connected SSID successfully");

    ret = enter_ap_mode();
    if (ret != 0) {
        return ret;
    }

    ret = start_ap();
    if (ret != 0) {
        return ret;
    }
    test_pass("Enter AP mode successfully");

    ret = stop_ap();
    if (ret != 0) {
        return ret;
    }

    ret = wifi_mgr_set_mode(WIFI_MGR_MODE_STA);
    if (ret != 0) {
        test_fail("wifi_mgr_set_mode STA", ret);
        return ret;
    }
    test_pass("STA enabled after AP");

    (void)xSemaphoreTake(s_sta_connected, 0);
    (void)xSemaphoreTake(s_sta_disconnected, 0);
    ret = wait_for_sem(s_sta_connected, "STA connected by restored auto connect");
    if (ret != 0) {
        return ret;
    }
    ret = verify_connected_ssid("Connected target SSID after AP");
    if (ret != 0) {
        return ret;
    }
    test_pass("Switch back to STA mode and connect SSID successfully");

    LOGI("Sta 模式连接ssid成功，进入AP模式成功， 切回sta模式连接ssid成功。");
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
