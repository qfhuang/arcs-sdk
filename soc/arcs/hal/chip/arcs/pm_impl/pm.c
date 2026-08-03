/****************************************************************************************
 *
 * @file pm_api.c
 *
 * @brief pm api
 *
 * Copyright (C) ListenAI 2026
 *
 *
 *
 ****************************************************************************************
 */
#include <string.h>
#include "FreeRTOSConfig.h"
#include "FreeRTOS.h"
#include "task.h"
#include "PowerManager.h"
#include "ClockManager.h"
#include "IOMuxManager.h"
#include "ic_spinlock.h"
#include "ipc.h"
#include "log_print.h"
#include "pm_impl.h"
#include "pm.h"

#define PM_PRIMARY_READY_TIMEOUT_MS 10000U


int32_t pm_enable_gpio_wakeup(uint32_t mask, uint32_t level)
{
    pm_env.sleep_cfg->gpio_mask  = mask;
    pm_env.sleep_cfg->gpio_level = level;
    if (pm_env.sleep_cfg->gpio_mask != 0)
        pm_env.sleep_cfg->wakeup_src_mask |= 1 << PM_WAKEUP_GPIO;

    return 0;
}

int32_t pm_disable_gpio_wakeup(uint32_t mask)
{
    pm_env.sleep_cfg->gpio_mask &= ~mask;
    if (pm_env.sleep_cfg->gpio_mask == 0)
        pm_env.sleep_cfg->wakeup_src_mask &= ~(1 << PM_WAKEUP_GPIO);

    return 0;
}

int32_t pm_enable_timer_wakeup(uint32_t time_in_ms)
{
    if ((time_in_ms <= PM_SLEEP_TIME_MIN) ||
        (time_in_ms > PM_TIMER_WAKEUP_MAX_MS))
        return -1;

    pm_env.sleep_cfg->time_us = time_in_ms * 1000U;
    pm_env.sleep_cfg->wakeup_src_mask |= (1 << PM_WAKEUP_TIMER);

    return 0;
}

int32_t pm_disable_timer_wakeup(void)
{
    pm_env.sleep_cfg->wakeup_src_mask &= ~(1 << PM_WAKEUP_TIMER);

    return 0;
}

int32_t pm_enable_rtc_wakeup_source(void)
{
    if ((pm_env.config == NULL) || (pm_env.sleep_cfg == NULL)
        || xPortIsInsideInterrupt())
        return -1;

    pm_mode_change_lock();
    /* The LISA RTC driver owns the absolute Calendar alarm. */
    pm_env.sleep_cfg->rtc_time_s = 0;
    pm_env.sleep_cfg->wakeup_src_mask |= (1U << PM_WAKEUP_RTC);
    pm_mode_change_unlock();

    return 0;
}

int32_t pm_disable_rtc_wakeup_source(void)
{
    if ((pm_env.config == NULL) || (pm_env.sleep_cfg == NULL)
        || xPortIsInsideInterrupt())
        return -1;

    pm_mode_change_lock();
    pm_env.sleep_cfg->wakeup_src_mask &= ~(1U << PM_WAKEUP_RTC);
    pm_env.sleep_cfg->rtc_time_s = 0;
    pm_mode_change_unlock();

    return 0;
}

#ifdef CONFIG_PM_CALENDAR
#if PM_CORE_PRIMARY
int32_t pm_enable_rtc_wakeup(uint32_t time_in_s)
{
    int32_t ret;

    if ((time_in_s == 0U) || xPortIsInsideInterrupt())
        return -1;
    if ((pm_env.config == NULL) || (pm_env.sleep_cfg == NULL))
        return -1;

    pm_mode_change_lock();
    ret = pm_rtc_session_init();
    if (ret == 0)
    {
        pm_env.sleep_cfg->rtc_time_s = time_in_s;
        pm_env.sleep_cfg->wakeup_src_mask |= (1 << PM_WAKEUP_RTC);
    }
    pm_mode_change_unlock();

    return ret;
}

int32_t pm_disable_rtc_wakeup(void)
{
    int32_t ret;

    if ((pm_env.config == NULL) || (pm_env.sleep_cfg == NULL)
        || xPortIsInsideInterrupt())
        return -1;

    pm_mode_change_lock();
    pm_env.sleep_cfg->wakeup_src_mask &= ~(1 << PM_WAKEUP_RTC);
    pm_env.sleep_cfg->rtc_time_s = 0;
    ret = pm_rtc_session_deinit();
    pm_mode_change_unlock();

    return ret;
}
#elif defined(CFG_AMP_IPC_MRPC_CLIENT_UTILS_S2M)
int32_t pm_enable_rtc_wakeup(uint32_t time_in_s)
{
    return pm_s2m_enable_rtc_wakeup(time_in_s);
}

