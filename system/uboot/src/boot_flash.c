#include "chip.h"
#include "spiflash.h"
#include "boot_flash.h"
#include "IOMuxManager.h"
#include "boot_config.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#endif

/* venusa SOC 只导出 FLASH_CTRL_BASE，arcs 才有 CMN_FLASHC_BASE；两者同址 */
#ifndef CMN_FLASHC_BASE
#define CMN_FLASHC_BASE FLASH_CTRL_BASE
#endif

/* 函数 + 静态状态钉 .boot_f.*，boot_info_store flash backend 在 boot_f
 * 阶段就要写 sector；boot_s 复用同一份实现 */
#define __boot_flash_ramcode__ __attribute__((section(".boot_f.ramcode")))
#define __boot_flash_data__    __attribute__((section(".boot_f.data")))
#define __boot_flash_bss__     __attribute__((section(".boot_f.bss")))

/* 单次擦除粒度：boot 看门狗配置 int_time_15 @ 32kHz 约 1s，必须比这小不少。
 * 16KB 在典型 NOR flash 上约 4 个 4KB sector，耗时百毫秒量级，留足余量；
 * 更小粒度 session 进出占比会过高。 */
#define BOOT_FLASH_ERASE_CHUNK (16U * 1024U)

#define BOOT_FLASH_SR1_BP0       0x04U
#define BOOT_FLASH_SR1_BP1       0x08U
#define BOOT_FLASH_SR1_BP2       0x10U
#define BOOT_FLASH_SR1_TB        0x20U
/* SR1[6] is SEC on ZB25VQ128D and 4KBL on EN25QX128A. */
#define BOOT_FLASH_SR1_4KBL      0x40U
#define BOOT_FLASH_SR1_LOCK_MASK 0x7cU
#define BOOT_FLASH_SR2_CMP       0x40U
#define BOOT_FLASH_SR3_ZB_WPS    0x04U

#define BOOT_FLASH_JEDEC_ID_ZB25VQ128D      0x5e8018U
/* Boards observed with the same ZB status-register layout but type ID 0x40. */
#define BOOT_FLASH_JEDEC_ID_ZB25VQ128D_40   0x5e4018U
#define BOOT_FLASH_JEDEC_ID_EN25QX128A  0x1c7118U

struct boot_flash_lower_lock_cfg {
    uint32_t size;
    uint32_t sr1;
};

enum boot_flash_model {
    BOOT_FLASH_MODEL_UNKNOWN = 0,
    BOOT_FLASH_MODEL_ZB25VQ128D,
    BOOT_FLASH_MODEL_EN25QX128A,
};

extern int boot_watchdog_feed(void);

__boot_flash_ramcode__ static int boot_flash_register_set(uint32_t addr, uint32_t data_in, uint32_t data_mask, uint32_t *data_out);
__boot_flash_ramcode__ static int boot_flash_register_get(uint32_t addr, uint32_t *data_out);
__boot_flash_ramcode__ static uint32_t boot_flash_lower_lock_cfg_get(uint32_t size, uint32_t *sr1);
__boot_flash_ramcode__ static enum boot_flash_model boot_flash_model_from_jedec_id(uint32_t jedec_id);
__boot_flash_ramcode__ static const char *boot_flash_model_name(enum boot_flash_model model);
__boot_flash_ramcode__ static int boot_flash_jedec_id_read(uint8_t idx, uint32_t *jedec_id);
__boot_flash_ramcode__ static int boot_flash_zb_wps_disable(uint8_t idx);

__boot_flash_data__ static bool boot_flash_auto_unlock = true;
__boot_flash_bss__ static uint32_t boot_flash_session_depth;
__boot_flash_bss__ static bool boot_flash_boot_lock_active;

