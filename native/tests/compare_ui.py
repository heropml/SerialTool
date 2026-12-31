"""把原版和 Qt 6 的同名截图嵌入单个离线 HTML。

    python -B native/tests/compare_ui.py
    python -B native/tests/compare_ui.py --shots docs/qt6/reference-v2.0.0 --output build/compare-test
"""

from __future__ import annotations

import argparse
import base64
from collections import Counter
import json
from pathlib import Path
import struct


ROOT = Path(__file__).resolve().parents[2]
SCENES = {
    "工作区": {
        "terminal": "终端",
        "protocol": "协议",
        "simulation": "仿真",
        "automation": "自动化",
        "data": "数据",
        "bridge": "桥接",
    },
    "玻璃皮肤": {
        f"{skin}-{mode}": f"{name} · {label}"
        for skin, name in (("moonlight", "月白"), ("aurora", "极光"), ("pine", "松岚"), ("sunset", "落霞"))
        for mode, label in (("light", "浅色"), ("dark", "深色"))
    },
    "窄窗口": {
        "narrow-zh": "简体中文 · 松岚",
        "narrow-en": "英文 · 极光",
        "narrow-zh-tw": "繁體中文 · 经典",
    },
    "收发": {"virtual-dark": "Virtual 回环 · 经典暗色"},
}

LINKS = {
    f"{slug}-{state}": f"{title} · {label}"
    for slug, title in (("serial", "模拟串口"), ("tcp-server", "TCP 服务端"),
                        ("tcp-client", "TCP 客户端"), ("udp", "UDP"), ("multicast", "UDP 组播"))
    for state, label in (("idle", "未连接"), ("open", "已打开"))
    if not (slug == "multicast" and state == "open")
}


TERMINAL = {"view-hex": "HEX 收发", "view-dump": "转储", "view-num": "数值",
            "view-terminal": "逐键终端", "view-more": "接收选项"}
AUTOMATION = {"auto-reply": "自动应答", "sequence": "自动化序列", "script": "脚本控制台",
              "triggers": "触发告警", "trigger-editor": "编辑告警"}
SYSTEM = {"bridge-tool": "双向桥接", "xfer": "文件传输", "ble-scan": "BLE 扫描",
          "rtt-device": "RTT 器件", "about": "关于与检查更新"}
DATA = {"record": "录制回放", "rec-diff": "会话比较", "plot": "波形", "io-graph": "I/O Graph",
        "dashboard": "仪表盘", "structured": "结构化记录", "wizard": "新建工程"}
PROTOCOL = {"frame-builder": "帧构造器", "frame-parser": "帧解析", "toolbox": "进制与编码",
            "checksum": "校验计算", "modbus-master": "Modbus 主机", "modbus-slave": "Modbus 从机",
            "device": "设备寄存器", "scan": "Modbus 扫描"}


