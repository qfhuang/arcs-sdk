/**
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "unity.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include "fff.h"
#include "event_groups.h"
#include "mock_ls_event.h"
#include "mock_mem_ops.h"
#include "mock_os_ops.h"
#include "mock_wifi_api.h"
#include "mock_wifi_manager_storage.h"
#include "mock_esp_heap_caps.h"
#include "wifi_manager/wifi_manager.h"
#include "wifi_arcs.h"

DEFINE_FFF_GLOBALS;

static bool s_cb_called = false;
static wifi_mgr_sta_config_t s_last_sta_info;
static wifi_mgr_connection_status_t s_last_status = WIFI_MGR_STA_MAX;
static int s_last_reason = 0;
static bool s_event_cb_called = false;
static wifi_mgr_wifi_event_t s_last_event = 0;
static wifi_mgr_connect_fail_info_t s_last_fail_info;
static bool s_last_fail_info_valid = false;
static bool s_ap_cb_called = false;
static wifi_mgr_ap_event_t s_last_ap_event = 0;
static wifi_mgr_ap_info_t s_last_ap_info;
static wifi_mgr_ap_sta_info_t s_last_ap_sta_info;

static void test_connection_cb(wifi_mgr_connection_info_t *info, void *arg)
{
    (void)arg;
    s_cb_called = true;
    s_last_status = info->status;
    s_last_reason = info->reason;
    if (info->sta_info != NULL) {
        memcpy(&s_last_sta_info, info->sta_info, sizeof(s_last_sta_info));
    } else {
        memset(&s_last_sta_info, 0, sizeof(s_last_sta_info));
    }
}

static void test_wifi_event_cb(wifi_mgr_wifi_event_t event, void *event_data, uint32_t event_data_len, void *arg)
{
    (void)event_data;
    (void)arg;
    s_event_cb_called = true;
    s_last_event = event;
    s_last_fail_info_valid = false;
    if (event_data == NULL) {
        return;
    }
    if (event_data_len >= sizeof(wifi_mgr_disconnect_event_info_t)) {
        wifi_mgr_disconnect_event_info_t *disc_info = event_data;
        s_last_fail_info = disc_info->fail_info;
        s_last_fail_info_valid = true;
    } else if (event_data_len >= sizeof(wifi_mgr_connect_fail_info_t)) {
        memcpy(&s_last_fail_info, event_data, sizeof(s_last_fail_info));
        s_last_fail_info_valid = true;
    }
}

static void test_ap_event_cb(wifi_mgr_ap_event_info_t *info, void *arg)
{
    (void)arg;
    s_ap_cb_called = true;
    memset(&s_last_ap_info, 0, sizeof(s_last_ap_info));
    memset(&s_last_ap_sta_info, 0, sizeof(s_last_ap_sta_info));
    if (info == NULL) {
        return;
    }
    s_last_ap_event = info->event;
    if (info->ap_info != NULL) {
        memcpy(&s_last_ap_info, info->ap_info, sizeof(s_last_ap_info));
    }
    if (info->sta_info != NULL) {
        memcpy(&s_last_ap_sta_info, info->sta_info, sizeof(s_last_ap_sta_info));
    }
}

static void *test_thread_create(wifi_manager_os_thread_attr_t *attr,
                                wifi_manager_os_thread_entry_t entry, void *arg)
{
    (void)attr;
    (void)entry;
    (void)arg;
    return (void *)0x1;
}

static void test_thread_delete(void *thread)
{
    (void)thread;
}

static void setup_wifi_manager(void)
{
    wifi_mgr_ops_t ops = {
        .mem_ops = mock_mem_ops_get(),
        .os_ops = mock_os_ops_get(),
        .wifi_ops = wifi_manager_arcs_wifi_ops_get(),
    };

    mock_mem_ops_init();
    mock_os_ops_init();
    mock_wifi_storage_init();
    mock_esp_heap_caps_init();
    mock_ls_event_init();
    mock_wifi_api_init();
    mock_ls_event_reset();
    mock_wifi_api_reset();

    wifi_storage_init_fake.return_val = 0;

    mock_thread_create_fake.custom_fake = test_thread_create;
    mock_thread_delete_fake.custom_fake = test_thread_delete;

    TEST_ASSERT_EQUAL(0, wifi_mgr_init(&ops));
    TEST_ASSERT_EQUAL(0, wifi_mgr_set_mode(WIFI_MGR_MODE_STA));
    TEST_ASSERT_EQUAL(0, wifi_mgr_sta_add_connection_cb(test_connection_cb, NULL));
}

static void teardown_wifi_manager(void)
{
    wifi_mgr_deinit();
    s_cb_called = false;
    memset(&s_last_sta_info, 0, sizeof(s_last_sta_info));
    s_last_status = WIFI_MGR_STA_MAX;
    s_last_reason = 0;
    s_event_cb_called = false;
    s_last_event = 0;
    memset(&s_last_fail_info, 0, sizeof(s_last_fail_info));
    s_last_fail_info_valid = false;
    s_ap_cb_called = false;
    s_last_ap_event = 0;
    memset(&s_last_ap_info, 0, sizeof(s_last_ap_info));
    memset(&s_last_ap_sta_info, 0, sizeof(s_last_ap_sta_info));
    mock_event_group_reset();
}

void setUp(void)
{
    setup_wifi_manager();
}

void tearDown(void)
{
    teardown_wifi_manager();
}

void test_wifi_connected_event_populates_sta_info(void)
{
    uint8_t pmk[32];
    for (size_t i = 0; i < sizeof(pmk); i++) {
        pmk[i] = (uint8_t)(i + 1);
    }

    wifi_link_status_t link_status = {
        .bssid = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
        .channel = 7,
        .state = STA_CONNECTED,
    };

    mock_wifi_api_set_pmk(pmk, true);
    mock_wifi_api_set_link_status(&link_status);

    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);

    TEST_ASSERT_TRUE(s_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_STA_CONNECTED, s_last_status);
    TEST_ASSERT_TRUE(s_last_sta_info.pmk_valid);
    TEST_ASSERT_EQUAL_MEMORY(pmk, s_last_sta_info.pmk, sizeof(pmk));
    TEST_ASSERT_EQUAL(7, s_last_sta_info.channel);
    TEST_ASSERT_EQUAL_STRING("11:22:33:44:55:66", s_last_sta_info.bssid);
}

void test_wifi_connected_event_keeps_requested_ssid_and_pwd(void)
{
    wifi_mgr_sta_config_t old_cfg = {0};
    strcpy(old_cfg.ssid, "ssid_b");
    strcpy(old_cfg.pwd, "pwd_b");
    strcpy(old_cfg.bssid, "bb:bb:bb:bb:bb:bb");
    old_cfg.encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK;

    (void)wifi_mgr_sta_connect(&old_cfg, true);

    wifi_link_status_t link_status = {
        .bssid = {0xcc, 0xdd, 0xee, 0xff, 0x00, 0x11},
        .channel = 6,
        .state = STA_CONNECTED,
    };
    strcpy(link_status.ssid, "ssid_from_driver");

    mock_wifi_api_set_link_status(&link_status);

    s_cb_called = false;
    memset(&s_last_sta_info, 0, sizeof(s_last_sta_info));
    s_last_status = WIFI_MGR_STA_MAX;

    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);

    TEST_ASSERT_TRUE(s_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_STA_CONNECTED, s_last_status);
    TEST_ASSERT_EQUAL_STRING("ssid_b", s_last_sta_info.ssid);
    TEST_ASSERT_EQUAL_STRING("pwd_b", s_last_sta_info.pwd);
    TEST_ASSERT_EQUAL_STRING("cc:dd:ee:ff:00:11", s_last_sta_info.bssid);
    TEST_ASSERT_EQUAL(6, s_last_sta_info.channel);
}

void test_wifi_connect_sets_bssid_and_freq(void)
{
    wifi_mgr_sta_config_t cfg = {0};
    strcpy(cfg.ssid, "TestSSID");
    strcpy(cfg.pwd, "TestPwd");
    strcpy(cfg.bssid, "11:22:33:44:55:66");
    cfg.channel = 6;
    cfg.encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK;
    cfg.pmk_valid = 0;

    (void)wifi_mgr_sta_connect(&cfg, false);
    TEST_ASSERT_TRUE(mock_wifi_api_has_last_connect_cfg());

    const wifi_connect_cfg_t *last_cfg = mock_wifi_api_get_last_connect_cfg();
    TEST_ASSERT_NOT_NULL(last_cfg);
    TEST_ASSERT_EQUAL_HEX8(0x11, last_cfg->bssid[0]);
    TEST_ASSERT_EQUAL_HEX8(0x22, last_cfg->bssid[1]);
    TEST_ASSERT_EQUAL_HEX8(0x33, last_cfg->bssid[2]);
    TEST_ASSERT_EQUAL_HEX8(0x44, last_cfg->bssid[3]);
    TEST_ASSERT_EQUAL_HEX8(0x55, last_cfg->bssid[4]);
    TEST_ASSERT_EQUAL_HEX8(0x66, last_cfg->bssid[5]);
    TEST_ASSERT_EQUAL(2437, last_cfg->freq[0]);
    TEST_ASSERT_EQUAL(2437, last_cfg->freq[1]);
}

void test_wifi_disconnect_before_connected_reports_connect_fail(void)
{
    wifi_mgr_wifi_event_cb_t cb = {
        .handler = test_wifi_event_cb,
        .events = WIFI_MGR_WIFI_EVT_STA_CONNECTED |
                  WIFI_MGR_WIFI_EVT_STA_DISCONNECTED |
                  WIFI_MGR_WIFI_EVT_STA_CONNECTION_FAILED,
        .arg = NULL,
    };

    wifi_manager_arcs_wifi_ops_get()->add_callback(&cb);

    s_event_cb_called = false;
    s_last_event = 0;
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_DISCONNECT, NULL);

    TEST_ASSERT_TRUE(s_event_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_WIFI_EVT_STA_CONNECTION_FAILED, s_last_event);

    wifi_manager_arcs_wifi_ops_get()->remove_callback(&cb);
}

void test_wifi_disconnect_after_connected_reports_disconnected(void)
{
    wifi_mgr_wifi_event_cb_t cb = {
        .handler = test_wifi_event_cb,
        .events = WIFI_MGR_WIFI_EVT_STA_CONNECTED |
                  WIFI_MGR_WIFI_EVT_STA_DISCONNECTED |
                  WIFI_MGR_WIFI_EVT_STA_CONNECTION_FAILED,
        .arg = NULL,
    };

    wifi_manager_arcs_wifi_ops_get()->add_callback(&cb);

    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);

    s_event_cb_called = false;
    s_last_event = 0;
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_STA_CONNECT_FAIL, NULL);

    TEST_ASSERT_TRUE(s_event_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_WIFI_EVT_STA_DISCONNECTED, s_last_event);

    wifi_manager_arcs_wifi_ops_get()->remove_callback(&cb);
}

void test_wifi_disconnect_while_switching_ap_reports_previous_connection(void)
{
    s_cb_called = false;
    memset(&s_last_sta_info, 0, sizeof(s_last_sta_info));
    s_last_status = WIFI_MGR_STA_MAX;

    wifi_mgr_sta_config_t ap_a = {
        .ssid = "ssid_a",
        .pwd = "pwd_a",
        .bssid = "aa:aa:aa:aa:aa:aa",
        .channel = 1,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };
    wifi_mgr_sta_config_t ap_b = {
        .ssid = "ssid_b",
        .pwd = "pwd_b",
        .bssid = "bb:bb:bb:bb:bb:bb",
        .channel = 6,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };

    wifi_link_status_t link_status = {
        .bssid = {0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa},
        .channel = 1,
        .state = STA_CONNECTED,
    };

    // Connect to AP A and simulate successful connection event
    (void)wifi_mgr_sta_connect(&ap_a, true);
    mock_wifi_api_set_link_status(&link_status);
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);

    TEST_ASSERT_TRUE(s_cb_called);
    TEST_ASSERT_EQUAL_STRING("ssid_a", s_last_sta_info.ssid);

    // Reset callback state, start connecting to AP B
    s_cb_called = false;
    memset(&s_last_sta_info, 0, sizeof(s_last_sta_info));
    s_last_status = WIFI_MGR_STA_MAX;

    (void)wifi_mgr_sta_connect(&ap_b, true);

    // Firmware reports disconnect; should still report last connected AP A
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_DISCONNECT, NULL);

    TEST_ASSERT_TRUE(s_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_STA_DISCONNECTED, s_last_status);
    TEST_ASSERT_EQUAL_STRING("ssid_a", s_last_sta_info.ssid);
}

void test_wifi_disconnect_event_propagates_fail_info(void)
{
    wifi_mgr_wifi_event_cb_t cb = {
        .handler = test_wifi_event_cb,
        .events = WIFI_MGR_WIFI_EVT_STA_CONNECTED |
                  WIFI_MGR_WIFI_EVT_STA_DISCONNECTED |
                  WIFI_MGR_WIFI_EVT_STA_CONNECTION_FAILED,
        .arg = NULL,
    };

    wifi_manager_arcs_wifi_ops_get()->add_callback(&cb);

    wifi_link_status_t link_status = {
        .bssid = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
        .channel = 11,
        .state = STA_CONNECTED,
    };
    event_connect_fail_param_t fail_evt = {
        .erro_code = 12,
        .status_code = 7,
        .reason_code = 203,
    };

    mock_wifi_api_set_link_status(&link_status);
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);

    s_cb_called = false;
    s_event_cb_called = false;
    s_last_status = WIFI_MGR_STA_MAX;
    s_last_reason = -1;
    s_last_fail_info_valid = false;
    memset(&s_last_fail_info, 0, sizeof(s_last_fail_info));

    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_DISCONNECT, &fail_evt);

    TEST_ASSERT_TRUE(s_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_STA_DISCONNECTED, s_last_status);
    TEST_ASSERT_EQUAL(fail_evt.reason_code, s_last_reason);

    TEST_ASSERT_TRUE(s_event_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_WIFI_EVT_STA_DISCONNECTED, s_last_event);
    TEST_ASSERT_TRUE(s_last_fail_info_valid);
    TEST_ASSERT_EQUAL(fail_evt.erro_code, s_last_fail_info.error_code);
    TEST_ASSERT_EQUAL(fail_evt.status_code, s_last_fail_info.status_code);
    TEST_ASSERT_EQUAL(fail_evt.reason_code, s_last_fail_info.reason_code);

    wifi_manager_arcs_wifi_ops_get()->remove_callback(&cb);
}

void test_wifi_disconnect_timeout_synthesizes_event_when_link_is_gone(void)
{
    wifi_mgr_sta_config_t cfg = {
        .ssid = "LostEventAP",
        .pwd = "password",
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };
    wifi_link_status_t connected_status = {
        .bssid = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66},
        .channel = 6,
        .state = STA_CONNECTED,
    };

    (void)wifi_mgr_sta_connect(&cfg, true);
    mock_wifi_api_set_link_status(&connected_status);
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);

    s_cb_called = false;
    s_last_status = WIFI_MGR_STA_MAX;
    mock_wifi_api_set_link_status(NULL); /* VIF was removed before the event was posted. */
    mock_event_group_set_wait_return(0);

    TEST_ASSERT_EQUAL(0, wifi_mgr_sta_disconnect(false));
    TEST_ASSERT_TRUE(s_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_STA_DISCONNECTED, s_last_status);

    s_cb_called = false;
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_DISCONNECT, NULL);
    TEST_ASSERT_FALSE(s_cb_called);
}

