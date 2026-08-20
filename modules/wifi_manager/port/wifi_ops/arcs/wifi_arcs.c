#include <errno.h>
#include <string.h>
#include <stdio.h>

#include "wifi_api.h"
#include "cache.h"
#include "ls_event.h"

#include "wifi_manager/dlist.h"
#include "wifi_manager/wifi_manager_wifi_ops.h"
#include "wifi_manager/wifi_manager.h"

#include "wifi_manager/priv/platform_dev.h"

// 类型转换函数声明

#define TAG                  "wifi_arcs"
#include "lisa_log.h"

#define WIFI_SCAN_MAX_NUMBER (32)
#define WIFI_CONNECT_RETRY_TIMES    3           //wifi lib连接失败后重试次数
#define WIFI_SCAN_DURATION_MAX_MS   150         //wifi scan最大持续时间(ms)，见 wifi_scan_params_t.duration

#ifndef CONFIG_WIFI_MGR_DISCONNECT_TIMEOUT
#define CONFIG_WIFI_MGR_DISCONNECT_TIMEOUT (3000)
#endif

#define GROUP_EVENTS_WIFI_STA_CONNECT_FINISH  (1<<0)
#define GROUP_EVENTS_WIFI_STA_CONNECT_FAILED  (1<<1)
#define GROUP_EVENTS_WIFI_AP_START_FINISH     (1<<2)
#define GROUP_EVENTS_WIFI_AP_STOP_FINISH      (1<<3)
#define GROUP_EVENTS_WIFI_STA_DISCONNECT_FINISH (1<<4)

static wifi_mgr_wifi_sta_config_t s_sta_config;
static wifi_mgr_wifi_sta_config_t s_connected_config;
static wifi_mgr_wifi_ap_config_t *s_ap_config_cache;
static EventGroupHandle_t wifi_events;
static int32_t connect_retry = WIFI_CONNECT_RETRY_TIMES;  //连上网的重试次数
static sys_dlist_t wifi_callback_list;
static bool s_sta_connected;
static bool s_disconnect_event_synthesized;
static bool s_ap_started;
static wifi_mgr_wifi_ap_sta_info_t s_ap_sta_cache[CFG_STA_MAX];

static inline wifi_mgr_wifi_encryption_mode_t convert_encryption_mode(wifi_security_e auth);
static wifi_security_e convert_to_ls_wifi_type(wifi_mgr_wifi_encryption_mode_t mode);
static void arcs_wifi_update_connected_info(wifi_mgr_wifi_sta_config_t *sta);
static bool arcs_wifi_parse_bssid(const char *bssid_str, uint8_t *bssid);
static uint16_t arcs_wifi_channel_to_freq(int channel);
static void arcs_wifi_format_mac(char *out, size_t out_size, const uint8_t *mac);
static void arcs_wifi_fill_ap_sta_info(wifi_mgr_wifi_ap_sta_info_t *dst, const wifi_sta_basic_info_t *src);
static void arcs_wifi_fill_ap_info(wifi_mgr_wifi_ap_info_t *dst, const wifi_ap_info_t *raw);
static void arcs_wifi_complete_ap_info_from_cache(wifi_mgr_wifi_ap_info_t *ap_info);
static int arcs_wifi_cache_ap_config(const wifi_mgr_wifi_ap_config_t *ap_config);
static void arcs_wifi_clear_ap_config_cache(void);
wifi_mgr_wifi_status_t arcs_wifi_sta_get_status(void);

void dispatch_callbacks(wifi_mgr_wifi_event_t events, void *event_data, uint32_t event_data_len)
{
    sys_dlist_t *list = &wifi_callback_list;
    wifi_mgr_wifi_event_cb_t *cb, *tmp;
    SYS_DLIST_FOR_EACH_CONTAINER_SAFE(list, cb, tmp, node) {
        if ((cb->events & events) && (cb->handler != NULL)) {
            cb->handler(cb->events & events, event_data, event_data_len, cb->arg);
        }
    }
}

static void arcs_wifi_fill_fail_info(wifi_mgr_connect_fail_info_t *fail_info,
                                     const event_connect_fail_param_t *event)
{
    if (event == NULL) {
        fail_info->error_code = -1;
        fail_info->status_code = -1;
        fail_info->reason_code = -1;
        return;
    }

    fail_info->error_code = event->erro_code;
    fail_info->status_code = event->status_code;
    fail_info->reason_code = event->reason_code;
}

static void arcs_wifi_dispatch_sta_disconnected(const wifi_mgr_connect_fail_info_t *fail_info,
                                                bool synthesized)
{
    wifi_mgr_disconnect_event_info_t disconnect_info = {0};

    if (!s_sta_connected) {
        return;
    }

    s_sta_connected = false;
    s_disconnect_event_synthesized = synthesized;
    memcpy(&disconnect_info.sta_config, &s_connected_config,
           sizeof(disconnect_info.sta_config));
    memcpy(&disconnect_info.fail_info, fail_info, sizeof(disconnect_info.fail_info));

    if (synthesized) {
        LISA_LOGW(TAG, "[WIFI-RECOVERY] missing disconnect event, synthesized");
    } else {
        LISA_LOGI(TAG, "wifi disconnected, error_code:%d, status_code:%d, reason_code:%d",
                  fail_info->error_code, fail_info->status_code,
                  fail_info->reason_code);
    }

    dispatch_callbacks(WIFI_MGR_WIFI_EVT_STA_DISCONNECTED, &disconnect_info,
                       sizeof(disconnect_info));
    xEventGroupSetBits(wifi_events, GROUP_EVENTS_WIFI_STA_DISCONNECT_FINISH);
}

