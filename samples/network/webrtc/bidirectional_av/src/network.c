/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "webrtc_net"
#include <lisa_log.h>

#include "network.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "FreeRTOS.h"
#include "lisa_kv.h"
#include "lisa_sntp.h"
#include "lisa_wifi.h"
#include "mac_manager.h"
#include "mac_manager_ops.h"
#include "net_al.h"
#include "net_def.h"
#include "platform_time.h"
#include "task.h"
#include "wifi_manager/wifi_manager.h"

#define WIFI_RECONNECT_INTERVAL_MS 2000U
#define WIFI_AP_LIST_SIZE 10U
#define SNTP_TIMEOUT_MS 5000U

static mac_manager_t *mac_manager;
static volatile bool wifi_connected;
static volatile bool dhcp_ready;
static volatile bool wifi_stack_ready;
static wifi_mgr_sta_config_t saved_aps[WIFI_AP_LIST_SIZE];

static int8_t get_wifi_mac(uint8_t mac[6])
{
    if (mac == NULL || mac_manager == NULL) {
        return -1;
    }
    return mac_manager_get(mac_manager, mac, 6U);
}

static void dhcp_status_callback(int vif_idx, bool success, uint32_t ip_addr,
                                 uint32_t netmask, uint32_t gateway, void *arg)
{
    (void)netmask;
    (void)gateway;
    (void)arg;

    dhcp_ready = success;
    if (success) {
        LOGI("DHCP ready on VIF-%d: %u.%u.%u.%u", vif_idx,
             ip_addr & 0xffU, (ip_addr >> 8) & 0xffU,
             (ip_addr >> 16) & 0xffU, (ip_addr >> 24) & 0xffU);
    } else {
        LOGW("DHCP failed on VIF-%d", vif_idx);
    }
}

static void wifi_status_callback(wifi_mgr_connection_info_t *info, void *arg)
{
    net_if_t *net_if;

    (void)arg;
    if (info == NULL) {
        return;
    }

    switch (info->status) {
    case WIFI_MGR_STA_CONNECTED:
        wifi_connected = true;
        dhcp_ready = false;
        net_if = net_if_get(WIFI_VIF_STA_IDX);
        if (net_if != NULL) {
            net_if_up(net_if);
            if (!net_if->static_ip) {
                ls_dhcpc_start(WIFI_VIF_STA_IDX);
            }
        }
        LOGI("WiFi associated, waiting for DHCP");
        break;
    case WIFI_MGR_STA_DISCONNECTED:
    case WIFI_MGR_STA_CONNECT_FAILED:
        wifi_connected = false;
        dhcp_ready = false;
        ls_dhcpc_stop(WIFI_VIF_STA_IDX);
        net_if = net_if_get(WIFI_VIF_STA_IDX);
        if (net_if != NULL) {
            net_if_down(net_if);
        }
        LOGW("WiFi unavailable, status=%d reason=%d", info->status, info->reason);
        break;
    default:
        break;
    }
}

static void start_wifi_manager(void)
{
    wifi_mgr_sta_config_t config;
    wifi_mgr_autoconn_config_t auto_config = {
        .interval_ms = WIFI_RECONNECT_INTERVAL_MS,
    };
    int count;
    int ret;

    if (lisa_kv_init() != 0) {
        LOGE("KV initialization failed");
        return;
    }
    if (wifi_mgr_init(wifi_mgr_ops_get()) != 0 || wifi_mgr_sta_enable() != 0 ||
        wifi_mgr_sta_add_connection_cb(wifi_status_callback, NULL) != 0) {
        LOGE("WiFi manager initialization failed");
        return;
    }

    memset(&config, 0, sizeof(config));
    strncpy(config.ssid, CONFIG_WEBRTC_WIFI_SSID, sizeof(config.ssid) - 1U);
    strncpy(config.pwd, CONFIG_WEBRTC_WIFI_PASSWORD, sizeof(config.pwd) - 1U);

    count = wifi_mgr_storage_search_ap(saved_aps, WIFI_AP_LIST_SIZE, SEARCH_ALL, NULL);
    for (int i = 0; i < count; ++i) {
        if (strncmp(saved_aps[i].ssid, config.ssid, sizeof(config.ssid)) == 0) {
            (void)wifi_mgr_storage_delete_ap(&saved_aps[i]);
        }
    }
    ret = wifi_mgr_storage_save_ap(&config);
    if (ret != 0) {
        LOGW("Saving WiFi configuration returned %d", ret);
    }
    ret = wifi_mgr_auto_connect_start(&auto_config);
    if (ret != 0) {
        LOGE("Starting WiFi auto-connect failed: %d", ret);
        return;
    }
    wifi_stack_ready = true;
    LOGI("WiFi auto-connect started for SSID '%s'", config.ssid);
}

static void wifi_init_done(void)
{
    start_wifi_manager();
}

int webrtc_network_init(void)
{
    mac_manager_config_t mac_config = {.random_mac_if_mac_invalid = false};
    lisa_wifi_ops_t wifi_ops = {
        .init_done = wifi_init_done,
        .custom_mac = get_wifi_mac,
    };

    if (strcmp(CONFIG_WEBRTC_WIFI_SSID, "your_wifi_ssid") == 0) {
        LOGE("Configure WEBRTC_WIFI_SSID and WEBRTC_WIFI_PASSWORD first");
        return -1;
    }

    mac_manager = mac_manager_init(mac_manager_ops_get()->mem_ops,
                                   mac_manager_ops_get()->content_ops,
                                   &mac_config);
    if (mac_manager == NULL) {
        LOGE("MAC manager initialization failed");
        return -1;
    }

    net_dhcp_register_status_callback(dhcp_status_callback, NULL);
    if (lisa_wifi_init(&wifi_ops) != 0) {
        LOGE("WiFi initialization failed");
        return -1;
    }
    return 0;
}

bool webrtc_network_is_ready(void)
{
    return wifi_stack_ready && wifi_connected && dhcp_ready;
}

int webrtc_network_wait_ready(uint32_t timeout_ms)
{
    TickType_t start = xTaskGetTickCount();
    TickType_t timeout = pdMS_TO_TICKS(timeout_ms);

    while (!webrtc_network_is_ready()) {
        if (timeout_ms != 0U && xTaskGetTickCount() - start >= timeout) {
            return -1;
        }
        vTaskDelay(pdMS_TO_TICKS(100U));
    }
    return 0;
}

int webrtc_network_sync_time(void)
{
    static const char *servers[] = {
        "ntp.aliyun.com",
        "ntp.tencent.com",
        "time.cloudflare.com",
    };
    struct lisa_sntp_time network_time;
    int ret;

    if (!webrtc_network_is_ready()) {
        return -1;
    }

    ret = lisa_sntp_query(servers, (int)(sizeof(servers) / sizeof(servers[0])),
                          SNTP_TIMEOUT_MS, &network_time);
    if (ret != 0) {
        LOGE("SNTP query failed: %d", ret);
        return ret;
    }

    webrtc_platform_time_set(network_time.sec, network_time.nsec);
    LOGI("System time synchronized: %llu.%03u UTC",
         (unsigned long long)network_time.sec, network_time.nsec / 1000000U);
    return 0;
}
