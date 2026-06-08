# PM 流程跨睡眠依赖审计 —— 三层防护 × WFI 边界时间轴

本文档审计 `soc/arcs/hal/chip/arcs/pm_impl/pm_impl.c` 中 PM 进/出睡眠路径上**所有被调用的函数与访问的数据**，
按「**三层防护栈** × **WFI 边界时间轴**」二维框架，逐一定位「应该有保护却没注解」的依赖。

> 配套文档：[`pm-sections.md`](./pm-sections.md) 给出了 PM section 的全景定义；本文档关注的是依赖链路的契约缺失。

---

## 1. 三层防护设计（前置必读）

实际生产工程的 PM 跨睡眠状态保护是**三层叠加**的：

| 防护层 | 机制 | 覆盖范围 | 代价 |
|---|---|---|---|
| **Layer 1** retention | `pm_ram_retention(0xDFF)` 把 SRAM 前 320KB 保电 | 系统 SRAM 关键子集 | 硬件特性，几乎零成本，但容量小、粒度按 bank |
| **Layer 2** PSRAM 快照 | `pm_snapshot_add_region` / `pm_snapshot_save` / `pm_snapshot_restore` 三件套，把注册的 RAM 区段在睡前 memcpy 到 PSRAM、唤醒后再 memcpy 回来 | 任何**非 retain 的 RAM**（ILM / DLM / SRAM 剩余 / LUNA_RAM 等） | PSRAM 容量 + 唤醒延迟（取决于注册区段总大小）|
| **Layer 3** flash XIP | flash 永远非易失，XIP 直接读 | 所有放在 flash 的代码 / `.rodata` | 零成本（默认） |

> **wifi_pm 当前只是最小业务工程，仅依赖 Layer 1**——实际工程把 ILM/DLM/SRAM 用满后，Layer 1 不可能兜得住，必须叠加 Layer 2。

### 唯一硬约束：snapshot bootstrap chain

Layer 2 自己**有依赖**——执行 `pm_snapshot_restore` 之前的所有代码与数据，绝对不能放进 Layer 2 自己的覆盖区。这条 **bootstrap chain** 是真正不可绕过的最小保护集，必须靠 Layer 1（retained RAM）或 Layer 3（flash）兜住。

整个 audit 的核心就是把**bootstrap chain**和**non-bootstrap**清楚分开。

---

## 2. WFI 边界时间轴

PM 路径上的函数和数据，按「对 WFI 的位置关系」可以分成三类：

```
进入 vPortSuppressTicksAndSleep (_PM_RAM_TEXT)
        │
        ├── 类 ①「纯睡前」── pm_can_sleep / pm_light_sleep_prepare
        │                    pm_save_context / pm_save_gpio_reg
        │                    pm_set_wakeup_source / pm_set_wakeup_entry
        │                    pm_ram_retention / pm_record_irq_state
        │                    pm_execute_enter_handler
        │                    pm_snapshot_save / pm_psram_enter_sleep
        │
        ├── 类 ②「跨 WFI」── pm_hw_execute_sleep（含 __light_sleep_save 调用）
        │                    pm_light_sleep（含 pm_hw_execute_sleep 调用）
        │
        ▼  WFI ── 睡眠 ── 唤醒
        ▼
    pm_sleep_startup (_PM_RAM_TEXT)
        │
        ├── 类 ③.a「snapshot 之前」── pm_psram_exit_sleep
        │                              pm_snapshot_restore 自身
        │                              mem_copy / BootClock_restore (_PM_RAM_TEXT)
        │
        ├── 类 ③.b「snapshot 之后」── pm_get_wakeup_cause
        │                              pm_restore_context / pm_restore_gpio_reg
        │                              pm_light_sleep_restore
        │                              pm_execute_exit_handler / pm_execute_wake_handler
        │                              pm_early_dump
```

### 三类对防护层的需求

