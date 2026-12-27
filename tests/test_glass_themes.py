"""Glass skins share the existing profile, terminal and dialog styling paths."""
import os
import sys
from pathlib import Path

import pytest
from PyQt5.QtCore import QCoreApplication, QEvent, QSettings, Qt
from PyQt5.QtGui import QColor, QFontDatabase
from PyQt5.QtWidgets import QApplication

from main_window import CommTool, PortScannerThread
from project.config_io import snapshot_project_settings
from project.config_keys import CFG_KEYS
from project.project_model import prepare_project_settings
from transport.rtt_io import RttCatalog
from ui import theme
from ui.i18n import TR

_APP = QApplication.instance() or QApplication([])

# Windows Qt 5 offscreen can start with zero fonts and use square boxes for
# every glyph. Load the actual UI fonts before measuring translated labels.
if sys.platform == "win32" and _APP.platformName() == "offscreen" and not QFontDatabase().families():
    for filename in ("segoeui.ttf", "segoeuib.ttf", "msyh.ttc", "consola.ttf"):
        QFontDatabase.addApplicationFont(str(Path(os.environ["WINDIR"]) / "Fonts" / filename))


@pytest.fixture
def launch(tmp_path, monkeypatch):
    path = str(tmp_path / "glass.ini")
    settings = QSettings(path, QSettings.IniFormat)
    settings.setValue("auto_update_check", False)
    settings.sync()
    monkeypatch.setattr(CommTool, "_settings_file", staticmethod(lambda profile="": path))
    monkeypatch.setattr(CommTool, "_setup_tray", lambda self: None)
    monkeypatch.setattr(PortScannerThread, "start", lambda self: None)
    monkeypatch.setattr(RttCatalog, "start", lambda self: None)
    windows = []

    def start(saved_theme=None):
        if saved_theme is not None:
            settings.setValue("theme", saved_theme)
            settings.sync()
        w = CommTool()
        windows.append(w)
        w.show()
        _APP.processEvents()
        return w

    yield start
    for win in windows:
        win._shutdown()
        win.hide()
        win.deleteLater()
    QCoreApplication.sendPostedEvents(None, QEvent.DeferredDelete)


def select(combo, value):
    idx = combo.findData(value)
    assert idx >= 0
    combo.setCurrentIndex(idx)
    _APP.processEvents()


def test_legacy_ids_and_local_preferences():
    assert list(theme.THEMES) == [
        "default", "mist", "dark", "one_half_lt", "one_half_dk", "solar_lt", "solar_dk",
        "tango_dk", "campbell", "ubuntu", "moonlight", "aurora", "pine", "sunset"]
    for name, spec in theme.THEMES.items():
        for mode in ("light", "dark"):
            current = theme.resolved_id(name, mode)
            if name in theme.GLASS_THEMES:
                assert theme.theme_for(current)["mode"] == mode
                assert all("theme_" + name in TR[lang] for lang in ("zh", "zh_tw", "en"))
            else:
                assert theme.theme_for(current) is spec
    prefs = {"theme": "pine", "appearance": "dark", "classic_appearance": "system", "classic_palette": "mist"}
    assert not snapshot_project_settings(prefs.get)
    assert prepare_project_settings({"appearance": "light"}, prefs, CFG_KEYS) == prefs


def test_classic_appearance_and_independent_restore(launch, monkeypatch):
    monkeypatch.setattr(theme, "system_is_dark", lambda: True)
    w = launch()
    assert w.cb_classic_appearance.currentData() == "original"
    assert w._theme() == theme.THEMES["default"]
    select(w.cb_classic_appearance, "system")
    for tid in list(theme.THEMES)[:10]:
        select(w.cb_theme, tid)
        assert w._theme()["mode"] == "dark"
        assert w.cb_classic_appearance.isVisible() and not w.cb_appearance.isVisible()
    monkeypatch.setattr(theme, "system_is_dark", lambda: False)
    w._system_appearance_changed()
    _APP.processEvents()
    assert w._theme()["mode"] == "light" and w.cb_theme.currentData() == "ubuntu"
    for tid in list(theme.THEMES)[:10]:
        select(w.cb_theme, tid)
        assert w._theme()["mode"] == "light"
    select(w.cb_skin, "pine")
    assert w.cb_classic_appearance.isHidden()
    select(w.cb_appearance, "dark")
    monkeypatch.setattr(theme, "system_is_dark", lambda: True)
    select(w.cb_skin, "classic")
    select(w.cb_theme, "solar_lt")
    assert w._theme() is theme.THEMES["solar_dk"]
    w._save_settings(strict=True)
    w.hide()
    restored = launch()
    assert restored.cb_theme.currentData() == "solar_lt"
    assert restored.cb_classic_appearance.currentData() == "system"
    assert restored._theme() is theme.THEMES["solar_dk"]
    select(restored.cb_classic_appearance, "original")
    assert restored._theme() is theme.THEMES["solar_lt"]
    select(restored.cb_skin, "pine")
    assert restored.cb_appearance.currentData() == "dark"


