# CommTool Qt 6 内部候选使用说明

## 简体中文

- 使用 `SimulateSerial.cmd` 打开本机预览，或以 `--simulate-serial --local-simulation` 启动。模拟环境使用独立配置，串口为 `loop://`，蓝牙和调试探针均为模拟。直接双击主程序会进入普通模式。
- 工程菜单提供五步向导和九个示例。建议先打开传感器 CSV 示例，用带换行的数字测试波形和仪表盘。数据页还可录制、回放、比较会话和导出结构化记录。Virtual 注入只用于离线接收。向连接实发会发送录制的 TX。
- 桥接页配置两个端点及可选的 Modbus 网关。终端的文件传输会独占当前连接。操作前核对方向、文件名和目标。脚本和外部动作仅用于可信输入。
- 帮助菜单可以切换配置、导出诊断包、查看版本和检查更新。模拟模式禁用在线更新。更换版本前另存工程并保留原配置。回到正式版时退出候选，再从原安装位置打开正式版。
- 本地试验不代表硬件和跨平台验收。参见 [验证记录](M9.md)。

## 繁體中文

- 使用 `SimulateSerial.cmd` 開啟本機預覽，或以 `--simulate-serial --local-simulation` 啟動。模擬模式使用獨立設定、`loop://` 串列埠、模擬藍牙與探針。直接執行主程式會進入一般模式。
- 工程選單提供五步精靈及九個範例。可先開啟感測器 CSV 範例，傳送以換行結尾的數值，檢查波形與儀表板。資料頁支援錄製、回放、工作階段比較與結構化記錄匯出。Virtual 注入用於離線接收，實際傳送會送出錄製的 TX。
- 橋接頁可設定兩端及 Modbus 閘道。檔案傳輸會獨佔目前連線，請先核對方向、檔名與目標。只執行可信的腳本和外部動作。
- 說明選單可切換設定、匯出診斷包、查看版本與檢查更新。模擬模式停用線上更新。切換版本前請另存工程並保留原有設定。需要回復時請結束候選版，從原安裝位置開啟正式版。
- 真實硬體和跨平台驗證尚待完成。

## English

- Run `SimulateSerial.cmd` or pass `--simulate-serial --local-simulation` for an isolated profile, a `loop://` serial port and simulated BLE and RTT devices. Opening the executable directly starts normal mode.
- Use the Project menu for the five-step wizard and nine examples. Try the sensor CSV example with newline-terminated numeric samples. The Data workspace provides plots, dashboards, recording, playback, session comparison and structured export. Virtual injection delivers recorded RX offline. Live replay sends recorded TX to the selected connection.
- Configure two endpoints and the optional Modbus gateway in Bridge. File transfers take exclusive control of the selected session. Verify the direction, filename and target first. Run only trusted scripts and external actions.
- Use Help to switch profiles, export diagnostics and check for updates. Online updates are disabled in simulation. Save a separate project copy and retain the original settings before switching versions. To roll back, exit the candidate and start the stable application from its existing installation.
- Real hardware and cross-platform verification are pending.
