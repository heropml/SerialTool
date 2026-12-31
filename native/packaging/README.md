# CommTool Qt 6 本地打包与隔离验证

在各自原生平台从同一提交构建 Release，先按 [构建说明](../../README.md) 执行 CTest。使用 Python 3.12，Windows 需要 MSVC x64 运行库及 Inno Setup，macOS 使用 Apple Silicon、Xcode 和 hdiutil，Linux 使用 x86_64、Qt 桌面依赖、tar、flock 和 sha256sum。

```sh
python -m pip install -r constraints-runtime.txt Pillow uv==0.12.17
python -B scripts/test_release.py
python -B native/packaging/candidate.py --build build/qt6 --out build/candidate --revision 1
python -B native/packaging/candidate.py --verify build/candidate/candidate.json
```

输出目录必须不存在。Windows 复制独立解释器和依赖，macOS 与 Linux 构建时通过 uv 获取可重定位 CPython 和对应平台 wheel，运行时无需用户安装 Python。安装包不含用户配置和发布令牌。应用在隔离目录以模拟串口自检，加载安装包内的依赖，检查取消、失败恢复和回退。报告中的模拟目录演练不能代替真实桌面安装验收。

推送独立验证分支时，GitHub 托管的临时机器会额外验证安装后的程序。Windows 运行安装向导的静默模式，macOS 挂载 DMG 并复制应用，Linux 演练升级、回退、重装与卸载。三端都要在模拟模式执行回环。正式发布需要三份带有对应包摘要的 installed-smoke 记录。勿在已有安装的日常机器运行 test_install.py。

将三个平台的安装包、candidate.json 和 rehearsal.json 分别放入 build/artifacts 下的 Windows、Darwin、Linux 目录。运行 `python -B scripts/release.py --input build/artifacts --out build/review` 仅生成本地草稿。后续步骤见 [正式发版指南](../../RELEASE.md)。
