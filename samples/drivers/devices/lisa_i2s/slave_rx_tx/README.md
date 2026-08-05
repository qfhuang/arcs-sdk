# I2S 从模式双向传输示例

## 功能说明

演示如何使用 I2S 从模式同时进行发送和接收（全双工）。从设备接收主设备产生的时钟信号（BCK 和 LRCK），并通过 DOUT 引脚发送数据，同时通过 DIN 引脚接收数据。

示例支持 ARCS EVB 和 Venusa RD EVB，构建时会根据 `BOARD` 选择对应的 I2S 设备、引脚、内部 SRAM 堆大小和 DMA 缓冲模式。

配置为标准 I2S 协议，16kHz 采样率、16位数据宽度、立体声模式。

## 硬件连接

### ARCS EVB

- **PA12**: I2S0_BCK（位时钟输入，由主设备提供）
- **PA13**: I2S0_LRCK（帧时钟/字选择输入，由主设备提供）
- **PA14**: I2S0_DIN（数据输入）
- **PA15**: I2S0_DOUT（数据输出）

连接到外部 I2S 主设备。从设备必须连接到主设备才能正常工作。

当前 ARCS EVB 板型配置启用 I2S1，PA12、PA13、PA14 和 PA15 分别复用为 I2S1_BCK、I2S1_LRCK、I2S1_DIN 和 I2S1_DOUT。

### Venusa RD EVB

- **PA4**: I2S0_BCK（位时钟输入，由主设备提供）
- **PA5**: I2S0_LRCK（帧时钟/字选择输入，由主设备提供）
- **PA6**: I2S0_DIN（数据输入）
- **PA7**: I2S0_DOUT（数据输出）

使用 I2S0 驱动。将主设备的 BCK 和 LRCK 连接到 PA4 和 PA5，主设备 DOUT 连接 PA6，主设备 DIN 连接 PA7，并确保两端 GND 共地。

## 使用场景

适用于以下场景：
- 从设备全双工音频通信
- 音频回环测试（从设备端）
- 同时向主设备发送和接收音频数据
- 主设备控制时钟的双向传输场景

## 示例步骤

1. 初始化发送缓冲区
2. 获取 I2S0 设备
3. 配置 I2S（从模式，标准 I2S，16位，16kHz，立体声，双向）
4. 设置事件回调函数
5. 预先加载要发送的数据（CONFIG_LISA_I2S_BLOCK_COUNT - 1 次）
6. 启动 I2S 双向传输
7. 创建接收和发送任务
8. 主循环（持续运行）

ARCS EVB 使用 I2S1，Venusa RD EVB 使用 I2S0；板型对应的设备和引脚由 `board_configs/<BOARD>.conf` 与板型配置宏自动选择。

## 编译

```{eval-rst}
.. include:: /sample_build.rst
```

在 SDK 根目录使用以下命令选择目标板型：

```bash
# ARCS EVB
./build.sh -C -S samples/drivers/devices/lisa_i2s/slave_rx_tx -DBOARD=arcs_evb

# Venusa RD EVB
./build.sh -C -S samples/drivers/devices/lisa_i2s/slave_rx_tx -DBOARD=venusa_rd_evb
```

## 烧录

```{eval-rst}
.. include:: /sample_flash.rst
```

## 预期输出

**终端输出：**

- 外部i2s master启动收发之前，从设备输出错误信息
- 外部i2s master启动收发之后，从设备输出正常信息

```
********Arcs SDK 0.1.2 @ v0.0.1-917-g14ea2d8ccfe3********
Running on hart-id: 1
I/elog            [1034:42:44.159 1 elog_async] EasyLogger V2.2.99 is initialize success.
I/main            [1034:42:44.160 1 main] ========================================
I/main            [1034:42:44.160 1 main]   LISA I2S SLAVE TX RX Example
I/main            [1034:42:44.160 1 main] ========================================
I/lisa_i2s_arcs   [1034:42:44.161 1 main] one transfer size: 1024
I/lisa_i2s_arcs   [1034:42:44.161 1 main] I2S1 Control: control=0x5a026, argv=0x0
I/lisa_i2s_arcs   [1034:42:44.161 1 main] I2S configured: mode=1, protocol=0, data_width=0, bit_order: 0, sample_rate=16000, slot_mask=3, direction=3, echo=0, echo_slot_mask=0, use_tdm=0, tdm_slots=0, block_size:1024
I/lisa_i2s_arcs   [1034:42:44.161 1 main] I2S start RX: data=0x2800ce00, len=512, slot_mask=3, start_now=0
I/lisa_i2s_arcs   [1034:42:44.162 1 main] I2S start TX: data=0x2800bd80, len=512, slot_mask=3, start_now=0
I/lisa_i2s_arcs   [1034:42:44.162 1 main] I2S RX TX started
E/main            [1034:42:44.562 1 i2s tx] Failed to send data: -7
E/main            [1034:42:44.661 1 i2s rx] Failed to receive data: -7
E/main            [1034:42:44.662 1 i2s tx] Failed to send data: -7
E/main            [1034:42:44.761 1 i2s rx] Failed to receive data: -7
E/main            [1034:42:44.762 1 i2s tx] Failed to send data: -7
I/main            [1034:42:45.009 1 isr] TX completed
I/main            [1034:42:45.010 1 isr] RX completed
I/main            [1034:42:45.010 1 i2s rx] Received 1024 bytes data
I/main            [1034:42:45.010 1 i2s rx] [0] 0 [1] 1 [2] 2 [3] 3
[4] 4 [5] 5 [6] 6 [7] 7
I/main            [1034:42:45.025 1 isr] TX completed
I/main            [1034:42:45.026 1 isr] RX completed
I/main            [1034:42:45.026 1 i2s rx] Received 1024 bytes data
I/main            [1034:42:45.026 1 i2s rx] [0] 0 [1] 1 [2] 2 [3] 3
[4] 4 [5] 5 [6] 6 [7] 7
...
```

