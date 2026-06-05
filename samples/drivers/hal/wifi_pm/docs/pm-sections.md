# PM 流程下 Section 全景

本文档梳理 wifi_pm Demo 在 light sleep / deep sleep 流程中涉及的所有链接 section，
以 `demos/wifi_pm/hal.ld`（HAL 仓样例）和 `soc/arcs/hal/chip/arcs/pm_impl/pm_impl.c` 为参照，
说明每段 section 的来源、归属、用途以及在唤醒序列里何时被命中。
后续调整 `demos/wifi_pm/system.ld` 时以本表为对照基准。

> 阅读前置：理解 VMA / LMA、`>REGION AT>REGION` 双地址、`.copy_table` 三元组结构。
> 参见 `power-management.md`。

## 总体定位

PM 的核心是「**深睡掉电 → 唤醒后把指定的字节从 flash 搬回某些 RAM 位置 → 跳进 C 代码继续跑**」。
所有 section 围绕三个问题展开：

1. **唤醒后立即要执行的代码**放哪儿？（必须深睡保电、或者能从 flash 自举回来）
2. **跨睡眠周期的状态变量**放哪儿？（不能被启动脚本 scatload/clear 重置）
3. **WiFi / IPC / 共享内存**放哪儿？（不属于本核 PM 路径，但唤醒后要保证内容仍有效）

按此分类，section 一共归到 6 组（A–F）。

---

## A. PM 流程核心 section（hal.ld 直接为 PM 设计）

| section | 区域 (`> ... AT> ...`) | 内容来源 | 用途 |
|---|---|---|---|
| `.copy_table` | `>ROM` | hal.ld 内 `LONG()` 写入 | 唤醒迁移指令表，每条 `(LMA, VMA_start, VMA_end)` 三元组。由 `pm_impl.c:616` 循环消费。 |
| `.ilm.mem_copy` | `>ILM AT>ROM` | `wakeup_entry.S:220 .section .text.mem_copy` | 字节拷贝汇编函数 `mem_copy()`。**自举专用**：唤醒后 ILM 全空，必须先靠 `pm_impl.c:590` 那段 inline `while` 把它从 flash 搬回 ILM，后面才能用它去搬别的段。 |
| `.cp_ilm_text` | `>ILM AT>ROM` | 通配 `.text.cp_ilm.*` `.text.entry` `.text.irq.*` `.text.xPortTaskSwitch` `.text.vTaskSwitchContext` `._wf_critical` `.text.pm` | 唤醒热路径代码（IRQ 入口、任务切换、wifi 关键、PM 标注函数）。由 `.copy_table` 唯一一条记录批量还原回 ILM。 |
| `.ramcode` | `>RAM AT>DATA_LMA` | 通配 `.ramcode` `.text.vPortEnterCritical` `.text.vPortExitCritical` `.text.vPortSetupTimerInterrupt` `.text.vTaskGenericNotifyGiveFromISR` `.text.vTaskStepTick` `.pm.ramcode` | **唤醒早期最先跑的 C 与汇编**：`__light_sleep_entry/save/restore`、`sleep_wakeup`、`pm_sleep_startup`、`pm_save_context`、`pm_restore_context`、`BootClock_restore`、`psram_cfg_restore_and_wakeup` 等。要求所在 RAM region（hal.ld 是 DLM，wifi_pm 是 SRAM）在深睡时**保电**，否则唤醒一进 C 就崩。 |
| `.pm_startup_bss` | `>RAM AT>RAM` (NOLOAD) | 通配 `.pm.startup_bss.*` | **不能被 startup 清零**的 BSS。承载 `pm_env`（PM 全局状态）、`pm_snapshot_ctx`、`clock_cfg_reg_info`、`psram_cfg_reg_info`、`vrtc_flags`、`wakeup_entry.S` 里的 `__light_sleep_stash`（深睡前 sp 暂存）。startup 路径必须避开这块。 |

