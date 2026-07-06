# LISA PM 双核模式

## 范围

本文只描述 ARCS AP/CP runtime 双核 PM 模式下的 `lisa_pm` 行为。该模式要求 AP 固件和 CP 固件同时运行，并通过 IPC 与 HAL PM 共享低功耗状态；AP 不是睡眠前被关闭、唤醒后再临时拉起的 boot-shim。

典型工程形态：

- AP：`remote/` 子工程独立产出 AP 固件，负责冷启动时引导 CP，并作为 PM 对端核心保持运行。
- CP：主工程运行 WiFi/LWIP/业务逻辑，满足空闲条件后把 `lisa_pm` 策略切到 `AUTO_LIGHT_SLEEP`。
- AP/CP：两侧都调用 `lisa_pm_init()`，底层 HAL PM 通过 AMP shared memory 共享 `pm_config`、`sleep_cfg`、双核状态和最近唤醒原因。

参考示例：

- `samples/subsys/lisa_pm/dual_core/basic/`
- `samples/subsys/lisa_pm/dual_core/gpio_wakeup/`

## 双核配置

### AP 侧 remote 固件

AP 侧是 IPC master，lisa_pm 默认配置为 HAL PM 非 primary 核（`CONFIG_LISA_PM_CORE_PRIMARY=n`，对应 `PM_CORE_PRIMARY=0`）。AP 需要初始化 IPC 和 `lisa_pm`，但不需要设置 `CONFIG_LISA_PM_DUAL_CORE`。

```ini
CONFIG_ARCS_AP_CORE=y
CONFIG_ARCS_HAL_IPC=y
CONFIG_ARCS_HAL_IPC_MASTER=y
CONFIG_LISA_PM=y
CONFIG_LISA_PM_CORE_PRIMARY=n
CONFIG_ARCS_HAL_PM_DEBUG=y
```

### CP 侧主固件

CP 侧是 IPC slave，lisa_pm 默认配置为 HAL PM primary 核（`CONFIG_LISA_PM_CORE_PRIMARY=y`，对应 `PM_CORE_PRIMARY=1`）。CP 必须打开 `CONFIG_LISA_PM_DUAL_CORE`，避免 `CONFIG_LISA_PM` 在 CP 工程中选择 `CONFIG_ARCS_HAL_PM_CLOSE_AP`。

```ini
CONFIG_ARCS_CP_CORE=y
CONFIG_ARCS_HAL_IPC=y
CONFIG_ARCS_HAL_IPC_SLAVE=y
CONFIG_LISA_PM=y
CONFIG_LISA_PM_CORE_PRIMARY=y
CONFIG_LISA_PM_DUAL_CORE=y
CONFIG_ARCS_HAL_PM_DEBUG=y
```

关键约束：

| 配置 | 双核模式要求 |
|---|---|
| `CONFIG_ARCS_HAL_IPC` | AP/CP 两侧都打开；HAL 由此进入 `CONFIG_CORE_NUM=2` 路径 |
| `CONFIG_LISA_PM` | AP/CP 两侧都打开；内部 `select ARCS_HAL_PM` 与 `ARCS_HAL_VRTC` |
| `CONFIG_LISA_PM_DUAL_CORE` | CP 侧打开；声明 AP 是运行中的 PM 对端核心 |
| `CONFIG_ARCS_HAL_PM_CLOSE_AP` | 双核模式保持关闭；不能在睡眠前关闭 AP 子系统 |
| `CONFIG_PM_SNAPSHOT_PSRAM_SIZE` | 预留 HAL snapshot 区；ILM/DLM/SRAM 用量增加时需同步放大 |
| `CONFIG_LISA_PM_SNAPSHOT_DEFAULT_ILM_DLM` | 默认开启；存在 ILM 时自动注册 ILM/DLM snapshot |
| `CONFIG_LISA_PM_SNAPSHOT_DEFAULT_SRAM` | 默认开启；存在 ILM 时自动注册非 AON SRAM `0x20050000..0x200C0000` snapshot |

## 初始化路径

`lisa_pm_init()` 是幂等入口，AP/CP 两侧都可以安全调用。当前实现的初始化顺序如下：

