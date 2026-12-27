# -*- coding: utf-8 -*-
"""主题 / 配色：文本角色标记、THEMES、chrome 派生、COLOR_* 常量。"""
import sys

from PyQt5.QtGui import QColor, QGuiApplication, QPalette, QTextFormat


# 数据区文本段角色标记 — 切主题时据此把历史文字重涂成新主题对应色（否则浅↔深切换看不见）
ROLE_PROP = QTextFormat.UserProperty + 1
ROLE_TS, ROLE_RX, ROLE_TX = 1, 2, 3

# ============== iOS 调色板 ==============
# ============== 主题：整体配色 ==============
# 每个主题指定 mode (light/dark) → 决定 chrome (侧边栏卡片/按钮/输入框等) 用哪套色板；
# bg/fg = 数据区背景 + 默认文字; tx = 发送(→)颜色; ts = 时间戳颜色
THEMES = {
    "default":     {"label": "Default",         "mode": "light", "bg": "#FAFAFC", "fg": "#1C1C1E", "tx": "#007AFF", "ts": "#6E6E73"},
    "mist": {
        "label": "Mist", "mode": "light",
        "bg": "#FFFFFF", "fg": "#29292E", "tx": "#6865AC", "ts": "#8C8C98",
        # 冷灰窗口、白色卡片与炭黑操作色，数据区保持纯白。
        "chrome": {
            "window_bg": "#F4F4F6", "card_bg": "#FFFFFF",
            "card_border": "1px solid #E4E4EA", "text_sec": "#787884",
            "separator": "#E4E4EA", "input_bg": "#F0F0F3",
            "input_focus_bg": "#FFFFFF", "ghost_bg": "#F0F0F3",
            "ghost_hover": "#E8E8ED", "ghost_pressed": "#DDDDE4",
            "combo_dropdown_bg": "#FFFFFF", "scrollbar": "#BDBDC7",
            "scrollbar_hover": "#9696A3", "accent": "#29292E",
            "accent_hover": "#414147", "accent_pressed": "#1E1E23",
            "title_btn_hover": "#E8E8ED", "title_combo_hover": "#EBEBF0",
        },
    },
    "dark":        {"label": "Dark",            "mode": "dark",  "bg": "#1E1E1E", "fg": "#D4D4D4", "tx": "#569CD6", "ts": "#808080"},
    "one_half_lt": {"label": "One Half Light",  "mode": "light", "bg": "#FAFAFA", "fg": "#383A42", "tx": "#0184BC", "ts": "#A0A1A7"},
    "one_half_dk": {"label": "One Half Dark",   "mode": "dark",  "bg": "#282C34", "fg": "#DCDFE4", "tx": "#61AFEF", "ts": "#5C6370"},
    "solar_lt":    {"label": "Solarized Light", "mode": "light", "bg": "#FDF6E3", "fg": "#586E75", "tx": "#268BD2", "ts": "#93A1A1"},
    "solar_dk":    {"label": "Solarized Dark",  "mode": "dark",  "bg": "#002B36", "fg": "#839496", "tx": "#268BD2", "ts": "#586E75"},
    "tango_dk":    {"label": "Tango Dark",      "mode": "dark",  "bg": "#2E3436", "fg": "#D3D7CF", "tx": "#729FCF", "ts": "#888A85"},
    "campbell":    {"label": "Campbell",        "mode": "dark",  "bg": "#0C0C0C", "fg": "#CCCCCC", "tx": "#3B78FF", "ts": "#767676"},
    "ubuntu":      {"label": "Ubuntu",          "mode": "dark",  "bg": "#300A24", "fg": "#EEEEEC", "tx": "#3465A4", "ts": "#888A85"},
}
THEME_DEFAULT = "default"

def _mix(c1: str, c2: str, ratio: float) -> str:
    """混色：c1 朝 c2 偏移 ratio (0~1)，返回 #RRGGBB"""
    h1, h2 = c1.lstrip("#"), c2.lstrip("#")
    r1, g1, b1 = int(h1[0:2], 16), int(h1[2:4], 16), int(h1[4:6], 16)
    r2, g2, b2 = int(h2[0:2], 16), int(h2[2:4], 16), int(h2[4:6], 16)
    r = round(r1 + (r2 - r1) * ratio)
    g = round(g1 + (g2 - g1) * ratio)
    b = round(b1 + (b2 - b1) * ratio)
    return f"#{r:02X}{g:02X}{b:02X}"


