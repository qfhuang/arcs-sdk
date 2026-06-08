#include "boot_stage_gate.h"

#include "boot_config.h"

static void boot_stage_gate_note_persistent_recovery(uint32_t *boot_info_raw)
{
    union {
        struct boot_info info;
        uint32_t raw;
    } bits = {0};

    if (boot_info_raw == NULL) {
        return;
    }

    bits.raw = *boot_info_raw;
    if (bits.info.recover_reason == RECOVER_REASON_NONE) {
        bits.info.recover_reason = RECOVER_REASON_HARD_REQ;
        *boot_info_raw = bits.raw;
    }
}

static void boot_stage_gate_note_transient_recovery(uint32_t *boot_info_raw)
{
    union {
        struct boot_info info;
        uint32_t raw;
    } bits = {0};

    if (boot_info_raw == NULL) {
        return;
    }

    bits.raw = *boot_info_raw;
    if (bits.info.recover_reason != RECOVER_REASON_NONE) {
        return;
    }

    if (bits.info.boot_wdt != 0u) {
        bits.info.recover_reason = RECOVER_REASON_BOOT_WDT_TIMEOUT;
        *boot_info_raw = bits.raw;
        return;
    }

    if (bits.info.handshake_timeout != 0u) {
        bits.info.recover_reason = RECOVER_REASON_AP_WDT_TIMEOUT;
        *boot_info_raw = bits.raw;
    }
}

bool boot_stage_gate_should_enter_second_stage(uint32_t *boot_info_raw, bool persistent_recovery)
{
    union {
        struct boot_info info;
        uint32_t raw;
    } bits = {0};

    if (boot_info_raw != NULL) {
        bits.raw = *boot_info_raw;

        if (bits.info.req != 0u) {
            boot_stage_gate_note_transient_recovery(boot_info_raw);
            bits.raw = *boot_info_raw;
            bits.info.req = 0u;
            *boot_info_raw = bits.raw;
            return true;
        }

        if (bits.info.ota_pending != 0u) {
            return true;
        }
    }

    if (!persistent_recovery) {
        return false;
    }

    boot_stage_gate_note_persistent_recovery(boot_info_raw);
    return true;
}
