# SPDX-License-Identifier: MIT
"""Team credits and a synthetic three-signal composition, isolated from acquisition."""
import math
from pathlib import Path

from pyqtgraph.Qt import QtCore, QtGui, QtWidgets

Qt = QtCore.Qt
MEMBERS = (
    ("冯镡涵", "2025010907019", "正弦波", "#236e81"),
    ("曾薇瑞", "2025010908008", "三角波", "#70619b"),
    ("杨章浩", "2025010907029", "方波", "#a75438"),
)


def sample(index, t):
    phase = ((2, 3, 4)[index] * t) % 1
    if index == 0:
        return math.sin(math.tau * phase)
    if index == 1:
        return 1 - 4 * abs(phase - .5)
    return 1 if phase < .5 else -1


def font(size, serif=False, bold=False):
    f = QtGui.QFont()
    f.setFamilies(["STZhongsong", "SimSun", "Noto Serif CJK SC"] if serif else
                  ["Segoe UI", "Microsoft YaHei UI", "Noto Sans CJK SC"])
    f.setPixelSize(size)
    f.setBold(bold)
    return f


def curve(p, x, y, width, amplitude, signal, color, weight=2):
    path = QtGui.QPainterPath()
    count = max(160, int(width))
    for j in range(count + 1):
        t = j / count
        (path.lineTo if j else path.moveTo)(x + width*t, y - amplitude * signal(t))
    p.setPen(QtGui.QPen(QtGui.QColor(color), weight))
    p.setBrush(Qt.BrushStyle.NoBrush)
    p.drawPath(path)


class Member(QtWidgets.QAbstractButton):
    def __init__(self, scene, index):
        super().__init__(scene)
        self.scene = scene
        self.index = index
        name, number, wave, _ = MEMBERS[index]
        self.setText(name)
        self.setAccessibleName(f"{name} {number}，点亮{wave}")
        self.setCursor(Qt.CursorShape.PointingHandCursor)
        self.setFocusPolicy(Qt.FocusPolicy.StrongFocus)
        self.setCheckable(True)
        self.clicked.connect(scene.selection)
        self.lift = 0.
        self.hover = QtCore.QVariantAnimation(self)
        self.hover.setDuration(200)
        self.hover.setEasingCurve(QtCore.QEasingCurve.Type.OutCubic)
        self.hover.valueChanged.connect(self.set_lift)

    def set_lift(self, value):
        self.lift = value
        self.update()

    def animate(self, target):
        self.hover.stop()
        if not self.scene.motion.isChecked():
            self.set_lift(target)
            return
        self.hover.setStartValue(self.lift)
        self.hover.setEndValue(target)
        self.hover.start()

    def enterEvent(self, event):
        self.animate(1.)
        super().enterEvent(event)

    def leaveEvent(self, event):
        self.animate(0.)
        super().leaveEvent(event)

    def paintEvent(self, event):
        name, number, wave, color = MEMBERS[self.index]
        active = self.isChecked()
        p = QtGui.QPainter(self)
        p.setRenderHint(QtGui.QPainter.RenderHint.Antialiasing)
        w, h = self.width()-12, self.height()-19
        p.translate(6, 9 - 5*self.lift + (3 if self.isDown() else 0))
        p.setPen(Qt.PenStyle.NoPen)
        for offset in (3, 6, 9):
            p.setBrush(QtGui.QColor(21, 51, 38, 7))
            p.drawRoundedRect(QtCore.QRectF(0, offset, w, h), 19, 19)
        p.setBrush(QtGui.QColor(255, 255, 253, 247 if active else 213))
        p.setPen(QtGui.QPen(QtGui.QColor(color if active or self.hasFocus() else "#fffef7"),
                            2 if self.hasFocus() or active else 1))
        p.drawRoundedRect(QtCore.QRectF(0, 0, w, h), 19, 19)
        p.setPen(QtGui.QColor(color))
        p.setFont(font(13, bold=True))
        p.drawText(22, 26, f"0{self.index+1}    /    {wave}")
        p.setFont(font(20))
        p.drawText(w-39, 27, "✓" if active else "+")
        p.setFont(font(25 if h > 145 else 21, serif=True, bold=True))
        p.setPen(QtGui.QColor("#203f36"))
        p.drawText(22, int(h*.40) + 5, name)
        p.setFont(font(14))
        p.setPen(QtGui.QColor("#50665d"))
        p.drawText(23, int(h*.40)+27, number)
        phase = self.scene.phase if active else 0
        curve(p, 23, h*.81, w-46, h*.078, lambda t: sample(self.index, t+phase),
              color, 2.3 if active else 1.6)
        p.end()


