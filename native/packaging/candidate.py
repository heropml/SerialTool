#!/usr/bin/env python3
"""在本机创建隔离的 Qt6 内部候选，校验后用临时副本演练升级及回退。"""
from __future__ import annotations

import argparse
from hashlib import sha256
from importlib import metadata
import json
import os
from pathlib import Path
import platform
import plistlib
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile
import runtime_bundle

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
SYSTEM = platform.system()
ARCH = platform.machine().lower().replace("amd64", "x86_64")
CHANNEL = "commtool-qt6-internal"
APP = "CommTool"
MARKER = ".commtool-managed"
SUFFIX = {"Windows": ".exe", "Linux": ".run", "Darwin": ".dmg"}[SYSTEM]
SMOKE = ["--smoke", "--simulate-serial", "--local-simulation", "--profile", "8"]


def command(*args, **kwargs):
    """只运行本地编译、部署或隔离诊断命令。"""
    return subprocess.run([str(arg) for arg in args], check=True, **kwargs)


def checksum(path):
    with path.open("rb") as stream:
        import hashlib
        return hashlib.file_digest(stream, "sha256").hexdigest()


def snapshot(folder):
    """顺序和文件名也纳入摘要，框架内的符号链接只记录目标。"""
    digest = sha256()
    for path in sorted(folder.rglob("*")):
        if path.is_symlink():
            part = "link=" + os.readlink(path)
        elif path.is_file():
            part = checksum(path)
        else:
            continue
        digest.update(path.relative_to(folder).as_posix().encode("utf-8") + b"\0" + part.encode() + b"\n")
    return digest.hexdigest()


def source_version():
    catalog = HERE.parent / "resources/catalog.json"
    version = json.loads(catalog.read_text(encoding="utf-8"))["version"]
    if not re.fullmatch(r"\d+\.\d+\.\d+", version):
        raise ValueError("catalog.json 版本号无效")
    return version


def find_qt(build):
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    line = re.search(r"^Qt6_DIR:[^=]+=(.+)$", cache, re.M)
    if not line:
        raise ValueError("CMakeCache.txt 未记录 Qt6_DIR")
    return Path(line[1].strip()).resolve().parents[2]


def compiler():
    installed = shutil.which("iscc")
    if installed:
        return Path(installed)
    for folder in ("ProgramFiles(x86)", "ProgramFiles", "LOCALAPPDATA"):
        for version in (7, 6):
            for prefix in ("", "Programs"):
                path = Path(os.environ.get(folder, "")) / prefix / f"Inno Setup {version}" / "ISCC.exe"
                if path.is_file():
                    return path
    raise FileNotFoundError("需要本地 Inno Setup 6 或 7")