1. 创建并获取 `lisa_pm` 内部状态锁。
2. 调用 ARCS porting init：先 `vrtc_init()`，再 `pm_init()`。
3. 当 `CONFIG_MEM_ILM_SIZE > 0` 时进入默认 snapshot 注册函数；函数内分别按 `CONFIG_LISA_PM_SNAPSHOT_DEFAULT_ILM_DLM` 和 `CONFIG_LISA_PM_SNAPSHOT_DEFAULT_SRAM` 注册 ILM/DLM 与 SRAM 区域。
4. 将当前 `lisa_pm` 策略下发到 HAL PM，默认是 `ACTIVE`。
5. 注册统计 hook（`CONFIG_LISA_PM_STATS` 时，占用 `PM_HOOK_ID_0`）。
6. 注册框架 hook（占用 `PM_HOOK_ID_1`）。
7. 注册一个 HAL 受管设备入口（`PM_DEV_ID_UART`），用于承载 `lisa_pm` 的 system PM 分发。
8. 扫描 `lisa_device` 中带 `system_ops` 的设备，并复制 `(name, ops, ctx)` 到 `lisa_pm` 内部表。

ARCS SRAM 地址空间从 `0x20000000` 开始，总大小 `0xC0000` 字节。其中前 `320 KiB`（`0x20000000..0x20050000`）属于 AON 域，睡眠后保持供电；默认 SRAM snapshot 只覆盖后段非 AON 区域 `0x20050000..0x200C0000`。

双核共享状态来自 `amp_shared_info.pm_data`：

```text
pm_data.config              当前 HAL PM 配置
pm_data.sleep_cfg           唤醒源、GPIO mask、timer 等睡眠配置
pm_data.core_ctx[]          每个核心的 state / cross_core_lock
pm_data.last_wakeup_cause   最近一次 AON 唤醒原因
```

## AUTO_LIGHT_SLEEP 行为

应用调用：

```c
lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP);
```

ARCS porting 会把该策略转换为：

```c
pm_config_t config = {
    .mode = PM_MODE_LIGHT_SLEEP,
    .clock_level = PM_CLOCK_LEVEL0,
};
pm_set_config(&config);
```

当前 ARCS HAL 的 `PM_MODE_LIGHT_SLEEP` 走深睡恢复流程模拟轻睡眠语义：应用看到的是自动轻睡策略，但硬件上除 AON/保留域外，其它模块会掉电。需要跨睡眠保留的代码或数据必须依赖 HAL snapshot、AON/保留内存或设备自己的 `resume_restore()` 重建。

AON/保留资源按当前实现理解为：

| 资源 | 睡眠期间状态 |
|---|---|
| GPIOB | AON 域，可作为 GPIOB_00..09 唤醒源 |
| SRAM 前 320K | 保持供电 |
| PSRAM | 保持供电，可承载 snapshot 镜像 |
| RTC / VRTC | 保持运行，可作为 timer / RTC 唤醒来源 |
| WiFi | 保持低功耗协同能力，可作为 WiFi 唤醒来源 |

## 双核睡眠/唤醒协同

当前 `dual_core` 示例中，AP remote 固件通过 `CONFIG_LISA_PM_CORE_PRIMARY=n` 对应 HAL PM 的非 primary 核（`PM_CORE_PRIMARY=0`）；CP 主固件通过 `CONFIG_LISA_PM_CORE_PRIMARY=y` 对应 HAL PM 的 primary 核（`PM_CORE_PRIMARY=1`）。这里的 primary 是 HAL PM 角色，不等同于 AP/CP 名称：primary 核负责最终配置 AON/PMU 并触发硬件睡眠，非 primary 核负责先进入 idle 并通过 shared state 放行 primary 核。

### 睡眠准入条件

HAL PM 的睡眠准入由 `pm_can_sleep()` 判断，核心条件包括：

- 当前策略必须是 `PM_MODE_LIGHT_SLEEP`。
- `pm_env.lock_bits` 必须为 0；`lisa_pm_lock_acquire()` 会设置 `PM_LOCK_APP` 阻止睡眠。
- 双核模式下，本核心的 `cross_core_lock` 必须为 0。
- PM primary 核还会检查 `vrtc_is_allow_sleep()`。
- 所有 system PM 设备必须空闲；设备 `check_idle()` 返回 `1` 表示允许睡眠，返回 `0` 表示设备忙、阻止本轮睡眠。

如果任一条件不满足，本轮 idle 只执行普通 `WFI`，不会进入深睡恢复路径。

### 睡眠流程

