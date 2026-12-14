#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
sim/gen_rv_dispatch.py -- D1: the **resident dispatcher** image for the RV soft core.

What this file is
-----------------
Until v1.3.2 the only way to change what the soft core does was `RVLOAD`
(`idx62.HOLD=1` + push a new image through the IROM window): every function
switch = stop the core, rewrite 1280 words, restart from 0x0.  `core_v13` added
the mailbox (`idx79 RV_TASK` / `idx80 RV_ACK`), and this image is the software
half of it: **load once, then switch functions by writing one word**.

    [word 0]        _start   -> publishes idx55/57/59, then the dispatch loop
    [dispatch]      poll idx79; act only when the *full 32-bit word* changed;
                    ACK "taken" immediately, jump into the body; when the body
                    comes back ACK "done"
    [body_zip]      the RVZ-v2 compressor body from sim/gen_rv_zip.py
    [body_deep]     the MIN/MAX envelope body from sim/gen_rv_deep.py
    [body_featx]    the ten-feature body from sim/gen_rv_prog.py (v1.13.0 / M.3)
    [body_env]      the 128-bucket preview-envelope body (v1.16.0, task 0x0004)
    [1024..1279]    the RVZ CRC32 table (word 1024, absolute -- the zip body
                    hard-codes 0x0002_1000 today, so it must stay there)

The bodies are *not* copies.  `gen_rv_zip.build_body()`,
`gen_rv_deep.build_body()` and `gen_rv_prog.build_featx_body()` emit them from
the same program text that produces the standalone images; `build_env_body()`
below is the task-4 preview envelope (it has no standalone image); the
differences are
(a) no identity publication (the dispatcher owns idx55/57/59), (b) no
tap/descriptor poll (the task word is the trigger), (c) the envelope body takes
**n in s4** as a *runtime* input instead of reading IROM descriptor word 16375,
(d) FEATX reads the frozen rv_zip tap frame through idx26/27 instead of the IROM
frame buffer (the IROM is 2048 words since v1.12.0 -- word 8192 would alias onto
word 0 and overwrite this very image) and publishes its ten words to the rv_zip
result area (idx28/29/30) instead of the IROM feature block, and (e) the
trailing `j loop` becomes a `dispatch_park: j dispatch_park` sentinel that this
file patches into `j <dispatcher done label>` once the body's final address is
known (v1.16.0: `body_env` follows the same rule -- frozen tap via idx26/27,
128 result words via idx28/29/30, 12-bit codes).  All bodies are position
independent: every internal branch/jump is PC-relative and the only `lui`s are
*data* addresses (0x2_xxxx staging / 0x1000_0000 MMIO), so placing a body at a
nonzero word offset needs no relocation pass -- just the one patch.

Task word  (`idx79 RV_TASK`, PS write / soft-core read via the second read view)
-------------------------------------------------------------------------------
    idx79[15:0]   task id   0x0001 = RVZ compress, 0x0002 = deep envelope,
                             0x0003 = FEATX ten features (v1.13.0 / M.3),
                             0x0004 = preview envelope (v1.16.0 / ENV),
                            0x0000 = idle (acknowledged, nothing runs)
    idx79[23:16]  **epoch**  PS increments it on every request (8 bit, wraps).
                            It is what makes "the same task again" a NEW request:
                            the dispatcher de-dupes on the whole 32-bit word, so
                            {task, epoch} is the request identity.
    idx79[31:24]  **k** = n / 1024 (1..128) for task 0x0002; **step = n / 128
                            (1..8)** for task 0x0004; 0 otherwise.
                            n is a *runtime* value (FMT 6 must work for every
                            PRE: n = 1024..131072), so it cannot be baked into
                            the image and it cannot come from the IROM descriptor
                            (writing that needs HOLD=1 = the reload we remove).
                            The dispatcher turns it into n and puts it in **s4**,
                            the register the envelope body already uses for n.
                            Task 0x0003 takes **no k** (its frame is the 1024
                            samples of the frozen tap; k != 0 -> err).
                            Task 0x0004 (preview envelope) takes **k = step**:
                            the PS computes step = n/128 = g_ns/128 (the same
                            integer division as ARM `env_build()`), 1..8 for
                            n = 128..1024; the dispatcher puts step in **s4**
                            (like task 2 puts n there) and body_env reads the
                            first 128*step tap samples.  k = 0 or k > 8 -> err.

    `RV_TASK_WORD(task, epoch, k)` in sw/ps/rv_dispatch_prog.h builds this word.

The FEATX result area (task 0x0003, v1.13.0 / M.3)
--------------------------------------------------
The body rewrites the rv_zip result area through the CPU view and the PS reads
it back through the usual PS view (idx28 = word address, idx29 = that word):

    idx28 = 0    start writing at word 0 and "I took the frozen tap frame"
    idx29 = x    push one of the ten features
    idx30 = 10   publish: idx30 reads back 10, idx32.res_done = 1

Feature order (frozen; the PS `feat10()` uses the same ten words in the same
order): min, max, sum, zc(zcf+zcl), zcf, zcl, above, alm, almn, trig.
The body only **publishes** them; the mismatch count is computed by the PS
(that way one wrong published word shows up as a mismatch instead of being
hidden by the soft core's own comparison).

The ENV result area (task 0x0004, v1.16.0)
------------------------------------------
Same rv_zip result area and the same idx28/29/30 protocol as FEATX:

    idx28 = 0    start writing at word 0 and "I took the frozen tap frame"
    idx29 = x    push one of the 128 result words
    idx30 = 128  publish: idx30 reads back 128, idx32.res_done = 1, tap_busy = 0

Each result word is `(max << 16) | min` over one bucket of **step** samples
(12-bit codes, no left alignment); result word p = bucket p = samples
[p*step, p*step+step), p = 0..127.  `step` is the task word's k field (1..8):
the body only reads the first 128*step tap samples (the rest of the frozen
frame is ignored / pad).  With k=8 that is all 1024 samples (the old fixed
behaviour); k=4 covers 512, k=1 covers 128 -- exactly ARM `env_build()`'s
`step = n / 128` with the tail beyond 128*step dropped.
This is the soft-core twin of the ARM `env_build()` packed word:
`g_env[2p]` (min) sits in the low half, `g_env[2p+1]` (max) in the high half.
If the PS posts task 4 without a frozen frame (`tap_ready = 0`), the body still
runs and ACKs done, but `idx28 = 0` is not accepted (tap_busy stays 0) and the
final `idx30 = 128` publish is dropped by the tap_busy gate -- the PS must arm
idx32, drain one full frame and then post, exactly like task 3.

ACK word  (`idx80 RV_ACK`, soft-core write / PS read)
-----------------------------------------------------
    idx80[15:0]   the task id this ACK is about (echo of idx79[15:0])
    idx80[23:16]  the epoch this ACK is about (echo of idx79[23:16])
    idx80[24]     busy  -- this task is running right now
    idx80[25]     done  -- this task finished and its results are published
    idx80[26]     err   -- unknown task id, or an invalid k (no body ran)
    idx80[31:27]  reserved, written as 0

Ordering (frozen -- the PS relies on it):

    PS writes idx79 = {k, epoch, task}
      -> core writes idx80 = {epoch, task, busy=1}          <- "I took it"
      -> the body runs (results go to their usual addresses)
      -> core writes idx80 = {epoch, task, done=1, busy=0}  <- "results ready"
      -> back to the poll loop

De-dupe / re-request: the dispatcher compares the **whole 32-bit** idx79 word
against the last one it acted on.
    · same task + **same epoch**  -> duplicate, nothing runs
      (`deep_env_capture()` called twice for the same frozen record must not
      compress twice)
    · same task + **new epoch**   -> a NEW request, it runs again
      (`deep_env_capture()` called twice for two different frozen records must
      run twice -- otherwise the PS would read the previous envelope with a
      perfectly plausible length and silently show stale buckets)
An invalid word is acknowledged once with err=1 and changes nothing else.

Why the busiest bit of this file is "ACK immediately, then run"
---------------------------------------------------------------
The PS's switch criterion is "ACK's task id (and epoch) match" -- so the ACK at
"taken" must be visible within one poll pass (tens of cycles), not after the
job.  The body itself is millisecond-scale work (RVZ compress = 1024 taps,
envelope = up to 131072 points), so "taken" and "results ready" are two
different events and the PS waits for both in that order.

MMIO used (all already in the core_v13 whitelist; no new write permission)
-------------------------------------------------------------------------
    idx55 FEATVER  write 0x46540003 ("resident dispatcher" -- distinguishes it
                   from the FEATX image 0x46540001 and the deep image 0x46540002)
    idx56 PLSEQ    write -> rv_bridge +1.  Written once per poll pass: this is
                   the soft core's live "I am still running" counter, and the
                   "no reset across switches" evidence is that it keeps growing.
    idx57 MAGIC    write 0x53434F50 ("SCOP")
    idx59 WORDS    write low 16 bits of the IROM header word (16368)
    idx79 RV_TASK  read  via rv_bridge's `cpu_rd_idx/cpu_rd_data` second view
    idx80 RV_ACK   write (the only CPU write permission core_v13 added)
    + whatever the two bodies already use (idx16..20 / idx26..33, idx19, idx30)
    The dispatcher's only state register is `gp` (x3 = last task word); neither
    body touches x3 -- asserted at build time.

Files written (repo root):
    sim/prog_dispatch.hex       1280 words: 1024 code/fill + 256-word CRC table
    sw/ps/rv_dispatch_prog.h    same words as a C array (--header <path>)
                                #define RV_DISPATCH_WORDS 1280U (< RV_CODE_MAX_WORDS
                                = 4096) + the task/ACK bit table as macros

