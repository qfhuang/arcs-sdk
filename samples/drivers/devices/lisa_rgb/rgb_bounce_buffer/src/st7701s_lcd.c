/*
 * Copyright (c) 2026, LISTENAI
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file st7701s_lcd.c
 * @brief ST7701S RGB LCD 面板初始化（软件模拟 3 线 SPI，自包含）
 *
 * venusa_rd_evb 上 ST7701S 的 SPI 控制线复用在 SDIO pad 上：
 *   SCL(SCK) = SDIO_CLK,  SDI(SDA) = SDIO_CMD,  CS = SDIO_DAT3,  RST = PA0
 * SDIO pad 组不受 gpioa/gpiob 管辖，改用 IOMuxManager_PinForce() 直接强制
 * pad 输出电平来软件模拟 SPI；RST 在 PA0 上，用 lisa_gpio 驱动。
 *
 * SPI 协议：9 位 = 1 个 D/C 位 + 8 数据位，
 * MSB first，mode0（SCK 空闲低、上升沿锁存），D/C=0 命令、D/C=1 数据。
 *
 * 注意: 初始化序列仅在 P0397BR009-V5 RGB屏测试过, 其他屏请参考厂商提供的初始化序列。
 */

#include "st7701s_lcd.h"
#include <stdint.h>

#include "IOMuxManager.h"
#include "systick.h"
#include "lisa_device.h"
#include "lisa_gpio.h"
#include "lisa_thread.h"

#define LOG_TAG "st7701s"
#include "lisa_log.h"

/* ========================================================================
 * 引脚映射
 * ======================================================================== */

/* SPI 控制线在 PAD_SDIO 上的 pin 索引 */
#define ST7701S_SCK_SDIO_IDX 0 /* SDIO_CLK  -> SCL */
#define ST7701S_SDA_SDIO_IDX 1 /* SDIO_CMD  -> SDI */
#define ST7701S_CS_SDIO_IDX  5 /* SDIO_DAT3 -> CS  */

/* RST 接 PA0，经 lisa_gpio "gpioa" 驱动 */
#define ST7701S_RST_GPIO_NAME "gpioa"
#define ST7701S_RST_PIN       0

/* SPI 半位延时（微秒）。初始化时序不敏感，取较保守值即可。 */
#define ST7701S_SPI_DELAY_US 8

#define LCD_WRITE_COMMAND 0
#define LCD_WRITE_DATA    1

static lisa_device_t *s_rst_gpio;

/* ========================================================================
 * 底层引脚操作
 * ======================================================================== */

static inline void sdio_pin_set(uint8_t idx, uint8_t high)
{
    IOMuxManager_PinForce(CSK_IOMUX_PAD_SDIO, idx, high ? HAL_IOMUX_FORCE_OUT_HIGH : HAL_IOMUX_FORCE_OUT_LOW);
}

static inline void sck_set(uint8_t high)
{
    sdio_pin_set(ST7701S_SCK_SDIO_IDX, high);
}
static inline void sda_set(uint8_t high)
{
    sdio_pin_set(ST7701S_SDA_SDIO_IDX, high);
}
static inline void cs_set(uint8_t high)
{
    sdio_pin_set(ST7701S_CS_SDIO_IDX, high);
}

static inline void rst_set(uint8_t high)
{
    if (s_rst_gpio) {
        lisa_gpio_write_pin(s_rst_gpio, ST7701S_RST_PIN, high ? 1 : 0);
    }
}

static inline void dly_us(uint32_t us)
{
    SysTick_Delay_Us(us);
}

/* ========================================================================
 * 软件 9 位 SPI
 * ======================================================================== */

/**
 * @brief 写入一帧：1 个 D/C 位 + 8 数据位，MSB first，上升沿锁存。
 */
static void spi9_write(uint8_t dc_bit, uint8_t data)
{
    cs_set(0);
    dly_us(2);

    /* 第 1 位：D/C */
    sck_set(0);
    dly_us(ST7701S_SPI_DELAY_US);
    sda_set(dc_bit ? 1 : 0);
    dly_us(ST7701S_SPI_DELAY_US);
    sck_set(1);

    /* 后 8 位：数据，MSB first */
    for (uint8_t i = 0; i < 8; i++) {
        dly_us(ST7701S_SPI_DELAY_US);
        sck_set(0);
        sda_set((data & 0x80) ? 1 : 0);
        dly_us(ST7701S_SPI_DELAY_US);
        sck_set(1);
        data <<= 1;
    }

    sck_set(0);
    cs_set(1);
    dly_us(2);
}