int32_t pm_disable_rtc_wakeup(void)
{
    return pm_s2m_disable_rtc_wakeup();
}
#endif /* PM_CORE_PRIMARY */
#endif
int32_t pm_register_gpio_retention(uint32_t pad, uint32_t gpio)
{
    int32_t ret = -1;

    if ( ((pad == CSK_IOMUX_PAD_A) && (gpio < CSK_IOMUX_PAD_A_MAX_PIN))
        || ((pad == CSK_IOMUX_PAD_B) && (gpio < CSK_IOMUX_PAD_B_MAX_PIN))
       )
    {
        gpio += 1;
        for (int32_t i = 0; i < PM_GPIO_RETENTION_MAX; i++)
        {
            if (pm_env.gpio_retention[i].gpio_idx == 0)
            {
                pm_env.gpio_retention[i].gpio_idx = (pad << 16) | gpio;
                ret = 0;
                break;
            }
        }
    }

    return ret;
}

int32_t pm_register_snapshot_region(uint32_t dst_addr, uint32_t size, uint32_t flags)
{
    #ifdef CONFIG_PM_PSRAM
    return pm_snapshot_add_region(dst_addr, size, flags);
    #else
    return PM_SNAPSHOT_ERR_STATE;
    #endif
}

#if CONFIG_PM_CLOSE_AP
void pm_force_ap_off(void)
{
    if (!IP_AON_CTRL->REG_PMU_CORE_CTRL0.bit.AP_STATE_CURR)
    {
        IP_AON_CTRL->REG_PMU_CORE_CTRL0.bit.PD_AP_SUB = 1;
    }
}

void pm_force_ap_on(void)
{
    if (IP_AON_CTRL->REG_PMU_CORE_CTRL0.bit.AP_STATE_CURR)
    {
        vPortEnterCritical();
        pm_save_boot_gpio();
        IP_AON_CTRL->REG_AON_DIG_RSVD0.all = WAKEUP_ACT_JUMP_NONE;
        IP_AON_CTRL->REG_PMU_CORE_CTRL0.bit.PU_AP_SUB = 1;
        while (IP_AON_CTRL->REG_AON_DIG_RSVD0.all);
        pm_restore_boot_gpio();
        vPortExitCritical();
    }
}
#endif
int32_t pm_get_sleep_config(pm_sleep_config_t *sleep_config)
{
    if (sleep_config != NULL)
    {
        sleep_config->time_us    = pm_env.sleep_cfg->time_us;
        sleep_config->rtc_time_s = pm_env.sleep_cfg->rtc_time_s;
        sleep_config->gpio_mask  = pm_env.sleep_cfg->gpio_mask;
        sleep_config->gpio_level = pm_env.sleep_cfg->gpio_level;
        sleep_config->wakeup_src_mask = pm_env.sleep_cfg->wakeup_src_mask;
    }

    return 0;
}

int32_t pm_set_sleep_config(pm_sleep_config_t *sleep_config)
{
    memcpy((void*)pm_env.sleep_cfg, sleep_config, sizeof(pm_sleep_config_t));
    __SMP_RWMB();

    return 0;
}

int32_t pm_lock_acquire(pm_lock_t lock)
{
    if (lock < PM_LOCK_MAX)
    {
        taskENTER_CRITICAL();
        pm_env.lock_bits |= 1<<lock;
        taskEXIT_CRITICAL();
    }

    return 0;
}

int32_t pm_lock_release(pm_lock_t lock)
{
    if (lock < PM_LOCK_MAX)
    {
        taskENTER_CRITICAL();
        pm_env.lock_bits &= ~ (1<<lock);
        taskEXIT_CRITICAL();
    }

    return 0;
}

void pm_wakeup_other_core(void)
{
    ipc_send_signal(IPC_SIG_WAKEUP);
}

static int32_t pm_config_validate(const pm_config_t *config)
{
    if ((config == NULL)
        || ((uint32_t)config->mode >= (uint32_t)PM_MODE_MAX)
        || ((uint32_t)config->clock_level >= (uint32_t)PM_CLOCK_LEVEL_COUNT)
        || (config->auto_mode > 1)
        || (config->dbg_level >= PM_DBG_MAX))
        return -1;

    return 0;
}

