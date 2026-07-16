# USB UVC JPEG 设备示例

## 功能说明

本示例演示 DVP 摄像头到 TinyUSB UVC 的多种传输路径：

- 摄像头完整 YUY2 帧通过硬件 JPEG 编码后，以 MJPEG 通过 UVC 发送。
- 摄像头原始 YUY2 或流式 JPEG 帧直接通过 UVC 发送。
- JPEG 帧通过硬件 JPEG 解码后，以 YUY2 通过 UVC 发送。
- JPEG 帧通过硬件 JPEG 解码，再由 DMA2D 缩放后，以 YUY2 通过 UVC 发送。

默认配置关闭 DVP 流式 JPEG 编码，连续获取完整 YUY2 摄像头帧，在应用层完成单帧硬件 JPEG 编码，再通过 UVC 发送 MJPEG。

## 硬件连接

### 开发板

- Arcs-EVB 开发板

### 摄像头连接

- 摄像头模组: OV2659 DVP 接口摄像头
- 接口类型: DVP
- I2C 配置: I2C0 用于摄像头配置

### USB 连接

- Arcs-EVB 开发板的 USB_ARCS 口通过 USB 线缆连接到 PC

## 示例内容

1. 初始化 LISA Camera，配置输入格式为 YUV422。
2. 根据 `CONFIG_LISA_CAMERA_DVP_STREAM_JPEG` 选择 DVP 是否流式 JPEG 编码。
3. 根据 `CONFIG_UVC_JPEG_OUTPUT_*` 选择完整帧 JPEG 编码、UVC 直接发送、JPEG 解码发送或 JPEG 解码后 DMA2D 缩放发送。
4. 根据 `CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS` 选择连续采集或间隔抓一帧后停止摄像头。
5. 初始化 TinyUSB UVC 设备，按最终输出格式声明 MJPEG 或 YUY2 描述符。

## 编译

```{eval-rst}
.. include:: /sample_build.rst
```

## 烧录

```{eval-rst}
.. include:: /sample_flash.rst
```

## PC 端测试方法

### Windows

正常情况下，设备管理器中可看到 UVC 摄像头设备。

```bash
# 打开设备查看 MJPEG 视频
ffplay.exe -f dshow -vcodec mjpeg -video_size 640x480 -i video="UVC Control"

# 保存为 MJPEG AVI
ffmpeg.exe -f dshow -vcodec mjpeg -video_size 640x480 -i video="UVC Control" -c:v copy out_mjpeg.avi
```

### Linux

```bash
# 查看 video 设备
v4l2-ctl --list-devices

# 查看设备支持的格式，确认包含 MJPG
v4l2-ctl -d /dev/video2 --list-formats-ext

# 播放 MJPEG 视频
ffplay \
  -f v4l2 \
  -input_format mjpeg \
  -video_size 640x480 \
  -i /dev/video2

# 保存 MJPEG 视频
ffmpeg \
  -f v4l2 \
  -input_format mjpeg \
  -video_size 640x480 \
  -i /dev/video2 \
  -c:v copy \
  out_mjpeg_640x480.avi
```

## 关键配置

