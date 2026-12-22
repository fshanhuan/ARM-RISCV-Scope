# SPDX-License-Identifier: MIT
"""Windows application entry point for the EES331 scope."""

import argparse
import os
from pathlib import Path
import re
import shutil
import sys

from instrument_theme import ASSETS, STYLE
import scope_serial as scope


APP_NAME = "EES331 示波器"
# 从上位机 v1.17.0 起独立编号，板端能力仍依据固件实际回复判断。
# 安装包文件名（scripts\build_scope_installer.ps1 -> EES331-Scope-Setup-<APP_VERSION>-x64.exe）
# 和 app.setApplicationVersion() 都从这里读，别在别处再写一份版本串。
APP_VERSION = "1.18.0"
ICON = Path(__file__).with_name("windows") / "ees331.ico"


def find_xsdb():
    for candidate in (os.getenv("XSDB"), shutil.which("xsdb.bat"),
                      shutil.which("xsdb.exe")):
        if candidate and Path(candidate).is_file():
            return candidate
    vivado = os.getenv("XILINX_VIVADO")
    if vivado:
        candidate = Path(vivado) / "bin" / "xsdb.bat"
        if candidate.is_file():
            return str(candidate)
    return ""


def create_source_dialog(settings):
    from PySide6 import QtCore, QtGui, QtWidgets
    from serial.tools import list_ports

    class DataSourceDialog(QtWidgets.QDialog):
        MODES = (
            ("模拟演示", "demo", "生成模拟波形，可试用游标、FFT、CSV 导出和截图。"),
            ("连接板卡 · USB-JTAG 与串口", "mailbox", "选择控制台串口和 Vivado XSDB。冷启动时可由软件检查并下载板卡程序。"),
            ("连接板卡 · PL UART", "serial", "选择接到板卡 PL UART（J8）的串口，由该端口收发数据。"),
            ("连接板卡 · 只读", "dry", "从控制台串口读取板卡正在发送的波形和状态。"),
            ("回放原始抓包", "replay", "打开串口采集工具保存的 .bin 文件，查看波形并导出数据。"),
        )

        def __init__(self, settings):
            super().__init__()
            self.settings = settings
            self.session = None
            self.setWindowTitle(APP_NAME)
            self.setStyleSheet(STYLE)
            self.resize(610, 350)
            layout = QtWidgets.QVBoxLayout(self)
            layout.setContentsMargins(28, 24, 28, 24)
            layout.setSpacing(16)

            title = QtWidgets.QLabel(APP_NAME)
            title.setObjectName("product")
            title_row = QtWidgets.QHBoxLayout()
            mascot = QtWidgets.QLabel()
            mascot.setPixmap(QtGui.QPixmap(str(ASSETS / "otter.png")).scaled(
                46, 46, QtCore.Qt.AspectRatioMode.KeepAspectRatio,
                QtCore.Qt.TransformationMode.SmoothTransformation))
            title_row.addWidget(mascot)
            title_row.addWidget(title, 1)
            layout.addLayout(title_row)

            self.form = QtWidgets.QFormLayout()
            self.form.setHorizontalSpacing(18)
            self.form.setVerticalSpacing(12)
            self.form.setFieldGrowthPolicy(QtWidgets.QFormLayout.AllNonFixedFieldsGrow)
            layout.addLayout(self.form)

            self.mode = QtWidgets.QComboBox()
            for label, key, _ in self.MODES:
                self.mode.addItem(label, key)
            self.form.addRow("数据源", self.mode)

            self.shape = QtWidgets.QComboBox()
            for label, key in (("三角波", "triangle"), ("正弦波", "sine"),
                               ("方波", "square"), ("噪声", "noise")):
                self.shape.addItem(label, key)
            self.form.addRow("演示波形", self.shape)

            self.port = QtWidgets.QComboBox()
            self.port.setEditable(True)
            self.port.setInsertPolicy(QtWidgets.QComboBox.NoInsert)
            self.port.lineEdit().setPlaceholderText("选择设备或输入 COM 端口")
            self.port_row = self._row_with_button(self.port, "刷新", self.refresh_ports)
            self.form.addRow("控制台串口", self.port_row)

            self.baud = QtWidgets.QComboBox()
            self.baud.setEditable(True)
            self.baud.addItems(["115200", "1843200"])
            self.baud.setCurrentText(settings.value("baud", "115200", str))
            self.baud.setValidator(QtGui.QIntValidator(1, 10000000, self))
            self.form.addRow("波特率", self.baud)

            self.xsdb, self.xsdb_row = self._file_row(
                "浏览…", "选择 Vivado XSDB", "XSDB (xsdb.bat xsdb.exe)")
            self.xsdb.setText(settings.value("xsdb", "", str) or find_xsdb())
            self.xsdb.setPlaceholderText("Vivado 安装目录中的 bin\\xsdb.bat")
            self.form.addRow("XSDB 路径", self.xsdb_row)

            self.auto_boot = QtWidgets.QCheckBox("FPGA 未配置时自动下载")
            self.auto_boot.setChecked(settings.value("auto_boot", False, bool))
            self.form.addRow("上电启动", self.auto_boot)
            self.boot_dir = QtWidgets.QLineEdit(settings.value("boot_dir", "", str))
            self.boot_dir.setPlaceholderText("解压后的板卡发布目录")
            self.boot_row = self._row_with_button(self.boot_dir, "选择…", self._select_boot_dir)
            self.form.addRow("板卡发布包", self.boot_row)
            self.auto_boot.toggled.connect(self._update_form)

            self.mailbox_capture, self.mailbox_row = self._file_row(
                "浏览…", "选择本次固件的启动抓包", "抓包文本 (*.txt)")
            self.mailbox_capture.setPlaceholderText("留空时从板卡启动信息自动获取")
            self.form.addRow("邮箱地址来源", self.mailbox_row)

            self.replay, self.replay_row = self._file_row(
                "浏览…", "打开串口抓包", "原始抓包 (*.bin)")
            self.form.addRow("抓包文件", self.replay_row)

            self.help_text = QtWidgets.QLabel()
            self.help_text.setWordWrap(True)
            layout.addWidget(self.help_text)
            layout.addStretch()

            buttons = QtWidgets.QDialogButtonBox()
            self.start_button = buttons.addButton("开始演示", QtWidgets.QDialogButtonBox.AcceptRole)
            self.start_button.setObjectName("primary")
            self.start_button.setDefault(True)
            buttons.addButton("退出", QtWidgets.QDialogButtonBox.RejectRole)
            buttons.accepted.connect(self._start)
            buttons.rejected.connect(self.reject)
            layout.addWidget(buttons)

            mode_index = self.mode.findData(settings.value("mode", "demo", str))
            self.mode.setCurrentIndex(max(0, mode_index))
            self.mode.currentIndexChanged.connect(self._update_form)
            self.refresh_ports(settings.value("port", "", str))
            self._update_form()

        @staticmethod
        def _row_with_button(field, button_text, action):
            row = QtWidgets.QWidget()
            layout = QtWidgets.QHBoxLayout(row)
            layout.setContentsMargins(0, 0, 0, 0)
            layout.addWidget(field, 1)
            button = QtWidgets.QPushButton(button_text)
            button.setAutoDefault(False)
            button.clicked.connect(lambda: action())
            layout.addWidget(button)
            return row

        def _file_row(self, button_text, title, file_filter):
            field = QtWidgets.QLineEdit()

            def browse():
                path, _ = QtWidgets.QFileDialog.getOpenFileName(self, title, field.text(), file_filter)
                if path:
                    field.setText(os.path.normpath(path))

            return field, self._row_with_button(field, button_text, browse)

        def refresh_ports(self, preferred=None):
            current = self.selected_port() if preferred is None else preferred
            self.port.clear()
            try:
                ports = sorted(list_ports.comports())
            except OSError:
                ports = []
            for port in ports:
                self.port.addItem(f"{port.device}  ·  {port.description}", port.device)
            match = self.port.findData(current)
            self.port.setCurrentIndex(match)
            if match < 0:
                self.port.setEditText(current)

        def selected_port(self):
            text = self.port.currentText().strip()
            match = re.fullmatch(r"(COM[1-9]\d*)(?:\s+·.*)?", text, flags=re.IGNORECASE)
            return match[1].upper() if match else text

        def _select_boot_dir(self):
            folder = QtWidgets.QFileDialog.getExistingDirectory(self, "选择解压后的板卡发布目录",
                                                                self.boot_dir.text())
            if folder:
                self.boot_dir.setText(os.path.normpath(folder))

        def _update_form(self):
            mode = self.mode.currentData()
            hardware = mode in ("mailbox", "serial", "dry")
            self.form.setRowVisible(self.shape, mode == "demo")
            self.form.setRowVisible(self.port_row, hardware)
            self.form.setRowVisible(self.baud, hardware)
            self.form.setRowVisible(self.xsdb_row, mode == "mailbox")
            self.form.setRowVisible(self.auto_boot, mode == "mailbox")
            boot = mode == "mailbox" and self.auto_boot.isChecked()
            self.form.setRowVisible(self.boot_row, boot)
            self.form.setRowVisible(self.mailbox_row, mode == "mailbox")
            self.form.setRowVisible(self.replay_row, mode == "replay")
            self.form.labelForField(self.port_row).setText("PL 串口" if mode == "serial" else "控制台串口")
            self.help_text.setText(self.MODES[self.mode.currentIndex()][2])
            labels = {"demo": "开始演示", "replay": "开始回放"}
            self.start_button.setText(labels.get(mode, "连接，必要时下载" if boot else "连接"))

        def _start(self):
            mode = self.mode.currentData()
            args = desktop_args()
            if mode == "demo":
                args.sim = True
                args.shape = self.shape.currentData()
            elif mode == "replay":
                args.replay_path = self.replay.text().strip()
                if not Path(args.replay_path).is_file():
                    self._warning("请选择可读取的 .bin 抓包文件。")
                    return
            else:
                args.port = self.selected_port()
                args.transport = mode
                if not re.fullmatch(r"COM[1-9]\d*", args.port) or not self.baud.lineEdit().hasAcceptableInput():
                    self._warning("请输入有效的 COM 端口和波特率。")
                    return
                args.baud = int(self.baud.currentText())
                if mode == "mailbox":
                    args.xsdb = self.xsdb.text().strip().strip('"')
                    if not Path(args.xsdb).is_file() or Path(args.xsdb).name.lower() not in ("xsdb.bat", "xsdb.exe"):
                        self._warning("请选择 Vivado 安装目录下的 xsdb.bat 或 xsdb.exe。")
                        return
                    args.mb_from_capture = self.mailbox_capture.text().strip() or None
                    if args.mb_from_capture and not Path(args.mb_from_capture).is_file():
                        self._warning("无法读取所选抓包文本。")
                        return
                    args.auto_boot = self.auto_boot.isChecked()
                    args.boot_dir = self.boot_dir.text().strip().strip('"')
                    self.settings.setValue("auto_boot", args.auto_boot)
                    self.settings.setValue("boot_dir", args.boot_dir)
                    self.settings.setValue("xsdb", args.xsdb)
                self.settings.setValue("port", args.port)
                self.settings.setValue("baud", args.baud)
            self.settings.setValue("mode", mode)
            self.session = args
            self.accept()

        def _warning(self, detail):
            message = QtWidgets.QMessageBox(QtWidgets.QMessageBox.Warning, "EES331", detail,
                                           QtWidgets.QMessageBox.Ok, self)
            message.setTextFormat(QtCore.Qt.PlainText)
            message.exec()

    return DataSourceDialog(settings)


