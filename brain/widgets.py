"""Native Qt widgets for the WheelRobot dashboard."""
from functools import lru_cache
from pathlib import Path
import re

from PySide6.QtCore import Qt, QPointF, QRectF, QSize, Signal
from PySide6.QtGui import QColor, QIcon, QPainter, QPainterPath, QPen, QPixmap
from PySide6.QtSvg import QSvgRenderer
from PySide6.QtWidgets import (QFrame, QHBoxLayout, QLabel, QPushButton, QVBoxLayout, QWidget)

ACCENT = "#087e75"
MUTED = "#637988"
STYLE = """
QWidget { color:#172f3d; font:14px 'Microsoft YaHei UI'; }
QMainWindow, QDialog { background:#f0f4f7; }
QFrame#card, QFrame#header { background:white; border:1px solid #dce5eb; border-radius:14px; }
QFrame#header {border:0; border-bottom:1px solid #dce5eb; border-radius:0;}
QLabel#brand { font: bold 20px 'Segoe UI'; }
QLabel#title { font-size:17px; font-weight:bold; }
QLabel#muted { color:#637988; font-size:13px; }
QLabel#tag { color:#087e75; background:#e4f6f0; border-radius:6px; padding:4px 10px; }
QPushButton, QComboBox, QLineEdit, QPlainTextEdit {
 background:white; border:1px solid #d6e0e6; border-radius:7px; padding:6px 11px; min-height:20px;
}
QPlainTextEdit { background:#f7fafb; padding:8px; }
QComboBox { padding-right:20px; }

QComboBox QAbstractItemView {background:white; selection-background-color:#ddf3ef; selection-color:#087e75;}
QPushButton:hover, QComboBox:hover, QLineEdit:focus, QPlainTextEdit:focus {border-color:#087e75; color:#087e75;}
QPushButton:pressed, QPushButton:checked {background:#e5f6f2; color:#087e75; border-color:#8ecdc4;}
QPushButton#primary {background:#087e75; border-color:#087e75; color:white; padding:6px 16px;}
QPushButton#primary:hover {background:#086a63;}
QPushButton:disabled, QPushButton#primary:disabled {background:#f1f5f7; border-color:#e3eaee; color:#90a2af;}
QPushButton#metric {min-height:74px; background:#f3f7fa; border-color:transparent; padding:0; text-align:left;}
QPushButton#metric:checked {background:#e6f6f1; border-color:#92d5c7;}
QPushButton#metric:hover {border-color:#087e75;}
QProgressBar {background:#e6edf0; border:0; border-radius:4px;}
QProgressBar::chunk {background:#17af90; border-radius:4px;}
QSlider::groove:horizontal {background:#e1e9ee;height:5px;border-radius:2px;}
QSlider::sub-page:horizontal {background:#119588;border-radius:2px;}
QSlider::handle:horizontal {background:#087e75; width:14px; margin:-5px 0; border-radius:7px;}
"""
SYMBOLS = dict(re.findall(r'<symbol id="(\w+)" [^>]+>(.*?)</symbol>',
                           (Path(__file__).parent / "web/icons.svg").read_text(encoding="utf-8")))
SYMBOLS["Logo"] = ('<rect width="24" height="24" fill="#087e75" rx="7" stroke="none"/>'
                   '<rect x="5" y="7" width="14" height="10" rx="4"/>'
                   '<path d="M10 11v2m4-2v2M12 7V5M3 15v3m18-3v3"/>')


@lru_cache(maxsize=64)
def icon(name, color="#395768"):
    svg = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" fill="none" '
           f'stroke="{color}" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round">'
           f'{SYMBOLS[name]}</svg>')
    pix = QPixmap(96, 96)
    pix.fill(Qt.transparent)
    with QPainter(pix) as p:
        QSvgRenderer(svg.encode()).render(p)
    return QIcon(pix)


def label(text="", role="muted"):
    w = QLabel(text)
    w.setTextFormat(Qt.PlainText)
    w.setObjectName(role)
    return w


def button(text, symbol, slot, primary=False):
    w = QPushButton(text)
    w.setCursor(Qt.PointingHandCursor)
    if symbol:
        w.setIcon(icon(symbol, "white" if primary else "#395768"))
        w.setIconSize(QSize(17, 17))
    if primary:
        w.setObjectName("primary")
    w.clicked.connect(slot)
    return w


def row(parent, *items):
    layout = QHBoxLayout()
    layout.setSpacing(10)
    for item in items:
        if item is None:
            layout.addStretch()
        else:
            layout.addWidget(item)
    parent.addLayout(layout)
    return layout


def picture(name, size=20, color=ACCENT):
    w = label()
    w.setPixmap(icon(name, color).pixmap(size, size))
    return w


