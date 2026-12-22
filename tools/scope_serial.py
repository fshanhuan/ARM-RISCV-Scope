#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: MIT
"""scope_serial.py -- EES331 台架示波器上位机（pyqtgraph 界面 + 无板自检）。

设计约束（SPEC §5）：
  * 模块顶层 **不 import Qt、不打开串口**，全部延迟到 main()/run_gui()；
    因此在没有 PyQt/pyqtgraph 的机器上 `--selftest` 依旧返回 0。
  * 协议解析全部在 tools/protocol.py（纯标准库、可单测）。
  * 命令经可插拔 transport 发出：默认 dry-run 只打印，接串口/邮箱换一个实现即可。

数据/固件对齐（v0.2.0）：
  * `STAT` 尾部追加的 duty/gap/alm/almn/pst/cnt64h/cnt64l/blk/rv/plseq/featver/rec/envrv
    **按名字**解析（parse_stat()），未知尾字段（如 urx/urxe/urxr）保留不报错，
    只有 v1 字段的老行也照吃不崩；
  * 波形面板画的是真帧（0..3176 码的三角波），Y 量程/偏移从这一帧的数据自适应，
    标题带 seq/ns/ch + 峰峰值/均值 + 用 count_periods 同口径估的频率。

两种数据源：
  --port COM13   真串口（pyserial，延迟 import）
  --sim          内置伪造帧源（三角波/正弦/方波/噪声，带触发与包络）

常用：
  python tools/scope_serial.py --selftest
  python tools/scope_serial.py --sim --ns 256 --shape triangle
  python tools/scope_serial.py --port COM13 --transport serial
  python tools/scope_serial.py --port COM13 --transport mailbox \
         --mb-from-capture artifacts/logs/cap_20261130_011842.txt
  python tools/scope_serial.py --sim --headless --frames 200 --out artifacts/cap.csv
  python tools/scope_serial.py --headless --in artifacts/logs/cap_X.bin \
         --csv artifacts/demo/scope_gui.csv --png artifacts/demo/scope_gui.png
"""

import argparse
import collections
import datetime
import math
import os
import queue
import random
import subprocess
import sys
import tempfile
import threading
import time

_HERE = os.path.dirname(os.path.abspath(__file__))
if _HERE not in sys.path:
    sys.path.insert(0, _HERE)

import protocol  # noqa: E402  （同目录模块，纯标准库）
# jtag_shell 顶层只 import 标准库（pyserial 在 JtagLink.start() 里才 import），
# 所以把它放在模块顶层不会让 --selftest 依赖串口/xsdb，也复用了它的
# mb_from_capture() 与 build_tcl()（邮箱时序只准有一份实现）。
import jtag_shell  # noqa: E402  （同目录模块）

TOOL_NAME = "scope_serial.py"
TOOL_VER = "0.2.0"

FS_HW = protocol.FS_HW          # 115740 Hz = fclk/312（H1，写死带注释）
FCLK = protocol.FCLK            # 36,111,110 Hz（H1 名义值；真板实测 36,324,338）
FS_DIV = 312                    # fs = fclk/312（4×3×26，SPEC H1）；导出注释里反推 fclk 用

# 波特率口径（与 tools/jtag_shell.py 同一套）：缺省 115200；快档只有 1,843,200 一个
# 实测可达的速率，固件把 SCOPE_UART_FAST_BAUD 的档 1（原 3.456 M）当档 2 的废弃别名。
DEFAULT_BAUD = 115200
FAST_BAUD = 1843200


def resolve_baud(args):
    """`--fast` / `--baud` 归一：显式 `--baud` 优先，其次 `--fast`，否则缺省 115200。"""
    explicit = getattr(args, "baud", None)
    if explicit is not None:
        return int(explicit)
    return FAST_BAUD if getattr(args, "fast", False) else DEFAULT_BAUD


SHAPES = ("sine", "triangle", "square", "noise")

# ---- Y 轴自动缩放参数（缺陷 1） ---------------------------------------------
# 为什么要有这套东西：构造时写死 setYRange(-64, 4160) 而 _update_frame 只改 X，
# 于是真板抓包（码值只走 2558..2579，跨度 21 LSB）被压成屏幕中间一条平线，
# 只占面板高度 0.5%——示波器看不见波形，等于没有显示。
Y_FULL = (-64.0, 4160.0)   # 满量程（码值 0..4095 上下留一点），随时可切回来
Y_MIN_SPAN = 32.0          # 最小可视跨度(LSB)：再放大就只剩噪声毛刺
Y_PAD = 0.08               # 上下各留 8% 余量，别让波形贴着边框
Y_CONTRACT_FRAMES = 45     # 连续 N 帧都更小才收缩（≈1.5 s @30 fps）；放大是立刻的

# 控制面板上的命令（SPEC §3）；(参数类型, 最小值, 最大值, 默认值)
CMD_TABLE = {
    "RATE": ("int", 1, 256, 1),
    "NS":   ("int", 16, 1024, 256),
    "CH":   ("int", 0, 2, 0),
    "LVL":  ("int", 0, 4095, 2048),
    "PRE":  ("int", 0, 127, 0),
    "TRG":  ("flag", 0, 1, 1),
    "EDGE": ("edge", 0, 1, 0),
    "ENV":  ("flag", 0, 1, 1),
    "PROD": ("flag", 0, 2, 1),
    # v1.15.0 触发前后回看（只登记，不参与老面板的参数行构建；老 GUI/CLI
    # 仍可用自由输入框下发，未知命令不会崩）。REC 的 t/w 是可选的，DEEPWIN
    # 需要两个参数，这里登记的是各自的主要数值范围。
    "REC":  ("int", 0, 127, 1),
    "DEEPWIN": ("int", 16, 8192, 16),
}

PANEL_SETTINGS = {
    "RATE": ("抽取倍率", "每隔指定数量的采样点保留一个"),
    "NS": ("每帧采样点数", "设定每帧的原始采样点数"),
    "CH": ("输入通道", "选择板卡的输入通道"),
    "LVL": ("触发电平", "以 ADC 码值设定触发阈值"),
    "PRE": ("预触发帧数", "设定触发前保留的帧数"),
}
EDGE_LABELS = {"R": "上升沿", "F": "下降沿"}


class GuiUnavailable(RuntimeError):
    """没有 Qt/pyqtgraph 时抛这个，由 main() 转成人话提示 + 退出码 2。"""


# ---- 小工具 ----------------------------------------------------------------

