/*
 * VenusA boot 启动文件 (跟 arcs/start.S 同构: 极简 _start → boot_f)。
 *
 * Venusa 必需 (arcs 没的):
 *  - clear MSUBM (上电可能 != 0)
 *  - NMI/MTVT/MTVT2/MTVEC + ECLIC mode 显式设置 (ROM 退出后 CSR 残留)
 */

#include "riscv_encoding.h"

#ifndef BOOT_HARTID
#  error "BOOT_HARTID is not defined; expected -DBOOT_HARTID=<0|1> from cmake"
#endif
#if (BOOT_HARTID != 0)
#  error "VenusA boot 跑 AP (BOOT_HARTID=0)"
#endif

.macro DECLARE_INT_HANDLER  INT_HDL_NAME
#if defined(__riscv_xlen) && (__riscv_xlen == 32)
    .word \INT_HDL_NAME
#else
    .dword \INT_HDL_NAME
#endif
.endm

    .section .vtable

    .globl vector_base
    .type vector_base, @object
vector_base:
#ifndef VECTOR_TABLE_REMAPPED
    j _start                                             /* 0: Reset, jump to _start */
    .align LOG_REGBYTES
#else
    DECLARE_INT_HANDLER     irq_default_handler          /* 0: Reserved */
#endif
    /* 67 entries + 1 reserved word = 272 bytes (0x110), header @0x110 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 1 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 2 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 3 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 4 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 5 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 6 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 7 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 8 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 9 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 10 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 11 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 12 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 13 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 14 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 15 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 16 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 17 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 18 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 19 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 20 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 21 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 22 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 23 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 24 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 25 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 26 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 27 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 28 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 29 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 30 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 31 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 32 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 33 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 34 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 35 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 36 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 37 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 38 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 39 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 40 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 41 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 42 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 43 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 44 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 45 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 46 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 47 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 48 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 49 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 50 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 51 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 52 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 53 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 54 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 55 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 56 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 57 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 58 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 59 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 60 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 61 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 62 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 63 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 64 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 65 */
    DECLARE_INT_HANDLER     irq_default_handler          /* 66 */
    .word                   0                            /* 67: reserved */

/* Image header @0x110 */
    .ascii   "Hr"                                        /*   byte(0~1):   header mark */
    .byte    0x01, 0x04                                  /*   byte(2~3):   header version 1.4  */
    .word    0                                           /*   byte(4~7):   image size (mkhdr.sh 填) */
    .word    vector_base                                 /*   byte(8~11):  image vma   */
    .byte    0x01, 0x00, 0x03                            /*   byte(12~14): image version 1.0.1 */
    .byte    0x00                                        /*   byte(15~15): image flags */
    .ascii   "VENUSA", "_APP", "\0\0"                    /*   byte(16~27): image name  */
    .short   0x00                                        /*   byte(28~29): patch_offset*/
    .short   0x00                                        /*   byte(30~31): gpt_offset  */

    .byte    BOOT_HARTID, 0, 0, 0                        /*   byte(32~35): reserved[0] = target hart id */
    .word    0                                           /*   byte(36~39): reserved */
    .word    0                                           /*   byte(40~43): reserved */
    .word    0                                           /*   byte(44~47): reserved */
    .word    0                                           /*   byte(48~51): reserved */
    .word    0                                           /*   byte(52~55): reserved */
    .word    0                                           /*   byte(56~59): reserved */
    .short   0x0                                         /*   byte(60~61): header check sum (mkhdr.sh 填) */
    .short   0x0                                         /*   byte(62~63): vector check sum (mkhdr.sh 填) */


.section .init
.globl _start
.type _start, @function
_start:
    /* Disable Global Interrupt */
    csrc CSR_MSTATUS, MSTATUS_MIE

    /* Clear MSUBM */
    csrwi CSR_MSUBM, 0

    /* Initialize GP and TP */
    .option push
    .option norelax
    la gp, __global_pointer$
    la tp, __tls_base
    .option pop

    /* Set correct sp */
    la sp, __StackTop

    /* NMI / MTVT / MTVT2 / MTVEC + ECLIC mode */
    li t0, MMISC_CTL_NMI_CAUSE_FFF
    csrs CSR_MMISC_CTL, t0

    la t0, vector_base
    csrw CSR_MTVT, t0

    la t0, early_exc_entry
    csrw CSR_MTVT2, t0
    csrs CSR_MTVT2, 0x1

    la t0, early_exc_entry
    csrw CSR_MTVEC, t0

    li t0, 0x3f
    csrc CSR_MTVEC, t0
    csrs CSR_MTVEC, 0x3

    /* Enable FPU */
