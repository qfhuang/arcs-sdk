# VenusA RD EVB 开发板

## 板型概述

VenusA RD EVB 是基于 CSK7004J8U 的参考设计评估板。

**板型标识：** `venusa_rd_evb`

> **重要：** 该板为 QFN64 封装，可用 IO 少于外设需求，存在**大量引脚共用、跳线选择和总线共享**。移植前请务必先阅读 [引脚共用与冲突](#引脚共用与冲突) 一节，未确认跳线状态直接跑 sample 可能导致外设不工作或互相干扰。

## 板型外观

![VenusA RD EVB 评估板](../../../assets/venusa_rd_evb_board.png)
*VenusA RD EVB 评估板外观图（标注序号说明见下表）*

## 硬件接口说明

下表说明开发板上的各个接口、连接器和跳线，序号对应上图标注：

| 序号 | 位号 | 接口/组件 | 说明 |
|------|------|----------|------|
| 1 | CN3 | 屏幕 RGB 接口 | 40PIN FPC 连接器，24bit RGB 接口，实际按 RGB565 接线（低位接地）；含背光和 SPI 配置口 |
| 2 | CN2 | 摄像头 DVP 接口 | 22PIN FPC 连接器，板载 GC032A，兼容 GC0328 设计 |
| 3 | J53 | 功能选择跳线 | 2×3 跳线，PA00 三选一：PA_EN / 摄像头 PWDN / LCD_RST |
| 4 | TF2 | 触摸接口 | 6PIN FPC 连接器（J-FPC-6P），I2C 触摸（VCC/GND/SCL/SDA/INT/RST） |
| 5 | H6 / H7 / H9 | 焊接跳线 | 0Ω 焊桥，分别用于 PA01↔TP_INT、PA30 DVP_D10↔RGB_DE、SDIO_DAT2↔IR |
| 6 | J49 / J50 | I/O扩展排针 | 2×30 排针，引出 PA14~PA31、PB00~PB03、DVP_PWDN 及电源（每根线带 TVS） |
| 6 | J51 / J52 | I/O扩展排针 | 2×30 排针，引出 PA00~PA13、SDIO 六根线、UART0、BOOT、RST 及电源（每根线带 TVS） |
| 7 | TF1 | TF卡槽 | MicroSD 卡座（TF-W11-S1S1-2100A），SDIO 4bit |
| 8 | J17 | 通道1切换开关 | 选择 MIC1 通道输入源：真实 MIC1 或喇叭硬回采（AEC） |
| 9 | K3 / K4 / K5 | ADC按键 | 三颗 ADC 按键，共用 PB02 电阻梯（K3 串 100R、K4 串 10K、K5 串 5.1K，PB02 经 10K 上拉到 DC3V3） |
| 10 | H2 | 扬声器接口 | PH-2P 插座，ANT8110S D 类功放输出，~2.5W@4Ω，输出串 10uH LC 滤波 |
| 11 | — | 电源开关 | 主电源开关，丝印 POW，控制整板 5V 输入 |
| 12 | J46 | USB 接口 | Type-C 16PIN，提供供电（5V_IN）；经 CH343P 转串口，提供日志输出和固件烧录 |
| 13 | K1 | BOOT按键 | 拉低 PB5 后上电、或按复位后松开 PB5，进入 BOOT 烧录模式 |
| 14 | K2 | RST按键 | Reset 按键，短按复位 |
| 15 | U8 / U21 | 麦克风 | 两颗 MSM42A2718H9R MEMS 硅麦（MIC0 / MIC1），兼容驻极体 MIC |
| 16 | J47 | LED选择跳线 | 2×3 跳线，RGB LED 三通道分别接到 TF_D1 / TF_D2 / TF_D3 |
| 17 | D134 | RGB LED | 三色可编程 LED，经 J47 由 TF 数据线驱动（见 [引脚共用与冲突](#引脚共用与冲突)） |

## 硬件特性

### 主要参数

- **芯片平台**：CSK7004J8U（VenusA 系列，QFN64，SIP PSRAM + SIP Flash）
- **主时钟**：24MHz 无源晶振（Y1，12pF / 10ppm）
- **适用场景**：RGB 屏显示、DVP 图像采集、双麦语音方案的产品原型开发

### 电源

| 电源域 | 电压 | 来源 | 说明 |
|--------|------|------|------|
| 5V_IN / VBUS | 5V | Type-C（经 SS24 防反灌 + OVP） | 系统输入 |
| VIN | — | ETA7014 降压 | 一级电源 |
| DC3V3 | 3.3V | PWR-3V3 | 芯片 VCC（要求 2.7V~3.6V）、外设主电源 |
| VDD_IO2 | 1.8V | U25 SWITCH | IO 电源域 2 |
| VDD_CORE | 0.9V | U25 SWITCH | 内核电源 |
| AVDD_AUD | 2.2V~2.7V | 芯片内部输出 | 音频模拟域，外接 2.2uF 到 VMID |

### 外设支持

#### 串口通信（UART）

| 串口 | 引脚 | 功能 | 功能码 | 说明 |
|------|------|------|--------|------|
| UART0 | PAD_B[4] | RX0_LOAD | 2 | 主串口 RX，经 CH343P 到 Type-C（日志 + 烧录） |
| UART0 | PAD_B[5] | TX0_LOAD | 2 | 主串口 TX，经 CH343P 到 Type-C（日志 + 烧录）；同时是 BOOT 按键 K1 的引脚 |

#### I2C 总线

| 总线 | 引脚 | 功能 | 功能码 | 说明 |
|------|------|------|--------|------|
| I2C1 | PAD_B[0] | SCL | 8 | 摄像头 SCCB + 触摸屏共用，板上 2.2K 上拉到 VDD3V |
| I2C1 | PAD_B[1] | SDA | 8 | 摄像头 SCCB + 触摸屏共用，板上 2.2K 上拉到 VDD3V |

> 板载 `pinmux.c` 当前把 SCL 配到 `PAD_B[2]`，与原理图不符，详见 [已知问题](#已知问题)。

#### DVP（数字视频接口）

| 信号 | 引脚 | 芯片功能 | 功能码 | CN2 引脚 |
|------|------|----------|--------|----------|
| HSYNC | PAD_A[21] | vic_h_sync | 13 | 7 |
| VSYNC | PAD_A[22] | vic_v_sync | 13 | 6 |
| PCLK | PAD_A[23] | vic_pixel_clk | 13 | 9 |
| MCLK | PAD_B[3] | vic_clk_out | 13 | 11 |
| D4~D11 | PAD_A[24-31] | vic_pixel_data4~11 | 13 | 20~13（传感器 D2~D9） |
| PWDN | — | — | — | 4，由 J53 从 PA00 选择，或经 R822/R45 分压 |
| RST | — | — | — | 5，与 PWDN 网络共用（R847 默认 NC） |

传感器为 8bit 输出，接到芯片 DVP 的高 8 位（D4~D11）。

#### RGB LCD（并行显示接口）

RGB 相关引脚统一使用**功能码 21**：

| 信号 | 引脚 | 芯片功能 | CN3 引脚 |
|------|------|----------|----------|
| PCLK | PAD_A[2] | clk_rgb_out | 30 |
| R7~R3 | PAD_A[3-7] | dr7~dr3 | 12~8 |
| G7~G2 | PAD_A[8-13] | dg7~dg2 | 20~15 |
| B7~B3 | PAD_A[14-18] | db7~db3 | 28~24 |
| HSYNC | PAD_A[19] | hsync | 32 |
| VSYNC | PAD_A[20] | vsync | 33 |
| DE | PAD_A[30] | de | 34（需短接 H7） |

- CN3 是 24bit RGB 连接器，实际按 **RGB565** 接线：R0~R2 / G0~G1 / B0~B2 共 8 根低位直接接地。
- 屏初始化 SPI（CN3-38 CS / 39 SCL / 40 SDI）由 **SDIO_DAT3 / SDIO_CLK / SDIO_CMD** 驱动，与 TF 卡共用，见 [引脚共用与冲突](#引脚共用与冲突)。
- LCD_RST 接 CN3-37，经 10K 上拉到 DC3V3，由 J53 从 PA00 选择。
- 背光 LEDK / LEDA（CN3-1 / CN3-2）经 22R 直接接地和 DC3V3，**没有 PWM 调光通道**。

#### SDIO

| 接口 | 引脚 | 引脚数量 | 功能码 | 说明 |
|------|------|----------|--------|------|
| SDIO | PAD_SDIO[0-5] | 6 | 0 | TF 卡 4bit 接口，六根线各串 22R，均带 10K 上拉 |

SDIO PAD 复用为 GPIO 时（功能码 1）对应 `"gpiob"` 设备的逻辑引脚：

| SDIO 引脚 | `PAD_SDIO` 索引 | GPIOB 逻辑引脚 |
|-----------|-----------------|----------------|
| SDIO_CLK | 0 | GPIOB 10 |
| SDIO_CMD | 1 | GPIOB 11 |
| SDIO_DAT0 | 2 | GPIOB 12 |
| SDIO_DAT1 | 3 | GPIOB 13 |
| SDIO_DAT2 | 4 | GPIOB 14 |
| SDIO_DAT3 | 5 | GPIOB 15 |

#### ADC（模数转换）

| 功能 | 通道引脚 | 功能码 | 说明 |
|------|----------|--------|------|
| ADC 按键 | PAD_B[2] | 4（AON `ana_gpiob_02`） | K3/K4/K5 三键电阻梯，AON 域 |

#### 音频

| 功能 | 芯片引脚 | 说明 |
|------|----------|------|
| MIC0 | MIC0_P / MIC0_N | MEMS 硅麦 U8，差分输入 |
| MIC1 | MIC1_P / MIC1_N | MEMS 硅麦 U21，或经 J17 切换为喇叭硬回采（SPK_AEC_P/N） |
| 喇叭 | LIN_OUTP / LIN_OUTN | 差分输出到 ANT8110S 功放 |
| PA_EN | PAD_A[0] | 功放使能，功能码 1（GPIO），需 J53 1-2 |

> 原理图备注：音频进线 LAYOUT 需走差分并包地。

#### PWM（脉宽调制）

板上没有固定分配的 PWM 外设电路。GPT PWM 可通过功能码 11 输出到任意 PAD_A 引脚，例如 `PAD_A[14]` = `gpt_pwm_0`（PWM0 逻辑通道 0），可从 J49/J50 排针观测。

#### GPIO / 按键

| 引脚组 | 引脚 | 功能名称 | 功能码 | 说明 |
|--------|------|----------|--------|------|
| GPIO_A | PAD_A[0] | PA_EN | 1 | 功放使能（需 J53 1-2） |
| GPIO_A | PAD_A[1] | TP_INT | 0 | 触摸中断（需 H6） |
| GPIO_B | PAD_B[2] | ADC_KEY | 4 | ADC 按键（模拟） |
| GPIO_B | PAD_B[5] | BOOT | 2/0 | BOOT 按键 K1，与 UART0 TX 同脚 |

## 引脚共用与冲突

这是本板与 `arcs_evb` / `arcs_mini` 最大的差别：**IO 数量不足以让所有外设同时独占引脚**，因此原理图上大量使用跳线选择、总线共享和引脚多功能复用。使用前必须确认板上跳线的实际状态。

### 一、硬件跳线选择（物理互斥，需跳帽或改焊）

#### J53 —— PA00 三选一

J53 是 2×3 排针，**2/4/6 脚在板内并联到 PA00（原理图网络 `PA00_SWDCLK`，芯片 Function 0 为 cJTAG TCK）**，1/3/5 脚分别是三个不同外设：

| 短接 | PA00 的用途 | 影响 |
|------|-------------|------|
| 1-2 | PA_EN（功放使能） | 喇叭可用；摄像头 PWDN、LCD_RST 失去软件控制 |
| 3-4 | 摄像头 PWDN | 摄像头可软件休眠/唤醒；功放常态、屏无法复位 |
| 5-6 | LCD_RST（屏复位） | 屏可软件复位；功放常态、摄像头无法休眠 |

- 三者**不能同时短接**，否则多个外设并在同一根 IO 上互相干扰。
- PA00 的复位默认功能（Function 0）是 **cJTAG TCK**（原理图网络名写作 `PA00_SWDCLK`）。一旦被复用成 PA_EN / PWDN / LCD_RST，**cJTAG 调试口即失效**，J-Link 会掉线。
- SDK 当前 `lisa_gpioa_pinmux()` 把 `PA_EN_PIN`（PAD_A[0]）配成 GPIO，即默认假设 **J53 1-2 短接**。需要调试时在应用侧重写该弱函数，见 [cJTAG 调试与引脚占用](#cjtag-调试与引脚占用)。

#### H6 —— PA01 ↔ TP_INT

焊桥，短接后触摸中断经 22R 接到 PA01。PA01 的 Function 0 是 **cJTAG TMS**（原理图网络名写作 `PA01_SWDIO`），两者共线：调试时触摸中断不可用，反之亦然。

#### H7 —— PA30：DVP_D10 与 RGB_DE

- PA30 直连 CN2（摄像头 D8）。
- 短接 H7 后，PA30 **同时**接到 CN3-34（屏 DE）。
- 因此 RGB 屏（DE 模式）与 DVP 摄像头只能分时使用；若屏可工作在不需要 DE 的模式，可断开 H7 把 PA30 专供摄像头。

#### H9 —— SDIO_DAT2 ↔ IR

焊桥，短接后红外信号接到 SDIO_DAT2，与 TF 卡 4bit 模式冲突。

#### J47 —— RGB LED 由 TF 数据线驱动

D134 三色 LED 的三个通道**不接 PA14/PA15/PA16**（那三根脚已被 RGB 屏的 B7/B6/B5 占用），而是经 J47 接到 TF 数据线：

| 16 | J47 | LED 通道 | 驱动引脚 |
|-----|----------|----------|
| 1-2 | 蓝（LEDB） | TF_D2 / SDIO_DAT2 / GPIOB 14 |
| 3-4 | 绿（LEDG） | TF_D3 / SDIO_DAT3 / GPIOB 15 |
| 5-6 | 红（LEDR） | TF_D1 / SDIO_DAT1 / GPIOB 13 |

> 网络名仍沿用 `PA14_LEDR` / `PA15_LEDG` / `PA16_LEDB`，是从云台板继承的历史命名，**不代表实际连到 PA14/15/16**，不要照字面理解。
>
> 点亮 LED 需要短接对应跳线，并且此时该根 TF 数据线不能再用于 SD 卡（4bit 模式失效）。blinky 类 sample 使用红色通道，需短接 **J47 5-6**，同时拔掉 TF 卡且不要使能 SDMMC。

#### J17 —— MIC1 通道切换

2×3 切换开关，选择 MIC1 输入通道接真实硅麦（MIC1_P/N）还是喇叭硬回采（SPK_AEC_P/N，由 SPK_L± 经 10K 分压得到）。两者互斥。

### 二、总线共享（可共存，但需软件协调）

#### I2C1（PB00 SCL / PB01 SDA）

同一条总线上挂了两个设备：

| 设备 | 位置 | 说明 |
|------|------|------|
| GC032A 摄像头 | CN2-2/3 | SCCB 寄存器配置，各串 22R |
| 触摸芯片 | TF2-3/4 | 各串 22R |

靠 I2C 从机地址区分，可以共存。总线上拉在摄像头侧（2×2.2K 到 VDD3V）。

#### SDIO 三根线兼作屏初始化 SPI

| CN3 引脚 | 屏信号 | 实际驱动 |
|----------|--------|----------|
| 38 | CS | SDIO_DAT3（GPIOB 15） |
| 39 | SCL | SDIO_CLK（GPIOB 10） |
| 40 | SDI | SDIO_CMD（GPIOB 11） |

ST7701S 类屏需要先通过这个 SPI 口写初始化寄存器序列。典型用法是**上电时把这三根脚配成 GPIO 模拟 SPI 完成屏初始化，再切回 SDIO 功能给 TF 卡使用**。两者不能同时工作。

### 三、引脚多功能复用（同一引脚的软件互斥）

| 引脚 | 板上第一用途 | 可复用为 | 冲突说明 |
|------|--------------|----------|----------|
| PAD_A[0] | cJTAG TCK | PA_EN / CAM_PWDN / LCD_RST | 见 J53 |
| PAD_A[1] | cJTAG TMS | TP_INT | 见 H6 |
| PAD_A[2] | RGB PCLK | UART0_RXD（功能码 2） | 用屏就不能在此脚开 UART0 |
| PAD_A[3] | RGB R7 | UART0_TXD（功能码 2） | 同上 |
| PAD_A[4-7] | RGB R6~R3 | I2S0 BCK/LRCK/ADCDAT/DACDAT（功能码 9） | i2s sample 即借用这四根脚，需从 J51/J52 引出，与屏互斥 |
| PAD_A[14] | RGB B7 | gpt_pwm_0（功能码 11） | PWM sample 使用，与屏互斥 |
| PAD_A[15] / PAD_A[18] | RGB B6 / B3 | UART2（功能码 4） | 原理图标注可做串口 2 烧录用 |
| PAD_A[30] | DVP D10 | RGB DE | 见 H7 |
| PAD_B[2] | ADC 按键（模拟） | I2C1 SCL（功能码 8）等数字功能 | 配成数字功能会与按键电阻梯打架 |
| PAD_B[5] | UART0 TX | BOOT 按键 K1 | 复位瞬间该脚被按键拉低即进入 BOOT；正常运行时作 TX |
| SDIO_DAT1/2/3 | TF 卡数据 | RGB LED（J47）、IR（H9） | 见上 |
| SDIO_CLK/CMD/DAT3 | TF 卡 | 屏初始化 SPI | 见上 |

### 四、外设组合可行性速查

| 组合 | 是否可同时工作 | 说明 |
|------|----------------|------|
| RGB 屏 + DVP 摄像头 | 条件性 | 仅 PA30 重叠；屏需要 DE 时二者只能分时 |
| RGB 屏 + TF 卡 | 分时 | 屏初始化占用 SDIO_CLK/CMD/DAT3，初始化完成后可交还 TF 卡 |
| RGB 屏 + RGB LED | 可以 | LED 走 TF 数据线，不占屏引脚，但与 TF 卡冲突 |
| TF 卡（4bit）+ RGB LED | 否 | J47 把 LED 接在 TF 数据线上 |
| TF 卡（4bit）+ 红外 | 否 | H9 占用 SDIO_DAT2 |
| 摄像头 + 触摸 | 可以 | 共用 I2C1，靠地址区分 |
| 功放 + 摄像头 PWDN 控制 | 否 | J53 三选一 |
| cJTAG 调试 + 功放/触摸中断 | 否 | PA00/PA01 被 PA_EN / TP_INT 占用，见 [cJTAG 调试与引脚占用](#cjtag-调试与引脚占用) |
| RGB 屏 + I2S0 | 否 | I2S0 借用 RGB R6~R3 四根脚 |

## 引脚配置说明

所有外设的引脚复用配置定义在 [pinmux.h](pinmux.h) 和 [pinmux.c](pinmux.c) 中。这些文件由 LISA Pinmux Tool 自动生成，建议使用工具进行修改。

由于本板引脚共用严重，`pinmux.c` 只配置了最小可用集合（UART0、DVP、I2C1、PA_EN）。使用 RGB 屏、I2S、PWM、SDIO 等外设时，需要在应用侧重写对应的 `lisa_xxx_pinmux()` 弱函数（各 sample 均采用这种做法）。

### 引脚别名

为方便使用，常用引脚已定义别名（参见 [pinmux.h:26-28](pinmux.h#L26-L28)）：

```c
PA_EN_PIN            // PAD_A[0]，功放使能（需 J53 1-2）
CAMERA_DVP_SDA_PIN   // PAD_B[1]，I2C1 SDA
CAMERA_DVP_SCL_PIN   // PAD_B[2]，I2C1 SCL —— 与原理图不符，见"已知问题"
```

### cJTAG 调试与引脚占用

PA00/PA01 的复位默认功能（Function 0）就是 cJTAG TCK/TMS，**芯片上电即可调试，固件侧不需要任何"使能 JTAG"的代码**。只有当板级 pinmux 把这两个脚复用成别的功能时，J-Link 才会掉线。

关键在于 `lisa_gpioa_pinmux()` 这类函数**只在对应驱动被启用时才执行**：最小工程（如 `samples/helloworld`）不启用 GPIOA，PA00 就一直停在 cJTAG 上，接好线即可调试，无需任何改动。

工程启用了会占用调试口的驱动时，按本板惯例在应用侧重写对应弱函数即可：

```c
#include "IOMuxManager.h"

/* 覆盖板级默认：保住 PA00/PA01 的 cJTAG 功能 */
void lisa_gpioa_pinmux(void)
{
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 0, CSK_IOMUX_FUNC_DEFAULT); /* cjtag_tck */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_A, 1, CSK_IOMUX_FUNC_DEFAULT); /* cjtag_tms */
}
```

本板 `lisa_gpioa_pinmux()` 原本只有 `PA_EN` 一行，重写不会丢失其它配置。

**代价：** 功放使能失效（音频输出不可用）；PA01 与 TP_INT 经 H6 共线，调试时触摸中断不可用。

调试口占用是全 SDK 共有的问题，只是各板负担不同：

| 板型 | 抢 PA00 的函数 | 抢 PA01 的函数 | 需重写 | 代价 |
|------|---------------|---------------|--------|------|
| `arcs_evb` | `lisa_pwm_pinmux`（func12 背光） | `lisa_gpioa_pinmux`（LCD_RST） | 两个 | 背光 + 屏复位 |
| `arcs_mini` | `lisa_gpioa_pinmux`（CAMERA_RST） | `lisa_gpioa_pinmux`（PA_EN） | 一个 | 摄像头复位 + 外放 |
| `venusa_rd_evb` | `lisa_gpioa_pinmux`（PA_EN） | 无 | 一个 | 外放 |

> `arcs_evb` 重写 `lisa_gpioa_pinmux()` 时必须保留 TP_INT(PA24)、TP_RST(PA25)、PA_EN(PA27) 三行，只去掉 LCD_RST 那行，否则触摸会失效。

完整调试流程见 [GDB 调试指南](../../docs/zh/build_and_debug/gdb.rst)。

### 引脚功能说明

下表为 CSK7004J8U 在 VenusA RD EVB 开发板上的引脚分配使用列表。"原理图网络名"一列可直接用于在 `7S_RD_EVB_V1_0.pdf` 中检索。

| 引脚/端口 | 原理图网络名 | 主功能 | 复用/共用 | 说明/连接外设 | 分类 |
|-----------|--------------|--------|-----------|---------------|------|
| GPIOA_00 | PA00_SWDCLK | cjtag_tck（Function 0） | PA_EN / CAM_PWDN / LCD_RST | J53 三选一 | 调试/共用 |
| GPIOA_01 | PA01_SWDIO | cjtag_tms（Function 0） | TP_INT | H6 焊桥 | 调试/共用 |
| GPIOA_02 | PA2_RGB_MCLK | RGB PCLK | uart0_rxd | CN3-30 | 显示 |
| GPIOA_03 | PA3_R7 | RGB R7 | uart0_txd | CN3-12 | 显示 |
| GPIOA_04 | PA4_R6 | RGB R6 | i2s0_bck | CN3-11 | 显示 |
| GPIOA_05 | PA5_R5 | RGB R5 | i2s0_lrck | CN3-10 | 显示 |
| GPIOA_06 | PA6_R4 | RGB R4 | i2s0_adcdat | CN3-9 | 显示 |
| GPIOA_07 | PA7_R3 | RGB R3 | i2s0_dacdat | CN3-8 | 显示 |
| GPIOA_08 | PA8_G7 | RGB G7 | | CN3-20 | 显示 |
| GPIOA_09 | PA9_G6 | RGB G6 | | CN3-19 | 显示 |
| GPIOA_10 | PA10_G5 | RGB G5 | | CN3-18 | 显示 |
| GPIOA_11 | PA11_G4 | RGB G4 | | CN3-17 | 显示 |
| GPIOA_12 | PA12_G3 | RGB G3 | | CN3-16 | 显示 |
| GPIOA_13 | PA13_G2 | RGB G2 | | CN3-15 | 显示 |
| GPIOA_14 | PA14_B7 | RGB B7 | gpt_pwm_0 | CN3-28；PWM sample 使用 | 显示 |
| GPIOA_15 | PA15_B6 | RGB B6 | uart2_txd | CN3-27；可做串口 2 烧录 | 显示 |
| GPIOA_16 | PA16_B5 | RGB B5 | | CN3-26 | 显示 |
| GPIOA_17 | PA17_B4 | RGB B4 | | CN3-25 | 显示 |
| GPIOA_18 | PA18_B3 | RGB B3 | uart2_rts_n | CN3-24；可做串口 2 烧录 | 显示 |
| GPIOA_19 | PA19_RGB_HSYNC | RGB HSYNC | | CN3-32 | 显示 |
| GPIOA_20 | PA20_RGB_VSYNC | RGB VSYNC | | CN3-33 | 显示 |
| GPIOA_21 | PA21_DVP_HSYNC | vic_h_sync | | CN2-7 | 摄像头 |
| GPIOA_22 | PA22_DVP_VSYNC | vic_v_sync | | CN2-6 | 摄像头 |
| GPIOA_23 | PA23_DVP_PCLK | vic_pixel_clk | | CN2-9 | 摄像头 |
| GPIOA_24 | PA24_DVP_D4 | vic_pixel_data4 | | CN2-20（传感器 D2） | 摄像头 |
| GPIOA_25 | PA25_DVP_D5 | vic_pixel_data5 | | CN2-19（传感器 D3） | 摄像头 |
| GPIOA_26 | PA26_DVP_D6 | vic_pixel_data6 | | CN2-18（传感器 D4） | 摄像头 |
| GPIOA_27 | PA27_DVP_D7 | vic_pixel_data7 | | CN2-17（传感器 D5） | 摄像头 |
| GPIOA_28 | PA28_DVP_D8 | vic_pixel_data8 | | CN2-16（传感器 D6） | 摄像头 |
| GPIOA_29 | PA29_DVP_D9 | vic_pixel_data9 | | CN2-15（传感器 D7） | 摄像头 |
| GPIOA_30 | PA30_DVP_D10 | vic_pixel_data10 | RGB DE | CN2-14；H7 短接后并到 CN3-34 | 摄像头/显示 |
| GPIOA_31 | PA31_DVP_D11 | vic_pixel_data11 | | CN2-13（传感器 D9） | 摄像头 |
| GPIOB_00 | PB00_DVP_SCL | i2c1_scl | | CN2-3 摄像头 + TF2-4 触摸，2.2K 上拉 | 通信 (I2C) |
| GPIOB_01 | PB01_DVP_SDA | i2c1_sda | | CN2-2 摄像头 + TF2-3 触摸，2.2K 上拉 | 通信 (I2C) |
| GPIOB_02 | PB02_ADC_KEY | ADC 按键（模拟） | i2c1_scl 等数字功能 | K3/K4/K5 电阻梯，10K 上拉 | 输入/控制 |
| GPIOB_03 | PB03_DVP_CLKP_OUT | vic_clk_out | | CN2-11 摄像头 MCLK，串 100R | 摄像头 |
| GPIOB_04 | PB04_RX0_LOAD | uart0_rxd | | CH343P 日志/烧录 | 烧录&日志 |
| GPIOB_05 | PB05_TX0_LOAD | uart0_txd | BOOT 按键 | CH343P 日志/烧录；K1 拉低进 BOOT | 烧录&日志 |
| SDIO_CLK | SDIO_CLK / TF_CLK | SD 时钟 | 屏 SPI SCL（CN3-39） | TF1，串 22R + 10K 上拉 | 存储/显示 |
| SDIO_CMD | SDIO_CMD / TF_CMD | SD 命令 | 屏 SPI SDI（CN3-40） | TF1，串 22R + 10K 上拉 | 存储/显示 |
| SDIO_DAT0 | SDIO_DAT0 / TF_D0 | SD 数据 0 | | TF1，串 22R + 10K 上拉 | 存储 |
| SDIO_DAT1 | SDIO_DAT1 / TF_D1 | SD 数据 1 | RGB LED 红（J47 5-6） | TF1 | 存储/GPIO |
| SDIO_DAT2 | SDIO_DAT2 / TF_D2 | SD 数据 2 | RGB LED 蓝（J47 1-2）、IR（H9） | TF1 | 存储/GPIO |
| SDIO_DAT3 | SDIO_DAT3 / TF_D3 | SD 数据 3 | RGB LED 绿（J47 3-4）、屏 SPI CS（CN3-38） | TF1 | 存储/显示/GPIO |
| FLASH_CS_N | — | FLASH_CS_N | | SIP Boot Flash（封装内） | 存储 (Flash) |
| FLASH_MISO | — | FLASH_MISO | | SIP Boot Flash（封装内） | 存储 (Flash) |
| FLASH_WP_N | — | FLASH_WP_N | | SIP Boot Flash（封装内） | 存储 (Flash) |
| FLASH_HOLD_N | — | FLASH_HOLD_N | | SIP Boot Flash（封装内） | 存储 (Flash) |
| FLASH_CLK | — | FLASH_CLK | | SIP Boot Flash（封装内） | 存储 (Flash) |
| FLASH_MOSI | — | FLASH_MOSI | | SIP Boot Flash（封装内） | 存储 (Flash) |
| USB_DP | USB_DP | USB 差分正极 | | Type-C J46 | 通信 (USB) |
| USB_DM | USB_DM | USB 差分负极 | | Type-C J46 | 通信 (USB) |
| RESETN | RESET | 系统复位 | | K2 复位按键，10K 上拉 | 系统 |
| XTAL_IN / XTAL_OUT | XTAL_IN / XTAL_OUT | 24MHz 晶振 | | Y1，12pF / 10ppm | 系统 |
| LIN_OUTP | LIN_OUTP | 差分输出 正 | | ANT8110S 功放输入 | 音频 |
| LIN_OUTN | LIN_OUTN | 差分输出 反 | | ANT8110S 功放输入 | 音频 |
| MIC0_P / MIC0_N | MIC0_P / MIC0_N | MIC0 差分输入 | | MEMS 硅麦 U8 | 音频 |
| MIC1_P / MIC1_N | MIC1_P / MIC1_N | MIC1 差分输入 | 喇叭硬回采（J17） | MEMS 硅麦 U21 | 音频 |
| VMID / AVDD_AUD | AVDD_AUD | 音频模拟电源 | | 内部输出 2.2V~2.7V | 音频 |

## 已知问题

1. **`CAMERA_DVP_SCL_PIN` 与原理图不符。** [pinmux.h](pinmux.h) 中定义为 `PAD_B[2]`，而原理图第 4 页 I2C1 的 SCL 在 **`PAD_B[0]`**（`PB00_DVP_SCL` → R41 22R → CN2-3），`PAD_B[2]` 在本板是 ADC 按键。由于 `PB02` 的功能码 8 恰好也是 `i2c1_scl`，配置不会报错，但时钟线不会输出到摄像头，同时会干扰 ADC 按键电路。正确值应为：

   ```c
   #define CAMERA_DVP_SDA_PIN  1   /* i2c1_sda，功能码 8 */
   #define CAMERA_DVP_SCL_PIN  0   /* i2c1_scl，功能码 8 */
   ```

   相关文档同样需要订正：`drivers/lisa_camera/README.md` 把 SCL/SDA 写反；`drivers/lisa_i2c/README.md` 引脚正确但功能码写成 9（`PAD_B[0]` 的功能码 9 是 `i2s0_bck`）。

2. **原理图标题栏是错的。** 六页标题栏均为 `CSK7002J8U_GC032A_YT_EVB`，是从云台板（`7SYT_EVB_V1_0.pdf`）沿用的模板未更新。第 4 页正文标注的实际料号是 **CSK7004J8U**，与 [Kconfig](Kconfig) 中的 `select SOC_CSK7004J8U` 一致。

3. **UART2 烧录标注待实测。** 原理图第 3 页备注 "GPIOA_18 和 GPIOA_15 做串口 2 烧录用 …… R49、R50 正式生产时可空贴"，但 R49/R50 在本板 BOM 中并不存在，且 `PA18` 的功能码 4 是 `uart2_rts_n` 而非 `uart2_rxd`。该备注疑为从参考设计沿用，使用前请实测确认。

4. **部分网络名有历史遗留。** `PA14_LEDR` / `PA15_LEDG` / `PA16_LEDB` 三个网络名来自云台板，在本板上并**不**连接到 PA14/PA15/PA16，而是经 J47 由 TF 数据线驱动。检索原理图时注意区分。