static int arcs_wifi_wait_sta_disconnected(bool was_connected, uint32_t timeout_ms)
{
    wifi_mgr_connect_fail_info_t fail_info = {
        .error_code = -1,
        .status_code = -1,
        .reason_code = -1,
    };
    EventBits_t bits;
    wifi_mgr_wifi_status_t status;

    if (!was_connected || timeout_ms == 0U) {
        return 0;
    }

    bits = xEventGroupWaitBits(wifi_events,
                               GROUP_EVENTS_WIFI_STA_DISCONNECT_FINISH,
                               true, false, pdMS_TO_TICKS(timeout_ms));
    if (bits & GROUP_EVENTS_WIFI_STA_DISCONNECT_FINISH) {
        return 0;
    }

    status = arcs_wifi_sta_get_status();
    if (status == WIFI_MGR_WIFI_STATUS_STA_CONNECTED ||
        status == WIFI_MGR_WIFI_STATUS_STA_CONNECTING) {
        LISA_LOGE(TAG,
                  "[WIFI-RECOVERY] disconnect event timeout, link still active: %d",
                  status);
        return -ETIMEDOUT;
    }

    arcs_wifi_dispatch_sta_disconnected(&fail_info, true);
    return 0;
}

static int _wifi_event_wrap(void *arg, event_module_t event_module, int event_id, void *event_data)
{
    event_connect_fail_param_t *conn_fail_evt;
    wifi_mgr_connect_fail_info_t fail_info;

    switch (event_id) {
    case EVENT_WIFI_CONNECTED:
        arcs_wifi_update_connected_info(&s_sta_config);
        memcpy(&s_connected_config, &s_sta_config, sizeof(s_connected_config));
        s_sta_connected = true;
        s_disconnect_event_synthesized = false;
        dispatch_callbacks(WIFI_MGR_WIFI_EVT_STA_CONNECTED, &s_connected_config, sizeof(s_connected_config));
        xEventGroupSetBits(wifi_events, GROUP_EVENTS_WIFI_STA_CONNECT_FINISH);
        break;
    case EVENT_WIFI_DISCONNECT:
        conn_fail_evt = (event_connect_fail_param_t *)event_data;
        arcs_wifi_fill_fail_info(&fail_info, conn_fail_evt);
        if (s_sta_connected) {
            arcs_wifi_dispatch_sta_disconnected(&fail_info, false);
        } else if (s_disconnect_event_synthesized) {
            xEventGroupSetBits(wifi_events, GROUP_EVENTS_WIFI_STA_DISCONNECT_FINISH);
        } else {
            LISA_LOGI(TAG, "[%s %d], err:%d, status:%d, reason:%d",__FUNCTION__,__LINE__,
                     fail_info.error_code, fail_info.status_code, fail_info.reason_code);
            dispatch_callbacks(WIFI_MGR_WIFI_EVT_STA_CONNECTION_FAILED, &fail_info, sizeof(fail_info));
            xEventGroupSetBits(wifi_events, GROUP_EVENTS_WIFI_STA_CONNECT_FAILED);
        }
        break;
    case EVENT_WIFI_STA_CONNECT_FAIL:
        conn_fail_evt = (event_connect_fail_param_t *)event_data;
        arcs_wifi_fill_fail_info(&fail_info, conn_fail_evt);
        if (s_sta_connected) {
            arcs_wifi_dispatch_sta_disconnected(&fail_info, false);
        } else if (s_disconnect_event_synthesized) {
            xEventGroupSetBits(wifi_events, GROUP_EVENTS_WIFI_STA_DISCONNECT_FINISH);
        } else {
            LISA_LOGI(TAG, "[%s %d], err:%d, status:%d, reason:%d",__FUNCTION__,__LINE__,
                     fail_info.error_code, fail_info.status_code, fail_info.reason_code);
            dispatch_callbacks(WIFI_MGR_WIFI_EVT_STA_CONNECTION_FAILED, &fail_info, sizeof(fail_info));
            xEventGroupSetBits(wifi_events, GROUP_EVENTS_WIFI_STA_CONNECT_FAILED);
        }
        break;
    case EVENT_WIFI_AP_STARTED: {
        wifi_mgr_wifi_ap_info_t ap_info = {0};
        wifi_ap_info_t raw_info = {0};
        s_ap_started = true;
        memset(s_ap_sta_cache, 0, sizeof(s_ap_sta_cache));
        if (wifi_ap_get_basic_info(&raw_info) == LS_OK) {
            arcs_wifi_fill_ap_info(&ap_info, &raw_info);
        }
        arcs_wifi_complete_ap_info_from_cache(&ap_info);
        dispatch_callbacks(WIFI_MGR_WIFI_EVT_AP_STARTED, &ap_info, sizeof(ap_info));
        xEventGroupSetBits(wifi_events, GROUP_EVENTS_WIFI_AP_START_FINISH);
        break;
    }
    case EVENT_WIFI_AP_STOPPED:
        s_ap_started = false;
        arcs_wifi_clear_ap_config_cache();
        memset(s_ap_sta_cache, 0, sizeof(s_ap_sta_cache));
        dispatch_callbacks(WIFI_MGR_WIFI_EVT_AP_STOPPED, NULL, 0);
        xEventGroupSetBits(wifi_events, GROUP_EVENTS_WIFI_AP_STOP_FINISH);
        break;
    case EVENT_WIFI_AP_STA_ADD: {
        event_ap_sta_add_param_t *add_evt = (event_ap_sta_add_param_t *)event_data;
        wifi_mgr_wifi_ap_sta_info_t sta_info = {0};
        wifi_sta_basic_info_t raw_info = {0};
        if (add_evt != NULL) {
            sta_info.sta_idx = add_evt->sta_idx;
            if (wifi_ap_get_sta_info(&raw_info, add_evt->sta_idx) == LS_OK) {
                arcs_wifi_fill_ap_sta_info(&sta_info, &raw_info);
            }
            if (add_evt->sta_idx < CFG_STA_MAX) {
                s_ap_sta_cache[add_evt->sta_idx] = sta_info;
            }
        }
        dispatch_callbacks(WIFI_MGR_WIFI_EVT_AP_STA_CONNECTED, &sta_info, sizeof(sta_info));
        break;
    }
    case EVENT_WIFI_AP_STA_DEL: {
        event_ap_sta_del_param_t *del_evt = (event_ap_sta_del_param_t *)event_data;
        wifi_mgr_wifi_ap_sta_info_t sta_info = {0};
        wifi_sta_basic_info_t raw_info = {0};
        if (del_evt != NULL) {
            sta_info.sta_idx = del_evt->sta_idx;
            if (wifi_ap_get_sta_info(&raw_info, del_evt->sta_idx) == LS_OK) {
                arcs_wifi_fill_ap_sta_info(&sta_info, &raw_info);
            } else if (del_evt->sta_idx < CFG_STA_MAX) {
                sta_info = s_ap_sta_cache[del_evt->sta_idx];
                sta_info.sta_idx = del_evt->sta_idx;
            }
            sta_info.is_used = false;
        }
        dispatch_callbacks(WIFI_MGR_WIFI_EVT_AP_STA_DISCONNECTED, &sta_info, sizeof(sta_info));
        if (del_evt != NULL && del_evt->sta_idx < CFG_STA_MAX) {
            memset(&s_ap_sta_cache[del_evt->sta_idx], 0, sizeof(s_ap_sta_cache[del_evt->sta_idx]));
        }
        break;
    }
    default:
        LISA_LOGW(TAG, "[%s %d]unknow wifi event %d",__FUNCTION__,__LINE__, event_id);
        break;
    }
    return 0;
}

