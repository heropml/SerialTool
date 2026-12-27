"""Static backdrops for the four glass skins. All coordinates are logical pixels."""
from math import cos, exp

from PyQt5.QtCore import QPointF, QRectF, Qt
from PyQt5.QtGui import (QColor, QIcon, QLinearGradient, QPainter, QPainterPath,
                         QPen, QPixmap, QPolygonF, QRadialGradient)
from PyQt5.QtWidgets import QWidget


def _gradient(x, y, colors):
    gradient = QLinearGradient(0, 0, x, y)
    for i, color in enumerate(colors):
        gradient.setColorAt(i / (len(colors) - 1), QColor(color))
    return gradient


def skin_icon(skin):
    colors = {
        "classic": ("#FAFAFC", "#969DA8", "#242832"),
        "moonlight": ("#FAFFFF", "#9CCAFF", "#326CA8"),
        "aurora": ("#05F5F4", "#365CF7", "#FC56DE"),
        "pine": ("#ABF7D6", "#32B19C", "#045349"),
        "sunset": ("#FFDD80", "#F37A53", "#AD275D"),
    }
    pix = QPixmap(32, 32)
    pix.setDevicePixelRatio(2)
    pix.fill(Qt.transparent)
    p = QPainter(pix)
    p.setRenderHint(QPainter.Antialiasing)
    p.setBrush(_gradient(6, 16, colors[skin]))
    p.setPen(QPen(QColor(0, 0, 0, 35), .5))
    p.drawEllipse(QRectF(1, 1, 14, 14))
    p.end()
    return QIcon(pix)


def palette_icon(theme, chrome):
    """Draw the title, sidebar and terminal in the effective classic palette."""
    pix = QPixmap(60, 36)
    pix.setDevicePixelRatio(2)
    pix.fill(Qt.transparent)
    p = QPainter(pix)
    p.setRenderHint(QPainter.Antialiasing)
    frame = QPainterPath()
    frame.addRoundedRect(QRectF(.5, .5, 29, 17), 3, 3)
    p.setClipPath(frame)
    p.fillPath(frame, QColor(chrome["window_bg"]))
    p.fillRect(0, 0, 30, 4, QColor(chrome["input_bg"]))
    p.fillRect(0, 4, 10, 14, QColor(chrome["card_bg"]))
    p.fillRect(10, 4, 20, 14, QColor(theme["bg"]))
    p.fillRect(9, 4, 1, 14, QColor(chrome["separator"]))
    p.setPen(Qt.NoPen)
    p.setBrush(QColor(chrome["text_sec"]))
    for x in (3, 5, 7):
        p.drawEllipse(QPointF(x, 2.25), .6, .6)
    p.setBrush(QColor(chrome["accent"]))
    p.drawRoundedRect(QRectF(2, 12, 6, 3), 1, 1)
    p.drawRoundedRect(QRectF(21, 12, 6, 3), 1, 1)
    for y in (6, 9):
        p.fillRect(2, y, 6, 1, QColor(chrome["text_sec"]))
    for y, end, color in ((6, 23, "tx"), (9, 26, "fg"), (13, 17, "ts")):
        p.setPen(QPen(QColor(theme[color]), 1.5, Qt.SolidLine, Qt.RoundCap))
        p.drawLine(13, y, end, y)
    p.setClipping(False)
    edge = QColor(chrome["text"])
    edge.setAlpha(105)
    p.setPen(QPen(edge, .75))
    p.setBrush(Qt.NoBrush)
    p.drawPath(frame)
    p.end()
    return QIcon(pix)


def _glow(p, x, y, radius, color):
    g = QRadialGradient(x, y, radius)
    c = QColor(color)
    g.setColorAt(0, c)
    c.setAlpha(0)
    g.setColorAt(1, c)
    p.fillRect(QRectF(x-radius, y-radius, 2*radius, 2*radius), g)