class TeamPage(QtWidgets.QWidget):
    def __init__(self, motion, back):
        super().__init__()
        self.motion = motion
        self.art = QtGui.QPixmap()
        self.backdrop = None
        self.cards = [Member(self, i) for i in range(3)]
        self.back = QtWidgets.QPushButton("‹   返回设置", self)
        self.back.clicked.connect(back)
        self.reset = QtWidgets.QPushButton("重新合成", self)
        self.reset.clicked.connect(self.restart)
        self.reset.hide()
        for button in (self.back, self.reset):
            button.setCursor(Qt.CursorShape.PointingHandCursor)
            button.setStyleSheet("""
                QPushButton {color:#204c42; background:rgba(255,254,244,228);
                             border:1px solid #faf9e9; border-radius:15px; padding:4px 14px}
                QPushButton:hover {background:#ffffff; border-color:#789f91}
                QPushButton:pressed {background:#dcece1}
                QPushButton:focus {border-color:#337868}
            """)
        self.selected = []
        self.phase = 0.
        self.blend = 0.
        self.clock = QtCore.QElapsedTimer()
        self.timer = QtCore.QTimer(self)
        self.timer.setInterval(33)
        self.timer.timeout.connect(self.advance)
        motion.toggled.connect(self.configure_motion)

    def restart(self):
        for card in self.cards:
            card.setChecked(False)
        self.selection()
        self.cards[0].setFocus()

    def selection(self):
        self.blend = 0.
        if not any(card.isChecked() for card in self.cards):
            self.phase = 0.
        self.configure_motion()

    def configure_motion(self):
        self.timer.stop()
        self.revealed = False
        self.selected = [i for i, card in enumerate(self.cards) if card.isChecked()]
        if not self.motion.isChecked():
            self.phase = 0.
            self.blend = float(len(self.selected) == 3)
        if self.isVisible() and self.motion.isChecked() and self.selected:
            self.clock.start()
            self.timer.start()
        self.reset.setVisible(bool(self.selected))
        for card in self.cards:
            card.update()
        self.update()

    def advance(self):
        dt = min(self.clock.restart() / 1000, .1)
        self.phase = (self.phase + dt * .15) % 1
        if len(self.selected) == 3:
            self.blend = min(1., self.blend + dt / 1.35)
        y = int(max(147, self.height()*.39))
        self.update(0, y - 36, self.width(), 72)
        if len(self.selected) == 3 and self.blend == 1. and not self.revealed:
            self.revealed = True
            self.update()
        for i in self.selected:
            self.cards[i].update(0, int(self.cards[i].height()*.60), self.cards[i].width(), int(self.cards[i].height()*.40))

    def showEvent(self, event):
        super().showEvent(event)
        if self.art.isNull():
            self.art.load(str(Path(__file__).with_name("assets") / "meadow.png"))
        self.configure_motion()

    def hideEvent(self, event):
        self.timer.stop()
        self.backdrop = None
        for card in self.cards:
            card.hover.stop()
            card.set_lift(0.)
        super().hideEvent(event)

    def resizeEvent(self, event):
        w, h = self.width(), self.height()
        self.back.setGeometry(22, 18, 112, 34)
        self.reset.setGeometry(w-136, 18, 112, 34)
        stride = min(300, int(w*.29))
        height = max(142, min(206, int(h*.32)))
        top = min(int(h*.54), h-height-24)
        for i, card in enumerate(self.cards):
            card.setGeometry(w//2 + (i-1)*stride - stride//2, top, stride-6, height)
        super().resizeEvent(event)

    def background(self):
        # Cache the canvas at screen resolution; only the signal strip animates.
        dpr = self.devicePixelRatioF()
        key = (self.width(), self.height(), dpr)
        if self.backdrop and self.backdrop[0] == key:
            return self.backdrop[1]
        image = QtGui.QPixmap(round(self.width()*dpr), round(self.height()*dpr))
        image.setDevicePixelRatio(dpr)
        image.fill(Qt.GlobalColor.transparent)
        p = QtGui.QPainter(image)
        p.setRenderHint(QtGui.QPainter.RenderHint.Antialiasing)
        p.setRenderHint(QtGui.QPainter.RenderHint.SmoothPixmapTransform)
        w, h = self.width(), self.height()
        rect = QtCore.QRectF(0, 0, w, h)
        clip = QtGui.QPainterPath()
        clip.addRoundedRect(rect, 19, 19)
        p.setClipPath(clip)
        p.fillRect(rect, QtGui.QColor("#fffef9"))
        if not self.art.isNull():
            scale = max(w/self.art.width(), h/self.art.height())
            src = QtCore.QRectF((self.art.width()-w/scale)/2,
                                (self.art.height()-h/scale)*.35, w/scale, h/scale)
            p.setOpacity(.17)
            p.drawPixmap(rect, self.art, src)
            p.setOpacity(1.)
        veil = QtGui.QLinearGradient(0, 0, 0, h)
        for y, alpha in ((0, 65), (.21, 115), (.45, 62), (.72, 0)):
            veil.setColorAt(y, QtGui.QColor(255, 253, 238, alpha))
        p.fillRect(rect, veil)
        p.end()
        self.backdrop = (key, image)
        return image

    def paintEvent(self, event):
        p = QtGui.QPainter(self)
        p.setRenderHint(QtGui.QPainter.RenderHint.Antialiasing)
        p.drawPixmap(0, 0, self.background())
        w, h = self.width(), self.height()
        count = len(self.selected)
        done = count == 3 and self.blend >= 1

        def centered(y, text, size, serif=False, bold=False):
            p.setFont(font(size, serif, bold))
            p.setPen(QtGui.QColor("#173f36"))
            p.drawText(QtCore.QRectF(0, y-size, w, size*2), Qt.AlignmentFlag.AlignCenter, text)

        centered(35, "E E S – 3 3 1      /      开 发 团 队", 13, bold=True)
        centered(max(75, h*.188), "不同的频率，同一个目标。" if done else "风吹麦浪，三种频率。",
                 max(27, min(42, int(w*.034), int(h*.063))), True, True)
        centered(max(109, h*.25), "Different frequencies. One vision." if done else
                 ("三条信号正在汇合" if count == 3 else f"点击下方名片，点亮三条波形     {count} / 3"), 15)
        y = max(147, h*.39)
        width = min(w*.70, 800)
        start = (w-width)/2
        a = self.blend**2 * (3 - 2*self.blend)
        # Move the three independent curves into a shared normalized sum.
        def mix(t):
            return sum(sample(i, t+self.phase) for i in range(3)) / 3
        for i, member in enumerate(MEMBERS):
            if done and i:
                break
            active = i in self.selected
            x = start + (1-a)*width*i/3
            length = width * (.29 + .71*a)
            def signal(t):
                v = sample(i, t + (self.phase if active else 0))
                return (1-a)*v + a*mix(t) if a else v
            amplitude = min(27, h*.042) * (1 if active else .5)
            p.setOpacity(1 if active else .55)
            curve(p, x, y, length, amplitude, signal, "#fffbea", 5)
            curve(p, x, y, length, amplitude, signal, "#145746" if done else member[3], 2.4)
        p.end()
