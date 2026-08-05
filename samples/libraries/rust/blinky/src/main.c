/*
 * Copyright (c) 2026, LISTENAI
 * SPDX-License-Identifier: Apache-2.0
 *
 * Rust Blinky on ARCS SDK.
 *
 * C is the real entry; it delegates the demo body to a Rust extern "C"
 * function defined in src/lib.rs via the arcs::entry! macro.
 */
#define LOG_TAG "rust_blinky"
#include <lisa_log.h>

#include <stdint.h>

#if defined(CONFIG_BOARD_VENUSA_RD_EVB)
#include "IOMuxManager.h"
#endif

#if defined(CONFIG_BOARD_ARCS_EVB)
#define SAMPLE_LED_PIN        9U
#define SAMPLE_LED_ACTIVE_LOW 0U
#elif defined(CONFIG_BOARD_VENUSA_RD_EVB)
#define SAMPLE_LED_PIN        13U
#define SAMPLE_LED_ACTIVE_LOW 1U

/* J47 5-6 routes TF_D1/GPIOB13 to the D134 red channel (PA14_LEDR). */
void lisa_gpiob_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, 3U,
                              CSK_IOMUX_FUNC_ALTER1);
}
#else
#error "This sample supports arcs_evb and venusa_rd_evb only"
#endif

extern int rust_blinky_main(void);

uint32_t rust_blinky_board_led_pin(void)
{
    return SAMPLE_LED_PIN;
}

uint32_t rust_blinky_board_led_active_low(void)
{
    return SAMPLE_LED_ACTIVE_LOW;
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;

    LOGI("=== Rust Blinky Starting ===");
    int ret = rust_blinky_main();
    if (ret != 0) {
        LOGE("rust_blinky_main returned %d", ret);
    }
    return 0;
}
