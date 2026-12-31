# M8 硬件连接与 M9 三语检查

本页对应 [IO04、IO11 至 IO14](PARITY.md)，记录 CommTool v2.0.0 的 BLE 与 RTT 迁移。Windows 上的模拟测试和原版界面对照已执行。macOS 与 Linux 仍待实机验收。

Windows [手动验收](../../native/tests/hardware_acceptance.cpp) 中，BLE 实扫得到 63 个地址，按地址筛选、选中和回填通过。未连接设备，GATT 收发待验。

RTT 首次连接失败时，驱动尝试复位。复测自动发现控制块，12 秒收到 3881 字节。Qt 连接层另测 12 秒收到 4260 字节，共 3 块。未测试下行。现有后端在禁止复位时会先确认驱动支持这一限制，无法确认时中止连接。

## 简体中文

- **Windows BLE**。选择 BLE 并打开扫描窗口。按名称、地址、UUID 或厂商搜索。过滤菜单可限制可连接、最近使用或未过期的设备，RSSI 滑条范围为 −100 至 −30 dBm。选中一行查看、复制广播明细，双击该行填入名称和地址。核对模板、服务 UUID、写入和通知特征，必要时对调。写入方式支持自动、Write 和 Write NR。
- **J-Link RTT**。在器件目录按厂商和内核筛选，用空格分隔多个搜索词。目录缺失时可选择 SEGGER 安装目录。选择探针、SWD 或 JTAG、5 至 50000 kHz 的速率、通道 0 至 15 和复位选项。地址留空可自动发现，也可填写控制块地址或起点加长度。多探针请按序列号分别选择，断线后重连使用已识别的探针。等待控制块及缺少下行通道的提示允许继续接收。

## 繁體中文

- **Windows BLE**。選擇 BLE 並開啟掃描視窗。可依名稱、位址、UUID 或廠商搜尋。透過篩選選單限制可連線、最近使用或未過期的裝置，RSSI 滑桿範圍為 −100 至 −30 dBm。選取一列即可檢視及複製廣播明細，按兩下填入名稱和位址。核對範本、服務 UUID、寫入與通知特徵，必要時對調。寫入方式支援自動、Write 和 Write NR。
- **J-Link RTT**。在裝置目錄依廠商及核心篩選，搜尋詞以空格分隔。找不到驅動程式時可指定 SEGGER 安裝目錄。選擇探針、SWD 或 JTAG、5 至 50000 kHz 的速率、通道 0 至 15 和重設選項。位址留空即可自動尋找，也可指定控制區塊位址或起點加長度。多探針請分別指定序號，斷線時會以已識別的探針重新連線。等候控制區塊及缺少下行通道的提示均允許繼續接收。

## English

- **Windows BLE**. Open the scan window. Search by name, address, UUID or manufacturer. Filter by connectability, recent use or freshness, and adjust the RSSI threshold from −100 to −30 dBm. Select a device to inspect and copy its advertisement. Double-click the row to fill in its name and address. Check the profile, service UUID and write and notify characteristics. Swap the characteristics if needed. Choose Auto, Write or Write NR.
- **J-Link RTT**. Filter the target catalog by vendor and core. Separate search terms with spaces. If the driver is missing, choose the SEGGER installation directory. Select a probe, SWD or JTAG, a speed of 5–50000 kHz, a channel from 0 to 15, and the reset option. Leave the address blank for automatic discovery, or enter a control block address or a start address plus a length. Use distinct serial numbers for concurrent probes. Reconnection uses the identified probe. Reception can continue while waiting for the control block or when the target has no down channel.

## 实现及验证

- [Qt 6 端点](../../native/transport/hardware_link.cpp) 为每个活动探针启动独立的 [Python 驱动进程](../../native/transport/hardware_helper.py)。扫描和目录查询使用独立进程。进程从内置资源读取原版的 Bleak、pylink-square 适配代码，替换 Qt 回调依赖。实际 BLE 需 Windows 和 bleak，RTT 需 pylink-square 及对应平台的 SEGGER 驱动。可用 `COMMTOOL_PYTHON` 指定解释器。
- [测试](../../native/tests/hardware_tools_test.cpp) 强制设置 `COMMTOOL_TEST_NO_PORTS=1` 和 `COMMTOOL_SIMULATE_HARDWARE=1`，仅使用合成广播、虚拟 GATT 和虚拟探针。覆盖 20 字节分片、通知回环、256 KiB 排队上限、适配器关闭、断连、短写、多探针、同探针互斥、驱动无响应和异常退出。等待控制块和上行可用但下行不可用的情况分别检查。会话集成用例使正在工作的模拟 RTT 驱动退出，切到 BLE 会话后验证后台 RTT 按原序列号重连，核对两端收发内容及 BLE 最近使用记录。
- [原版采样](../../native/tests/reference_hardware.py) 使用临时配置并阻止串口、BLE、J-Link 访问。与 Qt 6 使用相同的三条广播和两条器件记录。窗口尺寸分别为 1020×640 和 880×620，文件为 `ble-scan.png` 和 `rtt-device.png`。Qt 6 测试切换简体中文、繁体中文和英文，检查窗口标题、表头、过滤规则和广播详情。
- Windows Qt 6.8.3 构建输出的 `catalog.json` 中，136 个 `ble_`、`rtt_` 资源键在简体中文、繁体中文和英文均有翻译，格式化占位符一致。原版截图与 Qt 6 的字体渲染、控件间距及筛选浮层仍有细微差异。
- 在已加载 Qt 构建环境的 PowerShell 中，将 `$build` 设置为实际构建目录。以下命令只运行隔离测试。附加三语截图显示已选中设备的广播明细。

```powershell
$env:COMMTOOL_TEST_NO_PORTS = '1'
$env:COMMTOOL_SIMULATE_HARDWARE = '1'
$env:COMMTOOL_CAPTURE_DIR = Join-Path $build 'hardware-shots'
$env:COMMTOOL_CAPTURE_TRANSLATIONS = '1'
ctest --test-dir $build -R '^hardware_tools_test$' --output-on-failure
```

## 真机待测清单

以下项目尚未执行。每项记录操作系统、驱动与依赖版本、硬件型号、预期及实测结果，保存脱敏后的截图和收发计数。

- [ ] Windows 测试 BLE 适配器禁用、重新启用、扫描中关闭窗口及项目切换，核实没有残留扫描任务。
- [ ] 用获准写入的 BLE 测试外设检查服务、写入和通知 UUID，按设备支持的模式验证分片、通知、持续双向传输和掉线重连。
- [ ] Windows、macOS、Linux 分别验证驱动发现、手选目录、缺驱动回退、器件目录与探针刷新，确认后两者隐藏 BLE。
- [ ] 用两支获准使用的 J-Link 和测试板验证自动识别、按序列号重连、同探针互斥、不同探针并行、切换标签以及拔插。仅在允许复位的目标上验证复位。
- [ ] 验证 SWD 与 JTAG、控制块延迟出现、指定地址与搜索范围、只读目标、不同通道、关闭过程和驱动异常后再次连接。
- [ ] 三种界面语言及高 DPI 下检查扫描、RSSI 弹层、目标目录、错误文案、焦点与键盘操作。