---

## B. C 代码侧 PM 注解宏 → section 映射

`soc/arcs/hal/chip/arcs/include/arcs_ap.h:282-352` 定义了一组宏，源码用注解形式把符号塞进上面 A 组的 section：

| 宏 | 输出 section | 收纳进 hal.ld 的 | 实际用户（grep 命中）|
|---|---|---|---|
| `_PM_RAM_TEXT` | `.pm.ramcode` | `.ramcode` | `pm_sleep_startup` / `pm_save_context` / `pm_restore_context` / `pm_snapshot_checksum` / `vPortSuppressTicksAndSleep` / `BootClock_restore` / `psram_cfg_restore_and_wakeup` / `rtos_task_notify` / `rtos_get_sys_us` / `rtos_event_set` / `UART_check_idle` |
| `_PM_TEXT_TEXT` | `.text.pm` | `.cp_ilm_text` | `wifi_ps_hw_resume` / `rf_udelay` / `rf_set_channel(_sx)` / `ls_rf_suspend` / `ls_rf_resume` / `vrtc_get_time` / `vrtc_get_time_us` |
| `_PM_STARTUP_BSS` | `.pm.startup_bss` | `.pm_startup_bss` | `pm_env` / `pm_snapshot_ctx` / `clock_cfg_reg_info` / `psram_cfg_reg_info` / `vrtc_flags` |
| `_PM_STARTUP_DATA` | `.pm.startup_data` | (hal.ld 当前未独立定义，落入 `.data`) | 预留，源码暂无用户 |
| `_PM_STARTUP_CODE` | `.pm.startup_code` | (hal.ld 当前未独立定义，落入 `.text`) | 预留，源码暂无用户 |

> `._wf_critical` 在源码里 grep 不到——它的实际用户是预编译的 wifi `.a` 库（如 `libumacdp.a`、`libplf.a`），通配模式留着兼容这些库的对象文件。

---

## C. 汇编侧直接 `.section` 出来的段

| section | 文件 / 位置 | 内容 | 唤醒序列里的角色 |
|---|---|---|---|
| `.text` | `wakeup_entry.S:13` | `__light_sleep_entry`（最初的 RV 汇编入口） | flash XIP 跑，准备 sp/gp/tp，调 `sleep_wakeup` |
| `.ramcode` | `wakeup_entry.S:42 / 59 / 144 / 181` | `sleep_wakeup`、`__light_sleep_save`、`__light_sleep_restore` | 必须 RAM 保电；调度上下文与 sp 的保存/恢复 |
| `.pm.startup_bss` | `wakeup_entry.S:139` | `__light_sleep_stash`（4 字节，存 sp） | 深睡前最后一条 `sw sp,0(t0)`、唤醒后第一条 `lw sp,0(a0)` 的对端 |
| `.text.mem_copy` | `wakeup_entry.S:220` | `mem_copy` 函数体 | 被 `.ilm.mem_copy` 收纳，自举后给 copy_table 循环用 |
| `.text.entry` | `portasm.S:39` (FreeRTOS RISC-V port) | `xPortStartFirstTask` / 异常入口 | 被 `.cp_ilm_text` 收纳 → ILM |
| `.text.irq` / `.text.irq.def` / `.text.irq.first` / `.text.irq.msip` | `portasm.S:228 / 261 / 275 / 361`、`intexc_demosoc.S:196` | ECLIC 中断派发、msip 软中断 | 被 `.cp_ilm_text` 收纳 → ILM（让中断响应快） |

---

## D. 与 PM 协同、但不是 PM 独占的 section

