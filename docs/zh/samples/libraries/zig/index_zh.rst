.. _samples_libraries_zig:

Zig 示例
========

本分类收录基于 ARCS SDK Zig 模块编写的用户向示例，展示如何通过 `@import("arcs")`
在现有 SDK 工程中调用日志、GPIO、音频、WiFi 以及基础系统能力。

其中 `binding_test`、`functional_test`、`display_test` 已迁移到 `test/zig/`，
作为验证型工程维护，不再出现在 samples 文档索引中。

构建这些示例前，请先确认开发机已安装 **Zig 0.13.0**，并可通过 `zig version` 正常访问。

.. toctree::
    :maxdepth: 1

    helloworld/README.md
    blinky/README.md
    audio_play/README.md
    wifi_demo/README.md