```text
CP 业务线程
  -> WiFi/IP ready
  -> net_enable_keep_alive()
  -> lisa_pm_set_system_policy(AUTO_LIGHT_SLEEP)
     -> shared pm_data.config.mode = PM_MODE_LIGHT_SLEEP

AP / CP 各自进入 FreeRTOS idle
  -> vPortSuppressTicksAndSleep()
  -> pm_can_sleep()
```

非 primary 核（当前示例为 AP）先进入 idle 等待：

1. 执行 HAL enter hook，进而触发 `lisa_pm` 的 app `before_sleep` 与设备 `prepare_suspend`。
2. 保存本核寄存器上下文、IPC IRQ 配置和 GPIO retention 状态。
3. 设置本核 wakeup entry 为 `__light_sleep_entry`。
4. 如启用 PSRAM snapshot，保存本核 snapshot 并 flush cache。
5. 将自身 `core_ctx[state]` 置为 `PM_CORE_STATE_IDLE`。
6. 调用 `pm_allow_other_core_sleep()` 清除对端 `cross_core_lock`，表示“我已准备好，primary 可以继续睡”。
7. 发送 `IPC_SIG_ENTER_IDLE`，把 WFI 模式切到 deep sleep，并执行 `__light_sleep_save()`。
8. 进入等待，直到 primary 核完成唤醒恢复后通过 IPC 唤醒本核。

primary 核（当前示例为 CP）在对端放行后负责真正触发硬件睡眠：

1. 再次检查自己的 `cross_core_lock`，如果仍为 1，放弃深睡并回到普通 WFI。
2. 执行 HAL enter hook，进而触发 `lisa_pm` 的 app `before_sleep` 与设备 `prepare_suspend`。
3. 保存本核上下文，清除 AON wake cause，保存 BootClock。
4. 配置 AON 唤醒源：WiFi、timer、GPIOB_00..09 等都写入共享 `sleep_cfg` 后由 primary 下发。
5. 设置本核 wakeup entry 为 `__light_sleep_entry`，配置 RAM retention。
6. 如启用自动 timer，设置 VRTC local timer。
7. 配置 PMU deep sleep mode；如启用 PSRAM snapshot，保存 snapshot 并让 PSRAM 进入 sleep。
8. 执行 `__light_sleep_save()`，系统进入由 AON 唤醒源控制的低功耗状态。

### 唤醒流程

唤醒源来自 AON 域，例如 WiFi、GPIOB、timer 或 RTC。primary 核先完成基础硬件恢复并通知非 primary 核，随后两个核各自执行 exit handler 恢复 `lisa_pm` 设备状态：

primary 核恢复流程：

1. 从 wakeup entry 进入 `pm_sleep_startup()`。
2. 恢复 RAM power、BootClock、cache、PSRAM 和 snapshot 区域。
3. 读取 AON wake cause，写入共享 `pm_data.last_wakeup_cause`，并设置本地 `pm_wakeup_cause`。
4. 回到 `pm_light_sleep()` 后恢复寄存器上下文、IPC IRQ 和 GPIO retention。
5. 执行 HAL device `on_wake` handler；当前 `lisa_pm` porting 不使用该回调，`.on_wake = NULL`。
6. 如果发现对端 state 是 `PM_CORE_STATE_STARTUP`，发送 `IPC_SIG_WAKEUP` 唤醒非 primary 核。
7. 恢复 SysTimer / tick。
8. 执行 HAL exit handler：先执行 device `on_exit`，这里会进入 `lisa_pm_framework_device_on_wake()`，完成 wakeup-cause 更新、`lisa_device resume_restore()`，并投递 app `after_wake` 到 lisa_pm 内部任务；再执行 common `on_exit`，完成 stats / framework 的统计与唤醒原因更新。

非 primary 核恢复流程：

1. 从 wakeup entry 进入 `pm_sleep_startup()` 后，先把自身 state 置为 `PM_CORE_STATE_STARTUP`。
2. 恢复 IPC IRQ，然后 WFI 等待 primary 核发送 `IPC_SIG_WAKEUP`。
3. 收到 IPC 后 ack mailbox IRQ，继续恢复 cache、snapshot、copy table 和本核上下文。
4. 通过共享 `last_wakeup_cause` 或 VRTC alert 得到本轮唤醒原因。
5. 回到 `pm_light_sleep()` 后调用 `pm_prevent_other_core_sleep()`，重新置位对端 `cross_core_lock`，防止下一轮 primary 在本核未准备好时直接睡。
6. 将自身 state 置回 `PM_CORE_STATE_ACTIVE`，恢复浅 WFI 模式。
7. 执行本核 HAL exit handler，恢复本核 `lisa_pm` 设备状态并继续运行任务。