# 下拉框和配置只存四个稳定 ID。深色变体仅在当前窗口内解析，不改写共享的 THEMES。
APPEARANCES = ("system", "light", "dark")
# 在加入玻璃主题之前保存原来的十种配色及其顺序。
CLASSIC_THEMES = tuple(THEMES)
CLASSIC_APPEARANCES = ("original", "system")
GLASS_THEMES = {
    # 名称、主按钮、浅色终端底/字/发送、深色终端底/字/发送
    "moonlight": ("Moonlight", "#1267D6", "#FCFDFF", "#202633", "#095DBE", "#191D24", "#EDF2FB", "#83BDFF"),
    "aurora": ("Aurora", "#2859DD", "#FBFCFF", "#1D2141", "#4138BB", "#13182C", "#EDF1FF", "#8DBEFF"),
    "pine": ("Pine Mist", "#087463", "#FAFEFC", "#13342F", "#006C61", "#0F2424", "#E6F7F4", "#69E0C4"),
    "sunset": ("Sunset", "#BB3D47", "#FFFCFA", "#3B222D", "#AA2B49", "#271A26", "#FFF1ED", "#FFA78E"),
}
_VARIANTS = {
    # 没有明暗配对的旧主题仅在用户选择跟随系统时使用补充色板。
    "mist:dark": dict(mode="dark", bg="#212126", fg="#EFEFF4", tx="#B5B1FF", ts="#9999AA"),
    "tango_dk:light": dict(mode="light", bg="#F7F8F5", fg="#2E3436", tx="#255992", ts="#747D78"),
    "campbell:light": dict(mode="light", bg="#FAFAFA", fg="#0C0C0C", tx="#174FC1", ts="#767676"),
    "ubuntu:light": dict(mode="light", bg="#FFF8FC", fg="#300A24", tx="#345E9A", ts="#8A7380"),
}
_CLASSIC_PAIRS = {
    "default": "dark", "one_half_lt": "one_half_dk", "solar_lt": "solar_dk",
}
_CLASSIC_PAIRS.update({dark: light for light, dark in _CLASSIC_PAIRS.items()})
for _skin, (_name, _accent, _bg, _fg, _tx, _dbg, _dfg, _dtx) in GLASS_THEMES.items():
    THEMES[_skin] = dict(
        label=_name, skin=_skin, mode="light", accent=_accent, bg=_bg, fg=_fg, tx=_tx, ts="#8995A4")
    _VARIANTS[_skin + ":dark"] = dict(
        label=_name, skin=_skin, mode="dark", accent=_accent, bg=_dbg, fg=_dfg, tx=_dtx, ts="#82919F")


def theme_for(theme_id):
    return _VARIANTS.get(theme_id) or THEMES.get(theme_id, THEMES[THEME_DEFAULT])


def system_is_dark():
    # 打包的 macOS 应用保留 NSRequiresAquaSystemAppearance，Qt 调色板不能
    # 反映桌面明暗。只读系统偏好，避免改变旧主题和原生表格的外观。
    if sys.platform == "darwin":
        try:
            from Foundation import NSUserDefaults
        except ImportError:
            pass  # 精简环境未装 PyObjC 时退回 Qt
        else:
            return NSUserDefaults.standardUserDefaults().stringForKey_("AppleInterfaceStyle") == "Dark"
    # Qt 5 的 Windows Fusion 调色板通常保持浅色，优先读取应用模式。
    if sys.platform == "win32":
        import winreg
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                                r"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize") as key:
                return not winreg.QueryValueEx(key, "AppsUseLightTheme")[0]
        except OSError:
            pass
    return QGuiApplication.palette().color(QPalette.Window).lightness() < 128


def classic_variant(theme_id, mode):
    if mode == "original" or THEMES[theme_id]["mode"] == mode:
        return theme_id
    return _CLASSIC_PAIRS.get(theme_id, theme_id + ":" + mode)


def resolved_id(theme_id, appearance):
    if theme_id not in GLASS_THEMES:
        if appearance == "system" and theme_id in THEMES:
            mode = "dark" if system_is_dark() else "light"
            return classic_variant(theme_id, mode)
        return theme_id
    if appearance == "dark" or (appearance == "system" and system_is_dark()):
        return theme_id + ":dark"
    return theme_id


def _glass_chrome(t):
    skin = t["skin"]
    dark = t["mode"] == "dark"
    accent = t["accent"]
    if skin == "moonlight" and QGuiApplication.instance():
        # macOS 的 Highlight 可能是浅色选区，取其色相，约束亮度保证白字可读。
        hue = QGuiApplication.palette().color(QPalette.Highlight).hue()
        if hue >= 0:
            lightness = 115 if 200 <= hue <= 315 else 85
            accent = QColor.fromHsl(hue, 205, lightness).name()
    tint = t["tx"] if dark else accent
    card = _mix(t["bg"], tint, .115 if dark else .055)
    window = _mix(t["bg"], tint, .18 if dark else .14)
    line = _mix(card, t["fg"], .19 if dark else .16)
    return {
        "skin": skin, "mode": t["mode"], "dark": dark, "accent": accent, "ink": tint,
        "accent_hover": _mix(accent, "#FFFFFF", .08), "accent_pressed": _mix(accent, "#000000", .18),
        "window_bg": window, "card_bg": card, "separator": line,
        "text_sec": _mix(t["fg"], card, .26),
        "combo_dropdown_bg": card, "input_focus_bg": t["bg"],
        "input_bg": _mix(card, t["bg"], .65),
        "ghost_bg": _mix(card, tint, .11), "ghost_hover": _mix(card, tint, .19),
        "ghost_pressed": _mix(card, tint, .28),
        "danger": "#D52D43" if not dark else "#FF756B",
    }