static void arcs_wifi_update_connected_info(wifi_mgr_wifi_sta_config_t *sta)
{
    if (sta == NULL) {
        return;
    }
    // ARCS 平台特有：在连接成功后读取 PMK 并填充到 s_sta_config
    uint8_t pmk[32];
    if (wifi_get_pmk(pmk) == LS_OK) {
        memcpy(sta->pmk, pmk, 32);
        sta->pmk_valid = 1;
        LISA_LOGI(TAG, "PMK cached in sta_config");
    } else {
        sta->pmk_valid = 0;
        LISA_LOGW(TAG, "Failed to get PMK from hardware");
    }
    // 连接成功后同步 BSSID 和信道信息
    struct wifi_link_status link_status;
    if (wifi_get_link_status(&link_status) == LS_OK) {
        snprintf(sta->bssid, sizeof(sta->bssid), "%02x:%02x:%02x:%02x:%02x:%02x", link_status.bssid[0],
                 link_status.bssid[1], link_status.bssid[2], link_status.bssid[3], link_status.bssid[4],
                 link_status.bssid[5]);
        sta->channel = link_status.channel;
    }
}

int arcs_wifi_init(void)
{
    wifi_events = xEventGroupCreate();
    s_sta_connected = false;
    s_disconnect_event_synthesized = false;
    s_ap_started = false;
    arcs_wifi_clear_ap_config_cache();
    memset(s_ap_sta_cache, 0, sizeof(s_ap_sta_cache));
    memset(&s_sta_config, 0, sizeof(s_sta_config));
    memset(&s_connected_config, 0, sizeof(s_connected_config));
    sys_dlist_init(&wifi_callback_list);
    ls_event_register_cb(EVENT_WIFI, EVENT_WIFI_CONNECTED, _wifi_event_wrap, NULL);
    ls_event_register_cb(EVENT_WIFI, EVENT_WIFI_DISCONNECT, _wifi_event_wrap, NULL);
    ls_event_register_cb(EVENT_WIFI, EVENT_WIFI_STA_CONNECT_FAIL, _wifi_event_wrap, NULL);
    ls_event_register_cb(EVENT_WIFI, EVENT_WIFI_AP_STARTED, _wifi_event_wrap, NULL);
    ls_event_register_cb(EVENT_WIFI, EVENT_WIFI_AP_STOPPED, _wifi_event_wrap, NULL);
    ls_event_register_cb(EVENT_WIFI, EVENT_WIFI_AP_STA_ADD, _wifi_event_wrap, NULL);
    ls_event_register_cb(EVENT_WIFI, EVENT_WIFI_AP_STA_DEL, _wifi_event_wrap, NULL);
    return 0;
};

int arcs_wifi_deinit(void)
{
    ls_event_unregister_cb(EVENT_WIFI, EVENT_WIFI_CONNECTED, _wifi_event_wrap);
    ls_event_unregister_cb(EVENT_WIFI, EVENT_WIFI_DISCONNECT, _wifi_event_wrap);
    ls_event_unregister_cb(EVENT_WIFI, EVENT_WIFI_STA_CONNECT_FAIL, _wifi_event_wrap);
    ls_event_unregister_cb(EVENT_WIFI, EVENT_WIFI_AP_STARTED, _wifi_event_wrap);
    ls_event_unregister_cb(EVENT_WIFI, EVENT_WIFI_AP_STOPPED, _wifi_event_wrap);
    ls_event_unregister_cb(EVENT_WIFI, EVENT_WIFI_AP_STA_ADD, _wifi_event_wrap);
    ls_event_unregister_cb(EVENT_WIFI, EVENT_WIFI_AP_STA_DEL, _wifi_event_wrap);
    vEventGroupDelete(wifi_events);
    arcs_wifi_clear_ap_config_cache();
    return 0;
};

