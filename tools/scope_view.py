# SPDX-License-Identifier: MIT
"""Display-only controls for the desktop instrument. No transport commands."""
from collections import deque
import time

import protocol


def view_classes(pg, QtCore, QtGui, QtWidgets):
    import numpy as np
    Qt = QtCore.Qt

    class ScopeBox(pg.ViewBox):
        def wheelEvent(self, ev, axis=None):
            # Zoom about the sample below the pointer, independent of acquisition.
            if axis is None:
                axis = 1 if ev.modifiers() & Qt.KeyboardModifier.ControlModifier else 0
            super().wheelEvent(ev, axis=axis)

        def mouseDoubleClickEvent(self, ev):
            if ev.button() == Qt.MouseButton.LeftButton:
                self.scene().views()[0].window().reset_view()
                ev.accept()

    class ScopeView:
        def init_view(self, graphs):
            self.history = deque(maxlen=500)
            self.run_epoch = self.opened_at if self.running else None
            self.time_offset = 0.
            self.x_step = 1.
            self.input_ns = None
            self.neighbors = self.wave.plot(pen=pg.mkPen("#65bdb8", width=1.2), connect="finite")
            self.neighbors.setZValue(-2)
            self.neighbor_key = None
            self.review = ()
            self.manual_view = False
            self.view_key = None
            self.rx_bytes = self.paints = self.accepted = 0
            self.paint_pending = False
            self.stat_start = time.monotonic()
            self.last_counts = (0, 0, 0)
            self.wave.viewport().installEventFilter(self)
            box = self.wave.getViewBox()
            box.setMouseMode(pg.ViewBox.PanMode)
            box.sigRangeChangedManually.connect(self.lock_view)
            self.wave.hideButtons()
            self.wave.setMenuEnabled(False)
            self.wave.setToolTip("滚轮缩放时间轴 · Ctrl + 滚轮缩放幅度 · 左键拖动 · 双击复位")
            self.trace = pg.ImageItem(axisOrder="row-major")
            self.trace.setZValue(-5)
            self.wave.addItem(self.trace, ignoreBounds=True)
            self.trace.hide()
            self.hits = np.zeros((384, 1024), dtype=np.float32)
            self.trace_key = None
            self.last_trace = None
            self.trace_time = 0
            bar = QtWidgets.QHBoxLayout()
            self.mode = self.combo([("普通波形", 0), ("余辉 100 ms", .1), ("余辉 1 s", 1),
                                    ("无限余辉", -1), ("彩色密度", -2)])
            self.mode.setToolTip("彩色密度按显示帧累计，蓝 → 青 → 黄 → 红表示出现次数从少到多")
            self.mode.currentIndexChanged.connect(self.change_mode)
            bar.addWidget(self.mode)
            self.clear_trace = self.button("清除", self.clear_hits, bar)
            self.clear_trace.setEnabled(False)
            self.view_note = self.label("滚轮缩放时间   Ctrl + 滚轮缩放幅度   拖动平移")
            bar.addWidget(self.view_note, 1)
            self.button("复位视图", self.reset_view, bar)
            graphs.addLayout(bar)
            graphs.addWidget(self.wave, 4)
            strip = QtWidgets.QHBoxLayout()
            self.history_button = self.button("历史", self.toggle_history, strip)
            self.history_button.setEnabled(False)
            self.back = self.button("◀", lambda: self.step_history(-1), strip)
            self.play = self.button("播放", self.toggle_play, strip)
            self.forward = self.button("▶", lambda: self.step_history(1), strip)
            self.timeline = QtWidgets.QSlider(Qt.Orientation.Horizontal)
            self.timeline.setRange(0, 0)
            self.timeline.valueChanged.connect(self.show_history)
            strip.addWidget(self.timeline, 1)
            self.position = self.label("等待波形")
            strip.addWidget(self.position)
            self.player = QtCore.QTimer(self)
            self.player.timeout.connect(lambda: self.step_history(1))
            self.history_button.setToolTip("冻结最近 500 帧的浏览快照，后台继续采集")
            self.play.setToolTip("按 10 帧/秒回放当前历史快照")
            for item in (self.timeline, self.back, self.forward, self.play):
                item.setEnabled(False)
            graphs.addLayout(strip)

        def eventFilter(self, obj, event):
            if (event.type() == QtCore.QEvent.Type.Paint and self.paint_pending
                    and obj is self.wave.viewport()):
                self.paints += 1
                self.paint_pending = False
            return super().eventFilter(obj, event)

        def update_meter(self):
            now = time.monotonic()
            dt = now - self.stat_start
            if dt < 1:
                return
            model = self.stream_model
            received = self.accepted if self.is_demo else model.frames_ok
            counts = (received, self.paints, self.rx_bytes)
            fps, drawn, speed = [(a-b)/dt for a, b in zip(counts, self.last_counts)]
            self.last_counts, self.stat_start = counts, now
            link = ("模拟生成" if self.is_demo else "文件读取" if self.is_file else "接收")
            stats = f"{link}  {fps:.1f} fps     波形绘制  {drawn:.1f} fps"
            if not self.is_demo:
                stats += (f"     {speed/1024:.2f} KiB/s     坏帧 {model.bad_frames}"
                          f"     CRC 错误 {model.bad_crc}     序号跳变 {model.seq_gaps}")
            self.meter.setText(stats)

        def start_clock(self):
            if self.run_epoch is None:
                self.run_epoch = time.monotonic()

        def elapsed(self):
            return time.monotonic() - self.run_epoch if self.run_epoch is not None else 0.

        def accept_preview(self, frame, fs):
            self.start_clock()
            step = 1 / fs
            if frame.get("is_env"):
                bins = len(frame["values"]) // 2
                ns = frame.get("input_ns", self.input_ns)
                # Firmware repeats samples for NS < 128. Never invent bucket timing.
                if frame.get("measurement"):
                    step = protocol.preview_buckets(ns)[0] / fs
                else:
                    step = (ns // bins) / fs if ns and bins and ns >= bins else None
            self.accepted += 1
            self.history.append((frame, fs, self.frame_timebase, time.time(), self.elapsed(), step))
            self.history_button.setEnabled(True)
            if not self.review:
                self.frame, self.frame_fs = frame, fs
                self.position.setText(f"已缓存 {len(self.history)} / 500 帧")
                self.redraw = True

        def toggle_history(self):
            self.stop_play()
            entering = not self.review
            self.review = tuple(self.history) if entering else ()
            self.view_key = None
            self.sync_display.setEnabled(not entering and not self.trigger_mode.currentData())
            self.history_button.setText("返回实时" if entering else "历史")
            self.timeline.setEnabled(entering)
            self.play.setEnabled(len(self.review) > 1)
            self.clear_hits()
            if entering:
                with QtCore.QSignalBlocker(self.timeline):
                    self.timeline.setMaximum(len(self.review)-1)
                    self.timeline.setValue(len(self.review)-1)
                self.show_history(self.timeline.value())
            else:
                self.back.setEnabled(False)
                self.forward.setEnabled(False)
                self.frame, self.frame_fs = self.history[-1][:2]
                self.position.setText(f"已缓存 {len(self.history)} / 500 帧")
                self.draw_scope()
            self.update_controls()

        def show_history(self, i):
            if not self.review:
                return
            self.frame, self.frame_fs, _, stamp, elapsed, step = self.review[i]
            self.back.setEnabled(i > 0)
            self.forward.setEnabled(i+1 < len(self.review))
            if not self.forward.isEnabled():
                self.stop_play()
            clock = time.strftime("%H:%M:%S", time.localtime(stamp))
            label = "回放" if self.is_file else "运行"
            self.position.setText(f"{i+1}/{len(self.review)}   {label} {elapsed:.3f} s   {clock}.{int(stamp*1000)%1000:03d}")
            self.position.setToolTip("按上位机收到帧的时刻定位帧尾，帧间空白没有样点。黄色为当前帧，青色为相邻帧。"
                                     if step else "缺少可靠的桶间隔，横轴保留桶编号。")
            self.draw_scope()

        def history_axis(self, frame, gain, zero):
            """Locate each frame independently. UART/file delivery is not continuous sampling."""
            env = bool(frame.get("is_env"))
            n = len(frame["values"]) // (2 if env else 1)
            old = self.time_offset
            self.time_offset = 0.
            self.x_step = 1. if env else 1 / self.frame_fs
            if not self.review or self.review[self.timeline.value()][5] is None:
                if self.neighbor_key is not None:
                    self.neighbors.clear()
                    self.neighbor_key = None
                return False
            _, _, _, _, end, step = self.review[self.timeline.value()]
            self.time_offset = end - (n-1)*step
            self.x_step = step
            if self.manual_view and old != self.time_offset:
                self.wave.getViewBox().translateBy(x=self.time_offset-old)
            key = (frame["ch"], env, gain, zero)
            if key != self.neighbor_key:
                self.neighbor_key = key
                xs, ys = [], []
                for f, _, _, _, t, dt in self.review:
                    if f["ch"] != frame["ch"] or bool(f.get("is_env")) != env or dt is None:
                        continue
                    data = np.asarray(f["values"], dtype=float)
                    for line in (data[::2], data[1::2]) if env else (data,):
                        xs.append(np.r_[t + (np.arange(len(line))-len(line)+1)*dt, np.nan])
                        ys.append(np.r_[line*gain+zero, np.nan])
                self.neighbors.setData(np.concatenate(xs), np.concatenate(ys), connect="finite")
            return True

        def stop_play(self):
            self.player.stop()
            self.play.setText("播放")

        def toggle_play(self):
            if self.player.isActive():
                self.stop_play()
            elif len(self.review) > 1:
                if not self.forward.isEnabled():
                    self.timeline.setValue(0)
                self.player.start(100)
                self.play.setText("暂停")

        def step_history(self, delta):
            self.timeline.setValue(self.timeline.value()+delta)

        def lock_view(self, *_):
            self.manual_view = True
            self.wave.getAxis("bottom").setTickSpacing()
            self.wave.getAxis("left").setTickSpacing()
            self.view_note.setText("手动视图   ·   双击波形复位")

        def update_view_note(self):
            if self.manual_view:
                self.view_note.setText("手动视图   ·   双击波形复位")
            elif self.mode.currentData() == -2:
                self.view_note.setText('出现次数　少　<span style="color:#468aff">■</span> '
                                       '<span style="color:#00dcda">■</span> '
                                       '<span style="color:#ffdb42">■</span> '
                                       '<span style="color:#ff522b">■</span>　多')
            else:
                self.view_note.setText("滚轮缩放时间   Ctrl + 滚轮缩放幅度   拖动平移")

        def reset_view(self, *_):
            self.manual_view = False
            self.update_view_note()
            self.draw_scope()

        def change_mode(self, *_):
            self.clear_hits()
            mode = self.mode.currentData()
            self.update_view_note()
            self.clear_trace.setEnabled(bool(mode))
            colors = ([(0,0,0,0), (37,101,255,190), (0,220,218,230),
                       (255,219,66,250), (255,68,31,255)] if mode == -2 else
                      [(0,0,0,0), (12,180,167,140), (109,255,230,245)])
            self.trace.setLookupTable(pg.ColorMap(np.linspace(0, 1, len(colors)), colors)
                                      .getLookupTable(nPts=256, alpha=True))
            self.draw_scope()

        def clear_hits(self):
            self.hits.fill(0)
            self.trace.hide()
            self.last_trace = None

        def fade_trace(self):
            mode = self.mode.currentData()
            if mode <= 0 or not self.trace.isVisible() or self.review or not self.running:
                return
            age = time.monotonic() - self.trace_time
            if age > 2 * mode:
                self.trace.hide()
            elif age > .07:
                self.trace.setOpacity(float(np.exp(-1.5 * age / mode)))

        def add_trace(self, values, gain, zero, envelope):
            mode = self.mode.currentData()
            if not mode:
                return
            h, w = self.hits.shape
            n = len(values) // 2 if envelope else len(values)
            if n < 2:
                return
            key = (self.view_key, n, self.sync_display.isChecked(), self.trigger_mode.currentData())
            if key != self.trace_key or (self.review and self.last_trace is not self.frame):
                self.clear_hits()
                self.trace_key = key
            if self.last_trace is self.frame:
                return
            now = time.monotonic()
            if mode > 0:
                self.hits *= np.exp(-3 * (now-self.trace_time)/mode)
            self.trace_time = now
            self.last_trace = self.frame
            # Rasterize continuous segments, retaining both extrema in envelope mode.
            x = np.arange(n) - self.display_origin
            cols = np.linspace(0, n-1, w)
            low = values[::2] if envelope else values
            high = values[1::2] if envelope else values
            a = np.interp(cols, x, low, right=np.nan)
            b = np.interp(cols, x, high, right=np.nan)
            valid = np.isfinite(a) & np.isfinite(b)
            if not valid.any():
                return
            idx = np.flatnonzero(valid)
            lo = np.minimum(a[idx], a[np.maximum(idx-1, 0)])
            hi = np.maximum(b[idx], b[np.maximum(idx-1, 0)])
            y0, y1 = (np.clip(np.rint(v*(h-1)/4095), 0, h-1).astype(int) for v in (lo, hi))
            delta = np.zeros((h+1, w), dtype=np.int16)
            delta[y0, idx] = 1
            delta[y1+1, idx] = -1
            self.hits += delta[:-1].cumsum(axis=0, dtype=np.int16)
            span = (n-1)*self.x_step
            dx, dy = span/(w-1), gain*4095/(h-1)
            top = max(4., float(self.hits.max())) if mode == -2 else 3.
            self.trace.setImage(np.sqrt(self.hits), levels=(0, np.sqrt(top)), autoLevels=False)
            self.trace.setRect(QtCore.QRectF(self.time_offset-dx/2, zero-dy/2, w*dx, h*dy))
            self.trace.setOpacity(1.)
            self.trace.show()

    return ScopeView, ScopeBox
