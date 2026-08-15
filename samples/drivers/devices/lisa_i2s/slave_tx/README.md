# I2S 从模式发送示例

## 功能说明

演示如何使用 I2S 从模式发送音频数据。从设备接收主设备产生的时钟信号（BCK 和 LRCK），并通过 DOUT 引脚发送数据。

示例支持 ARCS EVB 和 Venusa RD EVB，构建时会根据 `BOARD` 选择对应的 I2S 设备、引脚、内部 SRAM 堆大小和 DMA 缓冲模式。

配置为标准 I2S 协议，16kHz 采样率、16位数据宽度、立体声模式。

## 硬件连接

### ARCS EVB

- **PA12**: I2S0_BCK（位时钟输入，由主设备提供）
- **PA13**: I2S0_LRCK（帧时钟/字选择输入，由主设备提供）
- **PA15**: I2S0_DOUT（数据输出）

连接到外部 I2S 主设备。从设备必须连接到主设备才能正常工作。

当前 ARCS EVB 板型配置启用 I2S1，PA12、PA13 和 PA15 分别复用为 I2S1_BCK、I2S1_LRCK 和 I2S1_DOUT。

### Venusa RD EVB

- **PA4**: I2S0_BCK（位时钟输入，由主设备提供）
- **PA5**: I2S0_LRCK（帧时钟/字选择输入，由主设备提供）
- **PA7**: I2S0_DOUT（数据输出）

使用 I2S0 驱动。将主设备的 BCK 和 LRCK 连接到 PA4 和 PA5，PA7 连接主设备 DIN，并确保两端 GND 共地。示例同时配置了 PA6 作为 I2S0_DIN，从模式发送场景无需连接该引脚。

## 使用场景

适用于以下场景：
- 向主设备发送音频数据
- 作为从设备发送音频流
- 主设备控制时钟的发送场景

## 示例步骤

1. 初始化发送缓冲区
2. 获取 I2S0 设备
3. 配置 I2S（从模式，标准 I2S，16位，16kHz，立体声，TX）
4. 设置事件回调函数
5. 预先加载要发送的数据（CONFIG_LISA_I2S_BLOCK_COUNT - 1 次）
6. 启动 I2S 发送
7. 固定发送 3 次（无外部主时钟时写超时仅记录日志，I/O 结果不作为成功条件）
8. 有界等待 TX_DONE 排空：有主时钟时等待 `tx_done_count` 追上 `tx_queued_count`
   并输出排空日志；无主时钟时最多等待 500 ms 后输出超时日志
9. 停止 I2S 发送；STOP 成功后输出 `LISA I2S SLAVE TX stopped`

ARCS EVB 使用 I2S1，Venusa RD EVB 使用 I2S0；板型对应的设备和引脚由 `board_configs/<BOARD>.conf` 与板型配置宏自动选择。

## 自动测试说明

本示例的自动测试只验证 I2S 从模式的配置、START、固定 3 次发送尝试、有界等待排空和 STOP 生命周期是否正常执行，不能证明发送的数据已被对端正确接收。从模式下 BCK、LRCK 由外部主设备提供：

- 有主时钟时：每个 DMA 块发送完成会触发 `LISA_I2S_EVENT_TX_DONE` 回调，主任务
  最多等待 500 ms，直到 `tx_done_count >= tx_queued_count` 并输出排空日志
- 无主时钟时：`lisa_i2s_write()` 在等待 100 ms 后返回 `-7`，已成功入队的块无法
  排空，主任务在 500 ms 超时后输出 `TX not drained` 日志并继续执行 STOP

CI 环境没有外部主设备时，排空超时属于预期行为，不影响测试通过。测试通过的唯一标志是 STOP 成功后输出的 `LISA I2S SLAVE TX stopped`。

## 编译

```{eval-rst}
.. include:: /sample_build.rst
```

在 SDK 根目录使用以下命令选择目标板型：

```bash
# ARCS EVB
./build.sh -C -S samples/drivers/devices/lisa_i2s/slave_tx -DBOARD=arcs_evb

# Venusa RD EVB
./build.sh -C -S samples/drivers/devices/lisa_i2s/slave_tx -DBOARD=venusa_rd_evb
```

## 烧录

```{eval-rst}
.. include:: /sample_flash.rst
```

## 预期输出

**终端输出：**

- 外部i2s master没有启动