Usage:
    python sim/gen_rv_dispatch.py                 # writes the .hex
    python sim/gen_rv_dispatch.py --selftest      # assemble + EXECUTE on a built-in
                                                  # RV32I interpreter (dispatch, ACK
                                                  # order, epoch, de-dupe, invalid k)
    python sim/gen_rv_dispatch.py --header X.h    # C header only
    python sim/gen_rv_dispatch.py --listing       # one line per machine word
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import gen_rv_prog as grp            # noqa: E402  (the repo's hand assembler)
import gen_rv_zip as gzip_           # noqa: E402  (RVZ body + CRC table)
import gen_rv_deep as gdeep          # noqa: E402  (envelope body + reference)


# ---------------------------------------------------------------------------
# 1. Contract constants (one place; scope_v1.h / the TB repeat them)
# ---------------------------------------------------------------------------

IROM_BASE   = 0x00020000
MMIO_BASE   = 0x10000000

IDX_TASK    = 79
IDX_ACK     = 80
IDX_FEATVER = 55
IDX_PLSEQ   = 56
IDX_RV_MAGIC = 57
IDX_RV_WORDS = 59

MM_TASK    = IDX_TASK * 4        # 0x13C
MM_ACK     = IDX_ACK * 4         # 0x140
MM_FEAT    = IDX_FEATVER * 4     # 0x0DC
MM_PLSEQ   = IDX_PLSEQ * 4       # 0x0E0
MM_MAGIC   = IDX_RV_MAGIC * 4    # 0x0E4
MM_WORDS   = IDX_RV_WORDS * 4    # 0x0EC

TASK_IDLE  = 0x0000
TASK_ZIP   = 0x0001
TASK_DEEP  = 0x0002
TASK_FEATX = 0x0003              # v1.13.0 / M.3: FEATX through the task word
TASK_ENV   = 0x0004              # v1.16.0: preview envelope through the task word

FEATX_ITEMS = 10                 # result area words the FEATX body publishes
ENV_BUCKETS = 128                # result words the ENV body publishes (= n / step)
ENV_STEP_MIN = 1                 # k = step = n/128, 1..8 for n = 128..1024
ENV_STEP_MAX = 8                 # k = 8 -> n = 1024 (all 1024 tap samples)

TASK_EPOCH_SHIFT = 16            # idx79[23:16]
TASK_K_SHIFT     = 24            # idx79[31:24]
TASK_K_MAX       = 128           # k = n/1024, n <= 131072

ACK_BUSY   = 1 << 24
ACK_DONE   = 1 << 25
ACK_ERR    = 1 << 26
ACK_EPOCH_SHIFT = 16
ACK_TASK_MASK   = 0xFFFF

FEATVER_DISPATCH = 0x46540003    # "FT" | 3 -- the resident dispatcher
RV_MAGIC         = 0x53434F50

CODE_WORDS  = 1024               # CRC table is fixed at word 1024 (zip body)
CRC_WORD    = gzip_.CRC_WORD     # 1024
IMAGE_WORDS = gzip_.IMAGE_WORDS  # 1280 = 1024 code/fill + 256 CRC table
HDR_WORD    = 16368              # {16'hA55A, words} written by RVLOAD last

assert IMAGE_WORDS < 4096, "RV_CODE_MAX_WORDS = 4096 (scope_v1.h)"
assert CRC_WORD == 1024


# ---------------------------------------------------------------------------
# 2. Assembler with external (absolute) labels
# ---------------------------------------------------------------------------

class DispAsm(grp.Asm):
    """Asm + `beqz/bnez` + a label table that can carry absolute word addresses.

    The dispatcher lives at word 0, so an "absolute" byte address is also its
    local offset: seeding `labels` with the final address of `body_zip` /
    `body_deep` makes the normal PC-relative encoder do the right thing.
    """

    def _encode(self, mn, ops, pc, labels):
        if mn in ("beqz", "bnez"):
            rs = grp.REGS[ops[0]]
            imm = labels[ops[1]] - pc
            return grp._b(imm, 0, rs, 0 if mn == "beqz" else 1)
        return super()._encode(mn, ops, pc, labels)

    def assemble(self, ext=None):
        labels, total = self._layout()
        if ext:
            for name, abs_byte in ext.items():
                if name in labels:
                    raise ValueError("external label collides: %r" % name)
                labels[name] = abs_byte
        out, pc = [], 0
        for kind, val in self.items:
            if kind == "label":
                continue
            text = val.replace(",", " ").split()
            if not text:
                continue
            out.append(self._encode(text[0], text[1:], pc, labels) & 0xFFFFFFFF)
            pc += 4
        assert pc == total
        return out


# ---------------------------------------------------------------------------
# 3. The dispatcher
# ---------------------------------------------------------------------------

