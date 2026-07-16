# LISA JPEG 组件

`lisa_jpeg` 封装 ARCS JPEG 硬件、GPDMA 和 DMA2D，提供完整帧编码、分片流式编码以及 JPEG 解码接口。

可参考以下 sample：

- [`samples/subsys/usb/device/uvc_jpeg`](../../samples/subsys/usb/device/uvc_jpeg/README.md)：DVP 摄像头、JPEG 编解码和 TinyUSB UVC 输出。
- [`samples/network/micro-rtsp-c/av_stream`](../../samples/network/micro-rtsp-c/av_stream/README.md)：完整帧编码和 RTSP 输出。

## 功能

- JPEG 硬件编码，质量范围为 1～99，质量为 0 时使用默认值 75。
- 分片流式 JPEG 编码，输入支持 YUV422 和 RGB565。
- JPEG 硬件解码，输出支持 YUY2 和 RGB565。
- YUY2 解码支持 1:1、1:2、1:3 和 1:4 DMA2D 缩放。
- YUY2 解码支持整帧模式和低内存 MCU-row 模式。
- 编码和解码共享 JPEG 硬件锁，避免同一时刻并发访问 JPEG IP。

## 重要限制：MCU 格式转换模式

`CONFIG_LISA_JPEG_ENCODER_SOFTWARE_MCU_CONVERSION` 控制 MCU 格式转换方式：

| 配置 | 内部值 | MCU 格式转换方式 |
| --- | --- | --- |
| `CONFIG_LISA_JPEG_ENCODER_SOFTWARE_MCU_CONVERSION=y` | `USE_SOFTWARE_MCU_CONVERSION=1` | CPU 软件转换 |
| `CONFIG_LISA_JPEG_ENCODER_SOFTWARE_MCU_CONVERSION=n` | `USE_SOFTWARE_MCU_CONVERSION=0` | DMA2D 硬件转换 |

### 流式编码

流式编码应使用 DMA2D 完成 MCU 格式转换，即：

```ini
CONFIG_LISA_JPEG_ENCODER_SOFTWARE_MCU_CONVERSION=n
```

对应的内部编译值必须为：

```c
#define USE_SOFTWARE_MCU_CONVERSION 0
```

已验证的软件 MCU 转换存在以下问题：

- CPU 需要逐像素重排 YUV/RGB 数据，编码速度明显低于 DMA2D。
- DVP 连续采集时，CPU 转换会压缩分片处理时间窗口，提高 raw buffer 和 ready queue 来不及周转的概率。
- 分片丢失后整帧会被放弃，应用层可能长时间拿不到完整图像，最终出现 camera capture timeout。

因此流式摄像头场景不要使用 `USE_SOFTWARE_MCU_CONVERSION=1`。

> 当前实现核对：`lisa_jpeg_encoder_stream_feed()` 有独立的 slice-to-MCU 路径。如果目标分支仍直接调用
> `yuyv_slice_to_jpeg_mcu()` 或 `rgb565_slice_to_jpeg_mcu()`，说明该分支仍在使用 CPU 转换，仅设置上述
> Kconfig 还不能把流式路径切换到 DMA2D。集成时必须结合代码或运行日志确认实际路径。

### 非流式编码

非流式接口 `lisa_jpeg_encode()` 使用 DMA2D 进行 MCU 格式转换时存在已知问题，当前暂不可用。也就是说，
`lisa_jpeg_encode()` 暂时不能使用 `USE_SOFTWARE_MCU_CONVERSION=0` 的硬件转换路径。

非流式编码需要使用软件 MCU 转换时，应配置：

```ini
CONFIG_LISA_JPEG_ENCODER_SOFTWARE_MCU_CONVERSION=y
```

该选项目前是组件级全局编译配置，不能在同一固件中分别为流式和非流式 API 选择不同实现。因此，同一固件若同时需要
高可靠流式编码和 `lisa_jpeg_encode()`，必须先拆分两种模式的配置或完善对应实现，不能直接共用当前全局开关。

不要在 `lisa_jpeg_encoder.c` 中把 `USE_SOFTWARE_MCU_CONVERSION` 两个分支都硬编码成同一个值。产品工程应通过
Kconfig 选择模式，并在启动日志中打印最终生效的转换方式。

## 配置

在 `prj.conf` 中启用组件和底层 JPEG HAL：

```ini
CONFIG_LISA_JPEG=y
CONFIG_ARCS_HAL_LS_JPEG=y
```

主要配置项：

