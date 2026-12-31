# Windows 菜单和界面逻辑复核

2026-12-31，使用 CommTool 分支的 v2.0.0 基线 `4c54956` 和 Qt 6 Release 构建。两端使用独立临时配置。串口使用模拟回环，TCP 和 UDP 在本机测试，BLE 和 RTT 使用模拟数据。

Windows Release 30 组 CTest 均通过。67 个场景截图尺寸相同，67 个场景的可见控件状态清单全部相同，上轮 8 个差异场景的处理见下表。Qt 6 共采集 1,557 个按钮、550 个下拉框、185 个独立单行输入框，跨场景重复计数。两版全部像素中，任一 RGB 通道相差超过 16 的占 0.830%。这项数据仅用于定位外观差异。

## 复核方式

- 对照 67 个界面状态。离线报告支持拖动分隔线，场景名前的 △ 标明控件状态有差异。两端按控件类型、文字、可用状态、选中状态、下拉选项及顺序、可编辑和只读属性对照，保留重复次数。输入内容、控件坐标和遍历次序不参与匹配。重名控件互换状态有可能漏检。
- 在六个工作区依次点击 17 个工具入口，覆盖 16 种工具，验证关闭后可以重开。另检查 5 个二级编辑器、查找栏和工程向导。主窗口与已实例化子窗口中 183 个 QPushButton 检查了信号连接或菜单。信号连接检查不能证明每个业务结果正确。
- 用 QTest 检查操作前后状态、落盘文件和回环数据。删除、占用和导入使用测试配置。系统文件选择器通过入口信号和独立的文件读写测试分开验证。

## 重点检查

| 区域 | 场景和结果 | 回归用例所在文件 |
| --- | --- | --- |
| 帮助、配置 | 仅列出有配置文件的槽位，保留自动新建。当前与占用配置不可切换，无可删项时隐藏删除菜单。验证取消、确认、锁定、切换和关闭选择 | desktop_test.cpp |
| 工程 | 最近列表随保存、切换、清空和失效更新，无工程时隐藏关闭。检查向导、示例、导入和有任务时的保护 | desktop_test.cpp、project_test.cpp、trigger_tools_test.cpp |
| 连接 | 模拟串口、TCP 服务端和客户端、UDP、组播、预设和重连。空解释器路径和未设置路径分别用部署目录执行回环 | connection_test.cpp、transport_ui_test.cpp、serial_test.cpp、network_test.cpp、sidebar_test.cpp |
| 终端 | 搜索、关键字编辑后立即保存工程并读取文件、书签、显示格式、逐键输入、配置快捷键，统计左键定位记录，右键打开图表或仅清计数 | desktop_test.cpp、receive_tools_test.cpp、terminal_mode_test.cpp、terminal_test.cpp |
| 发送 | 模板、历史、周期发送、分组新增删除、停止和取消。仅一组时禁用删除 | send_tools_test.cpp、desktop_test.cpp |
| 协议与设备 | 帧解析和构造、主从交互、寄存器、扫描停止和结果可添加条件 | protocol_test.cpp、frame_tools_test.cpp、modbus_tools_test.cpp、modbus_test.cpp |
| 仿真与自动化 | HEX 模式移除不适用的正则选项，文本模式恢复。对应答、脚本、序列、触发和跨标签任务做行为检查 | reply_tools_test.cpp、script_tools_test.cpp、sequence_tools_test.cpp、trigger_tools_test.cpp |
| 数据 | 录制、回放、比较、结构化记录、波形和仪表盘，检查读写、交互和通道 | record_tools_test.cpp、plot_tools_test.cpp、dashboard_tools_test.cpp、desktop_test.cpp |
| 桥接与系统 | 双向桥接、文件传输、硬件模拟、诊断隐私、离线更新流程 | bridge_tools_test.cpp、xfer_tools_test.cpp、hardware_tools_test.cpp、update_tools_test.cpp、desktop_test.cpp |

## 上轮差异及本轮处理

| 场景 | 本轮结果 |
| --- | --- |
| 模拟串口、TCP 服务端、TCP 客户端、UDP 已连接 | 两版均可点击回环演示，已连接时直接返回。检查原会话、连接参数和后续收发 |
| 设备扫描待机 | 停止按钮保持可用。空闲时点击无副作用，扫描完成后点击保留结果 |
| 发送历史为空 | 已在上一轮恢复填入按钮，空历史点击不改写输入 |
| 查找栏、双向桥接 | 两端测试都提供 `loop://`。只调整原版采集脚本，应用的串口枚举逻辑未改 |

## 二级窗口与重启专项复核

- 对照原版保存流程，将寄存器、连接预设、帧解析、关键字、触发器、自动应答、序列的待提交修改纳入工程保存、导出和切换检查。帧解析分别处理草稿和生效参数，保存草稿不会主动应用解析规则。
- `DesktopTest::editorRestart` 使用临时配置，在设备表新增寄存器，通过右键菜单加入波形、加入并移出仪表盘。检查提示消息、按 Esc 后的落盘值、改名后的波形关联。编辑解析字段和预设名称后立即保存，读取工程文件和配置内容。
- 该用例重新构造主窗口，检查当前工程路径和编辑值。再通过工程菜单切换启动恢复选项，检查下一次打开时不自动打开工程，配置数据依旧存在。
- 单独运行两次 Windows Release 进程，使用同一份隔离配置，通过关闭窗口正常退出。检查深色极光、中文、退出选择、窗口几何记录和失效工程路径清理。跨进程检查没有使用用户工作配置。
- 对照中保留新版帧表的粘贴 HEX 样本和设备表的生成主站请求入口，后者需要确认才能替换轮询表。未在真实设备上测试这两项。

## 文件操作

[文件选择、导入导出与异常恢复复核](FILE_DIALOG_AUDIT.md)列出了 32 处调用和本轮实际操作范围。

## 复核记录

原版和 Qt 6 测试分别将 PNG 及同名 .png.json 存到独立目录。两个目录都齐备后，在仓库根执行以下命令生成本次离线对照。旧版仅截图的工作流仍可省略 `--controls`。

```powershell
python -B -X utf8 native/tests/compare_ui.py --reference build/diagnose/match15-v2 --links build/diagnose/match15-v2 --shots build/diagnose/match15-shots --metrics --controls --output build/diagnose/match15-compare
```

本机全套测试记录在 `build/qt6-perf/match15-final.xml`，耗时 107.06 秒。两版 `build/diagnose/act5-match15.log` 和 `act6-match15.log` 对照 122 项相同，121 项实际点击，1 项为禁用。另跑隔离剪贴板和统计菜单测试，以及预览程序的 Virtual 和 `loop://` 自测，均通过。界面采样不包含所有异常输入、所有长按与拖动组合。实际串口、BLE、J-Link RTT、外部网络和升级安装、macOS 与 Linux 仍需单独验收。