static inline void SPI_WriteComm(uint8_t cmd)
{
    spi9_write(LCD_WRITE_COMMAND, cmd);
}
static inline void SPI_WriteData(uint8_t data)
{
    spi9_write(LCD_WRITE_DATA, data);
}

/* ========================================================================
 * 引脚初始化
 * ======================================================================== */

static void st7701s_pins_init(void)
{
    /* SDIO pad 先配置功能（参考 HAL IOMUX_FuncSelect_SDIO_Cfg），
     * 随后用 PinForce 强制输出电平做软件 SPI。 */
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, ST7701S_SCK_SDIO_IDX, CSK_IOMUX_FUNC_ALTER1);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, ST7701S_SDA_SDIO_IDX, CSK_IOMUX_FUNC_ALTER1);
    IOMuxManager_PinConfigure(CSK_IOMUX_PAD_SDIO, ST7701S_CS_SDIO_IDX, CSK_IOMUX_FUNC_ALTER1);

    /* 空闲电平：SCK 低、SDA 低、CS 高 */
    sck_set(0);
    sda_set(0);
    cs_set(1);

    /* RST 走 PA0 (lisa_gpio) */
    s_rst_gpio = lisa_device_get(ST7701S_RST_GPIO_NAME);
    if (s_rst_gpio) {
        lisa_gpio_configure(s_rst_gpio, ST7701S_RST_PIN, LISA_GPIO_CONFIG_OUTPUT_HIGH);
    } else {
        LOGE("get %s failed, RST not controllable", ST7701S_RST_GPIO_NAME);
    }
}

/* ========================================================================
 * ST7701S 初始化序列
 * ======================================================================== */

