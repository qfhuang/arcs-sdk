# WDT 驱动

基于 lisa_device 框架的看门狗定时器（Watchdog Timer）设备驱动，为 ARCS 与 Venusa 平台提供统一的看门狗管理接口。

## 功能特性

- **设备支持**:
  - `wdt0` 核内看门狗定时器控制器
    - ARCS: 使用 `WDT()` HAL 资源，实际 AP/CP WDT 由 `BOOT_HARTID` 决定
    - Venusa: 使用 `WDT()` HAL 资源，实际 core WDT 由 `BOOT_HARTID` 决定
  - `wdt_aon` AON 域看门狗（仅 ARCS，需 `CONFIG_LISA_WDT_ARCS_AON=y`）
    - 使用 `AON_WDT()` HAL 资源，单阶段，支持不经过中断的硬件复位
- **两阶段超时机制**: `wdt0` 支持中断阶段和复位阶段两阶段超时保护
- **灵活配置**: 支持毫秒级超时时间配置，自动转换为硬件可配置值
- **状态查询**: 支持查询看门狗运行状态和剩余时间
- **回调支持**: 支持超时中断回调函数，可在超时前执行恢复操作
- **线程安全**: 内部使用互斥锁保护并发访问

## 配置选项

在 Kconfig 中启用驱动：

```kconfig
CONFIG_LISA_WDT=y

# 可选：额外注册 ARCS 的 AON 看门狗设备 wdt_aon
CONFIG_LISA_WDT_ARCS_AON=y
# wdt_aon 的复位域，二选一（默认 CORE）
CONFIG_LISA_WDT_ARCS_AON_RST_CORE=y
# CONFIG_LISA_WDT_ARCS_AON_RST_PMU=y
```

`CONFIG_LISA_WDT_ARCS_AON` 只增加一个设备，不影响 `wdt0`——ARCS 上 `wdt0` 始终随
`CONFIG_SOC_ARCS` 编入，两者并存。并存的静态开销约 100 字节（`wdt_aon` 的 priv 与
设备实例），SRAM 吃紧的工程需要留意。

## API 接口

### 配置接口

```c
int lisa_wdt_setup(lisa_device_t *dev, const lisa_wdt_config_t *config);
```

**重要**: 必须先调用 `lisa_wdt_setup()` 配置设备后，才能使用下面的功能 API。

### 控制接口

```c
int lisa_wdt_start(lisa_device_t *dev);
int lisa_wdt_stop(lisa_device_t *dev);
int lisa_wdt_feed(lisa_device_t *dev);
```

### 查询接口

```c
int lisa_wdt_get_state(lisa_device_t *dev, lisa_wdt_state_t *state);
int lisa_wdt_get_remaining_time(lisa_device_t *dev, uint32_t *remaining_ms);
```

### 回调接口

```c
int lisa_wdt_set_callback(lisa_device_t *dev, lisa_wdt_callback_t callback, void *user_data);
```

## 配置参数说明

### lisa_wdt_config_t 结构体

看门狗配置使用两阶段超时机制：

```c
typedef struct {
    uint32_t int_timeout_ms;    /* 中断超时时间（毫秒），从启动开始计算 */
    uint32_t rst_timeout_ms;    /* 复位超时时间（毫秒），硬件配置参数 */
} lisa_wdt_config_t;
```

**重要说明**:
- **中断即复位**: 中断触发时，系统已经进入复位流程。中断回调执行后，系统会立即或很快复位，**没有独立的复位阶段窗口**
- **必须在中断前喂狗**: 必须在中断发生之前，在非中断上下文中（如主循环、任务等）及时喂狗。**不能在中断回调中喂狗**，因为此时系统已经进入复位流程
- `int_timeout_ms`: 从启动开始计算，到达此时间未喂狗会触发中断
- `rst_timeout_ms`: 硬件复位时间配置参数，用于硬件内部复位时序控制