void test_wifi_disconnect_timeout_does_not_synthesize_while_link_is_active(void)
{
    wifi_mgr_sta_config_t cfg = {
        .ssid = "ActiveAP",
        .pwd = "password",
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };
    wifi_link_status_t connected_status = {
        .bssid = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff},
        .channel = 11,
        .state = STA_CONNECTED,
    };

    (void)wifi_mgr_sta_connect(&cfg, true);
    mock_wifi_api_set_link_status(&connected_status);
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);

    s_cb_called = false;
    s_last_status = WIFI_MGR_STA_MAX;
    mock_event_group_set_wait_return(0);

    TEST_ASSERT_EQUAL(-ETIMEDOUT, wifi_mgr_sta_disconnect(false));
    TEST_ASSERT_FALSE(s_cb_called);
}

void test_wifi_sta_disable_timeout_synthesizes_event_when_link_is_gone(void)
{
    wifi_mgr_sta_config_t cfg = {
        .ssid = "DisableLostEventAP",
        .pwd = "password",
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };
    wifi_link_status_t connected_status = {
        .bssid = {0x12, 0x23, 0x34, 0x45, 0x56, 0x67},
        .channel = 6,
        .state = STA_CONNECTED,
    };

    (void)wifi_mgr_sta_connect(&cfg, true);
    mock_wifi_api_set_link_status(&connected_status);
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);

    s_cb_called = false;
    s_last_status = WIFI_MGR_STA_MAX;
    mock_wifi_api_set_link_status(NULL);
    mock_event_group_set_wait_return(0);

    TEST_ASSERT_EQUAL(0, wifi_mgr_sta_disable());
    TEST_ASSERT_TRUE(s_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_STA_DISCONNECTED, s_last_status);

    s_cb_called = false;
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_DISCONNECT, NULL);
    TEST_ASSERT_FALSE(s_cb_called);
}

