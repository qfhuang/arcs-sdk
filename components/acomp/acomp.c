#include "ipc/acomp_ipc.h"
#include "utils/acomp_err.h"
#include "wsp/acomp_wsp.h"

static int s_acomp_inited;

static int acomp_hw_control(int acomp_cmd)
{
    if (!s_acomp_inited) {
        return ACOMP_ERR_INVALID_STATE;
    }

    return acomp_ipc_build_frame_send_sync(0,
                                           ACOMP_CONTEXT_IPC_GLB_CONTROL | IPC_HEADER_REQ_REPALY,
                                           acomp_cmd,
                                           0,
                                           NULL,
                                           0);
}

int acomp_hw_acquire(void)
{
    return acomp_hw_control(ACOMP_IPC_CMD_HW_ACQUIRE);
}

int acomp_hw_release(void)
{
    return acomp_hw_control(ACOMP_IPC_CMD_HW_RELEASE);
}

int acomp_init(void)
{
    int ret;

    if (s_acomp_inited) {
        return 0;
    }

    ret = acomp_ipc_init();
    if (ret != 0) {
        return ret;
    }

    s_acomp_inited = 1;
    return 0;
}
