#if CFG_BACK_TRACE
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include "arcs_ap.h"
#include "system_RISCVN300.h"
#include "nmsis_core.h"
#include "log_print.h"

#include "sys_exec.h"
#include "backtrace.h"

#include "FreeRTOS.h"
#include "task.h"

#define rvb_print(fmt, ...)   printf(fmt, ##__VA_ARGS__)
#define rvb_println(fmt, ...) printf(fmt "\n", ##__VA_ARGS__)

#define RVB_CALL_STACK_MAX_DEPTH 16

#if defined(CFG_BACK_TRACE_USE_FP)
struct stackframe {
    uint32_t fp;
    uint32_t ra;
};
#endif

#if !defined(CFG_BACK_TRACE_USE_FP)
extern uint32_t _rom_code_start[];
extern uint32_t _rom_code_end[];
extern uint32_t _rom_code2_start[];
extern uint32_t _rom_code2_end[];
extern uint32_t _ram_code_start[];
extern uint32_t _ram_code_end[];
extern uint32_t _itcm_code_start[] __attribute__((weak));
extern uint32_t _itcm_code_end[] __attribute__((weak));
extern uint32_t __psram_text_start[] __attribute__((weak));
extern uint32_t __psram_text_end[] __attribute__((weak));
/* Some SoC-specific linker scripts use the single-underscore spelling. */
extern uint32_t _psram_text_start[] __attribute__((weak));
extern uint32_t _psram_text_end[] __attribute__((weak));
#endif

#define ADDR_IN_RANGE(addr, start, end) (((addr) >= (start)) && ((addr) <= (end)))

#define ADDR_IN_SRAM(addr)  ADDR_IN_RANGE(addr, 0x20000000, 0x20000000 + (256 + 64 + 384 + 24) * 1024)
#define ADDR_IN_PSRAM(addr) ADDR_IN_RANGE(addr, 0x28000000, 0x28000000 + 16 * 1024 * 1024)

bool backtrace_addr_is_valid(uint32_t addr)
{
    if (ADDR_IN_SRAM(addr)) {
        return true;
    }

    if (ADDR_IN_PSRAM(addr)) {
        return true;
    }

    return false;
}

#if defined(CFG_BACK_TRACE_USE_FP)
static inline bool frame_isvalid(struct stackframe *frame, uint32_t sp_start, uint32_t sp_end)
{
    if ((uint32_t)frame < sp_start || (uint32_t)frame > sp_end) {
        return false;
    }

    if (!backtrace_addr_is_valid((uint32_t)frame)) {
        return false;
    }

    if (!backtrace_addr_is_valid(frame->fp)) {
        return false;
    }

    return true;
}
#endif

#if !defined(CFG_BACK_TRACE_USE_FP)
static bool code_range_contains_span(uint32_t addr, uint32_t end,
                                     const uint32_t *start, const uint32_t *finish)
{
    uint32_t range_start = (uint32_t)start;
    uint32_t range_end = (uint32_t)finish;

    return range_start != 0U && range_end > range_start &&
           addr >= range_start && end <= range_end;
}

static bool code_range_contains(uint32_t addr, size_t size)
{
    uint32_t end = addr + (uint32_t)size;

    if (end < addr) {
        return false;
    }

    return code_range_contains_span(addr, end, _rom_code_start, _rom_code_end) ||
           code_range_contains_span(addr, end, _rom_code2_start, _rom_code2_end) ||
           code_range_contains_span(addr, end, _ram_code_start, _ram_code_end) ||
           code_range_contains_span(addr, end, _itcm_code_start, _itcm_code_end) ||
           code_range_contains_span(addr, end, __psram_text_start, __psram_text_end) ||
           code_range_contains_span(addr, end, _psram_text_start, _psram_text_end);
}

static uint16_t read_code_u16(uint32_t addr)
{
    uint16_t value;

    memcpy(&value, (const void *)addr, sizeof(value));
    return value;
}

static uint32_t read_code_u32(uint32_t addr)
{
    /* RVC permits 32-bit instructions at 2-byte-aligned addresses. */
    return (uint32_t)read_code_u16(addr) |
           ((uint32_t)read_code_u16(addr + sizeof(uint16_t)) << 16);
}

