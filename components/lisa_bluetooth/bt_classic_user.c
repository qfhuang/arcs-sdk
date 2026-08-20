/*
 * bt_stack_if.c
 *
 *  bt stack interface functions
 */

/*
 * INCLUDES
 ****************************************************************************************
 */
#include <string.h>
#include <assert.h>
#include <stdlib.h>    // standard lib functions
#include <stddef.h>    // standard definitions
#include <stdint.h>    // standard integer definition
#include <stdbool.h>   // boolean definition

#include "FreeRTOS.h"
#include "task.h"
#include "log_print.h"
#include "nvs.h"

//#include "plf.h"

#include "ble_task.h"
#include "ble_drv.h"
#include "ble_plf_config.h"
#include "ble_gap.h"
#include "ble_prf.h"

#include "bt_classic_if.h"
#include "avrcp_volume_sync_policy.h"

#include "bt_stack_cfg.h"
#include "bt_stack_hal.h"
#include "bt_stack_upper.h"
#include "bt_a2dp_tx_counter.h"

#if BT_STACK_PRESENT
#include "bt_a2dp.h"
#include "bt_avrcp.h"
#include "bt_music_hal.h"
#include "bt_hfp.h"
#include "bt_call_hal.h"

__attribute__((weak)) void bt_audio_adapter_a2dp_media_rsp(uint8_t conidx, uint8_t *data, uint16_t status)
{
    (void)conidx;
    (void)data;
    (void)status;
}

static gap_bdaddr_t s_classic_peer_addr;
static bool s_classic_peer_valid;
static bool s_pin_missing_auth_retried;
static bool s_profile_connect_pending;
static uint8_t s_profile_connect_conidx;
#if BT_MUSIC_PRESENT
static avrcp_volume_sync_policy_t s_avrcp_volume_sync_policy;
#endif

/*
 * DEFINES
 ****************************************************************************************
 */

#define BT_STACK_HFP_CODEC_TYPE    (BT_STACK_HFP_MSBC_SUPPORT + HFP_MEDIA_CODEC_CVSD)

#define BT_STACK_HFP_VOLUME_DEFAULT    (8)

#define BT_STACK_AVRCP_VOLUME_DEFAULT  (0x40)
#define BT_STACK_AVRCP_VOLUME_STEP     (8)

/* 角色配置（从 Kconfig 获取） */
#ifdef CONFIG_BT_CLASSIC_ROLE_SOURCE
    #define BT_STACK_A2DP_ROLE          BT_A2DP_SOURCE
    #define BT_STACK_HFP_ROLE           BT_HFP_ROLE_HF_AG
    #define BT_STACK_HFP_FEATS          ((BT_HFP_AGSF_WBS * BT_STACK_HFP_MSBC_SUPPORT)|BT_HFP_AGSF_NREC)
    #define BT_STACK_HFP_PEER_ROLE      BT_HFP_ROLE_HF
    #define BT_MUSIC_SOURCE_SEND_DUMMY  (0)
    #define BT_HFP_SOURCE_SEND_DUMMY    (0)
#else
    #define BT_STACK_A2DP_ROLE          BT_A2DP_SINK
    #define BT_STACK_HFP_ROLE           BT_HFP_ROLE_HF
    #define BT_STACK_HFP_FEATS          ((BT_HFP_AGSF_WBS * BT_STACK_HFP_MSBC_SUPPORT)|BT_HFP_HFSF_VOL_CTL|BT_HFP_HFSF_NREC)
    #define BT_STACK_HFP_PEER_ROLE      BT_HFP_ROLE_HF_AG
    #define BT_MUSIC_SOURCE_SEND_DUMMY  (0)
    #define BT_HFP_SOURCE_SEND_DUMMY    (0)
#endif

#if (BT_HFP_SOURCE_SEND_DUMMY && BT_MUSIC_SOURCE_SEND_DUMMY)
    #error "Only one dummy can be set to 1!"
#endif

/* HFP SCO 数据回环测试 */
#define BT_CALL_SCO_SEND_DUMMY       (0)


/*
 * LOCAL FUNCTIONS DECLARATION
 ****************************************************************************************
 */
static void bt_stack_classic_key_req(uint8_t conidx, uint8_t key_type, uint32_t key);
static void bt_stack_classic_delete_current_bond(void);
static bool bt_stack_classic_retry_auth_after_pin_missing(uint8_t conidx);

#if BT_MUSIC_PRESENT
static void a2dp_enable_cmp(uint16_t status);
static void a2dp_revoke_cmp(uint16_t status);
static void a2dp_connect_cmp(uint8_t conidx, uint16_t status);
static void a2dp_disconnect_cmp(uint8_t conidx, uint16_t status);
static void a2dp_start_ind(uint8_t conidx, uint8_t codec, uint8_t ch, uint16_t sample_rate);
static void a2dp_stop_ind(uint8_t conidx, uint8_t status);
static void a2dp_media_ind(uint8_t conidx, uint8_t frame_num, uint16_t seq, uint16_t len, uint8_t *data);
static void a2dp_media_rsp(uint8_t conidx, uint8_t *data, uint16_t status);

static void avrcp_connect_cmp(uint8_t conidx, uint16_t status);
static void avrcp_disconnect_cmp(uint8_t conidx, uint16_t status);
static void avrcp_avrcp_press_cmp(uint8_t conidx, uint16_t status);
static void avrcp_notify_cmp(uint8_t conidx, uint16_t status);
static void avrcp_media_cmp(uint8_t conidx, uint16_t status);
static void avrcp_local_play_status_set(uint8_t conidx, uint8_t play_status);
static void avrcp_avrcp_press_ind(uint8_t conidx, uint8_t key_type, uint8_t key_id, uint8_t key_value);
static void avrcp_notify_ind(uint8_t conidx, uint8_t c_r, uint8_t event_id, uint8_t event_value);
static void avrcp_media_ind(uint8_t conidx, uint8_t info_id);
static void avrcp_absolute_volume_cfm(uint8_t conidx, uint16_t status, uint8_t volume);
static void avrcp_set_absolute_volume_cmp(uint8_t conidx, uint16_t status);
static void avrcp_absolute_volume_support_ind(uint8_t conidx, uint8_t support);
static void avrcp_set_absolute_volume_ind(uint8_t conidx, uint8_t volume);
static void avrcp_disconnect_ind(uint8_t conidx, uint16_t reason);
static void avrcp_source_volume_request(uint8_t conidx, uint8_t volume,
                                        const char *reason);
static void avrcp_source_volume_complete(uint8_t conidx, const char *reason);
#endif