```
********Arcs SDK 0.1.2 @ v0.0.1-960-g2f8d7197f7f6********
Running on hart-id: 1
I/elog            [1034:42:44.159 1 elog_async] EasyLogger V2.2.99 is initialize success.
I/main            [1034:42:44.160 1 main] ========================================
I/main            [1034:42:44.160 1 main]   LISA I2S SLAVE TX Example
I/main            [1034:42:44.160 1 main] ========================================
I/lisa_i2s_arcs   [1034:42:44.161 1 main] one transfer size: 1024
I/lisa_i2s_arcs   [1034:42:44.161 1 main] I2S0 Control: control=0x58026, argv=0x0
I/lisa_i2s_arcs   [1034:42:44.161 1 main] I2S configured: mode=1, protocol=0, data_width=0, bit_order: 0, sample_rate=16000, slot_mask=3, direction=1, echo=0, echo_slot_mask=0, use_tdm=0, tdm_slots=0, block_size:1024
I/lisa_i2s_arcs   [1034:42:44.161 1 main] I2S start TX: data=0x2800bd80, len=512, slot_mask=3, start_now=0
I/lisa_i2s_arcs   [1034:42:44.161 1 main] I2S  TX started
E/main            [1034:42:44.261 1 main] Failed to send data: -7
E/main            [1034:42:44.361 1 main] Failed to send data: -7
E/main            [1034:42:44.461 1 main] Failed to send data: -7
W/main            [1034:42:44.961 1 main] TX not drained in 500 ms: done=0 queued=4
I/main            [1034:42:44.962 1 main] LISA I2S SLAVE TX stopped
```

- 外部i2s master启动了发送之后

```
I/main            [1034:42:44.623 1 isr] TX completed
I/main            [1034:42:44.638 1 isr] TX completed
I/main            [1034:42:44.654 1 isr] TX completed
...
I/main            [1034:42:44.703 1 main] TX drained: done=N queued=N
I/main            [1034:42:44.704 1 main] LISA I2S SLAVE TX stopped
```

以上日志为示意：`TX completed` 次数与 `done`/`queued` 具体数值以 `CONFIG_LISA_I2S_BLOCK_COUNT` 和循环中 `lisa_i2s_write()` 成功入队的块数为准；排空完成的标志是 `done` 追上 `queued`。

**Venusa RD EVB 终端输出：**

Venusa RD EVB 正常发送时的应用层关键日志与 ARCS EVB 一致：

```text
I/main            LISA I2S SLAVE TX Example
I/main            TX completed
I/main            TX completed
I/main            LISA I2S SLAVE TX stopped
```

如果外部 I2S 主设备尚未输出 BCK 和 LRCK，`lisa_i2s_write()` 会在等待 100 ms 后返回 `-7`，属于预期行为，不影响 STOP 成功标志；主设备开始提供时钟后即可正常发送。`TX completed` 表示发送端完成一个缓冲区传输，不表示对端已经确认收到数据。

## 核心 API

| API | 说明 |
|-----|------|
| `lisa_device_get()` | 获取 I2S 设备 |
| `lisa_i2s_configure()` | 配置 I2S 参数 |
| `lisa_i2s_set_callback()` | 设置事件回调 |
| `lisa_i2s_write()` | 发送数据（非阻塞） |
| `lisa_i2s_trigger()` | 启动/停止 I2S |

## 关键代码

```c
/* 全局：TX_DONE 计数由 ISR 回调递增，主任务在等待循环中读取 */
static volatile uint32_t tx_done_count = 0;

/* 1. 获取 I2S 设备 */
lisa_device_t *i2s_dev = lisa_device_get("i2s0");

/* 计数复位：tx_done_count 与 ISR 回调共享，须在 START 前清零 */
tx_done_count = 0;
uint32_t tx_queued_count = 0;

/* 2. 配置 I2S: 从模式，标准 I2S，16位，16kHz，立体声，TX */
lisa_i2s_config_t config = LISA_I2S_DEFAULT_CONFIG_TX();
config.mode = LISA_I2S_MODE_SLAVE;  // 从模式
config.block_size = 1024;
int ret = lisa_i2s_configure(i2s_dev, &config);

/* 3. 设置回调函数 */
ret = lisa_i2s_set_callback(i2s_dev, i2s_event_callback, NULL);

/* 4. 预先加载要发送的数据，write 返回 0 表示入队成功才计数 */
for(int i = 0; i < CONFIG_LISA_I2S_BLOCK_COUNT - 1; i++) {
    ret = lisa_i2s_write(i2s_dev, (uint32_t *)tx_buffer,
                         BLOCK_SIZE / sizeof(uint32_t), 0);
    if (ret < 0) {
        LISA_LOGE(TAG, "Failed to send data: %d", ret);
        return -1;
    }
    tx_queued_count++;
}

/* 5. 启动 I2S 发送 */
ret = lisa_i2s_trigger(i2s_dev, LISA_I2S_DIRECTION_TX, LISA_I2S_CMD_START);

/* 6. 固定发送 3 次（CI 环境无外部主时钟，写超时仅记录日志，不作为成功条件） */
for (int i = 0; i < 3; i++) {
    ret = lisa_i2s_write(i2s_dev, (uint32_t *)tx_buffer, BLOCK_SIZE / sizeof(uint32_t), 100);
    if (ret < 0) {
        LISA_LOGE(TAG, "Failed to send data: %d", ret);
    } else {
        tx_queued_count++;
    }
}

/* 7. 有界等待 TX_DONE 排空，最多 500 ms */
TickType_t wait_start = xTaskGetTickCount();
while (tx_done_count < tx_queued_count &&
       (xTaskGetTickCount() - wait_start) < pdMS_TO_TICKS(500)) {
    vTaskDelay(pdMS_TO_TICKS(1));
}
if (tx_done_count >= tx_queued_count) {
    LISA_LOGI(TAG, "TX drained: done=%u queued=%u",
              (unsigned int)tx_done_count, (unsigned int)tx_queued_count);
} else {
    LISA_LOGW(TAG, "TX not drained in 500 ms: done=%u queued=%u",
              (unsigned int)tx_done_count, (unsigned int)tx_queued_count);
}

/* 8. 停止 I2S 发送 */
ret = lisa_i2s_trigger(i2s_dev, LISA_I2S_DIRECTION_TX, LISA_I2S_CMD_STOP);
if (ret != 0) {
    LISA_LOGE(TAG, "Failed to stop I2S: %d", ret);
    return -1;
}

/* 9. STOP 成功后输出测试通过标志 */
LISA_LOGI(TAG, "LISA I2S SLAVE TX stopped");
```