整体时序可以概括为：

```text
AP(non-primary) idle -> 清 CP cross_core_lock -> IPC_SIG_ENTER_IDLE -> 等待
CP(primary)      idle -> 检查 cross_core_lock=0 -> 配置 AON/PMU -> deep sleep
AON wake source       -> CP 先恢复 -> CP 发送 IPC_SIG_WAKEUP -> AP 继续恢复
AP 恢复完成            -> 重新置位 CP cross_core_lock -> AP/CP 都回到 ACTIVE
```

## PM 回调执行顺序

`lisa_pm` 在 HAL 中注册两类回调：

| HAL 类型 | `lisa_pm` 用途 |
|---|---|
| common hook `PM_HOOK_ID_0` | stats enter/exit，统计睡眠时长和唤醒原因 |
| common hook `PM_HOOK_ID_1` | 框架 enter/exit，维护最近一次归一化唤醒原因 |
| device `PM_DEV_ID_UART` | 承载应用睡眠回调和所有 `lisa_device` system PM 回调 |

进入睡眠时，HAL 先执行 common hook，再执行 device hook：

```text
stats enter
framework enter
app before_sleep
lisa_device prepare_suspend
```

唤醒恢复时，HAL 先执行 device hook，再执行 common hook：

```text
framework device on_exit 更新 wakeup-cause
lisa_device resume_restore
投递 app after_wake 到 lisa_pm 内部任务
stats/framework common exit 更新统计和 wakeup-cause
lisa_pm 内部任务执行 app after_wake
```

注意：ARCS porting 注册 `pm_handler_ops_t` 时设置 `.on_wake = NULL`，`lisa_pm` 的设备恢复走 `.on_exit`。`on_wake` 在当前 HAL 中不是应用/设备通用恢复入口，不应把 `lisa_pm` 的恢复逻辑挂到该回调上。

## System PM 设备契约

驱动通过 `lisa_device` 暴露 `lisa_pm_system_ops_t` 后，会在 `lisa_pm_init()` 阶段被自动发现并注册。

```c
typedef struct {
    int32_t (*check_idle)(void *ctx);
    int32_t (*prepare_suspend)(void *ctx);
    int32_t (*resume_restore)(void *ctx);
} lisa_pm_system_ops_t;
```

回调语义：

| 回调 | 语义 |
|---|---|
| `check_idle()` | 只读检查，不能阻塞；返回 `1` 表示设备空闲，返回 `0` 表示设备忙、阻止本轮睡眠 |
| `prepare_suspend()` | 睡眠前释放或关闭硬件状态；不得销毁 mutex/semaphore 等 OS 对象 |
| `resume_restore()` | 唤醒后重建 HAL/寄存器/pinmux 状态；必要时要求业务重新配置通道或 IRQ |

实现要求：

- PM 关键路径中不要等待 mutex/event，不要做文件系统、网络或大块堆分配。
- `prepare_suspend()` 与 `resume_restore()` 必须能在 IRQ 已关闭或调度受限的上下文中快速完成。
- 设备业务正在传输时，`check_idle()` 应返回 `0`，让系统本轮只执行 WFI 而不进入深睡恢复路径。

## 应用级睡眠回调

应用可注册单实例 `lisa_pm_sleep_callback_t`，用于少量板级动作，例如关闭显示屏电源或拉低外设使能脚。

```c
static void board_before_sleep(void *user_data)
{
    (void)user_data;
    board_display_power_off();
}

static void board_after_wake(void *user_data, lisa_pm_wakeup_cause_t cause)
{
    (void)user_data;
    (void)cause;
    board_display_power_on();
}

static const lisa_pm_sleep_callback_t sleep_cb = {
    .before_sleep = board_before_sleep,
    .after_wake = board_after_wake,
    .user_data = NULL,
};

lisa_pm_sleep_callback_register(&sleep_cb);
```

限制：