def _arcs(p, w, h, aurora, dark):
    if aurora:
        colors = (("#06456D", "#171E42", "#4D2E88") if dark else
                  ("#81E6FB", "#E1E9FF", "#B299FB"))
        glow, edge = ("#086FEA", "#B243E2") if dark else ("#1E91FD", "#FF9CD8")
    else:
        colors = (("#303C50", "#1B1E26", "#384860") if dark else
                  ("#D6E6FC", "#F7F9FE", "#C1D9F4"))
        glow, edge = ("#5278A4", "#638BB2") if dark else ("#94BEF3", "#FFFFFF")
    p.fillRect(0, 0, w, h, _gradient(w, h, colors))
    _glow(p, 0, h, w*.6, glow)
    _glow(p, w, 0, w*.42, edge)
    if aurora:
        _glow(p, w*.25, -30, w*.35, "#08789C" if dark else "#95FFFF")
        _glow(p, w*.7, h, w*.54, "#7944E5" if dark else "#A787FF")
    # Broad curved light bands, with a fine specular rim.
    for x, y, r in ((.14, -.54, .82), (.96, -.52, .42), (.02, 1.32, .47)):
        g = QRadialGradient(w*x, h*y, w*r)
        g.setColorAt(0, QColor(255, 255, 255, 0))
        g.setColorAt(.92, QColor(255, 255, 255, 6))
        g.setColorAt(1, QColor(181, 236, 255, 48) if dark else QColor(255, 255, 255, 155))
        p.setPen(QPen(QColor(255, 255, 255, 65), 1))
        p.setBrush(g)
        p.drawEllipse(QPointF(w*x, h*y), w*r, w*r)


def _landscape(p, w, h, pine, dark):
    if pine:
        sky = (("#0B303F", "#416D71", "#173A3A", "#0D4447") if dark else
               ("#A3D9D1", "#EBF8E9", "#ACDCD5", "#78C2B2"))
        ridges = ("#2F6367", "#175158", "#103942") if dark else ("#99C8B9", "#68A99C", "#287C72")
        sun = "#BCFFED" if dark else "#FFFFE8"
    else:
        sky = (("#381D3B", "#A65A60", "#46243D", "#843A53") if dark else
               ("#FFB397", "#FFE6BA", "#FFCDA8", "#F8947A"))
        ridges = ("#84445E", "#592F4C", "#381F3D") if dark else ("#EC9182", "#CB6474", "#914B71")
        sun = "#FFC16F" if dark else "#FFFFCD"
    g = QLinearGradient(0, 0, 0, h)
    for stop, color in zip((0, 76/h, .46, 1), sky):
        g.setColorAt(stop, QColor(color))
    p.fillRect(0, 0, w, h, g)
    x = w*.65
    _glow(p, x, 24, 85 if pine else 128, "#91F5DC" if pine and dark else "#FFDF9C")
    p.setPen(Qt.NoPen)
    p.setBrush(QColor(sun))
    p.drawEllipse(QPointF(x, 24), 12 if pine else 17, 12 if pine else 17)
    p.setPen(QPen(QColor(255, 255, 243, 115), 1.25))
    for dx, y, length in ((-125, 13, 68), (42, 19, 93), (69, 23, 22), (-83, 30, 48)):
        p.drawLine(QPointF(x+dx, y), QPointF(x+dx+length, y))
    p.setPen(Qt.NoPen)
    # Ridge silhouettes in the top strip fade into the lake.
    for i, heights in enumerate((
            (27, 54, 25, 36, 16, 45, 30, 48, 36, 53, 24, 10, 33, 14, 43),
            (42, 65, 41, 48, 34, 55, 46, 58, 44, 63, 43, 31, 45, 27, 21))):
        path = QPainterPath(QPointF(0, heights[0]))
        for j, y in enumerate(heights[1:], 1):
            end = j*w/(len(heights)-1)
            if pine:
                path.lineTo(end, y)
            else:
                path.quadTo(end-w/28, y, end, (y + heights[min(j+1, 14)]) / 2)
        path.lineTo(w, 150)
        path.lineTo(0, 150)
        p.fillPath(path, _gradient(0, 150, (ridges[i], ridges[i], "#00000000")))
    # A few short horizontal reflections just under the horizon.
    p.setPen(QPen(QColor(255, 248, 218, 120), 1.3))
    for y, offset, width in ((68, 0, 55), (72, -5, 32), (75, 5, 22), (80, -2, 14), (85, 0, 8)):
        p.drawLine(QPointF(x+offset-width/2, y), QPointF(x+offset+width/2, y))
    p.setPen(Qt.NoPen)
    for i, color in enumerate(ridges):
        y = h - 154 + i*47
        hill = QPainterPath(QPointF(0, y))
        hill.cubicTo(w*.32, h+90, w*.63, h+34, w, y-42)
        hill.lineTo(w, h)
        hill.lineTo(0, h)
        p.fillPath(hill, QColor(color))
    if pine:
        p.setBrush(QColor(ridges[-1]))
        for j in range(155):
            x = (j + .28*cos(j*5))*w/154
            # Cluster the pines on two slopes, leaving open water in between.
            slope = 49*abs(2*x/w-1)**6 + 22*exp(-((x/w-.54)/.055)**2)
            height = (slope + 7) * (.53 + (j*37 % 47)/58)
            if height < 7:
                continue
            for k in range(3):
                y = h - height*(1-k*.24)
                r = height*(.11+k*.04)
                p.drawPolygon(QPolygonF([QPointF(x, y), QPointF(x-r, y+.54*height),
                                         QPointF(x+r, y+.54*height)]))


