# 原版测试索引

[主计划](README.md) · [功能与界面逐项验收](PARITY.md) · [验证与回退](VERIFICATION.md)

以 `4c54956` 为基准，在 Windows 上由 Python 3.13、Qt 离屏平台和 pytest 收集到 **114 个文件、1,975 个测试节点**，含参数化节点和可能被跳过的用例。仅统计收集结果，未据此判定测试通过。各分组按主要用途归类，每个文件只计一次。

| 首次迁移或集中复验 | 分组 | 文件数 | 节点数 | 主要对应项 |
| --- | --- | ---: | ---: | --- |
| M1–M2 | 应用与会话 | 21 | 339 | UI01–UI10、UI13–UI16、IO01–IO06 |
| M3 | 串口与网络 | 7 | 141 | IO04–IO11 |
| M4 | 终端与收发 | 12 | 112 | RX01–RX06、TX01–TX06 |
| M5 | 协议与设备 | 11 | 180 | PR01–PR05、MB01–MB04 |
| M6 | 仿真与自动化 | 12 | 111 | AU01–AU07 |
| M7 | 工程与数据 | 10 | 108 | DA01–DA07、PJ01–PJ02 |
| M8 | 硬件和桥接 | 7 | 194 | IO12–IO14、LK01–LK03 |
| M9 | 安装、更新与耐久 | 10 | 88 | SY01–SY02、整体交付 |
| M2–M9 | 跨模块历史回归 | 24 | 702 | 按测试节点逐项分派 |
| 合计 | | **114** | **1,975** | |

## 迁移与核销规则

1. M0 在锁定依赖的干净环境按 [CI](../../.github/workflows/ci.yml) 安装，设置 `QT_QPA_PLATFORM=offscreen`，从仓库根执行 `python -m pytest --collect-only -q -o addopts= tests`，保存每个完整 `nodeid`、参数、系统和跳过条件。本次盘点环境缺独立 `certifi`，仅在收集、截图及局部回归的临时进程中借用 pip 内置模块完成导入。正式对照要用仓库锁定的依赖重跑，尤其不能用这次盘点替代更新测试。
2. 建立逐节点对照表，字段含 `旧 nodeid、基准提交、验收编号、阶段、平台、旧结果、新测试 ID、验证方式、新结果、证据路径、差异处置`。一个旧节点可映射多个 Qt Test、跨进程、安装或硬件用例。多个旧节点共用同一新测试时，仍须覆盖各自参数和断言。
3. 纯 Python 兼容进程继续运行适用的旧测试。依赖 PyQt5 私有字段的断言改为观察用户行为、事件顺序或等价的内部约束。仅对旧实现生效的静态检查要说明新检查和留存理由。平台跳过项移到支持该行为的环境，不能用跳过当作通过。
4. 每阶段按验收编号回查节点。若清单中的功能没有旧测试，补最小正例、失败例和恢复路径。M9 要求所有原版节点均能追溯到结论，另行检查新增用例、截图、实机与回退记录。正式线有更新时，单列新增、删除及变化的节点。

### 两个综合文件的拆分示例

- `test_multi_session.py` 的 181 项按会话生命周期、后台路由、连接重建、终端互斥、应答、脚本、文件传输和退出等场景拆开。M2 先做双 Virtual 隔离，M3–M8 逐个接回真实消费者。
- `test_script.py` 的 463 项涉及多个业务域。`VirtualConnTests` 在 M2，终端选区、日志、发送 DSL 和片段库在 M4，`CrcTests` 与 `ModbusMasterIntegrationTests` 在 M5，脚本、宏和导入权限在 M6，数值解析、仪表盘、录制与比较在 M7，`XferTests` 在 M8。在线改参分别在 M3 和 M4 验证。逐节点检查剩余断言。

## 文件明细

### M1–M2 应用与会话

覆盖经典与玻璃皮肤、窄窗、资源、文字、字体、事件、分栏、窗口启动和会话隔离。多会话等综合用例随相关功能追加复验。

