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

from instrument_theme import ACCENT, STYLE, TRACE, TRIGGER, icon
import protocol
import scope_board_boot
import scope_serial as scope


DIVISIONS = 10
RECORD_FRAME = 1024
PREVIEW_ENGINES = (None, "arm", "rv", "bad")
AUTO_SCAN_RATES = (1, 4, 16, 64, 256)
AUTO_MODE = 3
SINGLE_MODE = 4
BUCKETS = 1024
TIMEBASES = (5e-5, 1e-4, 2e-4, 5e-4, .001, .002, .005, .01, .02, .05, .1)

# ---- v1.15.0 触发前后回看（REC / DEEPWIN / STAT rec=）----------------------
# 固件契约（与固件队友对齐，字段名不许改）：
#   REC <n> [t] [w]    n=0..127 = 触发前帧数（pre=1024*n，0 按 1 帧兜底），post=1024；
#                      不带 w 为非阻塞武装，立即回 `# REC armed=1 ... done=0 trig=0`；
#                      带 w 为阻塞版，回 done=1 n=.. frames=.. trig=.. ms=.. early=..。
#   DEEPWIN <s> <l>    16<=l<=8192，start+len<=n；回 ceil(l/1024) 帧 LE16 + 收尾
#                      `# DEEPWIN start=.. len=.. n=.. frames=.. first_seq=..`。
#   STAT               追加 `rec=<armed>/<warm>/<done>/<early>/<trig>`。
#   STOP               只中止「已武装且未 done」的记录，已冻结的记录保留。
# 所以取数必须先 STOP，避免 PROD 预览帧与 CAP/DEEPWIN 帧在串口上交错。
RECORD_POST = 1024
DEEPWIN_MIN = 16
DEEPWIN_MAX = 8192
DEEPWIN_CACHE = 8
STAT_POLL_S = 0.2          # 轮询 STAT 的节奏：200 ms（界面不阻塞）
WINDOW_DEBOUNCE_MS = 100   # 视口取窗防抖：连续拖动只取最后一次
STAT_POLL_LIMIT = 3000     # 最多等 ~10 分钟，超时才报超时
FW_REC_MAJOR = 1
FW_REC_MINOR = 15


def fw_version(value):
    """`1.15.0` -> (1, 15, 0)；解析不了就返回 ()（不猜版本）。"""
    parts = []
    for token in str(value or "").split("."):
        try:
            parts.append(int(token))
        except ValueError:
            return ()
    return tuple(parts)


def parse_rec_state(value):
    """解析 STAT 的 `rec=<armed>/<warm>/<done>/<early>/<trig>`；坏值返回 None。"""
    if isinstance(value, dict):
        return value
    if not isinstance(value, str):
        return None
    parts = value.strip().split("/")
    if len(parts) != 5:
        return None
    try:
        numbers = [int(part) for part in parts]
    except ValueError:
        return None
    return dict(zip(("armed", "warm", "done", "early", "trig"), numbers))


# ---- v1.16.0 包络引擎状态（STAT envrv=<none|arm|rv|bad>）--------------------
# 固件契约（与固件/软核队友对齐，字段名不许改）：
#   v1.16.0 起预览包络（ENV 1）由片上 RISC-V 软核 task 4 计算，ARM 每帧用参考值
#   核对；STAT 行末尾（rec= 之后）追加 `envrv=`：
#     rv   = 软核算且每帧与 ARM 核对通过；
#     arm  = ARM 回落（软核未生效：老位流/NS!=1024/任务超时等）；
#     bad  = 软核结果不一致，已回落 ARM 发参考值；
#     none = ENV 0 / 未启用。
#   ENV 帧格式完全不变（128 对、525 B）。老固件没有该字段 -> 一律显示「—」，
#   不猜状态、不报错；未知取值同样按「—」处理。
ENV_ENGINE_RV = "包络引擎：RISC-V 软核 · 每帧与 ARM 核对"
ENV_ENGINE_ARM = "包络引擎：ARM 回落（软核未生效）"
ENV_ENGINE_BAD = "包络引擎：ARM 回落（软核核对失败）"
ENV_ENGINE_NONE = "包络引擎：—"
ENV_ENGINE_LABELS = {"rv": ENV_ENGINE_RV, "arm": ENV_ENGINE_ARM, "bad": ENV_ENGINE_BAD}
ENV_ENGINE_SHORT = {"rv": "软核", "arm": "ARM 回落", "bad": "ARM 回落"}
ENV_POLL_MIN_S = 0.8       # 已经看到 ENV 帧但 envrv 还是 none 时的 STAT 补查间隔（限流）


def parse_envrv(value):
    """把 STAT 的 envrv 归一成 rv/arm/bad/none；缺失/非字符串/未知值返回 None。"""
    if not isinstance(value, str):
        return None
    token = value.strip().lower()
    return token if token in ("none", "arm", "rv", "bad") else None


def env_engine_text(preview_on, envrv):
    """包络预览开关旁的引擎标签文案。

    预览关 -> 「—」；预览开但 envrv 是 none/缺失/未知 -> 也显示「—」（不臆造）。
    """
    if not preview_on:
        return ENV_ENGINE_NONE
    return ENV_ENGINE_LABELS.get(envrv, ENV_ENGINE_NONE)


def env_engine_short(envrv):
    """run_status() 用的短标签：rv -> 软核；arm/bad -> ARM 回落；其余 -> —。"""
    return ENV_ENGINE_SHORT.get(envrv, "—")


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


def auto_acquisition(frequency, base_rate):
    """Fit roughly four periods and keep at least eight points per period when possible."""
    target = 4 / frequency
    viable = [t for t in TIMEBASES if t * DIVISIONS >= target]
    division = viable[0] if viable else TIMEBASES[-1]
    rate, points = sampling_plan(division, base_rate)
    rate = min(rate, max(1, int(base_rate / (8 * frequency))))
    points = min(1024, max(16, math.ceil(division * DIVISIONS * base_rate / rate) + 1))
    return division, rate, points


def spectral_peak(freqs, amplitudes):
    """Estimate an isolated Hann peak with a 3-bin log-parabolic fit."""
    if len(amplitudes) < 2:
        return None
    k = max(range(1, len(amplitudes)), key=amplitudes.__getitem__)
    if amplitudes[k] <= 0:
        return None
    if 1 < k < len(amplitudes) - 1:
        left, mid, right = (math.log(max(float(a), 1e-20)) for a in amplitudes[k-1:k+2])
        curvature = left - 2*mid + right
        if curvature < -1e-12:
            delta = .5 * (left - right) / curvature
            return float(freqs[k] + delta * (freqs[k] - freqs[k-1]))
    return float(freqs[k])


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
    error: dict | None = field(default=None, init=False)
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
class Delay:
    """工作流里的等待步：不阻塞界面（tick 到点后 advance）。"""
    seconds: float
    status: str = ""


