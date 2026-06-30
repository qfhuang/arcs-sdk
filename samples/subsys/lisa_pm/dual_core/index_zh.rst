.. _samples_subsys_lisa_pm_dual_core:

lisa_pm 双核模式示例
====================

基于 ``lisa_pm`` 框架的 PM 双核模式样例集。当前提供 ``basic/``、
``wifi_mgr/`` 和 ``gpio_wakeup/``，``mqtt/`` 将在 basic 实板验证通过后补充。

当前子样例：

- ``basic/``：AP 独立固件 + CP WiFi LISTEN PS + AUTO_LIGHT_SLEEP + 上下文校验
- ``wifi_mgr/``：basic + WiFi manager 直接连接 + WiFi keep-alive
- ``gpio_wakeup/``：basic + GPIOB_7 PMU 唤醒源

.. toctree::
    :maxdepth: 1

    basic/README.md
    wifi_mgr/README.md
    gpio_wakeup/README.md