| 原版测试文件 | 收集数 |
| --- | ---: |
| [test_app_style_i18n_ui.py](../../tests/test_app_style_i18n_ui.py) | 5 |
| [test_combo_no_wheel.py](../../tests/test_combo_no_wheel.py) | 3 |
| [test_event_bus.py](../../tests/test_event_bus.py) | 7 |
| [test_fonts.py](../../tests/test_fonts.py) | 1 |
| [test_glass_themes.py](../../tests/test_glass_themes.py) | 11 |
| [test_i18n_parity.py](../../tests/test_i18n_parity.py) | 5 |
| [test_multi_session.py](../../tests/test_multi_session.py) | 181 |
| [test_profile_isolation.py](../../tests/test_profile_isolation.py) | 4 |
| [test_s2_r24_r25.py](../../tests/test_s2_r24_r25.py) | 3 |
| [test_s2_r31_r33.py](../../tests/test_s2_r31_r33.py) | 3 |
| [test_s2_r34_ui_options.py](../../tests/test_s2_r34_ui_options.py) | 5 |
| [test_s2_r35_conn_ui.py](../../tests/test_s2_r35_conn_ui.py) | 6 |
| [test_s2_r36_send_options.py](../../tests/test_s2_r36_send_options.py) | 2 |
| [test_s2_r37_data_options.py](../../tests/test_s2_r37_data_options.py) | 1 |
| [test_s2_r38_settings_card.py](../../tests/test_s2_r38_settings_card.py) | 2 |
| [test_s2_r39_r42_ui.py](../../tests/test_s2_r39_r42_ui.py) | 4 |
| [test_session_host.py](../../tests/test_session_host.py) | 10 |
| [test_sidebar_dock.py](../../tests/test_sidebar_dock.py) | 8 |
| [test_split_persist.py](../../tests/test_split_persist.py) | 8 |
| [test_startup_perf.py](../../tests/test_startup_perf.py) | 8 |
| [test_workspace.py](../../tests/test_workspace.py) | 62 |

### M3 串口与网络

绑定、资源清理、可见连接状态、读时间和参数变更。涉及 BLE、RTT 及终端的分支在 M4、M8 再验。

| 原版测试文件 | 收集数 |
| --- | ---: |
| [test_connection_presets.py](../../tests/test_connection_presets.py) | 10 |
| [test_io_stats.py](../../tests/test_io_stats.py) | 6 |
| [test_net_io_cleanup.py](../../tests/test_net_io_cleanup.py) | 13 |
| [test_s2_r29_r30.py](../../tests/test_s2_r29_r30.py) | 4 |
| [test_s2_r43_reconnect_policy.py](../../tests/test_s2_r43_reconnect_policy.py) | 7 |
| [test_serial_backend.py](../../tests/test_serial_backend.py) | 57 |
| [test_serial_timing.py](../../tests/test_serial_timing.py) | 44 |

### M4 终端与收发

对照显示、截断、选择范围、输入、换行规则、失败路径和高亮。引擎互斥在 M5、M6 补验。

| 原版测试文件 | 收集数 |
| --- | ---: |
| [test_ansi.py](../../tests/test_ansi.py) | 21 |
| [test_ansi_integration.py](../../tests/test_ansi_integration.py) | 36 |
| [test_b6_io_paths.py](../../tests/test_b6_io_paths.py) | 3 |
| [test_ctx_convert.py](../../tests/test_ctx_convert.py) | 7 |
| [test_keyword_groups.py](../../tests/test_keyword_groups.py) | 4 |
| [test_rx_text.py](../../tests/test_rx_text.py) | 4 |
| [test_s2_r47_rx_dispatch.py](../../tests/test_s2_r47_rx_dispatch.py) | 5 |
| [test_s2_r48_tx_plan.py](../../tests/test_s2_r48_tx_plan.py) | 2 |
| [test_s2_r51_r55_display_io.py](../../tests/test_s2_r51_r55_display_io.py) | 10 |
| [test_search_helper.py](../../tests/test_search_helper.py) | 14 |
| [test_view_format.py](../../tests/test_view_format.py) | 3 |
| [test_view_timestamp.py](../../tests/test_view_timestamp.py) | 3 |

