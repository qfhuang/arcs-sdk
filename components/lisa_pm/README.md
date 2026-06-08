# LISA PM 框架

## 简介

LISA PM 是构建在 ARCS HAL PM 之上的统一电源管理抽象层。它向应用层提供系统级电源策略、引用计数式睡眠锁、唤醒原因归一化、应用级自动睡眠回调，以及可选的睡眠统计、WiFi 省电扩展与 phase-1 system PM 设备注册能力。

HAL PM 直接面向 SoC 暴露原子操作，使用门槛较高且接口形态在不同芯片间存在差异；lisa_pm 在其上抽象出与硬件无关的统一接口，让上层业务可以以"策略 + 锁 + 应用回调 + 设备回调"表达电源诉求，把硬件细节留在 porting 层。

## 主要特性

- **统一的系统电源策略**：`ACTIVE` 与 `AUTO_LIGHT_SLEEP` 两态，应用层与硬件解耦
- **引用计数系统睡眠锁**：`lisa_pm_lock_acquire` / `lisa_pm_lock_release` 嵌套调用安全
- **唤醒原因归一化**：把 SoC 原始 wakeup 位掩码映射到 `lisa_pm_wakeup_cause_t`（timer / RTC / BT / WiFi / GPIO / unknown）
- **应用级自动睡眠回调**：单实例 `before_sleep` / `after_wake`，用于显示屏电源等少量板级操作
- **可选睡眠统计**（`CONFIG_LISA_PM_STATS`）：累计睡眠时长、最大单次睡眠、各原因唤醒计数、占比
- **可选 WiFi 省电扩展**（`CONFIG_LISA_PM_WIFI`）：OFF / DTIM / LISTEN 模式与独立 WiFi 省电锁
- **Phase-1 system PM 设备注册**：通过 `lisa_pm_system_ops_t` 让设备参与睡眠决策与恢复
- **可选 ILM/DLM 自动 snapshot**（`CONFIG_LISA_PM_SNAPSHOT_DEFAULT_ILM_DLM`，默认 y）：深睡后 HAL 从 PSRAM 还原 `.itcm` / `.dtcm` / `.data`

## 架构概览

```text
┌──────────────────────────┐
│         应用层            │
├──────────────────────────┤
│   lisa_pm 公共接口        │  include/lisa_pm.h
├──────────────────────────┤
│   lisa_pm core            │  策略 / 锁 / 设备调度 / stats
├──────────────────────────┤
│   lisa_pm porting (SoC)   │  src/porting/<soc>/...
├──────────────────────────┤
│   ARCS HAL PM             │  pm.h
└──────────────────────────┘
```

## 核心 API 速查

下表所有 API 均返回 `int32_t`（0 表示成功，负值表示失败），表中省略返回类型。`bool` 返回的 API（如 `lisa_pm_is_sleep_blocked`、`lisa_pm_wifi_is_power_save_blocked`）单独标注。

### 系统初始化与策略

| API | 说明 |
|---|---|
| `lisa_pm_init(void)` | 初始化框架，注册 sleep hooks 并扫描 system PM 设备 |
| `lisa_pm_set_system_policy(policy)` | 设置 `ACTIVE` / `AUTO_LIGHT_SLEEP` 系统电源策略 |
| `lisa_pm_get_system_policy(void)` | 读取 lisa_pm 当前记录的系统电源策略 |

### 系统睡眠锁

| API | 说明 |
|---|---|
| `lisa_pm_lock_acquire(void)` | 获取一个系统睡眠锁引用（首次获取时下沉到 HAL） |
| `lisa_pm_lock_release(void)` | 释放一个系统睡眠锁引用（计数归零时下沉到 HAL） |
| `lisa_pm_lock_get_count(void)` | 读取当前系统睡眠锁引用计数 |
| `lisa_pm_is_sleep_blocked(void)` | 查询当前系统睡眠是否被锁阻塞 (bool) |

### 唤醒原因

| API | 说明 |
|---|---|
| `lisa_pm_get_wakeup_cause(void)` | 返回最近一次归一化后的唤醒原因 |

`lisa_pm_wakeup_cause_t` 枚举值：`LISA_PM_WAKEUP_TIMER` / `LISA_PM_WAKEUP_RTC` / `LISA_PM_WAKEUP_BT` / `LISA_PM_WAKEUP_WIFI` / `LISA_PM_WAKEUP_GPIO` / `LISA_PM_WAKEUP_UNKNOWN`。

### 应用级自动睡眠回调

| API | 说明 |
|---|---|
| `lisa_pm_sleep_callback_register(callback)` | 注册单实例应用级自动睡眠回调；注册时按值拷贝描述对象 |
| `lisa_pm_sleep_callback_unregister(void)` | 注销当前应用级自动睡眠回调 |

`lisa_pm_sleep_callback_t` 支持只填 `before_sleep` 或只填 `after_wake`，但二者不能同时为 `NULL`。该回调不参与睡眠决策，也没有返回值；如果需要阻止系统睡眠，应使用系统睡眠锁或 system PM 设备的 `check_idle`。

### 可选 stats 与 WiFi 扩展

