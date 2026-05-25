const std = @import("std");

/// ARCS SDK Zig Adapter Build Configuration
/// Targets: RISC-V 32-bit (Nuclei cores, ARCS SoC, rv32imac)
pub fn build(b: *std.Build) void {
    // ── Target Configuration ──────────────────────────────────────────
    // Default: cross-compile to RISC-V 32 for ARCS SoC
    // Override with: zig build -Dtarget=riscv32-freestanding-none
    const target = b.standardTargetOptions(.{
        .default_target = .{
            .cpu_arch = .riscv32,
            .os_tag = .freestanding,
            .abi = .none,
            // Nuclei RISC-V core: rv32imac (Integer, Multiply, Atomic, Compressed)
            // No floating-point: soft-float ABI (ilp32) to match GCC -mabi=ilp32
            .cpu_features_add = std.Target.riscv.featureSet(&.{
                .i,
                .m,
                .a,
                .c,
            }),
            .cpu_features_sub = std.Target.riscv.featureSet(&.{
                .d,
                .f,
            }),
        },
    });

    const optimize = b.standardOptimizeOption(.{});

    // ── SDK Path Configuration ────────────────────────────────────────
    const sdk_root = b.option([]const u8, "sdk-root", "Path to arcs-sdk root") orelse "../..";

    // ── Core Library ──────────────────────────────────────────────────
    const arcs_mod = b.addModule("arcs", .{
        .root_source_file = b.path("src/root.zig"),
        .target = target,
        .optimize = optimize,
    });

    // Add C include paths for @cImport
    const sdk_root_path: std.Build.LazyPath = if (std.fs.path.isAbsolute(sdk_root))
        .{ .cwd_relative = sdk_root }
    else
        b.path(sdk_root);
    const c_include_dirs = [_][]const u8{
        "system/os/inc",
        "system/log",
        "system/init",
        "system/console",
        "system/ringbuf",
        "drivers/lisa_device",
        "drivers/lisa_gpio",
        "drivers/lisa_uart",
        "drivers/lisa_i2c",
        "drivers/lisa_spi",
        "drivers/lisa_adc",
        "drivers/lisa_pwm",
        "drivers/lisa_flash",
        "drivers/lisa_display",
        "drivers/lisa_camera",
        "drivers/lisa_audio",
        "drivers/lisa_i2s",
        "drivers/lisa_rtc",
        "drivers/lisa_sdmmc",
        "drivers/lisa_touch",
        "soc/arcs",
        "soc/common",
        "modules/wifi_manager/include",
        "modules/mac_manager/src",
        "components/lisa_wifi",
        "soc/arcs/hal/chip/arcs/include/net",
        "soc/arcs/hal/chip/arcs/include/wifi",
    };

    for (c_include_dirs) |dir| {
        arcs_mod.addIncludePath(sdk_root_path.path(b, dir));
    }

    // ── Static Library (for linking into ARCS SDK CMake build) ────────
    const lib = b.addStaticLibrary(.{
        .name = "arcs-zig",
        .root_source_file = b.path("src/root.zig"),
        .target = target,
        .optimize = optimize,
    });

    for (c_include_dirs) |dir| {
        lib.addIncludePath(sdk_root_path.path(b, dir));
    }

    b.installArtifact(lib);
}
