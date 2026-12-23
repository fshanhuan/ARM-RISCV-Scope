# SPDX-License-Identifier: MIT
"""Exercise the desktop controls with offscreen Qt and a fragmented device stream."""

import json
import math
import os
from pathlib import Path
import random
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
if os.name == "nt":
    os.environ.setdefault("QT_QPA_FONTDIR", str(Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts"))

import protocol
import scope_instrument as instrument
import scope_board_boot as boot
import scope_serial as scope


class Device(scope.Transport):
    baud = 115200

    def __init__(self, fw="1.13.0", rec_available=None, envrv=None):
        self.buffer = bytearray()
        self.commands = []
        self.n = 256
        self.fs = 116424
        self.fmt = 2
        self.ch = 0
        self.seq = 0
        self.running = False
        self.mode = 0
        self.trg = 0
        self.level = 2048
        self.signal = True
        self.live = instrument.fw_version(fw) >= (1, 18)
        self.spec = instrument.fw_version(fw) >= (1, 19)
        self.spec_stream = False
        self.last_measurement = None
        self.pre = 2
        self.samples = []
        self.timeout_trigger = False
        self.corrupt_envelope = False
        self.closed = False
        self.fw = fw
        self.rec_available = rec_available if rec_available is not None else (
            instrument.fw_version(fw) >= (instrument.FW_REC_MAJOR, instrument.FW_REC_MINOR))
        # ---- v1.15.0 触发记录状态 ----
        self.env = 0
        self.rec = dict(armed=0, warm=0, done=0, early=0, trig=0)
        self.rec_polls = 0
        self.rec_total = 0
        self.rec_mode = "f"
        self.early_trigger = False
        self.frozen = None
        self.corrupt_window = False
        self.deepwin_calls = []
        self.deepwin_start_seq = 0x400
        # v1.16.0 预览包络引擎来源（STAT 末尾 envrv=）：
        # None=自动（ENV 0 -> none，ENV 1 -> rv）；可显式设 "arm"/"bad"/未知值，
        # 模拟软核未生效/核对失败/固件多报的未知 token。
        self.envrv = envrv
        self.env_frames = 0        # 已发出的 ENV 帧数
        self.envrv_lag = False     # True=模拟「ENV 1 后第一帧还没算完，STAT 仍报 none」

    def text(self, text):
        self.buffer.extend((text + "\n").encode("ascii"))

    def wave(self, values, flags=0, measurement=None):
        encoding = "pack12" if flags & protocol.FLAG_PACK12 else "raw"
        self.buffer.extend(protocol.encode_frame(values, seq=self.seq, ch=self.ch,
                                                 flags=flags, encoding=encoding, measurement=measurement))
        self.seq += 1
        if flags & protocol.FLAG_ENV:
            self.env_frames += 1

    def measured_preview(self, triggered=False):
        _, count = protocol.preview_buckets(self.n)
        pairs = [code for _ in range(count) for code in (1000, 3000)]
        engine = {None: 2, "arm": 1, "rv": 2, "bad": 3}.get(self.envrv, 0)
        measurement = dict(min=1000, max=3000, mean_q4=32000, rms_q4=11312,
                           fs=self.fs, f_mhz=1000000 if self.signal else 0,
                           input_ns=self.n, engine=engine, measured_fs=1)
        flags = protocol.FLAG_ENV | (protocol.FLAG_TRIG if triggered else 0)
        self.last_measurement = self.seq, self.ch, measurement
        self.wave(pairs, flags, measurement)
        if self.spec_stream and self.running:
            self.preview_spectrum()

    def preview_spectrum(self):
        seq, ch, measurement = self.last_measurement
        nfft = 1 << (measurement["input_ns"] - 1).bit_length()
        amplitudes = [0] * (nfft // 2 + 1)
        amplitudes[4] = 3200
        self.buffer.extend(protocol.encode_frame(amplitudes, seq=seq, ch=ch, spectrum={
            "fs": measurement["fs"], "input_ns": measurement["input_ns"], "peak_bin": 4,
        }))

    def frozen_samples(self):
        """DEEPWIN 的可预测 12 位模式（固件 fn_deepwin 已归一化，帧里就是 0..4095）。"""
        return [(k * 7) & 0xFFF for k in range(self.rec_total)]

    def stat_line(self):
        line = (f"# STAT fs={self.fs} fclk=36324288 ns={self.n} ch={self.ch} trg={self.trg} lvl={self.level} "
                f"period=312 env={self.env} fmt={self.fmt}")
        if instrument.fw_version(self.fw) >= (instrument.FW_REC_MAJOR, instrument.FW_REC_MINOR):
            line += " rec=%d/%d/%d/%d/%d" % (self.rec["armed"], self.rec["warm"],
                                             self.rec["done"], self.rec["early"], self.rec["trig"])
        # v1.16.0 起 STAT 末尾追加 envrv=（老固件 1.13/1.15 没有该字段）。
        if instrument.fw_version(self.fw) >= (1, 16):
            token = self.envrv
            if token is None:
                if not self.env:
                    token = "none"
                elif self.envrv_lag and self.env_frames == 0:
                    token = "none"      # 模拟：ENV 1 后第一帧还没算完，STAT 仍报 none
                else:
                    token = "rv"
            line += f" envrv={token}"
        return line

    def deep_env(self, samples):
        codes = list(samples)
        group = len(codes) // 1024
        pairs = []
        for i in range(0, len(codes), group):
            bucket = codes[i:i + group]
            pairs.extend((min(bucket), max(bucket)))
        if self.corrupt_envelope:
            pairs[0] += 1
        self.wave(pairs[:1024], protocol.FLAG_ENV)
        self.wave(pairs[1024:], protocol.FLAG_ENV)
        self.text(f"# DEEP_ENV n={len(codes)} buckets=1024 groups={group}")

    def send(self, cmd, *args):
        self.commands.append((cmd, *args))
        if cmd == "VER":
            # v1.16.0 固件配 core_v22（ENV_TASK 能力位）；老固件仍报 core_v21。
            bit = "core_v22" if instrument.fw_version(self.fw) >= (1, 16) else "core_v21"
            self.text(f"# VER fw={self.fw} bit={bit}" + (" live=1" if self.live else "")
                      + (" spec=1" if self.spec else ""))
        elif cmd == "PLCHK":
            self.text("# PLCHK id=0x53434F50 ok=1")
        elif cmd == "STAT":
            if self.rec["armed"]:
                self.rec_polls += 1
                if self.rec_polls >= 2:
                    self.rec["armed"], self.rec["warm"] = 0, 0
                    self.rec["done"] = 1
                    self.rec["early"] = 1 if self.early_trigger else 0
                    self.rec["trig"] = max(0, self.rec_total - 1024)
                    self.frozen = self.frozen_samples()
            self.text(self.stat_line())
        elif cmd == "PRE":
            self.pre = args[0]
            for _ in range(self.pre):
                self.wave([2030] * self.n, protocol.FLAG_PACK12)
        elif cmd == "REC":
            if not self.rec_available:
                self.text("# ERR 501 not_impl (nonblocking arm needs core_v21)")
                return True
            n = args[0]
            self.rec_mode = "t" if "t" in args[1:] else "f"
            self.rec_total = (n + 1) * 1024
            self.rec = dict(armed=1, warm=1, done=0, early=0, trig=0)
            self.rec_polls = 0
            self.frozen = None
            self.text(f"# REC armed=1 pre={max(1024, n * 1024)} post=1024 "
                      f"mode={self.rec_mode} done=0 trig=0")
        elif cmd == "DEEPWIN":
            if instrument.fw_version(self.fw) < (instrument.FW_REC_MAJOR, instrument.FW_REC_MINOR):
                self.text("# ERR 501 not_impl (no DEEPWIN decode)")
                return True
            if self.frozen is None:
                self.text("# ERR 500 hw_fail (no frozen record)")
                return True
            start, length = args[0], args[1]
            if not (instrument.DEEPWIN_MIN <= length <= instrument.DEEPWIN_MAX
                    and 0 <= start and start + length <= len(self.frozen)):
                self.text("# ERR 400 bad_window")
                return True
            self.deepwin_calls.append((start, length))
            self.deepwin_start_seq = self.seq
            frames = 0
            for offset in range(0, length, 1024):
                chunk = list(self.frozen[start + offset:start + offset + min(1024, length - offset)])
                if self.corrupt_window and chunk:
                    chunk[0] = 4096  # 12 位码越界：GUI 必须报「帧口径不一致」，不许移位
                self.wave(chunk)
                frames += 1
            self.text(f"# DEEPWIN start={start} len={length} n={len(self.frozen)} "
                      f"frames={frames} first_seq={self.deepwin_start_seq}")
        elif cmd in ("MEAS", "FFT"):
            if cmd == "FFT" and args and args[0] == "STREAM":
                self.spec_stream = bool(args[1])
                self.text(f"# OK FFT STREAM {args[1]}")
            elif cmd == "FFT" and args and args[0] == "SNAP":
                available = self.last_measurement and self.last_measurement[0] == args[1]
                if available:
                    self.preview_spectrum()
                self.text("# OK FFT SNAP " + ("sent" if available else "unavailable"))
            elif cmd == "MEAS":
                self.text("# MEAS f=1000 vpp=4095 mean=2048")
            else:
                self.text("# FFT f=1000 mag=1234")
        elif cmd == "CAP":
            if self.fmt == 4:
                if self.timeout_trigger:
                    self.text("# ERR 503 deep_timeout (no done)")
                    return True
                self.frozen = None  # 老流程的 CAP 重新采一批原始样点
                self.samples = [i % 4051 for i in range((self.pre + 1) * 1024)]
                for i in range(0, len(self.samples), 1024):
                    self.wave(self.samples[i:i + 1024])
                mode = "t" if args else "f"
                self.text(f"# DEEP n={len(self.samples)} frames={self.pre+1} trig=712 mode={mode}")
            elif self.fmt == 6:
                samples = self.frozen if self.frozen is not None else self.samples
                self.deep_env(samples)
            else:
                if self.env == 2:
                    self.measured_preview()
                elif self.env:
                    values = [((i * 7) & 0xFFF) << 4 for i in range(self.n)]
                    pairs = []
                    for i in range(0, len(values), 2):
                        block = values[i:i + 2]
                        pairs.extend((min(block), max(block)))
                    self.wave(pairs, protocol.FLAG_ENV)
                else:
                    self.wave([2048] * self.n, protocol.FLAG_PACK12)
        elif cmd == "RATE":
            self.fs = 116424 // args[0]
            self.text(f"# OK RATE {args[0]} fs={self.fs} period=312")
        elif cmd == "STOP":
            # 契约：只中止「已武装且未 done」的记录，已 done 的冻结记录保留。
            if self.rec["armed"] and not self.rec["done"]:
                self.rec["armed"], self.rec["warm"] = 0, 0
                self.frozen = None
            self.running = self.spec_stream = False
            self.text("# OK STOP")
        else:
            if cmd == "NS":
                self.n = args[0]
            elif cmd == "CH":
                self.ch = args[0]
            elif cmd == "FMT":
                self.fmt = args[0]
            elif cmd == "ENV":
                if self.running and self.env == 2 and args[0] != 2:
                    self.text("# ERR 400 STOP before changing ENV during measured preview")
                    return True
                self.env = args[0]
            elif cmd == "PROD":
                self.mode = args[0]
                self.running = bool(self.mode)
            elif cmd == "TRG":
                self.trg = args[0]
            elif cmd == "LVL":
                self.level = args[0]
            self.text("# OK " + " ".join(map(str, (cmd, *args))))
        return True

    def read(self, _=0):
        if not self.buffer and self.running:
            if self.env == 2:
                triggered = self.mode >= 2 and self.signal and 1000 < self.level < 3000
                if self.mode in (1, 3) or triggered:
                    self.measured_preview(triggered)
                    if self.mode == 4:
                        self.running = self.spec_stream = False
            elif self.env:
                values = [((i * 7) & 0xFFF) << 4 for i in range(self.n)]
                pairs = []
                for i in range(0, len(values) - 1, 2):
                    pairs.extend((min(values[i:i + 2]), max(values[i:i + 2])))
                self.wave(pairs, protocol.FLAG_ENV)
            else:
                self.wave([2048] * self.n, protocol.FLAG_PACK12)
        data = bytes(self.buffer[:1531])
        del self.buffer[:1531]
        return data

    def close(self):
        self.closed = True


class InstrumentTests(unittest.TestCase):
    def test_env_engine_helpers(self):
        """envrv 归一/文案：缺失、未知、非字符串、预览关都不崩且显示「—」。"""
        self.assertEqual(instrument.parse_envrv("rv"), "rv")
        self.assertEqual(instrument.parse_envrv(" RV "), "rv")
        self.assertEqual(instrument.parse_envrv("none"), "none")
        for bad in (None, 1, 0.5, "bogus", ""):
            self.assertIsNone(instrument.parse_envrv(bad), repr(bad))
        self.assertEqual(instrument.env_engine_text(True, "rv"),
                         "包络引擎：RISC-V 软核 · 每帧与 ARM 核对")
        self.assertEqual(instrument.env_engine_text(True, "arm"),
                         "包络引擎：ARM 回落（软核未生效）")
        self.assertEqual(instrument.env_engine_text(True, "bad"),
                         "包络引擎：ARM 回落（软核核对失败）")
        for value in ("none", None, "bogus"):
            self.assertEqual(instrument.env_engine_text(True, value), "包络引擎：—", repr(value))
        self.assertEqual(instrument.env_engine_text(False, "rv"), "包络引擎：—")
        self.assertEqual(instrument.env_engine_short("rv"), "软核")
        self.assertEqual(instrument.env_engine_short("arm"), "ARM 回落")
        self.assertEqual(instrument.env_engine_short("bad"), "ARM 回落")
        self.assertEqual(instrument.env_engine_short(None), "—")

    def test_interpolated_fft(self):
        fs = 115740
        signal = [math.sin(math.tau * i / 64) for i in range(233)]
        f, amp = scope.fft_spectrum(signal, fs)
        self.assertAlmostEqual(instrument.spectral_peak(f, amp), fs / 64, delta=12)
        self.assertIsNone(instrument.spectral_peak(f, amp * 0))

    def test_frequency(self):
        sine = [round(2048 + 19 * math.sin(2 * math.pi * i / 115)) for i in range(850)]
        self.assertAlmostEqual(instrument.estimate_frequency(sine, 115000), 1000, places=0)
        rng = random.Random(27)
        noise = [rng.randrange(2039, 2059) for _ in range(1024)]
        self.assertEqual(instrument.estimate_frequency(noise, 115000), 0)
        shifted = sine[15:] + sine[:15]
        self.assertAlmostEqual(instrument.periodic_alignment(shifted[:800], 115000)[1], 100)

    def drive(self, args, scenario, board=None, transport=None):
        pg, QtCore, QtGui, QtWidgets = scope._load_qt()
        app = QtWidgets.QApplication.instance() or QtWidgets.QApplication([])
        # 清掉上一轮 GUI 留下的 QSettings（校准/包络预览），否则测试结果依赖运行顺序。
        args.settings_name = "Scope-Tests"
        QtCore.QSettings("EES331", args.settings_name).clear()
        errors = []
        timer = QtCore.QTimer()
        flow = None

        def visible_window():
            return next(w for w in app.topLevelWidgets()
                        if isinstance(w, QtWidgets.QMainWindow) and w.isVisible())

        def exercise():
            nonlocal flow
            try:
                window = visible_window()
                if flow is None:
                    flow = scenario(window)
                next(flow)
            except StopIteration:
                timer.stop()
                window.close()
            except BaseException as exc:
                errors.append(exc)
                timer.stop()
                app.exit(1)

        def timed_out():
            if timer.isActive():
                win = visible_window()
                errors.append(TimeoutError(f"desktop scenario stalled: {win.notice.text()}\n"
                                           f"{win.log.toPlainText()[-2500:]}"))
                app.exit(1)

        timer.timeout.connect(exercise)
        timer.start(35)
        timeout = QtCore.QTimer(singleShot=True)
        timeout.timeout.connect(timed_out)
        timeout.start(18000)
        args.desktop = True
        if board:
            with patch.object(scope, "make_source", return_value=board), patch.object(scope, "make_transport", return_value=transport or board):
                instrument.run_instrument(args, pg, QtCore, QtGui, QtWidgets)
        else:
            instrument.run_instrument(args, pg, QtCore, QtGui, QtWidgets)
        timeout.stop()
        if errors:
            raise errors[0]

    def test_board_workflow(self):
        board = Device()
        with tempfile.TemporaryDirectory() as temp:
            def scenario(win):
                while not win.board_ready:
                    yield
                self.assertEqual([c[0] for c in board.commands], ["VER", "PLCHK", "STAT", "ENV"])
                win.run_button.click()
                while win.workflow or win.frame is None:
                    yield
                self.assertTrue(win.running)
                checkpoint = len(board.commands)
                win.timebase.setCurrentIndex(win.timebase.findData(.002))
                while win.workflow:
                    yield
                self.assertEqual([c[0] for c in board.commands[checkpoint:]], ["STOP", "RATE", "NS", "PROD"])
                win.run_button.click()
                while win.workflow:
                    yield
                last_frame = win.frame
                yield
                self.assertIs(win.frame, last_frame)
                self.assertFalse(win.frame_button.isEnabled())
                win.pages.setCurrentIndex(1)
                win.deep_trigger_button.click()
                while win.workflow:
                    yield
                self.assertEqual(win.record.samples, board.samples)
                self.assertEqual(win.record.trigger_index, 2048)
                self.assertEqual(win.record.envelope_source, "RISC-V")
                self.assertIn("1,024 / 1,024", win.notice.text())
                check = protocol.StreamDecoder().feed(win.record.raw)
                self.assertEqual(sum(event["type"] == "frame" for event in check), 5)
                original = win.record
                with patch.object(win, "output_folder", return_value=Path(temp)):
                    win.save_record_button.click()
                self.assertEqual(len(list(Path(temp).iterdir())), 5)
                board.timeout_trigger = True
                win.deep_trigger_button.click()
                while win.workflow:
                    yield
                self.assertIs(win.record, original)
                self.assertIn("触发超时", win.notice.text())
                board.timeout_trigger = False
                board.corrupt_envelope = True
                win.deep_force_button.click()
                while win.workflow:
                    yield
                self.assertIn("原始样点不一致", win.notice.text())
                self.assertIsNone(win.record.trigger_index)
                self.assertEqual(win.record.maximum, [])

            self.drive(scope.parse_args([]), scenario, board)
            self.assertTrue(board.closed)
            capture = Path(temp) / "capture.bin"

            def replay_scenario(win):
                while win.running:
                    yield
                self.assertEqual(win.record.trigger_index, 2048)
                self.assertEqual(len(win.record.minimum), 1024)
                self.assertEqual(win.pages.currentIndex(), 1)

            args = scope.parse_args([])
            args.replay_path = str(capture)
            self.drive(args, replay_scenario)

    def test_simulated_controls(self):
        def scenario(win):
            self.assertFalse(win.env_preview.isChecked())
            while win.frame is None:
                yield
            self.assertFalse(win.frame["is_env"])
            original = win.frame
            win.env_preview.click()
            win.fft_button.click()
            self.assertIs(win.frame, original)
            self.assertTrue(win.local_band.isVisible())
            self.assertEqual(len(win.fft_curve.xData), len(original["values"]) // 2 + 1)
            self.assertIn("本地包络", win.live_summary.text())
            win.fft_button.click()
            for name in ("平均值", "RMS", "频率"):
                self.assertNotEqual(win.readings[name].text(), "—")
            win.trigger_mode.setCurrentIndex(win.trigger_mode.findData(0))
            win.env_preview.setChecked(False)
            while win.frame is None or win.frame["is_env"]:
                yield
            self.assertEqual(win.readings["平均值"].text() != "—", True)
            win.run_button.click()
            held = win.frame
            yield
            self.assertIs(win.frame, held)
            win.sync_display.setChecked(True)
            self.assertGreater(win.display_origin, 0)
            self.assertLess(win.curve.xData[0], 0)
            self.assertEqual(win.frame["values"], held["values"])
            win.sync_display.setChecked(False)
            self.assertEqual(win.curve.xData[0], 0)
            win.timebase.setCurrentIndex(win.timebase.findData(.002))
            win.frame_button.click()
            while not win.single_complete:
                yield
            self.assertIsNot(win.frame, held)
            win.pages.setCurrentIndex(1)
            win.depth.setCurrentIndex(win.depth.findData(131072))
            win.deep_trigger_button.click()
            while win.record is None:
                yield
            record = win.record
            self.assertEqual(record.n, 131072)
            self.assertEqual(len(record.full), 131072)
            self.assertIn("模拟触发 · 运行", win.record_info.text())
            self.assertGreater(record.settings["trigger_run_s"], 0)
            self.assertEqual(record.trigger_index, 130048)
            self.assertEqual(len(record.minimum), 1024)
            self.assertEqual(record.envelope_source, "模拟数据")
            # 包络预览记录：整段只有 1,024 桶；样点按 DEEPWIN 窗口取回。
            self.assertEqual(record.samples, [])
            self.assertIn("桶级", win.layer_label.text())
            end = time.monotonic() + 5
            while not record.windows and time.monotonic() < end:
                yield
            self.assertTrue(record.windows)
            self.assertIn("样点级", win.layer_label.text())
            self.assertGreater(len(win.detail_curve.xData), 0)

        self.drive(scope.parse_args(["--sim"]), scenario)

    def test_team_scene(self):
        def scenario(win):
            win.pages.setCurrentIndex(2)
            win.team_button.click()
            team = win.team
            yield
            self.assertTrue(team.isVisible())
            self.assertFalse(team.art.isNull())
            self.assertFalse(team.timer.isActive())
            for card in reversed(team.cards):
                card.click()
            self.assertTrue(team.timer.isActive())
            while team.blend < 1:
                yield
            win.pages.setCurrentIndex(0)
            self.assertFalse(team.timer.isActive())
            win.pages.setCurrentIndex(2)
            team.reset.click()
            self.assertFalse(team.selected)
            win.escape_view()
            self.assertFalse(team.isVisible())
            win.motion_toggle.setChecked(False)
            win.team_button.click()
            for card in team.cards:
                card.click()
            self.assertEqual(team.blend, 1.)
            self.assertFalse(team.timer.isActive())
            team.back.click()
            self.assertTrue(win.team_button.isVisible())

        self.drive(scope.parse_args(["--sim"]), scenario)

    def test_light_workspace(self):
        def scenario(win):
            while len(win.history) < 3:
                yield
            self.assertEqual([win.pages.tabText(i) for i in range(win.pages.count())],
                             ["示波器", "深记录", "设置与帮助"])
            win.resize(1060, 660)
            yield
            self.assertLessEqual(win.minimumSizeHint().width(), 1060)
            self.assertGreater(win.wave.height(), 260)
            self.assertLessEqual(win.side_scroll.widget().width(), win.side_scroll.viewport().width())
            self.assertEqual(win.threshold.value(), 500)
            win.threshold.setValue(375)
            self.assertEqual(win.level.value(), 1536)
            win.level.setValue(1024)
            self.assertEqual(win.threshold.value(), 250)
            win.unit.setCurrentIndex(win.unit.findData("LSB"))
            self.assertEqual(win.trigger_line.value(), 1024)
            win.unit.setCurrentIndex(win.unit.findData("V"))
            self.assertAlmostEqual(win.trigger_line.value(), .25)
            original = win.timebase.currentIndex()
            win.steppers[1][2].click()
            self.assertEqual(win.timebase.currentIndex(), original + 1)
            win.sidebar_button.click()
            self.assertTrue(win.side_scroll.isHidden())
            self.assertFalse(win.settings.value("ui/sidebar", True, bool))
            win.focus_button.click()
            self.assertTrue(win.isFullScreen())
            yield
            # The default offscreen screen is only 800 px wide. Qt can drop
            # full-screen state if a window is wider than the virtual display.
            if win.screen().size().width() >= win.minimumWidth():
                self.assertTrue(win.isFullScreen())
            self.assertTrue(win.pages.tabBar().isHidden())
            win.leave_focus()
            self.assertTrue(win.side_scroll.isHidden())
            win.sidebar_button.click()
            win.history_button.click()
            self.assertFalse(win.steppers[1][2].isEnabled())
            self.assertTrue(win.speed.isVisible())
            self.assertEqual(win.wave.getAxis("bottom").labelUnits, "s")
            win.speed.setCurrentIndex(win.speed.findData(20))
            self.assertEqual(win.player.interval(), 50)
            win.play.click()
            win.pages.setCurrentIndex(2)
            self.assertFalse(win.player.isActive())
            self.assertEqual(win.play_rate.currentData(), 20)
            win.grid_toggle.click()
            win.motion_toggle.click()
            self.assertFalse(win.settings.value("ui/grid", True, bool))
            self.assertFalse(win.settings.value("ui/motion", True, bool))
            win.reset_display()
            self.assertEqual(win.player.interval(), 100)
            self.assertTrue(win.grid_toggle.isChecked())
            win.pages.setCurrentIndex(0)
            win.history_button.click()
            win.diagnostics_button.click()
            self.assertTrue(win.meter.isVisible())
            win.diagnostics_button.click()
            win.pages.setCurrentIndex(1)
            win.deep_trigger_button.click()
            while win.record is None:
                yield
            self.assertTrue(win.center_button.isEnabled())
            win.region.setRegion((-600 / win.record.fs, -400 / win.record.fs))
            win.center_button.click()
            left, right = win.region.getRegion()
            self.assertLess(left, 0)
            self.assertAlmostEqual(left, -right)

        self.drive(scope.parse_args(["--sim"]), scenario)

    def test_scope_view(self):
        def scenario(win):
            from PySide6 import QtCore, QtGui, QtWidgets, QtTest
            Qt = QtCore.Qt
            while len(win.history) < 4:
                yield
            win.mode.setCurrentIndex(2)
            self.assertTrue(win.trace.isVisible())
            self.assertGreater(win.hits.max(), 0)
            win.clear_trace.click()
            self.assertEqual(win.hits.max(), 0)
            win.mode.setCurrentIndex(4)
            self.assertTrue(win.trace.isVisible())
            win.history_button.click()
            self.assertTrue(win.browse_mode.currentData())
            self.assertEqual(len(win.timeline.peaks), len(win.review))
            self.assertAlmostEqual(win.curve.xData[-1], win.compact_ends[-1])
            self.assertGreater(win.wave.viewRange()[0][1] - win.wave.viewRange()[0][0],
                               3 * (win.curve.xData[-1] - win.curve.xData[0]))
            win.browse_mode.setCurrentIndex(1)
            end = win.curve.xData[-1]
            self.assertAlmostEqual(end, win.review[-1][4])
            win.back.click()
            self.assertLess(win.curve.xData[-1], end)
            self.assertTrue(any(math.isnan(t) for t in win.neighbors.xData))
            held = win.frame
            before = win.accepted
            while win.accepted < before + 2:
                yield
            self.assertIs(win.frame, held)
            win.play.click()
            while win.player.isActive():
                yield
            self.assertIs(win.frame, win.review[-1][0])
            win.history_button.click()
            self.assertIs(win.frame, win.history[-1][0])
            win.env_preview.setChecked(False)
            while win.frame["is_env"]:
                yield
            vp = win.wave.viewport()
            pos = vp.rect().center()
            def wheel(mod):
                event = QtGui.QWheelEvent(pos, vp.mapToGlobal(pos), QtCore.QPoint(), QtCore.QPoint(0,120),
                                          Qt.MouseButton.NoButton, mod, Qt.ScrollPhase.ScrollUpdate, False)
                QtWidgets.QApplication.sendEvent(vp, event)
            def span(axis):
                a, b = win.wave.viewRange()[axis]
                return b-a
            sx, sy = span(0), span(1)
            wheel(Qt.KeyboardModifier.NoModifier)
            self.assertLess(span(0), sx)
            self.assertAlmostEqual(span(1), sy)
            wheel(Qt.KeyboardModifier.ControlModifier)
            self.assertLess(span(1), sy)
            start = win.wave.viewRange()[0][0]
            QtTest.QTest.mousePress(vp, Qt.MouseButton.LeftButton, pos=pos)
            QtTest.QTest.mouseMove(vp, pos + QtCore.QPoint(40, 0), 30)
            QtTest.QTest.mouseRelease(vp, Qt.MouseButton.LeftButton, pos=pos + QtCore.QPoint(40, 0))
            self.assertNotEqual(start, win.wave.viewRange()[0][0])
            view = win.wave.viewRange()
            while "fps" not in win.meter.text():
                yield
            self.assertEqual(view, win.wave.viewRange())
            QtTest.QTest.mouseDClick(vp, Qt.MouseButton.LeftButton, pos=pos)
            self.assertFalse(win.manual_view)
            self.assertAlmostEqual(span(0), sx)
            win.cursor_button.click()
            win.history_button.click()
            self.assertAlmostEqual(win.curve.xData[-1], win.review[-1][4])
            self.assertIn("Δt", win.cursor_label.text())
            win.history_button.click()
            self.assertAlmostEqual(win.curve.xData[0], 0.)
        self.drive(scope.parse_args(["--sim"]), scenario)

    def test_history_during_file_replay(self):
        source = Path(__file__).resolve().parents[1] / "diag/fixtures/live_20261130_104518.bin"
        args = scope.parse_args([])
        args.replay_path = str(source)

        def scenario(win):
            while not win.history:
                yield
            win.history_button.click()
            held = win.frame
            while win.running:
                yield
            # STOP and PROD in a recorded command log must not pause playback.
            self.assertEqual(win.rx_bytes, source.stat().st_size)
            self.assertIn("KiB/s", win.meter.text())
            self.assertIn("CRC", win.meter.text())
            self.assertIs(win.frame, held)
            for i in range(510):
                win.accept_preview(dict(held, seq=i), win.frame_fs)
            self.assertEqual(len(win.history), 500)
            self.assertEqual(win.history[0][0]["seq"], 10)
            self.assertIs(win.frame, held)
            win.history_button.click()
            self.assertEqual(win.frame["seq"], 509)

        self.drive(args, scenario)

    def test_spectrum_transport(self):
        meta = dict(fs=100000, input_ns=233, peak_bin=8)
        spectrum = protocol.encode_frame([16] * 129, seq=1, ch=0, spectrum=meta)
        model = scope.ScopeModel()
        model.feed(protocol.encode_frame([1900] * 16, seq=1))
        events = []
        model.feed(spectrum[:13], lambda frame, event: events.append((frame, event)))
        self.assertEqual(events, [])
        model.feed(spectrum[13:], lambda frame, event: events.append((frame, event)))
        self.assertIsNone(events[0][0])
        self.assertEqual(events[0][1]["spectrum"]["fft_n"], 256)
        self.assertEqual(events[0][1]["spectrum"]["amplitudes_q3"][8], 16)
        model.feed(protocol.encode_frame([2200] * 16, seq=2))
        self.assertEqual(model.frames_ok, 2)
        self.assertEqual(model.seq_gaps, 0)
        damaged = spectrum[:-1] + bytes([spectrum[-1] ^ 1])
        model.feed(damaged)
        self.assertEqual(model.bad_crc, 1)

    def test_arm_spectrum_stream_and_frozen_frame(self):
        board = Device(fw="1.19.0")

        def scenario(win):
            while not win.board_ready:
                yield
            self.assertFalse(win.board_env.isEnabled())
            win.run_button.click()
            while win.workflow or win.frame is None:
                yield
            self.assertTrue(win.frame.get("measurement"))
            self.assertFalse(any(c[:2] == ("FFT", "STREAM") for c in board.commands))
            win.fft_button.click()
            while win.fft_curve.xData is None:
                yield
            spec = win.spectrum_frame["spectrum"]
            self.assertIn(("FFT", "STREAM", 1), board.commands)
            self.assertEqual(len(win.fft_curve.xData), spec["fft_n"] // 2 + 1)
            self.assertAlmostEqual(win.fft_curve.yData[4], 400 / 4096)
            self.assertFalse(win.raw_button.isVisible())
            self.assertNotIn(("ENV", 0), board.commands)
            self.assertEqual(win.stream_model.seq_gaps, 0)
            win.fft_button.click()
            while board.spec_stream:
                yield
            self.assertIn(("FFT", "STREAM", 0), board.commands)

            win.frame_button.click()
            while not win.single_complete or win.workflow:
                yield
            frozen = win.frame
            self.assertNotIn("spectrum", frozen)
            win.fft_button.click()
            while "spectrum" not in frozen or win.workflow:
                yield
            self.assertIn(("FFT", "SNAP", frozen["seq"]), board.commands)
            self.assertEqual(frozen["spectrum"]["seq"], frozen["seq"])
            self.assertIs(win.frame, frozen)
            self.assertFalse(win.running)

        self.drive(scope.parse_args([]), scenario, board)

    def test_raw_board_envelope_fft_history(self):
        board = Device(fw="1.18.0")

        def scenario(win):
            while not win.board_ready:
                yield
            self.assertEqual(board.env, 2)
            win.board_env.click()
            while win.workflow:
                yield
            self.assertEqual(board.env, 0)
            self.assertEqual(win.trigger_mode.currentData(), 1)
            win.run_button.click()
            while win.workflow or len(win.history) < 3:
                yield
            self.assertFalse(win.frame["is_env"])
            checkpoint = list(board.commands)
            win.env_preview.click()
            win.fft_button.click()
            self.assertEqual(checkpoint, board.commands)
            self.assertTrue(win.local_band.isVisible())
            self.assertEqual(len(win.fft_curve.xData), board.n // 2 + 1)
            win.history_button.click()
            win.back.click()
            self.assertIs(win.frame, win.review[-2][0])
            self.assertTrue(win.local_band.isVisible())
            self.assertIsNotNone(win.fft_curve.xData)
            win.history_button.click()
            win.pages.setCurrentIndex(2)
            self.assertTrue(win.calibrate_button.isVisible())
            self.assertTrue(win.board_env.isVisible())
            for _ in range(5):
                win.version_button.click()
            self.assertTrue(win.lab.isVisible())
            win.lab.close()
            self.assertIsNone(win.lab)
            win.board_env.click()
            while win.workflow or not win.frame["is_env"]:
                yield
            self.assertEqual(board.env, 2)
            self.assertIsNone(win.fft_curve.xData)
            win.pages.setCurrentIndex(0)
            self.assertTrue(win.raw_button.isVisible())
            win.raw_button.click()
            while win.workflow or win.frame["is_env"]:
                yield
            self.assertEqual(board.env, 0)
            self.assertIsNotNone(win.fft_curve.xData)

        self.drive(scope.parse_args([]), scenario, board)

    def test_reconnect_and_probe_during_measured_stream(self):
        board = Device(fw="1.18.0")
        board.env, board.running, board.mode, board.trg = 2, True, 3, 1

        def scenario(win):
            while not win.board_ready:
                yield
            self.assertEqual(board.commands[:5], [("VER",), ("PLCHK",), ("STAT",), ("STOP",), ("ENV", 2)])
            self.assertFalse(board.running)
            win.run_button.click()
            while win.workflow or win.frame is None:
                yield
            self.assertTrue(win.frame["measurement"])
            self.assertEqual(win.measure_source.text(), "板端测量")
            checkpoint = len(board.commands)
            win.probe_button.click()
            while win.workflow:
                yield
            self.assertTrue(win.board_ready)
            self.assertTrue(win.running and board.running)
            self.assertEqual(board.env, 2)
            self.assertEqual(board.commands[checkpoint:], [("VER",), ("PLCHK",), ("STAT",)])

        self.drive(scope.parse_args([]), scenario, board)

    def test_measured_preview_autoset_and_single(self):
        board = Device(fw="1.18.0")

        def scenario(win):
            while not win.board_ready:
                yield
            self.assertIn(("ENV", 2), board.commands)
            self.assertNotIn(("ENV", 0), board.commands)
            win.auto_button.click()
            while win.workflow or win.frame is None:
                yield
            self.assertEqual(win.trigger_mode.currentData(), instrument.AUTO_MODE)
            self.assertEqual(board.level, 2000)
            self.assertIn(("PROD", instrument.AUTO_MODE), board.commands)
            self.assertTrue(win.frame["is_trigger"])
            self.assertEqual(win.frame["measurement"]["mean_q4"], 32000)
            self.assertNotEqual(win.readings["RMS"].text(), "—")
            self.assertNotEqual(win.readings["频率"].text(), "—")
            self.assertTrue(win.wave.getAxis("bottom").labelUnits == "s")
            self.assertEqual(board.env, 2)

            board.signal = False
            end = time.monotonic() + 1
            while win.trigger_activity != "free" and time.monotonic() < end:
                yield
            self.assertEqual(win.run_state.text(), "自动 · 自由刷新")
            win.trigger_mode.setCurrentIndex(win.trigger_mode.findData(1))
            while win.workflow:
                yield
            held = win.frame
            yield
            self.assertIs(win.frame, held)
            self.assertEqual(win.run_state.text(), "等待触发")

            win.frame_button.click()
            while win.workflow:
                yield
            self.assertTrue(win.single_armed)
            self.assertIs(win.frame, held)
            win.run_button.click()
            while win.workflow:
                yield
            self.assertFalse(win.single_armed)
            self.assertFalse(win.running)

            board.signal = True
            win.frame_button.click()
            while win.workflow or not win.single_complete:
                yield
            self.assertEqual(win.run_state.text(), "单次 · 已捕获")
            self.assertFalse(win.running)
            self.assertTrue(win.frame["is_trigger"])
            held = win.frame
            yield
            self.assertIs(win.frame, held)

        self.drive(scope.parse_args([]), scenario, board)

    def test_autoset_without_stable_frequency(self):
        board = Device(fw="1.18.0")
        board.signal = False

        def scenario(win):
            while not win.board_ready:
                yield
            win.auto_button.click()
            while win.workflow or win.frame is None:
                yield
            self.assertIn(("RATE", 256, 312), board.commands)
            self.assertEqual(board.mode, 1)
            self.assertEqual(win.trigger_mode.currentData(), 0)
            self.assertEqual(win.readings["频率"].text(), "—")
            self.assertNotEqual(win.readings["RMS"].text(), "—")

        self.drive(scope.parse_args([]), scenario, board)

    def test_env_engine_rv_arm_bad(self):
        """v1.16.0：STAT envrv= 驱动「包络预览」旁的引擎标签（rv/arm/bad/unknown/ENV 0）。"""
        board = Device(fw="1.16.0")

        def scenario(win):
            def stat():
                win.command_text.setText("STAT")
                win.manual_command()

            while not win.board_ready:
                yield
            self.assertFalse(win.board_env.isChecked())
            win.board_env.click()
            while win.workflow:
                yield
            self.assertTrue(win.board_env.isChecked())
            self.assertEqual(win.env_engine_label.text(), "包络引擎：—")
            win.run_button.click()
            while win.workflow:
                yield
            end = time.monotonic() + 5
            while (win.env_engine_label.text() != "包络引擎：RISC-V 软核 · 每帧与 ARM 核对"
                   and time.monotonic() < end):
                yield
            self.assertEqual(win.env_engine_label.text(), "包络引擎：RISC-V 软核 · 每帧与 ARM 核对")
            self.assertIn("包络预览 · 软核", win.run_status())
            self.assertIn("envrv=rv", win.log.toPlainText())   # 日志保留 STAT 原文

            # arm：软核未生效（老位流/任务超时等），ARM 回落。
            board.envrv = "arm"
            stat()
            end = time.monotonic() + 5
            while (win.env_engine_label.text() != "包络引擎：ARM 回落（软核未生效）"
                   and time.monotonic() < end):
                yield
            self.assertEqual(win.env_engine_label.text(), "包络引擎：ARM 回落（软核未生效）")
            self.assertIn("ARM 回落", win.run_status())

            # bad：软核结果与参考不一致，已回落 ARM；文案必须能和 arm 区分。
            board.envrv = "bad"
            stat()
            end = time.monotonic() + 5
            while (win.env_engine_label.text() != "包络引擎：ARM 回落（软核核对失败）"
                   and time.monotonic() < end):
                yield
            self.assertEqual(win.env_engine_label.text(), "包络引擎：ARM 回落（软核核对失败）")
            self.assertIn("envrv=bad", win.log.toPlainText())

            # 未知 token / 坏值：不崩、不猜，按「—」。
            board.envrv = "weird"
            stat()
            end = time.monotonic() + 5
            while win.env_engine_label.text() != "包络引擎：—" and time.monotonic() < end:
                yield
            self.assertEqual(win.env_engine_label.text(), "包络引擎：—")
            self.assertIn("无法识别", win.env_engine_label.toolTip())

            self.assertTrue(win.env_preview.isVisible())

        self.drive(scope.parse_args([]), scenario, board)
        self.assertTrue(board.closed)

    def test_env_engine_missing_field(self):
        """老固件（fw=1.15 / STAT 无 envrv）：不崩、不臆造，标签保持「—」。"""
        board = Device(fw="1.15.0")
        self.assertNotIn("envrv=", board.stat_line())

        def scenario(win):
            while not win.board_ready:
                yield
            win.board_env.click()
            while win.workflow:
                yield
            self.assertTrue(win.board_env.isChecked())
            self.assertEqual(win.env_engine_label.text(), "包络引擎：—")
            win.run_button.click()
            while win.workflow:
                yield
            end = time.monotonic() + 5
            while win.frame is None and time.monotonic() < end:
                yield
            self.assertTrue(win.frame is not None and win.frame.get("is_env"))
            self.assertEqual(win.env_engine_label.text(), "包络引擎：—")
            self.assertIn("包络预览 · —", win.run_status())
            self.assertNotIn("envrv=", win.log.toPlainText())

        self.drive(scope.parse_args([]), scenario, board)
        self.assertTrue(board.closed)

    def test_env_engine_retries_after_first_env_frame(self):
        """真实板竞态：PROD 后立刻查 STAT 可能还是 envrv=none；看到 ENV 帧后限流补查 → rv。"""
        board = Device(fw="1.16.0")
        board.envrv_lag = True

        def scenario(win):
            while not win.board_ready:
                yield
            self.assertEqual(win.env_engine_label.text(), "包络引擎：—")
            win.board_env.click()
            while win.workflow:
                yield
            win.run_button.click()
            while win.workflow:
                yield
            # 等待首帧后的 STAT。Qt 和串口调度可能在等待工作流时就处理首帧。
            end = time.monotonic() + 4
            while (win.env_engine_label.text() != "包络引擎：RISC-V 软核 · 每帧与 ARM 核对"
                   and time.monotonic() < end):
                yield
            self.assertEqual(win.env_engine_label.text(), "包络引擎：RISC-V 软核 · 每帧与 ARM 核对")
            self.assertGreater(board.env_frames, 0)

        self.drive(scope.parse_args([]), scenario, board)
        self.assertTrue(board.closed)

    def test_env_engine_refreshes_after_timebase_change(self):
        """NS 变化可让固件从 rv 回落 arm；标签要自动跟上，不能停在旧的 rv。"""
        board = Device(fw="1.16.0")

        def scenario(win):
            while not win.board_ready:
                yield
            win.board_env.click()
            while win.workflow:
                yield
            win.run_button.click()
            while win.workflow:
                yield
            end = time.monotonic() + 5
            while (win.env_engine_label.text() != "包络引擎：RISC-V 软核 · 每帧与 ARM 核对"
                   and time.monotonic() < end):
                yield
            self.assertEqual(win.env_engine_label.text(),
                             "包络引擎：RISC-V 软核 · 每帧与 ARM 核对")
            # 50 µs/格 -> NS=60 (<128)：固件 v1.16 改用 ARM 参考，STAT 报 envrv=arm。
            # 主机不再手动发 STAT；预览期间必须自己限流补查并刷新标签。
            board.envrv = "arm"
            win.timebase.setCurrentIndex(win.timebase.findData(5e-5))
            while win.workflow:
                yield
            end = time.monotonic() + 5
            while (win.env_engine_label.text() != "包络引擎：ARM 回落（软核未生效）"
                   and time.monotonic() < end):
                yield
            self.assertEqual(win.env_engine_label.text(),
                             "包络引擎：ARM 回落（软核未生效）")
            self.assertIn("包络预览 · ARM 回落", win.run_status())

        self.drive(scope.parse_args([]), scenario, board)
        self.assertTrue(board.closed)

    def test_trigger_record_new_flow(self):
        board = Device(fw="1.15.0")
        with tempfile.TemporaryDirectory() as temp:
            def scenario(win):
                while not win.board_ready:
                    yield
                win.run_button.click()
                while win.workflow:
                    yield
                win.pages.setCurrentIndex(1)
                win.depth.setCurrentIndex(win.depth.findData(3072))
                checkpoint = len(board.commands)
                win.deep_trigger_button.click()
                # 非阻塞武装：先看到「已武装」，界面不阻塞（期间仍收预览帧）。
                end = time.monotonic() + 5
                while not win.record_armed and time.monotonic() < end:
                    yield
                self.assertTrue(win.record_armed)
                while win.record is None and time.monotonic() < end:
                    yield
                record = win.record
                self.assertIsNotNone(record)
                self.assertEqual(record.n, 3072)
                self.assertFalse(record.samples)
                self.assertEqual(len(record.minimum), 1024)
                self.assertEqual(record.trigger_index, 2048)
                self.assertEqual(record.envelope_source, "RISC-V")
                self.assertIn("触发估计", win.record_info.text())
                lo, hi = record.settings["trigger_window_s"]
                self.assertLessEqual(lo, record.settings["trigger_run_s"])
                self.assertLessEqual(record.settings["trigger_run_s"], hi)
                self.assertLessEqual(hi, record.settings["done_seen_s"])
                commands = board.commands[checkpoint:]
                types = [c[0] for c in commands]
                rec_cmd = next(c for c in commands if c[0] == "REC")
                self.assertEqual(rec_cmd[1], 2)
                self.assertIn("t", rec_cmd[1:])
                self.assertGreaterEqual(types.count("STAT"), 2)
                # 契约：done 后先 STOP 再 FMT 6 + CAP 包络，避免帧交错。
                fmt6 = types.index("FMT", types.index("REC"))
                while commands[fmt6] != ("FMT", 6):
                    fmt6 = types.index("FMT", fmt6 + 1)
                self.assertTrue(any(c == ("STOP",) for c in commands[:fmt6]))
                self.assertIn(("CAP",), commands[fmt6:])
                self.assertTrue(record.trigger_index is not None)
                # DEEPWIN：选区变化后取回样点级窗口，且与假板可预测模式逐点一致。
                win.region.setRegion((-64 / record.fs, 256 / record.fs))
                end = time.monotonic() + 8
                while not record.windows and time.monotonic() < end:
                    yield
                self.assertTrue(record.windows)
                self.assertTrue(board.deepwin_calls)
                start, length = board.deepwin_calls[-1]
                self.assertEqual(record.windows[(start, length)].samples,
                                 board.frozen[start:start + length])
                self.assertIn("样点级", win.layer_label.text())
                self.assertGreater(len(win.detail_curve.xData), 0)
                self.assertGreater(len(win.detail_band_min.xData), 0)
                # 导出当前视口。
                while win.workflow:
                    yield
                with patch.object(win, "output_folder", return_value=Path(temp)):
                    win.export_view_button.click()
                self.assertTrue((Path(temp) / "view.csv").is_file())
                self.assertTrue((Path(temp) / "view.json").is_file())
                saved = json.loads((Path(temp) / "view.json").read_text(encoding="utf8"))
                self.assertEqual(saved["trigger_window_s"], [lo, hi])
                self.assertEqual(saved["trigger_clock"], "host_poll")
                # early=1 时警告并提示可重新武装。
                board.early_trigger = True
                previous = record
                win.deep_trigger_button.click()
                end = time.monotonic() + 8
                while (win.record is previous or win.workflow) and time.monotonic() < end:
                    yield
                self.assertIsNot(win.record, previous)
                self.assertTrue(win.record.early)
                self.assertGreater(win.record.settings["trigger_run_s"], hi)
                self.assertIn("早于预热完成", win.record_info.text())

                # 连续触发记录：完成后自动重新武装。
                board.early_trigger = False
                win.deep_continuous.setChecked(True)
                before = win.record_arm_count
                win.deep_trigger_button.click()
                end = time.monotonic() + 8
                while win.record_arm_count < before + 2 and time.monotonic() < end:
                    yield
                win.deep_continuous.setChecked(False)
                self.assertGreaterEqual(win.record_arm_count, before + 2)

            self.drive(scope.parse_args([]), scenario, board)

    def test_record_cancel_and_bad_window(self):
        board = Device(fw="1.15.0")

        def scenario(win):
            while not win.board_ready:
                yield
            win.run_button.click()
            while win.workflow:
                yield
            win.pages.setCurrentIndex(1)
            win.depth.setCurrentIndex(win.depth.findData(3072))

            # ---- 取消武装：发 STOP、回空闲、不取包络、已冻结记录保留 -------
            checkpoint = len(board.commands)
            win.deep_trigger_button.click()
            end = time.monotonic() + 5
            while not win.record_armed and time.monotonic() < end:
                yield
            self.assertTrue(win.record_armed)
            self.assertTrue(win.cancel_button.isEnabled())
            win.cancel_button.click()
            while win.workflow:
                yield
            self.assertFalse(win.record_armed)
            self.assertIn("已取消武装", win.notice.text())
            sent = [c[0] for c in board.commands[checkpoint:]]
            self.assertIn("STOP", sent)
            self.assertNotIn("CAP", sent)         # 取消不取包络
            self.assertNotIn(("FMT", 6), board.commands[checkpoint:])
            self.assertIsNone(board.frozen)       # STOP 中止了未 done 的武装
            self.assertIsNone(win.record)

            # 取消后再触发仍可正常完成。
            win.deep_trigger_button.click()
            end = time.monotonic() + 8
            while win.record is None and time.monotonic() < end:
                yield
            self.assertIsNotNone(win.record)
            record = win.record
            self.assertEqual(record.n, 3072)
            self.assertEqual(len(record.minimum), 1024)
            while win.workflow:
                yield

            # ---- 窗口帧给非法码值：严格报「帧口径不一致」，不移位/不缓存 ----
            board.corrupt_window = True
            win.region.setRegion((512 / record.fs, 768 / record.fs))
            end = time.monotonic() + 8
            while "口径不一致" not in win.notice.text() and time.monotonic() < end:
                yield
            self.assertIn("口径不一致", win.notice.text())
            first, last = win.view_indices()
            self.assertIsNone(record.window_for(first, last))
            board.corrupt_window = False

        self.drive(scope.parse_args([]), scenario, board)

    def test_record_fallback_paths(self):
        # 分支 1：VER 报 fw=1.13 -> 连接时就判定为老流程。
        old_board = Device(fw="1.13.0")

        def old_scenario(win):
            while not win.board_ready:
                yield
            self.assertTrue(win.record_legacy)
            self.assertIn("老 PRE+CAP", win.notice.text())
            win.pages.setCurrentIndex(1)
            win.deep_trigger_button.click()
            while win.workflow:
                yield
            self.assertEqual(win.record.samples, old_board.samples)
            self.assertTrue(any(c[0] == "PRE" for c in old_board.commands))
            self.assertFalse(any(c[0] == "REC" for c in old_board.commands))

        self.drive(scope.parse_args([]), old_scenario, old_board)

        # 分支 2：VER 是 1.15 但 REC 回 501（老位流无 DEEP_FEED）-> 自动回退。
        board = Device(fw="1.15.0", rec_available=False)

        def scenario(win):
            while not win.board_ready:
                yield
            self.assertFalse(win.record_legacy)
            win.pages.setCurrentIndex(1)
            win.deep_trigger_button.click()
            while win.workflow:
                yield
            self.assertTrue(win.record_legacy)
            self.assertIn("老 PRE+CAP", win.notice.text())
            self.assertTrue(any(c[0] == "REC" for c in board.commands))
            self.assertEqual(win.record.samples, board.samples)
            self.assertEqual(win.record.trigger_index, 2048)

        self.drive(scope.parse_args([]), scenario, board)


    def test_auto_boot_paths(self):
        class MailboxDevice(scope.MailboxTransport):
            def __init__(self, device):
                super().__init__(mb_line=0x1000, mb_len=0x1040, mb_req=0x1044)
                self.device = device

            def send(self, cmd, *args):
                if not self.ready:
                    raise AssertionError("firmware command sent without a mailbox address")
                return self.device.send(cmd, *args)

        for state in (True, False, RuntimeError("JTAG 未找到板卡")):
            with self.subTest(configured=state):
                board = Device()
                mailbox = MailboxDevice(board)
                args = scope.parse_args([])
                args.auto_boot, args.boot_dir, args.xsdb = True, "release", "xsdb.bat"

                def download(*_):
                    self.assertFalse(mailbox.ready)
                    self.assertEqual(board.commands, [])
                    board.text("# MB line=0x2000 len=0x2040 req=0x2044")

                def scenario(win):
                    if isinstance(state, Exception):
                        while "无法确认" not in win.connection_label.text():
                            yield
                        self.assertIn(str(state), win.notice.text())
                        self.assertEqual(board.commands, [])
                    else:
                        while not win.board_ready:
                            yield
                        self.assertEqual([c[0] for c in board.commands], ["VER", "PLCHK", "STAT", "ENV"])
                        self.assertEqual(mailbox._addr[0], 0x1000 if state else 0x2000)

                with patch.object(boot, "pl_configured", return_value=state,
                                  side_effect=state if isinstance(state, Exception) else None), \
                     patch.object(boot, "download_release", side_effect=download) as flash:
                    self.drive(args, scenario, board, mailbox)
                    self.assertEqual(flash.call_count, int(state is False))

    def test_jtag_status_and_download_script(self):
        with tempfile.TemporaryDirectory() as folder:
            release = Path(folder)
            xsdb = release / "xsdb.bat"
            (release / "vivado.bat").touch()
            with patch.object(boot, "run_tcl", return_value="EES331_PL_DONE=1\n"):
                self.assertTrue(boot.pl_configured(xsdb))
            with patch.object(boot, "run_tcl", return_value="EES331_PL_DONE=0\n"):
                self.assertFalse(boot.pl_configured(xsdb))
            with patch.object(boot, "run_tcl", return_value="unknown\n"):
                with self.assertRaises(RuntimeError):
                    boot.pl_configured(xsdb)
            with self.assertRaises(ValueError):
                boot.download_release(xsdb, folder)
            for name in ("soc_min_wrapper.bit", "scope_v1.elf", "ps7_init.tcl"):
                (release / name).write_bytes(b"test")
            with patch.object(boot, "run_tcl", return_value="board_flash: done\n") as run:
                boot.download_release(xsdb, folder)
                script = run.call_args.args[1]
                self.assertLess(script.index("Expected exactly one"), script.index("rst -system\n"))
                self.assertLess(script.index("fpga -file $bit_file"), script.index("ps7_post_config\n"))
                self.assertLess(script.index("ps7_post_config\n"), script.index("dow $elf_file"))

    def test_run_tcl_captures_output_and_times_out(self):
        # 坑 #27：run_tcl 不能用 TemporaryDirectory + cwd=临时目录 + stdout=PIPE
        # （hw_server 继承 cwd/stdout ⇒ 清理报 WinError 32、超时后等不到 EOF）。
        text = boot.run_tcl(sys.executable, "print('EES331_PL_DONE=1')",
                            ("-c", "import sys; print('EES331_PL_DONE=1')"), 20)
        self.assertIn("EES331_PL_DONE=1", text)
        with self.assertRaises(RuntimeError) as raised:
            boot.run_tcl(sys.executable, "print('never')",
                         ("-c", "import time; time.sleep(30)"), 1.5)
        self.assertIn("超过", str(raised.exception))
        error = None
        try:
            boot.run_tcl(sys.executable, "print('x')",
                         ("-c", "import sys; print('EES331_ERROR=boom'); sys.exit(1)"), 20)
        except RuntimeError as exc:
            error = str(exc)
        self.assertIsNotNone(error)
        self.assertIn("boom", error)


if __name__ == "__main__":
    scope.force_utf8_stdio()
    unittest.main()
