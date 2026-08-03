# LISA PM 双核 AON Timer 唤醒示例

## 功能说明

- AP 核 (`remote/`) 引导 CP，初始化双核 `lisa_pm`，并持续校验 AP 上下文。
- CP 核不初始化 WiFi，配置 AON Timer 唤醒源后直接进入 `AUTO_LIGHT_SLEEP`。
- `aon_timer` 每 3 秒通过 PM TIMER 唤醒源唤醒系统，并以周期模式自动重装。
- hwtimer 回调只更新 `volatile` 计数；应用 `after_wake` 回调在任务上下文打印唤醒原因和计数。

## 关键配置

| 配置 | 说明 |
|------|------|
| `CONFIG_LISA_PM_CORE_PRIMARY=y` | CP 作为 PM primary，并由 VRTC 管理物理 AON_TIMER |
| `CONFIG_LISA_PM_CORE_PRIMARY=n` | AP 作为 PM peer/proxy |
| `CONFIG_LISA_PM_DUAL_CORE=y` | CP 使用 AP/CP 双核运行时 PM 模式 |
| `CONFIG_LISA_HWTIMER_ARCS_AON_TIMER=y` | 启用 ARCS AON timer 设备 |
| `CONFIG_ARCS_HAL_WCND_WIFI_PS_LDOCORE_TUNE=n` | 匹配外部无 BUCK 供电配置 |
| `CONFIG_ARCS_HAL_WCND_WIFI_PS_LDOVMEM_TUNE=y` | 匹配外部无 BUCK 供电配置 |

## 编译

```bash
./build.sh -C -S samples/subsys/lisa_pm/aon_timer_wakeup -DBOARD=arcs_evb
```

## 烧录

工程同时生成 AP 和 CP 固件：

```bash
./tools/burn/cskburn -C arcs -s /dev/ttyACM0 -b 3000000 \
    0x0 build/remote/ap.bin \
    0x100000 build/arcs.bin
```

## 预期输出

```text
=== lisa_pm dual_core AON timer wakeup AP ===
AP lisa_pm init ok
=== lisa_pm dual_core AON timer wakeup CP ===
AON timer periodic wakeup enabled: period=3 s
AUTO_LIGHT_SLEEP enabled; waiting for AON timer wakeup
after_wake cause=TIMER callback_count=1
after_wake cause=TIMER callback_count=2
```

失败判据包括 `start AON timer failed`、`AP CTX CHECK FAILED`、`assert`、
`backtrace`、`exception` 和 `fault`。

## 核心 API

```c
lisa_hwtimer_configure_wakeup(timer, 0);
lisa_device_wakeup_enable(timer, true);
lisa_hwtimer_start(timer, 0, count, LISA_HWTIMER_MODE_PERIODIC);
```

## 注意事项

1. `lisa_pm_init()` 必须先于 AON timer 唤醒配置调用。启用 `CONFIG_LISA_PM` 时，VRTC 独占物理 AON_TIMER，驱动通过 PM TIMER 通道调度唤醒，不能直接编程共享 HAL。
2. PM TIMER 唤醒通道是系统共享资源，同一时刻只支持一个业务定时唤醒任务。
3. 低功耗唤醒周期必须大于 10 ms；PM 接口以毫秒为单位，驱动会向上取整。
4. 本示例不调用 `lisa_wifi_init()`，因此进入低功耗不依赖 `lisa_pm_wifi_set_ps_mode()`；若集成到已初始化 WiFi 的工程，必须先完成 WiFi PS 配置。
5. 两份固件必须一起烧录：AP 固件地址为 `0x0`，CP 固件地址为 `0x100000`。