#if defined(__riscv_flen) && __riscv_flen > 0
    li t0, MSTATUS_FS
    csrc mstatus, t0
    li t0, MSTATUS_FS_INITIAL
    csrs mstatus, t0
#endif

    /* Enable mcycle and minstret counter */
    csrci CSR_MCOUNTINHIBIT, 0x5

    call boot_f

/* Early boot exception entry */
.align 6
.global early_exc_entry
.type early_exc_entry, @function
early_exc_entry:
    wfi
    j early_exc_entry

#ifdef CONFIG_BOOT_SECOND_STAGE
.section .boot_f.ramcode
.align 6
.globl boot_s_early_exc_entry
.type boot_s_early_exc_entry, @function
boot_s_early_exc_entry:
    wfi
    j boot_s_early_exc_entry
.size boot_s_early_exc_entry, . - boot_s_early_exc_entry

.section .boot_f.ramcode
.globl boot_s
.type boot_s, @function
boot_s:
    /* Stage 1 (跟 _start 对齐, MSUBM/gp/tp/sp 重新初始化) */
    csrc CSR_MSTATUS, MSTATUS_MIE
    csrwi CSR_MSUBM, 0

    .option push
    .option norelax
    la gp, __global_pointer$
    la tp, __tls_base
    .option pop

    la sp, __StackTop

    li t0, MMISC_CTL_NMI_CAUSE_FFF
    csrs CSR_MMISC_CTL, t0

    /* runtime IRQ dispatcher 还没就位前, MTVT2/MTVEC 先指 SRAM-local 兜底 */
    la t0, boot_s_early_exc_entry
    csrw CSR_MTVT2, t0
    csrs CSR_MTVT2, 0x1

    la t0, boot_s_early_exc_entry
    csrw CSR_MTVEC, t0

    li t0, 0x3f
    csrc CSR_MTVEC, t0
    csrs CSR_MTVEC, 0x3

    /* Stage 2: FPU + Vector + counter */
#if defined(__riscv_flen) && __riscv_flen > 0
    li t0, MSTATUS_FS
    csrc mstatus, t0
    li t0, MSTATUS_FS_INITIAL
    csrs mstatus, t0
#endif

#if defined(__riscv_vector)
    li t0, MSTATUS_VS
    csrc mstatus, t0
    li t0, MSTATUS_VS_INITIAL
    csrs mstatus, t0
#endif

    csrci CSR_MCOUNTINHIBIT, 0x5

    /* Stage 3: scatload runtime sections */
    call scatload

    /* Stage 4: SoC init (clock/cache/PMP) */
    call SystemInit

    /* PSRAM cache invalidate before scatload_psram populates it */
    li a0, CONFIG_MEM_PSRAM_BASE
    li a1, CONFIG_MEM_PSRAM_SIZE
    call HAL_InvalidateDCache_by_Addr
    fence.i

    /* Stage 5: scatload PSRAM */
    call scatload_psram

    /* Flush DCache for PSRAM text */
    la a0, __psram_text_start
    la a1, __psram_text_end
    sub a1, a1, a0
    call HAL_FlushDCache_by_Addr
    fence.i

    fence.i

    /* Stage 6: switch trap entries to runtime versions */
    la t0, irq_entry
    csrw CSR_MTVT2, t0
    csrs CSR_MTVT2, 0x1

    la t0, exc_entry
    csrw CSR_MTVEC, t0
    li t0, 0x3f
    csrc CSR_MTVEC, t0
    csrs CSR_MTVEC, 0x3

    /* Enable BPU */
    li t0, MMISC_CTL_BPU
    csrs CSR_MMISC_CTL, t0

    /* MSCRATCH for exception unwind before RTOS scheduler */
    la t0, __StackTop
    addi t0, t0, 1024
    csrw CSR_MSCRATCH, t0

    fence.i

    call main
.size boot_s, . - boot_s

#elif defined(CONFIG_BOOT_RECOVERY)
/* boot_s stub: only needed when RECOVERY=y but SECOND_STAGE=n */
.section .init
.globl boot_s
.type boot_s, @function
boot_s:
    wfi
    j boot_s
.size boot_s, . - boot_s
#endif
