# SPDX-License-Identifier: MIT
"""Desktop instrument workflow over the existing EES331 command and frame protocol."""

from collections import deque
from concurrent.futures import ThreadPoolExecutor
import csv
from dataclasses import dataclass, field
import json
import math
from pathlib import Path
import shutil
import time

import protocol
import scope_board_boot
import scope_serial as scope


DIVISIONS = 10
RECORD_FRAME = 1024
BUCKETS = 1024
TIMEBASES = (5e-5, 1e-4, 2e-4, 5e-4, .001, .002, .005, .01, .02, .05, .1)

# ★ 电压显示不是"做不到"，而是要分清"标称"和"实测校准":
#   板级事实：XADC 辅助通道（AD11/AD6）量程 0–1 V，12 位码 0..4095
#   （board/xadc_sampler.sv 与 board/meas_unit.sv 的换算；1 码 = 244.14 µV）。
#   所以默认就按这个标称量程显示电压；用户在「电压校准…」里填实测增益/零点后
#   才标"已校准"。原始码（LSB）一直可选，CSV 导出始终保留原始码。
ADC_FULL_SCALE_V = 1.0
ADC_CODES = 4096
NOMINAL_V_PER_CODE = ADC_FULL_SCALE_V / ADC_CODES


def time_label(seconds):
    return f"{seconds * 1e6:g} µs" if seconds < .001 else f"{seconds * 1e3:g} ms"


def sampling_plan(seconds_per_div, base_rate):
    """Keep as many samples as possible across the requested ten divisions."""
    span = seconds_per_div * DIVISIONS
    rate = min(256, max(1, math.ceil(span * base_rate / 1023)))
    points = min(1024, max(16, math.ceil(span * base_rate / rate) + 1))
    return rate, points


def periodic_alignment(values, fs):
    """Return frequency and the fractional index of the first reliable rising edge."""
    if len(values) < 16:
        return 0.0, None
    low, high = min(values), max(values)
    if high - low < 8:
        return 0.0, None
    middle = (low + high) / 2
    deadband = max(3, (high - low) * .04)
    armed, crossing, crossings = False, None, []
    for i, (before, after) in enumerate(zip(values, values[1:])):
        if before < middle - deadband:
            armed, crossing = True, None
        if armed and before < middle <= after:
            crossing = i + (middle - before) / (after - before)
        if crossing is not None and after >= middle + deadband:
            crossings.append(crossing)
            armed, crossing = False, None
    if len(crossings) < 2:
        return 0.0, None
    period = (crossings[-1] - crossings[0]) / (len(crossings) - 1)
    if period < 2 or any(abs((b - a) - period) > .25 * period for a, b in zip(crossings, crossings[1:])):
        return 0.0, None
    hz = fs / period
    _, amplitudes = scope.fft_spectrum(values, fs)
    peak_bin = round(len(values) / period)
    power = amplitudes ** 2
    # The sampled crossings can also come from noise. Confirm that they agree
    # with a resolved spectral component before presenting a frequency.
    band = power[max(1, peak_bin - 1):peak_bin + 2].sum()
    return (hz, crossings[0]) if band > .3 * power[1:].sum() else (0.0, None)


def estimate_frequency(values, fs):
    return periodic_alignment(values, fs)[0]


@dataclass
class Command:
    words: tuple
    reply: str = "ok"
    frames: int = 0
    timeout: float = 5.0
    status: str = ""
    received: list = field(default_factory=list, init=False)
    result: dict = field(default_factory=dict, init=False)
    complete: bool = field(default=False, init=False)

    def accept(self, frame, event):
        if self.complete:
            return
        if frame is not None and self.frames and len(self.received) < self.frames:
            self.received.append(frame)
            self.complete = self.reply == "frame" and len(self.received) == self.frames
        if event["type"] == "reply" and event["kind"] == self.reply:
            if self.reply != "ok" or event.get("cmd") == self.words[0]:
                self.result = event["kv"]
                self.complete = True