**示例**: 配置 `int_timeout_ms = 1000`, `rst_timeout_ms = 500`
- 启动后 1 秒未喂狗 → 触发中断（系统进入复位流程）
- 中断回调执行后 → 系统很快复位
- **必须在 1 秒内喂狗**，否则系统会复位

### 超时时间精度

**重要**: 由于硬件使用 2^N 倍时钟周期配置，实际超时时间可能与配置值存在偏差。

- 驱动会自动将配置的毫秒值转换为最接近的硬件可配置值（向上取整）
- 例如：配置 500ms，实际可能使用 512ms（2^14 / 32K ≈ 512ms）
- 实际超时时间总是**大于或等于**配置值，确保不会提前超时
- 建议在应用层预留足够的时间余量

**超时时间范围**（32K 时钟源，默认）:

**中断阶段可选值**（16个）:

| 枚举值 | 时钟周期数 (2^N) | 实际时间 (ms) |
|--------|-----------------|--------------|
| int_time_6 | 2^6 = 64 | 2.00 |
| int_time_8 | 2^8 = 256 | 8.00 |
| int_time_10 | 2^10 = 1,024 | 32.00 |
| int_time_11 | 2^11 = 2,048 | 64.00 |
| int_time_12 | 2^12 = 4,096 | 128.00 |
| int_time_13 | 2^13 = 8,192 | 256.00 |
| int_time_14 | 2^14 = 16,384 | 512.00 |
| int_time_15 | 2^15 = 32,768 | 1,024.00 |
| int_time_17 | 2^17 = 131,072 | 4,096.00 |
| int_time_19 | 2^19 = 524,288 | 16,384.00 |
| int_time_21 | 2^21 = 2,097,152 | 65,536.00 |
| int_time_23 | 2^23 = 8,388,608 | 262,144.00 |
| int_time_25 | 2^25 = 33,554,432 | 1,048,576.00 |
| int_time_27 | 2^27 = 134,217,728 | 4,194,304.00 |
| int_time_29 | 2^29 = 536,870,912 | 16,777,216.00 |
| int_time_31 | 2^31 = 2,147,483,648 | 67,108,864.00 |

**复位阶段可选值**（8个）:

| 枚举值 | 时钟周期数 (2^N) | 实际时间 (ms) |
|--------|-----------------|--------------|
| rst_time_7 | 2^7 = 128 | 4.00 |
| rst_time_8 | 2^8 = 256 | 8.00 |
| rst_time_9 | 2^9 = 512 | 16.00 |
| rst_time_10 | 2^10 = 1,024 | 32.00 |
| rst_time_11 | 2^11 = 2,048 | 64.00 |
| rst_time_12 | 2^12 = 4,096 | 128.00 |
| rst_time_13 | 2^13 = 8,192 | 256.00 |
| rst_time_14 | 2^14 = 16,384 | 512.00 |

## 使用示例

### 复位模式示例

```c
#include "lisa_wdt.h"
#include "lisa_device.h"

// 1. 获取 WDT 设备
lisa_device_t *wdt = lisa_device_get("wdt0");
if (!lisa_device_ready(wdt)) {
    return -1;  // 设备未就绪
}

// 2. 配置看门狗：中断超时 300ms，复位超时 200ms
lisa_wdt_config_t config = {
    .int_timeout_ms = 300,  // 中断超时时间（必须在此时限内喂狗）
    .rst_timeout_ms = 200,  // 硬件复位时间配置参数
};
int ret = lisa_wdt_setup(wdt, &config);
if (ret != LISA_DEVICE_OK) {
    return -1;  // 配置失败
}

// 3. 启动看门狗
ret = lisa_wdt_start(wdt);
if (ret != LISA_DEVICE_OK) {
    return -1;  // 启动失败
}

// 4. 在主循环中定期喂狗
while (1) {
    // 执行主要任务
    do_main_task();

    // 喂狗（每 200ms 喂一次，确保在 300ms 中断超时之前）
    // 注意：实际超时时间可能略大于配置值，已预留余量
    lisa_wdt_feed(wdt);

    lisa_os_sleep_ms(200);
}
```

