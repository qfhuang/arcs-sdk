# Zig Blinky 示例

## 功能说明

该示例演示如何在 Zig 中通过 `arcs.Gpio` 打开设备、配置输出引脚并周期性翻转板载 LED。它是一个典型的“设备 HAL + 定时休眠”入门示例，适合快速理解 Zig 侧如何访问 ARCS SDK 的 GPIO 设备框架。

## 硬件连接

该示例使用 `gpiob` 设备，不同板型的 LED 引脚和有效电平如下：

| 板型 | LED | GPIO | 有效电平 |
|------|-----|------|----------|
| `arcs_evb` | 板载 LED | PAD_B[9] / GPIOB 9 | 高电平 |
| `venusa_rd_evb` | D134 RGB LED 红色通道 (PA14_LEDR) | TF_D1 / SDIO_DAT1 / GPIOB 13 | 低电平 |

`venusa_rd_evb` 需用跳帽短接 J47 5-6，将 PA14_LEDR 连到 TF_D1。RGB LED 与
TF_D1/TF_D2/TF_D3 共用信号，运行示例前应拔出 TF 卡，且不能同时启用 SDMMC。

## 示例步骤

1. 初始化 Zig 日志系统
2. 打开 `gpiob` 设备
3. 按板型选择 LED 引脚和初始熄灯电平
4. 循环调用 `toggle()` 翻转 LED
5. 通过 `arcs.sleep(500)` 控制闪烁节奏
6. 输出结束日志并返回

## 编译

```{eval-rst}
.. include:: /sample_build.rst
```

建议将示例路径替换为：

```bash
./build.sh -C -S samples/libraries/zig/blinky -DBOARD=arcs_evb
```

## 烧录

```{eval-rst}
.. include:: /sample_flash.rst
```

## 预期输出

串口中可看到类似日志：

```text
=== Zig Blinky Demo ===
Calling zig_blinky_main()...
Blinky starting — opening gpiob...
gpiob opened successfully
LED pin 13 configured as active-low output
LED ON  (toggle #0)
LED OFF (toggle #1)
...
Blinky done — 20 toggles completed
=== Zig Blinky PASSED ===
```

上述引脚日志为 `venusa_rd_evb` 输出；`arcs_evb` 会显示引脚 9 和
`active-high`。同时对应板载 LED 会持续闪烁约 10 秒。

在 CI 真机验证中，样例通过条件以串口出现 `Blinky done` 为准，而不是依赖人工观察 LED 现象。
该行由 Zig 侧直接同步输出，紧随其后的 `=== Zig Blinky PASSED ===` 由 C 侧异步日志打印，
是样例运行的最后一行，不适合作为 CI 判定标志。

## 核心 API

| API | 说明 |
|-----|------|
| `arcs.Gpio.open()` | 打开 GPIO 设备 |
| `gpio.configOutput()` | 配置输出引脚 |
| `gpio.toggle()` | 翻转输出电平 |
| `arcs.sleep()` | 毫秒级休眠 |

## 关键代码

```zig
var gpio = arcs.Gpio.open("gpiob") catch return -2;

const is_active_low = active_low != 0;
gpio.configOutput(led_pin, .{ .init_high = is_active_low }) catch return -3;

var count: u32 = 0;
while (count < 20) : (count += 1) {
    gpio.toggle(led_pin) catch return -4;
    arcs.sleep(500);
}
```

## 注意事项

- **引脚共用**: VenusA 的 RGB LED 与 TF/SDMMC 共用 SDIO 信号，两者不能同时使用
- **电平极性**: Arcs LED 高电平点亮，VenusA RGB LED 低电平点亮
- **覆盖范围**: 示例主要验证 Zig GPIO HAL 的基础可用性，不覆盖输入、中断等高级模式