| section | 区域 | 用途 | 与 PM 的关系 |
|---|---|---|---|
| `WIFI_CALI` | hal.ld 的 `SHARED` (RAM, NOLOAD) | wifi 校准缓冲（`rf_cali.c:91`，带 `retain` 属性） | 唤醒后必须仍有内容 → 在 retained RAM；hal.ld 把它放在 SHARED 段最前面 |
| `SHAREDRAMIPC` / `SHAREDRAM` | hal.ld 的 `SHARED` (RAM, NOLOAD) | lwip / wifi MAC / IPC 共享缓冲 | 与 PM 同样需保电 |
| `SHAREDRAM_AMP_IPC_ENV` / `SHAREDRAM_AMP_IPC` | system.ld 中 `.ipc.shared` | AMP 双核 IPC 共享环境 | wifi_pm 单核走不到；双核场景需保电 |
| `.cali_rodata` | hal.ld `>ROM` | wifi 校准只读表（`TxSignal.h:11`） | flash XIP，不参与 PM |
| `.sharedmem.text` / `.sharedmem.data` / `.sharedmem.bss` | hal.ld 的 `.text_luna` / `.data_luna` | luna 核（DSP）共享 code/data | 与本核 PM 无关，但区域不能踩冲突 |
| `MHEAP` | hal.ld 的 `.heap` | 主 heap（`rtos_al.c:40`） | 当 `PSRAM_HEAP=1`，heap 在 PSRAM；wifi_pm 用 `CONFIG_PSRAM_HEAP=y`，heap 跨睡眠靠 PSRAM 保电 |
| `.fast_text` / `.fast_data` / `.fast_bss` | system.ld 的 `.fast.text` / `.fast.data` / `.fast.bss` | `_FAST_TEXT/_FAST_DATA/_FAST_BSS` 标注的"非 PM 但希望快"的代码/数据 | 跑 SRAM；wifi_pm 靠 retention 保电 |

---

## E. 标准 C 运行时 section

`.init` / `.fini` / `.preinit_array` / `.init_array` / `.fini_array` / `.ctors` / `.dtors` / `.bss` / `.tbss` / `.tdata`：仅在冷启动经过；唤醒路径**不**重新跑这些（`__light_sleep_restore` 直接回到睡前的栈与上下文）。所以 PM 设计里它们的 VMA 区域只需"在睡眠时保电"即可，不需要专门还原。

---

## F. 唤醒序列时间轴（每段 section 何时被命中）

```
深睡 ────────► hardware wake ────► ROM ────► IP_AON_DIG_RSVD1 = __light_sleep_entry
                                                  │
       【flash XIP】                              ▼
       .text                          ① __light_sleep_entry
                                       (置 gp/tp/sp，call sleep_wakeup)
                                                  │
       【retained RAM .ramcode】                   ▼
                                      ② sleep_wakeup
                                       (CSR 配置、ECLIC vec、call pm_sleep_startup)
                                                  │
       【retained RAM .pm.ramcode】                ▼
                                      ③ pm_sleep_startup (C)
                                       │  EnableICache / EnableDCache
                                       │  BootClock_restore     ← .pm.ramcode (.ramcode)
                                       │
                                       │  ── 590 行：自举 mem_copy ──
                                       │     dst=&_mem_copy_func_start  (ILM)
                                       │     src=&_mem_copy_func_lma    (flash)
       【flash → ILM】                  │     while(...) *dst++=*src++;
       .ilm.mem_copy                    │
                                       │
                                       │  pm_psram_exit_sleep             ← .pm.ramcode
                                       │     psram_cfg_restore_and_wakeup
                                       │
                                       │  pm_snapshot_restore             ← .text (flash, XIP)
                                       │     调用 mem_copy(...)            ← 现在 mem_copy 已在 ILM
                                       │
                                       │  flash_init                       ← .text (flash, XIP)
                                       │
                                       │  ── 616 行：copy_table 循环 ──
       【flash → ILM】                  │     遍历 (.cp_ilm_text 的三元组)
       .copy_table（在 flash 中）       │     mem_copy(dst, src, len)
       .cp_ilm_text                     │
                                       │
                                       │  irq_vectors_reinit               ← .pm.ramcode
                                       │  __light_sleep_restore            ← .ramcode
                                                  │
                                                  ▼  恢复 sp 后回到 vPortSuppressTicksAndSleep
                                       ④ 继续业务（.text.irq 已在 ILM、.text.pm 已在 ILM）
                                       ⑤ pm_env / pm_snapshot_ctx 等仍是睡前的值
                                          （因为它们在 .pm_startup_bss，retained RAM）
```