int arcs_wifi_add_callback(wifi_mgr_wifi_event_cb_t *wifi_event_cb)
{
    if (wifi_event_cb == NULL) {
        return -EINVAL;
    }

    sys_dlist_prepend(&wifi_callback_list, &wifi_event_cb->node);
    return 0;
};

int arcs_wifi_remove_callback(wifi_mgr_wifi_event_cb_t *wifi_event_cb)
{
    int ret = -ENXIO;
    sys_dlist_t *list = &wifi_callback_list;
    wifi_mgr_wifi_event_cb_t *cb, *tmp;
    SYS_DLIST_FOR_EACH_CONTAINER_SAFE(list, cb, tmp, node)
    {
        if (cb == wifi_event_cb) {
            sys_dlist_remove(&cb->node);
            ret = 0;
            break;
        }
    }
    return ret;
}

int arcs_wifi_sta_enable(void)
{
    return wifi_sta_mode_enable();
}

int arcs_wifi_sta_disable(void)
{
    bool was_connected = s_sta_connected;
    int ret;

    xEventGroupClearBits(wifi_events, GROUP_EVENTS_WIFI_STA_DISCONNECT_FINISH);
    ret = wifi_sta_mode_disable();
    if (ret != LS_OK) {
        return ret;
    }

    return arcs_wifi_wait_sta_disconnected(was_connected,
                                           CONFIG_WIFI_MGR_DISCONNECT_TIMEOUT);
}

bool arcs_wifi_sta_is_enable(void)
{
    wifi_mode_e mode;
    wifi_get_mode(WIFI_VIF_DEFAULT_IDX, &mode);
    return (mode == WIFI_MODE_STA);
}

int arcs_wifi_scan_ap(wifi_mgr_wifi_scan_info_t *ap_info, uint32_t size, uint32_t timeout_ms)
{
    int ret;
    int i;
    wifi_scan_params_t* p_scan_param = NULL;
    wifi_scan_result_t *p_scan_results = NULL;
    int nb_res;
    int* p_nb_res = NULL;
    wifi_mgr_scan_ap_list_t dev_scan_ap_list;

    p_scan_param = PLATFORM_MEM_NOCACHE_MALLOC(sizeof(wifi_scan_params_t));
    p_nb_res = PLATFORM_MEM_NOCACHE_MALLOC(sizeof(int));
    if((p_scan_param == NULL) || (p_nb_res == NULL)){
        LISA_LOGE(TAG,"[%s %d]malloc failed",__FUNCTION__,__LINE__);
        return -ENOMEM;
    }

    memset(p_scan_param, 0, sizeof(wifi_scan_params_t));
    p_scan_param->duration = WIFI_SCAN_DURATION_MAX_MS;
    ret = wifi_scan_start(p_scan_param);
    if (ret != LS_OK) {
        LISA_LOGE(TAG, "Scan error %d\n", ret);
        ret = -EIO;
        goto _cleanup;
    }

    ls_event_wait(EVENT_WIFI, EVENT_WIFI_SCAN_DONE, LS_NEVER_TIMEOUT);
    // as scan_results will be write on the other core and read on this core,
    // should use rtos_aligned_malloc, aligned by HAL_DCACHE_CFG_LINE_SIZE
    p_scan_results = PLATFORM_MEM_ALIGN_MALLOC(HAL_DCACHE_CFG_LINE_SIZE, sizeof(wifi_scan_result_t) * size);
    if (!p_scan_results) {
        LISA_LOGE(TAG, "[%s %d]malloc size:%d failed", __FUNCTION__, __LINE__, sizeof(wifi_scan_result_t) * size);
        ret = -ENOMEM;
        goto _cleanup;
    }
    wifi_sta_scanlist_dump(p_scan_results, size, p_nb_res);
    HAL_InvalidateDCache_by_Addr((uint32_t *)p_scan_results, sizeof(wifi_scan_result_t) * size);
    nb_res = *p_nb_res;
    LISA_LOGI(TAG, "Got %d scan results,ret:%d\n", *p_nb_res, ret);

    for (i = 0; i < *p_nb_res; i++) {
        snprintf(ap_info[i].ssid, sizeof(ap_info[i].ssid), "%s", p_scan_results[i].ssid);
        snprintf(ap_info[i].bssid, sizeof(ap_info[i].bssid), "%02x:%02x:%02x:%02x:%02x:%02x", p_scan_results[i].bssid[0],
                 p_scan_results[i].bssid[1], p_scan_results[i].bssid[2], p_scan_results[i].bssid[3], p_scan_results[i].bssid[4],
                 p_scan_results[i].bssid[5]);
        ap_info[i].rssi = p_scan_results[i].rssi;
        ap_info[i].channel = p_scan_results[i].channel;
        ap_info[i].encryption_mode = convert_encryption_mode(p_scan_results[i].auth);
    }
    dev_scan_ap_list.ap_info = ap_info;
    dev_scan_ap_list.count = nb_res;
    dispatch_callbacks(WIFI_MGR_WIFI_EVT_SCAN_DONE, &dev_scan_ap_list, sizeof(dev_scan_ap_list));

_cleanup:
    if(p_scan_param){
        PLATFORM_MEM_FREE(p_scan_param);
    }

    if(p_scan_results){
        PLATFORM_MEM_FREE(p_scan_results);
    }

    if(p_nb_res){
        PLATFORM_MEM_FREE(p_nb_res);
    }
    if(ret < 0){
        return ret;
    }
    return nb_res;
};