def _dispatcher_asm():
    """The dispatch loop.  Register plan:

        s1  MMIO base 0x1000_0000          gp (x3)  last idx79 word acted on
        t0..t4  scratch                    s4       n = k*1024 handed to body_deep

    gp is the only state that must survive a body call: the bodies use
    s0..s11/a0..a7/t0..t6/ra and never touch x3 (checked by
    `_check_body_register_discipline`), and we return with a direct `j` -- not
    `jal` -- because the zip body clobbers `ra` in its `emit` subroutine.
    """
    a = DispAsm()

    a("lui s1, 0x%X" % (MMIO_BASE >> 12))       # 0x1000_0000
    # ---- identity: this is the resident dispatcher image -------------------
    a("lui t0, 0x46540")
    a("addi t0, t0, 3")                          # 0x4654_0003
    a("sw t0, 0x%03X(s1)" % MM_FEAT)             # idx55 FEATVER
    a("lui t0, 0x53435")
    a("addi t0, t0, -176")                       # 0x5343_4F50
    a("sw t0, 0x%03X(s1)" % MM_MAGIC)            # idx57 RV_MAGIC
    # idx59 = low 16 bits of the IROM header word (16368 = 0x2_FFC0)
    a("lui t1, 0x30")
    a("addi t1, t1, -64")                        # 0x0003_0000 - 64
    a("lw t2, 0(t1)")
    a("slli t2, t2, 16")
    a("srli t2, t2, 16")                         # words[15:0]
    a("sw t2, 0x%03X(s1)" % MM_WORDS)            # idx59 RV_WORDS
    a("mv gp, x0")                               # last task word = 0 == idle

    # ---- poll: act only on a change of the *whole* 32-bit task word ---------
    a.label("loop")
    a("sw x0, 0x%03X(s1)" % MM_PLSEQ)            # idx56: rv_bridge +1 (run counter)
    a("lw t0, 0x%03X(s1)" % MM_TASK)             # idx79 RV_TASK (cpu read view)
    a("beq t0, gp, loop")                        # unchanged -> nothing to do
    a("mv gp, t0")                               # remember it (de-dupe)
    # task id = idx79[15:0]; `andi rd, rs, 0xFFFF` cannot encode (the 12-bit
    # immediate sign-extends to -1), so mask with slli/srli.
    a("slli t1, t0, 16")
    a("srli t1, t1, 16")
    a("beqz t1, ack_idle")
    a("li t2, %d" % TASK_ZIP)
    a("beq t1, t2, take_zip")
    a("li t2, %d" % TASK_DEEP)
    a("beq t1, t2, take_deep")
    a("li t2, %d" % TASK_FEATX)
    a("beq t1, t2, take_featx")
    a("li t2, %d" % TASK_ENV)
    a("beq t1, t2, take_env")
    a("j ack_err")                               # unknown task id

    # ---- RVZ: no n, so idx79[31:24] must be 0 -----------------------------
    a.label("take_zip")
    a("srli t3, t0, %d" % TASK_K_SHIFT)          # k
    a("bnez t3, ack_err")                        # RVZ 不带 n
    a("lui t2, 0x1000")                          # bit24 busy
    a("jal ra, ack_wr")
    a("j body_zip")

    # ---- deep envelope: 1 <= k <= 128, n = k*1024 goes into s4 -------------
    a.label("take_deep")
    a("srli t3, t0, %d" % TASK_K_SHIFT)          # k = n/1024
    a("beqz t3, ack_err")                        # n must be >= 1024
    a("li t4, %d" % TASK_K_MAX)
    a("bltu t4, t3, ack_err")                    # k > 128 -> n > 131072
    a("slli s4, t3, 10")                         # s4 = n  <- the body's input
    a("lui t2, 0x1000")                          # bit24 busy
    a("jal ra, ack_wr")
    a("j body_deep")

    # ---- FEATX (v1.13.0 / M.3): no n either, frame = frozen tap -----------
    a.label("take_featx")
    a("srli t3, t0, %d" % TASK_K_SHIFT)          # k
    a("bnez t3, ack_err")                        # FEATX 不带 n
    a("lui t2, 0x1000")                          # bit24 busy
    a("jal ra, ack_wr")
    a("j body_featx")

    # ---- ENV (v1.16.0): preview envelope; k = step = n/128 (1..8), goes in s4 -
    a.label("take_env")
    a("srli t3, t0, %d" % TASK_K_SHIFT)          # k = step
    a("beqz t3, ack_err")                        # step must be >= 1 (n >= 128)
    a("li t4, %d" % ENV_STEP_MAX)
    a("bltu t4, t3, ack_err")                    # step > 8 -> n > 1024
    a("mv s4, t3")                               # s4 = step <- the body's input
    a("lui t2, 0x1000")                          # bit24 busy
    a("jal ra, ack_wr")
    a("j body_env")

    # ---- idle: acknowledged with all flags 0, nothing runs -----------------
    a.label("ack_idle")
    a("mv t2, x0")
    a("jal ra, ack_wr")
    a("j loop")

    # ---- unknown / invalid: err, and no body runs --------------------------
    a.label("ack_err")
    a("lui t2, 0x4000")                          # bit26 err
    a("jal ra, ack_wr")
    a("j loop")

    # ---- a body came back: publish done (busy=0), then poll again ----------
    a.label("done")
    a("lui t2, 0x2000")                          # bit25 done
    a("jal ra, ack_wr")
    a("j loop")

    # ---- ack_wr: t2 = flags -> idx80 = {epoch8, task, flags} ---------------
    #      task id + epoch are always echoed from gp, i.e. from the exact task
    #      word this ACK is about (busy, done and err all go through here).
    a.label("ack_wr")
    a("slli t1, gp, 16")
    a("srli t1, t1, 16")                         # idx79[15:0]
    a("srli t3, gp, %d" % TASK_EPOCH_SHIFT)
    a("andi t3, t3, 0xFF")                       # idx79[23:16]
    a("slli t3, t3, %d" % ACK_EPOCH_SHIFT)       # -> idx80[23:16]
    a("or t3, t3, t1")
    a("or t3, t3, t2")
    a("sw t3, 0x%03X(s1)" % MM_ACK)              # idx80 RV_ACK
    a("ret")

    return a


def _check_body_register_discipline(name, asm):
    """The dispatcher keeps its state in gp; a body that clobbers it is a silent
    protocol bug, so it is a build-time error here."""
    for kind, val in asm.items:
        if kind != "ins":
            continue
        toks = set(val.replace(",", " ").replace("(", " ").replace(")", " ")
                       .split())
        bad = toks & {"gp", "x3"}
        if bad:
            raise AssertionError("%s touches dispatcher state registers %s: %r"
                                 % (name, sorted(bad), val))


def build_dispatcher(ext=None):
    return _dispatcher_asm().assemble(ext)


_LAST_ENV_ASM = None


def build_env_body():
    """One-shot preview-envelope body for the resident dispatcher (task 0x0004).

    Returns (words, park_index).  Reads the frozen rv_zip tap frame through
    idx26/idx27 (left aligned 16-bit words; 12-bit code = word >> 4).  **step
    arrives in s4** from the dispatcher (k = step = n/128, 1..8): the body
    folds `step` samples into one bucket (bucket p = samples
    [p*step, p*step+step)), so only the first 128*step tap samples are read
    (the rest of the frozen frame is ignored / pad -- same tail-drop as ARM
    `env_build()`), pushes 128 result words `(max << 16) | min` (12-bit codes)
    through idx29 and publishes idx30 = 128.

    `idx28 = 0` resets the result write pointer and "takes the frame": the RTL
    accepts that only when tap_ready=1 (clears tap_ready, sets tap_busy), and
    the final publish is gated by tap_busy.  The PS must therefore arm idx32
    and drain one full frame before posting task 4 -- exactly like task 3.
    If no frame is frozen the body still runs and ACKs done, but the publish is
    dropped (res_done stays 0), which is the rv_zip contract, not a failure.

    Position independent, no identity publication, and ends with the
    `dispatch_park: j dispatch_park` sentinel that `build_image()` patches into
    `j <done>` once the body's final address is known.
    """
    global _LAST_ENV_ASM
    a = grp.Asm()
    a("lui s1, 0x10000")               # s1 = MMIO 0x1000_0000
    # idx28 = 0: wptr = 0 and "I took the frozen frame" (only accepted while
    # tap_ready=1; it also sets tap_busy, which lets the idx30 publish through).
    a("sw x0, 0x70(s1)")               # MM_RES_ADDR = 28*4
    a("li s2, %d" % ENV_BUCKETS)       # buckets left
    # s4 = step (1..8) is the dispatcher's input -- do NOT overwrite it here.
    a("mv s3, x0")                     # tap address a = 0
    a.label("env_outer")
    a("li s5, 0xFFFF")                 # min = 0xFFFF (lui+addi)
    a("mv s6, x0")                     # max = 0
    a("mv s7, x0")                     # i = 0
    a.label("env_inner")
    a("sw s3, 0x68(s1)")               # MM_TAP_ADDR = 26*4: addr = a
    a("lw t0, 0x6C(s1)")               # MM_TAP_DATA = 27*4: {16'h0, v<<4}
    a("srli t0, t0, 4")                # 12-bit code
    a("bltu s5, t0, env_min_ok")       # min < v -> keep min
    a("mv s5, t0")
    a.label("env_min_ok")
    a("bltu s6, t0, env_max_take")     # max < v -> take v
    a("j env_max_ok")
    a.label("env_max_take")
    a("mv s6, t0")
    a.label("env_max_ok")
    a("addi s3, s3, 1")                # a++
    a("addi s7, s7, 1")                # i++
    a("bltu s7, s4, env_inner")        # while i < step (s4)
    a("slli t1, s6, 16")               # max << 16
    a("or t1, t1, s5")                 # (max << 16) | min
    a("sw t1, 0x74(s1)")               # MM_RES_DATA = 29*4: push one result word
    a("addi s2, s2, -1")
    a("bne s2, x0, env_outer")         # 128 buckets
    a("li t2, %d" % ENV_BUCKETS)
    a("sw t2, 0x78(s1)")               # MM_RES_LEN = 30*4: publish len = 128
    # ---- park: the dispatcher patches this into `j <done>` ---------------
    a.label("dispatch_park")
    a("j dispatch_park")
    _LAST_ENV_ASM = a
    labels, _total = a._layout()
    return a.assemble(), labels["dispatch_park"] // 4


def env_ref_words(taps, step=ENV_STEP_MAX):
    """Reference for task 0x0004 (independent of the RV32I text above).

    1024 left-aligned tap words -> 128 words `(max << 16) | min` over buckets
    of `step` samples (bucket p = [p*step, p*step+step)), 12-bit codes; only the
    first 128*step samples are used (tail dropped).  This is the packed form of
    the ARM `env_build()` output with `step = n/128`: `g_env[2p] = min`,
    `g_env[2p+1] = max`.
    """
    if len(taps) != ENV_BUCKETS * ENV_STEP_MAX:
        raise ValueError("env_ref_words: expected 1024 samples, got %d" % len(taps))
    if not (ENV_STEP_MIN <= step <= ENV_STEP_MAX):
        raise ValueError("env_ref_words: step %r outside 1..8" % (step,))
    out = []
    for p in range(ENV_BUCKETS):
        base = p * step
        mn = 0xFFFF
        mx = 0
        for i in range(step):
            v = (taps[base + i] >> 4) & 0xFFF
            if v < mn:
                mn = v
            if v > mx:
                mx = v
        out.append(((mx & 0xFFFF) << 16) | (mn & 0xFFFF))
    return out