int32_t pm_apply_config_primary(const pm_config_t *config)
{
#if (CONFIG_CORE_NUM == 2) && !PM_CORE_PRIMARY
    (void)config;
    return -1;
#else
    pm_config_t requested, previous;
    uint32_t generation;
    int32_t clock = -1;
    int32_t ret = -1;
#if PM_CORE_PRIMARY && defined(CONFIG_PM_CALENDAR)
    int32_t calendar_session_started = 0;
#endif

    if (pm_config_validate(config) || (pm_env.config == NULL))
        return -1;

    requested = *config;
    pm_mode_change_lock();

    if (pm_config_snapshot(&previous, NULL))
        goto EXIT;

    if (memcmp(&requested, &previous, sizeof(requested)) == 0)
    {
        ret = 0;
        goto EXIT;
    }

#if PM_CORE_PRIMARY && defined(CONFIG_PM_CALENDAR)
    if ((previous.mode != PM_MODE_LIGHT_SLEEP) && (requested.mode == PM_MODE_LIGHT_SLEEP)
        && (pm_env.sleep_cfg->wakeup_src_mask & (1 << PM_WAKEUP_RTC))
        && pm_env.sleep_cfg->rtc_time_s)
    {
        if (pm_rtc_session_init() != 0)
            goto EXIT;
        calendar_session_started = 1;
    }
#endif

    if (requested.mode > PM_MODE_ACTIVE)
    {
        if (requested.clock_level != previous.clock_level)
            clock = requested.clock_level;
    }
    else if (previous.clock_level)
    {
        clock = BOARD_BOOTCLOCKRUN_SYSPLL_CORE_CFG_PARA;
    }

    if (clock >= 0)
    {
        vPortEnterCritical();
        HAL_CRM_SetHclkClkSrc(CRM_IpSrcXtalClk);
        CRM_InitCoreSrc(clock);
        HAL_CRM_SetHclkClkSrc(CRM_IpSrcCoreClk);
        vPortExitCritical();
    }

#if CONFIG_PM_CLOSE_AP
    pm_force_ap_off();
#endif

    if (pm_config_publish(&requested, &generation))
    {
#if PM_CORE_PRIMARY && defined(CONFIG_PM_CALENDAR)
        if (calendar_session_started)
            pm_rtc_session_deinit();
#endif
        goto EXIT;
    }

#if PM_CORE_PRIMARY && defined(CONFIG_PM_CALENDAR)
    if ((previous.mode == PM_MODE_LIGHT_SLEEP) && (requested.mode != PM_MODE_LIGHT_SLEEP))
        pm_rtc_session_deinit();
#endif

#if (CONFIG_CORE_NUM == 2)
    /*
     * A peer may already be in, or be committing to, WFI using the previous
     * generation.  The mailbox signal is both a wake source and an ordering
     * point that forces it to re-snapshot the shared PM policy.
     */
    if (previous.mode != requested.mode)
        pm_wakeup_other_core();
#endif

    /* Mutex serializes mode events; callback runs with IRQs enabled. */
    if (previous.mode != requested.mode)
        pm_mode_changed_notify(previous.mode, requested.mode, generation);

    ret = 0;

EXIT:
    pm_mode_change_unlock();
    return ret;
#endif
}

int32_t pm_set_config(pm_config_t *config)
{
    if (xPortIsInsideInterrupt())
        return -1;

#if (CONFIG_CORE_NUM == 2) && !PM_CORE_PRIMARY
#if defined(CFG_AMP_IPC_MRPC_CLIENT_UTILS_M2S) || \
    defined(CFG_AMP_IPC_MRPC_CLIENT_UTILS_S2M)
    /* PM policy is owned by the primary so its local device notifiers run. */
    if (pm_config_validate(config))
        return -1;
#if defined(CFG_AMP_IPC_MRPC_CLIENT_UTILS_M2S)
    return pm_sync_config(config);
#else
    return pm_s2m_sync_config(config);
#endif
#else
    (void)config;
    return -1;
#endif
#else
    return pm_apply_config_primary(config);
#endif
}

#if (CONFIG_CORE_NUM == 1) || PM_CORE_PRIMARY
int32_t pm_sync_config(pm_config_t *config)
{
    return pm_apply_config_primary(config);
}

#if PM_CORE_PRIMARY && defined(CFG_AMP_IPC_MRPC_SERVER_UTILS_S2M)
int32_t pm_s2m_sync_config(pm_config_t *config)
{
    return pm_sync_config(config);
}

#ifdef CONFIG_PM_CALENDAR
int32_t pm_s2m_enable_rtc_wakeup(uint32_t time_in_s)
{
    return pm_enable_rtc_wakeup(time_in_s);
}

int32_t pm_s2m_disable_rtc_wakeup(void)
{
    return pm_disable_rtc_wakeup();
}
#endif
#endif
#endif

int32_t pm_hook_register(pm_hook_id_t hook_id, pm_handler_func_t enter, pm_handler_func_t exit)
{
    pm_handler_ops_t temp_ops = {
        .on_enter = enter,
        .on_exit = exit,
        .on_wake = NULL,
        .check_idle = NULL,
        .on_mode_changed = NULL,
    };

    return pm_internal_register(PM_HANDLE_TYPE_COMM, (int32_t)hook_id, &temp_ops);
}

int32_t pm_hook_unregister(pm_hook_id_t hook_id)
{
    return pm_internal_unregister(PM_HANDLE_TYPE_COMM, (int32_t)hook_id);
}

int32_t pm_init(void)
{
    int32_t ret = 0;

    /* A successful local initialization is reusable if a peer-ready wait
     * times out and the caller retries later. */
    if (pm_env.config == NULL)
        ret = pm_impl_init();
    if (ret != 0)
        return ret;

#if (CONFIG_CORE_NUM == 2) && !PM_CORE_PRIMARY
    for (uint32_t elapsed_ms = 0; elapsed_ms < PM_PRIMARY_READY_TIMEOUT_MS;
         elapsed_ms++)
    {
        pm_config_t config;

        if (pm_config_snapshot(&config, NULL) == 0)
            return 0;
        rtos_delay(1);
    }
    return -1;
#else
    return 0;
#endif
}