@dataclass
class DeepRecord:
    samples: list
    fs: int
    channel: int
    trigger_index: int | None
    minimum: list = field(default_factory=list)
    maximum: list = field(default_factory=list)
    envelope_source: str = ""
    raw: bytes = b""
    settings: dict = field(default_factory=dict)

    @classmethod
    def read(cls, frames, trailer, fs):
        n = trailer.get("n")
        count = trailer.get("frames")
        if (not isinstance(n, int) or not 2 * RECORD_FRAME <= n <= 128 * RECORD_FRAME
                or n % RECORD_FRAME or count != n // RECORD_FRAME or not fs):
            raise ValueError("深记录收尾信息无效")
        cls.check_frames(frames, count, "raw")
        if trailer.get("mode") not in ("t", "f"):
            raise ValueError("深记录缺少采集方式")
        # The firmware reads offsets relative to the record start. The reported
        # trig field is a physical ring pointer, not an offset in these frames.
        trigger_index = n - RECORD_FRAME if trailer["mode"] == "t" else None
        return cls([value for frame in frames for value in frame["values"]],
                   fs, frames[0]["ch"], trigger_index)

    @staticmethod
    def check_frames(frames, count, encoding, channel=None, start_seq=None):
        if len(frames) != count or not frames:
            raise ValueError("记录帧数不完整")
        channel = frames[0]["ch"] if channel is None else channel
        start_seq = frames[0]["seq"] if start_seq is None else start_seq
        for i, frame in enumerate(frames):
            if (frame.get("encoding") != encoding or frame["ns"] != RECORD_FRAME
                    or frame["ch"] != channel or frame["seq"] != (start_seq + i) & 0xFFFFFFFF
                    or not frame.get("crc_ok") or any(v > 4095 for v in frame["values"])):
                raise ValueError("记录帧有缺失、校验错误或通道不一致")

    def verify_envelope(self, frames, trailer, source, start_seq=None):
        self.check_frames(frames, 2, "env", self.channel, start_seq)
        group = len(self.samples) // BUCKETS
        if (trailer.get("n"), trailer.get("buckets"), trailer.get("groups")) != (
                len(self.samples), BUCKETS, group):
            raise ValueError("包络与原始记录的点数不匹配")
        pairs = [value for frame in frames for value in frame["values"]]
        low, high = protocol.split_envelope(pairs)
        for b, (minimum, maximum) in enumerate(zip(low, high)):
            block = self.samples[b * group:(b + 1) * group]
            if (min(block), max(block)) != (minimum, maximum):
                raise ValueError(f"第 {b + 1} 桶包络与原始样点不一致")
        self.minimum, self.maximum, self.envelope_source = low, high, source

    def write(self, folder):
        folder = Path(folder)
        origin = self.trigger_index or 0
        with (folder / "waveform.csv").open("w", encoding="utf-8-sig", newline="") as handle:
            writer = csv.writer(handle)
            writer.writerow(("sample_index", "time_s", "adc_code"))
            writer.writerows((i, f"{(i - origin) / self.fs:.10g}", v)
                             for i, v in enumerate(self.samples))
        if self.minimum:
            group = len(self.samples) // BUCKETS
            with (folder / "envelope.csv").open("w", encoding="utf-8-sig", newline="") as handle:
                writer = csv.writer(handle)
                writer.writerow(("bucket", "start_time_s", "end_time_s", "min_code", "max_code"))
                writer.writerows((i, f"{(i * group - origin) / self.fs:.10g}",
                                  f"{((i + 1) * group - 1 - origin) / self.fs:.10g}", low, high)
                                 for i, (low, high) in enumerate(zip(self.minimum, self.maximum)))
        if self.raw:
            (folder / "capture.bin").write_bytes(self.raw)
        metadata = dict(self.settings, sampling_rate=self.fs, channel=self.channel,
                        samples=len(self.samples), trigger_index=self.trigger_index,
                        envelope_source=self.envelope_source)
        (folder / "settings.json").write_text(json.dumps(metadata, ensure_ascii=False, indent=2),
                                               encoding="utf-8")


STYLE = """
QMainWindow, QDialog, QWidget#instrument { background: #101824; color: #e9f1fa; }
QLabel { color: #e9f1fa; }
QLabel#product { font-size: 24px; font-weight: 700; }
QLabel#section { color: #a4bbd0; font-weight: 600; }
QLabel#reading { color: #eaf6ff; font-size: 16px; font-weight: 600; }
QLabel#secondary { color: #9bb0c5; }
QWidget#panel, QFrame#toolbar { background: #192638; border-radius: 8px; }
QPushButton, QComboBox, QSpinBox, QDoubleSpinBox, QLineEdit {
    color: #e9f1fa; background: #24354b; border: 1px solid #3b526b;
    border-radius: 5px; min-height: 27px; padding: 3px 8px;
}
QPushButton:hover, QComboBox:hover { background: #324861; }
QPushButton:focus, QComboBox:focus, QSpinBox:focus, QLineEdit:focus { border-color: #60dce7; }
QPushButton:disabled, QComboBox:disabled, QSpinBox:disabled, QLineEdit:disabled { color: #8c9caf; }
QPushButton#primary { background: #63dce5; color: #081e26; font-weight: 700; border-color: #63dce5; }
QPushButton#primary:disabled { background: #324861; color: #9caec0; border-color: #3b526b; }
QTabWidget::pane { border: 0; }
QTabBar::tab { color: #a4bbd0; padding: 9px 20px; border-bottom: 2px solid #293b50; }
QTabBar::tab:selected { color: #eaf6ff; border-color: #63dce5; }
QPlainTextEdit { background: #111a26; color: #ccdbe9; border: 1px solid #3b526b; }
QProgressBar { color: #e9f1fa; background: #111a26; border: 1px solid #3b526b; text-align: center; }
QProgressBar::chunk { background: #247480; }
QCheckBox { color: #e9f1fa; }
QToolTip { background: #eef6ff; color: #111a26; }
QMenu { background: #192638; color: #e9f1fa; }
QMenu::item:selected { background: #324861; }
QComboBox QAbstractItemView { background: #192638; color: #e9f1fa; selection-background-color: #324861; }
"""


def run_instrument(args, pg, QtCore, QtGui, QtWidgets):
    import numpy as np

    source = scope.make_source(args)
    try:
        transport = scope.make_transport(args, source)
    except (Exception, SystemExit):
        source.close()
        raise
    app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])
    families = QtGui.QFontDatabase.families()
    for family in ("Microsoft YaHei UI", "Microsoft YaHei", "Noto Sans CJK SC"):
        if family in families:
            app.setFont(QtGui.QFont(family, 10))
            break
    model = scope.ScopeModel(fs=args.fs, keep=2)
    sim = args.sim
    replay = bool(getattr(args, "replay_path", None))
    controllable = not isinstance(transport, scope.DryRunTransport)
    read_only = not (controllable or sim or replay)

    class Instrument(QtWidgets.QMainWindow):
        def __init__(self):
            super().__init__()
            self.setWindowTitle("EES-331 示波器" + (" · 模拟演示" if sim else ""))
            self.setStyleSheet(STYLE)
            self.resize(1240, 780)
            self.settings = QtCore.QSettings("EES331", "Scope")
            self.version = {}
            self.board_ready = sim
            self.probed = False
            self.opened_at = time.monotonic()
            self.running = sim or replay or read_only
            self.capture_live = False
            self.frame = None
            self.display_origin = 0.0
            self.frame_fs = args.fs
            self.frame_timebase = .0002
            self.current_period = 312
            self.demo_position = 0
            self.demo_last = 0.0
            self.record = None
            self.record_bytes = None
            self.replay_frames = deque(maxlen=130)
            self.replay_info = self.load_replay_info() if replay else {}
            self.workflow = None
            self.pending = None
            self.deadline = 0.0
            self.action = ""
            self.source_error = False
            self.closed = False
            self.closing = False
            self.boot_executor = None
            self.boot_future = None
            self.boot_phase = ""
            self.banner_deadline = None
            self.build_ui()
            self.calibrate_button.setText(self.calibrate_button_text(args.ch))
            self.update_unit_note(args.ch)
            self.log.appendPlainText(source.describe() + "\n" + transport.describe())
            if isinstance(transport, scope.MailboxTransport) and not transport.ready:
                self.notice.setText("等待板卡启动信息。也可在数据源中选择本次固件的启动抓包。")
            self.update_controls()
            self.timer = QtCore.QTimer(self)
            self.timer.timeout.connect(self.tick)
            self.timer.start(30)
            if isinstance(transport, scope.MailboxTransport) and getattr(args, "auto_boot", False):
                self.boot_executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix="board-startup")
                self.start_boot("check", scope_board_boot.pl_configured, args.xsdb)

        def start_boot(self, phase, task, *task_args):
            self.boot_phase = phase
            message = ("正在通过 USB-JTAG 检查 FPGA 配置状态" if phase == "check"
                       else "FPGA 尚未配置 · 正在下载位流并启动 ARM 固件")
            self.connection_label.setText("检查板卡" if phase == "check" else "正在下载")
            self.notice.setText(message)
            self.log.appendPlainText(message)
            self.boot_future = self.boot_executor.submit(task, *task_args)
            self.update_controls()

        def finish_boot(self):
            future, self.boot_future = self.boot_future, None
            try:
                result = future.result()
                if self.boot_phase == "check" and not result:
                    if self.source_error:
                        raise RuntimeError("控制台串口已断开，请重新连接板卡。")
                    if not args.boot_dir:
                        raise ValueError("FPGA 尚未配置。请在数据源设置中选择解压后的板卡发布目录。")
                    source.read(65536)
                    transport.wait_for_new_banner()
                    model.decoder.reset()
                    self.start_boot("download", scope_board_boot.download_release, args.xsdb, args.boot_dir)
                    return
                self.connection_label.setText("等待固件响应")
                message = ("下载完成 · 正在验证固件和采集逻辑" if self.boot_phase == "download"
                           else "FPGA 已配置 · 正在验证固件和采集逻辑")
                self.notice.setText(message)
                self.log.appendPlainText(message)
                self.banner_deadline = time.monotonic() + 12
            except Exception as exc:
                self.probed = True
                self.connection_label.setText("无法确认板卡状态" if self.boot_phase == "check" else "下载失败")
                self.notice.setText(str(exc))
                self.log.appendPlainText(str(exc))
            self.update_controls()

        def load_replay_info(self):
            path = Path(args.replay_path)
            if path.name != "capture.bin":
                return {}
            try:
                data = json.loads(path.with_name("settings.json").read_text("utf-8"))
                if isinstance(data, dict):
                    return data
            except (OSError, ValueError):
                pass
            return {}

        def button(self, text, callback, row, primary=False):
            button = QtWidgets.QPushButton(text)
            if primary:
                button.setObjectName("primary")
            button.clicked.connect(callback)
            row.addWidget(button)
            return button

        def label(self, text, style="secondary"):
            label = QtWidgets.QLabel(text)
            label.setObjectName(style)
            return label

        def combo(self, entries, default=None):
            box = QtWidgets.QComboBox()
            for text, value in entries:
                box.addItem(text, value)
            index = box.findData(default)
            if index >= 0:
                box.setCurrentIndex(index)
            return box


        def set_amplitude_label(self, plot, unit):
            # ★ 用 pyqtgraph 的 units 参数而不是把单位写进文本：V 档它会自动选 SI 前缀
            #   （0.2…0.8 V 显示成 200…800 mV，标签写「幅度 (mV)」），而不是
            #   「幅度 (V)(x0.001)」这种要用户自己换算的写法。LSB 档关掉自动前缀，
            #   免得出「4.1 kLSB」。
            if unit == "V":
                plot.setLabel("left", "幅度", units="V")
                plot.getAxis("left").enableAutoSIPrefix(True)
            else:
                plot.setLabel("left", "幅度 (LSB)")
                plot.getAxis("left").enableAutoSIPrefix(False)

        def plot(self, name, ylabel="幅度 (LSB)", xlabel="时间 (s)"):
            plot = pg.PlotWidget(background="#0b1420")
            plot.setObjectName(name)
            plot.showGrid(x=True, y=True, alpha=.23)
            plot.setLabel("left", ylabel)
            if xlabel == "时间 (s)":
                plot.setLabel("bottom", "时间", units="s")
            else:
                plot.setLabel("bottom", xlabel)
            for axis_name in ("left", "bottom"):
                axis = plot.getAxis(axis_name)
                axis.setPen("#60768c")
                axis.setTextPen("#b3c6d9")
            return plot

        def panel(self):
            panel = QtWidgets.QWidget()
            panel.setObjectName("panel")
            layout = QtWidgets.QVBoxLayout(panel)
            layout.setContentsMargins(16, 15, 16, 15)
            layout.setSpacing(9)
            return panel, layout

        def form_row(self, form, name, widget):
            label = self.label(name, "section")
            label.setBuddy(widget)
            form.addRow(label, widget)

        def build_ui(self):
            central = QtWidgets.QWidget()
            central.setObjectName("instrument")
            root = QtWidgets.QVBoxLayout(central)
            root.setContentsMargins(20, 15, 20, 15)
            root.setSpacing(11)
            header = QtWidgets.QHBoxLayout()
            header.addWidget(self.label("EES-331 示波器", "product"))
            header.addStretch()
            self.connection_label = self.label("模拟信号" if sim else "抓包回放" if replay
                                               else "只读连接" if read_only else "等待板卡响应")
            header.addWidget(self.connection_label)
            if getattr(args, "desktop", False):
                self.button("数据源…", self.change_source, header)
            self.diagnostics_button = self.button("设备诊断", self.toggle_diagnostics, header)
            root.addLayout(header)
            self.pages = QtWidgets.QTabWidget()
            self.make_scope_page()
            self.make_record_page()
            self.pages.currentChanged.connect(self.update_controls)
            root.addWidget(self.pages, 1)
            self.diagnostics, diagnostic_layout = self.panel()
            commands = QtWidgets.QHBoxLayout()
            self.probe_button = self.button("读取版本和状态", self.probe, commands)
            self.command_text = QtWidgets.QLineEdit()
            self.command_text.setPlaceholderText("输入固件命令 · Enter 发送")
            self.command_text.returnPressed.connect(self.manual_command)
            commands.addWidget(self.command_text, 1)
            diagnostic_layout.addLayout(commands)
            self.log = QtWidgets.QPlainTextEdit(readOnly=True)
            self.log.setMaximumBlockCount(300)
            self.log.setFixedHeight(94)
            diagnostic_layout.addWidget(self.log)
            self.diagnostics.hide()
            root.addWidget(self.diagnostics)
            self.notice = self.label("模拟采集中" if sim else "回放中" if replay
                                     else "等待板卡发送波形" if read_only else "连接后可开始采集")
            self.notice.setWordWrap(True)
            root.addWidget(self.notice)
            self.setCentralWidget(central)

        def make_scope_page(self):
            page = QtWidgets.QWidget()
            layout = QtWidgets.QVBoxLayout(page)
            toolbar = QtWidgets.QHBoxLayout()
            self.run_button = self.button("运行", self.toggle_run, toolbar, primary=True)
            self.frame_button = self.button("抓取一帧", self.capture_frame, toolbar)
            self.button("自动缩放", self.autoscale, toolbar)
            self.cursor_button = self.button("游标", self.toggle_cursors, toolbar)
            self.cursor_button.setCheckable(True)
            self.fft_button = self.button("频谱", self.toggle_fft, toolbar)
            self.fft_button.setCheckable(True)
            self.sync_display = QtWidgets.QCheckBox("显示同步")
            self.sync_display.setToolTip("自由采集时，把周期波形的上升沿对齐到显示起点。原始样点和导出时间保持原样。")
            self.sync_display.toggled.connect(self.draw_scope)
            toolbar.addWidget(self.sync_display)
            self.measure_menu = QtWidgets.QMenu(self)
            self.measure_menu.addAction("板端测量", lambda: self.board_measurement("MEAS"))
            self.measure_menu.addAction("板端 FFT", lambda: self.board_measurement("FFT"))
            self.measure_button = QtWidgets.QPushButton("测量")
            self.measure_button.setMenu(self.measure_menu)
            toolbar.addWidget(self.measure_button)
            toolbar.addStretch()
            self.save_screen_button = self.button("保存波形…", self.save_frame, toolbar)
            layout.addLayout(toolbar)
            body = QtWidgets.QHBoxLayout()
            graphs = QtWidgets.QVBoxLayout()
            self.wave = self.plot("waveform")
            self.wave.getAxis("bottom").setTickSpacing(.0002, .00004)
            self.curve = self.wave.plot(pen=pg.mkPen("#62dce7", width=1.7))
            self.wave_min = self.wave.plot(pen=pg.mkPen("#62dce7", width=1.1))
            self.wave_fill = pg.FillBetweenItem(self.wave_min, self.curve, (98, 220, 231, 55))
            self.wave.addItem(self.wave_fill)
            self.trigger_line = pg.InfiniteLine(angle=0, movable=True, pen=pg.mkPen("#ffbe74", width=1.2))
            self.trigger_line.sigPositionChangeFinished.connect(self.drag_level)
            self.wave.addItem(self.trigger_line, ignoreBounds=True)
            self.cursors = []
            for color in ("#ffde96", "#b0a7ff"):
                line = pg.InfiniteLine(angle=90, movable=True, pen=pg.mkPen(color))
                line.sigPositionChanged.connect(self.cursor_reading)
                self.wave.addItem(line, ignoreBounds=True)
                line.hide()
                self.cursors.append(line)
            self.wave.setXRange(0, self.frame_timebase * DIVISIONS, padding=0)
            self.wave.setYRange(0, 4095, padding=0)
            graphs.addWidget(self.wave, 4)
            self.spectrum = self.plot("spectrum", "幅度 (LSB)", "频率 (Hz)")
            self.fft_curve = self.spectrum.plot(pen=pg.mkPen("#b0a7ff", width=1.5))
            self.spectrum.hide()
            graphs.addWidget(self.spectrum, 2)
            self.cursor_label = self.label("")
            self.cursor_label.hide()
            graphs.addWidget(self.cursor_label)
            body.addLayout(graphs, 1)
            panel, side = self.panel()
            panel.setFixedWidth(243)
            form = QtWidgets.QFormLayout()
            form.setFieldGrowthPolicy(QtWidgets.QFormLayout.FieldGrowthPolicy.AllNonFixedFieldsGrow)
            self.channel = self.combo([(f"CH {c}", c) for c in range(3)], args.ch)
            # 连接放到最后：apply_channel() 会用到 unit/calibrate_button/unit_note，
            # 而 combo() 建的时候就会发一次 currentIndexChanged。
            self.form_row(form, "输入通道", self.channel)
            choices = [(time_label(t) + "/格", t) for t in TIMEBASES]
            if replay or read_only:
                choices.insert(0, ("整帧", None))
            self.timebase = self.combo(choices, None if replay or read_only else .0002)
            self.timebase.currentIndexChanged.connect(self.apply_timebase)
            self.form_row(form, "时基", self.timebase)
            self.amplitude = self.combo([("自动", None)] + [(f"{v} LSB/格", v) for v in (25, 50, 100, 250, 500, 1000)])
            self.amplitude.currentIndexChanged.connect(self.draw_scope)
            self.form_row(form, "垂直刻度", self.amplitude)
            self.trigger_mode = self.combo([("自由采集", 0), ("边沿触发", 1)])
            self.trigger_mode.currentIndexChanged.connect(self.apply_trigger)
            self.form_row(form, "触发方式", self.trigger_mode)
            self.edge = self.combo([("↑ 上升沿", "R"), ("↓ 下降沿", "F")])
            self.edge.currentIndexChanged.connect(self.apply_trigger)
            self.form_row(form, "触发边沿", self.edge)
            self.level = QtWidgets.QSpinBox()
            self.level.setRange(0, 4095)
            self.level.setValue(args.level)
            self.level.setSuffix(" LSB")
            self.level.setKeyboardTracking(False)
            self.level.valueChanged.connect(self.apply_level)
            self.form_row(form, "触发电平", self.level)
            self.unit = self.combo([("电压 V（标称 0–1 V）", "V"), ("原始码 LSB", "LSB")],
                                   self.display_unit(args.ch))
            self.unit.currentIndexChanged.connect(self.apply_display_unit)
            self.form_row(form, "显示单位", self.unit)
            side.addLayout(form)
            self.calibrate_button = self.button(self.calibrate_button_text(args.ch), self.calibrate, side)
            self.unit_note = self.label("")
            self.unit_note.setWordWrap(True)
            side.addWidget(self.unit_note)
            side.addStretch()
            self.channel.currentIndexChanged.connect(self.apply_channel)
            self.live_summary = self.label("等待波形")
            self.live_summary.setWordWrap(True)
            side.addWidget(self.live_summary)
            body.addWidget(panel)
            layout.addLayout(body, 1)
            readings, readout = self.panel()
            row = QtWidgets.QHBoxLayout()
            self.readings = {}
            for name in ("频率", "峰峰值", "平均值", "采样率"):
                group = QtWidgets.QVBoxLayout()
                group.addWidget(self.label(name))
                value = self.label("—", "reading")
                group.addWidget(value)
                row.addLayout(group, 1)
                self.readings[name] = value
            readout.addLayout(row)
            layout.addWidget(readings)
            self.pages.addTab(page, "回放" if replay else "示波器")

        def make_record_page(self):
            page = QtWidgets.QWidget()
            layout = QtWidgets.QVBoxLayout(page)
            row = QtWidgets.QHBoxLayout()
            row.addWidget(self.label("记录深度", "section"))
            self.depth = self.combo([(f"{n:,} 点", n) for n in (2048, 3072, 8192, 32768, 65536, 131072)], 3072)
            self.depth.currentIndexChanged.connect(self.record_hint)
            row.addWidget(self.depth)
            self.deep_trigger_button = self.button("单次触发", lambda: self.capture_record(True), row, primary=True)
            self.deep_force_button = self.button("立即记录", lambda: self.capture_record(False), row)
            row.addStretch()
            self.save_record_button = self.button("保存本次记录…", self.save_record, row)
            layout.addLayout(row)
            trigger_row = QtWidgets.QHBoxLayout()
            trigger_row.addWidget(self.label("触发边沿", "section"))
            self.record_edge = self.combo([("↑ 上升沿", "R"), ("↓ 下降沿", "F")])
            self.record_edge.currentIndexChanged.connect(self.record_hint)
            trigger_row.addWidget(self.record_edge)
            trigger_row.addWidget(self.label("触发电平", "section"))
            self.record_level = QtWidgets.QSpinBox()
            self.record_level.setRange(0, 4095)
            self.record_level.setValue(args.level)
            self.record_level.setSuffix(" LSB")
            self.record_level.valueChanged.connect(self.record_hint)
            trigger_row.addWidget(self.record_level)
            trigger_row.addWidget(self.label("通道和采样率沿用示波器设置"), 1)
            layout.addLayout(trigger_row)
            self.record_info = self.label("")
            layout.addWidget(self.record_info)
            self.progress = QtWidgets.QProgressBar()
            self.progress.hide()
            layout.addWidget(self.progress)
            layout.addWidget(self.label("全览 · 拖动选区查看原始样点", "section"))
            self.overview = self.plot("overview")
            self.overview_max = self.overview.plot(pen=pg.mkPen("#62dce7", width=1))
            self.overview_min = self.overview.plot(pen=pg.mkPen("#62dce7", width=1))
            self.overview.addItem(pg.FillBetweenItem(self.overview_min, self.overview_max, (98, 220, 231, 55)))
            self.region = pg.LinearRegionItem(brush=(152, 204, 255, 50), pen=pg.mkPen("#9ccaff"))
            self.region.sigRegionChanged.connect(self.region_changed)
            self.overview.addItem(self.region, ignoreBounds=True)
            self.region.hide()
            layout.addWidget(self.overview, 2)
            layout.addWidget(self.label("原始波形 · 每个采样点", "section"))
            self.detail = self.plot("detail")
            self.detail_curve = self.detail.plot(pen=pg.mkPen("#62dce7", width=1.4))
            self.detail_curve.setDownsampling(auto=True, method="peak")
            self.detail_curve.setClipToView(True)
            self.record_markers = []
            for graph in (self.overview, self.detail):
                marker = pg.InfiniteLine(0, angle=90, pen=pg.mkPen("#ffbe74"), label="触发  0 s")
                graph.addItem(marker, ignoreBounds=True)
                marker.hide()
                self.record_markers.append(marker)
            layout.addWidget(self.detail, 3)
            self.pages.addTab(page, "深记录")
            self.record_hint()

        def record_hint(self):
            if self.record is not None:
                # 记录已经画出来了：参数改动只对下一次采集生效 —— 说清楚，
                # 否则用户会以为"改了边沿/电平，图上怎么没变"。
                self.record_info.setToolTip("修改记录参数后，点「单次触发」或「立即记录」重新采集才会生效。")
                changed = (self.depth.currentData() != len(self.record.samples)
                           or self.record_edge.currentData() != self.record.settings.get("edge")
                           or self.record_level.value() != self.record.settings.get("level_code"))
                if changed:
                    self.notice.setText("记录参数已修改 · 重新采集后生效")
                return
            depth = self.depth.currentData()
            self.record_info.setToolTip("")
            self.record_info.setText(f"单次触发保留 {depth - RECORD_FRAME:,} 个触发前样点和 1,024 个触发后样点。")

        def toggle_diagnostics(self):
            self.diagnostics.setVisible(not self.diagnostics.isVisible())

        def change_source(self):
            args.change_source = True
            self.close()

        def update_controls(self, *_):
            idle = self.workflow is None and self.boot_future is None and not self.source_error
            can_control = idle and (sim or (controllable and self.board_ready))
            self.run_button.setText("暂停回放" if replay and self.running else "继续回放" if replay
                                    else "暂停显示" if read_only and self.running else "继续显示" if read_only
                                    else "停止" if self.running else "运行")
            self.run_button.setEnabled(can_control or (idle and (read_only or replay and not source.finished)))
            for widget in (self.frame_button, self.channel, self.trigger_mode,
                           self.depth, self.record_edge, self.record_level,
                           self.deep_trigger_button, self.deep_force_button):
                widget.setEnabled(can_control)
            self.timebase.setEnabled(idle)
            self.edge.setEnabled(can_control and bool(self.trigger_mode.currentData()))
            self.level.setEnabled(self.edge.isEnabled())
            self.trigger_line.setMovable(self.level.isEnabled())
            self.trigger_line.setVisible(bool(self.trigger_mode.currentData()))
            self.sync_display.setEnabled(not self.trigger_mode.currentData())
            self.save_screen_button.setEnabled(self.frame is not None)
            self.save_record_button.setEnabled(self.record is not None and idle)
            self.probe_button.setEnabled(idle and controllable)
            self.command_text.setEnabled(idle and controllable and self.board_ready)
            self.measure_button.setEnabled(idle and controllable and self.board_ready)

        def set_choice(self, widget, value):
            index = widget.findData(value)
            if index >= 0:
                with QtCore.QSignalBlocker(widget):
                    widget.setCurrentIndex(index)

        def send(self, *words):
            self.log.appendPlainText("→ " + " ".join(map(str, words)))
            return transport.send(*words)

        def start(self, workflow, title):
            if self.workflow is not None:
                return
            self.workflow = workflow
            self.action = title
            self.notice.setText(title)
            self.advance()

        def advance(self):
            try:
                self.pending = next(self.workflow)
                step = self.pending
                if step.status:
                    self.notice.setText(step.status)
                self.deadline = time.monotonic() + step.timeout
                if not self.send(*step.words):
                    self.fail("命令发送失败，请在设备诊断查看连接信息。")
            except StopIteration:
                self.workflow = self.pending = None
                self.progress.hide()
            except (ValueError, OSError) as exc:
                self.fail(str(exc))
            self.update_controls()

        def fail(self, detail):
            self.workflow = self.pending = None
            self.capture_live = False
            self.record_bytes = None
            self.progress.hide()
            if self.action == "正在读取设备状态":
                self.board_ready = False
                self.connection_label.setText("板卡未响应")
            self.notice.setText(f"{self.action or '操作'} · {detail}")
            self.update_controls()

        def probe(self):
            if not controllable or self.workflow is not None or self.boot_future is not None:
                return
            if isinstance(transport, scope.MailboxTransport) and not transport.ready:
                self.notice.setText("等待板卡启动信息。也可在数据源中选择本次固件的启动抓包。")
                return
            self.probed = True
            self.banner_deadline = None
            self.start(self.probe_workflow(), "正在读取设备状态")

        def probe_workflow(self):
            ver = Command(("VER",), reply="ver", timeout=55)
            yield ver
            self.version = ver.result
            pl = Command(("PLCHK",), reply="plchk")
            yield pl
            if pl.result.get("ok") != 1:
                raise ValueError("固件已响应，采集逻辑自检未通过。")
            yield Command(("STAT",), reply="stat")
            self.board_ready = True
            self.connection_label.setText(f"● 板卡在线   {self.version.get('fw', '')} / {self.version.get('bit', '')}")
            self.notice.setText("板卡已响应 · 点击运行开始采集")

        def manual_command(self):
            parts = self.command_text.text().split()
            if parts:
                self.command_text.clear()
                try:
                    self.send(parts[0].upper(), *parts[1:])
                except ValueError as exc:
                    self.log.appendPlainText(str(exc))

        def board_measurement(self, command):
            self.start(self.measure_workflow(command, self.running),
                       "正在读取板端频谱" if command == "FFT" else "正在读取板端测量")

        def measure_workflow(self, command, resume):
            yield self.stop_step()
            if self.trigger_mode.currentData():
                yield Command(("TRG", 0))
            step = Command((command,), reply=command.lower())
            yield step
            result = step.result
            hz = result.get("f")
            frequency = scope.fmt_si(hz) if isinstance(hz, (int, float)) else "—"
            if command == "FFT":
                reading = f"板端 FFT 主峰 {frequency} · 幅值 {result.get('mag', '—')}"
            else:
                reading = (f"板端测量 · 频率 {frequency} · 峰峰值 {result.get('vpp', '—')} LSB"
                           f" · 平均值 {result.get('mean', '—')} LSB")
            if self.trigger_mode.currentData():
                yield self.trigger_step()
            if resume:
                yield Command(("PROD", 2 if self.trigger_mode.currentData() else 1))
            self.live_summary.setToolTip(reading)
            self.notice.setText(reading)

        def sync_settings(self, state):
            self.current_period = state.get("period", self.current_period)
            self.set_choice(self.channel, state.get("ch"))
            self.set_choice(self.trigger_mode, state.get("trg"))
            self.set_choice(self.edge, state.get("edge"))
            if isinstance(state.get("lvl"), int):
                with QtCore.QSignalBlocker(self.level):
                    self.level.setValue(state["lvl"])
            self.update_trigger_line()
            self.update_controls()

        def handle_event(self, frame, event):
            if self.pending is not None:
                if event.get("kind") == "err" and not self.pending.complete:
                    message = event.get("msg", "")
                    detail = "触发超时，请检查输入信号、边沿和电平。" if "deep_timeout" in message else event["raw"]
                    self.fail(detail)
                elif (frame is None or not self.capture_live or self.pending.reply != "frame"
                      or frame.get("is_pack12")):
                    self.pending.accept(frame, event)
            if frame is not None:
                if replay:
                    self.replay_frames.append(frame)
                if self.action != "深记录采集" or self.workflow is None:
                    if self.running or self.capture_live:
                        self.frame = frame
                        self.frame_fs = model.fs if model.fs > 0 else args.fs
                        self.redraw = True
                return
            if event["type"] != "reply":
                return
            self.log.appendPlainText("← " + event["raw"])
            kind, fields = event["kind"], event["kv"]
            if kind == "stat":
                self.sync_settings(fields)
            if event.get("cmd") == "STOP":
                self.running = False
            elif event.get("cmd") == "PROD":
                self.running = event["values"][:1] in (["1"], ["2"])
            if replay and kind in ("deep", "deep_env"):
                self.replay_record(kind, fields)

        def tick(self):
            if self.boot_future is not None and self.boot_future.done():
                self.finish_boot()
            if self.closed or self.source_error:
                return
            self.redraw = False
            if sim:
                if self.running and time.monotonic() - self.demo_last > .05:
                    self.demo_frame()
                return
            data = source.read(65536) if self.running or not replay else b""
            if self.record_bytes is not None:
                self.record_bytes.extend(data)
            if isinstance(transport, scope.MailboxTransport):
                transport.observe(data)
                for event in transport.drain_events():
                    self.log.appendPlainText(event.get("text") or "邮箱命令已发送")
                    if event.get("kind") == "error" and self.pending:
                        self.fail(event.get("text", "JTAG 通信失败"))
            model.feed(data, self.handle_event)
            model.replies.clear()
            for event in model.ovf_events:
                self.log.appendPlainText(event)
            model.ovf_events.clear()
            if getattr(source, "error", None):
                self.source_error = True
                self.connection_label.setText("板卡连接中断" if not replay else "回放读取失败")
                self.fail(source.error)
            elif self.pending:
                if self.pending.complete:
                    self.advance()
                elif time.monotonic() > self.deadline:
                    self.fail("等待板卡回复超时。请检查连接和设备诊断。")
                elif self.pending.reply in ("deep", "deep_env"):
                    done = len(self.pending.received)
                    if done:
                        self.progress.setRange(0, self.pending.frames)
                        self.progress.setValue(done)
                        if self.pending.reply == "deep":
                            self.notice.setText(f"接收原始记录 · {done * RECORD_FRAME:,} 点")
                elif self.pending.words[0] == "PRE":
                    self.progress.setRange(0, self.pending.frames)
                    self.progress.setValue(len(self.pending.received))
                    self.notice.setText("正在准备预触发记录")
            elif (controllable and self.boot_future is None and not self.probed
                  and time.monotonic() - self.opened_at >= 1
                  and (not isinstance(transport, scope.MailboxTransport) or transport.ready)):
                self.probe()
            elif self.banner_deadline is not None and time.monotonic() > self.banner_deadline:
                self.banner_deadline = None
                self.connection_label.setText("等待板卡启动信息")
                self.notice.setText("串口未收到固件启动信息。请检查控制台串口，或选择与板上固件对应的启动抓包。")
            if replay and source.finished and self.running:
                self.running = False
                self.notice.setText("回放结束")
                self.update_controls()
            if self.redraw:
                self.draw_scope()
            if self.closing and self.workflow is None:
                self.close()

        def stop_step(self):
            return Command(("STOP",), timeout=8)

        def apply_steps(self, steps, resume=False):
            yield self.stop_step()
            yield from steps
            if resume:
                yield Command(("PROD", 2 if self.trigger_mode.currentData() else 1))
            self.notice.setText(self.run_status() if self.running else "设置已应用")

        def run_status(self):
            return "等待触发" if self.trigger_mode.currentData() else "正在采集"

        def timing_steps(self):
            base = model.fclk / self.current_period if model.fclk else args.fs
            rate, points = sampling_plan(self.timebase.currentData(), base)
            return [Command(("RATE", rate, self.current_period)), Command(("NS", points))]

        def trigger_step(self):
            return Command(("TRG", self.trigger_mode.currentData(), self.edge.currentData()))

        def apply_channel(self, *_):
            channel = self.channel.currentData()
            self.set_choice(self.unit, self.display_unit(channel))
            self.calibrate_button.setText(self.calibrate_button_text(channel))
            self.update_unit_note(channel)
            if controllable and self.board_ready:
                self.start(self.apply_steps([Command(("CH", channel))], self.running),
                           "切换输入通道")
            self.update_trigger_line()

        def apply_display_unit(self, *_):
            channel = self.frame["ch"] if self.frame is not None else self.channel.currentData()
            self.set_display_unit(channel, self.unit.currentData())

        def apply_timebase(self, *_):
            self.frame_timebase = self.timebase.currentData()
            if controllable and self.board_ready:
                self.start(self.apply_steps(self.timing_steps(), self.running), "调整时基")
            self.draw_scope()

        def apply_trigger(self, *_):
            self.update_trigger_line()
            if controllable and self.board_ready:
                steps = [Command(("TRG", 0)), self.trigger_step()]
                self.start(self.apply_steps(steps, self.running), "设置触发方式")
            elif sim and self.running:
                self.notice.setText(self.run_status())
            self.update_controls()
            self.draw_scope()

        def apply_level(self, *_):
            self.update_trigger_line()
            if controllable and self.board_ready:
                steps = [Command(("LVL", self.level.value())), Command(("TRG", 0)), self.trigger_step()]
                self.start(self.apply_steps(steps, self.running), "调整触发电平")
            elif sim and self.running:
                self.notice.setText(self.run_status())

        def toggle_run(self):
            if sim or replay or read_only:
                self.running = not self.running
                if replay:
                    text = "回放中" if self.running else "已暂停回放"
                elif read_only:
                    text = "正在显示板卡波形" if self.running else "已暂停显示"
                else:
                    text = self.run_status() if self.running else "已停止 · 保留当前波形"
                self.notice.setText(text)
                self.update_controls()
            elif self.running:
                self.start(self.stop_workflow(), "正在停止采集")
            else:
                self.start(self.scope_workflow(continuous=True), "正在启动采集")

        def stop_workflow(self):
            yield self.stop_step()
            self.notice.setText("已停止 · 保留当前波形")

        def capture_frame(self):
            if sim:
                self.running = False
                self.demo_frame(force=True)
                self.notice.setText("已抓取一帧")
                self.update_controls()
            else:
                self.start(self.scope_workflow(continuous=False), "正在抓取一帧")

        def scope_workflow(self, continuous):
            yield self.stop_step()
            yield Command(("CH", self.channel.currentData()))
            yield from self.timing_steps()
            yield Command(("ENV", 0))
            yield Command(("FMT", 2))
            yield Command(("TRG", 0))
            if continuous and self.trigger_mode.currentData():
                yield Command(("LVL", self.level.value()))
                yield self.trigger_step()
            if continuous:
                yield Command(("PROD", 2 if self.trigger_mode.currentData() else 1))
                self.notice.setText(self.run_status())
            else:
                self.capture_live = True
                shot = Command(("CAP",), reply="frame", frames=1)
                yield shot
                self.capture_live = False
                yield self.trigger_step()
                self.notice.setText("已抓取一帧")

        def units(self, channel):
            """返回 (gain, zero, unit, calibrated)。

            unit 由「显示单位」决定（V/LSB，缺省 V）；V 档又分两种：
              · 用户在「电压校准…」里勾了实测值 ⇒ calibrated=True（标"已校准"）；
              · 否则用板级标称量程 0–1 V / 4096 ⇒ calibrated=False（标"标称"）。
            LSB 档 gain=1/zero=0/calibrated=False。
            """
            if self.display_unit(channel) == "LSB":
                return (1.0, 0.0, "LSB", False)
            prefix = f"calibration/{channel}"
            if self.settings.value(prefix + "/enabled", False, bool):
                return (self.settings.value(prefix + "/gain", NOMINAL_V_PER_CODE, float),
                        self.settings.value(prefix + "/zero", 0.0, float),
                        "V", True)
            return (NOMINAL_V_PER_CODE, 0.0, "V", False)

        def display_unit(self, channel):
            return self.settings.value(f"unit/{channel}", "V", str)

        def set_display_unit(self, channel, unit):
            self.settings.setValue(f"unit/{channel}", unit)
            self.calibrate_button.setText(self.calibrate_button_text(channel))
            self.update_unit_note(channel)
            self.draw_scope()
            if self.record is not None:
                self.draw_record()

        def calibrate_button_text(self, channel):
            gain, zero, unit, calibrated = self.units(channel)
            if unit == "LSB":
                return "电压校准…（当前显示 LSB）"
            return "电压校准…" if not calibrated else "电压校准…（已校准）"

        def update_unit_note(self, channel):
            gain, zero, unit, calibrated = self.units(channel)
            if unit == "LSB":
                self.unit_note.setText("当前显示原始码（1 LSB = 1 码）；切到「电压 V」按标称 0–1 V 显示。")
            elif calibrated:
                self.unit_note.setText(f"已校准：增益 {gain:.8g} V/码，零点 {zero:.6g} V。")
            else:
                self.unit_note.setText(
                    f"标称量程 0–1 V · 1 码 = {NOMINAL_V_PER_CODE * 1e6:.2f} µV（未按实测校准；"
                    "可在「电压校准…」填实测增益/零点）。CSV 始终导出原始码。")

        def calibrate(self):
            channel = self.frame["ch"] if self.frame is not None and replay else self.channel.currentData()
            gain, zero, unit, calibrated = self.units(channel)
            dialog = QtWidgets.QDialog(self)
            dialog.setWindowTitle(f"CH {channel} 电压校准（标称量程 0–1 V）")
            layout = QtWidgets.QFormLayout(dialog)
            use_measured = QtWidgets.QCheckBox("使用实测校准值")
            use_measured.setChecked(calibrated)
            use_measured.setToolTip("不勾选 = 按板级标称量程 0–1 V 显示（1 码 = 244.14 µV）；"
                                    "勾选后使用下面填的实测增益/零点。")
            layout.addRow(use_measured)
            gain_box = QtWidgets.QDoubleSpinBox()
            gain_box.setDecimals(8)
            gain_box.setRange(.00000001, 10)
            gain_box.setValue(gain if calibrated else NOMINAL_V_PER_CODE)
            layout.addRow("增益（V/码）", gain_box)
            zero_box = QtWidgets.QDoubleSpinBox()
            zero_box.setDecimals(6)
            zero_box.setRange(-100, 100)
            zero_box.setValue(zero if calibrated else 0.0)
            layout.addRow("0 码对应电压（V）", zero_box)
            note = QtWidgets.QLabel(
                f"板级标称：XADC AD11/AD6 量程 0–1 V、12 位码 0..4095\n"
                f"⇒ 1 码 = {NOMINAL_V_PER_CODE * 1e6:.2f} µV。勾选「使用实测校准值」后才标「已校准」。\n"
                "CSV 导出始终是原始码。")
            note.setWordWrap(True)
            layout.addRow(note)
            buttons = QtWidgets.QDialogButtonBox(QtWidgets.QDialogButtonBox.StandardButton.Ok
                                                 | QtWidgets.QDialogButtonBox.StandardButton.Cancel)
            buttons.button(QtWidgets.QDialogButtonBox.StandardButton.Ok).setText("应用")
            buttons.button(QtWidgets.QDialogButtonBox.StandardButton.Cancel).setText("取消")
            buttons.accepted.connect(dialog.accept)
            buttons.rejected.connect(dialog.reject)
            layout.addRow(buttons)
            if dialog.exec():
                prefix = f"calibration/{channel}"
                measured = use_measured.isChecked()
                self.settings.setValue(prefix + "/enabled", measured)
                if measured:
                    self.settings.setValue(prefix + "/gain", gain_box.value())
                    self.settings.setValue(prefix + "/zero", zero_box.value())
                self.settings.setValue(f"unit/{channel}", "V")
                self.set_choice(self.unit, "V")
                self.set_display_unit(channel, "V")
                if self.record:
                    self.draw_record()

        def active_units(self, channel):
            gain, zero, unit, _calibrated = self.units(channel)
            return (gain, zero, unit) if unit == "V" else (1.0, 0.0, unit)

        def format_amplitude(self, value, unit):
            """读数的量纲格式化：V 档按 mV/V 自动选（0.196 V → 「196 mV」）。"""
            value = float(value)
            if unit == "V":
                return f"{value * 1e3:.4g} mV" if abs(value) < 1 else f"{value:.4g} V"
            return f"{value:.5g} LSB"

        def update_trigger_line(self):
            gain, zero, unit = self.active_units(self.channel.currentData())
            self.trigger_line.setValue(self.level.value() * gain + zero)
            if unit == "V":
                self.level.setToolTip(f"对应 {self.trigger_line.value():.4g} V")
            else:
                self.level.setToolTip("触发阈值")

        def drag_level(self):
            gain, zero, _ = self.active_units(self.channel.currentData())
            self.level.setValue(round((self.trigger_line.value() - zero) / gain))
            self.update_trigger_line()

        def fit_amplitude(self, plot, values, division=None, scale=1):
            lo, hi = float(np.min(values)), float(np.max(values))
            middle = (lo + hi) / 2
            span = division * 8 * scale if division else max((hi - lo) * 1.25, 32 * scale)
            if division:
                plot.getAxis("left").setTickSpacing(division * scale, division * scale / 5)
            else:
                plot.getAxis("left").setTickSpacing()
            plot.setYRange(middle - span / 2, middle + span / 2, padding=0)

        def draw_scope(self, *_):
            division = self.frame_timebase
            if self.timebase.currentData() is None:
                division = (self.frame["ns"] - 1) / (self.frame_fs * DIVISIONS) if self.frame else .0002
            if division > 0:
                self.wave.getAxis("bottom").setTickSpacing(division, division / 5)
                self.wave.setXRange(0, division * DIVISIONS, padding=0)
            if self.frame is None:
                return
            frame, fs = self.frame, self.frame_fs
            values = frame["values"]
            gain, zero, unit = self.active_units(frame["ch"])
            self.set_amplitude_label(self.wave, unit)
            for index in range(1, self.amplitude.count()):
                division = self.amplitude.itemData(index)
                text = self.format_amplitude(division * gain, unit) + "/格"
                if self.amplitude.itemText(index) != text:
                    self.amplitude.setItemText(index, text)
            calibrated = np.asarray(values) * gain + zero
            envelope = frame.get("is_env")
            hz, edge = (0.0, None) if envelope else periodic_alignment(values, fs)
            sync = self.sync_display.isChecked() and not self.trigger_mode.currentData() and not envelope
            self.display_origin = edge if sync and edge is not None else 0.0
            if envelope:
                self.wave.setLabel("bottom", "包络桶")
                self.wave.getAxis("bottom").setTickSpacing()
                x = np.arange(len(values) // 2)
                self.wave.setXRange(0, max(1, len(x) - 1), padding=0)
                self.wave_min.setData(x, calibrated[::2])
                self.curve.setData(x, calibrated[1::2])
            else:
                self.wave.setLabel("bottom", "时间", units="s")
                self.wave_min.setData([], [])
                self.curve.setData((np.arange(len(values)) - self.display_origin) / fs, calibrated)
            self.wave_fill.setVisible(bool(envelope))
            self.fit_amplitude(self.wave, calibrated, self.amplitude.currentData(), gain)
            self.readings["频率"].setText(scope.fmt_si(hz) if hz else "—")
            self.readings["峰峰值"].setText(self.format_amplitude(np.ptp(calibrated), unit))
            self.readings["平均值"].setText("—" if envelope
                                            else self.format_amplitude(np.mean(calibrated), unit))
            fs_note = "（模拟）" if sim else "（名义）" if model.fs_source == "nominal" else ""
            self.readings["采样率"].setText(scope.fmt_si(fs, "Sa/s") + fs_note)
            points = f"{len(values) // 2} 桶包络" if envelope else f"{len(values):,} 点"
            sync_text = ("\n显示同步 · 已对齐" if edge is not None else "\n显示同步 · 暂无稳定边沿") if sync else ""
            self.live_summary.setText(f"CH {frame['ch']} · {points}" + sync_text
                                      + ("\n当前帧带触发标志" if frame.get("is_trigger") else ""))
            if read_only and self.running:
                self.notice.setText("正在显示板卡波形")
            elif self.running and frame.get("is_trigger") and self.trigger_mode.currentData() and not self.workflow:
                self.notice.setText("已触发 · 连续采集")
            self.cursor_reading()
            if self.fft_button.isChecked():
                self.draw_fft()
            self.save_screen_button.setEnabled(True)

        def autoscale(self):
            self.set_choice(self.amplitude, None)
            if self.frame and not self.frame.get("is_env"):
                values = self.frame["values"]
                hz = estimate_frequency(values, self.frame_fs)
                span = (len(values) - 1) / self.frame_fs
                target = min(span, 2.5 / hz) if hz else span
                chosen = next((t for t in TIMEBASES if t * DIVISIONS >= target), TIMEBASES[-1])
                self.set_choice(self.timebase, chosen)
                self.frame_timebase = chosen
            self.draw_scope()

        def toggle_cursors(self, enabled):
            limits = self.wave.getViewBox().viewRange()[0]
            for cursor, part in zip(self.cursors, (.3, .7)):
                if enabled:
                    cursor.setValue(limits[0] + part * (limits[1] - limits[0]))
                cursor.setVisible(enabled)
            self.cursor_label.setVisible(enabled)
            self.cursor_reading()

        def cursor_reading(self, *_):
            if not self.cursor_button.isChecked() or not self.frame:
                return
            if self.frame.get("is_env"):
                self.cursor_label.setText("包络视图 · 可用深记录原始波形查看样点时间")
                return
            values = self.frame["values"]
            a, b = [min(len(values) - 1, max(0, round(cursor.value() * self.frame_fs + self.display_origin)))
                    for cursor in self.cursors]
            gain, _, unit = self.active_units(self.frame["ch"])
            delta = self.format_amplitude((values[b] - values[a]) * gain, unit)
            self.cursor_label.setText(f"A  {(a - self.display_origin) / self.frame_fs * 1000:.3f} ms"
                                      f"      B  {(b - self.display_origin) / self.frame_fs * 1000:.3f} ms"
                                      f"      Δt  {abs(b - a) / self.frame_fs * 1e6:.1f} µs"
                                      f"      Δ幅度  {delta}")

        def toggle_fft(self, enabled):
            self.spectrum.setVisible(enabled)
            if enabled:
                self.draw_fft()

        def draw_fft(self):
            if self.frame is None or self.frame.get("is_env") or len(self.frame["values"]) < 8:
                self.fft_curve.setData([], [])
                self.spectrum.setTitle("需要普通采样帧")
                return
            freqs, amps = scope.fft_spectrum(self.frame["values"], self.frame_fs)
            gain, _, unit = self.active_units(self.frame["ch"])
            self.set_amplitude_label(self.spectrum, unit)
            peak, _ = scope.fft_peak(freqs, amps)
            self.spectrum.setTitle("上位机 FFT · 主峰 " + scope.fmt_si(peak))
            self.fft_curve.setData(freqs, amps * gain)

        def demo_crossing(self, threshold, edge, step):
            # Find a sampled edge in one period of the simulated input. Use the
            # noise-free waveform for the trigger and add noise to the display.
            for index in range(source.period):
                before = 2048 + source.amp * source._wave(((index - step) % source.period) / source.period)
                after = 2048 + source.amp * source._wave(index / source.period)
                if (edge == "R" and before < threshold <= after
                        or edge == "F" and before > threshold >= after):
                    return index
            return None

        def demo_frame(self, force=False):
            self.demo_last = time.monotonic()
            rate, points = sampling_plan(self.timebase.currentData(), args.fs)
            triggered = self.trigger_mode.currentData() and not force
            start = self.demo_position
            if triggered:
                start = self.demo_crossing(self.level.value(), self.edge.currentData(), rate)
                if start is None:
                    self.notice.setText("等待触发")
                    return
            values = [source._sample(start + i * rate) for i in range(points)]
            self.demo_position += points * rate + 1
            self.frame_fs = args.fs // rate
            self.frame = {"values": values, "is_trigger": triggered, "ch": self.channel.currentData(),
                          "ns": len(values), "seq": source.seq, "is_env": False}
            source.seq += 1
            self.draw_scope()

        def capture_record(self, trigger):
            if sim:
                self.demo_record(trigger)
            else:
                self.start(self.record_workflow(trigger), "深记录采集")

        def record_settings(self, trigger):
            channel = self.channel.currentData()
            gain, zero, unit, calibrated = self.units(channel)
            return {"source": "simulation" if sim else "board", "firmware": dict(self.version),
                    "capture_mode": "triggered" if trigger else "forced",
                    "edge": self.record_edge.currentData(), "level_code": self.record_level.value(),
                    "captured_at": scope.iso_now(), "calibration": (gain, zero, unit),
                    "display": {"unit": unit, "volts_per_code": gain, "zero_volts": zero,
                                "calibrated": calibrated}}

        def record_workflow(self, trigger):
            count = self.depth.currentData() // RECORD_FRAME
            self.progress.show()
            self.progress.setRange(0, 0)
            self.notice.setText("正在配置深记录")
            yield self.stop_step()
            yield Command(("CH", self.channel.currentData()))
            yield from self.timing_steps()
            yield Command(("TRG", 0))
            yield Command(("ENV", 0))
            yield Command(("FMT", 2))
            fs = model.fs
            wire_time = count * (2 * RECORD_FRAME + protocol.OVERHEAD) * 10 / source.baud
            # PRE also emits preview frames. Wait for every frame before sending
            # another mailbox command. The capture starts after these previews.
            yield Command(("PRE", count - 1), reply="frame", frames=count - 1,
                          timeout=10 + 2 * wire_time + 2 * count * RECORD_FRAME / fs)
            yield Command(("FMT", 4))
            if trigger:
                yield Command(("LVL", self.record_level.value()))
                yield Command(("TRG", 1, self.record_edge.currentData()))
            raw = Command(("CAP", "t") if trigger else ("CAP",), reply="deep", frames=count,
                          timeout=10 + 2 * wire_time + 2 * count * RECORD_FRAME / fs,
                          status="等待触发" if trigger else "正在采集原始记录")
            self.progress.setRange(0, 0)
            self.record_bytes = bytearray()
            yield raw
            if raw.result.get("mode") != ("t" if trigger else "f") or raw.result.get("frames") != count:
                raise ValueError("板卡返回的记录模式或点数与本次设置不一致")
            captured = DeepRecord.read(raw.received, raw.result, fs)
            captured.settings = self.record_settings(trigger)
            captured.raw = bytes(self.record_bytes)
            self.record = captured
            self.draw_record()
            yield Command(("FMT", 6))
            self.progress.setRange(0, 0)
            env = Command(("CAP",), reply="deep_env", frames=2, timeout=12,
                          status="RISC-V 正在计算包络")
            yield env
            captured.raw = bytes(self.record_bytes)
            self.record_bytes = None
            first_env_seq = (raw.received[-1]["seq"] + 1) & 0xFFFFFFFF
            captured.verify_envelope(env.received, env.result, "RISC-V", first_env_seq)
            self.draw_record()
            yield self.stop_step()
            yield Command(("FMT", 2))
            yield Command(("LVL", self.level.value()))
            yield self.trigger_step()
            self.notice.setText("记录完成 · 1,024 / 1,024 桶与原始样点一致")

        def demo_record(self, trigger):
            n = self.depth.currentData()
            rate, _ = sampling_plan(self.timebase.currentData(), args.fs)
            fs = args.fs // rate
            origin = n - RECORD_FRAME if trigger else 0
            start = self.demo_crossing(self.record_level.value(), self.record_edge.currentData(), rate) if trigger else 0
            if start is None:
                self.notice.setText("模拟触发超时 · 触发电平未被波形跨过")
                return
            self.running = False
            self.update_controls()
            self.notice.setText("正在生成模拟深记录")
            self.deep_trigger_button.setEnabled(False)
            self.deep_force_button.setEnabled(False)

            def finish():
                if self.closed:
                    return
                samples = [source._sample(start + (i - origin) * rate) for i in range(n)]
                result = DeepRecord(samples, fs, self.channel.currentData(), origin if trigger else None)
                result.settings = self.record_settings(trigger)
                result.envelope_source = "模拟数据"
                for i in range(0, n, n // BUCKETS):
                    group = samples[i:i + n // BUCKETS]
                    result.minimum.append(min(group))
                    result.maximum.append(max(group))
                stream = bytearray(f"# STAT fs={fs}\n".encode("ascii"))
                for i in range(0, n, RECORD_FRAME):
                    stream.extend(protocol.encode_frame(samples[i:i + RECORD_FRAME], seq=i // RECORD_FRAME,
                                                        ch=result.channel))
                mode = "t" if trigger else "f"
                stream.extend(f"# DEEP n={n} frames={n // RECORD_FRAME} trig=0 mode={mode}\n".encode("ascii"))
                pairs = [value for pair in zip(result.minimum, result.maximum) for value in pair]
                for i in range(2):
                    data = pairs[i * RECORD_FRAME:(i + 1) * RECORD_FRAME]
                    stream.extend(protocol.encode_frame(data, seq=n // RECORD_FRAME + i,
                                                        ch=result.channel, env=True))
                stream.extend(f"# DEEP_ENV buckets={BUCKETS} n={n} groups={n // BUCKETS}\n".encode("ascii"))
                result.raw = bytes(stream)
                self.record = result
                self.draw_record()
                self.notice.setText("模拟记录完成 · 已生成原始波形和包络")
                self.update_controls()

            QtCore.QTimer.singleShot(0, finish)

        def replay_record(self, kind, fields):
            try:
                if kind == "deep":
                    count = fields.get("frames")
                    if not isinstance(count, int) or not 2 <= count <= 128:
                        raise ValueError("深记录帧数无效")
                    data = list(self.replay_frames)[-count:]
                    info = self.replay_info if (data and self.replay_info.get("samples") == fields.get("n")
                                                and self.replay_info.get("channel") == data[0]["ch"]) else {}
                    rate = info.get("sampling_rate", model.fs)
                    if not isinstance(rate, int) or rate < 1:
                        rate = model.fs if model.fs > 0 else args.fs
                    self.record = DeepRecord.read(data, fields, rate)
                    self.record.settings = dict(info)
                    if model.fs_source == "nominal" and "sampling_rate" not in info:
                        self.record.settings["nominal_timebase"] = True
                    self.record.settings["capture_mode"] = "triggered" if fields["mode"] == "t" else "forced"
                    self.record.settings["recording_origin"] = str(args.replay_path)
                    self.replay_sequence = (data[-1]["seq"] + 1) & 0xFFFFFFFF
                    self.pages.setCurrentIndex(1)
                elif self.record:
                    origin = "模拟数据" if self.record.settings.get("source") == "simulation" else "抓包包络"
                    self.record.verify_envelope(list(self.replay_frames)[-2:], fields, origin, self.replay_sequence)
                if self.record:
                    self.draw_record()
                    self.update_controls()
            except ValueError as exc:
                self.log.appendPlainText(str(exc))
                self.notice.setText("回放记录不完整 · " + str(exc))

        def draw_record(self):
            record = self.record
            origin = record.trigger_index or 0
            fs = record.fs
            x = (np.arange(len(record.samples)) - origin) / fs
            gain, zero, unit = self.active_units(record.channel)
            y = np.asarray(record.samples) * gain + zero
            self.set_amplitude_label(self.detail, unit)
            self.set_amplitude_label(self.overview, unit)
            self.detail_curve.setData(x, y)
            new_record = getattr(self, "displayed_record", None) is not record
            self.displayed_record = record
            left, right = float(x[0]), float(x[-1])
            self.overview.setXRange(left, right, padding=0)
            self.region.setBounds((left, right))
            if new_record:
                if record.trigger_index is None:
                    region = (left, min(right, left + 2 * RECORD_FRAME / fs))
                else:
                    region = (max(left, -128 / fs), min(right, 128 / fs))
                self.region.setRegion(region)
            if record.minimum:
                group = len(record.samples) // BUCKETS
                centers = (np.arange(BUCKETS) * group + (group - 1) / 2 - origin) / fs
                self.overview_min.setData(centers, np.asarray(record.minimum) * gain + zero)
                self.overview_max.setData(centers, np.asarray(record.maximum) * gain + zero)
            else:
                self.overview_min.setData([], [])
                self.overview_max.setData(x, y)
            self.fit_amplitude(self.overview, y, scale=gain)
            self.region.show()
            for marker in self.record_markers:
                marker.setVisible(record.trigger_index is not None)
            self.region_changed()
            trigger = f"触发前 {origin:,} 点" if record.trigger_index is not None else "立即记录"
            label = f" · {record.envelope_source} · 1,024 桶" if record.minimum else " · 原始记录"
            nominal = "（名义）" if record.settings.get("nominal_timebase") else ""
            self.record_info.setText(f"CH {record.channel} · {len(y):,} 点 · {scope.fmt_si(fs, 'Sa/s')}"
                                     f"{nominal} · {trigger}{label}")

        def region_changed(self):
            if self.record is None:
                return
            left, right = self.region.getRegion()
            if right <= left:
                return
            self.detail.setXRange(left, right, padding=0)
            record = self.record
            offset = record.trigger_index or 0
            first = max(0, math.floor(left * record.fs) + offset)
            last = min(len(record.samples), max(first + 1, math.ceil(right * record.fs) + offset + 1))
            gain, zero, _ = self.active_units(record.channel)
            selected = record.samples[first:last]
            if selected:
                self.fit_amplitude(self.detail, np.asarray(selected) * gain + zero, scale=gain)

        def output_folder(self, title):
            base = QtWidgets.QFileDialog.getExistingDirectory(self, title, args.out_dir)
            if not base:
                return None
            stamp = time.strftime("%Y%m%d-%H%M%S")
            folder = Path(base) / f"EES331-{stamp}-{time.time_ns() % 1_000_000:06d}"
            folder.mkdir()
            return folder

        def screenshot(self, path):
            if not self.grab().save(str(path), "PNG"):
                raise OSError("截图保存失败")

        def save_frame(self):
            if self.frame is None:
                return
            try:
                folder = self.output_folder("选择波形保存位置")
                if folder is None:
                    return
                scope.write_csv(folder / "waveform.csv", [self.frame],
                                {"ch": self.frame["ch"], "ns": self.frame["ns"]}, self.frame_fs)
                self.screenshot(folder / "waveform.png")
                self.notice.setText(f"波形已保存 · {folder}")
            except (OSError, ValueError) as exc:
                self.notice.setText(f"保存失败 · {exc}")

        def save_record(self):
            if self.record is None:
                return
            try:
                folder = self.output_folder("选择深记录保存位置")
                if folder is None:
                    return
                self.record.write(folder)
                if replay:
                    shutil.copyfile(args.replay_path, folder / "capture.bin")
                self.screenshot(folder / "waveform.png")
                self.notice.setText(f"记录已保存 · {folder}")
            except (OSError, ValueError) as exc:
                self.notice.setText(f"保存失败 · {exc}")

        def closeEvent(self, event):
            if self.boot_future is not None:
                self.notice.setText("板卡检查或下载仍在执行，完成后即可关闭。")
                event.ignore()
                return
            if self.running and controllable and self.workflow is None and not self.source_error and not self.closing:
                self.closing = True
                self.start(self.stop_workflow(), "正在停止采集")
                event.ignore()
                return
            if not self.closed:
                self.closed = True
                self.timer.stop()
                if self.boot_executor:
                    self.boot_executor.shutdown(wait=False)
                transport.close()
                source.close()
            super().closeEvent(event)

    window = Instrument()
    window.show()
    if args.shot:
        def screenshot():
            try:
                window.screenshot(args.shot)
            except OSError as exc:
                print(exc)
                app.exit(1)

        QtCore.QTimer.singleShot(int(args.shot_delay * 1000), screenshot)
    if args.autoquit:
        QtCore.QTimer.singleShot(int(args.autoquit * 1000), window.close)
    return app.exec()