#if BT_CALL_PRESENT
static void hfp_enable_cmp(uint16_t status);
static void hfp_disable_cmp(uint16_t status);
static void hfp_connect_cmp(uint8_t conidx, uint8_t type, uint16_t status);
static void hfp_disconnect_cmp(uint8_t conidx, uint16_t status);
void hfp_aud_start_ind(uint8_t conidx, uint16_t codec, uint16_t status);
void hfp_aud_stop_ind(uint8_t conidx, uint16_t conhdl, uint16_t reason);
static void hfp_receive_media_from_peer(uint8_t conidx, uint8_t pkt_sta, uint16_t len, uint8_t *data);
static void hfp_send_media_cmp(uint8_t conidx, uint8_t status, uint8_t *data);
static void hfp_status_ind(uint8_t conidx, uint8_t req_type, uint8_t status_type, uint16_t val);
static void hfp_call_ind(uint8_t conidx, uint8_t req_type, uint8_t call_type, uint8_t call_idx);
#endif

/*
 * LOCAL VARIABLES
 ****************************************************************************************
 */

/*
 * GLOBAL VARIABLES
 ****************************************************************************************
 */
extern const ble_gap_cb_t bt_stack_gap_cb;

/* ========================================================================
 * A2DP 配置和回调
 * ======================================================================== */
#if BT_MUSIC_PRESENT

bt_a2dp_cfg_t a2dp_cfg = {
    .a2dp_role = BT_STACK_A2DP_ROLE,
    .aac_support = 0,
};

const bt_a2dp_cb_t bt_a2dp_cb = {
    .cb_a2dp_enable_cmp         = a2dp_enable_cmp,
    .cb_a2dp_revoke_cmp         = a2dp_revoke_cmp,
    .cb_a2dp_connect_cmp        = a2dp_connect_cmp,
    .cb_a2dp_disconnect_cmp     = a2dp_disconnect_cmp,
    .cb_a2dp_start_ind          = a2dp_start_ind,
    .cb_a2dp_stop_ind           = a2dp_stop_ind,
    .cb_a2dp_media_ind          = a2dp_media_ind,
    .cb_a2dp_media_rsp          = a2dp_media_rsp,
};

const bt_avrcp_cb_t bt_avrcp_cb = {
    .cb_avrcp_connect_cmp       = avrcp_connect_cmp,
    .cb_avrcp_disconnect_cmp    = avrcp_disconnect_cmp,
    .cb_avrcp_press_cmp         = avrcp_avrcp_press_cmp,
    .cb_avrcp_notify_cmp        = avrcp_notify_cmp,
    .cb_avrcp_media_cmp         = avrcp_media_cmp,
    .cb_avrcp_press_ind         = avrcp_avrcp_press_ind,
    .cb_avrcp_notify_ind        = avrcp_notify_ind,
    .cb_avrcp_media_ind         = avrcp_media_ind,
    .cb_avrcp_absolute_volume_cfm = avrcp_absolute_volume_cfm,
    .cb_avrcp_set_absolute_volume_cmp = avrcp_set_absolute_volume_cmp,
    .cb_avrcp_absolute_volume_support_ind = avrcp_absolute_volume_support_ind,
    .cb_avrcp_set_absolute_volume_ind = avrcp_set_absolute_volume_ind,
    .cb_avrcp_disconnect_ind    = avrcp_disconnect_ind,
};

/*
 * AVRCP only defines the protocol volume range. It cannot know how the board
 * maps that range to codec or amplifier gain, so products override this hook.
 */
void __attribute__((weak)) bt_stack_avrcp_volume_apply(uint8_t conidx, uint8_t volume)
{
    btos_event_t ev;

    (void)conidx;
#if (BT_STACK_CLASSIC_ROLE == BT_STACK_CLASSIC_SINK)
    ev.msg_body = btos_malloc(sizeof(btos_msg_t) + 1);
    if(ev.msg_body == NULL)
    {
        CLOGE("avrcp VOL_ALLOC");
        return;
    }

    ev.msg_body->msg_id = AUD_OS_VOLUME_EVT;
    ev.msg_body->param_len = 1;
    ev.msg_body->param[0] = volume & 0x7f;
    if(!btos_send_event(OS_TASK_ID_AUD, &ev, 0))
    {
        btos_free(ev.msg_body);
        CLOGE("avrcp VOL_SEND,v:%u", volume & 0x7f);
    }
#else
    (void)ev;
    (void)volume;
#endif
}

/*
 * A2DP Sink products normally own a decoder/player outside the BT stack. This
 * hook lets that player consume pass-through commands without coupling the
 * generic AVRCP callback to one audio implementation.
 */
void __attribute__((weak)) bt_stack_avrcp_playback_apply(uint8_t conidx, uint8_t key_id)
{
    (void)conidx;
    (void)key_id;
}

#endif

/* ========================================================================
 * HFP 配置和回调
 * ======================================================================== */
#if BT_CALL_PRESENT

bt_hfp_cfg_t hfp_cfg = {
    .hfp_role = BT_STACK_HFP_ROLE,
    .hfp_feats = BT_STACK_HFP_FEATS,
};

const bt_hfp_cb_t bt_hfp_cb = {
    .cb_hfp_enable_cmp         = hfp_enable_cmp,
    .cb_hfp_disable_cmp        = hfp_disable_cmp,
    .cb_hfp_con_cmp            = hfp_connect_cmp,
    .cb_hfp_discon_cmp         = hfp_disconnect_cmp,
    .cb_hfp_aud_start_ind      = NULL,  // 由 bt_stack_if 注册
    .cb_hfp_aud_stop_ind       = NULL,  // 由 bt_stack_if 注册
    .cb_hfp_media_ind          = hfp_receive_media_from_peer,
    .cb_hfp_send_media_cmp     = hfp_send_media_cmp,
    .cb_hfp_status_ind         = hfp_status_ind,
    .cb_hfp_call_ind           = hfp_call_ind,
};

#endif

/* ========================================================================
 * GLOBAL FUNCTIONS - 蓝牙经典模式事件处理
 * ======================================================================== */

void bt_stack_connect_profile_cb(TimerHandle_t time_id)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    uint8_t expected_conidx = s_profile_connect_conidx;
    bool pending = s_profile_connect_pending;

    s_profile_connect_pending = false;
    CLOGD("bt_stack_connect_profile_cb,conidx:0x%x,exp:0x%x,pending:%d",
          stack_env->bt_classic_conidx, expected_conidx, pending);
    if(pending && stack_env->bt_classic_connected &&
       stack_env->bt_open == BT_STATE_OPENED &&
       stack_env->bt_classic_conidx == expected_conidx)
    {
        app_hfp_connect(expected_conidx, BT_STACK_HFP_PEER_ROLE);
    }
}

void bt_stack_connect_profile_by_timer(uint8_t conidx, uint32_t milli_seconds)
{
       s_profile_connect_conidx = conidx;
       s_profile_connect_pending = true;
       TimerHandle_t update_id = btos_timer_creat(TIMER_TYPE_SINGLE, milli_seconds, bt_stack_connect_profile_cb);
}

/**
 * @brief 蓝牙经典模式使能完成
 */
void bt_stack_classic_enable_cmp(uint16_t status)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();


    stack_env->bt_role = BT_STACK_CLASSIC_ROLE;

#if WHITE_LIST_ADD
    bt_stack_ble_add_paired_to_wlist();
