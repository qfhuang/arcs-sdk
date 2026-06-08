#ifndef __BOOT_STAGE_GATE_H__
#define __BOOT_STAGE_GATE_H__

#include <stdbool.h>
#include <stdint.h>

bool boot_stage_gate_should_enter_second_stage(uint32_t *boot_info_raw, bool persistent_recovery);

#endif /* __BOOT_STAGE_GATE_H__ */