| API | 说明 |
|---|---|
| `lisa_pm_get_stats(stats)` | 拷贝当前睡眠统计快照（`CONFIG_LISA_PM_STATS`） |
| `lisa_pm_reset_stats(void)` | 清零累计睡眠统计 |
| `lisa_pm_get_sleep_ratio(void)` | 返回睡眠时间占比，万分比单位 |
| `lisa_pm_wifi_set_ps_mode(mode, cfg)` | 设置 WiFi 省电模式（`CONFIG_LISA_PM_WIFI`） |
| `lisa_pm_wifi_get_ps_mode(void)` | 读取 lisa_pm 当前记录的 WiFi 省电模式 |
| `lisa_pm_wifi_lock_acquire(void)` | 获取一个 WiFi 省电锁引用 |
| `lisa_pm_wifi_lock_release(void)` | 释放一个 WiFi 省电锁引用 |
| `lisa_pm_wifi_lock_get_count(void)` | 读取当前 WiFi 省电锁引用计数 |
| `lisa_pm_wifi_is_power_save_blocked(void)` | 查询 WiFi 省电当前是否被锁阻塞 (bool) |

## 最小接入示例

```c
#include "lisa_pm.h"

int main(void)
{
    if (lisa_pm_init() < 0) {
        return -1;
    }

    /* 允许系统在空闲且无睡眠锁时自动进入轻睡眠 */
    lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP);

    while (1) {
        /* 关键事务前后用 lock 阻塞睡眠 */
        lisa_pm_lock_acquire();
        do_work();
        lisa_pm_lock_release();
    }

    return 0;
}
```

## 应用级睡眠回调示例

自动轻睡眠场景下，应用可用单实例回调在实际睡眠前后做少量板级动作，例如关闭 / 打开显示屏电源：

```c
#include "lisa_pm.h"

static void board_display_sleep(void *user_data)
{
    (void)user_data;
    board_display_power_off();
}

static void board_display_wake(void *user_data)
{
    (void)user_data;
    board_display_power_on();
}

int app_pm_init(void)
{
    static const lisa_pm_sleep_callback_t sleep_cb = {
        .before_sleep = board_display_sleep,
        .after_wake = board_display_wake,
        .user_data = NULL,
    };

    int32_t ret = lisa_pm_init();
    if (ret != 0) {
        return ret;
    }

    ret = lisa_pm_sleep_callback_register(&sleep_cb);
    if (ret != 0) {
        return ret;
    }

    return lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP);
}
```

当前实现复用 system PM 受管设备 hook：`before_sleep` 在设备 `prepare_suspend` 之前调用，`after_wake` 在设备 `resume_restore` 之后调用。回调处于 PM 关键路径，应只做短小、确定、不可阻塞的硬件操作。

## 配置说明

### Kconfig 选项总表

| 选项 | 默认 | 依赖 | 说明 |
|---|---|---|---|
| `LISA_PM` | n | —— | 启用 LISA PM 框架（顶级开关），自动 `select ARCS_HAL_PM` |
| `LISA_PM_STATS` | y | `LISA_PM` | 通过 PM hook 收集睡眠 / 唤醒统计 |
| `LISA_PM_DEVICE_RUNTIME` | n | `LISA_PM` | phase-2 runtime PM 占位，当前不要打开 |
| `LISA_PM_SYSTEM_DEVICE_MAX` | 8 | `LISA_PM` | 内部 system PM 设备表容量上限 |
| `LISA_PM_WIFI` | y | `LISA_PM` && `LISA_WIFI` | 启用 `lisa_pm_wifi_*` 省电模式与省电锁接口 |
| `LISA_PM_DEVICE_MAX` | 8 | `LISA_PM_DEVICE_RUNTIME` | phase-2 runtime PM 设备表容量上限 |
| `LISA_PM_SNAPSHOT_DEFAULT_ILM_DLM` | y | `LISA_PM` | lisa_pm init 时自动把 `.itcm` / `.dtcm` / `.data` 注册到 HAL snapshot |

### 依赖关系

- `LISA_PM` 自动 `select ARCS_HAL_PM`，无需上层手动打开 HAL
- `LISA_PM_WIFI` `depends on LISA_WIFI`，未启用 `CONFIG_LISA_WIFI` 时该选项不可见
- `LISA_PM_DEVICE_MAX` `depends on LISA_PM_DEVICE_RUNTIME`，仅当打开 phase-2 占位选项时才出现
- `LISA_PM_SNAPSHOT_DEFAULT_ILM_DLM` 在 `CONFIG_MEM_ILM_SIZE == 0` 时无效（无 ILM 段可注册）

## 注意事项

1. **LISTEN 模式 timing**：`lisa_pm_wifi_set_ps_mode(LISA_PM_WIFI_PS_LISTEN, &cfg)` 必须在 `wifi_sta_connect()` 之前至少调用一次，否则 `listen_interval` 不会下发到 chip，STA 仍按默认 1 个 beacon interval 唤醒，等同于完全没有省电。典型做法是在 WiFi 初始化完成回调里、发起 connect 前先调一次锁住 listen_interval。
2. **不要重复调 `pm_register_gpio_retention`**：作为 console 的 `lisa_uart`（典型 PA4/PA5）已经在驱动层通过声明式 system PM 接入注册过 GPIO retention；应用再调一次会形成双重注册。
3. **phase-1 与 phase-2 边界**：当前 `lisa_pm` 提供的是 phase-1 system PM 设备注册；`CONFIG_LISA_PM_DEVICE_RUNTIME` 是 phase-2 runtime PM 的占位，默认 n，新代码暂不要依赖。
4. **应用睡眠回调限制**：`lisa_pm_sleep_callback_t` 回调在自动睡眠关键路径执行，必须短小、不可无限等待，不应调用 mutex / event / 文件系统 / 网络 / 大块 malloc 等可能阻塞的 API。
5. **stats 占比单位**：`lisa_pm_get_sleep_ratio()` 返回万分比，例如 `5234` 表示 52.34%。