### M5 协议与设备

覆盖帧组装、解析、设备定义、主从和计时。网关与真实设备另在 M8 联调。

| 原版测试文件 | 收集数 |
| --- | ---: |
| [test_device_resources.py](../../tests/test_device_resources.py) | 10 |
| [test_fc22_43.py](../../tests/test_fc22_43.py) | 7 |
| [test_frame_rules.py](../../tests/test_frame_rules.py) | 3 |
| [test_frame_stream.py](../../tests/test_frame_stream.py) | 19 |
| [test_modbus_dyn.py](../../tests/test_modbus_dyn.py) | 7 |
| [test_modbus_master.py](../../tests/test_modbus_master.py) | 76 |
| [test_modbus_scheduler.py](../../tests/test_modbus_scheduler.py) | 5 |
| [test_modbus_slave.py](../../tests/test_modbus_slave.py) | 40 |
| [test_modbus_timing.py](../../tests/test_modbus_timing.py) | 6 |
| [test_s2_r44_modbus_poll_plan.py](../../tests/test_s2_r44_modbus_poll_plan.py) | 5 |
| [test_s2_r49_modbus_feed.py](../../tests/test_s2_r49_modbus_feed.py) | 2 |

### M6 仿真与自动化

对照匹配和应答、触发器、变量、数据集、序列以及报告格式，使用替身验证外部动作。

| 原版测试文件 | 收集数 |
| --- | ---: |
| [test_auto_reply_norm.py](../../tests/test_auto_reply_norm.py) | 5 |
| [test_junit_report.py](../../tests/test_junit_report.py) | 10 |
| [test_match_mask.py](../../tests/test_match_mask.py) | 17 |
| [test_s2_r45_sequence_orchestration.py](../../tests/test_s2_r45_sequence_orchestration.py) | 3 |
| [test_s2_r46_auto_reply_gate.py](../../tests/test_s2_r46_auto_reply_gate.py) | 4 |
| [test_s2_r50_ar_post_hit.py](../../tests/test_s2_r50_ar_post_hit.py) | 1 |
| [test_seq_context.py](../../tests/test_seq_context.py) | 9 |
| [test_seq_report.py](../../tests/test_seq_report.py) | 4 |
| [test_sequence_dataset.py](../../tests/test_sequence_dataset.py) | 10 |
| [test_sequence_engine.py](../../tests/test_sequence_engine.py) | 7 |
| [test_trigger_safe.py](../../tests/test_trigger_safe.py) | 6 |
| [test_triggers.py](../../tests/test_triggers.py) | 35 |

### M7 工程与数据

核对文件、录制、可视化、统计和资源联动。含有外部动作的工程再次执行导入权限测试。

| 原版测试文件 | 收集数 |
| --- | ---: |
| [test_feature_pack.py](../../tests/test_feature_pack.py) | 10 |
| [test_pcap_export.py](../../tests/test_pcap_export.py) | 26 |
| [test_plot_dlog.py](../../tests/test_plot_dlog.py) | 3 |
| [test_plot_stats.py](../../tests/test_plot_stats.py) | 16 |
| [test_product_resources.py](../../tests/test_product_resources.py) | 8 |
| [test_project_model.py](../../tests/test_project_model.py) | 14 |
| [test_project_templates.py](../../tests/test_project_templates.py) | 7 |
| [test_project_wizard.py](../../tests/test_project_wizard.py) | 11 |
| [test_rec_replay.py](../../tests/test_rec_replay.py) | 5 |
| [test_recorder_link_snapshot.py](../../tests/test_recorder_link_snapshot.py) | 8 |

### M8 硬件和桥接

驱动替身覆盖异常与关闭竞态。文件传输还要从综合集提取，实机要求见验证计划。