#endif
#if RESOVLE_LIST_ADD
    ble_gap_add_paired_rpa_to_rlist();
#endif
#if BT_MUSIC_PRESENT
    // bt_stack_a2dp_caps_set(a2dp_cfg.a2dp_role, &a2dp_caps);
    bt_stack_a2dp_enable(&a2dp_cfg);
#endif
#if BT_CALL_PRESENT
    bt_stack_hfp_enable(&hfp_cfg);
#endif
    if (status == 0) {
        stack_env->bt_open = BT_STATE_OPENED;
    }
    bt_stack_upper_classic_enabled(status);
    CLOGD("bt classic enable cmp, status:%d", status);
}

///actv         0:stop, 1:start
///resquester   0:auto, 1:user
void bt_stack_bt_actv_ind(uint8_t actv, uint8_t type, uint8_t actv_id, uint8_t resquester, int16_t status)
{
    switch(type)
    {
        case GAPM_ACTV_TYPE_DISCOVERY :
        {
            CLOGD("bt actv stop:act-type-id:%d-%d-%d,req:%d,sta:0x%x", actv, type, actv_id, resquester, status);
            if (actv == 0) {
                bt_stack_upper_classic_inquiry_stopped(status);
            }
        }
        break;
        case GAPM_ACTV_TYPE_CONNECT:
        {
            CLOGD("bt actv:act-type-id:%d-%d-%d,req:%d,sta:0x%x", actv, type, actv_id, resquester, status);
            bt_stack_upper_classic_connect_activity(actv, status);
        }
        break;
        default : break;
    }
}

/**
 * @brief 蓝牙经典连接指示
 */
void bt_stack_classic_conn_ind(uint8_t conidx, uint16_t conhdl, gap_bdaddr_t *peer_addr)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    
    stack_env->bt_classic_connected = 1;
    stack_env->bt_classic_conidx = conidx;
    
#if BT_MUSIC_PRESENT
    avrcp_volume_sync_policy_reset(&s_avrcp_volume_sync_policy);
    stack_env->bt_music_send_cnt = 0;
    stack_env->bt_music_full = 0;
    stack_env->bt_avrcp_local_volume = BT_STACK_AVRCP_VOLUME_DEFAULT;
    stack_env->bt_avrcp_local_volume_before_mute = BT_STACK_AVRCP_VOLUME_DEFAULT;
    stack_env->bt_avrcp_local_play_status = BT_AVRCP_PLAYBACK_STATUS_STOPPED;
    stack_env->bt_avrcp_peer_volume = BT_STACK_AVRCP_VOLUME_DEFAULT;
    stack_env->bt_avrcp_peer_play_status = BT_AVRCP_PLAYBACK_STATUS_STOPPED;
    stack_env->bt_avrcp_absolute_volume_support = BT_AVRCP_ABSOLUTE_VOLUME_UNKNOWN;
#endif

#if BT_CALL_PRESENT
    stack_env->bt_call_send_cnt = 0;
///default use cvsd, reselect codec type after codec feature excahnge.
    stack_env->bt_call_codec_type = HFP_MEDIA_CODEC_CVSD;
    stack_env->bt_call_volume = BT_STACK_HFP_VOLUME_DEFAULT;
#if (BT_HFP_CALL_SOURCE_DUMMY || BT_CALL_SCO_SEND_DUMMY)
    bt_hfp_dummy_reset_media_state();
#endif
#endif
    
    CLOGD("BT classic connected");
    s_pin_missing_auth_retried = false;
    if (peer_addr) {
        uint8_t ret;

        s_classic_peer_addr = *peer_addr;
        s_classic_peer_valid = true;
        ret = bt_stack_nvs_set(NVS_ID_BT_PEER_ADDRESS, sizeof(gap_bdaddr_t),
                               (uint8_t*)peer_addr);
        if (ret != NVDS_OK) {
            CLOGW("peer save fail:0x%x", ret);
        }
    } else {
        memset(&s_classic_peer_addr, 0, sizeof(s_classic_peer_addr));
        s_classic_peer_valid = false;
    }

    CLOGD("BT classic connected,role:%d",bt_gap_get_role(conidx));

    bt_gap_set_sup_timeout(conidx, BT_STACK_LINK_TIMEOUT);

    ///some earphone not give tx credit.
    app_bt_rfcomm_dis_tx_credit_check(1);
    if(bt_gap_get_role(conidx) == BT_ROLE_MASTER)
    {
        ///need connect hfp & a2dp.
        stack_env->bt_init_connect = 1;
        
        bt_gap_auth_req(conidx, GAP_SEC_UNAUTH);
        if(stack_env->bt_role == BT_STACK_CLASSIC_SINK)
        {
            ///switch role to slave.
            bt_gap_set_role(conidx, BT_ROLE_SLAVE);
            //app_hfp_connect(conidx, BT_STACK_HFP_PEER_ROLE);
        }

    }
    else
    {
        ///not connect hfp & a2dp.
        stack_env->bt_init_connect = 0;
        if(stack_env->bt_role == BT_STACK_CLASSIC_SOURCE)
        {
            //bt_gap_auth_req(conidx, GAP_SEC_UNAUTH);
            ///switch role to master.
            //bt_gap_set_role(conidx, BT_ROLE_MASTER);
        }
        bt_classic_scan_enable(BT_GAP_SCAN_DIS);
    }

    bt_stack_upper_classic_connected(conidx, conhdl, peer_addr);
}

/**
 * @brief 蓝牙经典断开指示
 */
void bt_stack_classic_disc_ind(uint8_t conidx, uint16_t conhdl, uint16_t reason)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    uint16_t flags = 0;
    uint8_t disc = 0;
    uint16_t uuid[2];
    uint8_t len = GAP_BD_ADDR_LEN;
    // start adv
    gap_bdaddr_t peer = {0};

#if BT_MUSIC_SOURCE_SEND_DUMMY
    /* Stop the test stream even when A2DP disconnect indications are skipped. */
    bt_music_dummy_a2dp_stop_ind();
#endif

    stack_env->bt_classic_connected = 0;
    stack_env->bt_classic_a2dp_connected = 0;
    stack_env->bt_classic_avrcp_connected = 0;
    stack_env->bt_classic_hfp_connected = 0;

#if BT_MUSIC_PRESENT
    avrcp_volume_sync_policy_reset(&s_avrcp_volume_sync_policy);
    stack_env->bt_avrcp_local_play_status = BT_AVRCP_PLAYBACK_STATUS_STOPPED;
    stack_env->bt_avrcp_peer_play_status = BT_AVRCP_PLAYBACK_STATUS_STOPPED;
    stack_env->bt_avrcp_absolute_volume_support = BT_AVRCP_ABSOLUTE_VOLUME_UNKNOWN;