__boot_flash_data__ static struct boot_flash_lower_lock_cfg boot_flash_lower_lock_cfgs[] = {
    {4U * 1024U, BOOT_FLASH_SR1_4KBL | BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP0},
    {8U * 1024U, BOOT_FLASH_SR1_4KBL | BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP1},
    {16U * 1024U, BOOT_FLASH_SR1_4KBL | BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP1 | BOOT_FLASH_SR1_BP0},
    {32U * 1024U, BOOT_FLASH_SR1_4KBL | BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP2},
    {256U * 1024U, BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP0},
    {512U * 1024U, BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP1},
    {1024U * 1024U, BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP1 | BOOT_FLASH_SR1_BP0},
    {2U * 1024U * 1024U, BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP2},
    {4U * 1024U * 1024U, BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP2 | BOOT_FLASH_SR1_BP0},
    {8U * 1024U * 1024U, BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP2 | BOOT_FLASH_SR1_BP1},
    {16U * 1024U * 1024U, BOOT_FLASH_SR1_TB | BOOT_FLASH_SR1_BP2 | BOOT_FLASH_SR1_BP1 | BOOT_FLASH_SR1_BP0},
};

#if CONFIG_DUAL_FLASH
__boot_flash_data__ static struct flash_status_register fl_status[2] = {0};
#else
__boot_flash_data__ static struct flash_status_register fl_status[1] = {0};
#endif
__boot_flash_bss__ static enum boot_flash_model fl_model[ARRAY_SIZE(fl_status)];

/* RUN_WITH_INT 跳过 chip-layer vPortEnterCritical：boot_f scheduler 没起，
 * boot_s OTA 单线程跑；配合 MSTATUS.MIE=0 无抢占风险 */
__boot_flash_data__ static FLASH_DEV flash_dev = {
    .base_addr = CMN_FLASHC_BASE,
    .d_width = 4,
    .sclk_div = 0xFF,        // divider is 1
    .run_mod = RUN_WITH_INT,
    .timeout = 2000000,
    .addr_bytes = 3,
    .addr_auto = 0,
};

__boot_flash_ramcode__ struct flash_status_register *boot_flash_status_register_get(uint8_t idx)
{
    if (idx >= ARRAY_SIZE(fl_status)) {
        return NULL;
    }

    return &fl_status[idx];
}

__boot_flash_ramcode__ static void boot_flash_select_idx(uint8_t idx)
{
    if (idx) {
        outw(0x47600058, 0xffff0006);
    } else {
        outw(0x47600058, 0xffff0009);
    }
}

__boot_flash_ramcode__ static void boot_flash_select_all(void)
{
    outw(0x47600058, 0xffff0000);
}

__boot_flash_ramcode__ int boot_flash_reg_set(uint8_t idx, uint32_t addr, uint32_t data_in, uint32_t data_mask, uint32_t *data_out)
{
    boot_flash_select_idx(idx);
    int r = boot_flash_register_set(addr, data_in, data_mask, data_out);
    boot_flash_select_all();
    return r;
}

__boot_flash_ramcode__ int boot_flash_reg_get(uint8_t idx, uint32_t addr, uint32_t *data_out)
{
    boot_flash_select_idx(idx);
    int r = boot_flash_register_get(addr, data_out);
    boot_flash_select_all();
    return r;
}

__boot_flash_ramcode__ static int boot_flash_register_set(uint32_t addr, uint32_t data_in, uint32_t data_mask, uint32_t *data_out)
{
    uint32_t data_ret = 0;
    uint32_t set_bits;
    uint32_t read_bits;
    int res = -1;

    // set the related status register bits
    res = flash_status_register_get(&flash_dev, addr, &data_ret);
    if (res) {
        return -1;
    }

    set_bits = data_in & data_mask;
    read_bits = data_ret & data_mask;
    if (set_bits == read_bits) {
        *data_out = data_ret;
        return 0;
    }

    data_ret &= (~data_mask);
    data_in &= data_mask;
    data_in |= data_ret;

    flash_write_protection_set(&flash_dev, false);
    res = flash_status_register_set(&flash_dev, addr, data_in, data_out);
    flash_write_protection_set(&flash_dev, true);

    if (res) {
        return -1;
    }

    return 0;
}

__boot_flash_ramcode__ static int boot_flash_register_get(uint32_t addr, uint32_t *data_out)
{
    return flash_status_register_get(&flash_dev, addr, data_out);
}

__boot_flash_ramcode__ static uint32_t boot_flash_lower_lock_cfg_get(uint32_t size, uint32_t *sr1)
{
    if (sr1 == NULL || size == 0) {
        return 0;
    }

    for (uint32_t i = 0; i < ARRAY_SIZE(boot_flash_lower_lock_cfgs); i++) {
        if (size <= boot_flash_lower_lock_cfgs[i].size) {
            *sr1 = boot_flash_lower_lock_cfgs[i].sr1;
            return boot_flash_lower_lock_cfgs[i].size;
        }
    }

    *sr1 = boot_flash_lower_lock_cfgs[ARRAY_SIZE(boot_flash_lower_lock_cfgs) - 1].sr1;
    return boot_flash_lower_lock_cfgs[ARRAY_SIZE(boot_flash_lower_lock_cfgs) - 1].size;
}

