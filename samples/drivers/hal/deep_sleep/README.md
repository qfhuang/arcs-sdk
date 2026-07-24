# PMU 深度睡眠示例

## 功能说明

本示例基于仓库中的 `shell_sleep_test`，演示直接调用 ARCS PMU 进入 Deep Sleep：

- `sleep_test [delay_s] [mode]`：设置 RTC 闹钟后进入 MODE2 或 MODE3，默认 10 秒、MODE2。
- `sleep_gpio_test <gpio_b_pin> <high|low> [mode]`：使用 GPIOB_00 至 GPIOB_09 的电平唤醒。
- `sleep_no_wakeup_test [mode]`：关闭全部唤醒源后直接进入深度睡眠，只能通过外部芯片复位恢复。
- 执行 `sleep_test` 时将 RTC 设置为 `2000-01-01 00:00:00`，便于直接验证 RTC 唤醒。
- 启动时打印上一次 PMU 唤醒原因和复位原因，便于确认是否由目标唤醒源恢复。

本示例使用 PMU 的直接 Deep Sleep 接口，不启用 `lisa_pm` 的 `AUTO_LIGHT_SLEEP` 策略；它适合验证真正的 MODE2/MODE3 深度睡眠功耗和唤醒链路。

## 硬件连接

- RTC 唤醒不需要外部硬件。
- GPIO 唤醒需要把 `GPIOB_00..GPIOB_09` 中的一个引脚连接到相反的空闲电平，并在命令中指定有效电平。例如上拉输入使用 `low`，按键按下拉低唤醒。
- 进入睡眠前 GPIO 必须处于非有效电平，否则会在进入 PMU 后立即唤醒。
- 默认控制台为 `uart0`，波特率为 115200。

## 使用示例

```text
sleep_test
sleep_test 5 2
sleep_gpio_test 4 low 2
sleep_gpio_test 4 low 3
sleep_no_wakeup_test 2
```

MODE2 支持 RTC、GPIO 等 AON 唤醒源；MODE3 仅适用于芯片支持的 GPIO/按键唤醒场景。进入睡眠后 CPU 不再运行，命令返回日志只会在 PMU 进入失败时出现。

执行 `sleep_no_wakeup_test` 前请确认可以操作开发板外部复位；命令会禁用 RTC、GPIO、按键、定时器等全部 PMU 唤醒源。

## 编译

```bash
./build.sh -C -S samples/drivers/hal/deep_sleep -DBOARD=arcs_evb
```

样例默认只做构建验证，实际唤醒测试需要开发板和外部 GPIO 操作。

## 预期输出

```text
=== PMU deep sleep sample ===
Wakeup cause: NONE (255), reset cause: 0
Commands: sleep_test [delay_s] [mode(2|3)]
          sleep_gpio_test <gpio_b_pin> <high|low> [mode(2|3)]
          sleep_no_wakeup_test [mode(2|3)]
```

执行 `sleep_test 5 2` 时还应看到当前 RTC 时间、闹钟时间和 `Entering deep sleep MODE2`。唤醒重启后，启动日志中的 `Wakeup cause` 应为 `RTC`；GPIO 测试则应为对应的 `GPIOB_xx`。

## 关键 API

| API | 作用 |
|-----|------|
| `lisa_rtc_get_time()` / `lisa_rtc_set_alarm()` | 读取当前时间并设置 RTC 闹钟 |
| `lisa_rtc_enable_alarm()` | 启用一次性 RTC 闹钟 |
| `HAL_PMU_EnableWakeUpSrc()` | 使能 RTC 或 GPIO PMU 唤醒源 |
| `HAL_PMU_GPIOPolaritySelect()` | 设置 GPIO 高/低有效电平 |
| `AON_IOMuxManager_PinConfigure()` | 将 GPIOB 引脚复用为 PMU 唤醒功能 |
| `HAL_PMU_PreConfigSleepTrigger()` | 设置 CP/AP 睡眠触发方 |
| `HAL_PMU_EnterDeepSleepMode()` | 进入 MODE2/MODE3 Deep Sleep |

## 注意事项

1. 该示例直接配置 PMU 唤醒源，和 `lisa_pm` 设备唤醒注册 API 是两套独立路径，不要同时让另一个 PM 任务修改唤醒源寄存器。
2. RTC 闹钟是一次性完整时间匹配；每次重新启动样例后，命令会根据当前 RTC 时间重新设置闹钟。
3. `sleep_test` 的延时范围为 1~3600 秒，模式只接受 2 或 3；GPIO 引脚范围为 GPIOB_00~GPIOB_09。
4. 如果 `HAL_PMU_EnterDeepSleepMode()` 意外返回，样例会打印错误并把控制权交还给 shell，便于定位硬件或配置问题。