def build_image():
    """dispatcher + RVZ + deep + FEATX + ENV bodies + 0 fill to 1024 + CRC table."""
    # -- the bodies (position independent; park sentinel at the end) ----------
    zip_words, zip_park = gzip_.build_body()
    deep_words, deep_park = gdeep.build_body()
    featx_words, featx_park = grp.build_featx_body()
    env_words, env_park = build_env_body()
    _check_body_register_discipline("body_zip", gzip_._LAST_ASM)
    _check_body_register_discipline("body_deep", gdeep._LAST_ASM)
    _check_body_register_discipline("body_featx", grp._LAST_FEATX_ASM)
    _check_body_register_discipline("body_env", _LAST_ENV_ASM)

    # -- pass 1: the dispatcher's size does not depend on the jump targets ----
    #    (any plausible values work; only the instruction count matters)
    disp_words = build_dispatcher({"body_zip": 0, "body_deep": 4,
                                   "body_featx": 8, "body_env": 12})
    disp_len = len(disp_words)
    zip_at = disp_len
    deep_at = zip_at + len(zip_words)
    featx_at = deep_at + len(deep_words)
    env_at = featx_at + len(featx_words)

    # -- pass 2: assemble with the real absolute addresses -------------------
    ext = {"body_zip": zip_at * 4, "body_deep": deep_at * 4,
           "body_featx": featx_at * 4, "body_env": env_at * 4}
    disp_words = build_dispatcher(ext)
    assert len(disp_words) == disp_len
    labels, _total = _dispatcher_asm()._layout()
    done_at = labels["done"]                 # byte offset (= absolute, word 0)

    # -- patch the four park sentinels into `j done` -------------------------
    def patch(words, park, at_word):
        assert words[park] == 0x0000006F, (
            "body park word is 0x%08x, expected `j .`" % words[park])
        disp = done_at - (at_word * 4 + park * 4)
        words[park] = grp._j(disp, 0) & 0xFFFFFFFF

    patch(zip_words, zip_park, zip_at)
    patch(deep_words, deep_park, deep_at)
    patch(featx_words, featx_park, featx_at)
    patch(env_words, env_park, env_at)

    code = (list(disp_words) + list(zip_words) + list(deep_words)
            + list(featx_words) + list(env_words))
    if len(code) > CRC_WORD:
        raise AssertionError("code is %d words, CRC table needs word %d"
                             % (len(code), CRC_WORD))
    img = code + [0] * (CRC_WORD - len(code))
    img += list(gzip_.CRC_TABLE)
    assert len(img) == IMAGE_WORDS
    return img


# Layout introspection for the TB header comment / selftest.
def layout():
    zip_words, zip_park = gzip_.build_body()
    deep_words, deep_park = gdeep.build_body()
    featx_words, featx_park = grp.build_featx_body()
    env_words, env_park = build_env_body()
    disp_len = len(build_dispatcher({"body_zip": 0, "body_deep": 4,
                                     "body_featx": 8, "body_env": 12}))
    featx_at = disp_len + len(zip_words) + len(deep_words)
    return {
        "disp_len": disp_len,
        "zip_at": disp_len,
        "zip_len": len(zip_words),
        "deep_at": disp_len + len(zip_words),
        "deep_len": len(deep_words),
        "featx_at": featx_at,
        "featx_len": len(featx_words),
        "env_at": featx_at + len(featx_words),
        "env_len": len(env_words),
        "zip_park": zip_park,
        "deep_park": deep_park,
        "featx_park": featx_park,
        "env_park": env_park,
    }


def program_listing():
    """Human-readable listing of the whole image (dispatcher + bodies)."""
    img = build_image()
    out = []
    lay = layout()
    bounds = [
        (0, lay["disp_len"], "dispatcher"),
        (lay["zip_at"], lay["zip_at"] + lay["zip_len"], "body_zip"),
        (lay["deep_at"], lay["deep_at"] + lay["deep_len"], "body_deep"),
        (lay["featx_at"], lay["featx_at"] + lay["featx_len"], "body_featx"),
        (lay["env_at"], lay["env_at"] + lay["env_len"], "body_env"),
    ]
    for i, w in enumerate(img):
        tag = ""
        for lo, hi, name in bounds:
            if lo <= i < hi:
                tag = name
        out.append("%4d  %08x  %s" % (i, w, tag))
    return out


# ---------------------------------------------------------------------------
# 4. Emitters
# ---------------------------------------------------------------------------

def write_hex(path, words):
    with open(path, "w", encoding="ascii", newline="\n") as f:
        for w in words:
            f.write("%08x\n" % (w & 0xFFFFFFFF))


def write_header(path, words):
    lay = layout()
    lines = [
        "/* SPDX-License-Identifier: Apache-2.0",
        " * GENERATED by sim/gen_rv_dispatch.py -- do not edit by hand.",
        " *",
        " * D1 resident RV dispatcher image for RVLOAD: %d words." % len(words),
        " *   [0..%d)        dispatcher (word 0 is the reset vector)" % lay["disp_len"],
        " *   [%d..%d)  RVZ-v2 compressor body (gen_rv_zip.build_body)"
        % (lay["zip_at"], lay["zip_at"] + lay["zip_len"]),
        " *   [%d..%d) deep-envelope body   (gen_rv_deep.build_body)"
        % (lay["deep_at"], lay["deep_at"] + lay["deep_len"]),
        " *   [%d..%d) FEATX ten-feature body (gen_rv_prog.build_featx_body;"
        % (lay["featx_at"], lay["featx_at"] + lay["featx_len"]),
        " *              reads the 1024-sample frozen rv_zip tap frame and",
        " *              publishes its 10 features into the rv_zip result area)",
        " *   [%d..%d) ENV preview-envelope body (build_env_body;"
        % (lay["env_at"], lay["env_at"] + lay["env_len"]),
        " *              step = k in s4 (1..8): reads the first 128*step samples",
        " *              of the frozen tap frame and publishes 128 buckets of",
        " *              {max<<16 | min} via idx28/29/30)",
        " *   [1024..1280)   RVZ CRC32 table (word 1024 is absolute in the body)",
        " *",
        " * RVLOAD it ONCE, then switch functions by writing idx79:",
        " *   idx79 = (k << 24) | (epoch << 16) | task",
        " *     task  0x0001 RVZ compress / 0x0002 deep envelope /",
        " *           0x0003 FEATX ten features (v1.13.0, M.3) /",
        " *           0x0004 ENV preview envelope (v1.16.0) / 0x0000 idle",
        " *     epoch PS request counter (8 bit, PS increments per request)",
        " *     k     n/1024 for task 0x0002 (1..128, n = 1024..131072);",
        " *           step = n/128 for task 0x0004 (1..8, n = 128..1024; k = 0 or",
        " *           k > 8 -> err ACK); task 0x0001/0x0003 take no k (k != 0 -> err)",
        " *   idx80 = {reserved[31:27]=0, err[26], done[25], busy[24],",
        " *            epoch[23:16], task[15:0]}",
        " * PS: write idx79, wait ACK[15:0]==task && ACK[23:16]==epoch && ACK[24]==1",
        " *     (taken), then ACK[25]==1 (results ready).  Same task + same epoch",
        " *     is a duplicate and does NOT run again; a new epoch does.",
        " * FEATX (task 3) result area: the body writes idx28=0 (wptr=0) then pushes",
        " *     10 words through idx29 and publishes idx30=10.  The PS reads them",
        " *     through the PS view (write idx28=word, read idx29).  Order is",
        " *     min,max,sum,zc,zcf,zcl,above,alm,almn,trig (== the PS's feat10).",
        " * ENV (task 4) result area: the body writes idx28=0 (wptr=0, takes the",
        " *     frozen tap frame -- the PS must arm idx32 and drain one frame",
        " *     first), pushes 128 words via idx29 and publishes idx30=128.",
        " *     k (= idx79[31:24]) is step = n/128 (1..8); result word p (0..127)",
        " *     = (max << 16) | min of samples [p*step, p*step+step), 12-bit codes,",
        " *     and only the first 128*step tap samples are read (tail dropped,",
        " *     same as ARM env_build()); the PS reads",
        " *     the 128 words through the PS view (write idx28=word, read idx29).",
        " *     If no frame was frozen (tap_ready=0) the body ACKs done but the",
        " *     publish is dropped by the tap_busy gate (res_done stays 0).",
        " * The IROM head word at 16368 ({16'hA55A, words}) is written by RVLOAD.",
        " */",
        "#ifndef RV_DISPATCH_PROG_H",
        "#define RV_DISPATCH_PROG_H",
        "",
        "#define RV_DISPATCH_WORDS %dU" % len(words),
        "#define RV_DISPATCH_FEATVER 0x%08XUL" % FEATVER_DISPATCH,
        "",
        "/* task ids for idx79[15:0] */",
        "#define RV_TASK_IDLE 0x%04XU" % TASK_IDLE,
        "#define RV_TASK_ZIP 0x%04XU" % TASK_ZIP,
        "#define RV_TASK_DEEP 0x%04XU" % TASK_DEEP,
        "#define RV_TASK_FEATX 0x%04XU" % TASK_FEATX,
        "#define RV_TASK_ENV 0x%04XU" % TASK_ENV,
        "",
        "/* task 0x0003 (FEATX): result area holds this many 32-bit feature words */",
        "#define RV_FEATX_ITEMS %dU" % FEATX_ITEMS,
        "",
        "/* task 0x0004 (ENV): 128 buckets x k samples; k = idx79[31:24] = step = n/128 (1..8) */",
        "#define RV_ENV_ITEMS %dU" % ENV_BUCKETS,
        "#define RV_ENV_STEP_MIN %dU" % ENV_STEP_MIN,
        "#define RV_ENV_STEP_MAX %dU" % ENV_STEP_MAX,
        "#define RV_ENV_STEP %dU      /* = RV_ENV_STEP_MAX (legacy name) */" % ENV_STEP_MAX,
        "",
        "/* idx79 field shifts / limits */",
        "#define RV_TASK_EPOCH_SHIFT %d" % TASK_EPOCH_SHIFT,
        "#define RV_TASK_K_SHIFT %d" % TASK_K_SHIFT,
        "#define RV_TASK_K_MAX %dU" % TASK_K_MAX,
        "",
        "/* idx80 RV_ACK bits (soft core -> PS) */",
        "#define RV_ACK_BUSY 0x%08XU" % ACK_BUSY,
        "#define RV_ACK_DONE 0x%08XU" % ACK_DONE,
        "#define RV_ACK_ERR 0x%08XU" % ACK_ERR,
        "#define RV_ACK_EPOCH_SHIFT %d" % ACK_EPOCH_SHIFT,
        "#define RV_ACK_TASK_MASK 0x%08XU" % ACK_TASK_MASK,
        "",
        "/* build the task word: epoch wraps at 8 bit, k = n/1024 */",
        "#define RV_TASK_WORD(task, epoch, k) \\",
        "    (((((unsigned)(k)) & 0xFFU) << RV_TASK_K_SHIFT) | \\",
        "     ((((unsigned)(epoch)) & 0xFFU) << RV_TASK_EPOCH_SHIFT) | \\",
        "     (((unsigned)(task)) & 0xFFFFU))",
        "",
        "static const unsigned int rv_dispatch_words[RV_DISPATCH_WORDS] = {",
    ]
    for i in range(0, len(words), 6):
        chunk = words[i:i + 6]
        lines.append("    " + " ".join("0x%08XU," % (w & 0xFFFFFFFF) for w in chunk))
    lines += ["};", "", "#endif /* RV_DISPATCH_PROG_H */", ""]
    with open(path, "w", encoding="ascii", newline="\n") as f:
        f.write("\n".join(lines))


