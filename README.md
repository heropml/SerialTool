# CommTool · C++ / Qt 6

`CommTool-Qt6` 是 CommTool v3.0.0 的 C++17 / Qt 6 Widgets 开发分支。应用入口为 [native/app/main.cpp](native/app/main.cpp)，构建入口为 [native/CMakeLists.txt](native/CMakeLists.txt)。

[简体中文](docs/使用说明.md) · [繁體中文](docs/使用說明.md) · [English](docs/USAGE.md) · [工程示例](examples/) · [功能兼容性复核](docs/qt6/FUNCTION_AUDIT.md) · [迁移与测试记录](docs/qt6/README.md)

## v3.0.0 升级与自检 / 升級與自測 / Upgrading

- **简体中文**　三个平台的安装包均内置 Qt 和 Python 辅助运行环境。升级前退出旧版并备份配置。首次正常启动会复制旧设置到独立的 `config-v3`，只允许可信的脚本和命令。
- **繁體中文**　三個平台的安裝套件都包含 Qt 與 Python 輔助執行環境。升級前請關閉舊版並備份設定。首次正常啟動會將舊設定複製到獨立的 `config-v3`，只允許可信的指令碼與命令。
- **English**　All three installers include Qt and a Python helper runtime. Close the old version and back up profiles before upgrading. First launch copies settings into a separate `config-v3`. Approve only trusted scripts and commands.

[GitHub Releases](https://github.com/heropml/SerialTool/releases) · [Gitee](https://gitee.com/heropml/SerialTool/releases) · [打包和验证](native/packaging/README.md) · [发版流程](RELEASE.md)

## 主要功能

| 能力 | 说明 |
|------|------|
| 连接类型 | Serial、RTT（SEGGER J-Link）、UDP、UDP 组播、TCP Server / Client、Virtual（无硬件回环）、BLE（Windows） |
| 显示与检索 | 文本 / HEX / HEX 转储 / 数值；终端模式；关键字与协议高亮；搜索、书签 |
| 协议与校验 | Modbus 主从 / 扫描 / TCP↔RTU 网关；CRC 等校验选项；寄存器 / 位域 |
| 日志与取证 | 实时日志、`.ctrec` 录制回放；**TCP Client / TCP Server（含多客户端）**、**UDP（指定远程）**、**UDP 组播** 可导出 `.pcap` / `.pcapng`（合成报文，非网卡抓包；串口等仍用 `.ctrec`） |
| 自动化 | 定时 / 多条发送、自动应答、触发器、脚本控制台、宏录制、序列测试与 JUnit |
| 分析与工程 | 波形图 / I/O Graph / 仪表盘、协议帧模式（粘包组帧）、多会话标签、`.ctproj` 工程与示例、桥接与文件传输、三语与在线更新 |

## 本地构建

需要 CMake 3.21+、C++17 编译器、Qt 6.5+ 的 Widgets、Network、Concurrent、SerialPort 和 Test 模块，以及 Python 3.11+。本机验证使用 Qt 6.8.3、MSVC x64 和 Ninja。将 Qt 加入构建环境，或将 CMAKE_PREFIX_PATH 指向对应工具链的 Qt 目录。

macOS 和 Linux 还需要系统 iconv 开发库。辅助进程以 Python 隔离模式运行，仅用 `pip install --user` 安装的模块不可见。推荐在项目的构建目录创建虚拟环境，安装后用同一个解释器检查依赖。

```sh
python3 -m venv build/helpers
. build/helpers/bin/activate
export COMMTOOL_PYTHON="$VIRTUAL_ENV/bin/python"
```

在仓库根目录执行下列命令。Windows 使用 Visual Studio x64 开发者终端，运行前将 Qt 的 bin 目录加入 PATH。

```sh
python -m pip install -r constraints-runtime.txt
python -I -c "import serial, openpyxl, bleak, pylink"
cmake -S native -B build/qt6 -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/qt6 --parallel
ctest --test-dir build/qt6 --output-on-failure
```

Windows 模拟模式使用 `build\qt6\CommTool.exe --simulate-serial --local-simulation`。模拟串口为 `loop://`，BLE 和 RTT 使用模拟数据。可追加 `--smoke` 自动检查回环后退出。

## 源码与资源

- 主窗口、会话、连接、协议、Modbus、自动化、数据记录及工程管理位于 [native](native/)。
- [catalog.json](native/resources/catalog.json) 保存应用版本、三语文本、配置键和工程模板。[theme.json](native/resources/theme.json) 保存主题。Qt 在构建时直接嵌入两份资源。
- 串口兼容后端、BLE、RTT、脚本执行和部分文件转换仍由独立 Python 进程承担。它们与 C++ 调用方放在同一功能目录，不需要 PyQt5。
- [回归测试](native/tests/)包含兼容性检查使用的参考算法和基线数据。可选的截图分析需要 Pillow 与 NumPy，Windows 原生文件框专项需要 pywin32。
- [跨版本差异测试](docs/qt6/DIFFERENTIAL_TESTS.md)使用独立的原版源码、临时配置和模拟串口，逐字节比对收发并检查重启恢复。
- [内部候选构建](native/packaging/README.md)与正式发布分开。历史使用说明和迁移报告中的 v2.0.0 源码路径对应提交 `4c54956`。

## 许可证

Copyright © 2026 heropml. Licensed under the [GNU General Public License v3.0](LICENSE).