### Venusa RD EVB 关键配置

```c
/* Venusa RD EVB 使用 I2S0 */
#define I2S0_BCK    CSK_IOMUX_PAD_A, 4, 9
#define I2S0_LRCK   CSK_IOMUX_PAD_A, 5, 9
#define I2S0_DIN    CSK_IOMUX_PAD_A, 6, 9
#define I2S0_DOUT   CSK_IOMUX_PAD_A, 7, 9

lisa_device_t *i2s_dev = lisa_device_get("i2s0");
```

## 配置说明

### 板型配置

公共配置位于 `prj.conf`，其中启用了 LISA I2S 设备框架和 PSRAM 堆：

```kconfig
CONFIG_LISA_DEVICE=y
CONFIG_LISA_I2S_DEVICE=y
CONFIG_PSRAM_HEAP_SIZE=0x680000
```

板型专用配置位于 `board_configs/<BOARD>.conf`，构建时会根据 `BOARD` 自动加载：

```kconfig
# board_configs/arcs_evb.conf
CONFIG_HEAP_SIZE=0x10000
CONFIG_LISA_I2S1=y

# board_configs/venusa_rd_evb.conf
CONFIG_HEAP_SIZE=0x5000
CONFIG_LISA_I2S_PIPO=n
CONFIG_LISA_I2S0=y
```

| 开发板 | `BOARD` 值 | I2S 设备 | BCK | LRCK | DIN | DOUT | 内部 SRAM 堆 | DMA 缓冲模式 |
|----------|--------------|----------|-----|------|-----|------|----------------|------------------|
| ARCS EVB | `arcs_evb` | `i2s1` | PA12 | PA13 | PA14 | PA15 | 64 KiB | PiPo |
| Venusa RD EVB | `venusa_rd_evb` | `i2s0` | PA4 | PA5 | PA6 | PA7 | 20 KiB | 普通模式 |

当前 Venusa I2S 适配通过 `CONFIG_LISA_I2S_PIPO=n` 关闭 PiPo 双缓冲，使用普通 DMA 模式发送数据。ARCS EVB 保持 Kconfig 默认的 PiPo 模式。

### I2S 配置参数

- **模式**: `LISA_I2S_MODE_SLAVE`（从模式，接收时钟）
- **协议**: `LISA_I2S_PROTOCOL_PHILIPS`（标准 I2S）
- **数据位宽**: `LISA_I2S_DATA_WIDTH_16BIT`（16位）
- **采样率**: `LISA_I2S_SAMPLE_RATE_16K`（16kHz）
- **声道**: `LISA_I2S_SLOT_STEREO`（立体声）
- **block_size**: 1024 字节（对应 16ms 音频数据）

### 数据格式

对于 16 位立体声，每个 `uint32_t` 包含左右两个声道：
- 低 16 位：左声道数据
- 高 16 位：右声道数据

## 注意事项

1. **从设备依赖**：从模式下必须连接到主设备，由主设备提供 BCK、LRCK 时钟信号
2. **预加载数据**：启动前需预先加载 `CONFIG_LISA_I2S_BLOCK_COUNT - 1` 次数据，避免下溢
3. **时钟输入**：从模式下，BCK 和 LRCK 为输入，由主设备产生
4. **板型选择**：编译时的 `BOARD` 必须与实际开发板一致，在 ARCS EVB 和 Venusa RD EVB 之间切换时应使用 `-C` 清理旧的构建配置
5. **Venusa DMA 模式**：Venusa RD EVB 通过板型配置关闭 PiPo，使用普通 DMA 模式发送数据
6. **发送完成语义**：`TX completed` 只表示发送端缓冲区传输完成，I2S 总线没有接收端应答机制，需通过接收端数据或逻辑分析仪确认数据内容
