#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: MIT
"""protocol.py -- 串口协议 v1 的编解码（文本 / CSV / 二进制四档），纯标准库。

对应 SPEC.md §4 与 docs/协议_v1.md §3：

  1. 文本档  `<CMD> [args]\\n`（<=64 B, ASCII），回复以 `# ` 开头，出错 `# ERR <code> <msg>`
  2. CSV 档  `CAP <seq> <n> v0,v1,...,v{n-1}\\n`，值域 0..4095 十进制
  3. 二进制档（FMT 1）
        A5 5A | ver(1)=1 | seq(4,LE) | ns(2,LE) | ch(1) | flags(1)
              | payload(ns*2,LE) | crc16(2,LE)
     flags: bit0 包络(MIN-MAX 交错) / bit1 触发帧 / bit2 溢出
     crc16: CCITT-FALSE, init=0xFFFF, poly=0x1021, 覆盖 ver..payload 末尾
  4. 二进制档新两档（v3.3 / W1 链路，docs/协议_v1.md §3.5/§3.6）：
        FMT 2  flags.bit3=1  payload = ceil(12*ns/8) 字节，12 bit **LSB-first** 打包
        FMT 3  flags.bit4=1  payload = RVZ 压缩流（4*len 字节，长度自带；版本字节 b2
               区分 v1（52 5A 01 20，32 样本块 × 32 块）与 v2（52 5A 02 40，16 样本块 × 64 块
               + 块内逃逸 24 B 原值））
        FMT 5  flags.bit3=1 **且** bit5=1  payload 与 FMT 2 逐位相同（12 bit 打包），
               只是 bit5 标明"这 1024 点是 256 相位步重建的 ETS 视图"（encoding="pack12-ets"）
        三档的 ns 字段都仍是**样本数**（1024），CRC16 的位置随 payload 长度移动。

本模块不 import Qt、不打开串口、不碰文件系统；被 scope_serial.py / board_flash.py 共用。
自测：`python tools/protocol.py`（返回码 0/1）。
"""

from __future__ import print_function

import hashlib
import struct
import sys

# ---- 常量（与 SPEC §4 一一对应） -------------------------------------------

SOF0 = 0xA5
SOF1 = 0x5A
SOF = b"\xA5\x5A"
FRAME_VER = 0x01

HDR_LEN = 11          # A5 5A ver seq4 ns2 ch1 flags1
CRC_LEN = 2
OVERHEAD = HDR_LEN + CRC_LEN

MAX_NS = 1024         # SPEC：一帧 <=1024 点
MAX_NS_HARD = 4096    # 解析器防御上限（坏长度直接判坏帧，不预分配大内存）

FLAG_ENV = 0x01       # bit0 包络（MIN/MAX 交错）
FLAG_TRIG = 0x02      # bit1 触发帧
FLAG_OVF = 0x04       # bit2 溢出
FLAG_PACK12 = 0x08    # bit3 FMT 2：payload 是 12 bit LSB-first 打包
FLAG_RVZ = 0x10       # bit4 FMT 3：payload 是 RVZ 压缩流（v1 或 v2，看流头版本字节）
FLAG_SPEC = 0x80
SPECTRUM_META = struct.Struct("<IHH")
FLAG_MEAS = 0x40
PREVIEW_MEASURE = struct.Struct("<4H2IH2B")
PREVIEW_FIELDS = ("min", "max", "mean_q4", "rms_q4", "fs", "f_mhz",
                  "input_ns", "engine", "measured_fs")
FLAG_ETS = 0x20       # bit5 FMT 5：ETS 放大视图（**必须与 bit3 同现**，见 §3.5/§3.8）

# RVZ-v1（规格 §4，三边逐位一致）
RVZ_MAGIC = b"RZ"     # 0x52 0x5A
RVZ_VERSION = 0x01
RVZ_BLOCKS = 32
RVZ_BLOCK_LEN = 32
RVZ_W_MAX = 14
RVZ_NS = 1024
RVZ_HDR_LEN = 8       # "RZ" ver blocks N(2) reserved(2)

# RVZ-v2（规格 §11）：块 32→16 + 块内逃逸；流头同构，只换版本/块数
RVZ_VERSION_V2 = 0x02
RVZ2_BLOCKS = 64
RVZ2_BLOCK_LEN = 16
RVZ2_W_MAX = 9        # 非逃逸块的位宽上限（w > 9 必须走逃逸）
RVZ2_ESC_BITS = 12    # 逃逸块 = 16 个 12 bit 原值
RVZ2_ESC_FLAG = 0x80  # 块头 bit7 = 逃逸
RVZ2_ESC_SIZE = RVZ2_BLOCK_LEN * RVZ2_ESC_BITS // 8   # 24 B

FS_HW = 115740        # H1: fclk/312 = 36111110/312，写死必须带注释
FCLK = 36111110

MAX_CMD_BYTES = 64    # SPEC §3：命令 <=64 字节
MAX_LINE = 8192       # 文本行防御上限

# ---- 协议细节里两处数字互相矛盾，这里只做"不猜"的处理 ----------------------
# SPEC §4 写 "ENV 1 后每帧 256 对 MIN/MAX（512 字节）"，但 12 bit 采样下
# 256 对 = 512 个 uint16 = 1024 字节，两者不能同时成立。
# 本模块按帧头 ns 字段驱动解析：payload 恒为 ns 个 LE16。
#   - flags.bit0=1 时把 payload 当作交错 (min,max) 对，bin 数 = ns//2；
#   - 所以 ns=256 -> 128 对 / 512 B（对齐 SPEC 的"512 字节"），
#     ns=512 -> 256 对 / 1024 B（对齐 SPEC 的"256 对"）。
# 固件发哪种都能解析，README 里有说明。


class FrameError(Exception):
    """帧解析失败基类。"""


class NeedMoreData(FrameError):
    """缓冲区不足，等更多字节（不是坏帧）。"""


class BadSOF(FrameError):
    """前导不是 A5 5A。"""


class BadLength(FrameError):
    """ns 字段越界或不自洽。"""


class BadCRC(FrameError):
    """CRC 校验失败。"""


class RvzError(FrameError):
    """RVZ 流不成立。`code` = 规格 §4/§11 的五个负码（与固件 rvz_decode 逐条对应）：
      -1 魔数（不是 'R''Z'）   -2 版本（不是 1 / 2）   -3 块数（v1!=32 / v2!=64）
      -4 长度（头太短 / N != 1024 / 某块负载越界）
      -5 位宽（v1: w > 14；v2: 块头保留位非 0、非逃逸 w > 9、逃逸块 w != 12）
    与固件不同的是：**Python 侧也会在"帧边界"用这些码**（FMT 3 的 payload 长度
    是自描述的，解析它的时候就要先验魔数/版本/块数/位宽，见 rvz_payload_size()）。
    """

    NAMES = {-1: "magic", -2: "version", -3: "blocks", -4: "length", -5: "width"}

    def __init__(self, code, detail=""):
        self.code = int(code)
        msg = "rvz err %d (%s)" % (self.code, self.NAMES.get(self.code, "?"))
        if detail:
            msg += ": " + detail
        FrameError.__init__(self, msg)


# ---- CRC -------------------------------------------------------------------

def crc16_ccitt(data, init=0xFFFF, poly=0x1021):
    """CRC16-CCITT-FALSE（MSB first，无反转，xorout=0）。"""
    crc = init & 0xFFFF
    for byte in bytearray(data):
        crc ^= (byte << 8) & 0xFFFF
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ poly) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc & 0xFFFF


def bit_reverse16(value):
    """辅助：验证"反射"变体不会被误用（自测用）。"""
    out = 0
    for i in range(16):
        if value & (1 << i):
            out |= 1 << (15 - i)
    return out


def crc32_ieee(data):
    """CRC-32/ISO-HDLC（反射，poly=0xEDB88320，init/xorout 全 F，即 zlib.crc32）。"""
    crc = 0xFFFFFFFF
    for byte in bytearray(data):
        crc ^= byte
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xEDB88320
            else:
                crc >>= 1
    return (~crc) & 0xFFFFFFFF


# ---- FMT 2：12 bit LSB-first 打包（docs/协议_v1.md §3.5）---------------------
# 位流 = v0 | v1<<12 | v2<<24 | ...；1024 点 ⇒ 1536 B。没有差分、没有 RLE：
# 这一档的全部价值是"1.5 B/样本 + 解码是纯移位 + 不依赖 W7 位流"。

def pack12(values):
    """把 12 位样本序列按 LSB-first 紧打包成字节串（固件 frame_bin_pack12 的镜像）。"""
    acc = 0
    nbits = 0
    out = bytearray()
    for value in values:
        acc |= (int(value) & 0xFFF) << nbits
        nbits += 12
        while nbits >= 8:
            out.append(acc & 0xFF)
            acc >>= 8
            nbits -= 8
    if nbits:
        out.append(acc & 0xFF)
    return bytes(out)


def unpack12(payload, ns):
    """pack12 的逆变换；返回 ns 个 0..4095 的样本。长度不对抛 BadLength。"""
    ns = int(ns)
    if ns < 0:
        raise BadLength("ns=%d < 0" % ns)
    need = (ns * 12 + 7) // 8
    if len(payload) < need:
        raise BadLength("FMT2 payload %d B < need %d B for ns=%d"
                        % (len(payload), need, ns))
    if ns == 0:
        return []
    chunk = int.from_bytes(bytes(payload[:need]), "little")
    return [(chunk >> (i * 12)) & 0xFFF for i in range(ns)]