static unsigned call_instruction_length(uint32_t return_addr)
{
    uint32_t instruction;
    uint32_t opcode;
    uint32_t rd;
    uint16_t compressed;
    uint16_t compressed_rs1;

    if ((return_addr & 1U) != 0U || !code_range_contains(return_addr, 1)) {
        return 0;
    }

    /* A normal RISC-V call writes the return address to x1 (ra). */
    if (return_addr >= 4 && code_range_contains(return_addr - 4, sizeof(uint32_t))) {
        instruction = read_code_u32(return_addr - 4);
        opcode = instruction & 0x7fU;
        rd = (instruction >> 7) & 0x1fU;
        if ((instruction & 0x3U) == 0x3U && rd == 1U &&
            (opcode == 0x6fU || opcode == 0x67U)) {
            return 4;
        }
    }

    /* With RVC, C.JAL and C.JALR return to the following halfword. */
    if (return_addr >= 2 && code_range_contains(return_addr - 2, sizeof(uint16_t))) {
        compressed = read_code_u16(return_addr - 2);
        compressed_rs1 = (compressed >> 7) & 0x1fU;
        if (((compressed & 0xf003U) == 0x9002U && compressed_rs1 != 0U &&
             (compressed & 0x7cU) == 0U) ||
            (compressed & 0xe003U) == 0x2001U) {
            return 2;
        }
    }

    return 0;
}
#endif

static void backtrace_print_header(char *line_buf, size_t line_size, int *pos, uint32_t pc)
{
    *pos = snprintf(line_buf, line_size,
                    "riscv64-unknown-elf-addr2line -e build/" PROJECT_EXECUTABLE_NAME " -a %lx ",
                    (unsigned long)pc);
}

static void backtrace_append(char *line_buf, size_t line_size, int *pos, uint32_t pc)
{
    int remain = (int)line_size - *pos;

    if (remain <= 1) {
        rvb_print("%s", line_buf);
        *pos = 0;
        remain = (int)line_size;
    }

    *pos += snprintf(line_buf + *pos, (size_t)remain, "%lx ", (unsigned long)pc);
}

void backtrace_walk(uint32_t pc, uint32_t fp, uint32_t sp, uint32_t sp_start, uint32_t sp_end)
{
    char line_buf[256];
    int pos;

    rvb_println("Possible backtrace:");
    backtrace_print_header(line_buf, sizeof(line_buf), &pos, pc);

#if defined(CFG_BACK_TRACE_USE_FP)
    struct stackframe *frame;

    frame = (struct stackframe *)(fp - 2 * sizeof(uint32_t));

    while (frame_isvalid(frame, sp_start, sp_end)) {
        backtrace_append(line_buf, sizeof(line_buf), &pos, frame->ra - 4);
        frame = (struct stackframe *)(frame->fp - 2 * sizeof(uint32_t));
    }
#else
    uint32_t scan;
    size_t depth = 1;

    (void)fp;

    /* Without FP there is no frame boundary; inspect saved words from SP. */
    scan = sp < sp_start ? sp_start : sp;
    if (scan > UINT32_MAX - (sizeof(uint32_t) - 1U)) {
        scan = sp_end;
    }
    scan = (scan + sizeof(uint32_t) - 1U) & ~(sizeof(uint32_t) - 1U);
    while (depth < RVB_CALL_STACK_MAX_DEPTH && sp_end >= sizeof(uint32_t) &&
           scan <= sp_end - sizeof(uint32_t)) {
        uint32_t return_addr;
        unsigned instruction_length;

        memcpy(&return_addr, (const void *)scan, sizeof(return_addr));
        instruction_length = call_instruction_length(return_addr);
        if (instruction_length != 0U) {
            backtrace_append(line_buf, sizeof(line_buf), &pos, return_addr - instruction_length);
            depth++;
        }
        scan += sizeof(uint32_t);
    }
#endif

    if (pos > 0) {
        rvb_println("%s", line_buf);
    }
}

const char *backtrace_fault_reason(uint32_t exc_code)
{
    static const char *exc_reason_str[] = {
        [CAUSE_MISALIGNED_FETCH] = "Instruction address misaligned",
        [CAUSE_FAULT_FETCH] = "Instruction access fault",
        [CAUSE_ILLEGAL_INSTRUCTION] = "Illegal instruction",
        [CAUSE_BREAKPOINT] = "Breakpoint",
        [CAUSE_MISALIGNED_LOAD] = "Load address misaligned",
        [CAUSE_FAULT_LOAD] = "Load access fault",
        [CAUSE_MISALIGNED_STORE] = "Store/AMO address misaligned",
        [CAUSE_FAULT_STORE] = "Store/AMO access fault",
        [CAUSE_USER_ECALL] = "User ecall",
        [CAUSE_SUPERVISOR_ECALL] = "Supervisor ecall",
        [CAUSE_MACHINE_ECALL] = "Machine ecall",
        [CAUSE_FETCH_PAGE_FAULT] = "Fetch page fault",
        [CAUSE_LOAD_PAGE_FAULT] = "Load page fault",
        [CAUSE_STORE_PAGE_FAULT] = "Store page fault",
        [0x18] = "stack overflow",
        [0x19] = "stack underflow",
    };

    return exc_code >= sizeof(exc_reason_str)/sizeof(exc_reason_str[0]) ? "unknown" : exc_reason_str[exc_code];
}

