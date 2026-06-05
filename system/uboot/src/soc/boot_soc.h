#ifndef BOOT_SOC_H
#define BOOT_SOC_H

#include <stdint.h>

void boot_soc_clock_init(void);

int boot_soc_psram_ctrl_init(void);

void boot_soc_console_uart_pinmux(void);

void boot_soc_start_cp(uint32_t entry);

void boot_soc_reset_route_init(void);

void boot_soc_irq_residue_clear(void);

#endif