@dataclass
class DeepWindow:
    """一次 DEEPWIN 取回的样点级窗口（按 (start, len) 缓存去重）。"""
    start: int
    length: int
    samples: list
    first_seq: int = 0

    @property
    def end(self):
        return self.start + self.length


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
    # v1.15.0：n 是记录总样点数（包络预览记录没有完整 samples）；windows 是
    # DEEPWIN 取回的样点级窗格；full 只在模拟/慢速导出时保存完整样点。
    total: int = 0
    windows: dict = field(default_factory=dict)
    full: list = field(default_factory=list)
    early: bool = False
    rec_ms: int = 0
    trig_ptr: int = 0
    layer: str = ""

    def __post_init__(self):
        if not self.total:
            self.total = len(self.samples)
        if not self.layer:
            self.layer = "raw" if self.samples else "envelope"

    @property
    def n(self):
        return self.total or len(self.samples)

    @property
    def all_samples(self):
        """完整样点：优先 samples，其次模拟数据里隐藏的 full。"""
        return self.samples or self.full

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
        record = cls([value for frame in frames for value in frame["values"]],
                     fs, frames[0]["ch"], trigger_index)
        record.total = n
        return record

    @classmethod
    def from_envelope(cls, frames, trailer, fs, channel, trigger_index, early=False):
        """v1.15.0 冻结记录：只收 1,024 桶包络（2 帧 MIN/MAX），样点按需 DEEPWIN。"""
        n = trailer.get("n")
        buckets = trailer.get("buckets")
        groups = trailer.get("groups")
        if (not isinstance(n, int) or not 2 * RECORD_FRAME <= n <= 128 * RECORD_FRAME
                or not isinstance(buckets, int) or buckets != BUCKETS
                or not isinstance(groups, int) or groups != n // BUCKETS or not fs):
            raise ValueError("冻结记录的包络收尾信息无效")
        cls.check_frames(frames, 2, "env", channel)
        pairs = [value for frame in frames for value in frame["values"]]
        if len(pairs) != 2 * BUCKETS:
            raise ValueError("包络点数与 1,024 桶不匹配")
        low, high = protocol.split_envelope(pairs)
        if any(lo > hi for lo, hi in zip(low, high)):
            raise ValueError("包络最小值大于最大值")
        record = cls([], fs, channel, trigger_index, low, high, "RISC-V",
                     total=n, early=early, layer="envelope")
        return record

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
        group = self.n // BUCKETS
        if (trailer.get("n"), trailer.get("buckets"), trailer.get("groups")) != (
                self.n, BUCKETS, group):
            raise ValueError("包络与原始记录的点数不匹配")
        pairs = [value for frame in frames for value in frame["values"]]
        low, high = protocol.split_envelope(pairs)
        samples = self.all_samples
        for b, (minimum, maximum) in enumerate(zip(low, high)):
            block = samples[b * group:(b + 1) * group]
            if (min(block), max(block)) != (minimum, maximum):
                raise ValueError(f"第 {b + 1} 桶包络与原始样点不一致")
        self.minimum, self.maximum, self.envelope_source = low, high, source

    # -- 窗口缓存 -----------------------------------------------------------
    def add_window(self, start, length, samples, first_seq=0):
        self.windows[(start, length)] = DeepWindow(start, length, list(samples), first_seq)
        while len(self.windows) > DEEPWIN_CACHE:
            self.windows.pop(next(iter(self.windows)))

    def window(self, start, length):
        return self.windows.get((start, length))

    def window_for(self, start, end):
        """返回完整覆盖 [start, end) 的缓存窗口；没有就 None。"""
        for window in self.windows.values():
            if window.start <= start and end <= window.end:
                return window
        return None

    def write(self, folder):
        folder = Path(folder)
        origin = self.trigger_index or 0
        samples = self.all_samples
        if samples:
            rows = ((i, f"{(i - origin) / self.fs:.10g}", v) for i, v in enumerate(samples))
        else:
            # 只有包络 + 已取回窗格时，waveform.csv 只写已知窗格的样点（诚实标注）。
            rows = ((window.start + i, f"{(window.start + i - origin) / self.fs:.10g}", v)
                    for window in sorted(self.windows.values(), key=lambda w: w.start)
                    for i, v in enumerate(window.samples))
        with (folder / "waveform.csv").open("w", encoding="utf-8-sig", newline="") as handle:
            writer = csv.writer(handle)
            writer.writerow(("sample_index", "time_s", "adc_code"))
            writer.writerows(rows)
        if self.minimum:
            group = self.n // BUCKETS
            with (folder / "envelope.csv").open("w", encoding="utf-8-sig", newline="") as handle:
                writer = csv.writer(handle)
                writer.writerow(("bucket", "start_time_s", "end_time_s", "min_code", "max_code"))
                writer.writerows((i, f"{(i * group - origin) / self.fs:.10g}",
                                  f"{((i + 1) * group - 1 - origin) / self.fs:.10g}", low, high)
                                 for i, (low, high) in enumerate(zip(self.minimum, self.maximum)))
        if self.windows and not samples:
            with (folder / "windows.csv").open("w", encoding="utf-8-sig", newline="") as handle:
                writer = csv.writer(handle)
                writer.writerow(("window_start", "window_len", "sample_index", "time_s", "adc_code"))
                writer.writerows((window.start, window.length, window.start + i,
                                  f"{(window.start + i - origin) / self.fs:.10g}", v)
                                 for window in sorted(self.windows.values(),
                                                      key=lambda w: w.start)
                                 for i, v in enumerate(window.samples))
        if self.raw:
            (folder / "capture.bin").write_bytes(self.raw)
        metadata = dict(self.settings, sampling_rate=self.fs, channel=self.channel,
                        samples=self.n, cached_samples=len(samples),
                        trigger_index=self.trigger_index,
                        envelope_source=self.envelope_source, layer=self.layer,
                        early=self.early, rec_ms=self.rec_ms,
                        windows=sorted((w.start, w.length) for w in self.windows.values()))
        (folder / "settings.json").write_text(json.dumps(metadata, ensure_ascii=False, indent=2),
                                               encoding="utf-8")

    def write_view(self, folder, first, last, layer_text):
        """导出当前视口：样点（若已取回）+ 覆盖该区间的桶级包络。"""
        folder = Path(folder)
        origin = self.trigger_index or 0
        first, last = max(0, first), min(self.n, max(first + 1, last))
        window = self.window_for(first, last)
        rows = []
        if window is not None:
            for index in range(first, last):
                rows.append((index, f"{(index - origin) / self.fs:.10g}",
                             window.samples[index - window.start]))
        elif self.all_samples:
            for index in range(first, last):
                rows.append((index, f"{(index - origin) / self.fs:.10g}",
                             self.all_samples[index]))
        with (folder / "view.csv").open("w", encoding="utf-8-sig", newline="") as handle:
            writer = csv.writer(handle)
            writer.writerow(("sample_index", "time_s", "adc_code"))
            writer.writerows(rows)
        if self.minimum:
            group = self.n // BUCKETS
            low_bucket = max(0, first // group)
            high_bucket = min(BUCKETS, (last + group - 1) // group)
            with (folder / "view_envelope.csv").open("w", encoding="utf-8-sig",
                                                     newline="") as handle:
                writer = csv.writer(handle)
                writer.writerow(("bucket", "min_code", "max_code"))
                writer.writerows((b, self.minimum[b], self.maximum[b])
                                 for b in range(low_bucket, high_bucket))
        (folder / "view.json").write_text(json.dumps(
            {"start": first, "len": last - first, "layer": layer_text,
             "samples": len(rows), "sampling_rate": self.fs,
             "trigger_index": self.trigger_index,
             **{k: self.settings[k] for k in ("trigger_run_s", "trigger_window_s", "trigger_clock")
                if k in self.settings}}, ensure_ascii=False, indent=2),
            encoding="utf-8")


def build_window(frames, trailer, start, length):
    """校验一包 DEEPWIN 回复：ceil(len/1024) 帧、ns=min(1024,剩余)、seq 连续。

    固件 fn_deepwin 已经做过 `(w >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK`，帧里的值
    就是 0..4095 的 12 位码（与 fifo_drain / CAP 同一口径）。这里严格按 12 位码
    校验，**不做任何移位/归一化**：越界就说明帧口径不一致（或帧坏了），
    直接报错，不能靠"低 4 位全 0"这类启发式猜——它会把合法的 16 倍数数据错移，
    也会掩盖真实问题。
    """
    if not isinstance(length, int) or not DEEPWIN_MIN <= length <= DEEPWIN_MAX:
        raise ValueError("窗口长度超出 16..8192")
    n = trailer.get("n")
    count = trailer.get("frames")
    expected = math.ceil(length / RECORD_FRAME)
    if (not isinstance(n, int) or not isinstance(start, int) or start < 0
            or start + length > n or count != expected or len(frames) != expected):
        raise ValueError("窗口收尾信息与请求不一致")
    first_seq = trailer.get("first_seq")
    values = []
    for i, frame in enumerate(frames):
        want = min(RECORD_FRAME, length - len(values))
        if (frame.get("encoding") not in ("raw", "pack12") or frame["ns"] != want
                or not frame.get("crc_ok")):
            raise ValueError("窗口帧有缺失或校验错误")
        if isinstance(first_seq, int) and frame["seq"] != (first_seq + i) & 0xFFFFFFFF:
            raise ValueError("窗口帧序号不连续")
        for value in frame["values"]:
            if not isinstance(value, int) or not 0 <= value <= 4095:
                raise ValueError("窗口帧样点超出 12 位码 0..4095（帧口径不一致，"
                                 f"实际 {value!r}）")
        values.extend(frame["values"])
    if len(values) != length:
        raise ValueError("窗口点数与请求不一致")
    return DeepWindow(start, length, values,
                      first_seq if isinstance(first_seq, int) else 0)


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

    from scope_view import view_classes
    ScopeView, ScopeBox = view_classes(pg, QtCore, QtGui, QtWidgets)

    from scope_workspace import workspace_class
    Workspace = workspace_class(QtCore, QtGui, QtWidgets)

    class Instrument(Workspace, ScopeView, QtWidgets.QMainWindow):
        def __init__(self):
            super().__init__()
            self.setWindowTitle("EES-331 示波器" + (" · 模拟演示" if sim else ""))
            self.setStyleSheet(STYLE)
            self.resize(1320, 820)
            self.stream_model, self.is_demo, self.is_file = model, sim, replay
            self.paint_pending = False
            self.settings = QtCore.QSettings("EES331", getattr(args, "settings_name", "Scope"))
            self.version = {}
            self.board_ready = sim
            self.live_measurements = False
            self.board_spectrum = False
            self.spectrum_stream = False
            self.spectrum_snapshot = None
            self.spectrum_frame = None
            self.single_armed = False
            self.single_complete = False
            self.trigger_activity = None
            self.last_preview_at = 0.0
            self.auto_plan = None
            self.probed = False
            self.opened_at = time.monotonic()
            self.running = sim or replay or read_only
            self.frame = None
            self.display_origin = 0.0
            self.frame_fs = args.fs
            self.frame_timebase = .0002
            self.current_period = 312
            self.demo_position = 0
            self.demo_last = 0.0
            self.record = None
            self.record_bytes = None
            self.recording = False
            self.rec_trigger = False
            self.rec_stat = None
            self.record_legacy = False
            self.envrv = None          # v1.16.0：STAT 的 envrv=（None=还没同步/老固件）
            self.envrv_seen = False    # STAT 里出现过 envrv= 字段（v1.16+ 固件；老固件 False）
            self.env_poll_at = 0.0     # 上次发出 STAT 补查的时刻（限流用）
            self.record_armed = False
            self.cancel_requested = False
            self.record_state = ""
            self.record_early = False
            self.record_arm_count = 0
            self.window_request = None
            self.window_generation = 0
            self._export_folder = None
            self.delay_until = 0.0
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
            self.state_opacity = QtWidgets.QGraphicsOpacityEffect(self.run_state)
            self.state_opacity.setOpacity(1.0)
            self.run_state.setGraphicsEffect(self.state_opacity)
            self.state_motion = QtCore.QPropertyAnimation(self.state_opacity, b"opacity", self)
            self.state_motion.setDuration(160)
            self.state_motion.setStartValue(.65)
            self.state_motion.setEndValue(1.0)
            self.state_motion.setEasingCurve(QtCore.QEasingCurve.Type.OutCubic)
            self.refresh_calibration()
            self.update_unit_note(args.ch)
            self.log.appendPlainText(source.describe() + "\n" + transport.describe())
            if isinstance(transport, scope.MailboxTransport) and not transport.ready:
                self.notice.setText("等待板卡启动信息。也可在数据源中选择本次固件的启动抓包。")
            self.update_controls()
            self.timer = QtCore.QTimer(self)
            self.timer.timeout.connect(self.tick)
            self.timer.start(30)
            self.window_timer = QtCore.QTimer(self)
            self.window_timer.setSingleShot(True)
            self.window_timer.timeout.connect(self.fetch_window)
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
            box = ScopeBox() if name == "waveform" else None
            plot = pg.PlotWidget(background="#ffffff", viewBox=box)
            plot.setObjectName(name)
            plot.showGrid(x=True, y=True, alpha=.23)
            plot.setLabel("left", ylabel)
            if xlabel == "时间 (s)":
                plot.setLabel("bottom", "时间", units="s")
            else:
                plot.setLabel("bottom", xlabel)
            for axis_name in ("left", "bottom"):
                axis = plot.getAxis(axis_name)
                axis.setPen("#879bad")
                axis.setTextPen("#506478")
            return plot

        def panel(self):
            panel = QtWidgets.QWidget()
            panel.setObjectName("panel")
            layout = QtWidgets.QVBoxLayout(panel)
            layout.setContentsMargins(13, 9, 13, 9)
            layout.setSpacing(6)
            return panel, layout

        def form_row(self, form, name, widget):
            label = self.label(name, "section")
            label.setBuddy(widget)
            form.addRow(label, widget)

        def build_ui(self):
            central = QtWidgets.QWidget()
            central.setObjectName("instrument")
            root = QtWidgets.QVBoxLayout(central)
            root.setContentsMargins(16, 10, 16, 9)
            root.setSpacing(7)
            left_header = QtWidgets.QWidget()
            header = QtWidgets.QHBoxLayout(left_header)
            header.setContentsMargins(0, 0, 16, 0)
            brand = self.label("")
            brand.setPixmap(icon(QtGui, "wave", ACCENT).pixmap(32, 32))
            header.addWidget(brand)
            header.addWidget(self.label("EES-331", "product"))
            header.addSpacing(14)
            self.clock_label = self.label("运行 0.0 s", "section")
            self.clock_label.setObjectName("secondary")
            self.clock_label.setToolTip("本次会话从首次运行或记录开始计时，包含暂停。切换数据源后重新计时。")
            self.run_state = self.label("待机", "state")
            self.run_state.setAlignment(QtCore.Qt.AlignmentFlag.AlignCenter)
            self.run_state.setMinimumWidth(126)
            header.addWidget(self.run_state)
            right_header = QtWidgets.QWidget()
            header = QtWidgets.QHBoxLayout(right_header)
            header.setContentsMargins(8, 0, 0, 0)
            self.connection_label = self.label("模拟信号" if sim else "抓包回放" if replay
                                               else "只读连接" if read_only else "等待板卡响应")
            header.addWidget(self.connection_label)
            if getattr(args, "desktop", False):
                self.button("数据源…", self.change_source, header)
            self.diagnostics_button = self.button("设备诊断", self.toggle_diagnostics, header)
            self.diagnostics_button.setCheckable(True)
            self.pages = QtWidgets.QTabWidget()
            self.pages.setCornerWidget(left_header, QtCore.Qt.Corner.TopLeftCorner)
            self.pages.setCornerWidget(right_header, QtCore.Qt.Corner.TopRightCorner)
            self.make_scope_page()
            self.make_record_page()
            self.setup_workspace()
            self.pages.currentChanged.connect(self.change_page)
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
            self.notice.setObjectName("notice")
            self.notice.setWordWrap(True)
            footer = QtWidgets.QHBoxLayout()
            self.meter = self.label("正在统计帧率…", "meter")
            self.meter.setToolTip("近一秒有效帧与新波形绘制次数。通信计数包含深记录，序号跳变统计不连续事件。")
            diagnostic_layout.addWidget(self.meter)
            diagnostic_layout.addWidget(self.env_engine_label)
            footer.addWidget(self.notice, 1)
            self.health = self.label("正在统计帧率…")
            footer.addWidget(self.health)
            footer.addSpacing(14)
            footer.addWidget(self.clock_label)
            root.addLayout(footer)
            self.setCentralWidget(central)
            for field in self.side_scroll.findChildren(QtWidgets.QComboBox) + [self.level, self.threshold]:
                field.setFocusPolicy(QtCore.Qt.FocusPolicy.StrongFocus)
                field.installEventFilter(self)
            self.resize(self.size().boundedTo(self.screen().availableGeometry().size() - QtCore.QSize(20, 50)))

        def change_page(self, index):
            self.sync_keys()
            self.update_controls()
            if index:
                self.leave_focus()
                self.stop_play()
            if not self.motion_toggle.isChecked():
                return
            page = self.pages.widget(index)
            effect = QtWidgets.QGraphicsOpacityEffect(page)
            effect.setOpacity(.88)
            page.setGraphicsEffect(effect)
            motion = QtCore.QPropertyAnimation(effect, b"opacity", effect)
            motion.setDuration(170)
            motion.setStartValue(.88)
            motion.setEndValue(1.0)
            motion.setEasingCurve(QtCore.QEasingCurve.Type.OutCubic)
            motion.finished.connect(lambda: page.setGraphicsEffect(None))
            motion.start()

        def make_scope_page(self):
            page = QtWidgets.QWidget()
            layout = QtWidgets.QVBoxLayout(page)
            layout.setContentsMargins(0, 7, 0, 0)
            layout.setSpacing(8)
            toolbar = QtWidgets.QHBoxLayout()
            self.run_button = self.button("运行", self.toggle_run, toolbar, primary=True)
            self.frame_button = self.button("单次捕获", self.capture_frame, toolbar)
            self.frame_button.setObjectName("single")
            if controllable:
                self.frame_button.setToolTip("v1.18 单次捕获使用板端包络。完整频谱请使用正常触发或自由采集。")
            self.auto_button = self.button("自动设置", self.autoscale, toolbar)
            self.auto_button.setObjectName("autoset")
            self.auto_button.setToolTip("根据测量结果设置采样率、时基、触发和显示刻度。"
                                        + ("v1.18 自动设置使用板端压缩回传。" if controllable else ""))
            toolbar.addSpacing(10)
            self.cursor_button = self.button("游标", self.toggle_cursors, toolbar)
            self.cursor_button.setCheckable(True)
            self.fft_button = self.button("频谱", self.toggle_fft, toolbar)
            self.fft_button.setCheckable(True)
            self.fft_button.setToolTip("对选中帧的原始样点计算完整频谱，支持同时显示本地包络。")
            self.sync_display = QtWidgets.QCheckBox("显示同步")
            self.sync_display.setToolTip("自由采集时，把周期波形的上升沿对齐到显示起点。原始样点和导出时间保持原样。")
            self.sync_display.toggled.connect(self.draw_scope)
            if sim or replay:
                toolbar.addWidget(self.sync_display)
            else:
                self.sync_display.hide()
            self.env_preview = QtWidgets.QCheckBox("包络预览")
            self.env_preview.setToolTip("在原始波形上叠加每桶的极值范围，不改变回传、频谱或导出数据。")
            self.env_preview.toggled.connect(self.draw_scope)
            toolbar.addWidget(self.env_preview)
            self.board_env = QtWidgets.QCheckBox("板端包络与测量")
            self.board_env.setToolTip("新版固件回传桶极值和同帧测量。关闭后回传原始样点供电脑分析，自动触发切为正常触发。")
            if not controllable:
                self.board_env.hide()
            self.board_env.toggled.connect(self.env_preview_toggled)
            self.env_engine_label = self.label(ENV_ENGINE_NONE, "secondary")
            self.env_engine_label.setToolTip("包络引擎状态：来自 STAT 的 envrv=（rv/arm/bad/none）；"
                                             "老固件无该字段或尚未同步时显示「—」。")
            self.env_engine_label.setObjectName("section")
            self.measure_menu = QtWidgets.QMenu(self)
            self.measure_menu.addAction("板端 FFT 摘要（独立采集）", lambda: self.board_measurement("FFT"))
            self.measure_button = QtWidgets.QPushButton("分析")
            self.measure_button.setMenu(self.measure_menu)
            if controllable:
                toolbar.addWidget(self.measure_button)
            else:
                self.measure_button.hide()
            toolbar.addStretch()
            self.save_screen_button = self.button("保存波形…", self.save_frame, toolbar)
            self.save_screen_button.setToolTip("保存 CSV 与窗口截图。Ctrl + Shift + S 仅导出波形图。")
            self.sidebar_button = self.button("参数", self.change_sidebar, toolbar)
            self.sidebar_button.setCheckable(True)
            self.focus_button = self.button("全屏", self.toggle_focus, toolbar)
            self.focus_button.setToolTip("F11 进入或退出全屏，Esc 返回")
            controls = QtWidgets.QFrame()
            controls.setObjectName("toolbar")
            controls.setLayout(toolbar)
            toolbar.setContentsMargins(9, 7, 9, 7)
            layout.addWidget(controls)
            self.splitter = QtWidgets.QSplitter(QtCore.Qt.Orientation.Horizontal)
            self.splitter.setChildrenCollapsible(False)
            self.splitter.setHandleWidth(8)
            graph_card, graphs = self.panel()
            self.wave = self.plot("waveform")
            self.wave.setAntialiasing(True)
            self.wave.getAxis("bottom").setTickSpacing(.0002, .00004)
            self.curve = self.wave.plot(pen=pg.mkPen(TRACE, width=1.7))
            self.wave_min = self.wave.plot(pen=pg.mkPen((17, 110, 165, 100), width=1))
            self.raw_pen = pg.mkPen(TRACE, width=1.6)
            self.env_pen = pg.mkPen((17, 110, 165, 100), width=1)
            self.local_band = self.wave.plot(pen=pg.mkPen((17, 110, 165, 85), width=1), connect="pairs")
            self.local_band.setZValue(-1)
            self.wave_fill = pg.FillBetweenItem(self.wave_min, self.curve, (42, 134, 186, 30))
            self.wave.addItem(self.wave_fill)
            self.trigger_line = pg.InfiniteLine(
                angle=0, movable=True, pen=pg.mkPen(TRIGGER, width=1.2, style=QtCore.Qt.PenStyle.DashLine),
                hoverPen=pg.mkPen(TRIGGER, width=2), label="T", labelOpts={"position": .97, "color": TRIGGER})
            self.trigger_line.sigPositionChangeFinished.connect(self.drag_level)
            self.wave.addItem(self.trigger_line, ignoreBounds=True)
            self.cursors = []
            for color in ("#a75366", "#7760b6"):
                line = pg.InfiniteLine(angle=90, movable=True, pen=pg.mkPen(color))
                line.sigPositionChanged.connect(self.cursor_reading)
                self.wave.addItem(line, ignoreBounds=True)
                line.hide()
                self.cursors.append(line)
            self.wave.setXRange(0, self.frame_timebase * DIVISIONS, padding=0)
            self.wave.setYRange(0, 4095, padding=0)
            self.init_view(graphs)
            self.spectrum = self.plot("spectrum", "幅度 (LSB)", "频率 (Hz)")
            self.fft_curve = self.spectrum.plot(pen=pg.mkPen("#7760b6", width=1.5))
            self.spectrum.hide()
            graphs.addWidget(self.spectrum, 2)
            self.raw_button = QtWidgets.QPushButton("切回原始采集并查看频谱")
            self.raw_button.clicked.connect(self.resume_raw)
            self.raw_button.hide()
            graphs.addWidget(self.raw_button)
            self.cursor_label = self.label("")
            self.cursor_label.hide()
            graphs.addWidget(self.cursor_label)
            self.splitter.addWidget(graph_card)
            panel, side = self.panel()
            self.side_scroll = QtWidgets.QScrollArea()
            self.side_scroll.setWidgetResizable(True)
            self.side_scroll.setMinimumWidth(286)
            self.side_scroll.setHorizontalScrollBarPolicy(QtCore.Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
            side.setContentsMargins(12, 10, 12, 10)
            self.side_scroll.setMaximumWidth(430)
            self.side_scroll.setWidget(panel)
            self.steppers = []
            side.addWidget(self.label("采集", "heading"))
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
            self.step_field(form, "时基", self.timebase)
            self.amplitude = self.combo([("自动", None)] + [(f"{v} LSB/格", v) for v in (5, 10, 25, 50, 100, 250, 500, 1000)])
            self.amplitude.currentIndexChanged.connect(self.reset_view)
            self.amplitude.setSizeAdjustPolicy(QtWidgets.QComboBox.SizeAdjustPolicy.AdjustToMinimumContentsLengthWithIcon)
            self.amplitude.setMinimumContentsLength(6)
            self.step_field(form, "垂直刻度", self.amplitude)
            form.addRow(self.label("触发", "heading"))
            self.trigger_mode = self.combo([("自动 · Auto", AUTO_MODE), ("正常 · Normal", 1),
                                            ("自由采集", 0)], AUTO_MODE)
            self.trigger_mode.currentIndexChanged.connect(self.apply_trigger)
            self.form_row(form, "触发模式", self.trigger_mode)
            self.trigger_mode.setToolTip("正常模式只更新触发帧。v1.18 自动触发和单次捕获要求板端包络。")
            if controllable:
                self.set_choice(self.trigger_mode, 0)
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
            self.threshold = QtWidgets.QDoubleSpinBox()
            self.threshold.setSuffix(" mV")
            self.threshold.setDecimals(3)
            self.threshold.setKeyboardTracking(False)
            self.threshold.setToolTip("输入电压后按当前通道校准值换算至最近的 ADC 码。")
            self.threshold.valueChanged.connect(self.set_threshold_voltage)
            self.form_row(form, "对应电压", self.threshold)
            self.threshold_row = form.labelForField(self.threshold)
            form.addRow(self.label("显示", "heading"))
            self.unit = self.combo([("电压 V（标称 0–1 V）", "V"), ("原始码 LSB", "LSB")],
                                   self.display_unit(args.ch))
            self.unit.currentIndexChanged.connect(self.apply_display_unit)
            self.unit.setSizeAdjustPolicy(QtWidgets.QComboBox.SizeAdjustPolicy.AdjustToMinimumContentsLengthWithIcon)
            self.unit.setMinimumContentsLength(10)
            self.form_row(form, "显示单位", self.unit)
            side.addLayout(form)
            self.unit_note = self.label("")
            self.unit_note.setWordWrap(True)
            side.addWidget(self.unit_note)
            side.addStretch()
            self.channel.currentIndexChanged.connect(self.apply_channel)
            self.live_summary = self.label("等待波形", "secondary")
            self.live_summary.setWordWrap(True)
            self.acquisition_summary = self.label("", "secondary")
            self.acquisition_summary.setWordWrap(True)
            side.addWidget(self.acquisition_summary)
            side.addWidget(self.live_summary)
            self.splitter.addWidget(self.side_scroll)
            self.splitter.setStretchFactor(0, 1)
            self.splitter.setStretchFactor(1, 0)
            self.splitter.splitterMoved.connect(
                lambda pos, index: self.settings.setValue("ui/width", self.side_scroll.width()))
            readings, readout = self.panel()
            readings.setObjectName("measurementPanel")
            heading = QtWidgets.QHBoxLayout()
            self.measure_source = self.label("测量", "badge")
            heading.addWidget(self.measure_source)
            self.scale_note = self.label("")
            heading.addWidget(self.scale_note)
            heading.addStretch()
            self.measurement_state = self.label("等待采集", "readoutNote")
            heading.addWidget(self.measurement_state)
            self.copy_button = self.button("复制读数", self.copy_readings, heading)
            self.copy_button.setObjectName("soft")
            self.copy_button.setEnabled(False)
            readout.addLayout(heading)
            row = QtWidgets.QHBoxLayout()
            self.readings = {}
            for name in ("频率", "峰峰值", "平均值", "RMS", "采样率"):
                if self.readings:
                    line = QtWidgets.QFrame()
                    line.setObjectName("divider")
                    line.setFixedWidth(1)
                    row.addWidget(line)
                group = QtWidgets.QVBoxLayout()
                group.setSpacing(1)
                group.setContentsMargins(8, 0, 0, 1)
                group.addWidget(self.label("交流 RMS" if name == "RMS" else name))
                value = self.label("—", "reading")
                value.setTextInteractionFlags(QtCore.Qt.TextInteractionFlag.TextSelectableByMouse)
                value.setToolTip("选中读数后可复制")
                group.addWidget(value)
                row.addLayout(group, 1)
                self.readings[name] = value
            readout.addLayout(row)
            layout.addWidget(self.splitter, 1)
            layout.addWidget(readings)
            self.pages.addTab(page, "示波器")

        def make_record_page(self):
            page = QtWidgets.QWidget()
            layout = QtWidgets.QVBoxLayout(page)
            layout.setContentsMargins(0, 7, 0, 0)
            layout.setSpacing(8)
            row = QtWidgets.QHBoxLayout()
            row.addWidget(self.label("记录深度", "section"))
            self.depth = self.combo([(f"{n:,} 点", n) for n in (2048, 3072, 8192, 32768, 65536, 131072)], 3072)
            self.depth.currentIndexChanged.connect(self.record_hint)
            row.addWidget(self.depth)
            self.deep_trigger_button = self.button("触发记录", lambda: self.capture_record(True), row, primary=True)
            self.deep_trigger_button.setToolTip("发 REC（非阻塞）武装板端触发记录；激活后保持连续预览，"
                                                "STAT 轮询到 done 后先 STOP 再读取记录数据。")
            self.deep_force_button = self.button("立即记录", lambda: self.capture_record(False), row)
            self.deep_force_button.setToolTip("不等硬件触发，武装后立即记录整段。")
            self.cancel_button = self.button("取消武装", self.cancel_arming, row)
            self.cancel_button.setToolTip("中止「已武装但还没 done」的触发记录（发 STOP）。"
                                          "已冻结（done）的记录不会被删除。")
            self.cancel_button.setEnabled(False)
            self.deep_continuous = QtWidgets.QCheckBox("连续触发记录")
            self.deep_continuous.setToolTip("一次记录完成后自动重新武装，适合观察稀疏事件。")
            row.addWidget(self.deep_continuous)
            row.addStretch()
            self.export_raw_button = self.button("导出原始记录（慢，约 23 s）", self.export_raw_record, row)
            self.export_raw_button.setToolTip("老 FMT 4 + CAP 流程：完整取回全部原始样点再保存（约 23 s）。")
            self.save_record_button = self.button("保存本次记录…", self.save_record, row)
            record_controls, control_layout = self.panel()
            control_layout.addLayout(row)
            layout.addWidget(record_controls)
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
            self.export_view_button = self.button("导出当前视口", self.export_view, trigger_row)
            self.export_view_button.setToolTip("把当前缩放区间内的样点（若已取回）与覆盖它的桶级包络另存。")
            trigger_row.addWidget(self.label("通道和采样率沿用示波器设置"), 1)
            control_layout.addLayout(trigger_row)
            self.record_voltage = self.label("")
            trigger_row.insertWidget(4, self.record_voltage)
            self.record_level.valueChanged.connect(self.update_record_voltage)
            self.record_info = self.label("")
            self.record_info.setWordWrap(True)
            layout.addWidget(self.record_info)
            self.progress = QtWidgets.QProgressBar()
            self.progress.hide()
            layout.addWidget(self.progress)
            overview_panel, overview_layout = self.panel()
            overview_layout.addWidget(self.label("全览   /   拖动选区查看原始样点", "section"))
            self.overview = self.plot("overview")
            self.overview_max = self.overview.plot(pen=pg.mkPen(TRACE, width=1))
            self.overview_min = self.overview.plot(pen=pg.mkPen(TRACE, width=1))
            self.overview.addItem(pg.FillBetweenItem(self.overview_min, self.overview_max, (42, 134, 186, 46)))
            self.region = pg.LinearRegionItem(brush=(152, 204, 255, 50), pen=pg.mkPen("#5a87ab"))
            self.region.sigRegionChanged.connect(self.region_changed)
            self.overview.addItem(self.region, ignoreBounds=True)
            self.region.hide()
            overview_layout.addWidget(self.overview, 1)
            self.overview.setMinimumHeight(96)
            layout.addWidget(overview_panel, 2)
            detail_panel, detail_layout = self.panel()
            detail_head = QtWidgets.QHBoxLayout()
            detail_head.addWidget(self.label("原始波形 · 样点级窗口", "section"))
            self.layer_label = self.label("桶级预览")
            self.layer_label.setWordWrap(True)
            detail_head.addWidget(self.layer_label, 1)
            self.center_button = self.button("定位触发点", self.center_trigger, detail_head)
            self.center_button.setEnabled(False)
            detail_layout.addLayout(detail_head)
            self.detail = self.plot("detail")
            # 双层渲染：底层桶级包络带（概览同一份 1,024 桶），上层是 DEEPWIN 取回的
            # 样点级折线。窗口没回来之前只显示包络带，不让用户把桶级当样点读。
            self.detail_band_min = self.detail.plot(pen=pg.mkPen("#527c84", width=1))
            self.detail_band_max = self.detail.plot(pen=pg.mkPen("#527c84", width=1))
            self.detail_fill = pg.FillBetweenItem(self.detail_band_min, self.detail_band_max,
                                                  (98, 220, 231, 40))
            self.detail.addItem(self.detail_fill)
            self.detail_curve = self.detail.plot(pen=pg.mkPen(TRACE, width=1.4))
            self.detail_curve.setDownsampling(auto=True, method="peak")
            self.detail_curve.setClipToView(True)
            self.record_markers = []
            for graph in (self.overview, self.detail):
                marker = pg.InfiniteLine(0, angle=90, pen=pg.mkPen(TRIGGER), label="触发  0 s",
                                         labelOpts={"position": .88, "color": "#904514", "fill": "#fff1df"})
                graph.addItem(marker, ignoreBounds=True)
                marker.hide()
                self.record_markers.append(marker)
            detail_layout.addWidget(self.detail, 1)
            layout.addWidget(detail_panel, 3)
            self.pages.addTab(page, "深记录")
            self.record_hint()

        def update_record_voltage(self, *_):
            gain, offset, unit = self.active_units(self.channel.currentData())
            self.record_voltage.setText(self.format_amplitude(self.record_level.value() * gain + offset, unit)
                                        if unit == "V" else "")

        def record_hint(self):
            if self.record is not None:
                # 记录已经画出来了：参数改动只对下一次采集生效 —— 说清楚，
                # 否则用户会以为"改了边沿/电平，图上怎么没变"。
                self.record_info.setToolTip("修改记录参数后，点「触发记录」或「立即记录」重新采集才会生效。")
                changed = (self.depth.currentData() != self.record.n
                           or self.record_edge.currentData() != self.record.settings.get("edge")
                           or self.record_level.value() != self.record.settings.get("level_code"))
                if changed:
                    self.notice.setText("记录参数已修改 · 重新采集后生效")
                return
            depth = self.depth.currentData()
            self.record_info.setToolTip("")
            self.record_info.setText(f"触发记录保留 {depth - RECORD_FRAME:,} 个触发前样点和 1,024 个触发后样点；"
                                     "记录视图先给 1,024 桶概览，拖动选区后再取回样点级窗口。")

        def toggle_diagnostics(self):
            self.diagnostics.setVisible(not self.diagnostics.isVisible())

        def change_source(self):
            args.change_source = True
            self.close()

        def update_controls(self, *_):
            idle = self.workflow is None and self.boot_future is None and not self.source_error
            can_control = idle and (sim or (controllable and self.board_ready))
            settings_enabled = can_control and not self.single_armed
            self.run_button.setText("取消单次" if self.single_armed else "暂停回放" if replay and self.running else "继续回放" if replay
                                    else "暂停显示" if read_only and self.running else "继续显示" if read_only
                                    else "停止" if self.running else "运行")
            self.run_button.setEnabled(can_control or (idle and (read_only or replay and not source.finished)))
            for widget in (self.channel, self.trigger_mode,
                           self.depth, self.record_edge, self.record_level,
                           self.deep_trigger_button, self.deep_force_button):
                widget.setEnabled(settings_enabled)
            self.frame_button.setEnabled(settings_enabled and (sim or self.live_measurements))
            self.raw_button.setEnabled(settings_enabled and not self.review)
            self.board_env.setEnabled(settings_enabled and controllable and not self.review
                                      and not self.board_spectrum)
            self.env_preview.setEnabled(not (self.frame and self.frame.get("is_env")))
            self.deep_continuous.setEnabled(can_control)
            self.cancel_button.setEnabled(self.record_armed)
            self.timebase.setEnabled(idle and not self.single_armed)
            self.edge.setEnabled(settings_enabled and bool(self.trigger_mode.currentData()))
            self.level.setEnabled(self.edge.isEnabled())
            self.threshold.setEnabled(self.edge.isEnabled() and not self.review)
            self.trigger_line.setMovable(self.level.isEnabled() and not self.review)
            self.trigger_line.setVisible(bool(self.trigger_mode.currentData()))
            self.sync_display.setEnabled(not self.review and not self.trigger_mode.currentData())
            self.save_screen_button.setEnabled(self.frame is not None)
            self.save_record_button.setEnabled(self.record is not None and idle)
            self.export_view_button.setEnabled(self.record is not None and idle)
            self.export_raw_button.setEnabled(self.record is not None and idle)
            self.probe_button.setEnabled(idle and controllable)
            self.command_text.setEnabled(idle and controllable and self.board_ready)
            self.measure_button.setEnabled(settings_enabled and controllable)
            self.update_acquisition_state()
            self.auto_button.setEnabled(not self.review and idle and not self.single_armed
                                        and (not controllable or self.live_measurements))
            self.unit.setEnabled(not self.review)
            self.calibrate_button.setEnabled(not self.review)
            self.calibrate_button.setToolTip("请先退出历史回放" if self.review else "校准当前所选通道")
            self.fft_button.setEnabled(True)
            if self.review:
                for widget in (self.run_button, self.frame_button, self.channel, self.timebase,
                               self.trigger_mode, self.edge, self.level, self.board_env,
                               self.measure_button):
                    widget.setEnabled(False)
                self.trigger_line.hide()
            self.refresh_steps()

        def update_acquisition_state(self):
            waiting = stopped = False
            if self.source_error:
                state = "连接中断"
            elif self.review and self.pages.currentIndex() == 0:
                state = "历史回放"
            elif self.single_armed:
                state, waiting = "单次 · 等待触发", True
            elif self.single_complete:
                state, stopped = "单次 · 已捕获", True
            elif not self.board_ready and controllable:
                state, stopped = "等待设备", True
            elif not self.running:
                state, stopped = "已停止", True
            elif not self.trigger_mode.currentData() or read_only or replay:
                state = "正在采集"
            elif self.trigger_activity == "triggered" and time.monotonic() - self.last_preview_at < .75:
                state = "已触发"
            elif self.trigger_activity == "free" and time.monotonic() - self.last_preview_at < .75:
                state = "自动 · 自由刷新"
            else:
                state, waiting = "等待触发", True
            if self.run_state.text() != state:
                self.run_state.setText(state)
                self.run_state.setProperty("error", bool(self.source_error))
                self.run_state.setProperty("waiting", waiting)
                self.run_state.setProperty("stopped", stopped)
                self.run_state.style().unpolish(self.run_state)
                self.run_state.style().polish(self.run_state)
                self.state_motion.setDuration(160 if self.motion_toggle.isChecked() else 0)
                self.state_motion.stop()
                self.state_motion.start()

        def preview_env_value(self):
            if not self.board_env.isChecked():
                return 0
            return 2 if self.live_measurements else 1

        def run_step(self):
            mode = self.trigger_mode.currentData()
            return Command(("PROD", AUTO_MODE if self.live_measurements and mode == AUTO_MODE
                            else 2 if mode else 1))

        # -- P1 包络预览 ------------------------------------------------------
        def update_env_engine(self):
            """刷新「包络预览」旁的引擎标签（不弹窗、不阻塞，只改文字/tooltip）。"""
            label = getattr(self, "env_engine_label", None)
            if label is None:
                return
            preview_on = self.board_env.isChecked()
            label.setText(env_engine_text(preview_on, self.envrv))
            if not preview_on:
                tip = "包络预览已关闭（ENV 0），包络引擎未启用。"
            elif self.envrv is None:
                if self.envrv_seen:
                    tip = "STAT 的 envrv 取值无法识别；显示「—」（原文保留在日志）。"
                else:
                    tip = "STAT 尚未报告 envrv（老固件没有该字段，或还没收到 STAT）；显示「—」。"
            else:
                tip = "包络引擎来源随测量帧更新。" if self.live_measurements else "包络引擎来源由 STAT 回报。"
            label.setToolTip(tip)

        def poll_env_engine(self, force=False):
            """发出即忘地查一次 STAT，让引擎标签跟上板子实际 envrv；带限流、不阻塞。

            用「发出即忘」而不是 yield Command：补查失败/丢包不影响预览，也绝不会把
            工作流卡在等待上；回包仍由 handle_event -> sync_settings 更新标签。
            """
            now = time.monotonic()
            if not force and now - self.env_poll_at < ENV_POLL_MIN_S:
                return False
            self.env_poll_at = now
            try:
                self.send("STAT")
            except (ValueError, OSError):
                return False
            return True

        def set_env_preview(self, enabled):
            """用 STAT 的 env= 回填勾选（不触发 toggled，避免回环发命令）。"""
            with QtCore.QSignalBlocker(self.board_env):
                self.board_env.setChecked(bool(enabled))
            self.update_env_engine()

        def env_preview_toggled(self, checked):
            self.update_env_engine()
            if self.record_state == "cancelled":
                self.record_state = ""
            if controllable and self.board_ready and self.workflow is None:
                self.start(self.env_workflow(checked), "切换包络预览")

        def env_workflow(self, enabled):
            resume = self.running
            yield self.stop_step()
            if not enabled and self.trigger_mode.currentData() == AUTO_MODE and self.live_measurements:
                self.set_choice(self.trigger_mode, 1)
            yield Command(("ENV", self.preview_env_value()))
            yield Command(("FMT", 2))
            if resume:
                if self.trigger_mode.currentData():
                    yield self.trigger_step()
                yield self.run_step()
            if enabled:
                # v1.16.0：ENV 1 后补查一次 STAT，让开关旁的引擎标签显示真实 envrv。
                # 发出即忘（poll_env_engine），补查失败也不阻塞/不打断预览切换。
                self.poll_env_engine(force=True)
            self.notice.setText("板端包络预览" if enabled
                                else "原始采集 · 读数和完整频谱由上位机计算")

        # -- P4 取消武装 -------------------------------------------------------
        def cancel_arming(self):
            """中止「已武装且未 done」的触发记录：发 STOP，界面回空闲。

            固件语义：STOP 只 ABORT 未 done 的武装，已冻结（done）的记录保留，
            所以取消不会毁掉上一条记录。连续触发记录一并关掉，否则会马上重新武装。
            """
            if not self.record_armed:
                return
            self.record_armed = False
            self.cancel_requested = True
            if self.deep_continuous.isChecked():
                self.deep_continuous.setChecked(False)
            self.notice.setText("正在取消武装 · 发送 STOP 中止未完成的记录")
            self.update_controls()

        def abort_armed_on_close(self):
            """关窗/切数据源时清理：只在 armed 且未 done 时发一次 STOP。"""
            if not self.record_armed:
                return
            self.record_armed = False
            self.cancel_requested = True
            self.deep_continuous.setChecked(False)
            try:
                # 工作流可能还停在 STAT 轮询上，不会再被 tick 推进，所以直接发。
                self.send("STOP")
            except (ValueError, OSError):
                pass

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
            self.action = title or "板端频谱"
            if title:
                self.notice.setText(title)
            self.advance()

        def advance(self):
            try:
                self.pending = next(self.workflow)
                step = self.pending
                if isinstance(step, Delay):
                    self.delay_until = time.monotonic() + max(0.0, step.seconds)
                    if step.status:
                        self.notice.setText(step.status)
                    self.update_controls()
                    return
                if step.status:
                    self.notice.setText(step.status)
                self.deadline = time.monotonic() + step.timeout
                if not self.send(*step.words):
                    self.fail("命令发送失败，请在设备诊断查看连接信息。")
            except StopIteration:
                self.workflow = self.pending = None
                self.recording = False
                self.cancel_requested = False
                self.progress.hide()
            except (ValueError, OSError) as exc:
                self.fail(str(exc))
            self.update_controls()

        def fail(self, detail):
            self.workflow = self.pending = None
            if self.single_armed:
                self.single_armed = self.running = False
            self.recording = False
            self.record_bytes = None
            self.record_armed = False
            self.cancel_requested = False
            self.progress.hide()
            if self.action == "正在读取设备状态":
                self.board_ready = False
                self.connection_label.setText("板卡未响应")
                if isinstance(transport, scope.MailboxTransport) and \
                        getattr(transport, "_addr_source", None) == "capture":
                    # 真板踩过：重下固件后 .data 里的邮箱地址会搬家，继续用旧抓包
                    # 就是往错误地址 mwr，板子一条命令都不回。这里把排查方向说清楚。
                    detail += ("（邮箱地址取自抓包文件；若板子重编/重下过固件，地址会变——"
                               "请在数据源中选择本次启动的抓包，或复位板子让界面从 banner 自动抓地址）")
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
            first_connect = not self.board_ready
            ver = Command(("VER",), reply="ver", timeout=55)
            yield ver
            self.version = ver.result
            self.live_measurements = self.version.get("live") == 1
            self.board_spectrum = self.live_measurements and self.version.get("spec") == 1
            if self.board_spectrum:
                self.board_env.setToolTip("板端回传包络和测量。打开频谱时也回传 ARM 计算的频谱。")
            version = fw_version(self.version.get("fw"))
            # 老固件（fw<1.15，没有 REC/DEEPWIN）直接走老 PRE+CAP 流程；连接时就判定，
            # 免得用户点「触发记录」才看到 404/501。
            self.record_legacy = bool(version) and version < (FW_REC_MAJOR, FW_REC_MINOR)
            pl = Command(("PLCHK",), reply="plchk")
            yield pl
            if pl.result.get("ok") != 1:
                raise ValueError("固件已响应，采集逻辑自检未通过。")
            yield Command(("STAT",), reply="stat")
            auto_item = self.trigger_mode.model().item(self.trigger_mode.findData(AUTO_MODE))
            auto_item.setEnabled(self.live_measurements)
            if first_connect:
                if self.live_measurements:
                    # A previous client may have left Auto or Single armed.
                    yield self.stop_step()
                    yield Command(("ENV", 2))
                    self.set_env_preview(True)
                    self.set_choice(self.trigger_mode, AUTO_MODE)
                else:
                    yield Command(("ENV", 0))
                    self.set_env_preview(False)
                    if self.trigger_mode.currentData() == AUTO_MODE:
                        self.set_choice(self.trigger_mode, 1)
            self.board_ready = True
            self.connection_label.setText(f"● 板卡在线   {self.version.get('fw', '')} / {self.version.get('bit', '')}")
            legacy = " · 该固件无 REC/DEEPWIN，记录走老 PRE+CAP 流程" if self.record_legacy else ""
            if not first_connect:
                self.notice.setText("板卡版本与状态已刷新")
            elif self.live_measurements:
                self.notice.setText("板卡就绪 · 选择运行、自动设置或单次捕获")
            else:
                self.notice.setText("板卡就绪 · 升级固件可启用实时板端测量、自动设置和单次捕获" + legacy)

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
                reading = (f"ARM 独立 FFT · {result.get('n', '—')} 点 · 主峰 {frequency}"
                           f" · 幅值 {result.get('mag', '—')} · THD {result.get('thd', '—')}%"
                           f" · 主峰功率比 {result.get('snr', '—')}‰")
            else:
                reading = (f"板端测量 · 频率 {frequency} · 峰峰值 {result.get('vpp', '—')} LSB"
                           f" · 平均值 {result.get('mean', '—')} LSB")
            if self.trigger_mode.currentData():
                yield self.trigger_step()
            if resume:
                if self.board_env.isChecked():
                    yield Command(("ENV", self.preview_env_value()))
                yield self.run_step()
            self.live_summary.setToolTip(reading)
            self.notice.setText(reading)

        def sync_settings(self, state):
            self.current_period = state.get("period", self.current_period)
            if isinstance(state.get("ns"), int):
                self.input_ns = state["ns"]
            self.set_choice(self.channel, state.get("ch"))
            channel = self.channel.currentData()
            self.set_choice(self.unit, self.display_unit(channel))
            self.update_unit_note(channel)
            self.refresh_calibration()
            trigger = state.get("trg")
            if trigger == 0 or (trigger == 1 and not self.trigger_mode.currentData()):
                self.set_choice(self.trigger_mode, trigger)
            self.set_choice(self.edge, state.get("edge"))
            if isinstance(state.get("lvl"), int):
                with QtCore.QSignalBlocker(self.level):
                    self.level.setValue(state["lvl"])
            if not controllable and isinstance(state.get("env"), int):
                self.set_env_preview(bool(state["env"]))
            # v1.16.0：STAT 的 envrv= 决定预览包络由谁算；老固件没有该字段 -> 清成 None
            # （显示「—」），别把上一条旧状态留着冒充当前状态。
            self.envrv_seen = "envrv" in state
            self.envrv = parse_envrv(state.get("envrv"))
            self.update_env_engine()
            if "rec" in state:
                parsed = parse_rec_state(state.get("rec"))
                if parsed is not None:
                    self.rec_stat = parsed
            self.update_trigger_line()
            self.update_controls()

        def handle_event(self, frame, event):
            if event["type"] == "spectrum":
                self.accept_spectrum(event["spectrum"])
                return
            if self.pending is not None and not isinstance(self.pending, Delay):
                if event.get("kind") == "err" and not self.pending.complete:
                    message = event.get("msg", "")
                    if (self.pending.words[0] == "REC" and self.pending.reply == "rec"
                            and event.get("code") in (404, 501)):
                        # 固件没有 DEEP_FEED 能力位（老位流）：REC 被拒。
                        # 记下错误让工作流自己转老 PRE+CAP 流程，不能当致命错误。
                        self.pending.error = event
                        self.pending.complete = True
                    else:
                        detail = "触发超时，请检查输入信号、边沿和电平。" if "deep_timeout" in message else event["raw"]
                        self.fail(detail)
                elif (frame is None or self.pending.words[0] != "CAP"
                      or self.pending.reply != "frame"
                      or (frame.get("is_env")
                          and (not self.live_measurements or frame.get("measurement")))):
                    self.pending.accept(frame, event)
            if frame is not None:
                if replay:
                    self.replay_frames.append(frame)
                measurement = frame.get("measurement")
                if measurement:
                    engine = measurement["engine"]
                    self.envrv = PREVIEW_ENGINES[engine] if engine < len(PREVIEW_ENGINES) else None
                    self.update_env_engine()
                if (not measurement and not replay and frame.get("is_env") and controllable and self.board_ready
                        and self.workflow is None and self.board_env.isChecked()
                        and self.envrv_seen
                        and time.monotonic() - self.env_poll_at >= ENV_POLL_MIN_S):
                    # v1.16.0：预览期间按限流周期补查 STAT。只在 envrv 还是 none 时查
                    # 会漏掉「首帧后已变成 rv」以及之后的 NS 变化（如 NS<128 -> arm）、
                    # 偶发 bad 后的恢复，标签会停在旧状态。老固件 envrv_seen=False
                    # （STAT 从未带该字段），不会产生额外 STAT 流量。
                    self.poll_env_engine()
                receiving = (self.pending is not None
                             and getattr(self.pending, "reply", "") in ("deep", "deep_env", "deepwin"))
                if not receiving or self.workflow is None:
                    if self.running:
                        if controllable and bool(frame.get("is_env")) != self.board_env.isChecked():
                            return
                        if self.live_measurements and frame.get("is_env") and not measurement:
                            return
                        fs = measurement["fs"] if measurement else (model.fs if model.fs > 0 else args.fs)
                        self.accept_preview(frame, fs)
                        self.last_preview_at = time.monotonic()
                        self.trigger_activity = "triggered" if frame.get("is_trigger") else "free"
                        if self.single_armed and frame.get("is_trigger"):
                            self.running = self.single_armed = False
                            self.spectrum_stream = False
                            self.single_complete = True
                            self.notice.setText("单次捕获完成 · 波形与测量值已冻结")
                            self.update_controls()
                        self.update_acquisition_state()
                return
            if event["type"] != "reply":
                return
            self.log.appendPlainText("← " + event["raw"])
            kind, fields = event["kind"], event["kv"]
            if kind == "stat":
                self.sync_settings(fields)
            if event.get("cmd") == "NS" and event.get("values"):
                try:
                    self.input_ns = int(event["values"][0])
                except (TypeError, ValueError):
                    self.input_ns = None
            # Recorded board replies cannot control the local file player.
            if controllable and event.get("cmd") == "STOP":
                self.running = self.spectrum_stream = False
            elif controllable and event.get("cmd") == "PROD":
                self.running = event["values"][:1] in (["1"], ["2"], ["3"], ["4"])
                self.trigger_activity = None
            if replay and kind in ("deep", "deep_env"):
                self.replay_record(kind, fields)

        def tick(self):
            tenths = int(self.elapsed()*10)
            if tenths != getattr(self, "_clock_tenths", None):
                self._clock_tenths = tenths
                self.clock_label.setText(("回放 " if replay else "运行 ") + f"{tenths/10:.1f} s")
            self.update_meter()
            self.update_acquisition_state()
            self.fade_trace()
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
            self.rx_bytes += len(data)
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
                if isinstance(self.pending, Delay):
                    if time.monotonic() >= getattr(self, "delay_until", 0.0):
                        self.advance()
                elif self.pending.complete:
                    self.advance()
                elif time.monotonic() > self.deadline:
                    self.fail("等待板卡回复超时。请检查连接和设备诊断。")
                elif self.pending.reply in ("deep", "deep_env", "deepwin"):
                    done = len(self.pending.received)
                    if done:
                        self.progress.setRange(0, self.pending.frames)
                        self.progress.setValue(done)
                        if self.pending.reply == "deep":
                            self.notice.setText(f"接收原始记录 · {done * RECORD_FRAME:,} 点")
                        elif self.pending.reply == "deepwin":
                            self.notice.setText(f"读取视口样点 · 已收 {done} 帧")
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
            if not self.closing and self.workflow is None:
                self.sync_spectrum_request()
            if self.closing and self.workflow is None:
                self.close()

        def stop_step(self):
            return Command(("STOP",), timeout=8)

        def apply_steps(self, steps, resume=False):
            yield self.stop_step()
            yield from steps
            if resume:
                yield self.run_step()
            self.notice.setText(self.run_status() if self.running else "设置已应用")

        def run_status(self):
            base = "等待触发" if self.trigger_mode.currentData() else "正在采集"
            if not self.board_env.isChecked():
                return base
            # v1.16.0：顺带体现预览包络的引擎来源（rv -> 软核；arm/bad -> ARM 回落）。
            return "%s · 包络预览 · %s" % (base, env_engine_short(self.envrv))

        def timing_steps(self):
            base = model.fclk / self.current_period if model.fclk else args.fs
            division = self.timebase.currentData()
            plan = self.auto_plan
            rate, points = plan[1:] if plan and plan[0] == division else sampling_plan(division, base)
            return [Command(("RATE", rate, self.current_period)), Command(("NS", points))]

        def trigger_step(self):
            return Command(("TRG", int(bool(self.trigger_mode.currentData())), self.edge.currentData()))

        def apply_channel(self, *_):
            channel = self.channel.currentData()
            self.set_choice(self.unit, self.display_unit(channel))
            self.refresh_calibration()
            self.update_unit_note(channel)
            if controllable and self.board_ready:
                self.start(self.apply_steps([Command(("CH", channel))], self.running),
                           "切换输入通道")
            self.update_trigger_line()

        def apply_display_unit(self, *_):
            channel = self.frame["ch"] if self.frame is not None and (replay or read_only) else self.channel.currentData()
            self.set_display_unit(channel, self.unit.currentData())

        def apply_timebase(self, *_):
            self.auto_plan = None
            self.frame_timebase = self.timebase.currentData()
            if controllable and self.board_ready:
                self.start(self.apply_steps(self.timing_steps(), self.running), "调整时基")
            self.draw_scope()

        def apply_trigger(self, *_):
            self.update_trigger_line()
            if controllable and self.board_ready:
                steps = [Command(("TRG", 0))]
                if self.live_measurements and self.trigger_mode.currentData() == AUTO_MODE:
                    self.set_env_preview(True)
                    steps.append(Command(("ENV", 2)))
                steps.append(self.trigger_step())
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
            if self.single_armed:
                if sim:
                    self.running = self.single_armed = False
                    self.update_controls()
                else:
                    self.start(self.stop_workflow(), "正在取消单次捕获")
                return
            self.single_complete = False
            if not self.running:
                self.start_clock()
            if self.record_state == "cancelled":
                self.record_state = ""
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
                self.start(self.scope_workflow(), "正在启动采集")

        def stop_workflow(self):
            yield self.stop_step()
            self.single_armed = self.single_complete = False
            self.notice.setText("已停止 · 保留当前波形")

        def capture_frame(self):
            self.single_complete = False
            if sim:
                if not self.trigger_mode.currentData():
                    self.set_choice(self.trigger_mode, AUTO_MODE)
                self.single_armed = self.running = True
                self.notice.setText("单次捕获 · 等待触发")
                self.update_controls()
            elif self.live_measurements:
                self.start(self.scope_workflow(single=True), "正在武装单次捕获")

        def scope_workflow(self, single=False):
            yield self.stop_step()
            if single and not self.trigger_mode.currentData():
                self.set_choice(self.trigger_mode, 1)
            if single and self.live_measurements:
                self.set_env_preview(True)
            yield Command(("CH", self.channel.currentData()))
            yield from self.timing_steps()
            yield Command(("ENV", self.preview_env_value()))
            yield Command(("FMT", 1))
            yield Command(("TRG", 0))
            if self.trigger_mode.currentData():
                yield Command(("LVL", self.level.value()))
                yield self.trigger_step()
            # Set the waiting state before sending PROD; its ACK and first
            # capture can arrive in the same serial read.
            self.single_armed = single
            yield Command(("PROD", SINGLE_MODE)) if single else self.run_step()
            if not self.single_complete:
                self.notice.setText("单次捕获 · 等待触发" if single else self.run_status())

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
            self.refresh_calibration()
            self.update_unit_note(channel)
            self.update_trigger_line()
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
                self.unit_note.setText("显示原始码 · 1 LSB = 1 码")
            elif calibrated:
                self.unit_note.setText(f"已校准 · {gain:.6g} V/码 · 零点 {zero:.5g} V")
            else:
                self.unit_note.setText(f"标称 0–1 V · 每码 {NOMINAL_V_PER_CODE * 1e6:.2f} µV")
            self.unit_note.setToolTip("可在电压校准中填入实测增益与零点。波形 CSV 始终保留原始码。")

        def calibrate(self):
            channel = self.cal_channel.currentData()
            prefix = f"calibration/{channel}"
            calibrated = self.settings.value(prefix + "/enabled", False, bool)
            gain = self.settings.value(prefix + "/gain", NOMINAL_V_PER_CODE, float)
            zero = self.settings.value(prefix + "/zero", 0., float)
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
            gain_box.setValue(gain)
            layout.addRow("增益（V/码）", gain_box)
            zero_box = QtWidgets.QDoubleSpinBox()
            zero_box.setDecimals(6)
            zero_box.setRange(-100, 100)
            zero_box.setValue(zero)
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
                if channel == self.channel.currentData():
                    self.set_choice(self.unit, "V")
                    self.set_display_unit(channel, "V")
                else:
                    self.refresh_calibration()
                    self.draw_scope()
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

        def set_threshold_voltage(self, mv):
            gain, zero, unit = self.active_units(self.channel.currentData())
            if unit == "V" and self.level.isEnabled():
                self.level.setValue(round((mv / 1000 - zero) / gain))
                self.update_trigger_line()

        def update_trigger_line(self):
            gain, zero, unit = self.active_units(self.channel.currentData())
            self.update_record_voltage()
            self.threshold.setVisible(unit == "V")
            self.threshold_row.setVisible(unit == "V")
            if unit == "V":
                with QtCore.QSignalBlocker(self.threshold):
                    self.threshold.setRange(zero * 1000, (zero + 4095 * gain) * 1000)
                    self.threshold.setSingleStep(max(.001, gain * 1000))
                    self.threshold.setValue((self.level.value() * gain + zero) * 1000)
            self.trigger_line.setBounds(sorted((zero, 4095 * gain + zero)))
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
            division = self.review[self.timeline.value()][2] if self.review else self.frame_timebase
            if self.frame:
                key = (self.frame["ch"], self.frame_fs, bool(self.frame.get("is_env")),
                       division, self.active_units(self.frame["ch"]),
                       self.review[self.timeline.value()][5] if self.review else None)
                if self.view_key != key:
                    self.manual_view = False
                    self.update_view_note()
                    self.view_key = key
            if division is None:
                division = (self.frame["ns"] - 1) / (self.frame_fs * DIVISIONS) if self.frame else .0002
            if division > 0 and not self.manual_view and not self.review:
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
            measurement = frame.get("measurement")
            hz, edge = (periodic_alignment(values, fs)
                        if not envelope else (0.0, None))
            sync = not self.review and self.sync_display.isChecked() and not self.trigger_mode.currentData() and not envelope
            self.display_origin = edge if sync and edge is not None else 0.0
            previous_offset = self.time_offset
            timed = self.history_axis(frame, gain, zero)
            if self.cursor_button.isChecked() and self.time_offset != previous_offset:
                for line in self.cursors:
                    line.setValue(line.value() + self.time_offset - previous_offset)
            axis = self.wave.getAxis("bottom")
            axis.enableAutoSIPrefix(True)
            if timed:
                axis_name = "拼接时间（省略帧间空白）" if self.browse_mode.currentData() else "接收时间"
                self.wave.setLabel("bottom", axis_name, units="s")
                axis.setTickSpacing()
                if not self.manual_view:
                    span = max(1, len(values) // (2 if envelope else 1) - 1) * self.x_step
                    self.wave.setXRange(*self.history_range(span), padding=.015)
            if envelope:
                step = self.x_step
                if not timed:
                    if measurement:
                        self.wave.setLabel("bottom", "时间", units="s")
                        step = protocol.preview_buckets(measurement["input_ns"])[0] / fs
                    else:
                        self.wave.setLabel("bottom", "包络桶", units="")
                        axis.enableAutoSIPrefix(False)
                        self.wave.getAxis("bottom").setTickSpacing()
                x = self.time_offset + np.arange(len(values) // 2) * step
                if not timed and not self.manual_view and not measurement:
                    self.wave.setXRange(0, max(1, len(x) - 1), padding=0)
                self.wave_min.setData(x, calibrated[::2])
                self.curve.setData(x, calibrated[1::2])
            else:
                if not timed:
                    self.wave.setLabel("bottom", "时间", units="s")
                self.wave_min.setData([], [])
                self.curve.setData(self.time_offset + (np.arange(len(values)) - self.display_origin) / fs, calibrated)
            self.wave_fill.setVisible(bool(envelope))
            self.curve.setPen(self.env_pen if envelope else self.raw_pen)
            self.env_preview.setEnabled(not envelope)
            local = self.env_preview.isChecked() and not envelope and len(values) >= 2
            self.local_band.setVisible(local)
            if local:
                # A vertical stroke per bucket keeps both extrema, without two
                # parallel sloping outlines or any invented sample ordering.
                width, count = protocol.preview_buckets(len(values))
                starts = np.arange(count) * width
                ends = np.r_[starts[1:], len(values)]
                centers = self.time_offset + ((starts + ends - 1) / 2 - self.display_origin) / fs
                bounds = np.column_stack((np.minimum.reduceat(calibrated, starts),
                                          np.maximum.reduceat(calibrated, starts)))
                self.local_band.setData(np.repeat(centers, 2), bounds.ravel(), connect="pairs")
            if not self.manual_view:
                self.fit_amplitude(self.wave, calibrated, self.amplitude.currentData(), gain)
            self.add_trace(values, gain, zero, envelope)
            if getattr(self, "paint_frame", None) is not frame:
                self.paint_frame = frame
                self.paint_pending = True
            if measurement:
                hz = measurement["f_mhz"] / 1000
                self.readings["频率"].setText(scope.fmt_si(hz) if hz else "—")
                self.readings["平均值"].setText(self.format_amplitude(measurement["mean_q4"] / 16 * gain + zero, unit))
                self.readings["RMS"].setText(self.format_amplitude(measurement["rms_q4"] / 16 * abs(gain), unit))
                vpp = (measurement["max"] - measurement["min"]) * abs(gain)
                clipped = measurement["min"] == 0 or measurement["max"] == 4095
                detail = " · 触及输入量程边界" if clipped else " · 频率不可用" if not hz else ""
                self.measurement_state.setText(f"帧 {frame['seq']} · {measurement['input_ns']} 点{detail}")
                fs_note = "" if measurement["measured_fs"] or sim else "（标称）"
            elif sim or replay or not envelope:
                self.readings["频率"].setText(scope.fmt_si(hz) if hz else "—")
                self.readings["平均值"].setText("—" if envelope else self.format_amplitude(np.mean(calibrated), unit))
                rms = None if envelope else float(np.std(calibrated))
                self.readings["RMS"].setText("—" if rms is None else self.format_amplitude(rms, unit))
                vpp = np.ptp(calibrated)
                fs_note = "（标称）" if not sim and model.fs_source == "nominal" else ""
                self.measurement_state.setText(f"帧 {frame['seq']} · {len(values)} 点" if not envelope else "仅有包络极值")
            else:
                for name in ("频率", "平均值", "RMS"):
                    self.readings[name].setText("—")
                vpp = None
                fs_note = "（名义）" if model.fs_source == "nominal" else ""
                self.measurement_state.setText("固件未提供同帧板端读数")
            self.readings["峰峰值"].setText("—" if vpp is None else self.format_amplitude(vpp, unit))
            source_label = ("模拟测量" if sim else "文件回放" if replay else
                            "板端测量" if measurement else "板端包络" if envelope else "上位机测量")
            self.measure_source.setText(("历史 · " if self.review else "") + source_label)
            calibrated_unit = self.units(frame["ch"])[3]
            scale = "原始码" if unit == "LSB" else "已校准" if calibrated_unit else "标称换算 · 未校准"
            self.scale_note.setText(f"  CH {frame['ch']}   ·   {scale}")
            if not envelope:
                clipped = min(values) == 0 or max(values) == 4095
                if clipped:
                    self.measurement_state.setText(self.measurement_state.text() + " · 触及输入量程边界")
            warning = bool((measurement or not envelope) and (clipped or not hz))
            if self.measurement_state.property("warning") != warning:
                self.measurement_state.setProperty("warning", warning)
                self.measurement_state.style().unpolish(self.measurement_state)
                self.measurement_state.style().polish(self.measurement_state)
            self.readings["采样率"].setText(scope.fmt_si(fs, "Sa/s") + fs_note)
            points = f"{len(values) // 2} 桶包络" if envelope else f"{len(values):,} 点"
            sync_text = ("\n显示同步 · 已对齐" if edge is not None else "\n显示同步 · 暂无稳定边沿") if sync else ""
            env_text = ("\n板端包络 · 仅极值" if envelope else
                        f"\n本地包络 · {count} 桶" if local else " · 原始样点")
            self.live_summary.setText(("历史 · " if self.review else "") + f"CH {frame['ch']} · {points}" + sync_text + env_text
                                      + (" · 已触发" if frame.get("is_trigger") else ""))
            if measurement or not envelope:
                points_in_frame = measurement["input_ns"] if measurement else len(values)
                span = (points_in_frame - 1) / fs
                span_text = f"{span * 1e3:.3g} ms" if span < 1 else f"{span:.3g} s"
                self.acquisition_summary.setText(f"采集窗口 {span_text}")
            else:
                self.acquisition_summary.clear()
            if not measurement and not self.review and read_only and self.running:
                self.notice.setText("正在显示板卡波形")
            self.cursor_reading()
            if self.fft_button.isChecked():
                self.draw_fft()
            self.copy_button.setEnabled(True)
            self.save_screen_button.setEnabled(True)

        def autoscale(self):
            if controllable:
                self.start(self.autoset_workflow(), "正在自动设置 · 探测信号")
                return
            self.manual_view = False
            self.set_choice(self.amplitude, None)
            if self.frame and (not self.frame.get("is_env") or self.frame.get("measurement")):
                values = self.frame["values"]
                measured = self.frame.get("measurement")
                hz = measured["f_mhz"] / 1000 if measured else estimate_frequency(values, self.frame_fs)
                span = ((measured["input_ns"] if measured else len(values)) - 1) / self.frame_fs
                target = min(span, 2.5 / hz) if hz else span
                chosen = next((t for t in TIMEBASES if t * DIVISIONS >= target), TIMEBASES[-1])
                self.set_choice(self.timebase, chosen)
                self.frame_timebase = chosen
                if sim:
                    self.demo_frame(force=True)
            self.draw_scope()

        def autoset_workflow(self):
            yield self.stop_step()
            self.single_complete = False
            channel = self.channel.currentData()
            yield Command(("CH", channel))
            yield Command(("TRG", 0))
            yield Command(("FMT", 1))
            self.set_env_preview(True)
            yield Command(("ENV", 2))
            yield Command(("NS", 1024))
            signal = None
            for rate in AUTO_SCAN_RATES:
                yield Command(("RATE", rate, self.current_period))
                for _ in range(2):
                    scan = Command(("CAP",), reply="frame", frames=1, timeout=8)
                    yield scan
                    frame = scan.received[0]
                    result = frame.get("measurement")
                    if result is None:
                        raise ValueError("自动设置需要板端测量帧。")
                    if signal and signal["f_mhz"] and result["f_mhz"]:
                        if abs(signal["f_mhz"] - result["f_mhz"]) <= result["f_mhz"] * .12:
                            break
                    signal = result
                else:
                    signal = None
                    continue
                signal = result
                base_rate = signal["fs"] * rate
                break
            self.manual_view = False
            if signal is not None:
                scale = (signal["max"] - signal["min"]) * 1.2 / 8
                options = [self.amplitude.itemData(i) for i in range(1, self.amplitude.count())]
                self.set_choice(self.amplitude, next((v for v in options if v >= scale), options[-1]))
                plan = auto_acquisition(signal["f_mhz"] / 1000, base_rate)
                self.auto_plan = plan
                self.set_choice(self.timebase, plan[0])
                self.frame_timebase = plan[0]
                level = (signal["min"] + signal["max"]) // 2
                with QtCore.QSignalBlocker(self.level):
                    self.level.setValue(level)
                self.set_choice(self.edge, "R")
                self.set_choice(self.trigger_mode, AUTO_MODE)
                yield from self.timing_steps()
                yield Command(("LVL", level))
                yield self.trigger_step()
                self.update_trigger_line()
                yield self.run_step()
                self.notice.setText("自动设置完成 · 依据板端频率设置时基和边沿触发")
            else:
                self.set_choice(self.amplitude, None)
                self.set_choice(self.trigger_mode, 0)
                self.update_trigger_line()
                yield from self.timing_steps()
                yield self.run_step()
                self.notice.setText("自动设置完成 · 未检测到稳定周期，保持自由采集")

        def toggle_cursors(self, enabled):
            limits = self.wave.getViewBox().viewRange()[0]
            if self.review and self.review[self.timeline.value()][5] is not None:
                n = len(self.frame["values"]) // (2 if self.frame.get("is_env") else 1)
                limits = (self.time_offset, self.time_offset + (n - 1) * self.x_step)
            for cursor, part in zip(self.cursors, (.3, .7)):
                if enabled:
                    cursor.setValue(limits[0] + part * (limits[1] - limits[0]))
                cursor.setVisible(enabled)
            self.cursor_label.setVisible(enabled)
            self.cursor_reading()

        def cursor_reading(self, *_):
            if not self.cursor_button.isChecked() or not self.frame:
                return
            if self.review and self.review[self.timeline.value()][5] is not None:
                count = len(self.frame["values"]) // (2 if self.frame.get("is_env") else 1)
                if any(not self.time_offset <= c.value() <= self.time_offset + (count - 1) * self.x_step
                       for c in self.cursors):
                    self.cursor_label.setText("请将两个游标移到蓝色选中帧内")
                    return
            if self.frame.get("is_env"):
                if self.frame.get("measurement"):
                    dt = abs(self.cursors[1].value() - self.cursors[0].value())
                    self.cursor_label.setText("Δt " + scope.fmt_si(dt, "s") + " · 包络视图")
                else:
                    self.cursor_label.setText("当前包络缺少采集窗口信息")
                return
            values = self.frame["values"]
            a, b = [min(len(values) - 1, max(0, round((cursor.value() - self.time_offset) * self.frame_fs + self.display_origin)))
                    for cursor in self.cursors]
            gain, _, unit = self.active_units(self.frame["ch"])
            delta = self.format_amplitude((values[b] - values[a]) * gain, unit)
            def at(i):
                offset = (i - self.display_origin) / self.frame_fs
                return f"{self.time_offset + offset:.6f} s" if self.review else f"{offset*1000:.3f} ms"
            self.cursor_label.setText(f"A  {at(a)}      B  {at(b)}"
                                      f"      Δt  {abs(b - a) / self.frame_fs * 1e6:.1f} µs"
                                      f"      Δ幅度  {delta}")

        def resume_raw(self):
            if self.board_spectrum or self.review or self.workflow or self.single_armed or not controllable:
                return
            self.set_env_preview(False)
            if self.trigger_mode.currentData() == AUTO_MODE:
                self.set_choice(self.trigger_mode, 1)
            self.single_complete = False
            self.start_clock()
            self.start(self.scope_workflow(), "恢复原始采集")

        def toggle_fft(self, enabled):
            self.spectrum.setVisible(enabled)
            if not enabled:
                self.raw_button.hide()
            if enabled:
                self.spectrum_snapshot = None
                self.draw_fft()

        def sync_spectrum_request(self):
            if not (controllable and self.board_ready and self.board_spectrum):
                return
            visible = self.fft_button.isChecked() and self.pages.currentIndex() == 0 and not self.review
            stream = visible and self.running and not self.single_armed and self.board_env.isChecked()
            if stream != self.spectrum_stream:
                self.spectrum_stream = stream
                self.start(self.spectrum_workflow(("FFT", "STREAM", int(stream))), None)
            elif visible and not self.running and self.frame and self.frame.get("measurement"):
                key = self.frame["seq"], self.frame["ch"]
                if not self.frame.get("spectrum") and self.spectrum_snapshot != key:
                    self.spectrum_snapshot = key
                    self.start(self.spectrum_workflow(("FFT", "SNAP", key[0])), None)

        def spectrum_workflow(self, words):
            command = Command(words)
            yield command
            if words[1] == "SNAP" and self.fft_button.isChecked():
                self.draw_fft()

        def accept_spectrum(self, spectrum):
            for frame, *_ in reversed(self.history):
                if (frame["seq"], frame["ch"]) != (spectrum["seq"], spectrum["ch"]):
                    continue
                measurement = frame.get("measurement")
                if (measurement and measurement["input_ns"] == spectrum["input_ns"]
                        and measurement["fs"] == spectrum["fs"]):
                    frame["spectrum"] = spectrum
                    self.spectrum_frame = frame
                    if self.fft_button.isChecked():
                        self.draw_fft()
                break

        def draw_fft(self):
            frame = self.frame
            if self.board_spectrum or (frame and frame.get("spectrum")):
                self.raw_button.hide()
                measured_frame = frame
                spectrum = frame.get("spectrum") if frame else None
                if (not spectrum and self.running and not self.review and frame
                        and self.spectrum_frame and self.spectrum_frame["ch"] == frame["ch"]
                        and self.spectrum_frame["input_ns"] == frame.get("input_ns")):
                    measured_frame = self.spectrum_frame
                    spectrum = measured_frame["spectrum"]
                if not spectrum:
                    self.fft_curve.setData([], [])
                    waiting = (self.running or not frame or
                               self.spectrum_snapshot != (frame["seq"], frame["ch"])) and not self.review
                    self.spectrum.setTitle("等待板端频谱" if waiting else "此帧没有板端频谱", color="#596e81", size="10pt")
                    return
                spacing = spectrum["fs"] / spectrum["fft_n"]
                amps = np.asarray(spectrum["amplitudes_q3"], dtype=float) / 8
                gain, _, unit = self.active_units(measured_frame["ch"])
                self.set_amplitude_label(self.spectrum, unit)
                peak = spectrum["peak_bin"]
                detail = ("主峰频点 " + scope.fmt_si(peak * spacing)) if peak else "无交流分量"
                label = f"板端 FFT · 帧 {spectrum['seq']} · {detail} · 频点间距 {scope.fmt_si(spacing)}"
                self.spectrum.setTitle(label, color="#34485a", size="10pt")
                self.spectrum.setToolTip("ARM 对该帧完整样点去均值、加 Hann 窗并计算单边峰值幅度。标题显示频谱来源帧序号。")
                self.fft_curve.setData(np.arange(len(amps)) * spacing, amps * gain)
                return

            self.raw_button.setVisible(bool(controllable and not self.review and self.frame
                                            and self.frame.get("is_env")))
            if self.frame is None or self.frame.get("is_env") or len(self.frame["values"]) < 8:
                self.fft_curve.setData([], [])
                hint = ("仅有桶极值 · 完整频谱需要重新采集原始样点" if controllable and not self.review and self.frame and self.frame.get("is_env")
                        else "此帧只有包络极值，无法恢复频谱" if self.frame and self.frame.get("is_env")
                        else "等待至少 8 个原始采样点")
                self.spectrum.setTitle(hint, color="#596e81", size="10pt")
                return
            freqs, amps = scope.fft_spectrum(self.frame["values"], self.frame_fs)
            gain, _, unit = self.active_units(self.frame["ch"])
            self.set_amplitude_label(self.spectrum, unit)
            peak = spectral_peak(freqs, amps)
            text = "主峰约 " + scope.fmt_si(peak) if peak else "无交流分量"
            self.spectrum.setTitle(f"同帧 FFT   ·   {text}   ·   频点间距 {scope.fmt_si(freqs[1])}",
                                   color="#34485a", size="10pt")
            self.fft_curve.setData(freqs, amps * gain)
            self.spectrum.setToolTip("原始样点去均值，加 Hann 窗。内部峰使用三点插值估计。增加采样时长可减小频点间距。")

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
            triggered = bool(self.trigger_mode.currentData()) and not force
            start = self.demo_position
            if triggered:
                start = self.demo_crossing(self.level.value(), self.edge.currentData(), rate)
                if start is None:
                    if self.single_armed or self.trigger_mode.currentData() == 1:
                        self.notice.setText("等待触发")
                        return
                    triggered = False
                    start = self.demo_position
            values = [source._sample(start + i * rate) for i in range(points)]
            self.demo_position += points * rate + 1
            demo_fs = args.fs // rate
            # Keep raw samples for history, FFT and CSV even with a local envelope.
            frame = {"values": values, "is_trigger": triggered, "ch": self.channel.currentData(),
                     "ns": len(values), "seq": source.seq, "is_env": False, "measurement": None}
            source.seq += 1
            frame["input_ns"] = len(values)
            self.accept_preview(frame, demo_fs)
            self.last_preview_at = time.monotonic()
            self.trigger_activity = "triggered" if triggered else "free"
            if self.single_armed and triggered:
                self.running = self.single_armed = False
                self.single_complete = True
                self.notice.setText("单次捕获完成 · 波形已冻结")
                self.update_controls()
            if not self.review:
                self.draw_scope()

        def capture_record(self, trigger):
            self.start_clock()
            if sim:
                self.demo_record(trigger)
                return
            if self.record_legacy:
                self.start(self.legacy_record_workflow(trigger), "深记录采集（老固件流程）")
            else:
                self.start(self.rec_workflow(trigger), "触发记录" if trigger else "立即记录")

        def record_settings(self, trigger):
            channel = self.channel.currentData()
            gain, zero, unit, calibrated = self.units(channel)
            return {"source": "simulation" if sim else "board", "firmware": dict(self.version),
                    "capture_mode": "triggered" if trigger else "forced",
                    "edge": self.record_edge.currentData(), "level_code": self.record_level.value(),
                    "captured_at": scope.iso_now(), "calibration": (gain, zero, unit),
                    "display": {"unit": unit, "volts_per_code": gain, "zero_volts": zero,
                                "calibrated": calibrated}}

        # -- v1.15.0 触发前后回看：REC 武装 → STAT 轮询 → STOP → 包络 → DEEPWIN --
        def rec_status_text(self, rec):
            if rec.get("done"):
                return "触发完成 · 正在冻结记录"
            if rec.get("early"):
                return "触发早于预热完成 · pre 段可能含旧数据（可重新武装）"
            if rec.get("warm"):
                return "已武装 · 预热中（保持连续预览）"
            if rec.get("armed"):
                return "已武装 · 等待触发（保持连续预览）"
            return "已武装"

        def rec_workflow(self, trigger):
            count = self.depth.currentData() // RECORD_FRAME
            pre = count - 1
            self.rec_trigger = trigger
            self.recording = True
            self.record_state = "arming"
            self.record_armed = False
            self.rec_stat = None
            self.progress.show()
            self.progress.setRange(0, 0)
            self.notice.setText("触发记录 · 正在配置")
            yield self.stop_step()
            yield Command(("CH", self.channel.currentData()))
            yield from self.timing_steps()
            fs = model.fs if model.fs > 0 else args.fs
            yield Command(("TRG", 0))
            yield Command(("ENV", 0))
            yield Command(("FMT", 2))
            if trigger:
                yield Command(("LVL", self.record_level.value()))
                yield Command(("TRG", 1, self.record_edge.currentData()))
            words = ("REC", pre) + (("t",) if trigger else ())
            reply = Command(words, reply="rec", timeout=10,
                            status="正在武装触发记录（REC 非阻塞）")
            arm_request = self.elapsed()
            previous_query = arm_request
            yield reply
            if reply.error is not None:
                # 老位流没有 DEEP_FEED 能力位：REC 回 404/501。自动转老 PRE+CAP，
                # 并将 record_legacy 置位，后续记录不再尝试 REC。
                self.record_legacy = True
                self.recording = False
                self.progress.hide()
                self.notice.setText("固件不支持 REC（%s %s）· 自动改用老 PRE+CAP 记录流程"
                                    % (reply.error.get("code"), reply.error.get("msg", "")))
                yield from self.legacy_record_workflow(trigger)
                return
            if reply.result.get("armed") not in (1, True):
                raise ValueError("板卡未确认触发记录武装（REC 回复缺少 armed=1）")
            self.record_armed = True
            self.record_arm_count += 1
            self.record_state = "warm"
            # 记录期间保持连续预览（ENV 1：包络预览，约 22 fps）。
            yield Command(("ENV", self.preview_env_value()))
            yield Command(("FMT", 2))
            yield Command(("PROD", 1))
            self.notice.setText("已武装 · 预热中（保持连续预览，STAT 每 200 ms 轮询）")
            polls = 0
            cancelled = False
            while True:
                stat = Command(("STAT",), reply="stat", timeout=3)
                query = self.elapsed()
                yield stat
                observed = self.elapsed()
                if self.cancel_requested:
                    cancelled = True
                    break
                polls += 1
                rec = parse_rec_state(stat.result.get("rec"))
                if rec:
                    self.record_state = "done" if rec.get("done") else "waiting"
                    if rec.get("done"):
                        self.record_early = bool(rec.get("early"))
                        self.record_armed = False
                        break
                    previous_query = query
                    self.notice.setText(self.rec_status_text(rec))
                if polls > STAT_POLL_LIMIT:
                    raise ValueError("触发记录等待超时（STAT 未报 done）")
                yield Delay(STAT_POLL_S)
                if self.cancel_requested:
                    cancelled = True
                    break
            if cancelled:
                # 取消武装：只发 STOP 中止未 done 的武装（固件保留已冻结记录），
                # 然后恢复连续预览并回到空闲态；不取包络、不重武装。
                self.cancel_requested = False
                self.record_armed = False
                self.recording = False
                self.record_state = "cancelled"
                self.progress.hide()
                yield self.stop_step()
                yield Command(("FMT", 2))
                if self.board_env.isChecked():
                    yield Command(("ENV", self.preview_env_value()))
                if self.trigger_mode.currentData():
                    yield self.trigger_step()
                yield self.run_step()
                self.notice.setText("已取消武装 · 未完成的记录已中止（已冻结记录保留）")
                return
            # done 之后必须先 STOP 再取数：STOP 不会毁掉已冻结记录，但会中止
            # 还没 done 的武装，并停掉 PROD 预览帧，避免和 CAP/DEEPWIN 帧交错。
            yield self.stop_step()
            self.record_state = "frozen"
            self.notice.setText("触发完成 · 正在读取整段包络（1,024 桶）")
            self.progress.setRange(0, 0)
            yield Command(("FMT", 6))
            env = Command(("CAP",), reply="deep_env", frames=2, timeout=12,
                          status="正在读取整段包络")
            yield env
            frozen_n = env.result.get("n")
            if not isinstance(frozen_n, int) or frozen_n < 2 * RECORD_FRAME:
                raise ValueError("冻结记录的包络收尾信息无效")
            captured = DeepRecord.from_envelope(
                env.received, env.result, fs, self.channel.currentData(),
                frozen_n - RECORD_FRAME if trigger else None,
                early=self.record_early)
            captured.settings = self.record_settings(trigger)
            captured.settings.update(record_early=self.record_early)
            if trigger:
                # The status reports completion, not the edge. Bound it using
                # successive request/reply times before transferring the envelope.
                post = RECORD_FRAME / fs
                lo = max(arm_request, previous_query - post)
                hi = max(lo, observed - post)
                captured.settings.update(trigger_run_s=(lo+hi)/2, trigger_window_s=[lo, hi],
                                         trigger_clock="host_poll", done_seen_s=observed)
            captured.rec_ms = 0
            captured.trig_ptr = (self.rec_stat or {}).get("trig") or 0
            self.record = captured
            self.draw_record()
            self.progress.hide()
            # 恢复连续预览（ENV 1 + PROD），记录页保持独立于示波器页。
            yield Command(("FMT", 2))
            if self.board_env.isChecked():
                yield Command(("ENV", self.preview_env_value()))
            yield Command(("LVL", self.level.value()))
            yield self.trigger_step()
            yield self.run_step()
            self.recording = False
            self.record_state = "done"
            early = " · 早于预热完成（pre 段可能含旧数据，可重新武装）" if captured.early else ""
            self.notice.setText(f"记录完成 · {captured.n:,} 点 · 1,024 桶包络{early}")
            self.after_record()

        def after_record(self):
            if self.deep_continuous.isChecked() and not self.closing:
                self.window_timer.stop()
                self.record_state = "rearming"
                QtCore.QTimer.singleShot(400, self.rearm_record)
            else:
                self.window_timer.start(30)

        def rearm_record(self):
            if self.closed or self.closing or not self.deep_continuous.isChecked():
                return
            # 上一条记录/窗口取数还没结束就等下一拍，避免叠加两次武装。
            if self.workflow is not None or self.recording or self.record_armed:
                QtCore.QTimer.singleShot(200, self.rearm_record)
                return
            self.capture_record(self.rec_trigger)

        def legacy_record_workflow(self, trigger):
            self.start_clock()
            count = self.depth.currentData() // RECORD_FRAME
            self.recording = True
            self.rec_trigger = trigger
            self.progress.show()
            self.progress.setRange(0, 0)
            self.notice.setText("正在配置深记录（老 PRE+CAP 流程）")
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
            requested = self.elapsed()
            yield raw
            received = self.elapsed()
            if raw.result.get("mode") != ("t" if trigger else "f") or raw.result.get("frames") != count:
                raise ValueError("板卡返回的记录模式或点数与本次设置不一致")
            captured = DeepRecord.read(raw.received, raw.result, fs)
            captured.settings = self.record_settings(trigger)
            if trigger:
                captured.settings.update(trigger_window_s=[requested, received], trigger_clock="legacy_cap")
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
            self.recording = False
            self.record_state = "done"
            self.notice.setText("记录完成（老 PRE+CAP 流程）· 1,024 / 1,024 桶与原始样点一致")

        def raw_export_workflow(self, trigger, folder):
            yield from self.legacy_record_workflow(trigger)
            record = self.record
            if record is None:
                return
            record.write(folder)
            self.screenshot(folder / "waveform.png")
            self.notice.setText(f"原始记录已导出（慢通道，约 23 s）· {folder}")

        # -- 视口取窗（DEEPWIN）------------------------------------------------
        def layer_text(self, record, first=None, last=None):
            if record.samples:
                return "样点级 · 整段原始记录（%d 点）" % record.n
            group = max(1, record.n // BUCKETS)
            if first is not None and last is not None:
                window = record.window_for(first, last)
                if window is not None:
                    return (f"样点级 · 窗口 {window.start}–{window.end}（DEEPWIN {window.length} 点）；"
                            f"底层为桶级包络（1 桶 = {group} 点）")
            return f"桶级 · 1 桶 = {group} 点（拖动选区取回样点级窗口）"

        def view_indices(self):
            record = self.record
            left, right = self.region.getRegion()
            offset = record.trigger_index or 0
            first = int(math.floor(left * record.fs + offset))
            last = int(math.ceil(right * record.fs + offset)) + 1
            first = max(0, min(record.n - 1, first))
            last = max(first + 1, min(record.n, last))
            return first, last

        def fetch_window(self):
            record = self.record
            if record is None or record.samples:
                return
            if self.workflow is not None or self.record_armed or self.recording:
                return
            first, last = self.view_indices()
            length = last - first
            if length < DEEPWIN_MIN:
                first = max(0, min(record.n - DEEPWIN_MIN, first - (DEEPWIN_MIN - length) // 2))
                length = DEEPWIN_MIN
            if length > DEEPWIN_MAX:
                self.layer_label.setText(f"视口宽于 {DEEPWIN_MAX:,} 点 · 只显示桶级包络，请缩小区间取回样点")
                return
            if record.window_for(first, first + length) is not None:
                self.layer_label.setText(self.layer_text(record, first, first + length))
                return
            if sim:
                self.fill_demo_window(first, length)
            else:
                self.window_request = (first, length)
                self.start(self.window_workflow(first, length), "读取视口样点")

        def fill_demo_window(self, first, length):
            record = self.record
            samples = record.all_samples[first:first + length]
            if not samples:
                return
            record.add_window(first, length, samples)
            self.layer_label.setText(self.layer_text(record, first, first + length))
            self.draw_record()

        def window_workflow(self, start, length):
            record = self.record
            if record is None:
                return
            frames_needed = math.ceil(length / RECORD_FRAME)
            resume = self.running
            yield self.stop_step()
            self.progress.show()
            self.progress.setRange(0, frames_needed)
            self.progress.setValue(0)
            cmd = Command(("DEEPWIN", start, length), reply="deepwin", frames=frames_needed,
                          timeout=8, status=f"读取视口样点 · {start}–{start + length}")
            yield cmd
            self.progress.hide()
            if cmd.error is not None:
                self.notice.setText("视口读取失败 · " + str(cmd.error.get("raw", cmd.error)))
            else:
                try:
                    window = build_window(cmd.received, cmd.result, start, length)
                except ValueError as exc:
                    self.notice.setText("视口数据不完整 · " + str(exc))
                else:
                    if self.window_request == (start, length):
                        record.add_window(start, length, window.samples, window.first_seq)
                        self.layer_label.setText(self.layer_text(record, start, start + length))
                        self.draw_record()
                    else:
                        # 响应已经过期（视口在等待期间又变了）：丢弃，不要污染缓存。
                        self.log.appendPlainText("丢弃过期的 DEEPWIN 响应 %s" % ((start, length),))
            yield Command(("FMT", 2))
            if resume:
                if self.board_env.isChecked():
                    yield Command(("ENV", self.preview_env_value()))
                if self.trigger_mode.currentData():
                    yield self.trigger_step()
                yield self.run_step()
            if self.window_request != (start, length):
                self.window_timer.start(WINDOW_DEBOUNCE_MS)

        def demo_record(self, trigger):
            if self.recording or self.record_armed:
                return
            if self.record_legacy:
                self.demo_record_legacy(trigger)
                return
            n = self.depth.currentData()
            rate, _ = sampling_plan(self.timebase.currentData(), args.fs)
            fs = args.fs // rate
            origin = n - RECORD_FRAME if trigger else 0
            start = (self.demo_crossing(self.record_level.value(), self.record_edge.currentData(), rate)
                     if trigger else 0)
            if start is None:
                self.notice.setText("模拟触发超时 · 触发电平未被波形跨过")
                return
            self.rec_trigger = trigger
            self.running = True
            self.recording = True
            self.record_armed = True
            self.record_state = "warm"
            self.record_arm_count += 1
            self.record_early = bool(self.record_arm_count % 5 == 0)
            self.notice.setText("已武装 · 预热中（保持连续预览）")
            self.update_controls()

            def warming():
                if self.closed:
                    return
                if self.cancel_requested:
                    self.demo_cancel_armed()
                    return
                self.notice.setText("已武装 · 等待触发（保持连续预览，STAT 每 200 ms 轮询）")

            QtCore.QTimer.singleShot(90, warming)

            def frozen():
                if self.closed:
                    return
                if self.cancel_requested:
                    self.demo_cancel_armed()
                    return
                edge_time = self.elapsed()
                samples = [source._sample(start + (i - origin) * rate) for i in range(n)]
                result = DeepRecord([], fs, self.channel.currentData(),
                                    origin if trigger else None, total=n, layer="envelope")
                result.full = samples
                result.settings = self.record_settings(trigger)
                if trigger:
                    result.settings.update(trigger_run_s=edge_time, trigger_clock="simulation")
                result.envelope_source = "模拟数据"
                group = n // BUCKETS
                for i in range(0, n, group):
                    block = samples[i:i + group]
                    result.minimum.append(min(block))
                    result.maximum.append(max(block))
                stream = bytearray(f"# STAT fs={fs}\n".encode("ascii"))
                for i in range(0, n, RECORD_FRAME):
                    stream.extend(protocol.encode_frame(samples[i:i + RECORD_FRAME],
                                                        seq=i // RECORD_FRAME, ch=result.channel))
                mode = "t" if trigger else "f"
                stream.extend(f"# DEEP n={n} frames={n // RECORD_FRAME} trig=0 mode={mode}\n".encode("ascii"))
                pairs = [value for pair in zip(result.minimum, result.maximum) for value in pair]
                for i in range(2):
                    data = pairs[i * RECORD_FRAME:(i + 1) * RECORD_FRAME]
                    stream.extend(protocol.encode_frame(data, seq=n // RECORD_FRAME + i,
                                                        ch=result.channel, env=True))
                stream.extend(f"# DEEP_ENV buckets={BUCKETS} n={n} groups={group}\n".encode("ascii"))
                result.raw = bytes(stream)
                self.record = result
                self.record_armed = False
                self.record_state = "frozen"
                self.notice.setText("触发完成 · 正在读取整段包络（1,024 桶）")
                self.draw_record()
                self.update_controls()
                QtCore.QTimer.singleShot(120, done)

            def done():
                if self.closed:
                    return
                if self.cancel_requested:
                    self.demo_cancel_armed()
                    return
                self.recording = False
                self.record_state = "done"
                early = " · 早于预热完成（pre 段可能含旧数据，可重新武装）" if self.record_early else ""
                self.notice.setText(f"记录完成 · {n:,} 点 · 1,024 桶包络{early}")
                self.update_controls()
                self.after_record()

            QtCore.QTimer.singleShot(220, frozen)

        def demo_cancel_armed(self):
            """模拟板取消武装：和真板一样回到空闲态并提示，不产生新记录。"""
            self.cancel_requested = False
            self.record_armed = False
            self.recording = False
            self.record_state = "cancelled"
            self.progress.hide()
            self.notice.setText("已取消武装 · 未完成的记录已中止（已冻结记录保留）")
            self.update_controls()

        def demo_record_legacy(self, trigger):
            n = self.depth.currentData()
            rate, _ = sampling_plan(self.timebase.currentData(), args.fs)
            fs = args.fs // rate
            origin = n - RECORD_FRAME if trigger else 0
            start = (self.demo_crossing(self.record_level.value(), self.record_edge.currentData(), rate)
                     if trigger else 0)
            if start is None:
                self.notice.setText("模拟触发超时 · 触发电平未被波形跨过")
                return
            self.running = False
            self.recording = True
            self.update_controls()
            self.notice.setText("老流程 · 正在生成模拟深记录（PRE+CAP）")

            def finish():
                if self.closed:
                    return
                edge_time = self.elapsed()
                samples = [source._sample(start + (i - origin) * rate) for i in range(n)]
                result = DeepRecord(samples, fs, self.channel.currentData(), origin if trigger else None)
                result.settings = self.record_settings(trigger)
                if trigger:
                    result.settings.update(trigger_run_s=edge_time, trigger_clock="simulation")
                result.envelope_source = "模拟数据"
                group = n // BUCKETS
                for i in range(0, n, group):
                    block = samples[i:i + group]
                    result.minimum.append(min(block))
                    result.maximum.append(max(block))
                stream = bytearray(f"# STAT fs={fs}\n".encode("ascii"))
                for i in range(0, n, RECORD_FRAME):
                    stream.extend(protocol.encode_frame(samples[i:i + RECORD_FRAME],
                                                        seq=i // RECORD_FRAME, ch=result.channel))
                mode = "t" if trigger else "f"
                stream.extend(f"# DEEP n={n} frames={n // RECORD_FRAME} trig=0 mode={mode}\n".encode("ascii"))
                pairs = [value for pair in zip(result.minimum, result.maximum) for value in pair]
                for i in range(2):
                    data = pairs[i * RECORD_FRAME:(i + 1) * RECORD_FRAME]
                    stream.extend(protocol.encode_frame(data, seq=n // RECORD_FRAME + i,
                                                        ch=result.channel, env=True))
                stream.extend(f"# DEEP_ENV buckets={BUCKETS} n={n} groups={group}\n".encode("ascii"))
                result.raw = bytes(stream)
                self.record = result
                self.recording = False
                self.record_state = "done"
                self.draw_record()
                self.notice.setText("老流程 · 模拟记录完成 · 已生成原始波形和包络")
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
            gain, zero, unit = self.active_units(record.channel)
            self.set_amplitude_label(self.detail, unit)
            self.set_amplitude_label(self.overview, unit)
            left = (0 - origin) / fs
            right = (max(0, record.n - 1) - origin) / fs
            new_record = getattr(self, "displayed_record", None) is not record
            self.displayed_record = record
            if record.minimum:
                group = max(1, record.n // BUCKETS)
                centers = (np.arange(BUCKETS) * group + (group - 1) / 2 - origin) / fs
                lows = np.asarray(record.minimum) * gain + zero
                highs = np.asarray(record.maximum) * gain + zero
                self.overview_min.setData(centers, lows)
                self.overview_max.setData(centers, highs)
                fit_values = np.concatenate((lows, highs))
            else:
                x = (np.arange(record.n) - origin) / fs
                y = np.asarray(record.samples) * gain + zero
                self.overview_min.setData([], [])
                self.overview_max.setData(x, y)
                fit_values = y
            self.overview.setXRange(left, right, padding=0)
            self.region.setBounds((left, right))
            if new_record:
                if record.trigger_index is None:
                    region = (left, min(right, left + 2 * RECORD_FRAME / fs))
                else:
                    region = (max(left, -128 / fs), min(right, 128 / fs))
                self.region.setRegion(region)
            self.fit_amplitude(self.overview, fit_values, scale=gain)
            self.region.show()
            stamp = record.settings.get("trigger_run_s")
            window = record.settings.get("trigger_window_s")
            clock = record.settings.get("trigger_clock")
            timing = ""
            if record.trigger_index is not None:
                if isinstance(stamp, (float, int)) and math.isfinite(stamp):
                    timing = (f"模拟触发 · 运行 {stamp:.3f} s" if clock == "simulation"
                              else f"触发估计 · 运行约 {stamp:.3f} s")
                if (isinstance(window, list) and len(window) == 2
                        and all(isinstance(t, (float, int)) and math.isfinite(t) for t in window)):
                    timing += (f"（{window[0]:.3f}–{window[1]:.3f} s）" if timing
                               else f"触发区间 · 运行 {window[0]:.3f}–{window[1]:.3f} s")
                timing = timing or "触发运行时刻未知"
            self.center_button.setEnabled(record.trigger_index is not None)
            for marker in self.record_markers:
                marker.label.setFormat("触发 Δt = 0")
                marker.setVisible(record.trigger_index is not None)
            self.region_changed()
            trigger = f"触发前 {origin:,} 点" if record.trigger_index is not None else "立即记录"
            label = (f" · {record.envelope_source} · 1,024 桶" if record.minimum
                     else " · 原始记录")
            nominal = "（名义）" if record.settings.get("nominal_timebase") else ""
            windows = f" · 已取回 {len(record.windows)} 个样点窗口" if record.windows else ""
            early = (" · early=1（触发早于预热完成，pre 段可能含旧数据，可重新武装）"
                     if record.early else "")
            self.record_info.setText((timing + "   |   " if timing else "") + f"CH {record.channel} · {record.n:,} 点 · "
                                     f"{scope.fmt_si(fs, 'Sa/s')}{nominal} · {trigger}{label}"
                                     f"{windows}{early}")

        def center_trigger(self):
            if self.record is None or self.record.trigger_index is None:
                return
            first, last = self.region.getRegion()
            fs = self.record.fs
            half = max(1 / fs, (last - first) / 2)
            origin = self.record.trigger_index
            self.region.setRegion((max(-origin / fs, -half), min((self.record.n - 1 - origin) / fs, half)))

        def region_changed(self):
            if self.record is None:
                return
            left, right = self.region.getRegion()
            if right <= left:
                return
            self.detail.setXRange(left, right, padding=0)
            record = self.record
            origin = record.trigger_index or 0
            gain, zero, _ = self.active_units(record.channel)
            first, last = self.view_indices()
            # 底层：桶级包络带（1,024 桶里落在视口内的部分）。
            if record.minimum:
                group = max(1, record.n // BUCKETS)
                lo = max(0, first // group - 1)
                hi = min(BUCKETS, (last + group - 1) // group + 1)
                centers = (np.arange(lo, hi) * group + (group - 1) / 2 - origin) / record.fs
                self.detail_band_min.setData(centers,
                                             np.asarray(record.minimum[lo:hi]) * gain + zero)
                self.detail_band_max.setData(centers,
                                             np.asarray(record.maximum[lo:hi]) * gain + zero)
                band_values = np.concatenate((np.asarray(record.minimum[lo:hi]) * gain + zero,
                                              np.asarray(record.maximum[lo:hi]) * gain + zero))
            else:
                self.detail_band_min.setData([], [])
                self.detail_band_max.setData([], [])
                band_values = np.array([])
            # 上层：样点级折线。优先整段原始记录，其次已取回的 DEEPWIN 窗口。
            window = None
            if record.samples:
                selected = record.samples[first:last]
                x = (np.arange(first, min(last, record.n)) - origin) / record.fs
            else:
                window = record.window_for(first, last)
                if window is not None:
                    selected = window.samples[first - window.start:last - window.start]
                    x = (np.arange(first, last) - origin) / record.fs
                else:
                    selected = []
                    x = []
            if selected:
                y = np.asarray(selected) * gain + zero
                self.detail_curve.setData(x, y)
                self.layer_label.setText(self.layer_text(record, first, last))
            else:
                self.detail_curve.setData([], [])
                self.layer_label.setText(self.layer_text(record, first, last))
            fit = np.concatenate((band_values, np.asarray(selected) * gain + zero)) if selected else band_values
            if len(fit):
                self.fit_amplitude(self.detail, fit, scale=gain)
            if not record.samples:
                self.window_timer.start(WINDOW_DEBOUNCE_MS)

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

        def export_view(self):
            if self.record is None:
                return
            try:
                folder = self.output_folder("选择当前视口保存位置")
                if folder is None:
                    return
                first, last = self.view_indices()
                self.record.write_view(folder, first, last, self.layer_label.text())
                self.screenshot(folder / "view.png")
                self.notice.setText(f"当前视口已导出 · {first}–{last} 点 · {folder}")
            except (OSError, ValueError) as exc:
                self.notice.setText(f"导出失败 · {exc}")

        def export_raw_record(self):
            if self.record is None:
                return
            folder = self.output_folder("选择原始记录保存位置")
            if folder is None:
                return
            if sim:
                record = self.record
                full = list(record.all_samples)
                if not full:
                    self.notice.setText("模拟记录没有完整样点可导出")
                    return
                export = DeepRecord(full, record.fs, record.channel, record.trigger_index)
                export.total = record.n
                export.minimum, export.maximum = list(record.minimum), list(record.maximum)
                export.envelope_source = record.envelope_source
                export.settings = dict(record.settings)
                export.raw = record.raw
                try:
                    export.write(folder)
                    self.screenshot(folder / "waveform.png")
                    self.notice.setText(f"原始记录已导出（模拟，慢通道等价）· {folder}")
                except (OSError, ValueError) as exc:
                    self.notice.setText(f"导出失败 · {exc}")
                return
            self.start(self.raw_export_workflow(self.rec_trigger, folder),
                       "读取并导出原始记录（慢，约 23 s）")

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
            if getattr(self, "lab", None) is not None:
                self.lab.close()
            if self.boot_future is not None:
                self.notice.setText("板卡检查或下载仍在执行，完成后即可关闭。")
                event.ignore()
                return
            if self.running and controllable and self.workflow is None and not self.source_error and not self.closing:
                self.closing = True
                self.start(self.stop_workflow(), "正在停止采集")
                event.ignore()
                return
            # 关窗/切数据源：若还有「已武装且未 done」的触发记录，补发一次 STOP，
            # 避免板子停在武装态；已冻结（done）的记录不会被 STOP 毁掉。
            self.abort_armed_on_close()
            if not self.closed:
                QtWidgets.QApplication.instance().focusChanged.disconnect(self.sync_keys)
                self.closed = True
                self.player.stop()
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