# ---------------------------------------------------------------------------
# 5. A small RV32I interpreter + the dispatch bench's MMIO model
# ---------------------------------------------------------------------------
#
# Why: the TB (sim/tb_rv_dispatch_prog.sv) proves it on the real CPU; this
# interpreter lets the *generator itself* be re-verified without iverilog, and
# lets CI exercise the protocol (dispatch jump / ACK order / epoch / de-dupe /
# invalid k) in a second, independent implementation.  The MMIO model follows the
# RTL: idx16..20 = rv_deep (record content ((a*7)&0xFFF)<<4), idx26..33 = rv_zip
# (including the tap_ready/tap_busy gate on idx30), idx79/80 = rv_bridge mailbox.

M32 = 0xFFFFFFFF
MMIO_WORDS = 128
IROM_WORDS = 16384


def _s32(x):
    x &= M32
    return x - (1 << 32) if x & 0x80000000 else x


def task_word(task, epoch=0, k=0):
    """The exact word the PS writes to idx79."""
    return (((k & 0xFF) << TASK_K_SHIFT) | ((epoch & 0xFF) << TASK_EPOCH_SHIFT)
            | (task & 0xFFFF)) & M32


def ack_fields(ack):
    return {
        "task": ack & ACK_TASK_MASK,
        "epoch": (ack >> ACK_EPOCH_SHIFT) & 0xFF,
        "busy": (ack >> 24) & 1,
        "done": (ack >> 25) & 1,
        "err": (ack >> 26) & 1,
        "reserved": (ack >> 27) & 0x1F,
    }


