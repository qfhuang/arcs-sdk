#ifndef __UBOOT_WDT_API_H__
#define __UBOOT_WDT_API_H__

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int uboot_wdt_feed(void);
int uboot_wdt_enable(void);
int uboot_wdt_disable(void);

/* 重新配置 WDT 超时档位。int_time 是 4 bit 字段（取值 0..15），rst_time
 * 是 3 bit 字段（取值 0..7），取值含义参考 chip 的 hal_driver_wdt_int_time
 * / hal_driver_wdt_rst_time 枚举 —— 是档位索引而**非** 2^N 中的 N（枚举
 * 跳过部分值，如 INTTIME=0 对应 2^6、INTTIME=8 对应 2^17 等）。保留
 * CLKSEL/INTEN/RSTEN/EN 当前位，所以可在 wdt 已使能时调用以即时切换超时
 * 窗口。返回 0 表示成功，-1 表示寄存器不可用。 */
int uboot_wdt_set_timeout(uint8_t int_time, uint8_t rst_time);

#ifdef __cplusplus
}
#endif

#endif /* __UBOOT_WDT_API_H__ */
