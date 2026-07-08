/**
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mock_wifi_api.h"

#include <string.h>

static uint8_t s_pmk[32];
static bool s_pmk_valid = false;
static wifi_link_status_t s_link_status = {0};
static bool s_link_status_valid = false;
static wifi_connect_cfg_t s_last_connect_cfg;
static bool s_has_last_connect_cfg = false;
static wifi_ap_cfg_params_t s_last_ap_cfg;
static bool s_has_last_ap_cfg = false;
static wifi_ap_info_t s_ap_info = {0};
static bool s_ap_info_valid = false;
static wifi_sta_basic_info_t s_ap_sta_info[CFG_STA_MAX];
static bool s_ap_started = false;

DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_get_pmk, uint8_t *);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_set_pmk, const uint8_t *);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_get_link_status, wifi_link_status_t *);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_sta_connect, wifi_connect_cfg_t *);
DEFINE_FAKE_VALUE_FUNC0(ls_err_t, wifi_sta_disconnect);
DEFINE_FAKE_VALUE_FUNC0(ls_err_t, wifi_sta_mode_enable);
DEFINE_FAKE_VALUE_FUNC0(ls_err_t, wifi_sta_mode_disable);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_get_mode, int, wifi_mode_e *);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_scan_start, wifi_scan_params_t *);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_sta_scanlist_dump, wifi_scan_result_t *, int, int *);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_get_sta_mac, uint8_t *);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_get_ap_mac, uint8_t *);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_ap_start, const wifi_ap_cfg_params_t *);
DEFINE_FAKE_VALUE_FUNC0(ls_err_t, wifi_ap_stop);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_ap_get_basic_info, wifi_ap_info_t *);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_ap_get_sta_info, wifi_sta_basic_info_t *, uint8_t);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_ap_sta_delete, uint8_t);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_ap_max_sta_num, uint8_t);
DEFINE_FAKE_VALUE_FUNC(ls_err_t, wifi_get_ap_state, int *);

static ls_err_t custom_wifi_get_pmk(uint8_t *pmk)
{
    if (!s_pmk_valid || pmk == NULL) {
        return -1;
    }
    memcpy(pmk, s_pmk, sizeof(s_pmk));
    return LS_OK;
}

static ls_err_t custom_wifi_set_pmk(const uint8_t *pmk)
{
    (void)pmk;
    return LS_OK;
}

static ls_err_t custom_wifi_get_link_status(wifi_link_status_t *link_status)
{
    if (!s_link_status_valid || link_status == NULL) {
        return -1;
    }
    *link_status = s_link_status;
    return LS_OK;
}

static ls_err_t custom_wifi_sta_connect(wifi_connect_cfg_t *cfg)
{
    if (cfg) {
        s_last_connect_cfg = *cfg;
        s_has_last_connect_cfg = true;
    } else {
        memset(&s_last_connect_cfg, 0, sizeof(s_last_connect_cfg));
        s_has_last_connect_cfg = false;
    }
    return LS_OK;
}

static ls_err_t custom_wifi_sta_disconnect(void)
{
    return LS_OK;
}

static ls_err_t custom_wifi_sta_mode_enable(void)
{
    return LS_OK;
}

static ls_err_t custom_wifi_sta_mode_disable(void)
{
    return LS_OK;
}

static ls_err_t custom_wifi_get_mode(int vif_idx, wifi_mode_e *mode)
{
    (void)vif_idx;
    if (mode) {
        *mode = s_ap_started ? WIFI_MODE_AP : WIFI_MODE_STA;
    }
    return LS_OK;
}

static ls_err_t custom_wifi_scan_start(wifi_scan_params_t *param)
{
    (void)param;
    return LS_OK;
}

static ls_err_t custom_wifi_sta_scanlist_dump(wifi_scan_result_t *results, int size, int *out_num)
{
    (void)results;
    (void)size;
    if (out_num) {
        *out_num = 0;
    }
    return LS_OK;
}

static ls_err_t custom_wifi_get_sta_mac(uint8_t *mac_addr)
{
    if (mac_addr) {
        memset(mac_addr, 0, 6);
    }
    return LS_OK;
}

static ls_err_t custom_wifi_get_ap_mac(uint8_t *mac_addr)
{
    const uint8_t ap_mac[6] = {0x26, 0x48, 0x6B, 0xC9, 0x53, 0x4D};
    if (mac_addr) {
        memcpy(mac_addr, ap_mac, sizeof(ap_mac));
    }
    return LS_OK;
}

static ls_err_t custom_wifi_ap_start(const wifi_ap_cfg_params_t *cfg)
{
    if (cfg) {
        s_last_ap_cfg = *cfg;
        s_has_last_ap_cfg = true;
        s_ap_started = true;
    } else {
        memset(&s_last_ap_cfg, 0, sizeof(s_last_ap_cfg));
        s_has_last_ap_cfg = false;
    }
    return LS_OK;
}

static ls_err_t custom_wifi_ap_stop(void)
{
    s_ap_started = false;
    return LS_OK;
}

static ls_err_t custom_wifi_ap_get_basic_info(wifi_ap_info_t *ap_info)
{
    if (!s_ap_info_valid || ap_info == NULL) {
        return -1;
    }
    *ap_info = s_ap_info;
    return LS_OK;
}

static ls_err_t custom_wifi_ap_get_sta_info(wifi_sta_basic_info_t *sta_info, uint8_t sta_idx)
{
    if (sta_info == NULL || sta_idx >= CFG_STA_MAX) {
        return -1;
    }
    *sta_info = s_ap_sta_info[sta_idx];
    return sta_info->is_used ? LS_OK : -1;
}

static ls_err_t custom_wifi_ap_sta_delete(uint8_t sta_idx)
{
    if (sta_idx >= CFG_STA_MAX) {
        return -1;
    }
    s_ap_sta_info[sta_idx].is_used = 0;
    return LS_OK;
}

static ls_err_t custom_wifi_ap_max_sta_num(uint8_t max_sta_supported)
{
    (void)max_sta_supported;
    return LS_OK;
}

static ls_err_t custom_wifi_get_ap_state(int *ap_state)
{
    if (ap_state) {
        *ap_state = s_ap_started ? 1 : 0;
    }
    return LS_OK;
}

void mock_wifi_api_init(void)
{
    RESET_FAKE(wifi_get_pmk);
    RESET_FAKE(wifi_set_pmk);
    RESET_FAKE(wifi_get_link_status);
    RESET_FAKE(wifi_sta_connect);
    RESET_FAKE(wifi_sta_disconnect);
    RESET_FAKE(wifi_sta_mode_enable);
    RESET_FAKE(wifi_sta_mode_disable);
    RESET_FAKE(wifi_get_mode);
    RESET_FAKE(wifi_scan_start);
    RESET_FAKE(wifi_sta_scanlist_dump);
    RESET_FAKE(wifi_get_sta_mac);
    RESET_FAKE(wifi_get_ap_mac);
    RESET_FAKE(wifi_ap_start);
    RESET_FAKE(wifi_ap_stop);
    RESET_FAKE(wifi_ap_get_basic_info);
    RESET_FAKE(wifi_ap_get_sta_info);
    RESET_FAKE(wifi_ap_sta_delete);
    RESET_FAKE(wifi_ap_max_sta_num);
    RESET_FAKE(wifi_get_ap_state);

    wifi_get_pmk_fake.custom_fake = custom_wifi_get_pmk;
    wifi_set_pmk_fake.custom_fake = custom_wifi_set_pmk;
    wifi_get_link_status_fake.custom_fake = custom_wifi_get_link_status;
    wifi_sta_connect_fake.custom_fake = custom_wifi_sta_connect;
    wifi_sta_disconnect_fake.custom_fake = custom_wifi_sta_disconnect;
    wifi_sta_mode_enable_fake.custom_fake = custom_wifi_sta_mode_enable;
    wifi_sta_mode_disable_fake.custom_fake = custom_wifi_sta_mode_disable;
    wifi_get_mode_fake.custom_fake = custom_wifi_get_mode;
    wifi_scan_start_fake.custom_fake = custom_wifi_scan_start;
    wifi_sta_scanlist_dump_fake.custom_fake = custom_wifi_sta_scanlist_dump;
    wifi_get_sta_mac_fake.custom_fake = custom_wifi_get_sta_mac;
    wifi_get_ap_mac_fake.custom_fake = custom_wifi_get_ap_mac;
    wifi_ap_start_fake.custom_fake = custom_wifi_ap_start;
    wifi_ap_stop_fake.custom_fake = custom_wifi_ap_stop;
    wifi_ap_get_basic_info_fake.custom_fake = custom_wifi_ap_get_basic_info;
    wifi_ap_get_sta_info_fake.custom_fake = custom_wifi_ap_get_sta_info;
    wifi_ap_sta_delete_fake.custom_fake = custom_wifi_ap_sta_delete;
    wifi_ap_max_sta_num_fake.custom_fake = custom_wifi_ap_max_sta_num;
    wifi_get_ap_state_fake.custom_fake = custom_wifi_get_ap_state;
}

void mock_wifi_api_set_pmk(const uint8_t *pmk, bool valid)
{
    if (pmk && valid) {
        memcpy(s_pmk, pmk, sizeof(s_pmk));
        s_pmk_valid = true;
    } else {
        memset(s_pmk, 0, sizeof(s_pmk));
        s_pmk_valid = false;
    }
}

void mock_wifi_api_set_link_status(const wifi_link_status_t *status)
{
    if (status) {
        s_link_status = *status;
        s_link_status_valid = true;
    } else {
        memset(&s_link_status, 0, sizeof(s_link_status));
        s_link_status_valid = false;
    }
}

void mock_wifi_api_set_ap_info(const wifi_ap_info_t *info)
{
    if (info) {
        s_ap_info = *info;
        s_ap_info_valid = true;
    } else {
        memset(&s_ap_info, 0, sizeof(s_ap_info));
        s_ap_info_valid = false;
    }
}

void mock_wifi_api_set_ap_sta_info(uint8_t sta_idx, const wifi_sta_basic_info_t *info)
{
    if (sta_idx >= CFG_STA_MAX) {
        return;
    }
    if (info) {
        s_ap_sta_info[sta_idx] = *info;
    } else {
        memset(&s_ap_sta_info[sta_idx], 0, sizeof(s_ap_sta_info[sta_idx]));
    }
}

void mock_wifi_api_reset(void)
{
    mock_wifi_api_init();
    memset(s_pmk, 0, sizeof(s_pmk));
    s_pmk_valid = false;
    memset(&s_link_status, 0, sizeof(s_link_status));
    s_link_status_valid = false;
    memset(&s_last_connect_cfg, 0, sizeof(s_last_connect_cfg));
    s_has_last_connect_cfg = false;
    memset(&s_last_ap_cfg, 0, sizeof(s_last_ap_cfg));
    s_has_last_ap_cfg = false;
    memset(&s_ap_info, 0, sizeof(s_ap_info));
    s_ap_info_valid = false;
    memset(s_ap_sta_info, 0, sizeof(s_ap_sta_info));
    s_ap_started = false;
}

const wifi_connect_cfg_t *mock_wifi_api_get_last_connect_cfg(void)
{
    return s_has_last_connect_cfg ? &s_last_connect_cfg : NULL;
}

bool mock_wifi_api_has_last_connect_cfg(void)
{
    return s_has_last_connect_cfg;
}

const wifi_ap_cfg_params_t *mock_wifi_api_get_last_ap_cfg(void)
{
    return s_has_last_ap_cfg ? &s_last_ap_cfg : NULL;
}

bool mock_wifi_api_has_last_ap_cfg(void)
{
    return s_has_last_ap_cfg;
}
