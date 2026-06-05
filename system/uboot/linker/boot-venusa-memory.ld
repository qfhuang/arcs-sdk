/* VenusA 无 WiFi 子系统。boot_control_store 的 .boot_f.scratch 段 (NOLOAD)
 * 需要一块 region；这里复用 SRAM 末尾 4KB (CONFIG_MEM_SRAM_SIZE 在 venusa
 * cmake 分支已预留)。仍叫 WIFI_RAM，跟 boot-components.ld 内
 * .boot_f.scratch > WIFI_RAM 的硬编码对齐。 */
WIFI_RAM(rw) : ORIGIN = (CONFIG_MEM_SRAM_BASE + CONFIG_MEM_SRAM_SIZE), LENGTH = 0x1000