| 配置 | 说明 |
| --- | --- |
| `CONFIG_LISA_JPEG_ENCODER_SOFTWARE_MCU_CONVERSION` | 编码器 MCU 格式转换方式，使用前必须阅读上面的模式限制 |
| `CONFIG_LISA_JPEG_DECODER_WAIT_TIMEOUT_US` | 旧解码接口等待 DMA 的软超时时间 |
| `CONFIG_LISA_JPEG_ENCODE_GPDMA_IN_CH` | 旧编码接口的 MCU 输入 GPDMA 通道，范围 0～5 |
| `CONFIG_LISA_JPEG_ENCODE_DMA2D_OUT_CH` | 旧编码接口的 ECS 输出 DMA2D 通道，范围 6～9 |
| `CONFIG_LISA_JPEG_ENCODE_EXT_DMA2D_IN_CH` | `lisa_jpeg_encode()` 硬件 MCU 转换输入 DMA2D 通道 |
| `CONFIG_LISA_JPEG_ENCODE_EXT_DMA2D_TRANSFER_CH` | `lisa_jpeg_encode()` JPEG PixelBuf 输入 DMA2D 通道 |
| `CONFIG_LISA_JPEG_ENCODE_EXT_DMA2D_OUT_CH` | `lisa_jpeg_encode()` ECS 输出 DMA2D 通道 |
| `CONFIG_LISA_JPEG_STREAM_DMA2D_TRANSFER_CH` | 流式编码 JPEG PixelBuf 输入 DMA2D 通道 |
| `CONFIG_LISA_JPEG_STREAM_DMA2D_OUT_CH` | 流式编码 ECS 输出 DMA2D 通道 |
| `CONFIG_LISA_JPEG_DECODE_GPDMA_IN_CH` | JPEG ECS 解码输入 GPDMA 通道，范围 0～5 |
| `CONFIG_LISA_JPEG_DECODE_GPDMA_OUT_CH` | JPEG 像素解码输出 GPDMA 通道，范围 0～5 |
| `CONFIG_LISA_JPEG_DECODE_DMA2D_CH` | YUY2 解码重排和缩放 DMA2D 通道，范围 6～9 |

完整帧编码的 input、transfer、output DMA2D 通道必须互不相同；流式编码的 transfer、output DMA2D 通道必须不同；
解码的 input、output GPDMA 通道也必须不同。新解码接口仍允许使用 `lisa_jpeg_decode_cfg_t` 显式传入通道，sample 默认
传入上述组件 Kconfig 值。应用必须保证这些通道没有被摄像头、音频、显示或其他模块占用。

## 分片流式编码

调用顺序：

```c
lisa_jpeg_encoder_t encoder = {0};
lisa_jpeg_encoder_cfg_t cfg = {
    .width = width,
    .height = height,
    .input_format = LISA_JPEG_PIXEL_FORMAT_YUV422,
    .quality = 50,
};

ret = lisa_jpeg_encoder_stream_init(&encoder, &cfg, max_feed_rows);
if (ret == 0) {
    ret = lisa_jpeg_encoder_stream_begin(&encoder, jpeg_buf, jpeg_capacity);
}

if (ret == 0) {
    for (uint16_t row = 0; row < height; row += slice_rows) {
        uint16_t rows = (row + slice_rows <= height) ? slice_rows : (height - row);
        const uint8_t *slice = frame_buf + (uint32_t)row * width * 2U;

        ret = lisa_jpeg_encoder_stream_feed(&encoder, slice, row, rows);
        if (ret != 0) {
            break;
        }
    }
}

if (ret == 0) {
    uint32_t jpeg_size = jpeg_capacity;
    ret = lisa_jpeg_encoder_stream_end(&encoder, &jpeg_size);
}

if (ret != 0) {
    lisa_jpeg_encoder_stream_abort(&encoder);
}

if (encoder.initialized) {
    lisa_jpeg_encoder_deinit(&encoder);
}
```

注意事项：

1. `stream_begin()` 成功后会持有 JPEG 硬件锁，必须以 `stream_end()` 或 `stream_abort()` 结束。
2. `start_row` 必须从 0 开始严格递增，不能缺片、重复或乱序。
3. 除最后一片外，分片结束行必须按 JPEG 垂直采样高度对齐；YUV422 通常为 8 行。
4. `max_feed_rows` 决定内部 MCU buffer 大小。值过小会增加调度次数，值过大会增加 SRAM/PSRAM 占用。
5. `jpeg_capacity` 是输出 buffer 容量；`stream_end()` 成功后返回实际 JPEG 大小。
6. 任一分片失败后不要继续 feed 当前帧，应立即 abort 并从下一帧重新 begin。
7. 流式接口会等待 DMA 信号量，不能在 ISR 中调用。

## 非流式编码

调用顺序为 `lisa_jpeg_encoder_init()`、重复调用 `lisa_jpeg_encode()`、最后调用
`lisa_jpeg_encoder_deinit()`：

```c
lisa_jpeg_encoder_t encoder = {0};
lisa_jpeg_encoder_cfg_t cfg = {
    .width = width,
    .height = height,
    .input_format = LISA_JPEG_PIXEL_FORMAT_YUV422,
    .quality = 50,
};

ret = lisa_jpeg_encoder_init(&encoder, &cfg);
if (ret == 0) {
    uint32_t jpeg_size = jpeg_capacity;
    ret = lisa_jpeg_encode(&encoder, yuy2_buf, jpeg_buf, &jpeg_size);
    lisa_jpeg_encoder_deinit(&encoder);
}
```