int arcs_wifi_sta_connect(wifi_mgr_wifi_sta_config_t *sta_config, uint32_t timeout_ms)
{
    wifi_connect_cfg_t* pcfg;
    EventBits_t uxBits;
    int ret;

    pcfg = PLATFORM_MEM_NOCACHE_MALLOC(sizeof(wifi_connect_cfg_t));
    if(pcfg == NULL){
        LISA_LOGE(TAG,"[%s %d]malloc failed",__FUNCTION__,__LINE__);
        return -ENOMEM;
    }
   
    memset(pcfg, 0, sizeof(wifi_connect_cfg_t));

    pcfg->failure_retry_cnt = connect_retry;
    pcfg->sec = convert_to_ls_wifi_type(sta_config->encryption_mode);
    snprintf((char*)pcfg->ssid, sizeof(pcfg->ssid), "%s", sta_config->ssid);
    snprintf((char*)pcfg->key, sizeof(pcfg->key), "%s", sta_config->pwd);
    memcpy(&s_sta_config,sta_config,sizeof(wifi_mgr_wifi_sta_config_t));
    uint16_t freq = arcs_wifi_channel_to_freq(sta_config->channel);
    if (freq != 0) {
        pcfg->freq[0] = freq;
        pcfg->freq[1] = freq;
    }
    if (sta_config->bssid[0] != '\0') {
        arcs_wifi_parse_bssid(sta_config->bssid, pcfg->bssid);
    }

    // ARCS 平台特有：在连接前恢复 PMK 到硬件
    if (sta_config->pmk_valid) {
        ls_err_t pmk_ret = wifi_set_pmk(sta_config->pmk);
        if (pmk_ret == LS_OK) {
            LISA_LOGI(TAG, "PMK restored to hardware for fast reconnection");
        } else {
            LISA_LOGW(TAG, "Failed to restore PMK: %d, will use normal connect", pmk_ret);
            // PMK 恢复失败不影响连接，继续正常连接流程
        }
    }

    s_disconnect_event_synthesized = false;
    xEventGroupClearBits(wifi_events, GROUP_EVENTS_WIFI_STA_CONNECT_FINISH | GROUP_EVENTS_WIFI_STA_CONNECT_FAILED);

    LISA_LOGD(TAG, "Calling wifi_sta_connect...");
    LISA_LOGD(TAG, "BSSID: %02x:%02x:%02x:%02x:%02x:%02x",
              pcfg->bssid[0], pcfg->bssid[1], pcfg->bssid[2],
              pcfg->bssid[3], pcfg->bssid[4], pcfg->bssid[5]);
    LISA_LOGD(TAG, "SSID: %s", pcfg->ssid);
    LISA_LOGD(TAG, "Key: %s", pcfg->key);
    LISA_LOGD(TAG, "Freq: %u/%u", pcfg->freq[0], pcfg->freq[1]);
    LISA_LOGD(TAG, "PMK valid: %d", sta_config->pmk_valid);
    if (sta_config->pmk_valid) {
        LISA_LOGD(TAG, "PMK: %02X:%02X:%02X:%02X:%02X:%02X", sta_config->pmk[0], sta_config->pmk[1], sta_config->pmk[2], sta_config->pmk[3], sta_config->pmk[4], sta_config->pmk[5]);
    }

    ret = wifi_sta_connect(pcfg);
    if (ret != LS_OK) {
        LISA_LOGE(TAG, "WIFI connect failed,err%d \r\n", ret);
        ret = -EIO;
    }
    uxBits = xEventGroupWaitBits(wifi_events, GROUP_EVENTS_WIFI_STA_CONNECT_FINISH | GROUP_EVENTS_WIFI_STA_CONNECT_FAILED, true, false, pdMS_TO_TICKS(timeout_ms));
    if (uxBits & GROUP_EVENTS_WIFI_STA_CONNECT_FAILED) {
        ret = -EIO;
    } else if (!(uxBits & GROUP_EVENTS_WIFI_STA_CONNECT_FINISH)) {
        ret = -ETIMEDOUT;
    } else if (!s_sta_connected) {
        LISA_LOGW(TAG, "connected then immediately disconnected, treat as failure");
        ret = -ECONNRESET;
    }

_cleanup:
    if(pcfg != NULL){
        PLATFORM_MEM_FREE(pcfg);
    }
    LISA_LOGI(TAG, "arcs_wifi_sta_connect return: %d", ret);
    return ret;
}

int arcs_wifi_sta_disconnect(uint32_t timeout_ms)
{
    bool was_connected = s_sta_connected;
    int ret;

    xEventGroupClearBits(wifi_events, GROUP_EVENTS_WIFI_STA_DISCONNECT_FINISH);
    ret = wifi_sta_disconnect();
    if (ret != LS_OK) {
        LISA_LOGE(TAG, "WIFI disconnect failed,err%d \r\n", ret);
        return -EIO;
    }

    return arcs_wifi_wait_sta_disconnected(was_connected, timeout_ms);
}


