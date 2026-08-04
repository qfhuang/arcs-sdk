/**
 ****************************************************************************************
 *
 * @file bt_stack_if.h
 *
 * @brief Header file - BT STACK INTERFACE.
 *
 * Copyright (C) ListenAI 2020-2099
 *
 *
 ****************************************************************************************
 */

#ifndef BT_CLASSIC_IF_H_
#define BT_CLASSIC_IF_H_

/*
 * INCLUDE FILES
 ****************************************************************************************
 */
#include "os_task_init.h"
#include "bt_os_task.h"

/*
 * DEFINES
 ****************************************************************************************
 */


/*
 * ENUMERATIONS
 ****************************************************************************************
 */

/*
 * GLOBAL VARIABLE DECLARATIONS
 ****************************************************************************************
 */
void bt_stack_classic_enable_cmp(uint16_t status);
void bt_stack_classic_conn_ind(uint8_t conidx, uint16_t conhdl, gap_bdaddr_t *peer_addr);
void bt_stack_classic_disc_ind(uint8_t conidx, uint16_t conhdl, uint16_t reason);
void bt_stack_classic_bond_ind(uint8_t conidx, uint16_t status);
void bt_stack_classic_discover_ind(gap_bdaddr_t *peer_addr, uint16_t clk_off, int8_t rssi, uint8_t mode, uint32_t cod, struct gap_dev_name *name);
void hfp_aud_start_ind(uint8_t conidx, uint16_t codec, uint16_t status);
void hfp_aud_stop_ind(uint8_t conidx, uint16_t conhdl, uint16_t reason);
void bt_stack_bt_actv_ind(uint8_t actv, uint8_t type, uint8_t actv_id, uint8_t resquester, int16_t status);
void bt_stack_sniff_change_ind(uint8_t conidx, uint8_t status, uint8_t mode, uint16_t interval);

/**
 * Apply an AVRCP Target volume to the local audio path.
 *
 * The default demo implementation is empty because the board audio gain API is
 * product specific. A product may provide a strong implementation and map the
 * AVRCP range 0x00..0x7f to its speaker gain range.
 */
void bt_stack_avrcp_volume_apply(uint8_t conidx, uint8_t volume);

/**
 * Update the local AVRCP Target volume and apply it to the audio path.
 *
 * This is the common entry for remote SetAbsoluteVolume, local keys, and AT
 * commands. It also completes a pending VolumeChanged notification.
 */
void bt_stack_avrcp_local_volume_set(uint8_t conidx, uint8_t volume);

/**
 * Apply a received AVRCP pass-through command to the local media player.
 *
 * A product may override this hook to control its Source media provider or
 * Sink renderer. The Source dummy transport is handled directly by the demo.
 */
void bt_stack_avrcp_playback_apply(uint8_t conidx, uint8_t key_id);

/// @} BT STACK
#endif // BT_CLASSIC_IF_H_
