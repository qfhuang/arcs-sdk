    /* SEGGER RTT 控制块与环形缓冲区。
     *
     * 单独成段（而不是落在 .bss）有两个原因：
     *   1. 地址可预期——放在 .data 之后的 SRAM 低地址，J-Link 扫描
     *      控制块（"SEGGER RTT" 魔数）时能落在设备描述声明的
     *      WorkRAM 窗口内；
     *   2. 便于从 map 文件直接读出 _SEGGER_RTT 与缓冲区地址，在探针
     *      扫描不到时用 GDB Server + "x/" 直接读内存取日志。
     *      注意 JLinkRTTLogger 不可用于本平台：该工具不支持 cJTAG
     *      （-If cJTAG 报 "Could not parse target interface"），
     *      读 RTT 请用 GDB Server + JLinkRTTClient，详见
     *      docs/zh/build_and_debug/gdb.rst 的 RTT 日志一节。
     *
     * NOLOAD + 启动阶段 SCATZERO 清零，语义与 .bss 一致，但不占 flash。
     */
    .segger_rtt (NOLOAD) : ALIGN(4)
    {
        . = ALIGN(4);
        PROVIDE(__segger_rtt_start = .);
        KEEP(*(.segger_rtt .segger_rtt.*))
        . = ALIGN(4);
        PROVIDE(__segger_rtt_end = .);
    } >RAM AT>RAM
