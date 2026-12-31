"""Non-modal motion diagnostics. All reads and writes share the dashboard's device."""
from copy import deepcopy
import json
import statistics

from PySide6.QtCore import Qt
from PySide6.QtWidgets import (QComboBox, QDialog, QGridLayout, QHBoxLayout, QLineEdit,
                               QMessageBox, QTabWidget, QVBoxLayout, QWidget)

from . import tuning
from .widgets import Chart, button, card, label, row

CHANNELS = {
    "angle": "俯仰角  °", "angle_zeropoint": "平衡零点  °", "error": "俯仰偏差  °",
    "gyro": "俯仰角速度  °/s", "speed": "合成轮速  rad/s", "distance": "合成轮角  rad",
    "yaw_angle": "偏航积分角  °", "yaw_gyro": "偏航角速度  °/s",
    "lqr_u": "平衡输出", "yaw_output": "转向输出",
    "servo_l": "左舵机指令  °", "servo_r": "右舵机指令  °",
}


class Trace(QWidget):
    def __init__(self, channel):
        super().__init__()
        box = QVBoxLayout(self)
        box.setContentsMargins(0, 0, 0, 0)
        box.setSpacing(6)
        self.pick = QComboBox()
        for key, name in CHANNELS.items():
            self.pick.addItem(name, key)
        self.pick.setCurrentText(CHANNELS[channel])
        self.value = label("—", "title")
        self.chart = Chart()
        self.summary = label()
        row(box, self.pick, None, self.value)
        box.addWidget(self.chart, 1)
        box.addWidget(self.summary)
        self.pick.currentIndexChanged.connect(self.redraw)
        self.samples = []
        self.active = False

    def redraw(self):
        key = self.pick.currentData()
        self.chart.key = key
        self.chart.active = self.active
        self.chart.rows = [p for p in self.samples if key in p]
        self.chart.update()
        values = [p[key] for p in self.chart.rows]
        self.value.setText(f"{values[-1]:.3f}" if values and self.active else "—")
        self.summary.setText(
            f"最小  {min(values):.3f}      最大  {max(values):.3f}      均值  {statistics.fmean(values):.3f}"
            if values else "等待采样")


