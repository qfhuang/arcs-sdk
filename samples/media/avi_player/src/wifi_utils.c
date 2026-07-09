/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wifi_utils.h"

#if defined(CONFIG_AVI_PLAYER_HTTP_RANGE)

#include "lisa_kv.h"
#include "mac_manager.h"
#include "mac_manager_ops.h"
#include "wifi_manager/wifi_manager.h"
#include "wifi_manager/wifi_manager_ops.h"
#include "lisa_wifi.h"
#include "ls_wifi_type.h"
#include "net_al.h"
#include "net_def.h"
#include "lisa_thread.h"
#include <errno.h>
#include <string.h>

#ifdef LOG_TAG
#undef LOG_TAG
#endif
#define LOG_TAG "wifi_utils"
#include <lisa_log.h>

static mac_manager_t *s_mac_manager;
static volatile bool s_wifi_connected;
static volatile bool s_get_ip_success;
static volatile bool s_wifi_stack_ready;
static volatile bool s_connect_failed;
static bool s_driver_inited;
static bool s_mgr_inited;

static int8_t local_get_wifi_mac(uint8_t mac_addr[6])
{
    if (!mac_addr || !s_mac_manager) {
        return -1;
    }
    return mac_manager_get(s_mac_manager, mac_addr, 6);
}

static void dhcp_status_callback(int vif_idx, bool success, uint32_t ip_addr,
                                  uint32_t netmask, uint32_t gateway, void *arg)
{
    (void)netmask;
    (void)gateway;
    (void)arg;

    if (success) {
        LISA_LOGI(LOG_TAG, "DHCP Success VIF-%d: IP=%u.%u.%u.%u",
                  vif_idx,
                  (unsigned)(ip_addr & 0xff),
                  (unsigned)((ip_addr >> 8) & 0xff),
                  (unsigned)((ip_addr >> 16) & 0xff),
                  (unsigned)((ip_addr >> 24) & 0xff));
        s_get_ip_success = true;
    } else {
        LISA_LOGI(LOG_TAG, "DHCP Failed VIF-%d", vif_idx);
    }
}

static void wifi_mgr_connection_status_cb(wifi_mgr_connection_info_t *info, void *arg)
{
    (void)arg;
    if (!info) {
        return;
    }

    switch (info->status) {
    case WIFI_MGR_STA_CONNECTED: {
        net_if_t *net_if = net_if_get(WIFI_VIF_STA_IDX);
        s_wifi_connected = true;
        s_connect_failed = false;
        if (net_if) {
            net_if_up(net_if);
            if (!net_if->static_ip) {
                ls_dhcpc_start(WIFI_VIF_STA_IDX);
            }
        }
        break;
    }
    case WIFI_MGR_STA_DISCONNECTED:
    case WIFI_MGR_STA_CONNECT_FAILED:
        s_wifi_connected = false;
        s_get_ip_success = false;
        s_connect_failed = (info->status == WIFI_MGR_STA_CONNECT_FAILED);
        ls_dhcpc_stop(WIFI_VIF_STA_IDX);
        net_if_down(net_if_get(WIFI_VIF_STA_IDX));
        break;
    default:
        break;
    }
}

static int wifi_utils_mgr_init(void)
{
    int ret;

    if (s_mgr_inited) {
        return 0;
    }

    if (!s_wifi_stack_ready) {
        return -EAGAIN;
    }

    ret = wifi_mgr_init(wifi_mgr_ops_get());
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "wifi_mgr_init failed: %d", ret);
        return ret;
    }

    ret = wifi_mgr_sta_enable();
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "wifi_mgr_sta_enable failed: %d", ret);
        return ret;
    }

    ret = wifi_mgr_sta_add_connection_cb(wifi_mgr_connection_status_cb, NULL);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "wifi_mgr_sta_add_connection_cb failed: %d", ret);
        return ret;
    }

    s_mgr_inited = true;
    return 0;
}

static void wifi_utils_init_done_cb(void)
{
    int ret;

    LISA_LOGI(LOG_TAG, "WiFi stack init done");
    s_wifi_stack_ready = true;

    ret = wifi_utils_mgr_init();
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "WiFi manager init failed after stack ready: %d", ret);
    }
}

