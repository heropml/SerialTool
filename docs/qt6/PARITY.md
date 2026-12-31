# 功能与界面逐项验收

[主计划](README.md) · [验证与回退](VERIFICATION.md) · [测试索引](TEST_MAP.md)

以云端 v2.0.0 的 `4c54956` 的运行结果、源码和已验证测试为准。每行是保留项，阶段列标明该项主体最迟交付的阶段。涉及尚未开发的跨模块联动时，先用替身验证接口，再在依赖模块交付时用真实模块复验，后者通过才算完成。所有行初始均为**待实现**。原版截图和测试只用于对照。每项通过时，在相应提交或验收记录中写入编号、平台、参考提交、新版提交、自动化结果及截图或设备记录。多入口调用同一功能时逐个检查。

## 1. 窗口布局和操作习惯

[工作台定义](../../src/project/project_templates.py#L169)共六个工作区。终端之外五页共有 17 个工具卡位置、16 种工具。录制回放在两个页面出现，均保留。卡片从左到右、从上到下排列，工具标题、图形、打开按钮、状态徽标和空白区域随原版。

| 编号 | 原版参考 | 应保留的顺序和行为 | 阶段 |
| --- | --- | --- | --- |
| UI01 | [终端](reference-v2.0.0/terminal.png) | 标题栏、工作台、左右分栏、底部状态栏。左侧连接设置、数据区、发送区三卡。右侧接收区伸缩、发送区贴底。会话条只在本页显示 | M2 |
| UI02 | [协议](reference-v2.0.0/protocol.png) | 顶部协议模板、参数预览与应用。下方依次为帧构造器、帧解析、工具箱、Modbus 主机、设备定义与 Modbus 扫描 | M5 |
| UI03 | [仿真](reference-v2.0.0/simulation.png) | 自动应答、数据录制 / 回放。自动应答显示任意会话启用状态 | M7 |
| UI04 | [自动化](reference-v2.0.0/automation.png) | 自动化序列、脚本控制台、触发告警。检查运行中、停止、启用、停用徽标 | M6 |
| UI05 | [数据](reference-v2.0.0/data.png) | 波形图、I/O Graph、数值仪表盘、数据录制 / 回放、会话比较、结构化数据记录。两个回放入口共用原有状态 | M7 |
| UI06 | [桥接](reference-v2.0.0/bridge.png) | 桥接转发卡片及运行状态，进入双端配置、日志与网关选项 | M8 |
| UI07 | [窗口](../../src/main_window.py#L1069) | 初始 1140×740，最小 960×600。36 高标题栏，内容边距左右 20、上下 12，卡片间隔 10，水平分隔条宽 8，侧栏下限中文 305、英文 345，结合预设实际宽度适当增加，上限 380。均为逻辑像素，恢复旧几何位置和分隔比例 | M2 |
| UI08 | [侧栏](../../src/ui/sidebar_dock.py) | 固定、图钉、22 宽竖条、悬停滑出、点击、收回、弹出菜单期间不误关。切页或主窗隐藏时浮层一起消失，再固定时恢复原宽度 | M2 |
| UI09 | [标题栏和控件](../../src/ui/widgets.py) | 保留应用图标、语言与主题下拉、帮助、拖动、双击、贴边缩放、图标与圆角卡片、滑动开关、折叠框、带单位输入框、组合框滚轮保护和提示自动换行。按[各平台现有行为](../../src/main_window.py#L653)处理 Windows 原生边缘命中、Linux 手动缩放和 macOS 原生边框及不透明提示 | M2 |
| UI10 | [主题](../../src/ui/theme.py)与[语言](../../src/ui/i18n.py) | 简体中文、English、繁體中文热切换。原版每种语言 1,591 个运行时键，Qt 6 另有 3 个启动与驱动提示键，核对键集合、占位符和枚举次序。已打开对话框和浮窗同步刷新。只翻译自动命名的标签，保留自定义名称和收发原文。切主题时重绘历史方向色、时间戳和 ANSI 色号，设备真彩色保持不变 | M9 |
| UI11 | [状态栏](../../src/main_window.py#L1202) | 连接状态、RX/TX、读取块与分组计数、B/s、块速率、错误、选区校验及悬停、记录文件路径、版本与更新徽标。点击统计、右键 I/O Graph 和重置，短提示不覆盖常驻信息 | M7 |
| UI12 | [托盘](../../src/main_window.py#L12653)与[帮助](../../src/main_window.py#L13442) | 帮助菜单保留打开/删除配置、新建窗口、导出诊断和关于。托盘显隐、关于、退出、关闭询问和记住选择，系统无托盘时也能可靠退出 | M9 |
| UI13 | [标题栏皮肤](../../src/main_window.py#L979) | 一级依次为经典、月白、极光、松岚、落霞，仅经典显示二级配色。主动选经典才展开缩略图菜单，启动、切换配置、语言不自动弹出。核对有效配色预览、选中标记、行距、菜单关闭后去除高亮 | M2 |
| UI14 | [外观解析](../../src/ui/theme.py#L54) | 初装经典默认，升级保留原选择。经典有原配色和跟随系统，玻璃有跟随系统、浅色和深色。两组偏好独立，记住最后一次经典配色。系统切换后更新实际颜色，持久化仍保存用户所选 ID。月白响应系统强调色 | M2 |
| UI15 | [玻璃绘制](../../src/ui/glass.py#L175) | 复现月白、极光弧光及松岚、落霞山景，保留渐变、透明层、边框、箭头和电源/刷新/发送图标。每窗按皮肤、明暗、尺寸和设备像素比缓存背景，持续追加日志不重建。玻璃关闭接收卡阴影，切回经典恢复 | M2 |
| UI16 | [窄窗重排](../../src/main_window.py#L1327) | 三语、经典与玻璃均测。宽度不足时快速开始另起行、分隔线隐藏，发送按钮按剩余宽度移到编辑框旁，变宽还原。工程、模板、应答、传输、帮助等按钮不挤压或遮挡。切语言只更新串口占位、缺失提示和预设文字，保持当前端口 | M2 |

经典二级配色 ID 及下拉顺序固定为 `default`、`mist`、`dark`、`one_half_lt`、`one_half_dk`、`solar_lt`、`solar_dk`、`tango_dk`、`campbell`、`ubuntu`。一级经典标识 `classic` 只用作分组。四款玻璃 ID 依次为 `moonlight`、`aurora`、`pine`、`sunset`。共 14 个持久化 ID。按[原版外观测试](../../tests/test_glass_themes.py)核对。保留现有 [QSS](../../src/ui/app_style.py)、[字体替换](../../src/ui/fonts.py)、[图标](../../src/ui/ui_icons.py)的视觉效果。检查默认、悬停、按下、选中、禁用、输入焦点、各主题中收发方向与时间戳颜色。启动只应用一次完整样式，重复选择当前主题不重复刷新全树。

## 2. 配置档、会话与连接

| 编号 | 对照实现 | 关键操作及预期结果 | 阶段 |
| --- | --- | --- | --- |
| IO01 | [多窗口](../../src/main.py) | 主配置及 2–8 号槽位独立。指定 `--profile`、占用回退、锁过期、全满提示、第九窗口拒绝。就地切换、失败恢复、仅删除空闲编号配置，退出不覆盖别的窗口 | M9 |
| IO02 | [多会话](../../src/sessions/session_host.py) | 每窗最多 8 会话。新增、命名、切换、关闭中间标签、取消关闭、忙任务提示、状态点和重连标识。每个标签独立保留接收文档、草稿、显示选项、计数及运行态。重启只恢复[持久化字段](../../src/sessions/session.py#L483)，修正重复或缺失的 ID，不自动打开连接或恢复接收正文 | M2 |
| IO03 | [后台路由](../../src/sessions/session_host.py#L1544) | 两个会话同时收发。后台应答、轮询、脚本、宏、触发器、录制、回放、文件传输按所属会话运行。可见图表、结构化记录和提示不混入后台数据。忙任务不误抢新连接 | M8 |
| IO04 | [连接卡](../../src/ui/settings_card.py) | 按 [conn_ui](../../src/ui/conn_ui.py) 顺序显示 Serial、UDP、UDP Multicast、TCP Server、TCP Client、Virtual、BLE、RTT。macOS/Linux 隐藏 BLE。逐类型检查空闲、连接中、已连接时的字段、按钮文案和可修改性 | M8 |
| IO05 | [预设](../../src/project/connection_presets.py) | 快选、保存、改名、覆盖、删除、最近使用、应用与打开。导入配置或切换预设不能改变在途连接的真实端点。无效端口/IP/波特率按原规则提示 | M3 |
| IO06 | [Virtual](../../src/transport/virtual_io.py) | 回环关时仅记 TX，开时下一轮事件循环回 RX，防止发送中重入。保留注入、掉线模拟和上限。核对[深色收发](reference-v2.0.0/virtual-dark.png)及离线序列、脚本、回放 | M2 |
| IO07 | [串口工厂](../../src/transport/serial_backend.py) | 默认 QSerialPort 与可选 pySerial。刷新、后台扫描、热拔插防抖、可编辑波特率、5–8 位、五种校验、1/1.5/2 停止位、三种流控、DTR/RTS、复位、Break 和状态线 | M3 |
| IO08 | [串口改参](../../src/transport/qt_serial_io.py) | 驱动拒绝配置时恢复控件、参数和连接快照，回滚失败时关闭并回收。POSIX 的 1.5 停止位、macOS 的 Mark/Space 按现有后端规则拒绝。可恢复线路错误和致命错误分开验证 | M3 |
| IO09 | [TCP](../../src/transport/net_io.py) | 直连、绑定网卡、监听、异步连接、超时与清理。服务端多客户端列表、指定目标、广播、应答回源、无目标和积压提示。A 的半包或转义序列不能交给 B | M3 |
| IO10 | [UDP](../../src/transport/net_io.py) | 指定远端、动态回复、无对端、组播加入和离开、本地网卡切换、无效组地址、端口占用和报文上限。UDP 默认不拼接跨报文数值或协议帧 | M3 |
| IO11 | [重连](../../src/transport/reconnect_policy.py) | 手动关闭取消重连。串口线性退避，0.5 秒递增、上限 5 秒、最多 10 次。网络退避上限 30 秒，BLE 最多 10 次、RTT 最多 5 次。切页或改下拉不能更换重连目标 | M8 |
| IO12 | [BLE 扫描](../../src/ui/ble_scan_dialog.py) | Windows 扫描列表、地址与名称、UUID、广播详情、RSSI 筛选、最近连接、设备选择、配置档、写入/通知对调、写入模式。配合 [BLE 收发](../../src/transport/ble_io.py) 测 Notify、分片、队列满、适配器关闭、链路丢失 | M8 |
| IO13 | [RTT 目录](../../src/ui/rtt_device_dialog.py) | 首屏后按需枚举，探针下拉刷新。保留设备检索、厂商/内核筛选、Flash/RAM、驱动目录选择、SWD/JTAG、速度、地址、通道和复位 | M8 |
| IO14 | [RTT 连接](../../src/transport/rtt_io.py) | 自动选定后按序列号重连，多探针并行，同探针互斥。等待控制块、无下行通道可继续接收。驱动缺失、卡住或异常退出均须可恢复。断开立即交还界面，清理完成再释放探针 | M8 |

## 3. 接收、发送与逐键终端

| 编号 | 对照实现 | 关键操作及预期结果 | 阶段 |
| --- | --- | --- | --- |
| RX01 | [接收卡](../../src/ui/receive_card.py) | 收发图例、虚拟回环演示、打开示例、新建、继续最近工程，按条件显隐或禁用。已有收发内容时[快速开始栏](../../src/main_window.py#L12702)继续保留。关键字分组、只显高亮行、字号与回到底部可用。分组编辑和当前生效项分开，覆盖前景或背景着色、匹配方向、文本/正则/HEX、排除时间戳和禁用高亮 | M4 |
| RX02 | [显示选项](../../src/ui/ui_options.py) | 文本、HEX、转储宽度 8/16/32/64、12 种带符号/大小端数值选择。自动、UTF-8、GBK、GB2312、GB18030、Big5、ASCII、Latin-1。跨块多字节与尾数按数据源隔离 | M4 |
| RX03 | [分包和计时](../../src/main_window.py#L5159) | 四种时间戳、按间隔和按行拆分、跨块 CRLF、自动换行、ANSI 残片、方向切换、过滤及冻结。滚动锁定、选区保持、最大行数和无换行字符上限。冻结只停显示 | M4 |
| RX04 | [搜索](../../src/protocol/search_helper.py) | Ctrl+F，文本/正则/HEX，大小写、分页、上一项/下一项、Esc、文档变化回退。关键字着色、协议字段悬停、Ctrl+F2 切换书签、F2/Shift+F2 导航 | M5 |
| RX05 | [右键菜单](../../src/main_window.py#L1807) | 查找、复制、全选、清空、保存、选区转文本或 HEX、导入导出配置。换算结果放剪贴板，排除时间戳与装饰，原文不变。选区校验弹层、空选区与超限有明确反馈 | M4 |
| RX06 | [实时日志](../../src/main_window.py#L5614) | 手动保存、实时记录、独立目录记忆、文件名变量、按大小（含自定义容量）和跨日轮转、断开重选、握手期选定文件、路径提示和写失败。冻结时继续记，后台会话各写各的 | M4 |
| TX01 | [普通发送](../../src/ui/send_card.py) | 读取文件、清空、纯文本粘贴与拖入、文字和 HEX（空格、连续、连字符、冒号、0x、两类注释及错误提示）、追加换行、定时（小于 10 ms 拒绝，发送失败停止）、动态字段、校验。Enter 换行，Ctrl+Enter 发送，macOS 核对 ⌘+Enter，长按不重复，中文组合先提交。首/末行上下键才进入历史 | M4 |
| TX02 | [多条发送](../../src/automation/multi_send.py) | 分组、快捷按钮、单条、勾选、循环、间隔、逐条名称、延时、校验、换行和 HEX、拖动排序、配置往返及模板插入。切会话不打断后台循环，编辑分组后正确更新或停止。历史检索、去重和清空照旧 | M4 |
| TX03 | [命令 DSL](../../src/automation/send_dsl.py) | Delay/Wait、Repeat、Hex/Text、转义、重复上限 10,000 次、单段等待上限 24 小时、展开上限 20,000 条。验证 `{count}`、`{ts}`、`{randN}`、非法输入、部分写、失败及停止后的计数、回显与录制顺序 | M4 |
| TX04 | [终端编辑](../../src/ui/terminal_input.py) | 独立草稿与当前行。字符、中文输入法、组合字符、点击定位、拖选、剪切、替换、多行粘贴、删除、撤销、重做和右键。逐步对照设备字节与本地光标，断线可编辑草稿 | M4 |
| TX05 | [终端回显](../../src/ui/terminal_echo.py) | 区分本地预览与设备回显，禁止双显。Ctrl+C 有选区复制、无选区发中断。回车和发送按钮提交 CR/LF/CRLF，验证退格、方向键、Home/End、Tab、Esc、跨块 CSI/OSC、擦除与覆盖 | M4 |
| TX06 | [互斥选项](../../src/ui/send_options_card.py) | [进入终端](../../src/main_window.py#L10876)停止本窗口所有会话的定时发送与多条循环，自动展开并取消冻结，按旧版禁用冲突控件。普通追加换行顺序为 CRLF、LF、CR，终端回车顺序为 CR、LF、CRLF。保存的索引不能互用。应答按钮单击打开、双击切换 | M4 |

## 4. 协议、仿真及自动化

| 编号 | 对照实现 | 关键操作及预期结果 | 阶段 |
| --- | --- | --- | --- |
| PR01 | [协议模板](../../src/project/project_templates.py) | 依序保留 `raw`、`modbus_rtu`、`modbus_tcp`、`nmea`、`at`、`fixed_header`、`delimiter`、`custom`。逐一核对模板预览、推荐连接、显式指定连接优先、应用后显示和收发选项 | M5 |
| PR02 | [构造器](../../src/ui/frame_builder_dialog.py)与[帧模板](../../src/protocol/frame_templates.py) | 字段增删排序，整数、浮点、定长 HEX 与字符串、端序、长度与校验自动填入。内置及自建模板、预览、填入发送区、直接发送的结果相同。越界与非法字段拒绝发送 | M5 |
| PR03 | [组帧](../../src/protocol/frame_stream.py)与[二进制字段](../../src/protocol/binproto.py) | 默认逐块。开启后按帧头及 1/2/4 字节长度字段组帧，覆盖半个帧头、连续帧、坏长度、超限、噪声重同步。TCP Server 按客户端隔离，UDP 仅显式选择时跨包拼接 | M5 |
| PR04 | [解析窗口](../../src/ui/frame_dialog.py)与[诊断](../../src/protocol/parse_diag.py) | 编辑多规则、离线样本、实时字段、偏移与单位、失败原因、字段着色、CSV 导出和清空。切换会话时隔离各自的组帧缓冲，显示与录制保留原始字节 | M5 |
| PR05 | [工具箱](../../src/ui/toolbox_dialog.py) | 进制、位操作、字节序、预置与自定义 CRC 的参数和结果。对照发送区及自动应答的[10 个校验选项](../../src/ui/i18n.py#L5636)、索引、计算范围、顺序及输出字节。区分 MOBUS 的 1 字节结果与 ModbusCRC16 的 2 字节结果 | M5 |
| MB01 | [主机](../../src/modbus/modbus_master.py) | RTU、TCP 和 ASCII。功能码按十六进制覆盖 01–06、08、0B、0F、10、11、16、17、2B 的设备识别。检查读写、掩码、响应长度、事务号、校验、异常响应与广播 | M5 |
| MB02 | [调度](../../src/modbus/modbus_scheduler.py)和[时序](../../src/modbus/modbus_timing.py) | 单次和轮询、暂停和停止、轮询表、视图、局部回显过滤、RTU 帧间隔、超时重同步、迟到包和在途请求的归属。失败后能继续下一条 | M5 |
| MB03 | [从机](../../src/modbus/modbus_slave.py)与[动态寄存器](../../src/modbus/modbus_dyn.py) | 线圈、离散输入、保持及输入寄存器。验证回写、越界、静态、递增、递减、随机、正弦和斜坡，始终、单次及按次数注入异常。保留自动应答中的从机设置入口 | M5 |
| MB04 | [设备定义](../../src/project/device_resources.py)与[设备中心](../../src/ui/device_center_dialog.py) | 建表、扫描、导入导出 CSV、地址、类型、端序、位域、缩放与单位，生成主机配置，保存曲线和仪表标签。M7 再验证实时联动 | M5 |
| AU01 | [自动应答](../../src/automation/auto_reply_core.py) | 匹配全部既有模式，含相等、包含、前缀、正则、HEX 半字节及位掩码。覆盖分帧、静默间隔、规则顺序、捕获替换、序号、时间、校验分段、手动测试及多条延迟回复 | M6 |
| AU02 | [应答控制](../../src/automation/auto_reply_gate.py)与[设置页](../../src/ui/auto_reply_dialog.py) | 启停、状态机、命中计数、丢帧、坏长度及坏校验模拟。不同会话运行副本独立，TCP/UDP 回到原对端，停止、断线、换连接后旧延时任务不得发出 | M6 |
| AU03 | [应答脚本](../../src/ui/auto_reply_dialog.py) | 保留 `reply(frame, ctx)`、状态、序号、命中及校验和 HEX 辅助函数。对照无回复、字节、字符串、多条返回、异常与超时。预览和实发的脚本运行态隔离 | M6 |
| AU04 | [控制台](../../src/automation/script_console.py)与[宏录制](../../src/automation/macro_recorder.py) | 编辑、导入、脚本库、运行、停止、输出。验证 `send/recv/expect/sleep/log/check/hexs`、未消费尾部、超时和取消。录制实际发送及间隔，保存成可编辑、可再次运行的脚本 | M6 |
| AU05 | [序列引擎](../../src/automation/sequence_engine.py)和[数据集](../../src/automation/sequence_dataset.py) | [序列 JSON](../../src/ui/dialogs.py#L1645) 导入上限 500 步和 5 MiB，检查步骤排序、发送、等待、匹配、变量提取与替换、CSV 数据行、循环、重试、失败停止、主动取消。核对逐步日志以及 [HTML/CSV/XLSX](../../src/automation/seq_report.py) 与 [JUnit](../../src/automation/junit_report.py) 报告 | M6 |
| AU06 | [触发器](../../src/automation/triggers.py)与[动作](../../src/automation/trigger_actions.py) | RX、TX、双向，匹配与冷却、最少命中、每 N 次，提示音、托盘、标记、Webhook 和命令。事件顺序、参数处理、并发上限、超时及退出清理与原版一致 | M6 |
| AU07 | [导入](../../src/project/config_io.py)与[外部动作限制](../../docs/SECURITY.md) | 用临时目录和假执行器验证导入授权、保留、剥离、拒绝和取消。旧文件缺字段与明确关闭分开处理。未经授权不执行外部动作。导入工程时重复本组用例 | M6 |

## 5. 录制、分析、工程、跨连接工具及系统集成

| 编号 | 对照实现 | 关键操作及预期结果 | 阶段 |
| --- | --- | --- | --- |
| DA01 | [录制](../../src/record/rec_replay.py)与[本地目录](../../src/record/session_catalog.py) | 保留 `.ctrec` v1 JSON Lines，原始 RX/TX、顺序、相对时间、墙钟锚点、对端和连接快照。检查文件与事件上限、结束写盘、备注、历史列表、失效路径及坏文件 | M7 |
| DA02 | [回放](../../src/ui/rec_replay_dialog.py) | 速度、进度、暂停、定位、循环与停止。向 Virtual 注入 RX 和驱动实际连接发送 TX 分开。保留实发确认、高风险模式附加确认、应答互斥和发送失败停止 | M7 |
| DA03 | [PCAP 导出](../../src/record/pcap_export.py) | 从录制合成 `.pcap`、`.pcapng`，核对 TCP 双角色、UDP 固定对端及组播的方向、地址、端口、时间和载荷。不支持的链路明确提示，避免误作真实抓包 | M7 |
| DA04 | [会话比较](../../src/record/rec_diff.py) | 按方向和内容用最长公共子序列对齐，多出、中间缺失、内容变化、时间偏差、筛选与跳转。超过 500,000 格按索引比较并提示，核对 CSV/JSONL | M7 |
| DA05 | [波形与 I/O Graph](../../src/ui/plot_dialog.py) | 分隔、正则、HEX 字段、DLOG、点数、横轴、双 Y 轴、XY、直方图、缩放、光标、暂停、统计与 CSV。吞吐图从工作区和状态栏分别进入，切换视图恢复原曲线设置。玻璃明暗切换时已有通道改色，样本、次序和选择保持 | M7 |
| DA06 | [仪表盘](../../src/ui/dashboard_dialog.py)和[操作面板](../../src/project/operator_panels.py) | 数值、指针、LED、进度、阈值、设备标签与配置保存。复用面板时保留 ID、选中项、显示配置和原有动作资源字段，禁止加载即执行 | M7 |
| DA07 | [结构化记录](../../src/ui/structured_record_dialog.py) | Modbus/协议来源、检索、实时记录、停止、清空、读取 CSV、导出可见行到 CSV/XLSX，时间轴回放、0.5/1/2/5 倍速、暂停和切换筛选。核对字段顺序、数值精度、空值、中文与特殊字符。验证写失败提示、断开清理及后台数据隔离 | M7 |
| PJ01 | [配置键](../../src/project/config_keys.py) | 对照 121 个可导入导出的配置键，另测本机独有的窗口、分栏及路径。工程快照排除 `theme`、`appearance`、`classic_appearance`、`classic_palette`、`language`、`auto_update_check`。INI、JSON 的类型、历史值、缺省值和冲突恢复逐项比对 | M7 |
| PJ02 | [工程文件](../../src/project/project_model.py)与[向导](../../src/project/project_wizard.py) | `.ctproj` 读 v1/v2、写 v2、上限 16 MiB。设备推荐、连接、模板、视图、前后翻页、取消、最近、示例、打开、保存、另存、未保存变更和资源引用。逐个验证[示例](../../examples) | M7 |
| LK01 | [桥接](../../src/ui/bridge_dialog.py) | 左右端独立配置 Serial、TCP Server、TCP Client、UDP，验证允许的组合、双向转发、成功转发日志、HEX、速率和计数、任一端断开自动停止、手动重启、单端失败的清理和主窗口退出 | M8 |
| LK02 | [网关](../../src/modbus/modbus_gateway.py) | 核对允许的桥接端点、单元映射、事务号、客户端归属、排队、超时、异常响应、校验及停止时在途请求的清理 | M8 |
| LK03 | [文件传输](../../src/automation/xfer.py)与[收发窗口](../../src/ui/xfer_dialog.py) | 保留原始文件发送、XMODEM 校验和与 CRC、1K、YMODEM 等已有模式，按界面限制方向。检查空文件、尾块、文件名、重试、取消、进度、独占收发和结束恢复 | M8 |
| SY01 | [诊断](../../src/diagnostics.py) | 每配置独立应用日志，2 MiB 轮转、3 份备份。导出诊断 ZIP 保留版本、配置键及允许值，不夹带收发载荷、脚本、发送历史、Webhook 地址或工程正文 | M9 |
| SY02 | [更新](../../src/updater.py) | 启动延迟及每 6 小时自动检查、手动检查、版本徽标、三平台选择、下载、取消、校验、失败和手动回退提示。对照旧清单行为，使用本地测试替身。无校验信息、大小或摘要不匹配不能自动安装 | M9 |

## 6. 二级窗口逐个复验

下列 27 个显式对话框及向导类均需单独验证。名称用于定位原实现，迁移后允许拆分类。逐个检查入口、单实例或可重复打开、模态、置顶和父子关系、默认焦点、Tab、回车、Esc、右上角关闭、应用与取消、分隔条记忆、运行中切换会话和退出时的清理。与操作系统交互的文件选择器沿用原版策略。

| 入口 | 原版类与源码 |
| --- | --- |
| 应用 | [CloseDialog](../../src/ui/dialogs.py#L52)、[AboutDialog](../../src/ui/dialogs.py#L190)、[InfoDialog](../../src/ui/dialogs.py#L498) |
| 工程与连接 | [ProjectWizard](../../src/project/project_wizard.py)、[ConnectionPresetsDialog](../../src/ui/connection_presets_dialog.py)、[BleScanDialog](../../src/ui/ble_scan_dialog.py)、[RttDeviceDialog](../../src/ui/rtt_device_dialog.py) |
| 收发 | [MultiSendDialog](../../src/ui/dialogs.py#L771)、[KeywordHighlightDialog](../../src/ui/dialogs.py#L1266)、[SendHistoryDialog](../../src/ui/send_history_dialog.py)、[SnippetsDialog](../../src/ui/snippets_dialog.py)、[XferDialog](../../src/ui/xfer_dialog.py) |
| 协议 | [FrameBuilderDialog](../../src/ui/frame_builder_dialog.py)、[FrameParseDialog](../../src/ui/frame_dialog.py)、[ToolboxDialog](../../src/ui/toolbox_dialog.py)、[ModbusMasterDialog](../../src/ui/modbus_master_dialog.py)、[DeviceCenterDialog](../../src/ui/device_center_dialog.py) |
| 仿真与自动化 | [AutoReplyDialog](../../src/ui/auto_reply_dialog.py)、[SequenceDialog](../../src/ui/dialogs.py#L1629)、[ScriptConsoleDialog](../../src/ui/script_console_dialog.py)、[TriggersDialog](../../src/ui/triggers_dialog.py) |
| 数据 | [RecReplayDialog](../../src/ui/rec_replay_dialog.py)、[RecDiffDialog](../../src/ui/rec_diff_dialog.py)、[PlotDialog](../../src/ui/plot_dialog.py)、[DashboardDialog](../../src/ui/dashboard_dialog.py)、[StructuredRecordDialog](../../src/ui/structured_record_dialog.py) |
| 桥接 | [BridgeDialog](../../src/ui/bridge_dialog.py) |

另建**动态窗口和菜单**清单。包括主题化输入框、自动应答的测试器、脚本编辑、校验分段、从机设置、掩码与帮助，BLE 筛选和 RSSI 浮层，配置和工程确认框，以及标题栏、托盘、接收区、发送区、状态栏、寄存器和步骤表的菜单。M0 按现版实际点击路径补齐其余弹层，记录菜单顺序、分隔线、勾选、灰态、热键和取消后的状态。不能仅按类名判定完成。
