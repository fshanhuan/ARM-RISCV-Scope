# SPDX-License-Identifier: MIT
"""Desktop presentation and preferences. Acquisition stays in scope_instrument."""
import math

from instrument_theme import ACCENT, icon


def workspace_class(QtCore, QtGui, QtWidgets):
    Qt = QtCore.Qt

    class Workspace:
        def setup_workspace(self):
            self.focused = False
            self.side_scroll.setVisible(self.settings.value("ui/sidebar", True, bool))
            self.sidebar_button.setChecked(not self.side_scroll.isHidden())
            self.splitter.setSizes([950, self.settings.value("ui/width", 290, int)])
            self.settings_page()
            self.channel.currentIndexChanged.connect(self.cal_channel.setCurrentIndex)
            shortcut_type = QtGui.QShortcut if hasattr(QtGui, "QShortcut") else QtWidgets.QShortcut
            self.secret_key = shortcut_type(QtGui.QKeySequence("Ctrl+Shift+L"), self)
            self.secret_key.activated.connect(self.open_lab)
            for index, name in enumerate(("wave", "record", "settings")):
                self.pages.setTabIcon(index, icon(QtGui, name, ACCENT))
            for widget, name in ((self.frame_button, "single"), (self.auto_button, "auto"),
                                 (self.cursor_button, "cursor"), (self.fft_button, "fft"),
                                 (self.history_button, "history"), (self.save_screen_button, "save"),
                                 (self.sidebar_button, "panel"), (self.focus_button, "focus")):
                widget.setIcon(icon(QtGui, name))
            for shortcut, action in (("F11", self.toggle_focus), ("Esc", self.escape_view),
                                     ("Ctrl+S", self.save_current), ("Ctrl+Shift+S", self.save_plot),
                                     ("Ctrl+1", lambda: self.pages.setCurrentIndex(0)),
                                     ("Ctrl+2", lambda: self.pages.setCurrentIndex(1)),
                                     ("Ctrl+3", lambda: self.pages.setCurrentIndex(2))):
                key = shortcut_type(QtGui.QKeySequence(shortcut), self)
                key.setAutoRepeat(False)
                key.activated.connect(action)
            self.scope_keys = []
            for shortcut, button in (("Space", self.run_button), ("S", self.frame_button),
                                     ("A", self.auto_button), ("C", self.cursor_button),
                                     ("F", self.fft_button), ("Home", self.reset_button),
                                     ("Left", self.back), ("Right", self.forward)):
                key = shortcut_type(QtGui.QKeySequence(shortcut), self)
                key.setAutoRepeat(shortcut in ("Left", "Right"))
                key.activated.connect(lambda b=button: b.click() if b.isVisible() else None)
                self.scope_keys.append(key)
            QtWidgets.QApplication.instance().focusChanged.connect(self.sync_keys)
            self.sync_keys()
            self.update_trigger_line()

        def sync_keys(self, *_):
            focus = QtWidgets.QApplication.focusWidget()
            editing = isinstance(focus, (QtWidgets.QAbstractSpinBox, QtWidgets.QLineEdit,
                                         QtWidgets.QComboBox, QtWidgets.QPlainTextEdit,
                                         QtWidgets.QSlider, QtWidgets.QTabBar, QtWidgets.QCheckBox))
            for key in self.scope_keys:
                key.setEnabled(not editing and self.pages.currentIndex() == 0)

        def save_plot(self):
            if self.pages.currentIndex() != 0 or self.frame is None:
                return
            snapshot = self.wave.grab()
            path, _ = QtWidgets.QFileDialog.getSaveFileName(self, "导出波形图", "waveform.png", "PNG (*.png)")
            if path:
                self.notice.setText(f"已导出波形图 · {path}" if snapshot.save(path, "PNG") else "波形图保存失败")

        def copy_readings(self):
            lines = [self.measure_source.text() + self.scale_note.text(), self.measurement_state.text()]
            for key, widget in self.readings.items():
                title = "交流 RMS" if key == "RMS" else key
                lines.append(f"{title}\t{widget.text()}")
            QtWidgets.QApplication.clipboard().setText("\n".join(lines))
            self.notice.setText("已复制当前读数和测量来源")

        def save_current(self):
            if self.pages.currentIndex() == 0:
                self.save_screen_button.click()
            elif self.pages.currentIndex() == 1:
                self.save_record_button.click()

        def change_sidebar(self, enabled):
            self.side_scroll.setVisible(enabled)
            self.settings.setValue("ui/sidebar", enabled)
            if enabled:
                self.splitter.setSizes([max(1, self.width() - 330), self.settings.value("ui/width", 290, int)])

        def toggle_focus(self):
            if self.pages.currentIndex() != 0 and not self.focused:
                return
            self.focused = not self.focused
            if self.focused:
                self.was_maximized = self.isMaximized()
                self.normal_bounds = self.geometry()
                self.showFullScreen()
            elif self.was_maximized:
                self.showMaximized()
            else:
                self.showNormal()
                self.setGeometry(self.normal_bounds)
            for corner in (Qt.Corner.TopLeftCorner, Qt.Corner.TopRightCorner):
                self.pages.cornerWidget(corner).setVisible(not self.focused)
            self.pages.tabBar().setVisible(not self.focused)
            self.side_scroll.setVisible(not self.focused and self.sidebar_button.isChecked())
            self.sidebar_button.setVisible(not self.focused)
            self.focus_button.setText("退出全屏" if self.focused else "全屏")

        def escape_view(self):
            if self.team.isVisible():
                self.close_team()
            else:
                self.leave_focus()

        def leave_focus(self):
            if self.focused:
                self.toggle_focus()

        def step_field(self, form, title, combo):
            row = QtWidgets.QHBoxLayout()
            row.setSpacing(4)
            label = self.label(title, "section")
            label.setBuddy(combo)
            for delta, symbol in ((-1, "−"), (1, "+")):
                if delta == 1:
                    row.addWidget(combo, 1)
                button = self.button(symbol, lambda _, d=delta: self.step_choice(combo, d), row)
                button.setObjectName("step")
                button.setFixedWidth(26)
                button.setAccessibleName(title + ("上一档" if delta < 0 else "下一档"))
                self.steppers.append((combo, delta, button))
            combo.currentIndexChanged.connect(self.refresh_steps)
            form.addRow(label, row)

        def refresh_steps(self, *_):
            for combo, delta, button in self.steppers:
                button.setEnabled(combo.isEnabled() and 0 <= combo.currentIndex() + delta < combo.count())

        def step_choice(self, combo, delta):
            index = combo.currentIndex() + delta
            if combo.isEnabled() and 0 <= index < combo.count():
                combo.setCurrentIndex(index)

        def settings_page(self):
            scroll = QtWidgets.QScrollArea()
            scroll.setWidgetResizable(True)
            page = QtWidgets.QWidget()
            layout = QtWidgets.QVBoxLayout(page)
            layout.setContentsMargins(16, 16, 16, 16)
            layout.setSpacing(13)
            top = QtWidgets.QHBoxLayout()
            top.addWidget(self.label("设置与帮助", "product"))
            self.team_button = self.button("开发团队   ›", self.open_team, top)
            self.team_button.setCursor(Qt.CursorShape.PointingHandCursor)
            self.team_button.setStyleSheet("QPushButton { color:#215948; background:#e3efe6; border:none; "
                                          "border-radius:9px; padding:5px 16px } "
                                          "QPushButton:hover { background:#cee7d8 }")
            top.addStretch()
            self.version_button = self.button("EES-331   /   " + (QtWidgets.QApplication.applicationVersion() or "开发版"),
                                              self.version_tap, top)
            self.version_button.setObjectName("soft")
            self.version_button.setToolTip("五次轻触，打开波形实验室")
            self.tap_count = 0
            self.tap_clock = QtCore.QElapsedTimer()
            layout.addLayout(top)
            columns = QtWidgets.QHBoxLayout()
            columns.setSpacing(14)
            layout.addLayout(columns)
            prefs, box = self.panel()
            columns.addWidget(prefs, 1)
            box.setSpacing(9)
            box.addWidget(self.label("显示与操作", "heading"))
            self.grid_toggle = QtWidgets.QCheckBox("显示波形网格")
            self.motion_toggle = QtWidgets.QCheckBox("启用轻微过渡动画")
            for widget, key in ((self.grid_toggle, "grid"), (self.motion_toggle, "motion")):
                widget.setChecked(self.settings.value("ui/" + key, True, bool))
                widget.toggled.connect(lambda on, k=key: self.settings.setValue("ui/" + k, on))
                box.addWidget(widget)
            self.grid_toggle.toggled.connect(self.set_grid)
            self.set_grid(self.grid_toggle.isChecked())
            box.addWidget(self.board_env)
            box.addWidget(self.label("回放速率", "section"))
            self.play_rate = QtWidgets.QComboBox()
            self.play_rate.setModel(self.speed.model())
            self.play_rate.setCurrentIndex(self.speed.currentIndex())
            self.speed.currentIndexChanged.connect(self.play_rate.setCurrentIndex)
            box.addWidget(self.play_rate)
            self.play_rate.currentIndexChanged.connect(self.change_rate)
            self.change_rate()
            self.button("恢复显示默认值", self.reset_display, box)
            box.addWidget(self.label("电压校准", "heading"))
            calibration = QtWidgets.QHBoxLayout()
            self.cal_channel = self.combo([(f"CH {n}", n) for n in range(3)], self.channel.currentData())
            self.cal_channel.setAccessibleName("校准通道")
            calibration.addWidget(self.cal_channel)
            self.calibrate_button = self.button("电压校准…", self.calibrate, calibration)
            self.cal_channel.currentIndexChanged.connect(self.refresh_calibration)
            box.addLayout(calibration)
            self.cal_summary = self.label("")
            self.cal_summary.setWordWrap(True)
            box.addWidget(self.cal_summary)
            box.addStretch()
            shortcuts, help_box = self.panel()
            columns.addWidget(shortcuts, 1)
            help_box.addWidget(self.label("快捷操作", "heading"))
            for key, desc in (("空格", "运行或停止"), ("S   /   A", "单次捕获  /  自动设置"),
                              ("C   /   F", "游标  /  同帧频谱"), ("←   /   →", "历史快照逐帧浏览"),
                              ("Home", "复位视图"), ("Ctrl + S", "保存当前波形或记录"),
                              ("Ctrl + Shift + S", "仅导出示波器波形图"),
                              ("F11   /   Esc", "波形全屏  /  退出全屏"), ("Ctrl + 1 / 2 / 3", "切换页面")):
                row = QtWidgets.QHBoxLayout()
                row.addWidget(self.label(key, "section"), 1)
                row.addWidget(self.label(desc), 2)
                help_box.addLayout(row)
            guide, notes = self.panel()
            layout.addWidget(guide)
            notes.addWidget(self.label("使用提示", "heading"))
            for tip in ("滚轮缩放时间，Ctrl + 滚轮缩放幅度。拖动平移，双击复位。视图缩放不会更改采集参数。",
                        "拖动橙色横线或直接输入 mV 设置触发电平。单次等待过久时，检查边沿和电平是否与波形相交。",
                        "历史快照保留最近 500 帧。浏览时后台采集可继续，点击「返回实时」退出快照。",
                        "深记录先显示包络，拖动选区读取原始样点。包络只表示区间极值，不能还原桶内波形。",
                        "连续浏览省略帧间空白。真实时间轴按电脑收帧时间定位，不代表硬件连续采样。",
                        "本地包络和 FFT 共用原始样点。v1.18 自动触发和单次使用板端包络，仅有极值时无法重建完整频谱。",
                        "标称电压按 0–1 V 换算。可在本页逐通道校准，波形 CSV 保留原始码。"):
                note = self.label(tip)
                note.setWordWrap(True)
                notes.addWidget(note)
            layout.addStretch()
            scroll.setWidget(page)
            from scope_team import TeamPage
            self.settings_stack = QtWidgets.QStackedWidget()
            self.settings_stack.addWidget(scroll)
            self.team = TeamPage(self.motion_toggle, self.close_team)
            self.team.setMinimumHeight(395)
            self.settings_stack.addWidget(self.team)
            self.pages.addTab(self.settings_stack, "设置与帮助")

        def open_team(self):
            self.settings_stack.setCurrentWidget(self.team)
            self.team.back.setFocus()

        def close_team(self):
            self.settings_stack.setCurrentIndex(0)
            self.team_button.setFocus()

        def refresh_calibration(self, *_):
            channel = self.cal_channel.currentData()
            self.calibrate_button.setText(self.calibrate_button_text(channel))
            self.cal_summary.setText("CH %d   ·   %s" % (
                channel, "已使用实测增益与零点" if self.settings.value(
                    f"calibration/{channel}/enabled", False, bool) else "标称 0–1 V，尚未校准"))

        def version_tap(self):
            if not self.tap_clock.isValid() or self.tap_clock.elapsed() > 1500:
                self.tap_count = 0
            self.tap_clock.start()
            self.tap_count += 1
            if self.tap_count >= 5:
                self.tap_count = 0
                self.open_lab()

        def open_lab(self):
            if self.pages.currentIndex() != 2:
                return
            if getattr(self, "lab", None) is not None:
                self.lab.raise_()
                return
            # A separate, synthetic XY display. Never touch the live instrument.
            dialog = QtWidgets.QDialog(self)
            self.lab = dialog
            dialog.setAttribute(Qt.WidgetAttribute.WA_DeleteOnClose)
            dialog.finished.connect(self.close_lab)
            dialog.setWindowTitle("EES-331   /   隐藏实验室")
            layout = QtWidgets.QVBoxLayout(dialog)
            layout.addWidget(self.label("李萨如曲线", "heading"))
            layout.addWidget(self.label("独立模拟信号   ·   不影响采集与记录"))
            canvas = QtWidgets.QLabel()
            layout.addWidget(canvas)
            row = QtWidgets.QHBoxLayout()
            layout.addLayout(row)
            ratio = self.combo([("1 ∶ 1", (1, 1)), ("2 ∶ 3", (2, 3)), ("3 ∶ 5", (3, 5)),
                                ("心形", (0, 0))])
            ratio.setCurrentIndex(1)
            row.addWidget(ratio, 1)
            timer = QtCore.QTimer(dialog)
            timer.setInterval(40)
            phase = .6

            def render():
                nonlocal phase
                a, b = ratio.currentData()
                pix = QtGui.QPixmap(360, 248)
                pix.fill(QtGui.QColor("#ffffff"))
                path = QtGui.QPainterPath()
                for i in range(801):
                    t = i * math.tau / 800
                    if a:
                        x, y = math.sin(a*t + phase), math.sin(b*t)
                    else:
                        x = math.sin(t)**3
                        y = (13*math.cos(t)-5*math.cos(2*t)-2*math.cos(3*t)-math.cos(4*t))/17
                        x *= 1 + .06 * math.sin(phase * 5)
                    (path.lineTo if i else path.moveTo)(180 + 129*x, 120 - 105*y)
                painter = QtGui.QPainter(pix)
                painter.setRenderHint(QtGui.QPainter.RenderHint.Antialiasing)
                painter.setPen(QtGui.QPen(QtGui.QColor(ACCENT if a else "#bd5271"), 2))
                painter.drawPath(path)
                painter.end()
                canvas.setPixmap(pix)
                phase += .025

            play = QtWidgets.QPushButton("播放")
            row.addWidget(play)

            def toggle():
                if timer.isActive():
                    timer.stop()
                    play.setText("播放")
                else:
                    timer.start()
                    play.setText("暂停")

            timer.timeout.connect(render)
            play.clicked.connect(toggle)
            ratio.currentIndexChanged.connect(render)
            render()
            if self.motion_toggle.isChecked():
                toggle()
            dialog.show()

        def close_lab(self, *_):
            self.lab = None

        def change_rate(self, *_):
            fps = self.play_rate.currentData()
            self.speed.setCurrentIndex(self.play_rate.currentIndex())
            self.settings.setValue("ui/fps", fps)
            self.player.setInterval(round(1000 / fps))
            self.play.setToolTip(f"按 {fps} 帧/秒回放快照，可在设置中调整")

        def set_grid(self, value):
            for plot in (self.wave, self.overview, self.detail, self.spectrum):
                plot.showGrid(x=value, y=value, alpha=.22)

        def reset_display(self):
            self.env_preview.setChecked(False)
            self.grid_toggle.setChecked(True)
            self.motion_toggle.setChecked(True)
            self.play_rate.setCurrentIndex(self.play_rate.findData(10))
            self.settings.setValue("ui/width", 290)
            self.sidebar_button.setChecked(True)
            self.change_sidebar(True)
            self.reset_view()

    return Workspace
