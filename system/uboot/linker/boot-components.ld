/*
 * Boot-specific linker sections injected via COMPONENTS slot.
 *
 * Layout in ROM (LMA):
 *   .boot_f.scatab  — boot_f 阶段散装加载表（引用下面各段）
 *   .boot.text      — boot 专属 ROM 代码（不随 scatter 搬运，直接运行）
 *   .boot_f.ramcode — 早期初始化代码，LMA=ROM → VMA=SRAM
 *   .boot_f.data    — 早期初始化数据，LMA=ROM → VMA=SRAM
 *   .boot_f.bss     — 早期初始化 BSS，VMA=SRAM（清零，不从 ROM 拷贝）
 */

    .boot_f.scatab : ALIGN(4) {
        . = ALIGN(4);
        PROVIDE(__boot_f_scat_copy_base = .);
            SCATLOAD(.boot_f.ramcode)
            SCATLOAD(.boot_f.data)
        PROVIDE(__boot_f_scat_copy_last = .);

        . = ALIGN(4);
        PROVIDE(__boot_f_scat_zero_base = .);
            SCATZERO(.boot_f.bss)
        PROVIDE(__boot_f_scat_zero_last = .);
        . = ALIGN(4);
    } >ROM AT>ROM

    .boot.text : ALIGN(4) {
        . = ALIGN(4);
        * (.boot.text)
        * (.boot.text.*)
        . = ALIGN(4);
    } >ROM AT>ROM

    .boot_f.ramcode : ALIGN(4) {
        . = ALIGN(4);
        PROVIDE(_boot_f_ramcode_start = .);
        KEEP(* (.boot_f.ramcode))
        KEEP(* (.boot_f.ramcode.*))
        *libc.a:libc_a-rand.o(.text .text.* .stext .stext.*)
        *libc_nano.a:libc_a-rand.o(.text .text.* .stext .stext.*)
        * (.ramcode)

        /* Early init HAL sources that boot_f executes before PSRAM exists. */
        *clock_config.c*(.text .text.*)
        *ClockManager.c*(.text .text.*)
        *PSRAMManager.c*(.text .text.*)
        *libvenusa_ps_ram_unified.a:*(.text .text.* .stext .stext.*)
        /* HAL DCache 维护函数 boot_s 在 scatload_psram 前就要用
         * (InvalidateDCache/FlushDCache_by_Addr)，必须钉 SRAM，否则
         * 取指落到未装载的 PSRAM 总线挂死。 */
        *cache_ap.c*(.text .text.* .stext .stext.*)
        . = ALIGN(4);
        PROVIDE(_boot_f_ramcode_end = .);
    } >SRAM AT>ROM

    .boot_f.data : ALIGN(4) {
        . = ALIGN(4);
        PROVIDE(_boot_f_data_start = .);
        KEEP(* (.boot_f.data))
        KEEP(* (.boot_f.data.*))
        *libc.a:libc_a-impure.o(.data .data.* .sdata .sdata.*)
        *libc_nano.a:libc_a-impure.o(.data .data.* .sdata .sdata.*)
        * (.data)
        * (.sdata .sdata.*)
        * (.rodata .rodata.*)
        * (.srodata .srodata.*)

        /* Early init HAL sources: rodata (const tables used by BootClock_Init etc.) */
        *clock_config.c*(.rodata .rodata.* .srodata .srodata.*)
        *ClockManager.c*(.rodata .rodata.* .srodata .srodata.*)
        *PSRAMManager.c*(.rodata .rodata.* .srodata .srodata.*)
        *libvenusa_ps_ram_unified.a:*(.rodata .rodata.* .srodata .srodata.* .data .data.* .sdata .sdata.*)
        . = ALIGN(4);
        PROVIDE(_boot_f_data_end = .);
    } >SRAM AT>ROM

    /* (NOLOAD): 防止 objcopy 把这段当 PROGBITS 输出到 boot.bin。
     * 该段由 SCATZERO 在启动早期清零，没有 ROM image bytes；
     * 没有 NOLOAD 时，如果有用户显式 __attribute__((section(".boot_f.bss")))
     * 的 4 KB 级 BSS 变量，objcopy 会按 LMA=SRAM 在 bin 里填出 SRAM~FLASH
     * 间的 256 MB 空洞，mkhdr 直接报 unsupported binary files。 */
    .boot_f.bss (NOLOAD) : ALIGN(4) {
        . = ALIGN(4);
        PROVIDE(_boot_f_bss_start = .);
        KEEP(* (.boot_f.bss))
        KEEP(* (.boot_f.bss.*))
        *libc.a:libc_a-impure.o(.bss .bss.* .sbss .sbss.* COMMON)
        *libc_nano.a:libc_a-impure.o(.bss .bss.* .sbss .sbss.* COMMON)
        * (.bss)
        * (.sbss .sbss.*)
        *libvenusa_ps_ram_unified.a:*(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(4);
        PROVIDE(_boot_f_bss_end = .);
    } >SRAM AT>SRAM

    /* 4 KB boot_control_store sector mirror。借 WIFI_RAM 避免顶破 CMN_RAM1，
     * NOLOAD：boot_f 入口由 boot_flash_read 重填，不依赖初值。 */
    .boot_f.scratch (NOLOAD) : ALIGN(4) {
        . = ALIGN(4);
        PROVIDE(_boot_f_scratch_start = .);
        KEEP(* (.boot_f.scratch))
        KEEP(* (.boot_f.scratch.*))
        . = ALIGN(4);
        PROVIDE(_boot_f_scratch_end = .);
    } >WIFI_RAM AT>WIFI_RAM
