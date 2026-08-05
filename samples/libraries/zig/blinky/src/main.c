/* Zig on ARCS SDK - Blinky Demo
 *
 * 验证 Zig 代码可以通过设备框架操控 GPIO 硬件。
 * C 端作为入口, 调用 Zig 导出的 blinky 函数。
 */

#define LOG_TAG "zig_blinky"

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

/* Zig 导出的函数 */
extern int zig_blinky_main(uint32_t led_pin, uint32_t active_low);

int main(int argc, char **argv)
{
    LOGI("=== Zig Blinky Demo ===");
    LOGI("Calling zig_blinky_main()...");

    int ret = zig_blinky_main(SAMPLE_LED_PIN, SAMPLE_LED_ACTIVE_LOW);

    if (ret == 0) {
        LOGI("Zig blinky returned successfully (ret=%d)", ret);
        LOGI("=== Zig Blinky PASSED ===");
    } else {
        LOGE("Zig blinky failed (ret=%d)", ret);
        LOGE("=== Zig Blinky FAILED ===");
    }

    return 0;
}