#endif

    app_gapc_get_addr(conidx, &peer);

    CLOGI("DISCONNECT BDADDR: 0x%02x%02x%02x%02x%02x%02x, reason:0x%x", peer.addr[5], peer.addr[4], peer.addr[3], \
            peer.addr[2], peer.addr[1], peer.addr[0], reason);

    if((reason == BT_ERROR_AUTH_FAILURE) || (reason == BT_ERROR_PIN_MISSING))
    {
        bt_gap_delete_bond(&peer);
    }
    else
    {
        CLOGD("skip lk save while bt state:%d,conidx:%d,current:%d",
              stack_env->bt_open, conidx, stack_env->bt_classic_conidx);
    }

    if(stack_env->bt_open != BT_STATE_OPENED)
    {
        bt_stack_if_close_discon(0);
    }

    bt_stack_upper_classic_disconnected(conidx, conhdl, reason);
    memset(&s_classic_peer_addr, 0, sizeof(s_classic_peer_addr));
    s_classic_peer_valid = false;
    s_pin_missing_auth_retried = false;

}

/**
 * @brief 蓝牙密钥请求
 */
static void bt_stack_classic_key_req(uint8_t conidx, uint8_t key_type, uint32_t key)
{
    // ble_gap_key_cfm(conidx, 1, 123456);
}

static void bt_stack_classic_delete_current_bond(void)
{
    uint8_t len = sizeof(gap_bdaddr_t);
    gap_bdaddr_t peer = {0};

    if (s_classic_peer_valid) {
        bt_paired_remove(&s_classic_peer_addr);
        bt_stack_nvs_del(NVS_ID_BT_PEER_ADDRESS);
        return;
    }

    if(bt_stack_nvs_get(NVS_ID_BT_PEER_ADDRESS, &len, (uint8_t*)&peer) == NVDS_OK)
    {
        bt_paired_remove(&peer);
        bt_stack_nvs_del(NVS_ID_BT_PEER_ADDRESS);
    }
}

static bool bt_stack_classic_retry_auth_after_pin_missing(uint8_t conidx)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    if (stack_env->bt_role != BT_STACK_CLASSIC_SOURCE ||
        s_pin_missing_auth_retried) {
        return false;
    }

    s_pin_missing_auth_retried = true;
    bt_stack_classic_delete_current_bond();
    CLOGI("link key missing, retry auth on ACL: conidx=%u", conidx);
    bt_gap_auth_req(conidx, GAP_SEC_UNAUTH);
    return true;
}

/**
 * @brief 蓝牙配对完成指示
 */
void bt_stack_classic_bond_ind(uint8_t conidx, uint16_t status)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    
    CLOG("bt_stack_classic_bond_ind:idx:%d,sta:0x%x", conidx, status);
    uint8_t info = status >> 8;
    uint8_t value = status & 0xff;

    if (info == GAP_BT_LINK_AUTH_REQ && value == 0) {
        bt_gap_save_lk_mem_to_nvs(conidx);
    }
    
    switch(info)
    {
        case GAP_BT_LINK_AUTH_REQ :
        {
            if(value == 0)
            {
                //app_a2dp_connect(conidx, a2dp_cfg.a2dp_role);
                if(stack_env->bt_init_connect == 1)
                {
                    #if 0
                    if(stack_env->bt_classic_bond == 1)
                    {
                        /// avoid some earphone l2cap conflict.
                        bt_stack_connect_profile_by_timer(conidx, 700);
                    }
                    else
                    #endif
                    {
                        app_hfp_connect(conidx, BT_STACK_HFP_PEER_ROLE);
                    }
                }
            } else {
                if(value == GAP_PIN_MISSING)
                {
                    if (!bt_stack_classic_retry_auth_after_pin_missing(conidx)) {
                        bt_stack_classic_delete_current_bond();
                        ble_gap_disconnect(conidx, BT_ERROR_PIN_MISSING);
                        CLOGI("bt link auth failed after retry, reason:0x%x", value);
                        bt_stack_upper_classic_link_auth_failed(conidx, value);
                    }
                }
                else
                {
                    ble_gap_disconnect(conidx, BT_ERROR_AUTH_FAILURE);
                    CLOGI("bt link auth failed, reason:0x%x", value);
                    bt_stack_upper_classic_link_auth_failed(conidx, value);
                }
            }
        }break;
        case GAP_PAIRING_FAILED :
        {
            if(value == GAP_PIN_MISSING)
            {
                if (!bt_stack_classic_retry_auth_after_pin_missing(conidx)) {
                    bt_stack_classic_delete_current_bond();
                    ble_gap_disconnect(conidx, BT_ERROR_PIN_MISSING);
                    CLOGI("bt pairing failed after retry, reason:0x%x", value);
                    bt_stack_upper_classic_link_auth_failed(conidx, value);
                }
            }
            else
            {
                ///disconnect
                ble_gap_disconnect(conidx, BT_ERROR_AUTH_FAILURE);
                CLOGI("bt pairing failed, reason:0x%x", value);
                bt_stack_upper_classic_link_auth_failed(conidx, value);
            }
        }break;
        case GAP_LK_EXCH :
        {
            if(value == 0)
            {
                s_pin_missing_auth_retried = false;
                stack_env->bt_classic_bond = 1;
                CLOGI("lk save suc");
                if (s_classic_peer_valid) {
                    bt_stack_upper_paired_record(
                        &s_classic_peer_addr, BT_STACK_UPPER_TRANSPORT_CLASSIC);
                }
            }
        }break;
        default : break;
    }
}

/**
 * @brief 蓝牙信息指示
 */
void bt_stack_classic_info_ind(uint8_t conidx, uint8_t type, ble_info_data_t *data)
{

}

void bt_stack_sniff_change_ind(uint8_t conidx, uint8_t status, uint8_t mode, uint16_t interval)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    CLOGD("bt_stack_sniff_change_ind,idx:%d,sta:0x%x,mode:%d,int:%d", conidx, status, mode, interval);
    if(stack_env->bt_classic_connected && stack_env->bt_open == BT_STATE_OPENED)
    {
        if(status == 0)
        {
            stack_env->bt_classic_sniff_mode = mode;
        }
    }
}

/* ========================================================================
 * A2DP 回调实现
 * ======================================================================== */
#if BT_MUSIC_PRESENT

static void a2dp_enable_cmp(uint16_t status)
{
    CLOGI("a2dp enable cmp!");
}

static void a2dp_revoke_cmp(uint16_t status)
{
    CLOGI("a2dp revoke cmp!");
}

static void a2dp_connect_cmp(uint8_t conidx, uint16_t status)
{
    CLOGI("a2dp connect cmp! conidx=%d, status=0x%x", conidx, status);
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    static uint8_t error_cnt = 0;
    if(stack_env->bt_classic_connected && stack_env->bt_open == BT_STATE_OPENED)
    {
        if(status == 0)
        {
            stack_env->bt_classic_a2dp_connected = 1;
        }
        else
        {
            error_cnt++;
            if(error_cnt <= 2)
            {
                app_a2dp_connect(conidx, a2dp_cfg.a2dp_role);
            }
            else
            {
                ble_gap_disconnect(conidx, BT_ERROR_REMOTE_USER_TERM_CON);
            }
        }
    }

    if (stack_env->bt_role == BT_STACK_CLASSIC_SOURCE && stack_env->bt_classic_a2dp_connected == 1)
    {
        bt_stack_a2dp_connection_update(conidx, true);
    }

    bt_stack_upper_classic_profile(
        conidx, BT_STACK_UPPER_PROFILE_A2DP, true);
}