void test_wifi_sta_disable_timeout_does_not_synthesize_while_link_is_active(void)
{
    wifi_mgr_sta_config_t cfg = {
        .ssid = "DisableActiveAP",
        .pwd = "password",
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };
    wifi_link_status_t connected_status = {
        .bssid = {0x21, 0x32, 0x43, 0x54, 0x65, 0x76},
        .channel = 11,
        .state = STA_CONNECTED,
    };

    (void)wifi_mgr_sta_connect(&cfg, true);
    mock_wifi_api_set_link_status(&connected_status);
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);

    s_cb_called = false;
    s_last_status = WIFI_MGR_STA_MAX;
    mock_event_group_set_wait_return(0);

    TEST_ASSERT_EQUAL(-ETIMEDOUT, wifi_mgr_sta_disable());
    TEST_ASSERT_FALSE(s_cb_called);
}

void test_wifi_connection_fail_propagates_fail_info(void)
{
    wifi_mgr_wifi_event_cb_t cb = {
        .handler = test_wifi_event_cb,
        .events = WIFI_MGR_WIFI_EVT_STA_CONNECTED |
                  WIFI_MGR_WIFI_EVT_STA_DISCONNECTED |
                  WIFI_MGR_WIFI_EVT_STA_CONNECTION_FAILED,
        .arg = NULL,
    };

    wifi_manager_arcs_wifi_ops_get()->add_callback(&cb);

    event_connect_fail_param_t fail_evt = {
        .erro_code = 5,
        .status_code = 9,
        .reason_code = 42,
    };

    s_cb_called = false;
    s_event_cb_called = false;
    s_last_status = WIFI_MGR_STA_MAX;
    s_last_reason = -1;
    s_last_fail_info_valid = false;
    memset(&s_last_fail_info, 0, sizeof(s_last_fail_info));

    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_STA_CONNECT_FAIL, &fail_evt);

    TEST_ASSERT_TRUE(s_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_STA_CONNECT_FAILED, s_last_status);
    TEST_ASSERT_EQUAL(fail_evt.reason_code, s_last_reason);

    TEST_ASSERT_TRUE(s_event_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_WIFI_EVT_STA_CONNECTION_FAILED, s_last_event);
    TEST_ASSERT_TRUE(s_last_fail_info_valid);
    TEST_ASSERT_EQUAL(fail_evt.erro_code, s_last_fail_info.error_code);
    TEST_ASSERT_EQUAL(fail_evt.status_code, s_last_fail_info.status_code);
    TEST_ASSERT_EQUAL(fail_evt.reason_code, s_last_fail_info.reason_code);

    wifi_manager_arcs_wifi_ops_get()->remove_callback(&cb);
}