wifi_mgr_wifi_status_t arcs_wifi_sta_get_status(void)
{
    int ret;
    wifi_link_status_t* p_link_status;
    int state = WIFI_MGR_WIFI_STATUS_STA_UNKNOWN;

    p_link_status = PLATFORM_MEM_NOCACHE_MALLOC(sizeof(wifi_link_status_t));
    if(p_link_status == NULL){
        LISA_LOGE(TAG,"[%s %d]malloc failed",__FUNCTION__,__LINE__);
        return -ENOMEM;
    }

    ret = wifi_get_link_status(p_link_status);

    if (ret) {
        LISA_LOGE(TAG,"WIFI get link status failed,ret:%d\r\n", ret);
        state = WIFI_MGR_WIFI_STATUS_STA_UNKNOWN;
    } else {
        LISA_LOGI(TAG,"WIFI get link status:%d\r\n", p_link_status->state);
        switch (p_link_status->state) {
        case STA_INACTIVE:
            state = WIFI_MGR_WIFI_STATUS_STA_DISCONNECTED;
            break;
        case STA_IN_CONNECTING:
            state = WIFI_MGR_WIFI_STATUS_STA_CONNECTING;
            break;
        case STA_CONNECTED:
            state = WIFI_MGR_WIFI_STATUS_STA_CONNECTED;
            break;
        case STA_DISCONNECTED:
            state = WIFI_MGR_WIFI_STATUS_STA_DISCONNECTED;
            break;
        default:
            LISA_LOGE(TAG, "Not in STA mode \r\n");
            break;
        }
    }

    PLATFORM_MEM_FREE(p_link_status);

    return state;
}

int arcs_wifi_get_mac(uint8_t *mac_addr)
{
    int ret;
    uint8_t *p_mac;

    p_mac = PLATFORM_MEM_NOCACHE_MALLOC(sizeof(uint8_t)*6);
    if(p_mac == NULL){
        LISA_LOGE(TAG,"[%s %d]malloc failed",__FUNCTION__,__LINE__);
        return -ENOMEM;
    }

    ret = wifi_get_sta_mac(p_mac);
    memcpy(mac_addr,p_mac,6);

    if(p_mac != NULL){
        PLATFORM_MEM_FREE(p_mac);
    }

    if (ret) {
        LISA_LOGE(TAG, "WIFI get sta mac failed,err:%d", ret);
        return -EIO;
    }


    return 0;
}

int arcs_wifi_ap_start(const wifi_mgr_wifi_ap_config_t *ap_config, uint32_t timeout_ms)
{
    wifi_ap_cfg_params_t cfg = {0};
    EventBits_t uxBits;
    int ret;

    if (ap_config == NULL) {
        return -EINVAL;
    }

    snprintf((char *)cfg.ssid, sizeof(cfg.ssid), "%s", ap_config->ssid);
    snprintf((char *)cfg.pwd, sizeof(cfg.pwd), "%s", ap_config->pwd);
    cfg.sec = convert_to_ls_wifi_type(ap_config->encryption_mode);
    cfg.channel = ap_config->channel;
    cfg.bw = ap_config->bandwidth;
    cfg.ap_max_inactivity = ap_config->max_inactivity_sec;

    if (ap_config->max_sta_num > 0U) {
        ret = wifi_ap_max_sta_num(ap_config->max_sta_num);
        if (ret != LS_OK) {
            LISA_LOGE(TAG, "set SoftAP max sta failed, err:%d", ret);
            return -EIO;
        }
    }

    ret = arcs_wifi_cache_ap_config(ap_config);
    if (ret != 0) {
        return ret;
    }

    xEventGroupClearBits(wifi_events, GROUP_EVENTS_WIFI_AP_START_FINISH);
    ret = wifi_ap_start(&cfg);
    if (ret != LS_OK) {
        LISA_LOGE(TAG, "SoftAP start failed, err:%d", ret);
        arcs_wifi_clear_ap_config_cache();
        return -EIO;
    }

    if (timeout_ms == 0U) {
        return 0;
    }

    uxBits = xEventGroupWaitBits(wifi_events, GROUP_EVENTS_WIFI_AP_START_FINISH, true, false, pdMS_TO_TICKS(timeout_ms));
    if (!(uxBits & GROUP_EVENTS_WIFI_AP_START_FINISH)) {
        ret = wifi_ap_stop();
        if (ret != LS_OK) {
            LISA_LOGE(TAG, "stop timed out SoftAP failed, err:%d", ret);
        }
        arcs_wifi_clear_ap_config_cache();
        return -ETIMEDOUT;
    }
    return 0;
}

int arcs_wifi_ap_stop(uint32_t timeout_ms)
{
    EventBits_t uxBits;
    int ret;

    xEventGroupClearBits(wifi_events, GROUP_EVENTS_WIFI_AP_STOP_FINISH);
    ret = wifi_ap_stop();
    if (ret != LS_OK) {
        LISA_LOGE(TAG, "SoftAP stop failed, err:%d", ret);
        return -EIO;
    }

    if (timeout_ms == 0U) {
        return 0;
    }

    uxBits = xEventGroupWaitBits(wifi_events, GROUP_EVENTS_WIFI_AP_STOP_FINISH, true, false, pdMS_TO_TICKS(timeout_ms));
    if (!(uxBits & GROUP_EVENTS_WIFI_AP_STOP_FINISH)) {
        return -ETIMEDOUT;
    }
    return 0;
}

bool arcs_wifi_ap_is_enable(void)
{
    int ap_state = 0;
    if (wifi_get_ap_state(&ap_state) != LS_OK) {
        return s_ap_started;
    }
    return ap_state != 0;
}

