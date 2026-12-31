# Qt6 内部候选包

本目录仅用于本机内部演练。构建脚本不上传、不签名，不修改正式版的安装标识、更新清单和用户配置。每次指定一个尚不存在的输出目录。只对可信的本机构建目录运行打包命令，过程中会启动其中的程序进行隐藏自检。

## 复测

先构建 Release 目标并通过对应平台的 CTest。使用生成该构建的 Python 3.11 或更高版本，在仓库根目录运行以下命令。

```sh
python -B native/packaging/candidate.py --build build/qt6 --out build/qt6-internal --revision 1
python -B native/packaging/candidate.py --verify build/qt6-internal/candidate.json
```

`--revision` 是大于零的内部演练序号。`--verify` 只检查与清单同目录的本地文件，包括平台、架构、容器头、长度与 SHA-256。清单需要单独可信，不能用未签名的本地清单证明文件来源。再次演练需选择新目录，已有输出会被拒绝。

| 平台 | 候选内容 | 本机构建依赖 |
| --- | --- | --- |
| Windows x64 | 独立标识的 Inno Setup EXE、Qt 插件、MSVC 运行库和内置 Python 适配器 | Inno Setup 6 或 7、Visual Studio x64 可再发行运行库、Qt 6 的 windeployqt、完整 CPython |
| macOS Apple Silicon | 独立标识的应用包与带 Applications 链接的 DMG | macdeployqt、Pillow、iconutil、hdiutil |
| Linux x86_64 | 含 Qt 库、插件和桌面菜单的用户级 .run | ldd、tar、sha256sum 和桌面系统依赖 |

Windows 仅收集当前 Python 中白名单内的依赖。清单记录实际版本，构建前应按仓库约束准备 pyserial、openpyxl、bleak、pylink-square、psutil、six。macOS 和 Linux 的 Python 兼容功能需要使用外部 Python 3.11+ 及相同依赖，可显式设置 `COMMTOOL_PYTHON`。RTT 和 BLE 还依赖平台驱动及设备授权，离线演练不操作真实设备。

## 验证范围

- `stage` 保存用于制包的实际文件树，`candidate.json` 和 `rehearsal.json` 仅在校验与演练全部通过后写出。CI 只保存这两个报告和测试截图。
- 临时目录中的旧安装为合成样本，包含八套设置、示例工程和脚本。演练覆盖旧清单、大小与摘要异常、错误平台和容器、截断文件、取消、模拟文件占用、替换失败恢复、升级和回退。回退前另存候选新增的日志、录制和设置，比较前后文件树摘要。临时样本随演练结束清除。
- 隐藏启动验证采用部署目录的副本，工作路径包含中文及空格。启动参数为 `--smoke --simulate-serial --local-simulation --profile 8`，只允许 Virtual 和 pySerial `loop://`，应用自行创建临时配置。自检与配置文件树比较分别进行。
- 脚本不执行安装器，不能据此判定真实覆盖安装、卸载、系统菜单、开发环境之外的启动或正式版配置兼容已经通过。平台签名、实机、最低系统版本和原版安装升级需分别验收。正式切换仍遵循 [验证方案](../../docs/qt6/VERIFICATION.md) 与 [发布规则](../../RELEASE.md)。