/* Simulate connect-then-immediate-disconnect race during wifi_sta_connect */
static ls_err_t custom_wifi_sta_connect_then_disconnect(wifi_connect_cfg_t *cfg)
{
    (void)cfg;
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_CONNECTED, NULL);
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_DISCONNECT, NULL);
    return LS_OK;
}

void test_wifi_connect_then_immediate_disconnect_returns_econnreset(void)
{
    wifi_mgr_sta_config_t cfg = {
        .ssid = "FlickerAP",
        .pwd = "password",
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };

    wifi_sta_connect_fake.custom_fake = custom_wifi_sta_connect_then_disconnect;
    mock_event_group_set_wait_return(1 << 0); /* GROUP_EVENTS_WIFI_STA_CONNECT_FINISH */

    int ret = wifi_mgr_sta_connect(&cfg, false);

    TEST_ASSERT_EQUAL(-ECONNRESET, ret);
}

void test_wifi_ap_start_maps_config_to_arcs_hal(void)
{
    wifi_mgr_ap_config_t cfg = {
        .ssid = "ProvisionAP",
        .pwd = "12345678",
        .channel = 6,
        .max_sta_num = 2,
        .max_inactivity_sec = 30,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };
    wifi_ap_info_t ap_info = {
        .ssid = "ProvisionAP",
        .pwd = "12345678",
        .bssid = {0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc},
        .security = WIFI_SEC_WPA2_PSK,
        .channel = 6,
    };

    mock_wifi_api_set_ap_info(&ap_info);

    TEST_ASSERT_EQUAL(0, wifi_mgr_set_mode(WIFI_MGR_MODE_AP));
    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_start(&cfg, false));
    TEST_ASSERT_TRUE(mock_wifi_api_has_last_ap_cfg());
    TEST_ASSERT_EQUAL(1, wifi_ap_start_fake.call_count);
    TEST_ASSERT_EQUAL(1, wifi_ap_max_sta_num_fake.call_count);
    TEST_ASSERT_EQUAL(2, wifi_ap_max_sta_num_fake.arg0_val);

    const wifi_ap_cfg_params_t *last_cfg = mock_wifi_api_get_last_ap_cfg();
    TEST_ASSERT_NOT_NULL(last_cfg);
    TEST_ASSERT_EQUAL_STRING("ProvisionAP", (const char *)last_cfg->ssid);
    TEST_ASSERT_EQUAL_STRING("12345678", (const char *)last_cfg->pwd);
    TEST_ASSERT_EQUAL(WIFI_SEC_WPA2_PSK, last_cfg->sec);
    TEST_ASSERT_EQUAL(6, last_cfg->channel);
    TEST_ASSERT_EQUAL(30, last_cfg->ap_max_inactivity);
}