| 类别 | 需要哪一层防护？ |
|---|---|
| ①「纯睡前」 | **任何位置都可以**——跑完返回，唤醒后控制流不再回到这些函数体 |
| ②「跨 WFI」 | **Layer 1 或 Layer 3**——`__light_sleep_save` 之后那行代码必须在唤醒时仍可取指；不能仅靠 Layer 2，因为 ret 时 snapshot_restore 还没跑 |
| ③.a「snapshot 之前」 | **Layer 1 或 Layer 3**——同上，自己就是 snapshot 的依赖 |
| ③.b「snapshot 之后」 | **三层任意**——snapshot_restore 已完成，RAM 内容已恢复 |

---

## 3. Bootstrap chain —— 必须 Layer 1 / Layer 3 的最小集

snapshot 自己的依赖。这一节列出**绝对不能放进 Layer 2 覆盖区**的所有符号。

### 3.1 必须 Layer 1 / Layer 3 的代码

| 符号 | 当前 section | 防护层 | 状态 |
|---|---|---|---|
| `__light_sleep_entry` | `.text`（flash） | Layer 3 | ✅ |
| `sleep_wakeup` | `.ramcode`（system.ld 经 `.fast.text` 收纳到 SRAM）| Layer 1 | ✅ |
| `__light_sleep_save` / `__light_sleep_restore` | `.ramcode` | Layer 1 | ✅ |
| `pm_sleep_startup` | `.pm.ramcode`（已 `_PM_RAM_TEXT`） | Layer 1 | ✅ |
| `BootClock_restore` | `.pm.ramcode`（已 `_PM_RAM_TEXT`） | Layer 1 | ✅ |
| `psram_cfg_restore_and_wakeup` | `.pm.ramcode`（已 `_PM_RAM_TEXT`） | Layer 1 | ✅ |
| `pm_psram_exit_sleep` | `.text`（flash） | Layer 3 | ✅ |
| `pm_snapshot_restore` 自身 | `.text`（flash） | Layer 3 | ✅ |
| `pm_snapshot_checksum` | `.pm.ramcode`（已 `_PM_RAM_TEXT`） | Layer 1 | ✅ |
| `mem_copy` | `.text.mem_copy`（wifi_pm 当前在 flash） | Layer 3 | ✅ |
| `pm_restore_context` | `.pm.ramcode`（已 `_PM_RAM_TEXT`）| Layer 1 | ✅ |
| `vPortSuppressTicksAndSleep` | `.pm.ramcode`（已 `_PM_RAM_TEXT`） | Layer 1 | ✅ |

### 3.2 必须 Layer 1 的数据（`_PM_STARTUP_BSS`）

| 符号 | 注解 | 用途 |
|---|---|---|
| `pm_snapshot_ctx` | ✅ `_PM_STARTUP_BSS`（pm_impl.c:95） | snapshot 表本身——丢了就不知道往哪儿恢复 |
| `pm_env` | ✅ `_PM_STARTUP_BSS`（pm_impl.c:85） | PM 全局指针表；`vrtc_set_flag` / `pm_set_core_state` 等在 snapshot_restore 之前用到 |
| `__light_sleep_stash` | ✅ `.pm.startup_bss`（wakeup_entry.S:139） | sp 暂存，连接 `__light_sleep_save` 与 `__light_sleep_restore` |
| `clock_cfg_reg_info` | ✅ `_PM_STARTUP_BSS`（clock_config.c:215） | `BootClock_restore` 在 snapshot_restore 之前用 |
| `psram_cfg_reg_info` | ✅ `_PM_STARTUP_BSS`（PSRAMManager.c:1462） | `psram_cfg_restore_and_wakeup` 在 snapshot_restore 之前用 |
| `vrtc_flags` | ✅ `_PM_STARTUP_BSS`（vrtc.c:86） | `vrtc_set_flag` 在 snapshot_restore 之前用 |

### 3.3 结论

**bootstrap chain 当前全部正确注解或落在 flash，没有任何缺失项**。这是好消息——snapshot 启用后这条防线不需要额外工作。

---

## 4. 函数侧 —— 三分类 × 防护层

### 4.1 类 ①「纯睡前」—— 不需要任何防护