# ---- FMT 3：RVZ-v1（docs/规格_W7软核压缩.md §4，位精确）---------------------
# 字节流：
#   b0..b1  "RZ"      b2 ver=1      b3 blocks=0x20
#   b4..b5  N=1024 小端              b6..b7 reserved=0
#   32 个块：1 字节 w（0..14）+ 4*w 字节（32 个残差，各 w 位，LSB-first）
# 残差：i==0  r=v[0]；i==1  r=zz(v1-v0)；i>=2  p=2*v[i-1]-v[i-2]; r=zz(v[i]-p)
# 注意 8+32+4*sum(w) 天然是 4 的倍数，所以"末尾补零到 4 字节对齐"实际上从不补。

def rvz_zz(d):
    """zig-zag 正变换：d>=0 → 2d，d<0 → -2d-1。"""
    d = int(d)
    return 2 * d if d >= 0 else (-2 * d - 1)


def rvz_unzz(r):
    """zig-zag 逆变换（与固件 rvz_unzz 逐位一致）。"""
    r = int(r)
    return -(r + 1) // 2 if (r & 1) else (r >> 1)


def rvz_residual(values, i):
    """第 i 个样本（**全局**样本号）的残差 r。"""
    if i == 0:
        return int(values[0]) & 0xFFF
    if i == 1:
        return rvz_zz((int(values[1]) & 0xFFF) - (int(values[0]) & 0xFFF))
    p = 2 * int(values[i - 1]) - int(values[i - 2])
    return rvz_zz((int(values[i]) & 0xFFF) - p)


def rvz_encode(values):
    """RVZ-v1 参考编码器（与固件 SCOPE_HOST_TEST 的 rvz_encode 逐字节一致）。

    只在主机自测/假软核里用；板子上编码是 W7 软核的活。
    """
    vals = [int(v) & 0xFFF for v in values]
    if len(vals) != RVZ_NS:
        raise BadLength("RVZ 要求 %d 点，实际 %d" % (RVZ_NS, len(vals)))
    out = bytearray(RVZ_MAGIC)
    out.append(RVZ_VERSION)
    out.append(RVZ_BLOCKS)
    out += struct.pack("<H", RVZ_NS)
    out += b"\x00\x00"
    for b in range(RVZ_BLOCKS):
        rs = []
        maxr = 0
        for j in range(RVZ_BLOCK_LEN):
            r = rvz_residual(vals, b * RVZ_BLOCK_LEN + j)
            rs.append(r)
            if r > maxr:
                maxr = r
        w = maxr.bit_length()          # 0 位当且仅当整块残差全 0
        if w > RVZ_W_MAX:
            raise RvzError(-5, "w=%d" % w)
        out.append(w)
        chunk = 0
        for j, r in enumerate(rs):
            chunk |= r << (j * w)
        out += chunk.to_bytes(4 * w, "little")
    return bytes(out)


def rvz_payload_size(buf, offset=0):
    """按 RVZ 流自己的自描述结构算出 payload 总字节数（帧边界解析用）。

    FMT 3 的帧头**没有** payload 长度字段（ns 仍是样本数），所以接收侧必须先
    解析压缩流自己的 8 字节头 + 每个块的头才知道 CRC16 落在哪。这也是本格式
    能"零额外开销"的原因：长度信息本来就在流里。
    **版本字节决定布局**：0x01 = v1（32 块，1 字节 w + 4w 字节），
    0x02 = v2（64 块，1 字节块头 + 2w 或 24 字节）。
    数据不够抛 NeedMoreData；流头不成立抛 RvzError(-1..-5)。
    """
    view = memoryview(buf)
    avail = len(view) - offset
    if avail < RVZ_HDR_LEN:
        raise NeedMoreData("need %d bytes for RVZ header" % RVZ_HDR_LEN)
    if view[offset] != RVZ_MAGIC[0] or view[offset + 1] != RVZ_MAGIC[1]:
        raise RvzError(-1, "got %02X %02X" % (view[offset], view[offset + 1]))
    ver = view[offset + 2]
    if ver == RVZ_VERSION:
        return _rvz_size_v1(view, offset, avail)
    if ver == RVZ_VERSION_V2:
        return _rvz_size_v2(view, offset, avail)
    raise RvzError(-2, "ver %d" % ver)


def _rvz_size_v1(view, offset, avail):
    """v1 的块表（32 块 × {1 字节 w + 4w 字节}）。"""
    if view[offset + 3] != RVZ_BLOCKS:
        raise RvzError(-3, "blocks %d" % view[offset + 3])
    n = view[offset + 4] | (view[offset + 5] << 8)
    if n != RVZ_NS:
        raise RvzError(-4, "N=%d != %d" % (n, RVZ_NS))
    pos = offset + RVZ_HDR_LEN
    for _ in range(RVZ_BLOCKS):
        if pos + 1 > len(view):
            raise NeedMoreData("need 1 byte for block width")
        w = view[pos]
        pos += 1
        if w > RVZ_W_MAX:
            raise RvzError(-5, "w=%d" % w)
        if pos + 4 * w > len(view):
            raise NeedMoreData("need %d bytes for block payload" % (4 * w))
        pos += 4 * w
    total = pos - offset
    total = (total + 3) & ~3        # 与固件编码器的"补零到 4 字节"一致（恒等）
    if offset + total > len(view):
        raise NeedMoreData("need %d bytes for RVZ padding" % (offset + total))
    return total


def _rvz_size_v2(view, offset, avail):
    """v2 的块表（64 块 × {1 字节块头 + 2w 或 24 字节}）。"""
    if view[offset + 3] != RVZ2_BLOCKS:
        raise RvzError(-3, "blocks %d" % view[offset + 3])
    n = view[offset + 4] | (view[offset + 5] << 8)
    if n != RVZ_NS:
        raise RvzError(-4, "N=%d != %d" % (n, RVZ_NS))
    pos = offset + RVZ_HDR_LEN
    for b in range(RVZ2_BLOCKS):
        if pos + 1 > len(view):
            raise NeedMoreData("need 1 byte for block header")
        h = view[pos]
        pos += 1
        need = _rvz2_block_payload(h, b)
        if pos + need > len(view):
            raise NeedMoreData("need %d bytes for block payload" % need)
        pos += need
    total = pos - offset
    total = (total + 3) & ~3        # 8+64+偶数 = 偶数，最多补 2 个 0
    if offset + total > len(view):
        raise NeedMoreData("need %d bytes for RVZ padding" % (offset + total))
    return total


def _rvz2_block_payload(h, b=-1):
    """v2 块头字节 -> 该块负载字节数；块头不合法抛 RvzError(-5)。"""
    if h & 0x70:
        raise RvzError(-5, "block %d header 0x%02X reserved bits" % (b, h))
    w = h & 0x0F
    if h & RVZ2_ESC_FLAG:
        if w != RVZ2_ESC_BITS:
            raise RvzError(-5, "block %d escape w=%d != %d" % (b, w, RVZ2_ESC_BITS))
        return RVZ2_ESC_SIZE
    if w > RVZ2_W_MAX:
        raise RvzError(-5, "block %d w=%d > %d" % (b, w, RVZ2_W_MAX))
    return 2 * w


def rvz_decode(payload, n=RVZ_NS):
    """RVZ 解码（版本字节分派）：payload 是整条压缩流（含 8 字节头）。

    v1 → _rvz_decode_v1，v2 → _rvz_decode_v2；任何一条不成立都抛 RvzError。
    """
    buf = bytes(payload)
    if len(buf) < 3:
        raise RvzError(-4, "stream %d B < 3 B header" % len(buf))
    if buf[2] == RVZ_VERSION_V2:
        return _rvz_decode_v2(buf, n)
    return _rvz_decode_v1(buf, n)


def _rvz_decode_v1(buf, n=RVZ_NS):
    """RVZ-v1 解码（规格 §4）。"""
    if len(buf) < RVZ_HDR_LEN:
        raise RvzError(-4, "stream %d B < %d B header" % (len(buf), RVZ_HDR_LEN))
    if buf[0:2] != RVZ_MAGIC:
        raise RvzError(-1, "got %02X %02X" % (buf[0], buf[1]))
    if buf[2] != RVZ_VERSION:
        raise RvzError(-2, "ver %d" % buf[2])
    if buf[3] != RVZ_BLOCKS:
        raise RvzError(-3, "blocks %d" % buf[3])
    nstream = buf[4] | (buf[5] << 8)
    if nstream != n:
        raise RvzError(-4, "N=%d != %d" % (nstream, n))

    out = [0] * n
    pos = RVZ_HDR_LEN
    for b in range(RVZ_BLOCKS):
        if pos >= len(buf):
            raise RvzError(-4, "block %d header missing" % b)
        w = buf[pos]
        pos += 1
        if w > RVZ_W_MAX:
            raise RvzError(-5, "block %d w=%d" % (b, w))
        if pos + 4 * w > len(buf):
            raise RvzError(-4, "block %d payload %d B over stream"
                           % (b, 4 * w))
        chunk = int.from_bytes(buf[pos:pos + 4 * w], "little") if w else 0
        mask = (1 << w) - 1
        for j in range(RVZ_BLOCK_LEN):
            i = b * RVZ_BLOCK_LEN + j
            if i >= n:
                break
            r = (chunk >> (j * w)) & mask if w else 0
            if i == 0:
                out[0] = r & 0xFFF
            elif i == 1:
                out[1] = (out[0] + rvz_unzz(r)) & 0xFFF
            else:
                p = 2 * out[i - 1] - out[i - 2]
                out[i] = (p + rvz_unzz(r)) & 0xFFF
        pos += 4 * w
    return out


