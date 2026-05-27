///! Zig Binding Struct Size Verification sample for ARCS SDK
///! Validates that Zig struct layouts match their C counterparts at runtime.

const arcs = @import("arcs");

const c_device = arcs.c.device;
const c_gpio = arcs.c.gpio;
const c_audio = arcs.c.audio;
const c_uart = arcs.c.uart;
const c_i2c = arcs.c.i2c;
const c_spi = arcs.c.spi;
const c_adc = arcs.c.adc;
const c_pwm = arcs.c.pwm;
const c_flash = arcs.c.flash;
const c_display = arcs.c.display;
const c_rtc = arcs.c.rtc;

// 用函数返回 sizeof (避免 export var 静态初始化问题)
export fn zig_get_sizeof(id: u32) callconv(.C) u32 {
    return switch (id) {
        0 => @sizeOf(c_device.Device),
        1 => @sizeOf(c_device.DeviceStats),
        2 => @sizeOf(c_gpio.GpioApi),
        3 => @sizeOf(c_audio.AudioFormat),
        4 => @sizeOf(c_audio.AudioGain),
        5 => @sizeOf(c_audio.AudioEvent),
        6 => @sizeOf(c_audio.RecordConfig),
        7 => @sizeOf(c_audio.PlayConfig),
        8 => @sizeOf(c_audio.AudioApi),
        9 => @sizeOf(c_uart.Config),
        10 => @sizeOf(c_uart.UartApi),
        11 => @sizeOf(c_i2c.I2cMsg),
        12 => @sizeOf(c_i2c.I2cApi),
        13 => @sizeOf(c_spi.SpiConfig),
        14 => @sizeOf(c_spi.SpiApi),
        15 => @sizeOf(c_adc.AdcApi),
        16 => @sizeOf(c_pwm.PwmApi),
        17 => @sizeOf(c_flash.FlashParameters),
        18 => @sizeOf(c_flash.FlashApi),
        19 => @sizeOf(c_display.Capabilities),
        20 => @sizeOf(c_display.BufferDesc),
        21 => @sizeOf(c_display.DisplayApi),
        22 => @sizeOf(c_rtc.RtcTime),
        23 => @sizeOf(c_rtc.RtcApi),
        else => 0,
    };
}

export fn zig_check_size(name: [*:0]const u8, c_sz: u32, zig_sz: u32) callconv(.C) i32 {
    if (c_sz == zig_sz) {
        arcs.log.info("[PASS] {s}: c={d} zig={d}", .{ name, c_sz, zig_sz });
        return 0;
    } else {
        arcs.log.err("[FAIL] {s}: c={d} zig={d}", .{ name, c_sz, zig_sz });
        return 1;
    }
}

export fn zig_binding_test_start() callconv(.C) i32 {
    arcs.log.init() catch return -1;
    arcs.log.info("=== Zig Binding Struct Verification ===", .{});
    return 0;
}

export fn zig_binding_test_end(fails: i32) callconv(.C) i32 {
    if (fails == 0) {
        arcs.log.info("=== ALL 24 BINDING TESTS PASSED ===", .{});
    } else {
        arcs.log.err("=== {d}/24 BINDING TESTS FAILED ===", .{fails});
    }
    return fails;
}