### 中断模式示例

```c
#include "lisa_wdt.h"
#include "lisa_device.h"

static lisa_device_t *g_wdt = NULL;

// 超时回调函数（在中断上下文中执行）
// 注意：中断触发时系统已进入复位流程，回调执行后系统会很快复位
// 不能在回调中喂狗，必须在中断发生之前在其他地方（如主循环）及时喂狗
void wdt_timeout_callback(void *user_data)
{
    printf("WDT timeout! System will reset soon...\n");

    // 执行最后的恢复操作：保存关键数据、记录日志等
    // 注意：操作必须非常快速，因为系统很快会复位
    save_critical_data();
    log_error();

    // 警告：不能在回调中喂狗，此时系统已进入复位流程
}

int main(void)
{
    // 1. 获取 WDT 设备
    g_wdt = lisa_device_get("wdt0");
    if (!lisa_device_ready(g_wdt)) {
        return -1;
    }

    // 2. 配置看门狗：中断超时 1000ms，复位超时 500ms
    lisa_wdt_config_t config = {
        .int_timeout_ms = 1000,  // 1 秒后触发中断（必须在此时间内喂狗）
        .rst_timeout_ms = 500,   // 硬件复位时间配置参数
    };
    int ret = lisa_wdt_setup(g_wdt, &config);
    if (ret != LISA_DEVICE_OK) {
        return -1;
    }

    // 3. 设置超时回调
    ret = lisa_wdt_set_callback(g_wdt, wdt_timeout_callback, g_wdt);
    if (ret != LISA_DEVICE_OK) {
        return -1;
    }

    // 4. 启动看门狗
    ret = lisa_wdt_start(g_wdt);
    if (ret != LISA_DEVICE_OK) {
        return -1;
    }

    // 5. 在主循环中定期喂狗（必须在中断发生之前喂狗）
    while (1) {
        do_main_task();

        // 每 800ms 喂一次狗，小于 1000ms 中断超时时间
        // 必须在中断发生之前喂狗，不能在中断回调中喂狗
        lisa_wdt_feed(g_wdt);
        lisa_os_sleep_ms(800);
    }
}
```

### 状态查询示例

```c
#include "lisa_wdt.h"

// 查询看门狗状态
lisa_wdt_state_t state;
int ret = lisa_wdt_get_state(wdt, &state);
if (ret == LISA_DEVICE_OK) {
    switch (state) {
        case LISA_WDT_STATE_IDLE:
            printf("WDT is idle\n");
            break;
        case LISA_WDT_STATE_RUNNING:
            printf("WDT is running\n");
            break;
        case LISA_WDT_STATE_EXPIRED:
            printf("WDT has expired\n");
            break;
    }
}

// 获取剩余时间（注意：当前 ARCS/Venusa HAL 不支持直接读取，返回配置值）
uint32_t remaining_ms;
ret = lisa_wdt_get_remaining_time(wdt, &remaining_ms);
if (ret == LISA_DEVICE_OK) {
    printf("Remaining time: %u ms\n", remaining_ms);
}
```

## AON 看门狗设备 `wdt_aon`（仅 ARCS）

`wdt_aon` 与 `wdt0` 共用同一套 `lisa_wdt_*` API，但底层是 AON 域的独立看门狗
（`IP_AON_WDT`），硬件形态不同，语义也有几处关键差异。

### 什么时候该用它

`wdt0` 的兜底能力依赖两件事之一：中断阶段的回调能执行，或者本核复位域足够大。
两者在致命异常里都不成立——`system_default_exception_handler` 先 `__disable_irq()`
再死循环（`CONFIG_EXCEPTION_REBOOT_IMMEDIATELY` 未开时），回调进不来；剩下的硬件
复位阶段只复位本核所在的域，双核系统里另一个核继续跑，共享内存（IPC vring 等）
保持旧状态，复位后的核会读到脏数据再次崩溃。

`wdt_aon` 在复位模式下由硬件直接发起复位，不需要任何软件参与，复位域也不局限于
本核，因此适合作为「CPU 已经不可用时」的最后兜底。

