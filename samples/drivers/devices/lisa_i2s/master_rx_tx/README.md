# I2S 主模式双向传输示例

## 功能说明

演示如何使用 I2S 主模式同时进行发送和接收（全双工）。主设备产生时钟信号（BCK 和 LRCK），并通过 DOUT 引脚发送数据，同时通过 DIN 引脚接收数据。示例支持 ARCS EVB 和 Venusa RD EVB，构建时会根据 `BOARD` 选择对应的 I2S0 引脚、内部 SRAM 堆大小和 DMA 缓冲模式。

配置为标准 I2S 协议，16kHz 采样率、16位数据宽度、立体声模式。

## 硬件连接

### ARCS EVB

- **PA12**: I2S0_BCK（位时钟输出）
- **PA13**: I2S0_LRCK（帧时钟/字选择输出）
- **PA14**: I2S0_DIN（数据输入）
- **PA15**: I2S0_DOUT（数据输出）

### Venusa RD EVB

- **PA4**: I2S0_BCK（位时钟输出）
- **PA5**: I2S0_LRCK（帧时钟/字选择输出）
- **PA6**: I2S0_DIN（数据输入）
- **PA7**: I2S0_DOUT（数据输出）

连接外部 I2S 从设备时，将当前板型的 BCK 和 LRCK 连接到从设备时钟引脚，DOUT 连接从设备数据输入，DIN 连接从设备数据输出，并确保共地。进行本机回环测试时，可直接将当前板型的 DOUT 与 DIN 相连。

## 使用场景

适用于以下场景：
- 音频全双工通信
- 音频回环测试
- 同时录音和播放
- 需要主设备控制时钟的双向传输场景

## 示例步骤

1. 根据板型配置 I2S0 引脚
2. 初始化发送缓冲区并获取 I2S0 设备
3. 配置 I2S（主模式，标准 I2S，16位，16kHz，立体声，双向）
4. 设置事件回调函数
5. 预先加载要发送的数据（CONFIG_LISA_I2S_BLOCK_COUNT - 1 次）
6. 启动 I2S 双向传输
7. 创建接收和发送任务
8. 主循环（持续运行）

## 编译

```{eval-rst}
.. include:: /sample_build.rst
```

在 SDK 根目录使用以下命令选择目标板型：

```bash
# ARCS EVB
./build.sh -C -S samples/drivers/devices/lisa_i2s/master_rx_tx -DBOARD=arcs_evb

# Venusa RD EVB
./build.sh -C -S samples/drivers/devices/lisa_i2s/master_rx_tx -DBOARD=venusa_rd_evb
```

## 烧录

```{eval-rst}
.. include:: /sample_flash.rst
```

## 预期输出

**ARCS EVB 终端输出：**

```text
********Arcs SDK 0.1.2 @ v0.0.1-917-g14ea2d8ccfe3********
Running on hart-id: 1
I/elog            [1034:42:44.159 1 elog_async] EasyLogger V2.2.99 is initialize success.
I/main            [1034:42:44.160 1 main] ========================================
I/main            [1034:42:44.160 1 main]   LISA I2S Master RX & TX Example
I/main            [1034:42:44.160 1 main] ========================================
I/lisa_i2s_arcs   [1034:42:44.161 1 main] one transfer size: 1024
I/lisa_i2s_arcs   [1034:42:44.161 1 main] I2S0 Control: control=0x5a025, argv=0x3e80
I/lisa_i2s_arcs   [1034:42:44.161 1 main] I2S configured: mode=0, protocol=0, data_width=0, bit_order: 0, sample_rate=16000, slot_mask=3, direction=3, echo=0, echo_slot_mask=0, use_tdm=0, tdm_slots=0, block_size:1024
I/lisa_i2s_arcs   [1034:42:44.361 1 main] I2S start RX: data=0x2800ce00, len=512, slot_mask=3, start_now=0
I/lisa_i2s_arcs   [1034:42:44.362 1 main] I2S RX TX started
I/main            [1034:42:44.377 1 isr] TX completed
I/main            [1034:42:44.378 1 isr] RX completed
I/main            [1034:42:44.378 1 i2s rx] Received 1024 bytes data
I/main            [1034:42:44.378 1 i2s rx] [0] 0 [1] 1 [2] 2 [3] 3
[4] 4 [5] 5 [6] 6 [7] 7

I/main            [1034:42:44.393 1 isr] TX completed
I/main            [1034:42:44.394 1 isr] RX completed
I/main            [1034:42:44.394 1 i2s rx] Received 1024 bytes data
I/main            [1034:42:44.394 1 i2s rx] [0] 0 [1] 1 [2] 2 [3] 3
[4] 4 [5] 5 [6] 6 [7] 7
...
```

**Venusa RD EVB 终端输出：**

Venusa RD EVB 正常收发时的应用层关键日志与 ARCS EVB 一致：

```text
I/main            LISA I2S Master RX & TX Example
I/main            TX completed
I/main            RX completed
I/main            Received 1024 bytes data
I/main            [0] 0 [1] 1 [2] 2 [3] 3
[4] 4 [5] 5 [6] 6 [7] 7
```