const char *backtrace_fault_detail(uint32_t exc_code)
{
    const char *mdcause_str[4] = {
        "reserved",
        "pmp",
        "bus",
        "nice"
    };

    uint32_t mdcause = __RV_CSR_READ(CSR_MDCAUSE);

    if (exc_code == 1 || exc_code == 5 || exc_code == 7) {
        return mdcause_str[mdcause];
    }

    return "unknown";
}

enum {
    NORMAL_MODE = 0,
    INTERRUPT_MODE,
    EXCE_MODE,
    NMI_MODE,
};

static void task_backtrace(TaskHandle_t th, uint32_t pc, uint32_t sp, uint32_t fp)
{
    TaskStatus_t task_status = {0};
    vTaskGetInfo(th, &task_status, pdFALSE, eInvalid);

    rvb_println("Fault on task: %p(%s), stack:0x%08lx-0x%08lx, sp:0x%08lx\n", th, task_status.pcTaskName,
                (unsigned long)task_status.pxStackBase, (unsigned long)task_status.pxEndOfStack, (unsigned long)sp);
    if (sp < (uint32_t)task_status.pxStackBase || sp > (uint32_t)task_status.pxEndOfStack) {
        rvb_println("Stack overflow\n");
    } else {
        rvb_println("Stack dump on task: %p(%s)", th, task_status.pcTaskName);
        backtrace_stack_dump((uint32_t *)sp, ((uint32_t)task_status.pxEndOfStack - sp) / sizeof(uint32_t));
    }

    backtrace_walk(pc, fp, sp, (uint32_t)task_status.pxStackBase, (uint32_t)task_status.pxEndOfStack);
    rvb_println("backtrace end");
}

void rv_backtrace_fault(uint32_t sp, struct exec_frame *frame, uint32_t mstatus, uint32_t mstratch)
{
    (void)mstratch;

    const char *sub_mode_str[] = {
        "normal",
        "interrupt",
        "exception",
        "nmi",
    };

    extern uint32_t _sstack[], _estack[];
    uint8_t trap_before = (frame->msubm & MSUBM_PTYP) >> 8;
    uint32_t exc_code = frame->mcause & 0x1F;

    if (trap_before == INTERRUPT_MODE || trap_before == NMI_MODE) {
        sp = frame->sp;
        sp += sizeof(struct EXC_Frame);
    } else if (trap_before == EXCE_MODE) {
        sp = frame->sp;
        sp += sizeof(struct exec_frame);
    } else if (trap_before == NORMAL_MODE) {
        if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
            /* nothing */
        } else {
            sp = frame->sp;
        }
    }

    rvb_println("*****************************************************");
    rvb_println("Exception reason: %ld(%s), detail: %s", (unsigned long)exc_code,
                backtrace_fault_reason(exc_code), backtrace_fault_detail(exc_code));

    rvb_println("interrupt stack: %lx~%lx, sp: %lx", (unsigned long)_sstack, (unsigned long)_estack, (unsigned long)sp);

    rvb_println("Fault on mode: %d(%s)", trap_before, sub_mode_str[trap_before]);

    if (trap_before == NORMAL_MODE) {
        if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
            task_backtrace(xTaskGetCurrentTaskHandle(), frame->epc, frame->sp, frame->fp);
            goto task_info_show;
        }
    }

    if (sp < (uint32_t)_sstack || sp > (uint32_t)_estack) {
        rvb_println("Stack overflow\n");
    } else {
        rvb_println("Stack dump on interrupt stack");
        backtrace_stack_dump((uint32_t *)sp, ((uint32_t)_estack - sp) / sizeof(uint32_t));
    }

    backtrace_walk(frame->epc, frame->fp, sp, (uint32_t)_sstack, (uint32_t)_estack);

task_info_show:
    rvb_println("\n\n");
    if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED) {
        backtrace_show_heap_info();
        backtrace_show_tasks_info();
    } else {
        rvb_println("Rtos is not started");
    }
}
#endif
