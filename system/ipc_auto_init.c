/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "sys_init.h"

#if CONFIG_ARCS_HAL_IPC
#include <stdbool.h>

#include "ic_lock.h"
#include "ipc_shared.h"

#if defined(CFG_AMP_IPC_SLAVE)
#include "ipc_slave.h"
#elif defined(CFG_AMP_IPC_MASTER)
#include "ipc_master.h"
#endif

static bool s_ipc_auto_inited;

static int ipc_auto_init(void)
{
    int ret = 0;

    if (s_ipc_auto_inited) {
        return 0;
    }

#if CONFIG_ARCS_AP_CORE
    ipc_mem_init();
#endif
    ic_lock_init();

#if defined(CFG_AMP_IPC_SLAVE)
    ret = ipc_slave_init();
#elif defined(CFG_AMP_IPC_MASTER)
    ret = ipc_master_init();
#endif

    if (ret == 0) {
        s_ipc_auto_inited = true;
    }

    return ret;
}

SYS_INIT(ipc_auto_init, SYS_INIT_LEVEL_PRE_DEVICES_INIT, SYS_INIT_SUB_PRIORITY_MIN);
#endif