接收数据取决于外部 I2S 从设备的输出。使用 DOUT 与 DIN 本机回环时，接收数据应与发送缓冲区中的递增序列一致。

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
/* 1. 根据板型选择 I2S0 引脚 */
#if defined(CONFIG_BOARD_ARCS_EVB)
#define I2S0_BCK    CSK_IOMUX_PAD_A, 12, 9
#define I2S0_LRCK   CSK_IOMUX_PAD_A, 13, 9
#define I2S0_DIN    CSK_IOMUX_PAD_A, 14, 9
#define I2S0_DOUT   CSK_IOMUX_PAD_A, 15, 9
#elif defined(CONFIG_BOARD_VENUSA_RD_EVB)
#define I2S0_BCK    CSK_IOMUX_PAD_A, 4, 9
#define I2S0_LRCK   CSK_IOMUX_PAD_A, 5, 9
#define I2S0_DIN    CSK_IOMUX_PAD_A, 6, 9
#define I2S0_DOUT   CSK_IOMUX_PAD_A, 7, 9
#endif

void lisa_i2s0_pinmux(void)
{
    IOMuxManager_PinConfigure(I2S0_LRCK);
    IOMuxManager_PinConfigure(I2S0_BCK);
    IOMuxManager_PinConfigure(I2S0_DOUT);
    IOMuxManager_PinConfigure(I2S0_DIN);
}

/* 2. 获取 I2S 设备 */
lisa_device_t *i2s_dev = lisa_device_get("i2s0");

/* 3. 配置 I2S：主模式，标准 I2S，16位，16kHz，立体声，双向 */
lisa_i2s_config_t config = LISA_I2S_DEFAULT_CONFIG_TX();
config.direction = LISA_I2S_DIRECTION_BOTH;  // 双向传输
config.block_size = 1024;
int ret = lisa_i2s_configure(i2s_dev, &config);

/* 4. 设置回调函数 */
ret = lisa_i2s_set_callback(i2s_dev, i2s_event_callback, NULL);

/* 5. 预先加载要发送的数据 */
for(int i = 0; i < CONFIG_LISA_I2S_BLOCK_COUNT - 1; i++) {
    ret = lisa_i2s_write(i2s_dev, (uint32_t *)tx_buffer, 
                         BLOCK_SIZE / sizeof(uint32_t), 0);
}

/* 6. 启动 I2S 双向传输 */
ret = lisa_i2s_trigger(i2s_dev, LISA_I2S_DIRECTION_BOTH, LISA_I2S_CMD_START);

/* 7. 创建接收和发送任务 */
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

## 配置说明

### 板型配置

公共配置位于 `prj.conf`，其中启用了 I2S0 和 PSRAM 堆：

```kconfig
CONFIG_LISA_DEVICE=y
CONFIG_LISA_I2S_DEVICE=y
CONFIG_LISA_I2S0=y
CONFIG_PSRAM_HEAP_SIZE=0x680000
```

板型专用配置位于 `board_configs/<BOARD>.conf`，构建时会根据 `BOARD` 自动加载：

```kconfig
# board_configs/arcs_evb.conf
CONFIG_HEAP_SIZE=0x10000

# board_configs/venusa_rd_evb.conf
CONFIG_HEAP_SIZE=0x5000
CONFIG_LISA_I2S_PIPO=n
```

| 开发板 | `BOARD` 值 | I2S 设备 | BCK | LRCK | DIN | DOUT | 内部 SRAM 堆 | DMA 缓冲模式 |
|----------|--------------|----------|-----|------|-----|------|----------------|------------------|
| ARCS EVB | `arcs_evb` | `i2s0` | PA12 | PA13 | PA14 | PA15 | 64 KiB | PiPo |
| Venusa RD EVB | `venusa_rd_evb` | `i2s0` | PA4 | PA5 | PA6 | PA7 | 20 KiB | 普通模式 |

Venusa RD EVB 的普通 SRAM 空间小于 ARCS EVB，因此使用 20 KiB 内部堆。当前 Venusa I2S TX 适配使用普通 DMA 模式，板型配置通过 `CONFIG_LISA_I2S_PIPO=n` 关闭 PiPo 双缓冲。

### I2S 配置参数

- **模式**: `LISA_I2S_MODE_MASTER`（主模式，产生时钟）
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

1. **双向传输**：需要同时配置 TX 和 RX，使用 `LISA_I2S_DIRECTION_BOTH`
2. **任务分离**：建议创建独立的 RX 和 TX 任务分别处理接收和发送
3. **预加载数据**：启动前需预先加载 `CONFIG_LISA_I2S_BLOCK_COUNT - 1` 次数据
4. **主设备职责**：主模式下，BCK 和 LRCK 为输出，由主设备产生时钟
5. **线程安全**：驱动支持全双工通信，可在不同线程中同时进行收发操作
6. **板型选择**：编译时的 `BOARD` 必须与实际开发板一致，在 ARCS EVB 和 Venusa RD EVB 之间切换时应使用 `-C` 清理旧的构建配置
7. **Venusa DMA 模式**：Venusa RD EVB 通过板型配置关闭 PiPo，使用普通 DMA 模式进行全双工收发