def test_classic_submenu_and_upgrade(launch):
    w = launch(saved_theme="mist")
    assert [w.cb_skin.itemData(i) for i in range(w.cb_skin.count())] == [
        "classic", "moonlight", "aurora", "pine", "sunset"]
    assert [w.cb_theme.itemData(i) for i in range(w.cb_theme.count())] == list(theme.THEMES)[:10]
    assert w.cb_skin.currentData() == "classic"
    assert w.cb_theme.isVisible() and not w.cb_theme.view().isVisible()
    assert w._theme() is theme.THEMES["mist"]
    select(w.cb_skin, "pine")
    assert w.cb_theme.isHidden()
    w._save_settings(strict=True)
    w.hide()
    restored = launch()
    assert restored.cb_skin.currentData() == "pine"
    assert restored.cb_theme.isHidden()
    select(restored.cb_skin, "classic")
    assert restored.cb_theme.isVisible() and not restored.cb_theme.view().isVisible()
    assert restored.cb_theme.currentData() == "mist"
    restored.cb_skin.activated[int].emit(0)
    _APP.processEvents()
    assert restored.cb_theme.view().isVisible()
    restored.cb_theme.hidePopup()
    for key in theme.CLASSIC_THEMES:
        restored.settings.setValue("theme", key)
        restored._load_settings()
        _APP.processEvents()
        assert restored._theme() is theme.THEMES[key]
        assert not restored.cb_theme.view().isVisible()


def test_title_combos_clear_highlight_after_popup(launch):
    w = launch(saved_theme="moonlight")
    for skin in ("moonlight", "classic"):
        select(w.cb_skin, skin)
        mode = w.cb_appearance if skin == "moonlight" else w.cb_classic_appearance
        for combo in (w.cb_language, w.cb_skin, w.cb_theme, mode):
            if combo.isHidden():
                continue
            combo.setAttribute(Qt.WA_UnderMouse, False)
            idle = combo.grab().toImage()
            combo.showPopup()
            _APP.processEvents()
            assert combo.grab().toImage() != idle
            combo.hidePopup()
            w.txt_recv.setFocus()
            _APP.processEvents()
            # macOS may leave the hover flag set when the popup grabs the mouse.
            combo.setAttribute(Qt.WA_UnderMouse, True)
            assert combo.grab().toImage() == idle
            combo.setAttribute(Qt.WA_UnderMouse, False)


def test_palette_thumbnails_follow_effective_colors(launch, monkeypatch):
    w = launch(saved_theme="moonlight")
    select(w.cb_skin, "classic")
    combo = w.cb_theme

    def check_icons():
        keys = []
        for row, tid in enumerate(theme.CLASSIC_THEMES):
            icon = combo.itemIcon(row)
            image = icon.pixmap(60, 36).toImage()
            assert not image.isNull()
            current = theme.resolved_id(tid, w.cb_classic_appearance.currentData())
            palette = theme.theme_for(current)
            chrome = theme.chrome_for(current)
            colors = {image.pixelColor(x, y).name() for x in range(image.width()) for y in range(image.height())}
            for color in (palette["bg"], palette["fg"], palette["tx"], chrome["accent"], chrome["card_bg"]):
                assert color.lower() in colors, (tid, color)
            keys.append(icon.cacheKey())
        return keys

    original = check_icons()
    select(combo, "mist")
    assert check_icons() == original
    monkeypatch.setattr(theme, "system_is_dark", lambda: True)
    select(w.cb_classic_appearance, "system")
    check_icons()
    monkeypatch.setattr(theme, "system_is_dark", lambda: False)
    w._system_appearance_changed()
    _APP.processEvents()
    check_icons()
    assert combo.currentData() == "mist"