def chrome_for(theme_id: str) -> dict:
    """根据主题 bg/fg/tx 派生整套 chrome 色 — 每个主题的 chrome 都是自己色调。
    Light 主题: 窗口比卡片稍深 → 卡片浮在背景上的标准 iOS/Material 观感。
    Dark 主题: 窗口 = theme.bg, 卡片比窗口稍亮（lighten）, 营造层次。
    """
    t = theme_for(theme_id)
    is_dark = t.get("mode") == "dark"
    bg = t["bg"]; fg = t["fg"]; accent = t["tx"]

    if is_dark:
        window_bg = bg
        card_bg = _mix(bg, "#FFFFFF", 0.07)
        # ghost / input 系列要比 card 更亮一截 — 否则按钮跟卡片同色, 视觉上"只有字"
        input_bg = _mix(bg, "#FFFFFF", 0.13)
        input_focus_bg = _mix(bg, "#FFFFFF", 0.18)
        ghost_bg = _mix(bg, "#FFFFFF", 0.14)
        ghost_hover = _mix(bg, "#FFFFFF", 0.22)
        ghost_pressed = _mix(bg, "#FFFFFF", 0.30)
        combo_dropdown_bg = _mix(bg, "#FFFFFF", 0.13)
        separator = _mix(bg, "#FFFFFF", 0.18)
        scrollbar = _mix(bg, "#FFFFFF", 0.28)
        scrollbar_hover = _mix(bg, "#FFFFFF", 0.48)
        title_btn_hover = "rgba(255, 255, 255, 24)"
        title_combo_hover = "rgba(255, 255, 255, 18)"
    else:
        # Light 主题：窗口/数据区都用 theme.bg（cream/grey 等主题色），卡片**永远纯白**
        # 这样 cards 在 themed bg 上明显浮起来 — 视觉层次：cards 白 > 窗口 themed > 数据区 themed
        window_bg = bg
        card_bg = "#FFFFFF"
        input_bg = _mix(bg, "#000000", 0.05)
        input_focus_bg = "#FFFFFF"
        ghost_bg = _mix(bg, "#000000", 0.05)
        ghost_hover = _mix(bg, "#000000", 0.11)
        ghost_pressed = _mix(bg, "#000000", 0.18)
        combo_dropdown_bg = "#FFFFFF"
        separator = _mix(bg, "#000000", 0.10)
        scrollbar = _mix(bg, "#000000", 0.20)
        scrollbar_hover = _mix(bg, "#000000", 0.40)
        title_btn_hover = "rgba(0, 0, 0, 18)"
        title_combo_hover = "rgba(0, 0, 0, 14)"

    chrome = {
        "window_bg":         window_bg,
        "card_bg":           card_bg,
        "text":              fg,
        "text_sec":          _mix(fg, bg, 0.40),
        "separator":         separator,
        "input_bg":          input_bg,
        "input_focus_bg":    input_focus_bg,
        "ghost_bg":          ghost_bg,
        "ghost_hover":       ghost_hover,
        "ghost_pressed":     ghost_pressed,
        "combo_dropdown_bg": combo_dropdown_bg,
        "scrollbar":         scrollbar,
        "scrollbar_hover":   scrollbar_hover,
        "accent":            accent,
        "accent_hover":      _mix(accent, "#FFFFFF", 0.20),
        "accent_pressed":    _mix(accent, "#000000", 0.20),
        "danger":            "#FF453A" if is_dark else "#FF3B30",
        "danger_hover":      "#FF6961" if is_dark else "#FF5147",
        "warning":           "#FF9F0A",
        "title_btn_hover":   title_btn_hover,
        "title_combo_hover": title_combo_hover,
    }
    chrome.update(t.get("chrome", {}))
    if "skin" in t:
        chrome.update(_glass_chrome(t))
    return chrome

COLOR_BG = "#F2F2F7"
COLOR_CARD = "#FFFFFF"
COLOR_TEXT = "#1C1C1E"
COLOR_TEXT_SECONDARY = "#6E6E73"
COLOR_BLUE = "#007AFF"
COLOR_BLUE_PRESSED = "#0051D5"
COLOR_GREEN = "#34C759"
COLOR_RED = "#FF3B30"
COLOR_SEPARATOR = "#E5E5EA"
COLOR_GRAY_LIGHT = "#F2F2F7"