def image(path: Path) -> dict:
    """直接保留原图字节。读取 PNG 文件头以按同一比例对齐不同尺寸的截图。"""
    data = path.read_bytes()
    if len(data) < 33 or not data.startswith(b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR"):
        raise ValueError(f"PNG 文件头无效　{path}")
    width, height = struct.unpack_from(">II", data, 16)
    if not width or not height:
        raise ValueError(f"截图尺寸无效　{path}")
    return {
        "width": width,
        "height": height,
        "bytes": len(data),
        "src": "data:image/png;base64," + base64.b64encode(data).decode("ascii"),
    }


def difference(files: list[Path]) -> dict:
    """原尺寸比较 RGB。在指定 --metrics 时使用 Pillow 和 NumPy。"""
    import numpy as np
    from PIL import Image

    def rgb(path: Path):
        with Image.open(path) as frame:
            return np.asarray(frame.convert("RGB"), dtype=np.int16).reshape(-1, 3)

    delta = np.abs(rgb(files[0]) - rgb(files[1]))
    return {"pixels": len(delta), "changed": int((delta.max(axis=1) > 16).sum()),
            "total": int(delta.sum())}


EDITORS = {
    "cpreset_manage_btn": "连接预设", "kw_highlight": "关键字高亮", "multi_send": "多条发送",
    "snip_title": "发送模板库", "send_hist_btn": "发送历史", "search": "查找栏",
    "wizard-1": "工程向导 · 连接", "wizard-2": "工程向导 · 协议",
    "wizard-3": "工程向导 · 显示", "wizard-4": "工程向导 · 摘要",
}


def control_diff(files):
    """按状态和出现次数对照，忽略控件遍历顺序、位置与用户输入。"""
    def signature(item):
        return (item["kind"], item.get("text", "").strip().replace("&", ""), item["enabled"],
                item.get("checked"), item.get("readonly"), item.get("editable"), tuple(item.get("options", [])))

    def describe(items):
        labels = []
        for (kind, name, enabled, checked, readonly, editable, options), count in items.items():
            label = name or {"button": "无文字按钮", "combo": "空白下拉框", "edit": "输入框"}[kind]
            flags = ["可用" if enabled else "禁用"]
            if checked:
                flags.append("选中")
            if readonly:
                flags.append("只读")
            if editable:
                flags.append("可编辑")
            if options:
                flags.append("选项 " + " / ".join(options))
            labels.append(f"{label}（{'、'.join(flags)}）" + (f" × {count}" if count > 1 else ""))
        return "、".join(labels) or "无"

    old, new = [Counter(map(signature, json.loads(Path(str(f) + ".json").read_text(encoding="utf-8"))))
                for f in files]
    if old == new:
        return {"changed": False, "text": f"{sum(new.values())} 个可见控件的状态清单一致"}
    return {"changed": True, "text": f"原版　{describe(old - new)}　→　Qt 6　{describe(new - old)}"}


def scene_groups(links: Path | None):
    """按采样目录选择已启用的里程碑，生成和计数共用一份清单。"""
    groups = dict(SCENES)
    if links:
        groups["M3 连接"] = LINKS
        if (links / "view-hex.png").is_file():
            groups["M4 终端"] = TERMINAL
        if (links / "frame-builder.png").is_file():
            groups["M5 协议"] = PROTOCOL
        if (links / "triggers.png").is_file():
            groups["M6 仿真与自动化"] = AUTOMATION
        if (links / "record.png").is_file():
            groups["M7 数据与工程"] = DATA
        if (links / "bridge-tool.png").is_file():
            groups["M8–M9 连接与应用"] = SYSTEM
        if (links / "wizard-4.png").is_file():
            groups["编辑器和向导"] = EDITORS
    return groups


def report(reference: Path, shots: Path, metrics: bool = False, links: Path | None = None,
           controls: bool = False) -> str:
    """检查全部场景后生成报告，避免遗漏截图时写出不完整的对照页。"""
    scenes = []
    missing = []
    groups = scene_groups(links)
    for group, names in groups.items():
        for key, title in names.items():
            source = reference if group in SCENES else links
            files = [folder / f"{key}.png" for folder in (source, shots)]
            if key in PROTOCOL and (shots / f"active-{key}.png").is_file():
                files[1] = shots / f"active-{key}.png"
            absent = [str(path) for path in files if not path.is_file()]
            if absent:
                missing.extend(absent)
                continue
            scene = {
                "group": group, "key": key, "title": title,
                "original": image(files[0]), "native": image(files[1]),
            }
            if metrics:
                if any(scene["original"][k] != scene["native"][k] for k in ("width", "height")):
                    raise ValueError(f"{key} 在两版中的尺寸不同，无法逐像素计算")
                scene["metrics"] = difference(files)
            if controls:
                scene["controls"] = control_diff(files)
            scenes.append(scene)
    if missing:
        raise ValueError("缺少以下截图\n" + "\n".join(missing))
    if metrics:
        rows = [scene["metrics"] for scene in scenes]
        pixels = sum(row["pixels"] for row in rows)
        print(f"RGB MAE {sum(row['total'] for row in rows) / (pixels * 3):.4f}/255, "
              f"max channel delta > 16: {sum(row['changed'] for row in rows) / pixels:.3%}")
    if controls:
        print("Control differences:", ", ".join(s["key"] for s in scenes if s["controls"]["changed"]) or "none")
    payload = json.dumps(scenes, ensure_ascii=False, separators=(",", ":")).replace("<", "\\u003c")
    return HTML.replace("__SCENES__", payload)


HTML = """<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>CommTool · 界面对照</title>
<style>
* { box-sizing: border-box }
:root { color-scheme: dark; --muted:#a6b4c3; --line:#34404e; --mint:#7ce2c6; --blue:#91bbff }
body { margin:0; background:#121820; color:#edf4fb; font:14px/1.5 "Segoe UI","Microsoft YaHei",sans-serif }
main { max-width:1660px; margin:auto; padding:18px 24px }
header, nav, footer, .controls, .identity { display:flex; align-items:center; gap:10px; flex-wrap:wrap }
header, footer { justify-content:space-between }
h1 { margin:0; font-size:18px; font-weight:600; letter-spacing:.02em }
.mark { width:21px; height:20px; border:2px solid var(--mint); border-radius:5px;
        background:linear-gradient(90deg,transparent 44%,var(--mint) 44% 56%,transparent 56%) }
.meta, output { color:var(--muted); font-size:13px; font-variant-numeric:tabular-nums }
button,select { border:1px solid var(--line); border-radius:6px; background:#202a36;
                padding:0 12px; height:34px; color:inherit; font:inherit; cursor:pointer }
button:hover,select:hover { background:#2d3b4a }
button[aria-pressed=true] { border-color:var(--mint); color:var(--mint) }
button:focus-visible,select:focus-visible,.frame:focus-within { outline:2px solid var(--blue); outline-offset:3px }
select { width:223px }
nav button { font-size:20px; line-height:1 }
nav output { min-width:53px; text-align:center }
.viewer { margin:16px 0 12px; overflow:auto; padding:5px }
.frame { position:relative; margin:auto; overflow:hidden; aspect-ratio:var(--ratio);
         width:min(100%,var(--width),calc((100vh - 198px) * var(--ratio))); --split:50% }
.viewer.zoom .frame { width:var(--width) }
.layer { position:absolute; inset:0; background:repeating-linear-gradient(135deg,#23303b 0 6px,#31414e 6px 12px) }
.original { clip-path:inset(0 calc(100% - var(--split)) 0 0) }
img { display:block; height:auto; user-select:none; pointer-events:none }
.divider { position:absolute; left:var(--split); top:0; bottom:0; transform:translateX(-1px);
           width:2px; background:white; box-shadow:0 0 0 1px #19223066,0 0 8px #0007; pointer-events:none }
.divider::after { content:"‹  ›"; display:grid; place-items:center; width:32px; height:32px;
                  border:2px solid white; border-radius:50%; font:20px/1 sans-serif; color:white;
                  position:absolute; left:1px; top:50%; transform:translate(-50%,-50%);
                  background:#152535; box-shadow:0 2px 10px #0005; white-space:pre }
.frame input { position:absolute; inset:0; width:100%; height:100%; margin:0; opacity:0;
               cursor:ew-resize; appearance:none; touch-action:pan-y }
.frame input::-webkit-slider-thumb { appearance:none; width:2px; height:100% }
.frame input::-moz-range-thumb { width:2px; height:100%; border:0 }
.readout { display:flex; justify-content:space-between; align-items:center; gap:8px; flex-wrap:wrap }
.readout span { display:flex; align-items:center; gap:8px }
.readout strong { font-weight:600 }
.left { color:var(--mint) }
.right { color:var(--blue) }
#delta.mismatch, #states.mismatch { color:#ffcb89 }
footer { border-top:1px solid var(--line); margin-top:12px; padding-top:12px }
.controls { gap:6px }
@media (max-width:820px) {
  main { padding:12px }
  header,footer { gap:12px }
  nav { gap:5px }
  select { width:min(54vw,223px) }
  .readout { flex-direction:column; align-items:flex-start }
  .readout>output { order:3 }
  .frame { width:min(100%,var(--width)) }
}
@media (max-height:490px) { .frame { width:min(100%,var(--width)) } }
</style>
</head>
<body>
<main>
  <header>
    <div class="identity"><span class="mark" aria-hidden="true"></span><h1>CommTool · 界面对照</h1></div>
    <nav aria-label="截图场景">
      <output id="counter"></output>
      <button id="prev" aria-label="上一场景">‹</button>
      <select id="scene" aria-label="选择场景"></select>
      <button id="next" aria-label="下一场景">›</button>
    </nav>
    <button id="zoom" aria-pressed="false">原始尺寸</button>
  </header>
  <div class="viewer" id="viewer">
    <div class="frame" id="frame">
      <div class="layer"><img id="new" alt="Qt 6 截图"></div>
      <div class="layer original"><img id="old" alt="原版截图"></div>
      <div class="divider" id="divider"></div>
      <input id="split" type="range" min="0" max="100" value="50" aria-label="左侧原版所占百分比">
    </div>
  </div>
  <div class="readout" aria-live="polite">
    <span><strong class="left">原版 v2.0.0</strong><output id="before"></output></span>
    <output id="delta"></output>
    <span><strong class="right">Qt 6</strong><output id="after"></output></span>
  </div>
  <output id="states" aria-live="polite"></output>
  <footer>
    <span class="meta">拖动分隔线或使用方向键。左侧为原版，右侧为 Qt 6。差值按新版减原版计算。</span>
    <div class="controls">
      <button data-split="100">仅原版</button>
      <button data-split="50">居中</button>
      <button data-split="0">仅 Qt 6</button>
    </div>
  </footer>
</main>
<script>
const scenes = __SCENES__;
const el = id => document.getElementById(id);
const select = el('scene'), frame = el('frame'), slider = el('split');
let group;
scenes.forEach((scene, index) => {
  if (!group || group.label !== scene.group) {
    group = document.createElement('optgroup');
    group.label = scene.group;
    select.append(group);
  }
  group.append(new Option((scene.controls?.changed ? '△ ' : '') + scene.title, index));
});
const size = n => (n / 1024).toFixed(1) + ' KiB';
const describe = image => image.width + ' × ' + image.height + ' px · ' + size(image.bytes);
const signed = n => (n > 0 ? '+' : '') + n;
function show(index) {
  index = (index + scenes.length) % scenes.length;
  select.selectedIndex = index;
  const {original: a, native: b, title, metrics} = scenes[index];
  const width = Math.max(a.width, b.width), height = Math.max(a.height, b.height);
  frame.style.setProperty('--width', width + 'px');
  frame.style.setProperty('--ratio', width / height);
  for (const [id, image] of [['old', a], ['new', b]]) {
    el(id).style.width = (100 * image.width / width) + '%';
    el(id).src = image.src;
  }
  document.title = title + ' · CommTool 界面对照';
  el('counter').textContent = (index + 1) + ' / ' + scenes.length;
  el('states').textContent = scenes[index].controls?.text || '';
  el('states').classList.toggle('mismatch', Boolean(scenes[index].controls?.changed));
  el('before').textContent = describe(a);
  el('after').textContent = describe(b);
  const dw = b.width - a.width, dh = b.height - a.height, diff = b.bytes - a.bytes;
  el('delta').classList.toggle('mismatch', Boolean(dw || dh));
  el('delta').textContent = metrics
      ? '尺寸相同 · 通道差值超过 16 的像素占 ' + (100 * metrics.changed / metrics.pixels).toFixed(2) + '%'
      : (dw || dh ? '宽 ' + signed(dw) + ' px，高 ' + signed(dh) + ' px' : '尺寸相同')
        + ' · 文件大小差 ' + signed(diff) + ' B';
  el('viewer').scrollTo(0, 0);
}
function split(value) {
  slider.value = value;
  frame.style.setProperty('--split', value + '%');
  el('divider').hidden = +value === 0 || +value === 100;
}
select.onchange = () => show(select.selectedIndex);
el('prev').onclick = () => show(select.selectedIndex - 1);
el('next').onclick = () => show(select.selectedIndex + 1);
el('zoom').onclick = () => {
  const zoom = el('viewer').classList.toggle('zoom');
  el('zoom').setAttribute('aria-pressed', zoom);
  el('zoom').textContent = zoom ? '适应窗口' : '原始尺寸';
};
slider.oninput = () => split(slider.value);
document.querySelectorAll('[data-split]').forEach(button => {
  button.onclick = () => split(button.dataset.split);
});
const initial = location.hash.substring(1) || 'record';
show(Math.max(0, scenes.findIndex(scene => scene.key === initial)));
</script>
</body>
</html>
"""


def main() -> None:
    parser = argparse.ArgumentParser(description="生成 CommTool 界面的离线截图对照页")
    parser.add_argument("--reference", type=Path, default=ROOT / "docs/qt6/reference-v2.0.0", help="原版截图目录")
    parser.add_argument("--shots", type=Path, default=ROOT / "build/shots", help="Qt 6 截图目录")
    parser.add_argument("--output", type=Path, default=ROOT / "build/compare", help="输出目录或 .html 文件")
    parser.add_argument("--metrics", action="store_true", help="比较同尺寸截图的 RGB 差值，需要 Pillow 和 NumPy")
    parser.add_argument("--links", type=Path, help="增加原版连接、终端与协议窗口对照")
    parser.add_argument("--controls", action="store_true", help="对照同名 .png.json 的可见控件状态，△ 表示有差异")
    args = parser.parse_args()
    target = args.output if args.output.suffix.lower() == ".html" else args.output / "index.html"
    try:
        html = report(args.reference, args.shots, args.metrics, args.links, args.controls)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(html, encoding="utf-8")
    except (OSError, ValueError) as error:
        parser.error(str(error))
    count = sum(map(len, scene_groups(args.links).values()))
    print(f"{count} scenes -> {target.resolve()}")


if __name__ == "__main__":
    main()
