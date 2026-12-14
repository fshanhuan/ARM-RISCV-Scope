#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""verify_env_rv.py —— 判 v1.16.0「预览包络走软核」四条契约（I.1–I.4）

为什么需要它（这一版新增的失败面）：
    v1.16.0 起 `ENV 1` 的预览包络由软核 **task 4** 算，ARM 每帧用 `env_build()` 的
    参考值逐桶核对，并在 `STAT` 末尾报 `envrv=<none|arm|rv|bad>`：
        none = ENV 0 / 还没发过预览帧；
        arm  = ARM 回落（老位流没有 RTL_CAPS.bit5、NS≠1024、短帧、软核失败/超时、
               FEATX/RVZ 占用 tap ……）；
        rv   = 软核 task 4 算的、且与 ARM 参考逐桶相等（发出去的就是软核结果）；
        bad  = 软核结果与 ARM 参考不一致（已回落 ARM 发帧）。
    ENV 帧格式**一个字没变**（525 B = 13 B 帧头尾 + 256 个 u16 = 128 对 MIN/MAX，
    flags.bit0、ns 字段=256），所以"帧长/CRC/对序全对，但包络其实是 ARM 算的"
    这种静默失败面只能靠 `STAT envrv=` 判；而"帧被发成了别的档"（PACK12 / ns 不对 /
    没回帧 / 坏 CRC）则要看抓包里的二进制帧本身。两条都要判，缺一不可。

四条判据（每条 PASS/FAIL；FAIL 文案直接写清哪一步不对）：
    I.1  **预览包络来自软核**：NS 1024 + ENV 1 的预览命令（CAP/PRE）必须回出合法的
         ENV 帧 —— flags.bit0=1、ns 字段=256、payload=256 个 u16（512 B）、整帧
         525 B、crc_ok、128 对且每对 0 <= mn <= mx <= 4095；且该组之后紧跟的
         `STAT` 必须 `envrv=rv`（且 `env=1`、`ns=1024`，envrv= 排在 rec= 之后）。
    I.2  **NS≠1024 回落**：NS 512 + ENV 1 的预览命令回出的 ENV 帧仍然合法（帧格式
         与 NS 无关：仍 128 对 / 525 B），且该组 `STAT` 必须 `envrv=arm`。
         出现 `envrv=rv` 说明非 1024 帧也走了软核 —— 错（tap 只在 1024 点帧冻结）。
    I.3  **ENV 0 后清回 none**：`ENV 0` 之后紧跟的 `STAT` 必须 `envrv=none` 且 `env=0`。
    I.4  **多帧稳态**：NS 1024 的预览命令至少 2 组、合计至少 3 帧（board_regress 用
         `CAP,STAT` × 3 + `PRE 2,STAT` 共 4 组 / 5 帧），每组帧数必须等于命令期望
         （CAP=1、PRE n=n，缺帧/坏 CRC 都算不够），段内不得有坏帧/截断帧，全部 ENV
         帧合法，且**每组**紧跟的 `STAT` 都 `envrv=rv` —— 证明 tap/ACK/去重稳态没问题。

用法：
    python diag\\verify_env_rv.py artifacts\\logs\\cap_XXXX.bin
    python diag\\verify_env_rv.py cap.bin --report out.txt -v
    python diag\\verify_env_rv.py --selftest        # 合成抓包自证正/反例（不需要上板）

★ 为什么喂它 `.bin` 而不是 `.txt`：ENV 帧是二进制（`A5 5A ...`），`tools/capture.py`
  的 `.txt` 是 utf-8/replace 解码，二进制会被替换字符打碎；判 I.1–I.4 要逐字节解帧。
  传 `.txt` 会在帧数上直接 FAIL 并点名换 .bin（不是静默跳过）。
★ board_regress 的 I 段固定命令序列（单次抓包，n=1024/512、FMT 2 下 ENV 1 回落 FMT 1
  二进制包络）：
    STOP, NS 1024, FMT 2, ENV 1, TRG 0, CAP, STAT, CAP, STAT, CAP, STAT, PRE 2, STAT,
    NS 512, CAP, STAT, ENV 0, STAT, NS 1024, ENV 0
  判据本身按"`[<CMD>]` 回显切节 + 状态（NS/ENV/FMT）跟踪"工作，不写死命令条数：
  单独跑 `CAP,STAT` × N 或 `PRE 2,STAT` 的抓包也能判；缺哪一段就红哪一条。

退出码：0 = 四条全过；1 = 有 FAIL；2 = 输入不足（抓包里没有命令节/STAT/ENV 命令，
        看起来根本没跑 I 段命令序列）。