每个箭头节点对应的 section：
- ① flash XIP 段（`.text`）
- ② `.ramcode`（必须 retained RAM）
- ③ `.pm.ramcode`（同 `.ramcode`，进同一 region）
- 590 行写到 `.ilm.mem_copy` 的 VMA
- 616 行写到 `.cp_ilm_text` 的 VMA
- ⑤ `.pm_startup_bss`（必须 retained RAM 且不被 startup 清零）

---

## G. 一张精简的 section 用途对照（备忘）

| 维度 | 必须在 retained RAM | 可掉电（靠 copy_table 还原） | 可掉电（不需要还原） |
|---|---|---|---|
| 代码 | `.ramcode`（含 `.pm.ramcode`） | `.cp_ilm_text`（含 `.text.pm` `._wf_critical` `.text.irq` `xPortTaskSwitch` 等）/ `.ilm.mem_copy` | `.text` / `.fini` / `.text2` / `.text3`（flash XIP，本来就不掉） |
| 数据 | `.pm_startup_bss`（pm_env 等）/ `WIFI_CALI` / `SHAREDRAM*` / `MHEAP`（PSRAM 时不在 RAM） | （hal.ld 当前未把任何 `.data` 类放进 copy_table） | flash 中的 `.rodata` / `.cali_rodata` |
| 栈 | DLM 上 `_sstack…_estack` | — | — |

---

## H. wifi_pm system.ld 与 hal.ld 的对照（差异 quick reference）

| section | hal.ld 的归属 | 当前 system.ld 的归属 | 是否需要对齐 |
|---|---|---|---|
| `.ilm.mem_copy` | `>ILM AT>ROM`，符号在 section 内 | `>ROM AT>ROM`，符号写在 section 外 | **是**（否则 590 行自举不触发） |
| `.cp_ilm_text` | 存在，`>ILM AT>ROM` | **不存在**（相关通配被 `.fast.text` / `.itcm` 吃掉） | **是**（否则 616 行循环无 ILM 还原） |
| `.copy_table` | 列 `.cp_ilm_text` 一条 | 列 `.fast.text` / `.data`，被 ILM 过滤器丢弃 | **是**（改为指向 `.cp_ilm_text`） |
| `.ramcode` | `>RAM AT>DATA_LMA` | 等价段为 `.fast.text`（`>SRAM AT>ROM`）已包含 `.pm.ramcode` 等 | 否（语义等价，仅命名不同） |
| `.pm_startup_bss` | `>RAM AT>RAM` NOLOAD | 7a9f24ad 已添加 `>RAM AT>RAM` | 否（已对齐） |
| `WIFI_CALI` / `SHAREDRAM*` | 在 `SHARED` 段最前面 | 在 `.wifi.noinit` 段最前面 | 否（语义等价） |

> 详细修改指引见 `pm-api-reference.md` 与本仓 plan 文件中的 system.ld 调整章节。

---

## 维护提示

1. 新增 `_PM_RAM_TEXT` / `_PM_TEXT_TEXT` / `_PM_STARTUP_BSS` 标注的符号时，务必确认链接脚本里对应通配（`.pm.ramcode` / `.text.pm` / `.pm.startup_bss.*`）有命中。
2. 修改 `pm_ram_retention()` 掩码前，先比对受影响 RAM bank 上还驻留哪些上面 D 组（必须保电）的 section。
3. ILM 容量 16 KB 是硬上限，扩 `.cp_ilm_text` 通配时关注 map 文件大小，必要时加 ASSERT。