def card(title, symbol, *widgets):
    frame = QFrame()
    frame.setObjectName("card")
    box = QVBoxLayout(frame)
    box.setContentsMargins(17, 14, 17, 16)
    box.setSpacing(12)
    row(box, picture(symbol), label(title, "title"), *widgets)
    return frame, box


class Metric(QPushButton):
    def __init__(self, title, unit):
        super().__init__()
        self.setObjectName("metric")
        self.setCheckable(True)
        self.setAutoExclusive(True)
        self.setCursor(Qt.PointingHandCursor)
        self.setMinimumWidth(128)
        self.setAccessibleName(title)
        layout = QVBoxLayout(self)
        layout.setContentsMargins(12, 6, 8, 7)
        layout.setSpacing(0)
        layout.addWidget(label(title))
        self.number = label("—", "number")
        self.number.setStyleSheet("font: bold 23px 'Segoe UI';")
        row(layout, self.number, label(unit), None)
        for child in self.findChildren(QLabel):
            child.setAttribute(Qt.WA_TransparentForMouseEvents)
        self.toggled.connect(self.highlight)

    def highlight(self, checked):
        color = ACCENT if checked else "#172f3d"
        self.number.setStyleSheet(f"font: bold 23px 'Segoe UI'; color:{color};")


class Chart(QWidget):
    def __init__(self):
        super().__init__()
        self.setMinimumHeight(92)
        self.rows = []
        self.key = "angle"
        self.active = False

    def add(self, sample):
        t = sample["t_ms"]
        if self.rows and t < self.rows[-1]["t_ms"]:
            self.rows.clear()
        if not self.rows or t != self.rows[-1]["t_ms"]:
            self.rows.append(sample)
            self.rows = [p for p in self.rows if t-p["t_ms"] <= 30000]
            self.update()

    def paintEvent(self, _):
        with QPainter(self) as p:
            p.setRenderHint(QPainter.Antialiasing)
            f = p.font()
            f.setPixelSize(12)
            p.setFont(f)
            if not self.active:
                p.setOpacity(.4)
            values = [s[self.key] for s in self.rows]
            mid = (max(values)+min(values))/2 if values else 0
            span = max(.05 if self.key == "speed" else .5, (max(values)-mid)*1.25 if values else 0)
            h, w = self.height()-22, self.width()-5
            for i in range(5):
                y = 11 + h*i/4
                p.setPen(QPen(QColor("#dce6eb"), 1, Qt.DashLine))
                p.drawLine(QPointF(58, y), QPointF(w, y))
                if i%2 == 0 and values:
                    p.setPen(QColor(MUTED))
                    p.drawText(QRectF(0, y-10, 55, 20), Qt.AlignVCenter, f"{mid+span*(1-i/2):.{2 if span<.5 else 1}f}")
            if not values:
                return
            path = QPainterPath()
            prev = None
            for s in self.rows:
                x = w - (self.rows[-1]["t_ms"]-s["t_ms"])*(w-58)/30000
                y = 11 + h/2*(1-(s[self.key]-mid)/span)
                if prev is None or s["t_ms"]-prev>1600:
                    path.moveTo(x, y)
                else:
                    path.lineTo(x, y)
                prev = s["t_ms"]
            p.setPen(QPen(QColor(ACCENT), 2))
            p.drawPath(path)
            p.setBrush(QColor(ACCENT))
            p.drawEllipse(QPointF(x,y), 3, 3)


class Preview(QWidget):
    toggle = Signal()

    def __init__(self):
        super().__init__()
        self.setMinimumSize(320, 210)
        self.setToolTip("双击切换全屏，Esc 退出全屏")
        self.image = None
        self.message = "等待摄像头连接"
        self.stats = ""

    def mouseDoubleClickEvent(self, event):
        self.toggle.emit()

    def paintEvent(self, _):
        with QPainter(self) as p:
            p.setRenderHints(QPainter.Antialiasing | QPainter.SmoothPixmapTransform)
            clip = QPainterPath()
            clip.addRoundedRect(QRectF(self.rect()), 9, 9)
            p.setClipPath(clip)
            p.fillRect(self.rect(), QColor("#101f2a"))
            p.setPen(Qt.white)
            if self.image is None:
                p.drawText(self.rect(), Qt.AlignCenter, self.message)
                return
            size = self.image.size().scaled(self.size(), Qt.KeepAspectRatio)
            rect = QRectF(0, 0, size.width(), size.height())
            rect.moveCenter(QRectF(self.rect()).center())
            p.drawImage(rect, self.image)
            info = f"●  LIVE    {self.image.width()} × {self.image.height()}    {self.stats}".rstrip()
            area = QRectF(12, 12, 24 + p.fontMetrics().horizontalAdvance(info), 31)
            p.setPen(Qt.NoPen)
            p.setBrush(QColor(7, 24, 37, 195))
            p.drawRoundedRect(area, 7, 7)
            p.setPen(QColor("#d9fff3"))
            p.drawText(area, Qt.AlignCenter, info)