__boot_flash_ramcode__ uint32_t boot_flash_boot_lock_size_get(uint32_t size)
{
    uint32_t sr1;

    return boot_flash_lower_lock_cfg_get(size, &sr1);
}

__boot_flash_ramcode__ static enum boot_flash_model boot_flash_model_from_jedec_id(uint32_t jedec_id)
{
    switch (jedec_id) {
    case BOOT_FLASH_JEDEC_ID_ZB25VQ128D:
    case BOOT_FLASH_JEDEC_ID_ZB25VQ128D_40:
        return BOOT_FLASH_MODEL_ZB25VQ128D;
    case BOOT_FLASH_JEDEC_ID_EN25QX128A:
        return BOOT_FLASH_MODEL_EN25QX128A;
    default:
        return BOOT_FLASH_MODEL_UNKNOWN;
    }
}

__boot_flash_ramcode__ static const char *boot_flash_model_name(enum boot_flash_model model)
{
    switch (model) {
    case BOOT_FLASH_MODEL_ZB25VQ128D:
        return "ZB25VQ128D";
    case BOOT_FLASH_MODEL_EN25QX128A:
        return "EN25QX128A";
    default:
        return "unknown";
    }
}

__boot_flash_ramcode__ static int boot_flash_jedec_id_read(uint8_t idx, uint32_t *jedec_id)
{
    unsigned int raw_id = 0;
    int r;

    if (jedec_id == NULL || idx >= ARRAY_SIZE(fl_status)) {
        return -1;
    }

    boot_flash_select_idx(idx);
    r = spirom_cmd_send(&flash_dev, SPIROM_CMD_RDID, 0x0, 0, NULL, &raw_id);
    boot_flash_select_all();
    if (r) {
        return -1;
    }

    /* RDID bytes are returned as [M7:0][ID15:8][ID7:0] in raw little-endian word. */
    *jedec_id = ((raw_id & 0xffU) << 16) | (raw_id & 0xff00U) | ((raw_id >> 16) & 0xffU);

    return 0;
}

__boot_flash_ramcode__ static int boot_flash_zb_wps_disable(uint8_t idx)
{
    uint32_t sr3 = 0;
    uint32_t data_out = 0;

    if (idx >= ARRAY_SIZE(fl_model) || fl_model[idx] != BOOT_FLASH_MODEL_ZB25VQ128D) {
        return 0;
    }

    if (boot_flash_reg_get(idx, 3, &sr3) != 0) {
        return -1;
    }

    if ((sr3 & BOOT_FLASH_SR3_ZB_WPS) == 0) {
        return 0;
    }

    /* ZB WPS=1 switches to individual block locks, whose reset default is all-locked. */
    return boot_flash_reg_set(idx, 3, 0, BOOT_FLASH_SR3_ZB_WPS, &data_out);
}

#define FLASH0_START (0)
#define FLASH0_SIZE  (1024 * 1024 * 16)
#define FLASHDL_BASE (0x47700000)

