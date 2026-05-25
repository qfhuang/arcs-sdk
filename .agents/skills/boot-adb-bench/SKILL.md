---
name: boot-adb-bench
description: Use when measuring ADB push/pull throughput in uboot recovery mode on arcs_evb. Covers SD raw sectors and NAND raw read targets.
---

# Boot ADB Bench

测量 uboot recovery 模式下 `adb push` / `adb pull` 吞吐量的完整流程：编译、烧录、等待 recovery 枚举、跑 benchmark、输出汇总。

## 前提

- 板子通过 USB 连接主机（`/dev/ttyACM0` 可见）
- `NUCLEI_TOOLCHAIN_PATH` 已设置，或工具链在 PATH 中
- Python 3.9+

## 用法

```bash
python3 .agents/skills/boot-adb-bench/scripts/bench_uboot_adb.py [options]
```

### 选项

| 选项 | 说明 | 默认 |
|------|------|------|
| `--serial <id>` | adb serial（一个设备时可省略） | 自动检测 |
| `--size-mb <n>` | SD RAW 每轮文件大小 MiB | 10 |
| `--nand-size-mb <n>` | NAND 每轮文件大小 MiB | 3 |
| `--rounds <n>` | 每目标测试轮数 | 3 |
| `--targets <list>` | 逗号分隔：`sd_raw,nand_read,nand_write` | `sd_raw,nand_read` |
| `--nand-addr-hex <hex>` | NAND 基地址 | `40000` |
| `--sd-raw-addr-hex <hex>` | SD RAW 起始字节地址 | `20000` |
| `--out-root <path>` | 产物根目录 | `.cache/boot_adb_bench` |
| `--skip-build` | 跳过编译步骤 | — |
| `--skip-burn` | 跳过烧录步骤 | — |
| `--port <dev>` | 串口路径 | 自动检测 `/dev/ttyACM*` |

### 示例

```bash
# 全流程：编译 + 烧录 + 测 SD RAW / NAND 读
python3 .agents/skills/boot-adb-bench/scripts/bench_uboot_adb.py

# 已烧录，跳过编译和烧录
python3 .agents/skills/boot-adb-bench/scripts/bench_uboot_adb.py --skip-build --skip-burn

# 测 NAND 写入（会擦除 app 区，测后需重新烧录）
python3 .agents/skills/boot-adb-bench/scripts/bench_uboot_adb.py --skip-build --skip-burn --targets nand_write
```

## 编译配置

脚本使用 `samples/subsys/uboot/recovery_basic`（CherryUSB + SDMMC RAW + SDMMC FS），产物为 `build/boot.bin`，烧到 `0x0`；无有效 app 时自动停留在 recovery 模式。

不测试 adb push/pull 到文件系统——仅测 RAW 扇区路径。FS 保持开启是为了确保 SD 卡硬件被正确初始化（SDMMC RAW 依赖 storage-prepare 阶段的 sdmmc probe）。

## 测试顺序

`sd_raw` 目标每轮交替 push + pull。每次 adb 操作后有 1 秒冷却间隔——CherryUSB 大文件传输后 USB 包池需要通过 TX completion 中断回收缓冲区，立刻发下一条命令会导致包池耗尽死锁。

## 产物

每次运行在 `--out-root/<timestamp>/` 下生成：

- `summary.txt` — 各目标 avg/min/max MB/s
- `results.tsv` — 每轮原始数据
- `push_*/pull_*_r*.txt` — 每轮 adb 原始输出

## PASS 判定

脚本结束且 `summary.txt` 存在、包含所有请求目标的行即视为成功。
吞吐量本身无 PASS/FAIL 阈值，供人工分析。

## nand_write 注意事项

`nand_write` 会将测试文件写入 `0x40000`（app 区起始），运行后固件需重新烧录。