# ---- FMT 3：RVZ-v2（规格 §11，块 32→16 + 块内逃逸）---------------------------
# 字节流：
#   b0..b1  "RZ"   b2 ver=2   b3 blocks=0x40   b4..b5 N=1024 小端   b6..b7 reserved=0
#   64 个块，每块：1 字节块头 H = {escape[7], reserved[6:4]=0, nbits[3:0]}
#     非逃逸（H = 0x0w，w=0..9）：16 个残差，各 w 位，LSB-first，2*w 字节
#     逃逸  （H = 0x8C，nbits 必须 = 12）：16 个**原值** v（0..4095），各 12 位，
#           LSB-first，24 字节 —— 用于"位宽 > 9"的块，最坏情况从 14 bit 降到 12 bit
#   末尾补 0x00 到 4 字节对齐（8+64+偶数 ⇒ 最多补 2 个）
# 残差定义与 v1 完全相同（§4.3，全局样本号 i），所以 v1↔v2 只是打包方式不同。

def rvz2_block_widths(values):
    """v2 的 64 个块位宽：0..9 = 正常块，12 = 逃逸块（块内 max 残差 > 9 bit）。"""
    vals = [int(v) & 0xFFF for v in values]
    if len(vals) != RVZ_NS:
        raise BadLength("RVZ 要求 %d 点，实际 %d" % (RVZ_NS, len(vals)))
    out = []
    for b in range(RVZ2_BLOCKS):
        maxr = 0
        for j in range(RVZ2_BLOCK_LEN):
            r = rvz_residual(vals, b * RVZ2_BLOCK_LEN + j)
            if r > maxr:
                maxr = r
        w = maxr.bit_length()
        out.append(w if w <= RVZ2_W_MAX else RVZ2_ESC_BITS)
    return out


def rvz2_encode(values):
    """RVZ-v2 参考编码器（Python 侧；与软核程序 / 固件 host 编码器三边一致）。"""
    vals = [int(v) & 0xFFF for v in values]
    if len(vals) != RVZ_NS:
        raise BadLength("RVZ 要求 %d 点，实际 %d" % (RVZ_NS, len(vals)))
    out = bytearray(RVZ_MAGIC)
    out.append(RVZ_VERSION_V2)
    out.append(RVZ2_BLOCKS)
    out += struct.pack("<H", RVZ_NS)
    out += b"\x00\x00"
    for b in range(RVZ2_BLOCKS):
        i0 = b * RVZ2_BLOCK_LEN
        rs = [rvz_residual(vals, i0 + j) for j in range(RVZ2_BLOCK_LEN)]
        w = max(rs).bit_length()
        if w > RVZ2_W_MAX:                       # 逃逸：整块发 12 bit 原值
            out.append(RVZ2_ESC_FLAG | RVZ2_ESC_BITS)
            chunk = 0
            for j in range(RVZ2_BLOCK_LEN):
                chunk |= vals[i0 + j] << (RVZ2_ESC_BITS * j)
            out += chunk.to_bytes(RVZ2_ESC_SIZE, "little")
        else:
            out.append(w)
            chunk = 0
            for j, r in enumerate(rs):
                chunk |= r << (j * w)
            out += chunk.to_bytes(2 * w, "little")
    while len(out) % 4:
        out.append(0x00)
    return bytes(out)


def _rvz_decode_v2(buf, n=RVZ_NS):
    """RVZ-v2 解码（规格 §11）。"""
    if len(buf) < RVZ_HDR_LEN:
        raise RvzError(-4, "stream %d B < %d B header" % (len(buf), RVZ_HDR_LEN))
    if buf[0:2] != RVZ_MAGIC:
        raise RvzError(-1, "got %02X %02X" % (buf[0], buf[1]))
    if buf[2] != RVZ_VERSION_V2:
        raise RvzError(-2, "ver %d" % buf[2])
    if buf[3] != RVZ2_BLOCKS:
        raise RvzError(-3, "blocks %d" % buf[3])
    nstream = buf[4] | (buf[5] << 8)
    if nstream != n:
        raise RvzError(-4, "N=%d != %d" % (nstream, n))

    out = [0] * n
    pos = RVZ_HDR_LEN
    for b in range(RVZ2_BLOCKS):
        if pos >= len(buf):
            raise RvzError(-4, "block %d header missing" % b)
        h = buf[pos]
        pos += 1
        need = _rvz2_block_payload(h, b)          # 非法块头抛 -5
        if pos + need > len(buf):
            raise RvzError(-4, "block %d payload %d B over stream" % (b, need))
        esc = bool(h & RVZ2_ESC_FLAG)
        w = h & 0x0F
        chunk = int.from_bytes(buf[pos:pos + need], "little") if need else 0
        for j in range(RVZ2_BLOCK_LEN):
            i = b * RVZ2_BLOCK_LEN + j
            if i >= n:
                break
            if esc:                              # 原值直取
                out[i] = (chunk >> (RVZ2_ESC_BITS * j)) & 0xFFF
                continue
            r = (chunk >> (j * w)) & ((1 << w) - 1) if w else 0
            if i == 0:
                out[0] = r & 0xFFF
            elif i == 1:
                out[1] = (out[0] + rvz_unzz(r)) & 0xFFF
            else:
                p = 2 * out[i - 1] - out[i - 2]
                out[i] = (p + rvz_unzz(r)) & 0xFFF
        pos += need
    return out


# ---- v2 帧长对比用的三档合成数据（规格 §11.4）-------------------------------
# 只用整数/确定性噪声（LCG + 3 个均匀数求和），所以每次跑出来逐点相同，
# 也方便 C/host 侧照抄。目标不是"造好看的数据"，而是**先让 v1 复现真板实测
# 帧长**（1060–1096 / 608 / 1704 B），再在同一批样本上量 v2。

RVZ_SIM_FS = 115740.0        # H1 采样率（fclk/312）


def _lcg_noise(seed, n, sigma):
    """确定性近似高斯噪声：3 个 LCG 均匀数之和 - 1.5，σ = sigma。"""
    out = []
    s = seed & 0xFFFFFFFF
    for _ in range(n):
        acc = 0
        for _ in range(3):
            s = (s * 1103515245 + 12345) & 0xFFFFFFFF
            acc += (s >> 8) & 0xFFFF
        out.append((acc / 65535.0 - 1.5) * 2.0 * sigma)
    return out


def rvz_sim_awg_triangle(f=1000.0, amp=1500.0, mid=2048.0, noise=14.5,
                         dac_bits=8, seed=1):
    """档 1：AWG 1 kHz 三角 → 8 bit DAC → ADC 自环（真板 1060–1096 B）。

    DAC 只有 8 位 ⇒ 16 个 ADC 码一个台阶；模拟通路噪声 σ=noise 把二阶差分
    抬到 ±30…60（规格 §4.4 的归因）。这两项就是 v1 到不了 800 B 的全部原因。
    """
    rnd = _lcg_noise(seed, RVZ_NS, noise)
    full = (1 << dac_bits) - 1
    out = []
    for i in range(RVZ_NS):
        ph = (f * i / RVZ_SIM_FS) % 1.0
        s = 1.0 - 4.0 * abs(ph - 0.5)                  # -1..1 三角
        code = int(round((s + 1.0) * 0.5 * full))      # 8 bit DAC 码
        x = (code / float(full)) * 2.0 * amp - amp + mid + rnd[i]
        out.append(max(0, min(4095, int(round(x)))))
    return out


def rvz_sim_quiet(sigma=1.2, seed=7):
    """档 2：安静通道（AWG off，只有噪声；真板 608 B）。"""
    rnd = _lcg_noise(seed, RVZ_NS, sigma)
    return [max(0, min(4095, int(round(2048.0 + rnd[i])))) for i in range(RVZ_NS)]


def rvz_sim_sine(n=RVZ_NS, cycles=9.5, amp=2047, mid=2048):
    """纯数字满幅正弦（9.5 周期，与 sim/gen_rv_zip.py 的 vec_sine 同源）。"""
    import math

    out = []
    for i in range(n):
        x = mid + amp * math.sin(2.0 * math.pi * cycles * i / n)
        out.append(max(0, min(4095, int(round(x)))))
    return out


def rvz_sim_triangle_29k(amp=2000.0, mid=2048.0, seed=3):
    """档 3：29.1 kHz 三角（4 采样/周期）—— v1 的最差档（真板 1704 B）。

    4 个采样点就是一个周期 ⇒ 二阶差分恒为 ±2*2*amp，几乎所有块都被顶到 12–13 bit。
    """
    return rvz_sim_awg_triangle(f=29106.0, amp=amp, mid=mid, noise=0.0, seed=seed)


def rvz_frame_sizes(values):
    """(v1 字节, v2 字节, v2 逃逸块数, v2 块位宽表)。对比表/自测共用。"""
    widths = rvz2_block_widths(values)
    return (len(rvz_encode(values)), len(rvz2_encode(values)),
            sum(1 for w in widths if w == RVZ2_ESC_BITS), widths)