int arcs_wifi_ap_get_info(wifi_mgr_wifi_ap_info_t *ap_info)
{
    wifi_ap_info_t raw_info = {0};
    int ret;

    if (ap_info == NULL) {
        return -EINVAL;
    }

    ret = wifi_ap_get_basic_info(&raw_info);
    if (ret != LS_OK) {
        LISA_LOGE(TAG, "SoftAP get info failed, err:%d", ret);
        return -EIO;
    }

    memset(ap_info, 0, sizeof(*ap_info));
    arcs_wifi_fill_ap_info(ap_info, &raw_info);
    arcs_wifi_complete_ap_info_from_cache(ap_info);
    return 0;
}

int arcs_wifi_ap_get_sta_list(wifi_mgr_wifi_ap_sta_info_t *sta_list, uint32_t size)
{
    uint32_t count = 0;

    if (sta_list == NULL && size > 0U) {
        return -EINVAL;
    }

    for (uint8_t i = 0; i < CFG_STA_MAX; i++) {
        wifi_sta_basic_info_t raw_info = {0};
        if (wifi_ap_get_sta_info(&raw_info, i) != LS_OK || !raw_info.is_used) {
            continue;
        }
        if (count < size) {
            arcs_wifi_fill_ap_sta_info(&sta_list[count], &raw_info);
            if (raw_info.sta_idx < CFG_STA_MAX) {
                s_ap_sta_cache[raw_info.sta_idx] = sta_list[count];
            }
        }
        count++;
    }

    return (int)count;
}

int arcs_wifi_ap_delete_sta(uint8_t sta_idx)
{
    int ret = wifi_ap_sta_delete(sta_idx);
    if (ret != LS_OK) {
        LISA_LOGE(TAG, "SoftAP delete sta failed, err:%d", ret);
        return -EIO;
    }
    return 0;
}

static wifi_security_e convert_to_ls_wifi_type(wifi_mgr_wifi_encryption_mode_t mode)
{
    wifi_security_e auth = WIFI_SEC_UNKNOWN;

    LISA_LOGI(TAG,"[%s %d]mode:%d", __FUNCTION__, __LINE__, mode);

    switch (mode) {
    case WIFI_MGR_WIFI_AUTH_AUTO:
        auth = WIFI_SEC_AUTO;
        break;
    case WIFI_MGR_WIFI_AUTH_OPEN:
        auth = WIFI_SEC_OPEN;
        break;
    case WIFI_MGR_WIFI_AUTH_WEP:
        auth = WIFI_SEC_WEP;
        break;
    case WIFI_MGR_WIFI_AUTH_WPA_PSK:
        auth = WIFI_SEC_WPA_PSK;
        break;
    case WIFI_MGR_WIFI_AUTH_WPA2_PSK:
        auth = WIFI_SEC_WPA2_PSK;
        break;
    case WIFI_MGR_WIFI_AUTH_WPA_WPA2_PSK:
        auth = WIFI_SEC_WPA_PSK_WPA2_PSK;
        break;
    case WIFI_MGR_WIFI_AUTH_WPA2_ENTERPRISE:
        auth = WIFI_SEC_WPA_ENTERPRISE;
        break;
    case WIFI_MGR_WIFI_AUTH_WPA3_PSK:
        auth = WIFI_SEC_WPA3_SAE;
        break;
    case WIFI_MGR_WIFI_AUTH_UNKNOWN:
        auth = WIFI_SEC_UNKNOWN;
        break;
    default:
        break;
    }

    return auth;
}

static inline wifi_mgr_wifi_encryption_mode_t convert_encryption_mode(wifi_security_e auth)
{

    wifi_mgr_wifi_encryption_mode_t mode = WIFI_MGR_WIFI_AUTH_UNKNOWN;

    switch (auth) {
    case WIFI_SEC_AUTO:
        mode = WIFI_MGR_WIFI_AUTH_AUTO;
        break;
    case WIFI_SEC_OPEN:
        mode = WIFI_MGR_WIFI_AUTH_OPEN;
        break;
    case WIFI_SEC_WEP:
        mode = WIFI_MGR_WIFI_AUTH_WEP;
        break;
    case WIFI_SEC_WPA_PSK:
        mode = WIFI_MGR_WIFI_AUTH_WPA_PSK;
        break;
    case WIFI_SEC_WPA2_PSK:
        mode = WIFI_MGR_WIFI_AUTH_WPA2_PSK;
        break;
    case WIFI_SEC_WPA_PSK_WPA2_PSK:
        mode = WIFI_MGR_WIFI_AUTH_WPA_WPA2_PSK;
        break;
    case WIFI_SEC_WPA_ENTERPRISE:
        mode = WIFI_MGR_WIFI_AUTH_WPA2_ENTERPRISE;
        break;
    case WIFI_SEC_WPA3_SAE:
        mode = WIFI_MGR_WIFI_AUTH_WPA3_PSK;
        break;
    case WIFI_SEC_WPA2_PSK_WPA3_SAE:
        mode = WIFI_MGR_WIFI_AUTH_UNKNOWN;
        break;
    default:
        break;
    }

    return mode;
}

static uint16_t arcs_wifi_channel_to_freq(int channel)
{
    if (channel < 1 || channel > 14) {
        return 0;
    }
    return (uint16_t)(2412 + (channel - 1) * 5);
}