void test_wifi_ap_start_timeout_should_stop_hal(void)
{
    wifi_mgr_ap_config_t cfg = {
        .ssid = "ProvisionAP",
        .pwd = "12345678",
        .channel = 6,
        .max_sta_num = 2,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };

    mock_event_group_set_wait_return(0);

    TEST_ASSERT_EQUAL(0, wifi_mgr_set_mode(WIFI_MGR_MODE_AP));
    TEST_ASSERT_EQUAL(-ETIMEDOUT, wifi_mgr_ap_start(&cfg, false));
    TEST_ASSERT_EQUAL(1, wifi_ap_start_fake.call_count);
    TEST_ASSERT_EQUAL(1, wifi_ap_stop_fake.call_count);
    TEST_ASSERT_FALSE(wifi_mgr_ap_is_enable());
}

void test_wifi_ap_started_event_reports_basic_info(void)
{
    wifi_ap_info_t ap_info = {
        .ssid = "ProvisionAP",
        .pwd = "12345678",
        .bssid = {0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc},
        .security = WIFI_SEC_WPA2_PSK,
        .channel = 6,
    };

    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_add_event_cb(test_ap_event_cb, NULL));
    mock_wifi_api_set_ap_info(&ap_info);

    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_AP_STARTED, NULL);

    TEST_ASSERT_TRUE(s_ap_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_AP_EVT_STARTED, s_last_ap_event);
    TEST_ASSERT_EQUAL_STRING("ProvisionAP", s_last_ap_info.ssid);
    TEST_ASSERT_EQUAL_STRING("12:34:56:78:9a:bc", s_last_ap_info.bssid);
    TEST_ASSERT_EQUAL(6, s_last_ap_info.channel);

    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_remove_event_cb(test_ap_event_cb));
}