def copy_runtime(payload):
    """收集 Windows CPython 自带文件和指定兼容包，不复制用户站点及其余依赖。"""
    source = Path(sys.base_prefix)
    runtime = payload / "runtime"
    libraries = runtime / "DLLs"
    packages = runtime / "Lib/site-packages"
    libraries.mkdir(parents=True)
    packages.mkdir(parents=True)
    python = "python%d%d" % sys.version_info[:2]
    for filename in ("python.exe", "python3.dll", python + ".dll", "LICENSE.txt"):
        shutil.copy2(source / filename, runtime)
    for path in (source / "DLLs").iterdir():
        if path.suffix.lower() in (".dll", ".pyd") and not path.name.startswith(("_tk", "tcl", "tk", "_test")):
            shutil.copy2(path, libraries)
    stdlib = source / "Lib"
    with zipfile.ZipFile(runtime / (python + ".zip"), "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for directory, dirs, files in os.walk(stdlib):
            dirs[:] = [name for name in dirs if name not in {
                "test", "tests", "site-packages", "__pycache__", "idlelib", "tkinter", "turtledemo",
                "ensurepip", "venv", "lib2to3",
            }]
            for name in files:
                if name.endswith(".py") and name not in {"sitecustomize.py", "usercustomize.py"}:
                    path = Path(directory) / name
                    archive.write(path, path.relative_to(stdlib))
    (runtime / (python + "._pth")).write_text(
        f"{python}.zip\nDLLs\n.\nLib/site-packages\n", encoding="ascii")
    include = {"pyserial", "openpyxl", "et-xmlfile", "certifi", "six", "psutil", "pylink-square",
               "bleak", "typing-extensions", "winrt-runtime", "bleak-winrt"}
    versions = {}
    for dist in metadata.distributions():
        normalized = re.sub(r"[-_.]+", "-", dist.name.lower())
        if normalized not in include and not normalized.startswith("winrt-windows-"):
            continue
        versions[dist.name] = dist.version
        root = Path(dist.locate_file("")).resolve()
        for entry in dist.files or ():
            if (entry.is_absolute() or ".." in entry.parts or "__pycache__" in entry.parts
                    or entry.name in {"direct_url.json", "RECORD"} or entry.suffix in {".pyc", ".pth"}):
                continue
            original = Path(dist.locate_file(entry)).resolve()
            if not original.is_file() or not original.is_relative_to(root):
                continue
            dest = packages / entry
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(original, dest)
    command(runtime / "python.exe", "-I", "-B", "-c", "import serial,openpyxl,ssl,json,ctypes")
    return {"python": sys.version.split()[0], "packages": versions}


def copy_resources(folder):
    for name in ("使用说明.md", "使用說明.md", "USAGE.md", "icon_preview.png"):
        shutil.copy2(ROOT / "docs" / name, folder / name)
    shutil.copy2(ROOT / "LICENSE", folder / "LICENSE.txt")
    for item in (ROOT / "examples").iterdir():
        if item.suffix in {".ctproj", ".md", ".csv"} and item.is_file():
            (folder / "examples").mkdir(exist_ok=True)
            shutil.copy2(item, folder / "examples" / item.name)


def windows(exe, qt, stage, artifact, version):
    payload = stage / APP
    payload.mkdir()
    shutil.copy2(exe, payload)
    command(qt / "bin/windeployqt.exe", "--release", "--no-translations", "--no-opengl-sw",
            "--include-plugins", "qoffscreen", "--no-compiler-runtime", payload / exe.name)
    redist = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Microsoft Visual Studio"
    paths = sorted(redist.glob("*/*/VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT"))
    if os.getenv("VCToolsRedistDir"):
        paths += list(Path(os.environ["VCToolsRedistDir"]).glob("x64/Microsoft.VC*.CRT"))
    if not paths:
        raise FileNotFoundError("需要 Visual Studio x64 可再发行运行库")
    for dll in paths[-1].glob("*.dll"):
        shutil.copy2(dll, payload)
    copy_resources(payload)
    copy_runtime(payload)
    runtime = runtime_bundle.check(payload / "runtime")
    (payload / MARKER).write_text(version, encoding="ascii")
    command(compiler(), "/Qp", f"/DVersion={version}", f"/DIcon={ROOT / 'assets/icon.ico'}",
            f"/DPayload={payload}", f"/DDest={artifact.parent}", f"/DArtifact={artifact.stem}",
            HERE / "candidate.iss")
    return runtime


def macos(bundle, qt, stage, artifact, version):
    payload = stage / bundle.name
    shutil.copytree(bundle, payload, symlinks=True)
    info = payload / "Contents/Info.plist"
    with info.open("rb") as source:
        plist = plistlib.load(source)
    plist.update(CFBundleIdentifier="com.heropml.commtool",
                 CFBundleName="CommTool", CFBundleVersion=version,
                 CFBundleShortVersionString=version, CFBundleIconFile="CommTool.icns",
                 NSBluetoothAlwaysUsageDescription="Connect to the selected BLE device.")
    with info.open("wb") as dest:
        plistlib.dump(plist, dest)
    resources = payload / "Contents/Resources"
    resources.mkdir(exist_ok=True)
    command(sys.executable, "-B", HERE / "make_icns.py", resources / "CommTool.icns")
    (resources / MARKER).write_text(version, encoding="ascii")
    copy_resources(resources)
    runtime = runtime_bundle.unix_runtime(resources)
    # 所有资源就位后再做本机临时签名，避免修改已签名的应用包。
    command(qt / "bin/macdeployqt", payload, "-codesign=-")
    command("codesign", "--verify", "--deep", "--strict", payload)
    (stage / "Applications").symlink_to("/Applications")
    command("hdiutil", "create", "-quiet", "-volname", "CommTool", "-srcfolder",
            stage, "-format", "UDZO", artifact)
    command("hdiutil", "verify", "-quiet", artifact)
    return runtime


def linux(exe, qt, stage, artifact, version):
    payload = stage / APP
    binary, libraries, plugins = payload / "bin", payload / "lib", payload / "plugins"
    binary.mkdir(parents=True)
    libraries.mkdir()
    shutil.copy2(exe, binary / APP)
    copy_resources(payload)
    runtime = runtime_bundle.unix_runtime(payload)
    shutil.copy2(ROOT / "assets/icon_preview.png", payload / "icon.png")
    for category in ("platforms", "imageformats", "iconengines", "platforminputcontexts",
                     "platformthemes", "xcbglintegrations", "tls", "networkinformation",
                     "wayland-decoration-client", "wayland-graphics-integration-client", "wayland-shell-integration"):
        source = qt / "plugins" / category
        if source.is_dir():
            shutil.copytree(source, plugins / category)
    env = {**os.environ, "LD_LIBRARY_PATH": str(qt / "lib")}
    for program in (binary / APP, *plugins.rglob("*.so")):
        result = command("ldd", program, env=env, text=True, stdout=subprocess.PIPE)
        for name in re.findall(r"^\s*(libQt6[^ ]+|libicu[^ ]+) => ", result.stdout, re.M):
            lib = qt / "lib" / name
            if lib.exists() and not (libraries / name).exists():
                shutil.copy2(lib, libraries / name)
    (binary / "qt.conf").write_text("[Paths]\nPrefix=..\nPlugins=plugins\n", encoding="utf-8")
    (payload / MARKER).write_text(version, encoding="ascii")
    launcher = payload / APP
    launcher.write_text(
        '#!/bin/sh\nset -eu\nbase=$(CDPATH= cd -- "$(dirname -- "$(readlink -f -- "$0")")" && pwd)\n'
        'export LD_LIBRARY_PATH="$base/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"\n'
        'export QT_PLUGIN_PATH="$base/plugins"\nexec "$base/bin/CommTool" "$@"\n', encoding="utf-8")
    launcher.chmod(0o755)
    with tempfile.TemporaryDirectory(dir=artifact.parent) as work:
        archive = Path(work) / "app.tar.gz"
        with tarfile.open(archive, "w:gz", compresslevel=5) as tar:
            tar.add(payload, arcname=APP)
        stub = (HERE / "linux-candidate.sh").read_bytes().replace(b"\r\n", b"\n").rstrip() + b"\n"
        with artifact.open("xb") as dest, archive.open("rb") as stream:
            dest.write(stub.replace(b"__PAYLOAD_DIGEST__", checksum(archive).encode("ascii")))
            shutil.copyfileobj(stream, dest)
        artifact.chmod(0o755)
    return runtime


def check_format(path):
    """先检查当前平台的容器结构，随后仍需核对受信任的清单摘要。"""
    with path.open("rb") as stream:
        if SYSTEM == "Windows":
            if stream.read(2) != b"MZ":
                return False
            stream.seek(60)
            stream.seek(int.from_bytes(stream.read(4), "little"))
            return stream.read(4) == b"PE\0\0"
        if SYSTEM == "Linux":
            raw = stream.read(65536)
            return raw.startswith(b"#!/bin/sh\n") and b"\n__COMMTOOL_PAYLOAD__\n\x1f\x8b" in raw
        if path.stat().st_size < 512:
            return False
        stream.seek(-512, os.SEEK_END)
        return stream.read(4) == b"koly"


def verify(path, manifest, minimum=0):
    """仅验证内部清单对应的本地文件，不从清单读取命令或下载地址。"""
    if manifest.get("channel") != CHANNEL or manifest.get("system") != SYSTEM or manifest.get("arch") != ARCH:
        raise ValueError("identity")
    if manifest["revision"] <= minimum:
        raise ValueError("stale")
    if path.name != manifest["filename"] or path.suffix != SUFFIX:
        raise ValueError("filename")
    if path.stat().st_size != manifest["size"]:
        raise ValueError("size")
    if not check_format(path):
        raise ValueError("format")
    if checksum(path) != manifest["sha256"]:
        raise ValueError("sha256")


def smoke(stage):
    """运行已知构建产物的隐藏窗口自检，禁用串口枚举和外部 Qt 插件目录。"""
    if SYSTEM == "Darwin":
        launch = stage / (APP + ".app") / "Contents/MacOS" / APP
        binary = launch
    elif SYSTEM == "Linux":
        launch = stage / APP / APP
        binary = stage / APP / "bin" / APP
    else:
        launch = binary = stage / APP / (APP + ".exe")
    executable = binary.read_bytes()
    if not any("Run a hidden Virtual".encode(codec) in executable for codec in ["ascii", "utf-16le"]):
        raise ValueError("请先构建包含 --smoke 的候选程序")
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(
        ("COMMTOOL_", "QT_", "QML", "PYTHON", "DYLD_", "LD_LIBRARY_PATH"))}
    env.update(COMMTOOL_TEST_NO_PORTS="1", COMMTOOL_SIMULATE_SERIAL="1",
               COMMTOOL_SIMULATE_HARDWARE="1", PYTHONNOUSERSITE="1", QT_FORCE_STDERR_LOGGING="1")
    if SYSTEM == "Windows":
        system = Path(os.environ["SystemRoot"])
        env["PATH"] = os.pathsep.join(str(folder) for folder in (system / "System32", system))
        if not any("runtime/python.exe".encode(codec) in executable for codec in ["ascii", "utf-16le"]):
            raise ValueError("需要包含内置 Python 检测的应用构建")
        env["QT_QPA_PLATFORM"] = "windows:fontengine=gdi"
    else:
        env["PATH"] = "/usr/bin:/bin"
        env["QT_QPA_PLATFORM"] = "offscreen" if SYSTEM == "Linux" else "cocoa"
    runtime = launch.parent / "runtime"
    if SYSTEM == "Darwin":
        runtime = launch.parent.parent / "Resources/runtime"
    runtime_bundle.check(runtime)
    command(launch, *SMOKE, env=env, cwd=stage, timeout=40)