static void a2dp_disconnect_cmp(uint8_t conidx, uint16_t status)
{
    CLOGI("a2dp disconnect cmp! conidx=%d, status=0x%x", conidx, status);

#ifdef CONFIG_BT_CLASSIC_ROLE_SOURCE
    bt_stack_a2dp_connection_update(conidx, false);
#endif

    bt_stack_upper_classic_profile(
        conidx, BT_STACK_UPPER_PROFILE_A2DP, false);
}

static void a2dp_start_ind(uint8_t conidx, uint8_t codec, uint8_t ch, uint16_t sample_rate)
{
    CLOGI("a2dp start! codec:%d, ch:%d, sample_rate:%d", codec, ch, sample_rate);
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    
    if(stack_env->bt_role == BT_STACK_CLASSIC_SOURCE)
    {
        if(stack_env->bt_classic_sniff_mode == BT_SNIFF_MODE)
        {
            bt_gap_exit_sniff(conidx);
        }
#if (BT_MUSIC_SOURCE_SEND_DUMMY)
        bt_music_dummy_a2dp_start_ind(conidx);
#endif
        avrcp_local_play_status_set(conidx, BT_AVRCP_PLAYBACK_STATUS_PLAYING);
    }

    bt_stack_a2dp_send_start(conidx, codec, ch, sample_rate);
}

static void a2dp_stop_ind(uint8_t conidx, uint8_t status)
{
    CLOGI("a2dp stop!, conidx:%d, sta:0x%x", conidx, status);
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    
    if(stack_env->bt_role == BT_STACK_CLASSIC_SOURCE)
    {
#if (BT_MUSIC_SOURCE_SEND_DUMMY)
        bt_music_dummy_a2dp_stop_ind();
#endif
    }

    bt_stack_a2dp_send_stop(conidx, status);
}

static void a2dp_media_ind(uint8_t conidx, uint8_t frame_num, uint16_t seq, uint16_t len, uint8_t *data)
{
    //uint32_t debug_data = data[len - 3] | (data[len - 2] << 8) | (data[len - 1] << 16) | (data[len] << 24);
    //CLOGI("s:%d,0x%x", seq, debug_data);
    //if(seq | 0x1f == 0)
    //{
        //CLOGI("s:%d", seq);
    //}
    bt_stack_a2dp_send_data(conidx, frame_num, seq, len, data);

}

static void a2dp_media_rsp(uint8_t conidx, uint8_t *data, uint16_t status)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    uint8_t stage = status >> 15;
    uint16_t send_status = status & 0x7f;

    ///stage 0: push data to l2cap, 1:push data to controller,l2cap release buf.
    if(stage == 1)
    {
        taskENTER_CRITICAL();
        bt_a2dp_tx_counter_release(&stack_env->bt_music_send_cnt);
        taskEXIT_CRITICAL();

        /// to do send message to app task release buf
        bt_audio_adapter_a2dp_media_rsp(conidx, data, status);
        if(send_status == 0)
        {
            //release audio buf;
            ///not wait send data timer, send data rigt now.
            taskENTER_CRITICAL();
            if(stack_env->bt_music_full == 1)
            {
                stack_env->bt_music_full = 0;
            }
            taskEXIT_CRITICAL();
        }
    }

    if(send_status != 0)
    {
        CLOGI("a2dp media rsp,data:0x%x,sta:0x%x,cnt:%d", data, status, stack_env->bt_music_send_cnt);
    }
}

/* ========================================================================
 * AVRCP 回调实现
 * ======================================================================== */

static void avrcp_connect_cmp(uint8_t conidx, uint16_t status)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    /*
     * This demo supports one Classic ACL connection. Ignore a late AVRCP
     * completion from an old ACL so it cannot mark the current peer connected.
     */
    if(!stack_env->bt_classic_connected || (conidx != stack_env->bt_classic_conidx))
    {
        CLOGI("avrcp CON_STALE,c:%u,s:%x", conidx, status);
        return;
    }

    stack_env->bt_classic_avrcp_connected = (status == BT_ERROR_NO_ERROR);
    if(status == BT_ERROR_NO_ERROR)
    {
        /* Capability discovery runs in the lower layer after AVCTP connects. */
        avrcp_volume_sync_policy_reset(&s_avrcp_volume_sync_policy);
        stack_env->bt_avrcp_absolute_volume_support = BT_AVRCP_ABSOLUTE_VOLUME_UNKNOWN;
    }

    CLOGI("avrcp CON,c:%u,r:%u,s:%x", conidx, stack_env->bt_role, status);
}

static void avrcp_disconnect_cmp(uint8_t conidx, uint16_t status)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    /* A failed disconnect request does not mean that the AVCTP link is gone. */
    if((conidx == stack_env->bt_classic_conidx) && (status == BT_ERROR_NO_ERROR))
    {
        avrcp_volume_sync_policy_reset(&s_avrcp_volume_sync_policy);
        stack_env->bt_classic_avrcp_connected = 0;
        stack_env->bt_avrcp_absolute_volume_support = BT_AVRCP_ABSOLUTE_VOLUME_UNKNOWN;
    }
    CLOGI("avrcp DISC,c:%u,s:%x", conidx, status);
}

static void avrcp_avrcp_press_cmp(uint8_t conidx, uint16_t status)
{
    /* This confirms command submission, not acceptance by the remote player. */
    CLOGI("avrcp KEY_CMP,c:%u,s:%x", conidx, status);
}

static void avrcp_notify_cmp(uint8_t conidx, uint16_t status)
{
    /* The actual INTERIM/CHANGED response arrives through avrcp_notify_ind(). */
    CLOGI("avrcp NTF_CMP,c:%u,s:%x", conidx, status);
}

static void avrcp_media_cmp(uint8_t conidx, uint16_t status)
{
    /* This is the local submission result of a metadata/status query. */
    CLOGI("avrcp META_CMP,c:%u,s:%x", conidx, status);
}

static void avrcp_source_volume_request(uint8_t conidx, uint8_t volume,
                                        const char *reason)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    uint8_t send_volume;

    if(avrcp_volume_sync_policy_request(&s_avrcp_volume_sync_policy,
                                        volume, &send_volume))
    {
        stack_env->bt_avrcp_peer_volume = send_volume;
        app_avrcp_set_absolute_volume(conidx, send_volume);
        CLOGI("avrcp VOL_%s,c:%u,v:%u", reason, conidx, send_volume);
    }
}