| 函数 | 位置 | 当前 |
|---|---|---|
| `pm_can_sleep` | pm_impl.c:379 | `.text`（flash） |
| `pm_light_sleep_prepare` | pm_impl.c:811 | `.text`（flash） |
| `pm_set_wakeup_source` | pm_impl.c:502 | `.text`（flash） |
| `pm_set_wakeup_entry` | pm_impl.c:453 | `.text`（flash） |
| `pm_ram_retention` | pm_impl.c:371 | `.text`（flash） |
| `pm_save_context` | pm_impl.c:360 | 已 `_PM_RAM_TEXT`（**注解过度，但无害**） |
| `pm_save_gpio_reg` | pm_impl.c:340 | `.text`（flash） |
| `pm_psram_enter_sleep` | pm_impl.c:538 | `.text`（flash） |
| `pm_snapshot_save` | pm_impl.c:237 | `.text`（flash） |
| `pm_record_irq_state` | pm_impl.c:795 | `.text`（flash） |
| `pm_execute_enter_handler` | pm_impl.c:670 | `.text`（flash） |

**结论**：跑完返回、唤醒后控制流不再回到这里——任何位置都行。**保持现状，不需要加注解**。

### 4.2 类 ②「跨 WFI」—— Layer 1 或 Layer 3

| 函数 | 位置 | 跨边界依据 | 当前 | 防护 |
|---|---|---|---|---|
| `pm_hw_execute_sleep` | pm_impl.c:831 | 调 `__light_sleep_save`（含 WFI）；唤醒后 ret 回到此函数 line 861 之后 | `.text`（flash） | ✅ Layer 3 |
| `pm_light_sleep` | pm_impl.c:913 | 调 `pm_hw_execute_sleep`（跨 WFI），其后续代码 line 943 之后也在唤醒后跑 | `.text`（flash） | ✅ Layer 3 |

**结论**：当前 flash 已满足。可选地加 `_PM_RAM_TEXT` 让它进 ILM 加速（要付 ILM 容量代价；wifi_pm 没必要）。

### 4.3 类 ③.a「snapshot 之前」—— Layer 1 或 Layer 3

| 函数 | 位置 | 当前 | 防护 |
|---|---|---|---|
| `pm_psram_exit_sleep` | pm_impl.c:550 | `.text`（flash） | ✅ Layer 3 |
| `pm_snapshot_restore` | pm_impl.c:256 | `.text`（flash） | ✅ Layer 3 |
| `mem_copy` | wakeup_entry.S:220 | `.text.mem_copy`（flash） | ✅ Layer 3 |

**结论**：保持现状。这一组**绝对不能**进 Layer 2 snapshot 区。

### 4.4 类 ③.b「snapshot 之后」—— 三层任意

| 函数 | 位置 | 当前 | snapshot 启用后是否能放 RAM？ |
|---|---|---|---|
| `pm_get_wakeup_cause` | pm_impl.c:413 | `.text`（flash） | 可以 |
| `pm_restore_gpio_reg` | pm_impl.c:282 | `.text`（flash） | 可以 |
| `pm_restore_context` | pm_impl.c:302 | 已 `_PM_RAM_TEXT` | 已是 |
| `pm_light_sleep_restore` | pm_impl.c:887 | `.text`（flash） | 可以 |
| `pm_execute_exit_handler` / `pm_execute_wake_handler` | pm_impl.c:687 / 704 | `.text`（flash） | 可以 |
| `pm_early_dump` | pm_impl.c:556 | `.text`（flash） | 可以 |

**结论**：snapshot 方案对这一组**不构成新约束**——现状已经安全，加注解也不增加价值。

### 4.5 类 ② × ③ 共用

| 函数 | 位置 | 当前 | 防护 |
|---|---|---|---|
| `pm_set_core_state` | pm_impl.c:489 | `.text`（flash） | ✅ Layer 3 |
| `pm_get_core_state` | pm_impl.c:497 | `.text`（flash） | ✅ Layer 3 |
| `pm_dead_loop` | pm_impl.c:447 | `.text`（flash） | ✅ Layer 3 |

