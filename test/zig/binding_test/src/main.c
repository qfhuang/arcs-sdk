/* Zig Bindings Struct Layout Verification Test */

#define LOG_TAG "bind_test"

#include <lisa_log.h>
#include <stddef.h>
#include <stdint.h>

#include "lisa_device.h"
#include "lisa_gpio.h"
#include "lisa_uart.h"
#include "lisa_i2c.h"
#include "lisa_spi.h"
#include "lisa_adc.h"
#include "lisa_pwm.h"
#include "lisa_flash.h"
#include "lisa_display.h"
#include "lisa_audio.h"
#include "lisa_rtc.h"

extern int zig_check_size(const char *name, uint32_t c_size, uint32_t zig_size);
extern int zig_binding_test_start(void);
extern int zig_binding_test_end(int fails);
extern uint32_t zig_get_sizeof(uint32_t id);

int main(int argc, char **argv)
{
    int fails = 0;

    fails += zig_binding_test_start();

    /* 每个 CHECK: C sizeof vs Zig sizeof (通过 id 查询) */
    #define CHECK(id, name, type) \
        fails += zig_check_size(name, (uint32_t)sizeof(type), zig_get_sizeof(id))

    CHECK(0,  "Device",          lisa_device_t);
    CHECK(1,  "DeviceStats",     lisa_device_stats_t);
    CHECK(2,  "GpioApi",         lisa_gpio_api_t);
    CHECK(3,  "AudioFormat",     lisa_audio_format_t);
    CHECK(4,  "AudioGain",       lisa_audio_gain_t);
    CHECK(5,  "AudioEvent",      lisa_audio_event_t);
    CHECK(6,  "AudioRecordCfg",  lisa_audio_record_config_t);
    CHECK(7,  "AudioPlayCfg",    lisa_audio_play_config_t);
    CHECK(8,  "AudioApi",        lisa_audio_api_t);
    CHECK(9,  "UartConfig",      lisa_uart_config_t);
    CHECK(10, "UartApi",         lisa_uart_api_t);
    CHECK(11, "I2cMsg",          lisa_i2c_msg_t);
    CHECK(12, "I2cApi",          lisa_i2c_api_t);
    CHECK(13, "SpiConfig",       lisa_spi_config_t);
    CHECK(14, "SpiApi",          lisa_spi_api_t);
    CHECK(15, "AdcApi",          lisa_adc_api_t);
    CHECK(16, "PwmApi",          lisa_pwm_api_t);
    CHECK(17, "FlashParams",     lisa_flash_parameters_t);
    CHECK(18, "FlashApi",        lisa_flash_api_t);
    CHECK(19, "DisplayCaps",     lisa_display_capabilities_t);
    CHECK(20, "DisplayBufDesc",  lisa_display_buffer_desc_t);
    CHECK(21, "DisplayApi",      lisa_display_api_t);
    CHECK(22, "RtcTime",         lisa_rtc_time_t);
    CHECK(23, "RtcApi",          lisa_rtc_api_t);

    return zig_binding_test_end(fails);
}