class Machine:
    def __init__(self, image, taps=None):
        self.irom = [0] * IROM_WORDS
        for i, w in enumerate(image):
            self.irom[i] = w & M32
        self.irom[HDR_WORD] = (0xA55A << 16) | (len(image) & 0xFFFF)
        self.reg = [0] * 32
        self.pc = 0
        self.steps = 0
        self.mmio = [0] * MMIO_WORDS

        # "PS" side
        self.task = 0                       # idx79
        self.ack = 0                        # idx80
        self.plseq = 0
        self.ack_log = []                   # every idx80 write, in order

        # rv_deep model (idx16..20)
        self.dp_addr = 0
        self.dp_data = 0
        self.dp_done = 0

        # rv_zip model (idx26..33)
        self.tap = taps if taps is not None else [0] * 1024
        self.tap_addr = 0
        self.res = [0] * 1024
        self.wptr = 0
        self.res_len = 0
        self.res_crc = 0
        self.res_done = 0
        self.res_err = 0
        self.tap_ready = 1
        self.tap_busy = 0
        self.pub_cnt = 0

    # -- memory ------------------------------------------------------------
    def _mem_word(self, addr):
        if addr >= MMIO_BASE:
            return self._mmio_read((addr - MMIO_BASE) >> 2)
        return self.irom[((addr - IROM_BASE) & M32) >> 2]

    def _set_mem_word(self, addr, v):
        if addr >= MMIO_BASE:
            self._mmio_write((addr - MMIO_BASE) >> 2, v & M32)
        else:
            self.irom[((addr - IROM_BASE) & M32) >> 2] = v & M32

    def _mmio_read(self, idx):
        if idx == IDX_TASK:
            return self.task
        if idx == IDX_ACK:
            return self.ack
        if idx == 17:
            return self.dp_data
        if idx == 18:
            return (self.dp_done << 1) | 1
        if idx == 27:
            return self.tap[self.tap_addr]
        if idx == 29:
            return self.res[self.mmio[28] & 0x3FF] if 28 < MMIO_WORDS else 0
        if idx == 30:
            return self.res_len
        if idx == 31:
            return self.res_crc
        if idx == 32:
            st = (self.res_done << 1) | self.tap_ready | (self.res_err << 2)
            st |= (self.pub_cnt & 0xFF) << 8
            return st
        if idx == 33:
            return 0x525A0001
        return self.mmio[idx]

    def _mmio_write(self, idx, v):
        v &= M32
        if idx == 16:                                   # rv_deep addr -> read pulse
            self.dp_addr = v & 0x1FFFF
            self.dp_data = gdeep.dp_word(self.dp_addr)
            return
        if idx == 19:                                   # rv_deep CTL
            if v & 0x2:
                self.dp_done = 0
            elif v & 0x1:
                self.dp_done = 1
            return
        if idx == 26:                                   # rv_zip tap address
            self.tap_addr = v & 0x3FF
            return
        if idx == 28:                                   # rv_zip: take the frame
            self.wptr = 0
            self.mmio[28] = v
            if self.tap_ready:
                self.tap_ready = 0
                self.tap_busy = 1
            return
        if idx == 29:
            if self.wptr < 1024:
                self.res[self.wptr] = v
                self.wptr += 1
            else:
                self.res_err = 1
            return
        if idx == 30:
            if self.tap_busy:                           # rv_zip.sv:292 gate
                self.res_len = v & 0xFFFF
                self.res_done = 1
                self.pub_cnt += 1
                self.tap_busy = 0
            return                                      # else: dropped, as on the board
        if idx == 31:
            self.res_crc = v
            return
        if idx == IDX_PLSEQ:
            self.plseq += 1                             # rv_bridge: +1 per write
            return
        if idx == IDX_ACK:
            self.ack = v
            self.ack_log.append(v)
            return
        self.mmio[idx] = v

    # -- one instruction ---------------------------------------------------
    def step(self):
        pc = self.pc
        ins = self.irom[(pc >> 2) & (IROM_WORDS - 1)]
        op = ins & 0x7F
        rd = (ins >> 7) & 0x1F
        f3 = (ins >> 12) & 0x7
        rs1 = (ins >> 15) & 0x1F
        rs2 = (ins >> 20) & 0x1F
        a = self.reg[rs1]
        b = self.reg[rs2]
        nxt = pc + 4
        wr = None
        if op == 0x37:                                       # lui
            wr = ins & 0xFFFFF000
        elif op == 0x13:                                     # op-imm
            imm = (ins >> 20) & 0xFFF
            if imm & 0x800:
                imm -= 0x1000
            if f3 == 0:
                wr = a + imm
            elif f3 == 2:
                wr = 1 if _s32(a) < imm else 0
            elif f3 == 3:
                wr = 1 if (a & M32) < (imm & M32) else 0
            elif f3 == 4:
                wr = a ^ imm
            elif f3 == 6:
                wr = a | imm
            elif f3 == 7:
                wr = a & imm
            elif f3 == 1:
                wr = (a & M32) << ((ins >> 20) & 0x1F)
            elif f3 == 5:
                sh = (ins >> 20) & 0x1F
                if (ins >> 25) & 0x20:
                    wr = _s32(a) >> sh
                else:
                    wr = (a & M32) >> sh
            else:
                raise ValueError("bad op-imm f3=%d at pc=0x%x" % (f3, pc))
        elif op == 0x33:                                     # op
            f7 = ins >> 25
            if f3 == 0:
                wr = (a + b) if f7 == 0 else (a - b)
            elif f3 == 1:
                wr = (a & M32) << (b & 0x1F)
            elif f3 == 2:
                wr = 1 if _s32(a) < _s32(b) else 0
            elif f3 == 3:
                wr = 1 if (a & M32) < (b & M32) else 0
            elif f3 == 4:
                wr = a ^ b
            elif f3 == 5:
                wr = (_s32(a) >> (b & 0x1F)) if f7 & 0x20 else ((a & M32) >> (b & 0x1F))
            elif f3 == 6:
                wr = a | b
            elif f3 == 7:
                wr = a & b
            else:
                raise ValueError("bad op f3=%d at pc=0x%x" % (f3, pc))
        elif op == 0x03:                                     # loads (lw)
            imm = (ins >> 20) & 0xFFF
            if imm & 0x800:
                imm -= 0x1000
            if f3 != 2:
                raise ValueError("unsupported load f3=%d at pc=0x%x" % (f3, pc))
            wr = self._mem_word((a + imm) & M32)
        elif op == 0x23:                                     # stores (sw)
            imm = (((ins >> 25) & 0x7F) << 5) | ((ins >> 7) & 0x1F)
            if imm & 0x800:
                imm -= 0x1000
            if f3 != 2:
                raise ValueError("unsupported store f3=%d at pc=0x%x" % (f3, pc))
            self._set_mem_word((a + imm) & M32, b)
        elif op == 0x63:                                     # branches
            imm = (((ins >> 31) & 1) << 12) | (((ins >> 7) & 1) << 11) | \
                  (((ins >> 25) & 0x3F) << 5) | (((ins >> 8) & 0xF) << 1)
            if imm & 0x1000:
                imm -= 0x2000
            sa, sb = _s32(a), _s32(b)
            ua, ub = a & M32, b & M32
            taken = False
            if f3 == 0:
                taken = ua == ub
            elif f3 == 1:
                taken = ua != ub
            elif f3 == 4:
                taken = sa < sb
            elif f3 == 5:
                taken = sa >= sb
            elif f3 == 6:
                taken = ua < ub
            elif f3 == 7:
                taken = ua >= ub
            else:
                raise ValueError("bad branch f3=%d at pc=0x%x" % (f3, pc))
            if taken:
                nxt = pc + imm
        elif op == 0x6F:                                     # jal
            imm = (((ins >> 31) & 1) << 20) | (((ins >> 12) & 0xFF) << 12) | \
                  (((ins >> 20) & 1) << 11) | (((ins >> 21) & 0x3FF) << 1)
            if imm & 0x100000:
                imm -= 0x200000
            wr = pc + 4
            nxt = pc + imm
        elif op == 0x67:                                     # jalr (ret)
            imm = (ins >> 20) & 0xFFF
            if imm & 0x800:
                imm -= 0x1000
            wr = pc + 4
            nxt = (a + imm) & 0xFFFFFFFE
        elif op == 0x73 and ins == 0x00000073:               # ecall: halt
            self.steps += 1
            return False
        else:
            raise ValueError("unsupported opcode 0x%02x at pc=0x%x" % (op, pc))
        if wr is not None:
            self.reg[rd] = wr & M32
        self.reg[0] = 0
        self.pc = nxt & M32
        self.steps += 1
        return True

    # -- helpers -----------------------------------------------------------
    def run(self, n):
        for _ in range(n):
            if not self.step():
                return False
        return True

    def run_until(self, pred, limit=2 * 1000 * 1000, what="condition"):
        start = self.steps
        while self.steps - start < limit:
            if pred(self):
                return self.steps - start
            if not self.step():
                break
        raise RuntimeError("timeout waiting for %s after %d steps (pc=0x%x, ack=0x%08x)"
                           % (what, self.steps - start, self.pc, self.ack))


def _tap_vector():
    return [v << 4 for v in gzip_.vec_tri100()]


# ---------------------------------------------------------------------------
# 6. Self test -- assemble, then EXECUTE the image and check the protocol
# ---------------------------------------------------------------------------