static void avrcp_source_volume_complete(uint8_t conidx, const char *reason)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    uint8_t send_volume;

    if(avrcp_volume_sync_policy_complete(&s_avrcp_volume_sync_policy,
                                         &send_volume))
    {
        stack_env->bt_avrcp_peer_volume = send_volume;
        app_avrcp_set_absolute_volume(conidx, send_volume);
        CLOGI("avrcp VOL_%s_NEXT,c:%u,v:%u", reason, conidx, send_volume);
    }
}

void bt_stack_avrcp_local_volume_set(uint8_t conidx, uint8_t volume)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    volume &= 0x7f;
    stack_env->bt_avrcp_local_volume = volume;
    if(volume != 0)
    {
        stack_env->bt_avrcp_local_volume_before_mute = volume;
    }

    if(stack_env->bt_role == BT_STACK_CLASSIC_SOURCE)
    {
        if((stack_env->bt_open == BT_STATE_OPENED) &&
           stack_env->bt_classic_connected &&
           stack_env->bt_classic_avrcp_connected &&
           (conidx == stack_env->bt_classic_conidx) &&
           (stack_env->bt_avrcp_absolute_volume_support ==
            BT_AVRCP_ABSOLUTE_VOLUME_SUPPORTED))
        {
            avrcp_source_volume_request(conidx, volume, "LOCAL_SYNC");
        }
        return;
    }

    /* Apply hardware gain first, then publish the effective Target volume. */
    bt_stack_avrcp_volume_apply(conidx, volume);
    app_avrcp_local_volume_set(conidx, volume);
}

static void avrcp_local_play_status_set(uint8_t conidx, uint8_t play_status)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    stack_env->bt_avrcp_local_play_status = play_status;
    /* Complete a pending PlaybackStatusChanged registration, when present. */
    app_avrcp_play_status_set(conidx, play_status);
}

static void avrcp_avrcp_press_ind(uint8_t conidx, uint8_t key_type, uint8_t key_id, uint8_t key_value)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    uint8_t volume;

    if(!stack_env->bt_classic_avrcp_connected || (conidx != stack_env->bt_classic_conidx))
    {
        CLOGI("avrcp KEY_STALE,c:%u,k:%x", conidx, key_id);
        return;
    }

    CLOGI("avrcp KEY_IND,c:%u,t:%u,k:%x,v:%u", conidx, key_type, key_id, key_value);

    /* Execute pass-through commands on release to avoid handling press twice. */
    if(key_type != BT_AVRCP_KEY_RELEASED)
    {
        return;
    }

    bt_stack_upper_classic_avrcp_key(conidx, key_id);
    
    switch(key_id)
    {
        case BT_AVRCP_KEY_ID_PLAY:
            /* The product player decides whether media is available to start. */
            bt_stack_avrcp_playback_apply(conidx, key_id);
            break;
        case BT_AVRCP_KEY_ID_PAUSE:
            bt_stack_avrcp_playback_apply(conidx, key_id);
            if(stack_env->bt_role == BT_STACK_CLASSIC_SOURCE)
            {
#if BT_MUSIC_SOURCE_SEND_DUMMY
                bt_music_dummy_stop();
#else
                app_a2dp_suspend(conidx);
#endif
            }
            avrcp_local_play_status_set(conidx, BT_AVRCP_PLAYBACK_STATUS_PAUSED);
            break;
        case BT_AVRCP_KEY_ID_STOP:
            bt_stack_avrcp_playback_apply(conidx, key_id);
            if(stack_env->bt_role == BT_STACK_CLASSIC_SOURCE)
            {
#if BT_MUSIC_SOURCE_SEND_DUMMY
                bt_music_dummy_stop();
#else
                app_a2dp_suspend(conidx);
#endif
            }
            avrcp_local_play_status_set(conidx, BT_AVRCP_PLAYBACK_STATUS_STOPPED);
            break;
        case BT_AVRCP_KEY_ID_MUTE:
            /* Mute is a toggle; retain the last non-zero level for unmute. */
            volume = stack_env->bt_avrcp_local_volume;
            volume = (volume == 0) ? stack_env->bt_avrcp_local_volume_before_mute : 0;
            if(volume == 0 && stack_env->bt_avrcp_local_volume == 0)
            {
                volume = BT_STACK_AVRCP_VOLUME_DEFAULT;
            }
            bt_stack_avrcp_local_volume_set(conidx, volume);
            break;
        case BT_AVRCP_KEY_ID_VOLUME_UP:
            volume = stack_env->bt_avrcp_local_volume;
            volume = (volume > (0x7f - BT_STACK_AVRCP_VOLUME_STEP)) ? 0x7f :
                     (volume + BT_STACK_AVRCP_VOLUME_STEP);
            bt_stack_avrcp_local_volume_set(conidx, volume);
            break;
        case BT_AVRCP_KEY_ID_VOLUME_DOWN:
            volume = stack_env->bt_avrcp_local_volume;
            volume = (volume < BT_STACK_AVRCP_VOLUME_STEP) ? 0 :
                     (volume - BT_STACK_AVRCP_VOLUME_STEP);
            bt_stack_avrcp_local_volume_set(conidx, volume);
            break;
        case BT_AVRCP_KEY_ID_FORWARD:
        case BT_AVRCP_KEY_ID_BACKWARD:
        case BT_AVRCP_KEY_ID_FAST_FORWARD:
        case BT_AVRCP_KEY_ID_REWIND:
        case BT_AVRCP_KEY_ID_SKIP:
            {
                /* Track/seek behavior belongs to the local player implementation. */
                bt_stack_avrcp_playback_apply(conidx, key_id);
            }
            break;
        default:
            CLOGI("avrcp KEY_UNKNOWN,c:%u,k:%x", conidx, key_id);
            break;
    }
}

static void avrcp_notify_ind(uint8_t conidx, uint8_t c_r, uint8_t event_id, uint8_t event_value)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    if(conidx != stack_env->bt_classic_conidx)
    {
        CLOGI("avrcp NTF_STALE,c:%u,e:%x", conidx, event_id);
        return;
    }
    
    CLOGI("avrcp notify ind,c_r:%d,event_id:0x%x-0x%x", c_r, event_id, event_value);

    if((event_id == BT_AVRCP_NOTIFI_VOLUME_CHANGED) &&
       (stack_env->bt_role == BT_STACK_CLASSIC_SOURCE) &&
       !avrcp_volume_sync_policy_notification_allowed(
           &s_avrcp_volume_sync_policy))
    {
        CLOGI("avrcp NTF_VOL_SYNC_PENDING,c:%u,r:%u,v:%u", conidx, c_r,
              event_value & 0x7f);
        return;
    }

    bt_stack_upper_classic_avrcp_event(conidx, c_r, event_id, event_value);

    /*
     * This callback always describes the peer Target while the local device is
     * Controller. INTERIM is the initial state; CHANGED is a later transition.
     * The lower layer automatically registers again after CHANGED.
     */
    switch(event_id)
    {
        case BT_AVRCP_NOTIFI_PLAYBACK_STATUS_CHANGED:
            stack_env->bt_avrcp_peer_play_status = event_value;
            CLOGI("avrcp NTF_PLAY,c:%u,r:%u,s:%u", conidx, c_r, event_value);
            break;
        case BT_AVRCP_NOTIFI_VOLUME_CHANGED:
            stack_env->bt_avrcp_peer_volume = event_value & 0x7f;
            CLOGI("avrcp NTF_VOL,c:%u,r:%u,v:%u", conidx, c_r,
                  event_value & 0x7f);
            break;
        default:
            CLOGI("avrcp NTF_OTHER,c:%u,r:%u,e:%x,v:%x", conidx, c_r, event_id, event_value);
            break;
    }
}