class MotionWindow(QDialog):
    def __init__(self, dashboard):
        super().__init__(dashboard, Qt.Window)
        self.setWindowTitle("运动调试  ·  WheelRobot")
        self.host = dashboard
        self.device = dashboard.robot
        self.identity = self.base = self.initial = self.pending = None
        self.auto_read = True
        self.active = self.dirty = False
        self.invalid = ""
        self.diff = []
        self.block = "等待连接"
        self.samples = []
        self.fields = {}
        self.setStyleSheet("""
            QTabWidget::pane { border:0; border-top:1px solid #dce5eb; }
            QTabBar::tab { background:white; padding:10px 12px; color:#637988; }
            QTabBar::tab:selected { color:#087e75; border-bottom:2px solid #087e75; }
            QLineEdit { padding:4px 6px; min-height:20px; }
        """)
        root = QVBoxLayout(self)
        root.setContentsMargins(16, 15, 16, 15)
        root.setSpacing(13)
        self.mode = label("", "tag")
        self.link = label()
        self.info = label()
        row(root, label("运动调试", "title"), self.mode, self.link, None, self.info)
        columns = QHBoxLayout()
        columns.setSpacing(14)
        root.addLayout(columns, 1)
        self.freeze = button("冻结", "Pause", self.toggle_freeze)
        self.freeze.setCheckable(True)
        self.csv = button("导出 CSV", "Download", self.export_csv)
        panel, box = card("实时曲线", "ChartSpline", None, self.freeze, self.csv)
        columns.addWidget(panel, 1)
        self.traces = [Trace("angle"), Trace("speed")]
        for trace in self.traces:
            box.addWidget(trace, 1)
        self.caption = label()
        row(box, self.caption, None, label("最近 30 秒"))
        self.reload_btn = button("重新读取", "RefreshCw", self.reload)
        self.backup = button("导出参数", "Download", self.export_config)
        self.backup.setToolTip("导出最近回读的主板运行配置，不包含未发送的编辑")
        panel, box = card("运动参数", "SlidersHorizontal", None, self.reload_btn, self.backup)
        if self.host.client:
            panel.setEnabled(False)
        columns.addWidget(panel, 1)
        self.tabs = QTabWidget()
        box.addWidget(self.tabs, 1)
        for group, name in tuning.HEIGHTS.items():
            page = QWidget()
            grid = QGridLayout(page)
            grid.setHorizontalSpacing(8)
            grid.setVerticalSpacing(7)
            grid.addWidget(label("控制项"), 0, 0)
            for col, term in enumerate("pid", 1):
                grid.addWidget(label(term.upper()), 0, col, Qt.AlignCenter)
            for i, axis in enumerate(tuning.AXES):
                grid.addWidget(label(axis), i+1, 0)
                for col, term in enumerate("pid", 1):
                    grid.addWidget(self.field(f"{group}_{term}", i), i+1, col)
            grid.addWidget(label("第七项未参与当前控制计算，写入时保留原值。"), 7, 0, 1, 4)
            grid.setRowStretch(8, 1)
            self.tabs.addTab(page, name+" PID")
        keys = list(tuning.SCALARS)
        for title, subset in (("基础", keys[:8]), ("平滑", keys[8:])):
            page = QWidget()
            grid = QGridLayout(page)
            grid.setVerticalSpacing(6)
            for i, key in enumerate(subset):
                name, low, high = tuning.SCALARS[key]
                grid.addWidget(label(name), i, 0)
                grid.addWidget(self.field(key), i, 1)
                grid.addWidget(label(f"{low:g} ～ {high:g}"), i, 2)
            grid.setRowStretch(len(subset), 1)
            self.tabs.addTab(page, title)
        self.notice = label("等待主板连接")
        self.notice.setWordWrap(True)
        self.notice.setMinimumHeight(36)
        box.addWidget(self.notice)
        self.undo = button("撤销编辑", None, lambda: self.fill(self.base))
        self.restore = button("载入初值", None, lambda: self.fill(self.initial))
        self.restore.setToolTip("将本次连接首次读取的参数填入编辑区，需另行确认发送")
        self.trial = button("临时试调", None, lambda: self.submit(False), True)
        self.persist = button("写入保存", None, lambda: self.submit(True))
        row(box, self.undo, self.restore, None, self.trial, self.persist)
        self.guard = label()
        row(root, self.guard, None, label("冻结只影响曲线，主板控制保持运行"))
        for btn in self.findChildren(type(self.trial)):
            btn.setAutoDefault(False)
        area = self.screen().availableGeometry()
        self.resize(min(1170, area.width()-30), min(710, area.height()-60))

    def done(self, result):
        # A confirmed submission may already be on the wire. Cancel pending preflight work.
        if self.pending in ("trial", "persist"):
            self.host.cancel("motion")
            self.pending = self.base = None
            self.auto_read = True
        super().done(result)

    def field(self, key, index=None):
        entry = QLineEdit()
        entry.setAlignment(Qt.AlignCenter)
        entry.setMinimumWidth(60)
        entry.setMaxLength(12)
        entry.setToolTip(key if index is None else f"{key}[{index}]   ·   0 ～ 2，最多三位小数")
        entry.textChanged.connect(self.edited)
        self.fields[key, index] = entry
        return entry

    def fill(self, config):
        for (key, i), field in self.fields.items():
            field.blockSignals(True)
            value = config[key] if i is None else config[key][i]
            field.setText(f"{value:.3f}".rstrip("0").rstrip("."))
            field.blockSignals(False)
        self.edited()

    def edited(self):
        if not self.base:
            return
        self.target = deepcopy(self.base)
        self.invalid = ""
        for (key, i), field in self.fields.items():
            try:
                value = float(field.text())
            except ValueError:
                value = None
                self.invalid = "请填写有效数值"
            if i is None:
                self.target[key] = value
            else:
                self.target[key][i] = value
            original = self.base[key] if i is None else self.base[key][i]
            field.setStyleSheet("background:#fff5da; border:1px solid #e4b54a;" if original != value else "")
        if not self.invalid:
            try:
                _, self.diff = tuning.differences(self.base, self.target)
            except ValueError as exc:
                self.invalid = str(exc)
        self.dirty = bool(self.invalid or self.diff)
        self.notice.setText(self.invalid or (f"已修改 {len(self.diff)} 项，尚未发送" if self.diff else
                            "与主板当前配置一致。临时试调重启失效，写入保存会覆盖全部配置。"))
        self.controls()

    def toggle_freeze(self):
        self.freeze.setText("继续" if self.freeze.isChecked() else "冻结")
        self.refresh()

    def export_csv(self):
        self.host.save_csv(self.samples, ("angle_zeropoint", "error"))

    def export_config(self):
        self.host.save("json", json.dumps(self.base, indent=2).encode())

    def reload(self):
        if self.host.client:
            return
        if self.base and self.dirty and QMessageBox.question(
                self, "重新读取", "丢弃当前未发送的编辑并重新读取？",
                QMessageBox.Yes | QMessageBox.No, QMessageBox.No) != QMessageBox.Yes:
            return
        if not self.identity or not self.active:
            return
        addr = self.identity[0]
        self.auto_read = False
        self.pending = "read"
        self.notice.setText("正在读取主板参数…")
        self.controls()
        self.host.start("motion", lambda _: tuning.read_config(addr))

    def submit(self, persist):
        if self.host.client or not self.base or self.invalid or self.block or self.pending:
            return
        base, target, identity = self.base, self.target, self.identity
        title = "写入保存" if persist else "临时试调"
        dialog = QMessageBox(self)
        dialog.setWindowTitle(title)
        dialog.setIcon(QMessageBox.Warning)
        dialog.setText(f"确认对 {identity[0]} 执行{title}？请支稳车身，确保手柄回中。")
        note = ("会将主板整套当前参数存入 NVS，包括此前的临时调整。" if persist else
                "立即更新运行参数，重启后恢复上次保存的配置。")
        lines = list(self.diff)
        if persist:
            try:
                _, previous = tuning.differences(self.initial, base)
            except ValueError:
                previous = ["检测到其他工具修改的参数，请先导出主板当前配置并核对。"]
            if previous:
                lines.extend(["主板现值相对首次读取的变化", *previous])
        dialog.setInformativeText(note+"错误参数可能导致下次扶正失稳。\n\n"+
                                  ("\n".join(lines[:8]) or "当前编辑与主板运行参数相同"))
        if len(lines) > 8:
            dialog.setDetailedText("\n".join(lines))
        dialog.setStandardButtons(QMessageBox.Yes | QMessageBox.Cancel)
        dialog.setDefaultButton(QMessageBox.Cancel)
        if dialog.exec() != QMessageBox.Yes:
            return
        if identity != self.identity or self.block or not self.base:
            return
        self.pending = "persist" if persist else "trial"
        self.notice.setText("正在核对主板状态、发送并回读…")
        self.controls()
        self.host.start("motion", lambda token: tuning.apply_config(
            self.device, identity, base, target, persist, token))

    def completed(self, result, error):
        operation, self.pending = self.pending, None
        if error:
            self.notice.setText("操作未验证，请重新读取。"+error[:100])
            self.base = None
        else:
            self.base = result
            if self.initial is None:
                self.initial = deepcopy(result)
            self.fill(result)
            if operation == "trial":
                self.notice.setText("临时试调已回读一致。重启后恢复上次保存的配置。")
            if operation == "persist":
                self.notice.setText("主板已确认保存，运行值回读一致。重启后可复核持久化结果。")
        self.controls()

    def controls(self):
        loaded = self.base is not None and not self.pending
        writable = loaded and not self.block and not self.invalid
        self.reload_btn.setEnabled(bool(not self.host.client and self.active and not self.pending))
        self.backup.setEnabled(loaded)
        self.tabs.setEnabled(loaded)
        self.undo.setEnabled(loaded and self.dirty)
        self.restore.setEnabled(loaded)
        self.trial.setEnabled(writable and self.dirty)
        self.persist.setEnabled(writable)

    def reset_device(self):
        self.host.cancel("motion")
        self.pending = self.identity = self.base = self.initial = None
        self.auto_read = True
        for field in self.fields.values():
            field.clear()
            field.setStyleSheet("")
        self.notice.setText("等待主板连接")
        self.samples = []
        self.freeze.setChecked(False)
        self.freeze.setText("冻结")

    def refresh(self):
        device = self.device.snapshot()
        s = device["status"]
        active = device["live"] and s.get("role") == "app" and device["age"] < 1.5
        self.active = active
        identity = (device["addr"], s.get("sha256"), self.device.generation) if active else None
        if identity and self.identity and identity != self.identity:
            self.reset_device()
        if identity:
            self.identity = identity
        if self.host.client:
            self.block = "后台只读模式  ·  仅显示运动曲线"
            self.notice.setText("参数读取和试调暂未接入服务。")
        elif not active:
            self.block = "遥测离线或超时，暂停发送"
        else:
            self.block = tuning.inhibit(s)
        self.mode.setText(self.host.balance.text() if active else "未连接")
        self.link.setText(device["addr"] or device["message"])
        self.info.setText(f"{self.host.battery.text()}     {self.host.rssi.text()}     {self.host.uptime.text()}")
        self.guard.setText(self.block or "待机可调参  ·  发送前请支稳车身，手柄回中")
        self.guard.setStyleSheet("color:#b16b23;" if self.block else "color:#087e75;")
        if not self.freeze.isChecked():
            self.samples = [{**p, "error": p["angle"]-p["angle_zeropoint"]}
                            for p in self.host.chart.rows if "angle_zeropoint" in p]
        for trace in self.traces:
            trace.samples = self.samples
            trace.active = self.freeze.isChecked() or (active and self.host.chart.active)
            trace.redraw()
        self.caption.setText(("已冻结" if self.freeze.isChecked() else "采样") + f"  ·  {len(self.samples)} 点")
        self.csv.setEnabled(bool(self.samples))
        if not self.host.client and self.auto_read and active and s.get("robot_ready"):
            self.reload()
        self.controls()
