/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>

#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"

#define LOG_TAG "wifi_softap"
#include <lisa_log.h>

#include "lisa_kv.h"
#include "lisa_wifi.h"
#include "ls_wifi_type.h"
#include "mac_manager.h"
#include "mac_manager_ops.h"
#include "net_al.h"
#include "net_ip.h"
#include "wifi_manager/wifi_manager.h"

#define SOFTAP_SSID       "ARCS_SOFTAP"
#define SOFTAP_PASSWORD   "12345678"
#define SOFTAP_CHANNEL    6
#define SOFTAP_MAX_STA    4

static mac_manager_t *s_mac_manager;
static SemaphoreHandle_t s_wifi_ready;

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

static void softap_event_cb(wifi_mgr_ap_event_info_t *info, void *arg)
{
    (void)arg;

    if (info == NULL) {
        return;
    }

    switch (info->event) {
    case WIFI_MGR_AP_EVT_STARTED:
        if (info->ap_info != NULL) {
            LOGI("SoftAP started: ssid=%s bssid=%s channel=%u",
                 info->ap_info->ssid, info->ap_info->bssid, info->ap_info->channel);
        } else {
            LOGI("SoftAP started");
        }
        net_if_up(net_if_get(WIFI_VIF_AP_IDX));
        LOGI("DHCPS start ret=%d", ls_dhcps_start(WIFI_VIF_AP_IDX));
        break;

    case WIFI_MGR_AP_EVT_STOPPED:
        LOGI("SoftAP stopped");
        ls_dhcps_stop();
        net_if_down(net_if_get(WIFI_VIF_AP_IDX));
        break;

    case WIFI_MGR_AP_EVT_STA_JOINED:
        if (info->sta_info != NULL) {
            LOGI("STA joined: idx=%u mac=%s aid=%u",
                 info->sta_info->sta_idx, info->sta_info->mac, info->sta_info->aid);
        }
        break;

    case WIFI_MGR_AP_EVT_STA_LEFT:
        if (info->sta_info != NULL) {
            LOGI("STA left: idx=%u mac=%s aid=%u",
                 info->sta_info->sta_idx, info->sta_info->mac, info->sta_info->aid);
        }
        break;

    default:
        break;
    }
}

static int softap_start(void)
{
    wifi_mgr_ap_config_t cfg = {
        .ssid = SOFTAP_SSID,
        .pwd = SOFTAP_PASSWORD,
        .channel = SOFTAP_CHANNEL,
        .max_sta_num = SOFTAP_MAX_STA,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };

    int ret = wifi_mgr_init(wifi_mgr_ops_get());
    if (ret != 0) {
        LOGE("wifi_mgr_init failed: %d", ret);
        return ret;
    }

    ret = wifi_mgr_ap_add_event_cb(softap_event_cb, NULL);
    if (ret != 0) {
        LOGE("wifi_mgr_ap_add_event_cb failed: %d", ret);
        return ret;
    }

    ret = wifi_mgr_set_mode(WIFI_MGR_MODE_AP);
    if (ret != 0) {
        LOGE("wifi_mgr_set_mode AP failed: %d", ret);
        return ret;
    }

    ret = wifi_mgr_ap_start(&cfg, false);
    if (ret != 0) {
        LOGE("wifi_mgr_ap_start failed: %d", ret);
        return ret;
    }

    LOGI("Scan this AP from PC WiFi: SSID=%s PASSWORD=%s", SOFTAP_SSID, SOFTAP_PASSWORD);
    return 0;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    LOGI("=== WiFi Manager SoftAP sample ===");

    s_wifi_ready = xSemaphoreCreateBinary();
    if (s_wifi_ready == NULL) {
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

    if (xSemaphoreTake(s_wifi_ready, pdMS_TO_TICKS(10000)) != pdTRUE) {
        LOGE("wifi init timeout");
        return -1;
    }

    ret = softap_start();
    if (ret != 0) {
        return ret;
    }

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
    }

    return 0;
}