void test_wifi_ap_started_event_falls_back_to_start_config(void)
{
    wifi_mgr_ap_config_t cfg = {
        .ssid = "ProvisionAP",
        .pwd = "12345678",
        .channel = 6,
        .max_sta_num = 2,
        .encryption_mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK,
    };

    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_add_event_cb(test_ap_event_cb, NULL));
    mock_wifi_api_set_ap_info(NULL);

    TEST_ASSERT_EQUAL(0, wifi_mgr_set_mode(WIFI_MGR_MODE_AP));
    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_start(&cfg, false));
    s_ap_cb_called = false;
    memset(&s_last_ap_info, 0, sizeof(s_last_ap_info));

    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_AP_STARTED, NULL);

    TEST_ASSERT_TRUE(s_ap_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_AP_EVT_STARTED, s_last_ap_event);
    TEST_ASSERT_EQUAL_STRING("ProvisionAP", s_last_ap_info.ssid);
    TEST_ASSERT_EQUAL_STRING("26:48:6b:c9:53:4d", s_last_ap_info.bssid);
    TEST_ASSERT_EQUAL(6, s_last_ap_info.channel);
    TEST_ASSERT_EQUAL(WIFI_MGR_WIFI_AUTH_WPA2_PSK, s_last_ap_info.encryption_mode);

    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_remove_event_cb(test_ap_event_cb));
}

