/*
 * VenusA boot system_entry override - SDK weak system_entry 走 console/log/
 * FreeRTOS 整条链, boot Kconfig 树不接管会 silent; strong override 直接进
 * boot_f, boot_f 自己跑 scatload_boot_f + bflog_init + lazy clock/PSRAM bringup。
 */

extern void boot_f(void);

__attribute__((noreturn)) void system_entry(void)
{
    boot_f();
    while (1) { __asm__ volatile("wfi"); }
}

/* libfreertos.a vTaskSwitchContext 引用; boot 不启 scheduler, weak stub 让 link 过 */
__attribute__((weak)) void vApplicationStackOverflowHook(void *task, char *name)
{
    (void)task;
    (void)name;
    while (1) { __asm__ volatile("wfi"); }
}