def desktop_args():
    from PySide6 import QtCore

    args = scope.parse_args([])
    args.desktop = True
    args.replay_path = None
    args.change_source = False
    docs = QtCore.QStandardPaths.writableLocation(QtCore.QStandardPaths.DocumentsLocation)
    args.out_dir = docs or str(Path.home())
    return args


def main(argv=None):
    scope.force_utf8_stdio()
    parser = argparse.ArgumentParser(description=APP_NAME)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--sim", action="store_true")
    source.add_argument("--replay")
    parser.add_argument("--selftest", action="store_true", help="运行无界面协议自检")
    parser.add_argument("--shot")
    parser.add_argument("--autoquit", type=float, default=0.0)
    launch = parser.parse_args(argv)
    if launch.selftest:
        return scope.selftest()

    from PySide6 import QtCore, QtGui, QtWidgets

    app = QtWidgets.QApplication(sys.argv[:1])
    app.setApplicationName(APP_NAME)
    app.setApplicationVersion(APP_VERSION)
    app.setWindowIcon(QtGui.QIcon(str(ICON)))
    if launch.sim or launch.replay:
        args = desktop_args()
        args.sim = launch.sim
        args.replay_path = launch.replay
        args.shot = launch.shot
        args.autoquit = launch.autoquit
        result = scope.run_gui(args)
        if not args.change_source:
            return result

    settings = QtCore.QSettings("EES331", "Scope")
    dialog = create_source_dialog(settings)
    while dialog.exec() == QtWidgets.QDialog.Accepted:
        args = dialog.session
        try:
            result = scope.run_gui(args)
        except (scope.GuiUnavailable, OSError, SystemExit) as exc:
            dialog._warning(str(exc))
            continue
        if not args.change_source:
            return result
        dialog.refresh_ports()
    return 0


if __name__ == "__main__":
    sys.exit(main())
