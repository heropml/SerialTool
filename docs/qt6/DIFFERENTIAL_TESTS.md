# CommTool 2.0 与 Qt 6 离线差异测试

常规构建运行 `ctest --test-dir build/qt6 --output-on-failure` 即可覆盖编码、分包、导入、取消断连和设置恢复的固定回归用例。构建时用 Python 标准库生成 GB2312、GBK、Big5、GB18030 的双向映射，构建目录内的 `codec_tables.inc` 无需提交。

跨版本测试使用 [differential.py](../../native/tests/differential.py) 和 [differential_runner.cpp](../../native/tests/differential_runner.cpp)。它会实际执行旧版 Python 代码，仅使用可信的原版源码目录。推荐使用 `4c54956` 的独立副本。旧版需要 PyQt5、pySerial 和原版运行依赖，Qt 6 端使用现有构建环境。两个版本分别在独立进程中运行。

## 跨窗口回归

默认构建不包含跨版本采集程序。每次改动后先显式构建下面命令中的目标，以免复用旧的可执行文件。

- `dashboard_tools_test` 用 Virtual 会话依次注入 `AA55040B`、`AA5504`、`16` 和 `AA550421AA55042C`。结构化表格和波形导出须按顺序包含 11、22、33、44，仪表盘最终显示 44，原始接收仍为四块。另测帧解析窗关闭时的诊断、越界统计、完整与分段 Modbus 响应、后台请求与前台同前缀数据的隔离，以及主站超时后的普通记录恢复。
- `modbus_test` 校验本机 UDP 固定目的端口和动态来源。组播从站保持对发送者单播回应，避免写回显被整组当作新命令。旧配置未指定从站协议时按 RTU 处理，使用 MBAP 时显式选择 TCP。
- `desktop_test` 在保持二级窗口打开的情况下切换语言和外观。Windows 原生窗口支持读取 DWM 属性 20 时，还会核对明暗状态。设备表格按 Esc 后校验工程修改标记。
- `terminal_test` 穷举双字节组合，覆盖四字节分块、非法前缀、日志保存定时器和接收行上限。`reply_tools_test` 检查脚本、序列、文件传输和实发回放临时占用后能否恢复原握手状态。

## 多客户端和任务交错

- `dashboard_tools_test` 的 `plotPeers` 在本机 TCP Server 上连接 A、B 两个客户端。A 发半行 12，B 发完整行 34,7，A 再发 56,8 完成自己的行。CSV 首通道必须依次为 34 和 1256，仪表盘末值也必须为 1256。另对暂停、重连、速率视图、标签、编码切换分别检查残行清理。
- `plotDatagrams` 使用两个本机 UDP 来源，12 和带换行的 34 各自成行。勾选 UDP 组帧时，由 `frame_tools_test` 的 `stream` 覆盖单播和组播来源交错。未完成的 UDP 帧按来源地址及端口隔离，每个会话最多保留最近 64 个仍有残片的来源。
- `interleavedReply` 在 Virtual 链路以 AA → BB 建立握手。扫描或单次请求占用链路时打开自动应答窗口，覆盖成功、超时、取消三个出口。释放后直接发 CC，应收到 DD，不得靠重新打开窗口恢复。另测同一批两条故障应答的通知顺序，以及固定 UDP 目标与动态来源。
- `modbus_test` 验证 FC08 空回环、拆包时帧内校验碰撞、FC43 不存在的对象编号、空和缺省从站协议。`modbus_tools_test` 复读配置，确认无效多写参数不移位、不写入内部错误码也不能被当作零发出。每轮业务对照对 RTU 和 ASCII 各补 13 例空回环及对象编号边界。
- `project_test` 检查终端控件启用状态、示例工程和两种写入失败。`sequence_tools_test` 用 Python 的 `-I -S` 禁用第三方包并检查两种工作簿的 XML、数据类型及文本安全性。设置 `COMMTOOL_TEST_XLSX=1` 后，结构化记录还会调用 openpyxl 读回工作簿。
- `desktop_test` 复核主题、翻译、诊断 ZIP 解压及脱敏。Windows 原生文件框单独用 `python -B -X utf8 native/tests/windows_dialogs.py --exe build/qt6/desktop_test.exe` 运行。该脚本仅操作测试进程的文件框，目标在临时目录。

## Windows 复跑

在仓库根目录使用已配置 Qt 和 MSVC 的开发者终端。将 `$legacy` 设为包含原版 `src/main_window.py` 的目录。每组测试使用新的输出目录，已存在时脚本会拒绝覆盖。

```powershell
$legacy = 'build/diagnose/legacy'
$run = 'build/diagnose/comparison-' + [guid]::NewGuid().ToString('N')
cmake --build build/qt6 --target differential_runner
foreach ($seed in 34001, 34002, 34003) {
    $extra = @()
    if ($seed -eq 34003) { $extra = @('--edges') }
    python -B -X utf8 native/tests/differential.py --legacy $legacy --runner build/qt6/differential_runner.exe --work "$run-$seed" --seed $seed @extra
    if ($LASTEXITCODE) { throw "检查 $run-$seed 的样本和错误信息" }
}
```

## 如何读结果

