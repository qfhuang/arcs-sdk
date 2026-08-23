VenusA Luna 算子库
==================

本目录保存 VenusA 使用的 Luna 3.0.2.2 静态库及公开头文件。
``lib/libluna.a`` 使用 RISC-V ``ilp32f`` ABI，应用必须启用
``CONFIG_FPU=y``。库的 SHA-256 为：

.. code-block:: text

   16d0c6f0f01260fc10b2f2c06bb52dc8bf74cf6a43f27e8ed052291d6eea8d56

该库的共享算法内存窗口为 ``0x20020000`` 起始的 384 KiB，仅供 VenusA
目标使用。ARCS 目标继续使用 ``labs/lnn/common/arcs/libraries/lunna``。