| 原版测试文件 | 收集数 |
| --- | ---: |
| [test_ble_io.py](../../tests/test_ble_io.py) | 18 |
| [test_ble_ui.py](../../tests/test_ble_ui.py) | 24 |
| [test_ble_uuid.py](../../tests/test_ble_uuid.py) | 8 |
| [test_bridge.py](../../tests/test_bridge.py) | 29 |
| [test_modbus_gateway.py](../../tests/test_modbus_gateway.py) | 20 |
| [test_rtt_io.py](../../tests/test_rtt_io.py) | 78 |
| [test_rtt_ui.py](../../tests/test_rtt_ui.py) | 17 |

### M9 安装、更新与耐久

按平台复验。保留 Python 兼容部分的检查，打包和静态规则跟随对应实现。吞吐和回环从 M3 起反复执行。

| 原版测试文件 | 收集数 |
| --- | ---: |
| [test_diagnostics.py](../../tests/test_diagnostics.py) | 5 |
| [test_linux_installer.py](../../tests/test_linux_installer.py) | 10 |
| [test_local_loopback_soak.py](../../tests/test_local_loopback_soak.py) | 19 |
| [test_pack_scripts.py](../../tests/test_pack_scripts.py) | 1 |
| [test_silent_except_budget.py](../../tests/test_silent_except_budget.py) | 2 |
| [test_soak_throughput.py](../../tests/test_soak_throughput.py) | 16 |
| [test_update_manifest_integrity.py](../../tests/test_update_manifest_integrity.py) | 4 |
| [test_updater_linux.py](../../tests/test_updater_linux.py) | 8 |
| [test_updater_mac.py](../../tests/test_updater_mac.py) | 9 |
| [test_updater_win.py](../../tests/test_updater_win.py) | 14 |

### M2–M9 跨模块历史回归

不能依照文件名推断覆盖范围。M0 对每个测试按断言和交互路径分配阶段，涉及多个模块的用例在各阶段及集成时重复执行。

| 原版测试文件 | 收集数 |
| --- | ---: |
| [test_bugfix_hm.py](../../tests/test_bugfix_hm.py) | 4 |
| [test_p1_bugfix.py](../../tests/test_p1_bugfix.py) | 8 |
| [test_p1_extras.py](../../tests/test_p1_extras.py) | 3 |
| [test_p1_review10.py](../../tests/test_p1_review10.py) | 7 |
| [test_p1_review2.py](../../tests/test_p1_review2.py) | 5 |
| [test_p1_review3.py](../../tests/test_p1_review3.py) | 4 |
| [test_p1_review4.py](../../tests/test_p1_review4.py) | 3 |
| [test_p1_review5.py](../../tests/test_p1_review5.py) | 5 |
| [test_p1_review6.py](../../tests/test_p1_review6.py) | 7 |
| [test_p1_review7.py](../../tests/test_p1_review7.py) | 5 |
| [test_p1_review8.py](../../tests/test_p1_review8.py) | 11 |
| [test_p1_review9.py](../../tests/test_p1_review9.py) | 20 |
| [test_p1_review_fixes.py](../../tests/test_p1_review_fixes.py) | 5 |
| [test_r2_review.py](../../tests/test_r2_review.py) | 32 |
| [test_review_fixes.py](../../tests/test_review_fixes.py) | 45 |
| [test_s15_followups.py](../../tests/test_s15_followups.py) | 33 |
| [test_s1_s5_slice.py](../../tests/test_s1_s5_slice.py) | 12 |
| [test_s2_r14_r16.py](../../tests/test_s2_r14_r16.py) | 5 |
| [test_s2_r17_r18.py](../../tests/test_s2_r17_r18.py) | 5 |
| [test_s2_r19_r21.py](../../tests/test_s2_r19_r21.py) | 3 |
| [test_s2_r22_r23.py](../../tests/test_s2_r22_r23.py) | 4 |
| [test_s2_r26_r28.py](../../tests/test_s2_r26_r28.py) | 3 |
| [test_s4_s5_next.py](../../tests/test_s4_s5_next.py) | 10 |
| [test_script.py](../../tests/test_script.py) | 463 |
