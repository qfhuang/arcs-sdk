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
#include <stdbool.h>

#include "lisa_thread.h"

#define TAG "acmf_bt"
#include <lisa_log.h>

/* card_bt internal functions */
extern void acmf_card_bt_init(void);
extern acmf_card_t *acmf_card_bt_register(acmf_cap_t caps);
extern int acmf_card_bt_prepare_a2dp_async(uint32_t generation,
                                           acmf_bt_prepare_cb_t callback,
                                           void *user_data);
extern int acmf_card_bt_cancel_a2dp_prepare(uint32_t generation);
extern int acmf_card_bt_stop_stream(void);

static volatile int s_bt_profile = ACMF_BT_PROFILE_A2DP;
static volatile int s_bt_profile_target = ACMF_BT_PROFILE_A2DP;
static volatile bool s_bt_profile_reconfigure;
static volatile bool s_bt_profile_update_busy;
static volatile uint32_t s_bt_profile_caps;
static acmf_card_t *s_bt_card;
static acmf_bt_route_lost_cb_t s_bt_route_lost_callback;
static void *s_bt_route_lost_user_data;
static volatile bool s_bt_lifecycle_busy;
static volatile uint32_t s_bt_callback_depth;
static volatile uint32_t s_bt_active_operations;
#if defined(ACMF_HOST_TEST)
static volatile bool s_bt_test_block_register;
static volatile bool s_bt_test_register_blocked;

void acmf_bt_test_set_block_register(bool block)
{
    __atomic_store_n(&s_bt_test_block_register, block, __ATOMIC_RELEASE);
}

bool acmf_bt_test_is_register_blocked(void)
{
    return __atomic_load_n(&s_bt_test_register_blocked, __ATOMIC_ACQUIRE);
}
#endif

static bool bt_operation_enter(void)
{
    if (__atomic_load_n(&s_bt_callback_depth, __ATOMIC_ACQUIRE) != 0U) {
        return false;
    }
    if (__atomic_load_n(&s_bt_lifecycle_busy, __ATOMIC_ACQUIRE)) {
        return false;
    }
    __atomic_add_fetch(&s_bt_active_operations, 1U, __ATOMIC_ACQ_REL);
    if (!__atomic_load_n(&s_bt_lifecycle_busy, __ATOMIC_ACQUIRE)) {
        return true;
    }
    __atomic_sub_fetch(&s_bt_active_operations, 1U, __ATOMIC_ACQ_REL);
    return false;
}

static void bt_operation_exit(void)
{
    __atomic_sub_fetch(&s_bt_active_operations, 1U, __ATOMIC_RELEASE);
}