static void avrcp_media_ind(uint8_t conidx, uint8_t info_id)
{
    /* The current stack callback exposes the metadata info ID, not its payload. */
    CLOGI("avrcp META_IND,c:%u,i:%x", conidx, info_id);
}

static void avrcp_absolute_volume_cfm(uint8_t conidx, uint16_t status, uint8_t volume)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    /*
     * This is the peer Target's response to our SetAbsoluteVolume command. It
     * is distinct from VolumeChanged notification and is authoritative only
     * when the peer accepted the command.
     */
    if(conidx == stack_env->bt_classic_conidx)
    {
        if(status == BT_ERROR_NO_ERROR)
        {
            stack_env->bt_avrcp_peer_volume = volume & 0x7f;
        }
        avrcp_source_volume_complete(conidx, "CFM");
    }
    CLOGI("avrcp VOL_CFM,c:%u,s:%x,v:%u", conidx, status, volume & 0x7f);
}

static void avrcp_set_absolute_volume_cmp(uint8_t conidx, uint16_t status)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    if((conidx == stack_env->bt_classic_conidx) &&
       (status != BT_ERROR_NO_ERROR))
    {
        avrcp_source_volume_complete(conidx, "FAIL");
    }
    CLOGI("avrcp VOL_CMP,c:%u,s:%x", conidx, status);
}

static void avrcp_absolute_volume_support_ind(uint8_t conidx, uint8_t support)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    if((conidx != stack_env->bt_classic_conidx) ||
       (support > BT_AVRCP_ABSOLUTE_VOLUME_UNSUPPORTED))
    {
        CLOGI("avrcp CAP_STALE,c:%u,s:%u", conidx, support);
        return;
    }

    stack_env->bt_avrcp_absolute_volume_support = support;

    /*
     * An A2DP Source normally controls the Sink/earphone volume. Wait until
     * capability discovery is complete, then synchronize the desired remote
     * level. An A2DP Sink is the volume Target and waits for SetAbsoluteVolume.
     */
    if((support == BT_AVRCP_ABSOLUTE_VOLUME_SUPPORTED) &&
       (stack_env->bt_open == BT_STATE_OPENED) &&
       stack_env->bt_classic_connected &&
       stack_env->bt_classic_avrcp_connected &&
       (stack_env->bt_role == BT_STACK_CLASSIC_SOURCE))
    {
        avrcp_source_volume_request(conidx,
                                    stack_env->bt_avrcp_local_volume & 0x7f,
                                    "SYNC");
    }

    CLOGI("avrcp CAP,c:%u,vol:%u", conidx, support);
}

static void avrcp_set_absolute_volume_ind(uint8_t conidx, uint8_t volume)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    /*
     * This command is received while the local device is AVRCP Target. Keep it
     * separate from Pass Through because PDU 0x50 and operation ID 0x50 are
     * different protocol namespaces. Applying the effective volume through
     * bt_stack_avrcp_local_volume_set() also completes a pending
     * VolumeChanged request.
     */
    if(!stack_env->bt_classic_avrcp_connected ||
       (conidx != stack_env->bt_classic_conidx))
    {
        CLOGI("avrcp VOL_SET_STALE,c:%u,v:%u", conidx, volume & 0x7f);
        return;
    }

    bt_stack_avrcp_local_volume_set(conidx, volume & 0x7f);
}

static void avrcp_disconnect_ind(uint8_t conidx, uint16_t reason)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    /* A remote AVCTP close must clear AVRCP state even while ACL stays up. */
    if(conidx == stack_env->bt_classic_conidx)
    {
        avrcp_volume_sync_policy_reset(&s_avrcp_volume_sync_policy);
        stack_env->bt_classic_avrcp_connected = 0;
        stack_env->bt_avrcp_absolute_volume_support = BT_AVRCP_ABSOLUTE_VOLUME_UNKNOWN;
    }
    CLOGI("avrcp DISC_IND,c:%u,r:%x", conidx, reason);
}

#endif  // BT_MUSIC_PRESENT

/* ========================================================================
 * HFP 回调实现
 * ======================================================================== */
#if BT_CALL_PRESENT
static void hfp_enable_cmp(uint16_t status)
{
    CLOGD("hfp enable cmp,status:0x%x", status);
}

static void hfp_disable_cmp(uint16_t status)
{
    CLOGD("hfp disable cmp,status:0x%x", status);
}

static void hfp_connect_cmp(uint8_t conidx, uint8_t type, uint16_t status)
{
    static uint8_t error_cnt = 0;
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    CLOGD("hfp connect cmp,conidx:%d,init:%d,type:%d,status:0x%x,err:%d", conidx, stack_env->bt_init_connect, type, status, error_cnt);

    if(stack_env->bt_classic_connected && stack_env->bt_open == BT_STATE_OPENED)
    {
        if(stack_env->bt_init_connect == 1)
        {
            ///status = BT_GAP_ERR_NOT_FOUND,peer not support hfp.
            if(status == 0 || status == BT_GAP_ERR_NOT_FOUND)
            {
                app_a2dp_connect(conidx, a2dp_cfg.a2dp_role);
                error_cnt = 0;
                if(status == 0)
                {
                    stack_env->bt_classic_hfp_connected = 1;
                }
            }
            else
            {
                if(error_cnt++ >= 2)
                {
                    /// hfp connect failed,try to connect a2dp;
                    app_a2dp_connect(conidx, a2dp_cfg.a2dp_role);
                    error_cnt = 0;
                }
                else
                {
                    /// hfp connect failed,try to connect hfp again;
                    app_hfp_connect(conidx, BT_STACK_HFP_PEER_ROLE);
                }
            }
        }
        else
        {
            ///status = BT_GAP_ERR_NOT_FOUND,peer not support hfp.
            if(status == 0 || status == BT_GAP_ERR_NOT_FOUND)
            {
                if(status == 0)
                {
                    stack_env->bt_classic_hfp_connected = 1;
                }
                error_cnt = 0;
            }
            else
            {
                ///retry 2
                if(error_cnt++ <= 2)
                {
                    /// hfp connect failed,try to connect hfp again;
                    app_hfp_connect(conidx, BT_STACK_HFP_PEER_ROLE);
                }
                else 
                {
                    ble_gap_disconnect(conidx, BT_ERROR_REMOTE_USER_TERM_CON);
                    error_cnt = 0;
                }
            }
        }
    }


    bt_stack_hfp_connection_update(conidx, true);

    bt_stack_upper_classic_profile(
        conidx, BT_STACK_UPPER_PROFILE_HFP, true);
}