`jpeg_size` 是输入输出参数：调用前填入输出 buffer 容量，成功后返回实际 JPEG 长度。当前不要在该接口上启用 DMA2D
MCU 格式转换；硬件转换路径修复并完成板端回归之前视为不可用。

## JPEG 解码

```c
lisa_jpeg_decoder_t decoder = {0};
lisa_jpeg_decode_cfg_t cfg = {
    .scale = LISA_JPEG_SCALE_NONE,
    .out_format = LISA_JPEG_PIXEL_FORMAT_YUY2,
    .gpdma_in_ch = gp_dma_ch5,
    .gpdma_out_ch = gp_dma_ch4,
    .full_frame_dma = LISA_JPEG_FULL_FRAME_DMA_DISABLE,
    .dma2d_strip_mcu_rows = 1,
    .dma2d_ch = dma_2d_ch9,
};

ret = lisa_jpeg_decoder_init(&decoder, &cfg);
if (ret == 0) {
    ret = lisa_jpeg_decode(&decoder,
                           jpeg_data,
                           jpeg_size,
                           output_buf,
                           output_capacity,
                           &output_width,
                           &output_height);
    lisa_jpeg_decoder_deinit(&decoder);
}
```

解码限制：

- 当前 parser 面向 baseline JPEG（SOF0），不要输入 progressive JPEG（SOF2）。
- YUY2 输出需要 DMA2D，`dma2d_ch` 必须为 `dma_2d_ch6`～`dma_2d_ch9`。
- RGB565 输出只支持 1:1，不支持缩放。
- 输入宽高必须能被缩放分母整除；MCU-row 模式还要求 MCU 行高能被缩放分母整除。
- `output_capacity` 至少为 `output_width * output_height * 2`。
- 整帧模式需要完整 MCU buffer 和线性 YUY2 buffer，分辨率较大时优先使用 MCU-row 模式。

## Buffer、Cache 和内存

- JPEG/DMA buffer 建议 32 字节对齐，容量按最坏情况预留，不能只按典型 JPEG 大小分配。
- 组件会维护内部 ECS、MCU、PiPo 和解码临时 buffer；高分辨率下应提前核算 PSRAM 和 DMA 可访问 SRAM。
- CPU 写入后交给 DMA 的输入 buffer 必须 flush cache；DMA 写入后交给 CPU 的 buffer 必须 invalidate cache。
- `lisa_jpeg_encode()` 构建最终 JPEG 后由 CPU 写入调用者 buffer。如果该 buffer 随后交给 USB、网络 DMA 或其他外设，
  调用者还需要 flush 最终 JPEG 数据。
- 编码和解码共享 JPEG IP。虽然组件使用互斥锁串行化访问，应用仍应避免长时间持锁或跨任务保存未结束的 stream。
- DMA2D/GPDMA 通道不是由组件动态分配的，通道冲突可能表现为 DMA timeout、画面分块或设备无法继续采集。

## 摄像头与 UVC 场景注意事项

参考 `uvc_jpeg` sample 时还需要注意：

1. DVP 流式 JPEG 的 raw buffer 至少需要 2 个；2 个只是最低值，CPU 或 DMA 处理稍慢就可能丢整帧。内存允许时优先使用 3 个。
2. 分片越多，单片 buffer 越小，但任务切换、cache 操作和 JPEG feed 次数越多。需要结合帧率实测，而不是只追求最小内存。
3. `Camera single capture failed: -7` 表示 camera filled queue 在超时时间内没有收到完整帧，不等同于 JPEG 解码错误。
4. 间隔抓拍模式可以先丢弃若干 warm-up 帧，再复制目标帧并停止摄像头，避免处理期间继续占用采集 buffer。
5. UVC MJPEG/YUY2 描述符必须与实际输出格式一致；修改 direct、encode、decode 模式后必须 clean build。
6. OV2659 VGA 流式 JPEG 在 sample 中使用 12 MHz DVP PCLK。48 MHz 下已观察到分块，不要只根据 sensor 标称速率配置。
7. 画面异常时同时检查 JPEG 头尾、实际长度、DMA 完成事件、raw/ready queue 丢片计数以及 cache 操作。

## 常见错误

| 现象 | 优先检查 |
| --- | --- |
| 编码速度慢、采集失败率高 | 流式路径是否误用了 CPU MCU 转换；slice 数量和 raw buffer 数量是否合理 |
| `Camera single capture failed: -7` | 是否持续丢弃 DVP 分片或完整帧；camera filled queue 是否 1 秒无数据 |
| JPEG DMA timeout | JPEG 状态机是否正确 reset；DMA 通道是否冲突；输入是否及时送入；信号量回调是否触发 |
| JPEG 尾部或局部分块 | ECS 长度和 guard word；输入分片顺序；cache flush/invalidate；DVP PCLK |
| 输出 buffer overflow | 调用前传入的容量是否为真实 buffer 容量；分辨率或质量提高后是否同步增大上限 |