def force_utf8_stdio():
    """Windows 控制台默认 cp936，中文日志会乱码；统一改 UTF-8。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass


def ensure_dir(path):
    """确保输出目录存在；失败返回 False（不抛异常，界面别因为存图崩掉）。"""
    try:
        if path and not os.path.isdir(path):
            os.makedirs(path, exist_ok=True)
        return True
    except OSError:
        return False


def timestamp():
    return datetime.datetime.now().strftime("%Y%m%d_%H%M%S")


def iso_now():
    return datetime.datetime.now().replace(microsecond=0).isoformat()


def fmt_si(value, unit="Hz"):
    """115740 -> '115.74 kHz'（5 位有效数字，别把 115740 显示成 116）。

    真板实测 fclk = 36,324,338 -> fs = 116,424，走同一条格式化成 '116.42 kHz'。
    """
    v = float(value)
    for scale, suffix in ((1e9, "G"), (1e6, "M"), (1e3, "k")):
        if abs(v) >= scale:
            return "%.5g %s%s" % (v / scale, suffix, unit)
    return "%.6g %s" % (v, unit)


def dt_us(fs):
    """一个样点的时间，单位 µs。"""
    return 1e6 / float(fs) if fs else 0.0


# ---- 数据源 ----------------------------------------------------------------

class SimSource(object):
    """伪造帧源：无板演示 / 自测。

    波形按 `period` 个样点循环；触发打开时每帧都从相位 0 起（等价于稳定触发），
    关闭时帧起点随采样连续推进（波形会"跑"，用来验证游标/触发标记是否真的在动）。
    """

    def __init__(self, ns=256, shape="triangle", env=False, ch=0, fmt="bin",
                 noise=6.0, period=64, level=2048, trigger=True, amp=1200.0,
                 seed=1234, fs=FS_HW):
        if shape not in SHAPES:
            raise ValueError("未知波形 %r，可选 %s" % (shape, "/".join(SHAPES)))
        if fmt not in ("bin", "csv"):
            raise ValueError("未知仿真格式 %r" % fmt)
        self.ns = int(ns)
        self.shape = shape
        self.env = bool(env)
        self.ch = int(ch)
        self.fmt = fmt
        self.noise = float(noise)
        self.period = max(4, int(period))
        self.level = int(level)
        self.trigger = bool(trigger)
        self.amp = float(amp)
        self.fs = int(fs)
        self.rng = random.Random(seed)
        self.seq = 0
        self.cursor = 0          # 下一帧的起始样点（用于非触发模式漂移）

    # -- 波形 --
    def _wave(self, phase):
        if self.shape == "sine":
            return math.sin(2.0 * math.pi * phase)
        if self.shape == "triangle":
            # 0 -> +1 -> 0 -> -1 -> 0 的对称三角波
            return 4.0 * abs(phase - 0.5) - 1.0
        if self.shape == "square":
            return 1.0 if phase < 0.5 else -1.0
        return 0.0

    def _sample(self, k):
        phase = (k % self.period) / float(self.period)
        val = self.level + self.amp * self._wave(phase)
        if self.noise:
            val += self.rng.gauss(0.0, self.noise)
        return max(0, min(4095, int(round(val))))

    def frame_values(self):
        """生成一帧的 payload 值列表（ENV 时为交错 min,max）。"""
        if self.trigger:
            start = 0                              # 触发锁定：每帧同相位
        else:
            start = self.cursor
            self.cursor += self.ns
        if not self.env:
            return [self._sample(start + i) for i in range(self.ns)]

        bins = max(2, self.ns // 2)                # 128 对 -> 256 个 LE16 = 512 B
        span = max(1, self.ns // bins)
        vals = []
        for b in range(bins):
            lo, hi = 4095, 0
            for i in range(span):
                v = self._sample(start + b * span + i)
                lo = min(lo, v)
                hi = max(hi, v)
            vals.append(lo)
            vals.append(hi)
        return vals

    def generate_frame(self):
        """返回与 protocol.decode_frame 同构的 frame dict（便于 model 统一处理）。"""
        vals = self.frame_values()
        flags = 0
        if self.env:
            flags |= protocol.FLAG_ENV
        if self.trigger:
            flags |= protocol.FLAG_TRIG
        frame = {
            "ver": protocol.FRAME_VER,
            "seq": self.seq & 0xFFFFFFFF,
            "ns": len(vals),
            "ch": self.ch,
            "flags": flags,
            "values": list(vals),
            "is_env": bool(flags & protocol.FLAG_ENV),
            "is_trigger": bool(flags & protocol.FLAG_TRIG),
            "is_overflow": False,
            "crc_ok": True,
            "source": "sim",
        }
        self.seq += 1
        return frame

    def read(self, n=65536, max_frames=4):
        """吐出字节流（GUI 的定时器每 tick 调一次）。"""
        out = bytearray()
        budget = max(1, int(n))
        for _ in range(max_frames):
            frame = self.generate_frame()
            if self.fmt == "csv":
                out.extend(protocol.csv_frame(frame["seq"], frame["values"])
                           .encode("ascii"))
            else:
                out.extend(protocol.encode_frame(frame["values"], seq=frame["seq"],
                                                 ch=frame["ch"], flags=frame["flags"]))
            if len(out) >= budget:
                break
        return bytes(out)

    def close(self):
        pass

    def describe(self):
        return "sim(ns=%d shape=%s env=%d fmt=%s trg=%d noise=%.1f)" % (
            self.ns, self.shape, self.env, self.fmt, self.trigger, self.noise)


class SerialSource(object):
    """真串口数据源。pyserial 只在 open() 里 import（模块加载不碰硬件）。"""

    def __init__(self, port, baud=115200, timeout=0.02, read_size=65536):
        self.port = port
        self.baud = int(baud)
        self.timeout = float(timeout)
        self.read_size = int(read_size)
        self._ser = None
        self.error = None

    def open(self):
        try:
            import serial                      # 延迟 import：无 pyserial 也能 --selftest
        except ImportError:
            raise GuiUnavailable(
                "没有 pyserial：%s -m pip install pyserial\n"
                "  或者先用 --sim 演示界面。" % sys.executable)
        try:
            self._ser = serial.Serial(self.port, self.baud, timeout=self.timeout,
                                     write_timeout=0.5)
        except Exception as exc:
            raise GuiUnavailable(
                "打不开串口 %s（%s）。\n"
                "  检查：板子插了没 / 端口号对不对（设备管理器）/ 有没有被别的"
                "串口工具占用。\n  无板演示：--sim" % (self.port, exc))
        self.error = None
        return self

    @property
    def is_open(self):
        return self._ser is not None and getattr(self._ser, "is_open", False)

    def read(self, n=65536):
        if self._ser is None:
            return b""
        try:
            waiting = self._ser.in_waiting
            return self._ser.read(min(waiting or 1, int(n)))
        except (OSError, ValueError) as exc:
            self.error = "串口 %s 读取失败：%s" % (self.port, exc)
            self.close()
            return b""

    def write(self, data):
        if self._ser is None:
            return False
        if isinstance(data, str):
            data = data.encode("ascii", "replace")
        try:
            return self._ser.write(data) == len(data)
        except (OSError, ValueError) as exc:
            self.error = "串口 %s 写入失败：%s" % (self.port, exc)
            self.close()
            return False

    def close(self):
        try:
            if self._ser is not None:
                self._ser.close()
        except Exception:
            pass
        self._ser = None

    def describe(self):
        return "serial(%s @ %d 8N1)" % (self.port, self.baud)


class ReplaySource:
    """通过与串口相同的解析器逐段读取原始抓包。"""

    def __init__(self, path):
        self.path = path
        self.finished = False
        self.error = None
        try:
            self._file = open(path, "rb")
        except OSError as exc:
            raise GuiUnavailable("无法打开抓包：%s" % exc) from exc

    def read(self, n=65536):
        if self.finished or self.error:
            return b""
        try:
            data = self._file.read(min(n, 2048))
        except OSError as exc:
            self.error = "读取抓包失败：%s" % exc
            self.close()
            return b""
        if not data:
            self.finished = True
            self.close()
        return data

    def close(self):
        self._file.close()

    def describe(self):
        return "抓包回放 (%s)" % os.path.basename(self.path)


def make_source(args):
    """按命令行造数据源。"""
    if getattr(args, "replay_path", None):
        return ReplaySource(args.replay_path)
    if args.sim:
        return SimSource(ns=args.ns, shape=args.shape, env=args.env,
                         ch=args.ch, fmt=args.sim_format, noise=args.noise,
                         period=args.period, trigger=not args.no_trigger,
                         fs=args.fs)
    if args.port:
        src = SerialSource(args.port, resolve_baud(args))
        src.open()
        return src
    raise SystemExit("需要 --sim 或 --port COM13（--help 看用法）")


# ---- 命令通道（可插拔 transport） ------------------------------------------

class Transport(object):
    """命令发送口的基类。send(cmd, *args) 返回 True 表示"交出去了"。"""

    name = "base"

    def send(self, cmd, *args):
        raise NotImplementedError

    def close(self):
        pass

    def describe(self):
        return self.name


class DryRunTransport(Transport):
    """默认实现：只打印，不发。接板前用它验证命令拼装。"""

    name = "dry"

    def __init__(self, echo=None):
        self.echo = echo or (lambda s: print(s))
        self.sent = []

    def send(self, cmd, *args):
        line = protocol.build_command(cmd, *args)
        self.sent.append(line)
        self.echo("[dry-run] %s" % line)
        return True

    def describe(self):
        return "dry-run（只打印不发送）"


class SerialTransport(Transport):
    """把命令写到 UART1 TX（`--transport serial`）。

    在这块板上这是一条**写进空处**的路径：PS UART1 的 RX 引脚没有信号，固件一个
    字节都收不到（发 474 B 后 `STAT` 仍报 `urx=0`）。它保留给"有人把 PL UART 接到
    这条串口"的情形 —— 那时它仍然是正确的传输；当前这块板要改板子设置请用
    `--transport mailbox`（JTAG 邮箱，实测能真的改状态）。
    """

    name = "serial"

    def __init__(self, source, echo=None, warn_once=True):
        if not isinstance(source, SerialSource):
            raise ValueError("SerialTransport 需要 SerialSource")
        self.source = source
        self.echo = echo
        self._warned = False
        self._warn_once = warn_once

    def send(self, cmd, *args):
        line = protocol.build_command(cmd, *args)
        if self._warn_once and not self._warned:
            print("[transport] 注意：这块板上 PS UART1 的 RX 引脚没有信号，"
                  "`--transport serial` 是**往空处写**（固件一个字节都收不到）；"
                  "要真的改板子设置请用 `--transport mailbox`（JTAG 邮箱，实测可用）。"
                  "串口这条路径只在有人把 PL UART 接过来之后才有意义。")
            self._warned = True
        ok = self.source.write(line + "\n")
        if self.echo:
            self.echo("[tx] %s  (%s)" % (line, "ok" if ok else "FAILED"))
        return ok

    def describe(self):
        if not self._warn_once:
            return "PL UART (%s)" % self.source.port
        # describe() 出现在状态栏/日志首行，必须和上面的一次性警告说同一件事：
        # 这条串口传输在这块板上是空写，能改板子的是 mailbox。
        return ("serial(%s; 这块板上是空写——PS UART1 RX 无信号，改设置请用 "
                "mailbox(JTAG)，除非 PL UART 已接)" % self.source.port)


# GUI 里命令之间留的口子：GuiJtagLink 不等串口回包（回包由 SerialSource 读），
# 所以固件"取命令"的那几微秒没有回包帮我们隔开相邻两条命令。GUI 是人手节奏，
# 30 ms 足够让主循环把 req 清掉再投下一条；批量脚本别走这条路（用 jtag_shell）。
MAILBOX_PACE_S = 0.03


class GuiJtagLink(jtag_shell.JtagLink):
    """JtagLink 的 xsdb 半边：**不打开 COM 口**，因为 GUI 已经占着它。

    为什么不能直接用 JtagLink：Windows 的 COM 句柄是独占的（pyserial 的
    CreateFile 共享模式 0），而 GUI 的 SerialSource 为了画波形已经打开了 COM13；
    JtagLink.start() 再 open 一次会直接 SerialException（Access is denied），
    一条命令都发不出去。命令回包本来就和波形混在同一条 UART TX 流里，由
    SerialSource -> StreamDecoder 解析（model.replies），所以这里只保留
    "写邮箱 + 等 xsdb 确认"这半边，回包让 GUI 从流里看。

    维护提示：start()/send() 复用 JtagLink 的 _proc/_xsdb_reader/_exec/_tag_n
    （jtag_shell.py 没有公开这些名字）；改那边时要一起看。
    """

    def start(self):
        self._proc = subprocess.Popen(  # noqa: S603 - fixed local path
            [self.xsdb_path],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, errors="replace", bufsize=1,
            creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
        )
        threading.Thread(target=self._xsdb_reader, daemon=True).start()
        # 和 JtagLink.start() 一样：connect 可能要起 hw_server，慢，不在这里判死，
        # 真正的失败交给第一条命令的超时/错误行。
        self._exec("connect", wait_ms=25000)
        self._exec('targets -set -filter {name =~ "APU*"}', wait_ms=15000)

    def send(self, cmd, quiesce_ms=jtag_shell.QUIESCE_MS,
             max_wait_ms=jtag_shell.MAX_WAIT_MS):
        """只写邮箱并等 xsdb 的 sentinel；不读串口，所以返回 b""。

        req 必须最后写（jtag_shell.build_tcl 已保证）：固件看到 req 非 0 就立刻
        取走并清 0，正文和长度必须已经在那儿了。
        """
        self._tag_n += 1
        tag = "JCMD%d" % self._tag_n
        seen = self._exec(
            jtag_shell.build_tcl(cmd, self.line, self.ln, self.req, tag),
            wait_ms=max_wait_ms)
        bad = [ln for ln in seen if "rror" in ln]
        if bad:
            # xsdb 对失败的 mwr 也会继续执行后面的 puts，sentinel 照样回来；
            # 不检查输出的话，"写失败"会被记成"发送成功"。
            raise RuntimeError("xsdb 写邮箱失败: %s" % bad[-1].strip())
        # 给固件主循环留出"取走本条、清掉 req"的时间，别让下一条追尾覆盖正文。
        if MAILBOX_PACE_S > 0:
            time.sleep(MAILBOX_PACE_S)
        return b""


class MailboxTransport(Transport):
    """JTAG 邮箱命令通道：GUI 里唯一能真的改板子设置的 transport。

    事实（docs/决策_PL_UART命令通道.md §8，2026-11-30 实测）：
      * PS UART1 的 RX 引脚没有信号：往 COM13 写命令，固件一个字节都收不到
        （发 474 B 后 STAT 仍报 urx=0），所以 SerialTransport 在真机上是空写；
      * 固件主循环每圈读 g_jtag_req/len/line，xsdb 的 `mwr -force` 在 A9
        **运行中**就能写这三个字；req 最后写；
      * 三个地址在 .data 里，每次编译都搬家 -> 只能用本次上电 banner
        （`# MB line=.. len=.. req=..`）或一份抓包文件，绝不能写死。

    线程边界（为什么这样切）：
      * GUI 线程只跑 send()：查地址、入队、立刻返回。不 import pyserial、
        不碰 xsdb，Qt 事件循环不会被 5 s 的 xsdb connect 或 20 s 的命令等待卡住；
      * 一个 worker 线程独占 link 的 start()/send()/close()，按 FIFO 发；
      * close() 由 GUI 线程调用：置停止位、叫醒 worker、join，然后确保同一个
        link 只 close 一次（重复 close() 是无害的）。

    队列有界（QUEUE_MAX 条）：GUI 的命令是"人点一下"级别的，64 条足够；
    满了 send() 返回 False 并记一条 error，而不是在 GUI 线程里阻塞等待。

    link_factory 默认 jtag_shell.JtagLink（"不占串口的场合"用）；GUI 的
    make_transport() 传 GuiJtagLink —— 因为 SerialSource 已经打开 COM13。
    """

    name = "mailbox"
    QUEUE_MAX = 64

    def __init__(self, port=None, mb_line=None, mb_len=None, mb_req=None,
                 capture_path=None, xsdb=None, link_factory=None, echo=None,
                 queue_max=None):
        self.port = port
        self.xsdb = xsdb
        self.echo = echo
        self._link_factory = link_factory or jtag_shell.JtagLink
        self._lock = threading.Lock()
        self._events = collections.deque(maxlen=128)
        # 给 GUI 之外的调用方/测试一个直接可读的历史（GUI 自己用 drain_events()，
        # 因为事件要"取走并显示"；这两条留着排查"最后几条到底发没发出去"）。
        self.replies = collections.deque(maxlen=32)
        self.errors = collections.deque(maxlen=32)
        self._closed = False
        self._stop = threading.Event()
        self._q = queue.Queue(maxsize=int(queue_max or self.QUEUE_MAX))
        self._thread = None
        self._link = None
        self._link_error = None
        self._rxbuf = bytearray()
        self._addr, self._addr_source = self._resolve(
            mb_line, mb_len, mb_req, capture_path)
        if self._addr_source == "partial":
            self._event("error", None,
                        "只给了部分 --mb-line/--mb-len/--mb-req（三个要一起给），"
                        "先忽略；等 banner 或 --mb-from-capture")

    # ---- 地址 ------------------------------------------------------------
    @staticmethod
    def _resolve(mb_line, mb_len, mb_req, capture_path):
        """按优先级定地址：显式三个 -> 抓包文件 -> None（留给 banner 自动抓）。

        注意和 jtag_shell.main() 的差别：那边给了 --from-capture 会**覆盖**
        显式地址；这里按 SPEC 的优先级，显式三个齐全时先赢，连文件都不读。
        """
        vals = (mb_line, mb_len, mb_req)
        if all(v is not None for v in vals):
            return (int(mb_line), int(mb_len), int(mb_req)), "explicit"
        if capture_path:
            # 复用 jtag_shell 的实现：抓包里没有 banner 时它抛 SystemExit，
            # 消息已经写清楚（"这份抓包是 v1 之前的固件？"），这里不重写一份。
            mb = jtag_shell.mb_from_capture(capture_path)
            return (mb["line"], mb["len"], mb["req"]), "capture"
        if any(v is not None for v in vals):
            return None, "partial"
        return None, None

    @property
    def ready(self):
        """地址齐了没有（不代表 xsdb 已经连上；链路错误单独进事件）。"""
        with self._lock:
            return self._addr is not None and not self._closed

    def observe(self, data):
        """从正在读的串口字节里自动抓 banner 地址（GUI 的 on_tick 每块都喂）。

        为什么要这个：地址只在上电 banner 里，而用户往往**先开 GUI、后复位
        板子**。那时命令行还没给地址，只能从 SerialSource 正在收的字节里认。
        显式/抓包地址优先：已经定下的地址绝不会被后来的 banner 悄悄改掉。
        """
        if not data:
            return
        with self._lock:
            if self._closed or self._addr is not None:
                return
            self._rxbuf.extend(data)
            if len(self._rxbuf) > 65536:
                # banner 是一行短文本；留最近 32 KB 就够跨块拼接，别让波形流
                # 把内存撑爆（地址若已经滚出窗口，本来也抓不回来了）。
                del self._rxbuf[:-32768]
            blob = bytes(self._rxbuf)
        # 便宜的预筛：没有 "MB" 就不必每 tick 解码 64 KB（老固件根本没这行）。
        if b"MB" not in blob:
            return
        # 复用 jtag_shell 的正则：和 mb_from_capture() 必须认同一行，
        # 不能出现"抓包能读、串口流读不出"的两套规则。
        m = jtag_shell._BANNER_RE.search(blob.decode("utf-8", "replace"))
        if not m:
            return
        addr = (int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16))
        with self._lock:
            if self._addr is not None or self._closed:
                return
            self._addr = addr
            self._addr_source = "banner"
            self._rxbuf.clear()
        self._event("info", None,
                    "从串口 banner 抓到邮箱地址 line=0x%x len=0x%x req=0x%x" % addr)

    def wait_for_new_banner(self):
        """Discard addresses from the old firmware before flashing a new image."""
        with self._lock:
            if self._thread is not None:
                raise RuntimeError("邮箱命令已开始发送，需重新连接后下载。")
            self._addr = self._addr_source = None
            self._rxbuf.clear()

    # ---- 事件（GUI 显示用）-----------------------------------------------
    def _event(self, kind, cmd, text="", data=None):
        ev = {"kind": kind, "cmd": cmd, "text": text, "data": data,
              "ts": time.time()}
        with self._lock:
            self._events.append(ev)
            if kind == "reply":
                self.replies.append(ev)
            elif kind == "error":
                self.errors.append(ev)
        # 没有 GUI 的调用方（echo=print）也能看到失败/地址发现，不用去翻队列。
        if self.echo is not None and kind != "reply":
            try:
                self.echo("[mailbox] %s" % text)
            except Exception:
                pass
        return ev

    def drain_events(self):
        """取走 worker 攒下的回复/错误（GUI 每 tick 调一次，不会阻塞）。"""
        with self._lock:
            out = list(self._events)
            self._events.clear()
        return out

    @staticmethod
    def _reply_text(data):
        if not data:
            return "(已写入邮箱；回包见串口流)"
        # backslashreplace 而不是 replace：U+FFFD 在 GBK 控制台上打不出来。
        text = data.decode("ascii", "backslashreplace").strip()
        lines = [ln.strip() for ln in text.splitlines() if ln.strip()]
        return " | ".join(lines[:6])

    # ---- GUI 线程：send() 只入队 -----------------------------------------
    def send(self, cmd, *args):
        try:
            line = protocol.build_command(cmd, *args)
        except ValueError as exc:
            self._event("error", None, "命令不合法，未发送: %s" % exc)
            return False
        with self._lock:
            closed = self._closed
            ready = self._addr is not None
        if closed:
            self._event("error", line, "transport 已经 close()，命令未发送")
            return False
        if not ready:
            # 不抛异常：GUI 点按钮不该弹 traceback。说清楚现在缺什么、怎么补。
            self._event("error", line,
                        "邮箱地址还没拿到：本次命令没有发送。请复位板子让 banner "
                        "打出 `# MB line=.. len=.. req=..`（GUI 会从串口流里自动抓），"
                        "或者加 --mb-line/--mb-len/--mb-req，"
                        "或 --mb-from-capture <抓包.txt>。")
            return False
        if not self._ensure_worker():
            self._event("error", line, "transport 已经 close()，命令未发送")
            return False
        try:
            self._q.put_nowait(line)
        except queue.Full:
            self._event("error", line,
                        "邮箱队列已满（%d 条），命令丢弃：上一条命令/链接还没回完？"
                        % self.QUEUE_MAX)
            return False
        return True

    def _ensure_worker(self):
        with self._lock:
            if self._closed:
                return False
            if self._thread is None:
                t = threading.Thread(target=self._worker, name="mailbox-tx",
                                     daemon=True)
                self._thread = t
                t.start()
            return True

    # ---- worker 线程：独占 link ------------------------------------------
    def _get_link(self):
        with self._lock:
            if self._link is not None:
                return self._link
            addr = self._addr
            if addr is None or self._closed:
                return None
            factory, port, xsdb = self._link_factory, self.port, self.xsdb
        link = None
        try:
            # 只把 xsdb 路径传给认识它的工厂（JtagLink/GuiJtagLink）；离线测试的
            # 假 link 通常只有 (port, line, ln, req) 四个参数。
            if xsdb:
                link = factory(port, addr[0], addr[1], addr[2], xsdb=xsdb)
            else:
                link = factory(port, addr[0], addr[1], addr[2])
            link.start()
        except Exception as exc:
            msg = "%s: %s" % (type(exc).__name__, exc)
            with self._lock:
                self._link_error = msg
            try:
                if link is not None:
                    link.close()
            except Exception:
                pass
            self._event("error", None, "JTAG 链路启动失败: %s" % msg)
            return None
        with self._lock:
            if self._closed:
                ok = False
            else:
                self._link = link
                self._link_error = None
                ok = True
        if not ok:
            try:
                link.close()
            except Exception:
                pass
            return None
        return link

    def _take_link(self):
        with self._lock:
            link, self._link = self._link, None
            return link

    def _close_link_once(self):
        """close 当前 link 一次；worker 和 close() 谁先到谁关，另一个看到 None。"""
        link = self._take_link()
        if link is None:
            return
        try:
            link.close()
        except Exception as exc:
            self._event("error", None, "关闭 JTAG 链路失败: %s: %s"
                        % (type(exc).__name__, exc))

    def _worker(self):
        try:
            while True:
                try:
                    item = self._q.get(timeout=0.2)   # 有界等待，不是自旋
                except queue.Empty:
                    if self._stop.is_set():
                        break
                    continue
                if item is None or self._stop.is_set():
                    break
                link = self._get_link()
                if link is None:
                    if not self._stop.is_set():
                        self._event("error", item,
                                    "JTAG 链路不可用，命令未发送（见上一条错误）")
                        # 不要对队列里剩下的每一条再试一次 start()（xsdb connect
                        # 一次可能 25 s）：这一批一起判失败，下次点击再重新连。
                        while True:
                            try:
                                nxt = self._q.get_nowait()
                            except queue.Empty:
                                break
                            if nxt is None:
                                break
                            self._event("error", nxt, "JTAG 链路不可用，命令未发送")
                    continue
                try:
                    data = link.send(item)
                except Exception as exc:
                    if not self._stop.is_set():
                        self._event("error", item,
                                    "发送失败（命令 %s）: %s: %s"
                                    % (item, type(exc).__name__, exc))
                    continue
                self._event("reply", item, self._reply_text(data or b""), data)
        finally:
            self._close_link_once()

    def close(self):
        """停 worker、关 link；重复调用无副作用（GUI 的 closeEvent 可能重入）。"""
        with self._lock:
            if self._closed:
                return
            self._closed = True
        self._stop.set()
        try:
            self._q.put_nowait(None)      # 叫醒 get(timeout=0.2)，别等满 200 ms
        except queue.Full:
            pass
        t = self._thread
        if t is not None and t is not threading.current_thread():
            # 不无限等：link.send() 可能正在 20 s 的命令等待里。超时后直接关
            # link（串口/xsdb 的关闭会让 send 自己抛出来），worker 是 daemon。
            t.join(timeout=2.0)
        self._close_link_once()

    def describe(self):
        with self._lock:
            if self._closed:
                return "mailbox(closed)"
            addr = self._addr
            if addr is None:
                return "mailbox(no addresses yet)"
            where = "%s " % self.port if self.port else ""
            txt = "mailbox(%sline=0x%x)" % (where, addr[0])
            if self._link_error:
                txt += " link=FAILED"
            return txt


def make_transport(args, source):
    if args.transport == "dry":
        return DryRunTransport()
    if args.transport == "serial":
        if not isinstance(source, SerialSource):
            raise SystemExit("--transport serial 需要同时给 --port COM13")
        return SerialTransport(source, warn_once=not getattr(args, "desktop", False))
    if args.transport == "mailbox":
        # GUI 里 SerialSource 已经独占 COM13，所以用 GuiJtagLink（只开 xsdb，
        # 不再 open 串口）；回包由串口流 -> model.replies 显示。
        return MailboxTransport(
            port=args.port,
            mb_line=args.mb_line, mb_len=args.mb_len, mb_req=args.mb_req,
            capture_path=args.mb_from_capture,
            xsdb=args.xsdb,
            link_factory=GuiJtagLink,
        )
    raise SystemExit("未知 transport %r" % args.transport)


# ---- STAT 按名字解析（v0.2.0 尾部追加字段；未知尾字段必须容错） --------------
#
# 为什么必须"按名字"取值（而不是 split() 取第 N 个）：
#   v0.2.0 固件在 `STAT` 行**尾部**追加了
#     duty gap alm almn pst cnt64h cnt64l blk rv plseq featver
#   而且还在继续追加（例如 urx/urxe/urxr 这三个 UART 字节计数器）。按位置切一次
#   后面全部错位；按名字取值时，多一个字段只是多一个 key，老字段一个都不受影响。

# v1 固件就有的字段（2026-11-29 之前的抓包只有这些）。
STAT_V1_FIELDS = ("fclk", "fshw", "fs", "rate", "ns", "ch", "trg", "lvl", "cnt",
                  "ovf", "run", "env", "fmt", "dbg")
# v0.2.0 在行尾追加的字段（只追加、老字段顺序不变）。
# v1.15.0 再追加 rec=<armed>/<warm>/<done>/<early>/<trig>（触发记录状态）。
# v1.16.0 再追加 envrv=<none|arm|rv|bad>（预览包络引擎来源）；老固件没这个字段，
# 按名字解析时就是 None，显示行里也不出现 envrv=（不臆造）。
STAT_V2_FIELDS = ("duty", "gap", "alm", "almn", "pst", "cnt64h", "cnt64l",
                  "blk", "rv", "plseq", "featver", "rec", "envrv")
STAT_ALL_FIELDS = STAT_V1_FIELDS + STAT_V2_FIELDS
STAT_ALL_SET = frozenset(STAT_ALL_FIELDS)


def _stat_value(text):
    """把 STAT 的一个值转成 int/float；转不了就**保留原文**。

    `dbg=0x00000005/1024` 这种带 `/` 的复合值不是一个数，保留原文（界面按原文
    显示）；`rv=0x53434f50` 是十六进制整数，转 int 后由 fmt_stat_hex() 统一显示。
    """
    t = (text or "").strip()
    if not t:
        return ""
    low = t.lower()
    try:
        if low.startswith("0x"):
            return int(low, 16)
        if t.isdigit() or (t[:1] in "+-" and t[1:].isdigit()):
            return int(t, 10)
        return float(t)
    except ValueError:
        return t


def parse_stat(line):
    """解析一行 `# STAT k=v ...`，返回**按名字**的 dict（没出现的字段 == None）。

    返回的 key：
      * STAT_ALL_FIELDS 里的每个名字 -> int/float/str，这一行没带就是 None；
      * `present` : set，这一行真的带了哪些字段名；
      * `unknown` : {名字: 原文}，未知尾字段也**保留**（将来显示/排查用）；
      * `kv_raw`  : {名字: 原文}，全部字段的原始文本（tooltip 用）；
      * `v2`      : bool，是否出现了任一 v2 尾字段（老 v1 固件为 False）；
      * `raw`     : 整行原文。

    ★ 吃"只有 v1 字段"的老行不会崩：v2 那些 key 全返回 None，一个都不猜。
    """
    text = (line or "").strip()
    if text.startswith("#"):
        text = text[1:].strip()
    toks = text.split()
    if toks and toks[0].lower() == "stat":
        toks = toks[1:]
    kv_raw = {}
    for tok in toks:
        key, sep, val = tok.partition("=")
        key = key.strip()
        if sep and key:
            kv_raw[key] = val
    out = {
        "raw": (line or "").rstrip("\r\n"),
        "present": set(kv_raw),
        "kv_raw": kv_raw,
        "unknown": {},
    }
    for name in STAT_ALL_FIELDS:
        raw = kv_raw.get(name)
        out[name] = None if raw is None else _stat_value(raw)
    out["v2"] = any(name in kv_raw for name in STAT_V2_FIELDS)
    for name, raw in kv_raw.items():
        if name not in STAT_ALL_SET:
            out["unknown"][name] = raw
    return out


def fmt_stat_hex(stat, name):
    """rv/featver 按 0x%08x 显示；缺字段 -> '—'，不是数 -> 原文。"""
    val = (stat or {}).get(name)
    if val is None:
        return "—"
    if isinstance(val, bool):          # 防御：bool 是 int 的子类，别显示成 0x00000001
        return str(int(val))
    if isinstance(val, int):
        return "0x%08x" % (val & 0xFFFFFFFF)
    return str(val)


def fmt_stat_num(stat, name):
    """普通数值字段：缺失 -> '—'，其余按原值打印（不猜默认值）。"""
    val = (stat or {}).get(name)
    return "—" if val is None else str(val)


def stat_v2_line(stat, plseq_delta=None):
    """把 v2 尾字段拼成界面那一栏（纯字符串 -> 无 Qt 也能单测/断言）。

    例：`blk=0 alm=1/45079 pst=20 rv=0x53434f50 plseq=570(+204) featver=0x46540001`
    * 只有 v1 字段的老行：每个值都是 '—'，末尾诚实标 `(v1 STAT：...)`；
    * 未知尾字段（urx/urxe/urxr...）追加在末尾，`+urx=1` 前缀，将来不用改代码
      就能看见新固件多报了什么。
    """
    stat = stat or {}
    plseq = fmt_stat_num(stat, "plseq")
    if stat.get("plseq") is not None and plseq_delta is not None:
        plseq += "(%+d)" % int(plseq_delta)
    parts = [
        "blk=%s" % fmt_stat_num(stat, "blk"),
        "alm=%s/%s" % (fmt_stat_num(stat, "alm"), fmt_stat_num(stat, "almn")),
        "pst=%s" % fmt_stat_num(stat, "pst"),
        "rv=%s" % fmt_stat_hex(stat, "rv"),
        "plseq=%s" % plseq,
        "featver=%s" % fmt_stat_hex(stat, "featver"),
    ]
    if stat.get("rec") is not None:
        # v1.15.0：触发记录状态 armed/warm/done/early/trig，按原文显示（复合值不是数）。
        parts.append("rec=%s" % stat["rec"])
    if stat.get("envrv") is not None:
        # v1.16.0：预览包络引擎来源 none/arm/rv/bad，按原文显示；老行没这个字段就不显示。
        parts.append("envrv=%s" % stat["envrv"])
    for name in sorted(stat.get("unknown") or {}):
        parts.append("+%s=%s" % (name, stat["unknown"][name]))
    line = " ".join(parts)
    if not stat.get("v2"):
        line += "  (v1 STAT：固件没报 v2 尾字段)"
    return line


def stat_tooltip(stat):
    """那一栏的 tooltip：这一行 STAT 的**全部**字段原文（含未知字段）。"""
    kv = (stat or {}).get("kv_raw") or {}
    if not kv:
        return "还没收到 STAT（板子启动后会回一行 `# STAT ...`）"
    return "STAT 原样：%s" % " ".join("%s=%s" % (k, kv[k]) for k in kv)


# ---- 模型（无 Qt，可单测） --------------------------------------------------

class ScopeModel(object):
    """把字节流变成"最新一帧 + 统计"。界面只读这里，不自己解析。"""

    def __init__(self, fs=FS_HW, keep=512):
        self.decoder = protocol.StreamDecoder()
        self.fs = int(fs)
        # fs 从哪来的（缺陷 4）："nominal" = 没人报过，只是 --fs 的默认常量；
        # "fs" / "fclk" = 板子某一行实测报的。界面必须能区分，
        # 否则 115740 和实测 116425 差 0.59%（每样点 8.64 µs vs 8.589 µs）看不出来。
        self.fs_source = "nominal"
        self.fclk = None           # 板子报的实测 fclk（STAT/PLCLK），CSV 元数据要用
        self.rate = 1
        self.ns = 0
        self.ch = 0
        # 板子回读的触发/包络/格式/溢出（缺陷 2）。None = 还没从 STAT 看到过，
        # 不能拿"面板默认值"冒充实测值（以前 model.trigger 写死 0、
        # 导出时 level 直接抄面板 2048，真板却是 lvl=2560 trg=0）。
        self.trigger = None
        self.env = None
        self.fmt = None
        self.ovf_stat = None
        self.stat_seen = False
        self.stat_revision = 0
        # v0.2.0 的 STAT 尾字段：整行按名字解析的结果（老 v1 行里这些是 None）。
        self.stat = {}
        self.stat_line = ""
        self.plseq = None          # 软核发布序号（最近一行 STAT 的 plseq）
        self.plseq_delta = None    # 和上一次 STAT 的差 = 两次刷新之间涨了多少
        self._plseq_prev = None
        self.edge = "R"
        self.level = 2048
        # ADC 溢出统计（缺陷 3）：真板 frames 的 flags 会带 0x04，以前直接丢掉。
        self.ovf_frames = 0
        self.ovf_run = 0
        self.ovf_events = []
        self.frame = None
        self.frames_ok = 0
        self.keep = int(keep)
        self.captured = []
        self.replies = []
        self._times = []
        self.last_seq = None
        self.seq_gaps = 0

    # -- 统计 --
    def fps(self, now=None):
        now = time.time() if now is None else now
        cutoff = now - 1.0
        while self._times and self._times[0] < cutoff:
            del self._times[0]
        return float(len(self._times))

    @property
    def bad_frames(self):
        return self.decoder.bad_frames

    @property
    def bad_crc(self):
        return self.decoder.bad_crc

    # -- 入口 --
    def feed(self, data, on_event=None):
        """喂字节，返回本次新增的帧列表（可能为空）。"""
        new_frames = []
        for ev in self.decoder.feed(data):
            kind = ev["type"]
            frame = None
            if kind == "frame":
                frame = ev["frame"]
                frame["source"] = "bin"
                self._on_frame(frame)
                new_frames.append(frame)
            elif kind == "csv":
                if ev.get("ok"):
                    frame = {
                        "ver": 0, "seq": ev["seq"], "ns": ev["n"], "ch": self.ch,
                        "flags": 0, "values": ev["values"],
                        "is_env": False, "is_trigger": False, "is_overflow": False,
                        "crc_ok": False, "source": "csv",
                    }
                    self._on_frame(frame)
                    new_frames.append(frame)
            elif kind == "reply":
                self._on_reply(ev)
            elif kind == "text":
                self.replies.append(ev.get("text", ""))
            if on_event is not None:
                on_event(frame, ev)
        return new_frames

    def _on_frame(self, frame):
        if self.last_seq is not None:
            expect = (self.last_seq + 1) & 0xFFFFFFFF
            if frame["seq"] != expect:
                self.seq_gaps += 1
        self.last_seq = frame["seq"]
        self.ns = frame["ns"]
        self.frame = frame
        self.frames_ok += 1
        self._note_overflow(frame)
        now = time.time()
        self._times.append(now)
        if len(self._times) > 4096:
            del self._times[:-2048]
        self.captured.append(frame)
        if len(self.captured) > self.keep:
            del self.captured[:-self.keep]

    def _note_overflow(self, frame):
        """统计溢出帧，并只在**状态变化**时记一条事件（缺陷 3）。

        为什么只记跳变：真板抓包里 29 帧有 5 帧带 flags=0x04，逐帧打日志会把
        日志控件刷满，反而看不到"从哪一帧开始溢出、到哪一帧结束"。
        """
        if frame.get("is_overflow"):
            self.ovf_frames += 1
            self.ovf_run += 1
            if self.ovf_run == 1:
                self.ovf_events.append(
                    "ADC 溢出：seq=#%d flags=0x%02X 起连续溢出（STAT ovf=%s）"
                    % (frame["seq"], int(frame.get("flags", 0)), self.ovf_stat))
        elif self.ovf_run:
            self.ovf_events.append(
                "ADC 溢出结束：上一段连续 %d 帧带 OVF，seq=#%d 起正常（累计 %d 帧）"
                % (self.ovf_run, frame["seq"], self.ovf_frames))
            self.ovf_run = 0
        if len(self.ovf_events) > 16:
            del self.ovf_events[:-16]

    def _on_reply(self, ev):
        kv = ev.get("kv", {})
        # ---- 时间基准（缺陷 4）：任何一行带了实测 fs=/fclk= 都要用上 ----
        if isinstance(kv.get("fs"), int):
            self.fs = kv["fs"]
            self.fs_source = "fs"
        elif isinstance(kv.get("fclk"), int) and kv["fclk"] > 0:
            # 只报 fclk 时按 SPEC H1 自己推：fs = fclk/312
            # （36,324,722/312 = 116,425，和 STAT 的 fs= 对得上）
            self.fs = kv["fclk"] // FS_DIV
            self.fs_source = "fclk"
        if isinstance(kv.get("fclk"), int) and kv["fclk"] > 0:
            self.fclk = kv["fclk"]
        if isinstance(kv.get("edge"), str) and kv["edge"].upper() in ("R", "F"):
            self.edge = kv["edge"].upper()
        if "rate" in kv and isinstance(kv["rate"], int):
            self.rate = kv["rate"]
        if "ns" in kv and isinstance(kv["ns"], int):
            self.ns = kv["ns"]
        if "ch" in kv and isinstance(kv["ch"], int):
            self.ch = kv["ch"]
        # ---- STAT 的板子状态（缺陷 2）----
        # 只认 kind == "stat"：`# PLCHK ... lvl=1024` 也带 lvl=，但那是寄存器
        # 视角的另一个量，抄进 LVL 输入框会把面板改成 1024，属于"自造数据"。
        if ev.get("kind") == "stat":
            self.stat_seen = True
            self.stat_revision += 1
            st = parse_stat(ev.get("raw", ""))
            self.stat = st
            self.stat_line = st["raw"]
            # 面板用的老状态也从**按名字**的结果里取：parse_reply 的 kv 走的还是
            # _smart（'0x..' 会留成字符串），而这里按名字 + 类型，一条路径说了算。
            if isinstance(st.get("lvl"), int):
                self.level = st["lvl"]
            if isinstance(st.get("trg"), int):
                self.trigger = st["trg"]
            if isinstance(st.get("env"), int):
                self.env = st["env"]
            if isinstance(st.get("fmt"), int):
                self.fmt = st["fmt"]
            if isinstance(st.get("ovf"), int):
                self.ovf_stat = st["ovf"]
            self._note_plseq(st.get("plseq"))
        if ev.get("kind") == "err":
            self.replies.append("# ERR %s %s" % (ev.get("code"), ev.get("msg")))
        else:
            self.replies.append(ev.get("raw", ""))
        if len(self.replies) > 32:
            del self.replies[:-32]

    def _note_plseq(self, value):
        """记下 plseq 以及"两次刷新之间涨了多少"（判据 #20 的同一口径）。

        老 v1 固件没有 plseq -> value 为 None，这里什么都不做（不臆造 0）。
        第一次看到时 delta 为 None（没有"上一次"可比），界面显示成 `plseq=95`。
        """
        if not isinstance(value, int):
            return
        self.plseq = value
        if self._plseq_prev is None:
            self.plseq_delta = None
        else:
            # 不回绕掩码：软核正常单调递增，万一倒退/回绕，负/巨大的差值本身
            # 就是异常证据，不要把它"修"成一个好看的数字。
            self.plseq_delta = value - self._plseq_prev
        self._plseq_prev = value

    @property
    def stat_v2(self):
        """这一行 STAT 是否带了任一 v2 尾字段（老 v1 固件为 False）。"""
        return bool(self.stat.get("v2"))

    def reset_stats(self):
        self.decoder = protocol.StreamDecoder()
        self._times = []
        self.last_seq = None
        self.seq_gaps = 0
        self.ovf_frames = 0
        self.ovf_run = 0
        self.ovf_events = []


# ---- 状态栏文本（无 Qt，可单测） ---------------------------------------------

def status_line(model, transport_name=""):
    """拼状态栏那一行（纯字符串，不碰 Qt，所以能在测试里直接断言）。

    ★ 为什么单独抽出来（缺陷 4/3）：
      * 时间基准必须标出"名义 vs 实测"：没收到任何 fs=/fclk= 时 fs 仍是
        --fs 默认的 115.74 kHz，不标出来就会被当成实测量去算 Δt / CSV t_us；
      * 溢出必须**始终有一格** `ovf=n/总帧数`，一旦非 0 再加 `OVF!` 记号，
        否则上次那种"帧 flags=0x04 但界面什么都不说"还是会发生。
    """
    parts = [
        "fps=%.1f" % model.fps(),
        "bad=%d(CRC %d)" % (model.bad_frames, model.bad_crc),
    ]
    fs_txt = fmt_si(model.fs)
    if model.fs_source == "nominal":
        fs_txt += "(名义)"        # 只是 --fs 的默认常量，没被板子确认过
    elif model.fs_source == "fclk":
        fs_txt += "(由fclk推算)"
    parts.append("fs=%s" % fs_txt)
    parts += [
        "ns=%d" % model.ns,
        "seq=%s" % ("#%d" % model.frame["seq"] if model.frame else "-"),
        "ENV" if (model.frame and model.frame.get("is_env")) else "RAW",
        "ovf=%d/%d%s" % (model.ovf_frames, model.frames_ok,
                         " OVF!" if (model.ovf_frames or model.ovf_stat) else ""),
    ]
    if transport_name:
        parts.append(transport_name)
    return "  ".join(parts)


# ---- CSV 导出（无 Qt） ------------------------------------------------------

def write_csv(path, frames, meta=None, fs=FS_HW):
    """写 CSV：`#` 元数据注释行 + 表头 + 数据。

    全是普通帧 -> seq,idx,t_us,adc
    全是包络帧 -> seq,bin,t_us,min,max
    混合      -> seq,idx,t_us,adc,role（role = raw/min/max）
    返回 (行数, 格式名)。
    """
    meta = dict(meta or {})
    frames = [f for f in frames if f and f.get("values")]
    if not frames:
        raise ValueError("没有可导出的帧")
    any_env = any(f.get("is_env") for f in frames)
    all_env = all(f.get("is_env") for f in frames)
    mixed = any_env and not all_env
    if all_env:
        fmt = "env"
    elif mixed:
        fmt = "long"
    else:
        fmt = "raw"

    d = dt_us(fs)
    lines = []
    lines.append("# %s v%s CSV 导出" % (TOOL_NAME, TOOL_VER))
    lines.append("# exported_at=%s" % iso_now())
    lines.append("# source=%s" % meta.get("source", "?"))
    # ★ fclk 也要优先用**实测值**：真板 `STAT` 报的是实测 fclk（2026-11-29 起），
    #   `FCLK` 只是兜底常量（36,111,110）。以前这里固定打常量，会出现
    #   "fclk=36111110 但 fs=116424"这种自相矛盾的行（116424×312=36,324,288）。
    lines.append("# fclk=%d fs=%d rate=%s ns=%s ch=%s env=%s"
                 % (meta.get("fclk") or (int(fs) * FS_DIV if fs else FCLK),
                    meta.get("fs", fs),
                    meta.get("rate", 1), meta.get("ns", frames[-1]["ns"]),
                    meta.get("ch", 0), 1 if any_env else 0))
    lines.append("# trigger=%s edge=%s level=%s pre=%s"
                 % (meta.get("trigger", "?"), meta.get("edge", "?"),
                    meta.get("level", "?"), meta.get("pre", 0)))
    # ★ 元数据来源要写在文件里（缺陷 2）：真板 STAT 说 lvl=2560 trg=0，而面板
    #   默认是 2048/1；以前这里直接抄面板，导出的 CSV 因此在说谎。现在抄流里的
    #   真值，并把"抄的是流还是面板"写进注释，事后可复查。
    if meta.get("meta_src"):
        lines.append("# meta_src=%s" % meta["meta_src"])
    lines.append("# frames=%d bad_frames=%d protocol=v1"
                 % (len(frames), meta.get("bad_frames", 0)))
    lines.append("# 值域 0..4095 LSB；t_us 是样点或包络桶起点时间")
    if mixed:
        lines.append("# 注意：本次捕获同时含普通帧与包络帧，采用长表 role=raw/min/max")
    for frame in frames:
        measurement = frame.get("measurement")
        if measurement:
            lines.append("# measurement seq=%s %s" % (
                frame["seq"], " ".join("%s=%s" % item for item in measurement.items())))
    if fmt == "raw":
        lines.append("seq,idx,t_us,adc")
    elif fmt == "env":
        lines.append("seq,bin,t_us,min,max")
    else:
        lines.append("seq,idx,t_us,adc,role")

    rows = 0
    for frame in frames:
        seq = frame["seq"]
        vals = frame["values"]
        measurement = frame.get("measurement")
        bucket_dt = d
        if measurement:
            bucket_dt = protocol.preview_buckets(measurement["input_ns"])[0] * dt_us(measurement["fs"])
        if fmt == "raw":
            for i, v in enumerate(vals):
                lines.append("%d,%d,%.6f,%d" % (seq, i, i * d, v))
                rows += 1
        elif fmt == "env":
            try:
                mins, maxs = protocol.split_envelope(vals)
            except ValueError:
                continue
            for b in range(len(mins)):
                lines.append("%d,%d,%.6f,%d,%d" % (seq, b, b * bucket_dt, mins[b], maxs[b]))
                rows += 1
        else:
            if frame.get("is_env"):
                try:
                    mins, maxs = protocol.split_envelope(vals)
                except ValueError:
                    continue
                for b in range(len(mins)):
                    lines.append("%d,%d,%.6f,%d,min" % (seq, b, b * bucket_dt, mins[b]))
                    lines.append("%d,%d,%.6f,%d,max" % (seq, b, b * bucket_dt, maxs[b]))
                    rows += 2
            else:
                for i, v in enumerate(vals):
                    lines.append("%d,%d,%.6f,%d,raw" % (seq, i, i * d, v))
                    rows += 1

    ensure_dir(os.path.dirname(os.path.abspath(path)))
    # utf-8-sig：带 BOM，Excel（中文 Windows 按 ANSI 打开）才不会把中文注释行打乱
    with open(path, "w", encoding="utf-8-sig", newline="\n") as fh:
        fh.write("\n".join(lines) + "\n")
    return rows, fmt


def read_csv(path):
    """自测用：把导出的 CSV 读回来（返回 (meta_dict, header_list, rows)）。"""
    meta = {}
    header = None
    rows = []
    with open(path, "r", encoding="utf-8-sig") as fh:
        for line in fh:
            line = line.rstrip("\n")
            if not line:
                continue
            if line.startswith("#"):
                # 一行里可能有多个 k=v，全部收下
                for tok in line[1:].split():
                    if "=" in tok:
                        k, _, v = tok.partition("=")
                        if k:
                            meta[k.strip()] = v.strip()
                continue
            if header is None:
                header = line.split(",")
                continue
            rows.append(line.split(","))
    return meta, header, rows


# ---- FFT（numpy 可选） -----------------------------------------------------

def _numpy():
    try:
        import numpy
        return numpy
    except ImportError:
        raise RuntimeError(
            "没有 numpy，FFT 不可用：%s -m pip install numpy" % sys.executable)


def fft_spectrum(values, fs, remove_mean=True):
    """返回 (freqs, mags)。加 Hann 窗，幅度归一化到"单边峰值 LSB"。"""
    np = _numpy()
    arr = np.asarray(values, dtype=float)
    if arr.size < 8:
        raise ValueError("点数太少（%d），FFT 没意义" % arr.size)
    if remove_mean:
        arr = arr - arr.mean()
    win = np.hanning(arr.size)
    spec = np.fft.rfft(arr * win)
    mag = np.abs(spec) * 2.0 / max(1e-12, win.sum())
    freq = np.fft.rfftfreq(arr.size, d=1.0 / float(fs))
    return freq, mag


def fft_peak(freqs, mags, min_bin=1):
    """返回 (峰值频率, 峰值幅度)。min_bin 用来跳过 DC 附近的泄漏。"""
    n = len(mags)
    if n <= min_bin:
        return 0.0, 0.0
    best = min_bin
    for i in range(min_bin, n):
        if mags[i] > mags[best]:
            best = i
    return float(freqs[best]), float(mags[best])


# ---- 一帧的统计（峰峰值/均值/周期数频率；无 Qt、无 numpy） -------------------

def count_periods(values):
    """数一帧里"穿过中值的上升沿"次数 = 完整周期数。

    ★ 这是 `diag/accept.py::count_periods` 的**同一口径**（同一段算法，照抄）：
      mid = (min+max)/2；prev 从 values[-1] 起绕回，`prev < mid <= val` 记一次；
      min/max 差 < 8 码（DC/平线）返回 0 —— 数不出周期就老实返回 0，
      绝不拿噪声去凑一个像模像样的频率。
    """
    if not values:
        return 0
    lo, hi = min(values), max(values)
    if hi - lo < 8:
        return 0
    mid = (lo + hi) / 2.0
    count = 0
    prev = values[-1]
    for val in values:
        if prev < mid <= val:
            count += 1
        prev = val
    return count


def frame_stats(values, fs, ns=None):
    """一帧的 {n, vmin, vmax, vpp, mean, periods, hz}。

    hz = periods * fs / ns（与 `diag/accept.py::measure_hz` 同口径）；
    数不出周期（periods == 0）时 hz = 0.0，界面显示 "—" 而不是 0 Hz。
    """
    vals = list(values or [])
    n = len(vals)
    if ns is None:
        ns = n
    out = {"n": n, "vmin": None, "vmax": None, "vpp": 0, "mean": None,
           "periods": 0, "hz": 0.0}
    if not vals:
        return out
    out["vmin"] = min(vals)
    out["vmax"] = max(vals)
    out["vpp"] = out["vmax"] - out["vmin"]
    out["mean"] = sum(vals) / float(n)
    periods = count_periods(vals)
    out["periods"] = periods
    if periods > 0 and ns and fs:
        out["hz"] = periods * float(fs) / float(ns)
    return out


def wave_title(frame, fs, values=None):
    """波形面板标题：seq/ns/ch + 峰峰值/均值/频率（纯字符串，无 Qt 可断言）。

    `values` 可以显式给（包络帧传上包络 maxs），不给就用帧里的 values。
    """
    frame = frame or {}
    vals = list(values if values is not None else (frame.get("values") or []))
    ns = frame.get("ns") or len(vals)
    st = frame_stats(vals, fs, ns)
    parts = ["seq=#%s" % frame.get("seq", "?"), "ns=%s" % ns,
             "ch=%s" % frame.get("ch", "?")]
    if frame.get("is_env"):
        parts.append("ENV")
    if not st["n"]:
        parts.append("无数据")
        return "  ".join(parts)
    parts.append("Vpp=%d LSB" % st["vpp"])
    parts.append("mean=%.1f LSB" % st["mean"])
    if st["periods"] > 0:
        parts.append("f=%s (%d 周期/帧)" % (fmt_si(st["hz"]), st["periods"]))
    else:
        parts.append("f=— (数不出完整周期)")
    return "  ".join(parts)


# ---- 无界面：headless 抓取 --------------------------------------------------

def headless_capture(args):
    """不开界面跑一遍：sim -> 解析 -> 统计 -> CSV。用它在无显示/无板环境验链路。"""
    source = make_source(args)
    model = ScopeModel(fs=args.fs)
    target = max(1, int(args.frames))
    deadline = time.time() + max(5.0, target / 5.0)
    got = 0
    while got < target and time.time() < deadline:
        new = model.feed(source.read(65536))
        got += len(new)
    source.close()

    frame = model.frame
    if frame is None:
        print("[headless] 没有收到任何帧")
        return 1
    captured = model.captured[:target]
    out = args.out
    if out is None:
        ensure_dir(args.out_dir)
        out = os.path.join(args.out_dir, "scope_capture_%s.csv" % timestamp())
    rows, fmt = write_csv(out, captured, {
        "source": source.describe(), "fs": model.fs, "rate": model.rate,
        "ns": model.ns, "ch": model.ch, "trigger": 1 if args.no_trigger is False else 0,
        "edge": "R", "level": args.level, "pre": args.pre,
        "bad_frames": model.bad_frames,
    }, fs=model.fs)
    print("[headless] frames=%d 总点数=%d ns=%d fs=%d bad=%d fmt=%s"
          % (len(captured), sum(len(f["values"]) for f in captured), model.ns,
             model.fs, model.bad_frames, fmt))
    print("[headless] CSV -> %s（%d 行数据）" % (out, rows))
    return 0 if (len(captured) == target and model.bad_frames == 0) else 1


def headless_from_capture(args):
    """`--headless --in <cap>`：把真板抓包灌进上位机自己的解析链，再导 CSV/PNG。

    分工（为什么不整条都复用）：
      * **解析**本来就是纯标准库（protocol.StreamDecoder -> ScopeModel），
        界面上那条"串口字节 -> 帧"的路和这里**是同一段代码**，所以
        `model.feed(cap.data)` 能证明"上位机吃得下真板帧"。
      * **导出**直接调界面"导出"按钮用的 write_csv()，CSV 格式与界面上手点
        出来的完全一致。
      * **渲染**拿不出来：波形面板是 pyqtgraph/Qt 的，没有 Qt 就没有绘图路径
        （本模块顶层不许 import Qt，否则 --selftest 就废了）。所以 PNG 交给
        tools/plot_capture.py 的 Pillow 渲染器，喂给它的是**已经过
        ScopeModel 的帧**——PNG 只是证据，解析链才是被证明的那一段。
    """
    import plot_capture      # 同目录；无 Qt/无硬件依赖，顶层只 import accept

    try:
        cap = plot_capture.load_capture(args.in_path)
    except plot_capture.CaptureError as exc:
        print("[headless] %s" % exc, file=sys.stderr)
        return 2
    fs = args.fs
    if "fshw" in cap.facts and args.fs == FS_HW:
        # 没显式 --fs 时用抓包里 banner/STAT 的实测 fshw，别把旧常量 115740
        # 写进真板 CSV 的 t_us 列（2026-11-29 实测 116424，差 0.6%）。
        fs = cap.facts["fshw"]
    model = ScopeModel(fs=fs)
    target = max(1, int(args.frames))
    frames = []
    step = 997               # 怪异的切片边界：顺便验证跨块拼帧（和 --selftest 同套路）
    for i in range(0, len(cap.data), step):
        frames.extend(model.feed(cap.data[i:i + step]))
        if len(frames) >= target:
            break
    frames = [f for f in frames[:target] if f.get("values")]

    if not frames:
        print("[headless] 抓包里没有解出任何帧（bad_frames=%d bad_crc=%d）"
              % (model.bad_frames, model.bad_crc))
        return 1

    # 缺陷 4 的同一件事：流里只要有一行报过 fs=/fclk=，就按实测值算 t_us，
    # 而不是 115740 这个名义常量（差 0.59%）。显式 --fs 仍然优先。
    if args.fs == FS_HW and model.fs_source != "nominal":
        fs = model.fs

    n_csv = sum(1 for f in frames if f.get("source") == "csv")
    print("[headless] %s -> %d 帧（ns=%d fs=%d bad_frames=%d bad_crc=%d gaps=%d；"
          "CSV 档文本行 %d 帧 / A5 5A 二进制 %d 帧）"
          % (os.path.basename(cap.path), len(frames), model.ns, fs,
             model.bad_frames, model.bad_crc, model.seq_gaps,
             n_csv, len(frames) - n_csv))

    meta = {
        "source": "capture:%s" % os.path.basename(cap.path),
        "fs": fs, "rate": model.rate, "ns": model.ns, "ch": model.ch,
        "trigger": (model.trigger if model.stat_seen and model.trigger is not None else 1),
        "edge": model.edge,
        "level": (model.level if model.stat_seen else args.level),
        "pre": args.pre,
        "fclk": model.fclk,
        "meta_src": "stream(STAT)" if model.stat_seen else "panel",
        "bad_frames": model.bad_frames,
    }
    csv_path = args.csv_path or args.out
    if csv_path is None:
        ensure_dir(args.out_dir)
        csv_path = os.path.join(args.out_dir, "scope_capture_%s.csv" % timestamp())
    rows, fmt = write_csv(csv_path, frames, meta, fs=fs)
    print("[headless] CSV -> %s（%d 行，fmt=%s，write_csv()）" % (csv_path, rows, fmt))

    if args.png_path:
        series = [plot_capture.Series.from_values(
            f["seq"], f["ns"], f["ch"], int(f.get("flags", 0)), f["values"])
            for f in frames]
        footer = [
            "frames: %d from %s via ScopeModel.feed() (protocol.StreamDecoder)"
            % (len(frames), os.path.basename(cap.path)),
            "mix   : %d CSV-mode text frame(s) / %d A5 5A binary frame(s)"
            % (n_csv, len(frames) - n_csv),
            "csv   : %s (%d rows, scope_serial.write_csv)"
            % (os.path.basename(csv_path), rows),
        ]
        w, h = plot_capture.render_png(
            args.png_path, series,
            title="EES-331 via scope_serial.py --headless --in: %s"
            % os.path.basename(cap.path),
            footer=footer)
        print("[headless] PNG -> %s（%d x %d px，plot_capture.render_png）"
              % (args.png_path, w, h))
    return 0


# ---- 自测（无 Qt、无硬件） --------------------------------------------------

def selftest(args=None):
    """sim 200 帧 -> 解析 -> 包络抽取 -> CRC -> 断言。返回 0/1。"""
    fails = []
    passed = [0]
    tmpdir = tempfile.mkdtemp(prefix="scope_selftest_")

    def check(name, cond, detail=""):
        if cond:
            passed[0] += 1
            print("[PASS] %-42s %s" % (name, detail))
        else:
            print("[FAIL] %-42s %s" % (name, detail))
            fails.append(name)

    # 1. 200 帧二进制 + 触发：分片喂入，坏帧必须为 0、点数必须对
    sim = SimSource(ns=256, shape="triangle", env=False, fmt="bin", trigger=True,
                    noise=3.0)
    model = ScopeModel(fs=FS_HW)
    blob = b"".join(sim.read(65536, max_frames=1) for _ in range(200))
    frames = []
    step = 97                        # 故意用怪异的切片边界
    for i in range(0, len(blob), step):
        frames.extend(model.feed(blob[i:i + step]))
    points = sum(len(f["values"]) for f in frames)
    check("200 帧全部解出", len(frames) == 200, "frames=%d" % len(frames))
    check("坏帧 = 0", model.bad_frames == 0 and model.bad_crc == 0,
          "bad=%d bad_crc=%d" % (model.bad_frames, model.bad_crc))
    check("点数正确 ns*200", points == 256 * 200 and all(len(f["values"]) == 256
                                                        for f in frames),
          "points=%d" % points)
    check("seq 连续无缺口", model.seq_gaps == 0 and frames[-1]["seq"] == 199,
          "gaps=%d last_seq=%d" % (model.seq_gaps, frames[-1]["seq"]))
    check("触发帧标志", all(f["is_trigger"] for f in frames))

    # 2. CRC：每帧按 SPEC 重算，必须和自己收到的 CRC 一致（独立复算，不信解码器）
    bad_crc = 0
    for raw_frame, frame in zip(_split_raw(blob), frames):
        want = protocol.crc16_ccitt(raw_frame[2:-2])
        got = int.from_bytes(raw_frame[-2:], "little")
        if want != got:
            bad_crc += 1
    check("CRC 独立复算一致", bad_crc == 0, "mismatch=%d" % bad_crc)

    # 3. 坏帧注入：改 3 个 CRC -> 计数 3，且后面的好帧照常解出
    good = protocol.encode_frame([1] * 8, seq=1000)
    corrupt = bytearray(good)
    corrupt[-1] ^= 0xFF
    dec = protocol.StreamDecoder()
    ev = dec.feed(bytes(corrupt) * 3 + good)
    check("注入 3 个坏 CRC", dec.bad_crc == 3 and len(ev) == 1
          and ev[0]["frame"]["seq"] == 1000,
          "bad_crc=%d events=%d" % (dec.bad_crc, len(ev)))

    # 4. 包络：ENV 帧 -> 交错 MIN/MAX -> 拆分，min<=max 且对数 = ns/2
    sim_env = SimSource(ns=256, env=True, fmt="bin", trigger=True, noise=2.0)
    env_model = ScopeModel(fs=FS_HW)
    env_frames = []
    env_blob = b"".join(sim_env.read(65536, max_frames=1) for _ in range(50))
    for i in range(0, len(env_blob), 13):
        env_frames.extend(env_model.feed(env_blob[i:i + 13]))
    pairs = []
    ok_pairs = True
    for f in env_frames:
        if not f["is_env"]:
            ok_pairs = False
            continue
        mins, maxs = protocol.split_envelope(f["values"])
        pairs.append(len(mins))
        if len(mins) != 128 or any(a > b for a, b in zip(mins, maxs)):
            ok_pairs = False
    check("包络 50 帧 flag 正确", len(env_frames) == 50
          and all(f["is_env"] for f in env_frames), "frames=%d" % len(env_frames))
    check("包络拆分 128 对且 min<=max", ok_pairs and pairs and set(pairs) == {128},
          "pairs=%s" % (sorted(set(pairs)) if pairs else "[]"))

    # 5. 包络值确实"包住"原始波形（下包络 <= 上包络，幅度有起伏）
    span = 0
    if env_frames:
        span = max(env_frames[0]["values"][1::2]) - min(env_frames[0]["values"][0::2])
    check("包络有动态范围", bool(env_frames) and span > 500, "span=%d" % span)

    # 6. CSV 档数据源同样能解（Serial Studio 用）
    sim_csv = SimSource(ns=64, fmt="csv", trigger=True, noise=1.0)
    csv_model = ScopeModel(fs=FS_HW)
    csv_blob = b"".join(sim_csv.read(65536, max_frames=1) for _ in range(30))
    csv_frames = csv_model.feed(csv_blob)
    check("CSV 档 30 帧", len(csv_frames) == 30
          and all(len(f["values"]) == 64 for f in csv_frames),
          "frames=%d" % len(csv_frames))

    # 7. CSV 导出：元数据注释行 + 表头 + 行数
    raw_path = os.path.join(tmpdir, "raw.csv")
    rows, fmt = write_csv(raw_path, model.captured[:50], {
        "source": "selftest", "fs": FS_HW, "ns": 256, "bad_frames": 0,
    }, fs=FS_HW)
    meta, header, data = read_csv(raw_path)
    check("CSV 表头/元数据", header == ["seq", "idx", "t_us", "adc"]
          and meta.get("fs") == str(FS_HW) and meta.get("frames") == "50",
          "header=%s meta.fs=%s" % (header, meta.get("fs")))
    check("CSV 行数 = 50*256", rows == 50 * 256 and len(data) == rows,
          "rows=%d" % rows)
    check("CSV 首行数值", data[0] == ["0", "0", "0.000000",
                                    str(model.captured[0]["values"][0])], str(data[0]))

    env_path = os.path.join(tmpdir, "env.csv")
    erows, efmt = write_csv(env_path, env_frames[:10], {"source": "selftest-env"},
                            fs=FS_HW)
    emeta, eheader, edata = read_csv(env_path)
    check("包络 CSV 宽表 min,max", efmt == "env" and eheader == ["seq", "bin", "t_us",
                                                                 "min", "max"]
          and erows == 10 * 128, "fmt=%s rows=%d" % (efmt, erows))

    # 8. FFT（有 numpy 才算；没有就 SKIP，不判失败）
    try:
        freqs, mags = fft_spectrum(model.captured[0]["values"], FS_HW)
        peak_f, peak_a = fft_peak(freqs, mags)
        # 三角波 period=64 样点 -> 115740/64 = 1808.4 Hz
        expect = FS_HW / 64.0
        check("FFT 峰值落在 1/64*fs", abs(peak_f - expect) < expect * 0.15 and peak_a > 100,
              "peak=%.1f Hz (expect %.1f) amp=%.0f" % (peak_f, expect, peak_a))
    except RuntimeError as exc:
        print("[SKIP] %-42s %s" % ("FFT（numpy 未安装）", exc))

    # 9. transport：dry-run 只打印，命令拼装正确
    import io
    from contextlib import redirect_stdout
    buf = io.StringIO()
    tp = DryRunTransport()
    with redirect_stdout(buf):
        tp.send("rate", 2)
        tp.send("EDGE", "F")
    text = buf.getvalue()
    check("dry-run 打印命令", "[dry-run] RATE 2" in text and "[dry-run] EDGE F" in text,
          repr(text.strip().replace("\n", " | ")))

    # 9b. mailbox：真的 JTAG 邮箱通道。全部用 fake link，不碰 xsdb/串口，
    #     这样离线就能测线程边界、地址优先级、失败可见性和 close 语义。
    def wait_until(cond, timeout=5.0):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if cond():
                return True
            time.sleep(0.01)
        return cond()

    def drain_until(mb, n, timeout=5.0):
        out = []
        deadline = time.time() + timeout
        while len(out) < n and time.time() < deadline:
            out.extend(mb.drain_events())
            time.sleep(0.01)
        out.extend(mb.drain_events())
        return out

    class FakeLink(object):
        """和 JtagLink 同表面（start/send/close），但不碰硬件。"""

        def __init__(self, port, line, ln, req, xsdb=None):
            self.port = port
            self.addr = (line, ln, req)
            self.xsdb = xsdb
            self.sent = []
            self.calls = []
            self.fail_on = None
            self.started = 0
            self.closed = 0

        def start(self):
            self.started += 1

        def send(self, cmd):
            self.calls.append(cmd)
            if self.fail_on and self.fail_on in cmd:
                raise TimeoutError("fake link 故意失败: %s" % cmd)
            self.sent.append(cmd)
            return ("# OK %s\n" % cmd).encode("ascii")

        def close(self):
            self.closed += 1

    def fake_factory(fail_on=None):
        links = []

        def factory(port, line, ln, req, xsdb=None):
            lk = FakeLink(port, line, ln, req, xsdb=xsdb)
            lk.fail_on = fail_on
            links.append(lk)
            return lk

        return factory, links

    factory0, links0 = fake_factory()
    mb0 = MailboxTransport(port="COM13", link_factory=factory0)
    ok0 = mb0.send("NS", 512)
    ev0 = mb0.drain_events()
    check("mailbox 没地址：send 返回 False（不抛、不启动 link）",
          ok0 is False and mb0.ready is False and not links0
          and mb0._thread is None,
          "describe=%r" % mb0.describe())
    check("mailbox 没地址：describe 说 no addresses，事件说清怎么补",
          "no addresses yet" in mb0.describe()
          and any("banner" in e["text"] and "--mb-from-capture" in e["text"]
                  for e in ev0),
          " | ".join(e["text"] for e in ev0)[:100])
    mb0.close()

    factory1, links1 = fake_factory()
    mb1 = MailboxTransport(port="COM13", mb_line=0x6DFC, mb_len=0x6DF8,
                           mb_req=0x6DF4, link_factory=factory1)
    queued = [mb1.send("RATE", 2), mb1.send("NS", 512), mb1.send("CH", 1)]
    check("mailbox 地址齐了：send 立刻入队（3 条都 True）",
          queued == [True, True, True] and "line=0x6dfc" in mb1.describe(),
          "describe=%r" % mb1.describe())
    got_order = wait_until(
        lambda: links1 and links1[0].sent == ["RATE 2", "NS 512", "CH 1"])
    check("mailbox 单 worker 按 FIFO 顺序交给 link.send()", got_order,
          "sent=%r started=%d" % (links1[0].sent if links1 else None,
                                  links1[0].started if links1 else -1))
    ev1 = drain_until(mb1, 3)
    replies1 = [e for e in ev1 if e.get("kind") == "reply"]
    check("mailbox 回包记成事件（GUI 能显示，不是丢掉）",
          len(replies1) == 3 and "# OK RATE 2" in replies1[0].get("text", ""),
          "events=%d replies=%d" % (len(ev1), len(replies1)))

    factory2, links2 = fake_factory(fail_on="NS")
    mb2 = MailboxTransport(port="COM13", mb_line=0x6DFC, mb_len=0x6DF8,
                           mb_req=0x6DF4, link_factory=factory2)
    ok_fail = mb2.send("NS", 512)
    wait_until(lambda: bool(links2) and links2[0].calls == ["NS 512"])
    ev2 = drain_until(mb2, 1)
    check("mailbox 失败链路：error 事件带原因（不静默丢命令）",
          ok_fail is True and any(e.get("kind") == "error"
                                  and "发送失败" in e.get("text", "") for e in ev2)
          and not any(e.get("kind") == "reply" for e in ev2),
          " | ".join(e.get("text", "") for e in ev2)[:100])
    mb2.close()

    mb1.close()
    alive1 = mb1._thread is not None and mb1._thread.is_alive()
    closed1 = links1[0].closed if links1 else -1
    mb1.close()                       # 重复 close 必须无害（GUI closeEvent 可能重入）
    check("mailbox close() 停 worker、link 只 close 一次（重复调用无害）",
          (not alive1) and closed1 == 1 and links1[0].closed == 1,
          "alive=%s closed=%d" % (alive1, links1[0].closed if links1 else -1))
    after1 = mb1.send("STOP")
    ev_after = mb1.drain_events()
    check("mailbox 关闭后 send 返回 False（不再入队）",
          after1 is False and any("close()" in e.get("text", "")
                                  for e in ev_after),
          " | ".join(e.get("text", "") for e in ev_after)[:80])

    cap_path = os.path.join(tmpdir, "mb_capture.txt")
    with open(cap_path, "w", encoding="utf-8") as fh:
        fh.write("# fake capture\n"
                 "# MB line=0x00003308 len=0x00003304 req=0x00003300\n")
    factory3, links3 = fake_factory()
    mb3 = MailboxTransport(port="COM13", capture_path=cap_path,
                           link_factory=factory3)
    check("--mb-from-capture 从抓包取地址（复用 mb_from_capture）",
          mb3.ready and "line=0x3308" in mb3.describe(), mb3.describe())
    factory4, links4 = fake_factory()
    mb4 = MailboxTransport(port="COM13", mb_line=0x6DFC, mb_len=0x6DF8,
                           mb_req=0x6DF4,
                           capture_path=os.path.join(tmpdir, "does_not_exist.txt"),
                           link_factory=factory4)
    check("显式 --mb-* 优先于 --mb-from-capture（没去读文件）",
          mb4.ready and "line=0x6dfc" in mb4.describe(), mb4.describe())

    factory5, links5 = fake_factory()
    mb5 = MailboxTransport(port="COM13", link_factory=factory5)
    mb5.observe(b"boot: hello\r\n# MB line=0x0000")
    partial_ready = mb5.ready
    mb5.observe(b"3308 len=0x00003304 req=0x00003300\r\n")
    mb5.observe(b"# MB line=0x1111 len=0x2222 req=0x3333\r\n")
    check("串口流里的 banner 自动补地址（跨块；已定的不被覆盖）",
          partial_ready is False and mb5.ready
          and "line=0x3308" in mb5.describe(), mb5.describe())
    for mb in (mb3, mb4, mb5):
        mb.close()

    # 10. 模型统计：fps 有值、坏帧计数为 0
    check("fps>0 / bad=0", model.fps() >= 0 and model.bad_frames == 0,
          "fps=%.1f" % model.fps())

    # 11. STAT 按名字解析：老 v1 行 / v2 全字段 / 未知尾字段 / plseq 增量
    #     （v0.2.0 固件在行尾**追加**字段；按位置切一次后面全错位。）
    v1_line = ("# STAT fclk=36324722 fshw=116424 fs=116425 rate=1 ns=1024 ch=0 "
               "trg=0 lvl=2560 cnt=582866 ovf=1 run=1 env=0 fmt=0 "
               "dbg=0x00000007/1024")
    st_v1 = parse_stat(v1_line)
    check("老 v1 STAT 行吃得下（v2 字段全是 None）",
          all(st_v1[name] is None for name in STAT_V2_FIELDS)
          and st_v1["lvl"] == 2560 and st_v1["ns"] == 1024 and st_v1["v2"] is False,
          "present=%s" % sorted(st_v1["present"]))
    check("v1 STAT 的复合值 dbg 保留原文",
          st_v1["dbg"] == "0x00000007/1024", repr(st_v1["dbg"]))

    v2_line = ("# STAT fclk=36324144 fshw=116422 fs=116423 rate=1 ns=1024 ch=0 "
               "trg=0 lvl=2048 cnt=23607 ovf=0 run=1 env=0 fmt=1 "
               "dbg=0x00000005/1024 duty=72 gap=2 alm=1 almn=45079 pst=20 "
               "cnt64h=1 cnt64l=23607 blk=1 rv=0x53434f50 plseq=6115 "
               "featver=0x46540001")
    st = parse_stat(v2_line)
    want_v2 = {"duty": 72, "gap": 2, "alm": 1, "almn": 45079, "pst": 20,
               "cnt64h": 1, "cnt64l": 23607, "blk": 1, "rv": 0x53434F50,
               "plseq": 6115, "featver": 0x46540001}
    check("v2 尾字段按名字全部对上", all(st[k] == v for k, v in want_v2.items()),
          "偏差=%s" % {k: st[k] for k, v in want_v2.items() if st[k] != v})
    check("rv/featver 按 0x%08x 显示（十进制输入也不行）",
          fmt_stat_hex(st, "rv") == "0x53434f50"
          and fmt_stat_hex(st, "featver") == "0x46540001",
          "%s %s" % (fmt_stat_hex(st, "rv"), fmt_stat_hex(st, "featver")))

    fut = parse_stat(v2_line + " urx=1 urxe=0 urxr=0")
    check("未知尾字段（urx/urxe/urxr）不破坏已知字段",
          fut["alm"] == 1 and fut["blk"] == 1 and fut["featver"] == 0x46540001
          and fut["unknown"] == {"urx": "1", "urxe": "0", "urxr": "0"},
          "unknown=%s" % fut["unknown"])
    check("未知尾字段保留并出现在显示行末尾",
          "+urx=1" in stat_v2_line(fut) and "+urxr=0" in stat_v2_line(fut),
          stat_v2_line(fut))
    check("只有 v1 字段时显示行每个 v2 值都是 '—'",
          stat_v2_line(st_v1).count("—") >= 7 and "(v1 STAT" in stat_v2_line(st_v1),
          stat_v2_line(st_v1))

    # v1.16.0：STAT 末尾追加 envrv=<none|arm|rv|bad>（预览包络引擎来源）。
    # 老固件没这个字段 -> None 且显示行不出现 envrv=；未知取值按原文保留不崩。
    v116_line = (v2_line + " rec=1/0/0/0/3072 envrv=rv")
    st116 = parse_stat(v116_line)
    check("v1.16 envrv 按名字解析、rec= 与 envrv= 都显示在 STAT 行",
          st116["envrv"] == "rv" and st116["rec"] == "1/0/0/0/3072"
          and "rec=1/0/0/0/3072 envrv=rv" in stat_v2_line(st116),
          stat_v2_line(st116))
    check("老 STAT 无 envrv：解析为 None 且显示行不出现 envrv=",
          st["envrv"] is None and "envrv=" not in stat_v2_line(st),
          stat_v2_line(st))
    st_unknown = parse_stat(v2_line + " envrv=weird")
    check("envrv 未知取值保留原文（不崩、不猜成已知状态）",
          st_unknown["envrv"] == "weird" and "envrv=weird" in stat_v2_line(st_unknown),
          stat_v2_line(st_unknown))

    m_pl = ScopeModel(fs=FS_HW)
    deltas = []
    for plseq in (6115, 6319, 6319, 6400):
        m_pl.feed(("%s\n" % v2_line.replace("plseq=6115", "plseq=%d" % plseq))
                  .encode("ascii"))
        deltas.append(m_pl.plseq_delta)
    check("plseq 两次刷新的增量（6115->6319=+204，重复刷新=+0）",
          deltas == [None, 204, 0, 81] and m_pl.plseq == 6400,
          "deltas=%s plseq=%s" % (deltas, m_pl.plseq))

    # 12. 一帧统计：count_periods 与 diag/accept.py 同口径（中值上穿计数）
    tri = []
    for i in range(120):
        ph = (i % 10) / 10.0
        tri.append(int(round(2048 + 1200 * (4.0 * abs(ph - 0.5) - 1.0))))
    st_tri = frame_stats(tri, FS_HW, 120)
    check("count_periods：120 点 / 每周期 10 点 -> 12 周期、频率=fs/10",
          st_tri["periods"] == 12
          and abs(st_tri["hz"] - FS_HW / 10.0) < 1e-6
          and st_tri["vpp"] == max(tri) - min(tri),
          "periods=%d hz=%.1f vpp=%d" % (st_tri["periods"], st_tri["hz"],
                                         st_tri["vpp"]))
    check("平线/DC 数不出周期 -> periods=0（不硬凑频率）",
          frame_stats([2048] * 64, FS_HW, 64)["periods"] == 0
          and frame_stats([2048, 2049] * 32, FS_HW, 64)["periods"] == 0
          and frame_stats([], FS_HW, 0)["hz"] == 0.0)

    # 行数/表头/元数据已验；清掉临时目录
    import shutil
    shutil.rmtree(tmpdir, ignore_errors=True)

    print("-" * 70)
    print("检查项：%d 过 / %d 失败" % (passed[0], len(fails)))
    if fails:
        print("scope_serial.py 自测失败：%s" % ", ".join(fails))
        return 1
    print("scope_serial.py 自测全部通过（无 Qt、无硬件依赖）")
    return 0


def _split_raw(blob):
    """把二进制流切成原始帧字节（自测用，独立于解码器实现）。"""
    out = []
    pos = 0
    n = len(blob)
    while pos + 11 <= n:
        if blob[pos] != 0xA5 or blob[pos + 1] != 0x5A:
            pos += 1
            continue
        ns = int.from_bytes(blob[pos + 7:pos + 9], "little")
        total = 11 + ns * 2 + 2
        if pos + total > n:
            break
        out.append(blob[pos:pos + total])
        pos += total
    return out


# ---- 界面（Qt 只在这里 import） ---------------------------------------------

def _load_qt():
    try:
        import pyqtgraph as pg
        from pyqtgraph.Qt import QtCore, QtGui, QtWidgets
    except Exception as exc:
        raise GuiUnavailable(
            "界面需要 pyqtgraph + PyQt5，当前导入失败：%s\n"
            "  安装：%s -m pip install pyqtgraph PyQt5"
            % (exc, sys.executable))
    return pg, QtCore, QtGui, QtWidgets


def run_gui(args):
    pg, QtCore, QtGui, QtWidgets = _load_qt()

    desktop = getattr(args, "desktop", False)
    if desktop:
        from scope_instrument import run_instrument

        return run_instrument(args, pg, QtCore, QtGui, QtWidgets)
    source = make_source(args)
    model = ScopeModel(fs=args.fs)
    try:
        transport = make_transport(args, source)
    except (Exception, SystemExit):
        source.close()
        raise
    env_mode = bool(args.env)
    app = QtWidgets.QApplication.instance() or QtWidgets.QApplication(sys.argv[:1])

    class ScopeWindow(QtWidgets.QMainWindow):
        def __init__(self):
            super(ScopeWindow, self).__init__()
            source_name = "模拟演示" if desktop and args.sim else source.describe()
            self.setWindowTitle("EES331 示波器 · %s" % source_name)
            # 1300 宽：给顶部那行游标读数留够位置（读数比按钮长得多）
            self.resize(1300, 760)
            self.fs = model.fs
            self.ns = args.ns
            self.frame = None
            self._y = []
            self.env_mode = env_mode
            self.cursor_text_cache = ""
            self.transport = transport
            self._stat_revision = 0
            self._source_notice = None
            self._export_dir = args.out_dir
            self._command_widgets = []
            self.trigger_edge = "R"
            # 最新一帧的统计（峰峰值/均值/周期数频率）与标题：界面上显示什么，
            # 这两个字符串就是什么（冒烟测试直接断言它们，不重新实现界面逻辑）。
            self.wave_stats = {}
            self.wave_title = ""
            self._wave_title_shown = None
            # 自动 Y（缺陷 1）：默认开；操作员手动缩放 Y 或点"满量程 Y"后自动关。
            self.auto_y = True
            self._y_hold = 0        # 连续多少帧"想把 Y 缩得更小"（抑制每帧抖动）
            self._y_snap = True     # 下一帧立刻贴合（构造/恢复/换帧长时）

            # ---- 顶部：读数 + 动作 ----
            top = QtWidgets.QHBoxLayout()
            self.meas = QtWidgets.QLabel("游标：把两条竖线拖到想看的位置")
            self.meas.setStyleSheet("font-family: Consolas; font-size: 12pt;")
            # 读数越长（µs/ΔV/"夹到"提示）越不该把窗口撑宽：横向 sizeHint 设为
            # Ignored，长出来的部分由布局裁切，完整文字放在 tooltip 里。
            self.meas.setMinimumWidth(200)
            self.meas.setSizePolicy(QtWidgets.QSizePolicy.Ignored,
                                    QtWidgets.QSizePolicy.Preferred)
            top.addWidget(self.meas, 1)
            if desktop:
                btn = QtWidgets.QPushButton("切换数据源…")
                btn.clicked.connect(self.on_change_source)
                top.addWidget(btn)
            for text, slot in (("导出 CSV", self.on_export),
                               ("FFT", self.on_fft),
                               ("截图", self.on_shot),
                               ("清屏", self.on_clear)):
                btn = QtWidgets.QPushButton(text)
                btn.clicked.connect(slot)
                top.addWidget(btn)

            # ---- 固件状态栏（v0.2.0 的 STAT 尾字段）----
            # 单独一栏显示 blk / alm+almn / pst / rv / plseq(+增量) / featver。
            # 老 v1 固件没有这些字段 -> 每项都是 '—'，不崩也不臆造。
            # setTextFormat(PlainText)：rv 之类的值将来带 '<' '&' 也不会被当富文本。
            self.lbl_stat = QtWidgets.QLabel("固件状态：等 STAT ...")
            self.lbl_stat.setTextFormat(QtCore.Qt.PlainText)
            self.lbl_stat.setTextInteractionFlags(QtCore.Qt.TextSelectableByMouse)
            self.lbl_stat.setStyleSheet("font-family: Consolas; font-size: 10pt;")
            self.lbl_stat.setMinimumWidth(200)
            self.lbl_stat.setSizePolicy(QtWidgets.QSizePolicy.Ignored,
                                        QtWidgets.QSizePolicy.Preferred)

            # ---- 波形 ----
            self.gw = pg.GraphicsLayoutWidget()
            self.plot = self.gw.addPlot(row=0, col=0)
            self.plot.showGrid(x=True, y=True, alpha=0.35)
            self.plot.setLabel("bottom", "样点 idx")
            self.plot.setLabel("left", "ADC (LSB)")
            self.plot.setYRange(Y_FULL[0], Y_FULL[1], padding=0)
            # 操作员自己拖/滚 Y 轴时立刻让出控制权（缺陷 1：自动缩放不许抢手动缩放）。
            # sigRangeChangedManually 只在**用户交互**时发（pyqtgraph ViewBox），
            # 程序里的 setYRange 不会触发，所以这里不会自己把自己关掉。
            self.plot.getViewBox().sigRangeChangedManually.connect(self.on_view_manual)
            self.curve = self.plot.plot(pen=pg.mkPen("#20d0ff", width=1),
                                        name="wave")
            # 包络：两条曲线 + 之间填充
            self.env_min = self.plot.plot(pen=pg.mkPen("#ffd020", width=1))
            self.env_max = self.plot.plot(pen=pg.mkPen("#ff7020", width=1))
            self.env_fill = pg.FillBetweenItem(self.env_min, self.env_max,
                                               brush=pg.mkBrush(255, 180, 40, 60))
            self.plot.addItem(self.env_fill)
            self._set_env_visible(False)

            # 触发位置标记（缺陷 5）：协议头不带触发偏移，帧里也没有 FLAG_TRIG 时
            # 这里根本没有"触发点"可画；所以默认先藏起来，只在真的收到带标志的帧
            # 才显示（以前它一直画在 --trig-pos，看起来像实测位置，其实是装饰）。
            self.trg_line = pg.InfiniteLine(pos=0.0, angle=90, movable=False,
                                            pen=pg.mkPen("#ff40a0", width=1,
                                                         style=QtCore.Qt.DashLine),
                                            label="TRG(帧标志)",
                                            labelOpts={"position": 0.92,
                                                       "color": "#ff40a0"})
            self.trg_line.setToolTip("帧头 flags.bit1（FLAG_TRIG）实测触发帧；"
                                     "协议头不带触发偏移，位置来自 --trig-pos")
            self.plot.addItem(self.trg_line)
            self.trg_line.hide()

            # 两条游标
            self.cursors = []
            for color, pos in (("#ffe040", 64), ("#40ff90", 160)):
                line = pg.InfiniteLine(pos=pos, angle=90, movable=True,
                                       pen=pg.mkPen(color, width=2),
                                       hoverPen=pg.mkPen("#ffffff", width=2))
                line.sigPositionChanged.connect(self.on_cursor_moved)
                self.plot.addItem(line)
                self.cursors.append(line)

            # FFT 子图（默认隐藏）
            self.fft_plot = self.gw.addPlot(row=1, col=0)
            self.fft_plot.setLabel("bottom", "Hz")
            self.fft_plot.setLabel("left", "LSB")
            self.fft_plot.showGrid(x=True, y=True, alpha=0.3)
            self.fft_curve = self.fft_plot.plot(pen=pg.mkPen("#c060ff", width=1))
            self.fft_plot.setVisible(False)

            # ---- 控制面板 ----
            grid = QtWidgets.QGridLayout()
            self.spins = {}
            # 每行的来源小标签：板 = 板子 STAT 回读，设 = 本地面板设的（缺陷 2）
            self.badges = {}
            for col, (name, (label_text, tooltip)) in enumerate(PANEL_SETTINGS.items()):
                _, lo, hi, default = CMD_TABLE[name]
                box = QtWidgets.QWidget()
                group = QtWidgets.QVBoxLayout(box)
                group.setContentsMargins(0, 0, 0, 0)
                group.setSpacing(3)
                spin = QtWidgets.QSpinBox()
                spin.setRange(lo, hi)
                spin.setValue({"NS": args.ns, "LVL": args.level, "CH": args.ch}
                              .get(name, default))
                spin.setToolTip(tooltip)
                if name == "NS":
                    spin.setSingleStep(16)
                self.spins[name] = spin
                btn = QtWidgets.QPushButton("应用设置")
                btn.setToolTip("发送 %s <当前值>" % name)
                btn.setAccessibleName("应用%s设置" % label_text)
                btn.clicked.connect(lambda _checked=False, n=name: self.on_param(n))
                self._command_widgets.extend((spin, btn))
                self.badges[name] = self._new_badge("设")
                label = QtWidgets.QLabel(label_text)
                label.setBuddy(spin)
                label.setToolTip(tooltip)
                group.addWidget(label)
                setting_row = QtWidgets.QHBoxLayout()
                setting_row.setSpacing(4)
                setting_row.addWidget(spin, 1)
                setting_row.addWidget(self.badges[name])
                setting_row.addWidget(btn)
                group.addLayout(setting_row)
                grid.addWidget(box, 0, col)

            switches = QtWidgets.QHBoxLayout()
            self.btn_trg = QtWidgets.QPushButton()
            self.btn_trg.setCheckable(True)
            self.btn_trg.setChecked(not args.no_trigger)
            self._show_trigger(not args.no_trigger)
            self.btn_trg.toggled.connect(self.on_trg)
            switches.addWidget(self.btn_trg)
            self.badges["TRG"] = self._new_badge("设")
            switches.addWidget(self.badges["TRG"])
            self.btn_edge = QtWidgets.QPushButton("触发边沿 · 上升沿")
            self.btn_edge.clicked.connect(self.on_edge)
            switches.addWidget(self.btn_edge)
            self.btn_env = QtWidgets.QPushButton()
            self._show_envelope()
            self.btn_env.clicked.connect(self.on_env)
            self._command_widgets.extend((self.btn_trg, self.btn_edge, self.btn_env))
            switches.addWidget(self.btn_env)
            self.badges["ENV"] = self._new_badge("设")
            switches.addWidget(self.badges["ENV"])
            switches.addStretch()
            grid.addLayout(switches, 1, 0, 1, len(PANEL_SETTINGS))

            # 图例 + Y 轴三件套（缺陷 1）：同一行放，别去挤顶部的游标读数，
            # 也别把底部那行命令按钮挤宽。
            yrow = QtWidgets.QHBoxLayout()
            self.lbl_legend = QtWidgets.QLabel("板 = 固件回读　设 = 面板设定")
            self.lbl_legend.setStyleSheet("color:#666; font-size: 9pt;")
            yrow.addWidget(self.lbl_legend, 1)
            self.chk_auto_y = QtWidgets.QCheckBox("纵轴自动缩放")
            self.chk_auto_y.setChecked(True)
            self.chk_auto_y.setToolTip("按当前帧幅度自动缩放 Y 轴（手动拖 Y 会自动关掉）")
            self.chk_auto_y.toggled.connect(self.on_auto_y)
            yrow.addWidget(self.chk_auto_y)
            self.btn_yfit = QtWidgets.QPushButton("恢复纵轴自动缩放")
            self.btn_yfit.setToolTip("重新启用纵轴自动缩放并贴合当前帧")
            self.btn_yfit.clicked.connect(self.on_y_fit)
            yrow.addWidget(self.btn_yfit)
            self.btn_yfull = QtWidgets.QPushButton("纵轴满量程显示")
            self.btn_yfull.setToolTip("切回 -64..4160 满量程（0..4095 全码域）")
            self.btn_yfull.clicked.connect(self.on_y_full)
            yrow.addWidget(self.btn_yfull)
            grid.addLayout(yrow, 2, 0, 1, len(PANEL_SETTINGS))

            row1 = QtWidgets.QHBoxLayout()
            commands = [("CAP", self.on_cap), ("PROD 1", self.on_prod),
                        ("STOP", self.on_stop)]
            if desktop:
                commands += [("状态", lambda: self._send("STAT")),
                             ("测量", lambda: self._send("MEAS"))]
            for text, slot in commands:
                btn = QtWidgets.QPushButton(text)
                btn.clicked.connect(slot)
                row1.addWidget(btn)
                self._command_widgets.append(btn)
            self.cmd_edit = QtWidgets.QLineEdit()
            self.cmd_edit.setPlaceholderText("输入固件命令，按 Enter 发送")
            self.cmd_edit.returnPressed.connect(self.on_cmd_enter)
            row1.addWidget(self.cmd_edit, 1)
            self._command_widgets.append(self.cmd_edit)

            # ---- 日志 ----
            self.log = QtWidgets.QPlainTextEdit()
            self.log.setReadOnly(True)
            self.log.setMaximumBlockCount(300)
            self.log.setFixedHeight(96)
            self.log.setStyleSheet("font-family: Consolas; font-size: 9pt;")

            central = QtWidgets.QWidget()
            lay = QtWidgets.QVBoxLayout(central)
            lay.addLayout(top)
            lay.addWidget(self.lbl_stat)     # 固件状态栏（v2 尾字段），波形上方
            lay.addWidget(self.gw, 1)
            lay.addLayout(grid)
            lay.addLayout(row1)
            lay.addWidget(self.log)
            self.setCentralWidget(central)

            self.status = self.statusBar()
            self.lbl_status = QtWidgets.QLabel("等待数据…")
            self.lbl_status.setStyleSheet("font-family: Consolas;")
            # 状态栏变长（加了 ovf=/OVF!/fs(名义)）也不许把窗口撑宽
            self.lbl_status.setMinimumWidth(160)
            self.lbl_status.setSizePolicy(QtWidgets.QSizePolicy.Ignored,
                                          QtWidgets.QSizePolicy.Preferred)
            self.status.addWidget(self.lbl_status, 1)

            self._log("transport: %s" % transport.describe())
            self._log("source: %s" % source.describe())
            if isinstance(transport, DryRunTransport):
                if desktop:
                    self._set_commands_enabled(False)
                    self.cmd_edit.setPlaceholderText("当前数据源仅供查看")
                else:
                    self._log("当前是 dry-run：命令只打印，不发到板子")
            if isinstance(transport, MailboxTransport):
                self._log("mailbox: 命令走 JTAG 邮箱（xsdb 在后台线程），回包仍在串口流里")
                if not transport.ready:
                    self._log("等待板卡启动信息中的邮箱地址。若板卡已启动，可复位板卡，或切换数据源后选用本次固件的抓包文本。")

            self.timer = QtCore.QTimer(self)
            self.timer.timeout.connect(self.on_tick)
            self.timer.start(30)
            self._last_status = 0.0

        # -- 小工具 --
        def _log(self, text):
            self.log.appendPlainText(text)

        def _set_commands_enabled(self, enabled):
            for widget in self._command_widgets:
                widget.setEnabled(enabled)

        def on_change_source(self):
            args.change_source = True
            self.close()

        def _send(self, cmd, *cargs):
            try:
                ok = transport.send(cmd, *cargs)
            except ValueError as exc:
                self._log("! %s" % exc)
                return False
            # mailbox 的 True 只代表"入队"，不是"板子收到了"——日志别假装已发。
            queued = " (queued)" if (ok and isinstance(transport, MailboxTransport)) else ""
            self._log("%s %s %s%s" % ("[tx]" if ok else "[tx-fail]", cmd,
                                      " ".join(str(a) for a in cargs), queued))
            return ok

        def _set_env_visible(self, visible):
            self.env_min.setVisible(visible)
            self.env_max.setVisible(visible)
            self.env_fill.setVisible(visible)
            if visible:
                self.env_fill.setVisible(True)

        # -- "板/设"来源标签（缺陷 2）--
        def _new_badge(self, text):
            """每行一个小标签：板=板子 STAT 回读，设=本地面板设定。"""
            badge = QtWidgets.QLabel(text)
            badge.setFixedWidth(14)
            badge.setAlignment(QtCore.Qt.AlignCenter)
            self._paint_badge(badge, text)
            return badge

        @staticmethod
        def _paint_badge(badge, text):
            if text == "板":
                badge.setStyleSheet("font-size:9pt;color:#1a7f37;font-weight:bold;")
                badge.setToolTip("值来自板子 STAT 回读（只显示，不会因此发命令）")
            else:
                badge.setStyleSheet("font-size:9pt;color:#b06000;")
                badge.setToolTip("值是你刚在面板上设的（还没被板子回读确认）")

        def _set_badge(self, name, text):
            badge = self.badges.get(name)
            if badge is not None and badge.text() != text:
                badge.setText(text)
                self._paint_badge(badge, text)

        def _sync_panel_from_stream(self):
            """把板子 STAT 回读值写回控件，**不发任何命令**（缺陷 2）。

            之前 `_on_reply` 只吃 fs/rate/ns/ch，lvl/trg/env/fmt 全丢；真板明明
            报 ns=1024 lvl=2560 trg=0，面板却停在 --ns 256 / --level 2048，
            按一下 `SET NS` 就把板子重新配成 256 点，CSV 元数据也跟着说谎。
            """
            if not model.stat_seen:
                return
            changed = []
            for name, want in (("RATE", model.rate), ("NS", model.ns),
                               ("CH", model.ch), ("LVL", model.level)):
                spin = self.spins.get(name)
                if spin is None or want is None:
                    continue
                if spin.value() != int(want):
                    # blockSignals 只是防"同步 -> 命令"的回环；面板 spin 本来也
                    # 没连 valueChanged，但显式挡住更安全。
                    spin.blockSignals(True)
                    spin.setValue(int(want))
                    spin.blockSignals(False)
                    changed.append("%s=%d" % (name, int(want)))
                self._set_badge(name, "板")
            if model.trigger is not None:
                want = bool(model.trigger)
                if self.btn_trg.isChecked() != want:
                    # 可勾选按钮必须挡信号，否则 setChecked 会触发 on_trg -> 发命令
                    self.btn_trg.blockSignals(True)
                    self.btn_trg.setChecked(want)
                    self.btn_trg.blockSignals(False)
                    changed.append("TRG=%d" % int(want))
                self._show_trigger(want)
                self._set_badge("TRG", "板")
            if model.env is not None:
                want = bool(model.env)
                if self.env_mode != want:
                    self.env_mode = want
                    changed.append("ENV=%d" % int(want))
                self._show_envelope()
                self._set_badge("ENV", "板")
            if changed:
                self._log("< STAT 回读同步面板：%s（未发命令）" % " ".join(changed))

        # -- Y 轴自动缩放（缺陷 1）--
        def on_auto_y(self, checked):
            self.auto_y = bool(checked)
            if self.auto_y:
                self._y_hold = 0
                self._y_snap = True
                self._fit_y_now()
                self._log("已开启纵轴自动缩放")
            else:
                self._log("已关闭纵轴自动缩放")

        def on_y_fit(self):
            """恢复 Y：重新打开自动并立刻贴合当前帧（手动缩放后的出口）。"""
            self._y_hold = 0
            if not self.chk_auto_y.isChecked():
                self.chk_auto_y.blockSignals(True)
                self.chk_auto_y.setChecked(True)
                self.chk_auto_y.blockSignals(False)
            self.auto_y = True
            self._fit_y_now()

        def on_y_full(self):
            """满量程 Y：保留 -64..4160 这个"看得见全部码域"的视角。"""
            self.auto_y = False
            if self.chk_auto_y.isChecked():
                self.chk_auto_y.blockSignals(True)
                self.chk_auto_y.setChecked(False)
                self.chk_auto_y.blockSignals(False)
            self.plot.setYRange(Y_FULL[0], Y_FULL[1], padding=0)
            self._log("纵轴已切换到满量程 %d..%d LSB"
                      % (int(Y_FULL[0]), int(Y_FULL[1])))

        def on_view_manual(self, axes):
            """用户拖/滚了视图：别抢操作员的缩放（缺陷 1）。"""
            try:
                touched_y = bool(axes[1])
            except (TypeError, IndexError):
                touched_y = True
            if touched_y and self.auto_y:
                self.auto_y = False
                if self.chk_auto_y.isChecked():
                    self.chk_auto_y.blockSignals(True)
                    self.chk_auto_y.setChecked(False)
                    self.chk_auto_y.blockSignals(False)
                self._log("手动调整纵轴，已关闭纵轴自动缩放")

        def _fit_y_now(self):
            """立刻按当前帧（含包络上下包）适配一次 Y。"""
            if not self._y:
                self.plot.setYRange(Y_FULL[0], Y_FULL[1], padding=0)
                return
            self._y_hold = 0
            self._apply_y(min(self._y), max(self._y), force=True)

        def _apply_y(self, lo, hi, force=False):
            """把 Y 轴凑到 [lo, hi]（带余量）。

            放大（展开）立刻生效；缩小要连续 Y_CONTRACT_FRAMES 帧都更小才动，
            否则真板 21 LSB 的波形会每帧上下抖一下（缺陷 1 的"抖动"要求）。
            """
            if not self.auto_y and not force:
                return
            lo, hi = float(lo), float(hi)
            if hi - lo < Y_MIN_SPAN:            # 跨度太小 -> 只剩噪声毛刺
                mid = 0.5 * (lo + hi)
                lo, hi = mid - Y_MIN_SPAN / 2.0, mid + Y_MIN_SPAN / 2.0
            pad = (hi - lo) * Y_PAD
            want_lo, want_hi = lo - pad, hi + pad
            if force or self._y_snap:
                # 构造后第一帧 / 点『恢复 Y』/ 换了帧长：立刻贴合，别等 45 帧
                self._y_snap = False
                self._y_hold = 0
                self.plot.setYRange(want_lo, want_hi, padding=0)
                return
            cur = self.plot.viewRange()[1]
            cur_lo, cur_hi = float(cur[0]), float(cur[1])
            wider = (want_hi - want_lo) >= (cur_hi - cur_lo)
            outside = want_lo < cur_lo or want_hi > cur_hi
            if wider or outside:
                self._y_hold = 0
                self.plot.setYRange(want_lo, want_hi, padding=0)
                return
            self._y_hold += 1
            if self._y_hold >= Y_CONTRACT_FRAMES:
                self._y_hold = 0
                self.plot.setYRange(want_lo, want_hi, padding=0)

        # -- 定时拉数据 --
        def on_tick(self):
            data = source.read(65536)
            if getattr(source, "error", None) and self._source_notice is None:
                self._source_notice = source.error
                self._log("! %s" % source.error)
                self._set_commands_enabled(False)
            if isinstance(transport, MailboxTransport):
                # 用户常常先开 GUI 再复位板子：banner 的 `# MB ...` 就在这数据里。
                transport.observe(data)
            frames = model.feed(data)
            if isinstance(transport, MailboxTransport):
                # worker（JTAG 线程）攒下的回复/失败，在这里搬到日志控件。
                for ev in transport.drain_events():
                    kind = ev.get("kind")
                    if kind == "info":
                        self._log("[mb] %s" % ev.get("text", ""))
                    elif kind == "error":
                        self._log("! mailbox: %s" % ev.get("text", ""))
                    else:
                        self._log("[mb] %s -> %s" % (ev.get("cmd") or "-",
                                                     ev.get("text") or "(ok)"))
            if model.replies:
                for line in model.replies[-3:]:
                    if line:
                        self._log("< %s" % line)
                model.replies = []
            if model.ovf_events:               # 溢出只在跳变时打一行（缺陷 3）
                for line in model.ovf_events:
                    self._log("! %s" % line)
                model.ovf_events = []
            if self._stat_revision != model.stat_revision:
                self._stat_revision = model.stat_revision
                self._sync_panel_from_stream()
            if frames:
                self._update_frame(frames[-1])
            if getattr(source, "finished", False) and self._source_notice is None:
                self._source_notice = ("回放结束，共 %d 帧" % model.frames_ok
                                       if model.frames_ok else "抓包中没有可显示的帧")
                self._log(self._source_notice)
            now = time.time()
            if now - self._last_status > 0.25:
                self._last_status = now
                self._update_status()

        def _update_frame(self, frame):
            self.frame = frame
            self.fs = model.fs
            self.ns = frame["ns"]
            vals = frame["values"]
            if frame.get("is_env"):
                mins, maxs = protocol.split_envelope(vals)
                x = list(range(len(mins)))
                self.curve.setData([], [])
                self.env_min.setData(x, mins)
                self.env_max.setData(x, maxs)
                self._set_env_visible(True)
                n = len(mins)
                self.plot.setLabel("bottom", "包络 bin（%d 对 MIN/MAX）" % n)
                self._y = maxs
                y_lo, y_hi = min(mins), max(maxs)
            else:
                x = list(range(len(vals)))
                self._set_env_visible(False)
                self.curve.setData(x, vals)
                n = len(vals)
                self.plot.setLabel("bottom", "样点 idx")
                self._y = vals
                y_lo, y_hi = min(vals), max(vals)
            # 只在帧长变化时重设 X 范围，别把用户手动缩放每帧都清掉
            if getattr(self, "_xn", None) != n:
                self.plot.setXRange(0, max(1, n - 1), padding=0)
                self._xn = n
                self._y_snap = True            # 帧长变了，Y 也重新贴合一次
            if self._y:
                self._apply_y(y_lo, y_hi)
            # 标题/统计：seq/ns/ch + 峰峰值/均值 + count_periods 同口径频率。
            # 包络帧用上包络 maxs 做统计（交错数组本身没有"周期"可数）。
            self.wave_stats = frame_stats(self._y, self.fs, frame["ns"])
            self.wave_title = wave_title(frame, self.fs, self._y)
            if self.wave_title != self._wave_title_shown:
                self.plot.setTitle(self.wave_title, size="9pt")
                self._wave_title_shown = self.wave_title
            # 触发标记（缺陷 5）：只有帧头真的带 FLAG_TRIG 才画；STAT 说 trg=0
            # 也一律不画。以前无条件按 --trig-pos 摆一条，压根不是实测位置。
            if frame.get("is_trigger") and model.trigger != 0:
                self.trg_line.setPos(args.trig_pos * max(1, n - 1))
                self.trg_line.show()
            else:
                self.trg_line.hide()
            self.on_cursor_moved()

        def _update_stat_label(self):
            """把 STAT 尾字段写到波形上方那一栏（v1 固件显示 '—'，不崩）。

            数据全部来自 model.stat（parse_stat 的按名字结果）与 model.plseq_delta，
            界面这里不重新解析任何字符串。
            """
            st = model.stat or {}
            if not model.stat_seen or not st:
                # 一条 STAT 都还没收到：不要显示一排 '—' 冒充 v1 固件
                self.lbl_stat.setText("固件状态：等 STAT ...（流里还没有 STAT 行）")
                self.lbl_stat.setToolTip(stat_tooltip({}))
                self.lbl_stat.setStyleSheet(
                    "font-family: Consolas; font-size: 10pt; color:#666;")
                return
            self.lbl_stat.setText("固件状态：%s" % stat_v2_line(st, model.plseq_delta))
            self.lbl_stat.setToolTip(stat_tooltip(st))
            alarmed = (st.get("alm") == 1)
            self.lbl_stat.setStyleSheet(
                "font-family: Consolas; font-size: 10pt;"
                + (" color:#ffffff; background:#a02020;" if alarmed else ""))

        def _update_status(self):
            self._update_stat_label()
            message = status_line(model, transport.describe())
            if self._source_notice:
                message = "%s  ·  %s" % (self._source_notice, message)
            self.lbl_status.setText(message)
            self.lbl_status.setToolTip(message)
            if model.ovf_frames or model.ovf_stat:
                # 溢出时整条状态栏标红：真板 flags=0x04 以前界面上完全看不到
                self.lbl_status.setStyleSheet(
                    "font-family: Consolas; color:#ffffff; background:#a02020;")
            else:
                self.lbl_status.setStyleSheet("font-family: Consolas;")

        # -- 游标读数 --
        def on_cursor_moved(self, *_args):
            if not self._y:
                return
            a = self.cursors[0].value()
            b = self.cursors[1].value()
            n = len(self._y)
            ia = max(0, min(n - 1, int(round(a))))
            ib = max(0, min(n - 1, int(round(b))))
            clamped = (int(round(a)) != ia) or (int(round(b)) != ib)
            lo, hi = min(ia, ib), max(ia, ib)
            if ia == ib:
                # 短帧（例如 --ns 16）两条游标会夹到同一个样点：老实说 Δt 不知道，
                # 不要拿 0 样点去算出一个像模像样的 "Δt = 0.0 µs"（以前就是这样）。
                txt = ("游标  A=#%d  B=#%d   Δt = —（同一采样点，n=%d）   ΔV = 0 LSB"
                       % (lo, hi, n))
            else:
                dv = self._y[hi] - self._y[lo]
                dt = (hi - lo) * dt_us(self.fs)
                txt = ("游标  A=#%d (%+.1f µs)  B=#%d (%+.1f µs)   "
                       "Δt = %.1f µs / %d 样点   ΔV = %+d LSB"
                       % (lo, lo * dt_us(self.fs), hi, hi * dt_us(self.fs), dt,
                          hi - lo, dv))
            if clamped:
                txt += "   ［游标夹到 0..%d，本帧只有 %d 点］" % (n - 1, n)
            self.meas.setText(txt)
            self.meas.setToolTip(txt)       # 标签被裁切时鼠标一悬停还能看全

        # -- 命令 --
        def on_param(self, name):
            """把 spinbox 的值作为命令发出去（RATE/NS/CH/LVL/PRE）。"""
            self._set_badge(name, "设")     # 面板值 -> 还没被板子 STAT 回读确认
            self._send(name, self.spins[name].value())

        def on_cap(self):
            self._send("CAP")

        def on_prod(self):
            self._send("PROD", 1)

        def on_stop(self):
            self._send("STOP")

        def on_trg(self, checked):
            self._show_trigger(checked)
            self._set_badge("TRG", "设")
            self._send("TRG", 1 if checked else 0)

        def _show_trigger(self, enabled):
            self.btn_trg.setText("触发开关 · %s" % ("开" if enabled else "关"))

        def on_edge(self):
            next_edge = "F" if self.trigger_edge == "R" else "R"
            if self._send("EDGE", next_edge):
                self.trigger_edge = next_edge
                self.btn_edge.setText("触发边沿 · %s" % EDGE_LABELS[next_edge])

        def on_env(self):
            self.env_mode = not self.env_mode
            self._show_envelope()
            self._set_badge("ENV", "设")
            self._send("ENV", 1 if self.env_mode else 0)

        def _show_envelope(self):
            self.btn_env.setText("包络显示 · %s" % ("开" if self.env_mode else "关"))

        def on_cmd_enter(self):
            text = self.cmd_edit.text().strip()
            if not text:
                return
            parts = text.split()
            self._send(parts[0].upper(), *parts[1:])
            self.cmd_edit.clear()

        # -- 数据动作 --
        def _export_meta(self):
            """导出元数据：收到过 STAT 就用**流里的真值**，没收到才退回面板值（缺陷 2）。

            以前固定抄面板：真板 STAT 明明 lvl=2560 trg=0，CSV 却写
            `level=2048 trigger=1`（面板默认值），导出文件在说谎。
            PRE 是纯发命令用的、STAT 不带，只能取面板值。
            """
            base = {
                "source": source.describe(), "fs": model.fs,
                "rate": model.rate, "ns": model.ns, "ch": model.ch,
                "pre": self.spins["PRE"].value(),
                "bad_frames": model.bad_frames,
            }
            if model.stat_seen:
                # STAT 没带 trg= 的极端情况下才退回面板勾选状态
                trg = model.trigger
                base.update({
                    "trigger": (1 if trg else 0) if trg is not None
                               else (1 if self.btn_trg.isChecked() else 0),
                    "edge": model.edge,
                    "level": model.level,
                    "fclk": model.fclk,
                    "meta_src": "stream(STAT)",
                })
            else:
                base.update({
                    "trigger": 1 if self.btn_trg.isChecked() else 0,
                    "edge": self.trigger_edge,
                    "level": self.spins["LVL"].value(),
                    "fclk": model.fclk,
                    "meta_src": "panel",
                })
            return base

        def on_export(self):
            frames = list(model.captured)
            if not frames:
                self._log("没有数据可导出（先 CAP 或等几帧）")
                return
            path = os.path.join(self._export_dir,
                                "scope_capture_%s.csv" % timestamp())
            meta = self._export_meta()
            fs = model.fs
            if desktop:
                path = self._save_path("导出波形", path, "CSV 文件 (*.csv)", ".csv")
                if not path:
                    return
            try:
                rows, fmt = write_csv(path, frames, meta, fs=fs)
            except Exception as exc:
                self._log("导出失败：%s" % exc)
                if desktop:
                    QtWidgets.QMessageBox.warning(self, "导出失败", str(exc))
                return
            self._log("导出 %d 帧 / %d 行 (%s) -> %s  [元数据来源 %s]"
                      % (len(frames), rows, fmt, path, meta.get("meta_src")))

        def on_fft(self):
            if not self.frame or self.frame.get("is_env"):
                self._log("FFT 需要普通帧（ENV 0）")
                return
            try:
                freqs, mags = fft_spectrum(self.frame["values"], self.fs)
            except Exception as exc:
                self._log("FFT 不可用：%s" % exc)
                return
            visible = not self.fft_plot.isVisible()
            self.fft_plot.setVisible(visible)
            if not visible:
                return
            self.fft_curve.setData(list(freqs), list(mags))
            peak_f, peak_a = fft_peak(freqs, mags)
            self._log("FFT 峰值 %.1f Hz (%.0f LSB)，1/Δt=%.1f Hz"
                      % (peak_f, peak_a, self.fs))

        def on_shot(self):
            path = os.path.join(self._export_dir, "scope_shot_%s.png" % timestamp())
            picture = self.grab()
            if desktop:
                path = self._save_path("保存截图", path, "PNG 图片 (*.png)", ".png")
                if not path:
                    return
            ok = ensure_dir(os.path.dirname(path)) and picture.save(path, "PNG")
            self._log("截图 %s -> %s" % ("成功" if ok else "失败", path))
            if desktop and not ok:
                QtWidgets.QMessageBox.warning(self, "截图失败", "无法保存到 %s" % path)

        def _save_path(self, title, suggested, file_filter, suffix):
            dialog = QtWidgets.QFileDialog(self, title, os.path.dirname(suggested), file_filter)
            dialog.setAcceptMode(QtWidgets.QFileDialog.AcceptSave)
            dialog.setDefaultSuffix(suffix.lstrip("."))
            dialog.selectFile(os.path.basename(suggested))
            if not dialog.exec():
                return None
            path = dialog.selectedFiles()[0]
            self._export_dir = os.path.dirname(path)
            return path

        def on_clear(self):
            model.captured = []
            self.frame = None
            self._y = []
            self.curve.setData([], [])
            self._set_env_visible(False)
            self.trg_line.hide()
            self.fft_plot.hide()
            self.meas.setText("游标：等待波形")
            self.meas.setToolTip("")
            self.plot.setTitle("")
            self._wave_title_shown = None
            self._log("清空已捕获数据")

        def closeEvent(self, event):
            self.timer.stop()
            try:
                transport.close()
            finally:
                source.close()
            event.accept()

    win = ScopeWindow()
    win.show()

    if args.shot:
        def _grab():
            path = args.shot
            ensure_dir(os.path.dirname(os.path.abspath(path)))
            print("[shot] 状态栏: %s" % win.lbl_status.text())
            print("[shot] 游标:   %s" % win.meas.text())
            # 无人值守联调的证据：解出几帧、坏帧/CRC、最后一帧的 seq/ns 与首点。
            # 「解出帧」本身就说明 CRC16 校验通过（校验不过的帧进 bad_crc，不当帧交上来）。
            if model.captured:
                last = model.captured[-1]
                vals = last.get("values") or []
                head = ",".join(str(v) for v in vals[:4])
                print("[shot] 帧:     解出 %d 帧，坏帧 %d（CRC %d），最后一帧 "
                      "seq=%s ns=%s 首点=%s；captured=%d"
                      % (model.frames_ok, model.bad_frames, model.bad_crc,
                         last.get("seq"), last.get("ns"), head,
                         len(model.captured)))
            else:
                print("[shot] 帧:     解出 0 帧（坏帧 %d / CRC %d）—— 板子没出帧，"
                      "或本条链路没发 CAP/PROD" % (model.bad_frames, model.bad_crc))
            ok = bool(win.grab().save(path))
            print("[shot] 截图 %s -> %s" % ("成功" if ok else "失败", path))
            if not ok:
                app.exit(1)
            elif args.autoquit:
                win.close()

        QtCore.QTimer.singleShot(int(max(0.0, args.shot_delay) * 1000), _grab)
    if args.autoquit and args.autoquit > 0:
        QtCore.QTimer.singleShot(int(args.autoquit * 1000), win.close)

    # 无人值守联调：不点按钮也能让 GUI 真的经 transport 发命令。
    # 这是 "mailbox 命令通道在 GUI 里到底通不通" 的唯一可自动复现路径：
    # GUI 本身不自动发 CAP/PROD（人不点就没有帧），headless 的 --frames 也不适用。
    if args.auto_cmd:
        def _auto_commands():
            for text in args.auto_cmd:
                parts = str(text).split()
                if not parts:
                    continue
                print("[auto] 发送 %s" % " ".join(parts), flush=True)
                win._send(parts[0].upper(), *parts[1:])
        QtCore.QTimer.singleShot(int(max(0.0, args.auto_cmd_delay) * 1000),
                                  _auto_commands)
    run = getattr(app, "exec", None) or getattr(app, "exec_")
    return run()


# ---- 命令行 ----------------------------------------------------------------

def parse_args(argv=None):
    p = argparse.ArgumentParser(
        prog="scope_serial.py",
        description="EES331 台架示波器上位机（pyqtgraph）。模块顶层不 import Qt。",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""例子：
  python tools/scope_serial.py --sim
  python tools/scope_serial.py --sim --shape triangle --ns 1024 --env
  python tools/scope_serial.py --port COM13 --transport serial
  python tools/scope_serial.py --port COM13 --transport mailbox --mb-from-capture cap.txt
  python tools/scope_serial.py --selftest
  python tools/scope_serial.py --sim --headless --frames 200
  python tools/scope_serial.py --port COM13 --transport mailbox --offscreen \\
      --auto-cmd STAT --auto-cmd "PROD 1" --autoquit 30 --shot artifacts/demo/mailbox.png
""")
    src = p.add_argument_group("数据源")
    src.add_argument("--sim", action="store_true", help="用内置伪造帧源（无板演示）")
    src.add_argument("--port", default=None, metavar="COMn",
                     help="真串口，例如 COM13")
    src.add_argument("--baud", type=int, default=None,
                     help="串口波特率：缺省 115200；固件 SCOPE_UART_FAST_BAUD 的档 1 与档 2 "
                          "现在都是 1843200（档 1 是档 2 的废弃别名，原 3.456 M 在 CD≥6 下不可达）。"
                          "快档用 --fast 或 --baud 1843200；显式 --baud 优先")
    src.add_argument("--fast", action="store_true",
                     help="= --baud 1843200（缺省仍是 115200）")
    src.add_argument("--sim-format", choices=("bin", "csv"), default="bin",
                     help="仿真源发二进制帧还是 CSV 帧（默认 bin）")
    src.add_argument("--shape", choices=SHAPES, default="triangle")
    src.add_argument("--period", type=int, default=64, help="波形周期（样点）")
    src.add_argument("--noise", type=float, default=6.0, help="噪声 sigma（LSB）")
    src.add_argument("--no-trigger", action="store_true",
                     help="仿真源不模拟触发（波形会跑）")
    src.add_argument("--fs", type=int, default=FS_HW,
                     help="采样率，默认 %d（=fclk/312）" % FS_HW)

    cfg = p.add_argument_group("帧/显示配置")
    cfg.add_argument("--ns", type=int, default=256, help="仿真帧长")
    cfg.add_argument("--ch", type=int, default=0, choices=(0, 1, 2))
    cfg.add_argument("--level", type=int, default=2048, help="仿真/触发电平")
    cfg.add_argument("--pre", type=int, default=0, help="PRE 预触发帧数（仅命令用）")
    cfg.add_argument("--env", action="store_true", help="从包络模式开始（ENV 1）")
    cfg.add_argument("--trig-pos", type=float, default=0.5,
                     help="触发标记在帧内的位置比例（默认 0.5；协议头不带触发偏移）")
    cfg.add_argument("--transport", choices=("dry", "serial", "mailbox"),
                     default="dry", help="命令通道，默认 dry-run 只打印")
    cfg.add_argument("--xsdb", default=r"D:\vivado\2025.2\Vivado\bin\xsdb.bat",
                     help="mailbox transport 的 xsdb 路径（后台线程里只起一个常驻进程）")
    mb = p.add_argument_group("邮箱命令通道（--transport mailbox）")
    mb.add_argument("--mb-line", type=lambda s: int(s, 0), default=None,
                    metavar="0xADDR", help="g_jtag_line[64] 地址（三个一起给才生效）")
    mb.add_argument("--mb-len", type=lambda s: int(s, 0), default=None,
                    metavar="0xADDR", help="g_jtag_len 地址")
    mb.add_argument("--mb-req", type=lambda s: int(s, 0), default=None,
                    metavar="0xADDR", help="g_jtag_req 地址")
    mb.add_argument("--mb-from-capture", dest="mb_from_capture", default=None,
                    metavar="TXT",
                    help="从抓包 .txt 的 `# MB line=.. len=.. req=..` 取地址"
                         "（复用 jtag_shell.mb_from_capture）")
    cfg.add_argument("--out-dir", default="artifacts", help="CSV/截图输出目录")
    cfg.add_argument("--autoquit", type=float, default=0.0,
                     help="秒数后自动关窗（自检/演示用）")
    cfg.add_argument("--shot", default=None,
                     help="自动截图到该路径（配合 --autoquit 做无头验证）")
    cfg.add_argument("--shot-delay", type=float, default=1.0,
                     help="截图前等待秒数（默认 1.0）")
    cfg.add_argument("--offscreen", action="store_true",
                     help="用 Qt offscreen 平台（无显示器时验证界面能否构建）")

    act = p.add_argument_group("动作")
    act.add_argument("--selftest", action="store_true", help="无 Qt/无硬件自检")
    act.add_argument("--headless", action="store_true", help="不开界面跑 N 帧并导 CSV")
    act.add_argument("--frames", type=int, default=200,
                     help="headless 抓取帧数（GUI 模式忽略）")
    act.add_argument("--out", default=None, help="headless 输出 CSV 路径")
    act.add_argument("--in", dest="in_path", default=None, metavar="CAPTURE",
                     help="headless 的输入改用真板抓包（cap_*.bin/.txt，"
                          "tools/capture.py 的产物），隐含 --headless")
    act.add_argument("--csv", dest="csv_path", default=None, metavar="OUT.CSV",
                     help="--in 模式的 CSV 路径（同 --out；走 write_csv()）")
    act.add_argument("--png", dest="png_path", default=None, metavar="OUT.PNG",
                     help="--in 模式额外出一张 PNG（交给 tools/plot_capture.py 画）")

    auto = p.add_argument_group("无人值守 GUI 联调（offscreen/截图用）")
    auto.add_argument("--auto-cmd", dest="auto_cmd", action="append", default=[],
                      metavar="CMD",
                      help="GUI 显示后自动经当前 transport 发送的命令（可重复给出："
                           "--auto-cmd STAT --auto-cmd 'PROD 1'）。"
                           "不按按钮也能验证 mailbox 命令通道与出帧，例如 "
                           "--transport mailbox --auto-cmd CAP")
    auto.add_argument("--auto-cmd-delay", type=float, default=3.0,
                      help="自动命令在窗口 show() 后等多少秒再发（默认 3.0，"
                           "给 xsdb/串口留时间）")
    return p.parse_args(argv)


