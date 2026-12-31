"""Native Windows dashboard. Run with python -m brain.desktop."""
import argparse
import csv
from datetime import datetime
import io
import json
import os
from pathlib import Path
from queue import Empty, SimpleQueue
import sys
import threading
import time

from PySide6.QtCore import Qt, QTimer
from PySide6.QtGui import QImage, QShortcut
from PySide6.QtWidgets import (QApplication, QComboBox, QDialog, QFileDialog, QFrame,
    QGridLayout, QLineEdit, QMainWindow, QMessageBox, QPlainTextEdit,
    QProgressBar, QSlider, QVBoxLayout, QWidget)

from tools.robot_loop import api
from . import media
from .client import Client
from .devices import Device, parse_host
from .motion import MotionWindow
from .widgets import STYLE, Chart, Metric, Preview, button, card, icon, label, picture, row

METRICS = {"angle": ("车身倾角", "°"), "speed": ("轮速", "rad/s"), "yaw_angle": ("偏航角", "°")}
COLUMNS = ("t_ms", "balancing", "angle", "gyro", "speed", "distance", "wheel_speed",
           "yaw_angle", "yaw_gyro", "lqr_u", "yaw_output", "servo_l", "servo_r", "battery_flag", "rssi")


def combo(options, index=0):
    w = QComboBox()
    w.addItems(options)
    w.setCurrentIndex(index)
    return w


