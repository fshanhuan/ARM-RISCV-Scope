# SPDX-License-Identifier: MIT
"""Light desktop palette and resolution-independent line icons."""

from pathlib import Path

ASSETS = Path(__file__).with_name("assets").as_posix()
TRACE = "#116ea5"
TRIGGER = "#bd622b"
ACCENT = "#176ca3"
INK = "#33465a"
STYLE = """
QMainWindow, QDialog, QWidget#instrument { background: #f5f5f3; }
QWidget { color: #253443; font-size: 13px; }
QLabel { background: transparent; }
QLabel#product { font-size: 21px; font-weight: 700; color: #1d2b3a; }
QLabel#section, QLabel#measurementTitle { font-weight: 600; color: #34485a; }
QLabel#heading { font-size: 16px; font-weight: 600; }
QLabel#reading { font-family: 'Segoe UI', 'Microsoft YaHei UI'; font-size: 20px; font-weight: 600; color: #193955; }
QLabel#meter, QLabel#secondary, QLabel#readoutNote { color: #586977; font-size: 12px; }
QLabel#state { color: #146a50; background: #def1e8; padding: 5px 11px; border-radius: 10px; font-weight: 600; }
QLabel#state[waiting="true"], QLabel#readoutNote[warning="true"] { color: #924609; background: #fff0d9; border-radius: 6px; padding: 3px 7px; }
QLabel#state[stopped="true"] { background: #e5e9ed; color: #415566; }
QLabel#state[error="true"] { background: #fee5e1; color: #9b301f; }
QLabel#notice { color: #495c69; font-size: 12px; }
QWidget#panel, QFrame#toolbar, QWidget#measurementPanel {
    background: #ffffff; border: 1px solid #e1e4e6; border-radius: 13px;
}
QPushButton, QComboBox, QSpinBox, QDoubleSpinBox, QLineEdit {
    background: #f7f8f9; border: 1px solid #e0e5e9; border-radius: 7px;
    min-height: 22px; padding: 3px 9px; selection-background-color: #176ca3; selection-color: white;
}
QComboBox, QSpinBox, QDoubleSpinBox { padding-right: 19px; }
QComboBox::drop-down { width: 24px; border: none; }
QComboBox::down-arrow, QSpinBox::down-arrow, QDoubleSpinBox::down-arrow { image: url("@assets/down.svg"); width: 13px; height: 13px; }
QSpinBox::up-arrow, QDoubleSpinBox::up-arrow { image: url("@assets/up.svg"); width: 13px; height: 13px; }
QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, QDoubleSpinBox::down-button {
    subcontrol-origin: border; width: 22px; border: none; background: transparent;
}
QSpinBox::up-button, QDoubleSpinBox::up-button { subcontrol-position: top right; }
QSpinBox::down-button, QDoubleSpinBox::down-button { subcontrol-position: bottom right; }
QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid #b7c5d1; background: #fff; border-radius: 4px; }
QCheckBox::indicator:checked { background: #176ca3; border-color: #176ca3; image: url("@assets/tick.svg"); }
QCheckBox::indicator:disabled { background: #edf0f3; border-color: #dbe1e7; }
QCheckBox::indicator:checked:disabled { background: #8aa7bd; }
QCheckBox:disabled { color: #87939d; }
QScrollBar:vertical { width: 9px; background: transparent; }
QScrollBar::handle:vertical { background: #c4cdd3; min-height: 32px; border-radius: 4px; }
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
QLabel#badge { color: #16699f; background: #eaf4fb; padding: 4px 9px; border-radius: 6px; font-size: 12px; }
QFrame#divider { background: #e5e9ec; }

QPushButton:hover, QComboBox:hover, QSpinBox:hover { border-color: #b8cedf; background: #edf4fa; }
QPushButton:pressed, QPushButton:checked { background: #e0effb; color: #155d94; border-color: #bfdaec; }
QPushButton:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus, QLineEdit:focus { border-color: #3689c3; }
QPushButton:disabled, QComboBox:disabled, QSpinBox:disabled, QLineEdit:disabled {
    color: #89939c; background: #f6f7f8; border-color: #ecedef;
}
QPushButton#primary { color: white; background: #176ca3; border-color: #176ca3; font-weight: 600; }
QPushButton#primary:hover { background: #227db9; }
QPushButton#primary:pressed { background: #115586; }
QPushButton#primary:disabled { color: #647786; background: #dfe7ed; border-color: #dfe7ed; }
QPushButton#step { padding: 3px; font-size: 16px; }
QPushButton#soft { background: transparent; border: none; color: #176ca3; }
QPushButton#soft:hover { background: #e5eff7; }
QPushButton#soft:disabled { color: #8c99a5; }
QTabWidget::pane { border: 0; }
QTabBar::tab { min-height: 21px; color: #5d6b77; padding: 6px 17px; border-radius: 8px; margin-right: 4px; }
QTabBar::tab:selected { color: #115e96; background: #e0edf8; font-weight: 600; }
QTabBar::tab:hover:!selected { background: #e9ecef; }
QSlider::groove:horizontal { height: 4px; background: #e5eaee; border-radius: 2px; }
QSlider::sub-page:horizontal { background: #599dcc; border-radius: 2px; }
QSlider::handle:horizontal { width: 12px; margin: -4px 0; border-radius: 6px; background: #2476ab; }
QSlider::handle:horizontal:disabled { background: #cad2d8; }
QPlainTextEdit { background: #f8fafb; color: #31465a; border: 1px solid #dee6ec; }
QProgressBar { background: #e8eff4; border: none; border-radius: 5px; text-align: center; }
QProgressBar::chunk { background: #a1d3f3; border-radius: 5px; }
QToolTip, QMenu, QComboBox QAbstractItemView { background: white; color: #26394c; border: 1px solid #dbe3e9; selection-background-color: #dbeefa; selection-color: #153d5c; }
QMenu::item:selected { background: #e1effa; }
QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; border: 0; }
QSplitter::handle:hover { background: #c9deee; }
""".replace("@assets", ASSETS)

