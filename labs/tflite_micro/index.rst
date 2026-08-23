.. _labs_tflite_micro:

TensorFlow Lite Micro 实验室
============================

本专题介绍 TensorFlow Lite for Microcontrollers 在 ARCS SDK 中的实验性
接入方式，以及基于 Luna NPU 优化算子的量化模型推理示例。

当前提供三个示例：

- ``hello_world``：验证 TFLM 基础运行时和 Luna ``FULLY_CONNECTED`` 算子。
- ``mobilenet_v2``：使用 MobileNet V2 W8A8 模型验证多类 Luna 算子的整网推理。
- ``micro_wake_word``：从麦克风采集 PCM，完成音频前处理、流式推理和唤醒后处理。

专题内容：

.. toctree::
   :maxdepth: 1

   hello_world/README
   mobilenet_v2/README
   micro_wake_word/README