static bool bt_lifecycle_begin(void)
{
    bool expected = false;

    if (!__atomic_compare_exchange_n(&s_bt_lifecycle_busy, &expected, true,
                                     false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        return false;
    }
    while (__atomic_load_n(&s_bt_active_operations, __ATOMIC_ACQUIRE) != 0U) {
        (void)lisa_thread_mdelay(1U);
    }
    return true;
}

static void bt_lifecycle_end(void)
{
    __atomic_store_n(&s_bt_lifecycle_busy, false, __ATOMIC_RELEASE);
}

static void bt_lifecycle_begin_wait(void)
{
    while (!bt_lifecycle_begin()) {
        (void)lisa_thread_mdelay(1U);
    }
}

static int bt_prepare_profile_reconfigure(void *ctx)
{
    int profile = *(const int *)ctx;

    __atomic_store_n(&s_bt_profile_target, profile, __ATOMIC_RELEASE);
    __atomic_store_n(&s_bt_profile_reconfigure, true, __ATOMIC_RELEASE);
    return 0;
}

static void bt_commit_profile_reconfigure(void *ctx)
{
    int profile = *(const int *)ctx;

    __atomic_store_n(&s_bt_profile, profile, __ATOMIC_RELEASE);
    __atomic_store_n(&s_bt_profile_target, profile, __ATOMIC_RELEASE);
    __atomic_store_n(&s_bt_profile_reconfigure, false, __ATOMIC_RELEASE);
}

static void bt_abort_profile_reconfigure(void *ctx)
{
    (void)ctx;

    /* Keep reconfigure asserted while ACMF rebuilds every handle against the
     * committed route. The setter clears staging after the transaction exits. */
    __atomic_store_n(&s_bt_profile_target,
                     __atomic_load_n(&s_bt_profile, __ATOMIC_ACQUIRE),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&s_bt_profile_reconfigure, true, __ATOMIC_RELEASE);
}

static bool bt_profile_update_begin(void)
{
    bool expected = false;

    return __atomic_compare_exchange_n(&s_bt_profile_update_busy, &expected,
                                       true, false, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}

static void bt_profile_update_end(void)
{
    __atomic_store_n(&s_bt_profile_update_busy, false, __ATOMIC_RELEASE);
}

void acmf_bt_callback_enter(void)
{
    __atomic_add_fetch(&s_bt_callback_depth, 1U, __ATOMIC_ACQ_REL);
}

void acmf_bt_callback_exit(void)
{
    __atomic_sub_fetch(&s_bt_callback_depth, 1U, __ATOMIC_RELEASE);
}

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

    /* Adapter callbacks can run synchronously while an operation owns the
     * lifecycle gate. A reentrant setter must not wait on that same gate. */
    if (__atomic_load_n(&s_bt_callback_depth, __ATOMIC_ACQUIRE) != 0U) {
        return -EBUSY;
    }

    if (!bt_profile_update_begin()) {
        return -EBUSY;
    }

    /* Hold the lifecycle gate through the caps callback. Register/unregister
     * then fail fast instead of closing the driver during this transaction. */
    bt_lifecycle_begin_wait();
    acmf_card_t *card = __atomic_load_n(&s_bt_card, __ATOMIC_ACQUIRE);
    acmf_cap_t new_caps = (profile == ACMF_BT_PROFILE_HFP)
                              ? (ACMF_CAP_INPUT | ACMF_CAP_OUTPUT)
                              : ACMF_CAP_OUTPUT;
    int result = 0;

    if (card != NULL) {
        result = acmf_card_update_caps_transaction(
            card, new_caps, bt_prepare_profile_reconfigure,
            bt_commit_profile_reconfigure, bt_abort_profile_reconfigure,
            &profile);
    } else {
        __atomic_store_n(&s_bt_profile, profile, __ATOMIC_RELEASE);
        __atomic_store_n(&s_bt_profile_target, profile, __ATOMIC_RELEASE);
    }
    if (result == 0) {
        LISA_LOGI(TAG, "profile set to %s",
                  profile == ACMF_BT_PROFILE_HFP ? "HFP" : "A2DP");
    }
    __atomic_store_n(&s_bt_profile_target,
                     __atomic_load_n(&s_bt_profile, __ATOMIC_ACQUIRE),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&s_bt_profile_reconfigure, false, __ATOMIC_RELEASE);
    bt_lifecycle_end();
    bt_profile_update_end();

    return result;
}

int acmf_bt_get_profile(void)
{
    return __atomic_load_n(&s_bt_profile, __ATOMIC_ACQUIRE);
}

int acmf_bt_get_profile_for_reconfigure(void)
{
    if (__atomic_load_n(&s_bt_profile_reconfigure, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&s_bt_profile_target, __ATOMIC_ACQUIRE);
    }
    return acmf_bt_get_profile();
}

int acmf_bt_set_profile_caps(uint32_t caps)
{
    if (__atomic_load_n(&s_bt_callback_depth, __ATOMIC_ACQUIRE) != 0U) {
        return -EBUSY;
    }
#if !BT_CALL_PRESENT
    caps &= ~ACMF_BT_PROFILE_CAP_HFP;
    __atomic_store_n(&s_bt_profile, ACMF_BT_PROFILE_A2DP, __ATOMIC_RELEASE);
    __atomic_store_n(&s_bt_profile_target, ACMF_BT_PROFILE_A2DP,
                     __ATOMIC_RELEASE);
#endif
    __atomic_store_n(&s_bt_profile_caps, caps, __ATOMIC_RELEASE);
    LISA_LOGI(TAG, "profile caps=0x%x (a2dp=%d hfp=%d)", caps,
              !!(caps & ACMF_BT_PROFILE_CAP_A2DP),
              !!(caps & ACMF_BT_PROFILE_CAP_HFP));
    return 0;
}

uint32_t acmf_bt_get_profile_caps(void)
{
    return __atomic_load_n(&s_bt_profile_caps, __ATOMIC_ACQUIRE);
}

int acmf_bt_prepare_a2dp_async(uint32_t generation,
                               acmf_bt_prepare_cb_t callback,
                               void *user_data)
{
    acmf_card_t *card;
    int result;

    if (generation == 0U || callback == NULL) {
        return -EINVAL;
    }
    if (!bt_operation_enter()) {
        return -ENODEV;
    }
    card = __atomic_load_n(&s_bt_card, __ATOMIC_ACQUIRE);
    if (card == NULL) {
        bt_operation_exit();
        return -ENODEV;
    }
    if (__atomic_load_n(&s_bt_profile, __ATOMIC_ACQUIRE) !=
            ACMF_BT_PROFILE_A2DP ||
        (__atomic_load_n(&s_bt_profile_caps, __ATOMIC_ACQUIRE) &
         ACMF_BT_PROFILE_CAP_A2DP) == 0U) {
        bt_operation_exit();
        return -ENOTSUP;
    }

    result = acmf_card_bt_prepare_a2dp_async(generation, callback, user_data);
    bt_operation_exit();
    return result;
}

int acmf_bt_cancel_a2dp_prepare(uint32_t generation)
{
    if (generation == 0U) {
        return -EINVAL;
    }
    if (!bt_operation_enter()) {
        return 0;
    }
    if (__atomic_load_n(&s_bt_card, __ATOMIC_ACQUIRE) == NULL) {
        bt_operation_exit();
        return 0;
    }
    int result = acmf_card_bt_cancel_a2dp_prepare(generation);
    bt_operation_exit();
    return result;
}

int acmf_bt_set_route_lost_callback(acmf_bt_route_lost_cb_t callback,
                                    void *user_data)
{
    if (callback == NULL) {
        __atomic_store_n(&s_bt_route_lost_callback, NULL, __ATOMIC_RELEASE);
        __atomic_store_n(&s_bt_route_lost_user_data, NULL, __ATOMIC_RELAXED);
        return 0;
    }

    __atomic_store_n(&s_bt_route_lost_user_data, user_data,
                     __ATOMIC_RELAXED);
    __atomic_store_n(&s_bt_route_lost_callback, callback, __ATOMIC_RELEASE);
    return 0;
}

int acmf_bt_stop_stream(void)
{
    int result;

    if (!bt_operation_enter()) {
        return 0;
    }
    result = acmf_card_bt_stop_stream();
    bt_operation_exit();
    return result;
}

/* ================================================================== */
/*  Dynamic lifecycle                                                  */
/* ================================================================== */

int acmf_bt_register(void)
{
    acmf_card_t *card;

    if (__atomic_load_n(&s_bt_callback_depth, __ATOMIC_ACQUIRE) != 0U) {
        return -EBUSY;
    }
    if (!bt_lifecycle_begin()) {
        return -EBUSY;
    }
    if (__atomic_load_n(&s_bt_card, __ATOMIC_ACQUIRE) != NULL) {
        LISA_LOGW(TAG, "already registered");
        bt_lifecycle_end();
        return 0;
    }

    acmf_card_bt_init();

#if !BT_CALL_PRESENT
    __atomic_store_n(&s_bt_profile, ACMF_BT_PROFILE_A2DP, __ATOMIC_RELEASE);
#endif
    acmf_cap_t caps = (acmf_bt_get_profile() == ACMF_BT_PROFILE_HFP)
                          ? (ACMF_CAP_INPUT | ACMF_CAP_OUTPUT)
                          : ACMF_CAP_OUTPUT;

#if defined(ACMF_HOST_TEST)
    __atomic_store_n(&s_bt_test_register_blocked, true, __ATOMIC_RELEASE);
    while (__atomic_load_n(&s_bt_test_block_register, __ATOMIC_ACQUIRE)) {
        (void)lisa_thread_mdelay(1U);
    }
    __atomic_store_n(&s_bt_test_register_blocked, false, __ATOMIC_RELEASE);
#endif

    card = acmf_card_bt_register(caps);
    if (!card) {
        LISA_LOGE(TAG, "register failed");
        bt_lifecycle_end();
        return -1;
    }
    __atomic_store_n(&s_bt_card, card, __ATOMIC_RELEASE);

    LISA_LOGI(TAG, "registered (caps=0x%x)", caps);
    bt_lifecycle_end();
    return 0;
}

int acmf_bt_unregister(void)
{
    acmf_card_t *card;
    acmf_bt_route_lost_cb_t route_lost_callback;
    void *route_lost_user_data;
    int ret;

    if (__atomic_load_n(&s_bt_callback_depth, __ATOMIC_ACQUIRE) != 0U ||
        !bt_lifecycle_begin()) {
        return -EBUSY;
    }
    card = __atomic_load_n(&s_bt_card, __ATOMIC_ACQUIRE);
    if (card == NULL) {
        bt_lifecycle_end();
        return 0;
    }

    (void)acmf_card_bt_cancel_a2dp_prepare(0U);
    (void)acmf_card_bt_stop_stream();
    ret = acmf_card_unregister(card);
    __atomic_store_n(&s_bt_card, NULL, __ATOMIC_RELEASE);

    route_lost_callback = __atomic_load_n(&s_bt_route_lost_callback,
                                          __ATOMIC_ACQUIRE);
    route_lost_user_data = __atomic_load_n(&s_bt_route_lost_user_data,
                                           __ATOMIC_RELAXED);
    if (route_lost_callback != NULL) {
        acmf_bt_callback_enter();
        route_lost_callback(-ENODEV, route_lost_user_data);
        acmf_bt_callback_exit();
    }

    LISA_LOGI(TAG, "unregistered");
    bt_lifecycle_end();
    return ret;
}
