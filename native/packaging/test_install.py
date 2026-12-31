"""Exercise the packaged installer on a fresh, disposable hosted runner only."""
import json
import os
from pathlib import Path
import sys
import tempfile

from candidate import APP, SYSTEM, command, smoke, verify, package_name, source_version


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def seed(app):
    require(not app.exists() and not app.is_symlink(), "Expected a clean runner")
    old = app / "config/settings.ini"
    old.parent.mkdir(parents=True)
    old.write_bytes(b"[General]\nslot=1\n")
    return old


def install(package, stage):
    if SYSTEM == "Darwin":
        mount = stage / "volume"
        mount.mkdir()
        command("hdiutil", "attach", "-readonly", "-nobrowse", "-mountpoint", mount, package)
        try:
            app = stage / "CommTool.app"
            command("ditto", mount / app.name, app)
        finally:
            command("hdiutil", "detach", mount)
        command("codesign", "--verify", "--strict", "--deep", app)
        smoke(stage)
        return

    if SYSTEM == "Windows":
        old = seed(stage / APP)
        command(package, "/VERYSILENT", "/NORESTART", "/SP-", "/NOICONS", "/CURRENTUSER",
                "/SUPPRESSMSGBOXES", "/DIR=" + str(stage / APP), timeout=180)
        smoke(stage)
    else:
        import pwd
        home = Path(pwd.getpwuid(os.getuid()).pw_dir)
        require(home == Path.home() and not os.getenv("XDG_DATA_HOME"), "Expected standard runner paths")
        base = home / ".local/opt"
        app = base / APP
        cli = home / ".local/bin" / APP
        desktop = home / ".local/share/applications/commtool.desktop"
        for path in (app.with_suffix(".previous"), cli, desktop):
            require(not path.exists() and not path.is_symlink(), "Unexpected prior installation")
        old = seed(app)
        (app / "_internal").mkdir()
        (app / APP).write_bytes(b"#!/bin/sh\nexit 17\n")
        (app / APP).chmod(0o700)
        command("sh", package)
        smoke(base)
        require(cli.is_symlink() and desktop.is_file(), "Missing desktop or CLI entry")
        env = {k: v for k, v in os.environ.items() if k in ("HOME", "LANG", "USER")}
        env.update(PATH="/usr/bin:/bin", QT_QPA_PLATFORM="offscreen")
        command(cli, "--simulate-serial", "--smoke", env=env, timeout=45)
        command("sh", package, "--rollback")
        require((app / APP).read_bytes() == b"#!/bin/sh\nexit 17\n", "Rollback failed")
        command("sh", package)
    require(old.read_bytes() == b"[General]\nslot=1\n", "Installer changed legacy settings")
    if SYSTEM == "Linux":
        command("sh", app / "uninstall.sh")
        require(not app.exists() and not cli.is_symlink() and not desktop.exists(), "Uninstall failed")
        require(any(base.glob("CommTool.uninstalled.*/config/settings.ini")), "Missing backup")


if __name__ == "__main__":
    require(os.getenv("GITHUB_ACTIONS") == "true" and os.getenv("VALIDATION_RUNNER") == "github-hosted"
            and os.getenv("GITHUB_EVENT_NAME") == "push"
            and os.getenv("GITHUB_REF", "").startswith("refs/heads/preflight/qt6-"),
            "Requires a disposable validation runner")
    folder = Path(sys.argv[1]).resolve(strict=True)
    record = json.loads((folder / "candidate.json").read_text("utf8"))
    package = folder / record["filename"]
    require(package.name == package_name(source_version()) and package.parent == folder and not package.is_symlink() and record["commit"] == os.environ["GITHUB_SHA"]
            and not record["dirty"], "Unexpected package source")
    verify(package, record)
    with tempfile.TemporaryDirectory(dir=os.environ["RUNNER_TEMP"]) as temp:
        install(package, Path(temp))
    report = folder / "rehearsal.json"
    checks = json.loads(report.read_text("utf8"))
    checks["sha256"] = record["sha256"]
    checks["installerExecuted"] = SYSTEM != "Darwin"
    checks["passed"].append("installed-smoke")
    report.write_text(json.dumps(checks, indent=2) + "\n", "utf8")
    print("Installed application passed simulated loopback", SYSTEM)