int wifi_utils_init(void)
{
    int ret;

    if (s_driver_inited) {
        return 0;
    }

    if (!s_mac_manager) {
        mac_manager_config_t config = {
            .random_mac_if_mac_invalid = false,
        };
        s_mac_manager = mac_manager_init(mac_manager_ops_get()->mem_ops,
                                         mac_manager_ops_get()->content_ops, &config);
        if (!s_mac_manager) {
            LISA_LOGE(LOG_TAG, "mac_manager_init failed");
            return -1;
        }
    }

    lisa_kv_init();
    net_dhcp_register_status_callback(dhcp_status_callback, NULL);

    lisa_wifi_ops_t ops = {
        .init_done = wifi_utils_init_done_cb,
        .custom_mac = local_get_wifi_mac,
    };
    ret = lisa_wifi_init(&ops);
    if (ret != 0) {
        LISA_LOGE(LOG_TAG, "lisa_wifi_init failed: %d", ret);
        return ret;
    }

    s_driver_inited = true;
    LISA_LOGI(LOG_TAG, "WiFi driver initialized");
    return 0;
}

int wifi_utils_connect(const char *ssid, const char *pwd, int timeout_s)
{
    if (!ssid) {
        return -1;
    }

    if (s_wifi_connected && s_get_ip_success) {
        LISA_LOGI(LOG_TAG, "Already connected");
        return 0;
    }

    if (timeout_s <= 0) {
        timeout_s = 30;
    }

    if (!s_driver_inited) {
        if (wifi_utils_init() != 0) {
            return -1;
        }
    }

    while (!s_wifi_stack_ready && timeout_s > 0) {
        LISA_LOGI(LOG_TAG, "Waiting for WiFi stack ready");
        lisa_thread_mdelay(1000);
        timeout_s--;
    }

    if (!s_wifi_stack_ready) {
        LISA_LOGE(LOG_TAG, "WiFi stack is not ready");
        return -EAGAIN;
    }

    if (wifi_utils_mgr_init() != 0) {
        return -1;
    }

    wifi_mgr_sta_config_t cfg = {0};
    strncpy((char *)cfg.ssid, ssid, sizeof(cfg.ssid) - 1);
    if (pwd) {
        strncpy((char *)cfg.pwd, pwd, sizeof(cfg.pwd) - 1);
    }

    (void)wifi_mgr_auto_connect_stop();
    (void)wifi_mgr_storage_save_ap(&cfg);

    LISA_LOGI(LOG_TAG, "Connecting to WiFi: %s ...", ssid);

    for (int attempt = 1; attempt <= 3 && timeout_s > 0; attempt++) {
        int wait_s = timeout_s < 10 ? timeout_s : 10;
        s_connect_failed = false;

        int ret = wifi_mgr_sta_connect(&cfg, false);
        if (ret != 0) {
            LISA_LOGW(LOG_TAG, "wifi_mgr_sta_connect attempt %d ret=%d", attempt, ret);
        }

        while (wait_s > 0 && timeout_s > 0) {
            if (s_wifi_connected && s_get_ip_success) {
                LISA_LOGI(LOG_TAG, "WiFi connected and IP obtained");
                lisa_thread_mdelay(500);
                return 0;
            }
            if (s_connect_failed) {
                LISA_LOGW(LOG_TAG, "WiFi connect failed on attempt %d, retrying", attempt);
                break;
            }
            lisa_thread_mdelay(1000);
            wait_s--;
            timeout_s--;
        }

        if (s_wifi_connected && !s_get_ip_success) {
            LISA_LOGW(LOG_TAG, "WiFi associated but DHCP not ready, keep waiting");
            continue;
        }

        (void)wifi_mgr_sta_disconnect(false);
        lisa_thread_mdelay(1000);
        timeout_s--;
    }

    LISA_LOGE(LOG_TAG, "WiFi/DHCP timeout (wifi=%d ip=%d)",
              (int)s_wifi_connected, (int)s_get_ip_success);
    return -1;
}

bool wifi_utils_is_connected(void)
{
    return s_wifi_connected && s_get_ip_success;
}

#else /* !CONFIG_AVI_PLAYER_HTTP_RANGE */

int wifi_utils_init(void)
{
    return -1;
}

int wifi_utils_connect(const char *ssid, const char *pwd, int timeout_s)
{
    (void)ssid;
    (void)pwd;
    (void)timeout_s;
    return -1;
}

bool wifi_utils_is_connected(void)
{
    return false;
}

#endif /* CONFIG_AVI_PLAYER_HTTP_RANGE */
