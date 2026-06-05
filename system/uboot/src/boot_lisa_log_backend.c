#include <stddef.h>

#include "lisa_log.h"
#include "syslog.h"

#ifndef CONFIG_LOG_BACKEND_SYS_NAME
#define CONFIG_LOG_BACKEND_SYS_NAME "sys.log"
#endif

static void boot_log_output(const uint8_t *log, uint32_t len, void *data)
{
    (void)data;
    syslog_write((const char *)log, (int)len);
}

int lisa_log_backend_sys_init(void)
{
    return lisa_log_backend_add_v2(CONFIG_LOG_BACKEND_SYS_NAME, boot_log_output, boot_log_output, NULL);
}

/* elog_port 跨平台用 soc_cpu_id_get() 获取 CPU id; SDK 主体由 soc/<chip>/.../soc.c
 * 提供, boot standalone 没有 SoC 层代码, 在此就近提供——boot 永远在 AP core. */
int soc_cpu_id_get(void) { return BOOT_HARTID; }