### 配置语义

AON 看门狗只有一个 24 bit 计数器（固定 32K 时钟），没有两级结构，所以
`lisa_wdt_config_t` 的映射与 `wdt0` 不同：

| 字段组合 | 行为 |
|---------|------|
| `rst_timeout_ms > 0` | **复位模式**：`int_timeout_ms + rst_timeout_ms` 后硬件直接复位，不产生中断，回调不会被调用 |
| `rst_timeout_ms == 0` | **中断模式**：`int_timeout_ms` 后触发中断并调用回调，不复位 |

总窗口范围：1 ms ~ 524287 ms（2^24 / 32000）。计数器是线性的，不像 `wdt0` 那样
只能取 2^N 档位，毫秒值可以精确落地，只有 1/32000 s 的量化误差。

从 `wdt0` 迁移时保持同一份配置即可让**复位时刻**保持一致：`{16384, 512}` 在
`wdt0` 上是 16.384 s 中断、再过 0.512 s 复位（合计 16.896 s），在 `wdt_aon` 上
是 16.896 s 直接复位，只是中间少了那次中断回调。

### 使用示例

```c
lisa_device_t *wdt = lisa_device_get("wdt_aon");
if (!lisa_device_ready(wdt)) {
    return -1;
}

/* rst_timeout_ms 非 0 → 复位模式，16.896s 未喂狗则硬件复位 */
lisa_wdt_config_t config = {
    .int_timeout_ms = 16384,
    .rst_timeout_ms = 512,
};
if (lisa_wdt_setup(wdt, &config) != LISA_DEVICE_OK) {
    return -1;
}
if (lisa_wdt_start(wdt) != LISA_DEVICE_OK) {
    return -1;
}

while (1) {
    do_main_task();
    lisa_wdt_feed(wdt);
    lisa_os_sleep_ms(1000);
}
```

### 注意事项

1. **复位模式没有回调**：`lisa_wdt_set_callback()` 在复位模式下注册的回调永远不会
   执行，驱动会打一条 warning。不要依赖它做保存现场之类的动作。
2. **AON 域睡眠期间继续计数**：与 `wdt0` 不同，`wdt_aon` 在低功耗状态下计数器不停。
   驱动的 PM `check_idle` 在设备 RUNNING 时会阻塞 `AUTO_LIGHT_SLEEP`；需要真正进
   睡眠的路径应在睡前 `lisa_device_destroy("wdt_aon")`、唤醒后 `lisa_device_reinit()`
   并重新 `setup()` + `start()`。
3. **复位域需要实板确认**：默认 `CONFIG_LISA_WDT_ARCS_AON_RST_CORE`（DBB 域），
   这是 `test/framework/sys_reset_reason` 实板用例验证过的取值。若实测发现某个核
   没有跟着复位，切到 `CONFIG_LISA_WDT_ARCS_AON_RST_PMU`。
4. **全局唯一实例**：HAL 的 `AON_WDT()` 只有一个资源，若 PM 或 boot 也要使用 AON
   看门狗会与本驱动冲突。
5. **复位原因可识别**：AON 看门狗触发的复位会被 `sys_reset_reason_get()` 报成
   `SYS_RESET_REASON_WATCHDOG | SYS_RESET_REASON_AON_WDT`（0x00040004），便于与
   其他复位来源区分。

## 硬件配置

### 引脚复用配置

WDT 为芯片内部外设，无需外部引脚配置，也无需配置引脚复用。

## 硬件特性

### ARCS / Venusa 看门狗定时器

当前 LISA WDT 驱动在 ARCS 与 Venusa 上都使用普通 WDT HAL，并保持一致的 LISA API 语义：

