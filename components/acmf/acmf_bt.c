/**
 * Copyright (c) 2026, LISTENAI
 *
 * ACMF Bluetooth coordination layer.
 *
 * Manages BT profile state (A2DP / HFP) and BT sound card lifecycle.
 * card_bt reads the profile via acmf_bt_get_profile() during open.
 * bt_manager calls acmf_bt_register/unregister on connect/disconnect.
 */

#include "acmf_bt.h"
#include "acmf.h"

#if defined(__has_include)
#if __has_include("bt_config.h")
#include "bt_config.h"
#endif
#endif

#ifndef BT_CALL_PRESENT
#define BT_CALL_PRESENT 1
#endif

#include <stddef.h>
#include <errno.h>

#define TAG "acmf_bt"
#include <lisa_log.h>

/* card_bt internal functions */
extern void acmf_card_bt_init(void);
extern acmf_card_t *acmf_card_bt_register(acmf_cap_t caps);

static int s_bt_profile = ACMF_BT_PROFILE_A2DP;
static uint32_t s_bt_profile_caps = 0;
static acmf_card_t *s_bt_card = NULL;

/* ================================================================== */
/*  Profile management                                                 */
/* ================================================================== */

int acmf_bt_set_profile(int profile)
{
    if (profile != ACMF_BT_PROFILE_A2DP && profile != ACMF_BT_PROFILE_HFP) {
        return -1;
    }
#if !BT_CALL_PRESENT
    if (profile == ACMF_BT_PROFILE_HFP) {
        return -ENOTSUP;
    }
#endif

    s_bt_profile = profile;
    LISA_LOGI(TAG, "profile set to %s",
              profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP");

    /* Update registered card caps so default proxy re-routes correctly.
     * HFP = bidirectional (INPUT|OUTPUT), A2DP = output only. */
    if (s_bt_card) {
        acmf_cap_t new_caps = (profile == ACMF_BT_PROFILE_HFP)
                                  ? (ACMF_CAP_INPUT | ACMF_CAP_OUTPUT)
                                  : ACMF_CAP_OUTPUT;
        acmf_card_update_caps(s_bt_card, new_caps);
    }

    return 0;
}

int acmf_bt_get_profile(void)
{
    return s_bt_profile;
}

int acmf_bt_set_profile_caps(uint32_t caps)
{
#if !BT_CALL_PRESENT
    caps &= ~ACMF_BT_PROFILE_CAP_HFP;
    s_bt_profile = ACMF_BT_PROFILE_A2DP;
#endif
    s_bt_profile_caps = caps;
    LISA_LOGI(TAG, "profile caps=0x%x (a2dp=%d hfp=%d)", caps,
              !!(caps & ACMF_BT_PROFILE_CAP_A2DP),
              !!(caps & ACMF_BT_PROFILE_CAP_HFP));
    return 0;
}

uint32_t acmf_bt_get_profile_caps(void)
{
    return s_bt_profile_caps;
}

/* ================================================================== */
/*  Dynamic lifecycle                                                  */
/* ================================================================== */

int acmf_bt_register(void)
{
    if (s_bt_card) {
        LISA_LOGW(TAG, "already registered");
        return 0;
    }

    acmf_card_bt_init();

#if !BT_CALL_PRESENT
    s_bt_profile = ACMF_BT_PROFILE_A2DP;
#endif
    acmf_cap_t caps = (s_bt_profile == ACMF_BT_PROFILE_HFP)
                          ? (ACMF_CAP_INPUT | ACMF_CAP_OUTPUT)
                          : ACMF_CAP_OUTPUT;

    s_bt_card = acmf_card_bt_register(caps);
    if (!s_bt_card) {
        LISA_LOGE(TAG, "register failed");
        return -1;
    }

    LISA_LOGI(TAG, "registered (caps=0x%x)", caps);
    return 0;
}

int acmf_bt_unregister(void)
{
    if (!s_bt_card) {
        return 0;
    }

    int ret = acmf_card_unregister(s_bt_card);
    s_bt_card = NULL;

    LISA_LOGI(TAG, "unregistered");
    return ret;
}