def main(argv=None):
    force_utf8_stdio()
    args = parse_args(argv)
    if args.sim and args.port:
        print("--sim 和 --port 只能二选一", file=sys.stderr)
        return 2
    if args.in_path and (args.sim or args.port):
        print("--in 与 --sim/--port 只能二选一", file=sys.stderr)
        return 2
    if args.selftest:
        return selftest(args)
    if args.in_path:
        args.headless = True       # --in 本身就是"不开界面对着一份抓包跑"
    if args.headless:
        if args.in_path:
            try:
                return headless_from_capture(args)
            except GuiUnavailable as exc:
                print("\n[数据源不可用] %s\n" % exc, file=sys.stderr)
                return 2
        if not args.sim and not args.port:
            print("--headless 需要 --sim / --port / --in", file=sys.stderr)
            return 2
        try:
            return headless_capture(args)
        except GuiUnavailable as exc:
            print("\n[数据源不可用] %s\n" % exc, file=sys.stderr)
            return 2
    if not args.sim and not args.port:
        print("需要数据源：--sim（无板演示）或 --port COM13（真串口）。", file=sys.stderr)
        print("  例：python tools/scope_serial.py --sim", file=sys.stderr)
        print("  自检：python tools/scope_serial.py --selftest", file=sys.stderr)
        return 2
    if args.offscreen:
        os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    try:
        return run_gui(args)
    except GuiUnavailable as exc:
        print("\n[启动失败] %s\n" % exc, file=sys.stderr)
        print("  无界面替代：--selftest / --headless --frames 200", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