| 配置 | 说明 |
| --- | --- |
| `CONFIG_IMAGE_WIDTH` | 摄像头 DVP 输出宽，默认 640 |
| `CONFIG_IMAGE_HEIGHT` | 摄像头 DVP 输出高，默认 480 |
| `CONFIG_IMAGE_FPS` | UVC 帧率描述，默认 30 |
| `CONFIG_LISA_CAMERA_DVP_STREAM_JPEG` | DVP 层是否流式 JPEG 编码；默认关闭 |
| `CONFIG_UVC_JPEG_OUTPUT_DIRECT` | 直接发送当前帧。DVP JPEG 开启时发送 MJPEG，否则发送 YUY2 |
| `CONFIG_UVC_JPEG_OUTPUT_ENCODE` | 获取完整 YUY2 摄像头帧后，硬件编码为 JPEG 并通过 UVC 发送；默认开启 |
| `CONFIG_UVC_JPEG_ENCODE_QUALITY` | 单帧 JPEG 硬件编码质量，默认 50 |
| `CONFIG_UVC_JPEG_OUTPUT_DECODE` | JPEG 硬件解码为 YUY2 后发送，不缩放 |
| `CONFIG_UVC_JPEG_OUTPUT_DECODE_SCALE` | JPEG 硬件解码后由 DMA2D 缩放为 YUY2 后发送 |
| `CONFIG_UVC_JPEG_DECODE_SCALE_DENOM` | DMA2D 缩放比例分母，支持 1/2/3/4，默认 4 |
| `CONFIG_UVC_JPEG_DECODE_SCALE_FULL_FRAME` | 整帧解码后 DMA2D 缩放，内存占用高；关闭时默认使用 MCU-row 流式 DMA2D 缩放 |
| `CONFIG_UVC_JPEG_DECODE_DMA2D_STRIP_MCU_ROWS` | MCU-row 流式缩放时一次送给 DMA2D 的 MCU row 数，默认 1 |
| `CONFIG_LISA_JPEG_STREAM_DMA2D_TRANSFER_CH` / `CONFIG_LISA_JPEG_STREAM_DMA2D_OUT_CH` | DVP 流式 JPEG 的 PixelBuf 输入和 ECS 输出 DMA2D 通道 |
| `CONFIG_LISA_JPEG_ENCODE_EXT_DMA2D_IN_CH` / `CONFIG_LISA_JPEG_ENCODE_EXT_DMA2D_TRANSFER_CH` / `CONFIG_LISA_JPEG_ENCODE_EXT_DMA2D_OUT_CH` | 完整帧 JPEG 编码的 DMA2D 通道 |
| `CONFIG_LISA_JPEG_DECODE_GPDMA_IN_CH` / `CONFIG_LISA_JPEG_DECODE_GPDMA_OUT_CH` | JPEG 解码 ECS 输入和像素输出 GPDMA 通道 |
| `CONFIG_LISA_JPEG_DECODE_DMA2D_CH` | JPEG 解码 YUY2 重排和缩放 DMA2D 通道 |
| `CONFIG_UVC_JPEG_CAPTURE_INTERVAL_MS` | 摄像头抓帧间隔。0 表示连续采集，非 0 表示抓一帧、停摄像头、等待后重复 |
| `CONFIG_UVC_OUTPUT_WIDTH` / `CONFIG_UVC_OUTPUT_HEIGHT` | UVC 输出尺寸。direct 模式必须等于 `IMAGE_WIDTH/HEIGHT` |
| `CONFIG_ARCS_HAL_LS_JPEG` | 使能底层 JPEG HAL |

OV2659 VGA 30 fps 规格对应 24 MHz MCLK 输入、48 MHz PCLK 输出；当前 DVP + 流式 JPEG 路径在 48 MHz PCLK 下会出现分块，sample 里运行阶段 `OV2659_DVP_CLK_FREQ_HZ` 保持为 12 MHz。

## 关键代码

### 摄像头初始化

```c
camera_config_t config = {
    .width = CONFIG_IMAGE_WIDTH,
    .height = CONFIG_IMAGE_HEIGHT,
    .format = LISA_CAMERA_PIXFMT_YUV422,
};
ret = video_camera_init(&config);
```

### 输出模式

默认 encode 模式下，sample 获取完整 YUY2 摄像头帧，调用 `lisa_jpeg_encode()` 编码到 UVC cache，再由 `uvc_repeat_task` 按 UVC 帧率发送最新 JPEG 帧。
direct 模式将摄像头帧直接发送或缓存到 UVC cache。
decode / decode-scale 模式下，sample 调用 `lisa_jpeg_decode()`，其中缩放只使用 DMA2D。

## 注意事项

1. encode 或 direct + `CONFIG_LISA_CAMERA_DVP_STREAM_JPEG=y` 时，UVC 描述符声明 MJPEG。
2. direct + `CONFIG_LISA_CAMERA_DVP_STREAM_JPEG=n`、decode、decode-scale 时，UVC 描述符声明 YUY2。
3. JPEG 输出 buffer 上限由 `IMAGE_WIDTH * IMAGE_HEIGHT / 2 + 2048` 自动推导；调整分辨率后无需手工同步 buffer 配置。
4. decode-scale 的缩放只使用 DMA2D；代码中 CPU 仍会做 JPEG 硬解输出 block 到线性 YUY2 的重排。
5. 实际帧率受摄像头输出、JPEG 编解码、DMA2D、USB 传输和 PC 端取流方式影响。