"""

import argparse
import contextlib
import io
import os
import re
import sys
import tempfile

sys.dont_write_bytecode = True       # 别往仓库里掉 tools/__pycache__（与 accept.py 同一纪律）

HERE = os.path.dirname(os.path.abspath(__file__))
# 帧解码是 tools/protocol.py 的单一实现（与 verify_deep_env.py / verify_rec_deepwin.py
# 同一份）：本脚本只**读**它，不复制帧格式。
TOOLS = os.path.join(os.path.dirname(HERE), "tools")
if TOOLS not in sys.path:
    sys.path.insert(0, TOOLS)
try:
    import protocol as P
except Exception as exc:                      # pragma: no cover - 环境问题，给清楚文案
    sys.stderr.write("verify_env_rv: 找不到 tools/protocol.py（%s）\n" % exc)
    sys.exit(2)

# ---- 契约常量（v1.16.0；帧格式与 v1.15.0 逐字节相同）--------------------------
ENV_PAIRS = 128          # 预览包络的 MIN/MAX 对数（SCOPE_ENV_PAIRS）
ENV_VALUES = 256         # 帧里 u16 个数 = 2 × 128（= ns 字段）
ENV_NS = 256             # 帧头 ns 字段：**值个数**，不是字节数
ENV_PAYLOAD = 512        # 256 × 2 B
ENV_TOTAL = 525          # 11 B 头 + 512 B payload + 2 B CRC
NS_SOFT = 1024           # 只有 NS=1024 的帧才会走软核 task 4

# 命令表（scope_v1.c CMDS + 别名）；boot-script 回显 `[<CMD>]` 只认这些。为什么：
# `# ERR 400 bad_arg (CAP [t])` 里也有 `[t]`，不设白名单会把它误当分节标记。
CMD_NAMES = frozenset((
    "HELP", "VER", "STAT", "PLCHK", "PLCLK", "RATE", "NS", "ENV", "CH", "LVL",
    "TRG", "CAP", "MEAS", "FFT", "PRE", "REC", "DEEPWIN", "PROD", "DAC", "AWG",
    "BODE", "RVLOAD", "FEATX", "STOP", "EDGE", "FMT",
))
MARKER = re.compile(rb"\[([^\]\r\n]{1,80})\]", re.S)
BOOT = re.compile(rb"#\s*BOOT\s+scope_v1\s+fw=(\S+)\s+bit=(\S+)")

# STAT 字段（v1.16.0 在 rec= 之后只追加一个 envrv=；其余字段逐字节不变）
STAT_ENV = re.compile(rb"\benv=(\d+)\b")
STAT_NS = re.compile(rb"\bns=(\d+)\b")
STAT_REC = re.compile(rb"\brec=(\d+)/(\d+)/(\d+)/(\d+)/(\d+)\b")
STAT_ENVRV = re.compile(rb"\benvrv=(none|arm|rv|bad)\b")


# --- 帧扫描 -------------------------------------------------------------------
def scan_frames(buf):
    """扫整份抓包：返回 (good, bad, truncated)。

    good/bad = [(off, total, frame_dict)]；bad 是**结构能解、但 CRC 不对**的帧
    （decode_frame(check_crc=False) 拿到 crc_ok=False）。truncated = 末尾半截帧的
    偏移。结构都不成立的 SOF 候选直接跳过一个字节（与 verify_rec_deepwin.py 同一
    纪律）。坏帧单独计数而不是静默丢掉 —— "段内不得有坏帧"要看得见它。
    """
    good, bad, truncated = [], [], []
    i, n = 0, len(buf)
    while i < n - 1:
        if buf[i] == 0xA5 and buf[i + 1] == 0x5A:
            try:
                f, total = P.decode_frame(buf, i, check_crc=False)
            except P.NeedMoreData:
                truncated.append(i)
                break
            except Exception:
                i += 1
                continue
            if not total or total <= 0:
                i += 1
                continue
            (good if f.get("crc_ok") else bad).append((i, total, f))
            i += total
        else:
            i += 1
    return good, bad, truncated


def _is_marker(text):
    """`[<CMD>]` 命令回显（boot_script_run）才分节；`[t]` 这类错误文案里的方括号不算。"""
    words = text.split()
    if not words:
        return False
    head = words[0].upper()
    if head == "SCRIPT" and len(words) >= 2 and words[1].upper() == "END":
        return True
    return head in CMD_NAMES


# --- 抓包切节 -----------------------------------------------------------------
def parse_commands(buf):
    """把抓包切成 boot-script 命令节：返回 (cmds, good, bad, truncated)。

    分节只认非帧区里的 `[<CMD>]` 回显 ⇒ ENV payload 里随机出现的 `[` / `]`
    （12 位码值 0x5B/0x5D 很常见）不会被误当成标记。帧归到它**之前**最近的那条
    命令（`[CAP]` 之后的那一帧属于 CAP）。
    """
    good, bad, truncated = scan_frames(buf)
    spans = sorted([(o, o + t) for o, t, _ in good]
                   + [(o, o + t) for o, t, _ in bad]
                   + [(o, len(buf)) for o in truncated])
    gaps = []                               # 非帧字节区间（文本只可能在这里）
    pos = 0
    for lo, hi in spans:
        if lo > pos:
            gaps.append((pos, lo))
        if hi > pos:
            pos = hi
    if pos < len(buf):
        gaps.append((pos, len(buf)))

    markers = []
    for lo, hi in gaps:
        for m in MARKER.finditer(buf[lo:hi]):
            txt = m.group(1).decode("latin-1", "replace").strip()
            if _is_marker(txt):
                markers.append((lo + m.start(), lo + m.end(), txt))

    cmds = []
    for idx, (ms, me, txt) in enumerate(markers):
        end = markers[idx + 1][0] if idx + 1 < len(markers) else len(buf)
        body_good = [(o, t, f) for o, t, f in good if me <= o < end]
        body_bad = [(o, t, f) for o, t, f in bad if me <= o < end]
        body_bad += [(o, 0, None) for o in truncated if me <= o < end]
        pieces = []
        for lo, hi in gaps:
            if hi <= me or lo >= end:
                continue
            pieces.append(buf[max(lo, me):min(hi, end)].decode("latin-1", "replace"))
        lines = [ln.strip() for ln in "\n".join(pieces).splitlines() if ln.strip()]
        cmds.append({"cmd": txt, "pos": ms, "frames": body_good, "bad": body_bad,
                     "lines": lines})
    return cmds, good, bad, truncated


def parse_stat(lines):
    """从一轮命令的文本行里解析 `# STAT`（取最后一条）。缺失的字段留 None。"""
    st = {"raw": None, "env": None, "ns": None, "rec": None, "envrv": None,
          "rec_pos": None, "envrv_pos": None}
    for ln in lines:
        if not re.match(r"#\s*STAT\b", ln):
            continue
        b = ln.encode("latin-1", "replace")
        cur = {"raw": ln, "env": None, "ns": None, "rec": None, "envrv": None,
               "rec_pos": None, "envrv_pos": None}
        m = STAT_ENV.search(b)
        if m:
            cur["env"] = int(m.group(1))
        m = STAT_NS.search(b)
        if m:
            cur["ns"] = int(m.group(1))
        m = STAT_REC.search(b)
        if m:
            cur["rec"] = m.group(1).decode()
            cur["rec_pos"] = m.start()
        m = STAT_ENVRV.search(b)
        if m:
            cur["envrv"] = m.group(1).decode()
            cur["envrv_pos"] = m.start()
        st = cur
    return st


def _ok_value(lines, pattern):
    """取 `# OK <CMD> <v>` 的最后一个匹配值；没有返回 None。"""
    rx = re.compile(pattern)
    val = None
    for ln in lines:
        m = rx.search(ln)
        if m:
            val = m.group(1)
    return val


def _pre_expected(cmd):
    """`PRE n` 期望 n 帧；`PRE 0` 是"等一次触发再取一帧"，这里不钉帧数（返回 None）。"""
    try:
        n = int(cmd.split()[1])
    except (IndexError, ValueError):
        return None
    return n if n > 0 else None


def collect(buf):
    """解析抓包 → 命令节、预览组（含 STAT 绑定）、STAT 表、命令错误。"""
    cmds, good, bad, truncated = parse_commands(buf)
    state = {"ns": None, "env": None, "fmt": None}
    stats = {}
    groups = []
    errs = []
    for i, c in enumerate(cmds):
        cmd = c["cmd"]
        errline = next((ln for ln in c["lines"] if re.match(r"#\s*ERR\b", ln)), None)
        if errline:
            errs.append((cmd, errline))

        if cmd.startswith("NS "):
            v = _ok_value(c["lines"], r"#\s*OK\s+NS\s+(\d+)")
            try:
                state["ns"] = int(v) if v is not None else int(cmd.split()[1])
            except (IndexError, ValueError):
                state["ns"] = None
        elif cmd.startswith("ENV "):
            v = _ok_value(c["lines"], r"#\s*OK\s+ENV\s+(\d+)")
            try:
                state["env"] = int(v) if v is not None else int(cmd.split()[1])
            except (IndexError, ValueError):
                state["env"] = None
        elif cmd.startswith("FMT "):
            v = _ok_value(c["lines"], r"#\s*OK\s+FMT\s+(\d+)")
            try:
                state["fmt"] = int(v) if v is not None else int(cmd.split()[1])
            except (IndexError, ValueError):
                state["fmt"] = None
        elif cmd == "STAT":
            stats[i] = parse_stat(c["lines"])
        elif cmd.startswith("CAP") or cmd.startswith("PRE "):
            if state["env"] == 1:           # 只收预览帧；ENV 0 的普通帧不参与 I 判据
                exp = 1 if cmd.startswith("CAP") else _pre_expected(cmd)
                groups.append({
                    "cmd": cmd, "ns": state["ns"], "fmt": state["fmt"],
                    "expected": exp, "frames": c["frames"], "bad": c["bad"],
                    "cmd_index": i, "stat": None,
                })

    # 每组的 STAT **必须是紧随其后的那条命令**（CAP,STAT / PRE 2,STAT）：
    # 中间夹了别的取帧命令就不算 —— 否则 envrv 会张冠李戴。
    for g in groups:
        j = g["cmd_index"] + 1
        if j < len(cmds) and cmds[j]["cmd"] == "STAT":
            g["stat"] = stats.get(j)

    # I.3 的样本：`ENV 0` 后紧跟 `STAT`（收尾的 ENV 0 后面没有 STAT，不算）
    env0_index = None
    for i, c in enumerate(cmds):
        if c["cmd"] == "ENV 0" and i + 1 < len(cmds) and cmds[i + 1]["cmd"] == "STAT":
            env0_index = i
    env0_stat = stats.get(env0_index + 1) if env0_index is not None else None
    return {"cmds": cmds, "good": good, "bad": bad, "truncated": truncated,
            "groups": groups, "stats": stats, "errs": errs,
            "env0_index": env0_index, "env0_stat": env0_stat}


# --- 单帧 / 单组 / STAT 判据 --------------------------------------------------
def env_frame_problems(f, total):
    """一个 ENV 预览帧的合法性：525 B / ns=256 / 256 个 u16 / crc_ok / 128 对且
    0 <= mn <= mx <= 4095（以及 flags.bit0）。"""
    probs = []
    flags = int(f.get("flags", 0))
    if not (flags & P.FLAG_ENV):
        probs.append("flags=0x%02X 没有 bit0(ENV)" % flags)
    if f.get("ns") != ENV_NS:
        probs.append("ns 字段=%s ≠ %d（预览帧 = 256 个 u16）" % (f.get("ns"), ENV_NS))
    vals = f.get("values", [])
    if len(vals) != ENV_VALUES:
        probs.append("payload 解出 %d 个 u16 ≠ %d" % (len(vals), ENV_VALUES))
    if f.get("payload_len") != ENV_PAYLOAD:
        probs.append("payload=%s B ≠ %d B" % (f.get("payload_len"), ENV_PAYLOAD))
    if total != ENV_TOTAL:
        probs.append("整帧=%s B ≠ %d B" % (total, ENV_TOTAL))
    if not f.get("crc_ok"):
        probs.append("crc_ok=False")
    if len(vals) == ENV_VALUES:
        badp = []
        for p in range(ENV_PAIRS):
            mn, mx = vals[2 * p], vals[2 * p + 1]
            if not (0 <= mn <= mx <= 4095):
                badp.append((p, mn, mx))
        if badp:
            p, mn, mx = badp[0]
            probs.append("128 对里 %d 对不满足 0<=mn<=mx<=4095（首个桶 %d: mn=%d mx=%d）"
                         % (len(badp), p, mn, mx))
    return probs


def group_frame_problems(g):
    """一组预览命令的帧检查：帧数 == 期望（CAP=1 / PRE n=n）、段内无坏帧/截断、
    每个 ENV 帧合法。"""
    probs = []
    exp = g["expected"]
    frames, badf = g["frames"], g["bad"]
    if exp is not None and len(frames) != exp:
        msg = "期望 %d 帧（%s），实际解出 %d 帧" % (exp, g["cmd"], len(frames))
        if badf:
            msg += "；段内坏帧 %d 个（CRC 不对/截断的帧会被丢掉）" % len(badf)
        elif exp and not frames:
            msg += "（一个可解的 ENV 帧都没有）"
        probs.append(msg)
    for off, tot, f in badf[:3]:
        if f is None:
            probs.append("第 %d 字节处有截断帧（抓包不完整/被截断）" % off)
        else:
            probs.append("第 %d 字节处有坏帧（crc_ok=False，%d B）" % (off, tot))
    for k, (off, tot, f) in enumerate(frames):
        p = env_frame_problems(f, tot)
        if p:
            probs.append("第 %d 帧: %s" % (k + 1, "；".join(p)))
    return probs


def envrv_hint(ev, want):
    """envrv 不符时给一句现场可操作的定位提示。"""
    if want == "rv":
        if ev == "arm":
            return ("（软核路径没生效：位流要 core_v22（RTL_CAPS.bit5=ENV_TASK=0x20，"
                    "整字 0x0000_163F）且固件 1.16.0 / featver=0x46540003；开发/主机假板"
                    "里 FEATX/RVZ 占 tap 时按契约回落 ARM）")
        if ev == "bad":
            return ("（软核结果与 ARM 参考不一致，固件已回落 ARM 发帧：查 task 4 的 "
                    "tap 对齐 / 结果区读法 / 逐桶比较）")
        if ev == "none":
            return "（ENV 1 的帧没走预览分支？看 STAT env= 是否为 1）"
    elif want == "arm":
        if ev == "rv":
            return ("（NS≠1024 不该走软核：tap 只在 1024 点帧冻结；或 STAT 取到了"
                    "上一组 NS 1024 的状态）")
        if ev == "none":
            return "（ENV 1 没生效？看 STAT env= 是否为 1）"
    elif want == "none":
        if ev in ("rv", "arm", "bad"):
            return "（ENV 0 写后状态没清回 none）"
    return ""


def _tail(text, n=96):
    text = text if text is not None else ""
    return text if len(text) <= n else "..." + text[-n:]


def stat_problems(st, want, want_env=None, want_ns=None):
    """一组预览帧之后紧跟的 STAT：envrv 必须等于 want；可选核对 env=/ns=；
    以及 envrv= 必须排在 rec= 之后（契约：STAT 末尾只追加）。"""
    if st is None:
        return ["该帧组之后没有紧跟的 STAT（envrv= 无从判；命令序列应是 <CAP/PRE>,STAT）"]
    if st["raw"] is None:
        return ["STAT 命令没有回出 `# STAT ...` 行（回包丢了/被截断？）"]
    probs = []
    ev = st["envrv"]
    if ev is None:
        probs.append("STAT 行里没有 envrv= 字段（固件 < 1.16.0？或 STAT 行被截断）"
                     "（STAT 尾: %s）" % _tail(st["raw"]))
    elif ev != want:
        probs.append("STAT envrv=%s，期望 %s%s" % (ev, want, envrv_hint(ev, want)))
    if want_env is not None and st["env"] != want_env:
        probs.append("STAT env=%s，期望 %d（ENV 开关状态不符）"
                     % ("?" if st["env"] is None else st["env"], want_env))
    if want_ns is not None and st["ns"] != want_ns:
        probs.append("STAT ns=%s，期望 %d（这一帧的 NS 不符）"
                     % ("?" if st["ns"] is None else st["ns"], want_ns))
    if (ev is not None and st["rec"] is not None
            and st["envrv_pos"] is not None and st["rec_pos"] is not None
            and st["envrv_pos"] < st["rec_pos"]):
        probs.append("envrv= 排在 rec= 之前（契约：只追加在 rec= 之后）")
    return probs


def _group_brief(g):
    st = g.get("stat")
    ev = st["envrv"] if (st and st["envrv"]) else "?"
    exp = "?" if g["expected"] is None else g["expected"]
    return "%s@NS%s 帧=%d/%s STAT=%s" % (
        g["cmd"], "?" if g["ns"] is None else g["ns"],
        len(g["frames"]), exp, ev)


def _errs_suffix(d):
    if not d["errs"]:
        return ""
    return "；命令错误: " + "；".join("[%s] %s" % (c, e) for c, e in d["errs"][:3])


# ---------------------------------------------------------------------------
# 判据本体（纯逻辑：--selftest 直接调它；board_regress 把整份 .bin 喂进来）
# ---------------------------------------------------------------------------
def judge(buf):
    """返回 (bad, lines, hard)。

    bad  = FAIL 条数（0 = I.1–I.4 全过）；
    lines= 逐行报告（`I.x PASS/FAIL` 前缀，board_regress 按前缀判条数）；
    hard = 1 表示"输入不足"，调用方退出码用 2（与 verify_rec_deepwin.py 同口径）。
    """
    bad = 0
    out = []
    d = collect(buf)
    cmds = d["cmds"]
    groups = d["groups"]
    g1024 = [g for g in groups if g["ns"] == NS_SOFT]
    gother = [g for g in groups if g["ns"] is not None and g["ns"] != NS_SOFT]

    # ---- 头部：身份 / 命令 / 预览组 / 错误（不参与判 PASS/FAIL）----
    boot = BOOT.search(buf)
    if boot:
        out.append("    身份: fw=%s bit=%s" % (boot.group(1).decode("latin-1"),
                                              boot.group(2).decode("latin-1")))
    if cmds:
        out.append("    命令: " + " -> ".join(c["cmd"] for c in cmds))
    if groups:
        out.append("    预览组: " + "；".join(_group_brief(g) for g in groups))
    if d["errs"]:
        out.append("    ⚠ 命令错误: " + "；".join("[%s] %s" % (c, e)
                                                for c, e in d["errs"][:4]))

    # 输入不足：没有命令节 / 没有 STAT 行 / 没有 ENV 命令 ⇒ 这份抓包不是 I 段跑的
    has_stat = any(st["raw"] for st in d["stats"].values())
    has_env_cmd = any(c["cmd"].startswith("ENV ") for c in cmds)
    hard = 1 if (not cmds or not has_stat or not has_env_cmd) else 0

    # =========================== I.1 软核预览 ============================
    probs = []
    if not g1024:
        probs.append("抓包里没有 NS 1024 + ENV 1 的预览帧（跑过 NS 1024 → ENV 1 → "
                     "CAP/PRE 吗？）")
    else:
        g = g1024[0]
        fp = group_frame_problems(g)
        sp = stat_problems(g.get("stat"), "rv", want_env=1, want_ns=NS_SOFT)
        probs = fp + sp
        if not probs:
            out.append("I.1 PASS  NS 1024 + ENV 1：%s 回 %d 帧 ENV（525 B / 256 个 u16 / "
                       "128 对 / crc_ok / 0<=mn<=mx<=4095）；STAT envrv=rv（软核 task 4 生效）"
                       % (g["cmd"], len(g["frames"])))
    if probs:
        bad += 1
        out.append("I.1 FAIL  " + "；".join(probs) + _errs_suffix(d))

    # =========================== I.2 NS≠1024 回落 =========================
    probs = []
    if not gother:
        extra = ""
        if g1024:
            extra = "（抓包里有 NS 1024 的预览组，但没有 NS≠1024 的：NS 512 那段没跑？）"
        probs.append("抓包里没有 NS≠1024 的预览帧（跑过 NS 512 → CAP 吗？）" + extra)
    else:
        g = gother[0]
        probs = group_frame_problems(g) + stat_problems(
            g.get("stat"), "arm", want_env=1, want_ns=g["ns"])
        if not probs:
            out.append("I.2 PASS  NS=%d + ENV 1：ENV 帧仍合法（525 B / 128 对 / crc_ok）；"
                       "STAT envrv=arm（NS≠1024 按契约回落 ARM）" % g["ns"])
    if probs:
        bad += 1
        out.append("I.2 FAIL  " + "；".join(probs) + _errs_suffix(d))

    # =========================== I.3 ENV 0 → none =========================
    probs = []
    if d["env0_index"] is None:
        probs.append("抓包里没有「`ENV 0` 后紧跟 `STAT`」的样本（I.3 判不了；"
                     "收尾那条 ENV 0 后面没有 STAT，不算）")
    else:
        probs = stat_problems(d["env0_stat"], "none", want_env=0, want_ns=None)
        if not probs:
            out.append("I.3 PASS  ENV 0 之后 STAT envrv=none（env=0，状态清回）")
    if probs:
        bad += 1
        out.append("I.3 FAIL  " + "；".join(probs) + _errs_suffix(d))

    # =========================== I.4 多帧稳态 =============================
    probs = []
    if len(g1024) < 2:
        probs.append("NS 1024 的预览命令只有 %d 组（需要 ≥2 组：CAP 连发或 PRE 2）"
                     % len(g1024))
    else:
        total = 0
        for k, g in enumerate(g1024):
            tag = "第 %d 组[%s]" % (k + 1, g["cmd"])
            fp = group_frame_problems(g)
            if fp:
                probs.append(tag + " " + "；".join(fp))
            sp = stat_problems(g.get("stat"), "rv", want_env=1, want_ns=NS_SOFT)
            if sp:
                probs.append(tag + " " + "；".join(sp))
            total += len(g["frames"])
        if total < 3:
            probs.append("NS 1024 的多帧样本只有 %d 帧（需要 ≥3 帧才算稳态）" % total)
        if not probs:
            out.append("I.4 PASS  多帧稳态：%s 共 %d 帧 ENV 全部合法、无坏帧，"
                       "每组后 STAT 都 envrv=rv"
                       % (" + ".join("%s×%d帧" % (g["cmd"], len(g["frames"]))
                                     for g in g1024), total))
    if probs:
        bad += 1
        out.append("I.4 FAIL  " + "；".join(probs) + _errs_suffix(d))

    return bad, out, hard


# ---------------------------------------------------------------------------
# --selftest：合成抓包自证解析（含"故意弄坏"的反例）
# ---------------------------------------------------------------------------
def _hdr(fw="1.16.0", bit="core_v22"):
    return ("# SCAP bytes=0 secs=0.000 tbin=0.000 com=COM_FAKE cmds=fake\r\n"
            "# BOOT scope_v1 fw=%s bit=%s xdc=v1\r\n" % (fw, bit))


def _env_pairs(seed=0):
    """128 对可分辨的 MIN/MAX（0 <= mn <= mx <= 4095）。"""
    pairs = []
    for p in range(ENV_PAIRS):
        mn = (p * 13 + seed * 7) % 4000
        mx = mn + 7 + (p % 5)
        pairs.append((mn, mx))
    return pairs


def _env_frame(seq=100, pairs=None, values=None, flags=None):
    """ENV 帧字节；pairs 是 [(mn,mx), ...]（默认 128 对）。"""
    if values is None:
        pairs = _env_pairs() if pairs is None else pairs
        values = []
        for mn, mx in pairs:
            values += [mn, mx]
    return P.encode_frame(values, seq=seq, ch=2,
                          flags=(P.FLAG_ENV if flags is None else flags))


def _raw_frame(seq=100):
    """普通 LE16 帧（1024 点、flags=0）—— 反例用：这根本不是 ENV 帧。"""
    return P.encode_frame([(i * 3) % 4096 for i in range(1024)], seq=seq, ch=2, flags=0)


def _flip_last(b):
    ba = bytearray(b)
    ba[-1] ^= 0xFF
    return bytes(ba)


def _stat_line(state, item):
    """拼一条 `# STAT ...`（字段顺序照 v1.15.0 的实体；末尾 rec=，再追加 envrv=）。"""
    rec = item.get("rec", "0/0/0/0/0")
    envrv = item.get("envrv", "rv")
    base = ("# STAT fclk=36326620 fshw=116430 fs=116431 rate=1 ns=%s ch=0 trg=0 "
            "lvl=2048 cnt=1234 ovf=0 run=1 env=%s fmt=%s dbg=0x00000007/1024 duty=0 "
            "gap=0 alm=1 almn=2048 pst=0 cnt64h=0 cnt64l=1234 blk=0 rv=0x53434f50 "
            "plseq=100 featver=0x46540003 urx=0 urxe=0 urxr=0 pux=0 puxe=0 puxr=0 "
            "rvz=none rvzn=0 rvzc=00000000 rvzf=0 rvzs=00000000 period=312 "
            "denv=dispatch/0 bauto=0/0/0 "
            % (1024 if state["ns"] is None else state["ns"],
               0 if state["env"] is None else state["env"],
               0 if state["fmt"] is None else state["fmt"]))
    if envrv is None:
        return base + "rec=" + rec
    if item.get("envrv_before_rec"):
        return base + "envrv=%s rec=%s" % (envrv, rec)
    return base + "rec=%s envrv=%s" % (rec, envrv)


def build_capture(plan=None, fw="1.16.0", bit="core_v22"):
    """按 plan 拼一份"像真抓包"的字节流。

    plan 每项：{'cmd': <回显>, 'frames': [bytes...], 'envrv': <STAT 的 envrv>,
    'err': '...', 'envrv_before_rec': True, 'rec': '...'}。NS/ENV/FMT/TRG/STOP 的
    `# OK` 回显与 STAT 行自动生成（STAT 的 ns=/env= 取当时的软件状态）。
    """
    if plan is None:
        plan = default_plan()
    out = bytearray(_hdr(fw, bit).encode("latin-1"))
    state = {"ns": None, "env": None, "fmt": None}
    for item in plan:
        cmd = item["cmd"]
        out += b"\r\n[" + cmd.encode("ascii") + b"]\r\n"
        reply = []
        if cmd == "STOP":
            reply.append("# OK STOP")
        elif cmd.startswith("NS "):
            state["ns"] = int(cmd.split()[1])
            reply.append("# OK NS %d" % state["ns"])
        elif cmd.startswith("ENV "):
            state["env"] = int(cmd.split()[1])
            reply.append("# OK ENV %d" % state["env"])
        elif cmd.startswith("FMT "):
            state["fmt"] = int(cmd.split()[1])
            reply.append("# OK FMT %d" % state["fmt"])
        elif cmd.startswith("TRG "):
            reply.append("# OK TRG %s edge=R" % cmd.split()[1])
        elif cmd == "STAT":
            reply.append(_stat_line(state, item))
        for fr in item.get("frames", []):
            out += fr
        if item.get("err"):
            reply.append(item["err"])
        for ln in reply:
            out += ln.encode("latin-1") + b"\r\n"
    out += b"\r\n[SCRIPT END %d]\r\n" % len(plan)
    return bytes(out)


def default_plan(caps=3, pre=2, envrv_rv="rv", envrv_arm="arm", envrv_none="none"):
    """I 段的标准命令序列（board_regress 的 I 段用的就是这一份）。"""
    seq = [100]

    def envs(n, **kw):
        out = []
        for _ in range(n):
            out.append(_env_frame(seq[0], **kw))
            seq[0] += 1
        return out

    plan = [
        {"cmd": "STOP"},
        {"cmd": "NS 1024"},
        {"cmd": "FMT 2"},
        {"cmd": "ENV 1"},
        {"cmd": "TRG 0"},
    ]
    for i in range(caps):
        plan.append({"cmd": "CAP", "frames": envs(1), "tag": "cap%d" % i})
        plan.append({"cmd": "STAT", "envrv": envrv_rv, "tag": "stat%d" % i})
    if pre:
        plan.append({"cmd": "PRE %d" % pre, "frames": envs(pre), "tag": "pre"})
        plan.append({"cmd": "STAT", "envrv": envrv_rv, "tag": "statpre"})
    plan += [
        {"cmd": "NS 512", "tag": "ns512"},
        {"cmd": "CAP", "frames": envs(1), "tag": "cap512"},
        {"cmd": "STAT", "envrv": envrv_arm, "tag": "stat512"},
        {"cmd": "ENV 0", "tag": "env0"},
        {"cmd": "STAT", "envrv": envrv_none, "tag": "statnone"},
        {"cmd": "NS 1024", "tag": "ns_end"},
        {"cmd": "ENV 0", "tag": "env0_end"},
    ]
    return plan


def _tag(plan, tag):
    """按 tag 找 plan 里那一项（找不到抛 KeyError；selftest 自用）。"""
    for item in plan:
        if item.get("tag") == tag:
            return item
    raise KeyError(tag)


def _drop(plan, *tags):
    """删掉带这些 tag 的项（返回同一 list，便于链式写反例）。"""
    plan[:] = [it for it in plan if it.get("tag") not in tags]
    return plan


def selftest():
    """判据自检：默认样例必须全过，逐个反例必须红。不依赖抓包、不依赖硬件。"""
    bad = 0

    def chk(name, got, want=0):
        nonlocal bad
        ok = (got == want)
        print("  %s  %s%s" % ("ok  " if ok else "FAIL", name,
                              "" if ok else "  (got bad=%r, want %r)" % (got, want)))
        if not ok:
            bad += 1

    def chk_line(lines, cid, *words):
        """必须恰好有一条 `I.x FAIL` 且文案含全部关键词。"""
        hit = [x for x in lines if x.startswith(cid + " FAIL")]
        good = (len(hit) == 1) and all(w in hit[0] for w in words)
        chk("FAIL 文案 %s 含 %s" % (cid, "/".join(words)), 0 if good else 1, 0)
        if not good and hit:
            print("       实际: " + hit[0][:180])

    # ---- ① 正例：I.1–I.4 全过 ----
    buf = build_capture()
    b, lines, hard = judge(buf)
    chk("正例：NS1024 rv + NS512 arm + ENV0 none + 多帧 => 四条全过", b, 0)
    chk("正例：不该被判成输入不足", hard, 0)
    for want in ("I.1 PASS", "I.2 PASS", "I.3 PASS", "I.4 PASS"):
        chk("正例输出里有 `%s`" % want, sum(1 for x in lines if want in x), 1)

    # ---- ② 缺 ENV 帧（CAP 回 0 帧）=> I.1/I.4 红 ----
    p = default_plan()
    _tag(p, "cap0")["frames"] = []
    b, lines, _ = judge(build_capture(p))
    chk("NS1024 的 CAP 没回 ENV 帧 => I.1 必须 FAIL（且 I.4 也红）", b, 2)
    chk_line(lines, "I.1", "ENV 帧", "实际解出 0 帧")

    # ---- ③ envrv 错：NS1024 报 arm（老位流/回落）=> I.1/I.4 红 ----
    p = default_plan()
    _tag(p, "stat0")["envrv"] = "arm"
    b, lines, _ = judge(build_capture(p))
    chk("NS1024 的 STAT envrv=arm => I.1 必须 FAIL", b, 2)
    chk_line(lines, "I.1", "envrv=arm", "期望 rv", "core_v22")

    # ---- ④ 坏 CRC：帧被丢弃 => I.1 红并点名坏帧/CRC ----
    p = default_plan()
    _tag(p, "cap0")["frames"] = [_flip_last(_env_frame(100))]
    b, lines, _ = judge(build_capture(p))
    chk("ENV 帧 CRC 坏 => I.1 必须 FAIL", b, 2)
    chk_line(lines, "I.1", "坏帧", "CRC")

    # ---- ⑤ 对不齐：一对 mn > mx ----
    p = default_plan()
    pairs = _env_pairs()
    pairs[0] = (300, 100)
    _tag(p, "cap0")["frames"] = [_env_frame(100, pairs=pairs)]
    b, lines, _ = judge(build_capture(p))
    chk("ENV 对不齐（mn>mx）=> I.1 必须 FAIL", b, 2)
    chk_line(lines, "I.1", "mn<=mx")

    # ---- ⑥ 值域越界（>4095）----
    p = default_plan()
    pairs = _env_pairs()
    pairs[3] = (5000, 6000)
    _tag(p, "cap0")["frames"] = [_env_frame(100, pairs=pairs)]
    b, lines, _ = judge(build_capture(p))
    chk("ENV 值域越界（>4095）=> I.1 必须 FAIL", b, 2)
    chk_line(lines, "I.1", "4095")

    # ---- ⑦ ns 字段不对：ENV 帧 ns=128（64 对）----
    p = default_plan()
    _tag(p, "cap0")["frames"] = [_env_frame(100, pairs=_env_pairs()[:64])]
    b, lines, _ = judge(build_capture(p))
    chk("ENV 帧 ns=128（不是 256）=> I.1 必须 FAIL", b, 2)
    chk_line(lines, "I.1", "ns 字段=128", "256")

    # ---- ⑧ 不是 ENV 帧（普通 LE16 1024 点帧，flags=0）----
    p = default_plan()
    _tag(p, "cap0")["frames"] = [_raw_frame(100)]
    b, lines, _ = judge(build_capture(p))
    chk("NS1024 回的不是 ENV 帧 => I.1 必须 FAIL", b, 2)
    chk_line(lines, "I.1", "bit0(ENV)")

    # ---- ⑨ NS512 回落反例：envrv=rv => I.2 红 ----
    p = default_plan()
    _tag(p, "stat512")["envrv"] = "rv"
    b, lines, _ = judge(build_capture(p))
    chk("NS512 却 envrv=rv => I.2 必须 FAIL（其余三条仍过）", b, 1)
    chk_line(lines, "I.2", "envrv=rv", "期望 arm")

    # ---- ⑩ ENV 0 后没清回 none => I.3 红 ----
    p = default_plan()
    _tag(p, "statnone")["envrv"] = "arm"
    b, lines, _ = judge(build_capture(p))
    chk("ENV 0 后 envrv=arm => I.3 必须 FAIL（其余三条仍过）", b, 1)
    chk_line(lines, "I.3", "envrv=arm", "期望 none")

    # ---- ⑪ 老固件：STAT 没有 envrv= ⇒ 四条全红并点名 ----
    p = default_plan()
    for it in p:
        if it["cmd"] == "STAT":
            it["envrv"] = None
    b, lines, hard = judge(build_capture(p))
    chk("STAT 没有 envrv=（老固件）=> 四条全 FAIL（不是输入不足）", b, 4)
    chk("老固件不判输入不足", hard, 0)
    chk_line(lines, "I.1", "没有 envrv=", "1.16.0")

    # ---- ⑫ envrv 排在 rec= 之前（违反"只追加"）----
    p = default_plan()
    for it in p:
        if it["cmd"] == "STAT":
            it["envrv_before_rec"] = True
    b, lines, _ = judge(build_capture(p))
    chk("envrv= 排在 rec= 之前 => 四条全 FAIL", b, 4)
    chk_line(lines, "I.1", "rec= 之前")

    # ---- ⑬ 多帧稳态反例：第 2 个 CAP 后 envrv=bad => I.1 过、I.4 红 ----
    p = default_plan()
    _tag(p, "stat1")["envrv"] = "bad"
    b, lines, _ = judge(build_capture(p))
    chk("第 2 个 CAP 后 envrv=bad => 只有 I.4 红", b, 1)
    chk("I.1 仍然 PASS", sum(1 for x in lines if "I.1 PASS" in x), 1)
    chk_line(lines, "I.4", "envrv=bad", "期望 rv")

    # ---- ⑭ 多帧稳态反例：PRE 2 只回 1 帧 => I.4 红 ----
    p = default_plan()
    _tag(p, "pre")["frames"] = _tag(p, "pre")["frames"][:1]
    b, lines, _ = judge(build_capture(p))
    chk("PRE 2 只回 1 帧 => 只有 I.4 红", b, 1)
    chk_line(lines, "I.4", "期望 2 帧", "实际解出 1 帧")

    # ---- ⑮ 多帧稳态反例：第 2 个 CAP 的帧坏了（CRC 坏）=> I.4 红 ----
    p = default_plan()
    _tag(p, "cap1")["frames"] = [_flip_last(_env_frame(101))]
    b, lines, _ = judge(build_capture(p))
    chk("第 2 个 CAP 坏 CRC => 只有 I.4 红", b, 1)
    chk_line(lines, "I.4", "坏帧", "CRC")

    # ---- ⑯ CAP 后没有紧邻 STAT => I.1/I.4 都红 ----
    p = default_plan()
    _drop(p, "stat0")
    b, lines, _ = judge(build_capture(p))
    chk("CAP 后紧跟的不是 STAT => I.1 + I.4 必须 FAIL", b, 2)
    chk_line(lines, "I.1", "没有紧跟的 STAT")

    # ---- ⑰ 缺 NS 512 段（I.2 无样本）=> 只有 I.2 红 ----
    p = default_plan()
    _drop(p, "ns512", "cap512", "stat512")
    b, lines, _ = judge(build_capture(p))
    chk("没有 NS≠1024 的预览段 => 只有 I.2 红", b, 1)
    chk_line(lines, "I.2", "没有 NS≠1024")

    # ---- ⑱ 缺 ENV 0 → STAT 段（I.3 无样本）=> 只有 I.3 红 ----
    p = default_plan()
    _drop(p, "env0", "statnone")
    b, lines, _ = judge(build_capture(p))
    chk("没有 ENV 0 → STAT => 只有 I.3 红", b, 1)
    chk_line(lines, "I.3", "ENV 0")

    # ---- ⑲ 老位流（core_v21，无 bit5）：NS1024 也回落 arm => I.1/I.4 红、I.2/I.3 过 ----
    p = default_plan()
    for tag in ("stat0", "stat1", "stat2", "statpre"):
        _tag(p, tag)["envrv"] = "arm"
    b, lines, _ = judge(build_capture(p, fw="1.15.0", bit="core_v21"))
    chk("老位流（无 bit5）整段回落 arm => I.1+I.4 FAIL、I.2/I.3 PASS", b, 2)
    chk("老位流下 I.2 仍然 PASS", sum(1 for x in lines if "I.2 PASS" in x), 1)
    chk("老位流下 I.3 仍然 PASS", sum(1 for x in lines if "I.3 PASS" in x), 1)
    chk_line(lines, "I.1", "envrv=arm", "core_v22")

    # ---- ⑳ 输入不足：一份没有命令节的抓包 => hard=1 ----
    b, lines, hard = judge(_hdr().encode("latin-1"))
    chk("空抓包（无命令节/STAT/ENV）=> hard=1", hard, 1)
    chk("空抓包 => 四条都 FAIL", b, 4)

    # ---- ㉑ 输入不足：有 ENV/CAP 但一条 STAT 都没有 => hard=1 ----
    p = default_plan()
    p[:] = [it for it in p if it["cmd"] != "STAT"]
    b, lines, hard = judge(build_capture(p))
    chk("没有任何 STAT 行 => hard=1", hard, 1)

    # ---- ㉒ 端到端：main() 的 --report 写 UTF-8(BOM) 文件 + 退出码 ----
    tmpdir = tempfile.mkdtemp(prefix="verify_env_rv_selftest_")
    try:
        good_path = os.path.join(tmpdir, "cap_good.bin")
        bad_path = os.path.join(tmpdir, "cap_bad.bin")
        rep_good = os.path.join(tmpdir, "rep_good.txt")
        rep_bad = os.path.join(tmpdir, "rep_bad.txt")
        with open(good_path, "wb") as fh:
            fh.write(build_capture())
        p = default_plan()
        _tag(p, "stat0")["envrv"] = "arm"
        with open(bad_path, "wb") as fh:
            fh.write(build_capture(p))
        with contextlib.redirect_stdout(io.StringIO()):
            rc_good = main([good_path, "--report", rep_good])
            rc_bad = main([bad_path, "--report", rep_bad])
        chk("main() 正例退出码 0", rc_good, 0)
        chk("main() 反例退出码 1", rc_bad, 1)
        with open(rep_good, "rb") as fh:
            raw_good = fh.read()
        with open(rep_bad, "rb") as fh:
            raw_bad = fh.read()
        chk("--report 以 UTF-8 BOM 开头（PS 5.1 Get-Content -Encoding UTF8 才不花）",
            raw_good.startswith(b"\xef\xbb\xbf"), 1)
        tg = raw_good.decode("utf-8-sig")
        tb = raw_bad.decode("utf-8-sig")
        chk("正例报告含 I.1 PASS ... I.4 PASS 与 == RESULT: PASS",
            int(("I.1 PASS" in tg and "I.4 PASS" in tg
                 and "== RESULT: PASS" in tg)), 1)
        chk("反例报告含 I.1 FAIL 与 == RESULT: FAIL",
            int(("I.1 FAIL" in tb and "== RESULT: FAIL" in tb)), 1)
    finally:
        import shutil
        shutil.rmtree(tmpdir, ignore_errors=True)

    print("== selftest: %s ==" % ("PASS" if bad == 0 else "FAIL (%d)" % bad))
    return 0 if bad == 0 else 1


def _fmt_frame(f):
    return "seq=%d ns=%d ch=%d flags=0x%02X crc_ok=%s" % (
        f.get("seq", -1), f.get("ns", 0), f.get("ch", 0),
        f.get("flags", 0), f.get("crc_ok", False))


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("path", nargs="?")
    ap.add_argument("--report", default="",
                    help="把同一份报告另写一份 UTF-8 文件（board_regress 用：PS 5.1 抓 "
                         "native stdout 时按控制台编码解码，中文会花；写文件再 -Encoding "
                         "UTF8 读回来与代码页无关）")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args(argv)

    if a.selftest:
        return selftest()
    if not a.path:
        ap.error("要一个抓包文件（或 --selftest）")

    with open(a.path, "rb") as fh:
        buf = fh.read()
    if a.verbose:
        print("文件: %s（%d B）" % (a.path, len(buf)))
        good, badf, trunc = scan_frames(buf)
        for off, total, f in good + badf:
            print("  off=%-7d len=%-5d %s%s" % (
                off, total, _fmt_frame(f),
                "" if f.get("crc_ok") else "  <- 坏 CRC"))
        for off in trunc:
            print("  off=%-7d 截断帧" % off)
        if not (good or badf):
            print("  （一帧都没解出来；传的是 .txt 而不是 .bin？）")

    bad, lines, hard = judge(buf)
    for ln in lines:
        print(ln)
    if hard:
        result = ("== RESULT: 输入不足 —— 抓包里没有 I 段命令节（需要 NS/ENV 命令回显 + "
                  "`# STAT` 行；这一抓包跑过 NS 1024 → ENV 1 → CAP/PRE → STAT 吗？）")
        code = 2
    else:
        result = ("== RESULT: %s —— 预览包络走软核 I.1–I.4 四条契约%s"
                  % ("PASS" if bad == 0 else "FAIL (%d 条不过)" % bad,
                     "全过" if bad == 0 else "有不成立的"))
        code = 0 if bad == 0 else 1
    print(result)
    if a.report:
        # ★ utf-8-sig（带 BOM）：PS 5.1 的 `Get-Content -Encoding UTF8` 认 BOM，
        #   于是 board_regress 拿到的中文与代码页无关（native stdout 那条路会按
        #   控制台编码解码，cp936/65001 混用时必花）。
        with open(a.report, "w", encoding="utf-8-sig") as fh:
            fh.write("\n".join(lines + [result]) + "\n")
    return code


if __name__ == "__main__":
    sys.exit(main())