# ---- 二进制档 --------------------------------------------------------------

def preview_buckets(sample_count):
    """Return measured envelope bucket width and count."""
    step = max(2, (sample_count + 127) // 128)
    count = (sample_count + step - 1) // step - (sample_count % step == 1)
    return step, count


def encode_frame(values, seq=0, ch=0, flags=0, ver=FRAME_VER, env=None, crc=None,
                 encoding="raw", measurement=None, spectrum=None):
    """把采样值编成二进制帧（**主机侧**用；板子上的固件是另一份实现）。

    values : 可迭代 int（0..4095）。ENV 帧时是交错的 min,max,min,max,...
    env    : True/False 强制置/清 FLAG_ENV；None 表示由调用方自己给 flags。
    crc    : 给一个错误 CRC 用于造坏帧（自测/故障注入用）；None 表示正确计算。
    encoding: "raw"（FMT 1，LE16，缺省）/ "pack12"（FMT 2）/
              "rvz"（FMT 3，v2 —— 现在板子发的）/ "rvz1"（FMT 3，v1 兼容旧流）/
              "pack12-ets"（FMT 5：12 bit 打包 + bit5 ETS，见 §3.8）。
    """
    if encoding in ("rvz", "rvz1"):
        vals = [int(v) & 0x0FFF for v in values]
        ns = len(vals)
        payload = rvz_encode(vals) if encoding == "rvz1" else rvz2_encode(vals)
        flags |= FLAG_RVZ
        flags &= ~(FLAG_ENV | FLAG_ETS)
    elif encoding in ("pack12", "pack12-ets"):
        vals = [int(v) & 0x0FFF for v in values]
        ns = len(vals)
        payload = pack12(vals)
        # FMT 5 的帧型 = PACK12 **且** ETS（§3.8：bit3 决定"怎么解"，bit5 决定
        # "这是什么"）。只置 bit5 的帧在 decode_frame 里会被判成坏帧。
        flags |= FLAG_PACK12
        if encoding == "pack12-ets":
            flags |= FLAG_ETS
        else:
            flags &= ~FLAG_ETS
        flags &= ~FLAG_ENV
    else:
        vals = [int(v) & 0xFFFF for v in values]
        ns = len(vals)
        if env is True:
            flags |= FLAG_ENV
        elif env is False:
            flags &= ~FLAG_ENV
        payload = struct.pack("<%dH" % ns, *vals) if ns else b""
    if measurement is not None:
        if not flags & FLAG_ENV or encoding != "raw":
            raise ValueError("preview measurements require an envelope")
        flags |= FLAG_MEAS
        payload += PREVIEW_MEASURE.pack(*(measurement[key] for key in PREVIEW_FIELDS))
    if spectrum is not None:
        if flags or encoding != "raw":
            raise ValueError("spectrum requires a dedicated frame")
        flags = FLAG_SPEC
        payload += SPECTRUM_META.pack(spectrum["fs"], spectrum["input_ns"], spectrum["peak_bin"])
    if ns > MAX_NS_HARD:
        raise BadLength("ns=%d 超过上限 %d" % (ns, MAX_NS_HARD))
    body = struct.pack("<B I H B B", ver & 0xFF, seq & 0xFFFFFFFF,
                       ns, ch & 0xFF, flags & 0xFF) + payload
    crc_val = crc16_ccitt(body) if crc is None else (crc & 0xFFFF)
    return SOF + body + struct.pack("<H", crc_val)


def decode_frame(buf, offset=0, max_ns=MAX_NS_HARD, check_crc=True):
    """从 buf[offset:] 解出一帧。

    返回 (frame_dict, consumed_bytes)。数据不足抛 NeedMoreData（调用方保留缓冲区），
    坏帧抛 BadSOF / BadLength / BadCRC / RvzError（调用方计数并重同步）。
    frame_dict 里 values 已经是**解码后的 12 位样本**：FMT 1/ENV 是 LE16 直接读，
    FMT 2 是 12 bit 解包，FMT 3 是 RVZ 解压（1024 点，v1/v2 按流头 b2 分派），
    FMT 5 是 12 bit 解包（`encoding="pack12-ets"`，帧型 = PACK12|ETS）。

    协议 §3.5 的三条坏帧禁令在这里落实（都抛 BadLength，是 FrameError 的子类）：
      · bit5(ETS) 必须与 bit3(PACK12) 同现（只置 bit5 ⇒ 长度无法确定）；
      · bit3(PACK12) 与 bit4(RVZ) 互斥；
      · 三位都不得与 bit0(ENV) 同现（包络帧永远是 LE16）。
    """
    view = memoryview(buf)
    avail = len(view) - offset
    if avail < 2:
        raise NeedMoreData("need 2 bytes for SOF")
    if view[offset] != SOF0 or view[offset + 1] != SOF1:
        raise BadSOF("expected A5 5A, got %02X %02X" % (view[offset], view[offset + 1]))
    if avail < HDR_LEN:
        raise NeedMoreData("need %d bytes for header" % HDR_LEN)

    ver = view[offset + 2]
    seq = struct.unpack_from("<I", view, offset + 3)[0]
    ns = struct.unpack_from("<H", view, offset + 7)[0]
    ch = view[offset + 9]
    flags = view[offset + 10]
    if ns > max_ns:
        raise BadLength("ns=%d > max %d" % (ns, max_ns))

    is_env = bool(flags & FLAG_ENV)
    is_pack12 = bool(flags & FLAG_PACK12)
    is_rvz = bool(flags & FLAG_RVZ)
    is_ets = bool(flags & FLAG_ETS)
    has_measure = bool(flags & FLAG_MEAS)
    is_spectrum = bool(flags & FLAG_SPEC)
    if is_spectrum and (flags != FLAG_SPEC or not 9 <= ns <= 513 or (ns - 1) & (ns - 2)):
        raise BadLength("invalid spectrum header")
    if has_measure and (not is_env or ns < 2 or ns > 256 or ns % 2):
        raise BadLength("invalid measured envelope header")
    # ---- 协议 §3.5 的三条坏帧禁令（缺一即错，一律抛 FrameError）------------
    #   ① bit5(ETS) 只许与 bit3(PACK12) 同现：只置 bit5 的帧长度无法确定；
    #   ② bit3 与 bit4 互斥：同时置位时"按 12 bit 解"与"按压缩流解"冲突；
    #   ③ 三位（PACK12/RVZ/ETS）都不许与 bit0(ENV) 同现：包络帧永远是 LE16。
    # 违规就是坏帧（丢帧 + 计数 + 重同步），**不要挑一个信** —— 那会把 CRC 位置算错。
    if is_ets and not is_pack12:
        raise BadLength("ETS(bit5) 必须与 PACK12(bit3) 同现 (flags=0x%02X)" % flags)
    if is_pack12 and is_rvz:
        raise BadLength("PACK12(bit3) 与 RVZ(bit4) 互斥 (flags=0x%02X)" % flags)
    if is_env and (is_pack12 or is_rvz or is_ets):
        # 包络帧永远是 LE16（协议 §3.2/§3.5）：帧型位与 bit0 同时出现就是坏帧。
        raise BadLength("ENV 与 PACK12/RVZ/ETS 互斥 (flags=0x%02X)" % flags)
    if is_rvz:
        if ns != RVZ_NS:
            raise BadLength("RVZ 帧的 ns 必须是 %d，实际 %d" % (RVZ_NS, ns))
        # 长度自描述：解析 8 字节头 + 每个块的头才知道 CRC16 在哪（v1/v2 都在流里）。
        plen = rvz_payload_size(view, offset + HDR_LEN)
    elif is_pack12:
        # FMT 2 与 FMT 5 的长度规则相同（§3.5 第 1 条：bit5 不新增长度规则）。
        plen = (ns * 12 + 7) // 8
    elif is_spectrum:
        plen = ns * 2 + SPECTRUM_META.size
    else:
        plen = ns * 2 + (PREVIEW_MEASURE.size if has_measure else 0)

    total = HDR_LEN + plen + CRC_LEN
    if avail < total:
        raise NeedMoreData("need %d bytes, have %d" % (total, avail))

    payload = bytes(view[offset + HDR_LEN:offset + HDR_LEN + plen])
    got_crc = struct.unpack_from("<H", view, offset + HDR_LEN + plen)[0]
    want_crc = crc16_ccitt(view[offset + 2:offset + HDR_LEN + plen])
    if check_crc and got_crc != want_crc:
        raise BadCRC("crc got %04X want %04X" % (got_crc, want_crc))

    if is_spectrum:
        fs, input_ns, peak_bin = SPECTRUM_META.unpack_from(payload, 2 * ns)
        fft_n = 2 * (ns - 1)
        if not fs or not max(16, fft_n // 2 + 1) <= input_ns <= fft_n or peak_bin >= ns:
            raise BadLength("invalid spectrum sampling metadata")
        return {
            "seq": seq, "ch": ch, "flags": flags, "fs": fs, "input_ns": input_ns,
            "fft_n": fft_n, "peak_bin": peak_bin,
            "amplitudes_q3": struct.unpack_from("<%dH" % ns, payload),
        }, total

    measurement = None
    if has_measure:
        measurement = dict(zip(PREVIEW_FIELDS, PREVIEW_MEASURE.unpack_from(payload, 2 * ns)))
        n = measurement["input_ns"]
        if not 16 <= n <= 1024 or not measurement["fs"]:
            raise BadLength("invalid measured envelope timebase")
        if preview_buckets(n)[1] != ns // 2:
            raise BadLength("invalid measured envelope bucket count")

    if is_rvz:
        values = rvz_decode(payload)          # 坏流抛 RvzError(-1..-5)
        encoding = "rvz"
    elif is_pack12:
        values = unpack12(payload, ns)
        # FMT 5 = PACK12|ETS：字节流与 FMT 2 逐位相同，只有"这是什么"不同（§3.8）。
        encoding = "pack12-ets" if is_ets else "pack12"
    else:
        values = list(struct.unpack_from("<%dH" % ns, payload)) if ns else ()
        encoding = "env" if is_env else "raw"
    return {
        "ver": ver,
        "seq": seq,
        "ns": ns,
        "ch": ch,
        "flags": flags,
        "payload": payload,
        "payload_len": plen,
        "encoding": encoding,
        "values": list(values),
        "crc": got_crc,
        "crc_ok": got_crc == want_crc,
        "is_env": is_env,
        "measurement": measurement,
        **({"input_ns": measurement["input_ns"]} if has_measure else {}),
        "is_trigger": bool(flags & FLAG_TRIG),
        "is_overflow": bool(flags & FLAG_OVF),
        "is_pack12": is_pack12,
        "is_rvz": is_rvz,
        "is_ets": is_ets,
    }, total


def split_envelope(values):
    """把交错 min,max 序列拆成 (mins, maxs)。奇数长度抛 ValueError。"""
    vals = list(values)
    if len(vals) % 2:
        raise ValueError("包络 payload 长度必须为偶数，实际 %d" % len(vals))
    return vals[0::2], vals[1::2]


# ---- CSV 档 ----------------------------------------------------------------

def csv_frame(seq, values, newline="\n"):
    """`CAP <seq> <n> v0,v1,...` 文本帧。"""
    vals = [int(v) for v in values]
    body = "CAP %d %d %s" % (int(seq), len(vals), ",".join(str(v) for v in vals))
    return body + newline


def parse_csv_frame(line):
    """解析 `CAP <seq> <n> v0,...`；不匹配返回 None。"""
    text = line.strip()
    if not text.upper().startswith("CAP "):
        return None
    parts = text.split(" ", 3)
    if len(parts) < 4:
        return None
    try:
        seq = int(parts[1])
        n = int(parts[2])
        vals = [int(tok) for tok in parts[3].split(",")] if parts[3].strip() else []
    except ValueError:
        return None
    if n != len(vals):
        return {"type": "csv", "ok": False, "seq": seq, "n": n,
                "values": vals, "raw": text,
                "reason": "声明 %d 点，实际 %d 点" % (n, len(vals))}
    return {"type": "csv", "ok": True, "seq": seq, "n": n, "values": vals, "raw": text}


# ---- 文本档 ----------------------------------------------------------------

def build_command(name, *args):
    """拼一条命令（不含换行），并做 SPEC §3 的长度/字符检查。返回 str。"""
    parts = [str(name).strip().upper()] + [str(a) for a in args]
    if not parts[0]:
        raise ValueError("空命令名")
    body = " ".join(parts)
    if len(body) > MAX_CMD_BYTES:
        raise ValueError("命令 %d 字节 > %d 上限: %r" % (len(body), MAX_CMD_BYTES, body))
    try:
        body.encode("ascii")
    except UnicodeEncodeError:
        raise ValueError("命令必须是 ASCII: %r" % body)
    return body


def _smart(text):
    """把 '1024' / '115740' / '0.1.0' 分别转 int / int / str。"""
    t = text.strip()
    if not t:
        return ""
    body = t[1:] if t[0] in "+-" else t
    if body.isdigit():
        try:
            return int(t)
        except ValueError:
            return t
    try:
        return float(t)
    except ValueError:
        return t


def parse_reply(line):
    """解析一行回复（`# ...`）。兼容 `# OK/RATE`、`# ERR`、`# VER`、`# STAT`、`# HELP`。

    返回 dict：{'type':'reply','kind':...,'kv':{...},'args':[...],'raw':...}
    """
    text = line.strip()
    if text.startswith("#"):
        text = text[1:].strip()
    toks = text.split()
    if not toks:
        return {"type": "reply", "kind": "empty", "kv": {}, "args": [], "raw": line.rstrip("\r\n")}
    kind = toks[0].lower()
    kv = {}
    args = []
    for tok in toks[1:]:
        if "=" in tok:
            key, _, val = tok.partition("=")
            if key and val:
                kv[key] = _smart(val)
            else:
                args.append(tok)
        else:
            args.append(tok)
    out = {"type": "reply", "kind": kind, "kv": kv, "args": args,
           "raw": line.rstrip("\r\n")}
    if kind == "ok" and args:
        out["cmd"] = args[0].upper()
        out["values"] = args[1:]
    elif kind == "err":
        code = None
        msg = ""
        if args:
            try:
                code = int(args[0])
                msg = " ".join(args[1:])
            except ValueError:
                msg = " ".join(args)
        out["code"] = code
        out["msg"] = msg
    elif kind == "help":
        out["text"] = text[len(toks[0]):].strip()
    return out


# ---- 流式解析器（三档混流） -------------------------------------------------

class StreamDecoder(object):
    """把串口字节流切成事件：二进制帧 / CSV 帧 / 回复 / 其它文本。

    用法：
        dec = StreamDecoder()
        for ev in dec.feed(chunk):
            ev["type"] in ("frame", "csv", "reply", "text")
    统计：bad_crc（CRC 错）、bad_frames（任何坏帧，含坏长度/坏 CRC）、
          stray_bytes（非帧前导的丢弃字节）、frames、csv_frames、replies。
    """

    def __init__(self, max_line=MAX_LINE, max_ns=MAX_NS_HARD, keep_bad=True):
        self.buf = bytearray()
        self.max_line = int(max_line)
        self.max_ns = int(max_ns)
        self.keep_bad = bool(keep_bad)
        self.frames = 0
        self.csv_frames = 0
        self.replies = 0
        self.bad_crc = 0
        self.bad_frames = 0
        self.stray_bytes = 0
        self.resync_dropped = 0    # 坏帧后到下一个换行/SOF 之间丢掉的字节
        self.bad_samples = []      # 最近若干坏帧描述，便于界面显示
        self.last_error = None
        self._resync = False       # 坏帧后半截垃圾不再当文本上报

    # -- 内部 --
    def _note_bad(self, why):
        self.bad_frames += 1
        self.last_error = why
        if self.keep_bad:
            self.bad_samples.append(why)
            if len(self.bad_samples) > 16:
                del self.bad_samples[0]

    def _flush_text(self, raw):
        line = raw.decode("latin-1")
        line = line.rstrip("\r\n")
        if not line.strip():
            return None
        parsed = parse_csv_frame(line)
        if parsed is not None:
            if parsed.get("ok"):
                self.csv_frames += 1
                return parsed
            self._note_bad("CSV: " + parsed.get("reason", "bad"))
            return {"type": "csv", "ok": False, "seq": parsed.get("seq"),
                    "n": parsed.get("n", 0), "values": parsed.get("values", []),
                    "raw": line, "reason": parsed.get("reason", "")}
        if line.startswith("#"):
            self.replies += 1
            return parse_reply(line)
        return {"type": "text", "text": line}

    def feed(self, data):
        """喂字节，返回本次产生的事件列表。不完整帧留在缓冲区。"""
        events = []
        if data:
            self.buf.extend(bytearray(data))
        pos = 0
        while True:
            n = len(self.buf)
            if pos >= n:
                break

            if self.buf[pos] == SOF0:
                if pos + 1 >= n:
                    break                       # 等第二个 SOF 字节
                if self.buf[pos + 1] != SOF1:
                    self.stray_bytes += 1        # 孤立的 0xA5，跳过
                    pos += 1
                    continue
                try:
                    frame, consumed = decode_frame(self.buf, pos, max_ns=self.max_ns)
                except NeedMoreData:
                    break
                except BadCRC as exc:
                    self.bad_crc += 1
                    self._note_bad("CRC: %s" % exc)
                    pos += 2                    # 跳过两个 SOF 字节再找下一帧
                    self._resync = True         # 半截垃圾不当文本上报
                    continue
                except FrameError as exc:
                    self._note_bad("%s: %s" % (type(exc).__name__, exc))
                    pos += 1
                    continue
                self._resync = False
                if frame["flags"] == FLAG_SPEC:
                    events.append({"type": "spectrum", "spectrum": frame})
                else:
                    self.frames += 1
                    events.append({"type": "frame", "frame": frame})
                pos += consumed
                continue

            # 文本：到下一个 '\n' 为止；但若先遇到二进制 SOF，就在 SOF 处截断
            nl = self.buf.find(b"\n", pos)
            sof = self.buf.find(SOF, pos)
            if sof != -1 and (nl < 0 or sof < nl):
                stop = sof
            else:
                stop = nl
            if stop < 0:
                if n - pos > self.max_line:
                    self._note_bad("文本行超过 %d 字节，丢弃" % self.max_line)
                    pos = n
                break
            raw = bytes(self.buf[pos:stop])
            pos = stop + 1 if stop == nl else stop
            if self._resync:
                self.resync_dropped += len(raw)
                if stop == nl:
                    self._resync = False
                continue
            ev = self._flush_text(raw) if raw else None
            if ev is not None:
                events.append(ev)

        if pos:
            del self.buf[:pos]
        if len(self.buf) > 4 * (self.max_line + MAX_NS_HARD * 2):
            # 极端情况：只有半截噪声。保留尾部，防止无界增长。
            self.stray_bytes += len(self.buf) - 4096
            del self.buf[:-4096]
        return events

    def reset(self):
        self.buf = bytearray()


# ---- 自测 ------------------------------------------------------------------

def _selftest():
    """纯逻辑自测：CRC 已知向量、编解码往返、三档解析、坏帧计数。返回 0/1。"""
    fails = []

    def check(name, cond, detail=""):
        if cond:
            print("[PASS] %-40s %s" % (name, detail))
        else:
            print("[FAIL] %-40s %s" % (name, detail))
            fails.append(name)

    # 1. CRC 已知向量：CCITT-FALSE("123456789") == 0x29B1
    crc = crc16_ccitt(b"123456789")
    check("crc16_ccitt 已知向量 0x29B1", crc == 0x29B1, "got 0x%04X" % crc)
    check("crc16_ccitt 空串 0xFFFF", crc16_ccitt(b"") == 0xFFFF)

    # 2. 编解码往返（含边界值 0 / 4095 / 65535）
    vals = [0, 1, 2048, 4095, 65535] + list(range(0, 200))
    raw = encode_frame(vals, seq=0x12345678, ch=2, flags=FLAG_TRIG)
    frame, consumed = decode_frame(raw)
    check("二进制帧往返 seq/ns/ch/flags",
          consumed == len(raw) and frame["seq"] == 0x12345678 and frame["ns"] == len(vals)
          and frame["ch"] == 2 and frame["is_trigger"],
          "consumed=%d/%d seq=0x%08X ns=%d" % (consumed, len(raw), frame["seq"], frame["ns"]))
    check("二进制帧往返 payload", frame["values"] == vals and frame["crc_ok"])

    # 3. 分片喂入：一次一字节也必须解出同一帧
    dec = StreamDecoder()
    got = []
    for i in range(len(raw)):
        got.extend(dec.feed(raw[i:i + 1]))
    check("逐字节分片解析", len(got) == 1 and got[0]["frame"]["values"] == vals,
          "events=%d bad=%d" % (len(got), dec.bad_frames))

    # 4. 截断 -> NeedMoreData，不当作坏帧
    truncated = raw[:-1]
    dec = StreamDecoder()
    ev = dec.feed(truncated)
    check("截断帧判定 NeedMoreData", ev == [] and dec.bad_frames == 0, "events=%d" % len(ev))

    # 5. 坏 CRC 被计数、且能重同步到下一帧（半截垃圾不上报为文本）
    bad = bytearray(encode_frame([7] * 8, seq=1))
    bad[-1] ^= 0xFF
    dec = StreamDecoder()
    ev = dec.feed(bytes(bad) + encode_frame([9] * 8, seq=2))
    check("坏 CRC 计数 + 重同步", dec.bad_crc == 1 and len(ev) == 1
          and ev[0]["type"] == "frame" and ev[0]["frame"]["seq"] == 2,
          "bad_crc=%d events=%d resync_dropped=%d"
          % (dec.bad_crc, len(ev), dec.resync_dropped))

    # 6. 坏长度 ns=9999 -> BadLength，计数
    junk = bytearray(encode_frame([1] * 4, seq=3))
    junk[7:9] = struct.pack("<H", 9999)
    dec = StreamDecoder()
    dec.feed(bytes(junk))
    check("ns 越界判坏帧", dec.bad_frames >= 1, "bad_frames=%d" % dec.bad_frames)

    # 7. 包络拆分
    env_vals = []
    for i in range(64):
        env_vals += [i, 100 + i]
    env_raw = encode_frame(env_vals, seq=7, env=True)
    env_frame, _ = decode_frame(env_raw)
    mins, maxs = split_envelope(env_frame["values"])
    check("包络帧 flag/拆分", env_frame["is_env"] and len(mins) == 64
          and mins[0] == 0 and maxs[-1] == 163 and env_frame["ns"] == 128,
          "pairs=%d ns=%d" % (len(mins), env_frame["ns"]))
    try:
        split_envelope([1, 2, 3])
        odd_ok = False
    except ValueError:
        odd_ok = True
    check("包络奇数长度报错", odd_ok)

    # 8. CSV 档
    line = csv_frame(42, [0, 1, 4095])
    check("csv_frame 格式", line == "CAP 42 3 0,1,4095\n", repr(line))
    parsed = parse_csv_frame(line)
    check("parse_csv_frame 往返", parsed and parsed["seq"] == 42 and parsed["values"] == [0, 1, 4095])
    dec = StreamDecoder()
    ev = dec.feed(line.encode("ascii"))
    check("流解析 CSV", len(ev) == 1 and ev[0]["type"] == "csv" and dec.csv_frames == 1)

    # 9. 文本档回复
    r = parse_reply("# OK RATE 2 fs=57870")
    check("parse_reply OK", r["kind"] == "ok" and r["cmd"] == "RATE"
          and r["kv"].get("fs") == 57870, str(r["kv"]))
    r = parse_reply("# ERR 3 bad arg")
    check("parse_reply ERR", r["kind"] == "err" and r["code"] == 3 and r["msg"] == "bad arg")
    r = parse_reply("# VER fw=0.1.0 bit=b0 xdc=v1")
    check("parse_reply VER（0.1.0 保持字符串）",
          r["kind"] == "ver" and r["kv"].get("fw") == "0.1.0" and r["kv"].get("bit") == "b0",
          str(r["kv"]))
    r = parse_reply("# STAT fclk=36111110 fs=115740 rate=1 ns=1024 run=1")
    check("parse_reply STAT", r["kv"].get("fclk") == 36111110 and r["kv"].get("ns") == 1024)

    # 10. 命令构造与长度保护
    check("build_command", build_command("rate", 2) == "RATE 2")
    try:
        build_command("NS " + "1" * 80)
        too_long_ok = False
    except ValueError:
        too_long_ok = True
    check("命令 >64 字节被拒", too_long_ok)

    # 11. 混流：文本 + 帧 + csv 交错
    dec = StreamDecoder()
    blob = (b"# OK TRG 1\n" + encode_frame([5, 6], seq=9)
            + csv_frame(10, [1, 2, 3]).encode("ascii")
            + encode_frame([7], seq=11))
    ev = dec.feed(blob)
    kinds = [e["type"] for e in ev]
    check("三档混流", kinds == ["reply", "frame", "csv", "frame"], str(kinds))

    # ------------------------------------------------------------------
    # v3.3（W1 链路）：FMT 2（12 bit 打包）+ FMT 3（RVZ-v1 压缩流）
    # 判据分三层：
    #   ① 纯编码：pack12 的位序/长度/往返（§3.5）；
    #   ② RVZ：规格 §9 的 5 组向量 —— **len + CRC32 + SHA256 三把锁**。
    #      前两把由固件的 C 参考编码器打印/核对（sim/zip_vectors.txt 与
    #      SCOPE_HOST_TEST 的 `name len crc32hex` 逐行一致），SHA256 是本轮
    #      从 **C 实现**的字节流取回后写死在这里的逐字节锚点（Python 自己改坏了
    #      一定对不上）；
    #   ③ 成帧：两条新档过 StreamDecoder 解出来必须逐点等于原样本，且 FMT 3
    #      的帧边界靠压缩流自描述（后面紧跟文本行也能正确切分）。
    # ------------------------------------------------------------------
    check("crc32_ieee 已知向量 0xCBF43926", crc32_ieee(b"123456789") == 0xCBF43926,
          "got 0x%08X" % crc32_ieee(b"123456789"))

    check("FMT2 pack12 位序（0xABC,0x123,0x456 -> bc 3a 12 56 04）",
          pack12([0xABC, 0x123, 0x456]) == b"\xbc\x3a\x12\x56\x04",
          pack12([0xABC, 0x123, 0x456]).hex())

    def _lcg_samples(seed=1664525, n=RVZ_NS):
        out = []
        s = seed
        for _ in range(n):
            s = (s * 1103515245 + 12345) & 0xFFFFFFFF
            out.append((s >> 16) & 0xFFF)
        return out

    samples = _lcg_samples()
    packed = pack12(samples)
    check("FMT2 pack12 1024 点 = 1536 B", len(packed) == 1536, "len=%d" % len(packed))
    check("FMT2 unpack12 往返 1024 点", unpack12(packed, RVZ_NS) == samples)
    try:
        unpack12(packed[:-1], RVZ_NS)
        short_ok = False
    except BadLength:
        short_ok = True
    check("FMT2 载荷短 1 字节 -> BadLength", short_ok)

    def vec_ramp():
        return [(i * 4) & 0xFFF for i in range(RVZ_NS)]

    def vec_square():
        return [200 if i < 512 else 3800 for i in range(RVZ_NS)]

    def vec_tri100():
        out = []
        for i in range(RVZ_NS):
            t = i % 100
            h = t if t < 50 else (100 - t)
            out.append(200 + (3600 * h) // 50)
        return out

    def vec_lcg():
        return _lcg_samples()

    def vec_dc():
        return [2048] * RVZ_NS

    # (名字, 生成函数, 期望字节数, 期望 CRC32, 期望 SHA256)
    #   前两列来自规格 §9 / sim/zip_vectors.txt（C 参考编码器落盘的那一份）；
    #   SHA256 是本轮把固件 SCOPE_HOST_TEST 里的 C 参考编码器**原样抽出来单独
    #   编译**、对同一批向量打出的字节流的摘要（5 组全部逐字节等于本文件的
    #   rvz_encode 输出，见交付报告）。它把"Python 实现"钉死在 C 实现的字节上：
    #   改坏一个位/一个字节序，长度和 CRC32 也许还过，SHA256 一定不过。
    vectors = [
        ("ramp", vec_ramp, 56, 0xAD98D5F5,
         "a2eccb1b778518981c2eef40774fc79c1ddd2c078074f4b56b75da438dbb28d7"),
        ("square", vec_square, 124, 0xA4A89023,
         "83200a718190d13684b069220e1dbca95098532010c2b358b7bb70b4a5ce13d2"),
        ("tri100", vec_tri100, 792, 0x102A4043,
         "16079eb81b562188087d2d2a0459f6e0c759415c19e363441ff7584b3738e62e"),
        ("lcg", vec_lcg, 1832, 0x2D4F9732,
         "d30546979e19f5ccbe2171689898e543878d556dfaa35cd64347f93d6d45c612"),
        ("dc", vec_dc, 88, 0xC1960BAC,
         "35fc77557dd2d1cb7b1dfcc86e4215f13b5586a4051ac91652fdee040c435600"),
    ]
    for name, gen, want_len, want_crc, want_sha in vectors:
        src = gen()
        stream = rvz_encode(src)
        got_crc = crc32_ieee(stream)
        detail = "len=%d crc=%08x" % (len(stream), got_crc)
        ok = ((len(stream) == want_len) and (got_crc == want_crc)
              and (hashlib.sha256(stream).hexdigest() == want_sha))
        check("RVZ 向量 %-6s（§9 len+CRC32+SHA256）" % name, ok, detail)
        check("RVZ 向量 %-6s 编码->解码往返" % name, rvz_decode(stream) == src)
        # 同一批确定性向量再走一遍 **FMT 2** 的打包/解包（往返必须逐点还原）：
        # 12 bit 打包不依赖 RVZ，错了就是位序错，这里能立刻看出来。
        check("FMT2 向量 %-6s 打包->解包往返" % name,
              unpack12(pack12(src), RVZ_NS) == src)
    rnd = _lcg_samples(seed=22695477)      # 另一条 LCG 序列：随机向量往返
    check("FMT2 随机向量打包->解包往返", unpack12(pack12(rnd), RVZ_NS) == rnd)
    check("RVZ 流头 8 字节 = 52 5A 01 20 00 04 00 00",
          rvz_encode(vec_dc())[:8] == b"\x52\x5a\x01\x20\x00\x04\x00\x00")

    # 解码器的 5 个负码（与固件 rvz_decode 的 -1..-5 逐条对应）
    good = bytearray(rvz_encode(vec_ramp()))
    codes = []
    bad_magic = bytearray(good); bad_magic[0] = 0x00
    bad_ver = bytearray(good); bad_ver[2] = 0x03   # 0x02 现在是合法的 v2
    bad_blocks = bytearray(good); bad_blocks[3] = 0x1F
    bad_n = bytearray(good); bad_n[4] = 0x00; bad_n[5] = 0x02
    bad_w = bytearray(good[:8]); bad_w.append(0x0F)   # 第一块 w=15
    for blob_, tag in ((bad_magic, "magic"), (bad_ver, "version"),
                       (bad_blocks, "blocks"), (bad_n, "len"), (bad_w, "width")):
        try:
            rvz_decode(bytes(blob_))
            codes.append(0)
        except RvzError as exc:
            codes.append(exc.code)
    check("RVZ 解码负码 -1..-5", codes == [-1, -2, -3, -4, -5], str(codes))

    # 长度自描述：正好等于编码器给出的字节数；截断 -> NeedMoreData
    stream = rvz_encode(vec_square())
    size_ok = rvz_payload_size(stream) == len(stream)
    trunc_ok = False
    try:
        rvz_payload_size(stream[:-1])
    except NeedMoreData:
        trunc_ok = True
    check("RVZ 长度自描述（size==len，截断->NeedMoreData）", size_ok and trunc_ok)

    # ------------------------------------------------------------------
    # RVZ-v2（规格 §11）：块 32→16 + 块内逃逸（w > 9 ⇒ 整块 12 bit 原值）
    #   ① 5 组向量的 v2 字节流锚点（len + CRC32 + SHA256，与固件 host 编码器同源）；
    #   ② v1/v2 互解：同一批随机/三角/正弦样本，两条流各自解回原值；
    #   ③ 块头边界：bits=0 全零块、逃逸块、块头保留位/非法位宽、只有流头没有块；
    #   ④ 三档代表帧帧长对比（先让 v1 复现真板实测，再在同一批样本上量 v2）。
    # ------------------------------------------------------------------
    v2_vectors = [
        ("ramp", vec_ramp, 80, 0xFEDAC5EB,
         "6f09642f4293b88b6ad0652a5f82e49b8b06def978036e6ba607a7b2345b93cb"),
        ("square", vec_square, 112, 0x9E4289BA,
         "e4d5467b2e73117353e2e9140e0397c156182a0db6044b5a121f172a00b38d78"),
        ("tri100", vec_tri100, 448, 0x146B7B0D,
         "15089b7c8ef8b82248568765e052fcaf02fbcdee374e02ca084c63f35724fd8e"),
        ("lcg", vec_lcg, 1608, 0x45EF8D4C,
         "cf1c94061e0434a638667d73119d9156cad8379fdf5117402194f8e55f3c1860"),
        ("dc", vec_dc, 96, 0xEBB0CFC4,
         "113741bb6e7b92ed5d0a49f9cbe51cf1e13e8ab7c8ceb009f34633100504c1cd"),
    ]
    v2_round = True
    for name, gen, want_len, want_crc, want_sha in v2_vectors:
        src = gen()
        stream2 = rvz2_encode(src)
        got_crc = crc32_ieee(stream2)
        ok = ((len(stream2) == want_len) and (got_crc == want_crc)
              and (hashlib.sha256(stream2).hexdigest() == want_sha))
        v2_round = v2_round and (rvz_decode(stream2) == src)
        check("RVZ-v2 向量 %-6s（len+CRC32+SHA256）" % name, ok,
              "len=%d crc=%08x" % (len(stream2), got_crc))
    check("RVZ-v2 5 组向量编码->解码往返", v2_round)
    check("RVZ-v2 流头 8 字节 = 52 5A 02 40 00 04 00 00",
          rvz2_encode(vec_dc())[:8] == b"\x52\x5a\x02\x40\x00\x04\x00\x00")

    # v1 <-> v2：同一批样本两条流都解回原值（"格式升级不改残差定义"）
    cross_ok = True
    cross_src = [("随机(LCG)", rnd), ("三角 tri100", vec_tri100()),
                 ("正弦 9.5 周期", rvz_sim_sine()),
                 ("自环三角", rvz_sim_awg_triangle())]
    for _tag, src in cross_src:
        cross_ok = (cross_ok and (rvz_decode(rvz_encode(src)) == src)
                    and (rvz_decode(rvz2_encode(src)) == src))
    check("v1/v2 互解（随机/三角/正弦/自环三角四条样本，两条流各自解回原值）",
          cross_ok, "n=%d" % len(cross_src))

    # 逃逸块：dc 的第 0 块残差 = v[0] = 2048（12 bit）⇒ 必逃逸；其余 63 块全零
    dc_s = rvz2_encode(vec_dc())
    check("v2 逃逸块（dc 首块 H=0x8C / 24 B 原值 / 后面 63 个 bits=0 / 共 96 B）",
          dc_s[8] == (RVZ2_ESC_FLAG | RVZ2_ESC_BITS) and len(dc_s) == 96
          and set(dc_s[33:]) == {0x00}
          and rvz_decode(dc_s) == vec_dc(),
          "H0=0x%02X len=%d" % (dc_s[8], len(dc_s)))

    # bits=0 全零块：v[] 全 0 ⇒ 64 个块头全 0、没有负载、8+64 = 72 B
    zero_s = rvz2_encode([0] * RVZ_NS)
    check("v2 bits=0 全零块（64 个头字节全 0，8+64 = 72 B）",
          len(zero_s) == 72 and set(zero_s[8:]) == {0x00}
          and rvz_decode(zero_s) == [0] * RVZ_NS,
          "len=%d" % len(zero_s))

    # 块头/流头边界 + 负码（与固件 rvz_decode_v2 的 -1..-5 逐条对应）
    good2 = bytearray(rvz2_encode(vec_ramp()))
    codes2 = []
    bads2 = []
    b = bytearray(good2); b[0] = 0x00;                    bads2.append(b)   # -1 魔数
    b = bytearray(good2); b[2] = 0x03;                    bads2.append(b)   # -2 版本
    b = bytearray(good2); b[3] = 0x20;                    bads2.append(b)   # -3 块数
    b = bytearray(good2); b[3] = 0x00;                    bads2.append(b)   # -3 块数 0
    b = bytearray(good2); b[4] = 0x00; b[5] = 0x02;       bads2.append(b)   # -4 N
    b = bytearray(good2); b[8] = 0x0A;                    bads2.append(b)   # -5 w=10
    b = bytearray(good2); b[8] = 0x8B;                    bads2.append(b)   # -5 逃逸 w=11
    b = bytearray(good2); b[8] = 0x10;                    bads2.append(b)   # -5 保留位
    for blob_ in bads2:
        try:
            rvz_decode(bytes(blob_))
            codes2.append(0)
        except RvzError as exc:
            codes2.append(exc.code)
    check("RVZ-v2 负码 -1..-5（含块头保留位/非法位宽/块数 0）",
          codes2 == [-1, -2, -3, -3, -4, -5, -5, -5], str(codes2))

    # 只有 8 字节流头（一块也没有）：取长度 -> NeedMoreData；解码 -> -4
    head_only = rvz2_encode(vec_dc())[:8]
    no_blocks_ok = False
    try:
        rvz_payload_size(head_only)
    except NeedMoreData:
        no_blocks_ok = True
    try:
        rvz_decode(head_only)
        head_code = 0
    except RvzError as exc:
        head_code = exc.code
    check("v2 块头边界（0 块：只有流头 -> NeedMoreData，解码 -4）",
          no_blocks_ok and head_code == -4)

    # v2 长度自描述
    s2_self = rvz2_encode(vec_tri100())
    size2_ok = rvz_payload_size(s2_self) == len(s2_self)
    trunc2_ok = False
    try:
        rvz_payload_size(s2_self[:-1])
    except NeedMoreData:
        trunc2_ok = True
    check("RVZ-v2 长度自描述（size==len，截断->NeedMoreData）",
          size2_ok and trunc2_ok)

    # ---- 三档代表帧：v1 复现真板实测，再看 v2 --------------------------
    print("  -- 三档代表帧（合成数据）--")
    print("  %-24s %7s %7s %8s %5s" % ("档", "v1 B", "v2 B", "Δ", "逃逸块"))
    tiers = [
        ("1 kHz 三角自环", rvz_sim_awg_triangle(), 1060, 1096),
        ("安静通道", rvz_sim_quiet(), 588, 628),
        ("29 kHz 三角(4 采样/周)", rvz_sim_triangle_29k(), 1690, 1720),
    ]
    v1_real_ok = True
    for name, vals, lo, hi in tiers:
        s1, s2, esc, _ws = rvz_frame_sizes(vals)
        print("  %-24s %7d %7d %+7.1f%% %5d" % (name, s1, s2,
                                                 100.0 * (s2 - s1) / s1, esc))
        v1_real_ok = v1_real_ok and (lo <= s1 <= hi)
    check("三档合成数据的 v1 帧长复现真板实测（1064 / 608 / 1704）", v1_real_ok)
    check("v2 最坏情况 = 8+64+64*24 = 1608 B（lcg 64 块全逃逸）",
          len(rvz2_encode(vec_lcg())) == 8 + RVZ2_BLOCKS
          + RVZ2_BLOCKS * RVZ2_ESC_SIZE)

    # FMT 2 成帧 + 流解析
    f2 = encode_frame(samples, seq=21, encoding="pack12")
    frame2, used2 = decode_frame(f2)
    check("FMT2 帧解码（1536 B payload / 1024 点）",
          used2 == len(f2) and frame2["is_pack12"] and not frame2["is_rvz"]
          and frame2["ns"] == RVZ_NS and frame2["values"] == samples
          and frame2["payload_len"] == 1536,
          "len=%d used=%d" % (len(f2), used2))

    # FMT 3 成帧 + 流解析（后面紧跟一条文本行：证明帧边界靠流自描述切对）
    f3 = encode_frame(samples, seq=22, encoding="rvz")
    dec = StreamDecoder()
    ev = dec.feed(f3 + b"# OK STAT\n")
    kinds = [e["type"] for e in ev]
    check("FMT3 帧解码 + 紧跟文本仍能切分",
          kinds == ["frame", "reply"] and ev[0]["frame"]["values"] == samples
          and ev[0]["frame"]["is_rvz"] and ev[0]["frame"]["ns"] == RVZ_NS,
          "kinds=%s payload=%d" % (kinds, ev[0]["frame"]["payload_len"]
                                   if ev else -1))
    check("FMT3 帧长 = 13 + 4*len", len(f3) == OVERHEAD + len(rvz2_encode(samples)))

    # FMT 3 的 v1 流仍然能解（版本字节分派；老固件/老软核程序照样通）
    f3v1 = encode_frame(samples, seq=24, encoding="rvz1")
    fr1, used1 = decode_frame(f3v1)
    check("FMT3 v1 兼容（encoding='rvz1'）仍能解码",
          used1 == len(f3v1) and fr1["values"] == samples
          and fr1["payload_len"] == len(rvz_encode(samples)))

    # ENV 与帧型位互斥：同时出现必须判坏帧（而不是猜一个宽度）
    clash = bytearray(encode_frame([1, 2, 3, 4], seq=23, env=True))
    clash[10] = clash[10] | FLAG_PACK12
    clash_body = bytearray(clash)
    # 重新算 CRC，让"坏"只来自 flag 冲突而不是 CRC
    clash_body[-2:] = struct.pack("<H", crc16_ccitt(clash_body[2:-2]))
    dec = StreamDecoder()
    dec.feed(bytes(clash_body))
    check("ENV+PACK12 同时置位 -> 坏帧", dec.bad_frames >= 1,
          "bad_frames=%d" % dec.bad_frames)

    # ------------------------------------------------------------------
    # FMT 5（ETS 放大视图，协议 §3.8）：帧型 = PACK12|ETS（flags 0x28）
    #   bit3 决定"怎么解"（12 bit 打包，长度规则与 FMT 2 完全相同），
    #   bit5 决定"这是什么"（256 相位步重建出来的视图）。
    # ------------------------------------------------------------------
    f5 = encode_frame(samples, seq=31, encoding="pack12-ets")
    fr5, used5 = decode_frame(f5)
    check("FMT5 帧 flags = 0x28（PACK12|ETS）",
          (fr5["flags"] & 0xFF) == (FLAG_PACK12 | FLAG_ETS) == 0x28,
          "flags=0x%02X" % fr5["flags"])
    check("FMT5 帧解码（1549 B 整帧 / 1536 B payload / 1024 点）",
          used5 == len(f5) == OVERHEAD + 1536 and fr5["payload_len"] == 1536
          and fr5["ns"] == RVZ_NS and fr5["values"] == samples,
          "len=%d used=%d payload=%d" % (len(f5), used5, fr5["payload_len"]))
    check("FMT5 encoding='pack12-ets' 且 is_ets/is_pack12 都为真",
          fr5["encoding"] == "pack12-ets" and fr5["is_ets"] and fr5["is_pack12"]
          and not fr5["is_rvz"] and not fr5["is_env"], fr5["encoding"])
    check("FMT5 与 FMT2 的 payload 逐字节相同（只是 bit5 不同）",
          fr5["payload"] == pack12(samples) and len(fr5["payload"]) == 1536)

    # ---- 协议 §3.5 的三条坏帧禁令（bit5-only / bit3|bit4 / 三位与 bit0）----
    def _mk_flags(flags_val, payload_bytes, ns=RVZ_NS):
        """按给定 flags 造一帧（CRC 正确），只为测"帧型位冲突判坏帧"。"""
        body = struct.pack("<B I H B B", FRAME_VER, 1, ns, 0, flags_val) + payload_bytes
        return SOF + body + struct.pack("<H", crc16_ccitt(body))

    def _must_frame_error(blob):
        """返回 True 当且仅当 decode_frame 抛 FrameError（含子类）。"""
        try:
            decode_frame(blob)
        except FrameError:
            return True
        except Exception:
            return False
        return False

    bad_cases = [
        ("bit5(ETS) 单独出现", 0x20),
        ("bit3(PACK12) 与 bit4(RVZ) 同置", 0x18),
        ("bit5 与 bit0(ENV) 同置", 0x21),
        ("bit3 与 bit0(ENV) 同置", 0x09),
    ]
    for _tag, _flags in bad_cases:
        # bit5-only 时长度规则不成立；这里给 1536 B（按 PACK12 算的长度）当 payload，
        # 冲突判定必须在**算长度之前**发生 —— 所以无论 payload 多长都该抛。
        _blob = _mk_flags(_flags, pack12(samples))
        _direct = _must_frame_error(_blob)
        _dec = StreamDecoder()
        _dec.feed(_blob)
        check("坏帧禁令：%s -> FrameError 且计入坏帧" % _tag,
              _direct and _dec.bad_frames >= 1,
              "direct=%s bad_frames=%d" % (_direct, _dec.bad_frames))

    print("-" * 66)
    if fails:
        print("protocol.py 自测失败 %d 项：%s" % (len(fails), ", ".join(fails)))
        return 1
    print("protocol.py 自测全部通过")
    return 0


def force_utf8_stdio():
    """Windows 控制台默认 cp936，会把中文日志打成乱码；统一改 UTF-8 输出。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except (AttributeError, ValueError):
            pass


if __name__ == "__main__":
    force_utf8_stdio()
    sys.exit(_selftest())