### 4.6 函数侧总结

snapshot 方案下，**没有需要新增的函数侧 `_PM_RAM_TEXT` 注解**。现状全部正确：bootstrap chain 已经全部在 Layer 1（`.pm.ramcode`）或 Layer 3（flash），其它函数无所谓。

---

## 5. 数据侧 —— 跨 WFI 边界访问的数据

### 5.1 当前已被 Layer 1 兜住

`pm_impl.c` 里有 9 个跨边界数据（睡前写醒后读、或反之）。**当前都在 SRAM 320K（Layer 1）内**，工作正常：

| 符号 | 位置 | 段 | 写发生时机 | 读发生时机 | 当前 |
|---|---|---|---|---|---|
| `pm_arcs_flash_dev` | pm_impl.c:72 | `.data` | 编译期 | 类 ③.b `flash_init` (pm_impl.c:613) | Layer 1 ✓ |
| `pm_reg_context[]` | pm_impl.c:100 | `.data` | 类 ① `pm_save_context` | 类 ③.b `pm_restore_context` | Layer 1 ✓ |
| `local_config` | pm_impl.c:61 | `.bss` | 启动 `pm_impl_init` | 类 ①/②/③ 全程通过 `pm_env.config` | Layer 1 ✓ |
| `local_core_ctx[]` | pm_impl.c:62 | `.bss` | 启动+运行 | 同上 | Layer 1 ✓ |
| `local_sleep_cfg` | pm_impl.c:63 | `.bss` | 启动+运行 | 同上 | Layer 1 ✓ |
| `local_wakeup_cause` | pm_impl.c:64 | `.bss` | 类 ③.b `pm_get_wakeup_cause` | 外部读 | Layer 1 ✓ |
| `pm_gpio_active` | pm_impl.c:83 | `.data` | 类 ③.b `pm_sleep_startup:637/643` | 类 ① 下次循环 `pm_can_sleep:396` | Layer 1 ✓ |
| `pm_mbx_default_priority` | pm_impl.c:66（双核） | `.bss` | 类 ① `pm_light_sleep_prepare:824` | 类 ② `pm_light_sleep_restore:907` | Layer 1 ✓ |
| `pm_irq_status[]` | pm_impl.c:98（PM_DEBUG）| `.bss` | 类 ① `pm_record_irq_state` | 类 ② `pm_light_sleep` 调试日志 | Layer 1 ✓ |

### 5.2 关键观察：所有读发生在 snapshot_restore 之后

逐一检查上面 9 个变量的读时机，**没有一个在 § 4.3.a（snapshot 之前）发生**。所以 snapshot 启用后：

- 这些数据可以放在 SRAM 任意区域（含非 retained 的 0x20050000+），**只要 snapshot 注册区段覆盖到它们**
- **不需要给它们加 `_PM_STARTUP_BSS`**——加了也对（更显式）但不再必须
- 这是**契约从静态 ld 注解转为动态 add_region 调用的转折**

### 5.3 真正必须 `_PM_STARTUP_BSS` 的数据

只有 § 3.2 列的 6 项：snapshot bootstrap chain 自己。其中 5 项在 C 代码、1 项在汇编，**当前全部已正确注解**。

### 5.4 不需要保电的（曾被怀疑过的）

| 符号 | 为什么 OK |
|---|---|
| `pm_wakeup_cause`（pm_impl.c:80, volatile 全局） | 睡前置 0、唤醒后 `pm_sleep_startup:632` 必重写、读发生在重写之后——**读前必写，无需跨睡眠保留** |

---

## 6. snapshot 部署清单

为 wifi_pm 真正启用 snapshot 时需要做什么。

### 6.1 PSRAM snapshot region 容量评估

当前 `system.ld:45`：
```text
snapshot (wxa!r) : ORIGIN = 0x280F0000, LENGTH = 64K
```

只有 64KB。覆盖范围估算：
- ILM（16KB）+ DLM（8KB）= 24KB
- LUNA_RAM（24KB）= 24KB（如果业务用了 LUNA）
- SRAM 增量（取决于业务规模）= 待估算