# Normalized 24-unit paths, rasterized at each common Qt icon density.
PATHS = {
    "wave": "M2 13 H6 L9 4 L14 20 L17 11 H22",
    "record": "M3 6 H21 M3 12 H7 L10 9 L14 16 L17 12 H21 M3 19 H21",
    "settings": "M3 7 H9 M15 7 H21 M3 17 H13 M19 17 H21 M9 4 V10 H15 V4 Z M13 14 V20 H19 V14 Z",
    "auto": "M3 9 V4 H8 M16 4 H21 V9 M3 15 V20 H8 M16 20 H21 V15 M6 12 H9 L11 8 L14 16 L16 12 H18",
    "cursor": "M6 3 V21 M18 3 V21 M3 8 H9 M15 16 H21",
    "fft": "M4 19 V13 M9 19 V5 M14 19 V10 M19 19 V15",
    "save": "M12 3 V15 M7 10 L12 15 L17 10 M4 15 V20 H20 V15",
    "panel": "M3 4 H21 V20 H3 Z M14 4 V20",
    "focus": "M3 9 V4 H8 M16 4 H21 V9 M3 15 V20 H8 M16 20 H21 V15",
    "single": "M3 16 H9 V7 H18 M18 4 V20",
    "history": "M4 5 V10 H9 M4 10 A8 8 0 1 1 5 17 M12 8 V13 L15 15",
}


def icon(gui, name, color=INK):
    from pyqtgraph.Qt import QtSvg
    svg = (f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24">'
           f'<path d="{PATHS[name]}" stroke="{color}" stroke-width="1.8" '
           'stroke-linecap="round" stroke-linejoin="round" fill="none"/></svg>')
    renderer = QtSvg.QSvgRenderer(svg.encode())
    result = gui.QIcon()
    for size in (16, 24, 32, 48, 64):
        pix = gui.QPixmap(size, size)
        pix.fill(gui.QColor("transparent"))
        painter = gui.QPainter(pix)
        renderer.render(painter)
        painter.end()
        result.addPixmap(pix)
    return result
