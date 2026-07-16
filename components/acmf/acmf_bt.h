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

/* Profile management */
int acmf_bt_set_profile(int profile);
int acmf_bt_get_profile(void);
int acmf_bt_stop_stream(void);

/* Profile capability — updated by bt_manager on profile link connect/disconnect.
 * Returns bitmask of ACMF_BT_PROFILE_CAP_* indicating which profiles are
 * currently available on the connected BT device. */
int acmf_bt_set_profile_caps(uint32_t caps);
uint32_t acmf_bt_get_profile_caps(void);

/* Dynamic lifecycle — call from bt_manager on connect/disconnect */
int acmf_bt_register(void);
int acmf_bt_unregister(void);

#endif /* ACMF_BT_H */
