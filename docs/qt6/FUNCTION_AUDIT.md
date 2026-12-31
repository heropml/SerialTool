# Windows 功能一致性复核

## 自动应答修复与复测

2026-12-31，Windows Qt 6.8.3 Release。原版 4c54956 与本地对照脚本使用的 auto_reply_core.py、auto_reply_gate.py 文件哈希分别一致。新版预览和构建主程序 SHA-256 均为 `4D49E0C0DF792AE34245449F9C33B8674E78CED201FA21A1286213D9CB427093`。

| 复测项 | 结果 |
| --- | --- |
| 十进制和十六进制加法、异或 | [引擎](../../native/automation/reply_engine.cpp)直接取常量低字节，避免整值溢出。模拟串口 loop:// 输入 00 00 FF，组合模板 `{r0+4294967297} {r1^0x100000001}` 实收由 00 00 变为 01 01。 |
| 校验段编辑 | 原版和新版都打开对话框，取消保留原值。确认时无算法段丢弃，非法起点取 0，非法终点取帧尾，非法写入位置改为追加。新版保存重载后 Virtual 发出 11 22 44 77，与原版组帧一致。 |
| 异常配置 | 长度、校验编号、偏移等转换时避免低位回绕。可选下标、负数、非数字、全角数字、合法与非法下划线均纳入对照。超出有符号 32 位的普通配置整数按边界处理，Qt 定时参数仍有范围限制。 |
| HEX 输入 | 对照混合块注释与行注释、非法控制字符、全角和不换行空格。匹配模板和待发送内容按各自语法处理。 |

[逐帧回归](../../native/tests/automation_vectors.py)由 411 组扩展到 743 组，检查匹配、校验、分段回复和预览序号。另在本机 `build/diagnose/verify17` 用 13 批各 743 次输入对照扩展参数，共 9,659 次通过，批次包含重复条件。仅串口专项经过模拟串口，逐帧对照在引擎内执行。

完整 CTest 30 组通过，耗时 101.80 秒，剪贴板另跑通过。预览程序与测试并行时首次出现一次 pySerial 打开超时。随后单独复跑及连续三次冷启动均通过，未修改超时，首次原因未确认。日志为 func17-smoke.log、func17-retry-smoke.log 和 func17-cold1 至 cold3.log。

原始记录位于 `build/diagnose` 的 before17-test.log、original17.log、func17-final.log 和 func17-clipboard.log。act6-func17.log 与 act5-match15.log 按窗口和按钮对照，122 项一致。串口只用模拟回环，没有连接实体设备。

## 上轮修复前记录

2026-12-31，原版 4c54956，Qt6 Release 预览程序 SHA-256 为 8954F4DA5409F14EE1E5062D6F7C84AEAE7DCA91C61E24F121D02E35E60405E5。只做检测，未修改应用。使用临时配置、模拟串口和本地网络。

### 修复前可复现的回复字节差异

自动应答离线预览，匹配设为 HEX `??`，输入 `00 00 FF`，关闭校验，回复设为 HEX。两版均命中，校验状态相同。

| 回复模板 | 原版 | Qt6 |
| --- | --- | --- |
| `{r0+4294967297}` | 01 | 00 |
| `{r0+0x100000001}` | 01 | 00 |
| `{r0^4294967297}` | 01 | 00 |
| `{r0^0x100000001}` | 01 | 00 |

[原版](../../src/automation/auto_reply_core.py#L552)使用 Python 整数并保留低字节。[新版](../../native/automation/reply_engine.cpp)使用 toUInt，超出 32 位无符号范围时返回 0。影响操作数超过 0xFFFFFFFF 且低字节非零的情况。建议解析时逐位保留低 8 位，补十进制和十六进制回归样本。

### 修复前证据与边界

- 本机 build/diagnose/func16-edge 下的 automation_vectors.py 由环境变量 PROBE 选择测试组。复制本次构建的 reply_tools_test.exe 到同目录运行 compareLegacy。组 0、5 的 32 位上界通过。组 1–4 使用原版输出作期望，均首例失败。诊断组 7–10 单独验证新版输出等于请求首字节，每组 411 项通过，不计为原版一致。func16-mix 下 11 组常见模板各 411 项通过。
- 原版重新生成事件轨迹与 reference-v2.0.0.json 相同。新版从该文件读取双 Virtual、模拟串口分包及 TCP 多客户端场景。原版协议 321、自动化 193、数据 91、系统 104 项通过，自动化跳过 3 项。隔离目录补齐原版 scripts 中两个工具及 latest.json 后系统测试通过。见 func16-original.json、func16-protocol.log、func16-automation.log、func16-data.log、func16-system3.log、func16-dynamic.log。
- Qt6 常规 CTest 30 组通过，包含 411 项原版自动应答对照、重连、关闭取消、编辑重启、异常配置、文件读写、Modbus 和桥接。剪贴板专项另跑通过。见 func16-final.log、func16-clipboard.log。常规套件不含上面的扩展边界测试。
- act5-match15.log 与 act6-func16.log 对照 122 项一致。按钮记录只检查状态、按钮数量变化和弹窗，无法证明每个执行结果相同。两版独立测试通过数也不能作为一致率。
- 另有[异常配置和取消保护](DYNAMIC_MENUS.md)及[设备 CSV 导入](FILE_DIALOG_AUDIT.md)的已知行为区别。未验证实体设备、真实升级安装、其他平台或所有参数组合。