static bool arcs_wifi_parse_bssid(const char *bssid_str, uint8_t *bssid)
{
    unsigned int parts[6];
    if (bssid_str == NULL || bssid == NULL) {
        return false;
    }
    if (sscanf(bssid_str, "%02x:%02x:%02x:%02x:%02x:%02x",
               &parts[0], &parts[1], &parts[2],
               &parts[3], &parts[4], &parts[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (parts[i] > 0xFF) {
            return false;
        }
        bssid[i] = (uint8_t)parts[i];
    }
    return true;
}

static void arcs_wifi_format_mac(char *out, size_t out_size, const uint8_t *mac)
{
    if (out == NULL || out_size == 0U || mac == NULL) {
        return;
    }
    snprintf(out, out_size, "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static bool arcs_wifi_mac_is_zero(const uint8_t *mac)
{
    if (mac == NULL) {
        return true;
    }
    for (size_t i = 0; i < 6U; i++) {
        if (mac[i] != 0U) {
            return false;
        }
    }
    return true;
}

static void arcs_wifi_fill_ap_info(wifi_mgr_wifi_ap_info_t *dst, const wifi_ap_info_t *raw)
{
    if (dst == NULL || raw == NULL) {
        return;
    }
    snprintf(dst->ssid, sizeof(dst->ssid), "%s", raw->ssid);
    snprintf(dst->pwd, sizeof(dst->pwd), "%s", raw->pwd);
    arcs_wifi_format_mac(dst->bssid, sizeof(dst->bssid), raw->bssid);
    dst->channel = raw->channel;
    dst->encryption_mode = convert_encryption_mode(raw->security);
}

static void arcs_wifi_complete_ap_info_from_cache(wifi_mgr_wifi_ap_info_t *ap_info)
{
    uint8_t mac[6];
    bool used_config = false;

    if (ap_info == NULL) {
        return;
    }
    if (s_ap_config_cache != NULL && ap_info->ssid[0] == '\0') {
        snprintf(ap_info->ssid, sizeof(ap_info->ssid), "%s", s_ap_config_cache->ssid);
        used_config = true;
    }
    if (s_ap_config_cache != NULL && ap_info->pwd[0] == '\0') {
        snprintf(ap_info->pwd, sizeof(ap_info->pwd), "%s", s_ap_config_cache->pwd);
    }
    if ((ap_info->bssid[0] == '\0' || strcmp(ap_info->bssid, "00:00:00:00:00:00") == 0) &&
        wifi_get_ap_mac(mac) == LS_OK && !arcs_wifi_mac_is_zero(mac)) {
        arcs_wifi_format_mac(ap_info->bssid, sizeof(ap_info->bssid), mac);
    }
    if (ap_info->channel == 0U) {
        ap_info->channel = (s_ap_config_cache == NULL || s_ap_config_cache->channel == 0U) ?
                           6U : s_ap_config_cache->channel;
    }
    if (s_ap_config_cache != NULL &&
        (used_config || ap_info->encryption_mode == WIFI_MGR_WIFI_AUTH_UNKNOWN)) {
        ap_info->encryption_mode = s_ap_config_cache->encryption_mode;
    }
}

static int arcs_wifi_cache_ap_config(const wifi_mgr_wifi_ap_config_t *ap_config)
{
    if (ap_config == NULL) {
        return -EINVAL;
    }
    if (s_ap_config_cache == NULL) {
        s_ap_config_cache = PLATFORM_MEM_MALLOC(sizeof(*s_ap_config_cache));
        if (s_ap_config_cache == NULL) {
            return -ENOMEM;
        }
    }
    memcpy(s_ap_config_cache, ap_config, sizeof(*s_ap_config_cache));
    return 0;
}

static void arcs_wifi_clear_ap_config_cache(void)
{
    if (s_ap_config_cache != NULL) {
        PLATFORM_MEM_FREE(s_ap_config_cache);
        s_ap_config_cache = NULL;
    }
}

static void arcs_wifi_fill_ap_sta_info(wifi_mgr_wifi_ap_sta_info_t *dst, const wifi_sta_basic_info_t *src)
{
    if (dst == NULL || src == NULL) {
        return;
    }
    memset(dst, 0, sizeof(*dst));
    dst->sta_idx = src->sta_idx;
    dst->is_used = src->is_used != 0;
    arcs_wifi_format_mac(dst->mac, sizeof(dst->mac), src->sta_mac);
    dst->aid = src->aid;
}


// WiFi Manager 操作结构体
static wifi_manager_wifi_ops_t arcs_mgr_wifi_ops = {
    .init = arcs_wifi_init,
    .deinit = arcs_wifi_deinit,
    .sta_enable = arcs_wifi_sta_enable,
    .sta_disable = arcs_wifi_sta_disable,
    .sta_is_enable = arcs_wifi_sta_is_enable,
    .add_callback = arcs_wifi_add_callback,
    .remove_callback = arcs_wifi_remove_callback,
    .scan_ap = arcs_wifi_scan_ap,
    .sta_connect = arcs_wifi_sta_connect,
    .sta_disconnect = arcs_wifi_sta_disconnect,
    .sta_get_status = arcs_wifi_sta_get_status,
    .get_mac = arcs_wifi_get_mac,
    .ap_start = arcs_wifi_ap_start,
    .ap_stop = arcs_wifi_ap_stop,
    .ap_is_enable = arcs_wifi_ap_is_enable,
    .ap_get_info = arcs_wifi_ap_get_info,
    .ap_get_sta_list = arcs_wifi_ap_get_sta_list,
    .ap_delete_sta = arcs_wifi_ap_delete_sta,
};

// 获取 WiFi Manager 操作接口
wifi_manager_wifi_ops_t* wifi_manager_arcs_wifi_ops_get(void)
{
    return &arcs_mgr_wifi_ops;
}