1. **两阶段超时机制**:
   - **中断阶段**：连续 `int_timeout_ms` 未喂狗，触发中断并调用回调函数
   - **中断即复位**：中断触发时，系统已经进入复位流程。中断回调执行后，系统会立即或很快复位，没有独立的复位阶段窗口
   - **必须在中断前喂狗**：必须在中断发生之前，在非中断上下文中（如主循环、任务等）及时喂狗。不能在中断回调中喂狗
   - 时间线：启动 → [中断阶段] → 中断触发（系统进入复位流程）→ 系统复位

2. **时钟源**:
   - ARCS 驱动默认使用 32K 外部时钟源
   - Venusa WDT HAL 当前只提供 32K 时钟源
   - 时钟周期精度固定，超时时间使用 2^N 倍周期配置

3. **写保护机制**:
   - 配置寄存器需要先写入魔法值（0x5AA5）才能修改
   - 喂狗需要写入特定的重启值（0xCAFE）

4. **硬件限制**:
   - 硬件不支持直接读取剩余时间
   - 看门狗一旦启动，无法通过软件完全禁用（直到系统复位）

5. **Venusa 复位通路**:
   - Venusa `WDT()` 根据 `BOOT_HARTID` 选择 core0/core1 WDT 资源
   - 驱动在 `lisa_wdt_start()` 时打开对应 WDT 到 CMN 的复位通路
   - `BOOT_HARTID == 0` 时启用 `__HAL_PMU_WDT0_RESET_CMN_ENABLE()`
   - `BOOT_HARTID != 0` 时启用 `__HAL_PMU_WDT1_RESET_CMN_ENABLE()`

## 注意事项

1. **配置顺序**: 必须先调用 `lisa_wdt_setup()` 配置设备，再调用 `lisa_wdt_start()` 启动看门狗

2. **超时时间偏差**: 由于硬件使用 2^N 倍时钟周期配置，实际超时时间可能与配置值存在偏差。例如配置 500ms，实际可能使用 512ms（2^14 / 32K）。实际超时时间总是大于或等于配置值，建议预留足够时间余量

3. **喂狗频率**: 喂狗间隔必须小于中断超时时间（`int_timeout_ms`），建议在配置值的 80% 以内喂狗，确保考虑时间偏差后仍能及时喂狗

4. **中断即复位**: 中断触发时系统已进入复位流程，中断回调执行后系统会很快复位。**必须在中断发生之前，在非中断上下文中（如主循环、任务等）及时喂狗**。不能在中断回调中喂狗，因为此时系统已经进入复位流程

5. **中断回调限制**: 回调函数在中断上下文中执行，应尽量简短快速，避免执行耗时操作、阻塞操作或互斥锁操作。回调主要用于最后的紧急操作（如保存关键数据、记录日志），因为系统很快会复位

6. **剩余时间查询**: 当前 ARCS/Venusa HAL 不支持直接读取剩余时间，`lisa_wdt_get_remaining_time()` 返回配置的中断超时时间，而非实际剩余时间

7. **状态管理**: 看门狗状态由驱动内部维护，超时后状态会更新为 `LISA_WDT_STATE_EXPIRED`

8. **停止限制**: 在超时之前，可以通过 `lisa_wdt_stop()` 停止看门狗。但一旦中断触发，系统已进入复位流程

9. **配置重新设置**: 如果看门狗正在运行，重新调用 `lisa_wdt_setup()` 会先停止看门狗，然后应用新配置

## 文件说明

- `lisa_wdt.h` - 驱动头文件，包含所有 API 和类型定义
- `lisa_wdt_arcs.c` - ARCS 核内看门狗适配实现（设备 `wdt0`）
- `lisa_wdt_arcs_aon.c` - ARCS AON 看门狗适配实现（设备 `wdt_aon`，`CONFIG_LISA_WDT_ARCS_AON`）
- `lisa_wdt_venusa.c` - Venusa 平台适配实现
- `CMakeLists.txt` - 构建配置，根据 `CONFIG_SOC_ARCS` / `CONFIG_SOC_VENUSA` 选择平台实现，
  并按 `CONFIG_LISA_WDT_ARCS_AON` 追加 AON 适配
- `Kconfig` - 配置选项
- `README.md` - 驱动使用说明