def simulate(payload, artifact, manifest, workspace):
    """原安装用合成的目录和配置代替。候选程序及其运行库来自实际构建。"""
    installed = workspace / "中文 空格 环境"
    old = workspace / "prior"
    incoming = workspace / "incoming"
    data = workspace / "配置 样本"
    installed.mkdir()
    data.mkdir()
    (installed / "previous-build").write_text("synthetic v2.0.0", encoding="utf-8")
    for slot in range(1, 9):
        suffix = "" if slot == 1 else "-" + str(slot)
        (data / f"settings{suffix}.ini").write_text(
            "[General]\ntheme=moonlight\nrecent=demo.ctproj\nprofile=%d\n" % slot, encoding="utf-8")
    shutil.copy2(ROOT / "examples/fixed_header_demo.ctproj", data / "demo.ctproj")
    (data / "legacy.py").write_text("print('offline')\n", encoding="utf-8")
    before = snapshot(data)
    prior = snapshot(installed)
    backup = workspace / "pre-upgrade"
    shutil.copytree(data, backup)
    checks = []
    damaged = workspace / artifact.name
    for key, variant, reason in (
        ("stale", {"revision": 0}, "stale"), ("size", {"size": 1}, "size"),
        ("hash", {"sha256": "0" * 64}, "sha256"), ("platform", {"system": "other"}, "identity"),
        ("format", {"size": 1024}, "format"), ("interrupted", {}, "size"),
    ):
        path = artifact
        if key in ("format", "interrupted"):
            path = damaged
            if key == "format":
                damaged.write_bytes(b"?" * 1024)
            else:
                with artifact.open("rb") as source:
                    damaged.write_bytes(source.read(8192))
        try:
            verify(path, {**manifest, **variant})
        except ValueError as exc:
            if str(exc) != reason:
                raise
            checks.append(key)
        else:
            raise RuntimeError("未拒绝异常清单或载荷 " + key)

    def upgrade(cancel=False, busy=False):
        verify(artifact, manifest)
        if snapshot(incoming) != manifest["tree_sha256"]:
            raise ValueError("候选文件树已变更")
        if cancel:
            return
        installed.rename(old)
        try:
            if busy:
                raise PermissionError("模拟文件占用")
            incoming.rename(installed)
        except OSError:
            old.rename(installed)
            raise

    shutil.copytree(payload, incoming, symlinks=True)
    upgrade(cancel=True)
    if snapshot(installed) != prior or snapshot(data) != before:
        raise RuntimeError("取消时改动了原安装或配置")
    checks.append("cancel")
    try:
        upgrade(busy=True)
    except PermissionError:
        if snapshot(installed) != prior:
            raise RuntimeError("文件占用时未正确恢复")
        checks.append("busy")
    else:
        raise RuntimeError("预期的替换拒绝未触发")
    upgrade()
    if snapshot(data) != before:
        raise RuntimeError("升级时原始配置变化")
    smoke(installed)
    checks += ["staged-upgrade", "virtual", "loop://", "runtime"]
    # 保留候选阶段新增的文件和配置副本，回退仅作用于隔离目录。
    (data / "candidate.log").write_text("test log\n", encoding="utf-8")
    (data / "capture.jsonl").write_text('{"rx":"PING"}\n', encoding="utf-8")
    (data / "settings-8.ini").write_text("[General]\ntheme=aurora\n", encoding="utf-8")
    candidate_data = snapshot(data)
    data.rename(workspace / "candidate-data")
    installed.rename(workspace / "candidate-files")
    old.rename(installed)
    shutil.copytree(backup, data)
    if snapshot(installed) != prior or snapshot(data) != before or snapshot(workspace / "candidate-data") != candidate_data:
        raise RuntimeError("回退后文件不一致")
    checks += ["eight-profiles", "preserved-new-files", "rollback"]
    return checks