__boot_flash_ramcode__ int boot_flash_init(void)
{
    int r;
    int ret = 0;
#if CONFIG_DUAL_FLASH
    __disable_irq();
    __RWMB();
    __FENCE_I();
    uint32_t dat = inw(FLASHDL_BASE);
    dat &= ~(1UL << 17);
    outw(FLASHDL_BASE, dat);  // disable delay line

    /* 配置 flash1 CS 引脚，flash_init 对 flash1 的 platform_init 需要。
     * boot_f 直接写 IOMUX 寄存器，PAD_A 写 CMN IOMUX，PAD_B 还需先写
     * AON IOMUX 设为 NORMAL func。用 #if 隔离避免另一 pad 的
     * _Static_assert 误触发。 */
#if CONFIG_BOOT_DUAL_FLASH
#if CONFIG_BOOT_DUAL_FLASH_CS_PAD == 0
    _Static_assert(CONFIG_BOOT_DUAL_FLASH_CS_PIN <= CSK_IOMUX_PAD_A_MAX_PIN,
                   "BOOT_DUAL_FLASH_CS_PIN exceeds PAD_A max");
    volatile uint32_t *cs_pin =
        &(IP_CMN_IOMUX->REG_PAD_GPIOA_00.all) + CONFIG_BOOT_DUAL_FLASH_CS_PIN;
    *cs_pin = (*cs_pin & ~0x1fU) | (uint32_t)CONFIG_BOOT_DUAL_FLASH_CS_FUNC;
#else
    _Static_assert(CONFIG_BOOT_DUAL_FLASH_CS_PIN <= CSK_IOMUX_PAD_B_MAX_PIN,
                   "BOOT_DUAL_FLASH_CS_PIN exceeds PAD_B max");
    volatile uint32_t *aon_pin =
        &(IP_AON_IOMUX->REG_PAD_AON_GPIOB_00.all) + CONFIG_BOOT_DUAL_FLASH_CS_PIN;
    *aon_pin = (*aon_pin & ~0x1fU) | (CSK_AON_IOMUX_FUNC_NORMAL & 0x1fU);
    volatile uint32_t *cs_pin =
        &(IP_CMN_IOMUX->REG_PAD_GPIOB_00.all) + CONFIG_BOOT_DUAL_FLASH_CS_PIN;
    *cs_pin = (*cs_pin & ~0x1fU) | (uint32_t)CONFIG_BOOT_DUAL_FLASH_CS_FUNC;
#endif
#endif
#endif
    r = flash_init(&flash_dev, 0, 0);
    if (r != 0) {
#if CONFIG_DUAL_FLASH
        __enable_irq();
#endif
        return r;
    }

#if CONFIG_DUAL_FLASH
    outw(0x47600054, ((FLASH0_SIZE >> 12) << 16) | FLASH0_START);
    outw(0x47600058, 0xffff0000);
    __FENCE_I();
    __enable_irq();
#endif

    /* 静默拉一遍 status register 缓存。printf 在 PSRAM 段，boot_f 阶段
     * 调到会 hang —— 错误诊断靠返回码冒泡。 */
    for (int i = 0; i < ARRAY_SIZE(fl_status); i++) {
        uint32_t jedec_id = 0;

        if (boot_flash_jedec_id_read(i, &jedec_id) == 0) {
            fl_model[i] = boot_flash_model_from_jedec_id(jedec_id);
            if (boot_flash_zb_wps_disable(i) != 0) {
                ret = -1;
            }
        } else {
            fl_model[i] = BOOT_FLASH_MODEL_UNKNOWN;
        }

        boot_flash_reg_get(i, 1, &fl_status[i].register_1);
        boot_flash_reg_get(i, 2, &fl_status[i].register_2);
        boot_flash_reg_get(i, 3, &fl_status[i].register_3);
    }

    return ret;
}

__boot_flash_ramcode__ void boot_flash_lock_clear(void)
{
    int i;
    uint32_t data_out;

    for (i = 0; i < ARRAY_SIZE(fl_status); i++) {
        (void)boot_flash_zb_wps_disable(i);
        boot_flash_reg_set(i, 1, 0, BOOT_FLASH_SR1_LOCK_MASK, &data_out);
        boot_flash_reg_set(i, 2, 0, BOOT_FLASH_SR2_CMP, &data_out);
    }
    boot_flash_boot_lock_active = false;
}

void boot_flash_lock_boot(void)
{
    int r;
    uint32_t data_out;
    uint32_t sr1;
    uint32_t lock_size = boot_flash_lower_lock_cfg_get(boot_protect_area_size_get(), &sr1);

    if (lock_size == 0) {
        return;
    }

    (void)boot_flash_zb_wps_disable(0);

    /* ZB25VQ128D and EN25QX128A share this lower-array BP/TB/CMP encoding. */
    r = boot_flash_reg_set(0, 1, sr1, BOOT_FLASH_SR1_LOCK_MASK, &data_out);
    r |= boot_flash_reg_set(0, 2, 0, BOOT_FLASH_SR2_CMP, &data_out);
    boot_flash_boot_lock_active = (r == 0);
}