static void hfp_disconnect_cmp(uint8_t conidx, uint16_t status)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    CLOGD("hfp disconnect cmp,conidx:%d, status:0x%x", conidx, status);
    stack_env->bt_classic_hfp_connected = 0;
    stack_env->bt_call_sco_state = BT_CALL_SCO_STATE_IDLE;
#if (BT_HFP_CALL_SOURCE_DUMMY || BT_CALL_SCO_SEND_DUMMY)
    bt_hfp_dummy_audio_stop_ind();
#endif

#ifdef CONFIG_BT_CLASSIC_ROLE_SOURCE
    bt_stack_hfp_connection_update(conidx, false);
#endif

    bt_stack_upper_classic_profile(
        conidx, BT_STACK_UPPER_PROFILE_HFP, false);
}

void hfp_aud_start_ind(uint8_t conidx, uint16_t codec, uint16_t status)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    CLOGD("hfp aud start! conidx:0x%x,codec:%d-%d,status:0x%x",conidx, codec,stack_env->bt_call_codec_type, status);
    if(status == 0)
    {
        #if (BT_HFP_CALL_SOURCE_DUMMY || BT_CALL_SCO_SEND_DUMMY)
        bt_hfp_dummy_audio_start_ind();
        #endif
        stack_env->bt_call_sco_state = BT_CALL_SCO_STATE_OPENED;
        if(stack_env->bt_classic_sniff_mode == BT_SNIFF_MODE)
        {
            bt_gap_exit_sniff(conidx);
        }
        bt_stack_hfp_send_start(conidx, stack_env->bt_call_codec_type);
        
    }
    else
    {
        stack_env->bt_call_sco_state = BT_CALL_SCO_STATE_IDLE;
    }
}

void hfp_aud_stop_ind(uint8_t conidx, uint16_t conhdl, uint16_t reason)
{
    CLOGD("hfp aud stop!, conidx:%d, reason:0x%x", conidx, reason);
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    stack_env->bt_call_send_cnt = 0;
    stack_env->bt_call_sco_state = BT_CALL_SCO_STATE_IDLE;
#if (BT_HFP_CALL_SOURCE_DUMMY || BT_CALL_SCO_SEND_DUMMY)
    bt_hfp_dummy_audio_stop_ind();
#endif
    bt_stack_hfp_send_stop(conidx, (uint8_t)reason);
}

/**
 * @brief 从对端接收 SCO 音频数据
 */
static void hfp_receive_media_from_peer(uint8_t conidx, uint8_t pkt_sta, uint16_t len, uint8_t *data)
{
#if BT_CALL_SCO_SEND_DUMMY
    if(bt_hfp_dummy_handle_media(conidx, pkt_sta, len, data))
    {
        return;
    }
#endif

    bt_stack_hfp_send_data(conidx, pkt_sta, len, data);
}

/**
 * @brief HFP 音频发送完成回调
 */
static void hfp_send_media_cmp(uint8_t conidx, uint8_t status, uint8_t *data)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    ///to do 
    ///if need to free data;
    //CLOGD("cmp:0x%x-0x%x",status,data);
    if(stack_env->bt_call_send_cnt > 0)
    {
        stack_env->bt_call_send_cnt--;
    }
    if(status != 0)
    {
        CLOGI("hfp call rsp,data:0x%x,sta:0x%x,cnt:%d", data, status, stack_env->bt_call_send_cnt);
    }
    #if 0
    if(data != NULL)
    {
        ke_free(data);
    }
    #endif
}

static void hfp_status_ind(uint8_t conidx, uint8_t req_type, uint8_t status_type, uint16_t val)
{
    CLOGI("hfp_status_ind,idx:0x%x,type:0x%x-0x%x,val:0x%x", conidx, req_type, status_type, val);
    if(req_type == BT_HFP_STATUS_IND)
    {
        switch(status_type)
        {
            case BT_HF_SPK_GAIN :
            {
                bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
                if(val <= 15)
                {
                    stack_env->bt_call_volume = (uint8_t)val;
                }
                CLOGI("hfp speaker gain:%u", val);
                break;
            }
            case BT_HF_CODEC_TYPE :
                bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
                stack_env->bt_call_codec_type = val & 0xff;
                uint8_t cmd_type = (val >> 8) & 0xff;
                ///codec feature exchange
                if(cmd_type == BT_BAC_HF_CODEC_TYPE)
                {
                    ///sco codec feature exchange.
                    CLOGI("hfp codec feature:%d", stack_env->bt_call_codec_type);
                }
                else ///codec type select
                {
#if 1
#if BT_HFP_CALL_SOURCE_DUMMY
                    if(bt_hfp_dummy_is_call_active())
                    {
                        bt_hfp_dummy_request_audio(conidx, stack_env->bt_call_codec_type);
                    }
                    else
#endif
                    {
                        bt_stack_hfp_call_add_audio(conidx, stack_env->bt_call_codec_type);
                    }
#endif
                }
                break;
            case BT_HF_NREC_CFG :
                break;
            default : break;
        }
    }
}

static void hfp_call_ind(uint8_t conidx, uint8_t req_type, uint8_t call_type, uint8_t call_idx)
{
    CLOGI("hfp_call_ind,idx:0x%x,req_type:0x%x,call:0x%x-%d", conidx, req_type, call_type, call_idx);
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    if(req_type == BT_HFP_CALL_IND)
    {
        switch(call_type)
        {
            ///peer hang up call
            case BT_HF_CALL_RELEASE :
#if (BT_HFP_CALL_SOURCE_DUMMY || BT_CALL_SCO_SEND_DUMMY)
                bt_hfp_dummy_call_release_ind(conidx);
#endif
                bt_stack_hfp_call_remove_audio(conidx, BT_ERROR_REMOTE_USER_TERM_CON);
                break;
            case BT_HF_CALL_ACTIVE :
                break;
            ///peer answer call
            case BT_HF_CALL_ACCEPT :
                {
                    ///set codec type
                    app_hfp_set_codec_type(conidx, BT_STACK_HFP_CODEC_TYPE);
                    ///active call
                    app_hfp_call_start(conidx, 0);

                    app_bt_set_asic_cvsd_en(BT_USE_ASIC_CVSD);
                    ///open sco
                    bt_stack_hfp_call_add_audio(conidx, stack_env->bt_call_codec_type);
                }
                break;
            default : break;
        }

    }
    else if(req_type == BT_HFP_VR_REQ)
    {
        switch(call_type)
        {
            case BT_HF_VR_START :
                break;
            case BT_HF_VR_STOP :
                break;
            default : break;
        }
    }
}

#endif  // BT_CALL_PRESENT

#endif  // BT_STACK_PRESENT
