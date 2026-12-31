"""Assemble a movable runtime. Do not resolve libraries from the user's environment."""
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

CHECK = """
import sys, pathlib, json, importlib.metadata as m
import ctypes, ssl, serial, openpyxl, bleak, pylink, psutil, certifi
root = pathlib.Path(sys.executable).resolve().parent
if root.name == 'bin':
    root = root.parent
for mod in (ctypes, ssl, serial, openpyxl, bleak, pylink, psutil, certifi):
    if not pathlib.Path(mod.__file__).resolve().is_relative_to(root):
        raise RuntimeError('external dependency: ' + mod.__name__)
for pin in pathlib.Path(sys.argv[1]).read_text(encoding='utf8').splitlines():
    if '==' in pin and not pin.startswith('#'):
        name, version = pin.strip().split('==')
        if m.version(name) != version:
            raise RuntimeError(name + ' expected ' + version)
with serial.serial_for_url('loop://', timeout=1) as port:
    port.write(b'RUNTIME')
    if port.read(7) != b'RUNTIME':
        raise RuntimeError('loopback')
print(json.dumps(dict(python=sys.version.split()[0],packages={d.name:d.version for d in m.distributions()})))
"""
PINS = Path(__file__).resolve().parents[2] / "constraints-runtime.txt"


def check(runtime):
    interpreter = runtime / ("python.exe" if (runtime / "python.exe").is_file() else "bin/python3")
    return json.loads(subprocess.check_output(
        [interpreter, "-I", "-B", "-X", "utf8", "-c", CHECK, PINS], text=True, timeout=60))


def unix_runtime(parent):
    """Install a standalone build for the actual OS/CPU. Never bundle a symlinked system venv."""
    runtime = parent / "runtime"
    with tempfile.TemporaryDirectory() as temporary:
        work = Path(temporary)
        subprocess.run(["uv", "python", "install", "3.12", "--no-bin", "--install-dir", work],
                       check=True)
        candidates = [p for p in work.glob("cpython-3.12.*") if (p / "bin/python3").is_file()]
        if len(candidates) != 1:
            raise RuntimeError("Expected one managed CPython build")
        shutil.copytree(candidates[0], runtime, symlinks=True,
                        ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "*.a", "*.pyo"))
    interpreter = runtime / "bin/python3"
    subprocess.run(["uv", "pip", "install", "--python", interpreter, "--target",
                    runtime / "lib/python3.12/site-packages", "--link-mode", "copy",
                    "--only-binary", ":all:", "-r", PINS], check=True)
    for p in runtime.rglob("*"):
        if p.is_symlink() and (p.readlink().is_absolute() or not p.resolve().is_relative_to(runtime.resolve())):
            raise ValueError("Non-relocatable runtime link " + p.name)
        if p.name == "direct_url.json" or p.suffix == ".pyc":
            p.unlink()
    return check(runtime)