__boot_flash_ramcode__ void boot_flash_lock_resume(void)
{
    int i;
    uint32_t data_out;

    for (i = 0; i < ARRAY_SIZE(fl_status); i++) {
        boot_flash_reg_set(i, 1, fl_status[i].register_1, BOOT_FLASH_SR1_LOCK_MASK, &data_out);
        boot_flash_reg_set(i, 2, fl_status[i].register_2, BOOT_FLASH_SR2_CMP, &data_out);
    }
    boot_flash_boot_lock_active = false;
}

__boot_flash_ramcode__ void boot_flash_session_begin(void)
{
    if (boot_flash_session_depth == 0) {
        if (!boot_flash_boot_lock_active) {
            boot_flash_lock_clear();
        }
        flash_write_protection_set(&flash_dev, false);
    }

    boot_flash_session_depth++;
}

__boot_flash_ramcode__ void boot_flash_session_end(void)
{
    if (boot_flash_session_depth == 0) {
        return;
    }

    boot_flash_session_depth--;
    if (boot_flash_session_depth == 0) {
        flash_write_protection_set(&flash_dev, true);
        boot_flash_lock_resume();
    }
}

bool boot_flash_auto_unlock_mode_set(bool m)
{
    boot_flash_auto_unlock = m;

    return 0;
}

bool boot_flash_auto_unlock_mode_get(void)
{
    return boot_flash_auto_unlock;
}

__boot_flash_ramcode__ void boot_flash_read(uint8_t *src, uint8_t *dst, uint32_t size)
{
    if (src == NULL || dst == NULL || size == 0) {
        return;
    }

    memcpy(dst, src, size);
}

int boot_flash_id_get(uint32_t *id)
{
    int r = spirom_cmd_send(&flash_dev, SPIROM_CMD_RDID, 0x0, 0, NULL, (unsigned int *)id);

    if (r) {
        return -1;
    }

    *id &= SPIROM_ID_MASK;

    return 0;
}

int boot_flash_jedec_id_get(uint8_t idx, uint32_t *jedec_id)
{
    return boot_flash_jedec_id_read(idx, jedec_id);
}

const char *boot_flash_model_name_get(uint8_t idx)
{
    uint32_t jedec_id;

    if (boot_flash_jedec_id_get(idx, &jedec_id) != 0) {
        return "unknown";
    }

    return boot_flash_model_name(boot_flash_model_from_jedec_id(jedec_id));
}

int boot_flash_size_get(uint32_t *size)
{
    uint32_t jedec_id = 0;
    uint32_t capacity_id;
    int r = boot_flash_jedec_id_get(0, &jedec_id);

    if (r) {
        return -1;
    }

    capacity_id = jedec_id & 0xFFU;
    if (capacity_id == 0U || capacity_id >= 32U) {
        return -1;
    }

    *size = 1U << capacity_id;
#if CONFIG_DUAL_FLASH
    *size *= 2;
#endif

    return 0;
}

__boot_flash_ramcode__ int boot_flash_write(uint8_t *addr, uint8_t *data, uint32_t size)
{
    int r;
    bool own_session = (boot_flash_session_depth == 0);

    boot_watchdog_feed();

    if (own_session) {
        boot_flash_session_begin();
    }
    r = flash_write(&flash_dev, (off_t)(addr - 0x30000000), data, size);
    if (own_session) {
        boot_flash_session_end();
    }

    return r;
}

__boot_flash_ramcode__ int boot_flash_erase(uint8_t *addr, uint32_t size)
{
    int r = 0;
    bool own_session = (boot_flash_session_depth == 0);

    /* 大块擦除（几 MB 级别 app 分区）需要分段喂狗：以 sector 粒度循环，
     * 每轮重进 flash session，途中可以安全调用 boot_watchdog_feed（不在
     * flash session 内，指令取自 flash 没问题）。 */
    uint32_t erased = 0;
    while (erased < size) {
        uint32_t chunk = size - erased;
        if (chunk > BOOT_FLASH_ERASE_CHUNK) {
            chunk = BOOT_FLASH_ERASE_CHUNK;
        }

        boot_watchdog_feed();

        if (own_session) {
            boot_flash_session_begin();
        }
        r = flash_erase(&flash_dev, (off_t)(addr + erased - 0x30000000), chunk);
        if (own_session) {
            boot_flash_session_end();
        }
        if (r != 0) {
            break;
        }
        erased += chunk;
    }

    return r;
}