class Backdrop(QWidget):
    """One cached pixmap per window, invalidated only on skin, DPI or size changes."""
    _backdrop_style = None
    _cache_key = None
    _pixmap = None

    def set_theme(self, theme):
        style = (theme["skin"], theme["mode"] == "dark") if "skin" in theme else None
        if self._backdrop_style != style:
            self._backdrop_style = style
            self._cache_key = self._pixmap = None
            self.update()

    def paintEvent(self, event):
        if not self._backdrop_style:
            return super().paintEvent(event)
        w, h, ratio = self.width(), self.height(), self.devicePixelRatioF()
        if self._cache_key != (w, h, ratio):
            skin, dark = self._backdrop_style
            self._pixmap = QPixmap(round(w*ratio), round(h*ratio))
            self._pixmap.setDevicePixelRatio(ratio)
            p = QPainter(self._pixmap)
            p.setRenderHint(QPainter.Antialiasing)
            if skin in ("pine", "sunset"):
                _landscape(p, w, h, skin == "pine", dark)
            else:
                _arcs(p, w, h, skin == "aurora", dark)
            p.end()
            self._cache_key = w, h, ratio
        QPainter(self).drawPixmap(0, 0, self._pixmap)


class _Chevron(QWidget):
    """Qt 5 paints CSS triangles as rectangles. Keep the native combo hit area."""

    def __init__(self, combo):
        super().__init__(combo)
        self.setAttribute(Qt.WA_TransparentForMouseEvents)
        self.setFixedSize(16, 16)
        combo.installEventFilter(self)
        self._place()

    def _place(self):
        combo = self.parentWidget()
        self.move(combo.width() - 20, (combo.height() - 16)//2)

    def eventFilter(self, obj, event):
        if event.type() == event.Resize:
            self._place()
        return False

    def paintEvent(self, event):
        p = QPainter(self)
        p.setRenderHint(QPainter.Antialiasing)
        p.setPen(QPen(self.color, 1.35, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
        p.drawPolyline(QPolygonF([QPointF(5, 7), QPointF(8, 10), QPointF(11, 7)]))


def style_chevron(combo, chrome):
    arrow = getattr(combo, "_glass_chevron", None)
    if arrow is None:
        arrow = combo._glass_chevron = _Chevron(combo)
    arrow.color = QColor(chrome["text_sec"])
    arrow.show()
    arrow.update()


def action_icon(name, color="#FFFFFF"):
    pix = QPixmap(32, 32)
    pix.setDevicePixelRatio(2)
    pix.fill(Qt.transparent)
    p = QPainter(pix)
    p.setRenderHint(QPainter.Antialiasing)
    p.setPen(QPen(QColor(color), 1.5, Qt.SolidLine, Qt.RoundCap, Qt.RoundJoin))
    if name == "send":
        p.drawPolygon(QPolygonF([QPointF(1.5, 7), QPointF(14, 2), QPointF(9, 14.5), QPointF(7, 9)]))
        p.drawLine(QPointF(7, 9), QPointF(14, 2))
    elif name == "power":
        p.drawArc(QRectF(2.5, 2.5, 11, 11), 125*16, 290*16)
        p.drawLine(8, 1, 8, 7)
    elif name == "refresh":
        p.drawArc(QRectF(2.5, 2.5, 11, 11), 30*16, 305*16)
        p.drawPolyline(QPolygonF([QPointF(13, 2), QPointF(13, 6), QPointF(9, 6)]))
    p.end()
    return QIcon(pix)
