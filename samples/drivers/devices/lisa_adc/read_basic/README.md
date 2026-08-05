# ADC 基础读取示例

## 功能说明

本示例演示如何使用 LISA ADC 驱动读取模拟信号并转换为电压值。

## 硬件连接

- **ARCS EVB PB04**: ADC 通道2输入引脚（3.6V 参考配置）
- **Venusa RD EVB PB03**: ADC 通道2输入引脚（VDD_IO/3 + 3倍缓冲，默认按 3.3V VDD_IO）

## 示例内容

1. 初始化 ADC 设备
2. 配置板级 ADC 引脚为模拟输入（ARCS EVB: PB04，Venusa RD EVB: PB03）
3. 查询 ADC 平台能力并检查目标参考电压
4. 配置 ADC 通道参数（ARCS 通道2: 3.6V；Venusa 通道2: VDD_IO/3 + 3倍缓冲）
5. 循环读取对应 ADC 通道的原始值并转换为电压值

## 编译

```{eval-rst}
.. include:: /sample_build.rst
```

## 烧录

```{eval-rst}
.. include:: /sample_flash.rst
```

## 预期输出

ARCS EVB：

```
[I][sample] === LISA ADC read example ===
[I][sample] adc0 device ready
[I][sample] Capabilities: channels=0x000000ff, references=0x0000001f, default=0
[I][sample] Channel 2 configured: 3.6V reference, 10-bit resolution
[I][sample] Start reading ADC channel 2...

[I][sample] Channel 2: raw=0x0123 ( 291), voltage=1022 mV
[I][sample] Channel 2: raw=0x0125 ( 293), voltage=1029 mV
[I][sample] Channel 2: raw=0x0124 ( 292), voltage=1025 mV
...
```

Venusa RD EVB：

```
[I][sample] === LISA ADC read example ===
[I][sample] adc0 device ready
[I][sample] Capabilities: channels=0x000000c7, references=0x0000006c, default=2
[I][sample] Channel 2 configured: VDD_IO/3 with 3x buffer reference, 10-bit resolution
[I][sample] Start reading ADC channel 2...

[I][sample] Channel 2: raw=0x0123 ( 291), voltage= 937 mV
[I][sample] Channel 2: raw=0x0125 ( 293), voltage= 944 mV
[I][sample] Channel 2: raw=0x0124 ( 292), voltage= 941 mV
...
```

## 参数说明

- **ARCS 参考电压**: 3.6V（`LISA_ADC_REF_VDD_3V6`）
- **Venusa 参考电压**: `LISA_ADC_REF_VDD_IO_AUTO_MUL3`，有效量程为实际 VDD_IO
- **分辨率**: 10-bit（0-1023）
- **测量范围**: ARCS 为 0-3.6V；Venusa 为 0-VDD_IO（示例按 3.3V）
- **电压计算**: 使用 `LISA_ADC_RAW_TO_MV(raw_value, ADC_REFERENCE_MV, 10)` 宏转换
- **计算公式**: voltage(mV) = (raw_value × ADC_REFERENCE_MV) / 1024

## 核心 API

| API | 说明 |
|-----|------|
| `lisa_device_get()` | 获取 ADC 设备 |
| `lisa_adc_get_capabilities()` | 获取平台支持的通道和参考电压 |
| `lisa_adc_channel_setup()` | 配置 ADC 通道参数（参考电压、分辨率） |
| `lisa_adc_read()` | 读取 ADC 通道原始值 |

## 关键代码

```c
/* 先查询当前平台能力 */
lisa_adc_capabilities_t capabilities;
lisa_adc_get_capabilities(adc_dev, &capabilities);

/* ADC_REFERENCE 由板型选择：ARCS=3.6V，Venusa=VDD_IO/3 + 3倍缓冲 */
lisa_adc_channel_config_t ch_config = {
    .reference = ADC_REFERENCE,
    .resolution = LISA_ADC_RESOLUTION_10BIT,
};
lisa_adc_channel_setup(adc_dev, ADC_CHANNEL, &ch_config);

/* 读取ADC值 */
uint16_t raw_value = 0;
lisa_adc_read(adc_dev, ADC_CHANNEL, &raw_value);

/* 转换为电压值 */
uint32_t voltage = LISA_ADC_RAW_TO_MV(raw_value, ADC_REFERENCE_MV, 10);
```

## 注意事项

1. **输入电压范围**: 不得超过当前平台和参考配置允许的有效量程
2. **通道配置**: 必须先调用 `lisa_adc_channel_setup()` 配置通道参数后再读取
3. **引脚配置**: 使用外部通道前必须先将引脚配置为 ADC 模拟输入模式
4. **平台差异**: ARCS 与 Venusa 支持的参考源不同，应以能力查询结果为准
5. **Venusa 通道范围**: Venusa 仅支持外部通道 0-2，本示例使用通道 2