class Dashboard(QMainWindow):
    def __init__(self, robot, camera, *, client=None):
        super().__init__()
        self.setWindowTitle("WheelRobot  ·  轮足机器人控制台")
        self.setWindowIcon(icon("Logo", "white"))
        self.setStyleSheet(STYLE)
        self.robot, self.camera = robot, camera
        self.client = client
        self.previous = {}
        self.jobs = {}
        self.events = SimpleQueue()
        self.frame = None
        self.jpeg = None
        self.last_image_at = 0
        self.retry_at = 0
        self.paused = False
        self.full = False
        self.mic_thread = None
        self.motion = None
        self.audio_ready = False
        self.shell = QWidget()
        self.setCentralWidget(self.shell)
        layout = QVBoxLayout(self.shell)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(0)
        self.header = QFrame()
        self.header.setObjectName("header")
        header = QVBoxLayout(self.header)
        header.setContentsMargins(21, 11, 21, 11)
        self.nodes = [label() for _ in range(2)]
        self.connection = button("连接设置", "Settings2", self.settings)
        if client:
            self.connection.setEnabled(False)
            self.connection.setToolTip("通过 RobotBrain 启动参数设置设备地址")
        row(header, picture("Logo", 38, "white"), label("WheelRobot", "brand"),
            label("轮足机器人控制台"), None, *self.nodes,
            button("运动调试", "Gauge", self.open_motion, True), self.connection)
        layout.addWidget(self.header)
        self.grid = QGridLayout()
        self.grid.setSpacing(15)
        self.grid.setContentsMargins(18, 15, 18, 18)
        self.grid.setColumnStretch(0, 56)
        self.grid.setColumnStretch(1, 44)
        self.grid.setRowStretch(0, 1)
        layout.addLayout(self.grid, 1)
        self.build_video()
        self.build_robot()
        self.build_audio()
        if client:
            self.bottom.setEnabled(False)
            self.setWindowTitle("WheelRobot  ·  RobotBrain 只读客户端")
        QShortcut("Esc", self, activated=lambda: self.full and self.fullscreen())
        QShortcut("F11", self, activated=self.fullscreen)
        self.timer = QTimer(self, timeout=self.tick)
        self.status_timer = QTimer(self, timeout=self.refresh)
        self.timer.start(30)
        self.status_timer.start(250)
        self.refresh()
        area = self.screen().availableGeometry()
        self.resize(min(area.width()-20, 1320), min(area.height()-32, 800))

    def build_video(self):
        self.address = label()
        self.shot = button("拍照", "Camera", self.snapshot)
        self.shot.setEnabled(False)
        self.maximize = button("全屏", "Maximize", self.fullscreen)
        self.pause = button("暂停", "Pause", self.toggle_pause)
        self.left, box = card("实时画面", "Video", self.address, None, self.shot, self.pause, self.maximize)
        self.grid.addWidget(self.left, 0, 0, 2, 1)
        self.preview = Preview()
        self.preview.toggle.connect(self.fullscreen)
        box.addWidget(self.preview, 1)
        self.size_box = combo(["160 × 120", "320 × 240", "640 × 480", "800 × 600"], 1)
        self.mode = combo(["MJPEG 连续流", "JPEG 逐帧"])
        self.quality = combo(["清晰", "均衡", "省流"], 1)
        choices = QGridLayout()
        choices.setVerticalSpacing(5)
        for i, (name, field) in enumerate(zip(("分辨率", "传输方式", "JPEG 画质"),
                                                 (self.size_box, self.mode, self.quality))):
            choices.addWidget(label(name), 0, i)
            choices.addWidget(field, 1, i)
            choices.setColumnStretch(i, 1)
            field.currentIndexChanged.connect(self.restart_video)
        box.addLayout(choices)

    def build_robot(self):
        self.balance = label("", "tag")
        self.csv_btn = button("导出 CSV", "Download", self.export_csv)
        self.right, box = card("机器人状态", "Activity", self.balance, None, self.csv_btn)
        self.grid.addWidget(self.right, 0, 1)
        self.battery, self.rssi, self.uptime = label(), label(), label()
        self.bat_icon = picture("BatteryFull")
        row(box, self.bat_icon, self.battery, None, picture("Wifi", 17), self.rssi,
            None, picture("Clock3", 17), self.uptime, None)
        self.metrics = {k: Metric(*values) for k, values in METRICS.items()}
        for k, item in self.metrics.items():
            item.clicked.connect(lambda _, key=k: self.select_metric(key))
        self.metrics["yaw_angle"].setToolTip("IMU 积分角，会随时间漂移")
        buttons = row(box, *self.metrics.values())
        for i in range(3):
            buttons.setStretch(i, 1)
        self.metrics["angle"].setChecked(True)
        self.chart = Chart()
        box.addWidget(self.chart, 1)
        self.series, self.count = label(), label()
        row(box, picture("ChartSpline", 18), self.series, None, self.count, label("最近 30 秒"))
        self.select_metric("angle")

    def build_audio(self):
        self.sound = label("喇叭空闲")
        self.stop_btn = button("停止", "Square", self.stop_audio)
        self.bottom, box = card("语音与音频", "AudioLines", self.sound, None, self.stop_btn)
        self.grid.addWidget(self.bottom, 1, 1)
        self.listen = button("开始监听", "Headphones", self.toggle_mic)
        self.listen.setCheckable(True)
        self.side = combo(["左声道", "右声道"])
        self.side.currentIndexChanged.connect(self.change_side)
        self.meter = QProgressBar()
        self.meter.setFixedHeight(9)
        self.meter.setTextVisible(False)
        row(box, self.listen, self.side, picture("Mic", 17), self.meter)
        self.words = QPlainTextEdit()
        self.words.setPlaceholderText("输入要让机器人朗读的文字，最多 160 个字…")
        self.words.setFixedHeight(66)
        self.say = button("朗读", "Send", lambda: self.speak("speech", self.words.toPlainText().strip()), True)
        self.say.setStyleSheet("min-height:52px;")
        row(box, self.words, self.say)
        self.volume = QSlider(Qt.Horizontal)
        self.volume.setRange(0, 100)
        self.volume.setValue(50)
        self.volume.setMaximumWidth(145)
        self.percent = label("50%")
        self.percent.setMinimumWidth(38)
        self.volume.valueChanged.connect(lambda v: self.percent.setText(f"{v}%"))
        self.tone = button("提示音", None, lambda: self.speak("tone", ""))
        self.file = button("播放文件", "FolderOpen", self.play_file)
        self.file.setToolTip("选择文件后立即播放前 5 秒")
        row(box, picture("Volume2", 19), self.volume, self.percent, None, self.tone, self.file)

    def select_metric(self, key):
        self.chart.key = key
        self.chart.update()
        name, unit = METRICS[key]
        self.series.setText(f"{name} ({unit})")

    def update_robot(self, s):
        ready = s.get("robot_ready") and "t_ms" in s
        status = ("未连接" if not s else "BOOT" if s.get("role") == "boot" else
                  "维护模式" if s.get("maintenance") else "监测模式" if s.get("monitor_mode") else
                  "初始化" if not ready else "平衡中" if s.get("balancing") else
                  "低电待机" if s.get("battery_flag") == 3 else "待机")
        self.balance.setText(status)
        flag = s.get("battery_flag", 0)
        self.battery.setText({1: "电量充足", 2: "中等电量", 3: "电量低"}.get(flag, "电量未知"))
        self.battery.setStyleSheet("color:#bc4c27" if flag == 3 else "")
        self.bat_icon.setPixmap(icon({1: "BatteryFull", 3: "BatteryLow"}.get(flag, "BatteryMedium"),
                                     "#bc4c27" if flag == 3 else "#087e75").pixmap(20, 20))
        self.rssi.setText(f"{s['rssi']} dBm" if "rssi" in s else "—")
        t = s.get("uptime_ms", 0)//1000
        self.uptime.setText(f"{t//3600:02}:{t//60%60:02}:{t%60:02}" if s else "—")
        for key, metric in self.metrics.items():
            metric.number.setText(f"{s[key]:.{2 if key=='speed' else 1}f}" if ready and key in s else "—")
        self.chart.active = bool(ready and self.metrics.keys() <= s.keys())
        if self.chart.active:
            self.chart.add(s)
        else:
            self.chart.update()
        self.count.setText(f"{len(self.chart.rows)} 个采样点" if ready else "采样暂停")
        self.csv_btn.setEnabled(bool(self.chart.rows))

    def refresh(self):
        if self.client:
            snapshots = self.client.snapshots()
            robot, camera = snapshots["robot"], snapshots["camera"]
            for name, board in (("robot", robot), ("camera", camera)):
                key = board["generation"] if board["live"] else None
                if key != self.previous.get(name):
                    self.previous[name] = key
                    if name == "camera":
                        self.restart_video()
                    else:
                        self.chart.rows.clear()
                        if self.motion:
                            self.motion.reset_device()
            self.connection.setText("后台只读" if snapshots["connected"] else "后台离线")
            shared = snapshots["viewers"] > 1
            for field in (self.size_box, self.mode, self.quality):
                field.setEnabled(not shared)
                field.setToolTip("多个窗口共享视频，暂停其他预览后可换档" if shared else "")
        else:
            robot, camera = self.robot.snapshot(), self.camera.snapshot()
        for w, device, name in zip(self.nodes, (robot, camera), ("主板", "相机")):
            online = device["live"]
            w.setText("●  " + name + ("在线   " if online else "离线   "))
            w.setStyleSheet("color:#087e75" if online else "color:#889aaa")
            w.setToolTip(device["addr"] or device["message"])
        self.update_robot(robot["status"])
        if self.motion and self.motion.isVisible():
            self.motion.refresh()
        s = camera["status"]
        self.address.setText("共享预览" if self.client and shared else camera["addr"] or "")
        self.audio_ready = self.client is None and "audio" in s and s.get("role") == "app"
        self.audio_controls()
        if not self.audio_ready:
            self.end_mic()
            self.cancel("play")
            self.sound.setText("服务模式暂不支持音频" if self.client else "音频未连接")
        elif "play" not in self.jobs:
            self.sound.setText("音频异常" if s["audio"].get("error") else
                               "喇叭播放中" if s["audio"].get("playing") else "喇叭空闲")
        if not s.get("camera_ready") or self.paused or self.isMinimized():
            self.cancel("video")
            message = "等待摄像头连接"
            if self.client and not snapshots["connected"]:
                message = "等待 RobotBrain  ·  请先运行 py -m brain.service"
            self.blank("预览已暂停" if self.paused or self.isMinimized() else message)
        elif "video" not in self.jobs and time.monotonic() >= self.retry_at:
            for i in (2, 3):
                self.size_box.model().item(i).setEnabled(bool(s.get("psram")))
            if self.size_box.currentIndex() > 1 and not s.get("psram"):
                self.size_box.setCurrentIndex(1)
            settings = (self.size_box.currentText().split()[0], self.mode.currentIndex() == 0,
                        ("12", "22", "34")[self.quality.currentIndex()])
            self.blank("正在连接视频流…")
            if self.client:
                self.start("video", lambda token: self.client.video(camera["generation"], settings, token,
                           lambda data, stats: self.receive(token, data, stats),
                           lambda actual: self.events.put(("settings", token, actual, None))))
            else:
                self.start("video", lambda token: media.video(camera["addr"], settings, token,
                           lambda data, stats: self.receive(token, data, stats)))

    def start(self, name, fn):
        self.cancel(name)
        token = self.jobs[name] = threading.Event()

        def run():
            try:
                result = fn(token)
                self.events.put((name, token, result, None))
            except Exception as exc:
                self.events.put((name, token, None, str(exc)))
        worker = threading.Thread(target=run, daemon=True)
        if name == "mic":
            self.mic_thread = worker
        worker.start()

    def cancel(self, name):
        token = self.jobs.pop(name, None)
        if token:
            token.set()
            if name == "video" and self.client:
                self.client.stop_video()

    def receive(self, token, data, stats):
        if not token.is_set():
            self.frame = (token, data, stats, time.monotonic())

    def tick(self):
        # Coalesce frames so a slow paint never builds up a video queue.
        frame = self.frame
        now = time.monotonic()
        if (frame and frame[0] is self.jobs.get("video") and self.jpeg is not frame[1]
                and now - frame[3] < 2):
            image = QImage.fromData(frame[1], "JPEG")
            if not image.isNull():
                self.preview.image = image
                self.preview.message = ""
                self.jpeg, self.preview.stats, self.last_image_at = frame[1:]
                self.preview.update()
                self.shot.setEnabled(True)
        if self.jpeg and now - self.last_image_at >= 2:
            self.blank("视频更新超时，等待新画面…")
        while True:
            try:
                name, token, result, error = self.events.get_nowait()
            except Empty:
                break
            if name == "settings":
                if token is self.jobs.get("video"):
                    indices = (("160", "320", "640", "800").index(result[0]),
                               0 if result[1] else 1, ("12", "22", "34").index(result[2]))
                    for field, index in zip((self.size_box, self.mode, self.quality), indices):
                        field.blockSignals(True)
                        field.setCurrentIndex(index)
                        field.blockSignals(False)
                continue
            if name in ("level", "progress"):
                if token is self.jobs.get("mic"):
                    self.meter.setValue(result)
                if token is self.jobs.get("play"):
                    self.sound.setText(result)
                continue
            if token is not self.jobs.get(name):
                continue
            self.cancel(name)
            if name == "motion":
                self.motion.completed(result, error)
                continue
            if name == "video":
                self.blank((error or "视频断开") + "，正在重试")
                self.retry_at = time.monotonic()+1.5
                continue
            if name == "mic":
                self.end_mic()
            if name == "config" and not error:
                self.save("json", json.dumps(result, ensure_ascii=False, indent=2).encode())
            self.audio_controls()
            if error:
                QMessageBox.warning(self, "WheelRobot", error)

    def blank(self, text):
        self.preview.image = self.jpeg = self.frame = None
        self.preview.message = text
        self.preview.update()
        self.shot.setEnabled(False)

    def restart_video(self):
        self.cancel("video")
        self.retry_at = 0
        self.blank("预览已暂停" if self.paused else "正在连接视频流…")

    def toggle_pause(self):
        self.paused = not self.paused
        self.pause.setText("继续" if self.paused else "暂停")
        self.pause.setIcon(icon("Play" if self.paused else "Pause"))
        self.restart_video()

    def fullscreen(self):
        if not self.full:
            self.was_maximized = self.isMaximized()
            self.takeCentralWidget().hide()
            self.setCentralWidget(self.preview)
            self.preview.show()
            self.showFullScreen()
        else:
            self.takeCentralWidget()
            self.left.layout().insertWidget(1, self.preview, 1)
            self.setCentralWidget(self.shell)
            self.shell.show()
            self.preview.show()
            self.showMaximized() if self.was_maximized else self.showNormal()
        self.full = not self.full

    def changeEvent(self, event):
        super().changeEvent(event)
        if self.isMinimized() and hasattr(self, "listen"):
            self.end_mic()

    def end_mic(self):
        self.cancel("mic")
        self.listen.setChecked(False)
        self.listen.setText("开始监听")
        self.meter.setValue(0)

    def toggle_mic(self, checked):
        self.end_mic()
        if checked and self.audio_ready:
            addr = self.audio_addr()
            if not addr:
                return
            side = ("left", "right")[self.side.currentIndex()]
            self.listen.setChecked(True)
            self.listen.setText("关闭监听")
            self.start("mic", lambda token: media.monitor(addr, side, token,
                       lambda v: self.events.put(("level", token, v, None))))

    def change_side(self):
        if self.listen.isChecked():
            self.toggle_mic(True)

    def audio_addr(self):
        try:
            return self.camera.app()
        except RuntimeError as exc:
            self.refresh()
            QMessageBox.warning(self, "音频", str(exc))
            return None

    def audio_controls(self):
        for w in (self.listen, self.stop_btn, self.side):
            w.setEnabled(self.audio_ready)
        for w in (self.say, self.tone, self.file):
            w.setEnabled(self.audio_ready and "play" not in self.jobs and "stop" not in self.jobs)

    def play_file(self):
        path, _ = QFileDialog.getOpenFileName(self, "播放前 5 秒", "", "音频 (*.wav *.mp3 *.flac *.ogg)")
        if path:
            self.speak("file", path)

    def speak(self, kind, value):
        if kind == "speech" and not 1 <= len(value) <= 160:
            QMessageBox.information(self, "中文朗读", "请输入 1 至 160 个字")
            return
        if not self.audio_ready or "play" in self.jobs:
            return
        addr, volume = self.audio_addr(), self.volume.value()
        if not addr:
            return
        self.sound.setText("正在合成…" if kind == "speech" else "正在发送…")
        self.start("play", lambda token: media.play(addr, kind, value, volume, token,
                   lambda msg: self.events.put(("progress", token, msg, None))))
        self.audio_controls()

    def stop_audio(self):
        if self.client:
            return
        self.end_mic()
        self.cancel("play")
        addr = self.audio_addr()
        if not addr:
            return
        self.start("stop", lambda _: media.stop(addr))
        self.audio_controls()

    def save(self, suffix, data):
        filename = datetime.now().strftime("wheelrobot-%Y%m%d-%H%M%S.") + suffix
        dest, _ = QFileDialog.getSaveFileName(self, "保存到电脑", str(Path.home()/filename),
                                              f"{suffix.upper()} (*.{suffix})")
        if dest:
            try:
                Path(dest).write_bytes(data)
            except OSError as exc:
                QMessageBox.warning(self, "保存失败", str(exc))

    def snapshot(self):
        if self.jpeg:
            self.save("jpg", self.jpeg)

    def export_csv(self):
        self.save_csv(self.chart.rows)

    def save_csv(self, samples, extra=()):
        out = io.StringIO(newline="")
        writer = csv.DictWriter(out, COLUMNS + extra, extrasaction="ignore")
        writer.writeheader()
        writer.writerows(samples)
        self.save("csv", out.getvalue().encode("utf-8-sig"))

    def open_motion(self):
        if self.motion is None:
            self.motion = MotionWindow(self)
        self.motion.refresh()
        if self.motion.isMinimized():
            self.motion.showNormal()
        self.motion.show()
        self.motion.raise_()
        self.motion.activateWindow()

    def settings(self):
        if self.client:
            return
        dialog = QDialog(self)
        dialog.setWindowTitle("设备连接")
        dialog.setMinimumWidth(440)
        layout = QVBoxLayout(dialog)
        layout.setContentsMargins(20, 20, 20, 20)
        layout.setSpacing(12)
        hosts = []
        for dev, name in ((self.robot, "机器人主板  ·  HTTP 80"), (self.camera, "摄像头  ·  HTTP 8081")):
            state = dev.snapshot()
            s = state["status"]
            layout.addWidget(label(name, "title"))
            field = QLineEdit(state["host"])
            layout.addWidget(field)
            hosts.append(field)
            info = [state["addr"], s.get("running"), s.get("build"), s.get("sha256", "")[:10]]
            layout.addWidget(label("   ·   ".join(filter(None, info)) or state["message"]))
        layout.addWidget(label("填写局域网 IPv4 地址或默认设备名，无需端口。"))

        def defaults():
            hosts[0].setText("wheelrobot.local")
            hosts[1].setText("wheelcam.local")

        def connect():
            try:
                robot, camera = (parse_host(w.text()) for w in hosts)
            except ValueError:
                QMessageBox.warning(dialog, "地址错误", "请填写局域网 IPv4 地址或默认设备名")
                return
            self.end_mic()
            self.cancel("play")
            self.robot.reset(robot)
            if self.motion:
                self.motion.reset_device()
            self.camera.reset(camera)
            self.chart.rows.clear()
            self.restart_video()
            self.refresh()
            dialog.accept()

        def config():
            dialog.accept()
            self.start("config", lambda _: api(self.robot.app(), None, None, "/api/config", timeout=4))

        export = button("主板参数", "Download", config)
        export.setEnabled(self.robot.snapshot()["status"].get("role") == "app")
        row(layout, button("默认地址", None, defaults), export, None, button("重新连接", "RefreshCw", connect, True))
        dialog.exec()

    def closeEvent(self, event):
        if self.motion:
            self.motion.close()
        self.status_timer.stop()
        self.timer.stop()
        for name in list(self.jobs):
            self.cancel(name)
        if self.mic_thread:
            self.mic_thread.join(timeout=.4)
        if self.client:
            self.client.close()
        else:
            self.robot.close()
            self.camera.close()
        super().closeEvent(event)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--robot")
    parser.add_argument("--camera")
    parser.add_argument("--service", action="store_true", help="只连接本机 RobotBrain 服务")
    parser.add_argument("--motion", action="store_true", help="启动时打开运动调试子窗口")
    args = parser.parse_args()
    if args.service and (args.robot or args.camera):
        parser.error("请在 brain.service 启动时指定设备地址")
    app = QApplication(sys.argv[:1])
    app.setStyle("Fusion")
    app.styleHints().setColorScheme(Qt.ColorScheme.Light)
    client = Client() if args.service else None
    if client:
        client.start()
        devices = client.boards
    else:
        devices = [Device("robot", args.robot or os.environ.get("ROBOT_HOST", "wheelrobot.local")),
                   Device("camera", args.camera or os.environ.get("CAMERA_HOST", "wheelcam.local"))]
        for dev in devices:
            threading.Thread(target=dev.run, daemon=True).start()
    window = Dashboard(*devices, client=client)
    window.show()
    if args.motion:
        window.open_motion()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