def test_skin_menu_spacing(launch):
    w = launch(saved_theme="mist")
    w.resize(960, 600)
    for lang in ("zh", "en", "zh_tw"):
        select(w.cb_language, lang)
        heights = set()
        for combo in (w.cb_skin, w.cb_theme):
            combo.showPopup()
            _APP.processEvents()
            view = combo.view()
            assert view.iconSize() == combo.iconSize()
            for row in range(combo.count()):
                rect = view.visualRect(combo.model().index(row, 0))
                heights.add(rect.height())
                assert rect.height() >= combo.iconSize().height() + 10
                assert rect.bottom() < view.viewport().height()
            combo.hidePopup()
        assert len(heights) == 1
        assert w.cb_theme.currentData() == "mist"


def test_system_mode_and_profile_restore(launch, monkeypatch):
    monkeypatch.setattr(theme, "system_is_dark", lambda: False)
    w = launch()
    assert w.cb_theme.currentData() == "default" and w.cb_appearance.isHidden()
    select(w.cb_skin, "moonlight")
    assert w.cb_appearance.currentData() == "system" and w.cb_appearance.isVisible()
    assert w._theme()["mode"] == "light"
    monkeypatch.setattr(theme, "system_is_dark", lambda: True)
    w._system_appearance_changed()
    _APP.processEvents()
    assert w._theme()["mode"] == "dark"
    select(w.cb_appearance, "light")
    w._system_appearance_changed()
    _APP.processEvents()
    assert w._theme()["mode"] == "light"
    select(w.cb_skin, "classic")
    select(w.cb_theme, "dark")
    assert w.cb_appearance.isHidden() and w._theme() is theme.THEMES["dark"]
    select(w.cb_skin, "sunset")
    select(w.cb_appearance, "dark")
    select(w.cb_language, "zh_tw")
    w._save_settings(strict=True)
    w.hide()
    restored = launch()
    assert restored.cb_skin.currentData() == "sunset"
    assert restored.cb_appearance.currentData() == "dark"
    assert restored.cb_appearance.currentText() == "深色"
    assert restored._theme()["mode"] == "dark"
    assert restored.styleSheet() == w.styleSheet()
    select(restored.cb_skin, "classic")
    select(restored.cb_theme, "default")
    assert restored._theme() is theme.THEMES["default"]
    assert restored.centralWidget()._pixmap is None


@pytest.mark.skipif(sys.platform != "darwin", reason="macOS Aqua bundle")
def test_mac_system_mode_ignores_forced_aqua(launch, monkeypatch):
    foundation = pytest.importorskip("Foundation")
    defaults = {"AppleInterfaceStyle": "Dark"}

    class Preferences:
        @classmethod
        def standardUserDefaults(cls):
            return cls()

        def stringForKey_(self, key):
            return defaults.get(key)

    monkeypatch.setattr(foundation, "NSUserDefaults", Preferences)
    w = launch()
    assert not w._appearance_timer.isActive()
    select(w.cb_skin, "pine")
    assert w._appearance_timer.isActive() and w._theme()["mode"] == "dark"
    defaults.clear()
    w._appearance_timer.timeout.emit()
    _APP.processEvents()
    assert w._theme()["mode"] == "light"
    select(w.cb_appearance, "dark")
    assert not w._appearance_timer.isActive()
    select(w.cb_skin, "classic")
    select(w.cb_theme, "default")
    assert w._theme() is theme.THEMES["default"]


def test_history_and_backdrop_cache(launch):
    w = launch()
    w.sw_show_timestamp.setChecked(True, animate=False)
    w.sw_ansi.setChecked(True, animate=False)
    w._append_block_data("send", "tx", True)
    w._append_block_data("receive", "rx", True)
    w._on_data_received_impl(b"\x1b[38;2;121;101;80mexact\x1b[0m\r\n")
    doc = w.txt_recv.document()
    original = doc.toPlainText()
    w.add_session()
    w._append_block_data("alert", "rx", True, role=theme.ROLE_TS)
    select(w.cb_skin, "aurora")
    for mode in ("dark", "light"):
        select(w.cb_appearance, mode)
        assert doc.toPlainText() == original
        assert doc.find("send").charFormat().foreground().color() == QColor(w._theme()["tx"])
        assert doc.find("receive").charFormat().foreground().color() == QColor(w._theme()["fg"])
        assert doc.find("exact").charFormat().foreground().color() == QColor(121, 101, 80)
        alert = w.txt_recv.document().find("alert").charFormat()
        assert alert.foreground().color() == QColor(w._role_color(theme.ROLE_TS))
        assert doc.begin().begin().fragment().charFormat().property(theme.ROLE_PROP) == theme.ROLE_TS
    w.grab()
    cached = w.centralWidget()._pixmap
    for _ in range(100):
        w._append_block_data("sample", "rx", True)
    w.grab()
    assert w.centralWidget()._pixmap is cached
    assert not w.recv_stack.parentWidget().graphicsEffect().isEnabled()
    select(w.cb_skin, "classic")
    select(w.cb_theme, "default")
    assert w.recv_stack.parentWidget().graphicsEffect().isEnabled()


