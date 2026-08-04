/*
 * HFP source call-state dummy controls.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "ble_plf_config.h"
#include "ble_gap.h"
#include "bt_hfp.h"
#include "bt_stack_cfg.h"
#include "bt_stack_hal.h"
#include "bt_call_hal.h"
#include "log_print.h"

#include "bt_hfp_dummy_hal.h"

#if (BT_HFP_CALL_SOURCE_DUMMY || BT_CALL_SCO_SEND_DUMMY)

#include "bt_hfp_dummy_voice_data.inc"

extern void app_bt_data_free(void *ptr);

#if BT_HFP_CALL_SOURCE_DUMMY
#ifndef BT_HFP_CALL_DUMMY_CODEC_TYPE
#define BT_HFP_CALL_DUMMY_CODEC_TYPE    HFP_MEDIA_CODEC_MSBC
#endif
#endif

#if (BT_STACK_PRESENT && BT_CALL_PRESENT)
static bool s_bt_hfp_dummy_call_active;
static bool s_bt_hfp_dummy_audio_requested;

#if BT_CALL_SCO_SEND_DUMMY
static uint32_t s_hfp_dummy_rx_count;
static uint32_t s_hfp_dummy_rx_error_count;
static uint32_t s_hfp_dummy_inactive_drop_count;
static uint32_t s_hfp_dummy_send_count;
static uint32_t s_hfp_dummy_voice_cvsd_packet_index;
static uint32_t s_hfp_dummy_voice_msbc_packet_index;
#endif

void bt_hfp_dummy_set_call_active(bool active)
{
    s_bt_hfp_dummy_call_active = active;
    if(!active)
    {
        s_bt_hfp_dummy_audio_requested = false;
    }
}

bool bt_hfp_dummy_is_call_active(void)
{
    return s_bt_hfp_dummy_call_active;
}

void bt_hfp_dummy_reset_media_state(void)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    stack_env->bt_call_send_cnt = 0;
#if BT_CALL_SCO_SEND_DUMMY
    s_hfp_dummy_rx_count = 0;
    s_hfp_dummy_rx_error_count = 0;
    s_hfp_dummy_inactive_drop_count = 0;
    s_hfp_dummy_send_count = 0;
    s_hfp_dummy_voice_cvsd_packet_index = 0;
    s_hfp_dummy_voice_msbc_packet_index = 0;
#endif
}

void bt_hfp_dummy_audio_start_ind(void)
{
    bt_hfp_dummy_reset_media_state();
}

void bt_hfp_dummy_audio_stop_ind(void)
{
    bt_hfp_dummy_set_call_active(false);
    bt_hfp_dummy_reset_media_state();
}

void bt_hfp_dummy_call_release_ind(uint8_t conidx)
{
    bt_hfp_dummy_audio_stop_ind();
#if BT_HFP_CALL_SOURCE_DUMMY
    bt_stack_hfp_send_stop(conidx, BT_ERROR_REMOTE_USER_TERM_CON);
#endif
}

bool bt_hfp_dummy_handle_media(uint8_t conidx, uint8_t pkt_sta, uint16_t len, uint8_t *data)
{
#if BT_CALL_SCO_SEND_DUMMY
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();
    const uint8_t *dummy_packet = NULL;
    uint32_t dummy_packet_index = 0;

    if(!bt_hfp_dummy_is_call_active())
    {
        app_bt_data_free(data);
        s_hfp_dummy_inactive_drop_count++;
        if((s_hfp_dummy_inactive_drop_count % 256) == 0)
        {
            CLOGD("hfp dummy inactive drop:%d", s_hfp_dummy_inactive_drop_count);
        }
        return true;
    }

    bt_stack_hfp_send_data(conidx, pkt_sta, len, data);

    if(pkt_sta != 0)
    {
        s_hfp_dummy_rx_error_count++;
    }
    s_hfp_dummy_rx_count++;
    ///7.5ms one pkt,266.6 ~= 1s.
    if((s_hfp_dummy_rx_count % 266) == 0)
    {
        CLOGD("hfp rcv, cnt:%d-%d,len:%d", s_hfp_dummy_rx_error_count, s_hfp_dummy_rx_count, len);
        s_hfp_dummy_rx_error_count = 0;
    }

    if(stack_env->bt_call_send_cnt <= 4)
    {
        if(stack_env->bt_call_codec_type == HFP_MEDIA_CODEC_MSBC)
        {
            dummy_packet_index = s_hfp_dummy_voice_msbc_packet_index++ % BT_HFP_DUMMY_VOICE_MSBC_PACKETS;
            dummy_packet = &s_bt_hfp_dummy_voice_msbc[dummy_packet_index * BT_HFP_DUMMY_VOICE_PACKET_LEN];
        }
        else
        {
            dummy_packet_index = s_hfp_dummy_voice_cvsd_packet_index++ % BT_HFP_DUMMY_VOICE_CVSD_PACKETS;
            dummy_packet = &s_bt_hfp_dummy_voice_cvsd[dummy_packet_index * BT_HFP_DUMMY_VOICE_PACKET_LEN];
        }
        app_hfp_send_aud_to_peer(conidx, BT_HFP_DUMMY_VOICE_PACKET_LEN, (uint8_t *)dummy_packet);
        stack_env->bt_call_send_cnt++;
        s_hfp_dummy_send_count++;
        ///7.5ms one pkt,266.6 ~= 1s.
        if((s_hfp_dummy_send_count % 266) == 0)
        {
            CLOGD("hfp dummy voice send:%d-%d,codec:%d,idx:%d", stack_env->bt_call_send_cnt,
                  s_hfp_dummy_send_count, stack_env->bt_call_codec_type, dummy_packet_index);
            CLOGD("d:0x%02x%02x%02x%02x%02x%02x%02x%02x", dummy_packet[0], dummy_packet[1], dummy_packet[2], dummy_packet[3],
                  dummy_packet[4], dummy_packet[5], dummy_packet[6], dummy_packet[7]);
        }
    }



    return true;
#else
    return false;
#endif
}

#if BT_HFP_CALL_SOURCE_DUMMY
bool bt_hfp_dummy_request_audio(uint8_t conidx, uint8_t codec_type)
{
    if(!s_bt_hfp_dummy_call_active || s_bt_hfp_dummy_audio_requested)
    {
        CLOGD("bt_hfp_dummy request audio ignored, active:%d, audio_req:%d",
              s_bt_hfp_dummy_call_active,
              s_bt_hfp_dummy_audio_requested);
        return false;
    }

    CLOGD("bt_hfp_dummy_request_audio, conidx:%d, codec:%d", conidx, codec_type);
    if(bt_stack_hfp_call_add_audio(conidx, codec_type))
    {
        s_bt_hfp_dummy_audio_requested = true;
        return true;
    }
    return false;
}
#endif

static bool bt_hfp_dummy_get_current_conidx(uint8_t *conidx)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    if((stack_env->bt_open != BT_STATE_OPENED) ||
       (stack_env->bt_classic_hfp_connected != 1))
    {
        CLOGE("bt_hfp_dummy not ready, bt_open:%d, hfp:%d",
              stack_env->bt_open,
              stack_env->bt_classic_hfp_connected);
        return false;
    }

    *conidx = stack_env->bt_classic_conidx;
    return true;
}

static void bt_hfp_dummy_exit_sniff(uint8_t conidx)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    if(stack_env->bt_classic_sniff_mode == BT_SNIFF_MODE)
    {
        bt_gap_exit_sniff(conidx);
    }
}

static void bt_hfp_dummy_reset_send_state(void)
{
    bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

    stack_env->bt_call_send_cnt = 0;
}
#endif

#if BT_HFP_CALL_SOURCE_DUMMY
bool bt_hfp_dummy_ring_current(void)
{
#if (BT_STACK_PRESENT && BT_CALL_PRESENT)
    uint8_t conidx;

    if(!bt_hfp_dummy_get_current_conidx(&conidx))
    {
        return false;
    }

    CLOGD("bt_hfp_dummy_ring_current, conidx:%d", conidx);
    bt_hfp_dummy_exit_sniff(conidx);
    bt_hfp_dummy_reset_send_state();
    bt_hfp_dummy_set_call_active(false);
    app_hfp_call_incomming(conidx, 0);
    return true;
#else
    return false;
#endif
}

bool bt_hfp_dummy_answer_current(void)
{
#if (BT_STACK_PRESENT && BT_CALL_PRESENT)
    uint8_t conidx;

    if(!bt_hfp_dummy_get_current_conidx(&conidx))
    {
        return false;
    }

    CLOGD("bt_hfp_dummy_answer_current, conidx:%d", conidx);
    if(bt_hfp_dummy_is_call_active())
    {
        bt_stack_if_env_tag_t *stack_env = bt_stack_if_get_env();

        CLOGD("bt_hfp_dummy answer ignored, call already active, sco:%d, audio_req:%d",
              stack_env->bt_call_sco_state,
              s_bt_hfp_dummy_audio_requested);
        return true;
    }

    bt_hfp_dummy_exit_sniff(conidx);
    bt_hfp_dummy_reset_send_state();
    bt_hfp_dummy_set_call_active(true);
    app_hfp_set_codec_type(conidx, BT_HFP_CALL_DUMMY_CODEC_TYPE);
    app_hfp_call_start(conidx, 0);
    app_bt_set_asic_cvsd_en(BT_USE_ASIC_CVSD);
    bt_hfp_dummy_request_audio(conidx, BT_HFP_CALL_DUMMY_CODEC_TYPE);
    return true;
#else
    return false;
#endif
}

bool bt_hfp_dummy_hangup_current(void)
{
#if (BT_STACK_PRESENT && BT_CALL_PRESENT)
    uint8_t conidx;

    if(!bt_hfp_dummy_get_current_conidx(&conidx))
    {
        return false;
    }

    CLOGD("bt_hfp_dummy_hangup_current, conidx:%d", conidx);
    CLOGD("bt_hfp_dummy hangup state, active:%d, audio_req:%d, sco:%d",
          s_bt_hfp_dummy_call_active,
          s_bt_hfp_dummy_audio_requested,
          bt_stack_if_get_env()->bt_call_sco_state);
    bt_hfp_dummy_set_call_active(false);
    bt_hfp_dummy_reset_send_state();
    bt_stack_hfp_send_stop(conidx, BT_ERROR_REMOTE_USER_TERM_CON);
    bt_stack_hfp_call_remove_audio(conidx, BT_ERROR_REMOTE_USER_TERM_CON);
    app_hfp_call_end(conidx, 0);
    bt_hfp_dummy_reset_send_state();
    return true;
#else
    return false;
#endif
}
#endif
#endif