- 当前只支持一个应用回调实例。
- `before_sleep` / `after_wake` 可只填一个，但不能同时为 `NULL`。
- 回调不参与睡眠决策；需要阻止睡眠时使用 `lisa_pm_lock_acquire()` 或设备 `check_idle()`。
- `before_sleep` 运行在 PM enter 关键路径中，必须短小、确定、不可阻塞。
- `after_wake` 运行在 lisa_pm 内部任务上下文中，可调用普通任务上下文允许的业务 API。
- after-wake 任务栈大小和优先级可通过 `CONFIG_LISA_PM_AFTER_WAKE_TASK_STACK_SIZE`、`CONFIG_LISA_PM_AFTER_WAKE_TASK_PRIORITY` 配置。

## WiFi 省电协同

双核 PM 常见入口是 CP 侧 WiFi STA 连接后进入 `AUTO_LIGHT_SLEEP`。推荐顺序：

```c
lisa_pm_init();

lisa_pm_wifi_ps_config_t ps_cfg = {
    .listen_interval = 10,
};
lisa_pm_wifi_set_ps_mode(LISA_PM_WIFI_PS_LISTEN, &ps_cfg);

wifi_sta_connect(ssid, pwd);

/* DHCP/IP ready 后 */
net_enable_keep_alive();
lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP);
```

注意事项：

- `LISA_PM_WIFI_PS_LISTEN` 的 `listen_interval` 有效范围是 1..19，默认值是 10。
- LISTEN 参数必须在 `wifi_sta_connect()` 前设置，否则 listen interval 不会下发到 WiFi chip。
- `lisa_pm_wifi_lock_acquire()` / `release()` 只控制 WiFi PS 锁，不等同于系统睡眠锁。
- 关键系统事务需要阻止整机睡眠时，应使用 `lisa_pm_lock_acquire()` / `release()`。

## 唤醒原因

`lisa_pm_get_wakeup_cause()` 返回最近一次归一化后的 `lisa_pm_wakeup_cause_t`：

```text
LISA_PM_WAKEUP_TIMER
LISA_PM_WAKEUP_RTC
LISA_PM_WAKEUP_BT
LISA_PM_WAKEUP_WIFI
LISA_PM_WAKEUP_GPIO
LISA_PM_WAKEUP_UNKNOWN
```

ARCS porting 使用 AON `PMU_WAKEUP_*` ISR 位做映射，注意它和 `pm_sleep_config_t.wakeup_src_mask` 使用的 `PM_WAKEUP_*` 是两个不同 namespace。GPIO 唤醒用 `PMU_WAKEUP_GPIOB_00..09` 合并映射为 `LISA_PM_WAKEUP_GPIO`。

## 最小接入骨架

AP 侧：

```c
int main(void)
{
    boot_cp_from_flash();

    if (lisa_pm_init() != 0) {
        return -1;
    }

    start_ap_context_task();

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}
```

CP 侧：

```c
int main(void)
{
    if (lisa_pm_init() != 0) {
        return -1;
    }

    wifi_init();
    lisa_pm_wifi_ps_config_t ps_cfg = { .listen_interval = 10 };
    lisa_pm_wifi_set_ps_mode(LISA_PM_WIFI_PS_LISTEN, &ps_cfg);
    wifi_sta_connect(ssid, pwd);

    wait_until_ip_ready();
    net_enable_keep_alive();
    lisa_pm_set_system_policy(LISA_PM_SYSTEM_POLICY_AUTO_LIGHT_SLEEP);

    while (1) {
        LOGI("wake=%d", lisa_pm_get_wakeup_cause());
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
```

## 调试检查表

1. AP/CP 是否都启用了 `CONFIG_ARCS_HAL_IPC`，且 master/slave 与固件角色一致。
2. CP 是否启用了 `CONFIG_LISA_PM_DUAL_CORE`，并确认 `CONFIG_ARCS_HAL_PM_CLOSE_AP=n`。
3. AP/CP 的 flash、PSRAM 地址是否与 `remote/memap.h`、主工程 `prj.conf` 一致。
4. CP 是否在 WiFi 连接前设置 LISTEN PS，并在 IP ready 后才切到 `AUTO_LIGHT_SLEEP`。
5. 是否存在未释放的 `lisa_pm_lock_acquire()` 或设备 `check_idle()` 持续返回 `0`。
6. GPIO 唤醒是否只使用 GPIOB_00..09，并确认进入睡眠前不处于已触发电平。