def package_name(version):
    return {"Windows": f"CommTool_Setup_v{version}.exe", "Darwin": f"CommTool_v{version}.dmg",
            "Linux": f"CommTool_Setup_v{version}_linux_x86_64.run"}[SYSTEM]


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    modes = cli.add_mutually_exclusive_group(required=True)
    modes.add_argument("--build", type=Path, help="本平台已通过回归的 Release 构建目录")
    modes.add_argument("--verify", type=Path, help="只检查已生成的本地 candidate.json，不执行文件")
    cli.add_argument("--out", type=Path, help="全新的隔离输出目录")
    cli.add_argument("--revision", type=int, default=1, help="内部正整数序号")
    args = cli.parse_args()
    if args.verify:
        manifest = json.loads(args.verify.read_text(encoding="utf-8"))
        filename = manifest["filename"]
        if filename != package_name(source_version()) or manifest["version"] != source_version():
            cli.error("无效的文件名")
        verify(args.verify.parent / filename, manifest)
        print("OK", manifest["sha256"])
        return
    if args.revision < 1 or not args.out:
        cli.error("必须提供全新 --out 和正数 --revision")
    build = args.build.resolve(strict=True)
    qt = find_qt(build)
    version = source_version()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    stage = out / "stage"
    stage.mkdir()
    name = APP + {"Windows": ".exe", "Linux": "", "Darwin": ".app"}[SYSTEM]
    executable = next((folder / name for folder in (build / "Release", build)
                       if (folder / name).exists()), None)
    if not executable:
        cli.error(f"未找到 {name}")
    artifact = out / package_name(version)
    deploy = {"Windows": windows, "Linux": linux, "Darwin": macos}[SYSTEM]
    runtime = deploy(executable, qt, stage, artifact, version)
    commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    dirty = bool(subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=no"], cwd=ROOT))
    manifest = dict(channel=CHANNEL, system=SYSTEM, arch=ARCH, version=version, revision=args.revision,
                    commit=commit, dirty=dirty,
                    filename=artifact.name, size=artifact.stat().st_size, sha256=checksum(artifact),
                    tree_sha256=snapshot(stage), runtime=runtime)
    verify(artifact, manifest)
    with tempfile.TemporaryDirectory(dir=out, prefix="rehearsal-") as work:
        checks = simulate(stage, artifact, manifest, Path(work))
    report = {"baseline": "synthetic-install-tree", "installerExecuted": False,
              "hardware": "simulated only", "passed": checks}
    (out / "rehearsal.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    (out / "candidate.json").write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    print(artifact, manifest["size"], manifest["sha256"], checks)


if __name__ == "__main__":
    main()
