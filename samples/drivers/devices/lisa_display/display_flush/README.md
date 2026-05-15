# LISA Display 显示屏驱动示例

## 功能说明

演示如何使用 LISA Display 驱动通过 QSPI 总线驱动 `gh_interp` 屏幕，实现全屏颜色填充和 PWM 背光亮度控制。

本示例保持应用层仍然使用一次 `lisa_display_write()` 传入整帧 RGB565 缓冲区，但在 `gh_interp` panel 驱动内部会按协议拆分为：

- 单线发送一次 `VSYNC` marker
- 逐行执行 `HSYNC + 行像素数据`
- marker 走单线，像素走四线
- 每一行都是独立事务：`CS 拉低 -> HSYNC -> 行像素 -> 等待完成 -> CS 拉高`

### 新特性

- **QSPI 总线**：marker/命令使用单线 8-bit PIO，像素数据使用四线 16-bit DMA
- **逐行刷新协议**：屏幕像素数据不再整帧一次发送，而是严格按行发送
- **PWM 背光控制**：通过 PWM 输出实现背光亮度无级调节
- **动态颜色切换**：循环显示红、绿、蓝三种颜色

## 硬件连接

### ARCS EVB 引脚

- **PB5**：LCD CS（片选，GPIO 软件控制）
- **PB3**：QSPI CLK（时钟）
- **PB1**：QSPI IO0
- **PB0**：QSPI IO1
- **PB4**：QSPI IO2
- **PB2**：QSPI IO3
- **PA1**：LCD RST（复位）
- **PA0**：LCD PWM（背光）

## 使用场景

适用于需要验证 `gh_interp` 屏幕 QSPI 刷新链路是否正常的场景，重点展示 Display sample 如何挂接自定义 panel 驱动，以及 panel 驱动如何实现特殊的逐行刷新时序。

## 示例步骤

1. 配置 GPIO 和 QSPI LCD 引脚复用
2. 获取 GPIO、QSPI LCD、PWM、Display 设备
3. 配置 Display 总线参数（QSPI 频率、CS 引脚、背光 PWM）
4. 关联总线配置到 Display 设备
5. 获取显示屏分辨率，分配整帧缓冲区
6. 关闭 blanking，开始显示
7. 循环切换颜色并调整背光亮度
8. panel 驱动内部按 `VSYNC -> 逐行 HSYNC + 像素` 时序发送到屏幕

## 编译

```{eval-rst}
.. include:: /sample_build.rst
```

## 烧录

```{eval-rst}
.. include:: /sample_flash.rst
```

## 预期输出

**终端输出：**

```
Display sample started
Display capabilities: 480 x 272
```

**显示屏效果：**

- 屏幕每秒切换一次颜色（红 -> 绿 -> 蓝 -> 红 ...）
- 背光亮度逐渐增加（0% -> 99% 循环）

## 核心 API

| API | 说明 |
|-----|------|
| `lisa_device_get()` | 获取设备实例（GPIO、QSPI LCD、PWM、Display） |
| `lisa_display_attach_bus()` | 关联总线配置到显示设备 |
| `lisa_display_get_capabilities()` | 获取显示屏分辨率等参数 |
| `lisa_display_blanking_off()` | 关闭 blanking，开始显示 |
| `lisa_display_write()` | 写入整帧缓冲区数据到显示屏 |
| `lisa_display_set_brightness()` | 设置背光亮度（0-100） |

## 关键时序

### 初始化命令

当前 `gh_interp` panel 初始化只发送一条像素格式配置：

```text
02 00 3a 00 55
```

### 刷新时序

- `VSYNC` marker：`de 00 61 00`
- `HSYNC` marker：`de 00 60 00`
- `VSYNC` 为独立事务：`CS 拉低 -> VSYNC -> CS 拉高`
- 每一行为独立事务：`CS 拉低 -> HSYNC -> 行像素 -> 等待 DMA 完成 -> CS 拉高`

## 关键代码

```c
/* 配置 Display 总线 */
lisa_display_config_t display_config = {
    .bus_type = LISA_DISPLAY_BUS_QSPI,
    .bus_config = {
        .qspi = {
            .qspi_dev = lisa_device_get("qspilcd0"),
            .qspi_freq = 50 * 1000 * 1000,
            .cs_gpio = gpiob_dev,
            .cs_pin = LCD_CS_PIN,
        },
    },
    .backlight = {
        .type = LISA_DISPLAY_BACKLIGHT_TYPE_PWM,
        .blacklight_polarity = LISA_DISPLAY_BLACKLIGHT_POLARITY_LOW,
        .config.pwm = {
            .channel = 0,
            .dev = lisa_device_get("pwm0"),
            .freq = 2000,
        },
    },
    .rst_gpio = gpioa_dev,
    .rst_pin = LCD_RST_PIN,
};

/* 关联总线配置 */
lisa_display_attach_bus(display_device, &display_config);

/* 写入帧数据 */
lisa_display_write(display_device, 0, 0, &desc, buffer);
```

## 配置说明

### Kconfig 配置

```kconfig
CONFIG_LISA_DISPLAY_DEVICE=y
CONFIG_LISA_DISPLAY_PANEL_GH_INTERP=y
CONFIG_PANEL_GH_INTERP_WIDTH=480
CONFIG_PANEL_GH_INTERP_HEIGHT=272
CONFIG_PANEL_GH_INTERP_X_OFFSET=0
CONFIG_PANEL_GH_INTERP_Y_OFFSET=0

CONFIG_LISA_DISPLAY_BUS_QSPI=y
CONFIG_LISA_QSPILCD_GPDMA_CH=0
```

### 依赖设备

- **GPIO**：`gpioa`、`gpiob`
- **QSPI LCD**：`qspilcd0`
- **PWM**：`pwm0`

## 注意事项

1. **分辨率配置**：当前示例默认使用 `480x272`，如果 `gh_interp` 实际分辨率不同，需要先修改 `prj.conf`
2. **刷新限制**：当前 `gh_interp` 驱动仅支持全屏刷新，不支持局部区域刷新
3. **方向限制**：当前只支持 `LISA_DISPLAY_ORIENTATION_0`
4. **引脚复用**：示例中重写了 `lisa_gpioa_pinmux()`、`lisa_gpiob_pinmux()`、`lisa_qspi_lcd_pinmux()`，确保 ARCS EVB 上 QSPI 引脚复用正确
5. **内存分配**：帧缓冲区使用 `lisa_mem_alloc()` 从 PSRAM 分配，需确保 `CONFIG_PSRAM_HEAP_SIZE` 足够大
6. **总线时序**：marker 和像素使用不同 lane，且要求每行发送后再释放 CS，不能复用通用整帧发送时序

## 文件说明

- `src/main.c` - 示例主程序
- `prj.conf` - Kconfig 配置
- `README.md` - 示例说明