**Venusa RD EVB 终端输出：**

Venusa RD EVB 正常收发时的应用层关键日志与 ARCS EVB 一致：

```text
I/main            LISA I2S SLAVE TX RX Example
I/main            TX completed
I/main            RX completed
I/main            Received 1024 bytes data
I/main            [0] 0 [1] 1 [2] 2 [3] 3
[4] 4 [5] 5 [6] 6 [7] 7
```

如果外部 I2S 主设备尚未输出 BCK、LRCK 和数据，`lisa_i2s_write()` 与 `lisa_i2s_read()` 会在等待 100 ms 后返回 `-7`；主设备启动全双工收发后即可正常传输。

## 核心 API

| API | 说明 |
|-----|------|
| `lisa_device_get()` | 获取 I2S 设备 |
| `lisa_i2s_configure()` | 配置 I2S 参数 |
| `lisa_i2s_set_callback()` | 设置事件回调 |
| `lisa_i2s_write()` | 发送数据（非阻塞） |
| `lisa_i2s_read()` | 接收数据（阻塞） |
| `lisa_i2s_trigger()` | 启动/停止 I2S |

## 关键代码

```c
/* 1. 获取 I2S 设备 */
lisa_device_t *i2s_dev = lisa_device_get("i2s0");

/* 2. 配置 I2S: 从模式，标准 I2S，16位，16kHz，立体声，双向 */
lisa_i2s_config_t config = LISA_I2S_DEFAULT_CONFIG_TX();
config.mode = LISA_I2S_MODE_SLAVE;  // 从模式
config.direction = LISA_I2S_DIRECTION_BOTH;  // 双向传输
config.block_size = 1024;
int ret = lisa_i2s_configure(i2s_dev, &config);

/* 3. 设置回调函数 */
ret = lisa_i2s_set_callback(i2s_dev, i2s_event_callback, NULL);

/* 4. 预先加载要发送的数据 */
for(int i = 0; i < CONFIG_LISA_I2S_BLOCK_COUNT - 1; i++) {
    ret = lisa_i2s_write(i2s_dev, (uint32_t *)tx_buffer, 
                         BLOCK_SIZE / sizeof(uint32_t), 0);
}

/* 5. 启动 I2S 双向传输 */
ret = lisa_i2s_trigger(i2s_dev, LISA_I2S_DIRECTION_BOTH, LISA_I2S_CMD_START);

/* 6. 创建接收和发送任务 */
xTaskCreate(i2s_rx_task, "i2s rx", 4096, i2s_dev, 9, NULL);
xTaskCreate(i2s_tx_task, "i2s tx", 4096, i2s_dev, 8, NULL);

/* RX 任务中循环接收数据 */
while (1) {
    uint8_t *rx_buffer = NULL;
    uint32_t len = 0;
    ret = lisa_i2s_read(i2s_dev, &rx_buffer, &len, 100);
    if (ret == 0) {
        LISA_LOGI(TAG, "Received %d bytes data", len);
    }
}

/* TX 任务中循环发送数据 */
while (1) {
    ret = lisa_i2s_write(i2s_dev, (uint32_t *)tx_buffer, 
                         BLOCK_SIZE / sizeof(uint32_t), 100);
}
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

当前 Venusa I2S 适配通过 `CONFIG_LISA_I2S_PIPO=n` 关闭 PiPo 双缓冲，使用普通 DMA 模式进行全双工收发。ARCS EVB 保持 Kconfig 默认的 PiPo 模式。

### I2S 配置参数

- **模式**: `LISA_I2S_MODE_SLAVE`（从模式，接收时钟）
- **协议**: `LISA_I2S_PROTOCOL_PHILIPS`（标准 I2S）
- **数据位宽**: `LISA_I2S_DATA_WIDTH_16BIT`（16位）
- **采样率**: `LISA_I2S_SAMPLE_RATE_16K`（16kHz）
- **声道**: `LISA_I2S_SLOT_STEREO`（立体声）
- **方向**: `LISA_I2S_DIRECTION_BOTH`（双向传输）
- **block_size**: 1024 字节（对应 16ms 音频数据）

### 数据格式

对于 16 位立体声，每个 `uint32_t` 包含左右两个声道：
- 低 16 位：左声道数据
- 高 16 位：右声道数据

## 注意事项

1. **从设备依赖**：从模式下必须连接到主设备，由主设备提供 BCK 和 LRCK 时钟信号
2. **双向传输**：需要同时配置 TX 和 RX，使用 `LISA_I2S_DIRECTION_BOTH`
3. **任务分离**：建议创建独立的 RX 和 TX 任务分别处理接收和发送 
4. **预加载数据**：启动前需预先加载 `CONFIG_LISA_I2S_BLOCK_COUNT - 1` 次数据
5. **时钟输入**：从模式下，BCK 和 LRCK 为输入，由主设备产生
6. **线程安全**：驱动支持全双工通信，可在不同线程中同时进行收发操作
7. **板型选择**：编译时的 `BOARD` 必须与实际开发板一致，在 ARCS EVB 和 Venusa RD EVB 之间切换时应使用 `-C` 清理旧的构建配置
8. **Venusa DMA 模式**：Venusa RD EVB 通过板型配置关闭 PiPo，使用普通 DMA 模式进行全双工收发
