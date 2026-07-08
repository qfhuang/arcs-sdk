/**
 * @file mock_wifi_ops.c
 * @brief WiFi管理器测试中使用的WiFi操作实现
 */
#include "mock_wifi_ops.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_init);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_deinit);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_sta_enable);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_sta_disable);
DEFINE_FAKE_VALUE_FUNC(bool, mock_wifi_sta_is_enable);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_add_callback, wifi_mgr_wifi_event_cb_t *);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_remove_callback, wifi_mgr_wifi_event_cb_t *);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_scan_ap, wifi_mgr_wifi_scan_info_t *, uint32_t, uint32_t);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_sta_connect, wifi_mgr_wifi_sta_config_t *, uint32_t);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_sta_disconnect, uint32_t);
DEFINE_FAKE_VALUE_FUNC(wifi_mgr_wifi_status_t, mock_wifi_sta_get_status);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_get_mac, uint8_t *);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_ap_start, const wifi_mgr_wifi_ap_config_t *, uint32_t);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_ap_stop, uint32_t);
DEFINE_FAKE_VALUE_FUNC(bool, mock_wifi_ap_is_enable);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_ap_get_info, wifi_mgr_wifi_ap_info_t *);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_ap_get_sta_list, wifi_mgr_wifi_ap_sta_info_t *, uint32_t);
DEFINE_FAKE_VALUE_FUNC(int, mock_wifi_ap_delete_sta, uint8_t);

static wifi_manager_wifi_ops_t wifi_ops = {
    .init = mock_wifi_init,
    .deinit = mock_wifi_deinit,
    .sta_enable = mock_wifi_sta_enable,
    .sta_disable = mock_wifi_sta_disable,
    .sta_is_enable = mock_wifi_sta_is_enable,
    .add_callback = mock_wifi_add_callback,
    .remove_callback = mock_wifi_remove_callback,
    .scan_ap = mock_wifi_scan_ap,
    .sta_connect = mock_wifi_sta_connect,
    .sta_disconnect = mock_wifi_sta_disconnect,
    .sta_get_status = mock_wifi_sta_get_status,
    .get_mac = mock_wifi_get_mac,
    .ap_start = mock_wifi_ap_start,
    .ap_stop = mock_wifi_ap_stop,
    .ap_is_enable = mock_wifi_ap_is_enable,
    .ap_get_info = mock_wifi_ap_get_info,
    .ap_get_sta_list = mock_wifi_ap_get_sta_list,
    .ap_delete_sta = mock_wifi_ap_delete_sta,
};

static bool mock_wifi_is_enable = false;
static bool mock_wifi_ap_enable = false;


static int custom_mock_wifi_sta_enable(void)
{
    mock_wifi_is_enable = true;
    return 0;
}

static int custom_mock_wifi_sta_disable(void)
{
    mock_wifi_is_enable = false;
    return 0;
}

static bool custom_mock_wifi_sta_is_enable(void)
{
    return mock_wifi_is_enable;
}

static wifi_mgr_wifi_status_t custom_mock_wifi_sta_get_status(void)
{
    return WIFI_MGR_WIFI_STATUS_STA_DISCONNECTED;
}

static int custom_mock_wifi_ap_start(const wifi_mgr_wifi_ap_config_t *ap_config, uint32_t timeout_ms)
{
    (void)ap_config;
    (void)timeout_ms;
    mock_wifi_ap_enable = true;
    return 0;
}

static int custom_mock_wifi_ap_stop(uint32_t timeout_ms)
{
    (void)timeout_ms;
    mock_wifi_ap_enable = false;
    return 0;
}

static bool custom_mock_wifi_ap_is_enable(void)
{
    return mock_wifi_ap_enable;
}

static int custom_mock_wifi_ap_get_info(wifi_mgr_wifi_ap_info_t *ap_info)
{
    if (ap_info == NULL) {
        return -1;
    }
    memset(ap_info, 0, sizeof(*ap_info));
    strcpy(ap_info->ssid, "MockAP");
    strcpy(ap_info->bssid, "11:22:33:44:55:66");
    ap_info->channel = 6;
    ap_info->encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK;
    return 0;
}

static int custom_mock_wifi_ap_get_sta_list(wifi_mgr_wifi_ap_sta_info_t *sta_list, uint32_t size)
{
    if (size == 0) {
        return 1;
    }
    if (sta_list == NULL) {
        return -1;
    }
    memset(sta_list, 0, sizeof(*sta_list));
    sta_list[0].sta_idx = 1;
    sta_list[0].is_used = true;
    strcpy(sta_list[0].mac, "aa:bb:cc:dd:ee:ff");
    sta_list[0].aid = 2;
    return 1;
}

static int custom_mock_wifi_ap_delete_sta(uint8_t sta_idx)
{
    (void)sta_idx;
    return 0;
}

void mock_wifi_ops_reset(void)
{
    mock_wifi_ops_init();
}

void mock_wifi_ops_init(void)
{
    RESET_FAKE(mock_wifi_init);
    RESET_FAKE(mock_wifi_deinit);
    RESET_FAKE(mock_wifi_sta_enable);
    RESET_FAKE(mock_wifi_sta_disable);
    RESET_FAKE(mock_wifi_sta_is_enable);
    RESET_FAKE(mock_wifi_add_callback);
    RESET_FAKE(mock_wifi_remove_callback);
    RESET_FAKE(mock_wifi_scan_ap);
    RESET_FAKE(mock_wifi_sta_connect);
    RESET_FAKE(mock_wifi_sta_disconnect);
    RESET_FAKE(mock_wifi_sta_get_status);
    RESET_FAKE(mock_wifi_get_mac);
    RESET_FAKE(mock_wifi_ap_start);
    RESET_FAKE(mock_wifi_ap_stop);
    RESET_FAKE(mock_wifi_ap_is_enable);
    RESET_FAKE(mock_wifi_ap_get_info);
    RESET_FAKE(mock_wifi_ap_get_sta_list);
    RESET_FAKE(mock_wifi_ap_delete_sta);

    mock_wifi_sta_enable_fake.custom_fake = custom_mock_wifi_sta_enable;
    mock_wifi_sta_disable_fake.custom_fake = custom_mock_wifi_sta_disable;
    mock_wifi_sta_is_enable_fake.custom_fake = custom_mock_wifi_sta_is_enable;
    mock_wifi_sta_get_status_fake.custom_fake = custom_mock_wifi_sta_get_status;
    mock_wifi_ap_start_fake.custom_fake = custom_mock_wifi_ap_start;
    mock_wifi_ap_stop_fake.custom_fake = custom_mock_wifi_ap_stop;
    mock_wifi_ap_is_enable_fake.custom_fake = custom_mock_wifi_ap_is_enable;
    mock_wifi_ap_get_info_fake.custom_fake = custom_mock_wifi_ap_get_info;
    mock_wifi_ap_get_sta_list_fake.custom_fake = custom_mock_wifi_ap_get_sta_list;
    mock_wifi_ap_delete_sta_fake.custom_fake = custom_mock_wifi_ap_delete_sta;
    mock_wifi_ap_enable = false;
}

wifi_manager_wifi_ops_t* mock_wifi_ops_get(void)
{
    return &wifi_ops;
}
