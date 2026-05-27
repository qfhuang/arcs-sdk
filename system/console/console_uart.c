/*
 * Copyright (c) 2025, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file console_uart.c
 * @brief Console UART 后端
 *
 * 通过 lisa_uart 设备实现 console 输出。
 * 在 PRE_SYSTEM_INIT 阶段自动注册（UART 设备已由 device early init 完成初始化）。
 */

#include "console.h"
#include "sys_init.h"
#include "lisa_device.h"
#include "lisa_uart.h"

#if CONFIG_LISA_PM
#include "lisa_pm.h"
#endif

#if CONFIG_CONSOLE_UART_BACKEND

static lisa_device_t *console_uart_dev = NULL;
static lisa_uart_config_t s_console_uart_config;

static int console_uart_write(const char *data, int len)
{
    if (console_uart_dev == NULL) {
        return -1;
    }

    if (!lisa_device_ready(console_uart_dev)) {
        return -1;
    }

    for (int i = 0; i < len; i++) {
        lisa_uart_poll_out(console_uart_dev, data[i]);
    }
    return len;
}

static void console_uart_flush(void)
{
    if (console_uart_dev != NULL && lisa_device_ready(console_uart_dev)) {
        lisa_uart_flush(console_uart_dev);
    }
}

static const console_backend_t console_uart_backend = {
    .write = console_uart_write,
    .read = NULL,
    .flush = console_uart_flush,
};

static int console_uart_init(void)
{
    console_uart_dev = lisa_device_get(CONFIG_CONSOLE_UART_NAME);

    if (!lisa_device_ready(console_uart_dev)) {
        return -1;
    }

    s_console_uart_config = (lisa_uart_config_t)LISA_UART_CONFIG_DEFAULT();
    s_console_uart_config.baudrate = CONFIG_CONSOLE_UART_BAUDRATE;
    lisa_uart_configure(console_uart_dev, &s_console_uart_config);

    console_backend_register(&console_uart_backend);

    return 0;
}

/* 在 device early init 之后注册（同一 level，更高 sub_priority 数值 = 更晚执行） */
SYS_INIT(console_uart_init, SYS_INIT_LEVEL_PRE_SYSTEM_INIT, SYS_INIT_SUB_PRIORITY_LAST);

#if CONFIG_LISA_PM
/* ===== console UART 在 AUTO_LIGHT_SLEEP 唤醒后的重新 configure =====
 *
 * 背景：lisa_uart 在 prepare_suspend 中按 spec 契约把 configure() 状态清空，
 * 应用必须在 wake 后再次 configure() 才能继续 IO。console 后端在系统启动阶段
 * 通过 SYS_INIT 一次性配置 UART，自身没有"应用循环"来在 wake 后重新配置，
 * 这里通过一个仅用于 PM 的合成 lisa_device，把 console 的 reconfigure 挂回
 * lisa_pm resume_restore 分发链。
 *
 * 顺序保证：合成设备优先级使用 LISA_DEVICE_PRIORITY_LOWEST，UART 设备
 * （CRITICAL/NORMAL）会先于本设备被插入 device list，因此在
 * lisa_pm_register_discovered_devices 复制后，UART 的 resume_restore 一定
 * 排在本设备之前调度，console reconfigure 看到的是已经 UART_Initialize +
 * PowerControl(FULL) + restore_pinmux 完毕的 HAL，再调用 lisa_uart_configure
 * 是安全的。
 *
 * spec §7 把 console PM 行为列为 non-goal，本实现是"console 输出在
 * AUTO_LIGHT_SLEEP 下保持可见"的最小补丁，不改变其它非 console 用户的行为。
 */

static int console_uart_pm_init(void)
{
    return 0;
}

static int32_t console_uart_pm_check_idle(void *ctx)
{
    (void)ctx;
    return 1;
}

static int32_t console_uart_pm_prepare_suspend(void *ctx)
{
    (void)ctx;
    /* 在外设掉电前把待发日志冲到串口，避免最后一句话丢失 */
    if (console_uart_dev != NULL && lisa_device_ready(console_uart_dev)) {
        lisa_uart_flush(console_uart_dev);
    }
    return 0;
}

static int32_t console_uart_pm_resume_restore(void *ctx)
{
    (void)ctx;
    if (console_uart_dev == NULL || !lisa_device_ready(console_uart_dev)) {
        return 0;
    }
    return lisa_uart_configure(console_uart_dev, &s_console_uart_config);
}

static const lisa_pm_system_ops_t console_uart_pm_ops = {
    .check_idle = console_uart_pm_check_idle,
    .prepare_suspend = console_uart_pm_prepare_suspend,
    .resume_restore = console_uart_pm_resume_restore,
};

LISA_DEVICE_REGISTER_PM(console_uart_pm, NULL, NULL, NULL, console_uart_pm_init,
                        LISA_DEVICE_LEVEL_NORMAL, LISA_DEVICE_PRIORITY_LOWEST,
                        &console_uart_pm_ops, NULL);
#endif /* CONFIG_LISA_PM */

#endif /* CONFIG_CONSOLE_UART_BACKEND */
