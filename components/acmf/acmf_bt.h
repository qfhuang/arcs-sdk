#ifndef ACMF_BT_H
#define ACMF_BT_H

#include <stdint.h>

enum {
    ACMF_BT_PROFILE_A2DP = 0,
    ACMF_BT_PROFILE_HFP = 1,
};

/* Profile capability bitmask — which profiles the connected device supports */
#define ACMF_BT_PROFILE_CAP_A2DP (1u << ACMF_BT_PROFILE_A2DP)
#define ACMF_BT_PROFILE_CAP_HFP  (1u << ACMF_BT_PROFILE_HFP)

typedef void (*acmf_bt_prepare_cb_t)(uint32_t generation, int status,
                                     void *user_data);
typedef void (*acmf_bt_route_lost_cb_t)(int status, void *user_data);

enum {
    ACMF_BT_PREPARE_PENDING = 0,
    ACMF_BT_PREPARE_READY = 1,
};

/* Profile management */
int acmf_bt_set_profile(int profile);
int acmf_bt_get_profile(void);

/* Used by the BT card while ACMF rebuilds handle hardware configuration for
 * a profile change. Normal callers must use acmf_bt_get_profile(). */
int acmf_bt_get_profile_for_reconfigure(void);

/* Internal adapter callback scope. Public lifecycle entry points reject
 * reentry while this scope is active. */
void acmf_bt_callback_enter(void);
void acmf_bt_callback_exit(void);
int acmf_bt_stop_stream(void);

/* Profile capability — updated by bt_manager on profile link connect/disconnect.
 * Returns bitmask of ACMF_BT_PROFILE_CAP_* indicating which profiles are
 * currently available on the connected BT device. */
int acmf_bt_set_profile_caps(uint32_t caps);
uint32_t acmf_bt_get_profile_caps(void);

/* Start A2DP without waiting for VINTF negotiation.  A PENDING result is
 * completed through callback; READY means the existing route can be used
 * immediately and does not invoke callback. */
int acmf_bt_prepare_a2dp_async(uint32_t generation,
                               acmf_bt_prepare_cb_t callback,
                               void *user_data);
int acmf_bt_cancel_a2dp_prepare(uint32_t generation);
int acmf_bt_set_route_lost_callback(acmf_bt_route_lost_cb_t callback,
                                    void *user_data);

/* Dynamic lifecycle — call from bt_manager on connect/disconnect */
int acmf_bt_register(void);
int acmf_bt_unregister(void);

#endif /* ACMF_BT_H */
