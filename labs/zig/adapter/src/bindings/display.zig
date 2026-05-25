///! ARCS SDK Display 驱动 FFI 绑定
///! 映射 lisa_display.h
const device = @import("device.zig");

// ════════════════════════════════════════════════════════════════════
// Display 枚举
// ════════════════════════════════════════════════════════════════════

pub const PixelFormat = enum(u32) {
    rgb_888 = 0,
    rgb_565 = 1,
    bgr_565 = 2,
    argb_8888 = 3,
    mono_1 = 4,
};

pub const Orientation = enum(u32) {
    @"0" = 0,
    @"90" = 1,
    @"180" = 2,
    @"270" = 3,
};

// ════════════════════════════════════════════════════════════════════
// Display 结构体
// ════════════════════════════════════════════════════════════════════

pub const Capabilities = extern struct {
    width: u16,
    height: u16,
    pixel_format: PixelFormat,
    orientation: Orientation,
    supported_formats: u32,
};

pub const BufferDesc = extern struct {
    width: u16,
    height: u16,
    pitch: u16,
    buf_size: u32,
};

pub const Rect = extern struct {
    x: u16,
    y: u16,
    width: u16,
    height: u16,
};

// ════════════════════════════════════════════════════════════════════
// Display API 虚表
// ════════════════════════════════════════════════════════════════════

pub const DisplayApi = extern struct {
    get_capabilities: ?*const fn (*device.Device, *Capabilities) callconv(.C) i32,
    write: ?*const fn (*device.Device, u16, u16, *const BufferDesc, ?*const anyopaque) callconv(.C) i32,
    blanking_on: ?*const fn (*device.Device) callconv(.C) i32,
    blanking_off: ?*const fn (*device.Device) callconv(.C) i32,
    set_brightness: ?*const fn (*device.Device, u8) callconv(.C) i32,
    set_orientation: ?*const fn (*device.Device, Orientation) callconv(.C) i32,
    attach_bus: ?*const fn (*device.Device, ?*anyopaque) callconv(.C) i32,
};

// ════════════════════════════════════════════════════════════════════
// 内联辅助
// ════════════════════════════════════════════════════════════════════

pub fn getCapabilities(dev: *device.Device, caps: *Capabilities) i32 {
    const api = getApi(dev) orelse return -1;
    const func = api.get_capabilities orelse return -6;
    return func(dev, caps);
}

pub fn writePixels(dev: *device.Device, x: u16, y: u16, desc: *const BufferDesc, buf: ?*const anyopaque) i32 {
    const api = getApi(dev) orelse return -1;
    const func = api.write orelse return -6;
    return func(dev, x, y, desc, buf);
}

pub fn blankingOn(dev: *device.Device) i32 {
    const api = getApi(dev) orelse return -1;
    const func = api.blanking_on orelse return -6;
    return func(dev);
}

pub fn blankingOff(dev: *device.Device) i32 {
    const api = getApi(dev) orelse return -1;
    const func = api.blanking_off orelse return -6;
    return func(dev);
}

pub fn setBrightness(dev: *device.Device, brightness: u8) i32 {
    const api = getApi(dev) orelse return -1;
    const func = api.set_brightness orelse return -6;
    return func(dev, brightness);
}

pub fn setOrientation(dev: *device.Device, orientation: Orientation) i32 {
    const api = getApi(dev) orelse return -1;
    const func = api.set_orientation orelse return -6;
    return func(dev, orientation);
}

// ── 颜色常量 (RGB565) ───────────────────────────────────────────
pub const Color = struct {
    pub const black: u16 = 0x0000;
    pub const white: u16 = 0xFFFF;
    pub const red: u16 = 0xF800;
    pub const green: u16 = 0x07E0;
    pub const blue: u16 = 0x001F;
    pub const yellow: u16 = 0xFFE0;
    pub const cyan: u16 = 0x07FF;
    pub const magenta: u16 = 0xF81F;

    /// 从 RGB 分量 (0-255) 生成 RGB565 颜色
    pub fn rgb565(r: u8, g: u8, b: u8) u16 {
        return (@as(u16, r >> 3) << 11) | (@as(u16, g >> 2) << 5) | @as(u16, b >> 3);
    }
};

fn getApi(dev: *device.Device) ?*const DisplayApi {
    const ptr = dev.api orelse return null;
    return @ptrCast(@alignCast(ptr));
}
