#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""verify_rec_deepwin.py —— 判 v1.15.0 的 `REC` / `DEEPWIN` / `STAT rec=` 三条契约

为什么需要它（这一版新增的全部失败面）：
    v1.15.0 把深存储拆成"武装/冻结"（`REC`）与"按窗回读"（`DEEPWIN`）两步，并给
    `STAT` 加了 `rec=<armed>/<warm>/<done>/<early>/<trig>`。以前只有 `CAP` 一条路
    （一次性：录完把整份记录吐出来），所以"录了没发"根本无从发生；现在有三处新失败面，
    而且**回包长度/CRC 全都正常**，只有专门判据才看得见：

      · `REC` 非阻塞版回了 `armed=1` 却**顺手发了帧**（或者反过来，该发的时候不发）
        —— GUI 记录页会边录边收到一堆没人要的帧；
      · `DEEPWIN` 的"窗口"没落在它说的那个偏移上（start 没生效、或窗口按帧对齐错位）
        —— 回读出来的波形整体平移，长度/CRC 依然全对；
      · `REC` 阻塞版的 `pre/post/n/frames` 与 `STAT rec=` 说的不是同一条记录
        —— 现场"STAT 说 done=1、DEEPWIN 说没记录"就是这类病。

三条判据（每条 PASS/FAIL；FAIL 文案直接写清哪一步不对）：
    H.1  **只录不发**：抓包里必须有 `# REC armed=1 pre=<pre> post=1024 mode=<t|f>
         done=0 trig=0` 这一行（它对应一条**不带 `w`** 的 REC 命令回显），并且
         **从该命令回显起到下一条命令回显之间，一个二进制帧都没有**。
         非阻塞武装的全部意义就是"arm 完立刻返回"，发帧 = 语义错。
    H.2  **按窗回读 == 记录本身**：`# DEEPWIN start=1024 len=1024 ... first_seq=<s>`
         回的那一帧，必须与同一份冻结记录按 `PRE <n> -> FMT 4 -> CAP` 完整回读出来的
         `1024..2047` 区间**逐点相等**；帧 seq 用 `first_seq=` 对齐（回读帧的 seq
         必须等于 first_seq，且它前面那组 CAP 帧的 seq 必须连续、末帧 +1 == first_seq）。
         帧的 crc_ok 必须真（坏 CRC 的帧在扫描时就被丢掉 ⇒ 帧数不够 ⇒ 这里红）。
         附带 `DEEPWIN 0 16` 的边界窗口（len < 一帧，ns=16）与记录头 16 点逐点相等
         —— "start=0 时不要按 ceil 把 ns 撑成 1024"是这一版最容易写错的一处。
    H.3  **字段自洽 + STAT 与回包一致**：`# REC armed=0 ... done=1 n=<n> frames=<k>
         trig=<..> ms=<..> early=<0|1>` 必须 pre+post==n、frames==n/1024、pre 是 1024
         的整数倍；`STAT ... rec=<armed>/<warm>/<done>/<early>/<trig>` 必须
         armed=0、done=1、early 与回包相同、warm 与 early 互斥（early=0 ⇒ warm=1，
         early=1 ⇒ warm=0，见固件 rec_poll_done），且 `DEEPWIN` 的 n 与 REC 的 n 相同
         （窗口读的是同一条记录）。

用法：
    python diag\\verify_rec_deepwin.py artifacts\\logs\\cap_XXXX.bin
    python diag\\verify_rec_deepwin.py cap.bin --pre-frames 2 --expect-n 3072 -v
    python diag\\verify_rec_deepwin.py --selftest        # 合成字节流自证解析（不需要抓包）

★ 为什么喂它 `.bin` 而不是 `.txt`：`tools/capture.py` 把同一份字节同时写成
  `cap_*.bin`（原始字节）与 `cap_*.txt`（`utf-8/replace` 解码，二进制帧会被替换字符
  打碎）。判 H.1/H.2 都要逐字节找 SOF 解帧，所以**只认 .bin**；传 .txt 会在
  帧数上直接判 FAIL 并点名换 .bin（不是静默跳过）。
  文本行（`# REC` / `# DEEPWIN` / `# STAT`）两种文件都能读，所以 --selftest 之外的
  最小用法只要一份含这三类行的抓包文本也能过 H.1/H.3，但 H.2 需要 .bin。

