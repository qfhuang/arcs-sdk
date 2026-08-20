/**
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int ls_err_t;

#define LS_OK 0

#define WIFI_VIF_DEFAULT_IDX 0

typedef enum {
    WIFI_MODE_NULL = 0,
    WIFI_MODE_STA,
    WIFI_MODE_AP,
} wifi_mode_e;

#define WIFI_SSID_LEN 32
#define WIFI_PASSWORD_LEN 64
#define CFG_STA_MAX 4
#define MAC_ADDR_LEN 6

typedef enum {
    WIFI_SEC_UNKNOWN = 0,
    WIFI_SEC_AUTO,
    WIFI_SEC_OPEN,
    WIFI_SEC_WEP,
    WIFI_SEC_WPA_PSK,
    WIFI_SEC_WPA2_PSK,
    WIFI_SEC_WPA_PSK_WPA2_PSK,
    WIFI_SEC_WPA_ENTERPRISE,
    WIFI_SEC_WPA3_SAE,
    WIFI_SEC_WPA2_PSK_WPA3_SAE,
} wifi_security_e;

typedef struct {
    char ssid[32];
    int32_t duration;
} wifi_scan_params_t;

typedef struct {
    char ssid[32];
    uint8_t bssid[6];
    int rssi;
    int channel;
    wifi_security_e auth;
} wifi_scan_result_t;

typedef struct {
    uint8_t ssid[32];
    uint8_t key[64];
    uint8_t bssid[6];
    uint16_t freq[2];
    wifi_security_e sec;
    uint8_t failure_retry_cnt;
} wifi_connect_cfg_t;

typedef struct {
    uint8_t ssid[WIFI_SSID_LEN + 1];
    uint8_t pwd[WIFI_PASSWORD_LEN + 1];
    wifi_security_e sec;
    uint8_t channel;
    uint8_t bw;
    uint32_t ap_max_inactivity;
} wifi_ap_cfg_params_t;

typedef struct {
    uint8_t ssid[WIFI_SSID_LEN + 1];
    uint8_t bssid[MAC_ADDR_LEN];
    uint8_t security;
    uint8_t pwd[WIFI_PASSWORD_LEN + 1];
    uint8_t channel;
} wifi_ap_info_t;

typedef struct {
    uint8_t sta_idx;
    uint8_t is_used;
    uint8_t sta_mac[MAC_ADDR_LEN];
    uint16_t aid;
} wifi_sta_basic_info_t;

typedef struct {
    uint8_t sta_idx;
} event_ap_sta_add_param_t;

typedef struct {
    uint8_t sta_idx;
} event_ap_sta_del_param_t;

struct wifi_link_status {
    uint8_t is_connected;
    uint8_t bssid[6];
    int rssi;
    int noise;
    char ssid[WIFI_SSID_LEN + 1];
    int channel;
    int state;
    uint16_t aid;
};

typedef struct wifi_link_status wifi_link_status_t;

typedef enum {
    STA_INACTIVE = 0,
    STA_IN_CONNECTING,
    STA_CONNECTED,
    STA_DISCONNECTED,
} wifi_link_state_t;

ls_err_t wifi_get_pmk(uint8_t *pmk);
ls_err_t wifi_set_pmk(const uint8_t *pmk);
ls_err_t wifi_get_link_status(wifi_link_status_t *link_status);
ls_err_t wifi_sta_connect(wifi_connect_cfg_t *cfg);
ls_err_t wifi_sta_disconnect(void);
ls_err_t wifi_sta_mode_enable(void);
ls_err_t wifi_sta_mode_disable(void);
ls_err_t wifi_get_mode(int vif_idx, wifi_mode_e *mode);
ls_err_t wifi_scan_start(wifi_scan_params_t *param);
ls_err_t wifi_sta_scanlist_dump(wifi_scan_result_t *results, int size, int *out_num);
ls_err_t wifi_get_sta_mac(uint8_t *mac_addr);
ls_err_t wifi_get_ap_mac(uint8_t *mac_addr);
ls_err_t wifi_ap_start(const wifi_ap_cfg_params_t *config);
ls_err_t wifi_ap_stop(void);
ls_err_t wifi_ap_get_basic_info(wifi_ap_info_t *ap_info);
ls_err_t wifi_ap_get_sta_info(wifi_sta_basic_info_t *sta_info, uint8_t sta_idx);
ls_err_t wifi_ap_sta_delete(uint8_t sta_idx);
ls_err_t wifi_ap_max_sta_num(uint8_t max_sta_supported);
ls_err_t wifi_get_ap_state(int *ap_state);

#ifdef __cplusplus
}
#endif