def test_sidebar_placeholders_follow_language_without_reselecting_port(launch):
    w = launch()
    w.resize(960, 600)
    w._populate_port_combo([("COM3", "USB Serial (COM3)")], "COM7")
    w.cb_port.insertItem(0, TR["zh"]["no_ports"], "")
    changes = []
    w.cb_port.currentIndexChanged.connect(changes.append)
    for lang in ("en", "zh_tw", "zh"):
        select(w.cb_language, lang)
        assert w.cb_port.itemText(0) == TR[lang]["no_ports"]
        assert w.cb_port.itemText(1) == "USB Serial (COM3)"
        assert w.cb_port.currentData() == "COM7"
        assert w.cb_port.currentText() == TR[lang]["port_missing"].format(port="COM7")
        assert not changes
        preset = w.cb_conn_preset
        assert preset.itemText(0) == TR[lang]["cpreset_none"]
        assert preset.width() >= preset.fontMetrics().horizontalAdvance(preset.itemText(0)) + 38
    w._populate_port_combo([("", TR["zh"]["no_ports"])], "")
    select(w.cb_language, "en")
    assert w.cb_port.currentData() == "" and w.cb_port.currentText() == TR["en"]["no_ports"]


def test_live_plot_and_small_window(launch):
    w = launch()

    def check_toolbar_spacing():
        assert w.btn_project_menu.width() >= w.btn_project_menu.sizeHint().width()
        controls = [w.legend_label, w.cb_kw_group, w.btn_keyword, w.btn_filter_hl,
                    w.btn_font_dec, w.btn_font_inc]
        for left, right in zip(controls, controls[1:]):
            assert left.geometry().right() + 1 < right.x()

    select(w.cb_skin, "pine")
    select(w.cb_appearance, "dark")
    w.resize(960, 600)
    for lang in ("zh", "zh_tw", "en"):
        select(w.cb_language, lang)
        assert w.cb_skin.currentText() == TR[lang]["theme_pine"]
        assert w.cb_appearance.currentText() == TR[lang]["appearance_dark"]
        assert w.cb_appearance.geometry().right() < w.btn_titlebar_help.x()
        assert w._send_editors.indexOf(w.btn_send) >= 0 or w._send_actions.indexOf(w.btn_send) >= 0
        _APP.processEvents()
        assert w.btn_send.geometry().right() < w._right_send_card.width()
        assert w.btn_quick_virtual.isVisible()
        check_toolbar_spacing()
        assert w.quick_start_bar.width() >= w.quick_start_bar.sizeHint().width()
        assert not w.btn_snippets.geometry().intersects(w.btn_autoreply.geometry())
    # Keep the 1 Hz throughput sampler from adding four unrelated channels.
    w._rate_timer.stop()
    w.open_plot()
    plot = w._plot_dlg
    plot.feed(b"1,2,3\n")
    channels = plot._channels
    assert len(channels) == 3
    dark = [ch["color"] for ch in channels]
    select(w.cb_appearance, "light")
    assert len({ch["color"] for ch in channels}) == 3
    assert all(ch["color"] != old for ch, old in zip(channels, dark))
    assert [list(ch["ys"]) for ch in channels] == [[1], [2], [3]]
    select(w.cb_skin, "classic")
    select(w.cb_theme, "default")
    assert [ch["color"] for ch in channels] == dark
    for lang in ("zh", "zh_tw", "en"):
        select(w.cb_language, lang)
        assert w.cb_skin.currentText() == TR[lang]["theme_classic"]
        assert w.cb_theme.isVisible()
        assert w.cb_classic_appearance.geometry().right() < w.btn_titlebar_help.x()
        _APP.processEvents()
        check_toolbar_spacing()
        assert w.quick_start_bar.width() >= w.quick_start_bar.sizeHint().width()
        assert not w.btn_snippets.geometry().intersects(w.btn_autoreply.geometry())
        assert w.btn_xfer.geometry().right() < w._right_send_card.width()
        assert w.cb_proto._glass_chevron.isVisible()