**实际生产工程建议至少扩到 128KB 起步**，按业务需要继续扩。

### 6.2 注册时机

`pm_snapshot_add_region()` 应在以下时机调用：
- `pm_impl_init()` 之后，第一次 `pm_set_config(PM_MODE_LIGHT_SLEEP)` 之前
- 通常放在 `main()` 早期或 PM 子系统初始化里
- 注册顺序无所谓（内部按数组追加）

### 6.3 应注册的区段（建议清单）

| 区段 | 范围 | 备注 |
|---|---|---|
| `.bss` 全段 | `__bss_start` ~ `__bss_end` | 用 ld 符号动态构造、不要硬编码地址 |
| `.data` 全段 | `__data_start` ~ `__data_end` 或类似 | 同上 |
| LUNA_RAM | `MEM_LUNA_BASE` ~ `MEM_LUNA_BASE + MEM_LUNA_SIZE` | 仅当业务链了 LUNA DSP 代码 |
| ILM `.cp_ilm_text` | 等价于 `__cp_ilm_text_start__` ~ `__cp_ilm_text_end__` | 可与 `.copy_table` 二选一 |

### 6.4 不能注册的区段

- `.pm_startup_bss`（Layer 1 自己管）
- `.ramcode` / `.pm.ramcode`（同上）
- flash 段（无意义）
- PSRAM 自身（snapshot 区不能 cover snapshot 区，会无限递归）

`pm_snapshot_add_region` 内部会做重叠检查：
- 与 `PM_STARTUP_RESERVED_BASE`（即 `.pm_startup_bss` 区域）重叠 → 返回 `PM_SNAPSHOT_ERR_RESERVED`（pm_impl.c:206）
- 与栈区（`_sstack` ~ `_estack`）重叠 → 同上
- 与已注册区段重叠 → 返回 `PM_SNAPSHOT_ERR_OVERLAP`（pm_impl.c:219）
- 容量不够 → 返回 `PM_SNAPSHOT_ERR_NOSPACE`（pm_impl.c:225）

调用方**必须检查返回值并断言成功**，否则漏注册无法察觉。

---

## 7. LUNA_RAM 不保电

`.luna.text/.luna.data/.luna.bss` `>LUNA AT>ROM` 的 VMA 落在 `0x200B0000`，**不在 0xDFF retention 范围内**。

- LMA 在 flash，冷启动时 `.scatab` 通过 scatload 把字节复制到 LUNA_RAM
- 深睡 → LUNA_RAM 全部掉电 → VMA 内容丢失
- 唤醒路径**不**重新跑 scatload → 内容**不会**自动恢复

**snapshot 启用后的标准解法**：把 `.luna.text/.luna.data/.luna.bss` 整体注册进 snapshot 区。当前不做的话，业务一旦真用上 LUNA DSP，必然踩坑。

---

## 8. 风险情景对比

| 风险 | wifi_pm 当前（仅 Layer 1） | snapshot 启用后 |
|---|---|---|
| retention 掩码收紧 | 高：未注解的 `.bss/.data` 漏到非保电区即崩 | **低**：snapshot 兜底 |
| ld 重排把 `.bss` 挪到非 SRAM 区 | 高 | **低**：snapshot 兜底（前提是 `add_region` 用 ld 符号 `__bss_start/__bss_end`）|
| 跨工程移植（`.bss` 落到非 retained 区）| 高 | **低**：移植时确保 `add_region` 调用一起搬迁 |
| **snapshot `add_region` 漏注册某区段**（新风险）| — | **中**：动态契约缺失，无编译告警 |
| **snapshot region 容量不够**（新风险）| — | **中**：`add_region` 返回 `PM_SNAPSHOT_ERR_NOSPACE`；调用方必须检查 |
| bootstrap chain 注解漏标 | 高 | **高**（不变）：bootstrap 是 snapshot 自己的依赖，绕不开 |

> **新框架下主要风险从「静态 ld 契约」转移到「动态 `add_region` 注册契约」**。形态变了，风险还在，但暴露面更隐蔽（动态 bug 比静态布局错误更难查）。