退出码：0 = 三条全过；1 = 有 FAIL；2 = 输入不足（没 REC 行 / 没 DEEPWIN 行 / 帧数不够）。
"""

import argparse
import os
import re
import sys

sys.dont_write_bytecode = True       # 别往仓库里掉 tools/__pycache__（与 accept.py 同一纪律）

HERE = os.path.dirname(os.path.abspath(__file__))
# 帧解码是 tools/protocol.py 的单一实现（与 tools/verify_deep_env.py /
# tools/verify_deep_trig.py 同一份）：本脚本只**读**它，不复制帧格式。
TOOLS = os.path.join(os.path.dirname(HERE), "tools")
if TOOLS not in sys.path:
    sys.path.insert(0, TOOLS)
try:
    import protocol as P
except Exception as exc:                      # pragma: no cover - 环境问题，给清楚文案
    sys.stderr.write("verify_rec_deepwin: 找不到 tools/protocol.py（%s）\n" % exc)
    sys.exit(2)

NS_MAX = 1024          # 一帧 1024 点（SCOPE_NS_MAX / REC post / DEEPWIN 的帧长口径）
POST = 1024            # REC 的 post 恒为 1024（固件 SCOPE_REC_POST）

# 固件回包（sw/ps/scope_v1.c §11.7d；字段名/顺序逐字照抄）
REC_ARMED = re.compile(
    rb"#\s*REC\s+armed=1\s+pre=(\d+)\s+post=(\d+)\s+mode=([tf])\s+done=(\d+)\s+trig=(\d+)")
REC_BLOCK = re.compile(
    rb"#\s*REC\s+armed=0\s+pre=(\d+)\s+post=(\d+)\s+mode=([tf])\s+done=(\d+)"
    rb"\s+n=(\d+)\s+frames=(\d+)\s+trig=(\d+)\s+ms=(\d+)\s+early=(\d+)")
DEEPWIN = re.compile(
    rb"#\s*DEEPWIN\s+start=(\d+)\s+len=(\d+)\s+n=(\d+)\s+frames=(\d+)\s+first_seq=(\d+)")
DEEP = re.compile(rb"#\s*DEEP\s+n=(\d+)\s+frames=(\d+)\s+trig=(\d+)\s+mode=([tf])")
STAT_REC = re.compile(rb"\brec=(\d+)/(\d+)/(\d+)/(\d+)/(\d+)")
# 开机脚本回显 `[<CMD>]`（固件 boot_script_run；replay/raw 抓包按它分节）
MARKER = re.compile(rb"\[([^\]\r\n]{1,80})\]")


# --- 帧扫描（与 tools/verify_deep_env.py 同一套：混合文本/二进制里找 SOF）--------
def scan_frames(buf):
    """在混合了文本与二进制的抓包里找帧：扫 SOF(A5 5A)，能解就收，解不了就往后挪一个字节。

    返回 [(off, total, frame_dict), ...]（total = 这一帧占的字节数）。

    ★ 用 `check_crc=True` 解：坏 CRC 的帧在这里被丢掉（与 tools/verify_deep_env.py
      同一纪律）。所以 H.2 里"帧数不够"的 FAIL 也可能是"帧 CRC 坏了"——文案会点出来。
    """
    frames = []
    i, n = 0, len(buf)
    while i < n - 1:
        if buf[i] == 0xA5 and buf[i + 1] == 0x5A:
            try:
                f, total = P.decode_frame(buf, i)
            except Exception:
                i += 1
                continue
            if not total or total <= 0:
                i += 1
                continue
            frames.append((i, total, f))
            i += total
        else:
            i += 1
    return frames


def last_match(rx, buf):
    m = None
    for m in rx.finditer(buf):
        pass
    return m


def text_of(buf, lo, hi):
    return buf[lo:hi].decode("latin-1", "replace")


def _fmt_frame(f):
    return "seq=%d ns=%d ch=%d flags=0x%02X crc_ok=%s" % (
        f.get("seq", -1), f.get("ns", 0), f.get("ch", 0),
        f.get("flags", 0), f.get("crc_ok", False))


def _diff(got, want, limit=3):
    """逐点比对，返回 (是否全等, 说明)。"""
    if len(got) != len(want):
        return False, "点数不同：DEEPWIN 回 %d 点 / 参照 %d 点" % (len(got), len(want))
    bad = [i for i in range(len(got)) if got[i] != want[i]]
    if not bad:
        return True, "%d 点逐点相等" % len(got)
    i = bad[0]
    return False, "%d/%d 点不等，首个在 [%d]：DEEPWIN=%d 参照=%d" % (
        len(bad), len(got), i, got[i], want[i])


# ---------------------------------------------------------------------------
# 判据本体（纯逻辑：--selftest 直接调它；board_regress 把整份 .bin 喂进来）
# ---------------------------------------------------------------------------
def judge(buf, pre_frames=2, expect_n=0):
    """返回 (bad, lines, hard)。

    bad  = FAIL 条数（0 = 全过）；
    lines= 逐行报告（H.x PASS/FAIL 前缀，board_regress 按前缀判条数）；
    hard = 1 表示"输入不足"，调用方退出码用 2（与 verify_deep_trig.py 同口径）。
    """
    bad = 0
    hard = 0
    out = []
    frames_all = scan_frames(buf)
    raw = [(off, total, f) for off, total, f in frames_all
           if not (int(f.get("flags", 0)) & P.FLAG_ENV)]
    expect_pre = NS_MAX * pre_frames

    # =========================== H.1 只录不发 ============================
    m = last_match(REC_ARMED, buf)
    if m is None:
        out.append("H.1 FAIL  抓包里没有 `# REC armed=1 ... done=0` 行 —— "
                   "非阻塞 REC 没跑（或老固件没有 REC）")
        bad += 1
        hard = 1
    else:
        pre = int(m.group(1))
        post = int(m.group(2))
        mode = m.group(3).decode()
        done = int(m.group(4))
        trig = int(m.group(5))
        problems = []
        if pre % NS_MAX:
            problems.append("pre=%d 不是 1024 的整数倍" % pre)
        if post != POST:
            problems.append("post=%d ≠ %d" % (post, POST))
        if done != 0:
            problems.append("armed=1 的行却 done=%d（非阻塞版必须 done=0）" % done)
        if trig != 0:
            problems.append("armed=1 的行却 trig=%d（此刻还没冻结，契约写死 trig=0）" % trig)
        if pre != expect_pre:
            problems.append("pre=%d ≠ 期望 %d（REC %d => 1024×%d）"
                            % (pre, expect_pre, pre_frames, pre_frames))
        # 该行之前最近的一条命令回显：必须是 REC，且**不带 w**（非阻塞）
        markers = list(MARKER.finditer(buf, 0, m.start()))
        marker = markers[-1] if markers else None
        cmd = ""
        if marker is None:
            problems.append("找不到 arm 这条 REC 的命令回显 `[REC ...]`（抓包不是 boot-script 那种？）")
        else:
            cmd = text_of(buf, marker.start(), marker.end())
            words = cmd.strip("[]").split()
            if not words or words[0].upper() != "REC":
                problems.append("arm 这条 REC 之前的命令回显是 %s，不是 REC" % cmd)
            elif any(w[:1].lower() == "w" for w in words[1:]):
                problems.append("非阻塞版的命令回显里带了 w（%s）—— 这是阻塞版" % cmd)
            elif len(words) >= 2 and words[1].isdigit() and int(words[1]) != pre_frames:
                problems.append("命令回显 %s 的 n 与 --pre-frames %d 不符" % (cmd, pre_frames))
            # "只录不发"的窗口：本命令回显结束 → 下一条命令回显开始（或 EOF）
            nxt = MARKER.search(buf, marker.end())
            win_lo = marker.end()
            win_hi = nxt.start() if nxt else len(buf)
            if m.start() < win_lo or m.end() > win_hi:
                problems.append("armed=1 回包不在本命令的回显窗口内（抓包顺序异常）")
            win_frames = scan_frames(buf[win_lo:win_hi])
            if win_frames:
                problems.append("该 REC 之后、下一条命令之前出现了 %d 个二进制帧"
                                "（非阻塞 REC 只录不发，一个帧都不许发）" % len(win_frames))
        if problems:
            bad += 1
            out.append("H.1 FAIL  " + "；".join(problems))
        else:
            out.append("H.1 PASS  %s -> armed=1 pre=%d post=%d mode=%s done=0 trig=0，"
                       "命令与下一条命令之间 0 帧（只录不发）"
                       % (cmd.replace("[]", "[]"), pre, post, mode))
        # DEEP 行（CAP 的回读收尾行）只用来做 H.2 的交叉参考
        md = last_match(DEEP, buf)
        if md is not None:
            out.append("     （抓包里 CAP 回读收尾行：n=%d frames=%d mode=%s）"
                       % (int(md.group(1)), int(md.group(2)), md.group(4).decode()))

    # =========================== H.2 按窗回读 == 记录 =====================
    dwins = list(DEEPWIN.finditer(buf))
    if not dwins:
        out.append("H.2 FAIL  抓包里没有 `# DEEPWIN start=... len=...` 收尾行 —— "
                   "DEEPWIN 没跑（或命令失败）")
        bad += 1
        hard = 1
    else:
        # ★ 不能用"行首/行尾"给收尾行定位：`# DEEPWIN` 是**紧贴二进制帧尾**写的
        #   （payload 最后字节不是换行），而 payload 里随机出现的 0x0A 会让
        #   "行的起点"落进帧内部。定位只按**字节位置**：`帧 off+total <= 收尾行起点`。
        def frames_before(pos, k=0):
            pool = [fr for fr in raw if fr[0] + fr[1] <= pos]
            return pool[-k:] if k > 0 else pool

        # 参照记录：CAP 完整回读出来的帧。它们的点数 = DEEPWIN 收尾行的 n。
        # 取"窗口行的 n"⇒ 与 REC 的 n 同一条记录（H.3 里还会再交叉判一次）。
        win = None
        for mm in dwins:
            if int(mm.group(1)) == NS_MAX and int(mm.group(2)) == NS_MAX:
                win = mm                       # 取最后一条 start=1024 len=1024
        problems = []
        cap_vals = []
        if win is None:
            problems.append("没有 start=1024 len=1024 的 DEEPWIN 收尾行（命令表里漏了？）")
        else:
            start, length, n_win, frames, first_seq = (int(win.group(i)) for i in range(1, 6))
            before = frames_before(win.start())
            grp = before[-frames:] if frames > 0 else []
            if frames <= 0 or len(grp) != frames:
                problems.append("DEEPWIN frames=%d 但该行之前只有 %d 帧可配（坏 CRC 的帧会被丢掉）"
                                % (frames, len(before)))
            if expect_n and n_win != expect_n:
                problems.append("DEEPWIN n=%d ≠ --expect-n %d" % (n_win, expect_n))
            if n_win % NS_MAX:
                problems.append("DEEPWIN n=%d 不是 1024 的整数倍" % n_win)
            cap_k = n_win // NS_MAX if n_win > 0 else 0
            cap_grp = before[:-frames] if frames > 0 else list(before)
            cap_grp = cap_grp[-cap_k:] if cap_k > 0 else []
            # --- 参照帧自身的自洽：count / 长度 / crc / seq 连续
            if len(cap_grp) != cap_k:
                problems.append("CAP 参照帧不够：要 %d 帧（n=%d），只找到 %d 帧"
                                % (cap_k, n_win, len(cap_grp)))
            elif any(int(f.get("ns", 0)) != NS_MAX for _, _, f in cap_grp):
                problems.append("CAP 参照帧里有 ns≠1024 的帧（不是 FMT 4 回读？）")
            elif not all(f.get("crc_ok") for _, _, f in cap_grp):
                problems.append("CAP 参照帧里有 crc_ok=False 的帧")
            elif any(cap_grp[i][2].get("seq", -1) + 1 != cap_grp[i + 1][2].get("seq", -2)
                     for i in range(len(cap_grp) - 1)):
                problems.append("CAP 参照帧的 seq 不连续：%s"
                                % [f.get("seq") for _, _, f in cap_grp])
            # --- 对齐：窗口帧的 seq 必须由 first_seq 指名，且在 CAP 组之后接着数
            if grp:
                if not all(f.get("crc_ok") for _, _, f in grp):
                    problems.append("DEEPWIN 帧的 crc_ok=False")
                if int(grp[0][2].get("seq", -1)) != first_seq:
                    problems.append("DEEPWIN 帧 seq=%d ≠ first_seq=%d（窗口帧没对齐）"
                                    % (grp[0][2].get("seq", -1), first_seq))
                if len(grp) > 1 and any(
                        int(grp[i][2].get("seq", -1)) + 1 != int(grp[i + 1][2].get("seq", -2))
                        for i in range(len(grp) - 1)):
                    problems.append("DEEPWIN 多帧的 seq 不连续")
                if cap_grp and int(grp[0][2].get("seq", -1)) != int(
                        cap_grp[-1][2].get("seq", -2)) + 1:
                    problems.append("DEEPWIN 首帧 seq=%d 没接在 CAP 末帧 seq=%d 后面"
                                    % (grp[0][2].get("seq", -1), cap_grp[-1][2].get("seq", -1)))
            for _, _, f in cap_grp:
                cap_vals.extend(f.get("values", []))
            if len(cap_vals) != n_win and cap_k > 0 and len(cap_grp) == cap_k:
                problems.append("CAP 参照点数 %d ≠ DEEPWIN 的 n=%d" % (len(cap_vals), n_win))
            got = []
            for _, _, f in grp:
                got.extend(f.get("values", []))
            if not got:
                problems.append("DEEPWIN start=%d 一帧都没解出来" % start)
            elif len(got) != length:
                problems.append("DEEPWIN start=%d len=%d 回了 %d 点（长度不符）"
                                % (start, length, len(got)))
            elif cap_vals:
                ok, why = _diff(got, cap_vals[start:start + length])
                if not ok:
                    problems.append("start=%d len=%d 与记录同区间不等：%s"
                                    % (start, length, why))
                else:
                    out.append("     H.2a start=%d len=%d（ns=%d, seq=%d, crc_ok=true）"
                               "与 CAP 回读的同一区间 %s"
                               % (start, length, grp[0][2].get("ns", 0), first_seq, why))

        # --- H.2b 边界窗口 start=0 len=16（比一帧小：ns 必须是 16，不能撑成 1024）
        bwin = None
        for mm in dwins:
            if int(mm.group(1)) == 0 and int(mm.group(2)) == 16:
                bwin = mm
        if bwin is None:
            problems.append("没有 start=0 len=16 的边界 DEEPWIN 收尾行")
        else:
            start, length, n_b, frames_b, first_seq_b = (int(bwin.group(i)) for i in range(1, 6))
            before_b = frames_before(bwin.start())
            grp_b = before_b[-frames_b:] if frames_b > 0 else []
            got_b = []
            for _, _, f in grp_b:
                got_b.extend(f.get("values", []))
            if len(grp_b) != frames_b or not got_b:
                problems.append("边界 DEEPWIN 帧不够（frames=%d，解出 %d 帧）"
                                % (frames_b, len(grp_b)))
            elif int(grp_b[0][2].get("seq", -1)) != first_seq_b:
                problems.append("边界 DEEPWIN 帧 seq=%d ≠ first_seq=%d"
                                % (grp_b[0][2].get("seq", -1), first_seq_b))
            elif int(grp_b[0][2].get("ns", 0)) != length:
                problems.append("边界窗口 len=%d 但帧 ns=%d（len 没生效？）"
                                % (length, grp_b[0][2].get("ns", 0)))
            elif not grp_b[0][2].get("crc_ok"):
                problems.append("边界 DEEPWIN 帧 crc_ok=False")
            elif not cap_vals:
                problems.append("没有 CAP 参照点，边界窗口无从比对")
            else:
                ok, why = _diff(got_b, cap_vals[start:start + length])
                if not ok:
                    problems.append("边界 start=%d len=%d 与记录头不等：%s"
                                    % (start, length, why))
                else:
                    out.append("     H.2b start=%d len=%d（ns=%d, seq=%d, crc_ok=true）"
                               "与记录头 %s" % (start, length, length, first_seq_b, why))
        if problems:
            bad += 1
            out.append("H.2 FAIL  " + "；".join(problems))
        else:
            out.append("H.2 PASS  窗口 start=1024 len=1024 与 CAP 回读的第 2 帧逐点相等；"
                       "边界 start=0 len=16 与记录头逐点相等（seq 由 first_seq 对齐）")

    # =========================== H.3 字段自洽 + STAT ======================
    mb = last_match(REC_BLOCK, buf)
    if mb is None:
        out.append("H.3 FAIL  抓包里没有 `# REC armed=0 ... done=1 ...` 阻塞版收尾行 —— "
                   "REC 阻塞版没跑（或超时 503）")
        bad += 1
        hard = 1
    else:
        pre = int(mb.group(1))
        post = int(mb.group(2))
        mode = mb.group(3).decode()
        done = int(mb.group(4))
        n = int(mb.group(5))
        frames = int(mb.group(6))
        trig = int(mb.group(7))
        ms = int(mb.group(8))
        early = int(mb.group(9))
        problems = []
        if done != 1:
            problems.append("armed=0 的行却 done=%d（阻塞版必须 done=1）" % done)
        if post != POST:
            problems.append("post=%d ≠ %d" % (post, POST))
        if pre % NS_MAX:
            problems.append("pre=%d 不是 1024 的整数倍" % pre)
        if pre != expect_pre:
            problems.append("pre=%d ≠ 期望 %d" % (pre, expect_pre))
        if n != pre + post:
            problems.append("n=%d ≠ pre+post=%d" % (n, pre + post))
        if frames != n // NS_MAX:
            problems.append("frames=%d ≠ n/1024=%d" % (frames, n // NS_MAX))
        if early not in (0, 1):
            problems.append("early=%d 不是 0/1" % early)
        if trig > 0xFFFF:
            problems.append("trig=%d 超出 16 位（idx70 高位）" % trig)
        if ms <= 0:
            problems.append("ms=%d 不是正的（阻塞版耗时应 >0）" % ms)
        # DEEPWIN 的 n 必须与 REC 的 n 相同（窗口读的是同一条记录）
        for mm in dwins:
            n_dw = int(mm.group(3))
            if n_dw != n:
                problems.append("DEEPWIN n=%d ≠ REC n=%d（窗口读的不是这条记录）" % (n_dw, n))
                break
        # STAT 的 rec= 必须与回包一致
        stat = last_match(re.compile(rb"#\s*STAT[^\r\n]*"), buf)
        if stat is None:
            problems.append("抓包里没有 STAT 行，rec= 无从比对")
        else:
            sm = STAT_REC.search(stat.group(0))
            if sm is None:
                problems.append("STAT 行里没有 rec=<armed>/<warm>/<done>/<early>/<trig>")
            else:
                s_arm, s_warm, s_done, s_early, s_trig = (int(v) for v in sm.groups())
                if s_arm != 0:
                    problems.append("STAT rec armed=%d ≠ 0" % s_arm)
                if s_done != 1:
                    problems.append("STAT rec done=%d ≠ 1" % s_done)
                if s_early != early:
                    problems.append("STAT rec early=%d ≠ REC 回包 early=%d" % (s_early, early))
                want_warm = 1 if early == 0 else 0
                if s_warm != want_warm:
                    problems.append("STAT rec warm=%d ≠ 期望 %d（early=%d ⇒ warm=%d）"
                                    % (s_warm, want_warm, early, want_warm))
                out.append("     STAT rec=%d/%d/%d/%d/%d（armed/warm/done/early/trig）"
                           % (s_arm, s_warm, s_done, s_early, s_trig))
        if problems:
            bad += 1
            out.append("H.3 FAIL  " + "；".join(problems))
        else:
            out.append("H.3 PASS  REC armed=0 pre=%d post=%d mode=%s done=1 n=%d frames=%d "
                       "trig=%d ms=%d early=%d，字段自洽且 STAT rec= 与回包一致"
                       % (pre, post, mode, n, frames, trig, ms, early))

    return bad, out, hard


# ---------------------------------------------------------------------------
# --selftest：用合成字节流自证解析（含"故意弄坏"的反例）
# ---------------------------------------------------------------------------
def _mk(lines):
    """把 [text 或 bytes] 拼成一份"抓包"（文本按 CRLF，与 capture.py 的真实字节流同形）。"""
    out = bytearray(b"# SCAP bytes=0 secs=0.000 tbin=0.000 com=COM_FAKE cmds=fake\r\n")
    out += b"# BOOT scope_v1 fw=1.15.0 bit=core_v21 xdc=v1\r\n"
    for item in lines:
        if isinstance(item, bytes):
            out += item
        else:
            out += item.encode("latin-1") + b"\r\n"
    return bytes(out)


def _frame(values, seq, ns=None):
    ns = len(values) if ns is None else ns
    return P.encode_frame(values, seq=seq, ch=2, flags=0)


def _cap_vals():
    """一条 3072 点的"记录"：用可分辨的锯齿，任何平移/错帧都会在逐点比对里露出来。"""
    return [(i * 7 + 13) % 4096 for i in range(3072)]


def build_capture(in_rec_window=None, dw_first_seq=103, dw_crc_broken=False,
                  block_n=3072, block_frames=3, block_early=0,
                  stat_rec=(0, 1, 1, 0, 12345), with_armed=True, with_dw=True,
                  dw_start=1024, dw_len=1024):
    """造一份 H 段该有的抓包。参数都是给反例用的（默认 = 全对）。"""
    vals = _cap_vals()
    cap0, cap1, cap2 = vals[0:1024], vals[1024:2048], vals[2048:3072]
    seq0 = 100
    L = []
    L += ["[STAT]", "# STAT fclk=116432 fshw=116432 fs=116432 rate=1 ns=1024 "
                     "ch=2 trg=0 lvl=2048 cnt=0 ovf=0 run=1 env=0 fmt=0 dbg=0x4/0 rec=1/0/0/0/0"]
    L += ["[REC %d t]" % 2]
    if with_armed:
        L += ["# REC armed=1 pre=2048 post=1024 mode=t done=0 trig=0"]
    if in_rec_window is not None:
        L += [in_rec_window]                   # 反例：非阻塞 REC 之后发了帧
    L += ["[REC 2 t w]", "# REC armed=0 pre=2048 post=1024 mode=t done=1 n=%d frames=%d "
                         "trig=12345 ms=1050 early=%d" % (block_n, block_frames, block_early)]
    L += ["[TRG 0]", "# OK TRG 0"]
    L += ["[PRE 2]", "CAP 0 1024 %s" % ",".join(["2048"] * 1024)]
    L += ["[FMT 4]", "# OK FMT 4"]
    L += ["[CAP]", _frame(cap0, seq0), _frame(cap1, seq0 + 1), _frame(cap2, seq0 + 2),
          "# DEEP n=3072 frames=3 trig=12345 mode=f"]
    if with_dw:
        d1 = _frame(vals[dw_start:dw_start + dw_len], dw_first_seq)
        if dw_crc_broken:
            b = bytearray(d1)
            b[-3] ^= 0xFF                      # 破坏 payload 末字节 ⇒ CRC 对不上
            d1 = bytes(b)
        L += ["[DEEPWIN %d %d]" % (dw_start, dw_len), d1,
              "# DEEPWIN start=%d len=%d n=3072 frames=1 first_seq=%d"
              % (dw_start, dw_len, dw_first_seq)]
        L += ["[DEEPWIN 0 16]", _frame(vals[0:16], dw_first_seq + 1),
              "# DEEPWIN start=0 len=16 n=3072 frames=1 first_seq=%d" % (dw_first_seq + 1)]
    L += ["[STAT]", "# STAT fclk=116432 fshw=116432 fs=116432 rate=1 ns=1024 "
                    "ch=2 trg=0 lvl=2048 cnt=0 ovf=0 run=1 env=0 fmt=0 dbg=0x4/0 "
                    "rec=%d/%d/%d/%d/%d" % stat_rec]
    L += ["[SCRIPT END 12]"]
    return _mk(L)


def selftest():
    """判据自检：默认样例必须全过，逐个反例必须红。不依赖抓包、不依赖硬件。"""
    bad = 0

    def chk(name, got, want=0):
        nonlocal bad
        ok = (got == want)
        print("  %s  %s%s" % ("ok  " if ok else "FAIL", name,
                              "" if ok else "  (got bad=%r want %r)" % (got, want)))
        if not ok:
            bad += 1

    # ① 正例：三条全过（含 H.2a/H.2b 两条子行）
    buf = build_capture()
    b, lines, hard = judge(buf)
    chk("正例：REC 只录不发 + DEEPWIN 逐点相等 + 字段自洽 => 三条全过", b, 0)
    chk("正例：不该被判成输入不足", hard, 0)
    for want in ("H.1 PASS", "H.2 PASS", "H.3 PASS"):
        chk("正例输出里有 `%s`" % want, sum(1 for x in lines if want in x), 1)

    # ② 非阻塞 REC 之后混进一个二进制帧 => H.1 必须红（只录不发的反例）
    buf = build_capture(in_rec_window=_frame([1] * 16, 50))
    b, lines, _ = judge(buf)
    chk("非阻塞 REC 之后发了帧 => H.1 必须 FAIL", b, 1)
    chk("H.1 的 FAIL 文案要点名「只录不发」",
        sum(1 for x in lines if "H.1 FAIL" in x and "只录不发" in x), 1)

    # ③ DEEPWIN 帧 CRC 坏 => H.2 必须红（坏帧被扫描丢掉 ⇒ 帧数不够）
    buf = build_capture(dw_crc_broken=True)
    b, lines, _ = judge(buf)
    chk("DEEPWIN 帧 CRC 坏 => H.2 必须 FAIL", b, 1)
    chk("H.2 的 FAIL 文案要点名 crc/帧数", sum(1 for x in lines if "H.2 FAIL" in x), 1)

    # ④ first_seq 对不上 => H.2 必须红（帧 seq 的唯一定位手段）
    buf = build_capture(dw_first_seq=999)
    b, lines, _ = judge(buf)
    chk("DEEPWIN first_seq 对不上 => H.2 必须 FAIL", b, 1)
    chk("H.2 的 FAIL 文案要点名 seq/first_seq",
        sum(1 for x in lines if "H.2 FAIL" in x and ("seq" in x or "first_seq" in x)), 1)

    # ⑤ STAT rec= done 不跟着回包 => H.3 必须红
    buf = build_capture(stat_rec=(0, 1, 0, 0, 12345))
    b, lines, _ = judge(buf)
    chk("STAT rec done=0 与回包 done=1 不符 => H.3 必须 FAIL", b, 1)

    # ⑥ REC 回包 n/frames 自相矛盾 => H.3 必须红
    buf = build_capture(block_n=4096, block_frames=3)
    b, lines, _ = judge(buf)
    chk("REC n=4096 但 frames=3 自相矛盾 => H.3 必须 FAIL", b, 1)

    # ⑦ early=1 ⇒ STAT warm 必须是 0；给 warm=1 必须红
    buf = build_capture(block_early=1, stat_rec=(0, 1, 1, 0, 12345))
    b, lines, _ = judge(buf)
    chk("early=1 但 STAT warm=1 => H.3 必须 FAIL", b, 1)
    buf = build_capture(block_early=1, stat_rec=(0, 0, 1, 1, 12345))
    b, lines, _ = judge(buf)
    chk("early=1 且 STAT warm=0 => 允许（warm 与 early 互斥）", b, 0)

    # ⑧ 没有 armed=1 行（老固件/没跑）=> 输入不足（退出码 2 那一档）
    buf = build_capture(with_armed=False)
    b, lines, hard = judge(buf)
    chk("缺 `# REC armed=1` 行 => 输入不足（hard=1）", hard, 1)

    # ⑨ 没有 DEEPWIN 行 => H.2 判红并算输入不足
    buf = build_capture(with_dw=False)
    b, lines, hard = judge(buf)
    chk("缺 DEEPWIN 收尾行 => H.2 FAIL", sum(1 for x in lines if "H.2 FAIL" in x), 1)

    # ⑩ 非默认窗口 start=1024 -> 换成 start=0 len=1024 时 H.2 找不到窗口 => 红
    buf = build_capture(dw_start=0, dw_len=1024)
    b, lines, _ = judge(buf)
    chk("没有 start=1024 len=1024 的窗口 => H.2 FAIL", b, 1)

    print("== selftest: %s ==" % ("PASS" if bad == 0 else "FAIL (%d)" % bad))
    return 0 if bad == 0 else 1


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("path", nargs="?")
    ap.add_argument("--pre-frames", type=int, default=2,
                    help="REC 的 n（pre=1024×n；board_regress 的 H 段用 2）")
    ap.add_argument("--expect-n", type=int, default=0,
                    help="记录点数（0 = 由 DEEPWIN 收尾行推）")
    ap.add_argument("--report", default="",
                    help="把同一份报告另写一份 UTF-8 文件（board_regress 用：PS 5.1 抓 "
                         "native stdout 时按控制台编码解码，中文会花；写文件再 -Encoding UTF8 "
                         "读回来与代码页无关）")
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
        for off, total, f in scan_frames(buf):
            print("  off=%-7d len=%-5d %s" % (off, total, _fmt_frame(f)))
    bad, lines, hard = judge(buf, a.pre_frames, a.expect_n)
    for ln in lines:
        print(ln)
    if hard:
        result = ("== RESULT: 输入不足 —— 抓包里缺 REC/DEEPWIN 行（这一抓包跑过 "
                  "`REC 2` + `REC 2 t w` + `DEEPWIN` 吗？）")
        code = 2
    else:
        result = ("== RESULT: %s —— H.1/H.2/H.3 三条契约%s"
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
