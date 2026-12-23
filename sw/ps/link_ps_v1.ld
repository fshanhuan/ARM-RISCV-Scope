/* SPDX-License-Identifier: Apache-2.0 */
/* =============================================================================
 * sw/ps/link_ps_v1.ld -- 固件 v1 的链接脚本（Cortex-A9 裸机，跑在 OCM 里）
 * -----------------------------------------------------------------------------
 * 与 link_ps_sd.ld（11-22 版，SD 卡程序）的区别，四条：
 *
 *   1) 链接区 = **0x0..0x2E000**（188,416 B）。这是 SPEC H7 给的可用上限；
 *      历史版本固件 490 KB / 1.2 万行把这里塞到只剩 1,304 B，v1 预算 ≤180 KB。
 *
 *   2) 栈 6 KB + IRQ 栈 2 KB，都紧跟 .bss（不再固定到区顶）。
 *      为什么要 IRQ 栈：异常/将来接 IRQ 时，若和主栈共用，一次深调用就能把
 *      栈顶那两个"哨兵字"踩掉，症状是异常里再异常 -> 反复重启、查不出来。
 *
 *   3) [_irq_stack_top, 0x1FFF0) 整段留给 **SD 缓冲/预留**（NOLOAD，不占文件
 *      大小）。v1 不做 SD 写，但 (a) 将来要加时不用改链接脚本，(b) 这段空间
 *      正好是"防止代码涨上来把开机标志踩掉"的缓冲。
 *
 *   4) **开机标志固定 0x1FFF0、8 字节，不被任何段覆盖**（SPEC H8）。
 *      它不能放 .bss：.bss 是启动时清零的，而开机标志恰恰要跨复位保留。
 *      做法：.sd_buf 段的结束地址**正好**是 0x1FFF0，= 段外 8 字节。
 *      低地址 RAM 段以 .sd_buf 结束。独立的频谱快照区从下一 OCM bank
 *      的 0x20000 开始，不占 SD 缓冲、JTAG 启动脚本或开机标志。
 * ============================================================================= */
OUTPUT_ARCH(arm)
ENTRY(_start)

MEMORY
{
    ocm (rwx) : ORIGIN = 0x00000000, LENGTH = 0x0001FFF0
    spectrum (rw) : ORIGIN = 0x00020000, LENGTH = 2K
}

/* 固定地址常量（与 sw/ps/scope_v1.h 的 SCOPE_BOOTREC_ADDR /
 * SCOPE_SD_BUF_MAX / SCOPE_SD_BUF_CEIL 保持一致，改一处要改两处） */
_bootrec_addr = 0x0001FFF0;
_sd_buf_ceiling = 0x0001FFF0;   /* SD 缓冲到此为止，让开机标志 */
_stack_size = 6K;
_irq_stack_size = 2K;
_sd_buf_min = 0x4000;           /* 至少 16 KB 才够 32 个 512B 扇区 */
_ocm_end = 0x0002E000;

SECTIONS
{
    /* ---- 0x0：异常向量表 + 入口。必须最前，KEEP 防 --gc-sections ---- */
    .text : {
        KEEP(*(.text.start))
        *(.text .text.*)
        . = ALIGN(4);
    } > ocm

    .rodata : {
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > ocm

    /* ---- JTAG 命令邮箱：KEEP 双保险（scope_v1.c 里已 used + 非 static）----
     * 这三个符号被 JTAG 端用 nm 查地址后直接写，所以**一个都不能被丢掉、
     * 也不能被 gc 挪走**。放在 .data 最前面，地址稳定、可打印到日志里。 */
    .data : {
        KEEP(*(.data.mailbox))
        *(.data .data.*)
        . = ALIGN(4);
    } > ocm

    .bss (NOLOAD) : {
        __bss_start = .;
        *(.bss .bss.*) *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > ocm

    /* ---- 主栈 6 KB（向下增长，_stack_top 是顶端）---- */
    .stack (NOLOAD) : {
        . = ALIGN(8);
        _stack_bottom = .;
        . = . + _stack_size;
        _stack_top = .;
    } > ocm

    /* ---- 异常/IRQ 栈 2 KB ---- */
    .irq_stack (NOLOAD) : {
        . = ALIGN(8);
        _irq_stack_bottom = .;
        . = . + _irq_stack_size;
        _irq_stack_top = .;
    } > ocm

    /* ---- SD 缓冲/预留：起点 = _irq_stack_top 向上 4 KB 对齐（NOLOAD）----
     * 终点**不在这里定义**（见下面 _sd_buf_end = 0x1FFF0 绝对符号）：
     * 之所以不写成 ". = 0x1FFF0"，是因为那样会让本段把 0x1FFF0 之前的整段
     * 空间都"占"进段里 —— 段一旦被 gc/重排就说不清了。这里只占 1 个字的
     * 对齐地址，剩下的用符号算，开机标志永远在段外。 */
    .sd_buf (NOLOAD) : {
        . = ALIGN(4096);
        _sd_buf_base = .;
    } > ocm

    .spectrum_capture (NOLOAD) : {
        *(.spectrum_capture)
    } > spectrum

    /DISCARD/ : {
        *(.comment)
        *(.note*)
        *(.ARM.attributes)
        *(.eh_frame*)
        *(.ARM.exidx*)
    }
}

/* ---- 供 C / 汇编引用的符号（符号的值就是地址，用 &sym 取）---- */
/* SD 缓冲：_sd_buf_base（上面按 4 KB 对齐）到开机标志之前 */
_sd_buf_end   = _bootrec_addr;
_sd_buf_size  = _sd_buf_end - _sd_buf_base;
_ocm_free_end = _ocm_end;

/* =============================================================================
 * 链接期断言：宁可编译不过，也不要"上板偶发异常"
 * ============================================================================= */
/* 开机标志（0x1FFF0）必须在所有段之外：SD 缓冲的终点正好是它，
 * 普通固件段位于 _sd_buf_base 之前，频谱快照使用独立内存范围。 */
ASSERT(_sd_buf_base <= _bootrec_addr, "sections grew into/past the boot flag at 0x1FFF0")
/* 栈必须真的被分配在 SD 缓冲之下（防止将来调换段顺序） */
ASSERT(_irq_stack_top <= _sd_buf_base, "irq stack overlaps the SD buffer")
/* SD 缓冲必须至少 16 KB：不够就说明代码/数据涨得太多，该瘦身了 */
ASSERT(_sd_buf_size >= _sd_buf_min, "SD buffer below 16 KB: firmware too big for OCM budget")
/* 所有段必须在 OCM 链接区内（0x0..0x2E000） */
ASSERT(ORIGIN(spectrum) >= _bootrec_addr + 8, "spectrum overlaps the boot record")
ASSERT(ORIGIN(spectrum) + LENGTH(spectrum) <= _ocm_end, "spectrum exceeds the OCM link region")