---

## 9. 行动建议（按现实优先级排）

| 优先级 | 动作 | 涉及仓库 | 说明 |
|---|---|---|---|
| **P0** | 在 wifi_pm（或 HAL PM 子系统）内统一调用 `pm_snapshot_add_region` 覆盖 `.bss` / `.data` / LUNA_RAM 等区段，用 ld 符号 `__bss_start/__bss_end` 等动态构造范围 | wifi_pm 或 HAL | snapshot 是声明的设计方向，必须落地 |
| **P0** | 评估并扩大 `system.ld:45` 的 snapshot region 容量，至少能容纳所有计划注册的区段 | wifi_pm | 64KB 不够实际工程用 |
| **P1** | 校验 § 3 列出的 bootstrap chain 全部正确注解（已是的列表打勾，缺失的补） | HAL | **当前列表已全 OK**，只需 review 时确认 |
| **P2** | 给 snapshot 注册过程加单元测试或断言：每次进 sleep 前检查 `add_region` 返回值 + checksum 验证（pm_impl.c:248 已有实现）| HAL / wifi_pm | 防漏注册的运行期保护 |
| **P3** | 给 § 4.3.a 中 `pm_psram_exit_sleep` / `pm_snapshot_restore` 加 `_PM_RAM_TEXT`（防止 snapshot 启用后有人误把它们的代码段也注册进 snapshot 区）| HAL | 防御性补强；当前 flash 已对 |
| **撤回** | 给 § 4.1 类 ① 的 9 个函数加 `_PM_RAM_TEXT` | — | 纯睡前不需要任何层防护 |
| **撤回** | 把 § 4.3.b 唤醒后函数都加 `_PM_RAM_TEXT` | — | snapshot 启用后这些函数即使从 RAM 跑也 OK |
| **降级** | save/restore 注解对称化（`BootClock_save` / `psram_cfg_save_and_sleep` / `vrtc_set_*`）| HAL | snapshot 方案下不再有功能性必要，纯命名/风格层面问题 |

---

## 10. 维护指南（给后续工程师的检查清单）

- **新增跨 WFI 数据** → **不需要**加 `_PM_STARTUP_BSS`，**但需要确认它落在已注册的 snapshot 区**。如果新数据不在已注册的 `.bss/.data` 范围（例如放进了 `.noinit` 段），必须显式 `add_region`。
- **新增 `_PM_RAM_TEXT` 函数** → 仅当函数处于 § 3.1 bootstrap chain 上才需要。其它函数加注解 = 占用 retained RAM 容量但无收益。
- **调整 retention 掩码（`pm_ram_retention` 参数）** → 不影响 snapshot；只影响 Layer 1 容量。**但要确保 snapshot bootstrap chain 仍在保电的子区域内**。
- **扩大 SRAM 使用** → 需要同步扩大 snapshot region 容量。
- **引入 LUNA DSP 代码** → 把 LUNA_RAM 加进 snapshot 注册清单；否则跨睡眠 DSP 状态丢失。
- **新加 PM 错误处理** → `pm_early_dump` 等错误路径在 § 4.3.b（snapshot 之后）。如果新增的错误处理在 § 4.3.a（snapshot 之前）调用，需要审查它的代码段位置。

---

## 后续追踪

| 项 | 优先级 | 状态 | 备注 |
|---|---|---|---|
| 实施 wifi_pm snapshot `add_region` 调用 | P0 | 未实施 | 确认 region 列表与 ld 符号 |
| 扩大 `system.ld` snapshot region 容量 | P0 | 未实施 | 与上面联动 |
| Bootstrap chain 注解 review | P1 | 已审计完成 | § 3 全部 ✅，无缺失项 |
| snapshot 注册的运行期断言 | P2 | 未实施 | `add_region` 返回值检查 |
| § 4.3.a 防御性 `_PM_RAM_TEXT` | P3 | 未实施 | 可选 |
| HAL save/restore 注解对称化 | 降级 | 未提交 | 命名层面，不阻塞 |