- `cases.json` 记录随机种子和完整输入。两个常规种子分别生成 7,157 组文本与 HEX 发送参数、180 次跨标签发送和 48 份配置。部分输入固定，统计执行次数时包含重复的边界条件。
- `old-wire.json` 和 `new-wire.json` 按顺序记录每次实际发送和回环收到的十六进制字节。拒发时两项都为空。包括八种编码选项、四种换行、十种校验、无效字符、不完整 HEX 和长帧。四种中文编码还按 512 个码点一组发送全部非代理区 BMP 字符。
- `*-serial.json` 记录每版将自己的有效负载重新分块写入 `loop://` 的完整输入和接收线程读回的字节流。原版仅替换 pySerial 的构造入口，新版使用模拟模式的串口适配器。对比不依赖驱动每次读取的分块长度。
- `*-tabs.json` 同时记录收发字节与三个标签的接收计数增量。回灌前切换标签，每 30 次模拟一次掉线，在另一标签等待自动重连。`--edges` 轮换掉线标签，并用五份配置检查显式 `off` 保持关闭。
- `*-save.json` 和 `*-restore.json` 分别记录导入导出、新进程读回之后的 15 个选定字段和窗口发送结果。连接后取消导入和导出，再验证连接、草稿和发送。原版注入文件选择返回值，新版驱动离屏 Qt 文件框。Windows 原生文件框另用 `native/tests/windows_dialogs.py` 验证。
- `differences.json` 中的 `group` 和从零开始的 `index` 对应输入与结果。空数组且进程返回零表示本批次对齐。超时、回环失败或丢失记录会使测试失败。对照范围是上述字节与状态，不覆盖所有业务功能、硬件时序或界面像素。

## 协议、Modbus、应答及自动化

[业务测试生成器](../../native/tests/business_diff.py) 与 [Qt 6 采集程序](../../native/tests/business_runner.cpp) 额外执行脚本控制台任务。只使用可信源码和生成器新建的目录，勿把外部脚本或未知 JSON 交给采集程序。原版在 PyQt5 进程执行脚本，新版在独立工作进程执行。模拟串口只允许 `loop://`。

```powershell
$legacy = 'build/diagnose/legacy'
$run = 'build/diagnose/business-' + [guid]::NewGuid().ToString('N')
cmake --build build/qt6 --target business_runner
foreach ($seed in 35001, 35002) {
    python -B -X utf8 native/tests/business_diff.py --legacy $legacy --runner build/qt6/business_runner.exe --work "$run-$seed" --seed $seed
    if ($LASTEXITCODE) { throw "检查 $run-$seed 下的结果" }
}
```

- `cases.json` 保存全部输入。每组的 `old-*.json` 和 `new-*.json` 对应原版与新版本，按下标配对。一次执行包含 6,796 条观测，相同的边界条件会跨种子复用。
- 解析检查字段取值、分块后还原的完整帧。组帧和 Modbus 检查编解码器输出，含 RTU、ASCII 和 TCP 主站请求，RTU、ASCII 从站响应及写后读回。新版为可发送的地址 1 请求追加主从往返、响应提取和错误响应拒收检查。
- 自动应答、脚本和序列分别记录 Virtual 连接上的实发、实收以及执行结果。两版各自的组帧、主站请求、从站答复和任务输出再经模拟串口回放，逐字节验证完整数据流。
- 原版不能作为唯一标准。合法长帧按生成时的整帧校验，异常 Modbus 请求检查异常码和寄存器读回，设备标识按请求的对象起点判断，正则应答用 Python 匹配结果检查。显式空写入数组和冲突的旧数值并存时，要求新版不发写命令。只有标量写值时必须保留零，只有嵌套 FC23 参数时按其中的读写地址和数量独立构造预期报文。
- `intentional.json` 保存有独立预期且结果符合预期的差异。程序遇到其余差异、接收错位或缺失记录时会失败，详见 `errors.json` 或失败日志。脚本和序列比较执行状态、字节和提取变量后生成的后续发送内容，不比较本地化日志与耗时。

## 多客户端和数据完整性回归

在构建目录已配置 Qt 和 Python 运行环境的终端中，可单独运行以下测试。串口用例使用内存回环，网络用例仅访问本机。

```powershell
$env:COMMTOOL_TEST_NO_PORTS = '1'
$env:COMMTOOL_SIMULATE_SERIAL = '1'
$env:COMMTOOL_SIMULATE_HARDWARE = '1'
$env:COMMTOOL_NO_UPDATE = '1'
$env:COMMTOOL_SERIAL_BACKEND = 'pyserial'
ctest --test-dir build/qt6 -C Release --output-on-failure -R '^(reply_tools_test|modbus_test|plot_tools_test|sequence_tools_test|dashboard_tools_test|project_test)$'
```

- `tcpReuse` 使用两个本机 TCP 客户端，注入同一端点离线、重连的通知，检查旧半帧、延迟应答、静默计时和状态机队列。另一客户端必须继续收包。`slavePeerReuse` 在内存链路上检查 Modbus 应答的事务号与收件方。
- `udpChurn` 让 256 个本机端口各留一个未完成帧，再从新端口分两次发送完整请求。应答按来源返回，过期残片不能阻止新客户端进入。
- `longLines` 在 65536 个 UTF-16 代码单元的边界前后拆包，校验超长行、下一行、重置及数据报边界。`extractorRoundTrip` 组合 1000 组转义、标点和赋值片段，检查序列提取器的编辑往返。
- `isolatedExcel` 对标准库模式及常规隔离模式分别检查两类工作簿。安装 openpyxl 后，设置 `COMMTOOL_TEST_XLSX=1` 再运行 `dashboard_tools_test`，额外读回工作簿并验证超长字段导出失败时原文件字节保持不变。