def selftest():
    ok = True

    def chk(cond, what, extra=""):
        nonlocal ok
        if cond:
            print("  [ok]   %s" % what)
        else:
            ok = False
            print("  [FAIL] %s %s" % (what, extra))

    img = build_image()
    lay = layout()
    print("== image: %d words ==" % len(img))
    print("   dispatcher 0..%d, body_zip %d..%d, body_deep %d..%d, "
          "body_featx %d..%d, body_env %d..%d, crc@1024"
          % (lay["disp_len"] - 1,
             lay["zip_at"], lay["zip_at"] + lay["zip_len"] - 1,
             lay["deep_at"], lay["deep_at"] + lay["deep_len"] - 1,
             lay["featx_at"], lay["featx_at"] + lay["featx_len"] - 1,
             lay["env_at"], lay["env_at"] + lay["env_len"] - 1))
    chk(len(img) == IMAGE_WORDS and IMAGE_WORDS < 4096,
        "image is %d words (< RV_CODE_MAX_WORDS 4096)" % len(img))
    chk(lay["disp_len"] + lay["zip_len"] + lay["deep_len"] + lay["featx_len"]
        + lay["env_len"] <= CRC_WORD,
        "all code fits below the CRC table at word 1024")

    # -- the patched park sentinels must be real jumps to `done` -------------
    labels, _ = _dispatcher_asm()._layout()
    done_at = labels["done"]
    for name, at, park, words in (
            ("zip", lay["zip_at"], lay["zip_park"], img[lay["zip_at"]:lay["zip_at"] + lay["zip_len"]]),
            ("deep", lay["deep_at"], lay["deep_park"], img[lay["deep_at"]:lay["deep_at"] + lay["deep_len"]]),
            ("featx", lay["featx_at"], lay["featx_park"],
             img[lay["featx_at"]:lay["featx_at"] + lay["featx_len"]]),
            ("env", lay["env_at"], lay["env_park"],
             img[lay["env_at"]:lay["env_at"] + lay["env_len"]])):
        w = words[park]
        abs_pc = (at + park) * 4
        imm = (((w >> 31) & 1) << 20) | (((w >> 12) & 0xFF) << 12) | \
              (((w >> 20) & 1) << 11) | (((w >> 21) & 0x3FF) << 1)
        if imm & 0x100000:
            imm -= 0x200000
        chk((w & 0x7F) == 0x6F and (w >> 7) & 0x1F == 0 and abs_pc + imm == done_at,
            "body_%s returns to the dispatcher `done` (j, rd=x0, target %d)"
            % (name, done_at // 4))

    tap = _tap_vector()
    m = Machine(img, tap)

    # -- 0) at reset the task word is 0 == last, so nothing may be ACKed -----
    m.run(500)
    chk(m.ack == 0 and m.ack_log == [] and m.plseq > 0,
        "idle at reset: no ACK, idx56 heartbeat running (%d writes)" % m.plseq)

    # -- 1) task=1 {epoch 1} -> RVZ body, ACK order busy->done --------------
    m.task = task_word(TASK_ZIP, epoch=1)
    n = m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_ZIP and (mm.ack >> 24) & 1,
                    limit=5000, what="ack busy for task 1")
    chk(n < 36324, "task=1 taken (busy=1) after %d instructions (< 36324)" % n)
    f = ack_fields(m.ack)
    chk(f["busy"] == 1 and f["done"] == 0 and f["err"] == 0 and f["epoch"] == 1,
        "first ACK is {task=1, epoch=1, busy=1, done=0, err=0}")
    n = m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_ZIP and (mm.ack >> 25) & 1,
                    limit=2000000, what="ack done for task 1")
    f = ack_fields(m.ack)
    chk(f["busy"] == 0 and f["done"] == 1 and f["epoch"] == 1,
        "second ACK is {task=1, epoch=1, busy=0, done=1} after %d instr" % n)
    chk(f["reserved"] == 0, "ACK[31:27] stays 0")

    want_zip = gzip_.stream_words(gzip_.rvz2_encode(gzip_.vec_tri100()))
    chk(m.res[:len(want_zip)] == want_zip,
        "RVZ result area == reference encoder (%d words, first mismatch %s)"
        % (len(want_zip),
           next((i for i in range(len(want_zip)) if m.res[i] != want_zip[i]), None)))
    chk(m.res_len == len(want_zip), "idx30 len = %d" % len(want_zip))
    chk(m.res_crc == gzip_.crc32(gzip_.rvz2_encode(gzip_.vec_tri100())),
        "idx31 CRC32 = %08x" % m.res_crc)
    zip_first = list(m.res[:len(want_zip)])
    zip_len_first, zip_crc_first = m.res_len, m.res_crc
    chk(m.pub_cnt == 1, "exactly one idx30 publish for one RVZ request")

    # -- 2) task=2 {epoch 2, k=3} -> n=3072 -> 1024 buckets ----------------
    m.task = task_word(TASK_DEEP, epoch=2, k=3)
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_DEEP and (mm.ack >> 24) & 1,
                limit=5000, what="ack busy for task 2")
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_DEEP and (mm.ack >> 25) & 1,
                limit=4000000, what="ack done for task 2")
    f = ack_fields(m.ack)
    chk(f["epoch"] == 2 and f["done"] == 1,
        "deep ACK echoes epoch 2 and done=1")
    want_deep = gdeep.ref_buckets(3072)
    bad = [i for i in range(1024) if m.res[i] != want_deep[i]]
    chk(not bad, "envelope k=3 (n=3072): 1024 buckets == ref_buckets(3072) (first bad %s)"
        % (bad[:4],))
    chk(m.dp_done == 1, "idx19 DP done set by the envelope body")
    chk(m.pub_cnt == 1, "envelope's idx30 write is dropped (tap_busy=0), as on the board")
    chk(not m.ack_log[-1] & ACK_ERR, "valid k=3 is not rejected")

    # -- 2b) task=3 {epoch 11} -> FEATX ten features (v1.13.0 / M.3) --------
    #     The PS arms the tap frame before posting (fw: idx32), so the machine's
    #     `tap_ready` is set; the body's idx28=0 then clears it and sets
    #     tap_busy, which is what lets the final idx30=10 publish through.
    vec = gzip_.vec_tri100()
    m.tap_ready = 1
    pub_before = m.pub_cnt
    m.task = task_word(TASK_FEATX, epoch=11)
    n = m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_FEATX and (mm.ack >> 24) & 1,
                    limit=5000, what="ack busy for task 3")
    chk(n < 5000, "task=3 taken (busy=1) after %d instructions" % n)
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_FEATX and (mm.ack >> 25) & 1,
                limit=400000, what="ack done for task 3")
    f = ack_fields(m.ack)
    chk(f["epoch"] == 11 and f["done"] == 1 and f["busy"] == 0,
        "FEATX ACK echoes epoch 11 and done=1")
    chk(m.res_len == FEATX_ITEMS,
        "FEATX publishes len=%d (result area)" % FEATX_ITEMS)
    chk(m.pub_cnt == pub_before + 1, "FEATX publishes exactly one frame")
    got = []
    for i in range(FEATX_ITEMS):
        m.mmio[28] = i                    # PS view: result-area read address
        got.append(m._mmio_read(29))
    want_featx = grp.feat10_ref([t >> 4 for t in tap])
    chk(got == want_featx,
        "FEATX ten features == feat10_ref (got %r)" % (got,))
    chk(m.res_err == 0, "FEATX did not overflow/push-error the result area")

    # -- 2c) task=4 {epoch 12, k=step=8} -> preview envelope (v1.16.0 / ENV) --
    #     k now carries step = n/128 (1..8): the dispatcher puts k in s4 and
    #     body_env reads the first 128*step frozen-tap samples (bucket p =
    #     samples [p*step, p*step+step)).  step=8 => n=1024 (all samples, the
    #     old fixed behaviour).  PS arms idx32 before posting, body's idx28=0
    #     clears tap_ready / sets tap_busy, final idx30=128 clears tap_busy.
    m.tap_ready = 1
    pub_before = m.pub_cnt
    m.task = task_word(TASK_ENV, epoch=12, k=8)
    n = m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_ENV and (mm.ack >> 24) & 1,
                    limit=5000, what="ack busy for task 4")
    chk(n < 5000, "task=4 taken (busy=1) after %d instructions" % n)
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_ENV and (mm.ack >> 25) & 1,
                limit=400000, what="ack done for task 4")
    f = ack_fields(m.ack)
    chk(f["epoch"] == 12 and f["done"] == 1 and f["busy"] == 0,
        "ENV ACK echoes epoch 12 and done=1")
    chk(m.res_len == ENV_BUCKETS,
        "ENV publishes len=%d (result area)" % ENV_BUCKETS)
    chk(m.pub_cnt == pub_before + 1, "ENV publishes exactly one frame")
    chk(m.tap_busy == 0,
        "ENV publish cleared tap_busy (tap_busy=0 after idx30=128)")
    chk(m.wptr == ENV_BUCKETS,
        "ENV pushed exactly %d result words through idx29" % ENV_BUCKETS)
    want_env = env_ref_words(tap, 8)
    bad = [i for i in range(ENV_BUCKETS) if m.res[i] != want_env[i]]
    chk(not bad,
        "ENV step=8 128 buckets == env_ref_words(tap, 8) (first bad %s)" % (bad[:4],))
    chk(m.res_err == 0, "ENV did not overflow/push-error the result area")

    # -- 2c-bis) ENV de-dupe: same {task=4, epoch=12, k=8} -> must not run --
    ack_before, pub_before = m.ack, m.pub_cnt
    log_before, wptr_before = len(m.ack_log), m.wptr
    m.task = task_word(TASK_ENV, epoch=12, k=8)     # identical 32-bit word
    m.run(3000)
    chk(m.ack == ack_before and m.pub_cnt == pub_before
        and m.wptr == wptr_before and len(m.ack_log) == log_before,
        "ENV de-dupe: same {task=4, epoch=12, k=8} written twice -> no second run")

    # -- 2c-ter) ENV re-request: same task + NEW epoch -> must run again ----
    m.tap_ready = 1
    m.task = task_word(TASK_ENV, epoch=13, k=8)
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_ENV and (mm.ack >> 25) & 1
                and ((mm.ack >> 16) & 0xFF) == 13,
                limit=400000, what="ENV epoch 13")
    f = ack_fields(m.ack)
    chk(f["epoch"] == 13 and f["done"] == 1 and m.pub_cnt == pub_before + 1,
        "ENV same task + new epoch is a NEW request (pub_cnt %d -> %d)"
        % (pub_before, m.pub_cnt))
    chk(m.res[:ENV_BUCKETS] == want_env,
        "ENV re-request runs again and produces the same 128 buckets")

    # -- 2c-quater) ENV with step=4 (n=512) and step=1 (n=128) ---------------
    #     k = step is a RUNTIME input in s4: step=4 reads only the first 512 tap
    #     samples, step=1 the first 128 (buckets are 4 / 1 samples wide).  Each
    #     must equal its own reference AND differ from step=8, otherwise the
    #     body would still be hard-wired to 8.
    for step, ep in ((4, 14), (1, 15)):
        m.tap_ready = 1
        pub_before = m.pub_cnt
        m.task = task_word(TASK_ENV, epoch=ep, k=step)
        m.run_until(lambda mm, ep=ep: (mm.ack & 0xFFFF) == TASK_ENV
                    and (mm.ack >> 25) & 1 and ((mm.ack >> 16) & 0xFF) == ep,
                    limit=400000, what="ENV step=%d" % step)
        f = ack_fields(m.ack)
        want_s = env_ref_words(tap, step)
        bad = [i for i in range(ENV_BUCKETS) if m.res[i] != want_s[i]]
        chk(f["epoch"] == ep and f["done"] == 1 and m.pub_cnt == pub_before + 1
            and m.res_len == ENV_BUCKETS and m.tap_busy == 0,
            "ENV step=%d (n=%d): ACK done, len=128, one publish, tap_busy=0"
            % (step, step * ENV_BUCKETS))
        chk(not bad and want_s != want_env,
            "ENV step=%d: 128 buckets == env_ref_words(tap, %d), differ from step=8 "
            "(first bad %s)" % (step, step, bad[:4]))

    # -- 2c-quinquies) ENV with NO frozen frame: body runs, publish dropped --
    #     tap_ready=0 => the body's idx28=0 is not accepted (tap_busy stays 0)
    #     => the final idx30=128 is dropped by the rv_zip tap_busy gate; the ACK
    #     is still done.  This is why the PS must judge success by
    #     res_done==1 && res_len==128, never by ACK done alone.
    m.tap_ready = 0
    pub_before = m.pub_cnt
    len_before = m.res_len
    m.task = task_word(TASK_ENV, epoch=16, k=8)
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_ENV and (mm.ack >> 25) & 1
                and ((mm.ack >> 16) & 0xFF) == 16,
                limit=400000, what="ENV without frozen frame")
    f = ack_fields(m.ack)
    chk(f["epoch"] == 16 and f["done"] == 1 and m.pub_cnt == pub_before
        and m.res_len == len_before,
        "ENV without a frozen frame (tap_ready=0): ACK done, publish dropped "
        "(pub_cnt %d, res_len %d)" % (m.pub_cnt, m.res_len))
    chk(m.wptr == ENV_BUCKETS and m.tap_busy == 0,
        "ENV without a frozen frame still pushed 128 words, tap_busy stays 0")

    # -- 3) task=1 {epoch 3} -> bit-identical RVZ output --------------------
    m.task = task_word(TASK_ZIP, epoch=3)
    m.tap_ready = 1                       # PS re-arms the frame, as on the board
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_ZIP and (mm.ack >> 25) & 1,
                limit=2000000, what="second task-1 done")
    chk(m.res[:zip_len_first] == zip_first and m.res_len == zip_len_first
        and m.res_crc == zip_crc_first,
        "RVZ with epoch 3 is bit-identical to epoch 1 (%d words, crc %08x)"
        % (zip_len_first, m.res_crc))

    # -- 4) same task + SAME epoch -> duplicate, must not run ---------------
    ack_before, pub_before, log_before = m.ack, m.pub_cnt, len(m.ack_log)
    m.task = task_word(TASK_ZIP, epoch=3)          # identical 32-bit word
    m.run(3000)
    chk(m.ack == ack_before and m.pub_cnt == pub_before
        and len(m.ack_log) == log_before,
        "de-dupe: same {task, epoch} written twice -> no second run (ACK unchanged)")

    # -- 5) same task + NEW epoch -> must run again (the PS re-request case) -
    m.task = task_word(TASK_ZIP, epoch=4)
    m.tap_ready = 1
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_ZIP and (mm.ack >> 25) & 1
                and ((mm.ack >> 16) & 0xFF) == 4,
                limit=2000000, what="task 1 with epoch 4")
    f = ack_fields(m.ack)
    chk(f["epoch"] == 4 and f["done"] == 1 and m.pub_cnt == pub_before + 1,
        "same task + new epoch is a NEW request (pub_cnt %d -> %d)"
        % (pub_before, m.pub_cnt))
    chk(m.res[:zip_len_first] == zip_first,
        "same task + new epoch runs again and produces the same stream (pub_cnt %d)"
        % m.pub_cnt)

    # -- 6) deep with k=1 -> n=1024 (runtime n, G=1) ------------------------
    m.task = task_word(TASK_DEEP, epoch=5, k=1)
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_DEEP and (mm.ack >> 25) & 1
                and ((mm.ack >> 16) & 0xFF) == 5,
                limit=4000000, what="deep with k=1")
    g1 = []
    for b in range(1024):
        code = gdeep.dp_word(b) >> gdeep.SHIFT
        g1.append((code << 16) | code)
    bad = [i for i in range(1024) if m.res[i] != g1[i]]
    chk(not bad, "envelope k=1 (n=1024, G=1): 1024 buckets == single-sample ref "
                 "(first bad %s) -> n really is a runtime input" % (bad[:4],))

    # -- 7) invalid k / unknown task id -> err, no body ---------------------
    def expect_err(word, label):
        pub0 = m.pub_cnt
        m.task = word
        tid = word & 0xFFFF
        ep = (word >> 16) & 0xFF
        # wait for an ACK that is *about this* word, not the previous err
        m.run_until(lambda mm: ((mm.ack >> 26) & 1) == 1
                    and (mm.ack & 0xFFFF) == tid
                    and ((mm.ack >> 16) & 0xFF) == ep,
                    limit=5000, what=label)
        f = ack_fields(m.ack)
        chk(f["err"] == 1 and f["busy"] == 0 and f["done"] == 0
            and f["task"] == tid and f["epoch"] == ep
            and m.pub_cnt == pub0,
            "%s -> ACK {task=0x%04x, epoch=%d, err=1} and no body ran"
            % (label, f["task"], f["epoch"]))

    expect_err(task_word(TASK_DEEP, epoch=6, k=0), "deep with k=0")
    expect_err(task_word(TASK_DEEP, epoch=7, k=129), "deep with k=129")
    expect_err(task_word(TASK_ZIP, epoch=8, k=2), "RVZ with k=2 (RVZ takes no n)")
    expect_err(task_word(TASK_FEATX, epoch=12, k=1), "FEATX with k=1 (FEATX takes no n)")
    expect_err(task_word(TASK_ENV, epoch=17, k=0), "ENV with k=0 (step must be 1..8)")
    expect_err(task_word(TASK_ENV, epoch=18, k=9), "ENV with k=9 (step > 8 -> n > 1024)")
    expect_err(task_word(0x0007, epoch=9), "unknown task 7")

    # -- 8) idle task 0 ------------------------------------------------------
    m.task = task_word(TASK_IDLE, epoch=0)
    m.run_until(lambda mm: mm.ack == 0 and mm.task == 0, limit=5000, what="idle ack")
    chk(m.ack == 0, "idle task 0 -> ACK == 0 (task=0, epoch=0, all flags 0)")

    # -- 9) PLSEQ keeps growing across every dispatch ----------------------
    pl0 = m.plseq
    m.task = task_word(TASK_ZIP, epoch=10)
    m.tap_ready = 1
    m.run_until(lambda mm: (mm.ack & 0xFFFF) == TASK_ZIP and (mm.ack >> 25) & 1,
                limit=2000000, what="task 1 epoch 10")
    chk(m.plseq > pl0, "idx56 PLSEQ keeps growing across a switch (%d -> %d)"
        % (pl0, m.plseq))

    # -- 10) every ACK write echoes the epoch of the task it is about ------
    bad = []
    for v in m.ack_log:
        f = ack_fields(v)
        if f["reserved"] != 0:
            bad.append(v)
    chk(not bad, "every ACK write keeps ACK[31:27]=0")

    print("== gen_rv_dispatch selftest: %s ==" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


# ---------------------------------------------------------------------------
# 7. main
# ---------------------------------------------------------------------------

def main(argv):
    if "--selftest" in argv:
        return selftest()
    if "--listing" in argv:
        print("\n".join(program_listing()))
        return 0

    img = build_image()

    if "--header" in argv:
        path = argv[argv.index("--header") + 1]
        write_header(path, img)
        print("rv_dispatch header: %d words -> %s" % (len(img), path))
        return 0

    hex_path = os.path.join(HERE, "prog_dispatch.hex")
    write_hex(hex_path, img)
    lay = layout()
    print("sim/prog_dispatch.hex: %d words (%d dispatcher + %d zip + %d deep + "
          "%d featx + %d env, pad to %d, + %d CRC table) -> %s"
          % (len(img), lay["disp_len"], lay["zip_len"], lay["deep_len"],
             lay["featx_len"], lay["env_len"], CRC_WORD, len(gzip_.CRC_TABLE),
             hex_path))
    print("featver=0x%08x  task ids: zip=0x%04x deep=0x%04x featx=0x%04x "
          "env=0x%04x idle=0x%04x  "
          "idx79 = {k,epoch,task}, idx80 = {err,done,busy,epoch,task}"
          % (FEATVER_DISPATCH, TASK_ZIP, TASK_DEEP, TASK_FEATX, TASK_ENV,
             TASK_IDLE))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