void st7701s_lcd_init(void)
{
    st7701s_pins_init();

    /* 复位脉冲：低 50ms -> 高 150ms */
    rst_set(0);
    lisa_thread_mdelay(50);
    rst_set(1);
    lisa_thread_mdelay(150);
    lisa_thread_mdelay(10);

    /* =========================================================================
       第一部分：基础唤醒与 BK0 寄存器组配置
       主要用于：解冻屏幕、设定显示行数（分辨率纵向高度）、垂直时序、刷新率控制
     ========================================================================= */

    // 12.2.11 SLPOUT (11h): 退出休眠模式
    SPI_WriteComm(0x11);
    lisa_thread_mdelay(20);

    // 12.3.1 CND2BKXSEL (FFh): 密码校验并切换至 Command2 BK0 (寄存器组0)
    SPI_WriteComm(0xFF);
    SPI_WriteData(0x77);
    SPI_WriteData(0x01);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x10);

    // 12.3.2.7 LNESET (C0h): 显示行数配置
    // 参数1(0x63 = 十进制99)，参数2(0x00 -> LDE_EN=0 不微调)
    // 根据公式: 总行数 = (Line[6:0] + 1) * 8 -> (99 + 1) * 8 = 800 行 (精确匹配 480x800 分辨率)
    SPI_WriteComm(0xC0);
    SPI_WriteData(0x63);
    SPI_WriteData(0x00);

    // 12.3.2.8 PORCTRL (C1h): Porch 门廊/消隐区控制
    // 参数1(0x0A = 十进制10 -> VBP垂直后廊)；参数2(0x02 = 十进制2 -> VFP垂直前廊)
    // 作用：指定垂直同步信号前后不显示图像的空白缓冲行数。此数值必须与 MCU 端的 RGB 时序配置高度对齐
    SPI_WriteComm(0xC1);
    SPI_WriteData(0x0A);
    SPI_WriteData(0x02);

    // 12.3.2.9 INVSET (C2h): 液晶翻转模式与行周期时钟数设定
    // 参数1(0x31): 配置 Column/Dot Inversion(点/列翻转)，防止液晶老化并消除闪烁
    // 参数2(0x08): 设定内部 RTNI=8。带入手册公式: 一行时钟数 = 512 + (8 * 16) = 640 PCLK。
    //              此数值用于配合 MCU 侧的 H-Total(480+消隐区)时序，在标准 PCLK 频率下协同实现 60Hz 刷新率。
    SPI_WriteComm(0xC2);
    SPI_WriteData(0x31);
    SPI_WriteData(0x08);

    // 12.3.2.14 CC (CCh): 内部时钟驱动控制
    // 设定芯片内部电荷泵与源极驱动时钟的脉宽步进，优化 RGB 接口的高速数据采样边缘，防噪点
    SPI_WriteComm(0xCC);
    SPI_WriteData(0x10);

    // 12.3.2.1 PVGAMCTRL (B0h): 正极性伽马 (Gamma) 曲线调节（共16个阶梯参数）
    // 调整红、绿、蓝三原色在正电压下的灰阶亮度和模拟电压曲线，纠正偏色，使色彩过渡更加细腻、真实
    SPI_WriteComm(0xB0);
    SPI_WriteData(0x00);
    SPI_WriteData(0x11);
    SPI_WriteData(0x19);
    SPI_WriteData(0x0C);
    SPI_WriteData(0x10);
    SPI_WriteData(0x06);
    SPI_WriteData(0x07);
    SPI_WriteData(0x0A);
    SPI_WriteData(0x09);
    SPI_WriteData(0x22);
    SPI_WriteData(0x04);
    SPI_WriteData(0x10);
    SPI_WriteData(0x0E);
    SPI_WriteData(0x28);
    SPI_WriteData(0x30);
    SPI_WriteData(0x1C);

    // 12.3.2.2 NVGAMCTRL (B1h): 负极性伽马 (Gamma) 曲线调节（共16个阶梯参数）
    // 调整负电压下的灰阶电压，与 B0h 寄存器严格对称配合，共同决定显示屏的对比度与色彩饱和度
    SPI_WriteComm(0xB1);
    SPI_WriteData(0x00);
    SPI_WriteData(0x12);
    SPI_WriteData(0x19);
    SPI_WriteData(0x0D);
    SPI_WriteData(0x10);
    SPI_WriteData(0x04);
    SPI_WriteData(0x06);
    SPI_WriteData(0x07);
    SPI_WriteData(0x08);
    SPI_WriteData(0x23);
    SPI_WriteData(0x04);
    SPI_WriteData(0x12);
    SPI_WriteData(0x11);
    SPI_WriteData(0x28);
    SPI_WriteData(0x30);
    SPI_WriteData(0x1C);

    /* =========================================================================
        第二部分：切换至 BK1 寄存器组配置
        主要用于：配置模拟电路电压（偏置电压、VCOM 共同电压）、MIPI 物理层与驱动电流调节
       ========================================================================= */
    // 12.3.1 CND2BKXSEL (FFh): 密码解锁并将页面切换至 Command2 BK1 (寄存器组1)
    // 最后一个参数 0x11 代表选中 BK1，接下来的 Bx/Cx 命令均在 BK1 的作用域下
    SPI_WriteComm(0xFF);
    SPI_WriteData(0x77);
    SPI_WriteData(0x01);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x11);

    // 12.3.3.1 VRHS (B0h): VAP/VAN 模拟核心正/负电压泵振幅大小设定
    SPI_WriteComm(0xB0);
    SPI_WriteData(0x4D);

    // 12.3.3.2 VCOMS (B1h): VCOM 屏体公共基准电压大小微调
    // 作用：消除由于正负极性电压不平衡引起的画面微弱抖动（闪烁）和鬼影
    SPI_WriteComm(0xB1);
    SPI_WriteData(0x3E);

    // 12.3.3.3 VGHSS (B2h): 栅极驱动高端启动电压 (VGH) 级别设定
    SPI_WriteComm(0xB2);
    SPI_WriteData(0x07);

    // 12.3.3.4 TV25A (B3h): 灰阶偏置基准电流与电压测试阈值配置
    SPI_WriteComm(0xB3);
    SPI_WriteData(0x80);

    // 12.3.3.5 VGLS (B5h): 栅极驱动低端关断电压 (VGL) 级别设定
    SPI_WriteComm(0xB5);
    SPI_WriteData(0x47);

    // 12.3.3.7 VRHSEL (B7h): 模拟核心电压动态控制模式选择
    SPI_WriteComm(0xB7);
    SPI_WriteData(0x85);

    // 12.3.3.8 PDCTRL (B8h): 屏幕休眠/唤醒时电荷泵模拟模块的放电速率控制
    SPI_WriteComm(0xB8);
    SPI_WriteData(0x21);

    // 12.3.3.9 M_VCOMS (B9h): 双 VCOM 模式或镜像 VCOM 基准值微调
    SPI_WriteComm(0xB9);
    SPI_WriteData(0x10);

    // 12.3.3.17 PWS (C1h): 源极驱动器（Source Driver）核心工作电流与静态功耗控制
    SPI_WriteComm(0xC1);
    SPI_WriteData(0x78);

    // 12.3.3.18 AVCLSS (C2h): 源极低端驱动电压偏置设定，优化黑电平表现
    SPI_WriteComm(0xC2);
    SPI_WriteData(0x78);

    // 12.3.3.25 MIPISET (D0h): MIPI/RGB 接口物理层传输速率与阻抗匹配设定
    SPI_WriteComm(0xD0);
    SPI_WriteData(0x88);

    /* =========================================================================
        第三部分：E0 ~ E8, EB ~ ED 寄存器组（通常为厂家保密或专有高阶逻辑）
        主要用于：配置 GIP (Gate In Panel) 内置栅极驱动的时序、扫描方向及高压充放电时间
       ========================================================================= */
    // E0~E8指令组
    SPI_WriteComm(0xE0);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x02);

    SPI_WriteComm(0xE1);
    SPI_WriteData(0x04);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x05);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x20);
    SPI_WriteData(0x20);

    SPI_WriteComm(0xE2);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);

    SPI_WriteComm(0xE3);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x33);
    SPI_WriteData(0x00);

    SPI_WriteComm(0xE4);
    SPI_WriteData(0x22);
    SPI_WriteData(0x00);

    SPI_WriteComm(0xE5);
    SPI_WriteData(0x04);
    SPI_WriteData(0x34);
    SPI_WriteData(0xAA);
    SPI_WriteData(0xAA);
    SPI_WriteData(0x06);
    SPI_WriteData(0x34);
    SPI_WriteData(0xAA);
    SPI_WriteData(0xAA);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);

    SPI_WriteComm(0xE6);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x33);
    SPI_WriteData(0x00);

    SPI_WriteComm(0xE7);
    SPI_WriteData(0x22);
    SPI_WriteData(0x00);

    SPI_WriteComm(0xE8);
    SPI_WriteData(0x05);
    SPI_WriteData(0x34);
    SPI_WriteData(0xAA);
    SPI_WriteData(0xAA);
    SPI_WriteData(0x07);
    SPI_WriteData(0x34);
    SPI_WriteData(0xAA);
    SPI_WriteData(0xAA);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);

    // EB~ED指令组
    SPI_WriteComm(0xEB);
    SPI_WriteData(0x02);
    SPI_WriteData(0x00);
    SPI_WriteData(0x40);
    SPI_WriteData(0x40);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);

    SPI_WriteComm(0xEC);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);

    SPI_WriteComm(0xED);
    SPI_WriteData(0xFA);
    SPI_WriteData(0x45);
    SPI_WriteData(0x0B);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xFF);
    SPI_WriteData(0xB0);
    SPI_WriteData(0x54);
    SPI_WriteData(0xAF);

    /* =========================================================================
        第四部分：退出核心修改权限并开启显示
        主要用于：重新锁死核心寄存器以防数据被杂散信号误篡改，最终点亮全彩画面
       ========================================================================= */
    // 12.3.1 CND2BKXSEL (FFh): 退出 Command 2 核心修改权限
    // 最后一个参数为 0x00，代表重新将芯片控制权锁回到普通的 User Command 区域，防止后续 SPI/RGB 信号产生误写入
    SPI_WriteComm(0xFF);
    SPI_WriteData(0x77);
    SPI_WriteData(0x01);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);
    SPI_WriteData(0x00);

    // 12.2.21 DISPON (29h): 开启全面扫描显示 (Display On)
    // 此时驱动板正式将图像数据送到屏幕玻璃上显示，延时 20ms 等待液晶完成首次分子偏置转换
    SPI_WriteComm(0x29); /* Display On */
    lisa_thread_mdelay(20);

    LOGI("ST7701S init sequence done");
}