void test_wifi_ap_sta_add_event_reports_mac_without_ip_dependency(void)
{
    event_ap_sta_add_param_t add_evt = {
        .sta_idx = 1,
    };
    wifi_sta_basic_info_t sta_info = {
        .sta_idx = 1,
        .is_used = 1,
        .sta_mac = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff},
        .aid = 3,
    };

    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_add_event_cb(test_ap_event_cb, NULL));
    mock_wifi_api_set_ap_sta_info(1, &sta_info);

    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_AP_STA_ADD, &add_evt);

    TEST_ASSERT_TRUE(s_ap_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_AP_EVT_STA_JOINED, s_last_ap_event);
    TEST_ASSERT_EQUAL(1, s_last_ap_sta_info.sta_idx);
    TEST_ASSERT_TRUE(s_last_ap_sta_info.is_used);
    TEST_ASSERT_EQUAL_STRING("aa:bb:cc:dd:ee:ff", s_last_ap_sta_info.mac);
    TEST_ASSERT_EQUAL(3, s_last_ap_sta_info.aid);

    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_remove_event_cb(test_ap_event_cb));
}

void test_wifi_ap_sta_del_event_reports_cached_mac_without_ip_dependency(void)
{
    event_ap_sta_add_param_t add_evt = {
        .sta_idx = 1,
    };
    event_ap_sta_del_param_t del_evt = {
        .sta_idx = 1,
    };
    wifi_sta_basic_info_t sta_info = {
        .sta_idx = 1,
        .is_used = 1,
        .sta_mac = {0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff},
        .aid = 3,
    };

    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_add_event_cb(test_ap_event_cb, NULL));
    mock_wifi_api_set_ap_sta_info(1, &sta_info);
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_AP_STA_ADD, &add_evt);

    s_ap_cb_called = false;
    mock_wifi_api_set_ap_sta_info(1, NULL);
    mock_ls_event_trigger(EVENT_WIFI, EVENT_WIFI_AP_STA_DEL, &del_evt);

    TEST_ASSERT_TRUE(s_ap_cb_called);
    TEST_ASSERT_EQUAL(WIFI_MGR_AP_EVT_STA_LEFT, s_last_ap_event);
    TEST_ASSERT_EQUAL(1, s_last_ap_sta_info.sta_idx);
    TEST_ASSERT_FALSE(s_last_ap_sta_info.is_used);
    TEST_ASSERT_EQUAL_STRING("aa:bb:cc:dd:ee:ff", s_last_ap_sta_info.mac);
    TEST_ASSERT_EQUAL(3, s_last_ap_sta_info.aid);

    TEST_ASSERT_EQUAL(0, wifi_mgr_ap_remove_event_cb(test_ap_event_cb));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_wifi_connected_event_populates_sta_info);
    RUN_TEST(test_wifi_connected_event_keeps_requested_ssid_and_pwd);
    RUN_TEST(test_wifi_connect_sets_bssid_and_freq);
    RUN_TEST(test_wifi_disconnect_before_connected_reports_connect_fail);
    RUN_TEST(test_wifi_disconnect_after_connected_reports_disconnected);
    RUN_TEST(test_wifi_disconnect_while_switching_ap_reports_previous_connection);
    RUN_TEST(test_wifi_disconnect_event_propagates_fail_info);
    RUN_TEST(test_wifi_disconnect_timeout_synthesizes_event_when_link_is_gone);
    RUN_TEST(test_wifi_disconnect_timeout_does_not_synthesize_while_link_is_active);
    RUN_TEST(test_wifi_sta_disable_timeout_synthesizes_event_when_link_is_gone);
    RUN_TEST(test_wifi_sta_disable_timeout_does_not_synthesize_while_link_is_active);
    RUN_TEST(test_wifi_connection_fail_propagates_fail_info);
    RUN_TEST(test_wifi_connect_then_immediate_disconnect_returns_econnreset);
    RUN_TEST(test_wifi_ap_start_maps_config_to_arcs_hal);
    RUN_TEST(test_wifi_ap_start_timeout_should_stop_hal);
    RUN_TEST(test_wifi_ap_started_event_reports_basic_info);
    RUN_TEST(test_wifi_ap_started_event_falls_back_to_start_config);
    RUN_TEST(test_wifi_ap_sta_add_event_reports_mac_without_ip_dependency);
    RUN_TEST(test_wifi_ap_sta_del_event_reports_cached_mac_without_ip_dependency);
    return UNITY_END();
}
