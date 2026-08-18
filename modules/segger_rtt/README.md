# SEGGER RTT

SEGGER Real-Time Transfer 的上游代码，与 SoC 无关，ARCS 与 VenusA 共用。

| 项目 | 说明 |
| --- | --- |
| 上游 | <https://www.segger.com/downloads/systemview/SystemView_Src_V360e.zip> |
| 版本 | SEGGER SystemView V3.60e |
| 包校验 | `sha256:03554d68fb03aebe763d062639f335f0841d8ae39b816dae6375b3a6eef89328`（325974 字节） |
| 许可 | BSD-1-Clause（仅要求保留版权声明，见 `LICENSE`） |
| 本地改动 | **无**——上游源码逐字节未改，仅换行符由 CRLF 统一为 LF |

芯片相关的内容（段放置、SORT_KEY、启动清零、cache 属性）由使用方的
`soc/<chip>/segger_rtt_port/` 提供，本仓库不含任何芯片特定逻辑。

## 段放置：用上游扩展点，不改源码

RTT 控制块需要落在地址可预期的独立段中——J-Link 靠扫描 RAM 中的 `"SEGGER RTT"`
魔数定位它，若混在 `.bss` 里，地址会随其它模块增删而漂移。

这一点通过上游提供的宏实现，`CMakeLists.txt` 中定义：

```cmake
target_compile_definitions(segger_rtt PRIVATE SEGGER_RTT_SECTION=\".segger_rtt\")
```

上游 `SEGGER_RTT.c` 据此为控制块加上 section 属性，`SEGGER_RTT_Conf.h` 还会自动
派生 `SEGGER_RTT_BUFFER_SECTION`，使环形缓冲区一并进入该段。段的具体地址由各
SoC 的链接脚本决定。

> 早期版本曾在 `SEGGER_RTT.c` 中硬编码 `__attribute__((section(".segger_rtt")))`
> 来达到同样效果。在 `SEGGER_RTT_SECTION` 已定义的情况下二者重复，arcs_evb 实测
> 去掉该行后 `helloworld.bin` 逐字节不变，故不再保留，改用上游扩展点。

## 核对与升级

```sh
curl -sLO https://www.segger.com/downloads/systemview/SystemView_Src_V360e.zip
sha256sum SystemView_Src_V360e.zip     # 应与上表一致
diff --strip-trailing-cr <(unzip -p SystemView_Src_V360e.zip SEGGER/SEGGER_RTT.c) SEGGER_RTT.c
```

因无本地补丁，升级上游只需用新版文件覆盖（并统一换行符），无需 rebase 任何改动。

## 未参与编译的文件

| 文件 | 原因 |
| --- | --- |
| `SEGGER_RTT_Syscalls_GCC.c` | 用强符号 `_write` / `_write_r` 把 newlib 的 printf 导向 RTT。本 SDK 已有更完整的路径——`CONFIG_PRINTF_LOG_REDIRECT` 将 printf 接入 lisa_log，再由 `CONFIG_LOG_BACKEND_SEGGER_RTT` 分发到 RTT，且能同时输出到 UART。启用本文件还会与 `system/newlib_stubs.c` 的强符号 `_write_r` 冲突。属**评估后决定不采用**，非待办。 |
| `SEGGER_SYSVIEW.c` | SystemView 实时任务追踪，走 RTT 通道 1。需 RTOS 提供任务切换/中断事件钩子、按芯片配置 `SEGGER_SYSVIEW_Conf.h`、并在启动时调用 `SEGGER_SYSVIEW_Conf()`，三者本 SDK 均未接入。属**待实现功能**，代码保留以便日后启用。 |

## 使用

```conf
CONFIG_LOG=y
CONFIG_LOG_BACKEND_SEGGER_RTT=y   # select SUPPORT_SEGGER_RTT
```

读取方式见 SDK 文档 `docs/zh/build_and_debug/gdb.rst` 的「RTT 日志」一节。
