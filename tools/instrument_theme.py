# SPDX-License-Identifier: MIT
"""Shared appearance for the scope and its data-source dialog."""

from pathlib import Path

ASSETS = Path(__file__).with_name("assets")

STYLE = """
QMainWindow, QDialog, QWidget#instrument { background: #f6f4fc; color: #242039; }
QLabel, QCheckBox { color: #322b48; }
QLabel#product { color: #302254; font-size: 25px; font-weight: 700; }
QLabel#section, QLabel#measurementTitle { color: #544866; font-weight: 600; }
QLabel#reading { color: #3d2473; font-size: 21px; font-weight: 700; }
QLabel#meter, QLabel#secondary, QLabel#readoutNote { color: #5d526f; font-size: 12px; }
QLabel#state { color: #255a4a; background: #d9f3e9; padding: 5px 12px; border-radius: 12px; }
QLabel#state[waiting="true"] { color: #6f4616; background: #ffebd2; }
QLabel#state[stopped="true"] { color: #5b4687; background: #ebe3f7; }
QLabel#notice { background: #eee7fb; border-radius: 11px; padding: 7px 11px; }
QWidget#panel, QFrame#toolbar, QWidget#measurementPanel {
    background: #ffffff; border: 1px solid #e8e0f4; border-radius: 14px;
}
QWidget#mascotCard { background: #f8f2ff; border-radius: 11px; }
QPushButton, QComboBox, QSpinBox, QDoubleSpinBox, QLineEdit {
    color: #322b48; background: #faf8fe; border: 1px solid #ded5ed;
    border-radius: 8px; min-height: 25px; padding: 3px 9px;
}
QPushButton:hover, QComboBox:hover { background: #f0e8fc; border-color: #ba9fe2; }
QPushButton:pressed, QPushButton:checked { background: #e6d8fa; border-color: #a983d9; }
QPushButton:focus, QComboBox:focus, QSpinBox:focus, QLineEdit:focus { border-color: #7955b0; }
QPushButton:disabled, QComboBox:disabled, QSpinBox:disabled, QLineEdit:disabled {
    color: #7d758a; background: #f6f3fa; border-color: #e6deee;
}
QPushButton#primary { color: white; background: #6946b1; border-color: #6946b1; font-weight: 700; }
QPushButton#primary:hover { background: #7753bf; }
QPushButton#primary:pressed { background: #583399; }
QPushButton#primary:disabled { background: #e7dcef; color: #786991; border-color: #e1d5ec; }
QPushButton#single { background: #fff4e8; border-color: #ebd3bb; color: #754729; }
QPushButton#single:hover { background: #ffebd7; }
QPushButton#single:disabled { color: #857788; background: #f7f2f8; border-color: #e6deee; }
QPushButton#autoset { background: #f0e9fe; color: #593498; font-weight: 600; }
QPushButton#autoset:hover { background: #e8d9fb; }
QPushButton#autoset:disabled { color: #857890; background: #f6f3fa; }
QTabWidget::pane { border: 0; }
QTabBar::tab { color: #5d516d; padding: 7px 16px; border-radius: 9px; margin: 0 3px 4px 0; }
QTabBar::tab:selected { color: #4f2b8b; background: #ebe2fc; font-weight: 700; }
QTabBar::tab:hover:!selected { background: #f0e9fa; }
QSlider::groove:horizontal { height: 4px; background: #e0d6ed; border-radius: 2px; }
QSlider::sub-page:horizontal { background: #a98ad9; }
QSlider::handle:horizontal { width: 12px; margin: -4px 0; border-radius: 6px; background: #7350b5; }
QPlainTextEdit { background: #fbf8ff; color: #392e4c; border: 1px solid #e6ddf0; }
QProgressBar { color: #302254; background: #f1eafb; border: 1px solid #e3d8f0; text-align: center; }
QProgressBar::chunk { background: #b59bdd; }
QToolTip { background: #fffaff; color: #302254; border: 1px solid #ddcde9; }
QMenu { background: #fffaff; color: #302254; }
QMenu::item:selected, QComboBox QAbstractItemView { selection-background-color: #ede3fc; selection-color: #302254; }
QComboBox QAbstractItemView { background: #fffaff; color: #302254; }
"""
