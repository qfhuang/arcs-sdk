**重要提示**：编译前需要先确认当前示例支持的目标板型，然后将板型标识传给 ``-DBOARD``。请按以下方式选择：

1. **确认示例限制**：查看当前示例 ``README`` 中的硬件连接和注意事项，确认是否限定板型。
2. **参考示例配置**：查看相关示例目录下的 ``sample.yaml``，确认支持的板型。
3. **填写板型标识**：SDK 内置板型的标识为 ``boards/`` 下的目录名。例如实际使用的板型目录为 ``boards/<板型名称>/``，则编译参数填写为 ``-DBOARD=<板型名称>``。

在 SDK 根目录执行编译，并将命令中的 ``<示例路径>`` 和 ``<板型名称>`` 替换为实际值。

Linux 使用 ``build.sh``：

.. code-block:: bash

   # 通用命令
   ./build.sh -C -S samples/<示例路径> -DBOARD=<板型名称>

   # 示例：使用 arcs_evb 开发板
   ./build.sh -C -S samples/<示例路径> -DBOARD=arcs_evb

Windows PowerShell 使用 ``build.ps1``：

.. code-block:: powershell

   # 通用命令
   .\build.ps1 -C -S samples/<示例路径> -DBOARD=<板型名称>

   # 示例：使用 arcs_evb 开发板
   .\build.ps1 -C -S samples/<示例路径> -DBOARD=arcs_evb

.. note::

   确保已安装对应平台的工具链和 ListenAI 开发工具包。Windows 环境请先执行 ``.\env.ps1`` 或直接使用 ``.\build.ps1`` 自动加载环境。

   **注意事项**：``-DBOARD`` 填写的是板型标识，不是芯片系列名称。如果示例有板型专用配置或额外编译参数，以示例 ``README`` 中的说明为准。
