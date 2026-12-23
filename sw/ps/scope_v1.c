/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 EES331 scope2 contributors -- 裸机固件 v1（PS/Cortex-A9） */
/* =============================================================================
 * sw/ps/scope_v1.c -- 示波器/记录仪 v1 的 PS 侧裸机固件（Cortex-A9，无 BSP）
 * -----------------------------------------------------------------------------
 * 一句话：**单文件、无 malloc、表驱动**的 v1 固件。命令从 JTAG 邮箱 /
 *         boot-script / UART1 RX / **UART0(EMIO) RX** 四条路进，数据从 UART1 TX 出
 *         （v3.1 起同时镜像到 UART0）。历史版本 490 KB / 1.2 万行，这次刻意砍到骨头。
 *
 * 为什么这么砍（三条硬边界，来自 SPEC）：
 *   H2  PS UART1 收方向"坏死"（空跑 71,000 假字节/秒）—— 2026-11-30 复核后
 *       改判：不是接收器坏，是**接收器一直开着、引脚悬空收噪声**（旧代码写
 *       CR=0x4，按 UG585 那正是 RXEN）。现在由 SCOPE_UART_RX_ENABLE 显式开关，
 *       RX 字节进 scope_exec_line()（与 JTAG 邮箱同一个入口），并计数到 STAT 的
 *       urx=/urxe=/urxr=（见 §1.9/§4b 与 scope_v1.h §9b/§9c）。
 *       JTAG 邮箱（g_jtag_line/g_jtag_len/g_jtag_req）保留不删。
 *   H2b ★ v3.1（2026-11-30）：真板实测 UART1 的 RX **一根字节都收不到**
 *       （STAT 恒 urx=0 urxe=0 urxr=0，发 474 B 也不变 ⇒ RX net 没接到 FTDI 的
 *       TX）。TX 是唯一控制台，不许动 ⇒ 另开 **PS UART0 走 EMIO 到 PL 的
 *       A16/A17**（J8 的 PL_RS232，经板上 CP2103 USB-TTL 桥）。它是**不依赖 Vivado
 *       的第二条命令通道（冗余）**，不是"让交互成为可能的那一步" —— JTAG 邮箱
 *       一直可用（2026-11-30 复核）。两个口都轮询、回包镜像到两个口；STAT 尾部
 *       只追加 ` pux= puxe= puxr=`（EMIO 口），老字段一个不动。见 §4b 与 header §9a。
 *       两条 UART **同源同频**（SLCR 只有一个 UART_CLK_CTRL）⇒ CD/BAUDGEN 共用。
 *   H7  OCM 链接区 0x0..0x2E000，历史余量只剩 1,304 B ⇒ 全局量先算再加，
 *       一个字节的"顺手缓冲"都不许有。见下面的预算表。
 *   H8  开机标志不能放 .bss，必须钉在 0x1FFF0（link_ps_v1.ld 保证不被段覆盖）。
 *
 * 与 11-22 版的关系（**不是重写，是同一套硬件语义的瘦身**）：
 *   · 寄存器 idx / 位定义：sw/ps/scope_v1.h（唯一来源）。号的权威文件是
 *     `docs/寄存器表_v1.csv`（S2 从 board/rec_mmio.sv 反推），v1 的 35..53 与 58
 *     都在那里，**别在代码里另写数字**（54 是唯一例外：CSV 还没这一行）。
 *   · FIFO 取样本的两个真 bug 修正：照抄 sw/ps/rec_capture.h 的结论
 *       (1) 读 idx35 只是窥视队头，弹出必须写 idx38 bit2；
 *       (2) XADC 结果左对齐，12 位码在 [15:4]，不是 [11:0]。
 *   · UART 初始化：照抄 sw/ps/port/xil_shim.c + uart_beacon.c 的**实测**序列
 *       （板上 UART 时钟 62.5 MHz，不是 ps7_init 假设的 86.4 MHz）。
 *   · 入口/向量表：复用 sw/ps/start_ps_sd.S（本文件只提供它要的 port_fault）。
 *
 * 编译：
 *   sw/build_v1.sh              一条命令出 elf/bin，末尾打 arm-none-eabi-size
 *   详见 sw/README.md（含烧写与常见错误）。
 *
 * ××××××××××××××××××××××××××××××××××××××××××××××××××××××××××××××××
 * ★★★ v1 历史数字，作废（A15）：下面这张"OCM 预算表"是 2026-11-29 之前 v1
 *     瘦身时留下的，**不再代表 1.0.0 的任何数字**；只保留作对照。当前真实账单
 *     看后面各版本（v2.0…v3.5）的实测行，以及 build_fw.ps1 每次打的
 *     `arm-none-eabi-size`。新加全局量时按最新一版的实测行记账，别抄这张表。
 * OCM 预算表（H7：链接区 188,416 B；数字来自 arm-none-eabi-size -A 实测）
 * -----------------------------------------------------------------------------
 *   区段                        改前 → 现在           说明
 *   .text                       7,504 → 10,040 B      代码（-Os）；+2,536（PLCLK/FCLK0 守卫 + 开机脚本通道 + idx42 实测）
 *   .rodata                     2,496 →  2,908 B      常量/help 串（16 条命令 + 提示 + PLCLK TICK）
 *   .data                          72 →    72 B       ★正好是 JTAG 邮箱三件套 64+4+4
 *   .bss                        2,760 →  2,800 B      样本/包络缓冲 + 影子状态 + 实测 fshw/fclk 状态
 *   .stack                          6,144 B           link_ps_v1.ld
 *   .irq_stack                      2,048 B           link_ps_v1.ld（_irq_stack_top）
 *   .sd_buf（NOLOAD 填充）      3,552 →   560 B       ld 把 .sd_buf 补到 0x6000 的余量
 *   开机标志 0x1FFF0                    8 B           不归任何段（H8）
 *   ------------------------------------------------------------------------
 *   链接区实际用到 0x6000 为止：**24,572 B**（本次 `-A` 实测；与上一次记录的总数相同）。
 *   2026-11-29 新加的 1,312 B 代码/常量（PLCLK TICK + 开机脚本通道 + idx42 实测；
 *   .text/.rodata/.bss 分别 +1,144 / +152 / +16）只是从 .sd_buf 的填充
 *   （1,872 → 560 B）里挪进来的，不占新地方。188,416 B 的链接区余量仍有 ≈ 160 KB。
 *   历史版本是 490 KB / 余量 1,304 B。
 *   新加任何全局量，先在这张表上记一笔（`arm-none-eabi-size -A` 复核）。
 *   ★ 再次强调：以上 24,572 B 是 v1 的历史数字，**作废**；1.0.0 的链接区占用
 *     见 §v3.5 之后的最新实测行。
 *
 *   ★ v2.0（2026-11-29，第二轮）实测账单，`arm-none-eabi-size -A`：
 *     .text   13,704 B   （+3,576：STAT 尾字段/MEAS/FFT/报警/64 位计数）
 *     .rodata  5,412 B   （+2,484：FFT 的 1024 点 Q15 旋转因子表 2,048 B + HELP/错误串）
 *     .data       72 B   （不变，仍是 JTAG 邮箱三件套）
 *     .bss    11,056 B   （+8,256：g_fft_re/g_fft_im 各 4 KB + v2 观察量）
 *     .stack 6,144 / .irq_stack 2,048（链接脚本，不变）
 *     段末尾 = 0xA000（40,960 B），`.sd_buf` 仍有 90,096 B ≥ 16 KB（链接期 ASSERT 兜底）；
 *     188,416 B 的链接区余量 ≈ 147 KB。**v2 的 8 KB FFT 工作区是有意从余量里拿的**
 *     （OCM 比 DDR 快且不占 MMU 配置；1024 点两次 4 KB 数组刚好放得下）。
 *
 *   ★ v2.1（2026-11-29，第二轮：AWG + BODE）实测账单，`arm-none-eabi-size -A`：
 *     .text   15,976 B   （比 v2.0 +2,272：AWG 频率律/探测/命令 + BODE 频点表/三行回包
 *                          + fft_prepare() 抽取给 BODE 复用）
 *     .rodata  5,844 B   （+432：BODE 的 12 点档案表 + 13 个 Q16 等比常量 + HELP/错误串）
 *     .data       72 B   （不变）
 *     .bss    11,064 B   （+8：AWG 影子 g_awg_cfg/g_awg_inc）
 *     .stack 6,144 / .irq_stack 2,048（链接脚本，不变）
 *     段末尾 = 0xA0C0（41,152 B）；`.sd_buf` 基址按 4 KB 对齐到 0xB000，
 *     可用 SD 缓冲 = 0x1FFF0 − 0xB000 = 86,000 B ≥ 16 KB（链接期 ASSERT 兜底）；
 *     188,416 B 的链接区余量 = **143,360 B（≈140 KB）**。新加的 2,704 B 代码/常量
 *     全部来自余量（v2.0 之后 .sd_buf 还剩 90 KB），没有挪栈、没有动 0x1FFF0。
 *
 *   ★ v2.2（2026-11-29，第二轮：AWG 形状参数 + PROD 2 块门控 + STAT blk=）实测账单：
 *     .text   16,648 B   （比 v2.1 +672：shape 解析/回包、blk 武装/保持/关闭、STAT blk=）
 *     .rodata  5,920 B   （+76：新 HELP/错误串）
 *     .data       72 B   （不变）
 *     .bss    11,072 B   （+8：g_blk / g_blk_mode）
 *     .stack 6,144 / .irq_stack 2,048（链接脚本，不变）
 *     段末尾 = 0xA3B0（41,904 B）；`.sd_buf` 基址仍对齐到 0xB000，
 *     可用 SD 缓冲 = 86,000 B ≥ 16 KB；链接区余量仍是 **143,360 B**（0xB000 之前没跨页）。
 *
 *   ★ v2.3（2026-11-29 晚，BODE 的 `a=` 改成时域峰峰值）实测账单：
 *     .text   16,728 B（+80：vpp 的 min/max 扫描 + bode_win_len）
 *     .rodata  5,920 B（不变）  .data 72 B  .bss 11,072 B（不变）
 *     段末尾 = 0xA400（41,984 B），`.sd_buf` 基址仍 0xB000，链接区余量 143,360 B。
 *
 *   ★ v3.1（2026-11-30，第二条串口 UART0/EMIO → A16/A17）实测账单：
 *     `arm-none-eabi-size` 之后：text 27,876 B / data 72 B / bss 21,200 B
 *     总计 49,148 B（这一行同时含同期 v3.0 的 CH/DRP 改动，不是本改动的净增量；
 *     .text 涨多少，链接脚本的 .sd_buf 填充就缩多少，总数基本不变）。
 *     本改动的净增量 ≈ +450 B .text（UART0 门控/初始化/活体自检 + 参数化 RX 轮询 +
 *     镜像写）+ 约 104 B .bss（两口各一份 urx 状态/行缓冲）。host 自测的
 *     v3.1 判据在 `#ifdef SCOPE_HOST_TEST` 里，**不进 ARM 镜像**。
 *     STAT 的栈上 tail[] 从 224 → 320 B（新增三个字段的十进制上限 ~47 B），
 *     仍在 6 KB 栈里；链接区余量 > 100 KB。
 *
 *   ★ v2.6（2026-12-01，W2：estim.c 接进 MEAS/FFT + Hann 窗缺陷修复）实测账单：
 *     `arm-none-eabi-size -A`：.text 28,376 / .rodata 16,056 / .data 76 /
 *     .bss 29,748 / .stack 6,148 / .irq_stack 2,048（.sd_buf 填充 3,560）。
 *     `arm-none-eabi-size` 汇总：text 44,432 / data 76 / bss 41,504 / total 86,012。
 *     本改动的净增量（对 v2.5 的 36,480/76/28,976/65,532）：
 *       +7,952 B text（estim.o 的 .text 4,912 + .rodata 2,314 = 7,226，
 *                      本文件新代码/注释字符串 ≈ +726，含 fft_prepare_from）
 *       +12,528 B bss（estim.o 的 10,240 = est_re/est_im 8 KB + est_cross 2 KB，
 *                      加 g_fft_prev 2,048 的第一帧副本，其余 240 B 是段对齐/填充）
 *     ★ 这是**有意从余量里拿的**：链接区 188,416 B 仍然只用掉 86 KB 的一半，
 *       `.sd_buf` 基址 0x15000、可用 45,040 B ≥ 16 KB（链接期 ASSERT 已过）。
 *     host 自测：296 → **312** 条 `ok`（新增 16 条 W2 判据 + 把 1 条旧判据
 *     "f = ceil(bin·fs/N)" 改写成新口径），0 FAIL。
 *
 *   ★ v3.4（2026-12-01，W3 采样节拍 + W4 深存储 + fp 双帧相邻）实测账单：
 *     `arm-none-eabi-size`：text 45,888 / data 76 / bss 40,048 / total 86,012。
 *     ★ bss 数字比 v2.6 的 41,504 **小**，不是"省了内存"：size 把 `.sd_buf` 的
 *       NOLOAD 填充（一直填到 0x15000）也算进 bss，.text 涨了 1 KB，填充就短 1 KB；
 *       真正的 RAM 占用（.bss+stack+irq_stack）是 **37,944 B，与 v2.6 逐字节相同**：
 *       g_samp 2,048 → 4,096（frame_grab(2n) 要两帧），g_fft_prev 2,048 → 0
 *       （两帧都在 g_samp 里，副本不需要了），正好抵消；新增 g_period/g_pre 8 B
 *       落在原有对齐填充里。
 *     `.sd_buf` 基址 0x15000、可用 45,040 B ≥ 16 KB（链接期 ASSERT 已过）。
 *     host 自测：312 → **338** 条 `ok`（新增 22 条：W3 11 + fp 相邻 3 + W4 8），0 FAIL。
 *     （按"行首是 ok"的口径数出来是 312 → 333：有 5 条 ok 被前一条二进制帧的
 *       可打印字节回显粘在同一行上，这 5 条里的 1 条是 W4 新增的。）
 *
 *   ★ v3.5（2026-12-01，W5A：`FMT 5` = ETS 放大视图）实测账单：
 *     `arm-none-eabi-size`：text 46,892 / data 76 / bss 43,144 / total 90,112
 *     （对 v3.4 的 45,856/76/40,080/86,012：**+1,036 text**、+3,064 bss）。
 *     真 RAM 占用（.bss 31,816 + .stack 6,144 + .irq_stack 2,048）= **40,008 B**，
 *     比 v3.4 的 37,944 多 **+2,064**（g_ets_bin 2,048 + g_ets_busy 等对齐）。
 *     `.sd_buf` 基址 0x16000、可用 40,944 B ≥ 16 KB（链接期 ASSERT 已过）。
 *     host 自测：行首 `ok` 口径 333 → **347**（新增 16 条 W5A 判据，其中 2 条被
 *     前一条二进制帧的可打印回显粘在行尾；按"出现次数"数是 338 → 354），0 FAIL。
 *     ★ 一句话结论：ETS 是**纯固件**改动 —— RTL 侧只有 W5A 的 idx71 相位偏置
 *       （`sim/tb_ets_phase.sv` 17 项已证），本文件之外一行 RTL 都没动。
 *
 *   ★ v1.0.0（2026-12-01，交付批：RATE 自证 / CH 回滚 / 时基可信 / FMT3 取 min）：
 *     host 自测：行首 `ok` 口径 **359+**（A14 只保证下界，新增判据会把它继续推高；
 *     别再把某个精确数写死在这里），0 FAIL。ARM 构建 0 warning。
 *     本批**只改固件三个文件**；RTL/sim/docs/tools/scripts 由另一位 agent 负责。
 *
 * 本文件的每一个全局量（全部静态分配，无 malloc）：
 *   g_jtag_line[64]  char         64 B   JTAG 命令邮箱的数据区（非 static，见 §8）
 *   g_jtag_len       u32           4 B   邮箱长度（非 static）
 *   g_jtag_req       u32           4 B   邮箱投递标志（非 static）
 *   g_cmdline[64]    char         64 B   一条命令的文本副本
 *   g_argv[8]        char*        32 B   参数指针（SCOPE_ARG_MAX+2）
 *   g_samp[2048]     u16       4,096 B   两帧原始样本（FFT 的 fp= 要严格相邻的两帧；
 *                                         其余命令只用前 n ≤ 1024 个）
 *   g_ets_bin[1024]  u16       2,048 B   W5A：ETS 重建视图（bin = i×256 + k，见 §11.7c）
 *   g_env[1024]      u16       2,048 B   128 对预览 MIN/MAX **或** FMT 6 的一帧
 *                                         512 对（v3.11/J1 起按两者的较大者开，
 *                                         见 SCOPE_ENV_BUF）
 *   实测 fshw/fclk 状态 u32×10      40 B   g_fshw_meas / g_fclk_meas / g_fs_win_*（见 §1.6）
 *   其余状态/计数器  u32×~20      80 B   g_rate/g_ns/g_ch/...（见 §1）
 *   g_awg_cfg/g_awg_inc u32×2       8 B   idx22/idx51 的软件影子（两个寄存器都只写，见 §1.8）
 *   g_blk/g_blk_mode u32×2          8 B   idx38.bit3 影子 + 块循环标志（见 §1.4b）
 *   g_urx_* 计数/窗口/行状态 u32×10 40 B  UART1 RX 诊断 + 一行拼装（v2.5，§1.9）
 *   ------------------------------------------------------------------------
 *   合计 2,872 B（.data 72 + .bss 2,800，不含栈）。.text 10,040 B（-Os）。整包远小于 180 KB 预算
 *   ⇒ 剩下的空间全部留给栈 + 将来的缓冲，不再出现 11-22 那种"余量 1,304 B"。
 * ============================================================================= */
#include "scope_v1.h"
#include "rv_prog.h"      /* v2.3：RVLOAD 的内置镜像（sim/gen_rv_prog.py 生成） */
/* v2.6（W2）：频率估计器（estim.c）。★ 顺序是硬要求：必须在 scope_v1.h **之后**
 * 包含 —— estim.h 靠 SCOPE_V1_H 哨兵判断 u16/u32 是否已定义（见 estim.h 头注释）。
 * 它自己的 FFT 暂存/过零表（10 KB）在 estim.c 的 .bss 里，不占本文件的预算。 */
#include "estim.h"
/* ★ v1.4.1（C.1）：`rv_zip_prog.h` **不再包含** —— `RVLOAD zip` 已退役。
 * 那份镜像是 5,120 B 的 const，而它做的每一件事常驻分派器都能做（RVZ = task 1，
 * 深包络 = task 2），留着只为"少写一个词"白占 OCM（当时余量只剩 864 B）。
 * 文件本身还在（`sim/gen_rv_zip.py` 的产物、`tb_rv_zip_prog` 与门禁的 gen_drift
 * 还拿它比对），只是不编进固件。 */
#include "rv_deep_prog.h" /* v3.11（J1）：RVLOAD deep 的内置镜像
                           * （sim/gen_rv_deep.py 生成，featver=0x46540002） */
/* ★ v1.4.0（B1）：**常驻分派器**镜像（`sim/gen_rv_dispatch.py` 生成）。
 * 装一次之后，换功能只要写 `idx79` 任务字 —— 不再 HOLD、不再重写 IROM、不再复位。
 * 发布 `featver = 0x46540003`，`deep_env_capture()` 靠它选"邮箱"这条路。 */
#include "rv_dispatch_prog.h"

#ifdef SCOPE_HOST_TEST
#include <stdio.h>
#include <string.h>
#include <math.h>       /* 只在 host 自测里用 sin() 造"已知 bin 的正弦"输入；
                         * 固件本体（含 MEAS/FFT）**一个浮点运算都没有**。 */
#endif

#define ARRAY_LEN(a) ((unsigned)(sizeof(a) / sizeof((a)[0])))

/* =============================================================================
 * 0. 编译期断言（A9，C99：typedef char 数组，长度 -1 在编译期就是错误）
 * -----------------------------------------------------------------------------
 * 这几条是**契约数字**之间的关系，任何一个被改动而另一处没跟上，构建就该失败：
 *   · g_samp 的容量 = 2 帧（FFT 的 fp= 要严格相邻两帧，见 SCOPE_SAMP_MAX）
 *   · 包络 ns 字段 = 2×对数（帧头 ns 是**值的个数**，不是对数）
 *   · ETS 视图点数 = 相位步数 × 采样间隔数（FMT 5 的逐 bin 映射靠它）
 *   · 最大帧（13 B 头尾 + 1024 个 LE16）装得下 1536 B 的 12 bit payload（FMT 2/5）
 *   · FMT 6 的一帧正好是 PKT_MAX（ns=1024 的 ENV：13 + 2048 = 2061），
 *     且 桶数 = 帧数 × 每帧对数（少一个桶 = PC 侧拼不齐 1024 对）
 * ============================================================================= */
typedef char scope_static_assert_samp_max[(SCOPE_SAMP_MAX == (2U * SCOPE_NS_MAX)) ? 1 : -1];
typedef char scope_static_assert_env_vals[(SCOPE_ENV_VALS == (2U * SCOPE_ENV_PAIRS)) ? 1 : -1];
/* ★ v1.16.0 P2b：软核 ENV 结果暂存在 g_env 上半区 [SCOPE_ENV_VALS .. +2*pairs)；
 * g_env 必须容得下"参考 128 对 + 软核结果 128 字（256 个 u16）"两块。 */
typedef char scope_static_assert_envrv_room[(SCOPE_ENV_BUF >= (2U * SCOPE_ENV_VALS)) ? 1 : -1];
typedef char scope_static_assert_ets_bins[(SCOPE_ETS_BINS == (SCOPE_ETS_PHASES * SCOPE_ETS_SPAN)) ? 1 : -1];
typedef char scope_static_assert_pkt_max[(SCOPE_PKT_MAX >= (SCOPE_PKT_OVERHEAD + 1536U)) ? 1 : -1];
typedef char scope_static_assert_denv_pkt[(SCOPE_DENV_VALS == SCOPE_NS_MAX)
                                          && ((SCOPE_PKT_OVERHEAD + (SCOPE_DENV_VALS * 2U)) == SCOPE_PKT_MAX)
                                          ? 1 : -1];
typedef char scope_static_assert_denv_buckets[(SCOPE_DENV_BUCKETS
                                               == (SCOPE_DENV_FRAMES * SCOPE_DENV_PAIRS))
                                              && (SCOPE_DENV_VALS == (SCOPE_DENV_PAIRS * 2U))
                                              && ((SCOPE_DENV_BUCKETS % SCOPE_DENV_FRAMES) == 0U)
                                              ? 1 : -1];
typedef char scope_static_assert_denv_buf[(SCOPE_ENV_BUF >= SCOPE_DENV_VALS) ? 1 : -1];

/* 看门狗编译开关（§6 用到；A8：必须在这里先定义，否则 §1 的
 * `#if SCOPE_WDT_EN` 在声明处还看不到它，会把 g_wdt_armed 声明漏掉）。 */
#ifndef SCOPE_WDT_EN
#define SCOPE_WDT_EN 1
#endif

/* =============================================================================
 * 1. 全局量（逐个标大小；顺序 = 从"必须能被 JTAG 看到"到"纯内部状态"）
 * ============================================================================= */

/* --- 1.1 JTAG 命令邮箱（H2）------------------------------------------------
 * ★ 这三个符号**不能 static**。原因（也写在 scope_v1.h §10）：
 *   · --gc-sections 会把没有被 C 代码引用的 static 符号整段丢掉，JTAG 端用
 *     `nm` 就查不到地址 —— 命令再也进不来；
 *   · static 的排布/对齐由链接器随手决定，换一次编译就搬位置，PC 侧脚本
 *     没法缓存地址，而且可能被折进 .rodata（JTAG 写只读段 = 白写）。
 *   显式放 .data.mailbox + used + aligned(4)：双保险（ld 里还有 KEEP）。
 *   三个符号都是 volatile：JTAG 在"另一个世界"改它们，编译器不许缓存。 */
#ifdef SCOPE_HOST_TEST
volatile char g_jtag_line[SCOPE_JTAG_LINE_MAX];            /* 64 B */
volatile u32  g_jtag_len;                                  /*  4 B */
volatile u32  g_jtag_req;                                  /*  4 B */
#else
volatile char g_jtag_line[SCOPE_JTAG_LINE_MAX]
    __attribute__((used, section(".data.mailbox"), aligned(4)));   /* 64 B */
volatile u32 g_jtag_len
    __attribute__((used, section(".data.mailbox"), aligned(4)));   /*  4 B */
volatile u32 g_jtag_req
    __attribute__((used, section(".data.mailbox"), aligned(4)));   /*  4 B */
#endif

/* --- 1.2 命令文本与参数（每次 poll 复用，不动态分配）--------------------- */
static char  g_cmdline[SCOPE_LINE_MAX];                    /* 64 B */
static char *g_argv[SCOPE_ARG_MAX + 2];                    /* 32 B */

/* --- 1.3 数据缓冲 --------------------------------------------------------- */
/* ★ v3.4（W3）：容量从 1024 扩到 2048（SCOPE_SAMP_MAX = 2×帧长上限）。
 * 目的只有一个：`FFT` 的 fp= 要**一次取到严格相邻的两帧**（见 SCOPE_SAMP_MAX
 * 的注释）。所有"用 g_samp"的地方都只碰前 n 个（n = 这一帧的点数 ≤ 1024）：
 * frame_send / env_build / alm_frame_scan / feat10 / rv_irom_word / FMT2/3 的
 * 编码器 / host 自测的逐点比对 —— 全部以 n 或 g_ns 为界，没有一处读满数组。 */
static u16 g_samp[SCOPE_SAMP_MAX];                         /* 4,096 B 两帧样本 */
static u16 g_env[SCOPE_ENV_BUF];   /* 2,048 B：预览 128 对（256 个 u16），
                                    * 或 FMT 6 的一帧 512 对（1024 个 u16）。
                                    * 共用一块缓冲：两个用途不会同时存在。
                                    * ★ v1.16.0 P2b：预览帧时**上半区 [256..511]** 暂存
                                    *   软核 task 4 的结果（128 字 = 256 个 u16：min,max 交错），
                                    *   [0..255] 仍是 ARM 参考 / 实际发帧的 128 对 —— 省掉一块
                                    *   独立 512 B 缓冲（全量固件 OCM 4K 对齐余量已只剩百来字节）。
                                    *   FMT 6 用满 1024 个 u16，但它不走 env_build/envrv_finish
                                    *   （deep_env_capture 自己填 g_env），不会读到这份暂存。 */
/* ★ v3.5（W5A）：ETS 重建结果，**1024 个 u16 = 2 KB**。
 * bin 下标 = i×256 + k（i = 采样间隔 0..3，k = 相位步 0..255）：第 k 帧的前 4 个
 * 样本按 i 铺开，于是整个数组按时间**单调**排列 —— bin j 对应时刻 (j + 1/256)
 * 个采样间隔里的第 j/256 个，分辨率 = 1/256 采样间隔。
 * 为什么单独一块：frame_grab() 每步都会把 g_samp[0..1023] 重写一遍，重建结果
 * 必须活在"取下一帧"之外（g_samp 只有 2×帧长，装不下 256 帧的交错）。 */
static u16 g_ets_bin[SCOPE_ETS_BINS];                      /* 2,048 B ETS 视图 */

/* --- 1.4 影子状态 ---------------------------------------------------------
 * 为什么全是"影子"而不是读回：
 *   H5  ADC_CH(idx39) 没有读回通路（读恒 0）；TRIG_LVL/TRIG_CTL(idx43/44) 在
 *   rec_mmio 里也只有写、读返回 0。所以这些配置**只能**记在软件里。
 *   写寄存器是"尽力而为"：PL 没实现就只是被忽略，状态照样自洽。 */
static u32 g_rate;      /* 4 B  采样率分频 1..256（默认 1 → fs=fclk/312） */
static u32 g_period;    /* 4 B  采样节拍（idx64）：312=三通道 / 104=单通道 3× */
static u32 g_pre;       /* 4 B  最近一次 `PRE n` 的 n（0..127，v1.3.0 起上界 127）：
                         *      FMT 4 深存储的预触发点数 = 1024×g_pre（一帧 = 1024 点）；
                         *      n=127 ⇒ pre=130048，+ post 1024 = 131072 = 整环 */
/* --- 1.4c ★ v1.15.0：`REC` / `DEEPWIN` 的记录状态 ----------------------------
 * 为什么这些状态必须活在命令之间：`REC` 默认**非阻塞**（武装完就返回），记录在
 * 硬件里继续攒；之后 `STAT`（看进度）、`DEEPWIN`（按窗回读）、`STOP`（中止）
 * 都要看到同一份状态。命名与 `STAT` 的 `rec=<armed>/<warm>/<done>/<early>/<trig>`
 * 一一对应 —— 现场那几个数字就是这几个变量，不允许出现"STAT 一个说法、DEEPWIN
 * 另一个说法"。
 *   g_rec_armed 1 = 已武装、还没看到 done（REC 非阻塞返回后到 done 之前）；
 *   g_rec_done  1 = 最近一次记录已冻结（DEEPWIN 可读）；新一次 REC 会清掉它；
 *   g_rec_early 1 = 触发早于预热完成（pre 段可能含旧数据）—— 只对 mode=t 有意义；
 *   g_rec_feed  1 = 这颗位流有 RTL_CAPS.bit2（DEEP_FEED）⇒ 采集期间不排空 FIFO；
 *   g_rec_warm  1 = pre 历史已攒够（fallback 路径在 arm 前就攒够 ⇒ arm 即 1）；
 *   g_rec_cnt   arm 那一刻的 idx40（warm/early 都以它为时间基，见 rec_poll_done）。
 * ★ 为什么 warm/early 用 idx40 差分而不是 trig_ptr：`idx70` 只给出**低 16 位**
 *   trig_ptr（满环 131072 会回绕），而 idx40 是 32 位真实转换计数 ⇒ 只有它能
 *   无歧义地回答"从 arm 到现在进了多少个样本"。 */
static u32 g_rec_armed;   /* 4 B */
static u32 g_rec_done;    /* 4 B */
static u32 g_rec_early;   /* 4 B */
static u32 g_rec_feed;    /* 4 B  本次用的是不是 DEEP_FEED 解耦路径 */
static u32 g_rec_warm;    /* 4 B */
static u32 g_rec_pre;     /* 4 B */
static u32 g_rec_n;       /* 4 B  pre + post */
static u32 g_rec_mode;    /* 4 B  0=force(f) 1=等真硬件触发(t) */
static u32 g_rec_cnt;     /* 4 B  arm 时的 idx40 */
static u32 g_rec_trig_ctl;/* 4 B  t 模式收尾写回 TRIG_CTL 的那个字 */
static u32 g_ns;        /* 4 B  每帧点数 16..1024（默认 1024） */
static u32 g_ch;        /* 4 B  通道 0..2（默认 0） */
static u32 g_lvl;       /* 4 B  触发电平 0..4095（默认 2048 = 半量程） */
static u32 g_trg_en;    /* 4 B  触发开关 */
static u32 g_trg_edge;  /* 4 B  边沿：0=上升 1=下降 */
static u32 g_run;       /* 4 B  运行标志（STAT 的 run=） */
static u32 g_env_on;    /* 4 B  预览包络（ENV） */
static u32 g_fmt;       /* 4 B  请求的输出档：0=CSV 1=二进制 2=12bit 3=RVZ（FMT） */
/* ★ v3.3（W1）：**实际发出去**的那一档 —— STAT 的 fmt= 打的就是它。
 * 为什么不能直接用 g_fmt：FMT 3 在没有 RVZ 流（老位流 / rvz != ok / NS != 1024）
 * 时必须回落到 FMT 2（协议 §3.7），这个"回落"必须在 STAT 里看得见；同理包络帧
 * （ENV 1）永远走 LE16 老路（= FMT 1 语义）。只在 frame_send() 里更新，
 * FMT/ENV 命令自己也同步一次（"设了但还没发帧"时 fmt= 立刻反映请求档）。 */
static u32 g_fmt_eff;   /* 4 B  最近一次真正发出去的帧的档（0..6） */
/* ★ v1.16.0：预览包络（ENV 1）走**软核 task 4**，ARM 只做参考核对/回落与发送 ---
 * 为什么：ENV 1 的 128 对 MIN/MAX 以前全由 ARM 的 env_build() 算（~15 µs/帧）。
 *   v1.16.0 起常驻分派器多了一个 **task 4 = 预览包络**（core_v22 起；P2b 起任意 NS
 *   需 core_v23）：软核从**同一帧**的冻结 tap（1024 点）按 k=step=NS/128 读前
 *   128*step 个样本、每 step 点一桶算 128 桶，ARM 仍照旧算一份参考并逐桶核对（方案 A）：
 *     · 128 桶逐桶相等 → 用**软核结果**发帧，`envrv=rv`；
 *     · 任一桶不等     → 用 **ARM 参考**发帧，`envrv=bad`（绝不静默发软核的错值）；
 *     · 软核不可用/失败/超时 → 用 ARM 参考发帧，`envrv=arm`。
 *   「不可用」= 老位流（RTL_CAPS 无 bit5）/ 镜像不是常驻分派器 / `NS<128` /
 *   短帧（n<want）/ pad 失败 / 旧 core_v22 分派器拒 k≠0 / `PROD 2` 块门控且 `NS<1024` /
 *   RVZ 或 FEATX 占了 tap / 非预览调用者（MEAS/FFT/BODE/ETS/deep）。
 * 状态口径（`STAT envrv=`）：
 *   none = 还没跑过 ENV 帧，或 `ENV 0` 刚写下去（初始 none）；
 *   arm  = 这一帧用 ARM 参考发的（原因见上）；
 *   rv   = 软核结果与参考 128/128 相等 ⇒ 帧体用的是软核结果；
 *   bad  = 软核结果与参考不等 ⇒ 帧体回落 ARM 参考。
 * ★ 只在 ENV 帧结束时更新；非预览命令（MEAS 等）不动它，也不 arm tap/发 task 4。 */
enum {
    ENVRV_NONE = 0,
    ENVRV_ARM,
    ENVRV_RV,
    ENVRV_BAD
};
static u8  g_envrv_state = (u8)ENVRV_NONE;  /* 1 B  最近一个 ENV 帧的结论 */
static u32 g_env_req;                        /* 4 B  **只在 frame_send 的 ENV 路径**
                                              *      置 1 的请求标志（这一帧是预览包络
                                              *      帧）。frame_grab 只认它；MEAS/FFT/
                                              *      BODE/ETS/deep 的取帧它恒 0 ⇒ 那些
                                              *      调用者不 arm tap、不发 task 4。 */
static u32 g_envrv_got;                      /* 4 B  本次 frame_grab 真的拿到了软核
                                              *      发布的 128 字结果（res_done+len=128
                                              *      且读完）；0 = 没有/失败/超时。
                                              *      结果本身暂存在 g_env 上半区
                                              *      [SCOPE_ENV_VALS..SCOPE_ENV_VALS+255]
                                              *      （见 g_env 声明）—— 不另占 OCM。 */
static const char *const envrv_names[] = { "none", "arm", "rv", "bad" };
/* ★ v3.11（J1）：上一次**成功**的全深度包络扫了多少个桶（0 = 还没扫过）。
 * 只给 STAT 的 `denv=` 用；不参与任何判据 —— 它是"这条链路真的跑通过一次"的
 * 现场证据（PC 侧拿 `denv=img/1024` 就知道镜像在位且扫成功过）。 */
static u32 g_denv_buckets;   /* 4 B */
/* J1：FMT 6 请求描述字里的 flags（0 = 无符号比较）。本版 bit1(abs) 不做；
 * 谁把它置上，`FMT 6`+`CAP` 就回 400 —— 绝不静默降级成"忘了取绝对值"。 */
static u32 g_denv_flags;     /* 4 B */
/* J1：描述字 seq（每扫一次 +1，软核只认新值；回绕到 0 时跳过 0）。 */
static u32 g_denv_seq;       /* 4 B */
/* ★ v1.4.0（B1）：发给常驻分派器的 **epoch**（每次请求 +1，8 位、回绕跳过 0）。
 * 为什么需要它：分派器只在"任务字整个 32 位变了"时才动作。没有 epoch 的话，
 * 连着两次相同 task 的请求，第二次会被当成重复跳过 ⇒ PS 拿到**上一轮的旧结果**，
 * 而且长度/格式全对（静默错帧，本项目最怕的那一类）。 */
static u32 g_rv_epoch;       /* 4 B */
static u32 g_ets_busy;  /* 4 B  1 = ETS 相位扫描进行中（见 frame_grab 的 W7 段）
                         *      ★ W5A：这一个标志**只**干一件事 —— 让 frame_grab 在
                         *      扫描期间不武装 W7 的 tap（不写 idx32、不做 rvz 校验），
                         *      每帧省 ~1.6 ms；256 步就省 0.4 s，而且 ETS 要的是"同一
                         *      位置重复采一帧"，根本不需要压缩流。正常帧看到它恒为 0
                         *      ⇒ 行为逐字节不变。 */
/* ★ 2026-12-02 上板（cap_20261202_025009 / _025755）：BODE 扫频期间**也不许**武装
 *   W7 的 tap。理由比 ETS 更硬：BODE 每点取 2 帧、`want==1024`，而板上的位流有 W7
 *   （idx33=MAGIC）却没有载入 zip 软核 ⇒ `rvz_fetch()` 每帧都白等满 RVZ_SPIN
 *   （200,000 次 AXI 读 ≈ **223 ms**，STAT 的 rvzs 里 res_done=0、rvz=skip 就是现场）。
 *   代价按帧数线性：128 点 = 256 帧 ≈ **57 s** 的纯白等（整场 65.8 s），256 点 = 512 帧
 *   ≈ 114 s —— 远超任何命令超时，看起来就是"卡死"。BODE 只算 vpp/相位，**不看**压缩流，
 *   所以整段扫频跳过 W7；顺带每帧省 1.6 ms，也避开 pub_cnt(8 位) 在 512 次发布后回绕。
 *   与 g_ets_busy 一样：正常命令看到它恒为 0 ⇒ 行为逐字节不变。 */
/* ★ v1.12.0（T5 / SCOPE_NO_BODE）：产品构建没有 BODE 扫频，这个"扫频期间别武装
 *   W7 tap"的标志就没有人去写（fn_bode 整段不编）⇒ 变量一并裁掉，否则
 *   `-Wall` 的 -Wunused-variable 会为它报一条 warning（本工程要求 0 warning）。
 *   测试构建（-Host）不带 SCOPE_NO_BODE ⇒ 原样保留；W7 段用它时走下面的宏。 */
#ifndef SCOPE_NO_BODE
static u32 g_bode_busy; /* 4 B  1 = BODE 扫频进行中（见 frame_grab 的 W7 段） */
#define BODE_BUSY() (g_bode_busy)
#else
/* 产品构建：BODE 命令不存在，扫频永远不会发生 ⇒ W7 段的判据恒"不在扫"。 */
#define BODE_BUSY() 0U
#endif
static u32 g_prod;      /* 0 stopped, 1 free, 2 normal, 3 auto, 4 single */
static u32 g_last_preview_ms;
static u32 g_preview_free;    /* Auto mode has temporarily opened the trigger gate. */
static u32 g_preview_frozen;  /* A complete hardware block is ready to drain. */
/* Keep the latest measured frame independently of the ADC work buffer.
 * g_spec_n guards access to this NOLOAD storage until it has been written. */
#ifdef SCOPE_HOST_TEST
static u16 g_spec_samples[SCOPE_NS_MAX];
#else
static u16 g_spec_samples[SCOPE_NS_MAX] __attribute__((section(".spectrum_capture")));
#endif
static u32 g_spec_n, g_spec_fs, g_spec_seq, g_spec_ch;
static u32 g_spec_stream, g_spec_at;
#define SPEC_INTERVAL_MS 250U

/* --- 1.4b v2.1：块门控影子（idx38.bit3 = ADC_CTL blk）---------------------
 * 为什么需要两个变量：
 *   g_blk      当前**应该**写进 idx38.bit3 的电平。`adc_prepare()`/`fifo_drain()`
 *              每次写 ADC_CTL 都必须带上它 —— rec_mmio 对 idx38 的译码是
 *              `blk_r <= wdata[3]` 无条件执行，所以哪怕写一个 0x4（POP）也会把
 *              blk 清掉；不带这个位重写就等于"取第一个样本时把块门控关了"。
 *   g_blk_mode 1 = 正在 `PROD 2` 的块循环里（每个帧要 GCTL.RESET 重新武装一块）。
 *              `CAP`/`PRE`/`MEAS`/`FFT`/`BODE`/`PROD 0|1` 都会把它清 0 —— 块模式
 *              是一次性的连续出帧模式，一次性命令不该被上一条命令留下的 blk 卡住。
 * 硬件侧：rec_mmio 里 idx38 的读回只给 bit3（其余位 0），所以 STAT 的 `blk=`
 * 取"硬件读回 OR 影子"：新位流看到真值，老位流读 0 时退回影子。 */
static u32 g_blk;        /* 4 B  idx38.bit3 影子（0/1） */
static u32 g_blk_mode;   /* 4 B  1 = PROD 2 块循环进行中 */

/* --- 1.5 计数器/节拍 ------------------------------------------------------ */
static u32 g_seq;         /* 4 B 帧序号（二进制包里的 seq） */
static u32 g_frames;      /* 4 B 已发帧数 */
static u32 g_samples;     /* 4 B 已发样本数 */
static u32 g_errs;        /* 4 B 错误回复条数 */
static u32 g_short;       /* 4 B 短帧次数（FIFO 没跟上） */
static u32 g_last_rc;     /* 4 B 最近一条命令的返回码（自测/诊断用） */
static u32 g_ms;          /* 4 B 开机毫秒（1 kHz 节拍累加） */
static u32 g_loops;       /* 4 B 兜底计时用的循环计数 */
static u32 g_ticks;       /* 4 B 1 kHz 节拍总数（= g_ms，留作观察点） */
static u32 g_last_frame_ms; /* 4 B 上一帧的时刻（PROD 限速） */
static u32 g_last_hint_ms;  /* 4 B 上一次"邮箱空"提示的时刻 */
static u32 g_time_src;      /* 4 B 0=未探测 1=GlobalTimer 2=循环兜底 */
#if SCOPE_WDT_EN
static u32 g_wdt_armed;     /* 4 B 看门狗是否已武装（-DSCOPE_WDT_EN=0 时不需要） */
#endif
static u32 g_bootrec;       /* 4 B 开机标志原值（诊断用） */
static u64 g_gt_last;       /* 8 B 上一拍的 Global Timer 计数 */
static u16 g_crc;           /* 2 B 当前帧的 CRC16 累加器 */

/* --- 1.6 实测采样率状态（STAT 的 fshw= / fclk=，见 §5b）--------------------
 * 为什么单独一组：STAT **不能**为了测速阻塞 500 ms，所以"两次读 idx40/idx42
 * 求差分"只能在主循环里慢慢做，结果缓存在这里给 STAT 读（STAT 零等待）。 */
static u32 g_fshw_meas;     /* 4 B  最近一次实测值（Sa/s）；0 = 没测到/不可信 */
static u32 g_fclk_meas;     /* 4 B  同一窗口实测的 fclk（Hz）；0 = 老位流/不可信 */
static u32 g_cyc_per_smp;   /* 4 B  实测每样本拍数（×100）；31200 = 312.00 */
static u32 g_fs_win_cnt;    /* 4 B  窗口起点的 idx40 计数 */
static u32 g_fs_win_cyc;    /* 4 B  窗口起点的 idx42 拍数 */
static u32 g_fs_win_ms;     /* 4 B  窗口起点的 g_ms */
static u32 g_fs_calc_ms;    /* 4 B  上次算出结果的 g_ms（600 ms 节流用） */
static u32 g_fs_have;       /* 4 B  1 = 时基**已可信**（A7：连续两个窗口互差 ≤2%）；
                             *      0 = 只有单个/不可信的窗口 ⇒ 第一条要 fclk 的命令
                             *      会先走 fs_ensure() 等一个窗口（F4） */
static u32 g_fs_prev_hw;    /* 4 B  上一个窗口的 fshw（A7 的"连续两窗"比较基准；
                             *      0 = 没有可比的上一窗 ⇒ 本窗只算候选） */
static u32 g_fs_win_on;     /* 4 B  1 = 窗口进行中 */
static u32 g_fs_bad;        /* 4 B  1 = 计数字段缺失/读不到 ⇒ fshw 不可信 */

/* --- 1.7 v2.0：STAT 尾字段的状态（§15a）+ MEAS/FFT 缓存（§15b/§15c）-------
 * 全部是"观察量"：由主循环/取帧路径更新，STAT 只读，**零阻塞**。
 *
 * duty（链路占空比）用**字节计数 + 窗口**的模型，不是"TX FIFO 非空"的时间测量：
 *   · uart_putc 每写一个字节就 g_tx_bytes_all++（真机 = 写 UART1 TX FIFO 之后，
 *     host = host_out 里），这个自增与 uart_putc 的执行是同一线程、同一条路径，
 *     **不存在竞态**；反过来"在 tick 里采 TX 非空位"会在 uart_putc 阻塞期间读到
 *     被自己填满的 FIFO、在两次 tick 之间完全看不见链路 —— 那是测量假象。
 *   · 物理模型：一个 8N1 字节 = 10 bit，所以 tx_us = bytes*10*1e6/baud。
 *     这个模型**只在 FIFO 从不饿死时成立**；`PROD 1` 满速出帧时 uart_putc 阻塞在
 *     TX FIFO 上、FIFO 恒满，模型成立（实测 duty 96–100）；空闲时只有零星回包，
 *     模型给出 <10。这是"报告链路忙的比例"，不是"线路电平积分"。
 * gap（帧间空闲）用**字节数 + 线速**回推上一帧的发送时长，再用帧起始时刻相减：
 *   不依赖"最后一字节真的移出去了"（uart_putc 返回只代表进了 FIFO）。
 * -------------------------------------------------------------------------- */
static u32 g_tx_bytes_all;   /* 4 B  开机以来交给 UART1 TX 的总字节数（duty 的分子） */
static u32 g_duty_pct;       /* 4 B  最近一个窗口的链路占空比（0..100，整数 %） */
static u32 g_duty_b0;        /* 4 B  窗口起点的字节数 */
static u32 g_duty_t0;        /* 4 B  窗口起点的 g_ms */
static u32 g_duty_on;        /* 4 B  1 = 窗口进行中 */
static u32 g_gap_ms;         /* 4 B  上一帧末字节 → 本帧首字节之间的空闲毫秒 */
static u32 g_gap_prev_ms;    /* 4 B  上一帧的起始时刻 */
static u32 g_gap_prev_len;   /* 4 B  上一帧的字节数（线速回推用） */
static u32 g_gap_have;       /* 4 B  1 = 已经有"上一帧"了（否则 gap=0） */
static u32 g_alm_ctl;        /* 4 B  ALM_CTL(idx20) 软件影子：bit0 en，[15:8] margin */
static u32 g_alm;            /* 4 B  粘滞报警位（0/1），只由 ALM_CTL.clr 清 */
static u32 g_almn;           /* 4 B  越界样本累计数，只由 ALM_CTL.clr 清 */
static u32 g_pst;            /* 4 B  保护态粘滞计数（帧捕获期间 ovf 置位 ⇒ +1） */
static u32 g_cnt64_h;        /* 4 B  idx40 的高半段：观察到的回绕次数 */
static u32 g_cnt64_last;     /* 4 B  上一次观察到的 idx40 */
static u32 g_cnt64_have;     /* 4 B  1 = 有基准值了（否则第一次观察不算回绕） */
static u32 g_meas_min;       /* 4 B  最近一次 MEAS 的 min（12 位码） */
static u32 g_meas_max;       /* 4 B  最近一次 MEAS 的 max */
static u32 g_meas_mean;      /* 4 B  最近一次 MEAS 的 mean（整数除法） */
static u32 g_meas_cnt;       /* 4 B  最近一次 MEAS 的样本数 */
static u32 g_fft_us;         /* 4 B  最近一次 FFT 的纯计算耗时（µs，PLCLK 里打出来） */
/* FFT 工作区：1024 点 32 位实/虚部。放在 .bss（不占 .text），共 8 KB。 */
/* ★ v1.4.0（B1）：FFT 工作区**不再自己开**，改为指向 `estim.c` 的暂存
 * （`est_re/est_im`，各 4 KB）。为什么可以共用：`fn_fft`（用 g_fft_*）与
 * MEAS/BODE 的估计器（用 est_*）**从不同时存在**，而两组各开 8 KB 等于白占 8 KB ——
 * 这颗固件的 OCM 余量只够几百字节（`.sd_buf` 必须 ≥16 KB，见 link_ps_v1.ld）。
 * ★ 硬契约：`fn_fft` 里**必须先把 g_fft_re/im 用完（bin/mag/thd 全算完），再调 est_***；
 *   现在的代码正是这个顺序（`fft_run` → argmax/THD → `est_fft_peak_mhz`）。
 * ★ 尺寸一致：`EST_N_MAX == SCOPE_FFT_MAX == 1024`（host 判据钉住，见 hcheck）。 */
#define g_fft_re est_re
#define g_fft_im est_im
/* ★ v3.4（W3）：原来这里有一份 g_fft_prev[1024]（2,048 B）存第一帧，因为两帧
 * 要同时在手。现在两帧**一次取进 g_samp**（frame_grab(2n)），第一帧 = g_samp[0..n)，
 * 第二帧 = g_samp[n..2n)，那份副本不再需要 —— 删掉正好抵掉 g_samp 加大的 2 KB。 */

/* --- 1.8 v2.1：AWG 影子 ---------------------------------------------------
 * idx22(AWG_CFG) 与 idx51(REC_DDS) **都是只写**（board/rec_mmio.sv 2026-11-29
 * 的译码不给读回，与 idx34/38/39/43/44 一致）⇒ 固件必须自己记着写了什么：
 *   g_awg_cfg  最近一次写进 idx22 的 32 位字（含 en/shape/div/amp/off/duty）
 *   g_awg_inc  最近一次写进 idx51 的相位增量（0 = 交还软件 DAC，H4）
 * 没有这两个影子，`AWG 0` 就不知道该保留哪些位/清哪些位，`DAC n` 之后的
 * "DDS 到底还开不开"也无从判断。 */
/* ★ v1.12.0（T5 / SCOPE_NO_AWG）：产品构建把冻结的 DAC/AWG 面整段裁掉，
 *   这两个影子只有 AWG/DAC 命令与 BODE 扫频在写 ⇒ 一起不编（省 8 B .bss，
 *   并避免 -Wunused-variable）。测试构建（-Host）不带 SCOPE_NO_AWG，原样保留。 */
#ifndef SCOPE_NO_AWG
static u32 g_awg_cfg;        /* 4 B */
static u32 g_awg_inc;        /* 4 B */
/* "DDS 是否拥有 DAC"（= AWG en 或细调字非 0）：ETS 收尾行 `awg=` 与"视图/命令
 * 自洽闸门"用它。产品构建没有 AWG 命令 ⇒ 恒 0（= 外部信号，字段形状不变）。 */
#define AWG_DDS_OWNED() ((((g_awg_cfg & AWG_CFG_EN) != 0U) || (g_awg_inc != 0U)) ? 1U : 0U)
#else
#define AWG_DDS_OWNED() 0U
#endif

/* --- 1.9 v2.5：UART RX 诊断（STAT 的 urx=/urxe=/urxr= 与 v3.1 的 pux=/puxe=/puxr=）
 * -----------------------------------------------------------------------------
 * ★ v3.1：这套状态原来只有一份（UART1/MIO），现在**两个口各一份**，
 *   所以抽成 urx_port_t 数组；下面的 g_urx_* 宏全部指向 **UART1(MIO)** 那一份，
 *   host 自测里已有的 `g_urx_bytes / g_urx_over / g_urx_err / g_urx_rate /
 *   g_urx_rate_on` 用法**一个字符都不用改**（宏是左值，读写都对）。
 *
 * 三个量都是"只读观察量"，STAT 零阻塞：
 *   bytes  上电以来从该口 RX FIFO 读出的总字节数（含噪声、超长行、被丢的行）
 *   err    该口 RX 溢出(ISR.OVER)+帧错误(ISR.FRAMING) 的次数（W1C 位，数过就清）
 *   rate   最近一个 1000 ms 窗口的字节/秒（0 = 窗口内一个字节都没收到）
 * 上板判读（两个口同样的读法，把这三行刻在脑子里，别再看现象猜）：
 *   urxr/puxr ≈ 0                     ⇒ 该口 RX 引脚没信号（没接 / 接错 / 被拉死）
 *   urxr/puxr 稳定在几万且无可打印行   ⇒ 悬空收噪声（控制器是好的，线没接）
 *   发 HELP\r\n 能收到 "# HELP ..."    ⇒ 该口的交互式通道成立
 *
 * 拼行状态（只在 SCOPE_UART_RX_ENABLE=1 时编译）：
 *   len       当前行已收字节数（上限 SCOPE_LINE_MAX-1）
 *   dirty     本行出现过非打印字节 ⇒ 行尾整行丢弃（不回复，见 §4b）
 *   overlong  本行已超长 ⇒ 丢弃到行尾，over++（**每次超长只 +1**）
 * ★ 两口各有一份 len/dirty/overlong/line：A 口半行还没拼完时 B 口来命令，
 *   不会把 A 口的半行搅坏 —— 这是"两口同时来命令"能串行化的前提。
 * -------------------------------------------------------------------------- */
typedef struct {
    u32 bytes;      /* 该口累计收到的字节数（STAT 的 urx= / pux=）*/
    u32 err;        /* OVER+FRAMING 次数（STAT 的 urxe= / puxe=）*/
    u32 rate;       /* 最近 1000 ms 的字节/秒（STAT 的 urxr= / puxr=）*/
    u32 rate_b0;    /* 窗口起点的字节数 */
    u32 rate_t0;    /* 窗口起点的 g_ms */
    u32 rate_on;    /* 1 = 窗口进行中 */
    u32 over;       /* 超长行计数（诊断用，不上 STAT）*/
    u32 len;        /* 当前行长度 */
    u32 dirty;      /* 当前行混入过非打印字节 */
    u32 overlong;   /* 当前行已超长（丢弃到行尾）*/
    char line[SCOPE_LINE_MAX];   /* 64 B：一行命令的 RX 副本 */
} urx_port_t;

/* 端口号：**不是**随便定的 —— 0/1 既是数组下标，也是"基地址"的选择依据。
 *   URX_PORT_MIO  = UART1 @0xE0001000（MIO48/49，COM13，老字段 urx=/urxe=/urxr=）
 *   URX_PORT_EMIO = UART0 @0xE0000000（EMIO→A16/A17，J8，新字段 pux=/puxe=/puxr=）*/
#define URX_PORT_EMIO 0U
#define URX_PORT_MIO  1U
#define URX_PORT_N    2U

static urx_port_t g_rx[URX_PORT_N];
/* 兼容宏：v2.5 时代的单口名字 = UART1(MIO)。host 自测直接读写这些名字。 */
#define g_urx_bytes    g_rx[URX_PORT_MIO].bytes
#define g_urx_err      g_rx[URX_PORT_MIO].err
#define g_urx_rate     g_rx[URX_PORT_MIO].rate
#define g_urx_rate_b0  g_rx[URX_PORT_MIO].rate_b0
#define g_urx_rate_t0  g_rx[URX_PORT_MIO].rate_t0
#define g_urx_rate_on  g_rx[URX_PORT_MIO].rate_on
#define g_urx_over     g_rx[URX_PORT_MIO].over
#define g_urx_len      g_rx[URX_PORT_MIO].len
#define g_urx_dirty    g_rx[URX_PORT_MIO].dirty
#define g_urx_overlong g_rx[URX_PORT_MIO].overlong
#define g_urx_line     g_rx[URX_PORT_MIO].line

/* v3.1：UART0(EMIO) 的三个运行期量（各 4 B）。
 *   g_uart0_ok     1 = 时钟门已开 + UART0 已按 115200 初始化 ⇒ 可以碰它的寄存器
 *                  （门没开就去读 0xE000_0000 会挂死，见 header §9a 第 1 条）
 *   g_uart0_mirror 1 = uart_putc 把每个字节也写进 UART0（回包镜像，可关）
 *   g_uart0_sr     uart0_bringup() 之后读回的 SR 原值（活体证据，打到 banner 后面那一行；
 *                  0x00000000 / 0xFFFFFFFF = 外设没应答，见 uart0_bringup()）*/
#if SCOPE_UART0_EMIO_ENABLE
static u32 g_uart0_ok;
static u32 g_uart0_mirror;
static u32 g_uart0_sr;
#endif /* SCOPE_UART0_EMIO_ENABLE：=0 的构建里这三个变量连声明都不存在，
        * 否则 -Wall 会报 "defined but not used"（A8 的六种组合里必须 0 warning）。 */

/* 前向声明（host 自测要用） */
static void host_early_init(void);
/* v2.0：duty 的 1000 ms 窗口由 tick_poll() 驱动（§10b），但 tick_poll 在 §5、
 * duty_poll 在 §10b —— 先声明，避免"用到才知道"。 */
static void duty_poll(void);
/* v2.5：UART1 RX 轮询（§4b，定义在 elapsed_ms() 之后：窗口要用它） */
static void uart_rx_poll(void);

/* =============================================================================
 * 2. 最小 libc（-nostdlib 下没有 libc；gcc 仍可能自己生成 memcpy/memset 调用）
 *    只实现本文件真正用到的几个，别膨胀。
 * ============================================================================= */
#ifndef SCOPE_HOST_TEST
void *memcpy(void *dst, const void *src, u32 n)
{
    u8 *d = (u8 *)dst;
    const u8 *s = (const u8 *)src;

    while (n-- > 0U) { *d++ = *s++; }
    return dst;
}

void *memset(void *dst, int c, u32 n)
{
    u8 *d = (u8 *)dst;

    while (n-- > 0U) { *d++ = (u8)c; }
    return dst;
}
#endif

static int str_eq(const char *a, const char *b)
{
    while ((*a != '\0') && (*a == *b)) { a++; b++; }
    return (*a == '\0') && (*b == '\0');
}

/* 十进制解析（只收 0..4294967295，多余字符一律算错；不接受符号/空格） */
static int parse_u32(const char *s, u32 *out)
{
    u32 v = 0U;
    int n = 0;

    if ((s == NULL) || (*s == '\0')) { return -1; }
    while (*s != '\0') {
        if ((*s < '0') || (*s > '9')) { return -1; }
        if (v > ((0xFFFFFFFFUL - (u32)(*s - '0')) / 10U)) { return -1; }
        v = (v * 10U) + (u32)(*s - '0');
        s++;
        n++;
        if (n > 10) { return -1; }
    }
    *out = v;
    return 0;
}

/* 8 位十六进制（可带 0x 前缀）。RVLOAD 的 `<hex...>` 参数用它。 */
#ifndef SCOPE_NO_RVLOAD
static int parse_hex32(const char *s, u32 *out)
{
    u32 v = 0U;
    int n = 0;

    if ((s == NULL) || (*s == '\0')) { return -1; }
    if ((s[0] == '0') && ((s[1] == 'x') || (s[1] == 'X'))) { s += 2; }
    while (*s != '\0') {
        u32 d;
        if      ((*s >= '0') && (*s <= '9')) { d = (u32)(*s - '0'); }
        else if ((*s >= 'a') && (*s <= 'f')) { d = (u32)(*s - 'a') + 10U; }
        else if ((*s >= 'A') && (*s <= 'F')) { d = (u32)(*s - 'A') + 10U; }
        else { return -1; }
        if (n >= 8) { return -1; }
        v = (v << 4) | d;
        s++;
        n++;
    }
    if (n == 0) { return -1; }
    *out = v;
    return 0;
}
#endif /* SCOPE_NO_RVLOAD */

/* -----------------------------------------------------------------------------
 * v2.3 Tier2：FEATX 的十项特征（ARM 侧与 RISC-V 程序必须**逐位一致**）
 * 顺序：min max sum zc zcf zcl above alm almn trig
 * 口径（写死，不随 LVL/ALM 配置变）：
 *   · 样本 v = code & 0xFFF（0..4095）
 *   · THR = 2048：above = #(v > THR)，过零 = 相邻两点跨 THR 的次数
 *   · 报警窗口 = [THR-512, THR+512] = [1536, 2560]，almn = 窗口外样本数
 *   · alm = (almn != 0)，trig = (zcf != 0)（有上升沿就算触发过一次）
 * 软核侧是 sim/gen_rv_prog.py 里的同一套无符号比较；TB（sim/tb_rv_prog.sv）
 * 用第三份实现交叉验证，所以"mismatch=0"不是自己证自己。
 * -------------------------------------------------------------------------- */
/* ★ v1.12.0（T5 / SCOPE_NO_FEATX）：这十项特征只服务 `FEATX` 命令（软核桥 v2.3），
 *   而 FEATX 依赖 RVLOAD 载入的内置镜像 —— 产品构建 RVLOAD 已 404，FEATX 必然
 *   501 ⇒ feat10() 与它的阈值常量一起裁掉（否则 -Wunused-function）。
 *   测试构建（-Host）不带 SCOPE_NO_FEATX，原样保留（FEATX 的判据依赖它；v1.15.0 起 host 总数 536）。 */
#ifndef SCOPE_NO_FEATX
#define FEAT_THR    2048U
#define FEAT_LO     1536U
#define FEAT_HI     2560U

static void feat10(const u16 *s, u32 n, u32 *f)
{
    u32 i, v, prev, mn, mx, sum, zcf = 0U, zcl = 0U, above = 0U, almn = 0U;

    if ((s == NULL) || (n == 0U)) {
        for (i = 0U; i < RV_ITEM_COUNT; i++) { f[i] = 0U; }
        return;
    }
    v = (u32)s[0] & SCOPE_ADC_MASK;
    mn = v; mx = v; prev = v; sum = 0U;
    for (i = 0U; i < n; i++) {
        v = (u32)s[i] & SCOPE_ADC_MASK;
        if (v < mn) { mn = v; }
        if (v > mx) { mx = v; }
        sum += v;
        if (v > FEAT_THR) { above++; }
        if ((v < FEAT_LO) || (v > FEAT_HI)) { almn++; }
        if (i != 0U) {
            if ((prev < FEAT_THR) && (v >= FEAT_THR)) { zcf++; }
            if ((prev >= FEAT_THR) && (v < FEAT_THR)) { zcl++; }
        }
        prev = v;
    }
    f[0] = mn;
    f[1] = mx;
    f[2] = sum;
    f[3] = zcf + zcl;
    f[4] = zcf;
    f[5] = zcl;
    f[6] = above;
    f[7] = (almn != 0U) ? 1U : 0U;
    f[8] = almn;
    f[9] = (zcf != 0U) ? 1U : 0U;
}
#endif /* SCOPE_NO_FEATX */

/* =============================================================================
 * 2c. W7：RVZ 编解码（**逐位**照 docs/规格_W7软核压缩.md §4/§5/§11）
 * -----------------------------------------------------------------------------
 * 这里只有这几样东西：
 *   crc32_le()      CRC-32/ISO-HDLC（反射、poly 0xEDB88320、init/xorout 全 F）；
 *                   固件用逐位循环（ARM 667 MHz 不在乎），规格 §5 明说允许。
 *   rvz_decode()    版本分派：b2==2 → rvz_decode_v2()（现在板子发的），
 *                   否则 → rvz_decode_v1()（旧镜像/旧软核程序的流，必须继续能解）。
 *   rvz_decode_v1() RVZ-v1 解压（32 样本块 × 32 块）。
 *   rvz_decode_v2() RVZ-v2 解压（16 样本块 × 64 块 + 块内逃逸，规格 §11）。
 * ★ 位打包/字节序**不许自己发明**：
 *   v1：8 字节头 + 32 个块（1 字节 w + 4*w 字节负载，LSB-first）；
 *   v2：8 字节头 + 64 个块（1 字节块头 + 2*w 或 24 字节负载，LSB-first）；
 *   两者末尾都补 0 到 4 字节对齐；字节 k 在字 k/4 的 [8*(k%4)+:8]。
 *   固件与 host 都是小端机器，所以 `u32 数组`的内存字节序 == 规格的字节流，
 *   这也是 rvz_fetch() 敢把 (u8 *)g_rvz_words 直接喂给 CRC 的原因。
 *
 * ★ v2 的常量写在**本文件**里而不是 scope_v1.h：头文件是寄存器面契约
 *   （idx26..33 的形状），块长/位宽上限属于编解码实现，规格 §11 才是它的出处。
 * ========================================================================== */
#define RVZ2_VERSION    0x02U   /* 流头 b2 */
#define RVZ2_BLOCKS     64U     /* 块数（1024/16） */
#define RVZ2_BLOCK_LEN  16U     /* 每块样本数 */
#define RVZ2_W_MAX      9U      /* 非逃逸块的位宽上限（w > 9 必须逃逸） */
#define RVZ2_ESC_BITS   12U     /* 逃逸块 = 16 个 12 bit 原值 */
#define RVZ2_ESC_FLAG   0x80U   /* 块头 bit7 */
#define RVZ2_ESC_SIZE   24U     /* 16*12/8 字节 */
#if SCOPE_RVZIP_EN || defined(SCOPE_HOST_TEST)
static u32 crc32_le(const u8 *p, u32 n)
{
    u32 crc = 0xFFFFFFFFUL;
    u32 i;
    int b;

    for (i = 0U; i < n; i++) {
        crc ^= (u32)p[i];
        for (b = 0; b < 8; b++) {
            if ((crc & 1U) != 0U) { crc = (crc >> 1) ^ 0xEDB88320UL; }
            else                  { crc = (crc >> 1); }
        }
    }
    return ~crc;
}
#endif /* SCOPE_RVZIP_EN || SCOPE_HOST_TEST */

/* zig-zag 逆变换：r 是规格 §4.3 的无符号残差，返回有符号差分 d。 */
#if SCOPE_RVZIP_EN || defined(SCOPE_HOST_TEST)
static s32 rvz_unzz(u32 r)
{
    if ((r & 1U) != 0U) { return -(s32)((r + 1U) >> 1); }
    return (s32)(r >> 1);
}

/* RVZ-v1 解压：in 指压缩流起始、nbytes = 前 4*len 字节；out 收 n 个 12 位样本。
 * 返回 0 = 成功；负码**说明是哪一条不成立**（规格 §4.2 的四个头部字段 + 位宽）：
 *   -1 魔数（b0/b1 != 'R''Z'）      -2 版本（b2 != 0x01）
 *   -3 块数（b3 != 0x20）           -4 长度（nbytes 不够 / 头里的 N != n）
 *   -5 位宽（某块 w > 14，或该块负载越出 nbytes）
 * 解出来的样本按规格 §4.3 钳 12 位：v[i] = (预测 + d) & 0xFFF。 */
static int rvz_decode_v1(const u8 *in, u32 nbytes, u16 *out, u32 n)
{
    u32 pos, b, j, i, bitpos, w, bit, r, nstream;
    s32 d, prev, prev2, val;

    if ((nbytes < 8U) || (n == 0U)) { return -4; }
    if ((in[0] != 0x52U) || (in[1] != 0x5AU)) { return -1; }   /* "RZ" */
    if (in[2] != 0x01U) { return -2; }
    if (in[3] != (u8)RV_ZIP_BLOCKS) { return -3; }
    nstream = (u32)in[4] | ((u32)in[5] << 8);                   /* b4..b5 = N 小端 */
    if (nstream != n) { return -4; }

    pos = 8U;
    for (b = 0U; b < RV_ZIP_BLOCKS; b++) {
        if (pos >= nbytes) { return -4; }
        w = (u32)in[pos++];
        if (w > RV_ZIP_W_MAX) { return -5; }
        if ((pos + (4U * w)) > nbytes) { return -4; }

        for (j = 0U; j < RV_ZIP_BLOCK_LEN; j++) {
            i = (b * RV_ZIP_BLOCK_LEN) + j;
            /* 残差 r_j 从 bitpos = j*w 开始，低位先（规格 §4.3 的第二句） */
            bitpos = j * w;
            r = 0U;
            for (bit = 0U; bit < w; bit++) {
                u32 bp = bitpos + bit;

                if ((((u32)in[pos + (bp >> 3)]) >> (bp & 7U)) & 1U) {
                    r |= (1U << bit);
                }
            }
            if (i == 0U) {
                out[0] = (u16)(r & 0xFFFU);        /* i==0：r 就是无符号 v[0] */
            } else if (i == 1U) {
                d = rvz_unzz(r);
                out[1] = (u16)(((s32)out[0] + d) & 0xFFF);
            } else {
                d    = rvz_unzz(r);
                prev = (s32)out[i - 1U];
                prev2 = (s32)out[i - 2U];
                val  = (2 * prev) - prev2 + d;     /* p = 2*v[i-1] - v[i-2] */
                out[i] = (u16)(val & 0xFFF);
            }
        }
        pos += 4U * w;
    }
    return 0;
}

/* RVZ-v2 解压（规格 §11）：16 样本/块、64 块、块头 1 字节
 *   H = {escape[7], reserved[6:4]=0, nbits[3:0]}
 *   非逃逸：nbits = w (0..9)，负载 2*w 字节 = 16 个残差 × w 位（LSB-first）
 *   逃逸  ：nbits = 12，负载 24 字节 = 16 个 12 bit **原值**（不走预测）
 * 残差/预测定义与 v1 逐位相同（§4.3），所以同一样本的两条流解出来完全一样。
 * 返回 0 / -1..-5（与 v1 同一套负码；-5 还覆盖"块头保留位非 0 / 非法位宽"）。 */
static int rvz_decode_v2(const u8 *in, u32 nbytes, u16 *out, u32 n)
{
    u32 pos, b, j, i, bitpos, w, bit, r, nstream, esc, wb, need, h;
    s32 d, prev, prev2, val;

    if ((nbytes < 8U) || (n == 0U)) { return -4; }
    if ((in[0] != 0x52U) || (in[1] != 0x5AU)) { return -1; }   /* "RZ" */
    if (in[2] != RVZ2_VERSION) { return -2; }
    if (in[3] != (u8)RVZ2_BLOCKS) { return -3; }
    nstream = (u32)in[4] | ((u32)in[5] << 8);                   /* b4..b5 = N 小端 */
    if (nstream != n) { return -4; }

    pos = 8U;
    for (b = 0U; b < RVZ2_BLOCKS; b++) {
        if (pos >= nbytes) { return -4; }
        h = (u32)in[pos++];
        if ((h & 0x70U) != 0U) { return -5; }       /* 保留位必须为 0 */
        esc = ((h & RVZ2_ESC_FLAG) != 0U) ? 1U : 0U;
        w   = h & 0x0FU;
        if (esc != 0U) {
            if (w != RVZ2_ESC_BITS) { return -5; }
            need = RVZ2_ESC_SIZE;
        } else {
            if (w > RVZ2_W_MAX) { return -5; }
            need = 2U * w;
        }
        if ((pos + need) > nbytes) { return -4; }
        wb = (esc != 0U) ? RVZ2_ESC_BITS : w;

        for (j = 0U; j < RVZ2_BLOCK_LEN; j++) {
            i = (b * RVZ2_BLOCK_LEN) + j;
            if (i >= n) { break; }
            /* 残差/原值 r_j 从 bitpos = j*wb 开始，低位先（与 v1 同一句） */
            bitpos = j * wb;
            r = 0U;
            for (bit = 0U; bit < wb; bit++) {
                u32 bp = bitpos + bit;

                if ((((u32)in[pos + (bp >> 3)]) >> (bp & 7U)) & 1U) {
                    r |= (1U << bit);
                }
            }
            if (esc != 0U) {
                out[i] = (u16)(r & 0xFFFU);        /* 逃逸块：就是原值 */
            } else if (i == 0U) {
                out[0] = (u16)(r & 0xFFFU);        /* i==0：r 就是无符号 v[0] */
            } else if (i == 1U) {
                d = rvz_unzz(r);
                out[1] = (u16)(((s32)out[0] + d) & 0xFFF);
            } else {
                d    = rvz_unzz(r);
                prev = (s32)out[i - 1U];
                prev2 = (s32)out[i - 2U];
                val  = (2 * prev) - prev2 + d;     /* p = 2*v[i-1] - v[i-2] */
                out[i] = (u16)(val & 0xFFF);
            }
        }
        pos += need;
    }
    return 0;
}

/* 版本分派（规格 §11.1）：b2 == 2 → v2，其余一律按 v1 走（老流继续能解）。
 * 放在两个实现之后，rvz_fetch()/host 自测只认这一个入口。 */
static int rvz_decode(const u8 *in, u32 nbytes, u16 *out, u32 n)
{
    if ((nbytes >= 3U) && (in[2] == RVZ2_VERSION)) {
        return rvz_decode_v2(in, nbytes, out, n);
    }
    return rvz_decode_v1(in, nbytes, out, n);
}
#endif /* SCOPE_RVZIP_EN || SCOPE_HOST_TEST */

#ifdef SCOPE_HOST_TEST
/* ---------------------------------------------------------------------------
 * 参考编码器（规格 §4）：host 的假软核用它把"当前帧"压成结果区内容。
 * ★ 只在 SCOPE_HOST_TEST 里编 —— 板子固件不需要编码器（软核程序负责压），
 *   留在镜像里只是白占 OCM。C 侧与 Python（sim/gen_rv_zip.py）必须逐字节一致：
 *   §9 的 5 组向量就是拿它打出来的 `name len crc32hex`（见 14b 的判据）。
 * 返回字节数（含末尾补零，4 的倍数）；0 = 参数/容量不对。
 * ------------------------------------------------------------------------- */
static u32 rvz_zz(s32 d)
{
    if (d >= 0) { return (u32)(d * 2); }
    return (u32)((-d * 2) - 1);
}

/* 第 i 个样本的残差 r（i 是**全局**样本号，规格 §4.3）。v 里是 12 位码。 */
static u32 rvz_residual(const u16 *v, u32 i)
{
    s32 d, p;

    if (i == 0U) { return (u32)v[0] & 0xFFFU; }
    if (i == 1U) { return rvz_zz((s32)v[1] - (s32)v[0]); }
    p = (2 * (s32)v[i - 1U]) - (s32)v[i - 2U];
    d = (s32)v[i] - p;
    return rvz_zz(d);
}

static u32 rvz_encode(const u16 *v, u32 n, u8 *out, u32 cap)
{
    u32 rs[RV_ZIP_BLOCK_LEN];
    u32 pos, b, j, i, w, maxr, r, bit, bitpos, bp;

    if ((n != RV_ZIP_NS_REQUIRED) || (cap < 8U)) { return 0U; }
    out[0] = 0x52U;                        /* 'R' */
    out[1] = 0x5AU;                        /* 'Z' */
    out[2] = 0x01U;                        /* version */
    out[3] = (u8)RV_ZIP_BLOCKS;            /* block count = 0x20 */
    out[4] = (u8)(n & 0xFFU);              /* N = 1024 小端 */
    out[5] = (u8)((n >> 8) & 0xFFU);
    out[6] = 0x00U;                        /* reserved */
    out[7] = 0x00U;
    pos = 8U;

    for (b = 0U; b < RV_ZIP_BLOCKS; b++) {
        maxr = 0U;
        for (j = 0U; j < RV_ZIP_BLOCK_LEN; j++) {
            i = (b * RV_ZIP_BLOCK_LEN) + j;
            r = rvz_residual(v, i);
            rs[j] = r;
            if (r > maxr) { maxr = r; }
        }
        /* w = "装得下 max_r 的最少位数"；max_r==0 ⇒ w=0（规格 §4.3） */
        w = 0U;
        while ((w < RV_ZIP_W_MAX) && (((u32)1U << w) <= maxr)) { w++; }

        if ((pos + 1U + (4U * w)) > cap) { return 0U; }
        out[pos++] = (u8)w;
        for (j = 0U; j < (4U * w); j++) { out[pos + j] = 0x00U; }
        for (j = 0U; j < RV_ZIP_BLOCK_LEN; j++) {
            bitpos = j * w;
            for (bit = 0U; bit < w; bit++) {
                if (((rs[j] >> bit) & 1U) != 0U) {
                    bp = bitpos + bit;
                    out[pos + (bp >> 3)] |= (u8)(1U << (bp & 7U));
                }
            }
        }
        pos += 4U * w;
    }
    while ((pos & 3U) != 0U) {             /* 末尾补 0x00 到 4 字节对齐 */
        if (pos >= cap) { return 0U; }
        out[pos++] = 0x00U;
    }
    return pos;
}

/* ---------------------------------------------------------------------------
 * v2 参考编码器（规格 §11）：host 的假软核用它把"当前帧"压成 v2 流。
 * 与 sim/gen_rv_zip.py 的 rvz2_encode()、软核程序（prog_zip.hex）三边逐字节一致：
 *   §11.5 的 5 组向量（name len crc32hex）就是两边各自打出来、互相钉死的锚点。
 * 只在 SCOPE_HOST_TEST 里编（板子上压流是软核的活）。
 * ------------------------------------------------------------------------- */
static u32 rvz2_encode(const u16 *v, u32 n, u8 *out, u32 cap)
{
    u32 rs[RVZ2_BLOCK_LEN];
    u32 pos, b, j, i, w, maxr, r, bit, bitpos, bp, val, base;

    if ((n != RV_ZIP_NS_REQUIRED) || (cap < 8U)) { return 0U; }
    out[0] = 0x52U;                        /* 'R' */
    out[1] = 0x5AU;                        /* 'Z' */
    out[2] = (u8)RVZ2_VERSION;             /* version = 2 */
    out[3] = (u8)RVZ2_BLOCKS;              /* block count = 0x40 */
    out[4] = (u8)(n & 0xFFU);              /* N = 1024 小端 */
    out[5] = (u8)((n >> 8) & 0xFFU);
    out[6] = 0x00U;                        /* reserved */
    out[7] = 0x00U;
    pos = 8U;

    for (b = 0U; b < RVZ2_BLOCKS; b++) {
        maxr = 0U;
        for (j = 0U; j < RVZ2_BLOCK_LEN; j++) {
            i = (b * RVZ2_BLOCK_LEN) + j;
            r = rvz_residual(v, i);
            rs[j] = r;
            if (r > maxr) { maxr = r; }
        }
        w = 0U;
        while ((w < 31U) && (((u32)1U << w) <= maxr)) { w++; }

        if (w > RVZ2_W_MAX) {                            /* 逃逸块（规格 §11.2） */
            if ((pos + 1U + RVZ2_ESC_SIZE) > cap) { return 0U; }
            out[pos++] = (u8)(RVZ2_ESC_FLAG | RVZ2_ESC_BITS);
            for (j = 0U; j < RVZ2_ESC_SIZE; j++) { out[pos + j] = 0x00U; }
            base = b * RVZ2_BLOCK_LEN;
            for (j = 0U; j < RVZ2_BLOCK_LEN; j++) {
                val    = (u32)v[base + j] & 0xFFFU;       /* 原值，不是残差 */
                bitpos = j * RVZ2_ESC_BITS;
                for (bit = 0U; bit < RVZ2_ESC_BITS; bit++) {
                    if (((val >> bit) & 1U) != 0U) {
                        bp = bitpos + bit;
                        out[pos + (bp >> 3)] |= (u8)(1U << (bp & 7U));
                    }
                }
            }
            pos += RVZ2_ESC_SIZE;
        } else {
            if ((pos + 1U + (2U * w)) > cap) { return 0U; }
            out[pos++] = (u8)w;                          /* 块头 = w（bit7=0） */
            for (j = 0U; j < (2U * w); j++) { out[pos + j] = 0x00U; }
            for (j = 0U; j < RVZ2_BLOCK_LEN; j++) {
                bitpos = j * w;
                for (bit = 0U; bit < w; bit++) {
                    if (((rs[j] >> bit) & 1U) != 0U) {
                        bp = bitpos + bit;
                        out[pos + (bp >> 3)] |= (u8)(1U << (bp & 7U));
                    }
                }
            }
            pos += 2U * w;
        }
    }
    while ((pos & 3U) != 0U) {             /* 末尾补 0x00 到 4 字节对齐 */
        if (pos >= cap) { return 0U; }
        out[pos++] = 0x00U;
    }
    return pos;
}
#endif /* SCOPE_HOST_TEST */

/* =============================================================================
 * 3. MMIO 层
 *    所有对 PL 寄存器的访问都走 mmio_rd/mmio_wr —— 只有一个地方写地址，
 *    host 自测时整层换成内存假模型（同一份命令代码，两边都跑）。
 * ============================================================================= */
#ifdef SCOPE_HOST_TEST
/* --- 3a. 假 MMIO：64 个 idx 的数组 + 一个"会自己出数"的 FIFO 模型 -------
 * ★ 2026-11-29：idx40(ADC_CNT) 的语义按新 RTL 改了 ——
 *   board/xadc_sampler.sv 里 sample_cnt 在**每次转换**那一拍 +1（cap_now），
 *   与 FIFO 满 / RATE_DIV / RUN 都无关；只有"写进 FIFO"那一步才带 !full 闸门。
 *   旧假模型把 +1 放在 POP 上（"弹一个才算一个"），于是"测速率必须先抽干 FIFO"
 *   这条错结论在 host 上永远测不出来（两边一起错 ⇒ 绿）。
 *   现在：host_adc_convert() = 一次转换（idx40 必 +1；满则只置 overflow）；
 *         POP               = 只搬读指针，不产生样本、不动 idx40。
 *   没建模的（故意）：RUN/STOP 写闸门、RATE_DIV 抽点、FRAME_NS 帧边界 —— host 上
 *   没有时间基，转换由测试显式驱动（host_fifo_fill()/host_adc_convert()）；
 *   这里只保证"寄存器写进去以后读回来是什么"与 RTL 一致。
 *   GCTL.RESET(bit2) 照 RTL 做：清 FIFO 指针/level/ovf/idx40，**不动 run**。 */
#define HOST_FIFO_DEPTH 1024U     /* board/xadc_sampler.sv FIFO_AW=10 ⇒ 1024 深 */
/* ★ v3.4（W3）：假"当前输入波形"的容量也是 2×帧长 —— FFT 用 frame_grab(2n) 取
 * 严格相邻的两帧，host 上就必须记得住 2048 个样本（真板是采样器自己续，host 是
 * 测试灌进来的）。回放按 FIFO 空位**分块**续，不是一次全推进去：FIFO 只有 1024 深，
 * 一次 push 2048 会丢掉后半段（那正是"两帧不相邻"的假象）。 */
#define HOST_SRC_MAX (SCOPE_NS_MAX * 2U)

/* ★ v3.4（W3）：假寄存器窗口从 64 扩到 **128** —— 索引空间扩到 7 位后
 * idx64..70（SAMPLE_PERIOD / DEEP_*）不再和 0..6 别名。掩码同步改成 & 127U。 */
static u32 g_mm[128];             /* 512 B 假寄存器窗口（idx 0..127） */
static u32 g_wave_phase;          /*   4 B 假波形相位 */
/* v2.1：1 = 假模型按 v2.1 位流建模 idx22/idx51（idx58 高字节 = 真正送 DAC 的字节）；
 * 0 = 按 v1 位流建模（idx22/idx51 没译码，idx58 高字节硬接 8'hFF）。BODE 的
 * "位流里没有 AWG ⇒ 501" 那条判据就靠把它拨到 0 来测。 */
static u32 g_host_awg_present = 1U;
/* v2.5：假模型把 idx58 的高字节改成**只在一次转换那一拍锁存** —— 与真板
 * `dac0832.dac_d` 的写脉冲逐位一致：
 *     dac_d <= code  当  wr = awg_valid = (awg_en | tuning != 0) && adc_sample_stb
 * 旧模型在写 idx22 那一拍就改 idx58，于是"写 idx22 → 立刻读 idx58"在假硬件上
 * 永远成立，而真板上读到的是**写之前**那一版（dac_d 一次转换才更新一次，
 * 8.6 us）。BODE 探针那个"看状态才 501"的缺陷就是被这个差异掩盖掉的
 * （见 §AWG 探针）。这几个影子只服务 idx58/读回，不影响 g_mm[IDX_AWG_CFG]。 */
static u32 g_host_awg_en;       /* idx22.bit2 影子（= rec_mmio 的 awg_en_r） */
static u32 g_host_awg_amp;      /* idx22[15:8] */
static u32 g_host_awg_off;      /* idx22[23:16] */
static u32 g_host_dds_tuning;   /* idx51 影子（= dds_tuning_r） */
static u32 g_host_awg_run;      /* awg_en | (tuning != 0)：DDS 是否拥有 DAC */
/* v2.5：1 = 位流有 idx22 读回（core_e1 起）；0 = 只有写、读回恒 0（更早的位流）。
 * 探针的首选观测口就是它，所以这条开关也是"老位流靠引脚字节兜底"那条判据的开关。 */
static u32 g_host_awg_rb = 1U;
/* v2.5：1 = 假采样器"不转换"（idx40 不涨、dac_d 不锁存）。
 * 用来证明探针**不会**拿一个冻住的引脚字节瞎过 —— 真板那次 "idx58 unchanged"
 * 里有一半就是这种状态（读到的还是写之前的值）。 */
static u32 g_host_conv_stall;
/* v2.1：1 = GCTL.RESET 之后自动补一帧假样本（模拟"真板上采样器一直在转"）。
 * 假模型只在测试显式调 host_fifo_fill()/host_adc_convert() 时才产生样本，
 * 而 PROD 2 的块模式天然是"RESET 重新武装 → 采样器填满一块"；默认 0（不改变
 * 老测试的 FIFO 语义），只有块门控那条测试会临时打开它。 */
static u32 g_host_refill = 0U;
/* v3.2：假模型的 GCTL.run 状态（1 = 采样器在写 FIFO）。语义照 RTL：
 *   GCTL_STOP ⇒ 0（STOP 优先于 RUN）、GCTL_RUN ⇒ 1、GCTL.RESET **不动它**；
 *   复位值 1（rec_mmio.sv 的 gctl_run_r 复位就是自由采样，不是 CSV 建议的 0）。
 * 这是"STOP 之后 FIFO 再也不进新样本"这条真板行为的唯一执行点：run=0 时
 * frame_grab() 的"排空后补帧"不补，于是没写回 RUN 的固件在 host 上拿到的
 * 就是短帧/0 点（= 真板的 ERR 503），自测才能抓到它。
 * ★ 例外：g_host_refill（PROD 2 块模式）补的是 blk_arm 里 RESET→RUN 之后
 *   那一块，是测试近似，故意不跟 run 闸门走（见那个开关自己的注释）。 */
static u32 g_host_run = 1U;
static char g_out[24576];         /* 24 KB 自测输出捕获（只在 host 里用）：
                                   * ★ v3.4（W4）：FMT 4 一条 CAP 会发 k 帧 × 2061 B，
                                   * host 里最大的一档是 PRE 2 ⇒ 3 帧 ≈ 6.2 KB。
                                   * ★ v1.3.0（P2-5）：PRE 127 的整环档是 128 帧
                                   * ≈ 263 KB —— **故意不塞进这个缓冲**：假 FIFO 也
                                   * 只回放得到 2048 个样本，那条判据只验"描述字
                                   * （idx65/66 与写给软核的 n/G）"，不发那 128 帧。 */
static u32 g_out_len;             /*   4 B */
static u32 g_tx_bytes;            /*   4 B */
/* 假 FIFO 本体：wp/rp 是**累计**计数，level = wp - rp（等价 RTL 的 cnt） */
static u32 g_host_fifo[HOST_FIFO_DEPTH];
static u32 g_host_wp;
static u32 g_host_rp;
/* --- v2.4：给"取帧前排空陈旧样本"建的最小模型 ---------------------------
 * 真板上采样器**一直在转**：排空把 FIFO 里那批旧样本丢掉以后，新配置的样本
 * 立刻又填进来。host 上没有时间基、也没有"自动转换"，所以要在 firmware 开始
 * 等新帧的那一拍显式补一帧，否则 frame_grab() 在 host 上永远只剩 0 点。
 *   g_host_src       "当前输入波形"一帧的**码值**：每次 host_fifo_push() 追加，
 *                    host_fifo_fill() 重新开始记（= 换了一路信号）
 *   g_host_src_quiet 1 = 这次 push 不进 g_host_src（灌旧样本 / 回放时用）
 *   g_host_arm       1 = 下一次"level == 0 的 ADC_ST 读"补一帧新样本（frame_grab
 *                    在排空之后 arm；回放只发生一次，所以短帧仍然是短帧）
 *   g_host_lvl_stuck 故障注入：ADC_ST 的 level 位恒 1（排空上限判据）
 *   g_host_pops      ADC_CTL.POP 的写次数（排空上限判据的确定性观测口） */
static u32 g_host_src[HOST_SRC_MAX];
static u32 g_host_src_n;
static u32 g_host_src_quiet;
static u32 g_host_arm;
/* v3.4：本次"续帧"已经回放到 g_host_src 的第几个（分块续，见 HOST_SRC_MAX 注释） */
static u32 g_host_replay_pos;
static u32 g_host_lvl_stuck;
static u32 g_host_pops;
/* ★ v1.3.1（P2-5）：host 上"喂狗"的**次数**。真板 wdt_feed() 写 A9 私有看门狗的
 * LOAD 寄存器；host 上没有那只狗，就把每次喂狗记下来 —— 判据靠它证明
 * "2.7 s 的等待期间一直在喂"，而不是只在注释里承诺（次数 ≥ 等待毫秒数
 * 就等于"最坏喂狗间隔 1 ms" ≪ 2 s 的看门狗周期）。 */
static u32 g_host_wdt_feeds;
/* 开机顺序断言用：记录"第一次 MMIO 访问"发生的那一刻已经打印了什么。 */
static u32 g_mmio_ops;                  /*   4 B 假 MMIO 访问次数 */
static u32 g_out_len_at_first_mmio;     /*   4 B 第一次 MMIO 时的 g_out_len */
static char g_out_at_first_mmio[192];   /* 192 B 第一次 MMIO 之前的输出快照 */

/* 开机脚本窗口（0x1F000 起，见 scope_v1.h §4b）的假内存：真板上是 OCM，
 * host 上必须是普通数组 —— 否则 boot_script_run() 会去解引用 0x1F000。 */
static u32 g_host_script[(SCOPE_SCRIPT_MAX_LEN + 8U + 3U) / 4U];   /* 752 words */

/* --- 假 UART（§4 的 uart_reg_rd/uart_reg_wr 在 host 上落到这里）----------
 * 只建模固件真正用到的东西，够 host 自测断言"位号/收支/窗口"三件事：
 *   CR  最后一次写入的值（断言 RXEN=bit2、RXDIS=bit3，见 scope_v1.h §9b）；
 *   SR  由 RX FIFO 深度组合出来：RXEMPTY/RXFULL/RXOVR（位号同 Xilinx 头）；
 *   ISR 测试注入的 OVER|FRAMING，读后按 W1C 清（真实 Cadence UART 的语义）；
 *   FIFO 64 深，uart_reg_rd(0x30) 弹一个、空时 RXEMPTY=1。
 * ★ v3.1：模型从"一份"扩成**两个实例**（下标 = URX_PORT_EMIO / URX_PORT_MIO），
 *   因为固件现在真的有两个 UART：UART0@0xE0000000（EMIO）与 UART1@0xE0001000。
 *   老测试用的 host_uart_* / g_host_uart_* **名字不变**，语义仍是 UART1(MIO)；
 *   新加的 host_uart0_* 是给 EMIO 口用的（见 §14b 的 v3.1 判据）。
 * g_host_urx_off=1 时 uart_rx_poll() 走"RX 关"的分支（纯 no-op），
 * 与 SCOPE_UART_RX_ENABLE=0 编译出来的行为一致。 */
#define HOST_UART_FIFO_DEPTH 64U
typedef struct {
    u32 cr;
    u32 isr;
    u32 rd;
    u32 wr;
    u8  fifo[HOST_UART_FIFO_DEPTH];
} host_uart_t;

static host_uart_t g_host_u[URX_PORT_N];
/* 老名字 = UART1(MIO) 那一个实例（逐字段宏，左值可用） */
#define g_host_uart_cr   g_host_u[URX_PORT_MIO].cr
#define g_host_uart_isr  g_host_u[URX_PORT_MIO].isr
#define g_host_uart_fifo g_host_u[URX_PORT_MIO].fifo
#define g_host_uart_rd   g_host_u[URX_PORT_MIO].rd
#define g_host_uart_wr   g_host_u[URX_PORT_MIO].wr
#if SCOPE_UART_RX_ENABLE
static u32 g_host_urx_off;      /* 1 = 模拟 MIO 口"RX 关"（测试纯 no-op 分支） */
#endif

/* UART 基地址 → 假模型下标（host 专用）。两个已知基址之外的一律当 MIO，
 * 这样万一以后再加实例，host 自测也不会读到野下标。 */
static u32 host_u_idx(u32 base)
{
    return (base == SCOPE_UART0_BASE) ? URX_PORT_EMIO : URX_PORT_MIO;
}

/* SR 由 FIFO 深度**现算**（不再存一份状态）：这样"刚初始化还没灌字节"时
 * SR 也天然是 RXEMPTY，不依赖调用顺序。位号与真机一致：
 *   bit0 RXOVR（到达 trigger，缺省 1 字节）bit1 RXEMPTY bit2 RXFULL */
static u32 host_uart_sr_p(u32 port)
{
    u32 lvl = g_host_u[port].wr - g_host_u[port].rd;

    return ((lvl == 0U) ? UART_SR_RXEMPTY : 0U)
         | ((lvl != 0U) ? UART_SR_RXOVR : 0U)
         | ((lvl >= HOST_UART_FIFO_DEPTH) ? UART_SR_RXFULL : 0U);
}

static void host_uart_rx_clear_p(u32 port)
{
    g_host_u[port].rd  = 0U;
    g_host_u[port].wr  = 0U;
    g_host_u[port].isr = 0U;
}

static void host_uart_rx_clear(void) { host_uart_rx_clear_p(URX_PORT_MIO); }

static void host_uart_rx_inject_byte_p(u32 port, u8 b)
{
    if ((g_host_u[port].wr - g_host_u[port].rd) < HOST_UART_FIFO_DEPTH) {
        g_host_u[port].fifo[g_host_u[port].wr % HOST_UART_FIFO_DEPTH] = b;
        g_host_u[port].wr++;
    }
}

static void host_uart_rx_inject_byte(u8 b)
{
    host_uart_rx_inject_byte_p(URX_PORT_MIO, b);
}

/* 测试用：把一段 ASCII 灌进假 RX FIFO（溢出部分丢弃，与真机一致） */
static void host_uart_rx_inject_p(u32 port, const char *s)
{
    while (*s != '\0') {
        host_uart_rx_inject_byte_p(port, (u8)*s);
        s++;
    }
}

static void host_uart_rx_inject(const char *s)
{
    host_uart_rx_inject_p(URX_PORT_MIO, s);
}

static u32 host_uart_rx_pending_p(u32 port)
{
    return g_host_u[port].wr - g_host_u[port].rd;
}

static u32 host_uart_rx_pending(void) { return host_uart_rx_pending_p(URX_PORT_MIO); }

/* v3.1：EMIO 口（UART0）的注入/取数小工具（只给新加的判据用） */
static void host_uart0_rx_clear(void) { host_uart_rx_clear_p(URX_PORT_EMIO); }
static void host_uart0_rx_inject(const char *s) { host_uart_rx_inject_p(URX_PORT_EMIO, s); }
static u32  host_uart0_rx_pending(void) { return host_uart_rx_pending_p(URX_PORT_EMIO); }

/* 前向声明：定义在 §3a 末尾（mmio_wr 的 GCTL.RESET 分支要用它补块模式那一帧）。 */
static void host_fifo_fill(u32 n);

/* --- W7：假 rv_zip（tap + 结果区 + 握手 + C 参考编码器）-------------------
 * 真板上的时序（规格 §2/§2.1/§3.1，**2026-12-01 改成抓"弹出"之后**的版本）：
 *   PS 写 idx32（值任意）= 武装 tap（tap_arm<=1、tap_cnt<=0）；
 *   之后每**弹出一个** FIFO 样本（pop_en）录 1 个：tap[{wr_sel,tap_cnt}] <= pop_data；
 *   第 1024 个落盘那一拍冻结（rd_sel<=wr_sel、wr_sel<=~wr_sel、tap_ready<=1）；
 *   软核轮询 idx32 看到 tap_ready → 写 idx28 取走 → 压缩 → 逐字压 idx29 → idx31=crc
 *   → idx30=len 发布。
 * ★★ 为什么**不再**按"FIFO 写入 / 填满"建模：固件的 fifo_drain() 是"边到边弹"
 *   （等一个、弹一个），FIFO 的 level 永远到不了 1024 ⇒ full 的上升沿根本不会出现。
 *   旧模型"第 1024 次 push 冻结"于是和真板第一版 RTL 一样压到另一窗数据；并且
 *   一次 frame_grab 里排空丢弃的旧样本 + 回放的新样本会各凑满 1024 ⇒ 发布两次。
 * host 上没有自治 CPU，所以这个模型把"软核看到 tap_ready 之后的整段"在**冻结那一拍**
 * 同步跑完（叫它"假软核跑一趟"）：
 *   · 武装          → mmio_wr(idx32) ⇒ g_host_tap_arm=1、g_host_tap_n=0；
 *   · 录 tap        → 只在 ADC_CTL.POP **真的弹出一个样本**时追加（`v<<4`，与 FIFO 里的
 *                     16 位字同口径）；未武装时的弹出（= fifo_flush_stale() 丢掉的陈旧
 *                     样本）一个也不录 —— 这就是"arm 必须在 flush 之后"的可观测效果；
 *   · 冻结          → 第 1024 个**被弹出的**样本落盘那一刻（host_zip_freeze()）；
 *   · 压缩          → rvz2_encode()（§2c，照规格 §11 的 C 参考实现；v2 流）；
 *   · 发布          → idx30/31/32 的可见效果（res_done/pub_cnt/res_len/res_crc）。
 * 对 ARM（= 同一份 frame_grab/rvz_fetch 代码）可见的效果与真硬件一致；固件不多一个分支。
 * ★ 老位流：g_host_zip_ver = 0 ⇒ idx33 读 0、整段不动作 ⇒ 固件必须报 rvz=none。
 * ★ 故障注入（判据用，正常全 0）：
 *   g_host_zip_badcrc 发布的 CRC 故意错 1 位（⇒ badcrc）
 *   g_host_zip_badcmp 编码器看到的第 0 点被改（CRC 仍自洽 ⇒ badcmp）
 *   g_host_zip_badlen 非 0 = 发布这个字数（0 或 >1024 ⇒ badlen） */
#define HOST_ZIP_TAP_N 1024U
static u32 g_host_zip_ver = RV_ZIP_VER_MAGIC;  /* idx33 读回值；0 = 老位流 */
static u32 g_host_tap[HOST_ZIP_TAP_N];         /* tap 缓冲（存 v<<4） */
static u32 g_host_tap_n;                       /* 武装之后已经录了几个（弹出计数 0..1024） */
static u32 g_host_tap_arm;                     /* 1 = PS 写过 idx32，正在录这一帧 */
static u32 g_host_tap_addr;
static u32 g_host_tap_ready;
static u32 g_host_tap_drop;
static u32 g_host_tap_seq;
static u32 g_host_res[HOST_ZIP_TAP_N];         /* 结果区 1024x32 */
static u32 g_host_res_wptr;
static u32 g_host_res_addr;
static u32 g_host_res_rd;                      /* idx28 写操作锁存的那个字 */
static u32 g_host_res_len;
static u32 g_host_res_crc;
static u32 g_host_res_done;
static u32 g_host_res_err;
static u32 g_host_pub_cnt;
static u32 g_host_zip_badcrc;
static u32 g_host_zip_badcmp;
static u32 g_host_zip_badlen;   /* 非 0 = 发布这个字数（>1024 ⇒ badlen 边界） */
static u32 g_host_zip_len0;     /* 1 = 发布 len=0（另一条 badlen 边界） */
static u32 g_host_zip_ops;      /* 固件**读** idx26..33 的次数（"一次也不多读"判据） */
/* ★ v1.3.0（P0-1）：PS 写 idx32（= 武装 tap）的**次数**。
 * 为什么加一个计数而不复用 g_host_tap_arm：那个是"正在录"的电平位，录满就被清，
 * 判据问的是"这一条命令总共武装过几次" —— 只有累加计数能回答"0 次"。
 * P0-1 的判据就是它：镜像不在位时一次都不许涨（涨一次 = 222 ms 白等）。 */
static u32 g_host_tap_arms;
/* ★ v1.16.0：ENV task 4 的假硬件 / 观测口。
 *   g_host_tap_force       1 = 即使 idx33 读到 0（W7 窗口"不可见"）也建模 tap 硬件
 *                          **存在**：这是 ENV 的 host 夹具。host 是**开发构建**
 *                          （SCOPE_RVZIP_EN=1，RVZ 分支在编），而 ENV 只在
 *                          `featver==分派器` 时启用；此时只要 idx33==MAGIC 就是
 *                          RVZ READY、先占 tap。要让 ENV 真拿到 tap，只能把 idx33
 *                          拨 0（模拟产品构建里 RVZ 整段不编）；但 tap 硬件本身
 *                          仍在（core_v22 的 idx26..33 都在），所以冻结照常。默认 0，
 *                          老判据逐位不变（idx33=0 时连 tap 都不存在）。
 *   g_host_env_runs        task 4 真跑过几次（"非预览命令/Ack 死时不许涨"的观测口）
 *   g_host_env_bad_bucket  故障注入：非 0 = 把第 N 桶（1 起）的结果字 ^= 1
 *                          （错 1 桶 ⇒ 固件必须报 envrv=bad 并回落到 ARM 参考）
 *   g_host_env_no_publish  故障注入：1 = ACK done 照发，但**不发布**结果
 *                          （模拟软核取帧时 tap_ready=0 ⇒ idx28 不受理 ⇒ idx30 被
 *                          tap_busy 门控丢掉）。用来钉"res_done 残留不许当真"。 */
static u32 g_host_tap_force;
static u32 g_host_env_runs;
static u32 g_host_env_bad_bucket;
static u32 g_host_env_no_publish;
/* ★ v1.16.0 P2b：模拟 **core_v22 的旧 dispatcher**（task 4 只认 k=0；本固件按新契约
 * 发 k=step∈1..8 ⇒ 旧分发器回 ACK err、不跑体/不动结果区）。用来钉"core_v22 位流
 * 也会被能力探到（bit5 在），但 k≠0 立刻 err ⇒ 固件自动回落 ARM、不挂死也不发错帧"。
 * 默认 0 = 新 dispatcher（k=step 1..8 有效；k=0/>8 ⇒ err）。 */
static u32 g_host_env_old_dispatch;

/* --- v3.4（W4）：假 deep_mem（idx65..70）-----------------------------------
 * 只建模**寄存器可见的效果**（与真 RTL 的"可见效果"逐条对齐，见 docs §12.2）：
 *   · 写 DEEP_PRE/POST ⇒ 影子，读回就是它（固件用它做"位流有没有 W4"的探针）；
 *   · 写 DEEP_CTL.bit0(arm) ⇒ 锁存 depth=pre+post、armed=1、done=0；
 *     bit1(force) ⇒ done=1（真 RTL 要等收满 post 个样本，host 上没有采样器自己
 *     跑，所以立刻冻结 —— 固件 deep_capture() 的"边排边等"在真的板上才有意义）；
 *     bit2(abort) ⇒ 清 done/armed/depth；
 *   · 读 DEEP_CTL ⇒ {done, armed, cfg_err}；读 DEEP_ST ⇒ {trig_ptr, depth}；
 *   · 写 DEEP_ADDR = k ⇒ 锁存 data = ((k*7)&0xFFF)<<4（左对齐 16 位，与 fifo_drain
 *     的口径一致）。这个图案让 host 能逐点核对"发出去的帧体确实来自 idx68/69"。 */
static u32 g_host_deep_pre;
static u32 g_host_deep_post;
static u32 g_host_deep_addr;
static u32 g_host_deep_data;
static u32 g_host_deep_armed;
static u32 g_host_deep_done;
static u32 g_host_deep_cfg_err;
static u32 g_host_deep_depth;
static u32 g_host_deep_trig;
/* ★ v1.3.1（P2-5）：两个**夹具**（缺省 0 ⇒ 与以前逐位相同）。
 *   g_host_deep_done_after_ms 非 0 = force 之后"过这么多 ms"才置 done —— 真 RTL 就是
 *     这样（记录区收满 post 个样本才 done）；写死"force 就 done"的话，固件把超时
 *     写成 500 ms 还是 5 s 都测不出来。
 *   g_host_src_budget 非 0 = 回放源按预算**循环**供样本：PRE 127 要排 130048 个点，
 *     而回放源只有 HOST_SRC_MAX(2048) 个，不循环就走不到"等 done"那一步。 */
static u32 g_host_deep_done_after_ms;
static u32 g_host_deep_force_ms;
static u32 g_host_src_budget;
/* 1 = 位流有 W4 寄存器面（缺省）；0 = 模拟老位流（idx65..70 写丢弃、读回 0），
 * 固件必须据此回 501 not_impl，而不是拿 0 当数据发。 */
static u32 g_host_deep_present = 1U;

/* --- v1.3.2（A1）：触发式深存储的假硬件 ---------------------------------------
 * 真硬件（core_v13 起）新增两样东西，这里都要建出来，否则"CAP t 到底有没有等真
 * 触发"在 host 上根本无从判断 —— 而这一项**最危险的失败模式就是"看起来成功了"**：
 * force 模式照样能回一份完整记录，只是 trig_ptr 贴住 arm 点。
 *   g_host_rtl_caps        idx81 RTL_CAPS 的读回（缺省 0 = core_v12：没有 bit3 闸门）
 *   g_host_deep_trigopen   idx65.bit3 的电平（每次写 idx65 整字更新）
 *   g_host_deep_force_writes  写 idx65 时带 FORCE 的次数 —— **这是判据的观测口**：
 *                         `CAP t` 必须一次都不写 FORCE，`CAP`（force 模式）必须写一次。 */
static u32 g_host_rtl_caps;
static u32 g_host_deep_trigopen;
static u32 g_host_deep_force_writes;
/* ★ v1.15.0：`REC` / `DEEPWIN` 的假硬件（DEEP_FEED 那条解耦路径）。
 * 模型**不另立开关**：`feed` 由 `g_host_rtl_caps & RTL_CAP_DEEP_FEED` 现算 ——
 * 否则会出现"caps 说没有 bit2、模型却按新路径跑"这种自相矛盾（判据就失去意义）。
 *   feed=0：完全走老模型（force 立刻 done / done_after_ms 夹具），老 485 条不变。
 *   feed=1：记录区由采样流**直接喂** ⇒ done 由"arm 之后又转了多少次转换"决定
 *           （真 RTL 就是记录区收满 n 个样本才置 done）：
 *     g_host_deep_feed_cnt      arm 那一刻的 idx40
 *     g_host_deep_feed_done_at  从 arm 起再涨这么多次转换就 done
 *                              （0xFFFFFFFF = 还在等 force/真触发）
 *     g_host_deep_feed_trig_at  触发点相对 arm 的转换数（done 时写进 idx70）
 *   ★ 真板的"转换"由采样器自己产生；host 没有时间基，所以判据要显式用
 *     host_fifo_fill()/host_adc_convert() 推进 idx40（或让 done_after_ms 兜底）。
 *   g_host_deep_feed_trig_fix：测试夹具。0xFFFFFFFF = "用 pre"（理想：预热完成后
 *     才来沿）；给一个 < pre 的数就模拟"沿来得太早" ⇒ early=1。 */
static u32 g_host_deep_feed_cnt;
static u32 g_host_deep_feed_done_at;
static u32 g_host_deep_feed_trig_at;
static u32 g_host_deep_feed_trig_fix = 0xFFFFFFFFU;
/* ★ v1.4.0（B1）：任务字邮箱的**记账**；v1.4.1 起它旁边的三个变量把"假分派器"
 * 真的建了出来 —— 因为固件现在会写任务字并**等** ACK，模型不给回应就只能测超时。
 *   g_host_rv_ack       idx80 的读回（PS 等的就是它：{task, epoch, busy/done}）
 *   g_host_zip_pending  1 = 有一帧已冻结、正等任务字（分派器模式的 zip 入口）
 *   g_host_task_runs    真跑了几个任务（判据："一帧只该有一次 task 1"）
 * ★ 为什么非要建模：v1.4.0 那个"不建假分派器"的版本只能判"bit4=0 时有没有乱写"，
 *   而 B.1 的正确性恰恰在**顺序**上（arm → 冻结 → 任务字），顺序错了只有模型
 *   能看出来（真板要示波器）。 */
static u32 g_host_rv_task;
static u32 g_host_rv_task_writes;
static u32 g_host_rv_ack;
static u32 g_host_zip_pending;
static u32 g_host_task_runs;
/* ★ v1.4.2（M.4a）：故障注入 —— 1 = 分派器"装死"（永远不写 ACK）。
 * 这是 `quiet` 路径唯一的失败面：帧已经取完、正在发帧流时投任务字会超时。
 * 判据必须证明"帧仍然完整发出、且 UART 上一个 ASCII 字节都没多"。 */
static u32 g_host_rv_ack_dead;
/* ★ v1.16.0：分派器**去重**的假模型：比较**整 32 位**任务字与上一次认下的字
 * （= sim/gen_rv_dispatch.py 的 gp）。相同 ⇒ 什么都不跑（ACK 保持原样，不重发
 * busy/done）；新 epoch ⇒ 新请求。RVLOAD 放行（host_rv_serve）= 软核从 0x0 重跑，
 * 这里把 last 清回 0（对应 `mv gp, x0`）。 */
static u32 g_host_rv_last_word;

/* --- v3.11（J1）：假 DP 读口（idx16..20）+ 假"深包络软核"---------------------
 * 真硬件：软核写 idx16 = 一次记录区读，下一拍 idx17 给数据；本模型按同一形状建模：
 *   · 写 idx16 = k ⇒ `g_host_dp_data = host_dp_word(k)`，与 idx69 的图案**同一个
 *     公式**（((k*7)&0xFFF)<<4，12 位码左对齐）—— 这样"帧体里的数确实来自记录区"
 *     在 host 上也能逐点核对；
 *   · 读 idx17 ⇒ g_host_dp_data；读 idx18/19 ⇒ {done, valid, res_err}（同一份）；
 *   · 读 idx20 ⇒ RV_DP_ID_MAGIC；g_host_dp_present=0 模拟老位流（全读 0）。
 * 假软核（host_rv_serve 里调用 host_deep_serve）：看到 IROM 16374 的
 * {0x4A31,1024} 且 seq 是新的，就按同一图案算 1024 个桶、写进 rv_zip 的结果区
 * （g_host_res[] + res_len + res_done + pub_cnt，与真的 CPU 写 idx29/idx30 等效）。
 * ★ 它**不是**在解释 sim/prog_deep.hex —— 那是另一条证据链（gen_rv_deep.py 的
 *   --selftest 用 RV32I 解释器跑真程序）。这里要证明的是"ARM 侧对结果区/描述字
 *   的用法正确"，所以假软核直接在 C 里算一遍（独立实现，两个实现互相对拍）。 */
static u32 g_host_dp_data;
static u32 g_host_dp_done;
static u32 g_host_dp_valid;
static u32 g_host_dp_res_err;
static u32 g_host_dp_present = 1U;   /* 0 = 老位流没有 idx16..20 */
static u32 g_host_dp_seq;            /* 已经服务过的描述字 seq（0 = 还没服务过） */
static u32 g_host_dp_scans;          /* 服务过几次（判据：seq 相同不许重复扫） */

/* 记录区第 k 个 16 位字（左对齐）。idx69 与 idx17 共用它 = 同一个记录区。 */
static u32 host_dp_word(u32 k)
{
    return ((k * 7U) & 0xFFFU) << SCOPE_ADC_SHIFT;
}

/* ★ v1.15.0：1 = 这颗**假**位流有 RTL_CAPS.bit2（DEEP_FEED）⇒ 深记录由采样流
 * 直接喂（固件因此可以不排空 FIFO）。取 caps 现算，见 g_host_deep_feed_cnt 注释。 */
static u32 host_deep_feed(void)
{
    return ((g_host_rtl_caps & RTL_CAP_DEEP_FEED) != 0U) ? 1U : 0U;
}

/* ★ v1.0.0 故障注入（A1/A5 的 host 判据用）：
 *   g_host_no_w3      1 = 模拟老位流：idx64(IDX_SAMPLE_PERIOD) 写被丢弃、读回 0
 *   g_host_xadc_go_dead 1 = 模拟坏 DRP：CFG_GO 永远不置 done（xadc_cfg_write 超时） */
static u32 g_host_no_w3;
static u32 g_host_xadc_go_dead;

/* 假软核"压一帧"的那一半（v1.4.1 从 host_zip_freeze 拆出来）：
 * 声明取走冻结帧（清 tap_ready）→ 压缩 → 发布 res_len/res_crc/res_done + pub_cnt。
 * 拆出来的理由：**常驻分派器模式下这一段不是冻结那一拍发生的**，而是等 PS 写完
 * 任务字之后（真 RTL 的 zip 体入口就是任务字）。所以冻结只"备好一帧"，
 * 谁来压由调用者决定。 */
static void host_zip_run(void)
{
    u16 v[HOST_ZIP_TAP_N];
    u8  buf[2048];
    u32 i, nbytes, len, crc, word;

    /* 假软核：看到 tap_ready → 声明取走这一帧（清 tap_ready）→ 压缩 → 发布 */
    g_host_tap_ready = 0U;
    g_host_res_err   = 0U;
    g_host_res_wptr  = 0U;
    for (i = 0U; i < HOST_ZIP_TAP_N; i++) {
        v[i] = (u16)((g_host_tap[i] >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK);
    }
    if (g_host_zip_badcmp != 0U) { v[0] = (u16)((v[0] + 1U) & SCOPE_ADC_MASK); }
    nbytes = rvz2_encode(v, HOST_ZIP_TAP_N, buf, (u32)sizeof(buf));   /* 假软核发 v2 */
    if (nbytes == 0U) { return; }
    crc = crc32_le(buf, nbytes);
    len = nbytes / 4U;
    if (g_host_zip_len0 != 0U)   { len = 0U; }
    if (g_host_zip_badlen != 0U) { len = g_host_zip_badlen; }
    for (i = 0U; (i < len) && (i < HOST_ZIP_TAP_N); i++) {
        word = ((u32)buf[4U * i]) | ((u32)buf[(4U * i) + 1U] << 8)
             | ((u32)buf[(4U * i) + 2U] << 16) | ((u32)buf[(4U * i) + 3U] << 24);
        g_host_res[i] = word;
    }
    g_host_res_crc  = crc ^ ((g_host_zip_badcrc != 0U) ? 1U : 0U);
    g_host_res_len  = len;
    g_host_res_done = 1U;
    g_host_pub_cnt++;
}

/* 1 = 现在是"分派器模式"（镜像 3 且邮箱够得着）：冻结之后要**等任务字**才压。 */
static u32 host_zip_defer(void);

/* 冻结 + 假软核跑一趟（第 1024 个**被弹出**的样本落盘那一拍调用，见上面的注释）。
 * 调用点已经清掉 g_host_tap_arm（= RTL 的 tap_arm<=0），这里只负责换半区 + 发布。 */
static void host_zip_freeze(void)
{
    g_host_tap_n   = 0U;                        /* 写缓冲换到另一半（下一帧从 0 开始录） */
    g_host_tap_seq = g_mm[IDX_ADC_CNT] & 0xFFFFU;
    /* ★ v1.16.0：`g_host_tap_force=1` 时即使 idx33 读到 0（W7 窗口不可见）也冻结 ——
     * 这是 ENV task 4 的 host 夹具（见 g_host_tap_force 的注释）；默认 0 时仍是
     * "老位流连 tap 都不存在"，老判据逐位不变。 */
    if ((g_host_zip_ver != RV_ZIP_VER_MAGIC) && (g_host_tap_force == 0U)) { return; }
    /* 规格 §2.1：上一帧还没被应答（res_done 还挂着）⇒ 这一帧只能丢，
     * **不覆盖**已经冻结的那一帧，只置粘滞的 tap_drop。 */
    if ((g_host_res_done != 0U) || (g_host_tap_ready != 0U)) {
        g_host_tap_drop = 1U;
        return;
    }
    g_host_tap_ready = 1U;
    /* ENV-only 夹具：W7 窗口不可见 ⇒ 不跑 zip 编码器；冻结帧留给 task 4 取走。 */
    if (g_host_zip_ver != RV_ZIP_VER_MAGIC) { return; }
    if (host_zip_defer() != 0U) {
        /* ★ 分派器模式：帧冻结好了，但**没人会来压**，除非 PS 写任务字。
         * tap_ready 留在 1 —— 这正是真 RTL 的样子（`rv_zip.sv:232-240` 冻结时置位，
         * 谁来取走由写 idx28 的那个主决定）。固件若把任务字写得比冻结早，
         * 这里就永远 pending ⇒ 固件超时 ⇒ 判据红。**这就是顺序的判据。** */
        g_host_zip_pending = 1U;
        return;
    }
    host_zip_run();
}

/* 方波 + 锯齿，12 位码，按 XADC 的**左对齐 16 位**摆放（[15:4] 是码）
 * ★ F2（v1.0.0）测试开关 g_host_wave_alt：1 = 0/4095 满量程**逐点交替**，
 *   也就是"近 Nyquist"的假帧。这种帧 RVZ-v2 的残差位宽被拉满，
 *   压出来 4*len ≥ 1536 B（比 FMT 2 的 1536 B payload 还大）——
 *   正好用来钉"FMT 3 在压不小的时候必须回落 FMT 2"。 */
static u32 g_host_wave_alt;              /* 1 = 近 Nyquist 交替波形（F2 判据） */

static u32 host_wave(void)
{
    u32 v;

    if (g_host_wave_alt != 0U) {
        v = ((g_wave_phase++ & 1U) != 0U) ? 0U : 0x3FFU;
        return (v & SCOPE_ADC_MASK) << SCOPE_ADC_SHIFT;
    }
    v = (g_wave_phase++) & 0x3FFU;

    if ((g_wave_phase & 0x400U) != 0U) { v = 0x3FFU - v; }
    return (v & SCOPE_ADC_MASK) << SCOPE_ADC_SHIFT;
}

static u32 host_level(void) { return g_host_wp - g_host_rp; }

/* 0x90 ADC_ST / 0x94 ADC_LVL 是组合出来的：bit2 只看 "level != 0"，与 level 的
 * 数值无关（rec_capture.h 那个 0x94/bit2 的 bug 就是栽在"把数值当状态位"上）。 */
static void host_st_refresh(void)
{
    u32 lvl = host_level();

    g_mm[IDX_ADC_LVL] = lvl;
    g_mm[IDX_ADC_ST]  = (g_mm[IDX_ADC_ST] & ADC_ST_OVF)
                      | (((lvl != 0U) || (g_host_lvl_stuck != 0U))
                         ? ADC_ST_LEVEL : 0U)
                      | ((lvl >= HOST_FIFO_DEPTH) ? ADC_ST_FULL : 0U);
}

/* --- v2.5：dac_d 的假模型（见 §3a 里 g_host_awg_run 那一段注释）---------
 * 真板上 idx58 的高字节是 **DAC 引脚寄存器的值**，不是 AWG_CFG 的回读：
 * 它只在 `awg_valid`（= 一次 XADC 转换）那一拍从 awg_dds 的 code 锁存，
 * amp=0 时 code = offset。`awg_off()` 只把 DDS 从 mux 上摘下来，**不重装
 * 这个字节** ⇒ 它留着上一次的值（上板实测 0x4D 会一直挂着）。
 * 所以假模型也必须"一次转换才更新一次"，否则 host 自测永远测不出
 * "写进去还没锁存就去读"这类缺陷。 */
static u32 host_awg_code(void)
{
    /* 不建模波形：只覆盖探针用的 amp=0（code = clamp(offset)）；amp≠0 给中点占位 */
    return (g_host_awg_amp == 0U) ? (g_host_awg_off & 0xFFU) : 0x80U;
}

static void host_dac_latch(void)
{
    if (g_host_awg_present == 0U) { return; }   /* v1：idx58 高字节硬接 0xFF，不锁存 */
    if (g_host_awg_run == 0U)    { return; }    /* en=0 且 tuning=0 ⇒ DAC 交还软件 */
    g_mm[IDX_ADC_PAIR] = (g_mm[IDX_ADC_PAIR] & 0xFFU) | (host_awg_code() << 8);
}

/* 假采样器又转了 n 次：idx40 前进、dac_d 锁存。
 * ★ 不写 FIFO：真板"FIFO 满"时转换照跑、只是不写（xadc_sampler 的 do_wr 带
 *   !full，cap_now 不带）—— 这正是探针要等的那种"转换"。
 * ★ g_host_conv_stall=1 时什么都不做：模拟"采样器真的停了"。 */
static void host_conv_burst(u32 n)
{
    if (g_host_conv_stall != 0U) { return; }
    g_mm[IDX_ADC_CNT] = g_mm[IDX_ADC_CNT] + n;
    host_dac_latch();
}

/* 一次 XADC 转换（= xadc_sampler 的 S_CAP 那一拍）：
 *   idx40 无条件 +1；只有 !full 才写 FIFO；想写但满 ⇒ 置 overflow。
 * 这就是"FIFO 满了 idx40 也不再停"的那条新语义。
 * v2.0：把它拆成 host_fifo_push(code)，host 自测才能灌**已知样本**
 * （MEAS/FFT 的数值判据需要 100/900、正弦、方波，而不是只有那条锯齿）。 */
static void host_fifo_push(u32 code)
{
    u32 raw = (code & SCOPE_ADC_MASK) << SCOPE_ADC_SHIFT;
    u32 was_empty = (host_level() == 0U) ? 1U : 0U;

    /* v2.4：把这一帧的码值记成"当前输入波形"（回放用，见上面的状态注释）
     * ★ v3.4：上限从 FIFO 深度改成 HOST_SRC_MAX（2048）—— 波形记录与 FIFO 深度
     *   无关，它就是"上游会继续给的样本序列"。 */
    if ((g_host_src_quiet == 0U) && (g_host_src_n < HOST_SRC_MAX)) {
        g_host_src[g_host_src_n++] = code & SCOPE_ADC_MASK;
    }
    g_mm[IDX_ADC_CNT]  = g_mm[IDX_ADC_CNT] + 1U;
    g_mm[IDX_ADC_LAST] = raw;
    host_dac_latch();               /* v2.5：一次转换 = dac_d 锁存一拍（FIFO 满也锁） */
    /* ★ W7（2026-12-01）：这里**不再**录 tap。RTL 抓的是"被弹出的样本"（pop_en），
     * 不是 FIFO 写入；录制点见 mmio_wr(IDX_ADC_CTL) 的 POP 分支。 */
    if (host_level() < HOST_FIFO_DEPTH) {
        g_host_fifo[g_host_wp % HOST_FIFO_DEPTH] = raw;
        g_host_wp++;
    } else {
        g_mm[IDX_ADC_ST] |= ADC_ST_OVF;
    }
    /* RTL 里 idx35 是"队头窥视"：FIFO 空的时候读到的就是刚写进去的那个。
     * host 假模型原先只在 POP 时更新 idx35，于是**一次 drain 的第一个样本**
     * 会读到上一条命令留下的旧值（v2 的 MEAS 精确数值判据当场抓到它：
     * min=100 max=1023 —— 那个 1023 就是上一条锯齿的最后一点）。 */
    if (was_empty != 0U) { g_mm[IDX_ADC_DATA] = raw; }
    host_st_refresh();
}

/* 把"当前输入波形"按原值再 push 一遍（= 排空之后采样器续上的那一段）。
 * ★ v3.4：**分块**续 —— 每次只填满 FIFO 的空位，arm 一直有效到 g_host_src 放完。
 *   这样 frame_grab(2n) 能拿到 2048 个**连续的**样本（第一块 1024 弹走之后，
 *   下一次"level==0 的 ADC_ST 读"续上第二块）。quiet 保证回放不改变波形本身。 */
static void host_src_replay_chunk(void)
{
    u32 i, quiet = g_host_src_quiet;
    u32 room = HOST_FIFO_DEPTH - host_level();

    g_host_src_quiet = 1U;
    /* ★ v1.3.1：按**预算循环**供样本（只给"超长 pre"的测试用；budget=0 时完全不
     * 走这条分支，老测试逐位不变）。见 g_host_src_budget 的声明注释。 */
    if ((g_host_src_budget != 0U) && (g_host_src_n != 0U)) {
        for (i = 0U; (i < room) && (g_host_src_budget != 0U); i++) {
            host_fifo_push(g_host_src[g_host_replay_pos % g_host_src_n]);
            g_host_replay_pos++;
            g_host_src_budget--;
        }
        g_host_src_quiet = quiet;
        if (g_host_src_budget == 0U) { g_host_arm = 0U; }
        return;
    }
    for (i = 0U; (i < room) && (g_host_replay_pos < g_host_src_n); i++) {
        host_fifo_push(g_host_src[g_host_replay_pos++]);
    }
    g_host_src_quiet = quiet;
    if (g_host_replay_pos >= g_host_src_n) { g_host_arm = 0U; }
}

static void host_adc_convert(void)
{
    host_fifo_push((host_wave() >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK);
}

/* 第一次 MMIO 访问时把串口输出快照下来：banner 必须在它之前就打完
 * （见 host 自测的 "banner before first MMIO"）。 */
static void host_note_mmio(void)
{
    if (g_mmio_ops == 0U) {
        u32 i, n = g_out_len;

        if (n > (u32)(sizeof(g_out_at_first_mmio) - 1U)) {
            n = (u32)(sizeof(g_out_at_first_mmio) - 1U);
        }
        g_out_len_at_first_mmio = g_out_len;
        for (i = 0U; i < n; i++) { g_out_at_first_mmio[i] = g_out[i]; }
        g_out_at_first_mmio[n] = '\0';
    }
    g_mmio_ops++;
}

/* v2.3 Tier2：host 侧的"假 IROM + 假软核"。
 * 真板上软核是 RISC-V 程序（sim/gen_rv_prog.py）；host 上没有 CPU，所以这里用
 * 同一套算法在 C 里算一遍特征、与 ARM 写进特征块的十项逐项比对。它只模拟
 * **寄存器可见的效果**（idx55/56/57/59/21 与 IROM 内容），固件跑的是同一条命令代码。
 * g_host_rv_bad=1 时故意把软核看到的第一个样本改掉 ⇒ 算出来的 mismatch 非 0，
 * 用来证明"mismatch != 0"这条路不是写死的 0。 */
static u32  g_host_irom[16384];        /* 64 KiB 假 IROM */
static u32  g_host_irom_addr;
static u32  g_host_irom_wd;
static u32  g_host_hold;
static u32  g_host_irom_done;
static u32  g_host_irom_err;
static u32  g_host_irom_loaded;        /* 1 = RVLOAD 写过 0xA55A 头字 */
/* ★ v1.4.1（A.3）：IROM 被写过的次数 —— "FEATX 在错的镜像下必须**一个词都不写**"
 * 这条判据的观测口（写一帧 1024 字 + 十项 + 请求字会把分派器当场写成垃圾）。 */
static u32  g_host_irom_writes;
/* ★ v3.11（J1）：0 = 固化/内置镜像（featver 0x46540000/1）、2 = 深包络镜像
 * （featver 0x46540002）。假软核靠它发布"是哪一份程序在跑"—— 与真板上
 * "程序自己写 idx55"同一因果链，因为 RVLOAD 是唯一知道镜像身份的模块。 */
static u32  g_host_rv_img;
static u32  g_host_rv_bad;             /* 故障注入：软核看到的第 0 个样本被改 */
static u16  g_host_rv_frame[SCOPE_NS_MAX];
static void host_rv_serve(void);

/* 按记录区图案算 1024 个桶、写进结果区，并置 DP 口的 done。
 * 两条入口共用同一份实现：
 *   · `host_deep_serve()`      —— IROM 描述字那条老路（RVLOAD deep）；
 *   · `host_rv_task_serve()`   —— 任务字 task 2 那条新路（RVLOAD dispatch）。
 * 为什么直接算而不是解释 prog_deep.hex：这条链要证明的是"ARM 对结果区/描述字的
 * 用法正确"，软核程序本身由 sim/gen_rv_deep.py --selftest 用 RV32I 解释器验证
 * （两条链互不依赖，只有"记录区图案"这一条公式是共用的）。 */
static void host_deep_scan(u32 n)
{
    u32 g = n / SCOPE_DENV_BUCKETS, b, i, mn, mx;

    g_host_res_err  = 0U;
    g_host_res_wptr = 0U;
    for (b = 0U; b < SCOPE_DENV_BUCKETS; b++) {
        u32 base = b * g;

        mn = 0xFFFU;
        mx = 0U;
        for (i = 0U; i < g; i++) {
            u32 v = host_dp_word(base + i) >> SCOPE_ADC_SHIFT;

            if (v < mn) { mn = v; }
            if (v > mx) { mx = v; }
        }
        g_host_res[b] = (mx << 16) | mn;      /* 与软核 idx29 推的字逐位同构 */
        g_host_res_wptr++;
    }
    /* ★★ v3.11 上板修正（2026-12-02）：**不发布 idx30** ★★
     * 真板 `board/rv_zip.sv:288-298` 的 idx30 发布被 `tap_busy` 门控，而 J1 的
     * 软核不 arm tap ⇒ 软核那次写被**静默丢弃**：`res_done` 留在 0、`res_len`
     * 根本不会被写（读回来还是上一条 W7 的值或 0）。
     * 所以假软核**故意不碰** res_done / res_len / pub_cnt（pub_cnt 是 W7 的发布
     * 计数，跟着不涨）—— 只置 DP 口的 done（idx19.bit0），这是这一档唯一能等到的
     * 完成信号。宿主判据因此能钉住"等错信号就 503"这件事（今天踩的就是它）。 */
    g_host_dp_done = 1U;
}

/* ★ v3.11（J1）：假"深包络软核"——把描述字里的一次请求算成 1024 个桶，写进
 * rv_zip 的结果区（g_host_res[] + res_len + res_done + pub_cnt，与真 CPU 写
 * idx29/idx30 等效）。返回 1 = 真的扫了（发布），0 = 没有新请求 / 描述字不认识。
 * 为什么直接算而不是解释 prog_deep.hex：这条证据链要证明的是"ARM 对结果区/描述字
 * 的用法正确"，软核程序本身由 sim/gen_rv_deep.py --selftest 用 RV32I 解释器验证
 * （两条链互不依赖，只有"记录区图案"这一条公式是共用的）。 */
static u32 host_deep_serve(void)
{
    u32 req, buckets, n, seq;

    req     = g_host_irom[RV_DP_REQ_WORD & 0x3FFFU];
    n       = g_host_irom[RV_DP_N_WORD & 0x3FFFU];
    seq     = g_host_irom[RV_DP_SEQ_WORD & 0x3FFFU];
    buckets = req & 0xFFFFU;
    if ((g_host_dp_present == 0U) || (seq == g_host_dp_seq)) { return 0U; }
    if ((req >> 16) != RV_DP_REQ_MAGIC) { return 0U; }
    /* 描述字不合法 ⇒ 什么都不动（让 ARM 503 超时，绝不发一份假结果） */
    if ((buckets != SCOPE_DENV_BUCKETS) || (n < SCOPE_DENV_BUCKETS)
        || ((n % SCOPE_DENV_BUCKETS) != 0U)) {
        return 0U;
    }
    g_host_dp_seq = seq;
    g_host_dp_scans++;
    host_deep_scan(n);
    return 1U;
}

/* ★ v1.13.0（M.3）：假"FEATX 软核" —— 任务字 3 的 body。
 * 真 body（sim/gen_rv_prog.build_featx_body）读 rv_zip 的冻结 tap 帧（idx26/27）、
 * 算十项特征、推进结果区（idx28/29/30，len=10）。本模型照同一套顺序：
 *   · 只有 "帧已冻结、正等任务字"（g_host_zip_pending）才受理 —— 与真 body 的
 *     idx28=0 只在 tap_ready 时才被 RTL 受理 等价；不 pending ⇒ 什么都不做，
 *     固件那边必须判 hw_fail，而不是拿到上一轮的旧结果；
 *   · 独立实现十项特征（不调 ARM 的 feat10()）：错一个字 ⇒ mismatch 非 0；
 *   · g_host_rv_bad 仍然注入"软核看到的第 0 个样本被改"，用来证明 mismatch 真在算。 */
static void host_featx_serve(void)
{
    u32 i, v, prev, mn, mx, sum, zcf = 0U, zcl = 0U, above = 0U, almn = 0U;
    u32 ft[RV_ITEM_COUNT];

    if ((g_host_zip_pending == 0U) || (g_host_tap_ready == 0U)) { return; }
    g_host_zip_pending = 0U;
    g_host_tap_ready   = 0U;                 /* CPU 的 idx28=0 取走了这一帧 */
    g_host_res_err     = 0U;
    g_host_res_wptr    = 0U;

    v = (g_host_tap[0] >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK;
    if (g_host_rv_bad != 0U) { v = (v + 1U) & SCOPE_ADC_MASK; }
    mn = v; mx = v; prev = v; sum = 0U;
    for (i = 0U; i < HOST_ZIP_TAP_N; i++) {
        v = (g_host_tap[i] >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK;
        if ((i == 0U) && (g_host_rv_bad != 0U)) { v = (v + 1U) & SCOPE_ADC_MASK; }
        if (v < mn) { mn = v; }
        if (v > mx) { mx = v; }
        sum += v;
        if (v > FEAT_THR) { above++; }
        if ((v < FEAT_LO) || (v > FEAT_HI)) { almn++; }
        if (i != 0U) {
            if ((prev < FEAT_THR) && (v >= FEAT_THR)) { zcf++; }
            if ((prev >= FEAT_THR) && (v < FEAT_THR)) { zcl++; }
        }
        prev = v;
    }
    ft[0] = mn;
    ft[1] = mx;
    ft[2] = sum;
    ft[3] = zcf + zcl;
    ft[4] = zcf;
    ft[5] = zcl;
    ft[6] = above;
    ft[7] = (almn != 0U) ? 1U : 0U;
    ft[8] = almn;
    ft[9] = (zcf != 0U) ? 1U : 0U;
    for (i = 0U; i < RV_ITEM_COUNT; i++) {
        g_host_res[i] = ft[i];               /* idx29 push */
    }
    g_host_res_wptr = RV_ITEM_COUNT;
    g_host_res_len  = (u32)RV_FEATX_ITEMS;   /* idx30 发布 */
    g_host_res_done = 1U;
    g_host_pub_cnt++;
}

/* ★ v1.16.0：假"预览包络软核" —— 任务字 4 的 body。
 * 真 body（rv-env 写进 sim/gen_rv_dispatch.py）的顺序是：
 *   `idx28=0` 取走冻结 tap（只在 RTL 的 tap_ready=1 时被受理）→ 按 **k=step**（1..8）
 *   读 tap 前 128*step 个样本、每 step 点一桶算 min/max，结果字 `(max<<16)|min`
 *   （12 位码）→ 逐字 push 到 idx29（128 字）→ 写 idx30=128 发布
 *   （res_len=128、res_done=1、tap_busy=0）。
 * ★ P2b：NS∈[128,1024] 时 tap 仍录满 1024（drain NS + pad 1024-NS = 1024 pops 才冻结），
 *   body 按 step 只读前 128*step 个（如 NS=233 ⇒ step=1 只读前 128 个；NS=1022 ⇒
 *   step=7 只读前 896 个）；其余是 pad，忽略。与 ARM env_build(n) 的 step=n/128 逐桶相等。
 * 本模型照同一形状建模（独立实现桶 min/max，**不调** ARM 的 env_build()，
 * 两边对拍才有意义）：
 *   · tap_ready=0 ⇒ 不受理（body 照跑、ACK done 照发，但 idx30 发布被 tap_busy
 *     门控丢掉）—— 固件必须靠 `res_done==1 && res_len==128` 判"真发布了"；
 *   · g_host_env_no_publish=1 直接模拟"没发布"：清掉 tap_ready 后什么都不写；
 *   · g_host_env_bad_bucket 非 0 = 把第 N 桶（1 起）的结果字 ^= 1（只错 1 桶）；
 *   · 发布成功时清 tap_ready（= idx28 取走了这一帧）、pub_cnt++、res_err=0。 */
static void host_env_serve(u32 step)
{
    u32 p, i, mn, mx, word;

    if ((step < 1U) || (step > 8U)) { return; }   /* k 非法：不跑体（调用方已回 ACK err） */
    if (g_host_tap_ready == 0U) { return; }      /* idx28 不受理：不置 tap_busy */
    g_host_tap_ready = 0U;
    if (g_host_env_no_publish != 0U) { return; } /* 取走/清握手，但不发布 */
    g_host_res_err  = 0U;
    g_host_res_wptr = 0U;
    for (p = 0U; p < SCOPE_ENV_PAIRS; p++) {
        u32 base = p * step;

        mn = 0xFFFU;
        mx = 0U;
        for (i = 0U; i < step; i++) {
            u32 v = (g_host_tap[base + i] >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK;

            if (v < mn) { mn = v; }
            if (v > mx) { mx = v; }
        }
        word = (mx << 16) | mn;
        if ((g_host_env_bad_bucket != 0U)
            && (p == (g_host_env_bad_bucket - 1U))) {
            word ^= 1U;                          /* 错 1 桶：只改 min 的最低位 */
        }
        g_host_res[p] = word;
    }
    g_host_res_wptr = SCOPE_ENV_PAIRS;
    g_host_res_len  = SCOPE_ENV_PAIRS;           /* idx30=128 发布 */
    g_host_res_done = 1U;
    g_host_pub_cnt++;
}

/* 1 = 现在是"分派器模式"（镜像 3 且邮箱够得着）：冻结之后要**等任务字**才压。
 * 与固件那份判据（rv_img_zip_mode 的 2 号模式）**独立写**：固件错、模型对，
 * 判据才有意义。 */
static u32 host_zip_defer(void)
{
    return ((g_host_rv_img == 3U)
            && ((g_host_rtl_caps & RTL_CAP_RV_TASK_OK) != 0U)) ? 1U : 0U;
}

/* 假分派器：PS 写 idx79 时被 mmio_wr 调用。语义按 sim/gen_rv_dispatch.py：
 *   认下 → 置 busy → 跑体 → 置 done（epoch/task 原样回显）。
 * ★ 去重（v1.16.0）：在 mmio_wr 的 idx79 分支按**整 32 位字**判重（同一字重写不重跑、
 *   不重发 ACK），与真分派器的 `beq t0, gp, loop` 一致；RVLOAD 放行时 last 清 0。
 * ★ 本模型里 body 是同步跑完的（busy 那一拍看不见），所以 PS 只会看到 done ——
 *   与真板"几十拍就结束"的观察一致，判据不依赖中间那一拍。 */
static void host_rv_task_serve(u32 word)
{
    u32 task  = word & RV_ACK_TASK_MASK;
    u32 epoch = (word >> RV_ACK_EPOCH_SHIFT) & RV_ACK_EPOCH_MASK;
    u32 k     = (word >> 24) & 0xFFU;
    u32 base  = ((epoch & RV_ACK_EPOCH_MASK) << RV_ACK_EPOCH_SHIFT) | task;

    if (g_host_rv_ack_dead != 0U) { return; }      /* M.4a 故障注入：装死，ACK 一直不写 */
    if (host_zip_defer() == 0U) { return; }        /* 没装分派器：写下去也没人接 */
    if (task == RV_TASK_RVZ) {
        g_host_rv_ack = base | RV_ACK_BUSY;
        g_host_task_runs++;
        if (g_host_zip_pending != 0U) {
            g_host_zip_pending = 0U;
            host_zip_run();           /* 取走冻结帧 → 压缩 → 发布 idx30/31 */
        }
        /* pending=0（任务字来得太早）⇒ 发布被"tap_busy 门控"挡掉的效果：
         * res_done 保持 0，固件那边必须判 skip 而不是 badcmp。 */
        g_host_rv_ack = base | RV_ACK_DONE;
    } else if (task == RV_TASK_DEEPENV) {
        g_host_rv_ack = base | RV_ACK_BUSY;
        g_host_task_runs++;
        if ((k >= 1U) && (k <= 128U) && (g_host_dp_present != 0U)) {
            host_deep_scan(k * SCOPE_NS_MAX);
        }
        g_host_rv_ack = base | RV_ACK_DONE;
    } else if (task == RV_TASK_FEATX) {
        /* ★ v1.13.0（M.3）：FEATX 走任务字。k 必须是 0（任务约定）；帧就是
         * 冻结的 tap 帧，结果写 rv_zip 结果区（见 host_featx_serve）。 */
        g_host_rv_ack = base | RV_ACK_BUSY;
        g_host_task_runs++;
        if (k == 0U) { host_featx_serve(); }
        g_host_rv_ack = base | RV_ACK_DONE;
    } else if (task == RV_TASK_ENV) {
        /* ★ v1.16.0 P2b：预览包络走 task 4。**k = step ∈ 1..8**（k=0 或 k>8 ⇒ ACK err，
         * 什么体都不跑、结果区不动）；帧 = 冻结的 tap 帧，结果写 rv_zip 结果区
         * （见 host_env_serve(step)）。g_host_env_old_dispatch=1 时模拟 core_v22 旧
         * dispatcher（只认 k=0）⇒ 本固件的 k=step 一律 err（固件回落 ARM 的判据）。 */
        {
            u32 step_ok = ((k >= 1U) && (k <= (u32)RV_ENV_STEP_MAX)) ? 1U : 0U;

            if (g_host_env_old_dispatch != 0U) { step_ok = 0U; }
            if (step_ok == 0U) {
                g_host_rv_ack = base | RV_ACK_ERR;
            } else {
                g_host_rv_ack = base | RV_ACK_BUSY;
                g_host_task_runs++;
                g_host_env_runs++;
                host_env_serve(k);
                g_host_rv_ack = base | RV_ACK_DONE;
            }
        }
    } else {
        /* task 0（idle）与未知任务：真分派器对未知任务回 err；这里只处理 idle。 */
        g_host_rv_ack = base | ((task == RV_TASK_IDLE) ? RV_ACK_DONE : RV_ACK_ERR);
    }
}

/* v3.0：host 侧的"假 XADC 配置寄存器阵列"（只服务 CH 1/2 的读回自证）。
 * 真板上 DRP 写要几拍、读回要等一个转换周期；host 只保证**固件走的是同一条
 * 判定路径**（写 → done → 读 0x41/0x49 → 比较），不模拟时序，超时分支不触发。
 * ★ 初值故意留成"旧单通道位流"的样子（0x41=0x31A0 / 0x49=0），这样如果固件
 *   写错了寄存器（例如把 VAUX 使能写到 0x48），自证就会失败 ⇒ host 自测能抓到。 */
static u32  g_host_cfg[64];            /* 下标 = DRP 地址低 6 位（0x40..0x5F 用得到） */
static u32  g_host_cfg_addr;           /* idx23 的影子 */
static u32  g_host_cfg_data;           /* idx24 的影子 */
static u32  g_host_ch0;                /* idx39.ch0：采样器现在读哪一路 */

/* 前向声明：定义在 §2b（`awg_inc_coarse` 之后），但下面的假硬件模型与 §11.7c
 * 都要用。★ 它必须在 `g_awg_cfg/g_awg_inc`（§1.8）之后才有定义 —— v3.8 第一版
 * 曾把它插在 `g_ets_busy` 后面（那一段是注释块），编译器同时报
 * `'g_awg_inc' undeclared` 和"注释里套了注释"两条，白白多跑一轮门禁。 */
static u32 ets_step_for_awg(void);
static u32 ets_delta_for_awg(void);
static u32 ets_k_of_phase(u32 phase);

/* --- v3.5（W5A）：假硬件的 ETS 模型 -------------------------------------
 * 真板上的事实（docs/寄存器表_v1.md §13）：idx71 是 DDS 的**相位偏置**，
 * `ph_out = ph + phase_off`，改它只平移输出的时间轴、不改频率。所以"第 k 个
 * 相位步"那一帧看到的是**同一个波形、起点平移 k/256 个采样间隔**：
 *     v_k[i] = w(i + k/256)          （w 以"采样间隔"为单位连续）
 * 本模型就是这么造的：
 *   · host_ets_wave(t256) 是定点余弦（t256 单位 = 1/256 采样间隔）；
 *   · host_ets_frame() 按 idx71 的高 8 位（= k）把 g_host_src 整帧重写成 w(i+k/256)；
 *   · 于是固件那 256 次 frame_grab 拿到的 256 帧拼起来正好是一条**光滑**曲线
 *     （相邻 bin 的差 ≈ 每间隔斜率/256），这就是 host 判据②依赖的输入。
 * 谁打开它：ets_capture() 在扫描前调 host_ets_begin()、结束后 host_ets_end()
 * （`#ifdef SCOPE_HOST_TEST` 里的两行）。**正常帧不受影响**：run=0 时
 * host_frame_arm 的行为与 v3.4 逐字节相同。
 * ★ 为什么不是"写 idx71 就切换"：k=0 写的是 0（与复位值相同），假硬件分不出
 *   "开始扫描"和"根本没扫"，所以需要这个显式的开关。 */
#define HOST_ETS_PERIOD  4U          /* 假波形周期 = 4 个采样间隔（= 真板 29106 Hz 那档） */
#define HOST_ETS_PI      3.14159265358979323846

static u32   g_host_ets_phase;         /* idx71 的影子（写什么读什么） */
static u32   g_host_ets_present = 1U;  /* 1 = 这颗位流译码了 idx71；0 = 老位流（读回 0） */
static u32   g_host_ets_run;           /* 1 = 正在 ETS 扫描（波形随相位平移） */
static u32   g_host_ets_wr;            /* idx71 的写次数（判据：探针 + 256 步 + 还原） */
static u32   g_host_ets_seen_cnt;      /* 见过的相位步个数（判据：必须 256） */
static u8    g_host_ets_seen[SCOPE_ETS_PHASES];
/* ★ v1.4.3：故障注入 —— 1 = 让 `step`（写进 idx71 的那个量）与假硬件**实际**重建出来的
 * 视图不一致。假硬件的视图恒为 1024 bins/周期，所以 step 取 2^21 ⇒ pb_exp=2048 ⇒
 * 自洽性闸门必须报 `period_bins=0 pb_bad=1`。这是那条新分支唯一的负判据。 */
static u32   g_host_ets_step_bad;

/* w 的定点余弦：t256 是"1/256 采样间隔"为单位的时刻；周期 = 4×256 刻度。
 * 值域 2048 ± 1900（12 位码，两端各留 148）⇒ 中点 2048。
 * ★ **+0.5 个 bin 的相位偏移不是装饰**：没有它，过零点正好落在 bin 256/768 上，
 *   那两个 bin 的值 == 中点 ⇒ 固件的"变号才算过零"一个都数不到（zero=0、
 *   period_bins=0）。偏移半格之后过零落在两 bin 之间，重建视图里 zc=2、
 *   period_bins=1024（= 一个完整周期，正好是 4 个采样间隔 × 256）。
 *   数值是算好的（C 的截断语义下）：min=148 max=3947 mid=2047 rms=8，
 *   而同一波形按 1 个采样间隔直采的相邻差分 RMS = 1899 ⇒ 比值 ≈ 256×。 */
#define HOST_ETS_OFFS    0.5

static u32 host_ets_wave(u32 t256)
{
    u32 per = HOST_ETS_PERIOD * 256U;
    double th = (2.0 * HOST_ETS_PI * ((double)(t256 % per) + HOST_ETS_OFFS)) / (double)per;

    return ((u32)(2048.0 + (1900.0 * cos(th)))) & SCOPE_ADC_MASK;
}

/* 第 k 步的那一帧：g_host_src[i] = w(i + k/256)。k 由**相位值反解** ——
 * ★ v3.8：固件写的不是 `k·step` 而是 `k·delta`（delta = step − 1024·inc，
 *   用来抵消"第 k 帧比第 0 帧晚了 1024 个采样"这件事），所以 `k = phase/step`
 *   不成立，改用 `ets_k_of_phase()` 按同一份 delta 搜一遍（与固件共用函数）。
 * ★ v3.9：仿真的"一帧"从 HOST_SRC_MAX(2048) 缩到 **SCOPE_ETS_GRAB(1024)**。
 *   为什么必须缩：回放是**按 FIFO 空位分块**续的（host_src_replay_chunk），生成
 *   2048 点、一帧只弹 1024 点 ⇒ 剩下的 1024 点在下一次 `ADC_ST` 读里被补进 FIFO
 *   （每一次 push 都让 idx40 +1）、紧接着被 fifo_flush_stale() 丢掉 ⇒ 假硬件的
 *   ADC_CNT 每帧涨 **2048**，于是新固件量出来的 `idxk − idx0` 变成 2048k，
 *   `off_k = k·step − (idxk−idx0)·inc` 就不再等于老公式 `k·delta` 了。
 *   ETS 一步只要 1024 点（frame_grab(SCOPE_ETS_GRAB)），所以假帧也只造 1024 点：
 *   回放一次正好放完、arm 自动清 0 ⇒ idx40 每帧精确 +1024，与真板"每帧一次
 *   采样推进"同构（真板是 1024 + 丢样本）。波形内容一个点都没变。 */
static void host_ets_frame(void)
{
    u32 i, k = ets_k_of_phase(g_host_ets_phase);

    if (k >= SCOPE_ETS_PHASES) { k = 0U; }
    for (i = 0U; i < SCOPE_ETS_GRAB; i++) {
        g_host_src[i] = host_ets_wave((i * SCOPE_ETS_PHASES) + k);
    }
    g_host_src_n = SCOPE_ETS_GRAB;    /* 见头注释：多造的点会让 idx40 每帧多涨 1024 */
}

static void host_ets_begin(void) { g_host_ets_run = 1U; }
static void host_ets_end(void)   { g_host_ets_run = 0U; }

/* --- J2-B：假 `bode_eng`（PS 专页 idx72..78）-------------------------------
 * 语义逐条照 `board/bode_eng.sv` 的文件头（RTL 是契约，本段只是"能端到端跑"的模型）：
 *   · 72 整字读回；写 bit0 = arm（单拍）、bit1 = abort（单拍）、[23:8] = settle。
 *     **abort 赢 arm**（同一次写里两位都置时停优先），与 RTL 的优先级一致。
 *   · arm 时判 4 条配置合法性（N=0 / N>256 / ratio=0 / f0=0）⇒ cfg_err、busy=0、done=0；
 *     合法 ⇒ 清三个错误位、busy=1、ndone=0、表填满（模型一次性算完，进度靠显式推进）。
 *     忙时再 arm 被忽略（done 仍清 0，与 RTL 同）。
 *   · abort：busy=0、done=0；**错误位与表不动**（RTL 原文："错误位与表不动"）。
 *   · 读 idx77 = 状态字（位序见 header）；读 idx78 = 表[addr]（写地址那一拍即生效，
 *     比 RTL 少一拍，host 上无总线延迟，判据不受影响）。
 *   · 表值 = `host_bode_vpp_of(k)` 的确定性公式：测试拿同一条公式逐点比，**不去
 *     反解固件格式化出来的数字**（那样"两边一起错"也会绿）。
 *   · 进度由测试**显式推进**（`host_bode_advance`），不做"读一次 ST 就往前走一格"
 *     这种带副作用的假硬件 —— 否则 STAT 每读一次都会改变 ndone，判据无法确定性复现。
 *   · 三种错误都能造：`host_bode_fault` = 1(pop) / 2(stall) 在推进时触发；
 *     cfg_err 用"直接写非法寄存器再 arm"这条路造（固件自己的 arm 会先校验 N）。
 *   · `g_host_bode_present = 0` 模拟老位流：72..78 未译码，读全 0、写丢弃 ⇒
 *     固件的回读自证必须报 501。 */
static u32  g_host_bode_present = 1U;
static u32  g_host_bode_cfg;            /* idx72 影子（整字） */
static u32  g_host_bode_f0;             /* idx73 */
static u32  g_host_bode_ratio;          /* idx74 */
static u32  g_host_bode_n;              /* idx75（9 位） */
static u32  g_host_bode_amp = 128U;     /* idx76 */
static u32  g_host_bode_addr;           /* idx78 地址影子 */
static u16  g_host_bode_tbl[256];       /* 256×16 表 */
/* 扫频状态（名字直接对应 RTL 的 busy_r/done_r/...） */
static u32  g_host_bode_busy;
static u32  g_host_bode_done;
static u32  g_host_bode_cfg_err;
static u32  g_host_bode_pop_err;
static u32  g_host_bode_stall_err;
static u32  g_host_bode_ndone;
static u32  g_host_bode_cur;
/* 本次 arm 锁存的配置（RTL 在 arm 那一拍锁存 cfg_n/ratio/settle/f0） */
static u32  g_host_bode_lat_n;
static u32  g_host_bode_arms;           /* arm 写次数（判据：只 arm 一次） */
static u32  g_host_bode_fault;          /* 0 无 / 1 pop_err / 2 stall_err（推进时触发） */

/* 假表的值：k = 0..255 ⇒ 100 + 7k（100..1885，落在 12 位码值域内）。
 * 公式只在这里写一次，测试也调它 —— 判"逐点相等"时两边不会各算一套。 */
static u16 host_bode_vpp_of(u32 k)
{
    return (u16)(100U + (7U * (k & 0xFFU)));
}

static void host_bode_fill_table(void)
{
    u32 k;

    for (k = 0U; k < 256U; k++) { g_host_bode_tbl[k] = host_bode_vpp_of(k); }
}

/* 推进扫频 k 个点（测试显式调用；RTL 里是 settle + CAP + STORE 循环）。
 * 故障注入优先：一旦置了 fault，就在下一点收工并留下原因（已完成点保留、done=0）。 */
static void host_bode_advance(u32 k)
{
    if (g_host_bode_present == 0U) { return; }
    while ((k != 0U) && (g_host_bode_busy != 0U)) {
        if (g_host_bode_fault == 1U) {
            g_host_bode_pop_err = 1U;
            g_host_bode_busy    = 0U;
            g_host_bode_done    = 0U;
            return;
        }
        if (g_host_bode_fault == 2U) {
            g_host_bode_stall_err = 1U;
            g_host_bode_busy      = 0U;
            g_host_bode_done      = 0U;
            return;
        }
        g_host_bode_ndone++;
        g_host_bode_cur = (g_host_bode_ndone < g_host_bode_lat_n)
                          ? g_host_bode_ndone : (g_host_bode_lat_n - 1U);
        if (g_host_bode_ndone >= g_host_bode_lat_n) {
            g_host_bode_ndone = g_host_bode_lat_n;   /* 内部记满；ST 的 8 位段饱和到 255 */
            g_host_bode_busy  = 0U;
            g_host_bode_done  = 1U;
        }
        k--;
    }
}

/* BODE_ST[15:8] = ndone：**8 位、n=256 时饱和到 255**（2026-12-02 RTL 定为不回绕）。
 * 所以 done 之后可能是 255/256 而不是 256/256 —— 判"跑完"只看 done(bit1)+BODE_N，
 * 不拿 ndone 当完成条件。 */
static u32 host_bode_ndone8(void)
{
    return (g_host_bode_ndone > 255U) ? 255U : g_host_bode_ndone;
}

static u32 host_bode_status(void)
{
    if (g_host_bode_present == 0U) { return 0U; }
    return ((g_host_bode_stall_err ? BODE_ST_STALL_ERR : 0U)
          | (g_host_bode_pop_err    ? BODE_ST_POP_ERR    : 0U)
          | (g_host_bode_cfg_err    ? BODE_ST_CFG_ERR    : 0U)
          | (g_host_bode_done       ? BODE_ST_DONE       : 0U)
          | (g_host_bode_busy       ? BODE_ST_BUSY       : 0U)
          | (host_bode_ndone8() << 8)
          | ((g_host_bode_cur   & 0xFFU) << 16));
}

static u32 host_bode_rd(u32 idx)
{
    if (g_host_bode_present == 0U) { return 0U; }
    switch (idx) {
    case IDX_BODE_CFG:   return g_host_bode_cfg;
    case IDX_BODE_F0:    return g_host_bode_f0;
    case IDX_BODE_RATIO: return g_host_bode_ratio;
    case IDX_BODE_N:     return g_host_bode_n & 0x1FFU;
    case IDX_BODE_AMP:   return g_host_bode_amp;
    case IDX_BODE_ST:    return host_bode_status();
    case IDX_BODE_TBL:   return (u32)g_host_bode_tbl[g_host_bode_addr & 0xFFU];
    default:             return 0U;
    }
}

static void host_bode_wr(u32 idx, u32 v)
{
    if (g_host_bode_present == 0U) { return; }   /* 老位流：写被丢弃 */
    switch (idx) {
    case IDX_BODE_CFG:
        g_host_bode_cfg = v;
        /* RTL 优先级：abort 赢 arm（同一次写两位都置 ⇒ 停）。 */
        if ((v & BODE_CFG_ABORT) != 0U) {
            g_host_bode_busy = 0U;
            g_host_bode_done = 0U;
            return;
        }
        if ((v & BODE_CFG_ARM) != 0U) {
            g_host_bode_arms++;
            g_host_bode_done = 0U;               /* 忙时被拒的 arm 也清 done（RTL 同） */
            if (g_host_bode_busy != 0U) { return; }
            if ((g_host_bode_n == 0U) || (g_host_bode_n > 256U)
                || (g_host_bode_ratio == 0U) || (g_host_bode_f0 == 0U)) {
                g_host_bode_cfg_err = 1U;
                g_host_bode_busy    = 0U;
                return;
            }
            g_host_bode_cfg_err   = 0U;
            g_host_bode_pop_err   = 0U;
            g_host_bode_stall_err = 0U;
            g_host_bode_busy      = 1U;
            g_host_bode_ndone     = 0U;
            g_host_bode_cur       = 0U;
            g_host_bode_lat_n     = g_host_bode_n;
            host_bode_fill_table();
        }
        return;
    case IDX_BODE_F0:    g_host_bode_f0    = v; return;
    case IDX_BODE_RATIO: g_host_bode_ratio = v; return;
    case IDX_BODE_N:     g_host_bode_n     = v & 0x1FFU; return;   /* 9 位、不钳位 */
    case IDX_BODE_AMP:   g_host_bode_amp   = v & 0xFFU; return;
    case IDX_BODE_TBL:   g_host_bode_addr  = v & 0xFFU; return;
    default:             return;
    }
}

static inline u32 mmio_rd(u32 idx)
{
    host_note_mmio();
    /* ★ J2-B：PS 专页 idx72..78 = 假 bode_eng（见上面 §3a 的那一段）。 */
    if ((idx >= IDX_BODE_CFG) && (idx <= IDX_BODE_TBL)) { return host_bode_rd(idx); }
    /* v2.3：软核桥的 IROM 窗口。读 idx60 = IROM[addr] 的回读，只有 CPU 停机
     * （HOLD=1）时有效；与 board/rv_bridge.sv 的"运行时读 0"一致。 */
    if (idx == IDX_IROM_W0) {
        return (g_host_hold != 0U) ? g_host_irom[g_host_irom_addr & 0x3FFFU] : 0U;
    }
    if (idx == IDX_IROM_W1) { return g_host_irom_addr; }
    if (idx == IDX_IROM_W3) {
        return (g_host_irom_done ? IROM_ST_DONE : 0U)
             | (g_host_hold ? IROM_ST_HELD : 0U)
             | (g_host_irom_err ? IROM_ST_ERR : 0U);
    }
    /* v2.4：排空把 FIFO 清空以后，采样器"立刻用新配置续上一帧"。触发点就是
     * 取帧路径 arm 之后**第一次读到 level==0 的 ADC_ST**（排空循环的收尾读 /
     * fifo_drain 的等待读都会命中；只补一次，所以短帧仍然按短帧收工）。
     * 返回的仍是回放**之前**的值：排空循环看到的是"空"，紧接着的 fifo_drain
     * 看到的是"满"，两边都不受这次补数影响。 */
    if (idx == IDX_ADC_ST) {
        u32 v = g_mm[IDX_ADC_ST];

        if ((g_host_arm != 0U) && ((v & ADC_ST_LEVEL) == 0U)) {
            /* v3.2：run=0 ⇒ 采样器不写 FIFO，"续帧"永远不来。见 g_host_run
             * 的注释：这条闸门就是自测能复现"STOP 之后 503"的地方。
             * ★ v3.4：分块续 —— 一次只填 FIFO 空位，arm 保持到 src 放完，
             *   所以 frame_grab(2048) 能真拿到 2048 个连续样本。 */
            if (g_host_run != 0U) { host_src_replay_chunk(); }
        }
        return v;
    }
    /* v3.0：CH 1/2 的读回自证 —— 采样器把 DRP 读地址指到哪儿，idx41 就是哪儿的
     * DRP 读值。只有 0x41/0x49 会被改写成配置寄存器内容（正常采集永远不读这两个
     * 地址，所以 MEAS/CAP 看到的东西一个字节都不变）。
     * ★ 真板上"配置地址的 DRP 读"经常被序列器挤掉，所以固件会盯 idx40（转换计数）
     *   等它涨——host 这套假硬件没有"自己在跑"的转换，于是在这里补一个模型：
     *   只要当前 ch0 是配置地址，每次读 idx40 就 +2（等于"读又完成了一次"），
     *   否则保持原值（正常采集路径的行为一个字节都不变）。 */
    if (idx == IDX_ADC_CNT) {
        if ((g_host_ch0 == XADC_DRP_CFG41) || (g_host_ch0 == XADC_DRP_CFG49)) {
            g_mm[IDX_ADC_CNT] += 2U;
        }
        return g_mm[idx & 127U];
    }
    if (idx == IDX_ADC_LAST) {
        if ((g_host_ch0 == XADC_DRP_CFG41) || (g_host_ch0 == XADC_DRP_CFG49)) {
            return g_host_cfg[g_host_ch0 & 0x3FU];
        }
        return g_mm[idx & 127U];
    }
    /* v2.5：idx22 的读回（rec_mmio.sv 的 `6'd22`，core_e1 起）。
     * 语义逐位照 RTL：{duty, offset, amp, div, 1'b0, en, shape} —— bit3 是空洞，
     * 其余位与写侧一一对齐；写没被译码（v1 位流）时读回 0。
     * g_host_awg_rb=0 单独模拟"写译码了但没做读回"的更早位流（探针要靠引脚兜底）。 */
    if (idx == IDX_AWG_CFG) {
        if ((g_host_awg_present == 0U) || (g_host_awg_rb == 0U)) { return 0U; }
        return g_mm[IDX_AWG_CFG] & ~(u32)0x8U;
    }
    /* ★ v3.5（W5A）：idx71 ETS_PHASE 的读回 —— 简单影子（rec_mmio 的 `7'd71`：
     * 写什么读什么，全 32 位原样，不钳位、无动作位）。老位流没有这个号 ⇒
     * g_host_ets_present=0 时读回 0，固件的探针就会判 501（与真板一致）。 */
    if (idx == IDX_ETS_PHASE) {
        return (g_host_ets_present != 0U) ? g_host_ets_phase : 0U;
    }
    /* W7（idx26..33）：假 rv_zip 的读口（语义逐条见 scope_v1.h 的 W7 段）。
     * ★ idx33 返回 g_host_zip_ver：测试把它拨成 0 就等于"老位流没译码这 8 个号"
     *   （真板读未实现 idx 也是 0）—— 固件必须据此报 rvz=none、一个字节都不多读。 */
    if ((idx >= IDX_RV_TAP_ADDR) && (idx <= IDX_RV_ZIP_VER)) {
        g_host_zip_ops++;
        switch (idx) {
        case IDX_RV_TAP_ADDR:
            return g_host_tap_addr;
        case IDX_RV_TAP_DATA:
            /* 组合读：addr 由 idx26 给，无副作用、不弹队 */
            return g_host_tap[g_host_tap_addr & (HOST_ZIP_TAP_N - 1U)] & 0xFFFFU;
        case IDX_RV_RES_ADDR:
            return g_host_res_addr;
        case IDX_RV_RES_DATA:
            return g_host_res_rd;          /* idx28 写操作锁存的那个字 */
        case IDX_RV_RES_LEN:
            return g_host_res_len;
        case IDX_RV_RES_CRC:
            return g_host_res_crc;
        case IDX_RV_RES_ST:
            return (g_host_tap_ready ? RV_RES_ST_TAP_READY : 0U)
                 | (g_host_res_done ? RV_RES_ST_RES_DONE : 0U)
                 | (g_host_res_err ? RV_RES_ST_RES_ERR : 0U)
                 | (g_host_tap_drop ? RV_RES_ST_TAP_DROP : 0U)
                 | ((g_host_pub_cnt & 0xFFU) << RV_RES_ST_PUB_SHIFT)
                 | ((g_host_tap_seq & 0xFFFFU) << RV_RES_ST_SEQ_SHIFT);
        case IDX_RV_ZIP_VER:
            return g_host_zip_ver;
        default:
            break;
        }
    }
    /* ★ v3.11（J1）：假 DP 读口 idx16..20（深包络的软核读口，见 §3a 末尾）。
     * 老位流（g_host_dp_present=0）读回 0 ⇒ 固件必须回 501 not_impl。 */
    if ((idx >= IDX_RV_DP_ADDR) && (idx <= IDX_RV_DP_ID)) {
        if (g_host_dp_present == 0U) { return 0U; }
        if (idx == IDX_RV_DP_DATA) { g_host_dp_valid = 1U; return g_host_dp_data; }
        if ((idx == IDX_RV_DP_ST) || (idx == IDX_RV_DP_CTL)) {
            return (g_host_dp_done    ? RV_DP_ST_DONE    : 0U)
                 | (g_host_dp_valid   ? RV_DP_ST_VALID   : 0U)
                 | (g_host_dp_res_err ? RV_DP_ST_RES_ERR : 0U);
        }
        if (idx == IDX_RV_DP_ID) { return RV_DP_ID_MAGIC; }
        return g_mm[idx & 127U];       /* idx16 的读回 = 影子 */
    }
    /* v3.4（W4）：假 deep_mem 的读口（DEEP_PRE/POST/ADDR 走通用 g_mm 影子） */
    if ((idx >= IDX_DEEP_CTL) && (idx <= IDX_DEEP_ST) && (g_host_deep_present == 0U)) {
        return 0U;                     /* 老位流：未译码的 idx 读回 0 */
    }
    if (idx == IDX_DEEP_CTL) {
        /* ★ v1.15.0：feed 路径的 done 由"arm 之后又转了多少次转换"决定 ——
         * 读口现算，所以 STAT / DEEPWIN / REC 阻塞版三个观察点看到的是同一个
         * 事实（不靠谁先到）。`done_at == 0xFFFFFFFF` = 还在等 force/真触发。 */
        if ((host_deep_feed() != 0U) && (g_host_deep_done == 0U)
            && (g_host_deep_feed_done_at != 0xFFFFFFFFU)
            && ((g_mm[IDX_ADC_CNT] - g_host_deep_feed_cnt)
                >= g_host_deep_feed_done_at)) {
            g_host_deep_done  = 1U;
            g_host_deep_armed = 0U;
            g_host_deep_trig  = (g_host_deep_feed_cnt
                                 + g_host_deep_feed_trig_at) & 0xFFFFU;
        }
        /* ★ v1.3.1：模拟"记录区收满才 done" —— force 之后过了 done_after_ms，
         * 这一次读就该看到 done 了（与真 RTL 的时序差一个读周期，判据不看那么细）。 */
        if ((g_host_deep_done_after_ms != 0U) && (g_host_deep_done == 0U)
            && (elapsed_ms(g_host_deep_force_ms) >= g_host_deep_done_after_ms)) {
            g_host_deep_done = 1U;
            /* ★ v1.15.0：feed 路径这一档的 trig 也要补上（否则 DEEPWIN/STAT 的
             * `trig=`/`rec=` 在"时间夹具"这条路上会读到上一份记录的值）。 */
            if (host_deep_feed() != 0U) {
                g_host_deep_trig = (g_host_deep_feed_cnt
                                    + g_host_deep_feed_trig_at) & 0xFFFFU;
            }
            /* ★ v1.3.2（A1）：触发模式下 done 就是"那个沿来了" ⇒ 同一拍把粘滞的
             * fired 置 1（真 RTL 里是 trigger_unit 干的）。建这个模型只为一件事：
             * 判"CAP t 收尾有没有把 fired 收回" —— 不收回的话，紧接着的 `PRE n`
             * 会立刻放行、不再等触发（force 模式从不置 fired，所以以前没这个问题）。 */
            if (g_host_deep_trigopen != 0U) { g_mm[IDX_TRIG_ST] = 1U; }
        }
        return (g_host_deep_done    ? DEEP_RD_DONE   : 0U)
             | (g_host_deep_armed   ? DEEP_RD_ARMED  : 0U)
             | (g_host_deep_cfg_err ? DEEP_RD_CFGERR : 0U);
    }
    /* ★ v1.4.0（B1）：idx81 RTL_CAPS（只读）。缺省 0 = core_v12（没有 bit3 闸门），
     * 夹具把 g_host_rtl_caps 设成 0x00000D01 就模拟 core_v13。 */
    if (idx == IDX_RTL_CAPS) { return g_host_rtl_caps; }
    /* ★ v1.4.0（B1）：idx79 任务字（PS 回读自己写的那个字）/ idx80 ACK。
     * ★ v1.4.1：ACK **不再是恒 0** —— 装了分派器（img=3 + bit4）时由
     *   host_rv_task_serve() 按真 RTL 的时序置 {busy} → {done}。 */
    if (idx == IDX_RV_TASK) { return g_host_rv_task; }
    if (idx == IDX_RV_ACK)  { return g_host_rv_ack; }
    if (idx == IDX_DEEP_ST) {
        return ((g_host_deep_trig & 0xFFFFU) << 16) | (g_host_deep_depth & 0xFFFFU);
    }
    if (idx == IDX_DEEP_DATA) { return g_host_deep_data; }
    return g_mm[idx & 127U];
}

static inline void mmio_wr(u32 idx, u32 v)
{
    host_note_mmio();
    /* ★ v1.3.2（A1）：假 trigger_unit 的 clear 语义 —— `TRIG_CTL.clear` 把粘滞的
     * fired 清 0（真 RTL：trigger_unit 的 clear 与 fired 是同一条）。
     * 只建模这一条，因为 A1 的判据要用它（"CAP t 收尾必须把 fired 收回"）。 */
    if ((idx == IDX_TRIG_CTL) && ((v & TRIG_CLR) != 0U)) { g_mm[IDX_TRIG_ST] = 0U; }
    /* ★ v1.4.0（B1）：任务字写入只记账（见 g_host_rv_task_writes 的注释）。
     * ★ v1.4.1：装了分派器就**真的跑**（host_rv_task_serve），否则只记账 ——
     *   这一条就是"bit4=0 时固件乱写 idx79"那个判据的观测口。 */
    if (idx == IDX_RV_TASK) {
        g_host_rv_task_writes++;
        g_host_rv_task = v;
        /* ★ v1.16.0：分派器按**整 32 位任务字**去重（sim/gen_rv_dispatch.py 的
         * `beq t0, gp, loop`）：同一字重写 ⇒ 不重跑、不重发 ACK（done 保持上一次
         * 的值）；新 epoch ⇒ 新请求。固件每帧都会换 epoch，所以正常路径次数不变。 */
        if (v != g_host_rv_last_word) {
            g_host_rv_last_word = v;
            host_rv_task_serve(v);
        }
    }
    /* ★ J2-B：PS 专页 idx72..78 = 假 bode_eng（见上面 §3a 的那一段）。 */
    if ((idx >= IDX_BODE_CFG) && (idx <= IDX_BODE_TBL)) { host_bode_wr(idx, v); return; }
    /* ★ A1 判据：g_host_no_w3=1 模拟"老位流没有 idx64 的译码" —— 写被丢弃、
     * 读回保持 0。RATE 必须据此回 501（而不是回 OK）。 */
    if ((g_host_no_w3 != 0U) && (idx == IDX_SAMPLE_PERIOD)) { return; }
    /* v2.3：IROM 窗口（与 rv_bridge 同一套语义：bit0=wr bit1=inc bit2=HOLD，
     * HOLD 只在 bit0=0 的"纯控制写"里更新） */
    if (idx == IDX_IROM_W0) { g_host_irom_wd = v; return; }
    if (idx == IDX_IROM_W1) { g_host_irom_addr = v & 0x3FFFU; return; }
    if (idx == IDX_IROM_W2) {
        if ((v & IROM_CMD_WR) == 0U) {
            if ((v & IROM_CMD_HOLD) != 0U) {
                g_host_hold = 1U;
                g_host_irom_done = 0U;
                g_host_irom_err  = 0U;
            } else {
                g_host_hold = 0U;
                host_rv_serve();            /* 放行 = 软核从复位向量重新跑 */
            }
        } else if (g_host_hold == 0U) {
            g_host_irom_err = 1U;           /* CPU 在跑：拒绝写（安全门） */
        } else {
            g_host_irom[g_host_irom_addr & 0x3FFFU] = g_host_irom_wd;
            g_host_irom_writes++;       /* A.3 判据：见 g_host_irom_writes 的注释 */
            if (((g_host_irom_addr & 0x3FFFU) == (RV_HDR_WORD & 0x3FFFU))
                && ((g_host_irom_wd >> 16) == 0xA55AU)) {
                g_host_irom_loaded = 1U;    /* RVLOAD 写了头字 ⇒ 载入镜像在跑 */
            }
            g_host_irom_done = 1U;
            g_host_irom_err  = 0U;
            if ((v & IROM_CMD_INC) != 0U) {
                g_host_irom_addr = (g_host_irom_addr + 1U) & 0x3FFFU;
            }
        }
        return;
    }
    /* v3.0：XADC DRP 写通道的假硬件。
     *   idx23/24 = 影子（真 RTL 也是 RW 影子，写它们不产生任何 DRP 动作）；
     *   idx25.bit0 = 一次 DRP 写 ⇒ 立刻"完成"：done=1、busy=0，被写的配置寄存器
     *     值进 g_host_cfg ⇒ 随后把 ch0 指过去，idx41 就能读回来。
     *   ★ 与 board/xadc_sampler.sv 的差别只有时序（真板 ~4 拍 + 一个转换周期）。 */
    if (idx == IDX_XADC_CFG_ADDR) {
        g_host_cfg_addr = v & 0x7FU;
        g_mm[idx] = g_host_cfg_addr;
        return;
    }
    if (idx == IDX_XADC_CFG_DATA) {
        g_host_cfg_data = v & 0xFFFFU;
        g_mm[idx] = g_host_cfg_data;
        return;
    }
    if (idx == IDX_XADC_CFG_GO) {
        if ((v & 1U) != 0U) {
            if (g_host_xadc_go_dead != 0U) {
                /* A5 判据：模拟"DRP 写永远收不到 done"（老/坏 DRP 通道） */
                g_mm[IDX_XADC_CFG_GO] = 1U;    /* bit1=0 ⇒ 固件 5 ms 超时 */
                return;
            }
            g_host_cfg[g_host_cfg_addr & 0x3FU] = g_host_cfg_data;
            g_mm[IDX_XADC_CFG_GO] = 0x2U;      /* bit1 = done（busy 已落） */
        }
        return;
    }
    if (idx == IDX_ADC_CH) {
        g_host_ch0 = v & 0x7FU;
        g_mm[idx] = v;                        /* H5：真硬件读恒 0，这里也不回读 */
        return;
    }
    /* W7（idx26..33）：假 rv_zip 的写口。★ 真 RTL 里 PS 与 CPU 写同一个 idx28/30
     * 但语义不同；这里按"谁写"分开建模：
     *   · PS 写 idx28 = 只是设结果区读地址 + 锁存该字（软核的"取走这一帧"由
     *     host_zip_freeze() 在冻结那一拍完成，见它的注释）；
     *   · PS 写 idx30 = 应答（清 res_done / tap_ready / tap_drop）；
     *   · **PS 写 idx32 = 武装 tap（值任意）**，见 §2(2026-12-01)：清 tap_cnt、置
     *     tap_arm ⇒ 之后第 1024 个**被弹出的**样本落盘时冻结（记录点在 POP 分支）；
     *   · idx29/31 的 CPU 写口仍然实现（假 CPU 也可以走寄存器发布，当前不必要），
     *     idx27/33 只读 ⇒ 写忽略（真 RTL 同样丢弃）。 */
    if ((idx >= IDX_RV_TAP_ADDR) && (idx <= IDX_RV_ZIP_VER)) {
        if (idx == IDX_RV_TAP_ADDR) {
            g_host_tap_addr = v & (HOST_ZIP_TAP_N - 1U);
        } else if (idx == IDX_RV_RES_ADDR) {
            g_host_res_addr = v & (HOST_ZIP_TAP_N - 1U);
            g_host_res_rd   = g_host_res[g_host_res_addr];
        } else if (idx == IDX_RV_RES_DATA) {               /* CPU：压进结果区、wptr++ */
            if (g_host_res_wptr < HOST_ZIP_TAP_N) {
                g_host_res[g_host_res_wptr] = v;
                g_host_res_wptr++;
            } else {
                g_host_res_err = 1U;                       /* 越过 1023 ⇒ res_err */
            }
        } else if (idx == IDX_RV_RES_LEN) {
            if (v != 0U) {                                 /* CPU 发布 */
                g_host_res_len  = v & 0xFFFFU;
                g_host_res_done = 1U;
                g_host_res_err  = 0U;
                g_host_pub_cnt++;
            } else {                                       /* PS 应答（规格 §3.2 第一步） */
                g_host_res_done  = 0U;
                g_host_tap_ready = 0U;
                g_host_tap_drop  = 0U;
            }
        } else if (idx == IDX_RV_RES_CRC) {
            g_host_res_crc = v;
        } else if (idx == IDX_RV_RES_ST) {
            /* PS 写 = 武装（规格 §2.1）：值无所谓，只看"写了这个 idx"。
             * 软核只读 idx32 轮询，不写；所以这里不必区分主设备。 */
            g_host_tap_arm = 1U;
            g_host_tap_n   = 0U;
            g_host_tap_arms++;             /* v1.3.0：P0-1 判据的观测口（累加） */
        }
        /* idx27（只读）/ idx33（只读）：写忽略 */
        return;
    }
    /* v3.4（W4）：假 deep_mem 的写口。三个动作位都是**一拍脉冲**（写 1 就动作，
     * 不要求先写 0）—— 与 RTL 一致，也是"第二次采集还能 arm"的前提。 */
    if ((idx >= IDX_DEEP_CTL) && (idx <= IDX_DEEP_ST)) {
        if (g_host_deep_present == 0U) { return; }   /* 老位流：写被丢弃 */
        if (idx == IDX_DEEP_CTL) {
            /* ★ v1.3.2（A1）：bit3 是**电平**寄存器 —— 每次写 idx65 都跟着整字更新，
             * 所以 `DEEP_CTL_ABORT`（只带 bit2）天然把它清 0，不需要额外清逻辑。 */
            g_host_deep_trigopen = ((v & DEEP_CTL_TRIGOPEN) != 0U) ? 1U : 0U;
            if ((v & DEEP_CTL_ARM) != 0U) {
                g_host_deep_depth   = (g_host_deep_pre + g_host_deep_post) & 0x1FFFFU;
                g_host_deep_armed   = 1U;
                g_host_deep_done    = 0U;
                g_host_deep_cfg_err = 0U;
                g_host_deep_trig    = g_mm[IDX_ADC_CNT] & 0xFFFFU;
                /* ★ v1.15.0（feed 路径）：从 arm 起记 idx40，done 由"又转了多少次"
                 * 决定（见读口）。t 模式还要先定"触发点相对 arm 的转换数"：
                 * 夹具缺省 = pre（预热完成后才来沿的理想情况），给小数 = 沿来早了。 */
                if (host_deep_feed() != 0U) {
                    u32 trig = (g_host_deep_feed_trig_fix == 0xFFFFFFFFU)
                             ? g_host_deep_pre : g_host_deep_feed_trig_fix;

                    g_host_deep_feed_cnt     = g_mm[IDX_ADC_CNT];
                    g_host_deep_feed_done_at = 0xFFFFFFFFU;   /* 等 force / 真触发 */
                    g_host_deep_feed_trig_at = 0U;
                    if (g_host_deep_trigopen != 0U) {
                        g_host_deep_feed_trig_at = trig;
                        g_host_deep_feed_done_at = trig + g_host_deep_post;
                    }
                }
                /* ★ 触发模式（闸门已放开）：done 只能等**真沿**来 ⇒ 从 arm 起按
                 * done_after_ms 计时；done_after_ms == 0 就等于"永远不来沿"，
                 * 用来钉"没触发时固件必须到点退出并回 503，而不是干等/自己 force"。
                 * trig_ptr 的假模型 = arm 时的 ADC_CNT + pre（"攒够 pre 个历史之后
                 * 来沿"），只是给回包一个可解释的数，判据不看它。 */
                if (g_host_deep_trigopen != 0U) {
                    g_host_deep_force_ms = g_ms;
                    g_host_deep_trig     = (g_mm[IDX_ADC_CNT] + g_host_deep_pre) & 0xFFFFU;
                }
            }
            if ((v & DEEP_CTL_FORCE) != 0U) {
                /* ★ 观测口：`CAP t` 必须一次都不写 FORCE，`CAP`（force 模式）必须写一次。
                 * 这一条就是"真的在等硬件触发"与"换了层皮还是 force"的分界线。 */
                g_host_deep_force_writes++;
                g_host_deep_force_ms = g_ms;
                if (host_deep_feed() != 0U) {
                    /* feed 路径：force = "现在就是触发点"，之后还要录 post 个样本
                     * 才算收满（真 RTL 收满才置 done）⇒ 这里**不**立刻置 done，
                     * 由读口按 idx40 差分判定。trig 位置 = arm 点（相对偏移 0）。 */
                    g_host_deep_trig         = g_host_deep_feed_cnt & 0xFFFFU;
                    g_host_deep_feed_trig_at = 0U;
                    g_host_deep_feed_done_at = g_host_deep_post;
                } else {
                    g_host_deep_trig     = g_mm[IDX_ADC_CNT] & 0xFFFFU;
                    g_host_deep_armed    = 0U;
                    /* ★ v1.3.1：done 何时来由夹具决定（0 = 立刻置，与以前一致）；
                     * 读数时按 elapsed_ms(force_ms) 到点再置（见 IDX_DEEP_CTL 读口）。 */
                    g_host_deep_done = (g_host_deep_done_after_ms == 0U) ? 1U : 0U;
                }
            }
            if ((v & DEEP_CTL_ABORT) != 0U) {
                g_host_deep_done    = 0U;
                g_host_deep_armed   = 0U;
                g_host_deep_depth   = 0U;
                g_host_deep_cfg_err = 0U;
                g_host_deep_feed_done_at = 0xFFFFFFFFU;
                g_host_deep_feed_trig_at = 0U;
            }
            return;                        /* CTL 写没有"写什么读什么" */
        }
        if (idx == IDX_DEEP_PRE)  { g_host_deep_pre  = v & 0x1FFFFU; }
        if (idx == IDX_DEEP_POST) { g_host_deep_post = v & 0x1FFFFU; }
        if (idx == IDX_DEEP_ADDR) {
            g_host_deep_addr = v & 0x1FFFFU;
            /* 左对齐 16 位（12 位码在 [15:4]），与 fifo_drain()/FMT 1 同一口径 */
            g_host_deep_data = ((g_host_deep_addr * 7U) & 0xFFFU) << SCOPE_ADC_SHIFT;
        }
        g_mm[idx & 127U] = v;
        return;
    }
    /* ★ v3.11（J1）：假 DP 写口 idx16..19（idx20 只读：写忽略）。
     * 写 idx16 = **一拍读**：下一拍 g_host_dp_data 就有值（真 RTL 同语义）；
     * 写 idx19 = done 的置/清（两个动作位都是一拍脉冲，写 1 就动作）。 */
    if ((idx >= IDX_RV_DP_ADDR) && (idx <= IDX_RV_DP_CTL)) {
        if (g_host_dp_present == 0U) { return; }        /* 老位流：写被丢弃 */
        if (idx == IDX_RV_DP_ADDR) {
            g_host_dp_data  = host_dp_word(v & 0x1FFFFU);
            g_host_dp_valid = 1U;
        } else if (idx == IDX_RV_DP_CTL) {
            if ((v & RV_DP_CTL_SET_DONE) != 0U) { g_host_dp_done = 1U; }
            if ((v & RV_DP_CTL_CLR_DONE) != 0U) { g_host_dp_done = 0U; }
        }
        g_mm[idx & 127U] = v;
        return;
    }
    g_mm[idx & 127U] = v;
    if (idx == IDX_ADC_CTL) {
        if ((v & ADC_CTL_CLR_OVF) != 0U) { g_mm[IDX_ADC_ST] &= ~ADC_ST_OVF; }
        if ((v & ADC_CTL_POP) != 0U) {
            g_host_pops++;                     /* v2.4：排空上限判据的观测口 */
            if (host_level() != 0U) {
                u32 popped = g_host_fifo[g_host_rp % HOST_FIFO_DEPTH];

                /* W7（2026-12-01）：RTL 的 tap 录的是**被弹出的样本**（pop_en），
                 * 不跟 FIFO 写入走。所以：
                 *   · 只有武装之后弹出来的才进 tap —— fifo_flush_stale() 丢掉的陈旧
                 *     样本在 rvz_arm() 之前弹出，一个也录不进来；
                 *   · 第 1024 个落盘 = RTL 的冻结那一拍：清 tap_arm（= tap_arm<=0），
                 *     假软核同步跑一趟（编码 + 发布 len/crc/pub_cnt/res_done）。
                 * 队头 = 最早写进去的那个（idx35 窥视的就是它），所以 popped 与
                 * fifo_drain() 收进 g_samp[] 的是同一个 16 位字 —— tap[a] 恒等于
                 * ARM 读到的第 a 个样本，不需要基址/旋转。 */
                if (g_host_tap_arm != 0U) {
                    if (g_host_tap_n < HOST_ZIP_TAP_N) {
                        g_host_tap[g_host_tap_n++] = popped;
                    }
                    if (g_host_tap_n == HOST_ZIP_TAP_N) {
                        g_host_tap_arm = 0U;
                        host_zip_freeze();
                    }
                }
                /* 队头 = 最早写进去的那个。★ v2.0 修正：RTL 的 idx35 是**连续窥视
                 * 队头**，POP 之后队头要前进一格。旧假模型是"先取 fifo[rp] 再 rp++"，
                 * 于是 POP 后 idx35 仍停在刚弹掉的那个样本上 —— 整条 drain 的每个
                 * 样本都**滞后一个**。v1 的判据只看点数/CRC（假波形是直流），
                 * 这个错永远暴露不出来；v2.0 的 MEAS 精确数值判据（min/max/mean）
                 * 当场抓到它（min=100 max=900 mean=499）。 */
                g_host_rp++;
                if (host_level() != 0U) {
                    g_mm[IDX_ADC_DATA] = g_host_fifo[g_host_rp % HOST_FIFO_DEPTH];
                }
            }
        }
        host_st_refresh();
    } else if (idx == IDX_GCTL) {
        /* v3.2：GCTL 的写语义照 RTL（rec_mmio.sv：STOP 优先于 RUN；RESET 单拍、
         * **不动 run**；复位值 run=1）。g_host_run 是假 FIFO"还有没有新样本"的
         * 开关，执行点在 ADC_ST 的读分支（见 §3a 的状态注释）。 */
        if ((v & GCTL_STOP) != 0U) {
            g_host_run = 0U;
        } else if ((v & GCTL_RUN) != 0U) {
            g_host_run = 1U;
        }
        /* GCTL.RESET 单拍：清 FIFO 指针/level/ovf/ADC_CNT，**不动 run**
         * （rec_mmio.sv:315-323 + xadc_sampler.sv:269-277）。 */
        if ((v & GCTL_RESET) != 0U) {
            g_host_rp = g_host_wp;               /* level = 0 */
            g_mm[IDX_ADC_CNT] = 0U;
            g_mm[IDX_ADC_ST]  = 0U;
            host_st_refresh();                   /* 同时把 ADC_LVL 归 0 */
            /* v2.1：块模式（PROD 2）每次都靠 GCTL.RESET 重新武装一块，而真板的
             * 采样器在 RESET 之后会继续转换、把新的一块填满。假模型不会自己跑，
             * 所以测试要打开 g_host_refill 让 RESET 顺手补满 FIFO。 */
            if (g_host_refill != 0U) { host_fifo_fill(1024U); }
        }
    } else if (idx == IDX_AWG_CFG) {
        /* v2.5 假模型：idx22 **只写**（读回见 mmio_rd 的同名分支）。写它只更新
         * awg_en/shape/div/amp/offset 这组影子；**不**碰 idx58 —— 真板上
         * `dac_d` 的写脉冲是 awg_valid（一次转换一拍），见 host_dac_latch()。
         * g_host_awg_present=0 时模拟 v1 位流：idx22 写被丢弃，idx58 高字节
         * 恒 0xFF（H6）。 */
        if (g_host_awg_present != 0U) {
            g_host_awg_en  = ((v & AWG_CFG_EN) != 0U) ? 1U : 0U;
            g_host_awg_amp = (v >> 8) & 0xFFU;
            g_host_awg_off = (v >> 16) & 0xFFU;
            g_host_awg_run = g_host_awg_en
                           | ((g_host_dds_tuning != 0U) ? 1U : 0U);
        }
    } else if (idx == IDX_REC_DDS) {
        /* v2：idx51 非 0 也让 DDS 拥有 DAC（awg_dds 的 run = en | tuning != 0） */
        if (g_host_awg_present != 0U) {
            g_host_dds_tuning = v;
            g_host_awg_run    = g_host_awg_en | ((v != 0U) ? 1U : 0U);
        }
    } else if (idx == IDX_ETS_PHASE) {
        /* v3.5（W5A）：idx71 = DDS 相位偏置影子。**不钳位、不做任何加工** ——
         * 0xFFFF_FFFF 就是 -1 LSB 相位（RTL 靠 32 位自然回绕）。
         * 顺手记两笔给 host 判据用：写次数、以及"哪些相位步真的被走过"
         * （第 k 步 = 值 / step，step 与固件共用 ets_step_for_awg()；256 步必须全到，
         *  少一步就是网格有洞）。
         * ★ v3.8：原来按"高 8 位 = k"取（step 恒 2^24 时才对），现在 step 不是 2 的幂，
         *   必须真做除法；且**只在扫描窗口里**记（`g_host_ets_run`）——否则探针那一次
         *   `写 SCOPE_ETS_STEP` 会被误认成第 4 步。 */
        if (g_host_ets_present != 0U) {
            u32 k = ets_k_of_phase(v);

            g_host_ets_wr++;
            g_host_ets_phase = v;
            /* 只在扫描窗口里记（探针/还原不是相位步）；k 必须是合法步号 */
            if ((g_host_ets_run != 0U) && (k < SCOPE_ETS_PHASES)
                && (g_host_ets_seen[k] == 0U)) {
                g_host_ets_seen[k] = 1U;
                g_host_ets_seen_cnt++;
            }
        }
    }
}

/* 测试驱动：先清空 FIFO，再跑 n 次"转换"（idx40 因此 +n）。
 * ★ 它**不是** POP：POP 只搬读指针，永远不产生样本/计数。
 * v2.4：这一批样本同时成为"当前输入波形"（g_host_src）—— 排空把它们丢掉以后，
 * 采样器续上的就是同一路信号的下一个帧。 */
static void host_fifo_fill(u32 n)
{
    u32 i;

    g_host_rp = g_host_wp;                       /* 清空：level = 0（mem 不清，同 RTL） */
    g_host_src_n = 0U;                           /* 换了一路信号：重新记 */
    g_host_arm   = 0U;
    /* ★ W7（2026-12-01）：这里**不再**碰 tap —— tap 的录制由 PS 写 idx32 武装，
     * 在 POP 分支按"弹出了几个"计数（见 §3a 的模型注释）。灌样本只是 push，
     * 一个 tap 点也不录；旧模型在这里把帧内写指针归零、并靠第 1024 次 push 冻结，
     * 会与真硬件"抓弹出"语义不符（一次 frame_grab 里排空 + 回放能凑两次冻结）。 */
    host_st_refresh();
    for (i = 0U; i < n; i++) { host_adc_convert(); }
}

/* 测试驱动（v2.4）：往假 FIFO 里灌 n 个"旧配置"样本，**不**记进 g_host_src。
 * 这就是真板的陈旧帧：FIFO 写满就停写，改完配置后先读到的还是这一批。 */
static void host_fifo_preload_stale(u32 n, u32 code)
{
    u32 i, quiet = g_host_src_quiet;

    g_host_src_quiet = 1U;
    g_host_rp = g_host_wp;                       /* 只留这一批旧样本 */
    g_host_arm = 0U;
    host_st_refresh();
    for (i = 0U; i < n; i++) { host_fifo_push(code); }
    g_host_src_quiet = quiet;
}

/* 测试驱动（v2.4）：设定"改配置之后采样器会出的新样本"（一帧 n 点，全 code）。 */
static void host_src_fill(u32 code, u32 n)
{
    u32 i;

    if (n > HOST_SRC_MAX) { n = HOST_SRC_MAX; }
    for (i = 0U; i < n; i++) { g_host_src[i] = code & SCOPE_ADC_MASK; }
    g_host_src_n = n;
}

/* 测试驱动（v2.4）：frame_grab() 排空完陈旧样本后调它，告诉假模型"该续帧了"。
 * ★ v3.4：从 g_host_src[0] 重新开始，并按 FIFO 空位分块续（见 host_src_replay_chunk）。
 * ★ v3.5（W5A）：ETS 扫描期间（见上面的 host_ets_begin）这里改按 idx71 的相位
 *   重新生成"当前输入波形" —— 见 host_ets_frame 的注释。 */
static void host_frame_arm(void)
{
    g_host_arm        = 1U;
    g_host_replay_pos = 0U;
    if (g_host_ets_run != 0U) { host_ets_frame(); }
}

static void host_out(char c)
{
    g_tx_bytes++;
    g_tx_bytes_all++;            /* 与真机 uart_putc 同一口径：duty 的分子 */
    if (g_out_len < (u32)(sizeof(g_out) - 1U)) {
        g_out[g_out_len++] = c;
        g_out[g_out_len] = '\0';
    }
    /* 只把可打印字符回显到控制台：二进制包里的 0x00..0xFF 会把日志撕碎 */
    if ((c == '\n') || (c == '\r')
        || (((u8)c >= 0x20U) && ((u8)c < 0x7FU))) {
        (void)putchar(c);
    }
}

static void host_out_reset(void)
{
    g_out_len = 0U;
    g_out[0]  = '\0';
    g_tx_bytes = 0U;
}

/* 假软核：HOLD 被释放时"跑一遍程序"（见上面的状态注释）。
 * 顺序与 sim/gen_rv_prog.py 逐条对应：
 *   1) 发布 magic / featver / RV_WORDS，PLSEQ +1；
 *   2) 若有 {0xF00D,seq} 请求：按 CFG 的 n 读帧缓冲、算十项、与 ARM 特征块比对、
 *      把 {items,mismatch,seq} 写到 idx21，并留下 ACK/MISMATCH/ITEMS 审计字。 */
static void host_rv_serve(void)
{
    u32 hdr, words, ns, seq, i, mism = 0U;
    u32 arm[RV_ITEM_COUNT], rv[RV_ITEM_COUNT];

    g_mm[IDX_RV_MAGIC] = RV_MAGIC;
    /* ★ v1.4.0（B1）：`g_host_rv_img = 3` = 常驻分派器镜像 ⇒ 发布 RV_DISPATCH_FEATVER。
     * 有了它才能测"镜像在、但位流的 bit4=0 ⇒ 必须回 501 而不是等 ACK 超时"
     * —— 那正是 core_v13/v14 的真实状态（邮箱寄存器在、软核够不着）。 */
    g_mm[IDX_FEATVER]  = (g_host_rv_img == 2U) ? RV_DEEP_FEATVER
                       : ((g_host_rv_img == 3U) ? RV_DISPATCH_FEATVER
                       : ((g_host_irom_loaded != 0U) ? RV_FEATVER_LOADED
                                                     : RV_FEATVER_BOOT));
    hdr   = g_host_irom[RV_HDR_WORD & 0x3FFFU];
    words = hdr & 0xFFFFU;
    g_mm[IDX_RV_WORDS] = words;
    g_mm[IDX_PLSEQ]    = g_mm[IDX_PLSEQ] + 1U;
    /* ★ v1.16.0：放行 = 软核从 0x0 重跑 ⇒ 分派器的"上一次认下的任务字"回到 0
     * （sim/gen_rv_dispatch.py 的 `mv gp, x0`）。不变量：同一 32 位字重写不重跑。 */
    g_host_rv_last_word = 0U;

    /* ★ v3.11（J1）：深包络的请求也走"放行 = 把程序跑一遍"这个模型 ——
     * 描述字在 IROM 尾部（16374..16377），ARM 写完才 rv_hold_exit()。 */
    (void)host_deep_serve();

    if ((g_host_irom[RV_REQ_WORD & 0x3FFFU] >> 16) != 0xF00DU) { return; }
    ns = g_host_irom[RV_CFG_WORD & 0x3FFFU] & 0x7FFU;
    if (ns == 0U) { ns = SCOPE_NS_MAX; }
    if (ns > SCOPE_NS_MAX) { ns = SCOPE_NS_MAX; }
    for (i = 0U; i < ns; i++) {
        u32 s = g_host_irom[(RV_FRAME_WORD + i) & 0x3FFFU] & SCOPE_ADC_MASK;

        if ((g_host_rv_bad != 0U) && (i == 0U)) { s = (s ^ 0x155U) & SCOPE_ADC_MASK; }
        g_host_rv_frame[i] = (u16)s;
    }
    feat10(g_host_rv_frame, ns, rv);
    for (i = 0U; i < RV_ITEM_COUNT; i++) {
        arm[i] = g_host_irom[(RV_FEAT_ARM + i) & 0x3FFFU];
        g_host_irom[(RV_FEAT_RV + i) & 0x3FFFU] = rv[i];
        if (arm[i] != rv[i]) { mism++; }
    }
    seq = g_host_irom[RV_REQ_WORD & 0x3FFFU] & 0xFFFFU;
    g_host_irom[RV_MIS_WORD & 0x3FFFU]   = mism;
    g_host_irom[RV_ITEMS_WORD & 0x3FFFU] = RV_ITEM_COUNT;
    g_host_irom[RV_ACK_WORD & 0x3FFFU]   = 0xA55A0000UL | seq;
    g_mm[IDX_RV_RESULT] = (RV_ITEM_COUNT << 24) | (mism << 16) | seq;
}

static void host_early_init(void)
{
    u32 i;

    for (i = 0U; i < ARRAY_LEN(g_mm); i++) { g_mm[i] = 0U; }
    g_mm[IDX_SYS_ID]  = SCOPE_RTL_MAGIC;      /* 52：魔术 */
    g_mm[IDX_SYS_VER] = 0x00010001UL;         /* 53：0.1 / b0 / v1 */
    /* v2.3：假软核上电"已经跑过"：IROM 里固化的是 prog.hex，所以 magic 可见、
     * featver 是固化镜像的值（0x46540000）。RVLOAD 之后由 serve() 改成载入值。 */
    g_mm[IDX_RV_MAGIC] = RV_MAGIC;
    g_mm[IDX_FEATVER]  = RV_FEATVER_BOOT;
    /* v3.0：假 XADC 的"旧单通道位流"初值（core_e4 及更早）：
     *   0x40 = 0x001B（single channel = VAUX11）、0x41 = 0x31A0（SEQ=3 单通道）、
     *   0x49 = 0（VAUX 一路都没使能）。CH 1/2 必须把 0x41/0x49 改成
     *   0x21A0/0x0C04 —— 写错寄存器就一定自证失败，这正是本模型存在的意义。 */
    g_host_cfg[0x00]   = 0x001BU;
    g_host_cfg[0x01]   = XADC_CFG41_SEQ3;
    g_host_cfg[0x09]   = 0x0000U;
    g_host_ch0         = 0x1BU;
    /* J2-B：假 bode_eng 的上电状态 = RTL 复位值（CFG=0x0003E800、AMP=128、其余 0）。 */
    g_host_bode_cfg     = BODE_CFG_DEFAULT;
    g_host_bode_f0      = 0U;
    g_host_bode_ratio   = 0U;
    g_host_bode_n       = 0U;
    g_host_bode_amp     = 128U;
    g_host_bode_addr    = 0U;
    g_host_bode_busy    = 0U;
    g_host_bode_done    = 0U;
    g_host_bode_cfg_err = 0U;
    g_host_bode_pop_err = 0U;
    g_host_bode_stall_err = 0U;
    g_host_bode_ndone   = 0U;
    g_host_bode_cur     = 0U;
    g_host_bode_lat_n   = 0U;
    g_host_bode_arms    = 0U;
    g_host_bode_fault   = 0U;
    host_fifo_fill(1024U);
}
#else
/* --- 3b. 真 MMIO --------------------------------------------------------- */
static inline u32 mmio_rd(u32 idx)
{
    return *(volatile u32 *)(SCOPE_MMIO_BASE + (((u32)idx) << 2));
}

static inline void mmio_wr(u32 idx, u32 v)
{
    *(volatile u32 *)(SCOPE_MMIO_BASE + (((u32)idx) << 2)) = v;
    /* AXI 写是 posted 的：不等它落地就再窥视会又读到同一个队头
     * （rec_capture.h 里踩过的坑）。dsb sy 保证写真的到了 PL。 */
    __asm__ volatile ("dsb sy" ::: "memory");
}

static void host_early_init(void) { }
#endif

/* PS 私有寄存器（SLCR / A9 私有定时器与看门狗）的直接访问 */
#define PS_RD(addr)      (*(volatile u32 *)(addr))
#define PS_WR(addr, val) (*(volatile u32 *)(addr) = (u32)(val))

/* --- 开机脚本窗口（scope_v1.h §4b）：真机读 OCM，host 读上面的假数组 -----
 * 地址一律用**绝对地址**（0x1F000 起），这样同一份 boot_script_run() 两边都跑。
 * host 上越界读返回 0、越界写丢弃：坏脚本只该打印提示，不该把自测搞崩。 */
#ifdef SCOPE_HOST_TEST
static u32 script_rd32(u32 addr)
{
    u32 off = addr - SCOPE_SCRIPT_ADDR;

    if (off >= (u32)sizeof(g_host_script)) { return 0U; }
    return g_host_script[off >> 2];
}

static void script_wr32(u32 addr, u32 val)
{
    u32 off = addr - SCOPE_SCRIPT_ADDR;

    if (off < (u32)sizeof(g_host_script)) { g_host_script[off >> 2] = val; }
}
#else
#define script_rd32(addr)      PS_RD(addr)
#define script_wr32(addr, val) PS_WR((addr), (u32)(val))
#endif

/* SLCR 的读写闸门：真机直接落到 0xF800_xxxx；host 自测换成一张 4 KB 的假表，
 * 这样 pl_reset_release() / pl_clk_ensure() / PLCLK 在没板子的机器上也能跑，
 * 而且能数写次数（幂等性断言）。这些寄存器是 PS 私有的，**不经过 PL 互连**，
 * 所以即使 0x4001_xxxx 挂死也照样读得到 —— 这是 FCLK0 诊断的立足点。 */
#ifdef SCOPE_HOST_TEST
#define SLCR_FAKE_WORDS (0x1000U / 4U)          /* 4 KB，覆盖 0x004..0x900 */
static u32 g_slcr[SLCR_FAKE_WORDS];
static u32 g_slcr_writes;                       /* 写次数（幂等性断言用） */

static u32 slcr_rd(u32 ofst)
{
    return g_slcr[(ofst & 0xFFFU) >> 2];
}

static void slcr_wr(u32 ofst, u32 val)
{
    g_slcr[(ofst & 0xFFFU) >> 2] = val;
    g_slcr_writes++;
}

/* host 上电默认 = 真板实测的 0x3C01（CLKACT=0、DIV0=1、DIV1=60）：
 * 这正是"PL 互连没有时钟"的现场，banner / PLCLK / 守卫都拿它当输入。 */
static void host_slcr_init(void)
{
    u32 i;

    for (i = 0U; i < SLCR_FAKE_WORDS; i++) { g_slcr[i] = 0U; }
    g_slcr_writes = 0U;
    g_slcr[FPGA0_CLK_CTRL_OFST >> 2] = 0x00003C01UL;
}
#else
#define slcr_rd(ofst)      PS_RD(SLCR_BASE + (ofst))
#define slcr_wr(ofst, val) PS_WR(SLCR_BASE + (ofst), (u32)(val))
#endif

/* =============================================================================
 * 4. UART：TX（UART1 不变 + v3.1 镜像到 UART0） + RX 寄存器闸门 + 显式初始化
 *    波特率：**只认宏**（SCOPE_UART_CD=6、SCOPE_UART_BAUDGEN=124、
 *    SCOPE_UART_CLK_HZ=86.4 MHz ⇒ 115200）。旧注释里的"62.5 MHz / BAUDGEN=89"
 *    是 11-22 的旧锚点，与宏的实际值矛盾（docs/决策_PL_UART命令通道.md §3 第 3
 *    条已记过这件事）—— TX 行为以宏为准，一个字节都不动。
 *    ★ v3.1：两条 UART **共用同一路参考时钟**（SLCR 只有一个 UART_CLK_CTRL，
 *      PS7 也只有一组 PCW_UART_PERIPHERAL_*；证据见 scope_v1.h §9a 第 3 条）
 *      ⇒ UART0 用的就是同一对 CD/BAUDGEN，**不另算**。旁证：这次 BD 重新生成的
 *      ps7_init.tcl 里，Vivado 给 UART0 算出来的正是 BAUDDIV=6 / BAUDGEN=0x7C=124。
 * ============================================================================= */
#ifndef SCOPE_HOST_TEST
#define UART_REG(base, ofst) (*(volatile u32 *)((base) + (ofst)))
#endif

/* UART 寄存器读写闸门：真机直接 MMIO；host 自测落到 §3a 的假 UART。
 * ★ v3.1：加了 base 参数 —— 同一个函数服务 UART1(0xE0001000) 与 UART0(0xE0000000)，
 *   两个实例的**寄存器偏移完全相同**（差别只在"门"和"脚"，见 header §9a），
 *   所以这里不需要按端口分叉，只需要把基址传进来。
 * 只有 uart_init()/uart_rx_poll() 走这里，TX 的 uart_putc() 在 host 上仍然
 * 只写 g_out（不碰假 TX FIFO），这样既有 TX 的字节口径，又能测 RX 的寄存器语义。
 * 读口只在 RX 轮询里用 ⇒ SCOPE_UART_RX_ENABLE=0 时整段不编译（避免
 * -Wunused-function；关 RX 的构建里一个 UART 寄存器都不读）。 */
#if SCOPE_UART_RX_ENABLE
static u32 uart_reg_rd(u32 base, u32 ofst)
{
#ifdef SCOPE_HOST_TEST
    u32 p = host_u_idx(base);
    u32 v;

    switch (ofst) {
    case UART_CR_OFST:   return g_host_u[p].cr;
    /* SR 每次现算（不存一份状态）：wr==rd 就是 RXEMPTY，永远不会"忘刷新"。
     * 位号与真机一致：bit0 RXOVR(trigger) bit1 RXEMPTY bit2 RXFULL。 */
    case UART_SR_OFST:   return host_uart_sr_p(p);
    case UART_ISR_OFST:  return g_host_u[p].isr;
    case UART_FIFO_OFST:
        v = 0U;
        if (g_host_u[p].rd != g_host_u[p].wr) {
            v = (u32)g_host_u[p].fifo[g_host_u[p].rd % HOST_UART_FIFO_DEPTH];
            g_host_u[p].rd++;
        }
        return v;
    default:             return 0U;
    }
#else
    return UART_REG(base, ofst);
#endif
}
#endif /* SCOPE_UART_RX_ENABLE */

static void uart_reg_wr(u32 base, u32 ofst, u32 v)
{
#ifdef SCOPE_HOST_TEST
    u32 p = host_u_idx(base);

    switch (ofst) {
    case UART_CR_OFST:  g_host_u[p].cr = v; break;
    case UART_ISR_OFST: g_host_u[p].isr &= ~v; break;   /* W1C：写 1 清 */
    default:            break;                          /* MR/BAUD/FIFO：host 不建模 */
    }
#else
    UART_REG(base, ofst) = v;
#endif
}

/* 往**一个** UART 的 TX FIFO 塞一个字节（等 TXFULL 有上限，外设异常也不挂死）。
 * v3.1 把它从 uart_putc 里拆出来，就是为了"同一字节写两个实例"。
 * ★ 不在这里自增 g_tx_bytes_all：那是 **UART1 链路**的 duty 分子，镜像不能让它翻倍。 */
#ifndef SCOPE_HOST_TEST
static void uart_tx_byte(u32 base, u8 b)
{
    u32 guard = 0U;

    while ((UART_REG(base, UART_SR_OFST) & UART_SR_TXFULL) != 0U) {
        if (++guard > SCOPE_UART_TX_GUARD) { break; }
    }
    UART_REG(base, UART_FIFO_OFST) = (u32)b;
}
#endif

#ifdef SCOPE_HOST_TEST
static void uart_putc(char c) { host_out(c); }
#else
static void uart_putc(char c)
{
    uart_tx_byte(SCOPE_UART1_BASE, (u8)c);   /* 主控制台（COM13）：字节流不变 */
#if SCOPE_UART0_EMIO_ENABLE
    /* v3.1 回包镜像：同一个字节也写进 UART0（J8 那个口）。
     * ★ 只有 g_uart0_ok=1（时钟门确实开了、UART0 已初始化）才敢碰它的寄存器：
     *   门没开时对 0xE000_0000 的访问会挂死（header §9a 第 1 条）。 */
    if ((g_uart0_ok != 0U) && (g_uart0_mirror != 0U)) {
        uart_tx_byte(SCOPE_UART0_BASE, (u8)c);
    }
#endif
    g_tx_bytes_all++;            /* 进了 TX FIFO 才算"链路要发这个字节"（duty 分子） */
}
#endif

static void uart_puts(const char *s)
{
    while (*s != '\0') { uart_putc(*s++); }
}

static void uart_nl(void)
{
    uart_putc('\r');
    uart_putc('\n');
}

static void uart_put_u32(u32 v)
{
    char buf[11];
    int i = 0;

    if (v == 0U) { uart_putc('0'); return; }
    while ((v != 0U) && (i < (int)sizeof(buf))) {
        buf[i++] = (char)('0' + (char)(v % 10U));
        v /= 10U;
    }
    while (i > 0) { uart_putc(buf[--i]); }
}

/* 固定 8 位小写十六进制（0x 前缀）：寄存器值一律用这个格式，方便肉眼对 */
static void uart_put_hex(u32 v)
{
    static const char hx[] = "0123456789abcdef";
    int i;

    uart_puts("0x");
    for (i = 7; i >= 0; i--) { uart_putc(hx[(v >> (unsigned)(i * 4)) & 0xFU]); }
}

/* 配**一个** UART 实例：8N1 + CD/BAUDGEN + 收发使能。两个口用同一套常量
 * （同源同频，见 header §9a 第 3 条）。want_rx=0 时明确关接收（老语义）。 */
static void uart_init_port(u32 base, int want_rx)
{
    /* 两个复位位先脉冲一次（自清）。位号依据见 scope_v1.h §9b（UG585 Table 19-4）。 */
    uart_reg_wr(base, UART_CR_OFST,      UART_CR_RXRST | UART_CR_TXRST);
    uart_reg_wr(base, UART_MR_OFST,      UART_MR_8N1);          /* 8N1，无校验 */
    uart_reg_wr(base, UART_BAUDDIV_OFST, SCOPE_UART_CD);        /* CD（缺省 6） */
    uart_reg_wr(base, UART_BAUDGEN_OFST, SCOPE_UART_BAUDGEN);   /* BAUDGEN：115200⇒124 / 1.6M⇒8 */
    /* 先清掉 BootROM/ps7_init 可能留下的接收错误位（ISR 是 W1C）：urxe/puxe 只统计
     * 本固件打开 RX 之后真正发生的事件，而不是上电前的残值。 */
    uart_reg_wr(base, UART_ISR_OFST, UART_ISR_OVER | UART_ISR_FRAMING);
    if (want_rx != 0) {
        /* ★ 显式开接收（v2.5）：TXEN|RXEN = 0x14。整字写 0x14 天然把 RXDIS(bit3)/
         *   TXDIS(bit5) 清掉 —— "清掉 RXDIS"不需要、也不该再置一位。
         *   旧代码写 0x4（= 只有 RXEN）也能发 TX，是因为 TXDIS=0；那个注释"只开
         *   TXEN"是错的（详见 scope_v1.h §9b）。这里把两位都显式置 1。 */
        uart_reg_wr(base, UART_CR_OFST, UART_CR_TXEN | UART_CR_RXEN);
    } else {
        /* 只发不收：TX 路径与旧代码逐字节等价（TXDIS=0），RX 用 RXDIS 明确关掉。
         * 注意 0x18 ≠ 旧代码的 0x4：0x4 其实是 RXEN —— "关 RX"必须写 RXDIS。 */
        uart_reg_wr(base, UART_CR_OFST, UART_CR_TXEN | UART_CR_RXDIS);
    }
}

/* v3.1：打开 UART0 的**两个门**（然后由 uart0_bringup 初始化）。
 * 顺序**不能**反（header §9a 第 1/2 条）：
 *   ① SLCR unlock；
 *   ② APER_CLK_CTRL(0xF800012C) 的 **bit20**（UART0_CPU_1XCLKACT）= 1
 *      —— 不开这一位，0xE000_0000 的 APB 没有时钟，第一次访问就挂死；
 *   ③ UART_CLK_CTRL(0xF8000154) 的 **bit0**（CLKACT0）= 1
 *      —— 不开这一位，寄存器能读，但没有波特率时钟（发不出、收不到）；
 *   ④ SLCR lock。
 * ★ 写 SLCR 全部是 read-modify-write，**只动自己那一位**：UART1 的 bit21/bit1
 *   原值一个都不改（COM13 是唯一控制台，不能因为加第二个口把它弄坏）。
 * ★ 幂等：重复调用只是把已经为 1 的位再写一遍，不改别的位。
 *   （旁证：这次 BD 重新生成的 ps7_init.tcl 里这两条就是 0x01003 / 0x017C000D，
 *    固件写成同样的值，所以"先 source ps7_init 再跑固件"和"只跑固件"等价。） */
#if SCOPE_UART0_EMIO_ENABLE
static int uart0_clock_enable(void)
{
#ifdef SCOPE_HOST_TEST
    return 1;                    /* host 上没有 SLCR 时钟门这回事 */
#else
    u32 v;

    PS_WR(SLCR_BASE + SLCR_UNLOCK_OFST, SLCR_UNLOCK_KEY);

    v = PS_RD(SLCR_BASE + SLCR_APER_CLK_CTRL_OFST);
    v |= SLCR_APER_UART0_CPU_1X;                       /* bit20：UART0，不是 bit21 */
    PS_WR(SLCR_BASE + SLCR_APER_CLK_CTRL_OFST, v);

    v = PS_RD(SLCR_BASE + UART_CLK_CTRL_OFST);
    v |= UART_CLK_CTRL_CLKACT0;                        /* 0xF8000154 bit0 */
    PS_WR(SLCR_BASE + UART_CLK_CTRL_OFST, v);

    PS_WR(SLCR_BASE + SLCR_LOCK_OFST, SLCR_LOCK_KEY);
    return 1;
#endif
}
#endif /* SCOPE_UART0_EMIO_ENABLE */

static void uart_init(void)
{
#ifndef SCOPE_HOST_TEST
#ifdef SCOPE_UART_FULL_BRINGUP
    /* 只有在 ps7_init **没跑**（MIO/时钟没配）时才需要这一段；照抄
     * sw/ps/uart_beacon.c 的实测值。默认不编进来，免得覆盖掉 ps7_init 的配置。 */
    PS_WR(SLCR_BASE + SLCR_UNLOCK_OFST, SLCR_UNLOCK_KEY);
    PS_WR(0xF800012CUL, (PS_RD(0xF800012CUL) & ~0x01FFCCCDUL) | 0x016C040DUL);
    PS_WR(0xF8000154UL, (PS_RD(0xF8000154UL) & ~0x00003F33UL) | 0x00001002UL);
    PS_WR(0xF80007C0UL, (PS_RD(0xF80007C0UL) & ~0x00003FFFUL) | 0x000016E0UL);
    PS_WR(0xF80007C4UL, (PS_RD(0xF80007C4UL) & ~0x00003FFFUL) | 0x000016E1UL);
    PS_WR(SLCR_BASE + SLCR_LOCK_OFST, SLCR_LOCK_KEY);
#endif
#endif
    /* UART1（MIO48/49，COM13）：**逐字节不变**，唯一的控制台。
     * UART0（EMIO→A16/A17，J8）不在这里开 —— 见 uart0_bringup() 的顺序理由。 */
#if SCOPE_UART_RX_ENABLE
    uart_init_port(SCOPE_UART1_BASE, 1);
#else
    uart_init_port(SCOPE_UART1_BASE, 0);
#endif
}

/* ★ v3.1：UART0（EMIO→A16/A17，J8）单独一个入口，**不塞在 uart_init 里**。
 * 为什么顺序上要晚一步（main 里放在 banner **之后**）：
 *   开 UART0 的时钟门是在改 SLCR，而 UART0 从来没用过（ps7_init 里 bit20=0）。
 *   万一这一位写错/外设没响应，第一次访问 0xE000_0000 会**挂死 CPU** ——
 *   如果放在 banner 之前，现象是"串口一个字都没有"，连"我是谁"都看不到。
 *   放在 banner 之后：COM13 至少已经把 banner 打出来了，故障现场是
 *   "有 banner、然后静默"，一眼区分。
 * 代价（已写进报告）：**banner 不会出现在 J8 那个口上**（那时 UART0 还没开）。
 *   上板验证时从 J8 发一条 `VER`/`STAT` 看回包即可；uart0_bringup() 之后
 *   还会主动往两个口打一行 `# UART0 emio ok ...` 当"TX 方向的活体标记"。 */
#if SCOPE_UART0_EMIO_ENABLE
static void uart0_bringup(void)
{
    /* 先开两个门（APER bit20 + UART_CLK_CTRL bit0），再按同一套 CD/BAUDGEN 配。 */
    g_uart0_ok     = (uart0_clock_enable() != 0) ? 1U : 0U;
    g_uart0_mirror = 1U;                     /* 默认镜像：两个口输出同样的字节 */
    if (g_uart0_ok != 0U) {
#if SCOPE_UART_RX_ENABLE
        uart_init_port(SCOPE_UART0_BASE, 1);
#else
        uart_init_port(SCOPE_UART0_BASE, 0);
#endif
#ifndef SCOPE_HOST_TEST
        /* 活体自检：APER 门开了之后读一次 SR。
         *   正常：bit3 TXEMPTY=1（TX FIFO 空）、其余是 RX 侧状态；
         *   0x00000000 / 0xFFFFFFFF：外设根本没应答（门没开/位号错）⇒
         *   **立刻关掉镜像与轮询**。宁可 J8 那个口不工作，也不能让每个字节都
         *   卡在 TXFULL 的 50,000 次自旋上、把 COM13 的 11 KB/s 拖成 1 KB/s。
         *   ★ 只判这两个"明显没人"的值，不判 TXEMPTY：不同版本 FIFO 的
         *   空标志语义有差异，拿它当硬判据容易误杀。 */
        g_uart0_sr = PS_RD(SCOPE_UART0_BASE + UART_SR_OFST);
        if ((g_uart0_sr == 0U) || (g_uart0_sr == 0xFFFFFFFFUL)) {
            g_uart0_ok     = 0U;
            g_uart0_mirror = 0U;
        }
#endif
    }
}
#endif /* SCOPE_UART0_EMIO_ENABLE */

/* =============================================================================
 * 5. 时基与 1 kHz 节拍
 *    为什么不用 PMCCNTR（性能计数器）：11-22 上实测它**不涨**，害得所有
 *    "等某位清零"的循环永不超时（xil_shim.c 头注释记着这件事）。
 *    这里用 A9 私有 Global Timer（64 位向上计数，CPU/2 = 333.33 MHz），
 *    并保留一条**兜底**：万一 GT 也不涨，就退化成循环计数（精度 ±50% 但能跑）。
 *    1 kHz 节拍只做家务（提示、限速、喂狗），不承担任何硬实时职责 ——
 *    所以它慢一点也不会破坏功能。
 * ============================================================================= */
#define GT_DIV_US (SCOPE_GT_HZ / 1000000UL)     /* 333：一个 µs 多少个 GT 计数 */

static u64 gt_read(void)
{
#ifdef SCOPE_HOST_TEST
    return 0ULL;
#else
    u32 hi, lo, hi2;

    /* 64 位要防"读 lo 的瞬间 lo 溢出到 hi"：hi-lo-hi 双读 */
    do {
        hi  = PS_RD(A9_GT_BASE + A9_GT_CNT_HI_OFST);
        lo  = PS_RD(A9_GT_BASE + A9_GT_CNT_LO_OFST);
        hi2 = PS_RD(A9_GT_BASE + A9_GT_CNT_HI_OFST);
    } while (hi != hi2);
    return ((u64)hi2 << 32) | (u64)lo;
#endif
}

static void tick_init(void)
{
#ifdef SCOPE_HOST_TEST
    g_time_src = 2U;                 /* host 上直接用循环兜底，行为可预期 */
#else
    u64 a, b;
    u32 spin;

    /* 使能 GT 自由计数（不装比较器、不接中断）。ps7_init 一般没管它。 */
    PS_WR(A9_GT_BASE + A9_GT_INC_OFST, 0U);
    PS_WR(A9_GT_BASE + A9_GT_CTRL_OFST, A9_GT_EN);

    a = gt_read();
    for (spin = 0U; spin < 2000U; spin++) { __asm__ volatile ("nop"); }
    b = gt_read();

    g_time_src = (b != a) ? 1U : 2U;
    g_gt_last  = b;
#endif
}

/* 每圈调一次；只在"跨过整毫秒"时才动 g_ms，余数留给下一圈（不丢精度） */
static void tick_poll(void)
{
    u64 now;
    u32 d;

    if (g_time_src == 1U) {
        now = gt_read();
        if (now < g_gt_last) { g_gt_last = now; return; }
        d = (u32)((now - g_gt_last) / (u64)GT_DIV_US);     /* 距上一拍的 µs */
        if (d < SCOPE_US_PER_TICK) { return; }
        g_gt_last = g_gt_last + ((u64)(d / SCOPE_US_PER_TICK) * (u64)SCOPE_US_PER_TICK
                                 * (u64)GT_DIV_US);
        d /= SCOPE_US_PER_TICK;
        g_ms    += d;
        g_ticks += d;
        duty_poll();          /* v2：duty 的 1000 ms 窗口跟着 g_ms 走（见 §10b） */
        return;
    }

    /* 兜底：循环计数。慢得离谱也没关系，家务活而已。 */
    g_loops++;
    if (g_loops >= SCOPE_LOOPS_PER_MS) {
        g_loops = 0U;
        g_ms    += 1U;
        g_ticks += 1U;
        duty_poll();
    }
}

static u32 elapsed_ms(u32 since)
{
    return (g_ms >= since) ? (g_ms - since) : 0U;
}

/* =============================================================================
 * 4b. UART RX：非阻塞轮询 + 拼行 + 复用 scope_exec_line()（v2.5 单口 → v3.1 双口）
 * -----------------------------------------------------------------------------
 * v3.1 起**两个口**共用这一份实现（参数 = 端口号），不复制代码：
 *   URX_PORT_MIO  = UART1 @0xE0001000（MIO48/49，COM13）—— 老字段 urx=/urxe=/urxr=
 *   URX_PORT_EMIO = UART0 @0xE0000000（EMIO→A16/A17，J8/CP2103）—— 新字段 pux=/puxe=/puxr=
 * 两口的行状态各自独立（见 §1.9 的 urx_port_t），所以 A 口半行未拼完时 B 口来
 * 命令不会搅坏 A 口 —— 这是"两口同时来"能**串行化**的基础。
 *
 * 为什么是"轮询"而不是中断：本固件没有装 IRQ 向量（start_ps_sd.S 只处理异常），
 * 给 UART 开中断要动 GIC/向量表，风险远大于收益；115200 下 64 B ≈ 5.6 ms 才
 * 攒满一个 FIFO，主循环的轮询密度远高于它。
 *
 * 每轮每口上限 SCOPE_URX_BUDGET = 64 字节（= RX FIFO 深度）：一次最多清空一个满
 * FIFO。噪声 71 kB/s 时也是"每圈最多 64 B"，TX 回包/出帧始终有确定的机会
 * 插进来（预算论据见 scope_v1.h §9c）。
 *
 * ★ SR 里**没有**"RX FIFO 字节数"字段（UG585 Table 19-10：bit0..4 只有
 *   RXOVR/RXEMPTY/RXFULL/TXEMPTY/TXFULL；本机 Xilinx uartps_v3_17 的
 *   xuartps_hw.h:276-285 也是同一组）。所以"还有多少字节"只能用 RXEMPTY 判：
 *   空就停，非空就读一个，最多 64 个。任务书里"读 SR 的字节数"在这个 IP 上
 *   不成立 —— 这里按证据实现，别再为一个不存在的字段写位号。
 *
 * 行协议与 boot-script 完全一致：\r 或 \n 结束一行，空行忽略，行尾 CR/LF 不
 * 进正文；攒够一行就交给 scope_exec_line() —— 和 JTAG 邮箱、boot-script 是
 * **同一个**解析/分派入口（CMDS[] 仍是 21 条，不新增命令）。
 *
 * 防噪声回包风暴（悬空 RX 的关键工程约束）：串口噪声很少恰好是整行可打印
 * ASCII。行内只要混进一个非打印字节，整行丢弃、**不回复**；超长行（>63 B）
 * 丢弃到行尾并 over++（每行只 +1）。这样 71 kB/s 噪声不会把 TX 淹掉，
 * 只会在 urx/urxe/urxr（或 pux/puxe/puxr）上留下数字。
 * 非法字节本身不单独回 # ERR 400 —— 那会在噪声下变成回包风暴，反而看不到
 * STAT。这是刻意取舍，不是漏实现。**两个口规则完全相同**（超长/脏行各自计数）。
 * ========================================================================== */
#if SCOPE_UART_RX_ENABLE
#ifdef SCOPE_HOST_TEST
/* host 自测可以拨这个位来跑"RX 关"分支（等价于宏=0 编译出来的空函数）。
 * 只作用于 MIO 口（老判据的语义不变）；EMIO 口用 g_host_urx_off_emio。 */
#define URX_GATE_OPEN() ((g_host_urx_off == 0U) ? 1 : 0)
#if SCOPE_UART0_EMIO_ENABLE
static u32 g_host_urx_off_emio;   /* EMIO 口的"RX 关"开关（新判据用） */
#endif
#else
#define URX_GATE_OPEN() 1
#endif

/* 端口号 → 基地址。**唯一**一处把"端口"映射到"实例"的地方。 */
static u32 urx_base(u32 port)
{
    return (port == URX_PORT_EMIO) ? SCOPE_UART0_BASE : SCOPE_UART1_BASE;
}

static void urx_line_reset_p(u32 port)
{
    g_rx[port].len      = 0U;
    g_rx[port].dirty    = 0U;
    g_rx[port].overlong = 0U;
}

static void urx_line_reset(void) { urx_line_reset_p(URX_PORT_MIO); }

/* 行尾：按三种结局收尾，然后复位行状态。
 * 返回 1 = 本行真的交给 scope_exec_line() 执行了（供"一次只执行一条"用）。 */
static int urx_line_end_p(u32 port)
{
    int ran = 0;

    if (g_rx[port].overlong != 0U) {
        g_rx[port].over++;                 /* 超长：整行丢弃，计数一次 */
    } else if (g_rx[port].dirty != 0U) {
        /* 混入非打印字节：噪声行，静默丢弃（理由见上面的块注释）。 */
    } else if (g_rx[port].len != 0U) {
        g_rx[port].line[g_rx[port].len] = '\0';
        (void)scope_exec_line(g_rx[port].line);   /* 与 JTAG/boot-script 同一入口 */
        ran = 1;
    }
    /* len == 0 且不脏 ⇒ 空行：忽略（CRLF 的第二个字节就走这里）。 */
    urx_line_reset_p(port);
    return ran;
}

/* 收一个字节。返回 1 = 这一字节结束了**一条被执行的命令**。 */
static int urx_line_byte_p(u32 port, u8 b)
{
    if ((b == '\r') || (b == '\n')) {
        return urx_line_end_p(port);
    }
    if (g_rx[port].overlong != 0U) { return 0; } /* 已经超长：丢到行尾为止 */

    if ((b >= 0x20U) && (b <= 0x7EU)) {
        if (g_rx[port].len < (SCOPE_LINE_MAX - 1U)) {
            g_rx[port].line[g_rx[port].len] = (char)b;
            g_rx[port].len++;
        } else {
            g_rx[port].overlong = 1U;            /* 超长：不再存，行尾计数 */
        }
        return 0;
    }
    g_rx[port].dirty = 1U;                       /* 控制字符/高位字节：本行作废 */
    return 0;
}

/* urx_rate：最近 1000 ms 的字节/秒。与 duty 的窗口同一套写法（g_ms + elapsed_ms），
 * 窗口到期就"结算并重开"，所以它是"最近一个整秒"而不是"开机平均"。
 * ★ v3.1：两个口各一份窗口（互不干扰，STAT 的两个 rate 字段各读各的）。 */
static void urx_rate_poll_p(u32 port)
{
    urx_port_t *s = &g_rx[port];
    u32 dms, dbytes;

    if (s->rate_on == 0U) {                      /* 开窗口 */
        s->rate_b0 = s->bytes;
        s->rate_t0 = g_ms;
        s->rate_on = 1U;
        return;
    }
    dms = elapsed_ms(s->rate_t0);
    if (dms < SCOPE_URX_RATE_WIN_MS) { return; } /* 窗口没满：保留上一次的值 */

    dbytes = s->bytes - s->rate_b0;              /* u32 减法天然处理回绕 */
    s->rate = (u32)(((u64)dbytes * 1000ULL) / (u64)dms);
    s->rate_b0 = s->bytes;                       /* 重开窗口 */
    s->rate_t0 = g_ms;
}

/* 轮询**一个**口。返回 1 = 这一轮执行了一条命令（调用者据此"一次只跑一条"）。
 * 不阻塞（除非读到一条命令，而命令本身的执行与 JTAG/boot-script 完全同代价）。 */
static int urx_poll_port(u32 port)
{
    u32 base = urx_base(port);
    u32 n = 0U;
    u32 isr;
    int ran = 0;

    /* 错误位先数后清：ISR bit5=OVER（FIFO 满又来字节）bit6=FRAMING（停止位错），
     * 两位都是 W1C。不清的话下一圈会把同一个事件再数一遍；只清数过的两位。
     * ★ 每个口数自己的（urxe= / puxe= 分开报，混在一起就分不清是哪个口坏了）。 */
    isr = uart_reg_rd(base, UART_ISR_OFST) & (UART_ISR_OVER | UART_ISR_FRAMING);
    if (isr != 0U) {
        if ((isr & UART_ISR_OVER) != 0U)    { g_rx[port].err++; }
        if ((isr & UART_ISR_FRAMING) != 0U) { g_rx[port].err++; }
        uart_reg_wr(base, UART_ISR_OFST, isr);
    }

    while (n < SCOPE_URX_BUDGET) {
        if ((uart_reg_rd(base, UART_SR_OFST) & UART_SR_RXEMPTY) != 0U) { break; }
        if (urx_line_byte_p(port, (u8)(uart_reg_rd(base, UART_FIFO_OFST) & 0xFFU)) != 0) {
            ran = 1;                 /* 这一字节结束了一条命令 ⇒ 本轮到此为止 */
        }
        g_rx[port].bytes++;
        n++;
        if (ran != 0) { break; }
    }
    urx_rate_poll_p(port);
    return ran;
}
#endif /* SCOPE_UART_RX_ENABLE */

/* 每圈调一次。两个口的**串行化**就在这里：
 *   ① 单线程主循环 ⇒ 同一时刻只有一个 urx_poll_port 在跑（不会真正重入）；
 *   ② 每口独立的行缓冲 ⇒ 两个口各拼各的行，互不覆盖；
 *   ③ **一次最多执行一条命令**：MIO 口这一轮执行了就直接返回，EMIO 口下一轮再来。
 *      这样"两口同时来命令"是排队执行，不会出现"一条命令执行到一半被另一条打断"
 *      （命令本身会阻塞发帧几百毫秒，打断的代价是帧被撕开）。
 *   ④ 顺序固定：先 MIO（COM13 控制台），再 EMIO（J8）。老行为不变。 */
static void uart_rx_poll(void)
{
#if !SCOPE_UART_RX_ENABLE
    /* 宏=0（编译期）：空函数 —— 一个 UART 寄存器都不读，TX 行为不受影响。 */
    return;
#else
#ifdef SCOPE_HOST_TEST
    if (URX_GATE_OPEN() == 0) { return; }         /* host 专用：模拟 MIO 口 RX 关 */
    if (urx_poll_port(URX_PORT_MIO) != 0) { return; }
#if SCOPE_UART0_EMIO_ENABLE
    if (g_host_urx_off_emio == 0U) { (void)urx_poll_port(URX_PORT_EMIO); }
#endif
#else
    if (urx_poll_port(URX_PORT_MIO) != 0) { return; }
#if SCOPE_UART0_EMIO_ENABLE
    /* ★ 只有 g_uart0_ok=1 才轮询 UART0：门没开时读它会挂死（header §9a 第 1 条）。 */
    if (g_uart0_ok != 0U) { (void)urx_poll_port(URX_PORT_EMIO); }
#endif
#endif
#endif /* SCOPE_UART_RX_ENABLE */
}

/* 忙等 ms 毫秒，只喂节拍（与 PLCLK TICK 同一条路径：GT 在跑就用 GT，host/兜底
 * 用循环计数）。**不碰 MMIO、不喂狗** —— 每次调用都是短等待（AWG 探测 1 ms、
 * BODE 单点 settle ≤51 ms，都 ≪ 2 s 看门狗超时）。BODE 整条命令 ≈9.4 s 的看门狗
 * 由 fn_bode() 的循环体**逐点**喂（见 §11.13），不是这里 —— 本函数永远不喂狗。 */
/* ★ v1.12.0（T5 / SCOPE_NO_BODE）：wait_ms 的唯一用户是 BODE 的每点 settle；
 *   产品构建裁掉 BODE ⇒ 一起不编（否则 -Wunused-function）。测试构建保留。 */
#ifndef SCOPE_NO_BODE
static void wait_ms(u32 ms)
{
    u32 t0 = g_ms;

    while (elapsed_ms(t0) < ms) { tick_poll(); }
}
#endif /* SCOPE_NO_BODE */

/* =============================================================================
 * 5b. 实测采样率 fshw + 实测 fclk（`STAT` 的 `fshw=` / `fclk=` **只能**来自这里）
 * -----------------------------------------------------------------------------
 * 为什么必须实测：以前 `fshw=` 打的是 SCOPE_FS_HW = fclk/312。那是循环论证 ——
 * 拿"理论值"去证明"理论值"，PL 到底有没有按这个速率产样本，它一个字都没说。
 * 真测量只能问硬件：同一个窗口里 idx40(ADC_CNT) 与 idx42(PL_CYCCNT) 各涨多少。
 *   fclk = Δidx42/Δt；fs = Δidx40/Δt；Δidx42/Δidx40 = 每样本拍数（设计 312）。
 *
 * 做法（每条都有上板理由，别简化）：
 *   ① 两次读 idx40 + idx42，间隔 ≥500 ms，用 g_ms 计时；u64 中间量算差值防溢出。
 *   ② 节流：结果缓存，最多每 600 ms 重算一次 —— STAT 只读缓存，零阻塞。
 *   ③ ★ 窗口里**不再抽干 FIFO**（2026-11-29 改）。旧代码必须先抽干，是因为
 *      旧 RTL 把 sample_cnt 的 +1 放在"写进 FIFO"那一拍：FIFO 一满计数就停
 *      （上板症状"adc_cnt 卡在 1024"）。2026-11-29 起的 board/xadc_sampler.sv
 *      把 sample_cnt 挪到了**每次转换**（cap_now）上：与 FIFO 满、RATE_DIV、
 *      RUN 都无关，只有 do_wr 还带 !full 闸门。所以现在**只读 idx40 差分**就能
 *      测到真实转换率，抽干动作纯属多余 —— 而且有害：它把 FIFO 抽空，
 *      `CAP` 随后只能取到几毫秒里新填的点（板上表现是短帧/点数不足）。
 *      不抽干 ⇒ 空闲态 FIFO 保持满（1024 点），`CAP` 拿到的就是完整一帧。
 *      测量期间 FIFO 满不满都不影响 idx40，所以这条对 fshw 没有副作用。
 *   ④ 计数字段不可信（读回 0xFFFFFFFF，或窗口里一点没涨）⇒ fshw=0、fclk=0
 *      且 fsbad=1。宁可报"测不到"，也不拿一个看起来正常的假数糊过去。
 *   ⑤ 出帧（PROD）期间不开窗口：那时写进 FIFO 的速率由 UART 吞吐和取数节奏
 *      决定，测出来不是硬件采样率；沿用上次缓存值即可。
 *   ⑥ 开机先用一个窗口把值填上（fs_meas_prime，约 500 ms 一次），否则上电后
 *      头 500 ms 的 STAT 只能报 fshw=0，PC 侧会以为没起来。
 *   ⑦ ★ v1.0.0（A7）：**一次窗口不算数**。单个窗口的比值判据（④）只能抓
 *      "每样本拍数不对"，抓不到"整体偏慢 5%"：fclk 和 fshw 在同一个窗口里一起
 *      偏，比值照样是 312.00。所以这里再要求：
 *        · **连续两个窗口**的 g_fshw_meas 互差 ≤2% 才置 `g_fs_have=1`
 *          （可信时基；第一条要 fclk 的命令靠它决定要不要等窗口，见 F4）；
 *        · 实测 fclk 与 SCOPE_FCLK_HZ 偏差 >2%（**绝对值**）⇒ fsbad=1
 *          （判据在 fs_meas_bad()；这才是"整体偏慢 5%"能被看见的那一条）。
 *      第三点（③）已经存在：PROD 起止各作废一次窗口（见 fs_meas_poll 的 ⑤
 *      分支与 fn_prod 里的显式清零）。
 * ============================================================================= */

/* idx40 的值能不能当"计数器"用：只排除 AXI 没响应时的哨兵值 0xFFFFFFFF。
 * ★ 不能顺手把 0 也判废：开机头几毫秒 idx40 本来就该是 0（还没写过样本），
 *   判废的话开机首测永远失败、fshw 永远卡在 0 —— 那正是要避免的"假装有结论"。
 *   真正的"恒定不变"（PL 活着但采样没跑）由窗口末端的 cnt == win_cnt 判。 */
static int fs_cnt_ok(u32 c)
{
    return (c != SCOPE_CNT_INVALID) ? 1 : 0;
}

/* 每圈调一次（housekeeping 里）。不阻塞：窗口没满 SCOPE_FS_WIN_MS 就直接返回。 */
static void fs_meas_poll(void)
{
    u32 cnt, cyc, dms;
    u64 dcnt, dcyc;

    /* ⑤ 出帧期间不测：已有窗口就地作废，保留上次的值。
     * ★ A7③：PROD 起止都算"窗口断档" ⇒ 连续性重置（下一窗重新当候选）；
     *   fn_prod 里还有显式的同一次清零，两处是同一条纪律。 */
    if (g_prod != 0U) {
        g_fs_win_on  = 0U;
        g_fs_prev_hw = 0U;
        return;
    }

    /* ② 节流：出过一次结果后 600 ms 内不再开新窗口。
     *    用 g_fs_have 而不是 "g_fs_calc_ms != 0"：开机那一刻 g_ms 就是 0，
     *    拿时间戳当"有没有出过结果"的判据会把开机首测漏掉。
     * ★ A7：可信（g_fs_have=1）之后才节流；还没可信时窗口背靠背跑，
     *   否则"连续两窗 ≤2%"要等两个 600 ms 周期，开机首命令白等。 */
    if ((g_fs_win_on == 0U) && (g_fs_have != 0U)
        && (elapsed_ms(g_fs_calc_ms) < SCOPE_FS_PERIOD_MS)) {
        return;
    }

    if (g_fs_win_on == 0U) {                 /* 开窗口：记起点，窗口满了再读 */
        cnt = mmio_rd(IDX_ADC_CNT);           /* ③ 只读计数，不碰 FIFO */
        g_fs_win_cnt = cnt;
        g_fs_win_cyc = mmio_rd(IDX_PL_CYCCNT);
        g_fs_win_ms  = g_ms;
        g_fs_win_on  = 1U;
        if (fs_cnt_ok(cnt) == 0) {           /* 起点就读不到：立刻判坏，别等窗口 */
            g_fshw_meas  = 0U;
            g_fclk_meas  = 0U;
            g_cyc_per_smp = 0U;
            g_fs_bad     = 1U;
            g_fs_calc_ms = g_ms;
            g_fs_have    = 0U;               /* A7：没测到 ⇒ 时基不可信 */
            g_fs_prev_hw = 0U;
            g_fs_win_on  = 0U;
        }
        return;
    }

    cnt = mmio_rd(IDX_ADC_CNT);              /* ③ 只读计数，FIFO 满着也一样在涨 */
    dms = elapsed_ms(g_fs_win_ms);
    if (dms < SCOPE_FS_WIN_MS) { return; }   /* 窗口还没满 */

    if ((fs_cnt_ok(g_fs_win_cnt) == 0) || (fs_cnt_ok(cnt) == 0)
        || (cnt == g_fs_win_cnt)) {
        g_fshw_meas = 0U;                    /* 恒定 ⇒ 一个样本都没写进去 */
        g_fclk_meas = 0U;
        g_cyc_per_smp = 0U;
        g_fs_bad    = 1U;
        g_fs_have   = 0U;                    /* A7：坏窗口把"可信"清掉 */
        g_fs_prev_hw = 0U;                   /*      连续性也重置 */
    } else {
        /* 32 位计数 ≈10.25 h 会回绕（@116,424 Sa/s；docs 记着），回绕时按 2^32 补一圈 */
        dcnt = (cnt > g_fs_win_cnt)
             ? ((u64)(cnt - g_fs_win_cnt))
             : (((u64)0x100000000ULL - (u64)g_fs_win_cnt) + (u64)cnt);
        g_fshw_meas = (u32)((dcnt * 1000ULL) / (u64)dms);   /* ① u64 防溢出 */
        g_fs_bad    = (g_fshw_meas == 0U) ? 1U : 0U;

        /* ★ 同一个窗口顺手把 fclk 也量了（idx42 = 自由运行 fclk 拍数）。
         *  老位流没有 idx42 ⇒ 读回 0，这里 dcyc 恒 0 ⇒ 走"没有实测时钟"分支，
         *  行为退回 2026-11-29 之前（fclk 用兜底常量、fsbad 比常量）。 */
        cyc = mmio_rd(IDX_PL_CYCCNT);        /* ④ 纯增量读，无副作用 */
        if (cyc > g_fs_win_cyc) {
            dcyc = (u64)(cyc - g_fs_win_cyc);
            g_fclk_meas = (u32)((dcyc * 1000ULL) / (u64)dms);
            /* 每样本拍数 ×100（31200 = 312.00）：这是"fshw == fclk/312"的
             * **比值形式**，与窗口时长/时基误差无关，天生长在同一个窗口里。 */
            g_cyc_per_smp = (u32)((dcyc * 100ULL) / dcnt);
        } else {
            g_fclk_meas   = 0U;
            g_cyc_per_smp = 0U;
        }

        /* ★ A7①：**连续两个窗口**互差 ≤2% 才把时基标成可信。
         * 单个窗口只能证明"比值对"（312.00），证明不了"整体速度对"（时基偏
         * 5% 时 fclk/fshw 一起偏，比值照样 312.00）。两窗独立测量才有一点点
         * 冗余；不一致就把本窗当成新的基准，下一窗重新凑一对。
         * 无效（fshw=0）已在上面清掉，这里只在有效窗口之间比。 */
        if (g_fshw_meas == 0U) {
            g_fs_have    = 0U;
            g_fs_prev_hw = 0U;
        } else {
            if (g_fs_prev_hw != 0U) {
                u64 cur = (u64)g_fshw_meas;
                u64 prv = (u64)g_fs_prev_hw;
                u64 d   = (cur > prv) ? (cur - prv) : (prv - cur);

                g_fs_have = ((d * 100ULL) <= (prv * 2ULL)) ? 1U : 0U;
            } else {
                g_fs_have = 0U;              /* 第一窗：只当候选 */
            }
            g_fs_prev_hw = g_fshw_meas;
        }
    }
    g_fs_calc_ms = g_ms;
    g_fs_win_on  = 0U;
}

/* 1 = fshw 不可信 ⇒ STAT 追加 `fsbad=1`。
 * 判据三条：
 *   ⓪ ★ v1.0.0（A7②）：**实测 fclk 与 SCOPE_FCLK_HZ 偏差 >2%（绝对值）⇒ fsbad=1**。
 *      这是"整体偏慢 5%"唯一能被抓到的地方：fclk 与 fshw 在同一个窗口里一起偏，
 *      下面的比值判据 ①/② 照样通过（312.00 拍/样本），只有拿实测 fclk 去比
 *      **名义常量**才看得出来。老位流没有 idx42 ⇒ g_fclk_meas=0 ⇒ 这条自动跳过。
 *   ① 有新位流（idx42 读得到、窗口里涨了）⇒ 比**每转换拍数** dcyc/dcnt 与 312。
 *      这是 "fshw == fclk/312" 的比值形式：两个计数**同一个窗口**里采的，
 *      时基偏 5% 也一起偏，比值不受影响 —— 它只回答"ADC 到底按不按 312 拍转"。
 *   ② 老位流没有 idx42 ⇒ 退回绝对比较：fshw vs fclk/312，fclk 用兜底常量。
 * ★ **不许把 rate 乘进判据**（2026-11-29 上板后改）：idx40 数的是**转换次数**，
 *   RATE_DIV 的抽点发生在"转换 → 入 FIFO"之间，只改每帧收几个样本，**不改转换率**。
 *   所以 `fshw` 永远应该等于 `fclk/312`，与 rate 无关；把 rate 乘进去会在 rate>1
 *   时报一个 100% 的假偏差（上板 RATE 2 就会看到 fsbad=1，其实一切正常）。
 *   真正随 rate 变的是 `STAT fs=`（抽取后的**有效**采样率 = fclk/period/rate），
 *   两者本来就该不同，这不是异常。 */
static int fs_meas_bad(void)
{
    u32 th;
    u64 diff;

    if ((g_fs_bad != 0U) || (g_fshw_meas == 0U)) { return 1; }

    /* ⓪ A7②：整体时基跑偏（绝对口径）。 */
    if (g_fclk_meas != 0U) {
        u32 nom = (u32)SCOPE_FCLK_HZ;
        u64 d   = (g_fclk_meas > nom) ? (u64)(g_fclk_meas - nom)
                                      : (u64)(nom - g_fclk_meas);

        if ((d * 100ULL) > ((u64)nom * 2ULL)) { return 1; }
    }

    if ((g_fclk_meas != 0U) && (g_cyc_per_smp != 0U)) {
        /* v3.4（W3）：每样本拍数的**期望值**跟着 idx64 走（31200 / 10400）。
         * 判据形状不变：比值形式，与窗口/时基误差无关。 */
        u32 per  = (g_period != 0U) ? g_period : SCOPE_PERIOD_DEF;
        u32 want = (u32)(per * 100ULL);
        u64 d = (g_cyc_per_smp > want) ? (u64)(g_cyc_per_smp - want)
                                       : (u64)(want - g_cyc_per_smp);
        return ((d * 100ULL) > ((u64)want * (u64)SCOPE_FS_TOL_PCT)) ? 1 : 0;
    }

    /* 老位流：没有 idx42，只能比绝对速率（同样不乘 rate，理由同上） */
    th = (u32)((g_period != 0U) ? (SCOPE_FCLK_HZ / g_period) : SCOPE_FS_HW);
    if (th == 0U) { return 1; }
    diff = (u64)((g_fshw_meas > th) ? (g_fshw_meas - th) : (th - g_fshw_meas));
    return ((diff * 100ULL) > ((u64)th * (u64)SCOPE_FS_TOL_PCT)) ? 1 : 0;
}

/* 开机先把 fshw 测出来（A7 起要**两个**窗口：约 2×SCOPE_FS_WIN_MS）。
 * ★ 2026-11-29 加"等转换先动起来"：上电头 ~20 ms 里 idx40 还不动（PL 刚配好、
 *   XADC 刚使能），窗口要是从那一刻开，死区会被算进分母 —— 上板实测把
 *   116,424 Sa/s 量成 105,350（低 10%），fsbad 跟着误报。
 *   所以先等 idx40 涨（上限 200 ms），再开窗口。硬件不可信就立刻返回，
 *   绝不为坏硬件卡住开机 —— 判坏的条件都在 fs_meas_poll 里，这里是纯等待。
 * ★ v1.0.0（A7①）：**单个窗口不置 g_fs_have**（它只是候选）。这里循环到
 *   "连续两窗互差 ≤2%"（= g_fs_have）或者预算用完；预算 = 3 个窗口，
 *   坏硬件最坏多等 ~1.5 s，仍然有界，不会卡死开机。 */
static void fs_meas_prime(void)
{
    u32 t0 = g_ms;
    u32 c0;

    c0 = mmio_rd(IDX_ADC_CNT);
    while ((mmio_rd(IDX_ADC_CNT) == c0) && (elapsed_ms(t0) < 200U)) {
        tick_poll();
    }

    t0 = g_ms;
    while ((g_fs_have == 0U) && (elapsed_ms(t0) < (SCOPE_FS_WIN_MS * 3U))) {
        fs_meas_poll();
        tick_poll();
    }
}

/* ★ F4（v1.0.0）：第一条**需要 fclk**的命令（AWG/MEAS/FFT/BODE/RATE）先保证时基。
 * 背景：banner 提前到 fs_meas_prime() 之前，`VER` 之后立刻敲 `AWG 1000` 时，
 * 若一次测量都还没完成，awg_fs_conv()/frame_fs_hz() 会拿 SCOPE_FCLK_HZ 常量
 * 顶上去 —— 数值不是不能用（兜底常量就是为这个留的），但**用户看不出来**。
 *
 * 规则（与任务书 F4 一致，且刻意保持"不阻塞命令行"）：
 *   · 返回 0 = 现在就可以用 fclk（可信 / 已有任何一次实测值 / 等到了窗口）；
 *   · 返回 1 = 连一个实测值都拿不到，调用者按兜底常量算，并在回包里带
 *     `fs=fallback`；同时置 fsbad=1（STAT 会如实说"时基不可信"）。
 * 只等 **200 ms**：一个窗口要 SCOPE_FS_WIN_MS(≥500)，所以在"还没有任何缓存"
 * 的空窗期它必然超时 —— 这是有意的：命令不能被 500 ms 的测量卡住。
 * 反过来，若已经有单窗口的实测值（g_fs_have 还没到 1），直接用它，**不**
 * 为了凑"可信"再等一个窗口（那会让 RATE/PROD 这类交互命令变慢）。 */
static int fs_ensure(void)
{
    u32 t0;

    if ((g_fs_have != 0U) || (g_fshw_meas != 0U) || (g_fclk_meas != 0U)) {
        return 0;
    }
    fs_meas_poll();
    t0 = g_ms;
    while ((g_fs_have == 0U) && (g_fshw_meas == 0U) && (g_fclk_meas == 0U)
           && (elapsed_ms(t0) < 200U)) {
        tick_poll();
        fs_meas_poll();
    }
    if ((g_fshw_meas != 0U) || (g_fclk_meas != 0U)) { return 0; }
    g_fs_bad = 1U;                  /* 兜底常量 + fsbad：不假装测到了 */
    return 1;
}

/* =============================================================================
 * 6. 看门狗（Cortex-A9 私有看门狗，复位模式）
 *    ★ 为什么默认"自己看情况武装"而不是上电就开：
 *      如果时基坏掉（GT 不涨、兜底也不准），一上电就开的看门狗会把板子打进
 *      **复位循环** —— 台架调试最怕这个：串口只看到反复重启，什么都查不了。
 *      所以策略是：节拍连续健康 ≥3 s 之后才武装；武装后主循环每圈喂一次。
 *      真卡死（AXI 挂住、死循环）时 2 s 后复位，机器自己回来。
 *    ★ 超时值 = 2 s × 333.33 MHz ≈ 6.67e8，放得进 u32。
 *    ★ 想彻底关掉：-DSCOPE_WDT_EN=0。
 * ============================================================================= */
#define SCOPE_WDT_LOAD  666666666UL    /* 2 s @ CPU/2 = 333.33 MHz */
#define SCOPE_WDT_ARM_MS 3000U         /* 节拍健康 3 s 后才武装 */

static void wdt_feed(void)
{
#ifndef SCOPE_HOST_TEST
    /* 写 LOAD 寄存器 = 重新装载并重启倒计数（这就是"喂狗"） */
    PS_WR(A9_WDT_BASE + A9_WDT_LOAD_OFST, SCOPE_WDT_LOAD);
#else
    /* ★ v1.3.1：host 上把"喂狗"变成可观测计数（判据见 J1 段的 ⑨ ③） */
    g_host_wdt_feeds++;
#endif
}

static void wdt_arm_if_healthy(void)
{
#if SCOPE_WDT_EN
    if (g_wdt_armed != 0U) { return; }
    if (g_ms < SCOPE_WDT_ARM_MS) { return; }      /* 还没证明节拍是活的 */
#ifndef SCOPE_HOST_TEST
    wdt_feed();
    /* bit0 = 使能，bit1 = 复位模式（不是中断模式）。
     * 注：若该位在硅片上的语义是中断而非复位，最坏结果是"狗不咬人"，
     * 不会有额外破坏 —— 这是有意选的失败方向。 */
    PS_WR(A9_WDT_BASE + A9_WDT_CTRL_OFST, A9_WDT_CTRL_EN | A9_WDT_CTRL_RST);
#endif
    g_wdt_armed = 1U;
#endif
}

/* =============================================================================
 * 7. PL 上电 + 开机标志（H8）
 * ============================================================================= */
static void slcr_unlock(void)
{
    slcr_wr(SLCR_UNLOCK_OFST, SLCR_UNLOCK_KEY);
}

static void slcr_lock(void)
{
    slcr_wr(SLCR_LOCK_OFST, SLCR_LOCK_KEY);
}

/* 返回 0 = 成功；读回的 lvl/rst/fclk 由调用者通过 out 取（可为 NULL）
 * ★ 这里**不碰 FCLK0**（只读）：分频/源仍由 BD + ps7_init 决定。若 CLKACT=0，
 *   由后面的 pl_clk_ensure() 单独决定要不要应急打开。 */
static int pl_reset_release(u32 *out_lvl, u32 *out_rst, u32 *out_clk)
{
    u32 lvl, rst, clk;

    slcr_unlock();
    /* ① PS→PL 电平位移器全开。不开的话 PS 的 AXI 信号根本到不了 PL，
     *    表现是"读 MMIO 全 0 / 数据中止"，而 RTL 一点错都没有。 */
    slcr_wr(LVL_SHFTR_EN_OFST, 0xFU);
    /* ② 释放 PL 各 FCLK 域复位。写 0 = 全部解复位。 */
    slcr_wr(FPGA_RST_CTRL_OFST, 0x0U);
    slcr_lock();

    /* ③ 只**读** FCLK0 原始值做自检；写不写由 pl_clk_ensure() 决定。 */
    lvl = slcr_rd(LVL_SHFTR_EN_OFST);
    rst = slcr_rd(FPGA_RST_CTRL_OFST);
    clk = slcr_rd(FPGA0_CLK_CTRL_OFST);

    if (out_lvl != NULL) { *out_lvl = lvl; }
    if (out_rst != NULL) { *out_rst = rst; }
    if (out_clk != NULL) { *out_clk = clk; }
    return ((lvl & 0xFU) == 0xFU) ? 0 : -1;
}

/* FCLK0 字段解析（0xF8000140）。raw 值在 banner / PLCLK 里都按这个口径打印。 */
static u32 fclk_div0(u32 c) { return c & FPGA0_DIV0_MASK; }
static u32 fclk_div1(u32 c) { return (c & FPGA0_DIV1_MASK) >> FPGA0_DIV1_SHIFT; }
static u32 fclk_sel(u32 c)  { return (c & FPGA0_SRCSEL_MASK) >> FPGA0_SRCSEL_SHIFT; }
static u32 fclk_act(u32 c)  { return ((c & FPGA0_CLKACT) != 0U) ? 1U : 0U; }

/* 默认开：真板上 PS 对 0x4001_xxxx 的**第一次**读写永不返回（不是 data abort）。
 * 第一嫌疑就是 FCLK0 没开 —— CLKACT=0 时 PL 侧互连没有时钟，AXI 事务不会
 * 报错，只会永远等下去。而 pl_reset_release() 按设计不动 FCLK0，所以这里补
 * 一道有守卫的应急使能：只在"CLKACT=0 或除数为 0"时写，原本合法就一个字节
 * 都不写。想彻底关掉：-DSCOPE_AUTO_FCLK=0。 */
#ifndef SCOPE_AUTO_FCLK
#define SCOPE_AUTO_FCLK 1
#endif

#if SCOPE_AUTO_FCLK
/* 应急值：CLKACT=1、DIVISOR0=33、DIVISOR1=1、SRCSEL=0（IO PLL）。
 * IO PLL = 1000 MHz ⇒ 1000/(33*1) ≈ 30.30 MHz；= 1200 MHz ⇒ ≈ 36.36 MHz。
 * 两者都在 AXI 与设计约束范围内，够让 MMIO 返回、让 banner/诊断落地。
 * ★ 这只是**应急使能**，不是最终频率策略：正式频率仍由 BD/ps7_init 决定
 *   （真板实测 = 36,324,338 Hz；`SCOPE_FCLK_HZ` 的 36,111,110 只是老位流的
 *   兜底常量，见 scope_v1.h §3），本函数只在原本没开时兜底。
 * ★ 数值说明：任务书写的是 0x0100_0021，但按 UG585 位域解出来是
 *   DIVISOR1=0（bit8 没置），与同一句要求的 DIVISOR1=1 自相矛盾，而且会让
 *   "除数为 0 就修"的守卫每次调用都重写（破坏幂等）。这里取与文字描述一致
 *   的 0x0100_0121：div0=33、div1=1、sel=0、clkact=1。 */
#define FCLK0_EMERG_VALUE 0x01000121UL

/* 返回 1 = 这次真的动过；0 = 原本就合法（幂等，第二次不会重复写）。
 * *out_clk 总是存**回读**值（不是写进去的常量）。 */
static int pl_clk_ensure(u32 *out_clk)
{
    u32 clk = slcr_rd(FPGA0_CLK_CTRL_OFST);
    int touched = 0;

    if ((fclk_div0(clk) == 0U) || (fclk_div1(clk) == 0U) || (fclk_act(clk) == 0U)) {
        slcr_unlock();
        slcr_wr(FPGA0_CLK_CTRL_OFST, FCLK0_EMERG_VALUE);
        slcr_lock();
        touched = 1;
    }
    clk = slcr_rd(FPGA0_CLK_CTRL_OFST);
    if (out_clk != NULL) { *out_clk = clk; }
    return touched;
}
#endif /* SCOPE_AUTO_FCLK */

/* 开机标志：0x1FFF0 的 8 字节。
 *   [0] = magic|flags（flags: bit0 热重入 bit1 上次异常 bit2 上次看门狗复位）
 *   [4] = payload（上次异常的 PC / 最后一条命令的返回码）
 * 读一次就清掉（H8：一次性），返回值放进 g_bootrec。 */
static u32 bootrec_read_clear(void)
{
    u32 v = 0U;

#ifndef SCOPE_HOST_TEST
    v = PS_RD(SCOPE_BOOTREC_ADDR);
    PS_WR(SCOPE_BOOTREC_ADDR, 0x0U);
    PS_WR(SCOPE_BOOTREC_ADDR + 4U, 0x0U);
#endif
    /* bit8 是我自己加的"标志有效"位，只在本进程里有意义（不写回 OCM） */
    g_bootrec = ((v & SCOPE_BOOTREC_MASK) == SCOPE_BOOTREC_MAGIC) ? (v | 0x100U) : 0U;
    return g_bootrec;
}

static void bootrec_write(u32 flags, u32 payload)
{
#ifndef SCOPE_HOST_TEST
    PS_WR(SCOPE_BOOTREC_ADDR, SCOPE_BOOTREC_MAGIC | (flags & 0xFFU));
    PS_WR(SCOPE_BOOTREC_ADDR + 4U, payload);
#else
    (void)flags;
    (void)payload;
#endif
}

/* =============================================================================
 * 8. JTAG 邮箱读取 + 一行命令的解析
 * ============================================================================= */
int scope_poll_cmd(void)
{
    u32 len, i;

    if (g_jtag_req == 0U) { return 1; }          /* 邮箱空 */

    /* 先清 req 再取内容：JTAG 端可能在下一瞬间就投递下一条 */
    g_jtag_req = 0U;
    len = g_jtag_len;
    if (len > (SCOPE_LINE_MAX - 1U)) { len = SCOPE_LINE_MAX - 1U; }
    for (i = 0U; i < len; i++) { g_cmdline[i] = (char)g_jtag_line[i]; }
    g_cmdline[len] = '\0';
    g_jtag_len = 0U;

    (void)scope_exec_line(g_cmdline);
    return 0;
}

/* 切词：就地打断成 NUL 结尾的 token，返回个数（含命令名） */
static int line_tokenize(char *line)
{
    int n = 0;
    char *p = line;

    for (;;) {
        while ((*p == ' ') || (*p == '\t')) { p++; }
        if ((*p == '\0') || (*p == '\r') || (*p == '\n')) { break; }
        if (n >= (SCOPE_ARG_MAX + 1)) { break; }
        g_argv[n++] = p;
        while ((*p != '\0') && (*p != ' ') && (*p != '\t')
               && (*p != '\r') && (*p != '\n')) { p++; }
        if (*p != '\0') { *p++ = '\0'; }
    }
    g_argv[n] = NULL;
    return n;
}

static char up_char(char c)
{
    return ((c >= 'a') && (c <= 'z')) ? (char)(c - 'a' + 'A') : c;
}

/* =============================================================================
 * 9. CRC16 / CCITT-FALSE 与帧发送
 *    包格式（SPEC §4）：A5 5A | ver(1) | seq(4 LE) | ns(2 LE) | ch(1) |
 *                       flags(1) | payload(ns*2 LE) | crc16(2 LE)
 *    CRC 覆盖 **ver..payload 末尾**（同步头不进 CRC）。
 * ============================================================================= */
static u16 crc16_update(u16 crc, u8 b)
{
    int i;

    crc = (u16)(crc ^ ((u16)b << 8));
    for (i = 0; i < 8; i++) {
        if ((crc & 0x8000U) != 0U) { crc = (u16)((crc << 1) ^ SCOPE_CRC_POLY); }
        else                       { crc = (u16)(crc << 1); }
    }
    return crc;
}

/* 发一个字节，同时（可选）喂 CRC。header 的同步头不喂。 */
static void tx_byte(u8 b)
{
    uart_putc((char)b);
}

static void tx_byte_crc(u8 b)
{
    g_crc = crc16_update(g_crc, b);
    uart_putc((char)b);
}

static void tx_u16(u16 v)
{
    tx_byte_crc((u8)(v & 0xFFU));
    tx_byte_crc((u8)((v >> 8) & 0xFFU));
}

static void tx_u32(u32 v)
{
    tx_byte_crc((u8)(v & 0xFFU));
    tx_byte_crc((u8)((v >> 8) & 0xFFU));
    tx_byte_crc((u8)((v >> 16) & 0xFFU));
    tx_byte_crc((u8)((v >> 24) & 0xFFU));
}

/* 二进制包头。ns 字段 = payload 的 u16 元素数（包络时 = 对数，见头文件） */
static void bin_begin_for(u32 ns_field, u8 flags, u32 seq, u32 ch)
{
    g_crc = SCOPE_CRC_INIT;
    tx_byte((u8)SCOPE_SYNC0);          /* 同步头不进 CRC */
    tx_byte((u8)SCOPE_SYNC1);
    tx_byte_crc((u8)SCOPE_PROTO_VER);
    tx_u32(seq);
    tx_u16((u16)ns_field);
    tx_byte_crc((u8)ch);
    tx_byte_crc(flags);
}

static void bin_begin(u32 ns_field, u8 flags)
{
    bin_begin_for(ns_field, flags, g_seq, g_ch);
}

static void bin_end(void)
{
    tx_byte((u8)(g_crc & 0xFFU));      /* CRC 自身按小端原样发，不参与计算 */
    tx_byte((u8)((g_crc >> 8) & 0xFFU));
}

/* 原始样本帧（ns 个 12 位值，u16 小端） */
static void frame_bin_samples(u32 n, u8 flags)
{
    u32 i;

    bin_begin(n, flags);
    for (i = 0U; i < n; i++) { tx_u16(g_samp[i]); }
    bin_end();
    g_samples += n;
    g_frames++;
}

/* 包络帧：ns 字段 = 2×对数 = 256 个 u16（payload 512 字节，256 个 LE16，
 * 交错 min,max）。为什么是 128 对而不是 256 对，见 scope_v1.h §6 的取舍说明。 */
static void frame_bin_env(u32 pairs, u8 flags)
{
    u32 i, nvals = pairs * 2U;

    bin_begin(nvals, flags);
    for (i = 0U; i < nvals; i++) { tx_u16(g_env[i]); }
    bin_end();
    g_samples += nvals;
    g_frames++;
}

/* CSV 档（SPEC §4）：`CAP <seq> <n> v0,v1,...,v{n-1}\n`
 * 注意：这一档**不**带 "# " 前缀（§4 就是这么定的），值域 0..4095。 */
static void frame_csv_samples(u32 n)
{
    u32 i;

    uart_puts("CAP ");
    uart_put_u32(g_seq);
    uart_putc(' ');
    uart_put_u32(n);
    uart_putc(' ');
    for (i = 0U; i < n; i++) {
        if (i != 0U) { uart_putc(','); }
        uart_put_u32((u32)g_samp[i]);
    }
    uart_nl();
    g_samples += n;
    g_frames++;
}

static void frame_csv_env(u32 pairs)
{
    u32 i, nvals = pairs * 2U;

    uart_puts("CAP ");
    uart_put_u32(g_seq);
    uart_putc(' ');
    uart_put_u32(nvals);
    uart_putc(' ');
    for (i = 0U; i < nvals; i++) {
        if (i != 0U) { uart_putc(','); }
        uart_put_u32((u32)g_env[i]);
    }
    uart_nl();
    g_samples += nvals;
    g_frames++;
}

/* =============================================================================
 * 10. 采样：FIFO 排空 + 包络
 * ============================================================================= */
/* ---- v2.1 块门控：**所有** idx38 写都走这里，带上当前的 blk 电平 ----------
 * 为什么每一笔 ADC_CTL 写都要带 bit3：rec_mmio 对 idx38 的译码是
 *   `blk_r <= wdata[3]`（**无条件**，与 bit2/en 的特判无关），所以写 0x3
 *   （en|clr_ovf）或 0x4（POP）都会顺手把 blk 清 0。块模式下取一帧要 POP
 *   ns 次（最多 1024 次），不带这个位等于"第一个样本就把块门控关了"。
 * 反过来，非块模式（g_blk=0）时这个函数与原写法逐字节一致（0x3 / 0x4）。 */
static u32 adc_ctl_word(u32 base)
{
    return base | ((g_blk != 0U) ? ADC_CTL_BLK(1) : 0U);
}

static void adc_prepare(void)
{
    /* H3：0x3 = en=1 + clr_ovf=1，**绝不是 0x2**（0x2 会顺手关掉 ADC）。
     * 块门控 v1 固定 0；要门控就用 ADC_CTL_EN_CLR | ADC_CTL_BLK(b)。
     * ★ 这里**只**动 ADC_CTL：本函数每帧都调（frame_send），要是顺手写
     *   GCTL.RESET，等于每帧先把 FIFO 清空再去取 —— CAP 恒 0 点。
     *   开机那次清空见 acq_start_clean()。 */
    mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_EN_CLR));
}

/* 开机把采集引擎拉到**确定**的起点：先 en|clr（ADC_CTL=0x3），再打一拍
 * idx50(0xC8) GCTL.RESET（bit2）。RTL 的 RESET 清 wp/rp/level/overflow/
 * sample_cnt/帧状态，**不动 run**（rec_mmio.sv / xadc_sampler.sv），所以：
 *   · 开机从"空 FIFO + idx40=0"开始 ⇒ 第一帧的时间点和点数都是确定的；
 *   · 必须在 fs_meas_prime() **之前**：RESET 会清 sample_cnt，若在测量窗口
 *     中间/之后打，会把刚测到的速率清掉（窗口末端 cnt==win_cnt ⇒ 误判坏）。
 * 只在开机调一次；CAP/PRE 每帧走 adc_prepare()，不碰 GCTL。 */
static void acq_start_clean(void)
{
    /* ★ A17（v1.0.0）：**无条件**写一次 ADC_CTL=0x3，不经过 adc_ctl_word()。
     * 理由：blk_off() 只在"影子 g_blk 非 0"时才写寄存器（那是为了不误清 ovf），
     * 所以"硬件 blk=1 而影子=0"的软/硬不一致没有任何路径能修回来 —— 开机这条
     * 就是唯一的兜底：影子清零 + 寄存器按 0x3（en|clr_ovf，bit3=0）硬写一遍。 */
    g_blk      = 0U;
    g_blk_mode = 0U;
    mmio_wr(IDX_ADC_CTL, ADC_CTL_EN_CLR);      /* 0x3：en=1 + clr_ovf=1，blk=0 */
    mmio_wr(IDX_GCTL, GCTL_RESET);
}

/* 关块门控。`PROD 0|1`、`STOP`、`CAP`/`PRE`、`MEAS`/`FFT`/`BODE` 都先调它：
 * 块模式是"连续出帧 + 每帧 RESET 重新武装"的一次性模式，一次性命令不该被
 * 上一条命令留下的 blk 卡住（否则 block 已收满、再取就是 0 个样本 ⇒ 503）。 */
static void blk_off(void)
{
    u32 was = g_blk;

    g_blk      = 0U;
    g_blk_mode = 0U;
    /* ★ 只在**原本开着**的时候才写寄存器：ADC_CTL 的 bit1 是 clr_ovf，随手多写
     * 一次会把"上一帧之后攒下的溢出"提前清掉，`pst` 就永远数不到它（host 自测
     * 的 "pst counts ovf frames" 就是这么抓到这条的）。关着的状态下这是纯 no-op。 */
    if (was != 0U) {
        mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_EN_CLR));   /* = 0x3，bit3 = 0 */
    }
}

/* 武装块门控（`PROD 2`）。顺序是**硬要求**：
 *   1) GCTL.RESET      清 FIFO/帧内位置，重新武装一块（RTL 里 acq_reset 清 blk_stop）
 *   2) ADC_CTL = 0xB   = en|clr_ovf|blk —— blk 的上升沿才是"新块开始"
 *   3) GCTL.RUN        最后才让采样器跑
 * ★ 为什么 blk 必须在 RUN 之前：反过来的话采样器先自由跑了几拍，块会多收样本；
 *   RTL 正在把"上升沿那一拍"也闸掉，但固件按**最安全**的顺序走，不赌 RTL 的细节。
 * ★ 绝不能只写 0x8：H3 的连带效应是 bit2=0 时 en 被写成 wdata[0]=0 ⇒ 采样停。 */
static void blk_arm(void)
{
    g_blk      = 1U;
    g_blk_mode = 1U;
    /* 0) 先停写：如果上一条是 PROD 1（run=1），RESET 之后到置 blk 之间会有几个
     *    样本漏进 FIFO（AXI 写之间 ~几百 ns，@116 kSa/s 约 0~1 个），块就不再"正好
     *    frame_ns 个"。先 RUN=0 从根上关掉这个窗口，等 blk 就位再 RUN。 */
    mmio_wr(IDX_GCTL, GCTL_STOP);
    mmio_wr(IDX_GCTL, GCTL_RESET);                        /* 1) 重新武装块（清 FIFO/帧内位置） */
    mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_EN_CLR));   /* 2) = 0xB：en|clr_ovf|blk */
    mmio_wr(IDX_GCTL, GCTL_RUN);                          /* 3) 最后 RUN */
}

/* 从 FIFO 取 want 个样本；返回实际拿到的个数（FIFO 空了就提前收工）。
 * 逻辑与 sw/ps/rec_capture.h 一致：
 *   读 idx35 只窥视；弹出必须写 idx38 的 bit2；中间要 dsb。 */
static u32 fifo_drain(u32 want, u16 *dst)
{
    u32 n = 0U, guard;

    while (n < want) {
        guard = 0U;
        while (((mmio_rd(IDX_ADC_ST) & ADC_ST_LEVEL) == 0U)
               && (guard < SCOPE_FIFO_GUARD)) { guard++; }
        if (guard >= SCOPE_FIFO_GUARD) { break; }        /* FIFO 空：正常收工 */

        /* XADC 左对齐：12 位码在 [15:4]（& 0x0FFF 会取成低 12 位，历史 bug） */
        dst[n] = (u16)((mmio_rd(IDX_ADC_DATA) >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK);
        mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_POP));  /* 只弹，不动 en/blk */
        n++;
    }
    return n;
}

/* =============================================================================
 * 10b. v2.0 观察层：链路占空比 / 帧间空隙 / 越界报警 / 保护态 / 64 位计数
 * -----------------------------------------------------------------------------
 * 这张表就是 docs/SPEC_v2_增量.md §1 的七个尾字段的**唯一数据源**，STAT 只读。
 * 每个量的口径（谁、什么时候、怎么算）都在下面各自函数的头注释里写死；
 * 这里只强调三条实现纪律：
 *   ① 全部**非阻塞**：没有一个字段需要 STAT 现场去等/去测；
 *   ② 全部**单调或粘滞**（除了 duty/gap 这两个"最近一次"的瞬时量）；
 *   ③ 全部与 v1 字段**互不影响**：duty/gap 看链路，fshw 看 ADC，各测各的。
 * ========================================================================== */

/* ---- duty：最近 1000 ms 的 UART1 TX 占空比（整数 %）----------------------
 * 口径：duty = (窗口内交给 TX 的字节数 × 10 bit) / (baud × 窗口秒数)。
 *   见 §1.7 的模型说明：这是"链路要发多少"的字节模型，不是 TX 电平积分。
 *   窗口固定 1000 ms（STAT 叫它"最近 ~1 s"）；窗口结束时**重开**，所以 duty
 *   最多滞后 1 s —— PROD 停下后 1 s 内就会掉下来，符合判据 #9 的读法。
 *   钳到 0..100：字节模型在 UART 被 JTAG 抢时钟/PC 端丢字节时会略微超过 100。 */
#define SCOPE_DUTY_WIN_MS 1000U

static void duty_poll(void)
{
    u32 dms, dbytes;

    if (g_duty_on == 0U) {                   /* 开窗口 */
        g_duty_b0 = g_tx_bytes_all;
        g_duty_t0 = g_ms;
        g_duty_on = 1U;
        return;
    }
    dms = elapsed_ms(g_duty_t0);
    if (dms < SCOPE_DUTY_WIN_MS) { return; } /* 窗口没满：保留上一次的值 */

    dbytes = g_tx_bytes_all - g_duty_b0;     /* u32 减法天然处理字节计数回绕 */
    /* duty% = (dbytes*10/baud 秒)*100 / (dms/1000 秒) = dbytes*1e9/(baud*dms*1000) */
    g_duty_pct = (u32)(((u64)dbytes * 1000000000ULL)
                       / ((u64)SCOPE_UART_BAUD * 1000ULL * (u64)dms));
    if (g_duty_pct > 100U) { g_duty_pct = 100U; }
    g_duty_b0 = g_tx_bytes_all;              /* 重开窗口 */
    g_duty_t0 = g_ms;
}

/* ---- gap：上一帧末字节 → 本帧首字节的空闲毫秒 ---------------------------
 * 为什么不用"最后一字节移出去的时刻"：uart_putc 返回只代表字节进了 FIFO，
 * 真正的移位是外设在做，固件看不到（也不该为此忙等）。所以：
 *   本帧发送时长 ≈ 本帧字节数 × 10 / baud（线速模型，与 duty 同一个假设）；
 *   gap = 本帧起始时刻 − 上一帧起始时刻 − 上一帧的线速时长，负数钳 0。
 * 只在**真的发出去**的数据帧上调用（frame_send），MEAS/FFT 的取帧不算"帧"。 */
static void frame_note_tx(u32 t_start, u32 bytes)
{
    if (g_gap_have != 0U) {
        u32 dt   = (t_start >= g_gap_prev_ms) ? (t_start - g_gap_prev_ms) : 0U;
        u32 txms = (u32)(((u64)g_gap_prev_len * 10000ULL) / (u64)SCOPE_UART_BAUD);
        g_gap_ms = (dt > txms) ? (dt - txms) : 0U;
    }
    g_gap_prev_ms  = t_start;
    g_gap_prev_len = bytes;
    g_gap_have     = 1U;
}

/* ---- cnt64h：idx40 的 64 位视图 ------------------------------------------
 * 规则只有一条：**每次读 idx40 都过这里**；比上次小 ⇒ 认为回绕了一次。
 * @116,424 Sa/s 时 2^32 个样本 = 10.25 h，所以只要 STAT/CAP/实测窗口还在跑，
 * 就不可能漏掉一次回绕（任务书给的假设）。第一次观察只建基准、不计数
 * （否则开机 GCTL.RESET 把 idx40 清 0 会被误算成一次回绕）。 */
static void cnt64_observe(u32 cnt)
{
    if (g_cnt64_have == 0U) {
        g_cnt64_last = cnt;
        g_cnt64_have = 1U;
        return;
    }
    if (cnt < g_cnt64_last) { g_cnt64_h++; }
    g_cnt64_last = cnt;
}

/* ---- ALM_CTL(idx20)：软件影子 ---------------------------------------------
 * 合同（docs/SPEC_v2_增量.md §3）：idx20 曾是 RW，bit0=en、bit1=clr（单拍）、
 * [15:8]=margin。v2.0 的 RTL **没有译码 20**，所以当时每次都"尽力而为"地写一遍
 * MMIO（没译码就被丢掉）+ 一次读脉冲。
 * ★★ v3.11（J1）：idx20 现在是 `RV_DP_ID`（**只读**魔术 0x44503031）★★
 *   ⇒ 那两笔 MMIO 写与那一次读脉冲**必须删**（写只读寄存器是空操作，但留着它
 *   会让人以为"ALM_CTL 还在 idx20 上"）。影子 g_alm_ctl 仍是唯一权威，判据只认它，
 *   STAT 的 alm/almn 口径一个字节都没变。 */
static void alm_ctl_write(u32 en, u32 margin, int clr)
{
    u32 word = ((en != 0U) ? ALM_CTL_EN : 0U)
             | ((margin & ALM_CTL_MARGIN_MAX) << ALM_CTL_MARGIN_SHIFT);

    g_alm_ctl = word;
    if (clr != 0) {
        g_alm  = 0U;
        g_almn = 0U;
    }
}

/* ---- 越界检测：每帧扫一遍 g_samp ---------------------------------------
 * 越界 = code > g_lvl + margin 或 code < g_lvl − margin（margin 来自 ALM_CTL）。
 * en=0 ⇒ **一条都不检测**：alm 保持 0、almn 不涨（#17 的"能关掉"就是这个）。
 * 命中 ⇒ alm 置 1（粘滞，只有 clr 能清），almn += 命中样本数（不清零一直累加）。 */
static void alm_frame_scan(const u16 *s, u32 n)
{
    u32 i, hits = 0U;
    s32 hi, lo, margin;

    if ((g_alm_ctl & ALM_CTL_EN) == 0U) { return; }
    margin = (s32)((g_alm_ctl >> ALM_CTL_MARGIN_SHIFT) & ALM_CTL_MARGIN_MAX);
    lo = (s32)g_lvl - margin;
    hi = (s32)g_lvl + margin;
    for (i = 0U; i < n; i++) {
        s32 c = (s32)s[i];
        if ((c > hi) || (c < lo)) { hits++; }
    }
    if (hits != 0U) {
        g_alm   = 1U;
        g_almn += hits;
    }
}

/* ---- v2.4：取测量帧前丢掉 FIFO 里**已经攒着**的陈旧样本 -------------------
 * 为什么会有陈旧样本：xadc_sampler 的写使能带 `!full` 闸门 ⇒ 没人取数的这段时间
 * FIFO 写满就**停写**，里面躺着的就是**改配置之前**那 1024 个样本。直接
 * fifo_drain() 读到的就是它们（真板三次实证：DAC 0→128 后的 MEAS 还是 DAC 0 的
 * 电平、AWG 之后 PRE 4 的首帧是上一种状态的平线、LVL 改窗后的 MEAS 扫到上一帧
 * ⇒ alm 不更新）。
 * 纪律（每一条都有判据钉着，别改）：
 *   · 只写 ADC_CTL 的 POP 位，'en/blk/clr_ovf' 一律不动 —— 用 adc_ctl_word()，
 *     它会把 g_blk 的 bit3 带上（块模式下一个 POP 也能把 blk 清掉）；
 *   · 绝不用 GCTL.RESET 清 FIFO：它清 sample_cnt/frame_cnt，而 STAT 的 cnt=、
 *     cnt64l（#101 断言 cnt64l == cnt）和 fshw 测量窗口全挂在 idx40 上；
 *   · 不 clr_ovf：`st0`（见 frame_grab）读到的"上一帧之后攒下的溢出"是 pst 的
 *     唯一来源，排空只是把样本丢掉。
 * 边界：FIFO 深 1024，正常最多弹 1024 次；上限 SCOPE_STALE_GUARD（2 倍深度）。
 * 到上限就收工，交给 fifo_drain 按原逻辑判短帧 —— 坏位流（level 恒 1）下有界、
 * 结果确定，不会挂死。 */
static void fifo_flush_stale(void)
{
    u32 tries;

    for (tries = 0U; tries < SCOPE_STALE_GUARD; tries++) {
        if ((mmio_rd(IDX_ADC_ST) & ADC_ST_LEVEL) == 0U) { return; }
        mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_POP));  /* 只弹，不动 en/blk/clr_ovf */
    }
}

/* =============================================================================
 * 10-W7. W7：ARM 侧访问层（契约 = docs/规格_W7软核压缩.md §3.2/§5）
 * -----------------------------------------------------------------------------
 * 三段，顺序就是规格 §3.2 的顺序，**只有** frame_grab() 调用它们：
 *   rvz_feature() 读一次 idx33 判"这颗位流有没有 W7"（结果缓存，老位流一次也不多读）
 *   rvz_ack()     写 idx30=0 = 应答上一帧 + 解锁 tap（必须在取帧**之前**，
 *                 否则新帧冻结不了：tap_ready 还挂着，采样器只能丢帧）
 *   rvz_fetch()   等 res_done → 读 len/crc → 逐字拉结果区 → 重算 CRC → 解压 → 逐点比对
 * 结论落在 4 个全局量（STAT 的 rvz=/rvzn=/rvzc=/rvzf= 就是它们）：
 *   g_rvz_state    none/ok/badcrc/badcmp/badlen/skip
 *   g_rvz_words_n  软核发布的压缩流字数（len）
 *   g_rvz_crc      软核发布的 CRC32（**硬件值**，出错时用它和重算值对照）
 *   g_rvz_frac1000 1000*len*4/2048（千分数 = 压缩后字节数占 2048 B 的千分比）
 * 另有 g_rvz_drc = 解压失败时的负码（1..5 = 魔数/版本/块数/长度/位宽），只做诊断。
 * ========================================================================== */
#if SCOPE_RVZIP_EN
#define RVZ_SPIN 200000UL        /* 等 res_done 的上界（保守 ≈ 200 ms @ AXI 1 µs 读） */
/* v1.4.1（B.1）：任务字模式下等 ACK done 的上界。台子实测 RVZ 体 51,020 拍
 * （1.405 ms @ 36.3 MHz），板上按 3 倍余量取 100 ms；它只兜"分派器卡住"，
 * 正常路径一笔都不会等满。 */
#define RVZ_TASK_DONE_MS 100U

enum {
    RVZ_ST_NONE = 0,
    RVZ_ST_OK,
    RVZ_ST_BADCRC,
    RVZ_ST_BADCMP,
    RVZ_ST_BADLEN,
    RVZ_ST_SKIP
};

#ifndef SCOPE_NO_RVZ   /* v1.9.0 T2: 产品构建没有 STAT rvz= 字段，这个表也不需要 */
static const char *const rvz_names[] = {
    "none", "ok", "badcrc", "badcmp", "badlen", "skip"
};
#endif /* SCOPE_NO_RVZ */

static u8  g_rvz_state = (u8)RVZ_ST_NONE;   /* 1 B  最近一帧的 W7 结论 */
static u32 g_rvz_words_n;                   /* 4 B  最近一帧的 len（字数） */
static u32 g_rvz_crc;                       /* 4 B  最近一帧的 CRC32（硬件发布值） */
static u32 g_rvz_frac1000;                  /* 4 B  压缩率千分数 1000*len*4/2048 */
static u32 g_rvz_drc;                       /* 4 B  解压失败负码（诊断；0 = 没失败） */
static u32 g_rvz_st;                        /* 4 B  最后一次读到的 idx32（诊断：drop/err/pub_cnt/tap_seq） */
static u32 g_rvz_words[RV_ZIP_MAX_WORDS];   /* 4,096 B 结果区快照（1024 x 32） */
static u16 g_rvz_samp[RV_ZIP_NS_REQUIRED];  /* 2,048 B 解压出来的 1024 个样本 */
/* ★★ v1.3.0（P0-1）：判据是三态，不是二态 ★★
 *   位流有 W7 窗口（idx33 == MAGIC）只说明**硬件有能力**收一帧；能不能真的拿到
 *   压缩流，还取决于 IROM 里**现在跑的是哪一份程序**：
 *     固化镜像 0x46540000 / FEATX 0x46540001 / 深包络 0x46540002 / 分派器 0x46540003
 *     —— 只有"载入的 zip 镜像"自己会轮询 idx32 然后发布 idx30/31；分派器会发布，
 *     但**只在收到 task 1 之后**（v1.4.1 起，见 rv_img_zip_mode 的 2 号模式）。
 *   所以"要不要 arm tap"必须**同时**要求 idx55 是这两份之一。
 *   三态而不是二态的理由：`none`（这颗位流根本没 W7）与 `skip`（位流有、镜像不在）
 *   在现场是两件完全不同的事，STAT 必须能分开说；判据也按这两种语义各钉一条。 */
enum {
    RVZ_FEAT_UNKNOWN = 0xFF,   /* 缓存值：还没读过 */
    RVZ_FEAT_NONE    = 0,      /* idx33 != MAGIC：这颗位流没有 W7 窗口 */
    RVZ_FEAT_NOIMG   = 1,      /* 有 W7 窗口，但没有能压的镜像（见 rv_img_zip_mode） */
    RVZ_FEAT_READY   = 2       /* 窗口 + 镜像都在：可以 arm tap、可以等发布 */
};

static u8  g_rvz_feat = (u8)RVZ_FEAT_UNKNOWN;   /* 1 B  上 enum 的三态 + UNKNOWN */

/* v1.4.1（B1）：READY 时"怎么让软核压"——1 = 它自己轮询 idx32 再发布（内置 zip
 * 镜像），2 = PS 投任务字（常驻分派器）。0 = 还没判 / 不可用（rvz_feat_forget 清）。 */
static u8  g_rvz_mode;

/* ★ v1.4.1（B.1/B2）：**哪份镜像能压 RVZ** —— 现在是两份，模式不同：
 *   0 = 不能压（没有 zip 体）；
 *   1 = 内置 zip 镜像（featver 0x46540001）：软核自己轮询 idx32.bit0，
 *       等到 tap 冻结就压、就发布（v1.3.x 起的老路，一行不改）；
 *   2 = 常驻分派器（featver 0x46540003）：软核**不轮询**，它以"收到 task 1"
 *       为入口 ⇒ PS 必须 arm tap → 等这一帧录满（drain 完）→ 写 idx79 → 等 ACK done。
 * ★ 为什么 v1.4.0 曾把分派器**排除**在外（那是对的，别删这段教训）：
 *   当时 `rvz_fetch()` 还只会"arm 完等 res_done"，而分派器的 zip 体永远等不到
 *   任务字 ⇒ READY 会让每帧白等 `RVZ_SPIN`（≈222 ms/帧）再 skip —— v1.2.0 那个
 *   "看着像死机"的病。v1.4.1 把"投任务字"这一步补上了（见 frame_grab 里的顺序），
 *   所以现在**两条路都必须真的能走通**，而且顺序是硬的：
 *     arm(idx32) → 这一帧被弹完（tap_ready=1）→ post(task 1) → wait(done) → 拉结果。
 *   ★ 顺序错一步的后果（写在这里，免得下次"优化"回去）：
 *     · 先 post 再 drain：体里的 idx28=0 写下去时 tap_ready 还是 0 ⇒ 不受理
 *       （tap_busy 不置位）⇒ 体跑完时 idx30 发布被 `rv_zip.sv:292` 的 tap_busy
 *       门控挡掉 ⇒ res_done 永远 0；
 *     · 只 post 不 arm：tap 根本不会录。
 * ★ 分派器还要一道 bit4（邮箱软核可达）：core_v13/v14 的寄存器在、够不着，
 *   那种位流下写 idx79 只会换来"等一个永不为真的 ACK"。
 * ★★ v1.4.2（J.1）：`0x46540001` **不是**"会压缩"的充分条件 ★★
 *   内置 FEATX 镜像（145 字）也发布 `0x46540001`，但它没有 zip 体、永远不会发布
 *   idx30 ⇒ 只认 featver 的话，`RVLOAD`（给 FEATX 用）之后**每一个 1024 点取帧**
 *   都会 arm tap 再白等 `RVZ_SPIN`（≈200 ms/帧），最后 skip —— 就是 v1.2.0 那个病，
 *   只是入口换成了 `RVLOAD` + `CAP`。
 *   修法：模式 1 额外要求 **`idx59 RV_WORDS == RV_ZIP_IMG_WORDS(1280)`**（镜像自己
 *   报的字数，`rv_zip.sv` 发布的那条）。builtin 是 145、deep 是 72、分派器是 1280
 *   （但分派器走 featver `0x46540003` 的模式 2，不会撞进来）。
 *   ⇒ 判据从"哪份程序在跑"升级成"**这份程序真的带着 zip 体**"。 */
#define RV_ZIP_IMG_WORDS 1280U   /* = sim/gen_rv_zip.py 的镜像字数（RV_ZIP_WORDS 已不编进固件） */

static u32 rv_img_zip_mode(void)
{
    u32 feat = mmio_rd(IDX_FEATVER);

    if (feat == RV_FEATVER_LOADED) {
        return (mmio_rd(IDX_RV_WORDS) == RV_ZIP_IMG_WORDS) ? 1U : 0U;
    }
    if ((feat == RV_DISPATCH_FEATVER)
        && ((mmio_rd(IDX_RTL_CAPS) & RTL_CAP_RV_TASK_OK) != 0U)) { return 2U; }
    return 0U;
}

/* 判"这一帧能不能走 W7"。读一次 idx33（+ 必要时一次 idx55），结果缓存。
 * 缓存是契约的一部分：真板每次 MMIO 读都有代价，而且"跳不跳"不该逐帧抖动。
 * ★★ 教训（2026-12-02 真板，v1.2.0 只给 BODE 打了补丁，根因没修）★★
 *   位流有 W7 窗口、软核却在跑 deep 镜像时，CAP/MEAS/FFT/ETS 每一条 1024 点取帧
 *   都会 arm tap → 等满 RVZ_SPIN = 200000 次 AXI 读 ≈ **222 ms/帧** 才判 skip。
 *   **"位流有能力" ≠ "镜像在"** —— 这句话就是这条判据的全部理由。 */
static int rvz_feature(void)
{
    if (g_rvz_feat == (u8)RVZ_FEAT_UNKNOWN) {
        u32 mode;

        if (mmio_rd(IDX_RV_ZIP_VER) != RV_ZIP_VER_MAGIC) {
            g_rvz_feat = (u8)RVZ_FEAT_NONE;      /* 老位流：连 idx55 都不碰 */
        } else if ((mode = rv_img_zip_mode()) != 0U) {
            g_rvz_feat = (u8)RVZ_FEAT_READY;
            g_rvz_mode = (u8)mode;               /* 1 = 轮询发布 / 2 = 任务字 */
        } else {
            g_rvz_feat = (u8)RVZ_FEAT_NOIMG;     /* 有窗口、没 zip 镜像 */
        }
    }
    return (int)g_rvz_feat;
}

/* 让判定失效（下一次取帧重读 idx33/idx55）。
 * ★ 唯一的调用者语义是"IROM 里的程序被换掉了"：`RVLOAD` 的四个词源（builtin/hex/
 *   deep/dispatch）都会改 idx55 发布的值，所以**只要 IROM 被重写就必须清缓存**，否则
 *   "先 RVLOAD deep、再 RVLOAD 别的"会一直拿着旧结论：前者白白慢 222 ms/帧，后者
 *   则永远 arm 不上 tap（rvz 永远是 skip）—— 两种都是"缓存没失效"的病。
 * ★ 模式（g_rvz_mode）必须一起清：它和 g_rvz_feat 是同一份判定。 */
#ifndef SCOPE_NO_RVLOAD
static void rvz_feat_forget(void)
{
    g_rvz_feat = (u8)RVZ_FEAT_UNKNOWN;
    g_rvz_mode = 0U;
}
#endif /* SCOPE_NO_RVLOAD */

#ifdef SCOPE_HOST_TEST
/* ★ v1.4.2（J.1）：host 侧造一份"真 zip 镜像"的读数 —— `featver 0x46540001` **且**
 * `idx59 RV_WORDS == 1280`（`rv_img_zip_mode()` 的模式 1 现在要两个条件）。
 * 真板上这份镜像就是 `RVLOAD zip`（v1.4.1 已退役），而 host 的 W7 判据（端到端、
 * badcrc/badcmp/badlen、5 组向量）仍然要能跑 ⇒ 由这里把两个寄存器摆成那份镜像的样子，
 * 其余（tap / 结果区 / 发布）继续由 host_zip_freeze 的参考编码器服务。
 * ★ 它自己清缓存：调用点不必再写 `rvz_feat_forget()`（写了也无害）。 */
static void host_zip_image_on(void)
{
    g_host_rv_img      = 0U;                 /* featver 走"内置/载入"分支 */
    g_host_irom_loaded = 1U;
    g_mm[IDX_FEATVER]  = RV_FEATVER_LOADED;
    g_mm[IDX_RV_WORDS] = RV_ZIP_IMG_WORDS;
    rvz_feat_forget();
}
#endif /* SCOPE_HOST_TEST */

/* 应答上一帧 + 解锁 tap：写 idx30 = 0（规格 §3.2 的第一步）。
 * ★ 必须在**取帧之前**：不 ack 则 res_done 还挂着 ⇒ 采样器按 §2.1 只置 tap_drop，
 *   新帧永远冻不住。 */
static void rvz_ack(void)
{
    mmio_wr(IDX_RV_RES_LEN, 0U);
}

/* 武装 tap：写 idx32（值任意）= "从下一个被弹出的样本开始录一整帧"（规格 §2/§2.1）。
 * ★ 全仓只有 frame_grab() 一个调用点，而且必须**紧跟在 fifo_flush_stale() 之后、
 *   fifo_drain() 之前**（两边都是错的）：
 *   · 早了（flush 之前）：排空弹出的那批**陈旧样本**会被录进 tap，tap[a] 就不再是
 *     ARM 读到的第 a 个样本（与 2026-12-01 真板 rvz=badcmp 同一个病，只是换了个来源）；
 *   · 晚了（drain 之后）：整帧已经弹完，tap 一个点也没录到 ⇒ 永远不冻结，软核只能压
 *     到下一窗数据（= 旧版"抓写入 + 等 full"的死法）。
 * ★ 条件与 rvz_try 完全一致：只有"这颗位流有 W7（idx33 == MAGIC）**且** 能压的镜像
 *   在里面（见 rvz_feature 的三态 / rv_img_zip_mode）"且"这一帧正好
 *   RV_ZIP_NS_REQUIRED=1024 点"才写这一笔；老位流 / 镜像不在 / NS != 1024 时连写
 *   都不发生 —— 镜像不在时写这一笔的唯一后果，是白等 200000 次 AXI 读（222 ms）。
 * ★ v1.4.1：分派器模式下这一笔是**任务字的先决条件**（体一进去就消费 tap_ready），
 *   所以 arm 与 post 之间的先后不能换。 */
static void rvz_arm(void)
{
    mmio_wr(IDX_RV_RES_ST, 1U);          /* 值任意：RTL 只看"PS 写了这个 idx" */
}

/* 拉结果 + 校验 + 解压 + 逐点比对。返回 0 = rvz=ok，<0 = 已经写进 g_rvz_state 的失败。
 * st_out（可 NULL）拿回 idx32 的最后一个读值（含 pub_cnt/tap_seq，诊断用）。
 * ★ v1.4.1（B.1）：多一个 spin_max —— "等发布"的上界由调用者给：
 *     · 轮询模式（内置 zip 镜像，软核自己开工）：RVZ_SPIN（≈200 ms，够它跑完）；
 *     · 任务字模式（分派器）：**1** —— 我们已经等过 ACK done，发布必然已经发生；
 *       再等 200 ms 只会把一个真故障伪装成"慢"（每帧白烧 222 ms 就是 v1.2.0 的病）。 */
static int rvz_fetch(u32 *st_out, u32 spin_max)
{
    u32 spin, st = 0U, len, crc, calc, i, v;
    int rc;

    g_rvz_words_n  = 0U;
    g_rvz_crc      = 0U;
    g_rvz_frac1000 = 0U;
    g_rvz_drc      = 0U;
    g_rvz_st       = 0U;

    /* 1) 等软核发布（规格 §3.2：轮询 idx32[1]，超时 ~200 ms） */
    for (spin = 0U; spin < spin_max; spin++) {
        st = mmio_rd(IDX_RV_RES_ST);
        if ((st & RV_RES_ST_RES_DONE) != 0U) { break; }
    }
    g_rvz_st = st;
    if (st_out != NULL) { *st_out = st; }
    if ((st & RV_RES_ST_RES_DONE) == 0U) {
        g_rvz_state = (u8)RVZ_ST_SKIP;      /* 软核没发布（判据已排除"没载 zip 镜像"，
                                             * 这里只剩"镜像在跑但还没跑完/没认这一帧"） */
        return -1;
    }

    /* 2) len / crc（先粗筛 len：0 或越界都不用去拉结果区） */
    len = mmio_rd(IDX_RV_RES_LEN) & 0xFFFFU;
    crc = mmio_rd(IDX_RV_RES_CRC);
    g_rvz_crc = crc;
    if ((len == 0U) || (len > RV_ZIP_MAX_WORDS)) {
        g_rvz_state = (u8)RVZ_ST_BADLEN;
        return -1;
    }

    /* 3) 逐字拉结果区：写 idx28 = 地址，读 idx29 = 该字（规格 §2 的 PS 读口） */
    for (i = 0U; i < len; i++) {
        mmio_wr(IDX_RV_RES_ADDR, i);
        g_rvz_words[i] = mmio_rd(IDX_RV_RES_DATA);
    }
    g_rvz_words_n  = len;
    /* 压缩率千分数：压缩后字节数（4*len）占原始 2048 B 的千分比
     * （1000*1024*4 = 4.1e6，32 位装得下）。1000 = 未压缩，越小越好。 */
    g_rvz_frac1000 = (1000U * len * 4U) / 2048U;

    /* 4) 重算 CRC32（覆盖前 4*len 字节，含头部、含补零 —— 规格 §5） */
    calc = crc32_le((const u8 *)g_rvz_words, len * 4U);
    if (calc != crc) {
        g_rvz_state = (u8)RVZ_ST_BADCRC;
        return -1;
    }

    /* 5) 解压（负码说明是哪一条不成立，见 rvz_decode 的头注释） */
    rc = rvz_decode((const u8 *)g_rvz_words, len * 4U, g_rvz_samp, RV_ZIP_NS_REQUIRED);
    if (rc != 0) {
        g_rvz_state = (u8)RVZ_ST_BADLEN;    /* 结构/长度/位宽不成立：流本身坏了 */
        g_rvz_drc   = (u32)(-rc);
        return -1;
    }

    /* 6) 与**当前帧**逐点比对：硬件 tap 存的是 FIFO 的 16 位字（v<<4），
     *    而 frame_grab() 收进 g_samp 的**已经是** 12 位码（fifo_drain 里
     *    `(idx35 >> 4) & 0xFFF`），所以这里直接比 g_samp[i] —— 语义就是规格
     *    §3.2 的 "frame[i] >> 4"，只是那一步在前面的入口已经做完了。 */
    for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
        v = (u32)g_samp[i] & SCOPE_ADC_MASK;
        if (v != (u32)g_rvz_samp[i]) {
            g_rvz_state = (u8)RVZ_ST_BADCMP;
            return -1;
        }
    }
    g_rvz_state = (u8)RVZ_ST_OK;
    return 0;
}
#endif /* SCOPE_RVZIP_EN */

/* ---- v1.13.0（M.3）：FEATX 取帧时**同时**武装 rv_zip 的 tap ---------------
 * 为什么需要这个开关：FEATX 的十项特征必须算在**同一帧**上（ARM 一份、软核
 * 一份）。旧实现把这一帧写进 IROM 8192 让软核读；v1.12.0 起 IROM 只有 2048 字，
 * 写 word 8192 会回卷到 word 0，把常驻分派器镜像当场写死。现在改成：
 *   frame_grab() 在**同一个**取帧动作里 arm tap（idx32）⇒ 软核任务字 3 的 body
 *   从 idx26/27 读到的就是 ARM 收进 g_samp[] 的那 1024 点（与 RVZ 路径完全同一
 *   套 arm→drain 对齐，真板已实证 rvz=ok）。
 * 只在 fn_featx 的 frame_grab 调用期间置 1；一次性命令，没有别的调用者。
 * 产品构建（SCOPE_NO_FEATX）没有 FEATX ⇒ 宏恒 0，连变量都不编（-Wunused）。 */
#ifndef SCOPE_NO_FEATX
static u32 g_featx_tap;
#define FEATX_TAP_ACTIVE() (g_featx_tap != 0U)
#else
#define FEATX_TAP_ACTIVE() 0
#endif

/* ---- v1.4.1（B.1）：任务字投递/等完（定义在 §11.14，frame_grab 在它之前用）----
 * 这里是**唯一**的 Early 声明：frame_grab() 里 RVZ 的"投递 → 等完"夹着 fifo_drain，
 * 所以这两个函数必须能被 §11.7 之前的代码看见。 */
static int rv_task_post(u32 task, u32 k_frames, u32 quiet, u32 *epoch_out);
static int rv_task_wait(u32 task, u32 epoch, u32 timeout_ms, u32 quiet);

/* ---- v1.16.0：预览包络（ENV 1）走软核 task 4 的**取帧侧** --------------------
 * 与 RVZ 的 arm→drain→post→fetch 是同一条顺序纪律（见 rvz_arm / rvz_fetch 的注释），
 * 只是这一条多了三件 ENV 特有的事：
 *   ① **res_done 残留**：rv_zip 的 res_done 只被 PS 写 idx30=0 清。上一帧（W7 的
 *      RVZ / FEATX、或上一次 ENV 失败路径）可能把它留在 1；若不先清，下面"等
 *      ACK done 后读 idx32 判 res_done"会被旧值骗、读到旧结果。所以流程钉死为：
 *         flush → 写 idx30=0（清 res_done/tap_ready/tap_drop）→ 写 idx32=1 武装
 *         → drain NS 点 → **pad 弹掉 1024-NS 点（让 tap 录满 1024 冻结）**
 *         → post task 4（k=step）→ wait ACK done → 读 128 字
 *         → 写 idx30=0 应答（清握手，下一帧才能重新冻结）。
 *      失败路径（post 超时 / 没发布 / 短帧 / pad 失败）**也要**写 idx30=0：tap_ready
 *      不清的话，下一帧冻结时 RTL 只置 tap_drop、res_done 也可能残留 ⇒ 预览会一帧接
 *      一帧地回落到 ARM（看起来"软核再也没成功过"）。
 *   ② **何时启用（P2b：NS 泛化到 [128,1024]）**：`g_env_req`（只有 frame_send 的
 *      ENV 分支置位）&& `g_env_on` && `NS∈[128,1024]` && `want==g_ns`
 *      && 不是 FEATX/RVZ 占用 tap 的帧 && ETS/BODE 不在扫 && 能力满足。
 *      能力 = `RTL_CAPS.bit5`（ENV_TASK）&& `bit4`（邮箱软核可达）&&
 *      `featver == RV_DISPATCH_FEATVER`。**老位流（无 bit5）**：只读一次 caps 就
 *      返回，**不碰 tap/task**（idx32/idx79/idx28/29/30 一笔不写、idx26..33 一个
 *      不读），直接走 ARM 参考。NS<128 同样不启用（env_build 的"复制"语义，软核不接）。
 *   ③ **pad 到 1024**：tap 只在"第 1024 个被弹出的样本"落盘时冻结（rv_zip 的
 *      FRAME_N=1024 是硬编码）。NS<1024 时帧取满后再弹掉 `1024-NS` 个样本（`env_pad_to_tap`）：
 *      它们**在帧之后**，不进 g_samp / 不进 alm / 不算帧；只为让 tap 冻结在 1024。
 *      软核 body 按 k=step 只读 tap 前 128*step 个样本（其余是 pad，忽略）——
 *      与 ARM `env_build(g_samp, NS)` 的 step=NS/128、只覆盖前 128*step 点**逐桶相等**。
 *      NS=1024 时 pad=0。短帧（n<want）不 pad、不发任务。
 * 读结果区用 PS 视角：写 idx28=字地址、读 idx29=该字（与 rvz_fetch 同一读法）；
 * 读 idx30 交叉校验 res_len == 128；`(max<<16)|min` 12 位码、每 step 点一桶。 */
#define ENV_TASK_DONE_MS 50U   /* 台子实测 task 4 < 1 ms；50 ms 只兜"分派器卡住" */

/* 这一颗位流 + 这一份镜像能不能跑 task 4。老位流先看 caps.bit5：没有就**不再读
 * featver**（少一笔 MMIO）。core_v22 的 RTL_CAPS = 0x0000_163F（bit5+bit4）。 */
static int env_task_capable(void)
{
    u32 caps = mmio_rd(IDX_RTL_CAPS);

    if ((caps & RTL_CAP_ENV_TASK) == 0U) { return 0; }
    if ((caps & RTL_CAP_RV_TASK_OK) == 0U) { return 0; }
    if (mmio_rd(IDX_FEATVER) != RV_DISPATCH_FEATVER) { return 0; }
    return 1;
}

/* ★ v1.16.0 P2b：把帧后面多余的样本弹出并丢弃，直到 tap 录满 1024（= 第 1024 个被
 * 弹出的样本落盘那一拍冻结）。总是弹 `SCOPE_NS_MAX - want` 个（want∈[128,1024]；
 * NS=1024 时 0 个）：
 *   · 只动 FIFO（ADC_CTL.POP）与 tap 的录制；**不写 g_samp、不进 alm/帧计数**；
 *   · 这些样本在帧之后 ⇒ 软核读 tap 前 128*step 个时读到的仍是 g_samp[0..128*step)；
 *   · 有界等待（每样本最多 SCOPE_FIFO_GUARD 次 ADC_ST 轮询，与 fifo_drain 同一把尺子）：
 *     FIFO 空/超时就放弃并返回 -1 ⇒ 调用方写 idx30=0 清握手、回 ARM 参考（绝不挂死）。
 * ★ 为什么 pad 必须在 drain 之后：早弹会把帧前的样本算进 pad、帧本身反而被挤掉；
 *   不 pad 则 tap 永远不冻结 ⇒ 软核拿不到这一帧（res_done 不置）⇒ 白等 50 ms。 */
static int env_pad_to_tap(u32 want)
{
    u32 pad, i, guard;

    if (want >= SCOPE_NS_MAX) { return 0; }       /* NS=1024：不用 pad */
    pad = (u32)SCOPE_NS_MAX - want;
    for (i = 0U; i < pad; i++) {
        guard = 0U;
        while (((mmio_rd(IDX_ADC_ST) & ADC_ST_LEVEL) == 0U)
               && (guard < SCOPE_FIFO_GUARD)) { guard++; }
        if (guard >= SCOPE_FIFO_GUARD) { return -1; }   /* FIFO 空：放弃（回 ARM） */
        mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_POP)); /* 只弹，不动 en/blk */
    }
    return 0;
}

/* 取帧之后：post task 4 → 等 ACK done → 读 128 字 → 应答。quiet=1（此刻 CAP/PRE
 * 已经准备发二进制帧流，一个 ASCII 字节都不能插进去）。
 * 不返回错误码：结果落在 g_envrv_got；frame_send 据此定 rv/bad/arm。
 * 失败路径一律写 idx30=0 清握手（见上面 ①）。 */
static void env_rv_fetch(u32 n, u32 want)
{
    u32 epoch = 0U, st, len, i, step;
    int rc;

    g_envrv_got = 0U;
    if (n < want) {
        mmio_wr(IDX_RV_RES_LEN, 0U);           /* 短帧：不 pad、不发任务，只清握手 */
        return;
    }
    /* pad 到 1024（NS<1024 时）—— 必须在 post 之前把 tap 喂满冻结。 */
    if (env_pad_to_tap(want) != 0) {
        mmio_wr(IDX_RV_RES_LEN, 0U);
        return;
    }
    /* k = step = NS/128 ∈ 1..8（NS 已被启用条件限在 [128,1024]）。 */
    step = want / SCOPE_ENV_PAIRS;
    if ((step < 1U) || (step > (u32)RV_ENV_STEP_MAX)) {
        mmio_wr(IDX_RV_RES_LEN, 0U);
        return;
    }
    /* 任务字 = RV_TASK_WORD(RV_TASK_ENV, epoch, step)：rv_task_post 的 k_frames 参数
     * 就写进 idx79[31:24]（= k = step；不是 n/1024）。quiet=1：不在帧流里插 ASCII。 */
    rc = rv_task_post(RV_TASK_ENV, step, 1U, &epoch);
    if (rc == 0) { rc = rv_task_wait(RV_TASK_ENV, epoch, ENV_TASK_DONE_MS, 1U); }
    if (rc != 0) {
        mmio_wr(IDX_RV_RES_LEN, 0U);
        return;
    }
    /* ACK done 只说明"体跑完了"；**真的发布了**要 res_done=1 && res_len=128：
     * 体里的 idx28=0 只在 tap_ready=1 时被 RTL 受理 ⇒ tap_busy 不置位 ⇒ idx30=128
     * 的发布被 tap_busy 门控丢掉（res_done 不置、res_len 保持旧值）。所以这里
     * 必须同时看 res_done 与 res_len，不能只看 ACK done（与 fn_featx 同构）。 */
    st  = mmio_rd(IDX_RV_RES_ST);
    len = mmio_rd(IDX_RV_RES_LEN) & 0xFFFFU;
    if (((st & RV_RES_ST_RES_DONE) == 0U) || ((st & RV_RES_ST_RES_ERR) != 0U)
        || (len != SCOPE_ENV_PAIRS)) {
        mmio_wr(IDX_RV_RES_LEN, 0U);
        return;
    }
    for (i = 0U; i < SCOPE_ENV_PAIRS; i++) {
        u32 w;

        mmio_wr(IDX_RV_RES_ADDR, i);           /* PS 视角：写地址 */
        w = mmio_rd(IDX_RV_RES_DATA);          /* 读 idx29 = 该字 */
        /* 暂存到 g_env 上半区（min,max 交错；预览帧 [0..255] 是 ARM 参考）：
         * 结果字 = (max << 16) | min、12 位码 ⇒ 拆成两个 u16。不另占 512 B OCM。 */
        g_env[(u32)SCOPE_ENV_VALS + (2U * i)]      = (u16)(w & 0xFFFFU);
        g_env[(u32)SCOPE_ENV_VALS + (2U * i) + 1U] = (u16)((w >> 16) & 0xFFFFU);
    }
    mmio_wr(IDX_RV_RES_LEN, 0U);               /* 应答（= rvz_ack）：清 res_done/tap_ready */
    g_envrv_got = 1U;
}

/* ---- 取一帧：CAP/PRE/PROD/MEAS/FFT **唯一**的取数入口 -------------------
 * 除了 adc_prepare + 排空陈旧样本 + fifo_drain，还顺手做完 v2.0 的三件观察
 * （顺序有意义）：
 *   ① st0 = 进帧前的 ADC_ST：adc_prepare() 的 clr_ovf 会把 ovf 清掉，所以
 *      "上一帧之后攒下的溢出"**只能**在这之前读到 —— 必须在 fifo_flush_stale()
 *      之前，排空只丢样本、不碰 ovf；
 *   ② 抽完之后再读一次 st1："抽的过程中又溢出"；
 *   ①||② 任一置位 ⇒ pst++（保护态：这一帧的样本连续性不可信）。
 *   ③ 观察 idx40（cnt64h）+ 扫越界（alm/almn）。
 * 返回实际拿到的样本数（< want 就是短帧/超时，由调用者决定怎么报错）。 */
static u32 frame_grab(u32 want)
{
    u32 n, st0, st1;
    u32 env_try = 0U;
#if SCOPE_RVZIP_EN
    u32 rvz_try = 0U;
#endif

    /* v1.16.0：本帧的"软核 ENV 结果"默认没有；frame_grab 成功取回才置 1。 */
    g_envrv_got = 0U;

    /* ★ v3.2：采集自愈 —— 每个取帧命令进这里都**无条件**先把 GCTL.RUN 写回去。
     * 缺陷（真板实测两条命令即复现）：`STOP` / `PROD 0` 写 GCTL_STOP 清掉
     *   GCTL.RUN，而一次性命令只走 adc_prepare()（只写 ADC_CTL）⇒ 采样器不再
     *   往 FIFO 写字，之后 CAP/PRE/MEAS/FFT/BODE 全是 `ERR 503 fifo_timeout`，
     *   直到重启（STAT 的 cnt 照涨，因为转换本身不受 run 闸门控制 —— 假象）。
     *   开机 acq_start_clean() 只补一次 RUN，挡不住后来的 STOP。
     * 为什么放在**这里**：CAP/PRE/PROD 走 frame_send()，MEAS/FFT/BODE 直接调
     *   frame_grab() —— 全仓只有这一个取数入口。放在这里，以后新加的命令不可能忘。
     * 为什么**无条件**写而不是用影子判一下：影子正是这类缺陷的来源（写 GCTL 的
     *   有 blk_arm / acq_start_clean / CH 的 RESET / fn_prod 的 STOP|RUN /
     *   frame_send 的 RESET，任何新路径都可能绕过影子），而每帧多一笔 AXI 写相对
     *   8.8 ms 一帧可以忽略。GCTL_RUN 只置 run 位（RTL：STOP 优先、RESET 单拍、
     *   不碰 blk/armed/帧状态），重写幂等 —— 块模式里这一笔正好落在 blk_arm 的
     *   RESET→RUN 之后，顺序不变。
     * ★ 这里**只**写 RUN，**不**写 GCTL.RESET：RESET 会每帧先把 FIFO 清空，
     *   CAP 就恒 0 点了（见 adc_prepare 的同一条注释）。
     * g_run 跟着写 1：这一帧之后引擎**真的**在跑，STAT 的 run=1 是诚实的；
     * g_prod 不动 —— "引擎在跑但不出连续帧"正是 STOP 之后做过一次性命令的状态。 */
#if SCOPE_RVZIP_EN
    /* ★ W7（规格 §3.2）：**取帧之前**先应答上一帧 + 解锁 tap —— 不 ack 则
     * res_done 还挂着，采样器按 §2.1 只置 tap_drop，新帧永远冻不住。
     * 状态由 rvz_feature() 的三态决定（缓存住判定，老位流之后一个字节都不多读）：
     *   RVZ_FEAT_READY（idx33 == MAGIC 且 idx55 == 0x46540001）：
     *       ack + 按点数/扫描状态决定要不要真 arm；
     *   RVZ_FEAT_NOIMG（有 W7 窗口，但 IROM 里跑的不是 zip 镜像）：
     *       ack（清掉上一份镜像可能留下的握手）**绝不 arm**，状态记 skip ——
     *       诚实说法是"这一帧没有压缩流（镜像不在）"，不假装 rvz=ok；
     *   RVZ_FEAT_NONE（老位流，压根没有 W7 窗口）：
     *       一个字节都不写，尾字段压回 none/0/0/0（判据 ⑤ 读的就是它）。
     * ★★ 为什么 NOIMG 一定不能 arm（2026-12-02 真板，222 ms/帧的教训）★★
     *   位流有 W7、软核却在跑 deep 镜像时，arm 之后**没人会发布** ⇒ rvz_fetch 白等
     *   满 RVZ_SPIN = 200000 次 AXI 读 ≈ 222 ms，**每一条 1024 点取帧命令**都中
     *   （CAP/MEAS/FFT/ETS 全在一帧上）。v1.2.0 只给 BODE 加了 g_bode_busy 绕开，
     *   根因就是这里：**"位流有能力" ≠ "镜像在"**。
     * 点数不是 1024 时 tap 根本不会冻结（规格 §3.2 的前提）⇒ 只留 skip。
     * ★ v3.5（W5A）：ETS 相位扫描期间（g_ets_busy）**也不武装** —— 扫描要的是
     *   "同一位置重复采 256 帧然后交错"，压缩流对这一帧没有任何用处，而每帧的
     *   tap 武装 + 等 res_done + 拉结果 + 解压 + 逐点比对 ≈ 1.6 ms，256 帧白扔
     *   0.4 s。所以这一条与"want != 1024"合并成同一个 else：只在扫描外才 rvz_try。
     *   扫描期间状态记 skip（诚实：这一帧确实没有压缩流），不假装 rvz=ok。
     * ★ 2026-12-02 上板（BODE 卡死）：BODE 扫频期间（g_bode_busy）**同样不武装**。
     *   见 g_bode_busy 的声明注释（那条补丁保留：它是"别在扫频里做无用帧处理"的
     *   策略，与上面那条"镜像不在就别 arm"的正确性判据互不替代）。 */
    if (!FEATX_TAP_ACTIVE()) {
        int feat = rvz_feature();

        if (feat == (int)RVZ_FEAT_READY) {
            rvz_ack();
            if ((want == RV_ZIP_NS_REQUIRED) && (g_ets_busy == 0U)
                && (BODE_BUSY() == 0U)) { rvz_try = 1U; }
            else { g_rvz_state = (u8)RVZ_ST_SKIP; }
        } else if (feat == (int)RVZ_FEAT_NOIMG) {
            rvz_ack();                       /* 只清握手；idx32 一笔都不写 */
            g_rvz_state    = (u8)RVZ_ST_SKIP;
            g_rvz_words_n  = 0U;
            g_rvz_crc      = 0U;
            g_rvz_frac1000 = 0U;
            /* ★ v1.4.2（J.1）：`rvzs` 也要归零。这条路上**从不读 idx32**（不 arm），
             *   留着上一帧的读值就是"rvz=skip 却报着一个 tap 现场"的自相矛盾；
             *   归零之后 `rvzs=00000000` 正好是"tap 一次都没武装"的签名（板上判据用它）。 */
            g_rvz_st       = 0U;
            g_rvz_drc      = 0U;
        } else if (g_rvz_state != (u8)RVZ_ST_NONE) {
            /* 这颗位流没有 W7（含"位流被换掉"这种 host 才有的情形）：
             * 尾字段必须回到 none/0/0/0，不能留着上一次的 skip/ok。 */
            g_rvz_state    = (u8)RVZ_ST_NONE;
            g_rvz_words_n  = 0U;
            g_rvz_crc      = 0U;
            g_rvz_frac1000 = 0U;
            g_rvz_st       = 0U;
            g_rvz_drc      = 0U;
        }
    } else {
        /* ★ v1.13.0（M.3）：FEATX 这一次取帧用的是 tap 帧（任务字 3），
         * 不压 RVZ。`rvz=` 尾字段诚实地记 skip —— 这一帧确实没有压缩流。 */
        rvz_try = 0U;
    }
#endif
    if (FEATX_TAP_ACTIVE()) {
        /* FEATX（task 3）：先应答上一帧发布并解锁 tap（与 rvz_ack 同一条理由：
         * res_done 挂着时采样器只置 tap_drop，新帧永远冻不住）；再在后面 arm。
         * 产品构建没有 FEATX ⇒ FEATX_TAP_ACTIVE() 恒 0，这段被折掉。 */
        mmio_wr(IDX_RV_RES_LEN, 0U);
#if SCOPE_RVZIP_EN
        g_rvz_state    = (u8)RVZ_ST_SKIP;
        g_rvz_words_n  = 0U;
        g_rvz_crc      = 0U;
        g_rvz_frac1000 = 0U;
        g_rvz_st       = 0U;
        g_rvz_drc      = 0U;
#endif
    }
    /* ★ v1.16.0（P2b：NS 泛化）：ENV 预览帧要不要走软核 task 4 —— 在**排空之前**
     * 定下来（后面 flush 之后要立刻 arm）。条件全成立才启用，任一不成立都回 ARM 参考：
     *   ① g_env_req（只有 frame_send 的 ENV 路径置位）且 g_env_on 还开着；
     *   ② **NS∈[128,1024]**（`SCOPE_ENV_NS_MIN..SCOPE_NS_MAX`）且这一帧就是 NS 点
     *      （want==g_ns）；step=NS/128∈1..8 交给软核。NS<128 走 ARM（env_build 的
     *      "复制"语义，软核不接）；NS=1024 时 pad=0、step=8；
     *   ③ 不是 FEATX 取帧（FEATX_TAP_ACTIVE：tap 归 task 3）；
     *   ④ 不是 RVZ 取帧（rvz_try：开发构建里 RVZ 优先占 tap，ENV 让路回 ARM；
     *      产品构建整条 RVZ 路径不编，rvz_try 恒 0）；
     *   ⑤ ETS/BODE 扫描期间不启用（与 RVZ 同一条"扫描里别碰 tap"的策略）；
     *   ⑥ **块门控（PROD 2）且 NS<1024** 不启用：RTL 的 blk_stop 让 FIFO 每块只收
     *      frame_ns=g_ns 个样本就停写 ⇒ 取满 NS 点后**凑不出** pad 所需的 1024-NS 个
     *      （pad 会空等 guard 再失败）；直接回 ARM 参考（NS=1024 时 drain 就是整块，
     *      pad=0，仍可走软核）；
     *   ⑦ 能力满足：RTL_CAPS.bit5 && bit4 && featver==常驻分派器（老位流不碰 tap/task）；
     *   ⑧ 顺序：这是"决定"，真正的 idx30=0 + idx32=1 在 fifo_flush_stale() 之后。 */
    if ((g_env_req != 0U) && (g_env_on != 0U)
        && (g_ns >= (u32)SCOPE_ENV_NS_MIN) && (g_ns <= (u32)SCOPE_NS_MAX)
        && (want == g_ns)
        && (FEATX_TAP_ACTIVE() == 0)
        && (g_ets_busy == 0U) && (BODE_BUSY() == 0U)
        && !((g_blk_mode != 0U) && (g_ns < (u32)SCOPE_NS_MAX))) {
#if SCOPE_RVZIP_EN
        if (rvz_try == 0U)
#endif
        {
            if (env_task_capable() != 0) { env_try = 1U; }
        }
    }
    mmio_wr(IDX_GCTL, GCTL_RUN);
    g_run = 1U;

    st0 = mmio_rd(IDX_ADC_ST);
    adc_prepare();
    /* ★ v3.8（W5A 修对齐，2026-12-01）：ETS 相位扫描期间**不排空**。
     * 推导（离线模型 + 真板）：ETS 的网格要求"每帧第一个样本落在同一个采样边界"。
     *   · 相位步 = 1/256 周期；信号 4 采样/周期 ⇒ 每步 = 1/64 个采样间隔；
     *     256 步合计正好 4 个采样间隔 = 1 个周期 = 1024 个 bin ⇒ 网格是自洽的；
     *   · 但 frame_grab 每帧都 fifo_flush_stale() 丢掉"帧间开销期间攒下的样本"，
     *     丢几个不确定（0..N）⇒ 每个 bin 被叠加一个随机相位 ⇒ 重建抹平
     *     （真板实测 period_bins=205/341，期望 1024）。
     * 修法：扫描期间不排空（每次 frame_grab 严格接上一帧的 1024 个连续样本），
     *   帧起点等间隔，剩余偏移是**常量**（只让整幅视图旋转）。
     * ★ host 假模型没有时间基、按帧重填，所以 SCOPE_HOST_TEST 下保持原语义。 */
#ifdef SCOPE_HOST_TEST
    if (g_preview_frozen == 0U) { fifo_flush_stale(); }
#else
    if ((g_ets_busy == 0U) && (g_preview_frozen == 0U)) {
        fifo_flush_stale();
    }
#endif
#if SCOPE_RVZIP_EN
    /* ★ W7（规格 §2.1/§3.2）：**排空之后**才武装 tap —— 顺序是硬要求，别挪：
     *   · 早了（放在 fifo_flush_stale() 之前 / 甚至 adc_prepare 之前）：排空弹出的
     *     那 1024 个**陈旧样本**会被 tap 录进去，tap[a] 就不再是 ARM 读到的第 a 个
     *     样本 ⇒ 软核压的是"改配置前的那一帧"，ARM 判 rvz=badcmp（换了个来源的同一
     *     个病，真板上正是这样：FIFO 满时排空正好弹 1024 个）；
     *   · 晚了（放在 fifo_drain() 之后）：这一帧已经从 FIFO 弹完，tap 一个点都没录到，
     *     永远等不到冻结 ⇒ 软核去压下一窗数据（第一版 RTL/假模型的 old bug）。
     * 条件与 rvz_try 逐位相同：只有"这颗位流有 W7 **且** 能压的镜像在里面（idx55）"
     * 且"want == 1024"才写这一笔；老位流 / 镜像不在 / NS != 1024 时连武装都不做
     * （判据 ⑤：一个字节都不多碰；镜像不在时那一笔只会换来 222 ms 白等）。 */
    if (rvz_try != 0U) { rvz_arm(); }
#endif
    if (FEATX_TAP_ACTIVE()) {
        /* ★ v1.13.0（M.3）：给 FEATX body（task 3）武装 tap。顺序与 RVZ 逐字
         * 相同：**flush 之后、drain 之前** —— 早了录进陈旧样本、晚了整帧都弹完
         * 一个点也没录到。值任意，RTL 只看"PS 写了 idx32"。 */
        mmio_wr(IDX_RV_RES_ST, 1U);
    }
    if (env_try != 0U) {
        /* ★ v1.16.0：预览包络（task 4）—— 与 RVZ/FEATX 同一条顺序纪律，另加
         * "先清 res_done 再武装"（见 env_rv_fetch 头注释的 ①）：
         *   · 写 idx30=0：PS 应答语义 ⇒ 清 res_done / tap_ready / tap_drop。
         *     不先清的话，上一帧残留的 res_done=1 会让"等完 ACK 后判发布了没有"
         *     直接被旧值放行；tap_ready 还挂着则这一帧冻结时 RTL 只置 tap_drop。
         *   · 写 idx32=1：武装 tap（值任意）。必须在 flush **之后**、drain **之前**
         *     （早了录进排空丢掉的陈旧样本；晚了整帧已弹完、一个点都录不到）。
         * 这两个顺序与 rvz_ack/rvz_arm、FEATX 的 ack/arm 逐字同源。
         * ★ P2b：NS<1024 时 drain 完 NS 点后还要 pad 弹掉 1024-NS 个（见 env_rv_fetch /
         *   env_pad_to_tap）—— 那一笔在 drain 之后、post 之前，不在本块里。 */
        mmio_wr(IDX_RV_RES_LEN, 0U);
        mmio_wr(IDX_RV_RES_ST, 1U);
    }
#ifdef SCOPE_HOST_TEST
    host_frame_arm();                    /* 假模型没有时间基：排空后补一帧当前波形 */
#endif
    n   = fifo_drain(want, g_samp);
    st1 = mmio_rd(IDX_ADC_ST);

    if (((st0 & ADC_ST_OVF) != 0U) || ((st1 & ADC_ST_OVF) != 0U)) { g_pst++; }
    cnt64_observe(mmio_rd(IDX_ADC_CNT));
    alm_frame_scan(g_samp, n);
#if SCOPE_RVZIP_EN
    /* ★ 压缩校验是"取到一帧之后的一步"，取数语义/返回值一个字都不改：
     *   短帧（n != want）= 这一帧没意义 ⇒ skip，不当成失败。 */
    if (rvz_try != 0U) {
        if (n == want) {
            u32 spin = RVZ_SPIN;
            int  go   = 1;

            /* ★★ v1.4.1（B.1）：常驻分派器模式 —— 任务字**必须在这里**投 ----
             * 位置是硬的（三种放法各有一个坑，见 rv_img_zip_mode 的注释）：
             *   · 必须在 `fifo_drain()` **之后**：分派器的 zip 体一进去就写 idx28
             *     取帧（`rv_zip.sv:269-277` 只在 tap_ready 时才受理），而 tap_ready
             *     要等第 1024 个样本被弹出（`rv_zip.sv:232-240`）；早投 ⇒ 取不到帧
             *     ⇒ 发布被 tap_busy 挡（`rv_zip.sv:292`）⇒ res_done 永远 0；
             *   · 必须在 `rvz_arm()` **之后**：不 arm 则 tap 根本不录；
             *   · quiet=1：此刻正在发二进制帧流（CAP/PRE 已经开工），
             *     一个 ASCII 字节都不能插进去，否则 PC 侧 CRC 当场崩。 */
            if (g_rvz_mode == 2U) {
                u32 epoch = 0U;
                int rc = rv_task_post(RV_TASK_RVZ, 0U, 1U, &epoch);

                if (rc == 0) {
                    rc = rv_task_wait(RV_TASK_RVZ, epoch, RVZ_TASK_DONE_MS, 1U);
                }
                if (rc != 0) {
                    /* 失败判据落在 STAT 上，不在 UART 上：
                     *   rvz=skip + rvzs 最高位 = 负的错误码（正常值 bit31 恒 0）。
                     * ★ 三个"长度/CRC/压缩率"必须**清掉**：这一刻说的是"这一帧没有
                     *   压缩流"，留着上一帧的 rvzn/rvzc 就是自相矛盾的自述
                     *   （rvz_fetch 正常路径会自己清，这里绕过了它）。 */
                    g_rvz_state    = (u8)RVZ_ST_SKIP;
                    g_rvz_st       = 0x80000000U | (u32)rc;
                    g_rvz_words_n  = 0U;
                    g_rvz_crc      = 0U;
                    g_rvz_frac1000 = 0U;
                    g_rvz_drc      = 0U;
                    go = 0;
                }
                spin = 1U;      /* 已经等过 done：发布要么在、要么永远不来 */
            }
            if (go != 0) {
                u32 st = 0U;

                (void)rvz_fetch(&st, spin);
            }
        } else {
            g_rvz_state = (u8)RVZ_ST_SKIP;
        }
    }
#endif
    /* ★ v1.16.0：ENV 预览帧的"任务 4"—— 必须在 fifo_drain() **之后**：
     * 软核的 body 一进去就写 idx28 取帧（RTL 只在 tap_ready=1 时受理，而 tap_ready
     * 要等第 1024 个样本被弹出才立起来）；早投 ⇒ 取不到帧 ⇒ 发布被 tap_busy 挡掉。
     * 与 RVZ/FEATX 同一位置、同一条理由。env_try 与 rvz_try/FEATX 互斥（见上面的
     * 判定），所以这里不会出现"同一帧两个任务抢 tap"。
     * ★ P2b：env_rv_fetch 里先 pad 弹掉 1024-NS 个（NS<1024 时；NS=1024 时 pad=0）让
     *   tap 录满冻结，再投 task 4（k=step）。pad 样本不进 g_samp/alm/帧（本函数
     *   返回值 n 仍是 NS 点那一帧）。 */
    if (env_try != 0U) { env_rv_fetch(n, want); }
    return n;
}

/* 把 n 个样本压成 SCOPE_ENV_PAIRS 对 MIN/MAX，结果交错存 g_env：
 *   [0]=min0 [1]=max0 [2]=min1 ...，全 12 位不缩放。
 * 口径（v1.16.0 P2b 与软核 task 4 对齐，别改）：
 *   · n >= 128：step = n/128；桶 p 覆盖 [p*step, p*step+step)，**只覆盖前 128*step 点**
 *     （尾部 n-128*step 点丢弃）—— 如 NS=233→step=1 只用前 128 点；NS=1022→step=7
 *     只用前 896 点；NS=1024→step=8 用满。软核按 k=step 读 tap 前 128*step 个样本，
 *     与这里逐桶相等。
 *   · n < 128：复制语义（桶 p 取 s[p % n] 的 min=max=v）—— 软核不接（NS<128 走 ARM）。 */
static void env_build(const u16 *s, u32 n)
{
    u32 p, i, step;

    if (n >= SCOPE_ENV_PAIRS) {
        step = n / SCOPE_ENV_PAIRS;
        for (p = 0U; p < SCOPE_ENV_PAIRS; p++) {
            u32 base = p * step;
            u16 mn = 0xFFFFU, mx = 0U;

            for (i = 0U; i < step; i++) {
                u16 v = s[base + i];
                if (v < mn) { mn = v; }
                if (v > mx) { mx = v; }
            }
            g_env[2U * p]       = mn;
            g_env[(2U * p) + 1U] = mx;
        }
    } else {
        for (p = 0U; p < SCOPE_ENV_PAIRS; p++) {
            u16 v = s[p % n];
            g_env[2U * p]       = v;
            g_env[(2U * p) + 1U] = v;
        }
    }
}

/* ★ v1.16.0：ENV 帧的"软核结果 vs ARM 参考"核对与定档（方案 A）。
 * 前置：g_env[0..255] 刚由 env_build(g_samp, n) 填好 = **ARM 参考**；
 *       g_envrv_got=1 表示这一帧的 frame_grab 真的取回了软核 task 4 的 128 字；
 *       那 128 字（min,max 交错）暂存在 g_env 上半区 [SCOPE_ENV_VALS..+255]
 *       （见 g_env 声明；不另占 OCM）。
 * 结果（同时写 STAT 的 envrv=）：
 *   got=0（老位流 / NS<128 / 短帧 / pad 失败 / 任务失败或超时 / RVZ 或 FEATX 占了 tap）
 *       ⇒ envrv=arm，帧体用 ARM 参考（g_env 原样）；
 *   got=1 且 128 桶逐桶相等
 *       ⇒ envrv=rv，**把 g_env 换成软核结果**（= 用软核结果发帧；与参考逐字节相同）；
 *   got=1 但任一桶不等
 *       ⇒ envrv=bad，g_env 保持 ARM 参考 ⇒ 用参考发帧（绝不静默发软核的错值）。
 * 比较口径：g_env[2p]=min、g_env[2p+1]=max；结果字低 16 位=min、高 16 位=max，
 * 两边都是 12 位码（不左对齐）。一个高的位没清干净（>0xFFF）也会比较不等 ⇒ bad。 */
static void envrv_finish(void)
{
    u32 p, same = 1U;

    if (g_envrv_got == 0U) {
        g_envrv_state = (u8)ENVRV_ARM;
        return;
    }
    for (p = 0U; p < SCOPE_ENV_PAIRS; p++) {
        u32 mn = (u32)g_env[(u32)SCOPE_ENV_VALS + (2U * p)];
        u32 mx = (u32)g_env[(u32)SCOPE_ENV_VALS + (2U * p) + 1U];

        if ((mn != (u32)g_env[2U * p]) || (mx != (u32)g_env[(2U * p) + 1U])) { same = 0U; }
    }
    if (same == 0U) {
        g_envrv_state = (u8)ENVRV_BAD;   /* 参考保持原样 = 用 ARM 参考发帧 */
        return;
    }
    for (p = 0U; p < SCOPE_ENV_PAIRS; p++) {
        g_env[2U * p]        = g_env[(u32)SCOPE_ENV_VALS + (2U * p)];
        g_env[(2U * p) + 1U] = g_env[(u32)SCOPE_ENV_VALS + (2U * p) + 1U];
    }
    g_envrv_state = (u8)ENVRV_RV;
}

/* =============================================================================
 * 10-W1b. ★ v3.3（W1 链路）：FMT 2 / FMT 3 的帧体（两个新档，见协议 §3.6/§3.7）
 * -----------------------------------------------------------------------------
 * 两个函数都**只换 payload 的编码**，帧头/帧尾一个字节都不动（bin_begin/bin_end
 * 原样复用）：A5 5A | ver | seq | ns | ch | flags | payload | crc16。
 *   · ns 字段仍是**样本数**（1024）—— 不是字节数，不是压缩流字数；
 *   · CRC16 仍覆盖 ver..payload 末尾（tx_byte_crc 累加 g_crc）；
 *   · flags 只多一个位（bit3 = PACK12 / bit4 = RVZ），TRIG/OVF 照旧；
 *   · g_samples/g_frames 的口径与 FMT 1 完全一致（"这一帧发了 n 个样本"）。
 * ========================================================================== */

/* FMT 2：n 个 12 位样本按 **LSB-first** 紧打包（无差分、无 RLE，先保证简单可逆）。
 * 位流 = v0 | v1<<12 | v2<<24 | ...，再按字节小端切开 ⇒ 1024 点时正好 1536 B。
 * ★ 与 RVZ 的区别：这一档**不需要 W7 位流**，core_e5 上也能用（协议 §3.6）；
 *   压缩率是固定的 1.5 B/样本（2048 → 1536），好处是零依赖、解码是纯移位。
 * ★ v3.5（W5A）：编码器改成"从哪块缓冲取数"由参数给 —— FMT 2 传 g_samp，
 *   FMT 5（ETS 视图）传 g_ets_bin，**字节流 / CRC / ns 字段逐位同一套代码**，
 *   所以协议 §3.6 的解码步骤（含 tools/protocol.py 的 unpack12）对 FMT 5 直接适用。 */
static void frame_bin_pack12_src(const u16 *s, u32 n, u8 flags)
{
    u32 i, acc = 0U, nbits = 0U;

    bin_begin(n, flags | SCOPE_FLAG_PACK12);
    for (i = 0U; i < n; i++) {
        acc |= ((u32)s[i] & SCOPE_ADC_MASK) << nbits;
        nbits += 12U;
        while (nbits >= 8U) {
            tx_byte_crc((u8)(acc & 0xFFU));
            acc >>= 8;
            nbits -= 8U;
        }
    }
    if (nbits != 0U) { tx_byte_crc((u8)(acc & 0xFFU)); }   /* 12 位倍数时这条不执行 */
    bin_end();
    g_samples += n;
    g_frames++;
}

static void frame_bin_pack12(u32 n, u8 flags)
{
    frame_bin_pack12_src(g_samp, n, flags);
}

/* FMT 3：直接把 W7 软核已经算好的 RVZ-v1 压缩流当 payload 发出去（协议 §3.7）。
 * payload = g_rvz_words 的前 4*len 字节，**逐字节原样**（ARM 小端，u32 数组的
 * 内存字节序 == 协议 §4.2 的字节流 —— 这也是 rvz_fetch 敢把它直接喂 CRC32 的理由）。
 * ★ 前置条件由 frame_send() 保证：g_fmt == 3、本帧 rvz=ok、len != 0、ns == 1024。
 *   函数自己再守一次 len 的上界（越界就只能按 0 字节发，绝不能读穿数组）。
 * ★ SCOPE_RVZIP_EN=0 的构建里连 g_rvz_words 都不存在 ⇒ 这个函数整段不编进去
 *   （那些构建上 FMT 3 只可能回落到 FMT 2）。 */
#if SCOPE_RVZIP_EN
static void frame_bin_rvz(u32 n, u8 flags)
{
    u32 i, nbytes;
    const u8 *p = (const u8 *)g_rvz_words;

    if ((g_rvz_words_n == 0U) || (g_rvz_words_n > RV_ZIP_MAX_WORDS)) { nbytes = 0U; }
    else { nbytes = g_rvz_words_n * 4U; }

    bin_begin(n, flags | SCOPE_FLAG_RVZ);
    for (i = 0U; i < nbytes; i++) { tx_byte_crc(p[i]); }
    bin_end();
    g_samples += n;
    g_frames++;
}
#endif /* SCOPE_RVZIP_EN */

static u32 frame_fs_hz(void);
static u32 isqrt_u64(u64 v);
static void spectrum_send(void);

#define PREVIEW_AUTO_WAIT_MS 200U

/* Require consecutive, consistent periods with hysteresis. Frequencies too
 * close to the sample rate are unsuitable for automatic timebase selection. */
static u32 preview_frequency(u32 n, u32 fs, u32 mn, u32 mx)
{
    u32 i, last = 0U, shortest = 0xFFFFFFFFU, longest = 0U;
    u32 periods = 0U, total = 0U;
    u32 mid = (mn + mx) / 2U;
    u32 band = (mx - mn) / 8U;
    int armed = 0;

    if (mx - mn < 12U) { return 0U; }
    for (i = 1U; i < n; i++) {
        u32 value = g_samp[i];
        if ((u32)g_samp[i - 1U] <= mid - band) { armed = 1; }
        if ((armed != 0) && (value >= mid + band)) {
            if (last != 0U) {
                u32 period = i - last;
                if (period < shortest) { shortest = period; }
                if (period > longest) { longest = period; }
                total += period;
                periods++;
            }
            last = i;
            armed = 0;
        }
    }
    if ((periods < 2U) || (shortest < 4U) ||
        (longest - shortest > 1U + shortest / 8U)) { return 0U; }
    return (u32)(((u64)fs * 1000ULL * periods + total / 2U) / total);
}

/* ENV 2 has uniform bucket spacing with a possibly shorter last bucket.
 * The final bucket includes the tail. Every bucket spans at least two
 * samples, and measurements use all n samples. */
static void frame_bin_measured_env(u32 n, u8 flags)
{
    u32 i, p, sum = 0U, mn = SCOPE_ADC_MASK, mx = 0U;
    u64 sum2 = 0ULL;
    u32 fs = frame_fs_hz();
    u32 step = (n + SCOPE_ENV_PAIRS - 1U) / SCOPE_ENV_PAIRS;
    u32 pairs, f_mhz;
    u64 variance_q8;

    if (step < 2U) { step = 2U; }
    pairs = (n + step - 1U) / step;
    if ((n % step) == 1U) { pairs--; }   /* Merge an isolated tail sample into the last bucket. */
    if ((n >= 2U * SCOPE_ENV_PAIRS) && ((n % SCOPE_ENV_PAIRS) == 0U)) {
        env_build(g_samp, n);
        envrv_finish();
    } else {
        g_envrv_state = (u8)ENVRV_ARM;
        for (p = 0U; p < pairs; p++) {
            u32 end = (p + 1U) * step;
            u16 low = 0xFFFFU, high = 0U;
            if (p + 1U == pairs) { end = n; }
            for (i = p * step; i < end; i++) {
                u16 v = g_samp[i];
                if (v < low) { low = v; }
                if (v > high) { high = v; }
            }
            g_env[2U * p] = low;
            g_env[2U * p + 1U] = high;
        }
    }

    for (i = 0U; i < n; i++) {
        u32 v = g_samp[i];
        g_spec_samples[i] = (u16)v;
        if (v < mn) { mn = v; }
        if (v > mx) { mx = v; }
        sum += v;
        sum2 += v * v;
    }
    g_spec_n = n;
    g_spec_fs = fs;
    g_spec_seq = g_seq;
    g_spec_ch = g_ch;
    variance_q8 = ((sum2 * n - (u64)sum * sum) * 256ULL) / ((u64)n * n);
    f_mhz = preview_frequency(n, fs, mn, mx);
    bin_begin(2U * pairs, (u8)(flags | SCOPE_FLAG_ENV | SCOPE_FLAG_MEAS));
    for (i = 0U; i < 2U * pairs; i++) { tx_u16(g_env[i]); }
    tx_u16((u16)mn);
    tx_u16((u16)mx);
    tx_u16((u16)(((u64)sum * 16U + n / 2U) / n));
    tx_u16((u16)isqrt_u64(variance_q8));
    tx_u32(fs);
    tx_u32(f_mhz);
    tx_u16((u16)n);
    tx_byte_crc(g_envrv_state);
    tx_byte_crc((u8)(g_fclk_meas != 0U));
    bin_end();
    g_samples += n;
    g_frames++;
}

/* 取一帧并按当前档发出去。trig_only=1 时只发"触发帧"（PROD 2 用）。
 * 返回 0 = 已发（或按触发门控刻意跳过），<0 = 错误码的相反数。 */
static int frame_send(int trig_only)
{
    u32 n, t0, b0;
    u8 flags = 0U;
    int trig_fired;

    /* v2.1 块模式（PROD 2）：每帧前 GCTL.RESET 重新武装一块。
     * RTL 语义：blk=1 时只填 frame_ns 个样本就停写，直到 acq_reset；RESET 不动
     * run/blk，只清 FIFO/帧内位置。所以"一帧 = 一个块"在这里是逐帧成立的。 */
    if ((g_blk_mode != 0U) && (g_preview_frozen == 0U)) { mmio_wr(IDX_GCTL, GCTL_RESET); }

    /* ★ v1.16.0：g_env_req 是"这一帧是预览包络帧"的唯一标志 —— **只有** frame_send
     * 的 ENV 路径置位，frame_grab 只认它。MEAS/FFT/BODE/ETS/deep 直接调 frame_grab，
     * 这个标志恒 0 ⇒ 即使 `ENV 1` 开着，它们也不 arm tap、不发 task 4（非预览
     * 调用者不得启用软核包络）。取完帧立刻清掉，失败路径也不会把它留到下一帧。 */
    g_env_req = ((g_env_on == 1U) ||
                 ((g_env_on == 2U) && (g_ns >= 2U * SCOPE_ENV_PAIRS)
                  && ((g_ns % SCOPE_ENV_PAIRS) == 0U))) ? 1U : 0U;
    n = frame_grab(g_ns);                 /* v2: 取帧 + pst/alm/cnt64 观察（§10b） */
    g_env_req = 0U;

    trig_fired = ((mmio_rd(IDX_TRIG_ST) & 0x1U) != 0U) ? 1 : 0;
    if (trig_only != 0) {
        if (trig_fired == 0) { return 0; }               /* 没触发：这一帧不发 */
        flags |= SCOPE_FLAG_TRIG;
    } else if ((g_trg_en != 0U) && (g_preview_free == 0U)) {
        if (trig_fired != 0) { flags |= SCOPE_FLAG_TRIG; }
    }

    if ((mmio_rd(IDX_ADC_ST) & ADC_ST_OVF) != 0U) { flags |= SCOPE_FLAG_OVF; }

    if (n == 0U) {
        return -(int)ERR_TIMEOUT;                        /* 一个样本都没有 */
    }
    if (n < g_ns) {
        g_short++;
        if (g_env_on == 2U) { return -(int)ERR_TIMEOUT; }
    }

    /* gap 的锚点：**发送开始**时刻 + 本帧字节数（见 §10b frame_note_tx）。
     * ★ 先 tick_poll() 把上一帧/上一条命令攒下的时间账结平：`g_ms` 只在 tick_poll
     *   里前进，而一次 1,024 点 CSV 帧的发送要 ~440 ms。不结账的话，PRE 这种
     *   "连发 n 帧"里每一帧的 t0 都会是**同一个**冻结值，于是 dt=0、gap 被钳成 0，
     *   而后面的 CAP 又会看到一个几百毫秒的假 gap（上板实测：PRE 4 之后 gap=1357 ms）。 */
    tick_poll();
    t0 = g_ms;
    b0 = g_tx_bytes_all;

    if (g_env_on == 2U) {
        g_fmt_eff = 1U;
        frame_bin_measured_env(n, flags);
        if ((g_prod != 0U) && (g_spec_stream != 0U) &&
            ((g_prod == 4U) || (elapsed_ms(g_spec_at) >= SPEC_INTERVAL_MS))) {
            g_spec_at = g_ms;
            spectrum_send();
        }
    } else if (g_env_on == 1U) {
        /* 包络帧只有 LE16 一种宽度（协议 §3.2）：FMT 2/3/5 在 ENV 1 下一律按 FMT 1
         * 的二进制包络发（不是 CSV），**g_fmt_eff 记 1** —— STAT 的 fmt= 会把这次
         * 回落如实报出来（判据要看的是"这一帧到底按哪档编的"，不是"请求过什么"）。 */
        env_build(g_samp, n);
        /* ★ v1.16.0：先算 ARM 参考（上面那行），再用它核对软核 task 4 的结果并按
         * 结论定档（方案 A）：
         *   rv  → g_env 换成软核结果发帧；bad → 保持参考发帧；arm → 参考发帧。
         * 注意：`ENV 1` + `FMT 6` 走 deep_env_capture()，不经过这里；`ENV 1` +
         * `FMT 4/5` 的 CAP 也各自走自己的路径。这里只处理"预览包络帧"。 */
        envrv_finish();
        /* ★ v1.16.0（坑 #35）：预览包络帧**必须**置 `SCOPE_FLAG_ENV`（flags.bit0）。
         * 这个位从 v0.1.0-rebuild 起就漏了：`frame_bin_env()` 只把 flags 原样写进
         * 帧头（不像深包络那样调用方显式带 ENV），而这里传的是 TRIG/OVF 的 flags
         * ⇒ 预览帧是"256 个交错的 MIN/MAX 值，却标成普通 256 点 LE16 帧"。
         * 老界面把它当样点画，看起来像一条乱波形；PC/判据按 `is_env` 分流时更会
         * 直接读错。深包络（FMT 6）那条传了 SCOPE_FLAG_ENV 所以一直是对的。
         * 判据：上板 I 段 + `henv_frame_eq()` 现在都要求这一位。 */
        if (g_fmt != 0U) { g_fmt_eff = 1U; frame_bin_env(SCOPE_ENV_PAIRS, (u8)(flags | SCOPE_FLAG_ENV)); }
        else             { g_fmt_eff = 0U; frame_csv_env(SCOPE_ENV_PAIRS); }
    } else if ((g_fmt >= 2U) && (g_fmt != SCOPE_FMT_DEEP) && (g_fmt != SCOPE_FMT_ETS)) {
        /* v3.3（W1）：新两档。FMT 3 的**唯一**条件 = 这一帧 rvz=ok（软核压出来的流
         * 已经与 ARM 手里的 g_samp 逐点比对过）+ len 非 0 + ns 正好 1024（规格 §3.2
         * 的前提）。任一不成立就回落到 FMT 2 —— 老位流 / 软核没载 zip 镜像 / 短帧 /
         * NS != 1024 全部走这条，**永远不会发一个空 payload 的 RVZ 帧**。 */
#if SCOPE_RVZIP_EN
        /* ★ F2（v1.0.0）：压缩流**不比 FMT 2 小时就不发**。
         *   FMT 2 的 payload 恒为 13+1536 B；RVZ 帧的 payload = 4*len B。
         *   近 Nyquist 的假帧（相邻点满量程跳变、残差位宽拉满）压出来
         *   4*len ≥ 1536 ⇒ 发 RVZ 比发 FMT 2 还长，而且 PC 侧还要走解压。
         *   这种情况**回落发 FMT 2**（g_fmt_eff=2，STAT fmt= 如实报 2，
         *   rvz= 仍是 ok 并带真实 rvzn，所以"为什么回落"在 STAT 里看得见）。
         *   ★ 只影响"发哪一档"，不动 rvz 的校验/解压/逐点比对 —— 本帧的
         *     压缩流本身已经被证明是对的。 */
        if ((g_fmt == 3U) && (g_rvz_state == (u8)RVZ_ST_OK)
            && (g_rvz_words_n != 0U) && (n == RV_ZIP_NS_REQUIRED)
            && ((g_rvz_words_n * 4U) < 1536U)) {
            g_fmt_eff = 3U;
            frame_bin_rvz(n, flags);
        } else
#endif
        {
            g_fmt_eff = 2U;
            frame_bin_pack12(n, flags);
        }
    } else if ((g_fmt == 1U) || (g_fmt == SCOPE_FMT_DEEP)
               || (g_fmt == SCOPE_FMT_ETS)) {
        /* ★ v3.4（W4）：FMT 4（深存储记录）只对 `CAP` 有意义；PRE/PROD 这类"连续
         * 出帧"走到 frame_send 时按 FMT 1 的二进制 LE16 发（g_fmt_eff=1，STAT 里
         * 看得见这次回落），**绝不**把 4 当成"更大的打包档"落进 FMT 2 分支。
         * ★ v3.5（W5A）：FMT 5（ETS 放大视图）同理 —— 它只对 `CAP` 有意义
         * （一条 CAP 做 256 个相位步），`PRE`/`PROD` 走到这里按 FMT 1 发、
         * g_fmt_eff 记 1；`ENV 1` 的那条分支在上面，也按 FMT 1 的包络发。 */
        g_fmt_eff = 1U;
        frame_bin_samples(n, flags);
    } else {
        g_fmt_eff = 0U;
        frame_csv_samples(n);
    }

    frame_note_tx(t0, g_tx_bytes_all - b0);
    g_seq++;
    return 0;
}

/* =============================================================================
 * 10c. v2.1：AWG 频率律 / 编程 / "位流里到底有没有 AWG" 探测
 * -----------------------------------------------------------------------------
 * 频率律的**唯一来源**是 board/awg_dds.sv（同事正在写的那份 RTL），三个事实：
 *   ① 相位**每个 sample_tick 推进一步**，sample_tick = 每次 XADC 转换 = fclk/312；
 *      不除 div，也不除 RATE_DIV（RATE_DIV 只抽点进 FIFO 的样本）。
 *   ② 细调：idx51(REC_DDS) ≠ 0 ⇒ 用它当每拍相位增量，div 完全不参与：
 *        f = inc × fs_conv / 2^32
 *   ③ 粗调：idx51 == 0 ⇒ inc 来自 idx22.div 的常量表（2^32/(2·div)）：
 *        f = fs_conv / (2·div)      div = 1..15  ⇒  fs/30 … fs/2
 *   ⇒ 固件策略：**能精确就精确**（细调写 idx51）；只有请求的频率正好落在粗调
 *   网格上（hz == fs_conv/(2·div) 的整数部分）才走 div-only（idx51 写 0），这样
 *   老/半成品位流只要译码了 idx22 也能出正确频率，且粗调律可被独立验到。
 *
 * ★ 与任务书"increment is applied once per sample tick / div"的差异（如实记录）：
 *   若真按 fs/div 推进、inc 又按 2^32/(2·div) 算，合成频率是 fs/(2·div²)，
 *   与 docs/SPEC_v2_增量.md §3 的 fout = fs/(2·div) 差一个 div 因子，#11 的
 *   "1024 点 = 256 个周期"也凑不出来。RTL 选的是与契约公式一致的那条，本固件
 *   按 RTL 写；**这个差异要报给 lead**（见本条 + docs/协议_v1.md §2.5 第 15 条）。
 * ========================================================================== */

/* DDS 节拍频率：fs_conv = fclk/period。fclk 用**实测值**（g_fclk_meas，与 STAT/FFT
 * 同源），老位流没有 idx42 时才退回常量 —— 这是 11-22 的老坑"拿编译期常数算 DDS"。
 * ★ v3.4（W3）：分母从编译期 312 换成运行时 g_period —— DDS 相位**每个采样节拍
 *   推进一步**，而节拍就是 fclk/period。period=312（缺省）时逐位等于旧值 115,740；
 *   period=104 时 DDS 的转换节拍是 3 倍，`AWG 1000` 才仍然是 1 kHz（而不是 3 kHz）。 */
/* ★ v1.12.0（T5 / SCOPE_NO_AWG）：awg_fs_conv/awg_div_for/awg_inc_coarse 只被
 *   AWG 命令与 BODE 扫频用；产品构建（-ProdMin 定义 SCOPE_NO_AWG）不编这一段。
 *   紧跟着的 frame_fs_hz() 是 MEAS/FFT/ETS **产品功能**共享的，必须留下 ——
 *   所以这里只包函数、不包整节。测试构建（-Host）不带这个宏，代码原样保留。 */
#ifndef SCOPE_NO_AWG
static u32 awg_fs_conv(void)
{
    u32 fclk = (g_fclk_meas != 0U) ? g_fclk_meas : (u32)SCOPE_FCLK_HZ;
    u32 per  = (g_period != 0U) ? g_period : SCOPE_PERIOD_DEF;
    u32 fs   = fclk / per;

    return (fs != 0U) ? fs : 1U;
}
#endif /* SCOPE_NO_AWG */

/* 帧内有效采样率（FFT/BODE 用）：fs_frame = fclk/(period×rate)。
 * ★ v3.4（W3）：分母从编译期 SCOPE_FS_DEN(312) 换成**运行时** g_period（idx64）。
 *   period=104（单通道 3× 节拍）时 fs 是 312 那档的 3 倍；STAT 的 fs= 与
 *   RATE 回包的 fs= 都走这**同一个**式子，免得两条命令对同一个量给出两个数。 */
static u32 frame_fs_hz(void)
{
    u32 fclk = (g_fclk_meas != 0U) ? g_fclk_meas : (u32)SCOPE_FCLK_HZ;
    u32 per  = (g_period != 0U) ? g_period : SCOPE_PERIOD_DEF;

    return fclk / (per * (u32)g_rate);
}

/* 最近的粗调分频：div = round(fs/(2·hz))，钳到 1..15（RTL 的 div 是 4 位）。 */
/* v1.12.0（T5 / SCOPE_NO_AWG）：粗调律是 AWG/BODE 专属，产品构建不编。 */
#ifndef SCOPE_NO_AWG
static u32 awg_div_for(u32 hz, u32 fs)
{
    u32 div;

    if (hz == 0U) { return AWG_DIV_MIN; }
    div = (fs + hz) / (2U * hz);          /* +hz 再整除 = 四舍五入 */
    if (div < AWG_DIV_MIN) { div = AWG_DIV_MIN; }
    if (div > AWG_DIV_MAX) { div = AWG_DIV_MAX; }
    return div;
}

/* 粗调增量：**逐位等于 awg_dds.sv 的常量表**（2^32/(2·div) 向下取整）。
 * 不查表：div 只有 1..15，2^31/div 就是表里的值（host 自测逐档比对过）。 */
static u32 awg_inc_coarse(u32 div)
{
    if ((div < AWG_DIV_MIN) || (div > AWG_DIV_MAX)) { div = AWG_DIV_MIN; }
    return 0x80000000UL / div;
}
#endif /* SCOPE_NO_AWG */

/* =============================================================================
 * ★ v3.8（W5A 收尾，2026-12-01）：ETS 每一步该往 idx71 写多少相位
 * -----------------------------------------------------------------------------
 * 物理（`board/awg_dds.sv` 头注释 + `sim/tb_ets_phase.sv` 17 项）：
 *   ph_out = ph + phase_off ，查表用 ph_out[31:24]，而 ph **每个采样节拍只加 inc**。
 *   所以偏置 d 等价于把波形沿时间轴**提前 d/inc 个采样间隔**（d 是相位 LSB，
 *   inc 是一个采样间隔的相位增量；tb 里 inc=2^24、d=2^30 ⇒ 实测平移 64 个样本，
 *   与 d/inc 逐位相符）。**偏置不进累加器 ⇒ 不改频率。**
 *
 * 要的分辨率是 **1/256 个采样间隔** ⇒
 *       step = inc / 256        （等价于 2^24 / spp，spp = 2^32/inc = 每周期样本数）
 * 自洽性检查（spp=4 ⇒ inc=2^30）：step = 2^22，256 步合计 2^22×256 = 2^30
 *   = 1 个采样间隔；一帧取 4 个样本 ⇒ bin = i×256+k 的时刻 = i + k/256，
 *   1024 个 bin 正好铺满 4 个采样间隔 = 1 个周期 ⇒ `period_bins=1024`、`zero=2`。
 *
 * ★★ 上一版写死 `SCOPE_ETS_STEP = 0x01000000`（= 2^24）的错在哪：
 *   · 那是"每步 1/256 个**周期**"——**永远是 1/256 个周期**，与 spp 无关；换成采样间隔是
 *   · 本板 spp = 2（div=1）…116（1 kHz）⇒ 步长偏大 spp 倍（spp=4 时偏大 4 倍）；
 *   · 后果不是"糊"，而是**每 256 个 bin 走完一个周期、块与块之间错 1/4 周期**
 *     ⇒ 上板 `zero=9…13`、`period_bins=158…228`（= 2×1024/9…13）正是这个特征。
 *   · `docs/决策_ETS_TDC方案.md` §6.9 里那个 "SPAN/(256·spp)" 也多了 SPAN=4：
 *     4 个间隔不是靠"256 步扫过去"拿到的，而是靠**每帧取 4 个样本**拿到的。
 *
 * 三个来源按优先级：
 *   ① `g_awg_inc != 0`：细调路径，idx51 就是相位增量本身；
 *   ② `g_awg_cfg.en` 且 div 有效：粗调路径，RTL 用 div 常量表（idx51 写的是 0，
 *      所以 `g_awg_inc` 是 0 —— 这一步最容易漏，漏了就会 4 倍步长）；
 *   ③ 都没有（`AWG 0` / 从没配过 AWG）：返回 0，调用方各自回落。
 * ========================================================================== */
static u32 ets_eff_inc(void)
{
/* ★ v1.12.0（T5 / SCOPE_NO_AWG）：产品构建没有 AWG/DAC 命令 ⇒ g_awg_* 影子
 *   整块不存在，这一支不编、恒按"没有 AWG"（外部信号）走；测试构建（-Host）
 *   不带这个宏，照旧按影子算 —— 两条路径各自的回报见下面两个分支。 */
#ifndef SCOPE_NO_AWG
    u32 inc = g_awg_inc;

    if (inc == 0U) {
        if ((g_awg_cfg & AWG_CFG_EN) != 0U) {
            inc = awg_inc_coarse((u32)((g_awg_cfg >> 4) & 0x0FU));
        }
    }
    return inc;
#else
    /* ★ 产品构建：没有 AWG 命令 ⇒ 固件从不写 idx22/idx51，DDS 不归我们所有
     *   （awg=0 外部信号）。返回 0 正是三个来源里的第 ③ 档"都没有"：
     *   ets_step_for_awg() 回落到 SCOPE_ETS_STEP、delta=step、align_p=1，与
     *   改造前"从没配过 AWG"的路径**逐位相同**。测试构建（-Host）不带这个宏，
     *   仍然按影子算 —— ETS 的判据覆盖那条路（v1.15.0 起 host 总数 536）。 */
    return 0U;
#endif /* SCOPE_NO_AWG */
}

static u32 ets_step_for_awg(void)
{
    u32 inc = ets_eff_inc();

#ifdef SCOPE_HOST_TEST
    /* v1.4.3 故障注入：见 g_host_ets_step_bad 的注释（自洽性闸门的负判据）。 */
    if (g_host_ets_step_bad != 0U) { return 4194304U / 2U; }
#endif
    if (inc == 0U) { return (u32)SCOPE_ETS_STEP; }
    return (u32)((((u64)inc) + 128ULL) / 256ULL);   /* 四舍五入；u64 不能省 */
}

/* =============================================================================
 * ★★ v3.8（W5A 收尾，第二条）：**减掉"帧与帧之间的整数个采样"**
 * -----------------------------------------------------------------------------
 * 上面那个 step 只解决"帧**内**的 1/256 采样间隔"。但第 k 帧的起点比第 0 帧晚了
 * **整整 1024 个采样**（v3.8 起 ETS 扫描期间不排空 ⇒ 帧是连续的），于是 DDS 相位
 * 白跑了 `1024·inc`：
 *
 *     帧 k 第 i 个样本的相位 = ph0 + (1024k + i)·inc + off_k
 *     我们要的时刻         = i + k/256   （单位：采样间隔）
 *     ⇒ off_k = k·(inc/256) − k·1024·inc = k · delta,  delta = step − 1024·inc
 *
 * ★ v3.9：`delta` 现在只是**标称**的一帧增量（收尾行里还留着，语义改成"如果每帧
 *   正好走 1024 个采样该补多少"）。真正写进 idx71 的量由 ets_next_index() **量出来**
 *   的帧起点算（见下面那三个小函数的头注释）—— 因为真板 FIFO 深 1024、帧间会
 *   丢样本，"1024" 这个数不成立。
 *
 * `delta` 是 32 位自然回绕（phase_off 本来就是 32 位加法），所以这一条**对任意
 * 频率都成立**，不再要求"一帧正好整数个周期"。
 * 两条都必须有：
 *   · 只修 step 不修 delta ⇒ 29106 那档 `1024·inc mod 2^32 ≈ −9.4e7`（≈ −22.5 bin/帧），
 *     255 帧累计漂 ≈ −5.6 个周期 ⇒ 周期数都不对；
 *   · 只修 delta 不修 step ⇒ 回到 old 常量的错（每步 1/256 个**周期**）。
 * ★ 前提是"帧与帧**连续**"（`g_ets_busy` 时不 flush，见 frame_grab）：
 *   只要有一帧被排空过，`1024·inc` 这个补偿量就不成立。
 *   ★ v3.9 之后 `ets_capture()` **每帧都主动排空**（为了拿到精确的帧起点），所以
 *   "连续"这个前提已经被"实测的 idxk − idx0"取代；本函数只剩诊断意义，不要拿它
 *   当补偿量往 idx71 里写（真正写进去的是 ets_capture 里的 `off`）。
 * ★ 没有任何 AWG 时（inc=0）没有相位可言，delta 回落成 step（网格无意义，awg=0）。
 * ========================================================================== */
static u32 ets_delta_for_awg(void)
{
    u32 inc   = ets_eff_inc();
    u32 step  = ets_step_for_awg();
    u32 fadv;

    if (inc == 0U) { return step; }
    fadv = (u32)(((u64)inc) * (u64)SCOPE_ETS_GRAB);   /* 1024·inc，mod 2^32 */
    return step - fadv;                               /* 自然回绕 */
}

/* =============================================================================
 * ★★ v3.9（2026-12-01，真板定位之后）：ETS 帧起点**量出来**，不再假设 1024
 * -----------------------------------------------------------------------------
 * v3.8 的补偿量是 `k·(step − 1024·inc)`，它假设第 k 帧的首样本正好是第 0 帧之后
 * 第 `1024k` 个采样。真板不成立：ADC FIFO 深度就是 1024（board/xadc_sampler.sv 的
 * `FIFO_AW=10`），而 fs ≈ 116.4 kSa/s、一帧 1024 点 = 8.8 ms，帧间开销期间采样器
 * 照样在转换 ⇒ FIFO 满之后 `wr_ovf` **静默丢样本**（RTL：`do_wr = … && !full`，
 * 而 `sample_cnt` 不带这个闸门）。丢几个既是常量偏置又带抖动 ⇒ "第 k 帧首样本比
 * 第 0 帧晚 1024k 个采样"这句话本身是错的。真板 AWG 29106 那档 `period_bins=293/256`、
 * `zero=7/8` 就是它：相位步对、整块在飘（差 ~4 个采样 ≈ 1 个周期）。
 *
 * 正确的时间基是 **idx40 ADC_CNT**：它在 `cap_now` 那一拍 +1，FIFO 满 / 块门控 /
 * 触发不放行都**不影响**它（见 board/xadc_sampler.sv 头注释）⇒ 它就是"第几次转换"。
 * 于是每次取帧之前（**必须**在写 idx71 之前：相位偏置要在那一帧的采样时刻之前就位）
 * 在"FIFO 已空"的前提下读两次 ADC_CNT：两次相同且 level==0 ⇒ 这个窗口里没有新样本
 * 写入 ⇒ 下一个被写进 FIFO 的样本序号就**精确**等于这个读数（不靠猜）。
 * 扫描循环写 `off_k = k·step − (idxk − idx0)·inc`，其中 `(idxk − idx0)` 是**实测**的
 * 采样推进量（u32 自然回绕 ⇒ 乘法溢出正是我们要的 mod 2^32）。
 * 假硬件不丢样本 ⇒ `idxk − idx0 = 1024k` ⇒ off_k 逐位还原成老公式 `k·delta`。
 * ========================================================================== */
#define ETS_DRAIN_MAX 4096U     /* 一次排空最多读这么多次 idx35；超了返回 -1（不死循环） */
#define ETS_IDX_TRIES 8U        /* ets_next_index() 的重试上限 */

/* FIFO 里现在有多少个样本（0..1024）。
 * ★ 为什么不是"从 ADC_ST 里取个数"：idx36 的 bit2 只有"非空"**一位**
 *   （rec_mmio.sv:805 `{29'b0, (adc_level != 0), ovf, full}`），**个数**在 idx37
 *   ADC_LVL（rec_mmio.sv:806 `{21'b0, adc_level}`，高 21 位恒 0）。所以：
 *   · 非空判据用**已有的位段** ADC_ST_LEVEL（rec_capture.h 那个 "0x94 当状态位" 的
 *     坑的正确写法就是它）；
 *   · 个数直接读 idx37 —— RTL 已经零扩展到 32 位，不需要自己造移位/掩码。 */
static u32 ets_fifo_level(void)
{
    if ((mmio_rd(IDX_ADC_ST) & ADC_ST_LEVEL) == 0U) { return 0U; }
    return mmio_rd(IDX_ADC_LVL);
}

/* 把 FIFO 排空到 level == 0。0 = 成功；-1 = 读满 ETS_DRAIN_MAX 还没空。
 * 每次只按"刚读到的 level"弹那么多个，然后**复查** —— 弹的过程中采样器还会写进新
 * 样本（116 kSa/s，弹 1024 个约 0.5 ms ⇒ 多出几十个），所以要循环到真的空。
 * ★ 有界：坏位流（level 恒非 0）下读满 4096 次就返回 -1，交给调用方报超时。 */
static int ets_fifo_empty(void)
{
    u32 reads = 0U;

    for (;;) {
        u32 lvl = ets_fifo_level();
        u32 i;

        if (lvl == 0U) { return 0; }
        for (i = 0U; i < lvl; i++) {
            if (reads >= ETS_DRAIN_MAX) { return -1; }
            (void)mmio_rd(IDX_ADC_DATA);                      /* 只窥视队头 */
            mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_POP));  /* 真弹出（bit2） */
            reads++;
        }
    }
}

/* 在 FIFO **已空**的前提下拿"下一个将被写入的样本序号" = 该帧的时间基。
 * 窗口：c1 → level → c2。两次 cnt 相同且 level==0 ⇒ 整个窗口里既没有样本落进 FIFO、
 * 也没有转换完成 ⇒ 下一个写入的样本序号就是 c2，**精确**（不靠"每帧 1024"这种猜）。
 * 否则说明窗口里刚好来了一拍：先**排空**再重试。★ 重试必须带排空 —— 只重读的话
 * level 会一直是非 0，8 次重试必定全失败，整条 ETS 就会误报超时（真板 116 kSa/s，
 * 一次窗口 ~0.5 µs ⇒ 每一帧都有几个百分点会撞上）。最多 ETS_IDX_TRIES 次。 */
static int ets_next_index(u32 *out)
{
    u32 tries;

    for (tries = 0U; tries < ETS_IDX_TRIES; tries++) {
        u32 c1  = mmio_rd(IDX_ADC_CNT);
        u32 lvl = ets_fifo_level();
        u32 c2  = mmio_rd(IDX_ADC_CNT);

        if ((c1 == c2) && (lvl == 0U)) {
            *out = c2;
            return 0;
        }
        if (ets_fifo_empty() != 0) { return -1; }
    }
    return -1;
}

/* =============================================================================
 * ★★ v3.9（W5A 收尾，第三步）：把每帧的起点**对齐到同一个 residue**
 * -----------------------------------------------------------------------------
 * 为什么光有 `off_k = k·step − (idxk − idx0)·inc` 还不够：
 *   补偿项 `(idxk − idx0)·inc` 只有在它是 **2^32 的整数倍**时才**恒等于 0**；
 *   否则它会把相位挪一个"量化的台阶"。而
 *       (idxk − idx0)·inc ≡ 0 (mod 2^32)  ⟺  (idxk − idx0) ≡ 0 (mod P)
 *   其中 **P = 2^32 / gcd(inc, 2^32) = 2^(32 − v2(inc))**。
 *   粗调档 inc = 2^31/div ⇒ v2 = 31−log2(div)，本板 div=2 ⇒ **inc = 2^30 ⇒ P = 4**：
 *   推进量 mod 4 一旦不为 0，补偿量就是 ±2^30 = **±1/4 周期 = ±256 个 bin** 的跳变
 *   （真板两次上板 dN=266220 vs 266221 就差这 1 个采样，重建周期从 1024 变 512）。
 *   **1 个采样的序号误差 = 1/4 个周期的台阶**，不是小误差 —— 这就是那个"不稳"的来源。
 *
 * 修法（不依赖"序号测得准不准"）：每帧排空之后，如果"下一个样本序号 ≡ idx0 (mod P)"
 * 不成立，就**再丢 1..P−1 个样本**，把这一帧的起点挪到与第 0 帧同一个 residue 上。
 * 于是 (idxk − idx0) 恒为 P 的倍数 ⇒ 补偿项恒 0 ⇒ 网格只由 `k·step` 决定，
 * 序号测不准也不会歪（测错只影响我们丢几个样本，不影响 residue 关系）。
 *
 * 什么时候不做：
 *   · inc 是奇数（v2=0 ⇒ P = 2^32）：residue 对齐等于要求"推进量正好 0"，
 *     不可能做到 ⇒ 直接返回 0，退回"靠 idx 精确"的老路（细调档就属于这一类，
 *     那时 P 很大，本来也不可能对齐）；
 *   · P > ETS_ALIGN_PMAX（64）：丢样本来回等太贵，且细调档的 P 通常极大。
 * ========================================================================== */
#define ETS_ALIGN_PMAX 64U

/* P = 2^(32 − v2(inc))；`inc = 2^30` ⇒ **4**，`inc = 2^31` ⇒ 2，`inc = 2^29` ⇒ 8。
 * P > ETS_ALIGN_PMAX（细调档 inc 通常带奇数因子 ⇒ P 巨大）时返回 1 = **不对齐**，
 * 退回"靠 idx 精确"的老路。★ 不要用"饱和到 PMAX"的写法：那会变成按 64 对齐、
 * 每帧白丢最多 63 个样本（真板实测 dN 266220 → 277440），虽然结果也对，
 * 但帧间开销涨 0.55 ms/帧，没有理由付这个代价。 */
static u32 ets_align_period(u32 inc)
{
    u32 v = 0U;

    if (inc == 0U) { return 1U; }
    while (((inc & 1U) == 0U) && (v < 32U)) {
        inc >>= 1;
        v++;
    }
    if ((v < 27U) || (v > 31U)) { return 1U; }   /* P ≥ 128（含 inc==0 之后的情形） */
    return (1UL << (32U - v));                   /* v=27..31 ⇒ P = 32..2 */
}

/* 把"下一个样本序号"挪到与 idx0 同 residue，**并把对齐后的序号一起返回**。
 * 0 = 成功（或不需要对齐）；-1 = 超时。
 * 每轮：取一次 next（FIFO 已空）→ residue 对了就走；不对就等一个样本并把它丢掉。
 * 最多丢 P−1 个（P ≤ 64），加 ETS_IDX_TRIES 的重试预算，坏位流下必定退出。
 *
 * ★★ v3.11（2026-12-01 夜，真板回归抓到的）：这里**必须**把对齐时的 `nx` 直接交给
 *   调用方当 `idxk`，**绝不能再调一次 `ets_next_index()`**。原因：`ets_align_start`
 *   里那次 `ets_next_index` 与"真正弹第一个样本"之间还会来样本；若中间重读一次，
 *   新到的 1 个样本会让 `nx` 加 1 ⇒ residue 从 0 变 1 ⇒ `(idxk−idx0)·inc` 变成
 *   ±1/4 周期。真板症状极好认：**相邻 bin 交替跳 ±半周期**（`# ETS` 里
 *   `period_bins=4 zero≈500 rms≈1270`，实现在修前一次上板就是这样），因为 residue
 *   在 0/2 之间来回。而"对齐时那个 nx"本身是稳的：之后再来的样本只会排在新样本
 *   后面，我们弹的第一个仍然是 `nx`（FIFO 是先入先出）。 */
static int ets_align_start(u32 idx0, u32 p, u32 *out)
{
    u32 tries;

    if (p <= 1U) { if (out != NULL) { return ets_next_index(out); } return 0; }
    for (tries = 0U; tries < (ETS_ALIGN_PMAX + ETS_IDX_TRIES); tries++) {
        u32 nx = 0U;

        if (ets_next_index(&nx) != 0) { return -1; }
        if (((nx - idx0) % p) == 0U) { if (out != NULL) { *out = nx; } return 0; }
        /* 还没对齐：等来一个样本，弹掉它（等价于把起点往前挪一格） */
        {
            u32 guard = 0U;

            while ((ets_fifo_level() == 0U) && (guard < SCOPE_FIFO_GUARD)) { guard++; }
            if (guard >= SCOPE_FIFO_GUARD) { return -1; }
            (void)mmio_rd(IDX_ADC_DATA);
            mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_POP));
        }
    }
    return -1;
}

/* 反解：相位值 → 第几步（host 假硬件用；0xFFFFFFFF = 这不是任何一步）。
 * 有了 delta，`phase / step` 不再等于 k，只能按"哪一步会写出这个值"搜一遍。
 * 256 次比较，host 自测里总共也就几万次，无关性能。
 * ★ 只有假硬件用它（ARM 侧不需要反解）⇒ 用 `#ifdef` 包起来，
 *   否则 arm-none-eabi-gcc 报 `-Wunused-function`（本工程要求 0 warning）。 */
#ifdef SCOPE_HOST_TEST
static u32 ets_k_of_phase(u32 phase)
{
    u32 delta = ets_delta_for_awg();
    u32 k;

    for (k = 0U; k < SCOPE_ETS_PHASES; k++) {
        if ((u32)(k * delta) == phase) { return k; }
    }
    return 0xFFFFFFFFU;
}
#endif /* SCOPE_HOST_TEST */

/* 细调增量：inc = round(hz × 2^32 / fs)，四舍五入（+fs/2 再整除）。 */
/* ★ v1.12.0（T5 / SCOPE_NO_AWG）：细调/反解/编程/关断（含 awg_program 与
 *   awg_off）是 AWG 命令与 BODE 扫频的实现，产品构建整段不编。
 *   测试构建（-Host）不带 SCOPE_NO_AWG ⇒ 原样保留（host 判据直接调这些函数）。 */
#ifndef SCOPE_NO_AWG
static u32 awg_inc_fine(u32 hz, u32 fs)
{
    u64 num = (((u64)hz) << 32) + ((u64)fs / 2ULL);

    return (u32)(num / (u64)fs);
}

/* 反过来：这个增量在硬件上到底出多少 Hz（四舍五入到 1 Hz）。
 * 回包必须打这个值而不是用户请求值 —— 32 位相位量化会让 1000.0 Hz 变成 999.99…。 */
static u32 awg_f_from_inc(u32 inc, u32 fs)
{
    return (u32)(((((u64)inc) * (u64)fs) + 0x80000000ULL) >> 32);
}

/* 算频率 → 写 idx22 + idx51 → 更新影子。out_* 可为 NULL（BODE 不关心）。
 * mode: 0 = 粗调（只靠 div，idx51 写 0）；1 = 细调（idx51 = 相位增量）。
 * shape: 0 正弦 / 1 三角 / 2 方波 / 3 锯齿（idx22[1:0]，见 board/awg_dds.sv）。 */
static void awg_program(u32 hz, u32 amp, u32 off, u32 shape,
                        u32 *out_div, u32 *out_inc, u32 *out_f, u32 *out_mode)
{
    u32 fs    = awg_fs_conv();
    u32 div   = awg_div_for(hz, fs);
    u32 inc_c = awg_inc_coarse(div);
    u32 inc_f = awg_inc_fine(hz, fs);
    u32 fc    = fs / (2U * div);          /* 粗调网格上最接近的那个频率 */
    u32 inc, f_act, cfg, mode;

    if ((hz != 0U) && (hz == fc)) {
        /* 请求值正好落在粗调网格上：走 div-only（idx51 = 0）。
         * ★ 写 0 而不是写 inc_c：只有 0 才让 RTL 用 idx22.div 的常量表 ——
         *   这是 H4（"写 0 交还软件 DAC"）之外，粗调路径存在的唯一理由。 */
        inc  = inc_c;
        mode = 0U;
    } else {
        inc  = inc_f;
        mode = 1U;
    }
    if (inc == 0U) { inc = 1U; }          /* fs 异常大时的下限，正常不可达 */
    f_act = awg_f_from_inc(inc, fs);

    cfg = AWG_CFG_SHAPE(shape) | AWG_CFG_EN | AWG_CFG_DIV(div)
        | AWG_CFG_AMP(amp) | AWG_CFG_OFF(off) | AWG_CFG_DUTY(AWG_DUTY_DEF);

    /* 先写配置（en/amp/off 就位）再写频率字：反过来的话 DDS 会先用旧 amp 跑几拍。 */
    mmio_wr(IDX_AWG_CFG, cfg);
    mmio_wr(IDX_REC_DDS, (mode == 0U) ? 0U : inc);
    g_awg_cfg = cfg;
    g_awg_inc = (mode == 0U) ? 0U : inc;

    if (out_div  != NULL) { *out_div  = div; }
    if (out_inc  != NULL) { *out_inc  = inc; }
    if (out_f    != NULL) { *out_f    = f_act; }
    if (out_mode != NULL) { *out_mode = mode; }
}

/* `AWG 0`：关 DDS、交还软件 DAC。**两条都要写**（board/awg_dds.sv 头注释）：
 *   idx22.en=0 **且** idx51=0 —— 只清一条，另一条还会让 DDS 拥有 DAC（H4）。
 * 保留 shape/div/amp/off/duty，下一次 `AWG <hz>` 只改频率时人眼还能看出上次的配置。 */
static void awg_off(void)
{
    u32 cfg = g_awg_cfg & ~AWG_CFG_EN;

    mmio_wr(IDX_AWG_CFG, cfg);
    mmio_wr(IDX_REC_DDS, 0U);
    g_awg_cfg = cfg;
    g_awg_inc = 0U;
}
#endif /* SCOPE_NO_AWG */

/* v1.12.0（T5）：位流 AWG 探测只服务 BODE 的 501 判据（fn_bode 调它）。
 * 产品构建同时定义 SCOPE_NO_AWG 与 SCOPE_NO_BODE ⇒ 探测/等待/调试输出整段不编；
 * 测试构建两个宏都没有 ⇒ 原样保留（BODE 判据依赖它）。
 * 为什么条件是"两个都不是"而不是只看 NO_BODE：正常 build 两者同开，但单独
 * -NoAwg 时 BODE 仍在（fn_bode 要调 awg_probe）；单独 -NoBode 时探测没人调用，
 * 留着会被 -Wunused-function 抓住 —— 所以两个条件都要写。 */
#if !defined(SCOPE_NO_AWG) && !defined(SCOPE_NO_BODE)
/* -----------------------------------------------------------------------------
 * "位流里到底有没有 AWG" —— BODE 的 501 判据（AWG 命令自己**不**判，
 * 见 fn_awg 头注释：它只写两个只写寄存器，老位流上写了也是丢弃，回 OK 不撒谎 ——
 * 回包里明确写了 inc/div，硬件在不在由 PLCHK/BODE 判）。
 *
 * ★★ 2026-11-30（v2.5）重写：旧探针误判的**根因**不是"随机失败"，而是它挑了一个
 *    会滞后、还会留残值的观测口，并且配了一个不可靠的等待。
 *
 * 两个观测口的性质（与 RTL 逐条对齐，别再把它们混为一谈）：
 *  ① `idx22` **有读回**（rec_mmio.sv 的 `6'd22`，core_e1 起）：读回拼的就是喂给
 *     awg_dds / 板级 mux 的那 6 个 flop（duty/offset/amp/div/en/shape），bit3 是
 *     空洞。它是**写侧寄存器本身**，没有第二份拷贝 ⇒ 写完再读必然是新值，与
 *     转换/相位/GCTL.run/FIFO 满不满都无关，不可能"过期"。v1 位流没译码 idx22
 *     ⇒ 写被丢弃、读回恒 0。
 *  ② `idx58` 的高字节 = `dac_d` = **DAC 引脚上的锁存字节**（board_top_ps_rec §3c，
 *     v1 里硬接 8'hFF）。它的写脉冲是
 *         wr = awg_valid = (awg_en | tuning != 0) && adc_sample_stb
 *     即**一次 XADC 转换才更新一次**（8.6 us），不是"写 idx22 那一拍"；而且
 *     `awg_off()` 只把 DDS 从 mux 上摘下来，**不重装 dac_d** ⇒ 它留着上一次的值。
 *     上板实证（ts_20261129_193734）：`AWG 1000 0 77` → `pair=0x00004d00`，
 *     紧接着 `AWG 0` → `pair=0x00004d00`（还是 0x4D）；跑完一次 BODE 之后
 *     `pair=0x0000bf94`（扫描最后一个正弦码 0xBF）。
 *
 * 旧探针（v0.3.1）就是"写两次 idx22 → 各等 wait_ms(1) → 读 idx58，判
 * v0==0x00 && v1==0x4D"。两个洞：
 *  · `wait_ms()` 等的是**软件毫秒** `g_ms`，而 `g_ms` 只在 tick_poll() 里走；
 *    命令开头第一次 tick_poll() 会把上一条命令攒下的整段账一次补进 g_ms
 *    （同一类坑 §7.7 已付过账："PLCLK TICK 1000 只等了 553 ms"）。于是**第一次**
 *    wait_ms(1) 可能只等了几个 us —— 短于一个转换周期 ⇒ 读到的是**写之前**那版
 *    dac_d。
 *  · 读到的是"残留"还是"新值"取决于上一条命令：刚复位 / `DAC 0` 之后 dac_d=0x00，
 *    残留刚好等于期望值 ⇒ **假过**；跑过 DDS 之后残留是 0x4D（探针自己最后一次
 *    写的）或 0xBF（扫描最后一个码）⇒ 第一次读既不是 0x00，第二次读又是 0x4D，
 *    "idx58 unchanged" 就是这么来的。
 *  这就是"STOP 之后 BODE 过、MEAS 之后 BODE 501"的真正形状：起作用的是
 *  **本次会话里 DDS 有没有跑过 + 命令开头那次等待等没等到转换**，MEAS 只是
 *  恰好夹在两次 BODE 之间（第二次 BODE 才是第一次碰到残留值的那次）。
 *
 * 现在的判据（两条腿，都不靠猜）：
 *  ① **首选写侧读回**：把 idx22 写成两个不同的字再读回来，两个都对得上 ⇒ 位流
 *     真的译码了 idx22（且读回与写侧同源，见上）。
 *  ② **次选引脚字节**（给"写被译码、但没有读回"的老位流兜底）：写完之后先
 *     **等 idx40(ADC_CNT) 真的前进 ≥2 次**（硬件事件，不是软件毫秒），再读 idx58。
 *     等到了真实转换，读到的就一定是"写之后锁存"的那一版，旧值/写之前的快照
 *     在这个前提下不可能出现。v1 位流这一步读到 0xFF/0xFF ⇒ 老实 501。
 *  ③ 两条都不成立 ⇒ 501 not_impl（位流里真的没有 AWG）。
 *
 * 探针**不写 GCTL.RUN**：上板实测 STOP(run=0) 之后 BODE 照样过 ⇒ 转换不受 RUN
 * 闸门控制（RTL 里 tick 只看 ADC_CTL.en，run 只门 do_wr），所以"采样器不转"
 * 不是本缺陷的原因，也就不用在这里制造 run= 的副作用。
 * 结束**一定** awg_off()：idx22.en=0 + idx51=0，把 DAC 交还软件。
 * 本探测不依赖 §7.1 的那根 DAC→XADC 跳线（idx58 取的是寄存器输出，不是模拟回采）。
 *
 * 诊断构型：`-DSCOPE_BODE_DBG=1` 会在探针动手前打一行 pre、每次读后各打一行
 * （r0/r1）、末尾一行 verdict，字段见 awg_dbg_read()：w=（写下去的字）
 * rb=（idx22 读回） pair=（idx58 原字） dac=（pair 高字节） cnt0/cnt1/dcnt=
 * （idx40 前后与增量） conv=（等转换成功否） run=（GCTL.run 回读）
 * sh_run=（固件影子 g_run）。交付固件里这个宏是 0，一行都不打。
 * -------------------------------------------------------------------------- */
#ifndef SCOPE_BODE_DBG
#define SCOPE_BODE_DBG 0   /* 0 = 交付固件；1 = 只给 -DSCOPE_BODE_DBG=1 的诊断 ELF */
#endif

/* 等 idx40 前进 ≥n 次 = 等 ≥n 个采样节拍（实测 8.6 us/次，2 次 ~17 us）。
 * ★ 上限用**自旋计数**而不是 ms：ms 的账本身可能就是坏的（见上面 wait_ms 那条），
 *   拿它当超时会把"采样器真停了"误判成"等到了"。这里的上限约 20..40 ms，
 *   只有硬件真的不转换才会走到（那时下面的读回判据仍然照样工作）。 */
#define AWG_CONV_SPIN  20000U

static int awg_wait_conv(u32 n, u32 *c_before, u32 *c_after)
{
    u32 c0 = mmio_rd(IDX_ADC_CNT);
    u32 spin;

    *c_before = c0;
#ifdef SCOPE_HOST_TEST
    /* 假硬件没有时间基：等转换 = 让假采样器真的转 n 次（g_host_conv_stall=1 注入"不转"） */
    host_conv_burst(n);
#endif
    for (spin = 0U; spin < AWG_CONV_SPIN; spin++) {
        u32 c = mmio_rd(IDX_ADC_CNT);

        if ((u32)(c - c0) >= n) { *c_after = c; return 1; }
    }
    *c_after = mmio_rd(IDX_ADC_CNT);
    return 0;
}

#if SCOPE_BODE_DBG
/* 一行一次读：w/rb/pair/dac/cnt0/cnt1/dcnt/conv/run/sh_run，全部按名字取值，
 * 与其他回包的前缀（`# `）一致，不会搅乱 PC 侧对 `# BODE ` 的解析。 */
static void awg_dbg_read(const char *tag, u32 wrote, u32 rb, u32 pair,
                         u32 cnt0, u32 cnt1, int conv)
{
    uart_puts("# BODE DBG ");
    uart_puts(tag);
    uart_puts(" w=");
    uart_put_hex(wrote);
    uart_puts(" rb=");
    uart_put_hex(rb);
    uart_puts(" pair=");
    uart_put_hex(pair);
    uart_puts(" dac=");
    uart_put_u32((pair >> 8) & 0xFFU);
    uart_puts(" cnt0=");
    uart_put_u32(cnt0);
    uart_puts(" cnt1=");
    uart_put_u32(cnt1);
    uart_puts(" dcnt=");
    uart_put_u32(cnt1 - cnt0);
    uart_puts(" conv=");
    uart_put_u32((conv != 0) ? 1U : 0U);
    uart_puts(" run=");
    uart_put_u32(mmio_rd(IDX_GCTL) & GCTL_RUN);
    uart_puts(" sh_run=");
    uart_put_u32(g_run);
    uart_nl();
}
#endif

static int awg_probe(void)
{
    u32 base = AWG_CFG_EN | AWG_CFG_SHAPE(AWG_SHAPE_SINE) | AWG_CFG_DIV(1U)
             | AWG_CFG_AMP(0U);
    u32 w0 = base | AWG_CFG_OFF(0x00U);       /* amp=0 ⇒ dac_d 应等于 offset=0x00 */
    u32 w1 = base | AWG_CFG_OFF(0x4DU);       /* amp=0 ⇒ dac_d 应等于 offset=0x4D */
    u32 rb0, rb1, p0, p1;
    u32 c0a, c0b, c1a, c1b;
    int conv0, conv1, ok;
#if SCOPE_BODE_DBG
    u32 ppre, cn0;
#endif

#if SCOPE_BODE_DBG
    /* 探针动手**之前**的现场：残留的 dac_d 是多少、run 是什么 ——
     * 旧探针的假过/误判全从这个"残留值"来。 */
    ppre = mmio_rd(IDX_ADC_PAIR);
    cn0  = mmio_rd(IDX_ADC_CNT);
    uart_puts("# BODE DBG pre pair=");
    uart_put_hex(ppre);
    uart_puts(" dac=");
    uart_put_u32((ppre >> 8) & 0xFFU);
    uart_puts(" cnt=");
    uart_put_u32(cn0);
    uart_puts(" run=");
    uart_put_u32(mmio_rd(IDX_GCTL) & GCTL_RUN);
    uart_puts(" sh_run=");
    uart_put_u32(g_run);
    uart_nl();
#endif

    mmio_wr(IDX_REC_DDS, 0U);                 /* 先确保 DDS 细调不顶着 mux */
    mmio_wr(IDX_AWG_CFG, w0);
    rb0   = mmio_rd(IDX_AWG_CFG);             /* ① 写侧读回 */
    conv0 = awg_wait_conv(2U, &c0a, &c0b);    /* ② 等到 ≥2 次真实转换 */
    p0    = mmio_rd(IDX_ADC_PAIR);
    mmio_wr(IDX_AWG_CFG, w1);
    rb1   = mmio_rd(IDX_AWG_CFG);
    conv1 = awg_wait_conv(2U, &c1a, &c1b);
    p1    = mmio_rd(IDX_ADC_PAIR);

#if SCOPE_BODE_DBG
    awg_dbg_read("r0", w0, rb0, p0, c0a, c0b, conv0);
    awg_dbg_read("r1", w1, rb1, p1, c1a, c1b, conv1);
#endif

    /* ① 写侧读回：bit3 是空洞，其余位逐位对齐（见 rec_mmio 的 6'd22） */
    ok = ((rb0 == w0) && (rb1 == w1)) ? 1 : 0;
    /* ② 兜底：只有"确实等到了转换"时，引脚字节才算证据（否则它就是旧值） */
    if ((ok == 0) && (conv0 != 0) && (conv1 != 0)
        && (((p0 >> 8) & 0xFFU) == 0x00U) && (((p1 >> 8) & 0xFFU) == 0x4DU)) {
        ok = 1;
    }
#if SCOPE_BODE_DBG
    uart_puts("# BODE DBG verdict rb_ok=");
    uart_put_u32((((rb0 == w0) && (rb1 == w1)) ? 1U : 0U));
    uart_puts(" pin_ok=");
    uart_put_u32(((((p0 >> 8) & 0xFFU) == 0x00U)
                  && (((p1 >> 8) & 0xFFU) == 0x4DU)) ? 1U : 0U);
    uart_puts(" ok=");
    uart_put_u32((u32)ok);
    uart_nl();
#endif

    awg_off();                                /* 复原：DAC 交还软件 */
    return ok;
}
#endif /* !SCOPE_NO_AWG && !SCOPE_NO_BODE */

/* =============================================================================
 * 11. 命令处理
 *     约定：fn(argc, argv)，argc **包含** argv[0]（命令名本身，已转大写）。
 *     argv[0] 也可能是别名（STOP/EDGE/FMT），handler 靠它区分语义。
 * ============================================================================= */
static void err_reply(int code, const char *msg)
{
    uart_puts("# ERR ");
    uart_put_u32((u32)code);
    uart_putc(' ');
    uart_puts(msg);
    uart_nl();
    g_errs++;
}

static void ok_begin(void)
{
    uart_puts("# OK ");
}

/* 把触发配置写下去（电平 + 控制）。H5：这两个寄存器都没有读回，只能影子。 */
static void trig_flush(void)
{
    /* 预触发深度（idx47）v1 **不用**：RTL 里它只是配置影子 + PRE_OK 状态位
     * （2026-11-29 起有 RTL，但不做真正的预触发搬移），PRE 命令的语义是
     * "连发 n 帧"，跟这个寄存器无关。这里显式写 0，免得上一颗位流/上次运行
     * 留下的值影响第二轮。
     * （这条写从 state_defaults() 挪过来：state_defaults 必须保持"纯软件状态"，
     *   因为 banner 提前之后它要在**碰 MMIO 之前**调用。） */
    mmio_wr(IDX_TRIG_PRE, 0U);
    /* ★ 2026-11-29 上板前修：FIFO 里是 **16 位左对齐** 码值（XADC 12 位码在 [15:4]，
     * 温度约 0xA1xx），所以阈值也必须左对齐，否则 12 位的 2048 会被当成 0x0800，
     * 一使能触发就立刻命中（真板表现："LVL 2048 一使能就触发"）。
     * 与 SCOPE_ADC_SHIFT 同一口径：阈值 = g_lvl(12 bit) << 4。 */
    mmio_wr(IDX_TRIG_LVL, (g_lvl & 0x0FFFU) << SCOPE_ADC_SHIFT);
    mmio_wr(IDX_TRIG_CTL,
            (g_trg_en != 0U ? TRIG_EN : 0U)
          | (((u32)g_trg_edge & 0x3U) << 2));
}

/* ---- 11.1 HELP ---------------------------------------------------------- */
static int fn_help(int argc, char **argv);

/* ---- 11.2 VER ----------------------------------------------------------- */
static int fn_ver(int argc, char **argv);

/* ---- 11.3 STAT ---------------------------------------------------------- */
static int fn_stat(int argc, char **argv);

/* ---- 11.4 RATE / NS ----------------------------------------------------- */
static int fn_rate(int argc, char **argv);
static int fn_ns(int argc, char **argv);

/* ---- 11.5 ENV（兼 FMT 别名）--------------------------------------------- */
static int fn_env(int argc, char **argv);

/* ---- 11.6 CH / LVL / TRG（兼 EDGE 别名）--------------------------------- */
static int fn_ch(int argc, char **argv);
static int fn_lvl(int argc, char **argv);
static int fn_trg(int argc, char **argv);

/* ---- 11.7 取数：CAP / PRE / PROD（兼 STOP 别名）------------------------- */
static int fn_cap(int argc, char **argv);
/* v3.11（J1）：深包络要写 IROM 描述字（16374..16377）再放行软核 ——
 * 这两个函数定义在 §11.14（RVLOAD 之前），这里先声明（与 fn_cap 同一段）。
 * ★ 为什么要前置：它们在 deep_env_capture()（§11.7b2）里就要用，而 §11.7b2 在
 *   §11.14 之前；不声明的话 GCC 先看到"隐式声明"、后面再看到 static 定义，直接报
 *   "static declaration follows non-static declaration"（已踩）。 */
static void rv_irom_word(u32 addr, u32 w);
static int  rv_hold_enter(void);
static void rv_hold_exit(void);
static int  rv_task_run(u32 task, u32 k_frames, u32 timeout_ms);
/* v1.4.1（A.2）：STAT 的 `denv=` 头（none / img / dispatch）—— 定义在 §11.14
 * （rv_task_run 旁边），STAT 在 §11.7 之前就要用，所以先声明。 */
static const char *deep_env_hdr(void);
/* ★ v1.15.0：STAT 的 `rec=` 面要读 REC 的记录状态（§11.7d），先声明 ——
 * 定义在 §11.7d，STAT（§11.3）在它前面。 */
static void rec_poll_done(void);
static u32  rec_warm_now(void);
static int fn_pre(int argc, char **argv);
static int fn_prod(int argc, char **argv);
/* ---- 11.7d ★ v1.15.0：REC / DEEPWIN（深存储拆成"武装"与"按窗回读"两步）----
 * 定义在 §11.7d（deep_capture / deep_env_capture 之后），这里先声明 —— 它们要
 * 用 §11.7b 的 deep_timeout_ms / adc_prepare / fifo_drain，而那些都在前面
 * 定义；放在命令表之前声明是为了让 CMDS[] 不必关心定义顺序。 */
static int fn_rec(int argc, char **argv);
static int fn_deepwin(int argc, char **argv);

/* ---- 11.8 DAC / AWG ----------------------------------------------------- */
/* ★ v1.12.0（T5 / SCOPE_NO_AWG）：冻结的 DAC/AWG 面在产品构建里不编（命令 404），
 *   所以处理函数的前向声明也一起裁。测试构建（-Host）不带这个宏，原样保留。 */
#ifndef SCOPE_NO_AWG
static int fn_dac(int argc, char **argv);
static int fn_awg(int argc, char **argv);
#endif

/* ---- 11.9 PLCHK（PL 活着没：SYS_ID/SYS_VER + 采集链三件套）-------------- */
static int fn_plchk(int argc, char **argv);

/* ---- 11.10 PLCLK（FCLK0/SLCR 原始值；不碰 MMIO，挂死现场也能查）-------- */
static int fn_plclk(int argc, char **argv);

/* ---- 11.11 MEAS / 11.12 FFT（v2.0 新增的第 17/18 条正式命令）----------- */
static int fn_meas(int argc, char **argv);
static int fn_fft(int argc, char **argv);

/* ---- 11.13 BODE（v2.1 新增的第 19 条；依赖 AWG，实现放在 fft_run 之后）--- */
/* ★ v1.12.0（T5 / SCOPE_NO_BODE）：BODE 是冻结区，产品构建不编（命令 404）。 */
#ifndef SCOPE_NO_BODE
static int fn_bode(int argc, char **argv);
#endif

/* ---- 11.14/11.15 RVLOAD / FEATX（v2.3 的第 20/21 条，软核桥）------------ */
#ifndef SCOPE_NO_RVLOAD
static int fn_rvload(int argc, char **argv);
#endif
/* ★ v1.12.0（T5 / SCOPE_NO_FEATX）：FEATX 只服务 RVLOAD 载入的内置镜像，
 *   产品构建 RVLOAD 已 404 ⇒ 它必然 501，整个命令与 feat10() 一并裁掉
 *   （SCOPE_NO_FEATX 在 scope_v1.h 里缺省跟随 SCOPE_NO_RVLOAD）。 */
#ifndef SCOPE_NO_FEATX
static int fn_featx(int argc, char **argv);
#endif

/* -----------------------------------------------------------------------------
 * 命令表：**表驱动，v1 = 16 条，v2.0 = 18 条，v2.1 = 19 条，v2.2 = 21 条，
 * v1.15.0 = 23 条**（docs/协议_v1.md §2.5 / docs/SPEC_v2_增量.md §2/§5）。
 *   v2.0 加了 `MEAS`（窗内测量）与 `FFT`（帧内频谱），插在 `CAP` 后面 ——
 *   它俩和 `CAP` 一样是"取一帧然后做点事"，排在一起读 HELP 最顺；
 *   v2.1 加了 `BODE`（扫频），**追加在最后**（紧跟 `AWG`，因为它必须先有 AWG；
 *   也守住"只在末尾追加、v1/v2.0 的顺序一个都不动"）。
 *   ★ v1.15.0 加了 `REC` / `DEEPWIN`，插在 `PRE`/`PROD` 之间 —— 理由是它们与
 *     `PRE` 一样是"配置/武装深存储"，而后面 `PROD` 是连续出帧；既有条的**相对
 *     顺序一个都没动**（只在中间插入，不比追加更破坏：HELP 是给人读的，把"武装"
 *     和"连续出帧"分开更重要）。老脚本按名字发命令 ⇒ 插入对它们零影响。
 * v1 的 16 条**名字、顺序、参数个数、回包原文一个都没动**（除了 `LVL` 多了两个
 * 可省略的位置参数，见 §11.6 的 fn_lvl 注释）。
 * 仍然不允许出现：RVLOAD/FEATX（第二轮其他阶段）、THD/CAL/AUTOCAL/WIFI/SD*。
 * 条数口径：16 + MEAS + FFT + BODE + RVLOAD + FEATX + REC + DEEPWIN = **23**；
 *   产品极简构建（-ProdMin 摘 BODE/RVLOAD/FEATX）= **20 条**（AWG/DAC 保留）。
 * 门禁 diag/accept.py 的 CMD_COUNT 由 lead 的发版收口统一改（本文件只保证
 *   `ARRAY_LEN(CMDS)` 与 HELP 输出自洽）。
 * argc = 参数个数（不含命令名）；-1 = 变长（由 fn 自己校验）。
 * help = 一行 ASCII（走串口，不用中文，免得 PC 端编码猜错）。
 * -------------------------------------------------------------------------- */
struct cmd {
    const char *name;
    int         argc;
    const char *help;
    int       (*fn)(int argc, char **argv);
};

static const struct cmd CMDS[] = {
    { "HELP",  0, "list this table",                          fn_help },
    { "VER",   0, "fw/bit/xdc version triple",                fn_ver  },
    { "STAT",  0, "all status in one line",                   fn_stat },
    { "PLCHK", 0, "PL alive: SYS_ID/SYS_VER + ADC chain",     fn_plchk },
    { "PLCLK", -1, "FCLK0/SLCR clk/act/div/sel [+ TICK <ms>]", fn_plclk },
    { "RATE", -1, "<1..256> [104|312] divider + sample period", fn_rate },
    { "NS",    1, "<16..1024> samples per frame",             fn_ns   },
    { "ENV",   1, "<0|1|2> off/envelope/envelope with measurements", fn_env },
    { "CH",    1, "<0|1|2> input channel",                    fn_ch   },
    { "LVL",  -1, "<0..4095> [margin] [0|1] trig/alarm level", fn_lvl },
    { "TRG",  -1, "[0|1] [R|F] trigger on/off, edge",         fn_trg  },
    /* ★ v1.3.2（A1）：argc 从 0 改成 -1 —— `CAP` 多了**一个可选参数 `t`**
     * （"FMT 4 下等真硬件触发"）。这是参数不是新命令：命令表仍是 21 条。
     * 为什么必须是可选参数而不是第 22 条命令：21 条是契约的一部分（PC 侧 HELP
     * 解析、离线判据都在数），而"要不要等触发"本来就是 CAP 的一个开关。 */
    { "CAP",  -1, "capture one frame ([t] = FMT4 wait real trigger)", fn_cap },
    { "MEAS",  0, "measure min/max/vpp/mean of one frame",    fn_meas },
    { "FFT",  -1, "[128|256|512|1024] | STREAM 0/1 | SNAP seq", fn_fft },
    { "PRE",   1, "<0..127> frames; 0 = wait trigger, one frame", fn_pre  },
    /* ★ v1.15.0：第 22/23 条 —— 深存储拆成"武装/冻结"与"按窗回读"两步。
     * 为什么不是把 `CAP` 扩参：`CAP` 的语义是"取一帧（或一段）然后**发出去**"，
     * 而 REC 要的是"武装完立刻返回、之后按窗口读"（GUI 记录页边采边看）；
     * 两者失败面/阻塞性完全不同，混进一个命令会让老脚本的 `CAP` 多出不确定行为。
     * 为什么 DEEPWIN 紧跟在 REC 后面：读 HELP 时"先武装、再按窗读"最顺，
     * 而且它们共用同一份记录状态（§1.4c）。 */
    { "REC",  -1, "<0..127> [t] [w] arm deep record (t=real trigger, w=block)", fn_rec },
    { "DEEPWIN", -1, "<start> <len 16..8192> read a window of the frozen record", fn_deepwin },
    { "PROD", -1, "<0..4> stop/free/normal/auto/single",  fn_prod },
    /* ★ v1.12.0（T5）：冻结区命令在**产品极简构建**里整行不编（输入它们 = 404
     *   no_such_cmd，与 RVLOAD 在 v1.10.0 的处理同一种做法）；HELP 也随之只列
     *   产品真正有的命令。测试构建（-Host）不带任何产品开关 ⇒ 21 条原样保留。 */
#ifndef SCOPE_NO_AWG
    { "DAC",   1, "<0..255> software DAC (clears REC_DDS+en)", fn_dac  },
    { "AWG",  -1, "<hz> [amp] [off] [0-3|sin|tri|sq|saw]",    fn_awg  },
#endif
#ifndef SCOPE_NO_BODE
    { "BODE", -1, "[4..256] ARM sweep, 12 default OR <n> auto + auto (PL)", fn_bode },
#endif
#ifndef SCOPE_NO_RVLOAD
    { "RVLOAD", -1, "[hex...] load IROM + start the RV soft core", fn_rvload },
#endif
#ifndef SCOPE_NO_FEATX
    { "FEATX",  0, "compare 10 softcore features with ARM (mismatch)", fn_featx },
#endif
};

/* 别名：不占命令表位（v1 硬上限 16 条），但用户输入的这三个名字都要能用。
 * 分派时 argv[0] 保持**用户输入的名字**，handler 靠它区分语义。 */
struct alias {
    const char *name;
    const char *target;
};

static const struct alias ALIASES[] = {
    { "STOP", "PROD" },     /* STOP        == PROD 0 */
    { "EDGE", "TRG"  },     /* EDGE R|F    == TRG <保持开关> R|F */
    { "FMT",  "ENV"  },     /* FMT 0..6   == 输出档 CSV/LE16/12bit/RVZ/DEEP/ETS/DEEPENV */
};

/* -------------------------------- 11.1 HELP ------------------------------ */
static int fn_help(int argc, char **argv)
{
    unsigned i;

    (void)argc;
    (void)argv;
    for (i = 0U; i < ARRAY_LEN(CMDS); i++) {
        uart_puts("# HELP ");
        uart_puts(CMDS[i].name);
        uart_putc(' ');
        uart_puts(CMDS[i].help);
        uart_nl();
    }
    for (i = 0U; i < ARRAY_LEN(ALIASES); i++) {
        uart_puts("# HELP ");
        uart_puts(ALIASES[i].name);
        uart_puts(" (alias of ");
        uart_puts(ALIASES[i].target);
        uart_puts(")");
        uart_nl();
    }
    return 0;
}

/* -------------------------------- 11.2 VER ------------------------------- */
static int fn_ver(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    uart_puts("# VER fw=");
    uart_puts(SCOPE_FW_VER);
    uart_puts(" bit=");
    uart_puts(SCOPE_BIT_TAG);
    uart_puts(" xdc=");
    uart_puts(SCOPE_XDC_VER);
    uart_puts(" live=1 spec=1");
    uart_nl();
    return 0;
}

/* 组装 v2 STAT 尾字段用的小工具：**不引入 printf**，只做十进制/字面量拼接。
 * 为什么要"先拼后发"：尾字段必须整段原子地交给 uart_puts（一次调用），
 * 否则 PC 侧可能在两个字节之间抓包、看到半行（SPEC_v2 §1 的硬要求）。 */
static char *fmt_str(char *p, const char *s)
{
    while (*s != '\0') { *p++ = *s++; }
    return p;
}

static char *fmt_num(char *p, u32 v)
{
    char b[11];
    int i = 0;

    if (v == 0U) { *p++ = '0'; return p; }
    while ((v != 0U) && (i < 11)) {
        b[i++] = (char)('0' + (char)(v % 10U));
        v /= 10U;
    }
    while (i > 0) { *p++ = b[--i]; }
    return p;
}

/* 有符号十进制（BODE 的 re/im 可以为负；幅度 ≤ 2.1e6，不会碰到 INT32_MIN 的
 * "取负溢出"边界）。与 fmt_num 一样只往调用者的缓冲里写，不发串口。 */
/* ★ v1.12.0（T5 / SCOPE_NO_BODE）：只有 BODE 的 re=/im= 用有符号打印；产品构建
 *   不编 BODE ⇒ 这里也不编，否则 -Wunused-function 会报一条（测试构建保留）。 */
#ifndef SCOPE_NO_BODE
static char *fmt_snum(char *p, s32 v)
{
    if (v < 0) {
        *p++ = '-';
        return fmt_num(p, (u32)(-v));
    }
    return fmt_num(p, (u32)v);
}
#endif /* SCOPE_NO_BODE */

/* 固定 8 位小写十六进制（**不带** 0x）：给 STAT/FEATX 的尾字段缓冲用。
 * 需要 0x 前缀的地方由调用者自己拼（uart_put_hex 是直接发串口的版本）。 */
static char *fmt_hex8(char *p, u32 v)
{
    static const char hx[] = "0123456789abcdef";
    int i;

    for (i = 7; i >= 0; i--) { *p++ = hx[(v >> (unsigned)(i * 4)) & 0xFU]; }
    return p;
}

/* -------------------------------- 11.3 STAT ------------------------------
 * 必须出现：fclk/fshw/fs/rate/ns/ch/trg/lvl/cnt/ovf/run（SPEC §3），**顺序不动**。
 *   fclk = **实测值**（§5b 同一窗口的 idx42 差分）；只有老位流没有 idx42 时
 *          才退回 SCOPE_FCLK_HZ 兜底常量；
 *   fshw = **实测值**（§5b 的 idx40 差分）—— 不再是 SCOPE_FS_HW 那个常量；
 *   fs   = fclk/period/rate，用**同一个实测 fclk** 现算（不一半实测一半常量）；
 *   判据：每样本拍数（Δidx42/Δidx40）与 312 偏差 >2%，或老位流下 fshw 与
 *   fclk/(312*rate) 偏差 >2%（还没测到 / 计数字段不可信）⇒ 追加 fsbad=1。
 * env/fmt 是本固件自己的档位（"全部状态"的一部分，S4 按名字取即可），位置不变。
 * 追加字段（fsbad / dbg）一律排在**最后**：PC 侧按名字取值，但顺序变了容易被误读。
 * dbg=<ADC_ST 十六进制>/<ADC_LVL 十进制>：一眼看出 FIFO 满/溢出/还有多少样本。
 * ★ v2.0 追加的七个字段**只能**在 dbg 之后、且顺序固定：
 *   duty gap alm almn pst cnt64h cnt64l。每个量的定义见 §10b 与 docs/
 *   SPEC_v2_增量.md §1；这里只重复三条最容易混的：
 *     · duty 是"最近 ~1 s 交给 TX 的字节折算成的链路忙比例"（整数 %，不是浮点）；
 *     · gap 是"上一帧末字节 → 本帧首字节"的空闲毫秒，用字节数+线速回推发送时长；
 *     · pst 只在"帧捕获期间 ADC_ST.ovf 置过位"时 +1，粘滞、永不清零。
 * ★ v2.1 再在**最后**追加 ` blk=<0|1>`（块门控影子，判据 #2）：只追加、前面
 *   七个字段的顺序一个都不动；`PROD 2` 之后它是 1，`PROD 1`/`STOP`/`CAP` 之后回 0。 */
static int fn_stat(int argc, char **argv)
{
    u32 cnt, st, lvl, blk;
    /* ★ v3.1：从 224 加到 320 —— 尾部又多了 pux=/puxe=/puxr= 三个十进制字段
     * （最坏各 10/10/6 位 = 26 位 + 3 个键名 17 B + 空格），
     * 原来 224 的最坏占用已经 ~195 B，再加 47 会越界。这只是栈上缓冲，
     * 不动任何字段顺序/含义。
     * ★ W7：再加 4 个尾字段（rvz=/rvzn=/rvzc=/rvzf=，最坏
     *   " rvz=badcrc rvzn=1024 rvzc=ffffffff rvzf=16383" ≈ 51 B）⇒ 320 → 384。
     * ★ v3.11（J1）：末尾再加 ` denv=<none|img>/<buckets>`（最坏 " denv=none/1024"
     *   = 15 B）⇒ 384 → 400（留够）。
     * ★ J2-B（2026-12-02）：末尾再加 ` bauto=<st>/<ndone>/<n>`（最坏
     *   " bauto=31/255/256" = 17 B）⇒ 400 → 448。
     * ★ v1.15.0：末尾再加 ` rec=<armed>/<warm>/<done>/<early>/<trig>`
     *   （最坏 " rec=1/1/1/1/65535" = 18 B）⇒ 448 → 512（留够，不精打细算）。
     * ★ v1.16.0：末尾再加 ` envrv=<none|arm|rv|bad>`（最坏 " envrv=bad" = 10 B）。
     *   512 的最坏占用约 393 B，仍留 100+ B 余量，不再扩栈。 */
    char tail[512];
    char *p = tail;

    (void)argc;
    (void)argv;
    cnt = mmio_rd(IDX_ADC_CNT);
    st  = mmio_rd(IDX_ADC_ST);
    lvl = mmio_rd(IDX_ADC_LVL);
    /* ★ cnt64h 的观察点就在这：先看这次读到的 cnt 是否比上次小（回绕），
     *   再把它**同一次读到的值**打成 cnt64l —— 所以两者逐位相等（#101）。 */
    cnt64_observe(cnt);
    /* ★ W7（2026-12-01）：这里原来还有两笔"影子同步"写
     *     mmio_wr(IDX_ALM_ST, …) / mmio_wr(IDX_PST_CNT, g_pst)
     * 指向 idx32/33。v2.0 的 RTL 从没译码这两个号（写丢弃），所以它们一直是空操作；
     * 但 W7 位流把 **idx32 的写译成了"武装 tap"**（规格 §2.1：值任意）⇒ 一次 STAT
     * 就会武装 tap。下一次 frame_grab 的 fifo_flush_stale() 在 rvz_arm() **之前**
     * 弹出 1024 个陈旧样本（FIFO 满时正好 1024）⇒ tap 录满、冻出一帧旧数据并发布，
     * ARM 随后读到它 ⇒ rvz=badcmp。这正是本函数上面那条"武装必须在排空之后"的
     * 顺序要求被从背后破坏掉的方式，所以这两笔写必须删（docs/寄存器表_v1.md §10.5
     * 早就写明"若 RTL 把 idx32/33 的写也译码，必须先删掉这两笔写"）。
     * 老位流上这两个号写进去本来就被丢弃 ⇒ 删除对老位流零影响；STAT 的字段顺序/
     * 数值也一个都没动（alm/almn/pst 三个尾字段仍然来自软件影子 g_alm/g_almn/g_pst）。 */

    uart_puts("# STAT fclk=");
    /* ★ fclk 现在是**实测值**（idx42 自由运行拍数 / 同一窗口的时长），
     *   不是 SCOPE_FCLK_HZ 那个常量 —— 常量只在新位流不可用时兜底。
     *   这样 fclk/312 与 fshw 来自同一次测量，"相等"才是真的相等。 */
    uart_put_u32((g_fclk_meas != 0U) ? g_fclk_meas : (u32)SCOPE_FCLK_HZ);
    uart_puts(" fshw=");
    uart_put_u32(g_fshw_meas);         /* ★ 实测（0 = 还没测到/不可信） */
    uart_puts(" fs=");
    /* fs 理论值也按**同一个实测 fclk** 算，别一半实测一半常量。
     * ★ v3.4（W3）：分母 = **period × rate**（period 来自 idx64，运行时可改）。
     *   period=104 时 fs 是 312 那档的 3 倍；`fshw=` 是实测的转换率，会自己
     *   跟着 period 走，两条是**独立证据**（理论/实测应当相等）。 */
    uart_put_u32(((g_fclk_meas != 0U) ? g_fclk_meas : (u32)SCOPE_FCLK_HZ)
                 / (((g_period != 0U) ? g_period : SCOPE_PERIOD_DEF)
                    * (u32)g_rate));
    uart_puts(" rate=");
    uart_put_u32(g_rate);
    uart_puts(" ns=");
    uart_put_u32(g_ns);
    uart_puts(" ch=");
    uart_put_u32(g_ch);
    uart_puts(" trg=");
    uart_put_u32(g_trg_en);
    uart_puts(" lvl=");
    uart_put_u32(g_lvl);
    uart_puts(" cnt=");
    uart_put_u32(cnt);
    uart_puts(" ovf=");
    uart_put_u32(((st & ADC_ST_OVF) != 0U) ? 1U : 0U);
    uart_puts(" run=");
    uart_put_u32(g_run);
    uart_puts(" env=");
    uart_put_u32(g_env_on);
    uart_puts(" fmt=");
    /* ★ v3.3（W1）：打 **g_fmt_eff**（最近一帧实际用的档），不是请求档 g_fmt。
     * 这样"FMT 3 但本帧没有压缩流 ⇒ 回落 FMT 2"在 STAT 里直接看得见；
     * 0/1 两档下 g_fmt_eff 恒等于 g_fmt，老判据/老夹具一个数都不变。 */
    uart_put_u32(g_fmt_eff);
    if (fs_meas_bad() != 0) { uart_puts(" fsbad=1"); }
    uart_puts(" dbg=");
    uart_put_hex(st);
    uart_putc('/');
    uart_put_u32(lvl);

    /* ---- v2.0 尾字段（docs/SPEC_v2_增量.md §1，顺序冻结）------------------
     * ` duty=<pct> gap=<ms> alm=<0|1> almn=<n> pst=<n> cnt64h=<h> cnt64l=<l>`
     * 七个字段全部来自 §10b 的观察量，STAT 不现场测量、不阻塞。
     * 整段先拼进 tail 再**一次** uart_puts：PC 侧不会抓到半行。
     * cnt64l 打的就是上面那一次读到的 cnt（不是重新读的），保证逐位相等。
     * ★ v2.1 在**最后**追加 ` blk=<0|1>`（块门控影子，判据 #2）：只追加、不动前七个
     *   的顺序。取"idx38 的读回 bit3 OR 软件影子"：rec_mmio 2026-11-29 起 idx38
     *   读回只给 bit3（新位流），老位流读 0 时退回 g_blk（软件影子）。 */
    p = fmt_str(p, " duty=");   p = fmt_num(p, g_duty_pct);
    p = fmt_str(p, " gap=");    p = fmt_num(p, g_gap_ms);
    p = fmt_str(p, " alm=");    p = fmt_num(p, (g_alm != 0U) ? 1U : 0U);
    p = fmt_str(p, " almn=");   p = fmt_num(p, g_almn);
    p = fmt_str(p, " pst=");    p = fmt_num(p, g_pst);
    p = fmt_str(p, " cnt64h="); p = fmt_num(p, g_cnt64_h);
    p = fmt_str(p, " cnt64l="); p = fmt_num(p, cnt);
    p = fmt_str(p, " blk=");
    blk = (((mmio_rd(IDX_ADC_CTL) >> ADC_CTL_BLK_SHIFT) & 1U) != 0U) ? 1U : 0U;
    p = fmt_num(p, blk | ((g_blk != 0U) ? 1U : 0U));
    /* ★ v2.3 尾字段（**整行最后**，判据 #19/#20 的输入）：
     *   rv= 软核 magic（0x53434f50；老位流读 0 → 判据 SKIP，不是 FAIL）
     *   plseq= 软核发布帧序号（每次发布 +1；两次 STAT 之间应增长 = #20）
     *   featver= 软核特征版本（固化 0x46540000 / RVLOAD 载入 0x46540001 = #22） */
    p = fmt_str(p, " rv=0x");
    p = fmt_hex8(p, mmio_rd(IDX_RV_MAGIC));
    p = fmt_str(p, " plseq=");
    p = fmt_num(p, mmio_rd(IDX_PLSEQ));
    p = fmt_str(p, " featver=0x");
    p = fmt_hex8(p, mmio_rd(IDX_FEATVER));
    /* ★ v2.5 尾字段（**只追加在整行最后**，前面所有字段/顺序一个都不动）：
     *   urx=  开机以来从 UART1 RX FIFO 读出的总字节数
     *   urxe= RX 溢出(OVER)+帧错误(FRAMING) 次数（ISR 的 W1C 位）
     *   urxr= 最近 1000 ms 的字节/秒（窗口量；0 = 这一秒一个字节都没收到）
     * 判读（写在 §1.9）：
     *   urxr≈0 ⇒ RX 引脚没信号；urxr 几万且无可打印行 ⇒ 悬空收噪声；
     *   发 HELP\r\n 能回 # HELP ⇒ 交互式通道成立。
     * ★ 只追加，不改变老字段的任何含义：老抓包/老夹具按名字取字段，多三个
     *   k=v 不影响解析；任何"整行完全相等"的判据才会炸（本仓的 accept.py 按
     *   名字取，不整行比）。 */
    p = fmt_str(p, " urx=");  p = fmt_num(p, g_urx_bytes);
    p = fmt_str(p, " urxe="); p = fmt_num(p, g_urx_err);
    p = fmt_str(p, " urxr="); p = fmt_num(p, g_urx_rate);
    /* ★ v3.1 尾字段（**只追加在整行最后**，前面的字段一个都不动）：
     *   pux=   UART0(EMIO→A16/A17, J8 那个口) 开机以来收到的总字节数
     *   puxe=  该口的 RX 溢出(OVER)+帧错误(FRAMING) 次数
     *   puxr=  该口最近 1000 ms 的字节/秒
     * 为什么叫 pux：urx 已经被 UART1 占了，老抓包/老夹具/accept.py 都按名字取
     *   ` urx=`；改老名字会直接掀翻八份夹具的解析。p = PL side，前缀区分两个口。
     * 判读与 urx 完全同构（见 §1.9）：puxr≈0 ⇒ J8 的 RX 没信号（没接/接错/被拉死）
     * ⇒ 或 UART0 的门没开（上板第一件事看 banner 后面那行 `# UART0 emio ok`）；
     * puxr 几万且无可打印行 ⇒ 悬空收噪声；能回 "# HELP" ⇒ 第二通道成立。
     * ★ 门没开 / 编译期关掉时这三个恒 0（不是"读不到"，是**故意不碰**）。 */
    p = fmt_str(p, " pux=");  p = fmt_num(p, g_rx[URX_PORT_EMIO].bytes);
    p = fmt_str(p, " puxe="); p = fmt_num(p, g_rx[URX_PORT_EMIO].err);
    p = fmt_str(p, " puxr="); p = fmt_num(p, g_rx[URX_PORT_EMIO].rate);
    /* ★ W7 尾字段（**只追加在整行最后**，前面所有字段名/顺序一个都不动）：
     *   rvz=  最近一帧的 W7 结论：none/ok/badcrc/badcmp/badlen/skip
     *         none  = 老位流（idx33 != 0x525A0001），W7 一个字节都不碰
     *         ok    = 软核压 → ARM 解压 → 与**同一帧**逐点 1024/1024 相等
     *         badcrc= 拉回来的流 CRC32 与 idx31 不符（链路/结果区坏了）
     *         badcmp= CRC 自洽但解压结果 != ARM 原始帧（软核/编码器不一致）
     *         badlen= len 为 0/超 1024，或流头/位宽不成立（解压负码见 g_rvz_drc）
     *         skip  = 有 W7 但这一帧没走（NS != 1024 / 短帧 / 软核没发布）
     *   rvzn= 压缩流字数 len（字节数 = 4*rvzn）
     *   rvzc= idx31 的 CRC32（硬件发布值，8 位小写十六进制，与 FEATX 的 rv= 同格式）
     *   rvzf= 压缩率千分数 = 1000*len*4/2048（压缩后字节占原始 2048 B 的千分比；
     *         552 B 的正弦帧 ⇒ 269，不是"占 4096 B 的百分比"）
     *   rvzs= 最后一次读到的 idx32 原值（诊断：bit0 ready bit1 done bit2 err
     *         bit3 drop [15:8] pub_cnt [31:16] tap_seq）—— 判"软核没压"要它
     * 无 W7 时固定 none/0/00000000/0/00000000 —— PC 侧按名字取，缺字段比错值更难查。 */
#if SCOPE_RVZIP_EN
#ifndef SCOPE_NO_RVZ   /* v1.9.0 T2: 产品构建不再报 rvz* 五个字段 */
    p = fmt_str(p, " rvz=");
    p = fmt_str(p, rvz_names[(g_rvz_state < (u8)ARRAY_LEN(rvz_names))
                             ? g_rvz_state : (u8)RVZ_ST_NONE]);
    p = fmt_str(p, " rvzn="); p = fmt_num(p, g_rvz_words_n);
    p = fmt_str(p, " rvzc="); p = fmt_hex8(p, g_rvz_crc);
    p = fmt_str(p, " rvzf="); p = fmt_num(p, g_rvz_frac1000);
    p = fmt_str(p, " rvzs="); p = fmt_hex8(p, g_rvz_st);
#endif
#else
    p = fmt_str(p, " rvz=none rvzn=0 rvzc=00000000 rvzf=0 rvzs=00000000");
#endif
    /* ★ v3.4（W3）尾字段（**只追加在整行最后**，前面所有字段名/顺序一个都不动）：
     *   period= 当前采样节拍（idx64）：312 = 三通道 / 104 = 单通道 3× 速率。
     *   与 `fs=` 的分母同源（fs = fclk/period/rate）；`fshw=` 是**实测**值，
     *   period 改了它会自己跟着变 —— 两者相等才是"节拍真的生效"的证据。 */
    p = fmt_str(p, " period=");
    p = fmt_num(p, (g_period != 0U) ? g_period : SCOPE_PERIOD_DEF);
    /* ★ v3.11（J1）尾字段（**整行最后**，前面所有字段名/顺序一个都不动）：
     *   denv=  全深度包络（FMT 6）的现状，**一个 token**（`<hdr>/<buckets>`）：
     *     none/0    = IROM 里没有能跑深包络的镜像（idx55 既不是 0x46540002，
     *                 也不是带 bit4 的 0x46540003）
     *     img/0     = 深包络专用镜像在位，但还没扫过一次
     *     img/1024  = 上一次成功的扫描真的发布了 1024 个桶
     *     dispatch/1024 = 常驻分派器在位（task 2 就是深包络），同样报桶数
     *   为什么用 `/` 而不是两个字段：这一行已经有 30 个 k=v，PC 侧按名字取；
     *   一个 token 就够了，而且"镜像/桶数"天然是同一件事的两个面。
     *   ★ 它必须排在 `period=` **之后**：`period` 从来是最后一个字段这条契约
     *   只在 v3.10 及以前成立，v3.11 起"最后一个字段"= `denv=`（协议 §2.5-3 已改）。
     * ★ v1.4.1（A.2）：头从两态改成三态 —— 只认 RV_DEEP_FEATVER 会把**常驻分派器**
     *   说成 `none`，而分派器明明能跑 FMT 6（task 2）：现场就会看到"denv=none 却
     *   真出了 1024 个桶"这种自相矛盾的自述。见 deep_env_hdr()。 */
    p = fmt_str(p, " denv=");
    p = fmt_str(p, deep_env_hdr());
    p = fmt_str(p, "/");
    p = fmt_num(p, g_denv_buckets);
    /* ★ J2-B 尾字段（**整行最后**，前面 30 来个字段的名字/顺序一个都不动）：
     *   bauto=<st>/<ndone>/<n>
     *   st    = IDX_BODE_ST 的低 8 位（bit0 busy / bit1 done / bit2 cfg_err /
     *           bit3 pop_err / bit4 stall_err），十进制 —— 与 `BODE auto` 的错误
     *           分类同一份来源，STAT 里看到 8/16 就知道上次为什么没跑完；
     *   ndone = 已完成点数；n = 本次（或上次）arm 的点数（IDX_BODE_N）。
     * 老位流没有 idx72..78 ⇒ 读回全 0 ⇒ `bauto=0/0/0`，固定形状、PC 侧不必判"缺字段"。
     * ★ 为什么放最后：STAT 的"最后一个字段 = denv=" 只从 v3.11 起成立；这里**再往后**
     *   追加一个，前面所有字段（含 denv=）的相对顺序逐字未动。 */
    {
        u32 bst = mmio_rd(IDX_BODE_ST);

        p = fmt_str(p, " bauto=");
        p = fmt_num(p, bst & 0xFFU);
        p = fmt_str(p, "/");
        p = fmt_num(p, BODE_ST_NDONE(bst));
        p = fmt_str(p, "/");
        p = fmt_num(p, mmio_rd(IDX_BODE_N) & 0x1FFU);
    }
    /* ★ v1.15.0 尾字段（**整行最后**，前面所有字段名/顺序一个都不动）：
     *   rec=<armed>/<warm>/<done>/<early>/<trig> —— `REC` 深记录的状态五元组，
     *   五个面说的是**同一条记录的一生**（拆成五个 k=v 会把这一行再撑长 20 B，
     *   而 PC 侧按 token 取再 split 足够）：
     *     armed = 已武装、还没 done（REC 非阻塞返回后为 1）；
     *     warm  = pre 历史已攒够（feed 路径现算 idx40 差分；fallback 路径 arm 即 1）；
     *     done  = 记录已冻结 ⇒ `DEEPWIN` 可读；
     *     early = 触发早于预热完成（pre 段可能含旧数据；只对 mode=t 有意义）；
     *     trig  = idx70 trig_ptr 的低 16 位（与 CAP 回包 `trig=` 同口径，满环会回绕）。
     * ★ 这里调 rec_poll_done()：它把"第一次看到 done"这件事锁存下来（early 的
     *   基准是触发那一刻的 idx40，事后重算永远是 0）。STAT 因此**可能**在这一行
     *   写回 TRIG_CTL 收闸门 —— 只发生在"t 模式记录刚 done"的那一次，且与
     *   REC 阻塞版收尾写的是同一个字。 */
    rec_poll_done();
    p = fmt_str(p, " rec="); p = fmt_num(p, (g_rec_armed != 0U) ? 1U : 0U);
    p = fmt_str(p, "/");     p = fmt_num(p, rec_warm_now());
    p = fmt_str(p, "/");     p = fmt_num(p, (g_rec_done != 0U) ? 1U : 0U);
    p = fmt_str(p, "/");     p = fmt_num(p, (g_rec_early != 0U) ? 1U : 0U);
    p = fmt_str(p, "/");     p = fmt_num(p, mmio_rd(IDX_DEEP_ST) >> 16);
    /* ★ v1.16.0 尾字段（**整行最后**，`rec=` 之后；前面 32 个字段的名字/顺序/数值
     * 逐字节不变）：
     *   envrv=<none|arm|rv|bad> —— 最近一个**预览包络帧**（ENV 1 的 CAP/PRE/PROD）
     *   走的是哪条路：
     *     none = 还没发过 ENV 帧，或 `ENV 0` 刚写下去（初始值）；
     *     arm  = 这一帧用 ARM 参考发的（老位流无 bit5 / 镜像不是分派器 / NS!=1024 /
     *            短帧 / 软核失败或超时 / RVZ 或 FEATX 占了 tap）；
     *     rv   = 软核 task 4 的结果与 ARM 参考 128/128 逐桶相等 ⇒ 帧体用软核结果；
     *     bad  = 软核结果与参考不等 ⇒ 帧体回落 ARM 参考（不静默发错值）。
     *   ★ 非预览命令（MEAS/FFT/BODE/ETS/deep 的取帧）不动它；`FMT 6` 的 CAP 也不动
     *   （它走自己的 deep_env_capture，不发预览包络帧）。 */
    p = fmt_str(p, " envrv=");
    p = fmt_str(p, envrv_names[(g_envrv_state < (u8)ARRAY_LEN(envrv_names))
                               ? g_envrv_state : (u8)ENVRV_NONE]);
    *p = '\0';
    uart_puts(tail);
    uart_nl();
    return 0;
}

/* -------------------------------- 11.4 RATE / NS ------------------------- */
/* v3.4（W3）：序列器形态的唯一施加点（定义在 §11.6 的 DRP 通道之后，这里先声明）。
 * ch / period 的合法值由调用者保证；返回 0 = 三笔 DRP 写都收到 done。 */
static int xadc_seq_apply(u32 ch, u32 period);

/* `RATE <div> [period]`（v3.4 / W3 扩参，**旧形式 `RATE <div>` 逐字节不变**）
 *   RATE <1..256>              只改抽点比；period **回到缺省 312**（= 三通道）
 *   RATE <1..256> 104          抽点 + 单通道节拍（fs = fclk/104/div ≈ 347 k @div 1）
 *   RATE <1..256> 312          抽点 + 三通道节拍（显式写回 312，与缺省等价）
 * period 只认 104/312，别的值 400（不含 200/208 这些"看起来像"的数 —— 312/104
 * 是 XADC 序列器两个真实形态的拍数，中间的拍数只会得到交织帧）。
 * ★ 为什么改 period 要**同时**动序列器（DRP 0x41/0x48/0x49）：
 *   period 只数拍、不认通道。104 拍 = 4×1×26 是**单通道**的算式；如果序列器还
 *   轮着三路，帧里就是三个通道交织，看上去"采样快了 3 倍"其实是三路各 1/3。
 *   period=104 时按 g_ch 选单通道掩码（AD11/AD10/AD2），period=312 时写回三通道
 *   0x0C04（= v3.0 的现有行为）。
 * ★★ A1（v1.0.0）：**RATE 必须自证，否则不回 OK** ★★
 *   以前这里 `(void)xadc_seq_apply(...)` 丢掉返回值、也不读回 idx64，直接回
 *   `# OK RATE …`。这在老位流（没有 W3 的 idx64 译码）上等于"什么都没发生，
 *   却报告成功"，PC 侧会拿一个错的 fs 去做时基换算。
 *   现在的纪律（与 CH 的 DRP 自证同一种）：
 *     ① 写 idx64/idx30 与序列器；
 *     ② `rc = xadc_seq_apply(...)` 且**读回 idx64**；
 *     ③ 任一不成立 ⇒ 回 501（读回不对 = 老位流没译码 idx64 / no W3）或
 *        500（序列器 DRP 写失败），回包带 `per=<读回值>`；并且把 idx64/idx30
 *        写回旧值、序列器也按旧 period 恢复（不把硬件留在半改状态）；
 *     ④ **只有自证通过**才写 g_rate/g_period、才回 `# OK RATE`。
 *   所以"回 OK 之前 g_period 不能改"这条是逐字满足的：整个失败路径里
 *   g_period 一个写操作都没有。
 * ★ 这里**不**写 GCTL.RESET：节拍/序列器和 FIFO 指针无关（docs §11.3），
 *   改的那一刻攒下的过渡样本由下一次 frame_grab 的 fifo_flush_stale() 丢掉。 */
static int fn_rate(int argc, char **argv)
{
    u32 v, period, old_rate, old_period, rb;
    int rc, fb;
    char msg[80];
    char *mp;

    if (argc < 2) {
        err_reply(ERR_ARITY, "usage: RATE <1..256> [104|312]");
        return ERR_ARITY;
    }
    if ((parse_u32(argv[1], &v) != 0) || (v < SCOPE_RATE_MIN) || (v > SCOPE_RATE_MAX)) {
        err_reply(ERR_BAD_ARG, "bad_arg (want 1..256)");
        return ERR_BAD_ARG;
    }
    if (argc > 3) {
        err_reply(ERR_BAD_ARG, "usage: RATE <1..256> [104|312]");
        return ERR_BAD_ARG;
    }
    period = SCOPE_PERIOD_DEF;
    if (argc == 3) {
        if ((parse_u32(argv[2], &period) != 0)
            || ((period != SCOPE_PERIOD_ONE) && (period != SCOPE_PERIOD_TRI))) {
            err_reply(ERR_BAD_ARG, "bad_arg (period 104|312)");
            return ERR_BAD_ARG;
        }
    }

    /* ★ F4：RATE 是"第一条需要 fclk 的命令"之一 —— 先把时基落实（≤200 ms），
     * 一个实测值都没有才用兜底常量并在回包里带 fs=fallback。 */
    fb = fs_ensure();

    old_rate   = g_rate;
    old_period = (g_period != 0U) ? g_period : (u32)SCOPE_PERIOD_DEF;

    mmio_wr(IDX_RATE_DIV, v);          /* B 段寄存器；PL 没实现就只是被忽略 */
    mmio_wr(IDX_SAMPLE_PERIOD, period);/* W3：idx64 采样节拍（钳位由 RTL 做） */
    /* 单通道节拍必须同时改序列器（见上面注释）。★ A1：返回值**必须**看。 */
    rc = xadc_seq_apply(g_ch, period);
    rb = mmio_rd(IDX_SAMPLE_PERIOD);

    if ((rc != 0) || (rb != period)) {
        /* 自证失败：把刚写下去的 idx64/idx30 与序列器都恢复成旧值 ——
         * 硬件不能停在"period 新、序列器旧"那种会产生交织帧的半改状态。 */
        mmio_wr(IDX_RATE_DIV, old_rate);
        mmio_wr(IDX_SAMPLE_PERIOD, old_period);
        (void)xadc_seq_apply(g_ch, old_period);

        mp = msg;
        /* 回包带 per=<读回值>：501 = 寄存器面没有 idx64（老位流/no W3）；
         * 500 = 寄存器在、但序列器 DRP 写没收到 done（抓的是 ④ 的 rc）。 */
        if (rb != period) {
            mp = fmt_str(mp, "not_impl (idx64 not decoded: W3) per=");
        } else {
            mp = fmt_str(mp, "hw_fail (xadc seq write) per=");
        }
        mp = fmt_num(mp, rb);
        mp = fmt_str(mp, " want=");
        mp = fmt_num(mp, period);
        *mp = '\0';
        err_reply((rb != period) ? ERR_NOT_IMPL : ERR_HW, msg);
        return (rb != period) ? ERR_NOT_IMPL : ERR_HW;
    }

    /* 到这里 idx64 读回 == 目标、序列器三笔 DRP 写都收到 done ⇒ 才落地。 */
    g_rate   = v;
    g_period = period;

    ok_begin();
    uart_puts("RATE ");
    uart_put_u32(v);
    uart_puts(" fs=");
    /* 与 STAT 的 fs= 同源：有实测 fclk 就用实测（fclk/period/rate），
     * 没有（老位流）才退回 SCOPE_FCLK_HZ 那个兜底常量 —— 免得两条命令
     * 对同一个量给出两个不同的数。 */
    uart_put_u32(((g_fclk_meas != 0U) ? g_fclk_meas : (u32)SCOPE_FCLK_HZ)
                 / (period * v));
    uart_puts(" period=");
    uart_put_u32(period);
    if (fb != 0) { uart_puts(" fs=fallback"); }   /* F4：时基没测到，用的是常量 */
    uart_nl();
    return 0;
}

static int fn_ns(int argc, char **argv)
{
    u32 v;

    if ((argc < 2) || (parse_u32(argv[1], &v) != 0)) {
        err_reply(ERR_BAD_ARG, "bad_arg (want 16..1024)");
        return ERR_BAD_ARG;
    }
    if ((v < SCOPE_NS_MIN) || (v > SCOPE_NS_MAX)) {
        err_reply(ERR_BAD_ARG, "ns_out_of_range (16..1024)");
        return ERR_BAD_ARG;
    }
    g_ns = v;
    mmio_wr(IDX_FRAME_NS, v);
    ok_begin();
    uart_puts("NS ");
    uart_put_u32(v);
    uart_nl();
    return 0;
}/* -------------------------------- 11.5 ENV / FMT ------------------------- */
/* FMT <0..6> / ENV <0..2>：同一个处理函数（FMT 是 ENV 的**别名**，命令表里不动，
 * 仍是 21 条 + 3 别名 —— 见 docs/协议_v1.md §2.4）。
 * ★ v3.3（W1）：FMT 的参数域从 0|1 扩到 0..3，**0/1 的语义一个字都没变**：
 *     0 = CSV 档          1 = 二进制 LE16（老档，逐点 2 B）
 *     2 = 二进制 12 bit 打包（1.5 B/样本，无依赖，老位流也能用）
 *     3 = RVZ-v1 压缩流（需要 W7 位流 + 本帧 rvz=ok；否则自动回落 2）
 * ★ v3.4（W4）：4 = 深存储记录；★ v3.5（W5A）：5 = ETS 放大视图 —— 4/5 都只对
 *   `CAP` 有意义，`PRE`/`PROD`/`ENV 1` 下一律回落 FMT 1（见 frame_send）。
 *   ENV 2 用二进制包络与同帧测量；ENV 1 时 FMT 2/3/5 按 FMT 1
 *   的二进制包络发，见 frame_send 的注释）。
 * ★ v3.11（J1）：6 = 全深度包络（2 帧 ENV + 收尾行，见 §3.10）。它**不看 ENV**：
 *   输出本来就是包络，没有"非包络版"可回落 —— 与 4/5 的区别写在这里免得下次照抄错。
 * ★ g_fmt 是**请求**，g_fmt_eff 是**实际发出**的那一档（STAT 的 fmt= 打 eff：
 *   回落要在 STAT 里看得见 —— 这是 W1 任务书的要求）。 */
static int fn_env(int argc, char **argv)
{
    u32 v, vmax;
    int is_fmt = str_eq(argv[0], "FMT");

    vmax = (is_fmt != 0) ? (u32)SCOPE_FMT_MAX : 2U;
    if ((argc < 2) || (parse_u32(argv[1], &v) != 0) || (v > vmax)) {
        err_reply(ERR_BAD_ARG, is_fmt ? "bad_arg (FMT 0..6)" : "bad_arg (ENV 0|1|2)");

        return ERR_BAD_ARG;
    }

#ifdef SCOPE_NO_RVZ
    /* ★ v1.9.0（T2）：**产品构建**只保留包络（`FMT 6`）。`FMT 3`（RVZ）
     *   从产品表面撤掉。测试构建不定义这个宏 ⇒ 判据原样保留（v1.15.0 起 host 总数 536）。
     *   拒绝而不是静默回落：回落成 FMT 2 会让上位机以为压缩生效了。 */
    if ((is_fmt != 0) && (v == 3U)) {
        err_reply(ERR_NOT_IMPL,
                  "not_impl (FMT 3 RVZ removed from product build since v1.9.0; use FMT 6 envelope)");
        return ERR_NOT_IMPL;
    }
#endif

    if (is_fmt != 0) {
        g_fmt     = v;                 /* 请求档（0=CSV 1=LE16 2=12bit 3=RVZ 4=DEEP 5=ETS 6=DEEPENV） */
        g_fmt_eff = v;                 /* 还没发帧时先如实显示请求档 */
        ok_begin();
        uart_puts("FMT ");
        uart_put_u32(v);
        uart_nl();
    } else {
        if ((g_prod != 0U) && (g_env_on == 2U) && (v != 2U)) {
            err_reply(ERR_BAD_ARG, "STOP before changing ENV during measured preview");
            return ERR_BAD_ARG;
        }
        g_env_on = v;                  /* 1 = legacy envelope, 2 = envelope + measurements */
        /* ★ v1.16.0：`ENV 0` 写后 envrv 回 none（"预览包络不再是个事"）。
         * `ENV 1` 不重置：留着上一次 ENV 帧的结论，直到下一个 ENV 帧结束按
         * 结果（arm/rv/bad）覆写 —— 命令本身不跑软核，不产生新结论。 */
        if (v == 0U) { g_envrv_state = (u8)ENVRV_NONE; }
        ok_begin();
        uart_puts("ENV ");
        uart_put_u32(v);
        uart_nl();
    }
    return 0;
}

/* -------------------------------- 11.6 CH / LVL / TRG -------------------- */
/* ---- v3.0：XADC 序列器运行时重配（DRP 写通道，idx23/24/25）-----------------
 * 为什么固件要干这件事：BD 里的 xadc_wiz 用 `STARTUP_CHANNEL_SELECTION /
 * XADC_STARUP_SELECTION = channel_sequencer` 启动、三路 VAUX 使能（见
 * fpga/build_min.tcl §5.6c），生成的 INIT_41=0x21A0（连续序列）、INIT_49=0x0C04。
 * 固件这一层再做一次**显式重写 + 读回自证**，理由是：
 *   ① 复位（xadc_0/reset_in）会把配置寄存器从 INIT_* 重载，固件不该依赖"重载值";
 *   ② "序列器真的换了模式/真的开了三路"是这块板上唯一不可控的假设 —— 必须读回来。
 *
 * ★ 本文件的态度：**先写、再读回自证、证不过就明说"只有 AD11"**。
 *   读回走的是采样器自己的 DRP 读通路：把 idx39 的 ch0 指到配置地址（0x41/0x49），
 *   采样器下一次 DRP 读就会把该地址的值放进 last_data（idx41），读 idx41 即得。
 *   这条通路在 sim/tb_xadc_cfg.sv 的 T4 里被钉住（idx41 必须跟着 0x41 变）。
 * ------------------------------------------------------------------------- */
static int xadc_cfg_write(u32 addr, u32 data)
{
    u32 t0;

    mmio_wr(IDX_XADC_CFG_ADDR, addr & 0x7FU);
    mmio_wr(IDX_XADC_CFG_DATA, data & 0xFFFFU);
    mmio_wr(IDX_XADC_CFG_GO, 1U);              /* bit0 = 触发一次 DRP 写 */
    t0 = g_ms;
    while ((mmio_rd(IDX_XADC_CFG_GO) & 0x2U) == 0U) {   /* bit1 = done */
        if (elapsed_ms(t0) > 5U) { return -1; }         /* 5 ms 超时：不假装成功 */
        tick_poll();
    }
    return 0;
}

/* 读回一个 DRP 地址的值 —— **必须等"一次真的 DRP 读完成"，不能只等时间**。
 * ★ 为什么（2026-11-30 上板实测，CHDBG 四行）：
 *   序列器占着 DRP，配置寄存器的读请求经常被丢掉。实测 2 ms 窗口内的完成次数：
 *     a=0x00（温度）217~233 次、a=0x1B（AD11 结果）127~226 次，
 *     而 a=0x41 只有 19→0 次、a=0x49 只有 0→1 次。
 *   固定等 2 ms 的旧写法于是读到**上一个地址留下的旧值**（表现为"晚一拍"：
 *   读 0x49 拿到 0x21A0、CH 1 的 rb41 拿到 0x0C04）。
 * ★ 正确做法：切完 idx39 等 **ADC_CNT 涨 2 次**（idx40 只在一次 DRP 读真的
 *   走到 S_CAP 时才 +1），再取 idx41；同一地址连读两次要求一致，最多试 3 轮 /
 *   总超时 20 ms。超时或两次不一致 ⇒ 返回 -1，调用者回 ERR —— **不猜**。
 * ★ 副作用：这段窗口里 FIFO 会灌进配置字，调用者事后必须 GCTL.RESET 清掉。 */
static int xadc_cfg_read(u32 addr, u32 *out)
{
    u32 t0, c0, v1, v2;
    int tries;

    mmio_wr(IDX_ADC_CH, addr & 0x7FU);         /* ch1_en=0, ch0=addr */
    t0 = g_ms;
    for (tries = 0; tries < 3; tries++) {
        /* 等"至少一次真的 DRP 读完成"：ADC_CNT 只在一次读走到 S_CAP 时才 +1。
         * 单次配置地址读的接受率很低（实测 ~1%），所以这里**等事件，不等时间**；
         * 预算 60 ms（≈7000 次轮询 ⇒ 按 1% 算仍有 99% 以上的命中机会）。 */
        c0 = mmio_rd(IDX_ADC_CNT);
        while (mmio_rd(IDX_ADC_CNT) == c0) {
            if (elapsed_ms(t0) > 60U) { return -1; }
            tick_poll();
        }
        v1 = mmio_rd(IDX_ADC_LAST) & 0xFFFFU;
        /* 再等一次完成，确认同一地址连读两次一致（防"晚一拍"的旧值） */
        c0 = mmio_rd(IDX_ADC_CNT);
        while (mmio_rd(IDX_ADC_CNT) == c0) {
            if (elapsed_ms(t0) > 60U) { return -1; }
            tick_poll();
        }
        v2 = mmio_rd(IDX_ADC_LAST) & 0xFFFFU;
        if (v1 == v2) { *out = v1; return 0; }
    }
    return -1;
}

/* v3.4（W3）：period=104（单通道节拍）时 INIT_49 该是哪一路。
 * 0x49 的 bit n = VAUXn 使能（bit11=VAUX11/AD11、bit10=VAUX10/AD10、bit2=VAUX2/AD2）。
 * CH 0/1/2 一一对应 AD11/AD10/AD2（fn_ch 的 xadc_addr 表）。 */
static u32 xadc_cfg49_one(u32 ch)
{
    if (ch == 1U) { return XADC_CFG49_AD10; }
    if (ch == 2U) { return XADC_CFG49_AD2; }
    return XADC_CFG49_AD11;
}

/* 按 period/ch 把 XADC 序列器钉成对应形态（只写，不读回、不排空 FIFO）。
 *   period=312：INIT_49=0x0C04（三通道，v3.0 的现有行为）
 *   period=104：INIT_49=单通道掩码、INIT_48=0x0000（VP_VN 关）、
 *               INIT_41=0x21A0（连续序列 —— 单通道也要用连续序列才持续转换）
 * ★ 为什么 104 还要写 0x48：104 拍 = 4×1×26 的算式只对"序列里恰好一路"成立；
 *   0x48 是片内通道（温度/VP_VN）的使能，留着会把温度插进序列 ⇒ 帧里混进
 *   温度通道。IP 生成的 INIT_48 本来就是 0，这里写一遍是为了不依赖复位值。
 * 返回 0 = 每一笔都收到 CFG_GO.done；<0 = 至少一笔超时（调用者自己决定怎么办）。 */
static int xadc_seq_apply(u32 ch, u32 period)
{
    u32 mask49 = (period == SCOPE_PERIOD_ONE) ? xadc_cfg49_one(ch) : XADC_CFG49_TRI;
    int rc = 0;

    if (xadc_cfg_write(XADC_DRP_CFG49, mask49) != 0) { rc = -1; }
    if (period == SCOPE_PERIOD_ONE) {
        if (xadc_cfg_write(XADC_DRP_CFG48, 0x0000U) != 0) { rc = -1; }
    }
    if (xadc_cfg_write(XADC_DRP_CFG41, XADC_CFG41_SEQ2) != 0) { rc = -1; }
    return rc;
}

#ifndef SCOPE_CH_DBG
#define SCOPE_CH_DBG 0     /* 0 = 交付固件；1 = 只给 -DSCOPE_CH_DBG=1 的诊断 ELF */
#endif

#if SCOPE_CH_DBG
/* 临时诊断（默认不编译）：回答"读回到底可不可信"这一个问题。
 * 对每个地址把采样器的 DRP 读地址指过去、等 2 ms、读 idx41 两次，并用 idx40 的
 * 增量数"这段时间里真的完成了几次 DRP 读"：
 *   dcnt ≈ 230 ⇒ 读完成过，v1/v2 就是 XADC 返回的值（读通路可信）；
 *   dcnt ≈ 0   ⇒ 这次 DRP 读基本没完成（v1/v2 是**上一个地址**的旧值，别信）。
 * ★ 2026-11-30 上板就是这么定位到"晚一拍"的：a=0x41 dcnt=19、a=0x49 dcnt=0，
 *   而 a=0x00/a=0x1B 的 dcnt 是 217~233 ⇒ 配置寄存器读请求大量被序列器挤掉。
 * 一行一条，共 4 行：0x00=温度通道(对照)、0x1B=AD11结果、0x41/0x49=配置寄存器。 */
static void ch_dbg_probe(const char *tag)
{
    static const u32 addr[4] = { 0x00U, 0x1BU, 0x41U, 0x49U };
    u32 i, c0, c1, v1, v2, t0;

    for (i = 0U; i < 4U; i++) {
        mmio_wr(IDX_ADC_CH, addr[i] & 0x7FU);
        c0 = mmio_rd(IDX_ADC_CNT);
        t0 = g_ms;
        while (elapsed_ms(t0) < 2U) { tick_poll(); }
        c1 = mmio_rd(IDX_ADC_CNT);
        v1 = mmio_rd(IDX_ADC_LAST) & 0xFFFFU;
        v2 = mmio_rd(IDX_ADC_LAST) & 0xFFFFU;
        uart_puts("# CHDBG ");
        uart_puts(tag);
        uart_puts(" a=");
        uart_put_u32(addr[i]);
        uart_puts(" v1=");
        uart_put_hex(v1);
        uart_puts(" v2=");
        uart_put_hex(v2);
        uart_puts(" dcnt=");
        uart_put_u32(c1 - c0);
        uart_nl();
    }
}
#endif

static int fn_ch(int argc, char **argv)
{
    static const u32 xadc_addr[3] = { XADC_CH_AD11, XADC_CH_AD10, XADC_CH_AD2 };
    u32 v, rb41, rb49, mask49;
    int rd41, rd49;
    char msg[96];              /* A5：多了 " restore=fail"（13 B）⇒ 80 → 96 */
    char *p;

    if ((argc < 2) || (parse_u32(argv[1], &v) != 0) || (v > SCOPE_CH_MAX)) {
        err_reply(ERR_BAD_ARG, "bad_arg (CH 0|1|2)");
        return ERR_BAD_ARG;
    }

    /* v3.4（W3）：0x49 的目标值由 **period + 通道** 共同决定：
     *   period=312（三通道节拍）⇒ 0x0C04（现有行为）
     *   period=104（单通道节拍）⇒ 只使能这一路（AD11/AD10/AD2）
     * 0x49 的 bit n = VAUXn（见 scope_v1.h §XADC_DRP_CFG49 的注释）。 */
    mask49 = (g_period == SCOPE_PERIOD_ONE) ? xadc_cfg49_one(v) : XADC_CFG49_TRI;

    /* CH 0 = AD11：**三通道节拍**下不依赖任何重配（旧位流的 INIT_40 就是 0x1B，
     * 新位流的序列里也有 VAUX11）。ch1_en 关掉 ⇒ 采样器只轮询 ch0 一路；三路由
     * 序列器在硬件里轮，FIFO 里永远是同一个通道的样本 —— 帧/测量语义与 v1 逐字一致。
     * ★ 单通道节拍（104）**不能**走这条快路：那一刻 0x49 可能只使能着上一路的
     *   通道（例如刚从 CH 2 切过来），必须真的把掩码改成 AD11，否则帧里是 AD2。 */
    if ((v == 0U) && (g_period != SCOPE_PERIOD_ONE)) {
        g_ch = 0U;
        mmio_wr(IDX_ADC_CH, xadc_addr[0]);
        ok_begin();
        uart_puts("CH 0");
        uart_nl();
        return 0;
    }

    /* 先把序列器钉成"连续序列 + 正确的通道使能"，再读回自证。
     * ★ VAUX 的使能在 **0x49**（bit n = VAUXn），0x48 是片内通道 —— 见 scope_v1.h 的注释。
     * ★ v3.4：period=104 时 xadc_seq_apply() 先写 0x49=单通道掩码、再写 0x48=0
     *   （VP_VN 关），最后写 0x41=0x21A0；period=312 只写 0x49/0x41（现有行为）。 */
#if SCOPE_CH_DBG
    ch_dbg_probe("pre");
#endif
    if (xadc_seq_apply(v, g_period) != 0) {
        rb41 = 0U;
        rb49 = 0U;
        goto fallback;
    }
    /* 读回自证：两次都必须"真的读到"，读不到（-1）就不猜。
     * ★ 2026-11-30 上板事实：写是必然落地的（CFG_GO.done=1 已实测），
     *   但**配置地址的 DRP 读经常被序列器挤掉**（2 ms 窗口内完成 0~19 次，
     *   而同一窗口读 0x00/0x1B 能完成 217~233 次）。所以这里等"事件"不等时间；
     *   万一真的读不回来，**不能因此否定写**（那是观测不到，不是没写成）。 */
    rd41 = (xadc_cfg_read(XADC_DRP_CFG41, &rb41) == 0);
    rd49 = (xadc_cfg_read(XADC_DRP_CFG49, &rb49) == 0);
#if SCOPE_CH_DBG
    {
        u32 g = mmio_rd(IDX_XADC_CFG_GO);

        ch_dbg_probe("post");
        uart_puts("# CHDBG go=0x");
        uart_put_hex(g);
        uart_puts(" (bit1=done bit2=busy)");
        uart_nl();
    }
#endif
    /* 读到了就必须对：读回值说明配置**没**写成 ⇒ 这才是真故障 */
    if (rd41 && ((rb41 & XADC_SEQ_MASK) != (XADC_CFG41_SEQ2 & XADC_SEQ_MASK))) {
        goto fallback;
    }
    if (rd49 && ((rb49 & mask49) != mask49)) {
        goto fallback;
    }

    /* 到这里：两个 DRP 写都收到了 DRDY（done），读回（若读到）也全对。
     * 把采样器指到用户要的那一路，再清掉自证时灌进 FIFO 的配置字。
     * ★ GCTL.RESET 只清 FIFO/计数，不改 run/en（rec_mmio 的 RESET 语义）。
     * ★ v3.0：OK 回包里带上**读回证据**（rb41/rb49）—— 上板时这一行就是
     *   "真的换了模式、真的开了三路"的唯一凭据。老格式 `# OK CH 1` 仍是前缀，
     *   所以任何 strstr("# OK CH 1") 的检查照样过。
     *   万一读回被 DRP 仲裁拒了（rd41/rd49 = 0），就明说"写成功、读不到"，
     *   **不用 ERR 冒充故障**（写确实落地了，证据是 CFG_GO.done）。 */
    mmio_wr(IDX_ADC_CH, xadc_addr[v]);
    mmio_wr(IDX_GCTL, GCTL_RESET);
    g_ch = v;

    ok_begin();
    uart_puts("CH ");
    uart_put_u32(v);
    if (rd41 && rd49) {
        uart_puts(" rb41=");
        uart_put_hex(rb41);
        uart_puts(" rb49=");
        uart_put_hex(rb49);
    } else {
        uart_puts(" cfg=written no_cfg_readback");
    }
    uart_nl();
    return 0;

fallback:
    /* 诚实的失败路径：写没完成 / 读不回来 / 读回值与目标不符。
     * ★ 措辞纪律（2026-11-30 上板教训）：**只说"读到了什么"，不假设"IP 是什么"**。
     *   原来那句 "single-channel IP" 是错的 —— e5 的序列器上电就是三通道
     *   （INIT_41=0x21A0 / INIT_49=0x0C04，读回也证明它可读可写）。
     *   所以这里报 drp cfg unverified + 两个读回原值，让人一眼看出是哪一步不对。
     * ★★ A5（v1.0.0）：失败要**回滚整个序列器**，不只是 idx39 ★★
     *   以前这里只把 ch0 指回 AD11、打一拍 RESET；0x49/0x48/0x41 还留在
     *   "失败那一次尝试写的值"上。比如 `CH 2` 写 0x49 成功、DRP 读回却超时，
     *   序列器已经被改成 AD2 而固件回 400 —— 用户以为还是 ch0，帧里却是 AD2。
     *   现在按 **period + ch0** 把三笔配置重写一遍（xadc_seq_apply(0, g_period)），
     *   再指 idx39、再 RESET，并在错误行末尾如实带 restore=ok|fail。 */
    {
        u32 rc_restore = (xadc_seq_apply(0U, g_period) == 0) ? 0U : 1U;

        mmio_wr(IDX_ADC_CH, xadc_addr[0]);
        mmio_wr(IDX_GCTL, GCTL_RESET);
        g_ch = 0U;
        {
            static const char pre[] = "bad_arg (XADC DRP cfg unverified; rb41=0x";
            static const char hx[]  = "0123456789abcdef";
            u32 i = 0U;
            int k;

            p = msg;
            while (pre[i] != '\0') { *p++ = pre[i]; i++; }
            for (k = 3; k >= 0; k--) {
                *p++ = hx[(rb41 >> (unsigned)(k * 4)) & 0xFU];
            }
            *p++ = ' '; *p++ = 'r'; *p++ = 'b'; *p++ = '4'; *p++ = '9';
            *p++ = '='; *p++ = '0'; *p++ = 'x';
            for (k = 3; k >= 0; k--) {
                *p++ = hx[(rb49 >> (unsigned)(k * 4)) & 0xFU];
            }
            *p++ = ')';
            i = 0U;
            if (rc_restore == 0U) {
                static const char okr[] = " restore=ok";

                while (okr[i] != '\0') { *p++ = okr[i]; i++; }
            } else {
                static const char badr[] = " restore=fail";

                while (badr[i] != '\0') { *p++ = badr[i]; i++; }
            }
            *p = '\0';
        }
    }
    err_reply(ERR_BAD_ARG, msg);
    return ERR_BAD_ARG;
}

/* LVL —— 触发电平，同时是**越界报警的电平**（v2.0）。
 * 语法（v1 形式一个字节都没动）：
 *   LVL <0..4095>                  ← v1：成功回 `# OK LVL <n>`（原文不变）
 *   LVL <0..4095> <margin>         ← v2：margin = 0..4095 码（ALM_CTL[15:8] 的 12 位口径）
 *   LVL <0..4095> <margin> <0|1>   ← v2：最后一个参数 = ALM_CTL.en
 * 三种形式**都喜欢顺手清一次报警**（ALM_CTL.clr 单拍）：改电平 = 重新武装，
 * 否则 alm 一旦被噪声置 1 就再也没有 PC 侧手段清掉（v2.0 不新增 ALM 命令）。
 * 这是 docs/SPEC_v2_增量.md 没写、但"alm 粘滞到 ALM_CTL.clr"必须有的入口，
 * 已在 docs/协议_v1.md §9 与本文件 §10b 里注明。 */
static int fn_lvl(int argc, char **argv)
{
    u32 v, margin, en;

    if (argc < 2) {
        err_reply(ERR_ARITY, "usage: LVL <0..4095> [margin] [0|1]");
        return ERR_ARITY;
    }
    if ((parse_u32(argv[1], &v) != 0) || (v > SCOPE_LVL_MAX)) {
        err_reply(ERR_BAD_ARG, "bad_arg (LVL 0..4095)");
        return ERR_BAD_ARG;
    }
    /* 缺省：保持当前影子（margin 缺省 64、en 缺省 1） */
    margin = (g_alm_ctl >> ALM_CTL_MARGIN_SHIFT) & ALM_CTL_MARGIN_MAX;
    en     = ((g_alm_ctl & ALM_CTL_EN) != 0U) ? 1U : 0U;
    if (argc >= 3) {
        if ((parse_u32(argv[2], &margin) != 0) || (margin > ALM_CTL_MARGIN_MAX)) {
            err_reply(ERR_BAD_ARG, "bad_arg (margin 0..4095)");
            return ERR_BAD_ARG;
        }
    }
    if (argc >= 4) {
        if ((parse_u32(argv[3], &en) != 0) || (en > 1U)) {
            err_reply(ERR_BAD_ARG, "bad_arg (ALM en 0|1)");
            return ERR_BAD_ARG;
        }
    }

    g_lvl = v;
    trig_flush();
    alm_ctl_write(en, margin, 1);        /* 电平/边带改了 ⇒ 重新武装报警 */

    ok_begin();
    uart_puts("LVL ");
    uart_put_u32(v);
    if (argc >= 3) {
        uart_puts(" margin=");
        uart_put_u32(margin);
    }
    if (argc >= 4) {
        uart_puts(" en=");
        uart_put_u32(en);
    }
    uart_nl();
    return 0;
}

/* TRG 的三副面孔：
 *   TRG 0|1           开关（边沿保持）
 *   TRG 0|1 R|F       开关 + 边沿
 *   EDGE R|F          只改边沿（别名进来，argv[0]=="EDGE"）
 */
static int fn_trg(int argc, char **argv)
{
    int is_edge = str_eq(argv[0], "EDGE");
    u32 v, edge;

    if (is_edge != 0) {
        if (argc < 2) {
            err_reply(ERR_ARITY, "usage: EDGE R|F");
            return ERR_ARITY;
        }
        if ((argv[1][0] == 'R') || (argv[1][0] == 'r'))      { edge = TRIG_MODE_RISING; }
        else if ((argv[1][0] == 'F') || (argv[1][0] == 'f')) { edge = TRIG_MODE_FALLING; }
        else {
            err_reply(ERR_BAD_ARG, "bad_arg (EDGE R|F)");
            return ERR_BAD_ARG;
        }
        g_trg_edge = edge;
        trig_flush();
        ok_begin();
        uart_puts("EDGE ");
        uart_putc((edge == TRIG_MODE_FALLING) ? 'F' : 'R');
        uart_nl();
        return 0;
    }

    if (argc < 2) {
        err_reply(ERR_ARITY, "usage: TRG 0|1 [R|F]");
        return ERR_ARITY;
    }
    if ((parse_u32(argv[1], &v) != 0) || (v > 1U)) {
        err_reply(ERR_BAD_ARG, "bad_arg (TRG 0|1)");
        return ERR_BAD_ARG;
    }
    g_trg_en = v;
    if (argc >= 3) {
        if ((argv[2][0] == 'R') || (argv[2][0] == 'r'))      { g_trg_edge = TRIG_MODE_RISING; }
        else if ((argv[2][0] == 'F') || (argv[2][0] == 'f')) { g_trg_edge = TRIG_MODE_FALLING; }
        else {
            err_reply(ERR_BAD_ARG, "bad_arg (edge R|F)");
            return ERR_BAD_ARG;
        }
    }
    trig_flush();
    ok_begin();
    uart_puts("TRG ");
    uart_put_u32(g_trg_en);
    uart_puts(" edge=");
    uart_putc((g_trg_edge == TRIG_MODE_FALLING) ? 'F' : 'R');
    uart_nl();
    return 0;
}

/* -------------------------------- 11.7 CAP / PRE / PROD ----------------- */
/* =============================================================================
 * 11.7a2 ★ v1.3.1（P2-5）：深存储"等 done"的上限 —— **随 n 缩放**，不再写死 500 ms
 * -----------------------------------------------------------------------------
 * 现场（2026-12-02 上板，core_v12 + v1.3.0 固件，cap_20261202_183230）：
 *   `PRE 127` → `FMT 4` → `CAP` 立刻回 `503 deep_timeout (no done in 500 ms)`；
 *   而 `STAT` 的 `pst=127` 说明 127 帧**确实在往里录** —— 固件只是等不及。
 *   整环 pre=130048 + post=1024 = 131072 点 @116,432 Sa/s = **1.126 s**，深存储的
 *   done 又只在"记录区收满"之后才置 1 ⇒ 500 ms 必然不够（差 2.25 倍）。
 *
 * 算式（这是契约，不是实现细节）：
 *     timeout_ms = 500 + 2 × (n × 1000 / fs)
 *   · `n × 1000 / fs` = **录满这条记录本身需要的时间**（fs 取实测 `g_fshw_meas`；
 *     还没测到就用 STAT 同一套理论值 fclk/(period×rate)，再不行才退常量）；
 *   · **×2** 是给"首帧相位/触发"留的余量：force 落在两次转换之间、trig_ptr 与 FIFO
 *     相位不对齐时，第一个点最坏要等将近两个采样周期才开始被算进记录；
 *   · 再加常数 `SCOPE_DEEP_TIMEOUT_MS`(500) 兜住命令本身的固定开销
 *     （排空 pre 个点、arm/force 的 AXI 往返、done 比最后一个样本晚一两拍）。
 * 数值（板上 fs≈116,432 Sa/s）：n=131072 ⇒ ≈2.75 s（旧值 500 ms 的 5.5 倍）；
 *   n=3072 ⇒ ≈553 ms（与旧行为同级）。host 假模型的 fshw 只有 18,432 Sa/s，
 *   所以同一算式在自测里算出 ≈14.7 s —— 算式一样，只是 fs 不同（判据只看
 *   "600 ms 的 done 不算超时"和"上限仍然有限"，不钉具体毫秒数）。
 *
 * ★ 三条纪律：
 *   ① **有限**：再大的 n 也有确定上限 ⇒ 卡死时一定退出并回 503，不搞"无限等"；
 *   ② **可诊断**：文案带实测等待毫秒数与 n
 *      （`deep_timeout (no done in 2772 ms, n=131072)`），现场一眼分清
 *      "等不够"和"根本没录"；
 *   ③ **等待期间必须持续喂狗**：2.75 s > ARM 私有看门狗的 2 s，循环体里的
 *      `wdt_feed()` + `tick_poll()` 是硬要求（host 判据 ⑨③ 用计数盯着它）。
 * ★ 慢档的代价说清楚（不掩盖）：`RATE 256` 时 fs≈452 Sa/s，整环要录 290 s，上限
 *   就跟着变成 ≈580 s —— 这是物理事实，不是 bug；但那种档位别用 `PRE 127`。
 * ========================================================================== */
static u32 deep_timeout_ms(u32 n)
{
    u32 fclk   = (g_fclk_meas != 0U) ? g_fclk_meas : (u32)SCOPE_FCLK_HZ;
    u32 period = (g_period != 0U) ? g_period : (u32)SCOPE_PERIOD_DEF;
    u32 rate   = (g_rate != 0U) ? g_rate : 1U;
    u32 fs     = g_fshw_meas;
    u32 rec_ms;

    if (fs == 0U) { fs = fclk / (period * rate); }
    if (fs == 0U) { fs = (u32)SCOPE_FS_HW; }     /* 最后兜底：理论 fclk/312 */
    rec_ms = (u32)(((u64)n * 1000ULL) / (u64)fs);
    return SCOPE_DEEP_TIMEOUT_MS + (2U * rec_ms);
}

/* =============================================================================
 * 11.7b ★ v3.4（W4）：`FMT 4` + `CAP` = 深存储记录（idx65..70）
 * -----------------------------------------------------------------------------
 * RTL 已在位流里（board/deep_mem.sv，离线自检 54 pass），但到这里之前固件
 * **一个字节都碰不到**它。这一段的用法面最小但完整：
 *   语法   FMT 4 → PRE <0..127> → CAP
 *   成功   先发 k = (pre+post)/1024 个 **FMT 1 二进制帧**（seq 递增），
 *          最后一行 `# DEEP n=<samples> frames=<k>`
 *   失败   # ERR 501 not_impl (DEEP_PRE/POST not decoded)   ← 老位流
 *          # ERR 500 hw_fail (adc regs unreadable / deep cfg_err / depth mismatch)
 *          # ERR 503 deep_timeout (no done in <ms> ms, n=<n>)   ← 上限随 n 缩放
 *
 * 参数：pre = 1024×PRE_n（**PRE 0..127** ⇒ pre = 1024..130048；`PRE 0` 在这里
 *       兜底成 1 帧历史），post = 1024（老的一帧），记录长度 n = pre+post。
 * ★ v1.3.0（P2-5）：n 的上界 = **131072（PRE 127）= 正好一圈整环**，不再是 9216。
 *   两个参数都是 17 位（board/rec_mmio.sv:477），PRE 127 写下去就是 pre=130048、
 *   post=1024 ⇒ 131072 刚好装得下；**再大**（PRE ≥ 128）会被 deep_mem 钳 post 并置
 *   cfg_err（board/deep_mem.sv:39-43），所以命令层直接 400 挡住，别让用户拿到一份
 *   被悄悄截短的记录。
 * ★ 时间账跟着变了：PRE 127 ⇒ 128 帧 × 2061 B ≈ **23 s** @115200（回读 131072 点
 *   还要 ~0.5 s）⇒ 这不是"慢一点"，是"喝杯咖啡"。逐帧 wdt_feed() 是硬要求
 *   （2 s 看门狗；一帧 ≈180 ms 发送），别把它当成可省的优化。
 *
 * ★★ 三条上板语义，写在这里免得下次重新踩（docs/寄存器表_v1.md §12.4）★★
 *   ① 深存储的写使能接的是采样器的 `fifo_wr`（含 `!full` 闸门）⇒ **FIFO 满的时候
 *      深存储也停写**。所以要真的录到 pre+post 个点，固件必须在命令里持续排空
 *      FIFO：排空 pre 个（变成触发前历史）→ arm+force → 再排空直到 done。
 *      不排空的话 1024 点之后深存储就冻在原地，done 永远不来（= 503）。
 *   ② `trig_fired` 是粘滞位、deep_mem 取它的**上升沿** ⇒ 命令开头先写
 *      TRIG_CTL.clear（bit1 单拍）把 fired 清掉，否则 arm 之后没有新上升沿。
 *   ③ 用 **force**（DEEP_CTL bit1）立即冻结，而不是等外部触发：`CAP` 是一次性
 *      命令，"等触发"会把超时/触发条件耦合进来。要真实触发就先 `TRG 1`，
 *      此时 force 等价于"马上冻结"，行为可预期（本命令只保证"记录 + 回读"闭环）。
 *
 * 回读：写 idx68 = 相对记录区起点的偏移（0..n-1），读 idx69 = 那个 16 位字。
 *   深存储抽的是 FIFO 的**写入字**（左对齐 16 位、12 位码在 [15:4]），所以这里
 *   右移 SCOPE_ADC_SHIFT 再发 —— 与 fifo_drain()/FMT 1 帧的口径逐位一致，PC 侧
 *   的 protocol.decode_frame 不需要任何改动。
 * ★ 帧体永远是 FMT 1 的二进制 LE16（不是 CSV/FMT2/FMT3）：深存储是"记录模式"，
 *   与帧编码正交；`g_fmt_eff` 记 1，所以 STAT 的 fmt= 会如实报"这次实际发的是 1"。
 * ========================================================================== */
static int deep_capture(u32 trig_mode)
{
    u32 pre, post, n, frames, f, j, k, w, depth, t0, st, to_ms, trig_ptr, trig_ctl;

    if ((mmio_rd(IDX_SYS_ID) != SCOPE_RTL_MAGIC)
        || (mmio_rd(IDX_ADC_CNT) == SCOPE_CNT_INVALID)) {
        err_reply(ERR_HW, "hw_fail (adc regs unreadable)");
        return ERR_HW;
    }
    blk_off();                       /* 一次性记录：退出块模式 */

    pre    = SCOPE_NS_MAX * ((g_pre != 0U) ? g_pre : 1U);   /* 1024..130048 */
    post   = SCOPE_NS_MAX;                                  /* 1024 */
    n      = pre + post;
    frames = n / SCOPE_NS_MAX;
    /* ★ v1.3.1（P2-5）：等 done 的上限**随 n 缩放**（算式与理由见 §11.7a2）。
     * 写死 500 ms 的后果就是 2026-12-02 上板那条 `PRE 127` 的 503。 */
    to_ms  = deep_timeout_ms(n);

    /* ---- 1. 探"这颗位流有没有 W4 寄存器面"：写进去再读回来 ----
     * 老位流上 idx65..70 没译码 ⇒ 读回 0 ⇒ 501（不是 500：命令本身没错，硬件没有）。
     * 同时读回也顺手判了"写真的落地"（与 CH 的 DRP 自证同一种纪律）。 */
    mmio_wr(IDX_DEEP_PRE, pre);
    mmio_wr(IDX_DEEP_POST, post);
    if ((mmio_rd(IDX_DEEP_PRE) != pre) || (mmio_rd(IDX_DEEP_POST) != post)) {
        err_reply(ERR_NOT_IMPL, "not_impl (DEEP_PRE/DEEP_POST not decoded)");
        return ERR_NOT_IMPL;
    }

    /* ---- 1b. 触发模式（`CAP t`）的前置检查（★ v1.3.2 / A1）----
     * ① 位流里必须有 idx65.bit3（`RTL_CAPS.bit0`）。**没有就 501，写完再试是不行的**：
     *    老位流把这一位静默忽略 ⇒ 预触发区是上一轮的残留，而帧长/CRC 全对
     *    （本工程最怕的静默错帧，"看起来完全正常"）。
     * ② 必须有触发源（`TRG 1`）—— 没有触发源就永远等不到沿，只会白等到超时。
     * ③ 放闸门**必须在排空 pre 个样本之前**：闸门关着的时候一个样本都不进 FIFO
     *    （`wr_en = run && (!trig_en || trig_fired)`），排空阶段必然 underrun。 */
    if (trig_mode != 0U) {
        if ((mmio_rd(IDX_RTL_CAPS) & RTL_CAP_TRIGOPEN) == 0U) {
            err_reply(ERR_NOT_IMPL, "not_impl (CAP t needs core_v13 RTL_CAPS.bit0)");
            return ERR_NOT_IMPL;
        }
        if (g_trg_en == 0U) {
            err_reply(ERR_BAD_ARG, "bad_arg (CAP t needs TRG 1)");
            return ERR_BAD_ARG;
        }
        /* 只放闸门，不动记录区（三个动作位全 0） */
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_TRIGOPEN);
    }

    /* ---- 2. 清 fired + 确保采集引擎在跑（深存储靠 fifo_wr 供数据）---- */
    mmio_wr(IDX_GCTL, GCTL_RUN);
    g_run = 1U;
    adc_prepare();
    /* 这一行要写三次（开头清 fired / 触发模式 arm 前再清一次 / 收尾把 fired 收回），
     * 提成局部量：既省 OCM（这颗固件的余量只有几十字节），也保证三处**逐位同值**
     * —— 手抄三遍时漏一个 `edge<<2` 就会把不触发的锅甩给别处。 */
    trig_ctl = TRIG_CLR | ((g_trg_en != 0U) ? TRIG_EN : 0U)
             | (((u32)g_trg_edge & 0x3U) << 2);
    mmio_wr(IDX_TRIG_CTL, trig_ctl);

    /* ---- 3. 触发前历史：先丢陈旧样本，再"边排边丢" pre 个新样本 ----
     * fifo_drain() 是边到边弹（等一个、弹一个），排空的每一个样本同时也被
     * 深存储按 wr_en 录进了环里 ⇒ 排空 pre 个就真的有了 pre 个历史。
     * ★ A6（v1.0.0）：**短了就是错**，不许继续 arm。以前这里 got<chunk 只是
     *   break 出循环，然后照样 force/回 OK —— 回读出来的"历史"其实是没录满的
     *   一段（深存储的写使能跟 fifo_wr 走，FIFO 空了它也就停了），PC 侧却会
     *   把它当成 pre 个触发前样本。宁可回 503 说清楚"预触发没攒够"。 */
#ifdef SCOPE_HOST_TEST
    /* 假模型没有时间基：pre 超过 FIFO 深度（1024）时靠回放续帧，
     * 与 frame_grab() 的同一行 host 专用调用一致（真板由采样器自己继续转）。 */
    host_frame_arm();
#endif
    fifo_flush_stale();
    {
        u32 left = pre;
        u32 got_total = 0U;

        while (left != 0U) {
            u32 chunk = (left > SCOPE_NS_MAX) ? (u32)SCOPE_NS_MAX : left;
            u32 got   = fifo_drain(chunk, g_samp);

            got_total += got;
            left      -= got;
            if (got < chunk) {
                char mbuf[64];
                char *mp = mbuf;

                /* 文案按任务书 A6：`deep_short (pre-trigger underrun)`；
                 * 再带上实测值，现场一眼看出差多少（不新增错误码）。 */
                mp = fmt_str(mp, "deep_short (pre-trigger underrun) pre_have=");
                mp = fmt_num(mp, got_total);
                mp = fmt_str(mp, " want=");
                mp = fmt_num(mp, pre);
                *mp = '\0';
                mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
                err_reply(ERR_TIMEOUT, mbuf);
                return ERR_TIMEOUT;
            }
        }
    }

    /* ---- 4. arm（锁存 pre/post、base=wptr）→ 冻结 ----
     * ★ v1.3.2（A1）：两条路在这里分岔 —— 这是 A1 的全部实质。
     *   · force 模式（`CAP`，v1.3.1 及以前唯一的路径）：arm 之后**立刻**写 bit1，
     *     冻结时刻由软件决定 ⇒ trig_ptr 永远贴住 arm 点，记录里没有"边沿"可言。
     *   · 触发模式（`CAP t`）：arm 之后**什么都不写**，等 trigger_unit 的 fired
     *     自己把 deep_mem 的 trig 抬起来 ⇒ trig_ptr 落在真实的跨阈值那一拍上，
     *     `[trig_ptr-pre, trig_ptr)` 才是真的"沿之前的历史"。 */
    if (trig_mode == 0U) {
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ARM);
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_FORCE);
    } else {
        /* ★ 为什么这里要**再清一次** fired：fired 是粘滞位，而第 2 步那次清发生在
         *   排空 pre 个样本**之前** —— 那一段要等 n/fs（PRE 2 是 26 ms，PRE 127 是
         *   1.1 s），期间信号随时可能过一次阈值 ⇒ arm 那一刻 fired 还高着。
         *   deep_mem 的 R10 会把"arm 时还高"当成 arm 之后的那一次触发**立刻**记账
         *   （trig_ptr ≈ 记录区起点），于是拿到的还是上一轮的沿。
         *   清 → arm 两笔之间只有一次 AXI 往返（~1 µs），撞上真沿的概率 = 沿率×1 µs
         *   （1 kHz 方波也只有 0.1%）；真撞上了 trig_ptr 会明显偏小，回包里看得见。
         * ★ arm 与放闸门必须在**同一个字**里写（bit0|bit3）：分开写的话中间那一拍
         *   闸门会被 arm 的整字写清掉，触发之后的 post 段又会断流。 */
        mmio_wr(IDX_TRIG_CTL, trig_ctl);
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ARM | DEEP_CTL_TRIGOPEN);
        /* ★ 等触发是**另一段**时间（由信号源决定，与 n 无关）⇒ 单独加余量，
         *   仍然有限：没触发就一定退出并回 503（见下面的 no trigger 分支）。 */
        to_ms += SCOPE_DEEP_TRIGWAIT_MS;
    }

    /* ---- 5. 等 done：期间必须持续排空 FIFO（否则 !full 把深存储也挡死）----
     * ★ v1.3.1（P2-5）：上限 = to_ms（随 n 缩放，见 §11.7a2），**仍然有限**。
     * ★ 这个循环跑得越久，`wdt_feed()` + `tick_poll()` 越不能省：整环要等 ≈2.75 s，
     *   而 ARM 私有看门狗是 **2 s** —— 不喂狗就是"命令没做完板子先复位"，
     *   现象是串口断在一半、STAT 的 cnt 归零，比 503 难查得多。
     *   （host 判据 ⑨③ 用 g_host_wdt_feeds 钉这条：喂狗次数必须 ≥ 等待毫秒数。） */
    t0 = g_ms;
    for (;;) {
        u32 guard  = 0U;
        u32 waited;

        st = mmio_rd(IDX_DEEP_CTL);
        if ((st & DEEP_RD_DONE) != 0U) { break; }
        while (((mmio_rd(IDX_ADC_ST) & ADC_ST_LEVEL) != 0U) && (guard < 4096U)) {
            (void)mmio_rd(IDX_ADC_DATA);
            mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_POP));
            guard++;
        }
        waited = elapsed_ms(t0);
        if (waited > to_ms) {
            char mbuf[96];
            char *mp = mbuf;

            mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
            /* ★ v1.3.2（A1）：触发模式要分清**两种**超时 ——
             *   fired=0：信号根本没来沿（该查 LVL / 信号源 / TRG 的边沿方向）；
             *   fired=1：沿来了但记录没录满（该查排空 / n / fs）。
             * 两种都回 503，只有短语不同（共用后面那截 ` <ms> ms, n=<n>`）——
             * 文案必须能分辨，否则现场只能猜；但也不能为了好看把 OCM 撑爆
             * （这颗固件的余量只有几十字节，见 link_ps_v1.ld 的 SD 缓冲 ASSERT）。 */
            mp = fmt_str(mp, "deep_timeout (");
            if ((trig_mode != 0U)
                && ((mmio_rd(IDX_TRIG_ST) & TRIG_ST_FIRED) == 0U)) {
                mp = fmt_str(mp, "no trigger in ");
            } else {
                /* 文案带**实测**等了多久与 n：现场能直接分辨"等不够"和"一开始就没录"
                 * （后者 pre 排水阶段就会 503 deep_short，根本到不了这里）。 */
                mp = fmt_str(mp, "no done in ");
            }
            mp = fmt_num(mp, waited);
            mp = fmt_str(mp, " ms, n=");
            mp = fmt_num(mp, n);
            *mp = '\0';
            err_reply(ERR_TIMEOUT, mbuf);
            return ERR_TIMEOUT;
        }
        wdt_feed();
        tick_poll();
    }
    /* ★ v1.3.2（A1）：闸门用完必须收回 —— 写 idx65 = 0（三个动作位全 0 ⇒ 不 arm、
     * 不 abort），记录区和 done 都保住，只把 bit3 放掉。不收回的话，后续 `PRE n`
     * 会因为"闸门还开着"而完全不等触发就开写，形成一种"只在跑过 CAP t 之后才
     * 出现的怪行为"。
     * ★ 顺手把 `fired` 也收回：触发模式下它现在**是 1**（这正是我们等到的那个沿），
     *   而它是粘滞位 —— 留着的话，紧接着的 `PRE 1` 会立刻放行、根本不等下一次触发
     *   （force 模式没有这个问题，因为它从不置 fired）。收回之后 `CAP t` 对外部状态
     *   的影响与 `CAP` 一致：记录 + 回读，不留后效。 */
    if (trig_mode != 0U) {
        mmio_wr(IDX_DEEP_CTL, 0U);
        mmio_wr(IDX_TRIG_CTL, trig_ctl);
    }
    if ((st & DEEP_RD_CFGERR) != 0U) {
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        err_reply(ERR_HW, "hw_fail (deep cfg_err: pre+post > 131072)");
        return ERR_HW;
    }
    /* depth 是 17 位字段；本命令 n ≤ 131072（PRE 127 = 整环），低 16 位就该等于 n
     * 的低 16 位 —— 整环 131072 那一档正好回绕成 0，所以这个比较对满环也成立。
     * 不一致说明 pre/post 没按预期锁存或记录区坏了 ⇒ 不拿它当数据发。 */
    depth = mmio_rd(IDX_DEEP_ST) & 0xFFFFU;
    if (depth != (n & 0xFFFFU)) {
        err_reply(ERR_HW, "hw_fail (deep depth mismatch)");
        return ERR_HW;
    }

    /* ---- 6. 回读 + 发帧：k 帧 × 1024 点，帧体 = FMT 1 的二进制 LE16 ---- */
    g_fmt_eff = 1U;
    for (f = 0U; f < frames; f++) {
        for (j = 0U; j < SCOPE_NS_MAX; j++) {
            k = (f * SCOPE_NS_MAX) + j;
            mmio_wr(IDX_DEEP_ADDR, k);          /* 写地址那一拍 mem[k] 进读寄存器 */
            w = mmio_rd(IDX_DEEP_DATA);
            g_samp[j] = (u16)((w >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK);
        }
        wdt_feed();                             /* 一帧 ~180 ms，长发送期间喂狗 */
        tick_poll();
        frame_bin_samples(SCOPE_NS_MAX, 0U);
        g_seq++;
    }
    /* ★ v1.3.2（A1）：**只追加**两个字段（位置固定，老解析器按 `n=`/`frames=`
     * 取值逐字节不受影响，`board_regress` 段 A 就是按这两个字段判的）：
     *   trig = 本次记录的 trig_ptr 低 16 位（idx70 就是这个宽度，满环会回绕）；
     *   mode = f（force，冻结时刻由软件决定）/ t（等到了硬件沿）。
     * ★ `mode=t` 本身**不能**证明"真触发"；承重的证据是"记录在桶边界上真的
     *   跨了阈值"（tools/verify_deep_trig.py）。 */
    trig_ptr = mmio_rd(IDX_DEEP_ST) >> 16;
    uart_puts("# DEEP n=");
    uart_put_u32(n);
    uart_puts(" frames=");
    uart_put_u32(frames);
    uart_puts(" trig=");
    uart_put_u32(trig_ptr);
    uart_puts(" mode=");
    uart_putc((trig_mode != 0U) ? 't' : 'f');
    uart_nl();
    return 0;
}

/* =============================================================================
 * 11.7b2 ★ v3.11（J1）：`FMT 6` + `CAP` = **全深度 MIN/MAX 包络**（1024 个桶）
 * -----------------------------------------------------------------------------
 * 为什么编号是 11.7b2 而不是 11.7d：它和 `deep_capture()`（§11.7b）是**同一份记录区
 * 的两条出口** —— 一个逐点发、一个只发 1024 个桶 —— 放在一起读才看得清"什么时候
 * 该用哪条"。§11.7c 的 ETS 是另一条独立路径，所以排在后面没动。
 * 要解决的事：`FMT 4` 能把 131072 点的深存储记录发出来，但那是 **128 帧 × 2061 B
 * ≈ 23 s** —— 只适合"存下来慢慢看"，不适合"看一眼整段记录的形状"。要形状，
 * min/max 包络就够了：一屏 800 列，比 1024 个桶还少。
 *
 * 谁算：**软核**。ARM 读深存储要走 `idx68` 写地址 + `idx69` 读字 = 两次 MMIO/点
 *   ⇒ 131072 点 ≈ 26 万次 MMIO ≈ 0.5 s，而且这 0.5 s 里串口一个字节都发不出去。
 *   软核有"写地址就出数据"的口子（idx16/17），并且它本来闲着 ⇒ 它扫。
 *   ARM 只做三件事：写描述字、读 1024 个结果字、发两帧 ENV。
 *
 * 帧形状（协议 §3.10）：**两帧** `ns=1024` 的 ENV（payload 2048 B，整包 2061 =
 *   PKT_MAX），每帧 512 对交错 MIN/MAX ⇒ 2×512 = 1024 对 = 1024 个桶。
 *   ★ PC 侧 `tools/protocol.py` **一行都不用改**：它按 `flags.bit0(ENV)` 就知道
 *     payload 是 `ns` 个 LE16、对数 = ns/2，ns=1024 完全在它的域里。
 *   ★ 收尾行（一帧 2061 B 之后的那一行文本）：
 *     `# DEEP_ENV buckets=1024 n=<n> groups=<G> min=<全局min> max=<全局max>`
 *
 * 前置条件（**都不是"尽力而为"**）：
 *   ① `idx20 RV_DP_ID == 0x44503031` —— 位流有软核读口，否则 **501**；
 *   ② `idx55 featver == 0x46540002` —— IROM 里是**深包络镜像**（`RVLOAD deep`），
 *      否则 **501**（"命令没错，硬件/镜像没到"，与 FMT 4/5 的探针同一种纪律）；
 *   ③ `idx65.bit2(done)==1 && bit0(cfg_err)==0` —— 必须已经有一份**冻结且没钳位**
 *      的记录（先 `FMT 4` + `CAP`）。没冻结 ⇒ **500**（不是 503：这不是"等超时"，
 *      是"你还没录"）。
 *
 * n 从哪来：`idx70 depth`（**0 = 满环 = 131072**，17 位字段回绕，见寄存器表 §12.3）。
 *   n 必须是 1024 的倍数且 ≥ 1024，否则 **500**（"自算的 n 与 depth 不符"这一类）。
 *   G = n/1024 = 每桶点数：PRE 2 的记录（3072 点）⇒ G=3；满环 ⇒ G=128。
 *
 * 完成信号（★★ v3.11 上板修正，2026-12-02 ★★）：
 *   **只等 DP 口的 `done`（`idx18.bit1`）**，然后在 ARM 侧用 `idx28/29` 把 1024 个
 *   结果字读出来。**不能等 `idx32.bit1(res_done)`、也不读 `idx30(res_len)`**：
 *   `board/rv_zip.sv:288-298` 的 idx30 发布被 `tap_busy` 门控（那是 W7 tap 的
 *   "开工了"位，只有 ARM 写过 idx32 才置 1），J1 不 arm tap ⇒ 那次写被静默丢弃。
 *   上板症状就是 `503 deepenv_timeout`（artifacts/logs/cap_20261202_020218.bin）：
 *   桶早就压好了，只是固件在等一个永远不会亮的位。
 *
 * 时间账（**诚实口径**，扫的是 131072 点不是 1024 点）：
 *   软核 131072 点 × 9.5 条/点 × CPI≈3 / 36.324 MHz ≈ **103 ms**
 *   （n=3072 时 ≈ 2.4 ms；数字来源见 sim/gen_rv_deep.py 的头注释）。
 *   发送 2 × 2061 B @115200 ≈ **358 ms** ⇒ 整条命令 ≈ 0.46 s（满环档）。
 *   ARM 侧等 done 的上限是 **4000 ms**（≈ 39× 余量）：超时只说明"软核没认这个请求"。
 *   看门狗 2 s ⇒ 轮询循环每次都喂狗（与 deep_capture 的等 done 同一个写法）。
 *
 * 失败面（**不用 409**，本仓库从没发过）：
 *   501  idx20 魔术不对 / idx55 featver != 0x46540002
 *   503  `deepenv_timeout`：4000 ms 内 DP 的 done 没来
 *   500  cfg_err / 未冻结 / n 不是 1024 的倍数 / `idx32.bit2 res_err` /
 *        桶里的码值越界（> 4095）
 *   400  `g_denv_flags` 里置了 bit1(abs) —— 本版不做绝对值，绝不静默降级
 * ========================================================================== */
static int deep_env_capture(void)
{
    u32 buckets = SCOPE_DENV_BUCKETS;
    u32 n, g, depth, flags, st, t0, bkt, f, i, w, mn, mx;
    u32 feat, disp = 0U;         /* v1.4.0：featver 与"走邮箱还是走 IROM" */
    int rc;                      /* v1.4.0：rv_task_run 的返回 */
    u32 gmin = 0xFFFFU, gmax = 0U;
    char msg[96];
    char *mp;

    /* ---- 1. 位流有没有这个读口（idx20 是只读魔术，老位流读回 0）---- */
    if (mmio_rd(IDX_RV_DP_ID) != RV_DP_ID_MAGIC) {
        err_reply(ERR_NOT_IMPL, "not_impl (DP_ID idx20 not decoded)");
        return ERR_NOT_IMPL;
    }
    /* ---- 2. IROM 里是哪个镜像（featver 是**镜像自己**写的）----
     * ★ v1.4.0（B1）：两个合法值，选两条路 ——
     *   `RV_DISPATCH_FEATVER`（0x46540003）= **常驻分派器** ⇒ 写任务字 + 等 ACK，
     *      **不停核、不写 IROM**（这才是"无复位切换"）；
     *   `RV_DEEP_FEATVER`（0x46540002）= 老的深包络专用镜像 ⇒ HOLD + IROM 描述字，
     *      保留兼容（老位流/老脚本仍可用）。 */
    feat = mmio_rd(IDX_FEATVER);
    if (feat == RV_DISPATCH_FEATVER) {
        disp = 1U;
    } else if (feat != RV_DEEP_FEATVER) {
        err_reply(ERR_NOT_IMPL, "not_impl (deep image not loaded: RVLOAD deep)");
        return ERR_NOT_IMPL;
    }
    /* ---- 3. 必须已经有一份冻结、且没被钳位的记录 ---- */
    st = mmio_rd(IDX_DEEP_CTL);
    if ((st & DEEP_RD_DONE) == 0U) {
        err_reply(ERR_HW, "hw_fail (no frozen record: FMT 4 + CAP first)");
        return ERR_HW;
    }
    if ((st & DEEP_RD_CFGERR) != 0U) {
        err_reply(ERR_HW, "hw_fail (record cfg_err: pre+post > 131072)");
        return ERR_HW;
    }
    /* ---- 4. n 从 idx70 depth 反推（0 = 满环 131072，17 位字段回绕）---- */
    depth = mmio_rd(IDX_DEEP_ST) & 0xFFFFU;
    n = (depth == 0U) ? (u32)SCOPE_DEEP_DEPTH : depth;
    if ((n < buckets) || ((n % buckets) != 0U)) {
        /* 这条同时兜住"depth 是垃圾"和"depth 与自己算的 pre+post 不符"：
         * 两者都表现为 n 不成立，而 n 不成立就绝对不能拿去当桶宽。 */
        mp = msg;
        mp = fmt_str(mp, "hw_fail (depth/n mismatch: n=");
        mp = fmt_num(mp, n);
        mp = fmt_str(mp, " not a multiple of 1024)");
        *mp = '\0';
        err_reply(ERR_HW, msg);
        return ERR_HW;
    }
    g = n / buckets;
    /* ---- 5. flags：本版只做无符号；abs 位不做 ⇒ 400（不静默降级）---- */
    flags = g_denv_flags & (SCOPE_DENV_FLAG_SIGNED | SCOPE_DENV_FLAG_ABS);
    if ((flags & SCOPE_DENV_FLAG_ABS) != 0U) {
        err_reply(ERR_BAD_ARG, "bad_arg (deep env flags: abs not implemented)");
        return ERR_BAD_ARG;
    }
    /* ---- 6. "重新武装"两个状态位，再写描述字 ----
     * 顺序是硬的：先清标志再放行。两笔都清：
     *   · `idx19.bit1`（DP done）—— 上一轮可能留在 1（正常结束时我们在收尾处清它，
     *     但**超时/出错路径**不保证：软核可能在我们 503 之后才扫完）。
     *     不清就放行的话，这一轮的第一次轮询立刻看到 done=1，会把**上一轮**的桶
     *     （甚至只写了一半的结果区）当成这一轮的数据发出去 —— 而且 n 可能不同。
     *   · `idx30` 写 0（PS 应答：清 res_done/tap_ready/tap_drop）—— 留着它是为了
     *     "上一条 FMT 3 的待应答结果"能被正常应答掉；J1 自己不靠它判完成。
     *     （写 idx30=0 不碰 res_err，也不影响 tap 状态，无副作用。） */
    mmio_wr(IDX_RV_DP_CTL, RV_DP_CTL_CLR_DONE);
    mmio_wr(IDX_RV_RES_LEN, 0U);
    g_denv_seq = (g_denv_seq % 0xFFFFU) + 1U;
    if (disp != 0U) {
        /* ★ v1.4.0（B1）：写 1 个字 + 等 ACK。**没有** rv_hold_enter/exit ⇒
         * 软核从装载那一刻起就没被复位过（`STAT plseq` 连续增长就是证据）。
         * `n` 走任务字的 [31:24]（= n/1024），所以描述字一个都不用写。 */
        rc = rv_task_run(RV_TASK_DEEPENV, n / SCOPE_NS_MAX,
                         (u32)SCOPE_DENV_TIMEOUT_MS);
        if (rc != 0) {
            return rc;               /* rv_task_run 已经 err_reply 过 */
        }
    } else {
    if (rv_hold_enter() != 0) {
        err_reply(ERR_HW, "hw_fail (IROM hold timeout)");
        return ERR_HW;
    }
    rv_irom_word(RV_DP_REQ_WORD, ((u32)RV_DP_REQ_MAGIC << 16) | buckets);
    rv_irom_word(RV_DP_N_WORD, n);
    rv_irom_word(RV_DP_FLAGS_WORD, flags);
    rv_irom_word(RV_DP_SEQ_WORD, g_denv_seq);
    st = mmio_rd(IDX_IROM_W3);
    if (((st & IROM_ST_DONE) == 0U) || ((st & IROM_ST_ERR) != 0U)) {
        rv_hold_exit();
        err_reply(ERR_HW, "hw_fail (deep env descriptor write)");
        return ERR_HW;
    }
    rv_hold_exit();              /* 放行 = 软核从复位向量跑一遍、认下这次请求 */
    }

    /* ---- 7. 等 **DP 口的 done**（idx18.bit1）----
     * ★★ v3.11 上板修正（2026-12-02，core_v11 实测）★★
     *   这里原来等的是结果区的 `res_done`（`idx32.bit1`），板上必然 503：
     *   `board/rv_zip.sv:288-298` 的 idx30 发布**被 `tap_busy` 门控** ——
     *       if (cpu_we && (cpu_idx == 7'd30) && tap_busy) begin ... res_done <= 1; end
     *   而 `tap_busy` 只在 ARM **arm 过 RVZ tap**（写 idx32）之后才置 1。J1 的软核
     *   不 arm tap（它直接往结果区压），所以那次 idx30 写被**静默丢弃** ⇒
     *   `res_done` 永远是 0，桶其实早就算完了。
     *   ⇒ 完成判据改用 DP 口自己那一位（`idx18.bit1` = 软核写 idx19.bit0 置的
     *   "扫完了"），与 tap 状态完全无关。
     * ★ 上板证据：artifacts/logs/cap_20261202_020218.bin（FMT4+CAP 正常、
     *   FMT6 报 503、RVLOAD deep 的 featver=0x46540002 都对）。
     * ★ `res_err`（idx32.bit2）与 tap 无关，仍然要盯：它只由"结果区写越界"置位
     *   （我们正好压 1024 个字，不会越界）；但它**是粘滞的**，清它只能靠一次
     *   成功的 tap 发布，所以万一上一轮 W7 压坏过，这里会一直红 —— 那时该先
     *   `RVLOAD` + 一次 FMT 3 的 CAP 把结果区走一遍。 */
    t0 = g_ms;
    for (;;) {
        st = mmio_rd(IDX_RV_RES_ST);
        if ((st & RV_RES_ST_RES_ERR) != 0U) {
            mmio_wr(IDX_RV_DP_CTL, RV_DP_CTL_CLR_DONE);
            err_reply(ERR_HW, "hw_fail (result area overflow: res_err)");
            return ERR_HW;
        }
        if ((mmio_rd(IDX_RV_DP_ST) & RV_DP_ST_DONE) != 0U) { break; }
        if (elapsed_ms(t0) > SCOPE_DENV_TIMEOUT_MS) {
            err_reply(ERR_TIMEOUT, "deepenv_timeout (no DP done in 4000 ms)");
            return ERR_TIMEOUT;
        }
        wdt_feed();
        tick_poll();
    }
    /* ★ 不再读/校验 `idx30 res_len`：它被 tap_busy 门控、**这一档永远是 0**
     *   （见上面那段）。桶数是我们自己定的 1024（SCOPE_DENV_BUCKETS），收尾行的
     *   `buckets=` 就打它；要验"软核真压了 1024 个"，验的是"ARM 能读出 1024 个
     *   12 位码对"这件事本身（下面第 8 步的逐字判据），不靠一个写不进去的寄存器。 */
    /* ★ 位序提醒：idx18 与 idx65 长得像但**不一样**（DP 是 bit1=done、bit0=valid，
     *   而 DEEP_CTL 是 bit2=done、bit0=cfg_err）⇒ 这里必须用 RV_DP_ST_DONE。 */

    /* ---- 8. 读 1024 个桶 + 发 2 帧 ENV ----
     * result 字 = {max[15:0], min[15:0]}，**已经是 12 位码**（软核在内部 >>4 过，
     * 与 fifo_drain/idx69 同一口径）⇒ 这里直接用，不再二次移位。
     * 帧体走 frame_bin_env()（原有 ENV 交错格式）⇒ PC 侧零改动。 */
    g_fmt_eff = 1U;              /* 帧型 = 老 ENV（LE16 交错）；1 是"没有新帧型" */
    for (f = 0U; f < SCOPE_DENV_FRAMES; f++) {
        for (i = 0U; i < SCOPE_DENV_PAIRS; i++) {
            bkt = (f * SCOPE_DENV_PAIRS) + i;
            mmio_wr(IDX_RV_RES_ADDR, bkt);        /* PS 写 = 设读地址 + 锁存该字 */
            w = mmio_rd(IDX_RV_RES_DATA);
            mn = w & 0xFFFFU;
            mx = (w >> 16) & 0xFFFFU;
            /* 码值越界 = 软核那边口径不对（例如没 >>4，存的是左对齐 16 位）。
             * 这种帧发出去 protocol.py 会照收（它不校验范围）⇒ 必须在这里拦住。 */
            if ((mn > SCOPE_ADC_MASK) || (mx > SCOPE_ADC_MASK) || (mn > mx)) {
                mmio_wr(IDX_RV_RES_LEN, 0U);
                err_reply(ERR_HW, "hw_fail (bucket not a 12-bit code pair)");
                return ERR_HW;
            }
            g_env[2U * i]        = (u16)mn;
            g_env[(2U * i) + 1U] = (u16)mx;
            if (mn < gmin) { gmin = mn; }
            if (mx > gmax) { gmax = mx; }
        }
        wdt_feed();              /* 一帧 2061 B ≈ 179 ms @115200，长发送期间喂狗 */
        tick_poll();
        frame_bin_env(SCOPE_DENV_PAIRS, SCOPE_FLAG_ENV);
        g_seq++;
    }
    /* 收尾：清 DP 的 done（idx19.bit1 = "重新武装"，见 board/rv_deep.sv）。
     * `idx30=0` 那笔 PS 应答对 tap 无副作用（只清 res_done/tap_ready/tap_drop），
     * 留着它是因为上一条 FMT 3 的待应答结果应该被正常应答掉；J1 不靠它判完成。 */
    mmio_wr(IDX_RV_DP_CTL, RV_DP_CTL_CLR_DONE);
    mmio_wr(IDX_RV_RES_LEN, 0U);

    /* ---- 9. 收尾行（追加式；PC 侧按名字取）---- */
    mp = msg;
    mp = fmt_str(mp, "# DEEP_ENV buckets=");
    mp = fmt_num(mp, buckets);
    mp = fmt_str(mp, " n=");
    mp = fmt_num(mp, n);
    mp = fmt_str(mp, " groups=");
    mp = fmt_num(mp, g);
    mp = fmt_str(mp, " min=");
    mp = fmt_num(mp, gmin);
    mp = fmt_str(mp, " max=");
    mp = fmt_num(mp, gmax);
    *mp = '\0';
    uart_puts(msg);
    uart_nl();
    /* 只有**发完**才算"跑通过一次"（STAT 的 denv= 用它） */
    g_denv_buckets = buckets;
    return 0;
}

/* =============================================================================
 * 11.7d ★ v1.15.0：`REC` / `DEEPWIN` —— 深存储拆成"武装/冻结"与"按窗回读"
 * -----------------------------------------------------------------------------
 * 要解决的事（GUI 记录页）：`FMT 4` + `CAP` 是**一次性**命令 —— 武装、等 done、
 * 一口气回读 128 帧（≈23 s），中间既不能看、也不能只取一段。记录页要的是
 *   ① `REC`：武装一次记录，**立刻返回**（默认非阻塞），采集在硬件里自己跑；
 *   ② 期间 `STAT` 的 `rec=` 能看到 armed/warm/done/early/trig 的实时状态；
 *   ③ done 之后 `DEEPWIN <start> <len>` 按窗口回读（≤8 帧），平移窗口反复读
 *      —— 只传用户真正要看的那一段。
 *
 * 两条路径（由 `RTL_CAPS.bit2 = DEEP_FEED` 决定，见 scope_v1.h）：
 *   feed=1（core_v21 及以后）：记录区由采样流直接喂 ⇒ **采集期间一个 FIFO 样本
 *     都不排空**（跳过 pre 排空与等 done 的 drain 循环）。非阻塞可用。
 *   feed=0（core_v20 及以前）：深存储写使能仍跟 FIFO 的 `!full` 走 ⇒ FIFO 满了
 *     记录就停写、done 永远不来。所以：
 *       · `REC` 不带 `w`：501 not_impl (nonblocking arm needs core_v21)
 *       · `REC ... w`：退回"边排空边等"（同 `CAP t` 的采集段，只是不发帧）
 *
 * 记录参数（与 FMT 4 逐字同口径）：pre = 1024×n（n=0 兜底 1 帧），post = 1024，
 *   n_total = pre + post = 1024×(n+1)。
 *
 * 触发（`t`）：前置条件与 `CAP t` 一字不差 —— `RTL_CAPS.bit0`（闸门）+ `TRG 1`；
 *   不满足分别 501 / 400，**绝不**悄悄退回 force。`REC`（不带 t）= force。
 *
 * warm / early 的口径（**STAT 与阻塞版回包必须一致**，所以集中在 rec_poll_done）：
 *   · warm  = pre 历史攒够了。feed 路径用 `idx40 - arm 时的 idx40 >= pre` 算
 *             （32 位真实转换计数，没有回绕歧义）；fallback 路径在 arm 之前就排够了
 *             pre ⇒ arm 即 warm。
 *   · early = 触发早于预热完成（pre 段可能含旧数据）。只有 mode=t 有意义：
 *             done 时若"从 arm 起只进了不到 n_total 个样本"，说明触发/冻结发生在
 *             预热完成之前 ⇒ early=1。force 模式恒 0（冻结时刻是软件定的）。
 *   ★ 两者都只在**第一次**看到 done 时锁存：early 描述"触发那一刻"，事后
 *     idx40 只会越涨越大，重算就永远变成 0。
 *
 * 收尾（阻塞版）：`# REC armed=0 pre=<pre> post=1024 mode=<t|f> done=1 n=<n>
 *   frames=<n/1024> trig=<trig_ptr> ms=<elapsed> early=<0|1>`
 * 非阻塞：`# REC armed=1 pre=<pre> post=1024 mode=<t|f> done=0 trig=0`（不发帧）。
 *
 * 失败面（沿用本仓口径，不新增错误码）：
 *   501  idx66/67 未译码 / `t` 但没有 RTL_CAPS.bit0 / 非阻塞但没有 DEEP_FEED
 *   400  参数域错 / `t` 但没有 TRG 1
 *   405  参数个数错
 *   500  cfg_err（pre+post 被钳位）
 *   503  `rec_timeout`（等 done 超时，上限随 n 缩放）/ `deep_short`（fallback 预触发没攒够）
 *
 * ★ 已知的硬件假设（上板要由 lead 复核，写在这里避免"静默错帧"）：
 *   feed 路径的 `REC`（不带 t）写 `DEEP_CTL.ARM` 后立刻写 `FORCE` —— 即"冻结
 *   时刻由软件定"，与 `CAP`（FMT 4）的 force 语义逐字相同。`early` 在 force 模式
 *   恒 0（不把"软件立即冻结"误报成"触发早于预热"）。
 * ========================================================================== */

/* pre = 1024×n；n=0 兜底 1 帧（与 CAP 的 `(g_pre ? g_pre : 1)` 同一句实话：
 * "0 个历史"对记录没有意义，最小历史仍是一帧）。 */
static u32 rec_pre_of(u32 n)
{
    return SCOPE_NS_MAX * ((n != 0U) ? n : 1U);
}

/* 一旦硬件 done 就**锁存**记录状态。三个调用者（REC 阻塞版 / STAT / DEEPWIN）
 * 共用它：非阻塞 REC 之后，第一个看到 done 的可能是 STAT 也可能是 DEEPWIN；
 * 三处各写一份的话，early 的计算基准（idx40 差分）会在不同时刻被读，
 * 同一个记录在不同命令里报出不同的数 —— 现场"STAT 说 early=0、回包说 early=1"
 * 就是这种病。 */
static void rec_poll_done(void)
{
    u32 st, d;

    if (g_rec_armed == 0U) { return; }
    st = mmio_rd(IDX_DEEP_CTL);
    if ((st & DEEP_RD_DONE) == 0U) { return; }
    g_rec_armed = 0U;
    g_rec_done  = 1U;
    if (g_rec_feed != 0U) {
        d = mmio_rd(IDX_ADC_CNT) - g_rec_cnt;
        g_rec_early = ((g_rec_mode != 0U) && (d < g_rec_n)) ? 1U : 0U;
        g_rec_warm  = (g_rec_early == 0U) ? 1U : 0U;
    } else {
        g_rec_early = 0U;
        g_rec_warm  = 1U;      /* fallback 在 arm 之前就排够 pre 了 */
    }
    if (g_rec_mode != 0U) {
        /* t 模式：闸门用完收回 + 粘滞 fired 收回（记录区和 done 都保住，
         * DEEPWIN 还要读）。不收回 ⇒ 紧接着的 `PRE n` 会不等下一次触发就开写，
         * 那正是 A1 修掉的"只在跑过 CAP t 之后才出现的怪行为"。
         * 写 idx65=0 只清 bit3 电平，不 arm/abort（见头文件 DEEP_CTL 段）。 */
        mmio_wr(IDX_DEEP_CTL, 0U);
        mmio_wr(IDX_TRIG_CTL, g_rec_trig_ctl);
    }
}

/* STAT 的 warm 面：feed 路径是**活的**（边采边长），所以每次 STAT 现算；
 * fallback 路径与 done 之后都用锁存值。 */
static u32 rec_warm_now(void)
{
    if ((g_rec_armed != 0U) && (g_rec_feed != 0U)) {
        return (((mmio_rd(IDX_ADC_CNT) - g_rec_cnt) >= g_rec_pre) ? 1U : 0U);
    }
    return g_rec_warm;
}

/* REC 的前半段（两条路径共用）：探针 → 触发前置 → 采集引擎就绪 → 状态登记。
 * 返回 0 = 可以继续 arm；非 0 = 已经 err_reply 过，调用者直接 return。 */
static int rec_setup(u32 pre, u32 mode, u32 feed)
{
    u32 post = SCOPE_REC_POST;
    u32 trig_ctl;

    /* 探针：写 idx66/67 再读回（老位流没译码这段会回 0）⇒ 501（不是 500：
     * 命令没错，是这颗位流没有 W4 寄存器面，与 FMT 4 的探针同一条纪律）。 */
    mmio_wr(IDX_DEEP_PRE, pre);
    mmio_wr(IDX_DEEP_POST, post);
    if ((mmio_rd(IDX_DEEP_PRE) != pre) || (mmio_rd(IDX_DEEP_POST) != post)) {
        err_reply(ERR_NOT_IMPL, "not_impl (DEEP_PRE/DEEP_POST not decoded)");
        return ERR_NOT_IMPL;
    }
    if (mode != 0U) {
        if ((mmio_rd(IDX_RTL_CAPS) & RTL_CAP_TRIGOPEN) == 0U) {
            err_reply(ERR_NOT_IMPL, "not_impl (REC t needs RTL_CAPS.bit0)");
            return ERR_NOT_IMPL;
        }
        if (g_trg_en == 0U) {
            err_reply(ERR_BAD_ARG, "bad_arg (REC t needs TRG 1)");
            return ERR_BAD_ARG;
        }
    }
    blk_off();                 /* 一次性记录：退出块模式（与 CAP 同一纪律） */
    mmio_wr(IDX_GCTL, GCTL_RUN);
    g_run = 1U;
    adc_prepare();
    /* 清 fired 的那一笔：deep_mem 只取 trig_fired 的**上升沿**，不清就会
     * "arm 之后没有新沿"（CAP 的头注释 §11.7b ② 记过这个坑）。 */
    trig_ctl = TRIG_CLR | ((g_trg_en != 0U) ? TRIG_EN : 0U)
             | (((u32)g_trg_edge & 0x3U) << 2);
    mmio_wr(IDX_TRIG_CTL, trig_ctl);

    g_rec_pre      = pre;
    g_rec_n        = pre + post;
    g_rec_mode     = mode;
    g_rec_feed     = feed;
    g_rec_trig_ctl = trig_ctl;
    g_rec_early    = 0U;
    g_rec_warm     = (feed != 0U) ? 0U : 1U;
    g_rec_cnt      = mmio_rd(IDX_ADC_CNT);
    g_rec_done     = 0U;       /* 新的一次记录 ⇒ 上一份冻结记录作废 */
    g_rec_armed    = 1U;
    return 0;
}

/* REC 的后半段：真正写 DEEP_CTL 的 arm（+force/闸门）。
 * 两条路在这里分岔的只有"有没有提前排空 pre"，arm 本身逐字相同 —— 少一处特例
 * 就少一个现场差异。 */
static void rec_do_arm(u32 mode)
{
    if (mode == 0U) {
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ARM);
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_FORCE);
    } else {
        /* arm 与放闸门必须**同一个字**写（bit0|bit3）：分开写的话中间那一拍
         * 闸门会被 arm 的整字写清掉，触发之后的 post 段又断流（CAP t 的坑）。 */
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ARM | DEEP_CTL_TRIGOPEN);
    }
}

/* 等 done（阻塞版共用）。drain=1 = 老路径"边排空边等"；drain=0 = feed 路径
 * 完全不碰 FIFO。
 * ★ 等待期间必须持续喂狗（满环 n 的上限≈2.8 s > 2 s 的私有看门狗）且
 *   tick_poll()，与 deep_capture 的循环同一个写法。 */
static int rec_wait_done(u32 drain, u32 t0, u32 to_ms)
{
    for (;;) {
        u32 guard = 0U;
        u32 st, waited;

        st = mmio_rd(IDX_DEEP_CTL);
        if ((st & DEEP_RD_CFGERR) != 0U) {
            mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
            g_rec_armed = 0U;
            g_rec_done  = 0U;
            err_reply(ERR_HW, "hw_fail (deep cfg_err: pre+post > 131072)");
            return ERR_HW;
        }
        rec_poll_done();
        if (g_rec_armed == 0U) { return 0; }
        if (drain != 0U) {
            while (((mmio_rd(IDX_ADC_ST) & ADC_ST_LEVEL) != 0U) && (guard < 4096U)) {
                (void)mmio_rd(IDX_ADC_DATA);
                mmio_wr(IDX_ADC_CTL, adc_ctl_word(ADC_CTL_POP));
                guard++;
            }
        }
        waited = elapsed_ms(t0);
        if (waited > to_ms) {
            char mbuf[96];
            char *mp = mbuf;

            mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
            g_rec_armed = 0U;
            g_rec_done  = 0U;
            /* 两种超时文案分开（与 CAP t 一致）：没沿 ⇒ 查信号源/TRG；
             * 沿来了但没录满 ⇒ 查排空/n/fs。 */
            mp = fmt_str(mp, "rec_timeout (");
            if ((g_rec_mode != 0U)
                && ((mmio_rd(IDX_TRIG_ST) & TRIG_ST_FIRED) == 0U)) {
                mp = fmt_str(mp, "no trigger in ");
            } else {
                mp = fmt_str(mp, "no done in ");
            }
            mp = fmt_num(mp, waited);
            mp = fmt_str(mp, " ms, n=");
            mp = fmt_num(mp, g_rec_n);
            *mp = '\0';
            err_reply(ERR_TIMEOUT, mbuf);
            return ERR_TIMEOUT;
        }
        wdt_feed();
        tick_poll();
    }
}

static int fn_rec(int argc, char **argv)
{
    u32 n = 0U, mode = 0U, block = 0U, pre, feed, i, t0, to_ms;
    int rc;

    if (argc < 2) {
        err_reply(ERR_ARITY, "bad_arity (REC <0..127> [t] [w])");
        return ERR_ARITY;
    }
    if ((parse_u32(argv[1], &n) != 0) || (n > SCOPE_REC_PRE_FRAMES)) {
        err_reply(ERR_BAD_ARG, "bad_arg (REC 0..127)");
        return ERR_BAD_ARG;
    }
    if (argc > 4) {
        err_reply(ERR_ARITY, "bad_arity (REC <0..127> [t] [w])");
        return ERR_ARITY;
    }
    for (i = 2U; i < (u32)argc; i++) {
        if ((argv[i][0] == 't') || (argv[i][0] == 'T'))       { mode  = 1U; }
        else if ((argv[i][0] == 'w') || (argv[i][0] == 'W'))  { block = 1U; }
        else {
            err_reply(ERR_BAD_ARG, "bad_arg (REC [t] [w])");
            return ERR_BAD_ARG;
        }
    }
    pre  = rec_pre_of(n);
    feed = ((mmio_rd(IDX_RTL_CAPS) & RTL_CAP_DEEP_FEED) != 0U) ? 1U : 0U;
    /* 老位流（core_v20 及以前）没有 DEEP_FEED ⇒ 记录区还得靠固件排空才继续写，
     * 非阻塞武装没有意义（没人排空 ⇒ done 永远不来）。明确 501，**不许**
     * "武装完先回 armed=1 再说" —— PC 侧会一直等一个永远不来的 done。
     * 文案是契约的一部分（GUI 按 not_impl 分类）。 */
    if ((feed == 0U) && (block == 0U)) {
        err_reply(ERR_NOT_IMPL, "not_impl (nonblocking arm needs core_v21)");
        return ERR_NOT_IMPL;
    }

    t0 = g_ms;
    rc = rec_setup(pre, mode, feed);
    if (rc != 0) { return rc; }
    to_ms = deep_timeout_ms(g_rec_n)
          + ((mode != 0U) ? (u32)SCOPE_DEEP_TRIGWAIT_MS : 0U);

    if (feed == 0U) {
        /* ---- 老路径：边排空边等（= CAP t 的采集段，只是不发帧）---- */
        u32 left = pre;
        u32 got_total = 0U;

#ifdef SCOPE_HOST_TEST
        host_frame_arm();   /* 假模型没有时间基：pre 超过 FIFO 深度时靠回放续帧 */
#endif
        fifo_flush_stale();
        while (left != 0U) {
            u32 chunk = (left > SCOPE_NS_MAX) ? (u32)SCOPE_NS_MAX : left;
            u32 got   = fifo_drain(chunk, g_samp);

            got_total += got;
            left      -= got;
            if (got < chunk) {
                char mbuf[80];
                char *mp = mbuf;

                /* 与 deep_capture 同一条纪律：短了就是错，**不许**继续 arm 回成功
                 * （回读出来会是"没录满的一段"，PC 侧却当成 pre 个历史）。 */
                mp = fmt_str(mp, "deep_short (pre-trigger underrun) pre_have=");
                mp = fmt_num(mp, got_total);
                mp = fmt_str(mp, " want=");
                mp = fmt_num(mp, pre);
                *mp = '\0';
                mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
                g_rec_armed = 0U;
                g_rec_done  = 0U;
                err_reply(ERR_TIMEOUT, mbuf);
                return ERR_TIMEOUT;
            }
        }
        rec_do_arm(mode);
        rc = rec_wait_done(1U, t0, to_ms);
        if (rc != 0) { return rc; }
    } else {
        /* ---- feed 路径：武装即返回（采集期间一个 FIFO 样本都不排空）---- */
        rec_do_arm(mode);
        if (block == 0U) {
            /* 非阻塞：不发帧、不碰 FIFO，回 armed=1 让 PC 去轮询 STAT。trig=0 是
             * 契约：此刻还没有冻结，`idx70` 里那份是上一份记录的 trig_ptr。 */
            uart_puts("# REC armed=1 pre=");
            uart_put_u32(g_rec_pre);
            uart_puts(" post=");
            uart_put_u32(SCOPE_REC_POST);
            uart_puts(" mode=");
            uart_putc((mode != 0U) ? 't' : 'f');
            uart_puts(" done=0 trig=0");
            uart_nl();
            return 0;
        }
        rc = rec_wait_done(0U, t0, to_ms);
        if (rc != 0) { return rc; }
    }

    /* ---- 阻塞版收尾行（armed=0 开头，与契约逐字一致）---- */
    uart_puts("# REC armed=0 pre=");
    uart_put_u32(g_rec_pre);
    uart_puts(" post=");
    uart_put_u32(SCOPE_REC_POST);
    uart_puts(" mode=");
    uart_putc((mode != 0U) ? 't' : 'f');
    uart_puts(" done=1 n=");
    uart_put_u32(g_rec_n);
    uart_puts(" frames=");
    uart_put_u32(g_rec_n / SCOPE_NS_MAX);
    uart_puts(" trig=");
    uart_put_u32(mmio_rd(IDX_DEEP_ST) >> 16);
    uart_puts(" ms=");
    uart_put_u32(elapsed_ms(t0));
    uart_puts(" early=");
    uart_put_u32(g_rec_early);
    uart_nl();
    return 0;
}

static int fn_deepwin(int argc, char **argv)
{
    u32 start = 0U, len = 0U, probe, st, depth, n, frames, f, j, k, w, base, ns;
    u32 first_seq;

    if (argc != 3) {
        err_reply(ERR_ARITY, "bad_arity (DEEPWIN <start> <len>)");
        return ERR_ARITY;
    }
    if ((parse_u32(argv[1], &start) != 0) || (parse_u32(argv[2], &len) != 0)) {
        err_reply(ERR_BAD_ARG, "bad_arg (DEEPWIN <start> <len 16..8192>)");
        return ERR_BAD_ARG;
    }
    if ((len < SCOPE_DEEPWIN_LEN_MIN) || (len > SCOPE_DEEPWIN_LEN_MAX)) {
        err_reply(ERR_BAD_ARG, "bad_arg (DEEPWIN len 16..8192)");
        return ERR_BAD_ARG;
    }
    /* 探针（**先于** done 判定）：老位流（core_v20 及以前）没译码 idx68 ⇒ 写进去
     * 读回 0 ⇒ 501。为什么探针值要 `| 1`：写 0 的话老位流读回 0 也会"相等"，
     * 探针就白做了（`start ^ 0x0A5A0` 恰好可能为 0）。 */
    probe = (start ^ 0x0A5A0U) | 1U;
    mmio_wr(IDX_DEEP_ADDR, probe);
    if ((mmio_rd(IDX_DEEP_ADDR) & 0x1FFFFU) != probe) {
        err_reply(ERR_NOT_IMPL, "not_impl (DEEP_ADDR not decoded)");
        return ERR_NOT_IMPL;
    }
    st = mmio_rd(IDX_DEEP_CTL);
    if ((st & DEEP_RD_DONE) == 0U) {
        err_reply(ERR_HW, "hw_fail (no frozen record: REC first)");
        return ERR_HW;
    }
    if ((st & DEEP_RD_CFGERR) != 0U) {
        err_reply(ERR_HW, "hw_fail (record cfg_err: pre+post > 131072)");
        return ERR_HW;
    }
    /* n 从 idx70 depth 反推（0 = 满环 131072，17 位字段回绕；与 FMT 6 同一句）。 */
    depth = mmio_rd(IDX_DEEP_ST) & 0xFFFFU;
    n = (depth == 0U) ? (u32)SCOPE_DEEP_DEPTH : depth;
    if (start >= n) {
        err_reply(ERR_BAD_ARG, "bad_arg (DEEPWIN start >= n)");
        return ERR_BAD_ARG;
    }
    if (len > (n - start)) {
        err_reply(ERR_BAD_ARG, "bad_arg (DEEPWIN start+len > n)");
        return ERR_BAD_ARG;
    }
    frames = (len + SCOPE_NS_MAX - 1U) / SCOPE_NS_MAX;
    /* 帧体 = FMT 1 的二进制 LE16（与 deep_capture 回读同一口径：右移 4 位），
     * 所以 PC 侧的 protocol.decode_frame 一行都不用改。 */
    g_fmt_eff = 1U;
    first_seq = g_seq;
    for (f = 0U; f < frames; f++) {
        base = start + (f * SCOPE_NS_MAX);
        ns = len - (f * SCOPE_NS_MAX);
        if (ns > SCOPE_NS_MAX) { ns = SCOPE_NS_MAX; }
        for (j = 0U; j < ns; j++) {
            k = base + j;
            mmio_wr(IDX_DEEP_ADDR, k);          /* 写地址那一拍 mem[k] 进读寄存器 */
            w = mmio_rd(IDX_DEEP_DATA);
            g_samp[j] = (u16)((w >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK);
        }
        wdt_feed();           /* 8 帧 ≈ 1.4 s，长发送期间喂狗 */
        tick_poll();
        frame_bin_samples(ns, 0U);
        g_seq++;
    }
    /* 收尾行：`start/len/n/frames` 是这次窗口的**参数与结果**，`first_seq` 是
     * 第一帧的 seq（PC 侧拿它对齐帧流；没有它就要从二进制头里逐帧解）。 */
    uart_puts("# DEEPWIN start=");
    uart_put_u32(start);
    uart_puts(" len=");
    uart_put_u32(len);
    uart_puts(" n=");
    uart_put_u32(n);
    uart_puts(" frames=");
    uart_put_u32(frames);
    uart_puts(" first_seq=");
    uart_put_u32(first_seq);
    uart_nl();
    return 0;
}

/* =============================================================================
 * 11.7c ★ v3.5（W5A）：`FMT 5` + `CAP` = ETS 放大视图（256 相位步 × 4 个采样间隔）
 * -----------------------------------------------------------------------------
 * 要解决的事：116,425 Sa/s 的一帧（1024 点 = 8.8 ms）里，29,106 Hz 的自产信号
 * **只有 4 个点/周期** —— 屏幕上就是个四边形，看不出波形。ETS（等效时间采样）
 * 用"同一个波形、换个起点再采一帧"把它拼细：DDS 的相位偏置 idx71 不动频率、
 * 只平移查表相位（RTL 半边，sim/tb_ets_phase.sv 17 项已证"2^32/4 ⇒ 精确平移
 * 64/256 个样本"），所以
 *     for k in 0..255:  写 idx71 = k·step − (idxk − idx0)·inc（见下面 v3.9 那段）→ 取一帧
 * 之后第 k 帧的前 4 个样本就是"时刻 i + k/256"（i = 0..3）那一批采样点。
 * 按 bin = i×256 + k 铺开，就得到 **1024 点、覆盖 4 个采样间隔、分辨率 1/256
 * 个采样间隔** 的视图。4 个间隔 = 1 个完整周期（29,106 / 116,425 = 4.0 样本/周期）
 * ⇒ 1024 点的视图里正好看到一整个周期。
 * ★ v3.8：`step` 由 `ets_step_for_awg()` 算（= inc/256）。**本版之前写死的
 *   `k·2^32/256` 是"1/256 个**周期**"（折成采样间隔 = spp/256 个）——
 *   上板 `zero=9…13`/`period_bins=158…228` 就是那个 4 倍步长的指纹。见该函数头注释。
 *
 * 与 `FMT 4` 完全平行的三条约定：
 *   · 只对 `CAP` 有意义；`PRE`/`PROD`/`ENV 1` 一律回落 `FMT 1`（STAT fmt= 看得见）；
 *   · 老位流没有 idx71 ⇒ 写一个非零相位再读回来对不上 ⇒ `501 not_impl`，不假装做过；
 *   · 帧体 = **FMT 2 的 12 bit 打包**（1024 点 → 1536 B）+ flags.bit5(ETS)，见协议 §3.8。
 *
 * 看门狗：256 × (8.8 ms 采集 + 开销) ≈ 2.3 s，**超过 2 s 的看门狗超时**，所以
 * 每个相位步喂一次狗（与 deep_capture 的回读循环同一个写法：wdt_feed()）。
 * 喂不了才降相位 —— 本实现能喂，所以 phases 恒为 256，回包里打的就是实测值。
 *
 * ★ 帧起点对齐（v3.8 已处理，写在这里免得下次重新踩）★
 *   网格能拼起来的前提是"每一帧的**起点**落在固定的采样节拍网格上"。v3.5 每帧都
 *   fifo_flush_stale()，丢掉的个数不是常量 ⇒ 每个 bin 叠一个 ±1/4 周期的乱跳。
 *   v3.8 改成：`g_ets_busy` 时不排空（见 frame_grab 里的 `if (g_ets_busy == 0U)`），
 *   每帧严格接上一帧的 1024 个**连续**样本 ⇒ 帧起点等间隔，剩余偏移是常量
 *   （只让整幅视图旋转一个固定角度）。上板 `nlast=1024` 证明帧是满的。
 *   这一条与"ETS 只对 AWG 自产信号成立"是两件事：前者是网格对齐，后者是信号来源。
 *
 * ★ v3.9（2026-12-01，真板定位之后）：上面 v3.8 那条只消掉了**抖动**，没消掉**偏置**。
 *   ADC FIFO 深度正好 1024（board/xadc_sampler.sv 的 FIFO_AW=10），固件每帧只排空
 *   1024 个，而 fs ≈ 116.4 kSa/s ⇒ 一帧 8.8 ms 里采样器多产出 ~4 个，FIFO 满之后
 *   `wr_ovf` **静默丢样本**（`do_wr` 带 !full，`sample_cnt` 不带）。于是第 k 帧首样本
 *   比第 0 帧晚的**不是** 1024k，而是 1024k 减去这 k 个帧边界上丢掉的个数 ⇒
 *   `delta = step − 1024·inc` 这个补偿量不成立（差 ~4 个采样 ≈ 1 个周期，正好把视图
 *   抹花：真板 `period_bins=293/256`、`zero=7/8` —— 相位步对、整块在飘）。
 *   现在**量**而不假设：每帧写 idx71 **之前**先排空 FIFO、再用 idx40 ADC_CNT 读出
 *   "下一个将被写入的样本序号"（两次 cnt 相同且 level==0 才采信），写
 *       off_k = k·step − (idxk − idx0)·inc          （u32 自然回绕 = mod 2^32）
 *   ADC_CNT 按**真实转换次数**计（cap_now 一次 +1），FIFO 满 / 块门控 / 触发不放行都
 *   不影响它 ⇒ 它是可靠的时间基；序号必须在写 idx71 之前取，因为相位偏置必须在那一帧
 *   的采样时刻之前就位。丢掉的样本也已经计进 `idxk − idx0`，对齐不再受它影响。
 *   `delta=` 只作为"标称的一帧增量"留在收尾行里；新的 `dN=` 才是实测的帧推进量。
 *   排空/读序号失败走**已有的** `ok = 0` 分支（`503 ets_timeout`，A12：以前这里
 *   写的 504 是笔误 —— ERR_TIMEOUT 的定义就是 503），不新增错误码。
 *
 * 收尾：`# ETS phases=256 span=4 samples period_bins=<n> rms=<m> zero=<z> awg=<0|1>
 *                step=<s> delta=<d> p=<p> dN=<n> drop=<x> nlast=<k>`
 *   phases      实际扫过的相位步数（诚实报；将来若降级会变小）
 *   span        视图覆盖的采样间隔数（4；` samples` 是它的单位后缀，不是 key=value）
 *   period_bins 过零点估出的周期（单位 bin；0 = 数不出一个完整周期）
 *   rms         相邻 bin 差分的均方根（12 位码值；判"重建得干不干净"）
 *   zero        过零点数（相邻 bin 跨中点变号）
 *   awg         重建时 DDS 是否拥有 DAC（0 ⇒ 这不是自产信号的网格，只能看个热闹）
 *   step        v3.8：每步的相位增量（= inc/256；AWG 29106 时 4194304）
 *   delta       v3.8：**标称**的一帧增量（= step − 1024·inc；v3.9 起只是诊断量）
 *   dN          v3.9：实测的帧推进量 = 最后一帧的 idxk − idx0。不丢样本时 =
 *               1024×(phases−1) = 261120；真板上大于它，差的就是非帧内样本（见 drop）
 *   drop        v3.10：**非帧内样本量** = dN − 1024×(phases−1)。dN 是 ADC_CNT 之差，
 *               而 ADC_CNT 在 cap_now 每拍 +1（FIFO 满/块门控/触发都不影响，
 *               board/xadc_sampler.sv:585）⇒ 帧边界上排空/对齐/溢出丢的样本全在 dN 里。
 *               宿主假硬件不丢样本 ⇒ drop=0；真板 AWG 29106 那档 = 6120。
 *   nlast       最后一帧 frame_grab 拿到的样本数（1024 = 帧是满的）
 *
 * ★★ v3.10：帧间样本账目（只记账，**不改**扫描 —— period_bins=1024/zero=2 已验证）
 *   dN = 1024×(phases−1) + Σgap, gap_k = 排空 + 对齐 + 溢出；真板 267240 = 261120 + 6120,
 *   6120 = 24×255（core_w5ai / AWG 29106 200 128 tri，连跑三次逐位相同）。
 *     · 溢出 (c) = 0：扫描期间 FIFO 从空开始、按转换节拍"等一个弹一个"，帧间只攒 ~24 个
 *       ⇒ full/wr_ovf 一次都不成立。反证：溢出丢的样本照样计进 ADC_CNT（xadc_sampler.sv:585），
 *       每个边界至少多 1024 个转换 ⇒ dN ≥ 522240 ≫ 267240。
 *     · 排空 (a) = 21–24 个/帧（5355…6120）：帧间开销 ≈0.2 ms（取 4 bin + 喂狗 + tick +
 *       排空 ~20 个的 MMIO）× 116.4 kSa/s；v3.8 实测 20 个/帧、dN=266220
 *       （docs/上板记录_v1.md §17.5），v3.9 补的 4 个 = 排空时新到的 + 对齐。
 *     · 对齐 (b) = 0–3 个/帧（≤765）：ets_align_start 把 residue 凑成 p=4 的倍数，
 *       于是 (a)+(b) 被量化成恒定 24 ⇒ 267240 三次逐位相同（溢出 0）。
 * ========================================================================== */


static int ets_capture(void)
{
    u32 k, i, n, phases, t0, rms, zc, period_bins, mn, mx, mid, ok, step, delta;
    u32 inc, idx0, idxk, dN, drop, align_p;
    u32 exp_bins = 0U;          /* v1.4.3：命令值推出的"期望 bin 数"（0 = 不可算） */
    u32 pb_bad   = 0U;          /* v1.4.3：1 = 视图与命令不符（period_bins 已置 0） */
    u64 sum2;
    u8  flags = (u8)SCOPE_FLAG_ETS;

    if ((mmio_rd(IDX_SYS_ID) != SCOPE_RTL_MAGIC)
        || (mmio_rd(IDX_ADC_CNT) == SCOPE_CNT_INVALID)) {
        err_reply(ERR_HW, "hw_fail (adc regs unreadable)");
        return ERR_HW;
    }
    blk_off();                        /* 一次性取帧：退出块模式 */

    /* ---- 1. 探"这颗位流有没有 idx71"：写一个**非零**相位再读回来 ----
     * 老位流上未译码的 idx 读回 0 ⇒ 一定对不上 ⇒ 501（命令没错，硬件没有）。
     * 探完立刻回 0：ETS 的语义是"相对**当前**相位平移 k/256 个**采样间隔**"，
     * 起点必须是 0（否则 256 个 bin 的网格整体偏了一个固定相位，而 period_bins
     * 反而看不出来）。
     * ★ v3.8：探针写的就是第 1 步的正式值（`delta`，见 ets_delta_for_awg 头注释）——
     *   这样"写进去能读回来"与"这个值在硬件上真的会挪 1/256 个采样间隔"是同一件事。
     * ★ v3.9：改成写 `step`（纯 1/256 个采样间隔的相位量）。理由：每帧真正写进
     *   idx71 的 off_k 现在依赖"量出来的帧起点"，扫描前还不知道；而 `step` 是
     *   标称的、保证非零的那个量（inc==0 时是 SCOPE_ETS_STEP 回落值），拿它当探针
     *   仍然只考"这颗位流有没有译码 idx71"，与补偿无关。 */
    step  = ets_step_for_awg();
    delta = ets_delta_for_awg();          /* v3.9：只作标称值打给收尾行 */
    inc   = ets_eff_inc();                /* 一个采样间隔的相位增量（0 = 没有 AWG） */
    align_p = ets_align_period(inc);      /* v3.9：帧起点 residue 对齐周期 */
    mmio_wr(IDX_ETS_PHASE, step);
    if (mmio_rd(IDX_ETS_PHASE) != step) {
        mmio_wr(IDX_ETS_PHASE, 0U);
        err_reply(ERR_NOT_IMPL, "not_impl (ETS_PHASE idx71 not decoded)");
        return ERR_NOT_IMPL;
    }
    mmio_wr(IDX_ETS_PHASE, 0U);

    /* ---- 2. 256 个相位步，各取一帧，只取前 4 个样本 ----
     * ★ v3.9：写的是**按实测帧起点补偿**的相位
     *       off_k = k·step − (idxk − idx0)·inc       （u32 自然回绕 = mod 2^32）
     *   idxk = 第 k 帧首样本的真实序号（FIFO 已空 + 两次 ADC_CNT 相同才采信）。
     *   所以 (idxk − idx0) 是**真实的**采样推进量 —— 不再假设它等于 1024k。
     *   真板 FIFO 深 1024、帧间会丢样本，那个假设正是"整块在飘"的根因（见 §11.7c）。
     *   ★ 顺序是硬要求：先排空 → 再取序号 → **最后**才写 idx71，因为相位偏置必须在
     *     这一帧的采样时刻之前生效；反过来写就只能补偿"下一帧"。 */
    phases = SCOPE_ETS_PHASES;
    g_ets_busy = 1U;                  /* frame_grab 据此不武装 W7 tap（省 1.6 ms/帧） */
#ifdef SCOPE_HOST_TEST
    host_ets_begin();                 /* 假硬件：波形随 idx71 相位平移（见 §3a） */
#endif
    tick_poll();
    t0   = g_ms;
    ok   = 1U;
    n    = 0U;                        /* 提前退出时 nlast= 也是确定的，不是栈垃圾 */
    idx0 = 0U;
    idxk = 0U;
    dN   = 0U;
    /* 第一帧之前：把 FIFO 排空，再记住"下一个会被写进去的样本序号"（整幅网格的原点） */
    if (ets_fifo_empty() != 0) { ok = 0U; }
    if ((ok != 0U) && (ets_next_index(&idx0) != 0)) { ok = 0U; }
    for (k = 0U; (ok != 0U) && (k < phases); k++) {
        u32 off;

        if (k > 0U) {
            /* 上一帧刚取完 ⇒ 这一帧的起点必须重新量（每帧正好 1024 个不成立），
             * 然后**对齐 residue** —— 见 ets_align_start 的头注释：推进量不是 P 的
             * 倍数时补偿量会变成 ±1/P 个周期的台阶（本板 P=4 ⇒ ±256 bin）。 */
            if (ets_fifo_empty() != 0)                      { ok = 0U; break; }
            /* ★ v3.11：对齐把序号一起带回来，**不要再重读**（重读会让 residue 翻掉） */
            if (ets_align_start(idx0, align_p, &idxk) != 0)  { ok = 0U; break; }
        } else {
            idxk = idx0;              /* 第 0 帧就是原点：off_0 = 0 */
        }
        off = (k * step) - ((idxk - idx0) * inc);   /* 都是 u32：溢出正是要的 mod 2^32 */
        mmio_wr(IDX_ETS_PHASE, off);
        n = frame_grab(SCOPE_ETS_GRAB);
        if (n < SCOPE_ETS_SPAN) { ok = 0U; break; }
        for (i = 0U; i < SCOPE_ETS_SPAN; i++) {
            g_ets_bin[(i * phases) + k] = (u16)(g_samp[i] & SCOPE_ADC_MASK);
        }
        wdt_feed();                   /* ★ 2.3 s 的循环必须自己喂狗（见头注释） */
        tick_poll();                  /* g_ms 前进：超时判据与 STAT 的时间账 */
        if (elapsed_ms(t0) > SCOPE_ETS_TIMEOUT_MS) { ok = 0U; break; }
    }
    dN = idxk - idx0;                 /* 最后一帧首样本相对第 0 帧的真实推进量 */
    g_ets_busy = 0U;
    mmio_wr(IDX_ETS_PHASE, 0U);       /* 还原：ETS 之后与改前逐点相同（phase_off=0） */
#ifdef SCOPE_HOST_TEST
    host_ets_end();
#endif
    if (ok == 0U) {
        err_reply(ERR_TIMEOUT, "ets_timeout (short frame / fifo drain / no 256 steps in 8 s)");
        return ERR_TIMEOUT;
    }

    /* ---- 3. 重建质量：相邻 bin 差分的 RMS + 过零点 → 周期（单位 bin）----
     * rms = floor(sqrt(Σd²/(BINS−1)))，d 是 12 位码值差（±4095 ⇒ 平方 1.7e7，
     * 1023 项和可达 1.7e10 > 2^32 ⇒ 必须走 u64）。整条链路**没有一个浮点**：
     * isqrt_u64 是 §11.11 的逐位整数开方（与 FFT 的 mag= 同一份）。
     * 过零：对"中点"（min/max 的中点，不是常数 2048 —— 偏置/交流耦合骗不了它）
     * 变号计一次（**bin 恰好等于中点时沿用前一个符号**，见下面的块注释）；
     * 一整个周期有 2 次 ⇒ period_bins = 2×BINS/zero（四舍五入）。
     * zero < 2（不足一个周期/平线）⇒ period_bins=0，**不猜**。 */
    mn = 0xFFFFU;
    mx = 0U;
    for (i = 0U; i < SCOPE_ETS_BINS; i++) {
        u32 v = (u32)g_ets_bin[i] & SCOPE_ADC_MASK;

        if (v < mn) { mn = v; }
        if (v > mx) { mx = v; }
    }
    mid  = (mn + mx) / 2U;
    sum2 = 0ULL;
    zc   = 0U;
    {
        /* ★ v3.8：过零改成**带符号记忆**，不再是"相邻两 bin 严格变号"。
         * 真板上出过这事：重建干净了（period_bins 本应 1024、zero 本应 2），
         * 但恰好有 2 个 bin **精确等于** mid ⇒ `(a>0 && b<0)` 两边都不成立
         * ⇒ zero=1 ⇒ `period_bins=0`（固件报"数不出一个完整周期"，其实数得出）。
         * 现在：bin == mid 时**沿用前一个符号**（相当于零点被夹在两个样本之间，
         * 由下一个非零 bin 决定），与 `tools/protocol.py` 的鲁棒过零同一口径。 */
        s32 prev = 0;

        for (i = 0U; i < SCOPE_ETS_BINS; i++) {
            s32 v = (s32)((u32)g_ets_bin[i] & SCOPE_ADC_MASK) - (s32)mid;
            s32 sg = (v > 0) ? 1 : ((v < 0) ? -1 : 0);

            if (i != 0U) {
                s32 a = (s32)((u32)g_ets_bin[i - 1U] & SCOPE_ADC_MASK) - (s32)mid;
                s32 d = v - a;

                sum2 += (u64)(d * d);      /* rms 仍按"相邻 bin 差分"算，与判据一致 */
            }
            if (sg != 0) {
                if ((prev != 0) && (sg != prev)) { zc++; }
                prev = sg;
            }
        }
    }
    rms         = isqrt_u64(sum2 / (u64)(SCOPE_ETS_BINS - 1U));
    period_bins = (zc >= 2U) ? ((2U * SCOPE_ETS_BINS + (zc / 2U)) / zc) : 0U;

    /* ---- 3b. ★ v1.4.3：视图与"命令的相位斜坡"自洽吗？不自洽就报 0 -------------
     * 为什么需要这道闸门（2026-12-08 定案，见 docs/分析_period_bins_双稳.md）：
     *   这 1024 个 bin 该怎么排，**完全由我们写进 idx71 的 step 决定**：一个采样
     *   间隔 = 256 个相位步，一个信号周期 = 2^32/inc 个采样 ⇒
     *       **期望 bin 数 = 2^32 / step**（step = inc/256 ⇒ 也就是 256×周期采样数）
     *   step=4194304(=2^22) ⇒ 1024，与 29107 Hz / 116.4 kSa/s 的 4 样点/周期一致。
     * 现场事实：有些抓包里 step 与所有数字账目都和好抓包**逐位相同**，重建出来却是
     *   **2 个 / 3 个周期**（zero=4 / 6，period_bins=512 / 341）。这不是估算器的
     *   双稳（那已被排除：同一份 1024 点用同一公式只有一个解），而是"每个相位步
     *   真正挪了多少"与命令值不符 —— 视图本身被压缩了 2×/3×。
     * ⇒ 读数不可信时必须**明确报 0**（既有语义就是"数不出一个完整周期"，这里扩展成
     *   "数出来的不可信"），并另给 `pb_exp=`（期望值）与 `pb_bad=1` 让人一眼看出
     *   是"没信号"还是"重建坏了"。装糊涂报 341 才是最坏的选项。
     * ★ 只在 awg=1 时判：DDS 拥有 DAC ⇒ 频率是我们写的，期望值才成立。
     *   awg=0 是外部信号，期望周期未知 ⇒ 保持旧行为（原样报测量值、pb_exp=0）。
     * ★ 5% 容差：step 是 inc/256 的整数商，2^32/step 与真实周期差 ≤1 bin
     *   （4194340 ⇒ 1023.9999），不该因此判 0。 */
    if ((AWG_DDS_OWNED() != 0U) && (step != 0U)) {
        exp_bins = (u32)(4294967296ULL / (u64)step);
        if ((exp_bins != 0U) && (period_bins != 0U)) {
            u32 diff = (period_bins > exp_bins) ? (period_bins - exp_bins)
                                                : (exp_bins - period_bins);

            if ((diff * 20U) > exp_bins) {          /* 差 > 5% ⇒ 视图与命令不符 */
                period_bins = 0U;
                pb_bad      = 1U;
            }
        }
    }

    /* ---- 4. 发帧：FMT 2 的 12 bit 打包（1536 B）+ flags.bit5(ETS) ---- */
    if ((mmio_rd(IDX_ADC_ST) & ADC_ST_OVF) != 0U) { flags |= SCOPE_FLAG_OVF; }
    g_fmt_eff = SCOPE_FMT_ETS;
    frame_bin_pack12_src(g_ets_bin, SCOPE_ETS_BINS, flags);
    g_seq++;

    /* ---- 5. 收尾行：只追加字段，PC 侧按名字取 ---- */
    uart_puts("# ETS phases=");
    uart_put_u32(phases);
    uart_puts(" span=");
    uart_put_u32(SCOPE_ETS_SPAN);
    uart_puts(" samples period_bins=");
    uart_put_u32(period_bins);
    uart_puts(" rms=");
    uart_put_u32(rms);
    uart_puts(" zero=");
    uart_put_u32(zc);
    uart_puts(" awg=");
    uart_put_u32(AWG_DDS_OWNED());
    /* ★ v3.8：本帧用的两个相位量（都是相位 LSB，诊断用）：
     *   step  = inc/256（每步 1/256 个采样间隔）；
     *   delta = step − 1024·inc（扣掉"帧起点晚了 1024 个采样"）。
     *   AWG 29106/36.1 MHz 那档：step=4194304、delta 会是一个完全不同的数 ——
     *   若 delta == step，说明 1024·inc mod 2^32 == 0（正好整数个周期，理论上也对）。*/
    uart_puts(" step=");
    uart_put_u32(step);
    uart_puts(" delta=");
    uart_put_u32(delta);
    /* ★ v3.9：`dN` = 最后一帧的 idxk − idx0 = "第 255 帧的首样本比第 0 帧晚了多少个
     * 采样"。不丢样本时它正好 = 1024×(phases−1) = 261120；真板上大于它，差值就是
     * 这 255 个帧边界上的**非帧内样本**（见下面的 `drop=`：排空 + 对齐 + 溢出）。
     * 诊断口径：dN < 261120 说明帧起点退化了（排空/读序号有问题）；dN 远大于 261120
     * 说明帧间开销很长（每个边界 ~24 个转换 ≈ 0.2 ms），而对齐本身仍然是对的。 */
    /* ★ v3.9：`p=` = 本档的 residue 对齐周期（`2^(32−v2(inc))`，`inc=2^30` 时是 4）。
     * 对齐之后 (idxk−idx0) 恒为 p 的倍数 ⇒ 补偿项恒 0 ⇒ 网格只由 `k·step` 决定。
     * `p=1` 表示这一档不需要（或做不到）对齐（inc 是奇数 / p 超过 64）。 */
    uart_puts(" p=");
    uart_put_u32(align_p);
    uart_puts(" dN=");
    uart_put_u32(dN);
    /* ★ v3.10（只追加，位置固定）：账目闭合量 —— `dN` 里"不是帧内那 1024 个"的样本数。
     * 恒等式（见头注释的帧间账目）：dN == 1024×(phases−1) + drop。
     * 宿主假硬件不丢样本 ⇒ drop=0；真板 AWG 29106 那档 6120 = 24×255，其中溢出 0，
     * 其余是 ets_fifo_empty()/ets_align_start() 主动丢掉的（每边界 21–24 + 0–3）。 */
    drop = dN - (SCOPE_ETS_GRAB * (phases - 1U));
    uart_puts(" drop=");
    uart_put_u32(drop);
    /* ★ 诊断字段（W5A 定位用）：最后一帧 frame_grab() 到底给了多少个样本。
     *   =1024 ⇒ 帧是满的，问题在别处（比如 idx71 没落到 DDS）；
     *   <1024 ⇒ 帧起点相隔 1024±j，ETS 的 bin 映射必错（fifo_drain 空转超时）。 */
    uart_puts(" nlast=");
    uart_put_u32(n);
    /* ★ v1.4.3（只追加，位置固定在最后两个字段）：
     *   pb_exp= 2^32/step 推出的**期望** bin 数（awg=0 时是 0 = 不可算）；
     *   pb_bad=1 表示 period_bins 已被自洽性闸门置 0 —— 视图与命令的相位斜坡不符
     *           （4096 现象），不是"没信号"：`zero` 仍然 > 0，只是那个读数不可信。 */
    uart_puts(" pb_exp=");
    uart_put_u32(exp_bins);
    uart_puts(" pb_bad=");
    uart_put_u32(pb_bad);
    uart_nl();
    return 0;
}

static int fn_cap(int argc, char **argv)
{
    int rc;
    u32 trig_mode = 0U;

    /* ★ v1.3.2（A1）：`CAP t` = 深存储**等真硬件触发**（只对 FMT 4 有意义）。
     * ★ 这是**参数**，不是第 22 条命令 —— 命令条数（21）是契约的一部分，
     *   而"要不要等触发"本来就是 CAP 的一个开关，不该占一个新命令号。
     * ★ 为什么不做成"`TRG 1` 时 CAP 自动等触发"：`TRG 1` 在别的 FMT 下是
     *   "PRE n 等一次触发再取帧"的语义，让它顺带改变 CAP 的行为会让 FMT 4 的
     *   老脚本（`FMT 4`+`CAP` 立刻冻结）**无声地**变成"可能等 2 s 才回"。
     *   显式写 `CAP t` 才等，`CAP` 永远还是 v1.3.1 的行为。 */
    if (argc >= 2) {
        if ((argv[1][0] == 't') || (argv[1][0] == 'T')) {
            trig_mode = 1U;
        } else {
            err_reply(ERR_BAD_ARG, "bad_arg (CAP [t])");
            return ERR_BAD_ARG;
        }
    }
    if (argc > 2) {               /* 表里是 -1（变长），多的参数在这里挡掉 */
        err_reply(ERR_ARITY, "bad_arity (CAP [t])");
        return ERR_ARITY;
    }
    blk_off();                    /* 一次性取帧：退出块模式（见 blk_off 注释） */
    /* ★ v3.4（W4）：FMT 4 是"深存储记录"，走 idx65..70 的回读路径；
     * 其它档位仍是原来的一帧 frame_send（逐字节不变）。 */
    if (g_fmt == SCOPE_FMT_DEEP) {
        return deep_capture(trig_mode);
    }
    /* `t` 只对深存储有意义：别的档位没有"记录区"这一说，直接 400，
     * 不静默忽略（静默忽略 = 用户以为在等触发、实际立刻出来了）。 */
    if (trig_mode != 0U) {
        err_reply(ERR_BAD_ARG, "bad_arg (CAP t only for FMT 4)");
        return ERR_BAD_ARG;
    }
    /* ★ v3.5（W5A）：FMT 5 是"ETS 放大视图" —— 一条 CAP 做 256 次相位步进采集，
     * 回包里先 1536 B 的 12 bit 打包帧，再一行 `# ETS ...`。
     * ★ `ENV 1` 时**不做** ETS，交回 frame_send 走 FMT 1 的包络帧（与 FMT 2/3/4
     *   的回落规则一致）：包络只有 LE16 一种宽度，没有"包络版的 ETS 视图"。 */
    if ((g_fmt == SCOPE_FMT_ETS) && (g_env_on == 0U)) {
        return ets_capture();
    }
    /* ★ v3.11（J1）：FMT 6 = 全深度 MIN/MAX 包络（软核扫整段记录、1024 个桶）。
     * ★ 它**不看 `ENV`**：这一档的输出本来就是包络（两帧 ENV），没有"非包络版"，
     *   所以不会像 FMT 4/5 那样在 `ENV 1` 下回落 FMT 1（回落会把它变成"一帧原始
     *   样本"，那才是把用户要的东西换掉了）。协议 §3.10 写明了这一点。 */
    if (g_fmt == SCOPE_FMT_DEEPENV) {
        return deep_env_capture();
    }
    rc = frame_send(0);
    if (rc < 0) {
        err_reply(-rc, (-rc == (int)ERR_TIMEOUT) ? "fifo_timeout" : "hw_error");
        return -rc;
    }
    return 0;
}

static int fn_pre(int argc, char **argv)
{
    u32 n, i;
    int rc;

    /* ★ F3（v1.0.0）：域从 1..8 放开到 **0..8**。`PRE 0` 的语义照
     * docs/协议_v1.md §2.5-11 = "等一次触发再取一帧"（不是 CAP：CAP 不等触发）
     * ⇒ 走 frame_send(trig_only=1) 一次；没触发就**什么也不发**（不假装有帧），
     * 与 PROD 2 的"只发触发帧"同一条路径。
     * ★ v1.3.0（P2-5）：上界 8 → **127**（SCOPE_PRE_MAX）。127 是"整环"那个数：
     *   pre = 127×1024 = 130048，加上 post 一帧 1024 = **131072 = 2^17**，正好填满
     *   深存储的 17 位记录区（board/rec_mmio.sv:477）。`PRE 0` 的语义**一个字没变**：
     *   这里只是把 n 的上界抬到 127，n == 0 的分支与从前逐字节相同。 */
    if ((argc < 2) || (parse_u32(argv[1], &n) != 0) || (n > SCOPE_PRE_MAX)) {
        err_reply(ERR_BAD_ARG, "bad_arg (PRE 0..127)");
        return ERR_BAD_ARG;
    }
    /* ★ v3.4（W4）：记住 n —— `FMT 4` + `CAP` 的深存储预触发点数 = 1024×n
     * （一帧 = 1024 点，所以 n=1 ⇒ pre=1024、n=8 ⇒ pre=8192、n=127 ⇒ pre=130048）。
     * ★ F3：n=0 也存下来；deep_capture() 里按 `(g_pre ? g_pre : 1)` 兜底成
     * 1 帧（"PRE 0"对深存储没有"0 个历史"的意义，最小历史仍是一帧）。 */
    g_pre = n;
    blk_off();                    /* 一次性连发：退出块模式 */
    if (n == 0U) {
        rc = frame_send(1);       /* 等一次触发再取一帧；没触发 ⇒ 静默成功 */
        if (rc < 0) {
            err_reply(-rc, (-rc == (int)ERR_TIMEOUT) ? "fifo_timeout" : "hw_error");
            return -rc;
        }
        return 0;
    }
    for (i = 0U; i < n; i++) {
        rc = frame_send((g_trg_en != 0U) ? 1 : 0);
        if (rc < 0) {
            /* A19：错误文案照 fn_cap 的三元式（以前这里不管什么错都报
             * "fifo_timeout"，把硬件错误也说成超时）。 */
            err_reply(-rc, (-rc == (int)ERR_TIMEOUT) ? "fifo_timeout" : "hw_error");
            return -rc;
        }
    }
    return 0;
}

/* PROD —— 连续出帧。v2.1 起 `PROD 2` 还负责**块门控**（判据 #2/#21）：
 *   PROD 0 / STOP  停；块门控清 0
 *   PROD 1         自由连续出帧（CSV 档）；块门控清 0（v1 行为不变）
 *   PROD 2         触发门控 + **块门控**：按 STOP → RESET → ADC_CTL=0xB → RUN 的顺序武装，
 *                  之后每帧由 frame_send() 再 RESET 一次重新武装一块（见 §10 的
 *                  blk_arm/frame_send 注释）。这样一帧恰好 = 一个 frame_ns 块、
 *                  `ovf` 保持 0，PC 侧看 `STAT blk=1`（或 idx38.bit3 读回）即可判 #2。
 * ★ 顺序不能反（先 RUN 后置 blk 会多收样本），也绝不能只写 0x8（H3 会关 en）。 */
static int fn_prod(int argc, char **argv)
{
    u32 v;
    int is_stop = str_eq(argv[0], "STOP");

    if (is_stop != 0) {
        g_spec_stream = 0U;
        if (g_preview_free != 0U) {
            g_preview_free = 0U;
            trig_flush();
        }
        g_prod = 0U;
        g_run  = 0U;
        blk_off();                        /* STOP：块门控回 0 */
        mmio_wr(IDX_GCTL, GCTL_STOP);
        /* ★ v1.15.0：`STOP` 也是 `REC` 的**中止**口 —— 已武装、还没 done 时写
         * `DEEP_CTL.ABORT` 把这次武装收掉（否则记录区会一直录、随后 `DEEPWIN`
         * 还可能读到一份"用户以为已经取消了"的记录）。
         * ★ 判"done 没有"必须**现读硬件**（rec_poll_done）：非阻塞 REC 之后固件
         *   可能还没轮询过 done，软件影子是"武装中"，而硬件其实已经冻结 ——
         *   拿影子判就会把一份**录好的**记录 abort 掉（记录页按 STOP 丢数据）。
         * ★ 已 done 的记录**保留**：它是完成的数据，STOP 只是停连续出帧。 */
        rec_poll_done();
        if ((g_rec_armed != 0U) && (g_rec_done == 0U)) {
            mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
            if (g_rec_mode != 0U) {
                mmio_wr(IDX_TRIG_CTL, g_rec_trig_ctl);
            }
            g_rec_armed = 0U;
            g_rec_done  = 0U;
            g_rec_warm  = 0U;
            g_rec_early = 0U;
        }
        /* ★ A7③（v1.0.0）：PROD 的**终止**作废一次测量窗口 —— 出帧期间窗口
         * 本来会被 fs_meas_poll 的 ⑤ 分支丢掉，这里把"窗口 + 连续性"一起立即清掉，
         * 下一次测量是全新的一对窗口（不会拿 PROD 之前的旧值当连续基准）。 */
        g_fs_win_on  = 0U;
        g_fs_prev_hw = 0U;
        ok_begin();
        uart_puts("STOP");
        uart_nl();
        return 0;
    }

    if (argc < 2) {
        err_reply(ERR_ARITY, "usage: PROD 0..4 (or STOP)");
        return ERR_ARITY;
    }
    if ((parse_u32(argv[1], &v) != 0) || (v > 4U)) {
        err_reply(ERR_BAD_ARG, "bad_arg (PROD 0..4)");
        return ERR_BAD_ARG;
    }
    /* ★ A16（v1.0.0）：PROD 2 = 触发门控 + 块门控。TRG 0 时硬件根本不产生触发，
     * 帧永远等不到 ⇒ 与其回 OK 让人以为在跑，不如当场说清"缺前置条件"。
     * 400 而不是 503：这不是超时，是命令组合不成立（参数/状态错）。 */
    if ((v >= 2U) && (g_trg_en == 0U)) {
        err_reply(ERR_BAD_ARG, "trig off (PROD 2..4 need TRG 1)");
        return ERR_BAD_ARG;
    }
    if ((v >= 3U) && ((g_env_on != 2U) || (g_rec_armed != 0U))) {
        err_reply(ERR_BAD_ARG, "PROD 3..4 need ENV 2 and no armed deep recording");
        return ERR_BAD_ARG;
    }
    if (g_preview_free != 0U) {
        g_preview_free = 0U;
        trig_flush();
    }
    g_prod = v;
    if (v == 0U) { g_spec_stream = 0U; }
    g_last_preview_ms = g_ms;
    g_run  = (v != 0U) ? 1U : 0U;
    g_last_frame_ms = g_ms;
    /* ★ A7③：PROD 的**起始**也作废一次窗口（同上；出帧期间不测）。 */
    g_fs_win_on  = 0U;
    g_fs_prev_hw = 0U;
    if ((v >= 2U) || ((v == 1U) && (g_env_on == 2U) && (g_rec_armed == 0U))) {
        blk_arm();                        /* 块模式：RESET → 0xB → RUN（顺序见上） */
    } else {
        blk_off();                        /* PROD 0|1：块门控回 0 */
        mmio_wr(IDX_GCTL, (v != 0U) ? GCTL_RUN : GCTL_STOP);
    }
    ok_begin();
    uart_puts("PROD ");
    uart_put_u32(v);
    uart_nl();
    return 0;
}

/* -------------------------------- 11.8 DAC / AWG ------------------------ */
/* ★ v1.12.0（T5 / SCOPE_NO_AWG）：DAC/AWG 是冻结区 —— 产品构建里这两条命令
 *   整段不编（命令 404），处理函数/影子/频率律/探测一并裁掉。
 *   测试构建（-Host）不带 SCOPE_NO_AWG ⇒ 本文件这一段与 host 判据原样保留。 */
#ifndef SCOPE_NO_AWG
static int fn_dac(int argc, char **argv)
{
    u32 v;

    if ((argc < 2) || (parse_u32(argv[1], &v) != 0) || (v > 255U)) {
        err_reply(ERR_BAD_ARG, "bad_arg (DAC 0..255)");
        return ERR_BAD_ARG;
    }
    /* H4：REC_DDS(idx51) 非 0 时硬件接管 DAC，MMIO 写 idx34 无效。
     * 所以软件写 DAC 之前**必须先写 0**。不写这一句的话，行为是
     * "命令返回 OK，但 DAC 输出纹丝不动"，极难查。
     * ★ v2.1 追加：**AWG_CFG.en（idx22 bit2）同样赢过 idx34**（board/awg_dds.sv
     *   §H4 + board_top_ps_rec §3a：dac_src_awg = en | (tuning != 0)）。
     *   只清 idx51 是不够的 —— `AWG <hz>` 之后直接 `DAC n` 会仍然被 DDS 压着。
     *   既然 `DAC n` 的语义是"交还给软件 DAC"，这里把 en 一起清（保留 shape/div/
     *   amp/off，下次 `AWG <hz>` 不用重配）。 */
    mmio_wr(IDX_AWG_CFG, g_awg_cfg & ~AWG_CFG_EN);
    g_awg_cfg &= ~AWG_CFG_EN;
    mmio_wr(IDX_REC_DDS, 0U);
    g_awg_inc = 0U;
    mmio_wr(IDX_DAC, v & 0xFFU);
    ok_begin();
    uart_puts("DAC ");
    uart_put_u32(v);
    uart_puts(" dds=0");
    uart_nl();
    return 0;
}
#endif /* SCOPE_NO_AWG */

/* AWG — 硬件波形发生器（v2.1 起**真的有硬件**：board/awg_dds.sv + idx22/idx51）
 *
 * 语法   AWG <hz> [amp] [off] [shape]
 *            shape = 0|1|2|3 或 sin|tri|sq|saw（大小写不敏感；缺省 0 = 正弦）
 *        配好并打开 DDS（amp/off 缺省 128/128）
 *        AWG 0                    关掉（idx22.en=0 且 idx51=0，DAC 回 idx34/`DAC n`）
 * 成功   # OK AWG hz=1000 f=1000 div=15 inc=0x02363c13 shape=0 amp=128 off=128 mode=fine
 *        # OK AWG hz=2000 f=2000 div=15 inc=0x046c7826 shape=1 amp=128 off=128 mode=fine
 *        # OK AWG off
 * 失败   # ERR 400 bad_arg (AWG hz=1..fs/2-1)   ← hz ≥ fs/2（Nyquist 边界退化，见下）
 *        # ERR 400 bad_arg (AWG <hz> [amp] [off] [shape])
 *        # ERR 400 bad_arg (AWG amp=0..255) / (AWG off=0..255)
 *        # ERR 400 bad_arg (AWG shape=0|1|2|3|sin|tri|sq|saw)
 *
 * ★ hz 的上限是 **fs/2 − 1**（不是 fs/2）：hz = fs/2 时 div=1、inc=0x40000000，
 *   正弦表在相位 0 与 0x80 两格上都取 128 ⇒ 输出是**恒定直流**（RTL 就这么退化）。
 *   与其回 OK 让人在示波器上找一个平线，不如直接 400。RTL 侧这一点不修。
 * ★ shape 直接进 idx22[1:0]（board/awg_dds.sv 的 shape_raw）：0 正弦（256 点表）、
 *   1 三角、2 方波（占空比 = duty/256，固件固定 128 = 50%）、3 锯齿。
 *   判据 #11 要的就是 shape=1（三角，div=2 时一帧 1024 点正好 256 个周期）；
 *   档案 `DACW 0` 是锯齿 ⇒ shape=3。
 *
 * ★ 回包打的是**硬件真的会出的频率** f=，不是请求值：32 位相位量化 + 粗调网格
 *   都会让请求值变一点点（1000.0 Hz 走细调，量化后仍是 1000；但 19290 Hz 正好
 *   落在 div=3 的粗调网格上，走粗调，inc 是表里的 0x2aaaaaaa）。
 * ★ 为什么 AWG 自己**不**做"位流里有没有 AWG"的探测、不返回 501：idx22/idx51
 *   都是只写寄存器，老位流上写进去就是丢弃，命令本身没有任何可以被判坏的读回；
 *   而"硬件在不在"由 BODE（需要真的从帧里看到 DDS 波形）与 PLCHK 判。这里回 OK
 *   但把 inc/div/mode 全打在行上 —— 用户拿示波器一看就知道有没有波形，不回
 *   501 是为了让老位流上也能先把"命令/影子"这条路径验通（任务书允许）。
 * ★ 状态影子：g_awg_cfg/g_awg_inc（两个寄存器都只写，见 §1.8）。
 * ★ 不碰 DAC 的其它语义：AWG 只写 22/51 两个号；`DAC n` 会自己把两条都交还。
 */
/* 大小写不敏感比较。命令名在分派时已被转成大写，但**参数**保持用户输入的原样，
 * 所以 shape 的名字（sin/tri/sq/saw）必须自己忽略大小写。 */
/* ★ v1.12.0（T5）：str_eq_ci 有两个用户 —— AWG 的 shape 名与 BODE 的 `auto`
 *   子模式。产品构建两个都裁 ⇒ 这里也不编；只要还有一个用户就保留。
 *   （正常 build 两者同开，写复合条件是为了单独 -NoAwg/-NoBode 也不出 warning。） */
#if !defined(SCOPE_NO_AWG) || !defined(SCOPE_NO_BODE)
static int str_eq_ci(const char *a, const char *b)
{
    while ((*a != '\0') && (*b != '\0')) {
        if (up_char(*a) != up_char(*b)) { return 0; }
        a++;
        b++;
    }
    return (*a == '\0') && (*b == '\0');
}
#endif /* !SCOPE_NO_AWG || !SCOPE_NO_BODE */

/* AWG 的 shape 参数：接受 0..3 或名字 sin/tri/sq/saw（大小写不敏感）。
 * 名字↔数字的映射与 board/awg_dds.sv 的 shape_raw() 一一对应。 */
/* v1.12.0（T5 / SCOPE_NO_AWG）：shape 解析与 fn_awg 同属冻结面，产品构建不编。 */
#ifndef SCOPE_NO_AWG
static int parse_awg_shape(const char *s, u32 *out)
{
    u32 v;

    if (parse_u32(s, &v) == 0) {
        if (v > 3U) { return -1; }
        *out = v;
        return 0;
    }
    if (str_eq_ci(s, "sin") != 0) { *out = AWG_SHAPE_SINE;   return 0; }
    if (str_eq_ci(s, "tri") != 0) { *out = AWG_SHAPE_TRI;    return 0; }
    if (str_eq_ci(s, "sq")  != 0) { *out = AWG_SHAPE_SQUARE; return 0; }
    if (str_eq_ci(s, "saw") != 0) { *out = AWG_SHAPE_SAW;    return 0; }
    return -1;
}

static int fn_awg(int argc, char **argv)
{
    u32 hz, amp = AWG_AMP_DEF, off = AWG_OFF_DEF, shape = AWG_SHAPE_DEF;
    u32 fs, div = AWG_DIV_MIN, inc = 0U, f_act = 0U, mode = 1U;

    if ((argc < 2) || (argc > 5)) {
        err_reply(ERR_BAD_ARG, "bad_arg (AWG <hz> [amp] [off] [shape])");
        return ERR_BAD_ARG;
    }
    if (parse_u32(argv[1], &hz) != 0) {
        err_reply(ERR_BAD_ARG, "bad_arg (AWG <hz> [amp] [off] [shape])");
        return ERR_BAD_ARG;
    }
    if (argc >= 3) {
        if ((parse_u32(argv[2], &amp) != 0) || (amp > 255U)) {
            err_reply(ERR_BAD_ARG, "bad_arg (AWG amp=0..255)");
            return ERR_BAD_ARG;
        }
    }
    if (argc >= 4) {
        if ((parse_u32(argv[3], &off) != 0) || (off > 255U)) {
            err_reply(ERR_BAD_ARG, "bad_arg (AWG off=0..255)");
            return ERR_BAD_ARG;
        }
    }
    if (argc >= 5) {
        if (parse_awg_shape(argv[4], &shape) != 0) {
            err_reply(ERR_BAD_ARG, "bad_arg (AWG shape=0|1|2|3|sin|tri|sq|saw)");
            return ERR_BAD_ARG;
        }
    }

    /* AWG 0 = 关。**先判 0**：hz=0 不能走下面的范围检查（fs/2 检查会把它当"太小"）。 */
    if (hz == 0U) {
        awg_off();
        ok_begin();
        uart_puts("AWG off");
        uart_nl();
        return 0;
    }

    /* ★ F4：AWG 的频率律要 fclk（awg_fs_conv）⇒ 第一条 AWG 前先保证时基。
     * 这一步只在"一次测量都还没有"时才真的等（≤200 ms）；已有实测值立刻返回。 */
    (void)fs_ensure();

    /* 范围：0 < hz < fs/2（fs = fclk/312，DAC 的转换节拍，不是帧内 fs）。
     * ★ 上限是 fs/2 **减一**：hz = fs/2 时 div=1、inc=0x40000000，相位每拍只在
     *   0/0x80 两格跳，正弦表那两格都取 128 ⇒ 输出恒定直流（Nyquist 边界退化）。
     *   RTL 那一点不修，固件直接拒掉，免得回 OK 让用户在示波器上找平线。 */
    fs = awg_fs_conv();
    if (hz >= (fs / 2U)) {
        err_reply(ERR_BAD_ARG, "bad_arg (AWG hz=1..fs/2-1)");
        return ERR_BAD_ARG;
    }

    awg_program(hz, amp, off, shape, &div, &inc, &f_act, &mode);

    ok_begin();
    uart_puts("AWG hz=");
    uart_put_u32(hz);
    uart_puts(" f=");
    uart_put_u32(f_act);
    uart_puts(" div=");
    uart_put_u32(div);
    uart_puts(" inc=");
    uart_put_hex(inc);
    uart_puts(" shape=");
    uart_put_u32(shape);
    uart_puts(" amp=");
    uart_put_u32(amp);
    uart_puts(" off=");
    uart_put_u32(off);
    uart_puts((mode == 0U) ? " mode=coarse" : " mode=fine");
    uart_nl();
    return 0;
}
#endif /* SCOPE_NO_AWG */

/* -------------------------------- 11.9 PLCHK ----------------------------
 * 一句话：**PL 到底在不在**。
 *   以前这个问题只能靠 banner 里那条 magic 猜，而 banner 只在开机打一次：
 *   上板时 PL 掉了（或者烧的是旧位流）根本没机会重查。PLCHK 就是把这个判据
 *   做成一条随时能敲的命令。
 * 判据只有一条、而且是硬的：idx52(SYS_ID) == "SCOP"(0x53434F50)。
 *   读到它就说明 AXI 通路真的通到了 rec_mmio（不是停在总线上、也不是读到
 *   全 0/全 1）。idx53(SYS_VER) 只打出来配对比对，**不参与判定** —— 版本号
 *   对不上是"程序和位流不是同一批"，不是"PL 没起来"，两件事不能混。
 * 顺手把采集链三件套也打在同一行（cnt/st/lvl）：ok=1 但 lvl 恒 0、cnt 不涨，
 *   就是"PL 活着但采样没跑"——这一眼比事后翻文档快得多。
 * 失败：`# ERR 500 pl_not_ready id=0x........`，返回 500（5xx = 硬件/状态不配合，
 *   4xx 是命令本身有问题，别混）。退出码语义由上层（PC 侧）自己判。
 * 注：idx52 读不出来时**不要**再往下读 idx40 下结论 —— 所以这里先判 id，
 *   不 ok 就直接返回，后面那几个 MMIO 读一次都不做（PL 没配好时那些读到的
 *   全是垃圾，打出来只会误导）。 */
static int fn_plchk(int argc, char **argv)
{
    u32 id, ver, cnt, st, lvl, pair, tst, tcnt;

    (void)argc;
    (void)argv;
    id  = mmio_rd(IDX_SYS_ID);
    ver = mmio_rd(IDX_SYS_VER);

    if (id != SCOPE_RTL_MAGIC) {
        uart_puts("# ERR ");
        uart_put_u32((u32)ERR_HW);            /* 500：硬件/状态不配合 */
        uart_puts(" pl_not_ready id=");
        uart_put_hex(id);
        uart_nl();
        g_errs++;
        return ERR_HW;
    }

    cnt = mmio_rd(IDX_ADC_CNT);
    st  = mmio_rd(IDX_ADC_ST);
    lvl = mmio_rd(IDX_ADC_LVL);
    /* idx58 ADC_PAIR = {8'b0, dac_byte_eff[7:0], adc_last[7:0]}：一次读同时拿到
     * "DAC 侧硬件眼里的字节"和"最新一次转换的低 8 位"。加这条是因为**没有别的
     * 读通路**能观测 DAC 写有没有真的到硬件 —— H6 说 PS 变体的 dac_byte_eff
     * 硬接 0xFF、H4 说 REC_DDS≠0 时硬件接管，这两条以前只能靠读文档相信。
     * 追加在行尾（前缀不变），PC 侧按名字取值，不会破坏既有判据。 */
    pair = mmio_rd(IDX_ADC_PAIR);
    /* 触发状态 (idx45 bit0=fired bit1=above) 与触发计数 (idx46)。
     * 加这两项是因为**没有任何命令读得到它们** —— `STAT trg=` 打的是软件影子
     * （"触发开没开"），不是硬件"到底触发过没有"。不读 idx45/46 就没法验收
     * 触发链路（LVL/TRG/EDGE 写完到底有没有生效）。都追加在行尾。 */
    tst  = mmio_rd(IDX_TRIG_ST);
    tcnt = mmio_rd(IDX_TRIG_CNT);

    uart_puts("# PLCHK id=");
    uart_put_hex(id);
    uart_puts(" ver=");
    uart_put_hex(ver);
    uart_puts(" ok=1");
    uart_puts(" cnt=");
    uart_put_u32(cnt);
    uart_puts(" st=");
    uart_put_hex(st);
    uart_puts(" lvl=");
    uart_put_u32(lvl);
    uart_puts(" pair=");
    uart_put_hex(pair);
    uart_puts(" trig=");
    uart_put_hex(tst);
    uart_puts(" tcnt=");
    uart_put_u32(tcnt);
    uart_nl();
    return 0;
}

/* -------------------------------- 11.10 PLCLK ----------------------------
 * 一句话：**FCLK0 到底有没有在跑**（以及 PS 时基准不准，见下面 TICK）。
 * 为什么 PLCHK 不够：PLCHK 的第一次 mmio_rd 就可能永不返回（真板现状），
 * 而 FCLK0 / LVL_SHFTR / FPGA_RST 都是 PS 私有 SLCR 寄存器，**不经过 PL
 * 互连**，所以即使 0x4001_xxxx 挂死，这条命令照样能回。
 * ★ **绝不写 SLCR**（含 FCLK0）：只读寄存器；`PLCLK TICK <ms>` 也只是等一段
 *   时间再读 Global Timer，一个寄存器都不写。act=0 时追加 warn=clkoff，
 *   让 PC 侧一眼判定。
 * 打印格式（实际是**一行**，这里折行只为排版；2026-11-29 起追加
 * arm / uartclk / pll_arm / pll_io / pll_ddr / fclk_m / fps100）：
 *   # PLCLK clk=0x........ act=<0|1> div0=<n> div1=<n> sel=<n> lvl=0x........ rst=0x........
 *     arm=0x........ uartclk=0x........ pll_arm=0x........ pll_io=0x........ pll_ddr=0x........
 *     fclk_m=<实测 Hz> fps100=<每样本拍数×100> [warn=clkoff]
 * 带参数时先走时基标定分支（`PLCLK TICK <ms>`，默认 1000，限 50..8000）：
 *   # PLCLK TICK begin ms=<g_ms>
 *   # PLCLK TICK end dtms=<n> dgt=0x<counts>
 */
#define PLCLK_RT_SPIN 200000U   /* PLCLK RT 每次投递的轮询上限（与 RV_SPIN 同量级；
                                 * 定义在这里是因为 RV_SPIN 在 §11.14 才出现） */

static int fn_plclk(int argc, char **argv)
{
    u32 clk, lvl, rst;

    /* PLCLK TICK <ms>：时基标定。只做一件事 —— 把 Global Timer 的原生计数
     * 和 g_ms 一起打出来，让 PC 端用**自己的墙钟**算出 GT 到底多少 Hz。
     * 这是唯一能把 PS 时基对准外部绝对时间的办法（PL 侧计数器转一圈还是
     * 自己的时基，循环论证）。格式（两行，便于抓时间戳）：
     *   # PLCLK TICK begin ms=<g_ms>
     *   # PLCLK TICK end dtms=<n> dgt=0x<counts>
     * dgt 是 GT 原始计数差（u32：333 MHz 下 12.9 s 才溢出，窗口限 8 s）。 */
    if ((argc >= 2) && (str_eq(argv[1], "TICK"))) {
        u32 want = 1000U;
        u32 ms0;
        u64 gt0;

        if (argc >= 3) { (void)parse_u32(argv[2], &want); }
        if (want < 50U)    { want = 50U; }
        if (want > 8000U)  { want = 8000U; }

        /* ★ 先把攒下的账结平再取窗口起点：`g_ms` 只在 tick_poll() 里前进，
         *   如果前一跳命令是 CAP/PRE（一起发几百毫秒的串口数据），这段时间
         *   的账还挂着；不结算的话下面第一次 tick_poll 会把它们一次性加进
         *   g_ms，窗口立刻"看起来已经过了 450 ms"—— 上板实测"等 1000 ms
         *   只等了 553 ms"就是这么来的（docs/上板记录_v1.md §7.7）。 */
        tick_poll();
        ms0 = g_ms;
        gt0 = gt_read();
        uart_puts("# PLCLK TICK begin ms=");
        uart_put_u32(ms0);
        uart_nl();
        while (elapsed_ms(ms0) < want) { tick_poll(); }
        uart_puts("# PLCLK TICK end dtms=");
        uart_put_u32(elapsed_ms(ms0));
        uart_puts(" dgt=");
        uart_put_hex((u32)(gt_read() - gt0));
        uart_nl();
        return 0;
    }

    /* PLCLK RT —— 板上"写 idx79 → 读到 ACK"的往返实测（v1.13.0 / M.7）----------
     * 为什么需要它：台子给的切换延迟 1.02–1.35 µs（37..42 拍 @36.326 MHz）只是
     *   **仿真**值，板级串口分辨率只有 1 ms，量不到 µs。本子命令用 A9 的 Global
     *   Timer（CPU/2 = 333.33 MHz ⇒ 1 个 GT 计数 = 3.0 ns）在 **PS 侧**夹住一次
     *   完整的任务投递，不需要任何外部仪器（示波器/GPIO 那套不做）。
     * ★ 指标定义（报告里必须原样写，别混口径）：
     *   起点 t0 = mmio_wr(IDX_RV_TASK) 之前；
     *   taken   = 第一次读到 {task,epoch} 对上且 busy|done 的 ACK；
     *   done    = 第一次读到同一 {task,epoch} 且 done=1 的 ACK。
     *   ⇒ 这是 **PS 写 1 个字 + 轮询 ACK 的往返**：含 AXI 写/读、软核轮询周期，
     *     done 那段还含**任务体本身的执行时间**。**不是** PL 内部"任务字锁存、到
     *     软核取到"的纯延迟（那一段台子/示波器才能单独量）。
     *   任务取 task 2（k=1）：台子实测体 23,722 拍 ≈ 0.65 ms；RVZ 体 51,020 拍
     *   （1.4 ms）⇒ 取快的那个，尽量少让"干活时间"盖住投递本身。
     * N = 200 次；输出 min/avg/max（ns）。host 没有时基（g_time_src != 1）⇒
     *   src=none、三个数全 0：确定性回包（host 判据只钉"能回、格式对"）。
     * 不改命令表条数（PLCLK 本来就是 argc=-1）、不改任何既有判据。 */
    if ((argc >= 2) && (str_eq(argv[1], "RT"))) {
        const u32 n_rt = 200U;
        u32 i, spin, ep;
        u32 ns_t_min = 0xFFFFFFFFUL, ns_t_max = 0U;
        u32 ns_d_min = 0xFFFFFFFFUL, ns_d_max = 0U;
        u64 sum_t = 0ULL, sum_d = 0ULL, d_t, d_d;
        u32 gw0 = 0U, gw1 = 0U, gwd = 0U;  /* 0 = GT 没读（host / 时基不可用） */

        if ((mmio_rd(IDX_FEATVER) != RV_DISPATCH_FEATVER)
            || ((mmio_rd(IDX_RTL_CAPS) & RTL_CAP_RV_TASK_OK) == 0U)) {
            err_reply(ERR_NOT_IMPL,
                      "not_impl (PLCLK RT needs the resident dispatcher + RV_TASK reachable)");
            return ERR_NOT_IMPL;
        }
        for (i = 0U; i < n_rt; i++) {
            u32 word, ack = 0U;
            u32 got_t = 0U, got_d = 0U;

            g_rv_epoch = (g_rv_epoch + 1U) & 0xFFU;
            if (g_rv_epoch == 0U) { g_rv_epoch = 1U; }
            ep   = g_rv_epoch;
            word = RV_TASK_WORD(RV_TASK_DEEPENV, ep, 1U);   /* task 2, k=1 -> n=1024 */
            gw0 = (g_time_src == 1U) ? (u32)gt_read() : 0U;
            mmio_wr(IDX_RV_TASK, word);
            /* 一个轮询循环里同时记 taken 与 done（快任务可能直接看到 done） */
            for (spin = 0U; spin < PLCLK_RT_SPIN; spin++) {
                ack = mmio_rd(IDX_RV_ACK);
                if ((ack & RV_ACK_TASK_MASK) != (RV_TASK_DEEPENV & RV_ACK_TASK_MASK)) {
                    continue;
                }
                if (((ack >> RV_ACK_EPOCH_SHIFT) & RV_ACK_EPOCH_MASK) != ep) { continue; }
                if ((ack & RV_ACK_ERR) != 0U) { break; }
                if ((got_t == 0U)
                    && ((ack & (RV_ACK_BUSY | RV_ACK_DONE)) != 0U)) {
                    gw1   = (g_time_src == 1U) ? (u32)gt_read() : 0U;
                    got_t = 1U;
                }
                if ((ack & RV_ACK_DONE) != 0U) {
                    gwd   = (g_time_src == 1U) ? (u32)gt_read() : 0U;
                    got_d = 1U;
                    break;
                }
            }
            if (got_d == 0U) {
                char mbuf[64];
                char *mp = mbuf;

                mp = fmt_str(mp, "rv_timeout (PLCLK RT iter ");
                mp = fmt_num(mp, i);
                mp = fmt_str(mp, " no ACK done)");
                *mp = '\0';
                err_reply(ERR_TIMEOUT, mbuf);
                return ERR_TIMEOUT;
            }
            if (got_t == 0U) { gw1 = gwd; }
            d_t = (u64)(gw1 - gw0);
            d_d = (u64)(gwd - gw0);
            /* ns = 计数 × 1000 / 333.33（GT_DIV_US = 333）；u64 不会溢出
             * （20 ms 的超时窗口只有 6.7e6 计数）。 */
            {
                u32 ns_t = (u32)((d_t * 1000ULL) / (u64)GT_DIV_US);
                u32 ns_d = (u32)((d_d * 1000ULL) / (u64)GT_DIV_US);

                sum_t += (u64)ns_t;
                sum_d += (u64)ns_d;
                if (ns_t < ns_t_min) { ns_t_min = ns_t; }
                if (ns_t > ns_t_max) { ns_t_max = ns_t; }
                if (ns_d < ns_d_min) { ns_d_min = ns_d; }
                if (ns_d > ns_d_max) { ns_d_max = ns_d; }
            }
            wdt_feed();
        }
        uart_puts("# PLCLK RT n=");
        uart_put_u32(n_rt);
        uart_puts(" task=2 k=1 taken_min=");
        uart_put_u32(ns_t_min);
        uart_puts(" taken_avg=");
        uart_put_u32((u32)(sum_t / (u64)n_rt));
        uart_puts(" taken_max=");
        uart_put_u32(ns_t_max);
        uart_puts(" done_min=");
        uart_put_u32(ns_d_min);
        uart_puts(" done_avg=");
        uart_put_u32((u32)(sum_d / (u64)n_rt));
        uart_puts(" done_max=");
        uart_put_u32(ns_d_max);
        uart_puts((g_time_src == 1U) ? " src=gt" : " src=none");
        uart_nl();
        return 0;
    }

    clk = slcr_rd(FPGA0_CLK_CTRL_OFST);
    lvl = slcr_rd(LVL_SHFTR_EN_OFST);
    rst = slcr_rd(FPGA_RST_CTRL_OFST);

    uart_puts("# PLCLK clk=");
    uart_put_hex(clk);
    uart_puts(" act=");
    uart_put_u32(fclk_act(clk));
    uart_puts(" div0=");
    uart_put_u32(fclk_div0(clk));
    uart_puts(" div1=");
    uart_put_u32(fclk_div1(clk));
    uart_puts(" sel=");
    uart_put_u32(fclk_sel(clk));
    uart_puts(" lvl=");
    uart_put_hex(lvl);
    uart_puts(" rst=");
    uart_put_hex(rst);
    /* 源时钟反推用：CPU 分频 / UART 分频 / 三个 PLL 的 CTRL 原件。
     * UART 这一项是**已知锚点**（BAUDGEN 校准过 ⇒ UART 参考时钟 86.4 MHz），
     * 拿它就能验算 IO PLL 到底多少 MHz，再用同一套模型算 FCLK0。 */
    uart_puts(" arm=");
    uart_put_hex(slcr_rd(ARM_CLK_CTRL_OFST));
    uart_puts(" uartclk=");
    uart_put_hex(slcr_rd(UART_CLK_CTRL_OFST));
    uart_puts(" pll_arm=");
    uart_put_hex(slcr_rd(PLL_ARM_CTRL_OFST));
    uart_puts(" pll_io=");
    uart_put_hex(slcr_rd(PLL_IO_CTRL_OFST));
    uart_puts(" pll_ddr=");
    uart_put_hex(slcr_rd(PLL_DDR_CTRL_OFST));
    /* 实测时钟（与 STAT 同源，来自 §5b 的窗口）：fclk_m = 实测 fclk，
     * fps100 = 每样本拍数 ×100（31200 = 312.00，设计意图见 SPEC H1）。 */
    uart_puts(" fclk_m=");
    uart_put_u32(g_fclk_meas);
    uart_puts(" fps100=");
    uart_put_u32(g_cyc_per_smp);
    /* v2.0 追加：最近一次 FFT 的**纯计算**耗时（µs，Global Timer 量的）。
     * 为什么放在 PLCLK 而不是 FFT 的回包里：FFT 回包的行格式是契约（五个字段），
     * 不许加尾巴；PLCLK 本来就是"现场诊断一行"，追加测量值最自然。
     * 0 = 还没跑过 FFT / 时基不可用（host 自测恒 0）。 */
    uart_puts(" fftus=");
    uart_put_u32(g_fft_us);
    if (fclk_act(clk) == 0U) { uart_puts(" warn=clkoff"); }
    uart_nl();
    return 0;
}

/* -------------------------------- 11.11 MEAS -----------------------------
 * `MEAS`：取**一帧完整数据**（g_ns 点）算整数 min/max/vpp/mean，并把它们
 * 同时写进 idx16..19（SPEC_v2 §3 的 MEAS_MIN/MAX/MEAN/CNT 影子）缓存一份。
 *
 * 回包（**一行**，字段顺序冻结；v2.6 只在**尾部追加** f/fz/snr）：
 *   # MEAS min=<n> max=<n> vpp=<n> mean=<n> cnt=<n> frames=<n> \
 *          f=<hz|none> fz=<hz|none> snr=<‰|none>
 *   · min/max = 12 位码（0..4095）的极小/极大；
 *   · vpp     = max − min（整数，不会溢出：≤ 4095）；
 *   · mean    = sum/cnt 的**整数除法**（向零截断；样本全为非负，所以就是 floor）；
 *   · cnt     = 实际参与统计的样本数（成功时 == g_ns）；
 *   · frames  = 本次测量累加的完整帧数。v2.0 只取一帧 ⇒ 恒为 1
 *               （留这个字段是为了将来"多帧平均"不改行格式）。
 *   · f       = `est_fft_peak` 的谱峰插值频率（Hz，四舍五入到 1 Hz）——**频域**；
 *   · fz      = `est_zero_cross` 的最小二乘过零回归频率（Hz，四舍五入）——**时域**，
 *               两条腿互相独立：正弦/方波低频段 fz 最稳，高频段 f 才靠得住；
 *   · snr     = 1000·P[k*]/(ΣP−P[k*])（‰，与 FFT 的 snr= 同口径）。
 *   ★ 三者**任一失败就打 `none`**（估计器返回 1 = 不可用 / -1 = 参数错），
 *     绝不瞎给数；字段名/顺序/既有含义一个字都没动（老解析按名字取前缀即可）。
 *   ★ n_fft = g_ns 向下取到 2 的幂（128/256/512/1024）：`est_fft_peak` 只收这
 *     四档（estim.h §1），g_ns 不是 2 的幂时用帧首 n_fft 点；g_ns < 128 ⇒ f=none。
 *     `est_zero_cross` 收 8..1024 任意 n ⇒ fz 用整帧（更长的窗口更稳）。
 * 失败：
 *   # ERR 503 fifo_timeout   取不到完整一帧（fifo_drain 提前收工）
 *   # ERR 500 hw_fail        idx52 魔术不对 / idx40 读成 AXI 无应答哨兵值
 * ★ 全程无浮点、无 libm：只有整数加/比较/除法（估计器也是纯定点）。
 * ★ 取数走 frame_grab()，所以 MEAS 也会更新 pst / alm / cnt64（与 CAP 一致）。
 */
static int fn_meas(int argc, char **argv)
{
    u32 n, i, mn, mx, sum, mean;
    u32 fs_hz, n_fft, f_hz = 0U, fz_hz = 0U, snr = 0U, est_mag = 0U;
    int have_f, have_fz;

    (void)argc;
    (void)argv;
    /* 先判"寄存器根本读不到"：魔术不对 = 位流没起来；idx40=0xFFFFFFFF = AXI 无应答。
     * 这两条必须在取数**之前**判，否则会把垃圾样本当测量结果发出去。 */
    if ((mmio_rd(IDX_SYS_ID) != SCOPE_RTL_MAGIC)
        || (mmio_rd(IDX_ADC_CNT) == SCOPE_CNT_INVALID)) {
        err_reply(ERR_HW, "hw_fail (adc regs unreadable)");
        return ERR_HW;
    }
    /* ★ F4：MEAS 的 fs=/f= 要 fclk ⇒ 第一条之前先保证时基（≤200 ms）。 */
    (void)fs_ensure();
    blk_off();                      /* 一次性测量：退出块模式 */

    n = frame_grab(g_ns);
    if (n < g_ns) {
        err_reply(ERR_TIMEOUT, "fifo_timeout");
        return ERR_TIMEOUT;
    }

    mn  = 0xFFFFU;
    mx  = 0U;
    sum = 0U;
    for (i = 0U; i < n; i++) {
        u32 c = (u32)g_samp[i];
        if (c < mn) { mn = c; }
        if (c > mx) { mx = c; }
        sum += c;                       /* ≤ 1024×4095 = 4.19e6，u32 足够 */
    }
    mean = sum / n;                     /* 向零截断 */

    g_meas_min  = mn;
    g_meas_max  = mx;
    g_meas_mean = mean;
    g_meas_cnt  = n;
    /* ★ v3.11（J1）：这里原来还有四笔"寄存器影子"写（idx16..19 = MEAS_MIN/MAX/
     * MEAN/CNT）。那四个号现在是深存储的**软核读口**（RV_DP_ADDR/DATA/ST/CTL，
     * 见 scope_v1.h 的 v3.11 段）：写 idx16 = 发一次记录区读、写 idx19 = 改 DP 的
     * done 位 —— 每做一次 MEAS 就往别人的寄存器里打一拳，还可能把"已冻结"清掉。
     * 所以四笔写全删；数据留在软件影子 g_meas_*（回包本来就带，PC 侧没依赖）。 */

    /* ---- v2.6（W2）：三个追加字段（纯计算，都在**同一帧**上，不再取数）----
     * ★ 为什么不用 frame_grab 的第二帧：MEAS 的语义是"这一帧的统计量"，
     *   多取一帧会改 pst/cnt64 的语义、也白花一帧时间。相位差法只在 FFT 里做
     *   （那里 fp= 已经明确说了"两帧、Δt=n/fs"）。 */
    fs_hz = frame_fs_hz();
    /* n_fft：向下取到 2 的幂（估计器只收 128/256/512/1024） */
    if      (n >= SCOPE_FFT_MAX) { n_fft = SCOPE_FFT_MAX; }   /* 1024 */
    else if (n >= SCOPE_FFT_MID) { n_fft = SCOPE_FFT_MID; }   /*  512 */
    else if (n >= SCOPE_FFT_256) { n_fft = SCOPE_FFT_256; }   /*  256 */
    else if (n >= SCOPE_FFT_MIN) { n_fft = SCOPE_FFT_MIN; }   /*  128 */
    else                         { n_fft = 0U; }              /* < 128：无频域估计 */

    have_f  = ((n_fft != 0U)
               && (est_fft_peak(g_samp, n_fft, fs_hz, &f_hz, &est_mag, &snr) == 0)) ? 1 : 0;
    have_fz = (est_zero_cross(g_samp, n, fs_hz, &fz_hz) == 0) ? 1 : 0;

    uart_puts("# MEAS min=");
    uart_put_u32(mn);
    uart_puts(" max=");
    uart_put_u32(mx);
    uart_puts(" vpp=");
    uart_put_u32(mx - mn);
    uart_puts(" mean=");
    uart_put_u32(mean);
    uart_puts(" cnt=");
    uart_put_u32(n);
    uart_puts(" frames=1");
    uart_puts(" f=");
    if (have_f != 0) { uart_put_u32(f_hz); } else { uart_puts("none"); }
    uart_puts(" fz=");
    if (have_fz != 0) { uart_put_u32(fz_hz); } else { uart_puts("none"); }
    uart_puts(" snr=");
    if (have_f != 0) { uart_put_u32(snr); } else { uart_puts("none"); }
    uart_nl();
    return 0;
}

/* -------------------------------- 11.12 FFT ------------------------------
 * `FFT [N]`，N ∈ {128, 256, 512, 1024}，缺省 = 当前 ns 向上取到最近的允许值。
 *   ★ 128 档与档案对齐（丢失项目自己的软件 FFT 就是 128 点 Hann + Q15 旋转因子，
 *     证据 `sw/ps/rv_image.h`）；256/512/1024 是 v2 扩展，四档共用一张表。
 *
 * 回包（一行，字段顺序冻结；v2.6 在**尾部追加** snr/fp，老解析仍然兼容）：
 *   # FFT n=<N> fs=<hz> bin=<k> f=<hz|none> mag=<n> dc=<n> thd=<pct> snr=<‰|none> fp=<hz|n/a>
 *
 * ★★ 刻度定义（#14/#15 靠它判，必须写死）★★
 *   1) 输入码 code[n]（12 位，0..4095）先去中点：x[n] = code[n] − 2048（±2048）；
 *   2) **Hann 窗**：w[n] = (32767 − cos(2πn/N))/2（Q15，0..32767），
 *      p[n] = (x[n] × w[n]) >> 15（算术右移，|p| ≤ 2048）；
 *      ★ v2.6 修了 fft_cos_q15() 的符号/越界缺陷：**现在才真的是 Hann**
 *        （旧代码后半段是镜像的"整流余弦"窗，见 fft_cos_q15 的注释）；
 *   3) X[k] = Σ p[n]·e^(−j2πnk/N)，用 Q15 旋转因子、**int32 蝶形**，
 *      旋转因子乘法中间量用 int64（ARM 上就是 smull，一条指令）；
 *      |X[k]| ≤ Σ|p| ≤ N×2048 = 2,097,152 ≪ 2^31 ⇒ **N=1024 满量程也不会溢出**；
 *   4) mag = |X[bin]|（**未归一化**的窗内幅度，峰值幅度）。
 *      刻度换算：正弦峰值幅度 A（码）⇒ |X[bin]| ≈ A·N/4（Hann 相干增益 1/2，
 *      单边谱再 1/2）；满量程方波（±2047）⇒ |X| 峰值仍在 2e6 量级。
 *      **mag 是加窗后的幅度**（这句是 #14/#15 的判据口径），不是时域峰峰值。
 *      ★ v2.6：有主频时 mag 直接取 `est_fft_peak` 的返回值（同一刻度；唯一
 *        差别是估计器按**样本均值**去直流，老代码按固定中点 2048）；无主频
 *        （f=none）时退回本文件 argmax 的 |X[bin]| —— 两种都是实测值，不撒谎。
 *   5) dc = |X[0]| = |Σ p[n]|（相对 2048 中点的直流分量，同一刻度）；
 *   6) thd = 100 · sqrt(Σ_{m=2..5} |X[m·bin]|²) / |X[bin]|（整数，截断），
 *      m·bin 落在正频半区外的那几项不计；mag=0 时 thd=0。
 *      ★ 归一化**始终**用 argmax 的 |X[bin]|（不是估计器的 mag），刻度不变；
 *        v2.6 修窗之后 thd 会变小（旁瓣被压低是 Hann 的应有行为）。
 *
 * ★ 为什么 bin 只搜 k=1..N/2：实输入的频谱是**共轭对称**的（|X[k]|=|X[N−k]|），
 *   负频那半区没有新信息；不限制的话 argmax 可能随机落到 N−k，f 就会报成
 *   "接近 Nyquist 的假频率"。所以 bin 取正频半区的 argmax（跳过 DC），
 *   fs = 同一个实测 fclk / (312 × rate)（与 STAT fs= 同源）。
 *
 * ★★ v2.6（W2）`f=` 的口径变了（唯一变值的字段）★★
 *   旧：f = ceil(bin × fs / N) —— 分辨率就是一个 bin（fs/N = 113.7 Hz @116425），
 *       而且对"离 bin 多远"完全看不见（bin 对齐时误差 0，偏半个 bin 时差 57 Hz）。
 *   新：f = `est_fft_peak_mhz()` 的**亚 bin 插值**结果（对数幅度三点抛物线），
 *       四舍五入到 1 Hz；实测 |Δf| ≤ 0.018 bin（estim.h §1）。用 mHz 变体是为了
 *       低频段（f < 500 Hz）不被 1 Hz 量化吃掉 0.1% 判据。
 *   `bin=` 仍是 argmax（与估计器的谱峰是同一个峰），老判据照旧可读。
 *   snr = 1000·P[k*] / (ΣP − P[k*])（‰；EST_SNR_MIN=400 是"有主频"门限）。
 *   fp  = 相位差法（`est_phase_freq`，两帧、Δt = n/fs）：★ v3.4（W3）**一次
 *         `frame_grab(2n)`** 拿 2048 点、劈成两半（y1=g_samp[0..n)、y2=g_samp[n..2n)），
 *         两帧真的相邻。旧写法"两次 frame_grab(n)"中间夹着 W7 的 rvz 校验
 *         （~1.6 ms ≈ 186 样本），真板 AWG 1 kHz 实测 fp=1053（偏 5.3%）——
 *         已修。取不到 2n 点（短帧/溢出）或估计器返回 1/2 ⇒ `fp=n/a`。
 *         适用条件（estim.h §2）：两帧内频率漂移 < fs/(2n)、k* ≥ 3、
 *         离 Nyquist ≥ 4 bin、两帧幅度比 ∈ [1/2, 2]。不满足就报 n/a，不瞎给数。
 *   无主频（`est_fft_peak` 返回 1）⇒ `f=none snr=none`（整行仍可解析），
 *     且**不再取第二帧**（省一帧时间）；`fp` 此时必然是 `n/a`。
 *
 * ★ 旋转因子表：const 的 1024 点表（cos/sin 各 512 项，Q15，k=0..511 = 0..π）。
 *   128/256/512 点**不用另建表**：蝶形里角度索引本来就按 1024 点栅格算
 *   （index = j × 1024/len），N=128/256/512 只是 len 更小，索引天然落在同一张表上；
 *   Hann 窗的 cos 也用这张表 + 对称性（cos(2π−θ) = +cos θ）现算。
 *   ⇒ .rodata 只多 2 KB，没有第二张 1024 点表。
 *   ★ 表本身只有 512 项（0..π）：θ = π 那一点由 fft_cos_q15() 直接返回 −32767，
 *     不许再去索引 [512]（v2.6 之前的越界读就出在这里）。
 *
 * ★ 计时：N=1024 在真板 A9（667 MHz）上实测 **见 §11.12 末尾的 v2 上板记录**
 *   （PLCLK 的 fftus= 就是这个数：纯计算、不含取数/串口）。任务要求 <100 ms。
 *   ★ v2.6 起 fftus= **仍然只量老 FFT 核心那一次 fft_run**（口径不变，上板记录
 *     可比）；估计器的第二次 FFT + 相位差 lock-in 另计，不在这个字段里。
 */
#define FFT_TW_MASK   511U          /* 表索引上界（1024 点栅格的 0..511 = 0..π） */
#define FFT_FULL_IDX  1024U
#define FFT_HANN_ONE  32767         /* Q15 的 1.0（32768 装不进 s16） */

static const s16 FFT_TW_COS[512] = {
     32767,  32766,  32765,  32761,  32757,  32752,  32745,  32737,  32728,  32717,  32705,  32692,
     32678,  32663,  32646,  32628,  32609,  32589,  32567,  32545,  32521,  32495,  32469,  32441,
     32412,  32382,  32351,  32318,  32285,  32250,  32213,  32176,  32137,  32098,  32057,  32014,
     31971,  31926,  31880,  31833,  31785,  31736,  31685,  31633,  31580,  31526,  31470,  31414,
     31356,  31297,  31237,  31176,  31113,  31050,  30985,  30919,  30852,  30783,  30714,  30643,
     30571,  30498,  30424,  30349,  30273,  30195,  30117,  30037,  29956,  29874,  29791,  29706,
     29621,  29534,  29447,  29358,  29268,  29177,  29085,  28992,  28898,  28803,  28706,  28609,
     28510,  28411,  28310,  28208,  28105,  28001,  27896,  27790,  27683,  27575,  27466,  27356,
     27245,  27133,  27019,  26905,  26790,  26674,  26556,  26438,  26319,  26198,  26077,  25955,
     25832,  25708,  25582,  25456,  25329,  25201,  25072,  24942,  24811,  24680,  24547,  24413,
     24279,  24143,  24007,  23870,  23731,  23592,  23452,  23311,  23170,  23027,  22884,  22739,
     22594,  22448,  22301,  22154,  22005,  21856,  21705,  21554,  21403,  21250,  21096,  20942,
     20787,  20631,  20475,  20317,  20159,  20000,  19841,  19680,  19519,  19357,  19195,  19032,
     18868,  18703,  18537,  18371,  18204,  18037,  17869,  17700,  17530,  17360,  17189,  17018,
     16846,  16673,  16499,  16325,  16151,  15976,  15800,  15623,  15446,  15269,  15090,  14912,
     14732,  14553,  14372,  14191,  14010,  13828,  13645,  13462,  13279,  13094,  12910,  12725,
     12539,  12353,  12167,  11980,  11793,  11605,  11417,  11228,  11039,  10849,  10659,  10469,
     10278,  10087,   9896,   9704,   9512,   9319,   9126,   8933,   8739,   8545,   8351,   8157,
      7962,   7767,   7571,   7375,   7179,   6983,   6786,   6590,   6393,   6195,   5998,   5800,
      5602,   5404,   5205,   5007,   4808,   4609,   4410,   4210,   4011,   3811,   3612,   3412,
      3212,   3012,   2811,   2611,   2410,   2210,   2009,   1809,   1608,   1407,   1206,   1005,
       804,    603,    402,    201,      0,   -201,   -402,   -603,   -804,  -1005,  -1206,  -1407,
     -1608,  -1809,  -2009,  -2210,  -2410,  -2611,  -2811,  -3012,  -3212,  -3412,  -3612,  -3811,
     -4011,  -4210,  -4410,  -4609,  -4808,  -5007,  -5205,  -5404,  -5602,  -5800,  -5998,  -6195,
     -6393,  -6590,  -6786,  -6983,  -7179,  -7375,  -7571,  -7767,  -7962,  -8157,  -8351,  -8545,
     -8739,  -8933,  -9126,  -9319,  -9512,  -9704,  -9896, -10087, -10278, -10469, -10659, -10849,
    -11039, -11228, -11417, -11605, -11793, -11980, -12167, -12353, -12539, -12725, -12910, -13094,
    -13279, -13462, -13645, -13828, -14010, -14191, -14372, -14553, -14732, -14912, -15090, -15269,
    -15446, -15623, -15800, -15976, -16151, -16325, -16499, -16673, -16846, -17018, -17189, -17360,
    -17530, -17700, -17869, -18037, -18204, -18371, -18537, -18703, -18868, -19032, -19195, -19357,
    -19519, -19680, -19841, -20000, -20159, -20317, -20475, -20631, -20787, -20942, -21096, -21250,
    -21403, -21554, -21705, -21856, -22005, -22154, -22301, -22448, -22594, -22739, -22884, -23027,
    -23170, -23311, -23452, -23592, -23731, -23870, -24007, -24143, -24279, -24413, -24547, -24680,
    -24811, -24942, -25072, -25201, -25329, -25456, -25582, -25708, -25832, -25955, -26077, -26198,
    -26319, -26438, -26556, -26674, -26790, -26905, -27019, -27133, -27245, -27356, -27466, -27575,
    -27683, -27790, -27896, -28001, -28105, -28208, -28310, -28411, -28510, -28609, -28706, -28803,
    -28898, -28992, -29085, -29177, -29268, -29358, -29447, -29534, -29621, -29706, -29791, -29874,
    -29956, -30037, -30117, -30195, -30273, -30349, -30424, -30498, -30571, -30643, -30714, -30783,
    -30852, -30919, -30985, -31050, -31113, -31176, -31237, -31297, -31356, -31414, -31470, -31526,
    -31580, -31633, -31685, -31736, -31785, -31833, -31880, -31926, -31971, -32014, -32057, -32098,
    -32137, -32176, -32213, -32250, -32285, -32318, -32351, -32382, -32412, -32441, -32469, -32495,
    -32521, -32545, -32567, -32589, -32609, -32628, -32646, -32663, -32678, -32692, -32705, -32717,
    -32728, -32737, -32745, -32752, -32757, -32761, -32765, -32766,
};

static const s16 FFT_TW_SIN[512] = {
         0,    201,    402,    603,    804,   1005,   1206,   1407,   1608,   1809,   2009,   2210,
      2410,   2611,   2811,   3012,   3212,   3412,   3612,   3811,   4011,   4210,   4410,   4609,
      4808,   5007,   5205,   5404,   5602,   5800,   5998,   6195,   6393,   6590,   6786,   6983,
      7179,   7375,   7571,   7767,   7962,   8157,   8351,   8545,   8739,   8933,   9126,   9319,
      9512,   9704,   9896,  10087,  10278,  10469,  10659,  10849,  11039,  11228,  11417,  11605,
     11793,  11980,  12167,  12353,  12539,  12725,  12910,  13094,  13279,  13462,  13645,  13828,
     14010,  14191,  14372,  14553,  14732,  14912,  15090,  15269,  15446,  15623,  15800,  15976,
     16151,  16325,  16499,  16673,  16846,  17018,  17189,  17360,  17530,  17700,  17869,  18037,
     18204,  18371,  18537,  18703,  18868,  19032,  19195,  19357,  19519,  19680,  19841,  20000,
     20159,  20317,  20475,  20631,  20787,  20942,  21096,  21250,  21403,  21554,  21705,  21856,
     22005,  22154,  22301,  22448,  22594,  22739,  22884,  23027,  23170,  23311,  23452,  23592,
     23731,  23870,  24007,  24143,  24279,  24413,  24547,  24680,  24811,  24942,  25072,  25201,
     25329,  25456,  25582,  25708,  25832,  25955,  26077,  26198,  26319,  26438,  26556,  26674,
     26790,  26905,  27019,  27133,  27245,  27356,  27466,  27575,  27683,  27790,  27896,  28001,
     28105,  28208,  28310,  28411,  28510,  28609,  28706,  28803,  28898,  28992,  29085,  29177,
     29268,  29358,  29447,  29534,  29621,  29706,  29791,  29874,  29956,  30037,  30117,  30195,
     30273,  30349,  30424,  30498,  30571,  30643,  30714,  30783,  30852,  30919,  30985,  31050,
     31113,  31176,  31237,  31297,  31356,  31414,  31470,  31526,  31580,  31633,  31685,  31736,
     31785,  31833,  31880,  31926,  31971,  32014,  32057,  32098,  32137,  32176,  32213,  32250,
     32285,  32318,  32351,  32382,  32412,  32441,  32469,  32495,  32521,  32545,  32567,  32589,
     32609,  32628,  32646,  32663,  32678,  32692,  32705,  32717,  32728,  32737,  32745,  32752,
     32757,  32761,  32765,  32766,  32767,  32766,  32765,  32761,  32757,  32752,  32745,  32737,
     32728,  32717,  32705,  32692,  32678,  32663,  32646,  32628,  32609,  32589,  32567,  32545,
     32521,  32495,  32469,  32441,  32412,  32382,  32351,  32318,  32285,  32250,  32213,  32176,
     32137,  32098,  32057,  32014,  31971,  31926,  31880,  31833,  31785,  31736,  31685,  31633,
     31580,  31526,  31470,  31414,  31356,  31297,  31237,  31176,  31113,  31050,  30985,  30919,
     30852,  30783,  30714,  30643,  30571,  30498,  30424,  30349,  30273,  30195,  30117,  30037,
     29956,  29874,  29791,  29706,  29621,  29534,  29447,  29358,  29268,  29177,  29085,  28992,
     28898,  28803,  28706,  28609,  28510,  28411,  28310,  28208,  28105,  28001,  27896,  27790,
     27683,  27575,  27466,  27356,  27245,  27133,  27019,  26905,  26790,  26674,  26556,  26438,
     26319,  26198,  26077,  25955,  25832,  25708,  25582,  25456,  25329,  25201,  25072,  24942,
     24811,  24680,  24547,  24413,  24279,  24143,  24007,  23870,  23731,  23592,  23452,  23311,
     23170,  23027,  22884,  22739,  22594,  22448,  22301,  22154,  22005,  21856,  21705,  21554,
     21403,  21250,  21096,  20942,  20787,  20631,  20475,  20317,  20159,  20000,  19841,  19680,
     19519,  19357,  19195,  19032,  18868,  18703,  18537,  18371,  18204,  18037,  17869,  17700,
     17530,  17360,  17189,  17018,  16846,  16673,  16499,  16325,  16151,  15976,  15800,  15623,
     15446,  15269,  15090,  14912,  14732,  14553,  14372,  14191,  14010,  13828,  13645,  13462,
     13279,  13094,  12910,  12725,  12539,  12353,  12167,  11980,  11793,  11605,  11417,  11228,
     11039,  10849,  10659,  10469,  10278,  10087,   9896,   9704,   9512,   9319,   9126,   8933,
      8739,   8545,   8351,   8157,   7962,   7767,   7571,   7375,   7179,   6983,   6786,   6590,
      6393,   6195,   5998,   5800,   5602,   5404,   5205,   5007,   4808,   4609,   4410,   4210,
      4011,   3811,   3612,   3412,   3212,   3012,   2811,   2611,   2410,   2210,   2009,   1809,
      1608,   1407,   1206,   1005,    804,    603,    402,    201,
};

/* cos(2π·idx/1024) 的 Q15 值（idx 0..1023，用半周期表 + 对称 cos(2π−θ) = +cos θ）。
 * sin 不单独提供函数：旋转因子的虚部就是 -FFT_TW_SIN[tw]（表里存的是 +sin）。
 *
 * ★★ v2.6（W2）真缺陷修复 ★★
 *   旧代码：idx <= 512 取表；idx > 512 返回 **−**FFT_TW_COS[1024−idx]。
 *   两处都错：
 *     ① 符号反了。cos(2π−θ) = +cos θ，不是 −cos θ。后果：后半段（n ≥ N/2）的
 *        cos 被翻号 ⇒ Hann 窗 w = (32767 − cos)/2 在后半段变成 (1+cos θ)/2，
 *        于是整个窗不是 Hann 而是"整流余弦"：在 n = N/2 处掉到 0、到末尾又涨回 1。
 *        它的**平均值**碰巧也是 0.5，所以 mag 的量级看不出问题；但窗形完全不同 ⇒
 *        旁瓣高得多（实测 thd 从 52 掉到 1）、DC 上留假量、BODE 的 re/im 全变。
 *        这是实打实的算法缺陷，不是"标定差异"。
 *     ② idx == 512 读了表尾之后的一个 s16（表只有 512 项：0..511 = 0..π）。
 *        越界读的值取决于链接布局：MSVC 的 host 构建里紧跟着的是 FFT_TW_SIN[0] = 0
 *        （实测：旧 dc 1,046,475 与"w(512)=16383"这个假设**逐位吻合**，反证了它），
 *        ARM 镜像里表后面是 .rodata.str1.1 的字符串 ⇒ 换编译器/换段顺序结果就会变。
 *        这正是 UB 的危险之处。新代码单列返回 −32767（= cos π ⇒ w(N/2) = 32767）。
 *   修完的窗 = 教科书 Hann：0 → 32767（n = N/2）→ 0，两侧严格对称。
 *   ★ 数值影响（一帧确定性波形，host 自测实测；见 §14b 的判据）：
 *     · `mag`：**bin 对齐的正弦几乎不变**（255,834 → 255,831，−3 LSB；Hann 的相干
 *       增益同样是 1/2）；但**低频/泄漏主导**的波形会明显变（锯齿 N=512：184,440 →
 *       229,706），因为旧窗把能量摊到了别处。
 *     · `dc`：直流主导的帧只差 0.1%（满量程平线 1,046,475 → 1,047,498）；交流主导
 *       的帧上，旧窗的镜像会在 DC 上留下一个**假量**，修复后它消失（bin 对齐正弦
 *       5,464 → 447）。
 *     · `thd`：全部**变小**（旁瓣被压低是 Hann 的应有行为）：锯齿 52/53 → 1。
 *     · `BODE` 的 `re/im`：同一份窗，数值随之变（例：`re=-106462,-10895,4327,1301`
 *       → `-91379,37614,2053,219`），`a=`（时域 vpp）不受影响。
 *   判据钉的是**新值**，理由写在对应 hcheck 的注释里：旧数值来自上面那个缺陷，
 *   不许为了过测试回退修复。 */
static s32 fft_cos_q15(u32 idx)
{
    idx &= (FFT_FULL_IDX - 1U);
    /* idx == 512（θ = π）落在表外：表只有 0..511 项。cos π = −1 ⇒ −32767
     * （Q15 的 1.0 是 32767；表里 [511] = −32766，与它同一刻度）。 */
    if (idx == (FFT_FULL_IDX >> 1)) { return -32767; }
    if (idx < (FFT_FULL_IDX >> 1)) { return (s32)FFT_TW_COS[idx]; }
    /* idx > 512：cos(2π·idx/1024) = cos(2π − 2π·(1024−idx)/1024) = +cos(θ')，
     * θ' 的索引 1024−idx ∈ 1..511 在表内。**正号**（旧代码这里是负号，已修）。 */
    return (s32)FFT_TW_COS[FFT_FULL_IDX - idx];
}

/* Hann 窗（Q15）：w = (32767 − cos(2πn/N))/2。
 * N ∈ {128,256,512,1024} 都是 1024 的整数分频 ⇒ n×1024/N 一定整除。 */
static s32 fft_hann_q15(u32 n, u32 nn)
{
    u32 idx = (u32)(((u64)n * (u64)FFT_FULL_IDX) / (u64)nn);
    s32 c   = fft_cos_q15(idx);

    return (s32)(((s32)FFT_HANN_ONE - c) >> 1);
}

/* 整数平方根（floor），不引入 libm：逐位法，最多 16 轮。 */
static u32 isqrt_u64(u64 v)
{
    u64 r = 0ULL;
    u64 bit = 1ULL << 62;

    while (bit > v) { bit >>= 2; }
    while (bit != 0ULL) {
        if (v >= (r + bit)) {
            v -= (r + bit);
            r  = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (u32)r;
}

/* 原地基 2 DIT：输入**位反转**顺序，输出自然顺序。
 * 蝶形：a' = a + w·b，b' = a − w·b，w = e^(−j2πk/N)（Q15）。
 * Q15×Q15 的结果是 Q30，所以乘完 >>15 回到 Q15；两个乘积累加用 int64，
 * 不会溢出（|w|≤32767、|b|≤2.1e6 ⇒ 单项 ≤ 6.9e10）。 */
static void fft_run(s32 *re, s32 *im, u32 n)
{
    u32 i, j, len, half, step;

    /* ---- 位反转置换 ---- */
    j = 0U;
    for (i = 1U; i < n; i++) {
        u32 bit = n >> 1;

        while ((j & bit) != 0U) {
            j ^= bit;
            bit >>= 1;
        }
        j |= bit;
        if (i < j) {
            s32 t;
            t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }

    /* ---- 蝶形：len = 2,4,...,N；tw 索引按 1024 点栅格（见 11.12 头注释）---- */
    for (len = 2U; len <= n; len <<= 1) {
        half = len >> 1;
        step = FFT_FULL_IDX / len;
        for (i = 0U; i < n; i += len) {
            for (j = 0U; j < half; j++) {
                u32 tw = j * step;
                s32 br = re[i + j + half];
                s32 bi = im[i + j + half];
                s32 tr, ti;

                if (tw == 0U) {
                    /* 角度 0（以及 π 的整数倍落在表头）：w = 1.0 精确成立。
                     * 特判掉不仅快，还让 X[0] == Σp[n] **精确**相等（#101 之外的
                     * 另一条整数自洽性检查就靠它）。 */
                    tr = br;
                    ti = bi;
                } else {
                    s32 wr = (s32)FFT_TW_COS[tw];
                    s32 wi = -(s32)FFT_TW_SIN[tw];
                    tr = (s32)((((s64)wr * (s64)br) - ((s64)wi * (s64)bi)) >> 15);
                    ti = (s32)((((s64)wr * (s64)bi) + ((s64)wi * (s64)br)) >> 15);
                }
                re[i + j + half] = re[i + j] - tr;
                im[i + j + half] = im[i + j] - ti;
                re[i + j]       += tr;
                im[i + j]       += ti;
            }
        }
    }
}

/* |X[k]|²（u64；|X| ≤ 2.1e6 ⇒ ≤ 8.8e12，u64 安全） */
static u64 fft_pow2(u32 k)
{
    s64 r = (s64)g_fft_re[k];
    s64 m = (s64)g_fft_im[k];

    return (u64)(r * r) + (u64)(m * m);
}

/* 去中点 + Hann 窗（Q15）：src[0..n) → g_fft_re/im。
 * ★ v2.1：从 fn_fft 里**原样**抽出来给 BODE 复用 —— 频谱的数学只有这一份
 *   （去中点口径、Hann 表、Q15 移位全在这里），BODE 不许再抄一遍。
 * ★ v2.6：多一个显式源指针（BODE 会传自己的帧；FFT 传 g_samp 的前 n 点）。
 * ★ v3.4（W3）：`FFT` 的两帧现在**一起**躺在 g_samp 里（frame_grab(2n)），所以
 *   dc/thd/f= 一律用 `fft_prepare_from(g_samp, n)`（= 第一帧），不再有 g_fft_prev。 */
static void fft_prepare_from(const u16 *src, u32 n)
{
    u32 i;

    for (i = 0U; i < n; i++) {
        s32 x = (s32)src[i] - 2048;
        s32 w = fft_hann_q15(i, n);

        g_fft_re[i] = (s32)(((s64)x * (s64)w) >> 15);
        g_fft_im[i] = 0;
    }
}

/* ★ v1.12.0（T5 / SCOPE_NO_BODE）：fft_prepare() 只是"从 g_samp 取数"的
 *   BODE 专用薄包装（fn_fft 直接调 fft_prepare_from）；BODE 裁掉后没人用它
 *   ⇒ 包装不编，但 fft_prepare_from()/fft_run() **两个产品 FFT 都要用**，保留。 */
#ifndef SCOPE_NO_BODE
static void fft_prepare(u32 n)
{
    fft_prepare_from(g_samp, n);
}
#endif /* SCOPE_NO_BODE */

/* Single-sided peak amplitude in Q3 ADC codes. Apply a periodic Hann
 * to the observed samples and zero-pad to the next power of two. */
static void spectrum_send(void)
{
    u32 i, nfft = 16U, sum = 0U, window_sum = 0U, peak = 0U;
    s32 mean_q8;
    u32 max_amp = 0U;

    while (nfft < g_spec_n) { nfft <<= 1; }
    for (i = 0U; i < g_spec_n; i++) { sum += g_spec_samples[i]; }
    mean_q8 = (s32)((sum * 256U + g_spec_n / 2U) / g_spec_n);
    for (i = 0U; i < g_spec_n; i++) {
        s32 w = fft_hann_q15(i, g_spec_n);
        s32 x = (s32)g_spec_samples[i] * 256 - mean_q8;

        g_fft_re[i] = (s32)(((s64)x * w) >> 15);
        g_fft_im[i] = 0;
        window_sum += (u32)w;
    }
    for (; i < nfft; i++) {
        g_fft_re[i] = 0;
        g_fft_im[i] = 0;
    }
    fft_run(g_fft_re, g_fft_im, nfft);

    bin_begin_for(nfft / 2U + 1U, SCOPE_FLAG_SPEC, g_spec_seq, g_spec_ch);
    for (i = 0U; i <= nfft / 2U; i++) {
        u32 scale = ((i == 0U) || (i == nfft / 2U)) ? 1024U : 2048U;
        u32 amp = (u32)(((u64)isqrt_u64(fft_pow2(i)) * scale + window_sum / 2U) / window_sum);

        if ((i != 0U) && (amp > max_amp)) {
            max_amp = amp;
            peak = i;
        }
        tx_u16((u16)(amp > 0xFFFFU ? 0xFFFFU : amp));
    }
    tx_u32(g_spec_fs);
    tx_u16((u16)g_spec_n);
    tx_u16((u16)peak);
    bin_end();
}

static int fn_fft(int argc, char **argv)
{
    u32 n, nc, k, bin, mag, mag_old, dc, thd, fs_hz, f_hz;
    u32 f_mhz = 0U, est_mag = 0U, snr = 0U, fp_hz = 0U;
    u64 best, sum2;
    u64 t0 = 0ULL;
    int have_f, have_fp;

    if ((argc >= 2) && str_eq(argv[1], "STREAM")) {
        u32 enabled;
        if ((argc != 3) || (parse_u32(argv[2], &enabled) != 0) || (enabled > 1U)) {
            err_reply(ERR_BAD_ARG, "usage: FFT STREAM 0|1");
            return ERR_BAD_ARG;
        }
        g_spec_stream = enabled;
        g_spec_at = g_ms - SPEC_INTERVAL_MS;
        ok_begin();
        uart_puts("FFT STREAM ");
        uart_put_u32(enabled);
        uart_nl();
        return 0;
    }
    if ((argc >= 2) && str_eq(argv[1], "SNAP")) {
        u32 seq;
        if ((argc != 3) || (parse_u32(argv[2], &seq) != 0)) {
            err_reply(ERR_BAD_ARG, "usage: FFT SNAP seq");
            return ERR_BAD_ARG;
        }
        if ((g_spec_n != 0U) && (g_spec_seq == seq)) {
            spectrum_send();
            ok_begin();
            uart_puts("FFT SNAP sent");
        } else {
            ok_begin();
            uart_puts("FFT SNAP unavailable");
        }
        uart_nl();
        return 0;
    }

    /* ---- 1. 点数：缺省 = 当前 ns 向上取到允许集；显式参数必须在集合里 ---- */
    if (g_ns <= SCOPE_FFT_MIN)      { n = SCOPE_FFT_MIN; }        /* 128 */
    else if (g_ns <= SCOPE_FFT_256) { n = SCOPE_FFT_256; }        /* 256 */
    else if (g_ns <= SCOPE_FFT_MID) { n = SCOPE_FFT_MID; }        /* 512 */
    else                            { n = SCOPE_FFT_MAX; }        /* 1024 */

    if (argc >= 2) {
        u32 v;

        if (parse_u32(argv[1], &v) != 0) {
            err_reply(ERR_BAD_ARG, "bad_arg (FFT N=128|256|512|1024)");
            return ERR_BAD_ARG;
        }
        if ((v != SCOPE_FFT_MIN) && (v != SCOPE_FFT_256)
            && (v != SCOPE_FFT_MID) && (v != SCOPE_FFT_MAX)) {
            err_reply(ERR_BAD_ARG, "bad_arg (FFT N=128|256|512|1024)");
            return ERR_BAD_ARG;
        }
        n = v;
    }

    if ((mmio_rd(IDX_SYS_ID) != SCOPE_RTL_MAGIC)
        || (mmio_rd(IDX_ADC_CNT) == SCOPE_CNT_INVALID)) {
        err_reply(ERR_HW, "hw_fail (adc regs unreadable)");
        return ERR_HW;
    }
    /* ★ F4：FFT 的 bin 宽 = fs/N 要 fclk ⇒ 第一条之前先保证时基。 */
    (void)fs_ensure();
    blk_off();                      /* 一次性频谱：退出块模式 */

    nc = frame_grab(n * 2U);
    if (nc < n) {
        err_reply(ERR_TIMEOUT, "fifo_timeout");
        return ERR_TIMEOUT;
    }
    /* 帧内有效采样率：与 STAT fs= 同源（fclk/(period×rate)），估计器也要它 */
    fs_hz = frame_fs_hz();

    /* ---- 2. 相位差法（fp=）要**两帧**：一次取 2n 个，劈成两半 -----------------
     * ★★ v3.4（W3）：这里原来是**两次** frame_grab(n)。两次之间夹着 W7 的 rvz
     *   校验（拉流 + 解压 + 逐点比对，真板实测约 1.6 ms ≈ 186 个样本 @115.7 kSa/s），
     *   而 estim.h §2 的前提是 y1[t] = x[t0+t]、y2[t] = x[t0+n+t]（Δt 严格 = n/fs）。
     *   两帧被推开 186 点 ⇒ 相位差多转了 186/n 圈的一部分，真板 AWG 1 kHz 三角
     *   实测 `FFT 1024` 的 fp=1053（偏 5.3%），而 f=/fz= 都是 998（对）。
     *   修法：**一次 frame_grab(2n)**，FIFO 是"边到边弹"（等一个、弹一个），所以
     *   2048 个样本在时间上真的连续（相邻、中间没有别的 MMIO 动作）：
     *       y1 = g_samp[0..n)      y2 = g_samp[n..2n)
     *   ★ 唯一例外是 FIFO 溢出丢样本（那本来就会让这一帧不可信）与短帧：
     *     `nc != 2n` ⇒ 不猜，fp=n/a（f=/fz= 仍用前 n 点，只要 nc ≥ n）。
     * ★ W7 的 tap 只在 "want == 1024" 时武装（规格 §3.2），所以这一条 2n 的取数
     *   会把 rvz 记成 skip（STAT rvz=skip）—— 正确语义：这一帧没走软核压缩。
     *   FFT 本来也不需要压缩流，省掉的是每帧一次的压缩校验时间。 */
    fft_prepare_from(g_samp, n);

    /* ---- 4. FFT（计时：只用 Global Timer，host 上没有时基 ⇒ 不打）----
     * ★ fftus= 的口径**不变**：只量下面这一次 fft_run（老 FFT 核心），
     *   不含估计器的第二次 FFT —— 上板记录里的 5,645 µs 仍然可比。 */
    if (g_time_src == 1U) { t0 = gt_read(); }
    fft_run(g_fft_re, g_fft_im, n);
    if (g_time_src == 1U) {
        g_fft_us = (u32)((gt_read() - t0) / (u64)GT_DIV_US);
    }

    /* ---- 5. 峰值（正频半区，跳过 DC）----
     * `bin=` 仍是这个 argmax：它与估计器的谱峰是**同一个峰**（同一帧、同一个
     * Hann、同一组 Q15 旋转因子），所以 bin 和 f 不会打架；估计器拒报（f=none）
     * 时 bin 也照旧有意义。老判据（bin==64 / bin==512 之类）一个字都不变。 */
    bin  = 1U;
    best = 0ULL;
    for (k = 1U; k <= (n >> 1); k++) {
        u64 p = fft_pow2(k);

        if (p > best) { best = p; bin = k; }
    }
    mag_old = isqrt_u64(best);
    dc      = isqrt_u64(fft_pow2(0U));

    /* ---- 6. THD：2..5 次谐波（正频半区内）----
     * ★ 归一化仍用**老 mag**（= 同一帧 argmax 的 |X|），这样 thd 的刻度不随
     *   "f= 换了算法"而变；v2.6 修了 Hann 窗之后 thd 会变小（旁瓣压低）。 */
    sum2 = 0ULL;
    for (k = 2U; k <= 5U; k++) {
        u32 h = bin * k;

        if (h <= (n >> 1)) { sum2 += fft_pow2(h); }
    }
    thd = (mag_old == 0U) ? 0U
                          : (u32)(((u64)100ULL * (u64)isqrt_u64(sum2)) / (u64)mag_old);

    /* ---- 7. f= / mag= / snr= 走 W2 的估计器（亚 bin 插值）----
     * 为什么用 **_mhz** 变体：u32 Hz 接口被 1 Hz 量化，f < 500 Hz 时 0.5 Hz 就
     * 超过 0.1%（estim.h §1b）。这里用 mHz 拿全精度，再自己四舍五入成 Hz 输出，
     * 顺手用它把 bin 的"理论值"复核一遍（见 §14b 的判据）。
     * mag 口径：|X[k*]| 未归一化，与老 `mag` 同一刻度（Hann 相干增益 1/2、
     *   单边谱再 1/2 ⇒ 正弦峰值 A 码时 ≈ A·N/4）；唯一差别是估计器按**样本均值**
     *   去直流、老代码按固定中点 2048 —— 对交流主导的信号差 < 1 LSB。
     * snr 口径：1000·P[k*] / (ΣP − P[k*])（‰），EST_SNR_MIN=400 是"有主频"的门限。 */
    have_f = (est_fft_peak_mhz(g_samp, n, fs_hz, &f_mhz, &est_mag, &snr) == 0) ? 1 : 0;
    if (have_f != 0) {
        f_hz = (f_mhz + 500U) / 1000U;      /* mHz → Hz，四舍五入 */
        mag  = est_mag;
    } else {
        /* 无主频：f/snr 打 none，mag 退回老口径的 argmax 幅度（它仍然是个实测值） */
        f_hz = 0U;
        mag  = mag_old;
        snr  = 0U;
    }

    /* ---- 8. fp= 相位差法（两帧已经在第 2 步**一起**取到，真的相邻）----
     * 条件：这一帧拿到了完整的 2n 点（nc == 2n），且 FFT 报出了主频。
     * 估计器报 1（无主频 / 太靠 Nyquist：n−2k* < 8）或 2（两帧幅度比越界 =
     * 触发错帧/幅度突变）⇒ 打 `fp=n/a`，**绝不瞎给数**。
     * ★ v3.4：nc != 2n（短帧/溢出丢样本）时同样 n/a —— 两帧不再严格相邻，
     *   相位差法会给出系统性偏差，宁可不报。 */
    have_fp = 0;
    if ((have_f != 0) && (nc == (n * 2U))) {
        if (est_phase_freq(g_samp, g_samp + n, n, fs_hz, &fp_hz) == 0) {
            have_fp = 1;
        }
    }

    /* ---- 9. 回包 ----
     * # FFT n=<N> fs=<hz> bin=<k> f=<hz|none> mag=<n> dc=<n> thd=<pct> snr=<‰|none> fp=<hz|n/a>
     * 老字段（n/fs/bin/f/mag/dc/thd）名字与顺序**一个字都不动**，snr/fp 追加在尾部。 */
    uart_puts("# FFT n=");
    uart_put_u32(n);
    uart_puts(" fs=");
    uart_put_u32(fs_hz);
    uart_puts(" bin=");
    uart_put_u32(bin);
    uart_puts(" f=");
    if (have_f != 0) { uart_put_u32(f_hz); } else { uart_puts("none"); }
    uart_puts(" mag=");
    uart_put_u32(mag);
    uart_puts(" dc=");
    uart_put_u32(dc);
    uart_puts(" thd=");
    uart_put_u32(thd);
    uart_puts(" snr=");
    if (have_f != 0) { uart_put_u32(snr); } else { uart_puts("none"); }
    uart_puts(" fp=");
    if (have_fp != 0) { uart_put_u32(fp_hz); } else { uart_puts("n/a"); }
    uart_nl();
    return 0;
}
/* v2 上板实测（2026-11-29，Zynq-7020 A9 @ 667 MHz，-Os，A9 D-cache 未开；
 * 数字 = `PLCLK` 的 `fftus=`，即 Global Timer 量的**纯计算**耗时，不含取数/串口）：
 *   N=1024 → **5,645 µs**（≈5.6 ms）      N=512 → **2,564 µs**（≈2.6 ms）
 *   N=128  → **512 µs**（≈0.5 ms）        （≈ N·log2N 的线性缩放，符合预期）
 * 任务上限 100 ms ⇒ N=1024 只用掉 5.6%，余量 ~18×。 */


/* ★ v1.12.0（T5 / SCOPE_NO_BODE）：BODE 是冻结区 —— 产品构建把**整个 11.13 段**
 *   裁掉（命令 404）：12 点档案表 / 253 档 Q16 频点表 / 扫频循环 / ARM+PL 两条
 *   路径 / 6,176 B 单行缓冲 / 2 KB 方案表全部不编：
 *   ★ 共享部分**没有**被包进来：`fft_prepare_from()`/`fft_run()` 在上一段（fn_fft
 *   用）、`est_*` 估计器在 estim.c（MEAS/FFT 用）、`frame_fs_hz()` 在 §10c
 *   （MEAS/FFT/ETS 用）—— 产品功能一个都不受影响。BODE 专用的薄包装
 *   `fft_prepare()` 与 `wait_ms()` 分别随 BODE 一起裁（见各自定义处）。
 *   ★ 测试构建（-Host）不带 SCOPE_NO_BODE ⇒ 本段原样保留，BODE 的判据照跑。 */
#ifndef SCOPE_NO_BODE
/* =============================================================================
 * 11.13 BODE —— 扫频幅频/相频（v2.1 第 19 条命令；契约 docs/SPEC_v2_增量.md §2.3）
 * -----------------------------------------------------------------------------
 * 语法   BODE [points]        缺省 12；允许 **4..256**（J2 第三阶段：128 → 256）
 * 成功   # BODE n=12 f=100,162,…,19953 a=<mag>,…
 *        # BODE re=<s32>,… im=<s32>,…
 *        # BODE done=<0|1>
 * 失败   # ERR 400 bad_arg (BODE points=4..256)
 *        # ERR 500 hw_fail (adc regs unreadable)
 *        # ERR 501 not_impl (AWG_CFG idx22 not decoded: idx58 unchanged)
 *        # ERR 503 fifo_timeout
 *
 * 逐点：`AWG <f>`（固定 amp=128/off=128/正弦）→ settle ≥5 个周期 → 丢一帧
 *       → 取一帧 `nv` 点（`bode_win_len()` = max(NS,128)，默认 1024）→ 对这一帧
 *       直接扫 min/max 得 **`a=` 的时域峰峰值**；同一帧的**前 128 点**再做
 *       `fft_prepare()` + `fft_run()`（**与 fn_fft 同一份数学**）取"最近 bin"的 re/im。
 * 三行**只在最后打一次**（PC 侧把它们当一组解析），每条一次 uart_puts 拼完。
 * 结束一定 `awg_off()`：DAC 交还软件（idx22.en=0 + idx51=0），后续 `DAC n` 生效。
 *
 * ★★ 两套刻度**故意不同**，别混（2026-11-29 晚按 lead 口径改）★★
 *   1) `a=` = **时域峰峰值（12 位码值，0..4095）**：测量帧的 `max − min`，即
 *      `MEAS` 的 `vpp` 同一个口径。为什么不用 |X[bin]|：128 点 FFT 的 bin 宽
 *      fs/128 ≈ 909.55 Hz，默认 12 个频点几乎都不落在 bin 整数倍上（12328/909.55
 *      = 13.6），`|X[bin]|` 的大小取决于"离最近 bin 多远"，不是真实增益 —— 真板
 *      实测出现过 4707 Hz→6073、7618 Hz→11247 的假"回升"。峰峰值对 bin 对齐
 *      **完全不敏感**，且物理意义就是"这一频点的增益"，正是 #15 要判的量。
 *      `a=0`（平线/没波形）仍照打，同时 `done=0`，不会出现除零。
 *   2) `re=`/`im=` = X[bin] 的实部/虚部，**未归一化**（去中点 + Hann 窗 + Q15
 *      旋转因子后的 128 点 FFT，与 `FFT mag` 同刻度）。低频点必然落在 DC/低 bin、
 *      被泄漏主导（`im=0` 之类），这是 128 点分辨率的上限，**不是 bug、不要修**；
 *      相位/db_rel 要用就自己算：phase_deg = atan2(im, re)·180/π（本变换
 *      X[k]=Σp·e^(−j2πnk/N)，纯正弦正频率 bin 上 im<0，即约 −90°）。
 *      正弦峰值 A 码时 |X[bin]| ≈ A·N/4 = 32·A（N=128），可与 `a` 互相校验量级。
 *
 * ★ 默认 12 点 = 档案 `_t6csv/bode.csv` 的那 12 个（100 162 262 424 686 1110 1797
 *   2908 4707 7618 12328 19953）。它们正好是 **round(100·10^(2.3·i/11))**，i=0..11
 *   （逐点核对过；档案末点 19953 = round(100·10^2.3)）。所以 n=12 **直接抄表**，
 *   不经过定点递推 —— 递推的 Q16 累计误差会把 12328 变成 12324、末点变成 19945。
 * ★ 其它 n（4..256）：同一条等比规则，f_i = round(f_{i-1}·r_n)，r_n = 10^(2.3/(n-1))
 *   的 Q16 常量（**253 个** = n=4..256；离线算好，固件不做开方/对数），首点 100、
 *   末点**钉死** 19953。这 253 个常量是"档位表"，不是"数学"：n 只有 253 种取值，
 *   查表比引入 libm 稳。
 *   ★ 32 点 r_32 ≈ 1.1866、128 点 r_128 ≈ 1.0426、256 点 r_256 ≈ 1.0210 —— 都**小于
 *     1.2**，所以 host 自测里"相邻比 ≥1.2"那条对 n > 16 必须放宽（等比本身决定的，
 *     不是噪声：128 点首几步 100 → 104 → 108，256 点 100 → 102 → 104 …）。
 *
 * ★ 看门狗（J2 的代价，别删）：
 *   每点 = settle(max(10 ms, 5 个周期)) + 2 帧取数 + 128 点 FFT ≈ **36.8 ms**
 *   （2026-12-02 板级实测：256 点 9.43 s、128 点 4.72 s，用 idx40 差分核过），
 *   **256 点 ≈ 9.4 s ≫ 2 s** 的 A9 私有看门狗超时 ⇒ 循环体里**逐点** wdt_feed()。
 *   这**不削弱**看门狗的意义：真卡死（AXI 挂住 / wait_ms 死循环 / frame_grab 等不到
 *   帧）时那一行永远执行不到，2 s 后照样复位；喂狗只证明"256 次迭代还在往前走"。
 *   tick_poll() 同时让 g_ms/节拍继续走 —— 否则整条命令的 9.4 s 在 STAT 的时间账和
 *   duty 的 1 s 窗口里都是"不存在的时间"。
 *   ★ 256 点 ≈9.4 s，靠逐点喂；整段期间**命令通道被占**（主循环在 fn_bode 里出不来，
 *     下一条命令要等扫完），与 ETS 的 256 步扫描同类。想要"后台扫频"得等 PL 扫频器，
 *     见 docs/决策_J2_BODE.md §7。
 * ========================================================================== */

static const u16 BODE_F_ARCH[SCOPE_BODE_ARCH_PTS] = {
    100U, 162U, 262U, 424U, 686U, 1110U, 1797U, 2908U, 4707U, 7618U, 12328U, 19953U
};

/* n = 4..256 的等比因子（Q16），共 253 档。index = n − SCOPE_BODE_PTS_MIN；
 * 值 = round(10^(2.3/(n−1)) × 65536)。表长跟 SCOPE_BODE_PTS_MAX 自动同步
 * （别再写死 29/13/125 —— 加档只改 SCOPE_BODE_PTS_MAX + 补几行表）。
 * ★ 生成方式：**脚本算，别手算**（也别在 C 里做 pow/开方 —— 固件不引 libm）。
 *   就是上面这条公式逐个算 n = 4..256，再按 floor(x+0.5) 舍入（★不是 Python 的
 *   round()：那是银行家舍入，正好 .5 时会差 1），最后按 n=4,5,6,… 的顺序贴进来。
 *   用的是一段 ~10 行 Python：`for n in range(4,257): v = floor(10**(2.3/(n-1))
 *   * 65536 + 0.5)`，没有别的魔法；表里的 n= 注释也由同一个脚本打出来。
 * ★ J2 第二阶段（32 → 128）把这 125 档**全部按公式重算**了一遍：n=4..8/14 的
 *   老档位与精确值差 1~2 LSB（<0.003%，上一轮手算留下的舍入），已逐档核对
 *   n=4..32 的**频点表逐点不变**（u16 舍入把这 1~2 LSB 吃掉了）⇒ n ≤ 32 的回包
 *   逐字节不变，见 host 判据③（16/32 快照）。
 * ★ J2 第三阶段（128 → 256）只**追加**索引 125..252（n=129..256）：前 125 档一个
 *   字节没动（n ≤ 128 的回包不变，见 host 判据③的 128 快照）。 */
static const u32 BODE_RATIO_Q16[SCOPE_BODE_PTS_MAX - SCOPE_BODE_PTS_MIN + 1U] = {
    /* ---- J2 第一阶段档位：4..32（索引 0..28）---- */
    382954U,  /* n=  4 */ 246309U,  /* n=  5 */ 189008U,  /* n=  6 */
    158421U,  /* n=  7 */ 139653U,  /* n=  8 */ 127052U,  /* n=  9 */
    118042U,  /* n= 10 */ 111296U,  /* n= 11 */ 106065U,  /* n= 12 */
    101894U,  /* n= 13 */  98492U,  /* n= 14 */  95668U,  /* n= 15 */
     93285U,  /* n= 16 */  91249U,  /* n= 17 */  89490U,  /* n= 18 */
     87954U,  /* n= 19 */  86603U,  /* n= 20 */  85404U,  /* n= 21 */
     84334U,  /* n= 22 */  83373U,  /* n= 23 */  82505U,  /* n= 24 */
     81717U,  /* n= 25 */  80999U,  /* n= 26 */  80342U,  /* n= 27 */
     79738U,  /* n= 28 */  79181U,  /* n= 29 */  78667U,  /* n= 30 */
     78189U,  /* n= 31 */  77745U,  /* n= 32 */
    /* ---- J2 第二阶段加档：33..128（索引 29..124）---- */
     77331U,  /* n= 33 */  76944U,  /* n= 34 */  76582U,  /* n= 35 */
     76242U,  /* n= 36 */  75922U,  /* n= 37 */  75621U,  /* n= 38 */
     75337U,  /* n= 39 */  75068U,  /* n= 40 */  74813U,  /* n= 41 */
     74572U,  /* n= 42 */  74343U,  /* n= 43 */  74126U,  /* n= 44 */
     73918U,  /* n= 45 */  73721U,  /* n= 46 */  73533U,  /* n= 47 */
     73353U,  /* n= 48 */  73181U,  /* n= 49 */  73016U,  /* n= 50 */
     72858U,  /* n= 51 */  72707U,  /* n= 52 */  72562U,  /* n= 53 */
     72423U,  /* n= 54 */  72289U,  /* n= 55 */  72160U,  /* n= 56 */
     72036U,  /* n= 57 */  71917U,  /* n= 58 */  71802U,  /* n= 59 */
     71691U,  /* n= 60 */  71584U,  /* n= 61 */  71480U,  /* n= 62 */
     71380U,  /* n= 63 */  71283U,  /* n= 64 */  71190U,  /* n= 65 */
     71099U,  /* n= 66 */  71011U,  /* n= 67 */  70926U,  /* n= 68 */
     70844U,  /* n= 69 */  70764U,  /* n= 70 */  70687U,  /* n= 71 */
     70611U,  /* n= 72 */  70538U,  /* n= 73 */  70467U,  /* n= 74 */
     70398U,  /* n= 75 */  70331U,  /* n= 76 */  70266U,  /* n= 77 */
     70202U,  /* n= 78 */  70140U,  /* n= 79 */  70080U,  /* n= 80 */
     70021U,  /* n= 81 */  69964U,  /* n= 82 */  69908U,  /* n= 83 */
     69854U,  /* n= 84 */  69801U,  /* n= 85 */  69749U,  /* n= 86 */
     69699U,  /* n= 87 */  69649U,  /* n= 88 */  69601U,  /* n= 89 */
     69554U,  /* n= 90 */  69508U,  /* n= 91 */  69463U,  /* n= 92 */
     69419U,  /* n= 93 */  69376U,  /* n= 94 */  69334U,  /* n= 95 */
     69293U,  /* n= 96 */  69253U,  /* n= 97 */  69214U,  /* n= 98 */
     69175U,  /* n= 99 */  69137U,  /* n=100 */  69100U,  /* n=101 */
     69064U,  /* n=102 */  69029U,  /* n=103 */  68994U,  /* n=104 */
     68960U,  /* n=105 */  68926U,  /* n=106 */  68893U,  /* n=107 */
     68861U,  /* n=108 */  68830U,  /* n=109 */  68799U,  /* n=110 */
     68768U,  /* n=111 */  68739U,  /* n=112 */  68709U,  /* n=113 */
     68681U,  /* n=114 */  68652U,  /* n=115 */  68625U,  /* n=116 */
     68597U,  /* n=117 */  68571U,  /* n=118 */  68544U,  /* n=119 */
     68518U,  /* n=120 */  68493U,  /* n=121 */  68468U,  /* n=122 */
     68444U,  /* n=123 */  68419U,  /* n=124 */  68396U,  /* n=125 */
     68372U,  /* n=126 */  68349U,  /* n=127 */  68327U,  /* n=128 */
    /* ---- J2 第三阶段加档：129..256（索引 125..252）---- */
     68304U,  /* n=129 */  68282U,  /* n=130 */  68261U,  /* n=131 */
     68240U,  /* n=132 */  68219U,  /* n=133 */  68198U,  /* n=134 */
     68178U,  /* n=135 */  68158U,  /* n=136 */  68138U,  /* n=137 */
     68119U,  /* n=138 */  68100U,  /* n=139 */  68081U,  /* n=140 */
     68063U,  /* n=141 */  68044U,  /* n=142 */  68026U,  /* n=143 */
     68009U,  /* n=144 */  67991U,  /* n=145 */  67974U,  /* n=146 */
     67957U,  /* n=147 */  67940U,  /* n=148 */  67924U,  /* n=149 */
     67907U,  /* n=150 */  67891U,  /* n=151 */  67875U,  /* n=152 */
     67860U,  /* n=153 */  67844U,  /* n=154 */  67829U,  /* n=155 */
     67814U,  /* n=156 */  67799U,  /* n=157 */  67784U,  /* n=158 */
     67770U,  /* n=159 */  67756U,  /* n=160 */  67742U,  /* n=161 */
     67728U,  /* n=162 */  67714U,  /* n=163 */  67700U,  /* n=164 */
     67687U,  /* n=165 */  67674U,  /* n=166 */  67661U,  /* n=167 */
     67648U,  /* n=168 */  67635U,  /* n=169 */  67622U,  /* n=170 */
     67610U,  /* n=171 */  67597U,  /* n=172 */  67585U,  /* n=173 */
     67573U,  /* n=174 */  67561U,  /* n=175 */  67550U,  /* n=176 */
     67538U,  /* n=177 */  67527U,  /* n=178 */  67515U,  /* n=179 */
     67504U,  /* n=180 */  67493U,  /* n=181 */  67482U,  /* n=182 */
     67471U,  /* n=183 */  67460U,  /* n=184 */  67450U,  /* n=185 */
     67439U,  /* n=186 */  67429U,  /* n=187 */  67419U,  /* n=188 */
     67408U,  /* n=189 */  67398U,  /* n=190 */  67388U,  /* n=191 */
     67379U,  /* n=192 */  67369U,  /* n=193 */  67359U,  /* n=194 */
     67350U,  /* n=195 */  67340U,  /* n=196 */  67331U,  /* n=197 */
     67322U,  /* n=198 */  67313U,  /* n=199 */  67304U,  /* n=200 */
     67295U,  /* n=201 */  67286U,  /* n=202 */  67277U,  /* n=203 */
     67268U,  /* n=204 */  67260U,  /* n=205 */  67251U,  /* n=206 */
     67243U,  /* n=207 */  67234U,  /* n=208 */  67226U,  /* n=209 */
     67218U,  /* n=210 */  67210U,  /* n=211 */  67202U,  /* n=212 */
     67194U,  /* n=213 */  67186U,  /* n=214 */  67178U,  /* n=215 */
     67170U,  /* n=216 */  67163U,  /* n=217 */  67155U,  /* n=218 */
     67148U,  /* n=219 */  67140U,  /* n=220 */  67133U,  /* n=221 */
     67125U,  /* n=222 */  67118U,  /* n=223 */  67111U,  /* n=224 */
     67104U,  /* n=225 */  67097U,  /* n=226 */  67090U,  /* n=227 */
     67083U,  /* n=228 */  67076U,  /* n=229 */  67069U,  /* n=230 */
     67063U,  /* n=231 */  67056U,  /* n=232 */  67049U,  /* n=233 */
     67043U,  /* n=234 */  67036U,  /* n=235 */  67030U,  /* n=236 */
     67023U,  /* n=237 */  67017U,  /* n=238 */  67011U,  /* n=239 */
     67004U,  /* n=240 */  66998U,  /* n=241 */  66992U,  /* n=242 */
     66986U,  /* n=243 */  66980U,  /* n=244 */  66974U,  /* n=245 */
     66968U,  /* n=246 */  66962U,  /* n=247 */  66956U,  /* n=248 */
     66951U,  /* n=249 */  66945U,  /* n=250 */  66939U,  /* n=251 */
     66933U,  /* n=252 */  66928U,  /* n=253 */  66922U,  /* n=254 */
     66917U,  /* n=255 */  66911U,  /* n=256 */
};

/* 频点表：n 点（4..256）、严格递增、首 100 Hz、末 19953 Hz。n=12 走档案表（逐字一致）。 */
static void bode_freq_list(u32 n, u16 *f)
{
    u32 i, r;

    if ((n < SCOPE_BODE_PTS_MIN) || (n > SCOPE_BODE_PTS_MAX)) { return; }
    if (n == SCOPE_BODE_ARCH_PTS) {
        for (i = 0U; i < n; i++) { f[i] = BODE_F_ARCH[i]; }
        return;
    }
    r = BODE_RATIO_Q16[n - SCOPE_BODE_PTS_MIN];
    f[0] = (u16)SCOPE_BODE_F_LO;
    for (i = 1U; i < n; i++) {
        f[i] = (u16)((((u32)f[i - 1U] * r) + 32768U) >> 16);
    }
    f[n - 1U] = (u16)SCOPE_BODE_F_HI;   /* 端点钉死：Q16 递推的末点会低几 Hz */
}

/* 每点 settle：≥5 个周期，向上取整到 1 ms；**再兜一个 10 ms 下限**。
 * 为什么下限是 10 ms（这条同时就是"跳过 settle 前的老帧"）：
 *   采集 FIFO 深 1024 个样本，按 fs_conv ≤ 116,424 Sa/s 计 ≈ 8.8 ms。等满 10 ms 之后，
 *   FIFO 里**每一个**样本都是改频率之后采的，所以接下来取的第一帧不可能混进旧
 *   样本 —— 这比"数帧丢掉前 N 帧"更严格，也不消耗样本、不动 GCTL（idx40/帧计数
 *   不会被清）。之后再丢一帧，是给"改频那一拍正好跨在帧边界上"留的余地。 */
static u32 bode_settle_ms(u32 hz)
{
    u32 ms;

    if (hz == 0U) { return SCOPE_BODE_SETTLE_MINMS; }
    ms = ((SCOPE_BODE_SETTLE_PRD * 1000U) + (hz - 1U)) / hz;
    if (ms < SCOPE_BODE_SETTLE_MINMS) { ms = SCOPE_BODE_SETTLE_MINMS; }
    return ms;
}

/* BODE 每个频点的**测量帧长度**（点）：`a=` 的时域峰峰值就在这 nv 个样本上算。
 *   nv = max(NS, 128)，上限 1024（= FIFO 深度 = NS 上限）。
 * 为什么不是固定 128：
 *   `a=` 要的是"这个频点的增益"，就必须让窗口覆盖至少一个完整周期，否则 100 Hz
 *   的 128 点（@116.4 kSa/s = 1.1 ms）只有 **0.11 个周期**，峰峰值最坏只剩真实摆幅
 *   的 ~34%，还随窗口相位乱跳 —— #15 的"首点最大"会假 FAIL。
 *   取 NS（默认 1024）后：100 Hz 覆盖 0.88 周期（峰峰值 ≥ ~97% 真实值），
 *   1.1 kHz 以上覆盖 ≥1 个周期（峰峰值 = 真实摆幅，与相位无关）。
 *   同时 ≥128 保证 128 点 FFT（re/im）有数据可用 —— 该 FFT 只取这帧的**前 128 点**，
 *   所以 re/im 的口径一个字节都没变。
 * ★ 仍然只是"丢一帧 + 测一帧"，没有多取一帧（见 fn_bode 的循环）。 */
static u32 bode_win_len(void)
{
    u32 nv = (g_ns < SCOPE_BODE_N) ? SCOPE_BODE_N : (u32)g_ns;

    if (nv > SCOPE_NS_MAX) { nv = SCOPE_NS_MAX; }
    return nv;
}

/* 单点硬超时判定（ms）：t0 = 该点开始时的 g_ms，limit = 本点的上限。
 * 单独成函数有两个原因：① 判定只有一处，口径不会漂；② host 自测能**直接**验它
 * （见 §14b 的 BODE 判据 —— 判"逻辑上超时"不需要真的把板子卡住）。
 * 注意 g_ms 由 tick_poll() 推进：本函数在每点末尾、tick_poll() **之后**调用，
 * 所以板上（GT 时基）它拿到的是这一点的**真实**耗时，包含两次 frame_grab。 */
static int bode_pt_overtime(u32 t0, u32 limit)
{
    return (elapsed_ms(t0) > limit) ? 1 : 0;
}

/* =============================================================================
 * 11.13b BODE auto —— PL 扫频器 `board/bode_eng.sv` 的固件入口（J2-B）
 * -----------------------------------------------------------------------------
 * 两条命令，分工**刻意不对称**（契约见 `board/bode_eng.sv` 文件头 + 协议 §19）：
 *   `BODE <n> auto`  写描述字 + arm，**立刻返回**（不扫、不取表、不等待）；
 *   `BODE auto`      读一次状态：忙 ⇒ 报进度；错 ⇒ 报原因；done ⇒ 读 256 点表出三行。
 *
 * ★★ 为什么必须"立刻返回"（这条是整个 J2 的动因）★★
 *   ARM 自己扫 256 点要 ≈9.4 s（docs/决策_J2_BODE.md §7.1 实测 36.8 ms/点），
 *   远超 A9 私有看门狗的 2 s；而 PL 扫频是在后台跑，ARM 只写 5 个寄存器就完事。
 *   所以 `BODE <n> auto` 的回包里**没有 f=/a= 的任何数字**，只有描述字回显 ——
 *   这不是"少打了一行"，是"命令已经返回、扫频还在 PL 里跑"的证据。
 *
 * ★ 复用，不重写：
 *   · f0/ratio 从**现成**的 `bode_freq_list()`/Q16 档位表取（口径与 ARM 路径同源）；
 *   · 回表的 `f=` 用**同一条递推** `f←(f·ratio+32768)>>16` 现算 —— 报的必须是
 *     PL 实际扫的那些频点，**不能**直接抄 `bode_freq_list()`（它会把末点钉到
 *     19953，而 PL 不钉；n=256 时两者差 2%，抄错了 a= 就配错了频率）；
 *   · 三行还是"`# BODE ` + 逗号分隔 + 无空格"的现成格式（见 fn_bode 的尾部）；
 *   · 只有 256 点的"幅值一列"来自 PL 的 `BODE_TBL`，**相位/re/im 没有**
 *     （PL 只算 vpp = max−min，见 bode_eng 头的"分工写清楚"）。
 *   · `BODE_TBL` 读回是 **12 位 ADC 码值的 vpp（0..4095）**，与 `MEAS vpp`/`a=` 同量纲：
 *     RTL 已在 12 位码上取 min/max（bode_eng §vpp 量纲），固件**直接透传，不右移 4**。
 *
 * ★★ 2026-12-02 上板补：**idx22 必须在 arm 前按 BODE 口径写一次** ★★
 *   PL 的 2:1 mux 只接管 `tuning`（idx51）与 `amp`（idx76）→ awg_dds；
 *   **shape / offset / en 不过 mux**。arm 前不写 idx22 的话，扫的就是"上一条 `AWG`
 *   命令留下的波形"（上板那次是 `AWG 29107 200 128 tri` ⇒ 量到的是三角波 + 偏置 128），
 *   与 ARM 路径 `BODE <n>` 的 `a=` 不可比。所以 arm 前复用 `awg_program()` 写一次：
 *   正弦 / `SCOPE_BODE_AMP` / `SCOPE_BODE_OFF` / en=1，`div`/idx51 走它的**非粗调
 *   （tuning）分支** —— 与 ARM 路径每个频点开头那次调用同一条式子，不在这里手搓。
 *
 * ★★ n=12 的 ratio 怎么给（**与 ARM 路径唯一的已知差异，必须写在这里**）★★
 *   `BODE 12`（ARM 路径）逐字抄档案表：100 162 262 424 686 1110 1797 2908
 *   4707 7618 12328 19953，因为那张表**不是**严格等比（它是 round(100·10^(2.3i/11))，
 *   逐点舍入），定点递推会把 1797 变成 1796、12328 变成 12324、末点变成 19945。
 *   PL 只有"f0 + 一个 Q16 ratio"两个描述字，**装不下 12 个逐点值**，所以 `BODE 12 auto`
 *   只能给 `ratio = BODE_RATIO_Q16[12−4] = 106065`（与 bode_freq_list 同一个档位表），
 *   PL 递推出来是 100 162 262 424 686 1110 1796 2907 4705 7615 12324 19945 ——
 *   首点相同，中段差 ≤ 4 Hz，末点差 8 Hz（0.04%）。这个差是"Q16 递推 vs 档案表"
 *   的口径差，**不是 bug**；要严格 19953 就继续用 ARM 路径 `BODE 12`（它把末点钉死）。
 *   其它 n（≠12）两条路径本来就走同一张 Q16 档位表，逐点相同，**只有末点**：
 *   ARM 版把末点钉到 19953，PL 版是纯递推（bode_eng §偏离第 7 条明确"硬件不钉末点"）。
 *
 * ★ settle：**固定用默认 1 ms，不按频率算**。
 *   理由（bode_eng 文件头 + docs/决策_J2_BODE.md §7.3）：DDS 是相位累加器，改频不重置
 *   相位、也没有模拟瞬态；"等"只是在等 FIFO 里改频之前的旧样本被排掉，而 bode_eng 的
 *   FLUSH 状态会**确定性**地把它们弹空（比固定等待更严格）。所以 1 ms 是"够 DDS 稳定
 *   进下一拍"的下限，不是"等模拟建立"的经验值 —— 不要照 ARM 路径的 10 ms 改它。
 *
 * ★★ 写 72 号的那个坑（与任务书字面不同的地方，已写进 header 的同名片）★★
 *   72 号是**整字覆盖 + 整字读回**，settle 就在 [23:8]。只写 `0x1` 会把 settle 清成 0
 *   （= 不等，直接 FLUSH）。所以 arm 写的是 `BODE_CFG_DEFAULT | BODE_CFG_ARM`
 *   = 0x0003_E801（默认 1 ms + arm），abort 写 `0x0003_E802`。RTL 只看 bit0/bit1，
 *   效果与"写 bit0 / bit1"等价，但影子里的 settle 不会被清掉。
 * ========================================================================== */

/* 两条 auto 命令共用：频点表 + 表值缓冲（都用 .bss，栈上放不下 256 个 u16 也别赌）。
 * ★ 频点用 u32：PL 的 f 是 24 位（钳 [1,0xFFFFFF]），u16 只是"现在的表刚好 < 20 kHz"，
 *   不拿这个巧合当契约。
 * ★ `bode_freq_list()` 的形参是 `u16 *`（ARM 路径的既有签名），所以 arm 那一侧只借它
 *   算 f0，用下面这个 u16 临时表；**回表的 f= 不用它**（PL 的实际递推见 fetch）。 */
static u32 g_bode_auto_f[SCOPE_BODE_PTS_MAX];
static u16 g_bode_auto_f16[SCOPE_BODE_PTS_MAX];
static u16 g_bode_auto_vpp[SCOPE_BODE_PTS_MAX];

/* `BODE <n> auto`：写 73/74/75/76 → 写 72（默认 settle + arm）→ 立刻回包。
 * 返回 0 / 400（n 越界）/ 409（PL 正在扫，**一个配置字都不写**）/ 501（老位流）。 */
static int bode_auto_arm(u32 npts)
{
    u32 f0, ratio, st;

    /* ① 忙时**绝不覆盖**正在跑的配置（契约硬要求）：先读状态再动任何寄存器。 */
    st = mmio_rd(IDX_BODE_ST);
    if ((st & BODE_ST_BUSY) != 0U) {
        err_reply(ERR_STATE, "busy (BODE auto already running)");
        return ERR_STATE;
    }

    /* ② 频点表与 ratio 都从**现成**的 bode_freq_list()/档位表取，口径与 ARM 路径同源。
     *    f0 取 f[0]（所有 n 都是 SCOPE_BODE_F_LO=100）而不是写死 100 —— 以后若改频段，
     *    这里跟着表走。 */
    bode_freq_list(npts, g_bode_auto_f16);
    f0    = (u32)g_bode_auto_f16[0];
    ratio = BODE_RATIO_Q16[npts - SCOPE_BODE_PTS_MIN];

    /* ③ **先按 BODE 口径写 idx22**（2026-12-02 上板补，见文件头同名段）。
     *    为什么不能用上一次 AWG 的残留：PL 只 mux `tuning`/`amp`，**shape/offset/en
     *    不过 mux** ⇒ 上一条 `AWG ... tri` 的三角波会原样进这次的扫频，`a=` 与
     *    `BODE <n>` 不可比。这里直接复用 ARM 路径的 `awg_program()`：它写的 idx22 是
     *      shape=正弦 / amp=SCOPE_BODE_AMP / off=SCOPE_BODE_OFF / en=1 / duty=50%，
     *      div 走 `awg_div_for(f0, fs)`、idx51 走 `awg_inc_fine(f0, fs)`（非粗调分支）；
     *    PL busy 后板级 mux 会盖掉 idx51（由 bode_eng 按点推 tuning），扫完交还。
     *    ★ 顺序：必须在写 73..76/72 **之前**；且必须在 busy 检查**之后**（不打扰在跑的扫频）。 */
    awg_program(f0, SCOPE_BODE_AMP, SCOPE_BODE_OFF, AWG_SHAPE_SINE,
                NULL, NULL, NULL, NULL);

    mmio_wr(IDX_BODE_F0, f0);
    mmio_wr(IDX_BODE_RATIO, ratio);
    mmio_wr(IDX_BODE_N, npts);
    mmio_wr(IDX_BODE_AMP, SCOPE_BODE_AMP);

    /* ④ 回读自证：73/74/75 是 RW 影子，写进去必须读得回来。老位流（没译码 72..78）
     *    会读到 0 ⇒ 501 not_impl，**绝不假装 armed**（与 BODE 的 AWG 探测同一套纪律）。
     *    ★ 这一步必须在写 arm **之前**：arm 一写 PL 就开始扫，再验证就晚了。 */
    if ((mmio_rd(IDX_BODE_F0) != f0)
        || (mmio_rd(IDX_BODE_RATIO) != ratio)
        || (mmio_rd(IDX_BODE_N) != npts)) {
        err_reply(ERR_NOT_IMPL,
                  "not_impl (BODE_CFG idx72..75 not decoded: readback mismatch)");
        return ERR_NOT_IMPL;
    }

    /* ⑤ arm：**整字**写（默认 1 ms settle + bit0），理由见上面 §写 72 号的那个坑。 */
    mmio_wr(IDX_BODE_CFG, BODE_CFG_DEFAULT | BODE_CFG_ARM);

    /* ⑥ 立刻回包：字段固定为 n/f0/ratio_q16/armed，顺序不再变（PC 侧按名字取）。
     *    ratio_q16 用 8 位小写十六进制（uart_put_hex 自带 0x），与 STAT/FEATX 同风格。 */
    ok_begin();
    uart_puts("BODE auto n=");
    uart_put_u32(npts);
    uart_puts(" f0=");
    uart_put_u32(f0);
    uart_puts(" ratio_q16=");
    uart_put_hex(ratio);
    uart_puts(" armed=1");
    uart_nl();
    return 0;
}

/* ★ v1.3.3（OCM）：`BODE` 的**唯一**一块单行缓冲 —— `BODE <n>`（ARM 四条表那套）
 * 与 `BODE auto`（PL 扫频器那套）共用。两块原本各是一块 static（6,176 B + 2,560 B），
 * 而它们从不同时使用（auto 两条分支都是 `fn_bode` 的 tail `return`），合起来后
 * .bss 直接省 **2,560 B** —— 这颗固件的 OCM 余量当时只剩 **24 B**（见
 * `sw/ps/link_ps_v1.ld` 的 SD 缓冲 ASSERT，涨一个 4 KB 对齐块就链不上）。
 * 尺寸按**较宽**的那一套算（ARM 的 `re=/im=` 行，理由见 scope_v1.h 的算式）；
 * auto 的两行（≤1,804 B / ≤1,545 B）自然装得下。 */
static char g_bode_line[SCOPE_BODE_LINE_MAX];

/* `BODE auto`：读状态 → 错误分类 → done 时逐点读 78 号组表 → 三行 → abort 应答。
 * 全程**不等待**（没有 while/自旋；最多 256 次 AXI 读 ≈ 几十 µs）。 */
static int bode_auto_fetch(void)
{
    u32 st, n, ndone, i, k, f0, ratio;
    u64 prod;
    /* ★ v1.3.3（OCM）：这条缓冲**与 `fn_bode` 共用**一块（`g_bode_line`）。
     * 为什么可以共用：`fn_bode` 的两个 auto 分支都是 **tail `return`**
     * （`:8488` 与 `:8491`），进这两条分支时 `fn_bode` 自己的缓冲一个字节都没用；
     * 而且两边都是"从 b[0] 重写整行 → uart_puts → 丢掉"，从不读残留。
     * 代价：两块 static 共 8,736 B → 一块 6,176 B，.bss 直接省 2,560 B
     * （这颗固件的 OCM 余量当时只剩 **24 B**，见 link_ps_v1.ld 的 SD 缓冲 ASSERT）。 */
    char *const b = g_bode_line;
    char msg[64];
    char *p;

    st     = mmio_rd(IDX_BODE_ST);
    n      = mmio_rd(IDX_BODE_N) & 0x1FFU;
    ndone  = BODE_ST_NDONE(st);

    /* ① 忙：**不等待**，把进度打回去让上位机自己决定隔多久再问（这条必须 <5 ms）。 */
    if ((st & BODE_ST_BUSY) != 0U) {
        p = msg;
        p = fmt_str(p, "busy (auto sweep ");
        p = fmt_num(p, ndone);
        *p++ = '/';
        p = fmt_num(p, n);
        *p++ = ')';
        *p = '\0';
        err_reply(ERR_STATE, msg);
        return ERR_STATE;
    }
    /* ② 三个错误位的优先级：cfg_err > pop_err > stall_err（文案必须能一眼区分）。
     *    cfg_err = arm 时配置就不合法（N=0/N>256/ratio=0/f0=0），一个点都没扫；
     *    pop_err = 扫频期间有别人弹了 FIFO（典型：并发发了 CAP/MEAS），已完成点保留；
     *    stall_err = 采样看门狗超时（采样停了）。前一个是 500，后两个是 503。 */
    if ((st & BODE_ST_CFG_ERR) != 0U) {
        err_reply(ERR_HW, "hw_fail (BODE auto cfg_err: bad N/F0/ratio at arm)");
        return ERR_HW;
    }
    if ((st & BODE_ST_POP_ERR) != 0U) {
        err_reply(ERR_TIMEOUT,
                  "fifo_conflict (BODE auto pop_err: FIFO popped by another command)");
        return ERR_TIMEOUT;
    }
    if ((st & BODE_ST_STALL_ERR) != 0U) {
        err_reply(ERR_TIMEOUT,
                  "sample_stall (BODE auto stall_err: sampler watchdog expired)");
        return ERR_TIMEOUT;
    }
    /* ③ 空闲：既没在扫、也没有一次完整的结果。 */
    if ((st & BODE_ST_DONE) == 0U) {
        err_reply(ERR_STATE, "idle (no completed auto sweep)");
        return ERR_STATE;
    }
    /* done=1 时 n 一定是 4..256（固件自己 arm 的）；这里再兜一次，防止有人直接写寄存器
     * 造出 done=1 + n<4，让下面 bode_freq_list() 的档位索引越界。 */
    if ((n < SCOPE_BODE_PTS_MIN) || (n > SCOPE_BODE_PTS_MAX)) {
        err_reply(ERR_HW, "hw_fail (BODE auto n out of range at done)");
        return ERR_HW;
    }

    /* ④ 逐点读表：先写 78 = 地址（同一拍把该点锁进读寄存器），再读 78 = vpp。
     *    256 点 = 512 次 AXI 访问，≈几十 µs；表值只有幅值一列（没有相位）。
     *    同一趟把 f= 用**与 bode_eng 逐位同口径**的递推重算：
     *        f(0)=BODE_F0；f(k+1)=(f(k)·RATIO_Q16+32768)>>16，每步钳 [1,0x00FFFFFF]
     *    （bode_eng 文件头 §定点递推）。**不能**用 bode_freq_list() 的返回值当 f=：
     *    ARM 版会把末点钉到 19953，而 PL 不钉 —— 例如 n=256 时 PL 的末点是 19541
     *    （Q16 递推累计截断 ≈2%）。a= 与 f= 必须是**同一次** PL 扫描的同一列。 */
    f0    = mmio_rd(IDX_BODE_F0);
    ratio = mmio_rd(IDX_BODE_RATIO);
    if ((f0 == 0U) || (ratio == 0U)) {
        err_reply(ERR_HW, "hw_fail (BODE auto F0/ratio lost after done)");
        return ERR_HW;
    }
    if (f0 > 0x00FFFFFFUL) { f0 = 0x00FFFFFFUL; }
    g_bode_auto_f[0] = f0;
    for (i = 1U; i < n; i++) {
        prod = ((u64)g_bode_auto_f[i - 1U] * (u64)ratio) + 32768ULL;
        g_bode_auto_f[i] = (u32)(prod >> 16);
        if (g_bode_auto_f[i] < 1U)        { g_bode_auto_f[i] = 1U; }
        if (g_bode_auto_f[i] > 0x00FFFFFFUL) { g_bode_auto_f[i] = 0x00FFFFFFUL; }
    }
    for (k = 0U; k < n; k++) {
        mmio_wr(IDX_BODE_TBL, k);
        g_bode_auto_vpp[k] = (u16)(mmio_rd(IDX_BODE_TBL) & 0xFFFFU);
    }

    /* ⑤ 三行，每行一次 uart_puts（PC 侧按 "# BODE " 整行解析）。
     *    ★ 与 ARM 版的三行**故意不同**：这里第 1 行只有 n=/f=，第 2 行只有 a=，
     *    **没有 re=/im=** —— PL 扫频器只算 vpp，相位仍走 `BODE <n>` 的 ARM 路径。 */
    p = b;
    p = fmt_str(p, "# BODE n=");
    p = fmt_num(p, n);
    p = fmt_str(p, " f=");
    for (i = 0U; i < n; i++) {
        if (i != 0U) { *p++ = ','; }
        p = fmt_num(p, (u32)g_bode_auto_f[i]);
    }
    *p = '\0';
    uart_puts(b);
    uart_nl();

    p = b;
    p = fmt_str(p, "# BODE a=");
    for (i = 0U; i < n; i++) {
        if (i != 0U) { *p++ = ','; }
        p = fmt_num(p, (u32)g_bode_auto_vpp[i]);
    }
    *p = '\0';
    uart_puts(b);
    uart_nl();

    p = b;
    p = fmt_str(p, "# BODE done=1");
    *p = '\0';
    uart_puts(b);
    uart_nl();

    /* ⑥ ack：写 72 = bit1（abort）。RTL 的 T10 用例钉住"空闲 abort 只清 done"，
     *    表与错误位都不动 —— 下一次 `BODE <n> auto` 才能重新 armed。
     *    带默认 settle 字段（理由同 arm：72 是整字覆盖）。 */
    mmio_wr(IDX_BODE_CFG, BODE_CFG_DEFAULT | BODE_CFG_ABORT);

    /* ⑦ v1.3.1：把 DAC 交还软件 —— 与 ARM 路径的 `BODE <n>` 收尾一致（那边也
     *    awg_off()）。不加这一行的话，扫完 DDS 仍以 arm 时写下的 sine 100 Hz
     *    驱动 DAC（en=1、idx51=100 Hz 细调），板上会"扫完还有波形"，容易被误
     *    当成上次 `AWG` 没关。`awg_off()` = idx22.en=0 + idx51=0，只摘 DDS，
     *    不重装 dac_d（保留最后一次码值）。 */
    awg_off();
    return 0;
}

static int fn_bode(int argc, char **argv)
{
    /* ★ J2 第三阶段（256 点）：四个**逐点表** + **单行回包缓冲**全部从栈上挪到
     * 文件作用域 static。
     * 为什么**可以** static：命令处理是单线程、不可重入的 —— fn_bode() 只有 CMDS[]
     *   一个调用点（主循环的命令分派），没有 IRQ/软核回调碰它、没有递归；一次 BODE
     *   执行期间命令通道被占（见上面的 9.4 s 注释），不可能有第二条 BODE 插进来。
     *   也没有堆可用（不用 malloc），所以"文件作用域"就是它们的正确归宿。
     * 为什么**必须** static（栈账，-fstack-usage 实测）：256 点时 4 个表 =
     *   3×1024 + 512 = **3584 B**，单行缓冲 = **6176 B**，加局部量 ⇒ 栈帧 9856 B，
     *   是 6 KB 主栈的 **160%**，直接爆栈；全挪进 .bss 后 fn_bode 栈帧只剩 **96 B**
     *   （main→scope_poll_cmd→scope_exec_line→fn_bode→fft_run 整条路径 **320 B ≈ 5%**）。
     * 代价：这 5 个 static 共 **9760 B**（4 张表 + 一行缓冲），本轮 .bss 净 **+7968 B**
     *   （128 点时已有 1792 B 的表）；而且这些缓冲**不可重入** —— 同一条命令不会
     *   并发/嵌套（理由如上）。
     * 不给 {0}：每个元素都是**先写后读**（bode_freq_list() 填满 f；vpp/res/ims 在每点
     *   算完立刻写上；b 每行都从 b[0] 重写）；取帧失败则直接 503 返回，不会读到残留。
     *   static 本来也是零。 */
    u32 npts = SCOPE_BODE_PTS_DEF, i, n, nv, fs, bin, pt_limit, all = 1U, rc = 0U;
    static u32 vpp[SCOPE_BODE_PTS_MAX];
    static s32 res[SCOPE_BODE_PTS_MAX];
    static s32 ims[SCOPE_BODE_PTS_MAX];
    static u16 f[SCOPE_BODE_PTS_MAX];
    /* ★ v1.3.3（OCM）：与 `bode_auto_fetch` 共用同一块单行缓冲（理由见那边的注释）。 */
    char *const b = g_bode_line;
    char *p;

    /* ★★ J2-B：两个 `auto` 子模式（见 §11.13b）。**必须排在原参数校验之前**，
     * 否则 `BODE 4 auto` 会被下面那条 argc>2 判成 400。
     * 原有的三条路径 —— `BODE`（12 点）、`BODE 4..256`、`BODE <非法值>` → 400 ——
     * 一个字都没动：`argc>2` 与 `argc>=2` 两个分支原样保留在下面。
     * `auto` 用 str_eq_ci：仓库里 AWG 的 sin/tri/... 也是这么收的，大小写不影响词义。 */
    if ((argc == 3) && (str_eq_ci(argv[2], "auto"))) {
        u32 na = 0U;

        if ((parse_u32(argv[1], &na) != 0)
            || (na < SCOPE_BODE_PTS_MIN) || (na > SCOPE_BODE_PTS_MAX)) {
            err_reply(ERR_BAD_ARG, "bad_arg (BODE points=4..256)");
            return ERR_BAD_ARG;
        }
        return bode_auto_arm(na);
    }
    if ((argc == 2) && (str_eq_ci(argv[1], "auto"))) {
        return bode_auto_fetch();
    }

    if (argc > 2) {
        err_reply(ERR_BAD_ARG, "bad_arg (BODE [points])");
        return ERR_BAD_ARG;
    }
    if (argc >= 2) {
        if ((parse_u32(argv[1], &npts) != 0)
            || (npts < SCOPE_BODE_PTS_MIN) || (npts > SCOPE_BODE_PTS_MAX)) {
            err_reply(ERR_BAD_ARG, "bad_arg (BODE points=4..256)");
            return ERR_BAD_ARG;
        }
    }

    /* 先判寄存器可读（与 MEAS/FFT 同序：绝不拿垃圾样本算频响），再判 AWG 在不在。 */
    if ((mmio_rd(IDX_SYS_ID) != SCOPE_RTL_MAGIC)
        || (mmio_rd(IDX_ADC_CNT) == SCOPE_CNT_INVALID)) {
        err_reply(ERR_HW, "hw_fail (adc regs unreadable)");
        return ERR_HW;
    }
    /* ★ F4：BODE 的每个频点都要 frame_fs_hz() ⇒ 第一条之前先保证时基。 */
    (void)fs_ensure();
    blk_off();                      /* 一次性扫频：退出块模式（每点只取一帧） */
    if (awg_probe() == 0) {
        err_reply(ERR_NOT_IMPL,
                  "not_impl (AWG_CFG idx22 not decoded: idx58 unchanged)");
        return ERR_NOT_IMPL;
    }

    fs = frame_fs_hz();              /* 帧内采样率：FFT/BODE 的 bin 宽 = fs/128 */
    nv = bode_win_len();             /* 测量帧点数（见 bode_win_len 注释） */
    bode_freq_list(npts, f);

    /* ★ 2026-12-02：单点硬超时上限（**安全网**，见 scope_v1.h 的算式）。
     *   500 ms 下限 + 4 个名义帧时长；默认配置 ≈535 ms、RATE 32 ≈1.06 s。
     *   正常点 37 ms，所以它只在"这一点异常慢/卡住"时才会跳。 */
    pt_limit = SCOPE_BODE_PT_TIMEOUT_MS
             + (4U * ((nv * 1000U) / ((fs != 0U) ? fs : 1U)));

    /* BODE 期间**不武装** W7 tap（板级卡死的根因，见 g_bode_busy 的注释）。 */
    g_bode_busy = 1U;
    for (i = 0U; i < npts; i++) {
        u32 t0  = g_ms;                  /* 本点起点（GT 时基；host 是循环计数） */
        u32 mn = 0xFFFFU, mx = 0U, j;

        awg_program((u32)f[i], SCOPE_BODE_AMP, SCOPE_BODE_OFF, AWG_SHAPE_SINE,
                    NULL, NULL, NULL, NULL);
        wait_ms(bode_settle_ms((u32)f[i]));

        n = frame_grab(nv);                  /* 丢掉 settle 后的第一帧 */
        if (n < nv) { rc = (u32)ERR_TIMEOUT; break; }
        n = frame_grab(nv);                  /* 测量帧（同一帧同时给 vpp 和 128 点 FFT） */
        if (n < nv) { rc = (u32)ERR_TIMEOUT; break; }

        /* ★ a= 的**时域峰峰值**（12 位码）：对测量帧直接扫 min/max，与 MEAS 的 vpp
         *   同一个口径、同一份代码。对 bin 对齐完全不敏感 —— 这正是 #15 要的
         *   "这一频点的增益"，不会像 |X[bin]| 那样被频谱泄漏带着跑。 */
        for (j = 0U; j < n; j++) {
            u32 c = (u32)g_samp[j];

            if (c < mn) { mn = c; }
            if (c > mx) { mx = c; }
        }
        vpp[i] = (mn <= mx) ? (mx - mn) : 0U;

        /* re/im 仍按档案口径：128 点 FFT 的实部/虚部（用同一帧的**前 128 点**）。
         * ★ 低频点（100/162/…）的最近 bin 落在 DC/低 bin、必然被泄漏主导，这是
         *   128 点频域分辨率的上限，**不是** bug；别拿它去修（#15 看 vpp，不看它）。 */
        fft_prepare(SCOPE_BODE_N);
        fft_run(g_fft_re, g_fft_im, SCOPE_BODE_N);

        /* 最近 bin：round(f×N/fs)。f < fs/(2N) 时落到 bin 0（纯 DC）。 */
        bin = (u32)((((u64)f[i] * (u64)SCOPE_BODE_N) + ((u64)fs / 2ULL)) / (u64)fs);
        if (bin > (SCOPE_BODE_N / 2U)) { bin = SCOPE_BODE_N / 2U; }

        res[i] = g_fft_re[bin];
        ims[i] = g_fft_im[bin];
        if (vpp[i] == 0U) { all = 0U; }      /* 平线/没波形 ⇒ done=0（a=0 仍照打） */

        /* ★ J2：256 点 ≈ **9.4 s** ≫ 2 s 的 A9 私有看门狗，**必须逐点喂**
         *   （写法照 ETS 的 256 步扫描）。这两行在**每个频点**都执行到：settle 等待、
         *   两次 frame_grab()、min/max、128 点 FFT 全部走完之后才轮到它们 ——
         *   所以一次迭代的最坏耗时（实测均值 ≈36.8 ms；按 100 Hz 的 50 ms settle
         *   兜底算也 <80 ms）≪ 2 s，点与点之间是安全的。
         *   为什么这不等于"把狗关掉"：喂狗这一行在每点**算完之后**才执行 —— 真卡死
         *   在 wait_ms()/frame_grab() 里（FIFO 永远不满、AXI 挂住、死循环）就永远
         *   走不到这里，2 s 后照样复位。它只证明"256 次迭代还在往前走"。
         * ★ 256 点 ≈9.4 s，靠逐点喂；整段期间**命令通道被占**（主循环在 fn_bode 里
         *   出不来，下一条命令要等扫完），与 ETS 的 256 步扫描同类。想要后台扫频
         *   得等 PL 扫频器，见 docs/决策_J2_BODE.md §7。
         * ★ 9.4 s 里**最长的无喂狗间隔**不是点间（≈37 ms），而是循环结束后的
         *   回包发送：三行 ≈ 5490 B @115200 ≈ **0.48 s**（板上实测 2497+2974+13+6；
         *   `wdt_feed()` 在那段不会执行，期间只做 awg_off + 格式化 + uart_puts）。
         *   0.48 s ≪ 2 s，仍然安全；
         *   进循环之前那一小段（fs_ensure ≤200 ms + AWG 探测 + 首点）同样 < 1 s。
         * tick_poll()：让 g_ms/节拍继续走。不加的话整条命令的 9.4 s 在 STAT 的
         *   时间账、duty 的 1000 ms 窗口里都是"不存在的时间"（与 ETS 同一条理由）。
         * ★ 2026-12-02：tick_poll() 之后紧接**单点硬超时**检查（见 bode_pt_overtime）。
         *   板级那次"卡死"就是这一点白等了 223 ms×2；现在任何一点超过 pt_limit
         *   就 503 bode_timeout 退出，绝不把命令通道焊死。 */
        wdt_feed();
        tick_poll();
        if (bode_pt_overtime(t0, pt_limit) != 0) {
            g_bode_busy = 0U;
            awg_off();                    /* 与正常路径同一条收尾：DAC 交还 */
            p = b;
            p = fmt_str(p, "bode_timeout (point ");
            p = fmt_num(p, i);
            p = fmt_str(p, " took ");
            p = fmt_num(p, elapsed_ms(t0));
            p = fmt_str(p, " ms)");
            *p = '\0';
            err_reply(ERR_TIMEOUT, b);
            return ERR_TIMEOUT;
        }
    }
    g_bode_busy = 0U;

    awg_off();                       /* 恢复：DAC 回 idx34，`DAC n` 立刻生效 */

    if (rc != 0U) {
        err_reply(ERR_TIMEOUT, "fifo_timeout");
        return (int)rc;
    }

    /* ---- 三行，每行一次 uart_puts（PC 侧按 "# BODE " 整行解析）---- */
    p = b;
    p = fmt_str(p, "# BODE n=");
    p = fmt_num(p, npts);
    p = fmt_str(p, " f=");
    for (i = 0U; i < npts; i++) {
        if (i != 0U) { *p++ = ','; }
        p = fmt_num(p, (u32)f[i]);
    }
    p = fmt_str(p, " a=");
    for (i = 0U; i < npts; i++) {
        if (i != 0U) { *p++ = ','; }
        p = fmt_num(p, vpp[i]);
    }
    *p = '\0';
    uart_puts(b);
    uart_nl();

    p = b;
    p = fmt_str(p, "# BODE re=");
    for (i = 0U; i < npts; i++) {
        if (i != 0U) { *p++ = ','; }
        p = fmt_snum(p, res[i]);
    }
    p = fmt_str(p, " im=");
    for (i = 0U; i < npts; i++) {
        if (i != 0U) { *p++ = ','; }
        p = fmt_snum(p, ims[i]);
    }
    *p = '\0';
    uart_puts(b);
    uart_nl();

    p = b;
    p = fmt_str(p, "# BODE done=");
    p = fmt_num(p, all);
    *p = '\0';
    uart_puts(b);
    uart_nl();
    return 0;
}
#endif /* SCOPE_NO_BODE */



/* =============================================================================
 * 11.14 RVLOAD（v2.3 第 20 条命令）—— 把镜像写进 IROM，放软核跑
 * 11.15 FEATX  （v2.3 第 21 条命令）—— ARM 与软核的十项特征对账
 * -----------------------------------------------------------------------------
 * 回包格式**逐字照档案台账**（判据 #1/#22 按它判）：
 *   # RVLOAD words=<n> cnt=<n> featver=0x........ magic=0x........ hann=<0|1>
 *   # FEATX mismatch=<0..10> items=10
 *   # FEATX rv=0x........ featver=0x........ plseq=<n>
 *
 * ★ 为什么 RVLOAD 可以不带参数：命令行长 ≤ 64 B（SCOPE_LINE_MAX），
 *   而 SPEC_v2 §2.4 允许 4096 字 —— 64 B 连 6 个 8 位十六进制字都放不下。
 *   所以 `RVLOAD` 空参 = 载入固件内置的**载入镜像**（sw/ps/rv_prog.h，
 *   与固化镜像只差 FEATVER 的立即数 0→1）；带参 = 载入这几个字（自测/调试用）。
 *   两种形态走的是同一条写窗口代码，回包同一格式。
 *
 * ★ 安全门：写 IROM 前先把 `idx62.bit2 (HOLD)` 置 1，等 `idx63.bit2` 读回 1，
 *   这才开始写；写的过程中 PS 看到的 err 位必须一直是 0。RVLOAD 最后再放行。
 *   这一步是**硬约束**（覆盖正在执行的代码 = 死机），RTL 侧 rv_bridge 也会拒绝
 *   CPU 在跑时的写并置 err，所以软件漏做也不会悄悄改掉代码（只是命令会失败）。
 *
 * ★ 为什么不等 PROD 停：本实现是"真停机"（CPU 在复位里），不是 v1 那种"不停机
 *   硬写"，所以 SPEC_v2 §2.4 的 409 busy 前提不成立；IROM 窗口对采集通路零影响。
 * ============================================================================= */

#define RV_SPIN 200000UL       /* 每 1 次 = 一次 MMIO 读；AXI 上约 30~60 ns */

/* ★ v1.13.0（M.3）：FEATX 不再有"IROM 请求序号"了 —— 请求身份就是任务字的
 *   epoch（旧变量 g_featx_seq 随 IROM 信箱协议一起删除）。 */

/* 轮询 idx 的某些位（返回 0 = 命中，-1 = 超时） */
static int rv_wait_mask(u32 idx, u32 mask, u32 want)
{
    u32 k;

    for (k = 0U; k < RV_SPIN; k++) {
        if ((mmio_rd(idx) & mask) == want) { return 0; }
    }
    return -1;
}

/* 写 IROM 的一个字（显式地址，不依赖 inc；调用者必须已 HOLD） */
static void rv_irom_word(u32 addr, u32 w)
{
    mmio_wr(IDX_IROM_W1, addr);
    mmio_wr(IDX_IROM_W0, w);
    mmio_wr(IDX_IROM_W2, IROM_CMD_WR);
}

/* 进入/退出停机。进入后 done/err 已被清；退出 = 写 0（bit0=0 的纯控制写）。 */
static int rv_hold_enter(void)
{
    mmio_wr(IDX_IROM_W2, IROM_CMD_HOLD);
    return rv_wait_mask(IDX_IROM_W3, IROM_ST_HELD, IROM_ST_HELD);
}

static void rv_hold_exit(void)
{
    mmio_wr(IDX_IROM_W2, 0U);
}

/* v1.4.1（A.2）：STAT 的 `denv=` 三态头（**唯一**一处判"深包络镜像在不在"）。
 * · "img"      = 深包络专用镜像（idx55 == 0x46540002）：v3.11 的老路径
 *                （HOLD + IROM 描述字）；
 * · "dispatch" = 常驻分派器（idx55 == 0x46540003）**且**邮箱真的够得着
 *                （RTL_CAPS.bit4）：深包络是 task 2；
 * · "none"     = 其余（老位流 / 内置镜像 / 分派器但 bit4=0）。
 * 为什么 bit4 也算进判据：core_v13/v14 的 idx79/80 寄存器在、软核却够不着，
 * 那时 FMT 6 必然回 501 —— 报 dispatch 会让人以为"能跑只是没跑"。
 * ★ 这就是 v1.4.0 留下来的那句谎（只认 0x46540002 ⇒ 分派器报 none）的修法。 */
static const char *deep_env_hdr(void)
{
    u32 feat = mmio_rd(IDX_FEATVER);

    if (feat == RV_DEEP_FEATVER) { return "img"; }
    if ((feat == RV_DISPATCH_FEATVER)
        && ((mmio_rd(IDX_RTL_CAPS) & RTL_CAP_RV_TASK_OK) != 0U)) {
        return "dispatch";
    }
    return "none";
}

/* =============================================================================
 * ★ v1.4.0（B1）：向**常驻分派器**投一个任务并等它跑完 —— 不再停核、不再写 IROM
 * -----------------------------------------------------------------------------
 * 为什么这一段存在：到 v1.3.2 为止，PS 跟软核说话只有 IROM 一条通道，而 IROM 绑在
 * HOLD 上（`rv_hold_enter()` 把 CPU 按在复位里并交出 IROM，`rv_hold_exit()` 放行后
 * **CPU 从 0x0 重跑**）⇒ 每次"换个功能"都是"停核 + 重写 + 重启"，连 J1 只改 4 个
 * 描述字也一样。`core_v13` 的 `idx79/80` 邮箱把这件事故意改成"写 1 个字 + 等 ACK"。
 *
 * 任务字（PS 写 `idx79`，软核读**第二读视图**）：
 *     [15:0]  task id（0x0001 RVZ / 0x0002 深包络 / 0x0000 空闲）
 *     [23:16] epoch（本例 +1，回绕跳过 0）
 *     [31:24] n 的帧数 = n/1024（深包络必填 1..128；别的任务填 0）
 * ACK（软核写 `idx80`，PS 读）：
 *     [15:0] task / [23:16] epoch 回显 / [24] busy / [25] done / [26] err
 *     ★ "认下"的判据 = **task 与 epoch 都对上，且 busy=1 或 done=1**：
 *       分派器认下任务的**那一刻**就置 busy，所以这段的延迟就是"软核转一圈"（μs 级）。
 *       **不是**"busy=0" —— busy 落下与 done 立起是同一拍，那样等于在等"跑完"。
 *     ★ "结果就绪"的判据 = done=1。
 *
 * 三条纪律（每一条都对应一种静默失败）：
 *   ① **必须先查 `RTL_CAPS.bit1`**：老位流没译码 idx79/80，写下去被丢弃、读回 0，
 *      于是"等一个永远不来的 ACK" —— 那是超时而不是 501，现场会误判成"软核挂了"。
 *      注：core_v14 及以前**寄存器在、软核够不着**，所以真实闸门是 bit4
 *      （`RTL_CAP_RV_TASK_OK`），下面判的就是它。
 *   ② **epoch 每次都变**：否则同 task 的第二次请求被分派器当成重复跳过，
 *      PS 会拿到上一轮的旧结果，而长度/格式全对。
 *   ③ **等待有上限**（`SCOPE_RV_ACK_TIMEOUT_MS`）：分派器没在跑就一定回 503，
 *      不搞无限等；循环里喂狗（与 deep_capture 同一个规矩）。
 * ========================================================================== */

/* ---- 投递与等完**分开**（v1.4.1 / B.1 的必要条件）-------------------------
 * 为什么不能再是一个函数：RVZ 的一次取帧里，"投递"和"等完"之间**必须**夹着
 * `fifo_drain()`（分派器的 zip 体一进去就写 idx28 消费 tap_ready，而 tap_ready
 * 要等第 1024 个样本被弹出才立起来）。合成一个函数就只能"投完立刻等 done"，
 * 而那时 tap 还是空的 ⇒ 体里的 idx28 写不生效 ⇒ idx30 发布被 tap_busy 挡住
 * ⇒ 等满超时。所以：frame_grab 里 arm → drain → post → wait → rvz_fetch。
 *
 * quiet 的两档（同一套判据，只差"要不要说话"）：
 *   quiet=0：失败走 err_reply（命令路径，如 deep_capture）；
 *   quiet=1：**一个字节都不写 UART** —— frame_grab 内部调它，那时正在发二进制
 *            帧流，插一行 ASCII 会让 PC 侧 CRC 当场崩（这是 v1.4.0 没有的路径）。
 * ========================================================================== */
static int rv_task_post(u32 task, u32 k_frames, u32 quiet, u32 *epoch_out)
{
    u32 epoch, word, t0;

    if ((mmio_rd(IDX_RTL_CAPS) & RTL_CAP_RV_TASK_OK) == 0U) {
        if (quiet == 0U) {
            err_reply(ERR_NOT_IMPL, "not_impl (RV_TASK not CPU-reachable: needs core_v15)");
        }
        return ERR_NOT_IMPL;
    }
    if ((k_frames > 128U)) {
        if (quiet == 0U) { err_reply(ERR_BAD_ARG, "bad_arg (RV_TASK n frames 0..128)"); }
        return ERR_BAD_ARG;
    }
    g_rv_epoch = (g_rv_epoch + 1U) & 0xFFU;
    if (g_rv_epoch == 0U) { g_rv_epoch = 1U; }
    epoch = g_rv_epoch;
    if (epoch_out != NULL) { *epoch_out = epoch; }
    word  = ((k_frames & 0xFFU) << 24) | ((epoch & 0xFFU) << RV_ACK_EPOCH_SHIFT)
          | (task & RV_ACK_TASK_MASK);
    mmio_wr(IDX_RV_TASK, word);

    /* ---- ① 等"认下"：task/epoch 对上，且 **busy=1 或 done=1** ----
     * ★ 为什么不是"busy=0"（我第一版写错了，上板会 503）：
     *   分派器的 ACK 顺序是 `{epoch,task,busy=1}`（认下）→ `{...,done=1}`（跑完），
     *   **busy 落下去和 done 立起来是同一件事**。所以"busy=0"等于"已经跑完"，
     *   拿它当"切换完成"会把整段函数体算进这 20 ms —— 深包络 n=131072 要 ~103 ms，
     *   必然假超时。实测（`tb_rv_dispatch_prog`）：认下 37..42 拍、RVZ 跑完 51,020 拍
     *   （1.405 ms）、深包络 n=1024 跑完 23,722 拍（0.65 ms）。
     * ★ 为什么要带 `|| done=1`：跑得快的任务可能在两次轮询之间就结束了，
     *   busy 那一拍我们没看见；把 done 也算"已经认下"就不会误判成超时。 */
    t0 = g_ms;
    for (;;) {
        u32 ack = mmio_rd(IDX_RV_ACK);

        if ((ack & RV_ACK_ERR) != 0U) {
            if (quiet == 0U) {
                err_reply(ERR_HW, "hw_fail (RV_ACK err: task not implemented)");
            }
            return ERR_HW;
        }
        if (((ack & RV_ACK_TASK_MASK) == (task & RV_ACK_TASK_MASK))
            && (((ack >> RV_ACK_EPOCH_SHIFT) & RV_ACK_EPOCH_MASK) == (epoch & RV_ACK_EPOCH_MASK))
            && (((ack & RV_ACK_BUSY) != 0U) || ((ack & RV_ACK_DONE) != 0U))) {
            return 0;                      /* 认下了（快任务可能连 done 都立好了） */
        }
        if (elapsed_ms(t0) > SCOPE_RV_ACK_TIMEOUT_MS) {
            char mbuf[64];
            char *mp = mbuf;

            if (quiet == 0U) {
                mp = fmt_str(mp, "rv_timeout (no ACK in ");
                mp = fmt_num(mp, elapsed_ms(t0));
                mp = fmt_str(mp, " ms)");
                *mp = '\0';
                err_reply(ERR_TIMEOUT, mbuf);
            }
            return ERR_TIMEOUT;
        }
        wdt_feed();
        tick_poll();
    }
}

/* 等 done（task/epoch 都要对上）。epoch 由 rv_task_post 给出 —— 分开之后
 * 不能再靠 g_rv_epoch 猜：中间可能有别的路径改了它（RVZ 的每帧投递）。 */
static int rv_task_wait(u32 task, u32 epoch, u32 timeout_ms, u32 quiet)
{
    u32 t0 = g_ms;

    for (;;) {
        u32 ack = mmio_rd(IDX_RV_ACK);

        if ((ack & RV_ACK_ERR) != 0U) {
            if (quiet == 0U) { err_reply(ERR_HW, "hw_fail (RV_ACK err during run)"); }
            return ERR_HW;
        }
        if (((ack & RV_ACK_TASK_MASK) == (task & RV_ACK_TASK_MASK))
            && (((ack >> RV_ACK_EPOCH_SHIFT) & RV_ACK_EPOCH_MASK) == (epoch & RV_ACK_EPOCH_MASK))
            && ((ack & RV_ACK_DONE) != 0U)) {
            return 0;
        }
        if (elapsed_ms(t0) > timeout_ms) {
            char mbuf[72];
            char *mp = mbuf;

            if (quiet == 0U) {
                mp = fmt_str(mp, "rv_timeout (no done in ");
                mp = fmt_num(mp, elapsed_ms(t0));
                mp = fmt_str(mp, " ms)");
                *mp = '\0';
                err_reply(ERR_TIMEOUT, mbuf);
            }
            return ERR_TIMEOUT;
        }
        wdt_feed();
        tick_poll();
    }
}

/* 命令路径的入口（deep_capture 用它）：投递 + 等完，失败自己说话。 */
static int rv_task_run(u32 task, u32 k_frames, u32 timeout_ms)
{
    u32 epoch = 0U;
    int rc = rv_task_post(task, k_frames, 0U, &epoch);

    if (rc != 0) { return rc; }
    return rv_task_wait(task, epoch, timeout_ms, 0U);
}

/* ★ v1.3.0（P0-1）：放行软核 **+ 让 W7 的"镜像在不在"判定失效**。
 * 为什么必须在放行这一拍清：IROM 已经被重写完了，从复位向量跑起来的是**新程序**
 *   ⇒ 上一次读到的 idx55 featver 说的已经不是现在这件事。不清的话，两种方向都错：
 *   · 先 RVLOAD zip、再 RVLOAD deep：缓存还是 READY ⇒ 每帧白 arm、白等 222 ms；
 *   · 先 RVLOAD deep、再 RVLOAD zip：缓存还是 NOIMG ⇒ **永远不 arm**，rvz 一直 skip。
 * 为什么连失败路径（写不 done / 回读不符）也要清：那时 IROM 里**同样**已经换成了
 *   半新半旧的程序，旧结论一律不可信。宁可多读两次 MMIO，不许拿着过期结论跑。 */
#ifndef SCOPE_NO_RVLOAD
static void rv_release_forget(void)
{
    rv_hold_exit();
#if SCOPE_RVZIP_EN
    rvz_feat_forget();
#endif
}
#endif /* SCOPE_NO_RVLOAD */

#ifndef SCOPE_NO_RVLOAD
static int fn_rvload(int argc, char **argv)
{
    u32 n, i, v, first, last, hdr, st, cnt = 0U, featver = 0U, magic = 0U;
    u32 spin;
    u32 deep;                     /* 1 = 词源是内置**深包络**镜像（RVLOAD deep） */
    u32 disp;                     /* 1 = 词源是内置**常驻分派器**镜像（RVLOAD dispatch） */
    u32 want;                     /* 这一份镜像**应该**发布的 featver（自证用） */
    u32 hex;                      /* 1 = 词源是命令行上的十六进制字 */
    const char *img;
    char b[224];
    char *p;

    if (mmio_rd(IDX_SYS_ID) != SCOPE_RTL_MAGIC) {
        err_reply(ERR_HW, "hw_fail (mmio magic)");
        return ERR_HW;
    }
    /* 词源（**后面的流程完全一样**，只换"第 i 个字从哪儿来"）：
     *   空参        = 内置载入镜像 rv_prog.h（145 字，FEATVER 载入版；FEATX 用它）
     *   `deep`      = 内置**深包络**镜像 rv_deep_prog.h（sim/gen_rv_deep.py 生成；
     *                 ★ v3.11/J1：它发布 featver=0x46540002，所以最后那条
     *                 "载入的镜像有没有发布 featver" 必须按**这一份的**期望值判，
     *                 否则 RVLOAD deep 会永远回 500 —— 那不是"没载入"，是判据写死了）
     *   `dispatch`  = 内置**常驻分派器**镜像（v3.12/B1；featver=0x46540003）
     *   <hex...>    = 命令行上的 8 位十六进制字（自测/调试）
     *   ★ v1.4.1（C.1）：`zip` 这个词源**退役**了 —— 回 501 并指路，不再静默兼容。
     *     退役的账：那份镜像是 5,120 B const，占的是 OCM 里最后一点余量；而它
     *     能做的事分派器全会（RVZ = task 1），所以留着它只是"少写一个词"的便利。
     *     判据不许因此松：`RVLOAD zip` 必须**明确**回 501，而不是"我没载入"的 500。 */
    deep = 0U;
    disp = 0U;
    hex  = 0U;
    want = RV_FEATVER_LOADED;
    if ((argc >= 2) && str_eq(argv[1], "zip")) {
        err_reply(ERR_NOT_IMPL,
                  "not_impl (RVLOAD zip retired in v1.4.1: use RVLOAD dispatch)");
        return ERR_NOT_IMPL;
    } else if ((argc >= 2) && str_eq(argv[1], "deep")) {
        if (argc > 2) {                       /* 同上：多写字会让"灌的是哪份镜像"含糊 */
            err_reply(ERR_ARITY, "bad_arity (RVLOAD deep takes no words)");
            return ERR_ARITY;
        }
        deep  = 1U;
        n     = RV_DEEP_WORDS;
        want  = RV_DEEP_FEATVER;
        if (n > RV_CODE_MAX_WORDS) {
            err_reply(ERR_BAD_ARG, "bad_arg (RVLOAD deep image too long)");
            return ERR_BAD_ARG;
        }
        first = rv_deep_words[0];
        last  = rv_deep_words[n - 1U];
        img   = "deep";
    } else if ((argc >= 2) && str_eq(argv[1], "dispatch")) {
        /* ★ v1.4.0（B1）：常驻分派器。装一次之后换功能只写 idx79。 */
        if (argc > 2) {
            err_reply(ERR_ARITY, "bad_arity (RVLOAD dispatch takes no words)");
            return ERR_ARITY;
        }
        disp  = 1U;
        n     = RV_DISPATCH_WORDS;
        want  = RV_DISPATCH_FEATVER;
        if (n > RV_CODE_MAX_WORDS) {
            err_reply(ERR_BAD_ARG, "bad_arg (RVLOAD dispatch image too long)");
            return ERR_BAD_ARG;
        }
        first = rv_dispatch_words[0];
        last  = rv_dispatch_words[n - 1U];
        img   = "dispatch";
    } else if (argc >= 2) {
        hex = 1U;
        n = (u32)(argc - 1);
        if (n > RV_CODE_MAX_WORDS) {
            err_reply(ERR_BAD_ARG, "bad_arg (RVLOAD <= 4096 words)");
            return ERR_BAD_ARG;
        }
        for (i = 1U; i < (u32)argc; i++) {
            if (parse_hex32(argv[i], &v) != 0) {
                err_reply(ERR_BAD_ARG, "bad_arg (RVLOAD <hex...>)");
                return ERR_BAD_ARG;
            }
        }
        (void)parse_hex32(argv[1], &first);
        (void)parse_hex32(argv[argc - 1], &last);
        img = "hex";
    } else {
        n = RV_PROG_WORDS;
        if (n > RV_CODE_MAX_WORDS) {
            err_reply(ERR_BAD_ARG, "bad_arg (built-in image too long)");
            return ERR_BAD_ARG;
        }
        first = rv_prog_words[0];
        last  = rv_prog_words[n - 1U];
        img   = "builtin";
    }

    if (rv_hold_enter() != 0) {
        err_reply(ERR_HW, "hw_fail (IROM hold timeout)");
        return ERR_HW;
    }

    /* 1) 程序字（词源只在下面这一处选择，其余流程/自洽检查/Hann/头字/放行全复用） */
    for (i = 0U; i < n; i++) {
        if (hex != 0U) {
            (void)parse_hex32(argv[i + 1U], &v);
        } else if (deep != 0U) {
            v = rv_deep_words[i];
        } else if (disp != 0U) {
            v = rv_dispatch_words[i];
        } else {
            v = rv_prog_words[i];
        }
        rv_irom_word(i, v);
    }
    /* 2) 128 点 Hann 表（hann=1 的依据：它真的进了 IROM 的 16240 字） */
    for (i = 0U; i < RV_HANN_N; i++) {
        rv_irom_word(RV_HANN_WORD + i, (u32)fft_hann_q15(i, RV_HANN_N));
    }
    /* 3) 头字放最后：{0xA55A, words} —— 软核读它来报 cnt */
    rv_irom_word(RV_HDR_WORD, (0xA55AU << 16) | (n & 0xFFFFU));

    /* 4) done / err（这就是 SPEC_v2 说的"idx63 不 done ⇒ 500 hw_fail"） */
    st = mmio_rd(IDX_IROM_W3);
    if (((st & IROM_ST_DONE) == 0U) || ((st & IROM_ST_ERR) != 0U)) {
        rv_release_forget();             /* IROM 已被改 ⇒ W7 判定作废 */
        err_reply(ERR_HW, "hw_fail (IROM write not done)");
        return ERR_HW;
    }

    /* 5) 写-读自洽：首字 / 末字 / 头字各回读一次 */
    mmio_wr(IDX_IROM_W1, 0U);
    v = mmio_rd(IDX_IROM_W0);
    if (v != first) {
        rv_release_forget();
        err_reply(ERR_HW, "hw_fail (IROM readback word0)");
        return ERR_HW;
    }
    mmio_wr(IDX_IROM_W1, n - 1U);
    v = mmio_rd(IDX_IROM_W0);
    if (v != last) {
        rv_release_forget();
        err_reply(ERR_HW, "hw_fail (IROM readback last word)");
        return ERR_HW;
    }
    mmio_wr(IDX_IROM_W1, RV_HDR_WORD);
    hdr = mmio_rd(IDX_IROM_W0);
    if (hdr != ((0xA55AU << 16) | (n & 0xFFFFU))) {
        rv_release_forget();
        err_reply(ERR_HW, "hw_fail (IROM readback header)");
        return ERR_HW;
    }

    /* 6) 放行：软核从复位向量 0x0 重新开始跑 */
#ifdef SCOPE_HOST_TEST
    /* 假软核要知道 IROM 里现在是哪一份镜像（它按镜像写 idx55）—— 真板上是
     * 程序自己写，host 上没有 CPU，只能由唯一知道身份的 RVLOAD 告诉模型。 */
    g_host_rv_img = (disp != 0U) ? 3U : ((deep != 0U) ? 2U : 0U);
#endif
    /* ★ v1.3.0（P0-1）：放行 + **清掉"能不能走 W7"的缓存**。
     * 这一步就是"先 RVLOAD deep、再 RVLOAD zip"能走对分支的原因：不清缓存的话
     * 判定永远是上一次那一个，arm/不 arm 就跟着错到底（见 rv_release_forget）。 */
    rv_release_forget();

    /* 7) 等它把身份发布出来（featver 是**新程序**写的，这就是 #22 的因果链）
     * ★ v3.11（J1）：期望值跟着词源走（deep ⇒ 0x46540002），不再是写死的
     *   载入版 0x46540001 —— 否则 RVLOAD deep 永远回 500 pl_not_ready。 */
    for (spin = 0U; spin < RV_SPIN; spin++) {
        featver = mmio_rd(IDX_FEATVER);
        magic   = mmio_rd(IDX_RV_MAGIC);
        if ((featver == want) && (magic == RV_MAGIC)) { break; }
    }
    cnt = mmio_rd(IDX_RV_WORDS);

    /* 8) 回包（无论成败都打这一行：判据 #22 就从这里取值；返回码另有含义） */
    p = b;
    p = fmt_str(p, "# RVLOAD words=");
    p = fmt_num(p, n);
    p = fmt_str(p, " cnt=");
    p = fmt_num(p, cnt);
    p = fmt_str(p, " featver=0x");
    p = fmt_hex8(p, featver);
    p = fmt_str(p, " magic=0x");
    p = fmt_hex8(p, magic);
    p = fmt_str(p, " hann=");
    p = fmt_num(p, (RV_HANN_N != 0U) ? 1U : 0U);
    /* W7：追加 ` img=<builtin|deep|dispatch|hex>`（说明这次灌的是哪一份词源；
     * 老字段一个不动，判据 #22 仍按 words=/cnt=/featver=/magic= 取）。
     * ★ v3.11（J1）：多一个词源 `deep`（深包络镜像，featver 0x46540002）。
     * ★ v1.4.1（C.1）：`zip` 退役；`dispatch` 是 v1.4.0 加的常驻分派器。 */
    p = fmt_str(p, " img=");
    p = fmt_str(p, img);
    *p = '\0';
    uart_puts(b);
    uart_nl();

    if ((featver != want) || (magic != RV_MAGIC)) {
        err_reply(ERR_HW, "pl_not_ready (loaded image did not publish featver)");
        return ERR_HW;
    }
    if (cnt != n) {
        err_reply(ERR_HW, "hw_fail (softcore did not receive all words)");
        return ERR_HW;
    }
    return 0;
}
#endif /* SCOPE_NO_RVLOAD */

/* ★ v1.13.0（M.3）：FEATX 走**任务字**（task 3），不再需要 RVLOAD builtin 镜像。
 * 为什么必须换路（不是"顺手改改"）：
 *   v1.12.0 把 IROM 收到 2048 字之后，旧 FEATX 的"帧缓冲 word 8192 / 特征块 9232"
 *   全部落在 IROM 之外 —— PS 写 word 8192 会在 BRAM 地址上回卷到 word 0，把常驻
 *   分派器镜像当场写成帧数据。也就是说旧路径在 core_v18 上**不是慢，是坏**。
 * 新协议（RTL 不动，用的都是既有寄存器）：
 *   1) ARM 照常取一帧，但这一次 frame_grab() **同时** arm 了 rv_zip 的 tap
 *      （g_featx_tap，见 frame_grab 里的注释）⇒ 软核读到的就是 g_samp[] 那一帧；
 *   2) 写 idx79 = RV_TASK_WORD(RV_TASK_FEATX, epoch, 0)，等 ACK done；
 *   3) body 把十项特征推进 rv_zip 结果区（idx28/29/30，len=10），ARM 从
 *      idx28/29（PS 视图）读回来，与自己的 feat10() **逐项比对**，mismatch
 *      由 ARM 数 —— 软核只发布、不自证，错一个字就红。
 * 帧长固定 1024 = rv_zip FRAME_N（tap 冻结的前提），NS != 1024 时明确 501。
 * 回包格式与旧实现逐字相同（判据 #1/#22 按它取数）：
 *   # FEATX mismatch=<0..10> items=10
 *   # FEATX rv=0x........ featver=0x........ plseq=<n>
 */
#ifndef SCOPE_NO_FEATX
#define FEATX_TASK_DONE_MS 100U   /* 台子实测 body < 1 ms；100 ms 只兜"分派器卡住" */

static int fn_featx(int argc, char **argv)
{
    u32 n, i, f[RV_ITEM_COUNT], got[RV_FEATX_ITEMS];
    u32 st, len, mism = 0U;
    char b[128];
    char *p;
    int rc;

    (void)argc;
    (void)argv;
    /* 软核不在跑（老位流 / 还没 RVLOAD dispatch）：回 500，让 PC 侧明确"没输入" */
    if (mmio_rd(IDX_RV_MAGIC) != RV_MAGIC) {
        err_reply(ERR_HW, "pl_not_ready (rv magic != 0x53434f50)");
        return ERR_HW;
    }
    /* 只有"常驻分派器 + 邮箱软核可达"才有 task 3；其它镜像明确 501，不装死。
     * ★ 消息里保留 "builtin image" 字样：设备/测试构建的 host 判据按它识别
     *   "在错的镜像下必须 501 且一个 IROM 词都不写"（见 scope_v1.c 的 host 自测）。 */
    if ((mmio_rd(IDX_FEATVER) != RV_DISPATCH_FEATVER)
        || ((mmio_rd(IDX_RTL_CAPS) & RTL_CAP_RV_TASK_OK) == 0U)) {
        err_reply(ERR_NOT_IMPL,
                  "not_impl (FEATX needs the resident dispatcher, not the builtin image)");
        return ERR_NOT_IMPL;
    }
    /* tap 帧固定 1024 点（board/rv_zip.sv FRAME_N）；NS 不是 1024 就说不出口径 */
    if (g_ns != SCOPE_NS_MAX) {
        err_reply(ERR_NOT_IMPL, "not_impl (FEATX needs NS 1024: tap frame length)");
        return ERR_NOT_IMPL;
    }
    blk_off();                       /* 一次性命令：退出块模式 */

    /* 1) 取一帧 + **同时** arm tap（frame_grab 里由 g_featx_tap 触发） */
    g_featx_tap = 1U;
    n = frame_grab(SCOPE_NS_MAX);
    g_featx_tap = 0U;
    if (n < SCOPE_NS_MAX) {
        err_reply(ERR_TIMEOUT, "fifo_timeout");
        return ERR_TIMEOUT;
    }
    /* 2) ARM 自己算十项 */
    feat10(g_samp, n, f);

    /* 3) 投 task 3 + 等 ACK done（失败路径 rv_task_run 自己 err_reply） */
    rc = rv_task_run(RV_TASK_FEATX, 0U, FEATX_TASK_DONE_MS);
    if (rc != 0) { return rc; }

    /* 4) 读软核发布的结果区（PS 视图：写 idx28 = 字地址，读 idx29 = 该字）。
     *    先判 len/st：没发布 = 503 类的 hw_fail，绝不拿旧结果冒充这一帧。 */
    st  = mmio_rd(IDX_RV_RES_ST);
    len = mmio_rd(IDX_RV_RES_LEN) & 0xFFFFU;
    if (((st & RV_RES_ST_RES_DONE) == 0U) || ((st & RV_RES_ST_RES_ERR) != 0U)
        || (len != RV_FEATX_ITEMS)) {
        err_reply(ERR_HW, "hw_fail (FEATX result area not published)");
        return ERR_HW;
    }
    for (i = 0U; i < RV_FEATX_ITEMS; i++) {
        mmio_wr(IDX_RV_RES_ADDR, i);
        got[i] = mmio_rd(IDX_RV_RES_DATA);
    }
    for (i = 0U; i < RV_ITEM_COUNT; i++) {
        if (got[i] != f[i]) { mism++; }
    }
    /* 应答掉这一帧的结果（与 RVZ 的 rvz_ack 同一笔：清 res_done / tap_ready） */
    mmio_wr(IDX_RV_RES_LEN, 0U);

    /* 5) 两行回包（字段顺序照 SPEC_v2 §2.5，逐字） */
    p = b;
    p = fmt_str(p, "# FEATX mismatch=");
    p = fmt_num(p, mism);
    p = fmt_str(p, " items=");
    p = fmt_num(p, RV_FEATX_ITEMS);
    *p = '\0';
    uart_puts(b);
    uart_nl();

    p = b;
    p = fmt_str(p, "# FEATX rv=0x");
    p = fmt_hex8(p, mmio_rd(IDX_RV_MAGIC));
    p = fmt_str(p, " featver=0x");
    p = fmt_hex8(p, mmio_rd(IDX_FEATVER));
    p = fmt_str(p, " plseq=");
    p = fmt_num(p, mmio_rd(IDX_PLSEQ));
    *p = '\0';
    uart_puts(b);
    uart_nl();
    return 0;
}
#endif /* SCOPE_NO_FEATX */


/* =============================================================================
 * 12. 命令分派（表驱动；不许写 if 链）
 * ============================================================================= */

static const struct cmd *find_cmd(const char *name)
{
    unsigned i;

    for (i = 0U; i < ARRAY_LEN(CMDS); i++) {
        if (str_eq(CMDS[i].name, name)) { return &CMDS[i]; }
    }
    return NULL;
}

static const struct alias *find_alias(const char *name)
{
    unsigned i;

    for (i = 0U; i < ARRAY_LEN(ALIASES); i++) {
        if (str_eq(ALIASES[i].name, name)) { return &ALIASES[i]; }
    }
    return NULL;
}

int scope_exec_line(char *line)
{
    const struct cmd *c;
    const struct alias *a;
    int n, rc;
    char *p;

    n = line_tokenize(line);
    if (n == 0) { g_last_rc = 0U; return 0; }              /* 空行：静默 */

    for (p = g_argv[0]; *p != '\0'; p++) { *p = up_char(*p); }
    if (g_argv[0][0] == '#') { g_last_rc = 0U; return 0; } /* 注释行：静默 */

    c = find_cmd(g_argv[0]);
    if (c == NULL) {
        a = find_alias(g_argv[0]);
        if (a != NULL) { c = find_cmd(a->target); }
    }
    if (c == NULL) {
        err_reply(ERR_NO_CMD, "no_such_cmd (try HELP)");
        g_last_rc = (u32)ERR_NO_CMD;
        return ERR_NO_CMD;
    }

    /* argc 校验：结构体里的 argc 是"不含命令名的参数个数"，-1 = 变长 */
    if ((c->argc >= 0) && ((n - 1) != c->argc)) {
        err_reply(ERR_ARITY, "bad_arity (try HELP)");
        g_last_rc = (u32)ERR_ARITY;
        return ERR_ARITY;
    }

    rc = c->fn(n, g_argv);
    g_last_rc = (u32)rc;
    return rc;
}

/* =============================================================================
 * 13. 主循环、家务、异常处理
 * ============================================================================= */
static void state_defaults(void)
{
    g_rate   = 1U;
    g_period = SCOPE_PERIOD_DEF;   /* v3.4（W3）：idx64 复位值 312 = 三通道 */
    g_pre    = 1U;                 /* FMT 4 的缺省预触发 = 1024 点（一帧） */
    g_ns     = SCOPE_NS_MAX;
    g_ch     = 0U;
    g_lvl    = 2048U;
    g_trg_en = 0U;
    g_trg_edge = TRIG_MODE_RISING;
    g_run    = 1U;
    g_env_on = 0U;
    g_spec_n = 0U;
    g_spec_stream = 0U;
    /* v1.16.0：预览包络的软核结论回到初始 none（"还没发过 ENV 帧"）。 */
    g_envrv_state = (u8)ENVRV_NONE;
    g_env_req     = 0U;
    g_envrv_got   = 0U;
    g_fmt    = 0U;                 /* 默认 CSV 档：一上电 PC 端就能看懂 */
    g_fmt_eff = 0U;                /* 实际档与请求档同源起步（v3.3 / W1） */
    g_prod   = 0U;
    /* v2.0 的观察量：全部只写软件影子，**不碰 MMIO**（banner 还在前面）。
     * ALM_CTL 缺省 = en=1 + margin=64 码；真正的 idx20 写在 main 里 banner 之后。 */
    g_alm_ctl    = ALM_CTL_EN | (SCOPE_ALM_MARGIN_DEF << ALM_CTL_MARGIN_SHIFT);
    g_alm        = 0U;
    g_almn       = 0U;
    g_pst        = 0U;
    g_cnt64_h    = 0U;
    g_cnt64_have = 0U;
    g_duty_pct   = 0U;
    g_duty_on    = 0U;
    g_gap_ms     = 0U;
    g_gap_have   = 0U;
    /* v2.5：UART1 RX 的观察量（热重入时从 0 开始，避免把上一次运行的噪声算进来） */
    g_urx_bytes  = 0U;
    g_urx_err    = 0U;
    g_urx_rate   = 0U;
#if SCOPE_UART_RX_ENABLE
    g_urx_rate_b0 = 0U;
    g_urx_rate_t0 = 0U;
    g_urx_rate_on = 0U;
    g_urx_over    = 0U;
    urx_line_reset();
    /* v3.1：EMIO 口（UART0/J8）的观察量与行状态同样清零 —— 两个口的计数
     * 必须各自从 0 开始，否则热重入后 pux 会带着上一轮的数。
     * ★ 这里**不清** g_uart0_ok/g_uart0_mirror：它们是 uart0_bringup() 的结果，
     *   而 state_defaults() 在 uart0_bringup() **之前**跑（main 的顺序：
     *   state_defaults -> banner -> uart0_bringup）。清掉就永远不会开。 */
    g_rx[URX_PORT_EMIO].bytes    = 0U;
    g_rx[URX_PORT_EMIO].err      = 0U;
    g_rx[URX_PORT_EMIO].rate     = 0U;
    g_rx[URX_PORT_EMIO].rate_b0  = 0U;
    g_rx[URX_PORT_EMIO].rate_t0  = 0U;
    g_rx[URX_PORT_EMIO].rate_on  = 0U;
    g_rx[URX_PORT_EMIO].over     = 0U;
    urx_line_reset_p(URX_PORT_EMIO);
#endif
    g_meas_min   = 0U;
    g_meas_max   = 0U;
    g_meas_mean  = 0U;
    g_meas_cnt   = 0U;
    g_fft_us     = 0U;
    /* ★ 这里只改软件状态、**不碰 MMIO**：banner 提前之后，本函数要在
     *   第一次 PL 访问之前跑完（idx47 的那条零写在 trig_flush() 里）。 */
}

/* 符号地址 -> u32（32 位指针，等价；host 上截断也无所谓，只用来打印） */
static u32 sym_addr(const volatile void *p)
{
    return (u32)(unsigned long)p;
}

/* 开机横幅：一次把"我是谁、PL 通不通"讲清楚，省掉后面十次猜测。
 * ★ 这里**绝不调用 mmio_rd/mmio_wr**：真板上对 0x4001_xxxx 的第一次访问可能
 *   永不返回，所以 banner 必须在它之前就把字打出去。magic 因此传
 *   SCOPE_MAGIC_UNREAD，打成 magic=UNREAD；真正读到 idx52 之后由
 *   banner_post() 再补一行。 */
static void banner(u32 br, u32 lvl, u32 rst, u32 clk, u32 magic)
{
    int unread = (magic == SCOPE_MAGIC_UNREAD) ? 1 : 0;

    uart_nl();
    uart_puts("# BOOT scope_v1 fw=");
    uart_puts(SCOPE_FW_VER);
    uart_puts(" bit=");
    uart_puts(SCOPE_BIT_TAG);
    uart_puts(" xdc=");
    uart_puts(SCOPE_XDC_VER);
    uart_nl();

    /* 三个 SLCR 原始值 + FCLK0 解码：clkact/div0/div1/sel 一眼判"PL 有没有时钟" */
    uart_puts("# PL lvl=");
    uart_put_hex(lvl);
    uart_puts(" rst=");
    uart_put_hex(rst);
    uart_puts(" clk=");
    uart_put_hex(clk);
    uart_puts(" clkact=");
    uart_put_u32(fclk_act(clk));
    uart_puts(" div0=");
    uart_put_u32(fclk_div0(clk));
    uart_puts(" div1=");
    uart_put_u32(fclk_div1(clk));
    uart_puts(" sel=");
    uart_put_u32(fclk_sel(clk));
    uart_nl();

    uart_puts("# PL magic=");
    if (unread != 0) { uart_puts("UNREAD"); } else { uart_put_hex(magic); }
    uart_nl();

    if (fclk_act(clk) == 0U) {
        uart_puts("# WARN fclk0 off: PL 不会跑，检查 BD/ps7_init（别指望读 MMIO）");
        uart_nl();
    } else if ((unread == 0) && (magic != SCOPE_RTL_MAGIC)) {
        uart_puts("# WARN mmio magic mismatch: 位流不是 v1（或 idx5 还没实现）");
        uart_nl();
    }

    uart_puts("# BOOT ");
    if ((br & 0x100U) != 0U) {
        uart_puts("warm flags=");
        uart_put_hex(br & 0xFFU);
        if ((br & SCOPE_BR_FAULT) != 0U) { uart_puts(" (last run faulted)"); }
        if ((br & SCOPE_BR_WDT) != 0U)   { uart_puts(" (last run hit watchdog)"); }
    } else {
        uart_puts("cold");
    }
    uart_nl();

    /* 把 JTAG 邮箱三个符号的**实际地址**打出来：PC 侧（tools/scope_serial.py）
     * 要从这里知道往哪写，不用每次去 nm 里翻（换一次编译地址就会变）。 */
    uart_puts("# MB line=");
    uart_put_hex(sym_addr(&g_jtag_line[0]));
    uart_puts(" len=");
    uart_put_hex(sym_addr(&g_jtag_len));
    uart_puts(" req=");
    uart_put_hex(sym_addr(&g_jtag_req));
    uart_nl();

    /* fshw 打**实测值**（main 里 fs_meas_prime 已经量过一次），和 STAT 同源；
     * fs= 由 STAT 负责（也按同一个实测 fclk 现算），别在这里重复。
     * banner 提前之后 fs_meas_prime() 还没跑，所以这里只能先打 UNREAD，
     * 实测值由 banner_post() 补在启动流程末尾。 */
    uart_puts("# READY boot fshw=");
    if (unread != 0) { uart_puts("UNREAD"); } else { uart_put_u32(g_fshw_meas); }
    uart_puts(" ns=");
    uart_put_u32(g_ns);
    uart_puts(" (cmd via JTAG mailbox g_jtag_line/len/req)");
    uart_nl();
}

/* 家务：实测 fshw/fclk、连续出帧、邮箱空提示、看门狗。全按毫秒节拍做，不忙等。 */
/* Wait on a hardware block without spinning on an empty FIFO. Auto opens
 * the sample gate for one block after a trigger timeout, then rearms it. */
static void measured_preview_poll(void)
{
    u32 mode = g_prod;
    u32 level = mmio_rd(IDX_ADC_LVL);
    u32 seq;

    if (level < g_ns) {
        if ((mode == 3U) && (g_preview_free == 0U) &&
            ((mmio_rd(IDX_TRIG_ST) & 1U) == 0U) &&
            (elapsed_ms(g_last_preview_ms) >= PREVIEW_AUTO_WAIT_MS)) {
            mmio_wr(IDX_TRIG_CTL, TRIG_CLR);
            g_preview_free = 1U;
            blk_arm();
        }
        return;
    }
    if (elapsed_ms(g_last_frame_ms) < 40U) { return; }
    g_last_frame_ms = g_ms;
    seq = g_seq;
    g_preview_frozen = 1U;
    (void)frame_send((mode >= 2U) && (g_preview_free == 0U));
    g_preview_frozen = 0U;
    if (g_preview_free != 0U) {
        g_preview_free = 0U;
        trig_flush();
    }
    g_last_preview_ms = g_ms;
    if ((mode == 4U) && (g_seq != seq)) {
        g_prod = 0U;
        g_spec_stream = 0U;
        g_run = 0U;
        blk_off();
        mmio_wr(IDX_GCTL, GCTL_STOP);
    } else {
        blk_arm();
    }
}

static void housekeeping(void)
{
    fs_meas_poll();          /* 实测 fshw/fclk：≥500 ms 窗口 / 600 ms 节流 / 不阻塞 */
    /* v2：duty 窗口在 tick_poll() 里推进（每 1 ms 一次），这里不再重复调用。 */

    if ((g_prod != 0U) && (g_env_on == 2U) &&
        (g_blk_mode != 0U) && (g_rec_armed == 0U)) {
        measured_preview_poll();
    } else if (g_prod != 0U) {
        /* 限速：包络 40 ms（≈22 fps），全速档让 UART 的阻塞自然限速 */
        u32 period = (g_env_on != 0U) ? 40U : 1U;

        if (elapsed_ms(g_last_frame_ms) >= period) {
            g_last_frame_ms = g_ms;
            (void)frame_send((g_prod >= 2U) ? 1 : 0);
        }
    } else if ((g_fmt == 0U) && (elapsed_ms(g_last_hint_ms) >= SCOPE_HINT_MS)) {
        /* 邮箱空提示：只在 CSV 档且没在出帧时打，免得把二进制流搅浑 */
        g_last_hint_ms = g_ms;
        uart_puts("# IDLE no cmd; write g_jtag_len + g_jtag_req, or HELP");
        uart_nl();
    }

    wdt_arm_if_healthy();
    wdt_feed();
}

/* start_ps_sd.S 的异常向量会调这里（它只认这个符号名）。
 * 先记开机标志（复位后还能看到"上次死在哪儿"），再打印。 */
void port_fault(u32 type, u32 dfsr, u32 dfar, u32 pc)
{
    bootrec_write(SCOPE_BR_FAULT, pc);
    uart_puts("\r\n# FAULT type=");
    uart_put_u32(type);
    uart_puts(" DFSR=");
    uart_put_hex(dfsr);
    uart_puts(" DFAR=");
    uart_put_hex(dfar);
    uart_puts(" PC=");
    uart_put_hex(pc);
    uart_nl();
    uart_puts("# FAULT hints: DFAR≈0x40010000 → PL 没配好/MMIO 无应答; "
              "DFAR≈0xE0001000 → UART 时钟没开");
    uart_nl();

    for (;;) {                       /* 停住：让 JTAG 能看到现场 */
        PS_WR(A9_WDT_BASE + A9_WDT_LOAD_OFST, SCOPE_WDT_LOAD);
    }
}

/* =============================================================================
 * 13b. 开机脚本通道（2026-11-29）
 * -----------------------------------------------------------------------------
 * 为什么需要：JTAG 无法 halt 运行中的 A9（`dow`/`mwr` 被
 *   "Cannot halt processor core" 拒掉），而邮箱 g_jtag_* 又在 .bss、开机即被
 *   清 0 —— 于是"一次上电跑一批命令"以前根本做不到。
 * 做法：`dow` 之后、`con` 之前（核停在复位）由 xsdb 把脚本写进 OCM 固定地址
 *   （scope_v1.h §4b），本函数在 banner 之后、轮询循环之前消费一次。
 *
 * 输出格式（**给 diag/accept.py --transport replay 吃的**）：
 *     [<CMD>]            每条命令执行前的原样回显（replay 按这个分节）
 *     ...
 *     [SCRIPT END <n>]   n = 实际执行的命令条数
 *
 * 边界：len 越界 / 正文末尾没有 NUL / 条数 >64 / 单条 >= SCOPE_LINE_MAX，
 *   一律当作"没有脚本"——只打一行 `# SCRIPT bad hdr`，一条命令都不跑。
 *   半截脚本比不跑更难查，所以先整段校验，再执行。
 * ============================================================================= */

/* 从脚本窗口取一个字节：OCM 按字节可寻址，这里统一"按字读 + 移位"——
 * host 假内存只有字数组，而 addr & ~3 在两边都天然对齐。 */
static u8 script_rd8(u32 addr)
{
    u32 sh = (addr & 3U) * 8U;

    return (u8)((script_rd32(addr & ~3U) >> sh) & 0xFFU);
}

/* 返回：无。没有脚本（magic 不匹配）时静默返回。
 * ★ magic 无论好坏都清 0：脚本是"一次上电的消费品"，热重启不该重放；
 *   坏头时已经留了一行提示，配合 tools/mb_script.py 打印的写入字数足够定位。 */
static void boot_script_run(void)
{
    u32 magic, len, i, n = 0U;
    char cmd[SCOPE_LINE_MAX];
    int bad = 0;

    magic = script_rd32(SCOPE_SCRIPT_ADDR);
    if (magic != SCOPE_SCRIPT_MAGIC) { return; }          /* 没预置：静默 */

    len = script_rd32(SCOPE_SCRIPT_LEN_ADDR);
    if ((len == 0U) || (len > SCOPE_SCRIPT_MAX_LEN)) {
        bad = 1;                                          /* 长度越界 */
    } else if (script_rd8(SCOPE_SCRIPT_BODY_ADDR + len - 1U) != 0U) {
        bad = 1;                                          /* 正文没有 NUL 结尾 */
    }

    /* 整段预校验：命令条数 / 单条长度。不通过就一条都不执行。 */
    if (bad == 0) {
        u32 cnt = 0U;

        i = 0U;
        while (i < len) {
            u32 nbytes = 0U;

            while ((i < len) && (script_rd8(SCOPE_SCRIPT_BODY_ADDR + i) != 0U)) {
                i++;
                nbytes++;
            }
            if (i >= len) { bad = 1; break; }             /* 理论走不到，防御 */
            if (nbytes >= SCOPE_LINE_MAX) { bad = 1; break; }   /* 装不进一行 */
            if (nbytes != 0U) {
                cnt++;
                if (cnt > SCOPE_SCRIPT_MAX_CMDS) { bad = 1; break; }
            }
            i++;                                          /* 跳过这一条的 NUL */
        }
    }

    script_wr32(SCOPE_SCRIPT_ADDR, 0U);                   /* 消费掉，热重启不重跑 */

    if (bad != 0) {
        uart_puts("# SCRIPT bad hdr");
        uart_nl();
        return;
    }

    i = 0U;
    while (i < len) {
        u32 k = 0U;

        while ((i < len) && (script_rd8(SCOPE_SCRIPT_BODY_ADDR + i) != 0U)) {
            if (k < (SCOPE_LINE_MAX - 1U)) {
                cmd[k++] = (char)script_rd8(SCOPE_SCRIPT_BODY_ADDR + i);
            }
            i++;
        }
        cmd[k] = '\0';
        i++;                                              /* 跳过 NUL */
        while ((k != 0U) && ((cmd[k - 1U] == '\r') || (cmd[k - 1U] == '\n'))) {
            cmd[--k] = '\0';                              /* 行尾 CR/LF 不算正文 */
        }
        if (k == 0U) { continue; }                        /* 空条目：跳过 */

        /* 原样回显：replay 传输就是按 [CMD] 分节的（见 diag/accept.py）。 */
        uart_nl();
        uart_putc('[');
        uart_puts(cmd);
        uart_putc(']');
        uart_nl();
        /* ★ 先喂一拍节拍再执行：`g_ms` 只在 `tick_poll()` 里前进，而长命令
         *   （`CAP` 发 5 KB 要 ~450 ms、`PRE`/`PROD` 更久）期间没人喂它。
         *   不补这一拍的话，下一个 `PLCLK TICK <ms>` 的**第一**次 tick_poll 会把
         *   攒下的几百毫秒一次性补进 g_ms，于是"等 1000 ms"实际只等了 553 ms
         *   （上板 2026-11-29 实测，见 docs/上板记录_v1.md §7.7）。
         *   这里补一拍把账先结平，`TICK` 的窗口才是真窗口。 */
        tick_poll();
        (void)scope_exec_line(cmd);                       /* 与 JTAG 邮箱同一入口 */
        n++;
    }

    uart_nl();
    uart_puts("[SCRIPT END ");
    uart_put_u32(n);
    uart_puts("]");
    uart_nl();
}

#ifndef SCOPE_HOST_TEST
/* banner 之后的第一次 idx52 读取完成后补打：banner 里只能先写 UNREAD。
 * 放在这里（固件 main 专用）是为了让 host 编译不产生"未使用函数"警告。 */
static void banner_post(u32 magic)
{
    uart_puts("# PL post magic=");
    uart_put_hex(magic);
    uart_puts(" pl_ver=");
    uart_put_hex(mmio_rd(IDX_SYS_VER));   /* idx53：和 VER 的编译期三件套配对看 */
    uart_puts(" fshw=");
    uart_put_u32(g_fshw_meas);
    uart_nl();
    if (magic != SCOPE_RTL_MAGIC) {
        uart_puts("# WARN mmio magic mismatch: 位流不是 v1（或 idx5 还没实现）");
        uart_nl();
    }
}

/* =============================================================================
 * 14. 固件 main
 * ============================================================================= */
int main(void)
{
    u32 br, lvl = 0U, rst = 0U, clk = 0U, magic = SCOPE_MAGIC_UNREAD;

    host_early_init();
    uart_init();
    tick_init();

    br = bootrec_read_clear();

    /* PL 复位释放必须在**任何** PL 访问之前：LVL_SHFTR_EN=0 时读 MMIO 会
     * 数据中止（11-22 的记录仪_上板操作手册 第 30 条）。 */
    (void)pl_reset_release(&lvl, &rst, &clk);

#if SCOPE_AUTO_FCLK
    /* ★ 任务 B：FCLK0 守卫，同样在**碰 MMIO 之前**。CLKACT=0 时 PL 互连没有
     * 时钟，第一次访问 0x4001_xxxx 会永不返回（不是 data abort）；先确保它
     * 在跑。原本合法时本调用一个寄存器都不写（幂等）。 */
    (void)pl_clk_ensure(&clk);
#endif

    /* ★ 任务 A：banner 提前 —— 到这里还没有调用过任何 mmio_*。
     * 就算接下来开始的 MMIO 挂死，串口上也已经有"我是谁、FCLK0 什么状态"。 */
    state_defaults();                 /* 纯软件状态，不碰 MMIO */
    banner(br, lvl, rst, clk, SCOPE_MAGIC_UNREAD);

#if SCOPE_UART0_EMIO_ENABLE
    /* ★ v3.1：第二条串口（UART0/EMIO→A16/A17）放在 **banner 之后**才初始化。
     * 理由见 uart0_bringup() 的注释：万一 UART0 的时钟门/寄存器访问把 CPU 挂住，
     * COM13 上至少已经有 banner，故障现象是"有 banner 然后静默"（可判读），
     * 而不是"整块板子一个字都不出"（不可判读）。
     * 活体标记：这一行同时打到 COM13 与 J8 —— J8 那边**不用先发命令**就能确认
     * TX 方向通了（A17 → CP2103 → PC）。RX 方向要靠发一条命令来回包验证。 */
    uart0_bringup();
    if (g_uart0_ok != 0U) {
        /* 三个读回值一起打：sr 是 UART0 自己的、uartclk/aper 是 SLCR 的。
         * 上板时这一行就是"第二个口到底活没活"的第一手证据（两个口都能看到）：
         *   sr      bit3(0x08) 应为 1 = TXEMPTY；
         *   uartclk 应为 0x00001003（bit0 CLKACT0 + bit1 CLKACT1）；
         *   aper    应为 0x017C000D（bit20 UART0 + bit21 UART1）。 */
        uart_puts("# UART0 emio ok baud=");
        /* ★ v3.3（W1）：不再写死 115200 —— 1.6 M 构建（SCOPE_UART_FAST_BAUD=1）
         * 下这一行必须跟着变，否则现场按 banner 建链会读到一堆乱码还以为板子坏了。
         * 缺省构建打出来仍是 "baud=115200"，与历史抓包逐字节一致。 */
        uart_put_u32(SCOPE_UART_BAUD);
        uart_puts(" rx=A16 tx=A17 sr=");
        uart_put_hex(g_uart0_sr);
        uart_puts(" uartclk=");
        uart_put_hex(PS_RD(SLCR_BASE + UART_CLK_CTRL_OFST));
        uart_puts(" aper=");
        uart_put_hex(PS_RD(SLCR_BASE + SLCR_APER_CLK_CTRL_OFST));
        uart_nl();
    } else {
        uart_puts("# WARN uart0(emio) disabled: no clock/register response");
        uart_nl();
    }
#endif

    /* ↓ 以下保持原来的启动流程（顺序不变），只是全部挪到 banner 之后了。 */
    trig_flush();
    /* v2.0：把 ALM_CTL 的缺省配置（en=1 / margin=64）真的写一次 idx20。
     * 这是"软件影子 + 真实 MMIO 写/读脉冲"里的写脉冲；RTL 没译码 idx20 时
     * 写被丢弃，软件影子照样自洽（判据只看影子）。不 clr（开机 alm/almn 本是 0）。 */
    alm_ctl_write(((g_alm_ctl & ALM_CTL_EN) != 0U) ? 1U : 0U,
                  (g_alm_ctl >> ALM_CTL_MARGIN_SHIFT) & ALM_CTL_MARGIN_MAX, 0);
    mmio_wr(IDX_FRAME_NS, g_ns);
    mmio_wr(IDX_RATE_DIV, g_rate);
    /* 一上电就自由采样（安全值 0x3），并把采集引擎清到"空 FIFO + idx40=0"。
     * ★ 必须在下面的 fs_meas_prime() **之前**：GCTL.RESET 清 sample_cnt，
     *   放到测量窗口之后就等于把刚测到的速率清掉。 */
    acq_start_clean();

    /* 先用一个 500 ms 窗口把 fshw/fclk 真的量出来（只此一次）：这样第一条
     * STAT 报的就是实测值，而不是 0 或"fclk/312 的常量"。硬件不可信时
     * fs_meas_poll 会立刻判坏并返回，不会为坏板子卡住开机。 */
    fs_meas_prime();

    magic = mmio_rd(IDX_MAGIC);
    banner_post(magic);

    /* ★ 任务 C：开机脚本。位置就在 banner 之后、进轮询循环之前 —— 这样
     * "一次上电跑一批命令"的输出紧跟在 banner 后面，且 [CMD] 分节完整，
     * diag/accept.py --transport replay 可以直接吃这份日志。 */
    boot_script_run();

    g_last_hint_ms  = g_ms;
    g_last_frame_ms = g_ms;

    for (;;) {
        (void)scope_poll_cmd();       /* 邮箱有命令就执行（可能阻塞发数据）*/
        /* v2.5：UART1 RX 是**第二个**命令来源（boot-script 已在进循环前跑完）。
         * 与 JTAG 邮箱同一个入口：这里的每一行都走 scope_exec_line()。
         * 顺序：先 JTAG 邮箱（同一圈里它的命令先执行），再收 RX；RX 每圈都轮询，
         * 不等邮箱空 —— 否则一条 JTAG 命令之后要白等一圈才收串口。 */
        uart_rx_poll();
        tick_poll();                  /* 1 kHz 节拍（按绝对时间补齐）*/
        housekeeping();               /* 实测 fshw / 连续出帧 / 提示 / 看门狗 */
    }
}

#else  /* ================= 14b. host 自测（假 MMIO，不需要板子）============= */
/* 用法：cc -std=c99 -Wall -Wextra -DSCOPE_HOST_TEST sw/ps/scope_v1.c -o t && ./t
 * 目的：在没有板子、没有 ARM 工具链的机器上，验证 21 条命令 + 3 别名
 *      （A23：以前写"12+ 条"，已过时）的**解析/回包**，
 *      以及二进制包的字节数、CRC、fs 换算。MMIO 用 §3a 的内存假模型。 */
static void hsend(const char *line)
{
    u32 i = 0U;

    while ((line[i] != '\0') && (i < (SCOPE_JTAG_LINE_MAX - 1U))) {
        g_jtag_line[i] = line[i];
        i++;
    }
    g_jtag_len = i;
    g_jtag_req = 1U;
    host_out_reset();
    (void)scope_poll_cmd();
}

static int hcheck(const char *what, int cond)
{
    if (cond != 0) {
        printf("  ok   %s\n", what);
        return 0;
    }
    printf("  FAIL %s\n", what);
    return 1;
}

/* 从 `hay` 里取 `key` 后面的十进制数（hfield 的通用版：调用者给缓冲）。
 * ★ 为什么要这一版：`FMT 4`/`FMT 5` 的回包里**前面是二进制帧**，payload 里必然
 *   有 0x00 ⇒ strstr(g_out, …) 在第一个 0x00 就停了，收尾行的字段一个也取不到。
 *   所以先用 hline_after() 把收尾行**拷成一段纯文本**，再用这个函数解析。 */
static int hfield_in(const char *hay, const char *key, u32 *out)
{
    const char *p = strstr(hay, key);
    u32 v = 0U;
    int n = 0;

    if (p == NULL) { return -1; }
    p += strlen(key);
    while ((*p >= '0') && (*p <= '9')) {
        v = (v * 10U) + (u32)(*p - '0');
        p++;
        n++;
        if (n > 10) { return -1; }
    }
    if (n == 0) { return -1; }
    *out = v;
    return 0;
}

/* 从 g_out（最近一条回复）里取 `key` 后面的十进制数：`key` 必须带前导空格，
 * 这样 " cnt=" 不会误匹配 " cnt64l="（v2 的 STAT 尾字段就靠这个区分）。 */
static int hfield(const char *key, u32 *out)
{
    return hfield_in(g_out, key, out);
}

/* 在**整段** g_out[0..g_out_len) 里找一段文本。
 * ★ 为什么不能用 strstr：`FMT 4` 的回复里前面是二进制帧，payload 里必然有 0x00，
 *   strstr 会在第一个 0x00 停住 —— 收尾那行 `# DEEP ...` 就永远找不到。
 *   （这不是"输出没发"，是"测试用错了搜索函数"。） */
static int hout_has(const char *needle)
{
    u32 n = (u32)strlen(needle);
    u32 i;

    if ((n == 0U) || (g_out_len < n)) { return 0; }
    for (i = 0U; (i + n) <= g_out_len; i++) {
        if (memcmp(&g_out[i], needle, n) == 0) { return 1; }
    }
    return 0;
}

/* 把 g_out 里 `needle` 起到行尾的那一段**拷成纯文本**（dst 以 NUL 结尾）。
 * 返回 1 = 找到了。为什么需要它：收尾行在二进制 payload **之后**，而 payload 里
 * 必然有 0x00 ⇒ strstr(g_out, …) 到那儿就停了（FMT 4 的 `# DEEP` 已经付过一次账）。
 * 拷出来之后就能用 hfield_in() 按名字取字段了。 */
static int hline_after(const char *needle, char *dst, u32 cap)
{
    u32 n = (u32)strlen(needle);
    u32 i, j;

    if ((n == 0U) || (cap < 2U) || (g_out_len < n)) { return 0; }
    for (i = 0U; (i + n) <= g_out_len; i++) {
        if (memcmp(&g_out[i], needle, n) != 0) { continue; }
        for (j = 0U; ((i + j) < g_out_len) && ((j + 1U) < cap); j++) {
            dst[j] = g_out[i + j];
            if (dst[j] == '\n') { j++; break; }
        }
        dst[j] = '\0';
        return 1;
    }
    return 0;
}

/* 数 g_out 里 [a, b) 之间字符 c 的个数；a/b 为空或 b < a ⇒ 0xFFFFFFFF（= 判据直接红）。
 * 为什么需要它：BODE 32/128 点的"每行数字个数"用**逗号个数 + 1** 来数最不容易写错
 *   （数字本身位数不定，按长度算会跟着数值漂）。 */
static u32 hcount_between(const char *a, const char *b, char c)
{
    u32 n = 0U;

    if ((a == NULL) || (b == NULL) || (b < a)) { return 0xFFFFFFFFU; }
    while (a < b) {
        if (*a == c) { n++; }
        a++;
    }
    return n;
}

/* host 自测专用：把字节写进假 OCM 的脚本窗口（假内存是字数组，这里做字节合并）。 */
static void hscript_write(u32 off, const char *bytes, u32 n)
{
    u32 i;

    for (i = 0U; i < n; i++) {
        u32 addr = SCOPE_SCRIPT_BODY_ADDR + off + i;
        u32 sh   = (addr & 3U) * 8U;
        u32 w    = script_rd32(addr & ~3U);

        script_wr32(addr & ~3U, (w & ~(0xFFU << sh)) | (((u32)(u8)bytes[i]) << sh));
    }
}

/* ---- v1.16.0：ENV task 4 判据的小工具 --------------------------------------
 * 都在**测试侧**独立实现（不调固件的 env_build()）：从 g_host_src（假采样器这一帧
 * 会回放的样本）按契约口径（128 桶、每桶 n/128 点、12 位码）算参考，再逐值核对
 * 发出去的帧体。这样"两边一起错"不可能变绿。 */
#define HENV_FRAME_BYTES (SCOPE_PKT_OVERHEAD + (2U * SCOPE_ENV_VALS))   /* 13+512=525 */

/* ARM 参考（与 env_build 同口径）：n≥128 时 step=n/128、桶 p 覆盖 [p*step,p*step+step)
 * （只覆盖前 128*step 点，尾部丢弃；n=1024→8、512→4、233→1、1022→7）；
 * n<128 时复制（桶 p 取 src[p%n] 的 min=max=v）—— 软核不接，只给 NS<128 的回落帧对账。 */
static void henv_ref(const u32 *src, u32 n, u16 *out)
{
    u32 p, i, step = n / SCOPE_ENV_PAIRS;

    if (n < SCOPE_ENV_PAIRS) {
        for (p = 0U; p < SCOPE_ENV_PAIRS; p++) {
            u16 v = (u16)(src[p % n] & SCOPE_ADC_MASK);

            out[2U * p]        = v;
            out[(2U * p) + 1U] = v;
        }
        return;
    }
    for (p = 0U; p < SCOPE_ENV_PAIRS; p++) {
        u16 mn = 0xFFFFU, mx = 0U;

        for (i = 0U; i < step; i++) {
            u16 v = (u16)(src[(p * step) + i] & SCOPE_ADC_MASK);

            if (v < mn) { mn = v; }
            if (v > mx) { mx = v; }
        }
        out[2U * p]        = mn;
        out[(2U * p) + 1U] = mx;
    }
}

/* 最近一帧必须是"预览包络帧"（FMT 1 的 LE16 包络：13 B 头尾 + 256×2 B = 525 B，
 * ns 字段 = 256 个 u16，PACK12/RVZ 标志位为 0），且 256 个值逐个等于 want[]。
 * 返回 1 = 完全一致。 */
static int henv_frame_eq(const u16 *want)
{
    u32 i, nsfield = (u32)(u8)g_out[7] | ((u32)(u8)g_out[8] << 8);
    u8 fl = (u8)g_out[10];

    if (g_tx_bytes != HENV_FRAME_BYTES) { return 0; }
    if ((nsfield != (u32)SCOPE_ENV_VALS) || ((fl & SCOPE_FLAG_PACK12) != 0U)
        || ((fl & SCOPE_FLAG_RVZ) != 0U) || ((fl & SCOPE_FLAG_ENV) == 0U)) { return 0; }
    for (i = 0U; i < SCOPE_ENV_VALS; i++) {
        u16 v = (u16)((u32)(u8)g_out[11U + (2U * i)]
                    | ((u32)(u8)g_out[12U + (2U * i)] << 8));

        if (v != want[i]) { return 0; }
    }
    return 1;
}

/* `STAT` 最近一行是不是以 ` envrv=<name>` 结尾（= 整行最后一个字段，紧跟 CRLF）。 */
static int henv_stat_ends(const char *name)
{
    char needle[24];
    u32 n = 0U;
    const char *s = " envrv=";

    while (*s != '\0') { needle[n++] = *s++; }
    while (*name != '\0') { needle[n++] = *name++; }
    needle[n++] = '\r';
    needle[n++] = '\n';
    needle[n] = '\0';
    return (hout_has(needle) != 0) ? 1 : 0;
}

int main(void)
{
    int bad = 0;
    u32 lvl = 0U, rst = 0U, clk = 0U, magic = 0U;

    host_early_init();
    uart_init();
#if SCOPE_UART0_EMIO_ENABLE
    /* v3.1：固件 main 是在 banner 之后才开 UART0 的（见 uart0_bringup 的注释），
     * host 自测没有 banner，但要在新判据之前把同一个入口跑一遍。 */
    uart0_bringup();
#endif
    tick_init();
    host_slcr_init();                 /* 假 SLCR：FCLK0=0x3C01（act=0） */
    state_defaults();

    /* 固件 main 开机第一件事就是 fs_meas_prime()（先量一次 fshw 再打 banner）：
     * 这里照做，保证这条路径在 host 上也被执行到一次。假 MMIO 没有时间基 ⇒
     * 窗口里一次转换都没有，idx40 原地不动，prime 会判坏返回（fshw=0/fsbad=1）
     * —— 正合"不许假装正常"。*/
    fs_meas_prime();

    printf("== scope_v1 host selftest ==\n");

    /* v2.5：uart_init() 写进 CR 的值 —— 这里是"位号对不对"的第一道锁。
     * 依据 scope_v1.h §9b（UG585 Table 19-4 + Xilinx uartps 头）：
     *   RXEN=bit2 0x04、RXDIS=bit3 0x08、TXEN=bit4 0x10、TXDIS=bit5 0x20。
     * 开 RX 时必须是 0x14（两位 EN 置 1、两位 DIS 为 0）；
     * 关 RX 时必须是 0x18（TXEN=1、RXDIS=1、RXEN=0 —— 真的把接收器关掉）。 */
#if SCOPE_UART_RX_ENABLE
    bad += hcheck("UART CR = TXEN|RXEN (0x14), RXDIS/TXDIS clear",
                  ((g_host_uart_cr & (UART_CR_TXEN | UART_CR_RXEN))
                   == (UART_CR_TXEN | UART_CR_RXEN))
                  && ((g_host_uart_cr & (UART_CR_RXDIS | UART_CR_TXDIS)) == 0U));
#else
    bad += hcheck("UART CR = TXEN|RXDIS (0x18): TX unchanged, RX really off",
                  ((g_host_uart_cr & (UART_CR_TXEN | UART_CR_RXDIS))
                   == (UART_CR_TXEN | UART_CR_RXDIS))
                  && ((g_host_uart_cr & (UART_CR_RXEN | UART_CR_TXDIS)) == 0U));
#endif

    hsend("VER");
    bad += hcheck("VER reply", strstr(g_out, "# VER fw=") != NULL);
    bad += hcheck("VER triple", strstr(g_out, "bit=") && strstr(g_out, "xdc="));

    /* STAT：字段顺序不变；fshw 现在是**实测值**，host 上没有时间基 ⇒ prime 量不到
     * ⇒ 0 且 fsbad=1，fclk 退回兜底常量 36,111,110（不是"新位流实测值"）。
     * "测出来是 115740"那一半在后面的「实测采样率」块里断言（那才是真判据）。 */
    hsend("STAT");
    bad += hcheck("STAT fields", strstr(g_out, "fclk=36111110")
                              && strstr(g_out, "fshw=")
                              && strstr(g_out, "fs=115740")
                              && strstr(g_out, "run="));
    bad += hcheck("STAT dbg field", strstr(g_out, " dbg=0x") != NULL);
    bad += hcheck("STAT fshw cold 0 + fsbad", strstr(g_out, "fshw=0 ") != NULL
                                           && strstr(g_out, "fsbad=1") != NULL);

    /* 字段顺序：fclk → fshw → fs → rate（PC 侧按名字取，但顺序不该乱） */
    {
        char *pfclk = strstr(g_out, "fclk=");
        char *pfshw = strstr(g_out, "fshw=");
        char *pfs   = strstr(g_out, " fs=");
        char *prate = strstr(g_out, " rate=");

        bad += hcheck("STAT field order",
                      (pfclk != NULL) && (pfshw != NULL) && (pfs != NULL)
                      && (prate != NULL) && (pfclk < pfshw) && (pfshw < pfs)
                      && (pfs < prate));
    }

    hsend("HELP");
    bad += hcheck("HELP lists table", strstr(g_out, "HELP") && strstr(g_out, "AWG")
                                   && (ARRAY_LEN(CMDS) == 23U));
    bad += hcheck("HELP lists PLCHK", strstr(g_out, "# HELP PLCHK ") != NULL);
    bad += hcheck("HELP lists PLCLK", strstr(g_out, "# HELP PLCLK ") != NULL);
    bad += hcheck("HELP lists MEAS", strstr(g_out, "# HELP MEAS ") != NULL);
    bad += hcheck("HELP lists FFT", strstr(g_out, "# HELP FFT ") != NULL);
    bad += hcheck("HELP lists BODE", strstr(g_out, "# HELP BODE ") != NULL);
    bad += hcheck("HELP lists RVLOAD", strstr(g_out, "# HELP RVLOAD ") != NULL);
    bad += hcheck("HELP lists FEATX", strstr(g_out, "# HELP FEATX ") != NULL);
    /* ★ v1.15.0：两条新命令必须自动出现在 HELP 里（表驱动 ⇒ 只要在 CMDS[] 里）。 */
    bad += hcheck("HELP lists REC", strstr(g_out, "# HELP REC ") != NULL);
    bad += hcheck("HELP lists DEEPWIN", strstr(g_out, "# HELP DEEPWIN ") != NULL);
    bad += hcheck("HELP aliases", strstr(g_out, "alias of PROD") != NULL);

    hsend("RATE 2");
    bad += hcheck("RATE ok", strstr(g_out, "# OK RATE 2") != NULL);
    bad += hcheck("RATE fs", strstr(g_out, "fs=57870") != NULL);
    bad += hcheck("RATE math", SCOPE_FS_OF(2U) == 57870U);

    /* ★ A1（v1.0.0）：RATE 自证。g_host_no_w3=1 模拟"老位流没有 idx64 译码"：
     *   写被丢弃、读回 0 ⇒ 必须 501 + `per=<读回值>`，而且 **g_period 一个字节都
     *   不能改**（回 OK 之前不许改）。清掉注入后同一条命令必须自证通过。 */
    {
        u32 per0 = g_period;

        g_host_no_w3 = 1U;
        g_mm[IDX_SAMPLE_PERIOD] = 0U;
        hsend("RATE 1 104");
        bad += hcheck("A1 RATE without W3 idx64 -> 501 not_impl, per=0 want=104",
                      (g_last_rc == (u32)ERR_NOT_IMPL)
                      && (strstr(g_out, "per=0") != NULL)
                      && (strstr(g_out, "want=104") != NULL));
        bad += hcheck("A1 failed RATE did not commit g_period",
                      (g_period == per0) && (g_period == SCOPE_PERIOD_TRI));
        g_host_no_w3 = 0U;
        hsend("RATE 1");
        bad += hcheck("A1 RATE self-checks idx64 and only then commits",
                      (g_last_rc == 0U) && (strstr(g_out, "# OK RATE 1") != NULL)
                      && (g_period == SCOPE_PERIOD_TRI)
                      && (g_mm[IDX_SAMPLE_PERIOD] == SCOPE_PERIOD_TRI));
    }

    hsend("RATE 0");
    bad += hcheck("RATE range err", g_last_rc == (u32)ERR_BAD_ARG);
    hsend("RATE 257");
    bad += hcheck("RATE max err", g_last_rc == (u32)ERR_BAD_ARG);

    hsend("NS 512");
    bad += hcheck("NS ok", strstr(g_out, "# OK NS 512") != NULL);
    hsend("NS 8");
    bad += hcheck("NS range err", g_last_rc == (u32)ERR_BAD_ARG);

    hsend("ENV 1");
    bad += hcheck("ENV ok", strstr(g_out, "# OK ENV 1") != NULL);
    hsend("FMT 0");
    bad += hcheck("FMT alias ok", strstr(g_out, "# OK FMT 0") != NULL);

    hsend("CH 1");
    bad += hcheck("CH ok", strstr(g_out, "# OK CH 1") != NULL);
    /* v3.0：CH 1 必须先写序列器、再读回自证，通过了才回 OK 并记住通道 */
    bad += hcheck("CH 1 verified 3-channel sequencer", g_ch == 1U);
    hsend("CH 2");
    bad += hcheck("CH 2 ok (AD2 wired)", strstr(g_out, "# OK CH 2") != NULL);
    bad += hcheck("CH 2 remembered", g_ch == 2U);
    hsend("CH 1");
    bad += hcheck("CH back to 1 (restore state)", g_ch == 1U);
    hsend("CH 3");
    bad += hcheck("CH range err", g_last_rc == (u32)ERR_BAD_ARG);

    /* ★ A5（v1.0.0）：CH 失败不能只回滚 idx39 —— 0x49/0x48/0x41 必须按
     * **ch0 + 当前 period** 重写一遍，否则"序列器停在失败那次尝试的通道、
     * 固件却说失败"是看不见的错状态。g_host_xadc_go_dead=1 让 DRP 写永远收不到
     * done（此时恢复序列器也必然失败）⇒ 回包必须带 restore=fail。 */
    g_host_xadc_go_dead = 1U;
    hsend("CH 1");
    bad += hcheck("A5 CH failure rolls back idx39 + ch0 sequencer, restore=fail",
                  (g_last_rc == (u32)ERR_BAD_ARG)
                  && (strstr(g_out, "restore=fail") != NULL)
                  && (g_ch == 0U) && (g_mm[IDX_ADC_CH] == XADC_CH_AD11));
    g_host_xadc_go_dead = 0U;
    hsend("CH 1");                     /* 还原 g_ch=1（下一段 W3 判据按 CH 1 算掩码） */

    /* =========================================================================
     * v3.4（W3）：`RATE <div> [period]` —— 单通道节拍必须**同时**改 DRP 序列器
     *   period=104 ⇒ fs = fclk/104/rate（≈347 k）、0x49 = 单通道掩码、0x48=0；
     *   period=312 ⇒ 恢复三通道 0x0C04；period 只认 104/312，别的值 400。
     * 此时 g_ch = 1（上一段刚测完 CH），所以 period=104 的目标掩码是 AD10(0x0400)。
     * ====================================================================== */
    hsend("RATE 1 104");
    bad += hcheck("W3 RATE 1 104 ok: fs≈347k, period=104",
                  (strstr(g_out, "# OK RATE 1 fs=347222 period=104") != NULL));
    bad += hcheck("W3 idx64 written with 104", g_mm[IDX_SAMPLE_PERIOD] == 104U);
    bad += hcheck("W3 period=104 + CH 1 -> single-channel mask AD10 (0x0400)",
                  g_host_cfg[XADC_DRP_CFG49 & 0x3FU] == XADC_CFG49_AD10);
    bad += hcheck("W3 period=104 writes INIT_48=0 (VP_VN off)",
                  g_host_cfg[XADC_DRP_CFG48 & 0x3FU] == 0U);
    bad += hcheck("W3 period=104 keeps INIT_41 = continuous sequence 0x21A0",
                  g_host_cfg[XADC_DRP_CFG41 & 0x3FU] == XADC_CFG41_SEQ2);
    hsend("STAT");
    bad += hcheck("W3 STAT reports period=104 and fs=347222",
                  (strstr(g_out, " period=104") != NULL)
                  && (strstr(g_out, " fs=347222 ") != NULL));
    /* CH 0 在单通道节拍下必须把掩码真的改回 AD11（不能走"三通道快路"） */
    hsend("CH 0");
    bad += hcheck("W3 CH 0 under period=104 rewrites the mask to AD11 (0x0800)",
                  (g_last_rc == 0U) && (g_ch == 0U)
                  && (g_host_cfg[XADC_DRP_CFG49 & 0x3FU] == XADC_CFG49_AD11));
    hsend("RATE 1");
    bad += hcheck("W3 RATE 1 restores period=312 and fs=115740",
                  (strstr(g_out, "# OK RATE 1 fs=115740 period=312") != NULL)
                  && (g_mm[IDX_SAMPLE_PERIOD] == SCOPE_PERIOD_TRI));
    hsend("STAT");
    bad += hcheck("W3 STAT back to period=312",
                  (g_period == SCOPE_PERIOD_TRI)
                  && (strstr(g_out, " period=312") != NULL)
                  && (strstr(g_out, " fs=115740 ") != NULL));
    hsend("RATE 1 200");
    bad += hcheck("W3 RATE 1 200 -> 400 (period domain is 104|312)",
                  g_last_rc == (u32)ERR_BAD_ARG);
    hsend("RATE 1 104 7");
    bad += hcheck("W3 RATE with a 4th arg -> 400", g_last_rc == (u32)ERR_BAD_ARG);
    hsend("CH 1");                       /* 还原 g_ch=1（下一段沿用） */
    hsend("LVL 3000");
    bad += hcheck("LVL ok", strstr(g_out, "# OK LVL 3000") != NULL);
    hsend("TRG 1 F");
    bad += hcheck("TRG ok", strstr(g_out, "# OK TRG 1") && strstr(g_out, "edge=F"));
    hsend("EDGE R");
    bad += hcheck("EDGE alias", strstr(g_out, "# OK EDGE R") != NULL);

    /* 关掉触发：后面 PRE/CAP 要真出数，不能被"等触发"卡住 */
    hsend("TRG 0");
    bad += hcheck("TRG 0 ok", strstr(g_out, "# OK TRG 0") != NULL);

    /* CSV 档一帧（ENV=1 ⇒ 2×128 = 256 个值） */
    hsend("FMT 0");
    host_fifo_fill(1024U);
    hsend("CAP");
    bad += hcheck("CAP csv prefix", strncmp(g_out, "CAP ", 4) == 0);
    bad += hcheck("CAP csv env 256", strstr(g_out, " 256 ") != NULL);

    /* 二进制档一帧：ENV=1 ⇒ 12 + 256*2 + 2 = 525 字节 */
    hsend("FMT 1");
    host_fifo_fill(1024U);
    hsend("CAP");
    bad += hcheck("CAP bin env len", (g_tx_bytes == (SCOPE_PKT_OVERHEAD + 512U)));
    bad += hcheck("CAP bin sync", ((u8)g_out[0] == SCOPE_SYNC0) && ((u8)g_out[1] == SCOPE_SYNC1));

    /* 二进制档全速：ENV=0, NS=512 ⇒ 13 + 1024 = 1037 字节 */
    hsend("ENV 0");
    host_fifo_fill(1024U);
    hsend("CAP");
    bad += hcheck("CAP bin full len", (g_tx_bytes == (SCOPE_PKT_OVERHEAD + 1024U)));

    /* CRC 自查：把发出去的包按同样规则重算一遍 */
    {
        u16 crc = SCOPE_CRC_INIT;
        u32 i;
        for (i = 2U; i < (SCOPE_PKT_OVERHEAD + 1024U) - 2U; i++) {
            crc = crc16_update(crc, (u8)g_out[i]);
        }
        bad += hcheck("CRC16 matches", (crc & 0xFFU) == (u8)g_out[(SCOPE_PKT_OVERHEAD + 1024U) - 2U]
                                    && ((crc >> 8) & 0xFFU) == (u8)g_out[(SCOPE_PKT_OVERHEAD + 1024U) - 1U]);
    }

    /* =========================================================================
     * v3.3（W1 链路）：FMT 2 = 12 bit 打包（1.5 B/样本）—— **不依赖 W7**
     * 放在主线（不在 SCOPE_RVZIP_EN 里）就是要证明"core_e5 那种没有软核压缩
     * 的位流上它也照常工作"。四条锁：
     *   ① 帧长 = 13 + 1536（ns=1024、ENV 0）；
     *   ② flags.bit3(PACK12)=1、bit4(RVZ)=0、ns 字段仍是 1024（不是字节数）；
     *   ③ payload 按 LSB-first 解回来逐点等于刚发出去的 g_samp；
     *   ④ CRC16 仍覆盖 ver..payload 末尾（帧尾两字节自洽）。
     * 另外两条钉参数域：FMT 7 / ENV 3 都必须 400（FMT 0..6，ENV 0..2）。
     * ====================================================================== */
    hsend("NS 1024");
    hsend("ENV 0");
    hsend("FMT 2");
    bad += hcheck("W1 FMT 2 accepted", strstr(g_out, "# OK FMT 2") != NULL);
    host_fifo_fill(1024U);
    hsend("CAP");
    {
        u32 i, k, rr, okpack = 1U;
        u16 crc2 = SCOPE_CRC_INIT;
        u32 nsfield = (u32)((u8)g_out[7]) | ((u32)((u8)g_out[8]) << 8);
        u8  f2 = (u8)g_out[10];

        bad += hcheck("W1 FMT2 frame len = 13 + 1536 (1.5 B/sample)",
                      g_tx_bytes == (SCOPE_PKT_OVERHEAD + 1536U));
        bad += hcheck("W1 FMT2 flags: PACK12=1 RVZ=0, ns field still 1024",
                      ((f2 & SCOPE_FLAG_PACK12) != 0U)
                      && ((f2 & SCOPE_FLAG_RVZ) == 0U) && (nsfield == 1024U));
        for (i = 0U; (i < 1024U) && (okpack != 0U); i++) {
            rr = 0U;
            for (k = 0U; k < 12U; k++) {
                u32 bp = (i * 12U) + k;
                if ((((u32)(u8)g_out[11U + (bp >> 3)]) >> (bp & 7U)) & 1U) {
                    rr |= (1U << k);
                }
            }
            if ((u16)rr != (u16)(g_samp[i] & SCOPE_ADC_MASK)) { okpack = 0U; }
        }
        bad += hcheck("W1 FMT2 payload LSB-first == the 1024 samples sent",
                      okpack != 0U);
        for (i = 2U; i < (g_tx_bytes - 2U); i++) { crc2 = crc16_update(crc2, (u8)g_out[i]); }
        bad += hcheck("W1 FMT2 CRC16 covers ver..payload (frame tail self-consistent)",
                      ((crc2 & 0xFFU) == (u8)g_out[g_tx_bytes - 2U])
                      && (((crc2 >> 8) & 0xFFU) == (u8)g_out[g_tx_bytes - 1U]));
    }
    {
        u32 fv = 0U;

        hsend("STAT");
        bad += hcheck("W1 STAT fmt= reports the format actually sent (2)",
                      hfield(" fmt=", &fv) == 0 && fv == 2U);
    }
    hsend("FMT 7");
    bad += hcheck("W1 FMT 7 rejected (domain is 0..6)", g_last_rc == (u32)ERR_BAD_ARG);
    hsend("ENV 3");
    bad += hcheck("ENV 3 rejected (domain 0..2)",
                  g_last_rc == (u32)ERR_BAD_ARG);
    hsend("FMT 1");
    hsend("NS 512");                     /* 还原成下一段假设的 512 点 */

    /* PRE 3：应连发 3 帧 CSV（先把 FIFO 灌满、帧长降到 256 才够 3 帧） */
    hsend("FMT 0");
    hsend("NS 256");
    host_fifo_fill(1024U);
    hsend("PRE 3");
    bad += hcheck("PRE 3 ok", g_last_rc == 0U);
    /* ★ v1.3.0（P2-5）：PRE 的上界从 8 抬到 127（127×1024 + 1024 = 131072 = 整环），
     * 所以这条边界判据的数字跟着走 —— 9 现在是合法值，128 才是域外。 */
    hsend("PRE 128");
    bad += hcheck("PRE range err (128 is outside 0..127)",
                  g_last_rc == (u32)ERR_BAD_ARG);

    /* ★ F3（v1.0.0）：`PRE 0` = "等一次触发再取一帧"（docs/协议_v1.md §2.5-11），
     * 不是 CAP（CAP 不等触发）。两条判据各钉一半：
     *   ① TRG 0 ⇒ 没有触发 ⇒ 一帧也不许发（g_out 空），但命令本身回 OK；
     *   ② TRG 1 + 已 fired ⇒ 恰好一帧（CSV 档，行首 "CAP "）。 */
    hsend("TRG 0");
    host_fifo_fill(1024U);
    hsend("PRE 0");
    bad += hcheck("F3 PRE 0 accepted (TRG 0: waits, sends nothing)",
                  (g_last_rc == 0U) && (g_pre == 0U) && (g_out_len == 0U));
    hsend("TRG 1");
    g_mm[IDX_TRIG_ST] = 1U;
    host_fifo_fill(1024U);
    hsend("PRE 0");
    bad += hcheck("F3 PRE 0 with TRG 1 + fired -> exactly one frame",
                  (g_last_rc == 0U) && (strncmp(g_out, "CAP ", 4) == 0));
    hsend("TRG 0");
    g_mm[IDX_TRIG_ST] = 0U;
    hsend("PRE 1");                      /* 还原，后面按 PRE 1 走 */

    /* PROD / STOP */
    hsend("PROD 1");
    bad += hcheck("PROD 1 ok", strstr(g_out, "# OK PROD 1") != NULL);
    bad += hcheck("PROD run", g_prod == 1U && g_run == 1U);
    hsend("STOP");
    bad += hcheck("STOP alias", strstr(g_out, "# OK STOP") != NULL);
    bad += hcheck("STOP clears", g_prod == 0U && g_run == 0U);

    /* =========================================================================
     * v3.2：采集自愈 —— STOP/`PROD 0` 之后一次性命令必须把 GCTL.RUN 写回来
     * 真板缺陷（两次上板、确定性复现；docs/交接_上下文.md §3.4 记的"PROD 0/STOP
     * 之后不能再 BODE/PRE"就是它的症状）：STOP 清 GCTL.RUN 之后，CAP/PRE/
     * MEAS/FFT/BODE 只写 ADC_CTL ⇒ 采样器不再往 FIFO 写字，之后每条取帧命令
     * 都是 ERR 503，直到重启（STAT 的 cnt 照涨 —— 转换不受 run 闸门控制，假象）。
     * 判据钉的是"frame_grab() 是所有取帧路径的唯一入口"：CAP（走 frame_send）、
     * MEAS（直接调 frame_grab）、PRE 1 各来一遍，每条都要求
     *   ① 真出帧（不是 503） ② GCTL 的最后一笔是 RUN ③ 假模型的 run 状态为 1；
     * 再连打两次 STOP 后 MEAS，证明补 RUN 是幂等的、不是一次性闩锁。
     * 假模型：run=0 时"排空后补帧"不补（见 g_host_run），所以**没有这次修复时
     * 四条出帧判据必然 503**（run=1 那条也会因 g_run 停在 0 而失败）—— 这就是
     * 它们存在的意义。
     * ====================================================================== */
    {
        /* ---- STOP -> CAP ---- */
        hsend("STOP");                          /* 真板现场：GCTL.RUN 被清 0 */
        host_fifo_fill(0U);                     /* 停写期间 FIFO 里没有新样本 */
        host_src_fill(2048U, g_ns);             /* RUN 恢复后采样器会出的那一帧 */
        hsend("CAP");
        bad += hcheck("STOP->CAP: frame_grab re-asserts GCTL.RUN (real frame, not 503)",
                      (g_last_rc == 0U)
                      && (strncmp(g_out, "CAP ", 4) == 0)
                      && (g_mm[IDX_GCTL] == GCTL_RUN)
                      && (g_host_run == 1U) && (g_run == 1U));

        /* ---- STOP -> MEAS（MEAS 直接调 frame_grab，不走 frame_send）---- */
        hsend("STOP");
        host_fifo_fill(0U);
        host_src_fill(1500U, g_ns);
        hsend("MEAS");
        bad += hcheck("STOP->MEAS: frame_grab re-asserts GCTL.RUN (real frame, not 503)",
                      (g_last_rc == 0U)
                      && (strstr(g_out, "# MEAS min=1500 max=1500 vpp=0 mean=1500"
                                       " cnt=256 frames=1") != NULL)
                      && (g_mm[IDX_GCTL] == GCTL_RUN)
                      && (g_host_run == 1U) && (g_run == 1U) && (g_prod == 0U));
        hsend("STAT");
        bad += hcheck("one-shot MEAS reports run=1 while prod stays 0",
                      (strstr(g_out, " run=1") != NULL) && (g_prod == 0U));

        /* ---- STOP -> PRE 1 ---- */
        hsend("STOP");
        host_fifo_fill(0U);
        host_src_fill(777U, g_ns);
        hsend("PRE 1");
        bad += hcheck("STOP->PRE 1: frame_grab re-asserts GCTL.RUN (real frame, not 503)",
                      (g_last_rc == 0U)
                      && (strncmp(g_out, "CAP ", 4) == 0)
                      && (g_mm[IDX_GCTL] == GCTL_RUN)
                      && (g_host_run == 1U) && (g_run == 1U));

        /* ---- STOP 两次 -> MEAS：补 RUN 幂等（不是"只补一次"的闩锁）---- */
        hsend("STOP");
        hsend("STOP");
        host_fifo_fill(0U);
        host_src_fill(2500U, g_ns);
        hsend("MEAS");
        bad += hcheck("STOP STOP->MEAS: re-assert is idempotent (real frame, not 503)",
                      (g_last_rc == 0U)
                      && (strstr(g_out, "# MEAS min=2500 max=2500 vpp=0 mean=2500"
                                       " cnt=256 frames=1") != NULL)
                      && (g_mm[IDX_GCTL] == GCTL_RUN)
                      && (g_host_run == 1U) && (g_run == 1U) && (g_prod == 0U));
    }

    /* =========================================================================
     * v2.1：PROD 2 的**块门控**（判据 #2/#21 的固件侧）
     *   武装顺序必须是 RESET → ADC_CTL=0xB(en|clr_ovf|blk) → RUN；
     *   每帧由 frame_send() 再 RESET 重新武装一块；
     *   取帧期间的 adc_prepare/POP 写 ADC_CTL 时必须带着 bit3，否则块门控第一拍就没了。
     * 假模型里 RESET 后由 g_host_refill 补一帧（真板的采样器在 RESET 后会自己继续转）。
     * ====================================================================== */
    {
        u32 j;

        hsend("NS 128");
        hsend("FMT 0");
        hsend("ENV 0");
        hsend("TRG 0");
        /* ★ A16（v1.0.0）：PROD 2 = 触发门控 + 块门控，TRG 0 时不该回 OK。 */
        hsend("PROD 2");
        bad += hcheck("A16 PROD 2 with TRG 0 -> 400 trig off",
                      (g_last_rc == (u32)ERR_BAD_ARG)
                      && (strstr(g_out, "trig off") != NULL));
        hsend("TRG 1");                /* 再走原来的块门控流程 */
        g_mm[IDX_TRIG_ST] = 1U;        /* PROD 2 走 trig_only 路径：给一次 fired */
        g_host_refill = 1U;
        host_fifo_fill(0U);

        hsend("PROD 2");
        bad += hcheck("PROD 2 ok", strstr(g_out, "# OK PROD 2") != NULL);
        bad += hcheck("PROD 2 arms ADC_CTL = 0xB (en|clr_ovf|blk)",
                      g_mm[IDX_ADC_CTL] == 0xBU);
        bad += hcheck("PROD 2 ends with RUN", g_mm[IDX_GCTL] == GCTL_RUN);
        bad += hcheck("PROD 2 sets blk shadow", g_blk == 1U && g_blk_mode == 1U);

        hsend("STAT");
        bad += hcheck("STAT blk=1 after PROD 2", strstr(g_out, " blk=1") != NULL);

        /* 走一次真实的块循环：frame_send 会 RESET 重新武装，然后取 128 点发一帧 */
        host_out_reset();
        for (j = 0U; j < 70U; j++) { tick_poll(); }   /* 过 1 ms 限速 */
        housekeeping();
        bad += hcheck("PROD 2 block frame sent", strncmp(g_out, "CAP ", 4) == 0);
        bad += hcheck("block frame kept bit3 in ADC_CTL",
                      (g_mm[IDX_ADC_CTL] & ADC_CTL_BLK(1)) != 0U);
        hsend("STAT");
        bad += hcheck("STAT blk still 1 after frame", strstr(g_out, " blk=1") != NULL);

        /* PROD 1 / STOP / CAP 都必须把 blk 清回 0 */
        hsend("PROD 1");
        bad += hcheck("PROD 1 clears blk (ADC_CTL = 0x3)", g_mm[IDX_ADC_CTL] == 0x3U);
        hsend("STAT");
        bad += hcheck("STAT blk=0 after PROD 1", strstr(g_out, " blk=0") != NULL);

        hsend("PROD 2");
        bad += hcheck("PROD 2 re-arm ok", (g_last_rc == 0U) && (g_blk == 1U));
        host_fifo_fill(1024U);
        hsend("CAP");
        bad += hcheck("CAP clears blk", (g_blk == 0U) && (g_blk_mode == 0U)
                      && ((g_mm[IDX_ADC_CTL] & ADC_CTL_BLK(1)) == 0U));

        g_host_refill = 0U;
        g_mm[IDX_TRIG_ST] = 0U;
        hsend("STOP");
        hsend("NS 1024");
    }

    /* DAC / AWG / 未知命令 / 参数个数 */
    hsend("DAC 128");
    bad += hcheck("DAC ok", strstr(g_out, "# OK DAC 128") != NULL);
    bad += hcheck("DAC cleared DDS", g_mm[IDX_REC_DDS] == 0U && g_mm[IDX_DAC] == 128U);
    hsend("DAC 256");
    bad += hcheck("DAC range err", g_last_rc == (u32)ERR_BAD_ARG);

    /* =========================================================================
     * v2.1：AWG 频率律（纯数学，不经过命令 —— 期望值在注释里独立算好，
     * 不是拿被测函数自己算一遍；fs = fclk/312 = 36,111,110/312 = 115,740）
     *   inc(1000) = round(1000·2^32/115740) = 37,108,755 = 0x02363c13
     *   inc(2000) = 74,217,510（正好翻倍，线性度 #13 的基础）
     *   f(37,108,755) = round(37,108,755·115740/2^32) = 1000
     * ====================================================================== */
    {
        u32 fs_c = (u32)SCOPE_FCLK_HZ / SCOPE_FS_DEN;      /* 115,740 */

        bad += hcheck("AWG fs_conv = fclk/312 (no rate)", awg_fs_conv() == 115740U);
        bad += hcheck("AWG inc fine 1000 Hz", awg_inc_fine(1000U, fs_c) == 37108755UL);
        bad += hcheck("AWG inc fine 2000 Hz (2x)", awg_inc_fine(2000U, fs_c) == 74217510UL);
        bad += hcheck("AWG f from inc 1000 Hz", awg_f_from_inc(37108755UL, fs_c) == 1000U);
        bad += hcheck("AWG div nearest: 1000->15, 29106->2, 50000->1",
                      (awg_div_for(1000U, fs_c) == 15U)
                      && (awg_div_for(29106U, fs_c) == 2U)
                      && (awg_div_for(50000U, fs_c) == 1U));
        /* 粗调常量表：逐档等于 board/awg_dds.sv 的 2^32/(2·div) */
        bad += hcheck("AWG coarse inc = 2^31/div (RTL table)",
                      (awg_inc_coarse(1U) == 0x80000000UL)
                      && (awg_inc_coarse(2U) == 0x40000000UL)
                      && (awg_inc_coarse(3U) == 0x2AAAAAAAUL)
                      && (awg_inc_coarse(7U) == 0x12492492UL)
                      && (awg_inc_coarse(15U) == 0x08888888UL));
    }

    /* AWG 1000：不在粗调网格上 ⇒ 细调（idx51 = 相位增量） */
    hsend("AWG 1000");
    bad += hcheck("AWG 1000 reply", strstr(g_out,
                  "# OK AWG hz=1000 f=1000 div=15 inc=0x02363c13 shape=0 amp=128 off=128 mode=fine") != NULL);
    bad += hcheck("AWG 1000 cfg word", g_mm[IDX_AWG_CFG] ==
                  (AWG_CFG_SHAPE(AWG_SHAPE_DEF) | AWG_CFG_EN | AWG_CFG_DIV(15U)
                   | AWG_CFG_AMP(128U) | AWG_CFG_OFF(128U) | AWG_CFG_DUTY(AWG_DUTY_DEF)));
    bad += hcheck("AWG 1000 idx51 = fine inc", g_mm[IDX_REC_DDS] == 37108755UL);
    bad += hcheck("AWG shadow matches written regs",
                  (g_awg_cfg == g_mm[IDX_AWG_CFG]) && (g_awg_inc == g_mm[IDX_REC_DDS]));

    /* AWG 19290：= 115740/6，正好落在 div=3 的粗调网格 ⇒ idx51 **写 0**（div-only 回退） */
    hsend("AWG 19290");
    bad += hcheck("AWG 19290 coarse reply",
                  (strstr(g_out, " div=3 ") != NULL)
                  && (strstr(g_out, " inc=0x2aaaaaaa") != NULL)
                  && (strstr(g_out, " mode=coarse") != NULL));
    bad += hcheck("AWG coarse writes idx51 = 0", g_mm[IDX_REC_DDS] == 0U);
    bad += hcheck("AWG coarse keeps en=1 div=3",
                  ((g_mm[IDX_AWG_CFG] & AWG_CFG_EN) != 0U)
                  && (((g_mm[IDX_AWG_CFG] >> 4) & 0x0FU) == 3U));

    /* amp/off 位置参数（顺序固定 hz amp off） */
    hsend("AWG 500 200 100");
    bad += hcheck("AWG amp/off args", (strstr(g_out, " amp=200 off=100") != NULL)
                  && (((g_mm[IDX_AWG_CFG] >> 8) & 0xFFU) == 200U)
                  && (((g_mm[IDX_AWG_CFG] >> 16) & 0xFFU) == 100U));

    /* v2.1：第 4 个位置参数 shape（0/1/2/3 或名字 sin/tri/sq/saw，大小写不敏感） */
    hsend("AWG 1000 128 128 tri");
    bad += hcheck("AWG shape name tri -> 1",
                  (g_last_rc == 0U) && (strstr(g_out, " shape=1 ") != NULL)
                  && ((g_mm[IDX_AWG_CFG] & 0x3U) == AWG_SHAPE_TRI));
    hsend("AWG 1000 128 128 3");
    bad += hcheck("AWG shape number 3 (saw)",
                  (g_last_rc == 0U) && (strstr(g_out, " shape=3 ") != NULL)
                  && ((g_mm[IDX_AWG_CFG] & 0x3U) == AWG_SHAPE_SAW));
    hsend("AWG 2000 100 100 SAW");
    bad += hcheck("AWG shape name is case-insensitive",
                  (g_last_rc == 0U) && (strstr(g_out, " shape=3 ") != NULL)
                  && (strstr(g_out, " amp=100 off=100") != NULL));
    hsend("AWG 1000 128 128 sq");
    bad += hcheck("AWG shape sq -> 2", (g_last_rc == 0U) && ((g_mm[IDX_AWG_CFG] & 0x3U) == 2U));
    hsend("AWG 1000 128 128 sin");
    bad += hcheck("AWG shape sin -> 0", (g_last_rc == 0U) && ((g_mm[IDX_AWG_CFG] & 0x3U) == 0U));
    hsend("AWG 1000 128 128 abc");
    bad += hcheck("AWG bad shape name -> 400", (g_last_rc == (u32)ERR_BAD_ARG)
                  && (strstr(g_out, "# ERR 400 bad_arg (AWG shape=") != NULL));
    hsend("AWG 1000 128 128 4");
    bad += hcheck("AWG shape number 4 -> 400", g_last_rc == (u32)ERR_BAD_ARG);

    /* 上限：hz **>= fs/2** 一律 400（fs/2 时 DDS 退化成直流，RTL 不修）；fs/2-1 可以 */
    hsend("AWG 57869");
    bad += hcheck("AWG fs/2-1 ok", (g_last_rc == 0U) && (strstr(g_out, " f=57869 ") != NULL)
                  && (strstr(g_out, " mode=fine") != NULL));
    hsend("AWG 57870");
    bad += hcheck("AWG fs/2 -> 400 (Nyquist degeneration)",
                  (g_last_rc == (u32)ERR_BAD_ARG)
                  && (strstr(g_out, "# ERR 400 bad_arg (AWG hz=1..fs/2-1)") != NULL));
    hsend("AWG 57871");
    bad += hcheck("AWG > fs/2 -> 400", g_last_rc == (u32)ERR_BAD_ARG);
    hsend("AWG");
    bad += hcheck("AWG no arg -> 400", g_last_rc == (u32)ERR_BAD_ARG);
    hsend("AWG 1000 256");
    bad += hcheck("AWG amp range -> 400", g_last_rc == (u32)ERR_BAD_ARG);
    hsend("AWG 1000 1 256");
    bad += hcheck("AWG off range -> 400", g_last_rc == (u32)ERR_BAD_ARG);
    hsend("AWG 1000 1 2 3 4");
    bad += hcheck("AWG too many args -> 400", g_last_rc == (u32)ERR_BAD_ARG);
    hsend("AWG abc");
    bad += hcheck("AWG non-numeric -> 400", g_last_rc == (u32)ERR_BAD_ARG);
    hsend("AWG 0 128");
    bad += hcheck("AWG 0 with extra arg ok (off wins)",
                  (g_last_rc == 0U) && (strstr(g_out, "# OK AWG off") != NULL));

    /* AWG 0：**两条**都交还（en=0 且 idx51=0），随后 DAC n 必须真的生效 */
    bad += hcheck("AWG 0 idx51 = 0 (H4)", g_mm[IDX_REC_DDS] == 0U);
    bad += hcheck("AWG 0 clears en, keeps div/amp",
                  ((g_mm[IDX_AWG_CFG] & AWG_CFG_EN) == 0U)
                  && (((g_mm[IDX_AWG_CFG] >> 4) & 0x0FU) == 1U)
                  && (((g_mm[IDX_AWG_CFG] >> 8) & 0xFFU) == 128U));
    hsend("DAC 77");
    bad += hcheck("DAC after AWG takes effect",
                  (g_last_rc == 0U) && (g_mm[IDX_DAC] == 77U)
                  && (g_mm[IDX_REC_DDS] == 0U)
                  && ((g_mm[IDX_AWG_CFG] & AWG_CFG_EN) == 0U));

    hsend("NOSUCHCMD");
    bad += hcheck("unknown cmd", g_last_rc == (u32)ERR_NO_CMD);
    hsend("RATE");
    bad += hcheck("arity err", g_last_rc == (u32)ERR_ARITY);

    /* 空邮箱时 poll_cmd 必须返回 1（不阻塞、不误触发） */
    g_jtag_req = 0U;
    bad += hcheck("empty mailbox", scope_poll_cmd() == 1);

    /* 节拍兜底：host 上用循环计数，跑 200 圈应至少推进 1 ms */
    {
        u32 ms0 = g_ms;
        int i;
        for (i = 0; i < 200; i++) { tick_poll(); }
        bad += hcheck("tick advances", g_ms > ms0);
    }

    /* ★ F4（v1.0.0）：`VER` 之后直接敲第一条需要 fclk 的命令时，若一次测量都
     * 还没完成，fs_ensure() 最多等 200 ms；等不到就用兜底常量、回包带
     * `fs=fallback`，并置 fsbad（STAT 如实报"时基不可信"）。 */
    {
        g_fs_win_on  = 0U;
        g_fs_calc_ms = 0U;
        g_fs_have    = 0U;
        g_fs_prev_hw = 0U;
        g_fshw_meas  = 0U;
        g_fclk_meas  = 0U;
        g_fs_bad     = 0U;
        hsend("RATE 1");
        bad += hcheck("F4 first fclk command with no measurement -> fs=fallback + fsbad",
                      (g_last_rc == 0U) && (strstr(g_out, "fs=fallback") != NULL)
                      && (g_fs_bad == 1U));
    }

    /* =========================================================================
     * 实测采样率（任务 A）：fshw= 必须**真的**从 idx40 差分算出来，fclk= 必须
     * **真的**从 idx42 差分算出来。假 MMIO 的 idx40 是"每次转换 +1"（与 FIFO
     * 满/POP 无关），但 host 上没有时间基，转换由测试显式驱动 ⇒ 这里直接给
     * 计数器赋值来模拟"500 ms 里进来 57,870 次转换、idx42 涨 57,870×312 拍"：
     *   57,870 × 1000 / 500 = 115,740 Sa/s
     *   57,870 × 312 / 500 = 36,110,880 Hz（每样本 312.00 拍）
     * ★ 窗口里**不再抽干 FIFO**（2026-11-29）：所以这里也不需要先把 FIFO 清空，
     *   清空只是让 STAT 的 dbg= 看起来干净。抽干/不抽干都不该影响 115740。
     * ====================================================================== */
    {
        u32 i;

        host_fifo_fill(0U);              /* 清 FIFO（不影响 idx40 的差值算法） */
        hsend("RATE 1");                 /* 前面的 RATE 测试把它改成了 2；理论值按 1 算 */
        g_mm[IDX_ADC_CNT] = 0U;
        g_fs_win_on  = 0U;               /* 白盒复位：清掉可能残留的窗口状态 */
        g_fs_calc_ms = 0U;
        g_fs_have    = 0U;
        g_fs_prev_hw = 0U;               /* A7：连续两窗的比较基准一起清掉 */
        g_fshw_meas  = 0U;
        g_fs_bad     = 1U;

        fs_meas_poll();                  /* 开窗口（起点 cnt=0，起点 g_ms） */
        for (i = 0U; i < (SCOPE_LOOPS_PER_MS * SCOPE_FS_WIN_MS); i++) {
            tick_poll();                 /* 兜底时基：60 圈 = 1 ms ⇒ 正好推进窗口 */
        }
        /* 窗口（SCOPE_FS_WIN_MS）里真的进来 57,870 次转换 ⇒ 115,740 Sa/s；
         * idx42 同步涨 57,870 × 312 拍 ⇒ 实测 fclk = 36,110,880、每样本 312.00 拍。 */
        g_mm[IDX_ADC_CNT]   = 57870U;
        g_mm[IDX_PL_CYCCNT] = 57870U * 312U;
        fs_meas_poll();                  /* 关窗口并算 fshw */
        bad += hcheck("fshw measured 115740", g_fshw_meas == 115740U);
        bad += hcheck("fclk measured 36110880", g_fclk_meas == 36110880U);
        bad += hcheck("cycles per sample 312.00", g_cyc_per_smp == 31200U);
        /* ★ A7①：单个窗口只是**候选**，不许把时基标成可信（要连续两窗 ≤2%）。 */
        bad += hcheck("A7 single window is only a candidate (g_fs_have stays 0)",
                      g_fs_have == 0U);

        hsend("STAT");
        bad += hcheck("STAT fshw from measurement",
                      strstr(g_out, "fshw=115740") != NULL);
        bad += hcheck("STAT no fsbad when measured ok",
                      strstr(g_out, "fsbad=") == NULL);

        hsend("PLCLK");
        bad += hcheck("PLCLK prints measured fclk + fps",
                      strstr(g_out, "fclk_m=36110880") != NULL
                      && strstr(g_out, "fps100=31200") != NULL);

        /* RATE_DIV 只改"每帧收几个样本"，不改转换率 ⇒ `fshw` 必须原地不动、
         * `fs` 按 rate 缩小、而且**不许**因此报 fsbad（2026-11-29 上板后改：
         * 以前把 rate 乘进比值判据，rate=2 时报了一个 100% 的假偏差）。 */
        hsend("RATE 2");
        hsend("STAT");
        bad += hcheck("STAT rate 2: fs halves, fshw unchanged",
                      strstr(g_out, "fshw=115740") != NULL
                      && strstr(g_out, "fs=57870") != NULL);
        bad += hcheck("STAT no fsbad at rate 2", strstr(g_out, "fsbad=") == NULL);
        hsend("RATE 1");

        /* 每样本拍数不对（ADC 真的按 343 拍转、而 fclk 同时变高）⇒ 比值判据必须抓到。
         * 这条是"fshw == fclk/312"的直接体检：窗口/时基误差被比值抵消，剩下的
         * 只有"ADC 到底几拍一个样本"这一件事。 */
        {
            u32 i;

            for (i = 0U; i < (SCOPE_LOOPS_PER_MS * SCOPE_FS_PERIOD_MS); i++) {
                tick_poll();
            }
            g_mm[IDX_ADC_CNT]   = 0U;        /* 起点归零，免得窗口起点带上次的余数 */
            g_mm[IDX_PL_CYCCNT] = 0U;
            fs_meas_poll();                  /* 开窗口（起点 0/0） */
            for (i = 0U; i < (SCOPE_LOOPS_PER_MS * SCOPE_FS_WIN_MS); i++) {
                tick_poll();
            }
            g_mm[IDX_ADC_CNT]   = 57870U;
            g_mm[IDX_PL_CYCCNT] = 57870U * 343U;
            fs_meas_poll();                  /* 关窗口 */
            bad += hcheck("343 cycles/sample detected", g_cyc_per_smp == 34300U);
            /* ★ A7①：第二个窗口的 fshw 与第一个一致（都是 115740）⇒ 可信。 */
            bad += hcheck("A7 two consecutive agreeing windows -> timebase trusted",
                          g_fs_have == 1U);
            hsend("STAT");
            bad += hcheck("STAT fsbad on 343 cycles",
                          strstr(g_out, "fsbad=1") != NULL);
        }

        /* ★ A7②（v1.0.0）：**整体偏慢 5%** 必须被抓住。
         * 造一个"自洽但慢 5%"的窗口：转换率 55,000/500 ms、每样本拍数仍是
         * 312.00 ⇒ 比值判据 ① 照样通过（31200 == 31200*100），只有"实测 fclk
         * vs SCOPE_FCLK_HZ"的绝对偏差（4.96%）能报 fsbad。这正是旧版漏掉的
         * 那一类：fclk 和 fshw 一起偏，比值永远对。 */
        {
            u32 i;

            for (i = 0U; i < (SCOPE_LOOPS_PER_MS * SCOPE_FS_PERIOD_MS); i++) {
                tick_poll();
            }
            g_mm[IDX_ADC_CNT]   = 0U;
            g_mm[IDX_PL_CYCCNT] = 0U;
            fs_meas_poll();                  /* 开窗口 */
            for (i = 0U; i < (SCOPE_LOOPS_PER_MS * SCOPE_FS_WIN_MS); i++) {
                tick_poll();
            }
            g_mm[IDX_ADC_CNT]   = 55000U;            /* 57870 → 55000：慢 4.96% */
            g_mm[IDX_PL_CYCCNT] = 55000U * 312U;     /* 比值仍是 312.00 */
            fs_meas_poll();                  /* 关窗口 */
            bad += hcheck("A7 fclk 5% below nominal -> fsbad even though ratio is 312.00",
                          (g_cyc_per_smp == 31200U) && (g_fs_bad == 0U)
                          && (g_fclk_meas == 34320000U) && (fs_meas_bad() != 0));
        }
    }

    /* 计数字段恒定（PL 没配好）⇒ fshw=0 且 fsbad=1，不许假装正常 */
    {
        u32 i;

        /* 先把 600 ms 节流等过去，才能开新窗口 */
        for (i = 0U; i < (SCOPE_LOOPS_PER_MS * SCOPE_FS_PERIOD_MS); i++) {
            tick_poll();
        }
        g_mm[IDX_ADC_CNT] = 4321U;
        fs_meas_poll();                  /* 开窗口 */
        for (i = 0U; i < (SCOPE_LOOPS_PER_MS * SCOPE_FS_WIN_MS); i++) {
            tick_poll();
        }
        fs_meas_poll();                  /* 计数一点没涨 ⇒ 判坏 */
        bad += hcheck("fshw frozen cnt -> 0", g_fshw_meas == 0U);

        hsend("STAT");
        bad += hcheck("STAT fsbad on frozen cnt",
                      strstr(g_out, "fshw=0 ") != NULL
                      && strstr(g_out, "fsbad=1") != NULL);
    }

    /* idx40 读回 0xFFFFFFFF（AXI 没响应）⇒ 开窗口时立刻判坏，不等窗口满 */
    {
        u32 i;

        for (i = 0U; i < (SCOPE_LOOPS_PER_MS * SCOPE_FS_PERIOD_MS); i++) {
            tick_poll();
        }
        g_mm[IDX_ADC_CNT] = SCOPE_CNT_INVALID;
        fs_meas_poll();
        bad += hcheck("fshw invalid cnt -> 0",
                      g_fshw_meas == 0U && g_fs_win_on == 0U);
        g_mm[IDX_ADC_CNT] = 0U;
    }

    /* =========================================================================
     * 任务 B：PLCHK —— id/ver 打一行；魔术错必须回 ERR 500，且不假装 ok=1。
     * ====================================================================== */
    host_fifo_fill(1024U);
    hsend("PLCHK");
    bad += hcheck("PLCHK ok line",
                  strstr(g_out, "# PLCHK id=0x53434f50 ver=0x00010001 ok=1") != NULL);
    bad += hcheck("PLCHK adc chain on same line",
                  strstr(g_out, "cnt=") != NULL
                  && strstr(g_out, "st=0x") != NULL
                  && strstr(g_out, "lvl=") != NULL);
    /* idx58 的 pair= 是 H4/H6 唯一的观测口（DAC 字节 + 最新样本低 8 位）；
     * idx45/46 的 trig=/tcnt= 是触发链路唯一的观测口。 */
    g_mm[IDX_ADC_PAIR] = 0x00FF1234UL;
    g_mm[IDX_TRIG_ST]  = 3U;
    g_mm[IDX_TRIG_CNT] = 12345U;
    hsend("PLCHK");
    bad += hcheck("PLCHK pair field", strstr(g_out, " pair=0x00ff1234") != NULL);
    bad += hcheck("PLCHK trig fields",
                  strstr(g_out, " trig=0x00000003") != NULL
                  && strstr(g_out, " tcnt=12345") != NULL);
    g_mm[IDX_ADC_PAIR] = 0U;
    g_mm[IDX_TRIG_ST]  = 0U;
    g_mm[IDX_TRIG_CNT] = 0U;
    bad += hcheck("PLCHK rc 0", g_last_rc == 0U);

    g_mm[IDX_SYS_ID] = 0xDEADBEEFUL;     /* 魔术错 = PL 不是 v1 / 根本没起来 */
    hsend("PLCHK");
    bad += hcheck("PLCHK bad magic -> ERR 500",
                  strncmp(g_out, "# ERR 500", 9) == 0
                  && strstr(g_out, "pl_not_ready") != NULL
                  && strstr(g_out, "id=0xdeadbeef") != NULL);
    bad += hcheck("PLCHK bad magic rc", g_last_rc == (u32)ERR_HW);
    g_mm[IDX_SYS_ID] = SCOPE_RTL_MAGIC;  /* 复原，后面的 banner 自检要用 */

    /* =========================================================================
     * 任务 B：PLCLK —— 只读 SLCR；act=0 必须追加 warn=clkoff，act=1 不许 warn。
     * ====================================================================== */
    host_slcr_init();                    /* 假 SLCR 复位到真板实测的 0x3C01 */
    hsend("PLCLK");
    bad += hcheck("PLCLK clkoff line", strstr(g_out,
                  "# PLCLK clk=0x00003c01 act=0 div0=1 div1=60 sel=0"
                  " lvl=0x00000000 rst=0x00000000 arm=0x00000000") != NULL);
    bad += hcheck("PLCLK clkoff warn", strstr(g_out, " warn=clkoff") != NULL);
    /* ★ v1.13.0（M.7）：`PLCLK RT` 子命令的确定性回包也钉在这一条里
     *   （**不新增判据条数**；v1.15.0 之前 host 总数是 485，现在是 536。）host 没有时基：src=none、
     *   min/avg/max 全 0 —— 格式/字段名/顺序必须稳定，板上同一行换成真实 ns。
     *   先切到 dispatch 镜像 + 假位流"邮箱软核可达"，RT 才有任务可投。 */
    g_host_rtl_caps = (19U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                    | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT | RTL_CAP_RV_TASK_OK;
    hsend("RVLOAD dispatch");
    hsend("PLCLK RT");
    bad += hcheck("PLCLK rc 0 + RT deterministic line",
                  (g_last_rc == 0U)
                  && (strstr(g_out, "# PLCLK RT n=200 task=2 k=1 "
                                     "taken_min=0 taken_avg=0 taken_max=0 "
                                     "done_min=0 done_avg=0 done_max=0 src=none") != NULL));
    g_host_rtl_caps = 0U;
    /* 把假硬件恢复到"固件从没 RVLOAD 过"的状态 —— 后面 §(10) 的第一条判据
     * 读的就是 featver=0x46540000（boot 镜像）。RT 里的 200 次 deep 任务会把
     * 假 DP 口的 done 置起来，这里一并清掉（MEAS 的"DP 口不许被碰"判据要用）。 */
    g_host_rv_img      = 0U;
    g_host_irom_loaded = 0U;
    g_host_dp_done     = 0U;
    g_mm[IDX_FEATVER]  = RV_FEATVER_BOOT;

    g_slcr[FPGA0_CLK_CTRL_OFST >> 2] = 0x01000121UL;   /* act=1 div0=33 div1=1 */
    hsend("PLCLK");
    bad += hcheck("PLCLK act=1 line", strstr(g_out,
                  "# PLCLK clk=0x01000121 act=1 div0=33 div1=1 sel=0") != NULL);
    bad += hcheck("PLCLK no warn when running", strstr(g_out, "warn=") == NULL);

#if SCOPE_AUTO_FCLK
    /* ---- 任务 B：pl_clk_ensure 修 0x3C01 → 0x01000121，第二次不再写 ---- */
    {
        u32 wr;

        host_slcr_init();                 /* 0x3C01：CLKACT=0，真板现场 */
        clk = 0U;
        bad += hcheck("pl_clk_ensure fixes clkoff", pl_clk_ensure(&clk) == 1);
        bad += hcheck("pl_clk_ensure clk -> 0x01000121",
                      (clk == 0x01000121UL)
                      && (g_slcr[FPGA0_CLK_CTRL_OFST >> 2] == 0x01000121UL));
        bad += hcheck("pl_clk_ensure fields act=1 div0=33 div1=1",
                      (fclk_act(clk) == 1U) && (fclk_div0(clk) == 33U)
                      && (fclk_div1(clk) == 1U));

        wr = g_slcr_writes;
        bad += hcheck("pl_clk_ensure 2nd call returns 0", pl_clk_ensure(&clk) == 0);
        bad += hcheck("pl_clk_ensure idempotent (no 2nd write)",
                      g_slcr_writes == wr);
        bad += hcheck("pl_clk_ensure keeps clk", clk == 0x01000121UL);

        /* 除数为 0 也算非法（act=1 但 DIVISOR0=0 根本跑不起来） */
        host_slcr_init();
        g_slcr[FPGA0_CLK_CTRL_OFST >> 2] = 0x01000000UL;
        bad += hcheck("pl_clk_ensure div0=0 repaired", pl_clk_ensure(&clk) == 1);
    }
#endif

    /* =========================================================================
     * 任务 A：banner 必须在**第一次 MMIO 访问之前**就打完。
     * 假 MMIO 在第一次访问时给串口输出拍快照：快照里必须已经有 banner。
     * ====================================================================== */
    host_out_reset();
    host_slcr_init();
    g_mmio_ops = 0U;
    g_out_at_first_mmio[0] = '\0';
    bad += hcheck("bootrec cold boot", bootrec_read_clear() == 0U);
    (void)pl_reset_release(&lvl, &rst, &clk);
#if SCOPE_AUTO_FCLK
    (void)pl_clk_ensure(&clk);
#endif
    state_defaults();                    /* 与固件 main 同序：纯软件，不碰 MMIO */
    banner(0U, lvl, rst, clk, SCOPE_MAGIC_UNREAD);
    bad += hcheck("banner printed", strstr(g_out, "# BOOT scope_v1") != NULL);
    bad += hcheck("banner before first MMIO", g_mmio_ops == 0U);
    bad += hcheck("banner PL decoded line",
                  strstr(g_out, "# PL lvl=") != NULL
                  && strstr(g_out, " clk=") != NULL
                  && strstr(g_out, " clkact=") != NULL
                  && strstr(g_out, " div0=") != NULL
                  && strstr(g_out, " div1=") != NULL
                  && strstr(g_out, " sel=") != NULL);
    bad += hcheck("banner magic UNREAD", strstr(g_out, "magic=UNREAD") != NULL);
    bad += hcheck("banner MB addrs", strstr(g_out, "# MB line=0x") != NULL);

    /* 真正第一次 PL 访问：快照必须已经包含 banner 的 PL 行 */
    mmio_wr(IDX_FRAME_NS, g_ns);
    bad += hcheck("first MMIO sees banner",
                  (g_mmio_ops > 0U)
                  && (g_out_len_at_first_mmio > 0U)
                  && (strstr(g_out_at_first_mmio, "# BOOT scope_v1") != NULL)
                  && (strstr(g_out_at_first_mmio, "# PL lvl=") != NULL));
    /* 与固件 main 同序：en|clr → GCTL.RESET（空 FIFO + idx40=0）→ 量一次 fshw。
     * 假 MMIO 也照 RTL 实现 RESET（清 level/idx40），所以这条路径不是空操作。 */
    acq_start_clean();
    fs_meas_prime();
    magic = mmio_rd(IDX_MAGIC);
    bad += hcheck("magic readable after banner", magic == SCOPE_RTL_MAGIC);

    /* =========================================================================
     * 开机脚本通道（2026-11-29）：往假 OCM 0x1F000 预置 "STAT\0PLCHK\0"，
     * 走固件 main() 里同一个 boot_script_run()，断言：
     *   (a) 每条命令前有 [CMD] 回显（replay 靠它分节）；
     *   (b) 末尾有 [SCRIPT END 2]（n = 实际执行条数）；
     *   (c) magic 被清零（热重启不重跑）。
     * ====================================================================== */
    {
        static const char body[] = "STAT\0PLCHK\0";   /* 末尾 NUL = 结束符 */
        u32 nbytes = (u32)(sizeof(body) - 1U);
        u32 i;

        for (i = 0U; i < ARRAY_LEN(g_host_script); i++) { g_host_script[i] = 0U; }
        hscript_write(0U, body, nbytes);
        script_wr32(SCOPE_SCRIPT_LEN_ADDR, nbytes);
        script_wr32(SCOPE_SCRIPT_ADDR, SCOPE_SCRIPT_MAGIC);

        host_out_reset();
        boot_script_run();
        bad += hcheck("script echo [STAT]", strstr(g_out, "[STAT]") != NULL);
        bad += hcheck("script echo [PLCHK]", strstr(g_out, "[PLCHK]") != NULL);
        bad += hcheck("script STAT reply", strstr(g_out, "# STAT fclk=") != NULL);
        bad += hcheck("script end marker", strstr(g_out, "[SCRIPT END 2]") != NULL);
        bad += hcheck("script magic cleared", script_rd32(SCOPE_SCRIPT_ADDR) == 0U);

        /* 没有脚本（magic 不匹配）必须完全静默：不能刷提示、不能执行 */
        host_out_reset();
        boot_script_run();
        bad += hcheck("no script -> silent", g_out_len == 0U);

        /* 坏头 1/4：len=0 越界 ⇒ 一条都不执行，只打一行提示；magic 照常消费 */
        script_wr32(SCOPE_SCRIPT_LEN_ADDR, 0U);
        script_wr32(SCOPE_SCRIPT_ADDR, SCOPE_SCRIPT_MAGIC);
        host_out_reset();
        boot_script_run();
        bad += hcheck("script bad hdr: len=0", strstr(g_out, "# SCRIPT bad hdr") != NULL);
        bad += hcheck("script bad hdr runs nothing", strstr(g_out, "[STAT]") == NULL);
        bad += hcheck("script bad hdr magic cleared", script_rd32(SCOPE_SCRIPT_ADDR) == 0U);

        /* 坏头 2/4：len 超上限（3001） */
        script_wr32(SCOPE_SCRIPT_LEN_ADDR, SCOPE_SCRIPT_MAX_LEN + 1U);
        script_wr32(SCOPE_SCRIPT_ADDR, SCOPE_SCRIPT_MAGIC);
        host_out_reset();
        boot_script_run();
        bad += hcheck("script bad hdr: len > 3000",
                      strstr(g_out, "# SCRIPT bad hdr") != NULL);

        /* 坏头 3/4：正文最后一个字节不是 NUL（len=4 的 "STAT"） */
        hscript_write(0U, "STAT", 4U);
        script_wr32(SCOPE_SCRIPT_LEN_ADDR, 4U);
        script_wr32(SCOPE_SCRIPT_ADDR, SCOPE_SCRIPT_MAGIC);
        host_out_reset();
        boot_script_run();
        bad += hcheck("script bad hdr: no NUL tail",
                      strstr(g_out, "# SCRIPT bad hdr") != NULL);

        /* 坏头 4/4：65 条命令（上限 64） */
        {
            char many[2U * 65U];
            u32 m;

            for (m = 0U; m < 65U; m++) { many[2U * m] = 'A'; many[2U * m + 1U] = '\0'; }
            hscript_write(0U, many, (u32)sizeof(many));
        }
        script_wr32(SCOPE_SCRIPT_LEN_ADDR, (u32)(2U * 65U));
        script_wr32(SCOPE_SCRIPT_ADDR, SCOPE_SCRIPT_MAGIC);
        host_out_reset();
        boot_script_run();
        bad += hcheck("script bad hdr: >64 cmds",
                      strstr(g_out, "# SCRIPT bad hdr") != NULL);
    }

    /* =========================================================================
     * v2.0（第二轮）：STAT 七个尾字段 / MEAS / FFT 的**数值**判据。
     * 主机上没有真实时间基 ⇒ duty/gap 只验"字段存在 + 顺序正确"，
     * 不验数值大小（duty 的 96–100 只有真板满速出帧才有意义，见上板记录）；
     * FFT 的计时同理（g_time_src=2 ⇒ g_fft_us 恒 0）。
     * ====================================================================== */
    {
        const char *keys[7] = { " duty=", " gap=", " alm=", " almn=",
                                " pst=", " cnt64h=", " cnt64l=" };
        const char *prev;
        int i, ordered = 1;
        u32 cnt_a = 0U, cnt_b = 0U;

        /* ---- (1) 七个尾字段：存在 + 顺序 + cnt64l == cnt ---- */
        hsend("STAT");
        prev = strstr(g_out, " dbg=");
        if (prev == NULL) { ordered = 0; }
        for (i = 0; i < 7; i++) {
            const char *p = strstr(g_out, keys[i]);
            if ((p == NULL) || ((prev != NULL) && (p < prev))) { ordered = 0; }
            if (p != NULL) { prev = p; }
        }
        bad += hcheck("STAT v2 seven fields, in order", ordered);
        bad += hcheck("STAT cnt64l == cnt",
                      (hfield(" cnt=", &cnt_a) == 0)
                      && (hfield(" cnt64l=", &cnt_b) == 0) && (cnt_a == cnt_b));
        /* v2.1：blk= 必须追加在 v1/v2.0 字段之后（cnt64l 之后），且只能是 0/1。
         * v2.5 起 urx/urxe/urxr 又排在 blk 之后 —— 本判据只看"blk 晚于 cnt64l"，
         * 不要求它是整行最后一个字段。 */
        {
            const char *p64 = strstr(g_out, " cnt64l=");
            const char *pb  = strstr(g_out, " blk=");

            bad += hcheck("STAT v2.1 blk= after cnt64l (urx tail follows)",
                          (p64 != NULL) && (pb != NULL) && (pb > p64)
                          && ((strstr(pb, "blk=0") != NULL) || (strstr(pb, "blk=1") != NULL)));
        }

        /* ---- (2) cnt64h：idx40 回绕 +1，且只加一次 ---- */
        g_cnt64_h    = 0U;
        g_cnt64_have = 0U;
        g_mm[IDX_ADC_CNT] = 4000U;
        hsend("STAT");
        bad += hcheck("cnt64h 0 before wrap",
                      (hfield(" cnt64h=", &cnt_a) == 0) && (cnt_a == 0U));
        g_mm[IDX_ADC_CNT] = 100U;
        hsend("STAT");
        bad += hcheck("cnt64h 1 after wrap",
                      (hfield(" cnt64h=", &cnt_a) == 0) && (cnt_a == 1U));
        hsend("STAT");
        bad += hcheck("cnt64h stays 1",
                      (hfield(" cnt64h=", &cnt_a) == 0) && (cnt_a == 1U));
        g_mm[IDX_ADC_CNT] = 0U;

        /* ---- (3) ALM：越界置位 + 粘滞 → ALM_CTL.clr 清 → en=0 不检测 ---- */
        hsend("NS 1024");
        hsend("FMT 0");
        hsend("ENV 0");
        hsend("LVL 2048");               /* v1 形式：回包原文不变，并重新武装报警 */
        bad += hcheck("LVL v1 reply unchanged",
                      (strstr(g_out, "# OK LVL 2048\r\n") != NULL)
                      && (strstr(g_out, "margin=") == NULL));

        host_fifo_fill(1024U);           /* 锯齿 0..1023 ⇒ 全部 < 2048-64 ⇒ 全越界 */
        hsend("CAP");
        hsend("STAT");
        {
            u32 alm = 0U, almn = 0U;

            (void)hfield(" alm=", &alm);
            (void)hfield(" almn=", &almn);
            bad += hcheck("alm set on out-of-range frame", alm == 1U);
            bad += hcheck("almn counts samples", almn >= 1024U);

            host_fifo_fill(1024U);
            hsend("CAP");
            hsend("STAT");
            {
                u32 almn2 = 0U;

                (void)hfield(" alm=", &alm);
                (void)hfield(" almn=", &almn2);
                bad += hcheck("alm sticky across frames", (alm == 1U) && (almn2 > almn));
            }
        }
        alm_ctl_write(1U, SCOPE_ALM_MARGIN_DEF, 1);      /* ALM_CTL.clr */
        hsend("STAT");
        {
            u32 alm = 1U, almn = 1U;

            (void)hfield(" alm=", &alm);
            (void)hfield(" almn=", &almn);
            bad += hcheck("ALM_CTL.clr clears alm/almn", (alm == 0U) && (almn == 0U));
            /* ★ v3.11（J1）：判据从"g_mm[20] 这个影子"改成"软件影子 g_alm_ctl" ——
             * idx20 现在是 RV_DP_ID（只读魔术），固件不再往它写。判据的**目的**
             * 没变：ALM_CTL 的配置字确实被记下来了。 */
            bad += hcheck("ALM_CTL config word kept in the software shadow",
                          g_alm_ctl == (ALM_CTL_EN
                              | (SCOPE_ALM_MARGIN_DEF << ALM_CTL_MARGIN_SHIFT)));
        }
        alm_ctl_write(0U, SCOPE_ALM_MARGIN_DEF, 0);      /* en=0 */
        host_fifo_fill(1024U);
        hsend("CAP");
        hsend("STAT");
        {
            u32 alm = 1U, almn = 1U;

            (void)hfield(" alm=", &alm);
            (void)hfield(" almn=", &almn);
            bad += hcheck("ALM_CTL.en=0 keeps alm/almn 0", (alm == 0U) && (almn == 0U));
        }
        alm_ctl_write(1U, SCOPE_ALM_MARGIN_DEF, 1);      /* 恢复缺省 */

        /* ---- (4) LVL 的 v2 位置参数：margin / en ---- */
        hsend("LVL 2557 100 0");
        bad += hcheck("LVL margin/en args",
                      (strstr(g_out, "# OK LVL 2557 margin=100 en=0") != NULL)
                      && (g_alm_ctl == (100U << ALM_CTL_MARGIN_SHIFT)));
        hsend("LVL 2557 64 1");
        bad += hcheck("LVL re-enable",
                      (strstr(g_out, "margin=64 en=1") != NULL)
                      && ((g_alm_ctl & ALM_CTL_EN) != 0U));
        hsend("LVL 2557 5000");
        bad += hcheck("LVL margin range err", g_last_rc == (u32)ERR_BAD_ARG);
        hsend("LVL");
        bad += hcheck("LVL arity err", g_last_rc == (u32)ERR_ARITY);
        hsend("LVL 2048");

        /* ---- (5) pst：捕获期间 ovf 置位 ⇒ +1（粘滞）---- */
        {
            u32 p0 = g_pst, p1 = 0U;

            g_mm[IDX_ADC_ST] |= ADC_ST_OVF;
            host_fifo_fill(1024U);
            g_mm[IDX_ADC_ST] |= ADC_ST_OVF;
            hsend("CAP");
            hsend("STAT");
            (void)hfield(" pst=", &p1);
            bad += hcheck("pst counts ovf frames", p1 == (p0 + 1U));
        }

        /* ---- (6) MEAS：已知样本的 min/max/vpp/mean ---- */
        hsend("NS 1024");
        host_fifo_fill(0U);
        for (i = 0; i < 512; i++) { host_fifo_push(100U); }
        for (i = 0; i < 512; i++) { host_fifo_push(900U); }
        hsend("MEAS");
        bad += hcheck("MEAS numbers",
                      strstr(g_out, "# MEAS min=100 max=900 vpp=800 mean=500 cnt=1024 frames=1") != NULL);
        bad += hcheck("MEAS keeps the numbers in the software shadows",
                      (g_meas_min == 100U) && (g_meas_max == 900U)
                      && (g_meas_mean == 500U) && (g_meas_cnt == 1024U));
        /* ★ v3.11（J1）：MEAS 的"影子写 idx16..19"那条判据**删掉**了，因为它钉的
         * 恰好是必须删掉的行为（那四个号现在是 RV_DP_ADDR/DATA/ST/CTL，写 idx16 是
         * 一次记录区读、写 idx19 会改 DP 的 done）。改成反向判据：MEAS 之后
         * idx16..20 一个都不许被写坏 —— 尤其 idx19 的 DP done 位必须还是 0。 */
        bad += hcheck("MEAS no longer pokes idx16..19 (DP port untouched)",
                      (mmio_rd(IDX_RV_DP_ADDR) == 0U)
                      && ((mmio_rd(IDX_RV_DP_CTL) & RV_DP_ST_DONE) == 0U));
        bad += hcheck("MEAS rc 0", g_last_rc == 0U);

        /* ---- (6a) v2.6（W2）：MEAS 尾部追加的 f= / fz= / snr= ----
         * 上面那帧 100/900 的台阶只有**一个**上升过零、谱峰落在 DC 主瓣
         * （k* < 3）⇒ 两个估计器都必须老实报 none，一个数都不许瞎给。 */
        bad += hcheck("MEAS f=none fz=none snr=none on a 1-edge step",
                      (strstr(g_out, " f=none ") != NULL)
                      && (strstr(g_out, " fz=none ") != NULL)
                      && (strstr(g_out, " snr=none") != NULL));

        /* 一帧 16 周期的确定性正弦（bin 16 @ N=1024 ⇒ 16×fs/1024 = 1808.44 Hz）：
         * 频域（插值谱峰）与时域（过零回归）**各自**都必须落在真值 ±0.1%。
         * 为什么两条腿都要判：它们是完全独立的算法（频域/时域），只判一条的话
         * "两个估计器接错线"（比如 fz 接了 FFT）看不出来。 */
        {
            const double pi = 3.14159265358979323846;
            u32 f_m = 0U, fz_m = 0U, snr_m = 0U;
            double true_m = (16.0 * (double)frame_fs_hz()) / 1024.0;

            host_fifo_fill(0U);
            for (i = 0; i < 1024; i++) {
                double s = 1000.0 * sin((2.0 * pi * 16.0 * (double)i) / 1024.0);

                host_fifo_push((u32)(2048 + (int)s));
            }
            hsend("MEAS");
            bad += hcheck("MEAS f=/fz=/snr= present on a 16-cycle sine",
                          (hfield(" f=", &f_m) == 0) && (hfield(" fz=", &fz_m) == 0)
                          && (hfield(" snr=", &snr_m) == 0));
            bad += hcheck("MEAS f= (FFT peak) within 0.1% of 16*fs/N",
                          (f_m > true_m * 0.999) && (f_m < true_m * 1.001));
            bad += hcheck("MEAS fz= (zero-cross LS) within 0.1% of 16*fs/N",
                          (fz_m > true_m * 0.999) && (fz_m < true_m * 1.001));
            bad += hcheck("MEAS snr= > 400 permille on a pure sine", snr_m > 400U);
            /* 既有字段一个都没动：6 个老字段的顺序不变，3 个新字段只在它们之后 */
            {
                const char *pmin  = strstr(g_out, "# MEAS min=");
                const char *pmax  = strstr(g_out, " max=");
                const char *pvpp  = strstr(g_out, " vpp=");
                const char *pmean = strstr(g_out, " mean=");
                const char *pcnt  = strstr(g_out, " cnt=");
                const char *pfrm  = strstr(g_out, " frames=1 ");
                const char *pf    = strstr(g_out, " f=");
                const char *pfz   = strstr(g_out, " fz=");
                const char *psnr  = strstr(g_out, " snr=");

                bad += hcheck("MEAS legacy 6 fields keep order, f/fz/snr appended after",
                              (pmin != NULL) && (pmax != NULL) && (pvpp != NULL)
                              && (pmean != NULL) && (pcnt != NULL) && (pfrm != NULL)
                              && (pmin < pmax) && (pmax < pvpp) && (pvpp < pmean)
                              && (pmean < pcnt) && (pcnt < pfrm) && (pfrm < pf)
                              && (pf < pfz) && (pfz < psnr));
            }
        }

        host_fifo_fill(0U);                       /* 空 FIFO ⇒ 503 */
        hsend("MEAS");
        bad += hcheck("MEAS fifo_timeout",
                      (g_last_rc == (u32)ERR_TIMEOUT)
                      && (strstr(g_out, "# ERR 503 fifo_timeout") != NULL));

        g_mm[IDX_SYS_ID] = 0U;                    /* 寄存器读不到 ⇒ 500 */
        hsend("MEAS");
        bad += hcheck("MEAS hw_fail on bad magic",
                      (g_last_rc == (u32)ERR_HW)
                      && (strstr(g_out, "# ERR 500 hw_fail") != NULL));
        g_mm[IDX_SYS_ID] = SCOPE_RTL_MAGIC;
        g_mm[IDX_ADC_CNT] = SCOPE_CNT_INVALID;
        hsend("MEAS");
        bad += hcheck("MEAS hw_fail on dead cnt", g_last_rc == (u32)ERR_HW);
        g_mm[IDX_ADC_CNT] = 0U;

        /* ---- (6b) v2.4：取测量帧前必须排空 FIFO 里已攒着的**陈旧样本** ----
         * 真板三次实证：改完配置后第一次 MEAS/CAP/PRE 拿到的是**改之前**那一帧
         * （FIFO 写满就停写，没人取数就一直躺着旧 1024 点）。假模型照抄这个场景：
         *   1) 先灌 1024 个"旧配置"样本（全 100）；
         *   2) 再把"改配置之后采样器会出的波形"设成全 900；
         *   3) MEAS 必须报 900 —— 不排空的话这里一定是 100。
         * 顺带钉住三条口径：排空只写 ADC_CTL.POP（不动 en/blk/clr_ovf）、
         * 不用 GCTL.RESET（sample_cnt 不被清 0）、st0 在排空之前读（pst 照数）。 */
        {
            u32 p0 = g_pst, pst = 0U, pops0, cnt0;

            host_fifo_fill(0U);
            host_fifo_preload_stale(1024U, 100U);    /* 旧帧：全 100 */
            host_src_fill(900U, 1024U);              /* 改配置之后：全 900 */
            g_mm[IDX_ADC_ST] |= ADC_ST_OVF;          /* 上一帧之后攒下的溢出 */
            cnt0  = g_mm[IDX_ADC_CNT];
            pops0 = g_host_pops;
            hsend("MEAS");
            bad += hcheck("stale frame flushed before MEAS (900, not 100)",
                          (g_last_rc == 0U)
                          && (strstr(g_out, "# MEAS min=900 max=900 vpp=0 mean=900 cnt=1024")
                              != NULL));
            bad += hcheck("stale flush = 1024 pops + 1024 fresh drained",
                          (g_host_pops - pops0) == 2048U);
            bad += hcheck("stale flush leaves ADC_CTL a pure POP (no clr_ovf/en/blk)",
                          ((g_mm[IDX_ADC_CTL]
                            & (ADC_CTL_EN | ADC_CTL_CLR_OVF | ADC_CTL_BLK(1))) == 0U)
                          && ((g_mm[IDX_ADC_CTL] & ADC_CTL_POP) != 0U));
            bad += hcheck("stale flush keeps sample_cnt (no GCTL.RESET)",
                          (g_mm[IDX_ADC_CNT] == (cnt0 + 1024U))
                          && (g_mm[IDX_ADC_CNT] != 0U));
            hsend("STAT");
            (void)hfield(" pst=", &pst);
            bad += hcheck("st0 before flush: pst counts the pre-flush ovf",
                          pst == (p0 + 1U));
            g_mm[IDX_ADC_ST] &= ~ADC_ST_OVF;
        }

        /* ---- (6c) 排空的上限：level 恒 1 时必须**有界**退出（不许挂死） ----
         * 坏位流/仿真模型让 ADC_ST.level 永远为 1。假模型把 level 位钉死，直接
         * 数 POP 写次数：必须正好等于 SCOPE_STALE_GUARD（= 2 × 1024），然后收工，
         * 剩下的交给 fifo_drain —— 结果确定（idx35 停在最后一个样本 100）。 */
        {
            u32 pops0 = g_host_pops;

            host_fifo_fill(0U);
            host_fifo_preload_stale(1024U, 100U);
            g_host_lvl_stuck = 1U;
            fifo_flush_stale();                      /* 直接测这个函数 */
            bad += hcheck("stale flush bounded at SCOPE_STALE_GUARD pops",
                          (g_host_pops - pops0) == SCOPE_STALE_GUARD);
            hsend("MEAS");                           /* 必须**返回**、且结果确定 */
            bad += hcheck("stuck level: MEAS still returns a deterministic frame",
                          (g_last_rc == 0U)
                          && (strstr(g_out, "# MEAS min=100 max=100 vpp=0 mean=100 cnt=1024")
                              != NULL));
            g_host_lvl_stuck = 0U;
            host_fifo_fill(0U);                      /* 还原：空 FIFO / 清 arm */
        }

        /* ---- (7) FFT：已知 bin 的正弦（bin 64 @ N=1024）---- */
        {
            const double pi = 3.14159265358979323846;
            u32 bn = 0U, fn = 0U, mg = 0U, fsv = 0U;
            double true_hz;

            host_fifo_fill(0U);
            /* ★ v3.4（W3）：灌 **2048** 点 —— `FFT` 现在一次 frame_grab(2n) 取两帧，
             * 假模型的续帧也按 2048 分块回放；只灌 1024 点的话 fp= 必然 n/a（短帧）。 */
            for (i = 0; i < 2048; i++) {
                double s = 1000.0 * sin((2.0 * pi * 64.0 * (double)i) / 1024.0);

                host_fifo_push((u32)(2048 + (int)s));
            }
            hsend("FFT 1024");
            bad += hcheck("FFT reply shape", strstr(g_out, "# FFT n=1024 ") != NULL);
            (void)hfield(" bin=", &bn);
            (void)hfield(" f=", &fn);
            (void)hfield(" mag=", &mg);
            (void)hfield(" fs=", &fsv);
            true_hz = (64.0 * (double)fsv) / 1024.0;
            bad += hcheck("FFT peak bin 64 on 64-bin sine", bn == 64U);
            /* ★ v2.6（W2）：`f=` 从 ceil(bin×fs/N) 改成**插值后的**频率（四舍五入
             * 到 1 Hz）。为什么改判据而不是保持旧值：bin 对齐时两者恰好相等
             * （7233.75 → 7234），旧判据在这里看不出区别；真正的差别在**非整数
             * bin**的波形（下一条判据）。旧口径的量化误差是 ±1 bin = 113.7 Hz，
             * 新的实测误差 ≤0.018 bin（estim.h §1），这就是 W2 要的东西。 */
            bad += hcheck("FFT f = interpolated 64*fs/N (within 0.1%)",
                          (fn > true_hz * 0.999) && (fn < true_hz * 1.001));
            /* Hann 窗 + A=1000 码 ⇒ |X[64]| ≈ A·N/4 = 256,000（同一刻度） */
            bad += hcheck("FFT mag scale (A*N/4)", (mg > 150000U) && (mg < 350000U));
            bad += hcheck("FFT timing unmeasured on host", g_fft_us == 0U);

            /* ---- v2.6（W2）①：snr= / fp= 两个追加字段（bin 对齐的确定性正弦）----
             * bin 64 是**整数** bin：相位差法要求的两帧在这里是"整数个周期"，
             * 假模型的续帧回放（host_src_replay）与真板"相邻两帧"等价 ⇒ fp 必须
             * 给出同一个频率。snr = P[k*]/(ΣP−P[k*])（‰），纯正弦必须是几千。 */
            {
                u32 fp = 0U, sn = 0U;

                (void)hfield(" snr=", &sn);
                (void)hfield(" fp=", &fp);
                bad += hcheck("FFT snr= permille present and high on a pure sine",
                              (sn > 400U) && (sn <= 999999U));
                bad += hcheck("FFT fp= = f= on an integer-bin sine (two-frame phase)",
                              (fp > true_hz * 0.999) && (fp < true_hz * 1.001));
            }

            /* ---- v2.6（W2）② + v3.4（W3）：**亚 bin** 精度 + 双帧**相邻** ----
             * 44.25 bin（= 5001.46 Hz @fs=115740）不是整数 bin：旧的
             * f = ceil(44×fs/N) = 4974（差 27.5 Hz = 0.55%），新的插值必须落在
             * 真值 ±0.1% 内。判据同时钉住"旧值确实不合格"，防止有人把插值退回
             * 取整：old_ceil 与真值差 > 0.3%，所以 0.1% 的窗口只可能由插值满足。
             * ★ v3.4：灌 **2048** 点 = 两帧。`fp=` 现在由真的相邻的两帧算，
             *   同样必须 <0.1%。修前 host 上第二帧是**同一帧重放** ⇒ 相位差恒 0
             *   ⇒ fp 偏 0.25 bin（≈28 Hz = 0.56%）；真板则因为两次取帧之间夹着
             *   rvz 校验（≈186 样本）实测 fp=1053（偏 5.3%）。下面两条判据分别
             *   钉住"修后合格"和"修前的那种行为一定不合格"（证明判据是承重的）。 */
            host_fifo_fill(0U);
            for (i = 0; i < 2048; i++) {
                double s = 1000.0 * sin((2.0 * pi * 44.25 * (double)i) / 1024.0);

                host_fifo_push((u32)(2048 + (int)s));
            }
            hsend("FFT 1024");
            {
                u32 bn2 = 0U, f2 = 0U, fsv2 = 0U, old_ceil, fp2 = 0U, old_fp = 0U;
                double true2;
                int old_ok;

                (void)hfield(" bin=", &bn2);
                (void)hfield(" f=", &f2);
                (void)hfield(" fs=", &fsv2);
                (void)hfield(" fp=", &fp2);
                true2   = (44.25 * (double)fsv2) / 1024.0;
                old_ceil = (u32)((((u64)bn2 * (u64)fsv2) + 1023ULL) / 1024ULL);
                bad += hcheck("FFT sub-bin f within 0.1% on a 44.25-bin sine",
                              (f2 > true2 * 0.999) && (f2 < true2 * 1.001));
                bad += hcheck("FFT old ceil(bin*fs/N) would fail the 0.1% window",
                              ((double)old_ceil > true2 * 1.003)
                              || ((double)old_ceil < true2 * 0.997));
                bad += hcheck("FFT bin= still argmax 44 on a 44.25-bin sine", bn2 == 44U);
                /* ★ v3.4（W3）核心判据：两帧相邻 ⇒ fp 与真值 <0.1%。 */
                bad += hcheck("FFT fp= within 0.1% on a 44.25-bin sine (frames adjacent)",
                              (fp2 > true2 * 0.999) && (fp2 < true2 * 1.001));
                /* fp 与 f 同量级（任务书口径 ±0.5%）：两条腿互相独立复核。 */
                bad += hcheck("FFT fp= agrees with f= within 0.5%",
                              (f2 != 0U)
                              && (fp2 > ((double)f2 * 0.995))
                              && (fp2 < ((double)f2 * 1.005)));
                /* 反向判据：把**同一帧**喂给相位差法（= 修前 host 上的第二帧）
                 * 一定落在 0.1% 之外 —— 否则上面那条判据其实没在测"相邻"。 */
                old_ok = (est_phase_freq(g_samp, g_samp, 1024U, frame_fs_hz(), &old_fp) == 0);
                bad += hcheck("FFT fp= fix is load-bearing (same-frame pair misses 0.1%)",
                              (old_ok != 0)
                              && (((double)old_fp < true2 * 0.999)
                                  || ((double)old_fp > true2 * 1.001)));
            }

            /* ---- v2.6（W2）③：`f=none` 路径（平线：估计器返回 1）----
             * 一帧恒 2048（去中点后全 0）：没有主频 ⇒ f=none、snr=none、fp=n/a，
             * 而且**整行仍然可解析**（bin/mag/dc/thd 照旧是数字）。 */
            host_fifo_fill(0U);
            for (i = 0; i < 1024; i++) { host_fifo_push(2048U); }
            hsend("FFT 1024");
            bad += hcheck("FFT f=none snr=none fp=n/a on a flat frame",
                          (strstr(g_out, " f=none ") != NULL)
                          && (strstr(g_out, " snr=none ") != NULL)
                          && (strstr(g_out, " fp=n/a") != NULL));
            {
                u32 bn3 = 1U, mg3 = 1U, dc3 = 1U, thd3 = 1U;

                bad += hcheck("FFT f=none line still parses bin/mag/dc/thd",
                              (hfield(" bin=", &bn3) == 0) && (hfield(" mag=", &mg3) == 0)
                              && (hfield(" dc=", &dc3) == 0) && (hfield(" thd=", &thd3) == 0)
                              && (mg3 == 0U) && (dc3 == 0U) && (thd3 == 0U));
            }

            /* 128 点（档案对齐档位）：bin 8 @ N=128 与 bin 64 @ N=1024 同频，
             * 顺带验证"128 档确实走同一张旋转因子表"（索引 = j×1024/len）。 */
            host_fifo_fill(0U);
            for (i = 0; i < 128; i++) {
                double s = 1000.0 * sin((2.0 * pi * 8.0 * (double)i) / 128.0);

                host_fifo_push((u32)(2048 + (int)s));
            }
            hsend("FFT 128");
            bad += hcheck("FFT reply n=128", strstr(g_out, "# FFT n=128 ") != NULL);
            (void)hfield(" bin=", &bn);
            bad += hcheck("FFT 128-point peak bin 8", bn == 8U);

            /* 缺省 N = 当前 ns 向上取到允许集 */
            host_fifo_fill(1024U);
            hsend("NS 128");
            hsend("FFT");
            bad += hcheck("FFT default N=128 (ns=128)", strstr(g_out, "# FFT n=128 ") != NULL);
            host_fifo_fill(1024U);
            hsend("NS 512");
            hsend("FFT");
            bad += hcheck("FFT default N=512 (ns=512)", strstr(g_out, "# FFT n=512 ") != NULL);
            host_fifo_fill(1024U);
            hsend("NS 256");
            hsend("FFT");
            bad += hcheck("FFT default N=256 (ns=256)", strstr(g_out, "# FFT n=256 ") != NULL);
            hsend("NS 1024");
            hsend("FFT 300");
            bad += hcheck("FFT bad N -> 400", g_last_rc == (u32)ERR_BAD_ARG);
            host_fifo_fill(0U);
            hsend("FFT 1024");
            bad += hcheck("FFT fifo_timeout", g_last_rc == (u32)ERR_TIMEOUT);
        }

        /* ---- (8) FFT 满量程方波：int32 不溢出（X[0] 必须精确 == Σp）---- */
        {
            u64 expect_dc = 0ULL;
            u32 bn = 0U, dc = 0U;

            host_fifo_fill(0U);
            for (i = 0; i < 1024; i++) { host_fifo_push(((i & 1) != 0) ? 4095U : 0U); }
            hsend("FFT 1024");
            (void)hfield(" bin=", &bn);
            bad += hcheck("FFT full-scale square peak at bin 512", bn == 512U);
            /* v2.6（W2）：峰在 Nyquist（k* = N/2）⇒ n − 2k* = 0 < 8，相位差法
             * 的适用条件 ③ 不成立（正/负频镜像在同一个主瓣里）⇒ 必须打 fp=n/a，
             * 而不是硬算一个被拉偏的频率。f= 本身仍然有效（400 kHz 档靠它）。 */
            bad += hcheck("FFT fp=n/a at the Nyquist peak (n-2k* < 8)",
                          strstr(g_out, " fp=n/a") != NULL);
            bad += hcheck("FFT f= still reported at the Nyquist peak",
                          strstr(g_out, " f=none") == NULL);

            host_fifo_fill(0U);
            for (i = 0; i < 1024; i++) { host_fifo_push(4095U); }   /* 满量程直流 */
            hsend("FFT 1024");
            (void)hfield(" dc=", &dc);
            for (i = 0; i < 1024; i++) {
                s32 w = fft_hann_q15((u32)i, 1024U);

                expect_dc += (u64)((s32)(((s64)2047 * (s64)w) >> 15));
            }
            bad += hcheck("FFT full-scale dc exact (no int32 wrap)",
                          ((u64)dc == expect_dc) && (expect_dc < 0x80000000ULL));
        }

        /* ---- (8b) v2.6（W2）：fft_cos_q15() 的真缺陷修复 ----
         * 旧代码两处错（见 fft_cos_q15 的注释）：
         *   ① idx > 512 时返回 **−**cos(2π−θ)，符号反了 ⇒ 窗的后半段成了
         *      "整流余弦"（在 N/2 处掉 0、末尾涨回 1），不是 Hann；
         *   ② idx == 512 读表外一个 s16（表只有 512 项）：MSVC 的 host 构建里那里
         *      恰好是 FFT_TW_SIN[0] = 0 ⇒ w(N/2) = 16383（错一半；ARM 的段布局不同，
         *      值取决于链接顺序 —— 越界读本来就是 UB）。
         * 判据钉**几何性质**而不是某个幅度值，这样它描述的是"这是个 Hann"：
         *   · 端点 w(0) = 0、中点 w(N/2) = 32767（旧值 16383，差 2 倍）；
         *   · 对称 w(640) == w(384)（旧值 4798 vs 27968 —— 完全不相等）；
         *   · 从两端到中点单调不减（旧窗在 N/2 处是个坑）。
         * ★ 这三个数就是"修复前后的窗值"：idx=640 是 4798 → 27968，
         *   idx=512 是 16383（越界读到的 0）→ 32767。 */
        bad += hcheck("Hann window is a real Hann (cos symmetry fix)",
                      (fft_hann_q15(0U, 1024U) == 0)
                      && (fft_hann_q15(512U, 1024U) == 32767)
                      && (fft_hann_q15(640U, 1024U) == 27968)
                      && (fft_hann_q15(640U, 1024U) == fft_hann_q15(384U, 1024U))
                      && (fft_hann_q15(640U, 1024U) > fft_hann_q15(512U, 1024U) / 2)
                      && (fft_hann_q15(512U, 1024U) > fft_hann_q15(640U, 1024U))
                      && (fft_hann_q15(640U, 1024U) > fft_hann_q15(768U, 1024U))
                      && (fft_hann_q15(768U, 1024U) > fft_hann_q15(896U, 1024U))
                      && (fft_hann_q15(896U, 1024U) > fft_hann_q15(1023U, 1024U)));

        /* ---- (9) BODE（v2.1）：频点表几何 / 成功回包形状 / 501 / 503 / 400 ----
         * 每点消费 2 帧 × 128 点 = 256 个样本；4 点正好 1024 = 假 FIFO 深度，
         * 所以成功的 BODE 用 4 点来测（12 点的"点数/列表"由 bode_freq_list 直测）。 */
        {
            u16 fl[SCOPE_BODE_PTS_MAX];
            u32 n2, k2, geom_ok = 1U;

            /* 默认 12 点 = 档案 _t6csv/bode.csv 的 12 个频点（逐字） */
            bode_freq_list(SCOPE_BODE_PTS_DEF, fl);
            bad += hcheck("BODE default 12 = archive list", (fl[0] == 100U)
                          && (fl[1] == 162U) && (fl[2] == 262U) && (fl[3] == 424U)
                          && (fl[4] == 686U) && (fl[5] == 1110U) && (fl[6] == 1797U)
                          && (fl[7] == 2908U) && (fl[8] == 4707U) && (fl[9] == 7618U)
                          && (fl[10] == 12328U) && (fl[11] == 19953U));

            /* 4..256：点数、首末点、严格递增、相邻比。
             * ★ 下界分段（每一段都是"等比本身"决定的，不是噪声）：
             *   n ≤ 16      → 6/5（1.2，老档位一个字都没松）；
             *   17 ≤ n ≤ 32 → 11/10（r_32 ≈ 1.1866 < 1.2，100 → 119 → 141 …）；
             *   33 ≤ n ≤ 128 → 102/100（r_128 ≈ 1.0426，100 → 104 → 108 → 113 …；
             *                 小频点上 u16 舍入还会再吃掉最多 ~0.5/f，实测最小
             *                 相邻比 1.0328（n=126），所以留到 1.02 仍有余量）；
             *   n > 128     → 101/100（r_256 = 10^(2.3/255) ≈ 1.0210，100 → 102 → 104 …；
             *                 实测最小相邻比 1.0118（n=219 的最后一步：19720 → 19953，
             *                 末点钉死造成的），下界 1.01 仍有余量 0.18%）。
             * 上界 6× 对所有档位都成立（实测最大 5.85，出现在 n=4 首步）。 */
            for (n2 = SCOPE_BODE_PTS_MIN; n2 <= SCOPE_BODE_PTS_MAX; n2++) {
                bode_freq_list(n2, fl);
                if ((fl[0] != SCOPE_BODE_F_LO)
                    || (fl[n2 - 1U] != SCOPE_BODE_F_HI)) { geom_ok = 0U; }
                for (k2 = 0U; (k2 + 1U) < n2; k2++) {
                    if (fl[k2 + 1U] <= fl[k2]) { geom_ok = 0U; }
                    if (n2 <= 16U) {
                        if (fl[k2 + 1U] < ((u32)fl[k2] * 6U / 5U)) { geom_ok = 0U; }
                    } else if (n2 <= 32U) {
                        if (fl[k2 + 1U] < ((u32)fl[k2] * 11U / 10U)) { geom_ok = 0U; }
                    } else if (n2 <= 128U) {
                        if (fl[k2 + 1U] < ((u32)fl[k2] * 102U / 100U)) { geom_ok = 0U; }
                    } else if (fl[k2 + 1U] < ((u32)fl[k2] * 101U / 100U)) { geom_ok = 0U; }
                    if (fl[k2 + 1U] > ((u32)fl[k2] * 6U)) { geom_ok = 0U; }
                }
                if ((n2 == SCOPE_BODE_PTS_DEF) && (fl[10] != 12328U)) { geom_ok = 0U; }
            }
            bad += hcheck("BODE 4..256 geometric, 100..19953, monotone", geom_ok);
            bad += hcheck("BODE settle >=5 periods, 10 ms floor",
                          (bode_settle_ms(100U) == 50U)     /* 5 个周期 = 50 ms */
                          && (bode_settle_ms(19953U) == SCOPE_BODE_SETTLE_MINMS)
                          && (bode_settle_ms(1000U) == SCOPE_BODE_SETTLE_MINMS));

            /* v2.1：`a=` 的测量帧长度 = max(NS,128)（见 bode_win_len 注释） */
            hsend("NS 128");
            bad += hcheck("BODE vpp window = NS when NS=128", bode_win_len() == 128U);
            hsend("NS 1024");
            bad += hcheck("BODE vpp window = NS=1024 (0.88 period @100Hz)",
                          bode_win_len() == 1024U);
            hsend("NS 16");
            bad += hcheck("BODE vpp window floors at 128", bode_win_len() == 128U);
            hsend("NS 128");                     /* 后续 BODE 测试用 128 点帧 */
            bad += hcheck("BODE vpp window back to 128", bode_win_len() == 128U);

            /* 参数错误：3 / 257 / 非数字 / 多参数（257 = 新上限 256 的越界） */
            hsend("BODE 3");
            bad += hcheck("BODE 3 points -> 400", (g_last_rc == (u32)ERR_BAD_ARG)
                          && (strstr(g_out, "# ERR 400 bad_arg (BODE points=4..256)") != NULL));
            /* ★ J2 判据②：越界探针跟着上限走 —— 以前是 `BODE 33`（32 点上限），
             *   上一轮挪到 129（128 点上限），这一轮挪到 **257**。拿合法点数当越界
             *   会真的去扫一遍（host 上白跑、真板上白等 ~17 s），所以必须同步。 */
            hsend("BODE 257");
            bad += hcheck("BODE 257 points -> 400 (range is 4..256)",
                          g_last_rc == (u32)ERR_BAD_ARG);
            hsend("BODE abc");
            bad += hcheck("BODE non-numeric -> 400", g_last_rc == (u32)ERR_BAD_ARG);
            hsend("BODE 8 9");
            bad += hcheck("BODE extra arg -> 400", g_last_rc == (u32)ERR_BAD_ARG);

            /* ---- `a=` = 测量帧的**时域峰峰值**（max−min）----
             * 造一帧已知方波：周期 100 点、低 100 / 高 900（每 128 点窗口都同时含
             * 两个电平）⇒ 每点 vpp 必然 = 800。4 点 ×（丢 1 帧 + 测 1 帧）× 128 点
             * = 1024，正好是假 FIFO 深度。 */
            hsend("NS 128");
            host_fifo_fill(0U);
            for (i = 0; i < 1024; i++) {
                host_fifo_push((u32)(((i % 100) < 50) ? 100U : 900U));
            }
            hsend("BODE 4");
            bad += hcheck("BODE 4 ok", g_last_rc == 0U);
            bad += hcheck("BODE line1 n + f list",
                          (strstr(g_out, "# BODE n=4 f=100,584,3413,19953 ") != NULL)
                          && (strstr(g_out, " a=") != NULL));
            bad += hcheck("BODE a= is time-domain vpp (max-min)",
                          strstr(g_out, " a=800,800,800,800") != NULL);
            bad += hcheck("BODE line2 re/im",
                          (strstr(g_out, "# BODE re=") != NULL)
                          && (strstr(g_out, " im=") != NULL));
            bad += hcheck("BODE line3 done",
                          (strstr(g_out, "# BODE done=") != NULL)
                          && (strstr(g_out, "done=0") != NULL || strstr(g_out, "done=1") != NULL));
            bad += hcheck("BODE restores DAC after sweep",
                          (g_mm[IDX_REC_DDS] == 0U)
                          && ((g_mm[IDX_AWG_CFG] & AWG_CFG_EN) == 0U));
            /* 三行必须按顺序出现（PC 侧成组解析） */
            {
                char *p1 = strstr(g_out, "# BODE n=");
                char *p2 = strstr(g_out, "# BODE re=");
                char *p3 = strstr(g_out, "# BODE done=");

                bad += hcheck("BODE three lines in order",
                              (p1 != NULL) && (p2 != NULL) && (p3 != NULL)
                              && (p1 < p2) && (p2 < p3));
            }

            /* 平线帧 ⇒ vpp=0 ⇒ a=0 且 done=0（a=0 仍照打，不除零） */
            host_fifo_fill(0U);
            for (i = 0; i < 1024; i++) { host_fifo_push(2048U); }
            hsend("BODE 4");
            bad += hcheck("BODE a=0 and done=0 on flat frame",
                          (g_last_rc == 0U)
                          && (strstr(g_out, " a=0,0,0,0") != NULL)
                          && (strstr(g_out, "# BODE done=0") != NULL));

            /* 帧不够 ⇒ 503，且 DAC 已交还 */
            host_fifo_fill(64U);
            hsend("BODE 4");
            bad += hcheck("BODE fifo_timeout -> 503",
                          (g_last_rc == (u32)ERR_TIMEOUT)
                          && (strstr(g_out, "# ERR 503 fifo_timeout") != NULL));
            bad += hcheck("BODE timeout restores DAC",
                          (g_mm[IDX_REC_DDS] == 0U)
                          && ((g_mm[IDX_AWG_CFG] & AWG_CFG_EN) == 0U));

            /* v1 位流：idx22 没译码（idx58 高字节恒 0xFF）⇒ 501 not_impl */
            g_host_awg_present = 0U;
            g_mm[IDX_ADC_PAIR] = 0x00FF0000UL;
            host_fifo_fill(1024U);
            hsend("BODE 4");
            bad += hcheck("BODE 501 when bitstream has no AWG",
                          (g_last_rc == (u32)ERR_NOT_IMPL)
                          && (strstr(g_out, "# ERR 501 not_impl (AWG_CFG idx22 not decoded") != NULL));
            bad += hcheck("BODE 501 restores DAC",
                          (g_mm[IDX_REC_DDS] == 0U)
                          && ((g_mm[IDX_AWG_CFG] & AWG_CFG_EN) == 0U));
            g_host_awg_present = 1U;
            g_mm[IDX_ADC_PAIR] = 0U;

            /* ---- v2.5：AWG 探针的判据（真板那次"看状态才 501"的回归钉）----
             * 假模型现在按真板语义建模：idx58 的高字节 = dac_d，**只在一次转换
             * 那一拍**才从 AWG_CFG 锁存，`awg_off` 之后还留着上一次的值。旧探针
             * 的两条腿（写 idx22 立刻读 / 拿残留值当期望值）在这个模型下必然翻车。
             * 五条分别钉：语义、残留值也能过、无读回时靠"等转换"兜底、两条都
             * 不成立时老实 501、探针不碰 GCTL。 */
            hsend("NS 128");
            host_fifo_fill(0U);
            g_mm[IDX_ADC_PAIR] = 0x00001234UL;   /* 引脚字节先摆一个无关值 0x12 */
            hsend("AWG 1000 0 77");              /* amp=0 off=77 ⇒ DDS 码恒 0x4D */
            bad += hcheck("AWG_CFG write does not move idx58 (dac_d latches on a conversion)",
                          ((g_mm[IDX_ADC_PAIR] >> 8) & 0xFFU) == 0x12U);
            bad += hcheck("idx22 readback returns the written word",
                          mmio_rd(IDX_AWG_CFG) == g_mm[IDX_AWG_CFG]);
            host_fifo_push(0U);                  /* 一次"转换"= dac_d 锁存一拍 */
            bad += hcheck("idx58 follows AWG_CFG on the next conversion",
                          ((g_mm[IDX_ADC_PAIR] >> 8) & 0xFFU) == 0x4DU);

            /* 最像真板那次 501 的状态：引脚字节残留 = 上一条探针留下的 0x4D，
             * 而且采样器"不转"（一次转换都没等到）⇒ 引脚字节冻住。
             * 只有"读 idx22 自己写进去的字"这一条腿能过。 */
            host_fifo_fill(0U);
            for (i = 0; i < 1024; i++) { host_fifo_push(2048U); }
            g_mm[IDX_ADC_PAIR] = 0x004D0000UL;   /* 残留 0x4D：旧探针 v0/v1 都是它 */
            g_host_conv_stall  = 1U;             /* 采样器不转：引脚字节冻住 */
            hsend("BODE 4");
            bad += hcheck("BODE probe passes via idx22 readback with a frozen 0x4D pin byte",
                          g_last_rc == 0U);

            /* 老位流：idx22 写被译码、但没有读回 ⇒ 只能靠引脚字节，而且必须
             * **先等到一次真实转换**；残留值是 0xBF（BODE 扫完留下的那种）。 */
            g_host_conv_stall = 0U;
            g_host_awg_rb     = 0U;
            host_fifo_fill(0U);
            for (i = 0; i < 1024; i++) { host_fifo_push(2048U); }
            g_mm[IDX_ADC_PAIR] = 0x00BF0000UL;
            hsend("BODE 4");
            bad += hcheck("BODE probe falls back to the pin byte after a real conversion wait",
                          g_last_rc == 0U);

            /* 两条腿都不成立：没有读回 + 采样器不转 + 引脚字节是 v1 的 0xFF
             * ⇒ 必须老实 501，而且不许顺手改 GCTL。 */
            g_host_conv_stall  = 1U;
            g_mm[IDX_ADC_PAIR] = 0x00FF0000UL;
            g_mm[IDX_GCTL]     = 0U;
            hsend("BODE 4");
            bad += hcheck("BODE 501 when only the pin byte exists and it is frozen",
                          (g_last_rc == (u32)ERR_NOT_IMPL)
                          && (strstr(g_out, "# ERR 501 not_impl") != NULL));
            bad += hcheck("AWG probe leaves GCTL alone", g_mm[IDX_GCTL] == 0U);
            g_host_awg_rb      = 1U;
            g_host_conv_stall  = 0U;
            g_mm[IDX_ADC_PAIR] = 0U;

            /* 寄存器读不到 ⇒ 500（与 MEAS/FFT 同序） */
            g_mm[IDX_SYS_ID] = 0U;
            hsend("BODE 4");
            bad += hcheck("BODE hw_fail on bad magic",
                          (g_last_rc == (u32)ERR_HW)
                          && (strstr(g_out, "# ERR 500 hw_fail") != NULL));
            g_mm[IDX_SYS_ID] = SCOPE_RTL_MAGIC;

            /* ============ ★ J2 第三阶段（v1.2.0-dev）：128 → **256** 点 ========
             * 判据顺序有意：**先钉老回包一个字节都不许动**（16/32/128 三份快照），
             * 再钉新上限 256 的形状；越界 400 在参数错误区（`BODE 257`，见上面）。
             * 夹具 = 方波（周期 100 点、低 100 / 高 900）：任何 128 点窗口都同时含
             * 两个电平 ⇒ 每点 vpp 必然 800。假模型每帧都从 g_host_src[0] 重放
             * （见 host_frame_arm），一帧只吃 128 个点 ⇒ 1024 点的夹具足够跑 256 点
             * （每点重放，不消耗夹具），不需要把 HOST_SRC_MAX 放大。
             * ★ host 上 256 点很快：假模型没有真实 settle（tick_poll 走循环计数，
             *   60 圈/ms），每点只是"重放 2×128 点 + 128 点 FFT"。所以**不加**
             *   -DSCOPE_HOST_FAST 旁路，判据内容也不缩水（实测见本轮报告）。 */

            /* ③-1 16 点回包与**改动前逐字节相同**。快照来源：fd25a6d 的固件源码 +
             *   同一夹具 + 同一位置（临时副本里只在 host main() 末尾插了一段 dump，
             *   BODE 代码一个字没动），所以这串字节就是"改之前 BODE 16 打出来的
             *   三行"的 host 等价物。★ 谁动了字段顺序/分隔符/格式（哪怕一个逗号、
             *   一个空格），这条立刻红 —— 它守的就是"16 点及以下完全不变"。 */
            {
                static const char snap16[] =
                    "# BODE n=16 f=100,142,202,288,410,584,831,1183,1684,2397,"
                    "3412,4857,6914,9841,14008,19953 a=800,800,800,800,800,800,"
                    "800,800,800,800,800,800,800,800,800,800\r\n"
                    "# BODE re=-91379,-91379,-91379,-91379,-91379,37614,37614,37614,"
                    "9282,-2212,2053,-159,-273,-1454,550,219 im=0,0,0,0,0,9751,"
                    "9751,9751,-6835,-2349,5046,-1976,-1176,-541,-608,949\r\n"
                    "# BODE done=1\r\n";

                hsend("RATE 1");
                hsend("NS 128");
                hsend("CH 1");
                hsend("TRG 0");
                host_fifo_fill(0U);
                for (i = 0; i < 1024; i++) {
                    host_fifo_push((u32)(((i % 100) < 50) ? 100U : 900U));
                }
                hsend("BODE 16");
                bad += hcheck("BODE 16 reply byte-identical to the pre-change snapshot",
                              (g_out_len == (u32)(sizeof(snap16) - 1U))
                              && (memcmp(g_out, snap16, sizeof(snap16) - 1U) == 0));
            }

            /* ③-2 32 点回包**也**逐字节不变。快照来源：本轮的"改动前"源码
             *   （HEAD ed2122a）编出来的 host 自测 exe，同一夹具、同一条命令序列
             *   （RATE 1 / NS 128 / CH 1 / TRG 0 + 1024 点方波），把 BODE 32 的三行
             *   原样抄下来。★ 32 点是上一轮刚加的上限 —— 表、缓冲、循环边界都在同一
             *   段代码里，改 128 最容易顺手碰坏它，所以它比 16 点更需要这条快照。 */
            {
                static const char snap32[] =
                    "# BODE n=32 f=100,119,141,167,198,235,279,331,393,466,553,656,778,923,"
                    "1095,1299,1541,1828,2169,2573,3052,3621,4296,5096,6045,7171,8507,10092,"
                    "11972,14202,16848,19953 a=800,800,800,800,800,800,800,800,800,800,800,"
                    "800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,"
                    "800,800,800\r\n"
                    "# BODE re=-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,"
                    "-91379,37614,37614,37614,37614,37614,37614,37614,9282,9282,9282,-2212,"
                    "-2212,2053,-159,-2977,2525,-273,-256,-1454,65,-665,-1001,219 im=0,0,0,0,"
                    "0,0,0,0,0,9751,9751,9751,9751,9751,9751,9751,-6835,-6835,-6835,-2349,"
                    "-2349,5046,-1976,396,-400,-1176,2353,-541,-662,-725,486,949\r\n"
                    "# BODE done=1\r\n";

                hsend("NS 128");
                host_fifo_fill(0U);
                for (i = 0; i < 1024; i++) {
                    host_fifo_push((u32)(((i % 100) < 50) ? 100U : 900U));
                }
                hsend("BODE 32");
                bad += hcheck("BODE 32 reply byte-identical to the pre-change snapshot",
                              (g_out_len == (u32)(sizeof(snap32) - 1U))
                              && (memcmp(g_out, snap32, sizeof(snap32) - 1U) == 0));
            }

            /* ③-3 128 点回包**也**逐字节不变。快照来源：本轮的"改动前"源码
             *   （做完 128 点那一版，ELF sha256 deb375dd…）编出来的 host 自测 exe，
             *   同一夹具、同一条命令序列（RATE 1 / NS 128 / CH 1 / TRG 0 + 1024 点
             *   方波），把 BODE 128 的三行原样抄下来。★ 128 是上一轮刚做到的上限：
             *   档位表、LINE_MAX、循环边界都在同一段代码里，扩到 256 最容易顺手碰坏
             *   它 —— 所以它也要快照（这条同时钉住"n ≤ 128 的回包一个字都没变"）。 */
            {
                static const char snap128[] =
                    "# BODE n=128 f=100,104,108,113,118,123,128,133,139,145,151,157,164,"
                    "171,178,186,194,202,211,220,229,239,249,260,271,283,295,308,321,335,"
                    "349,364,380,396,413,431,449,468,488,509,531,554,578,603,629,656,684,"
                    "713,743,775,808,842,878,915,954,995,1037,1081,1127,1175,1225,1277,"
                    "1331,1388,1447,1509,1573,1640,1710,1783,1859,1938,2021,2107,2197,2291,"
                    "2389,2491,2597,2708,2823,2943,3068,3199,3335,3477,3625,3779,3940,4108,"
                    "4283,4465,4655,4853,5060,5275,5500,5734,5978,6233,6498,6775,7064,7365,"
                    "7679,8006,8347,8702,9073,9459,9862,10282,10720,11177,11653,12149,"
                    "12666,13205,13767,14353,14964,15601,16265,16958,17680,18433,19218,"
                    "19953 a=800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,"
                    "800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,"
                    "800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,"
                    "800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,"
                    "800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,"
                    "800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,"
                    "800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,800,"
                    "800,800,800,800,800,800,800,800,800,800,800\r\n"
                    "# BODE re=-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,"
                    "-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,"
                    "-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,"
                    "-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,-91379,37614,"
                    "37614,37614,37614,37614,37614,37614,37614,37614,37614,37614,37614,"
                    "37614,37614,37614,37614,37614,37614,37614,37614,37614,37614,37614,"
                    "37614,37614,37614,9282,9282,9282,9282,9282,9282,9282,9282,9282,9282,"
                    "9282,9282,-2212,-2212,-2212,-2212,-2212,-2212,-2212,-2212,2053,2053,"
                    "2053,2053,2053,2053,-159,-159,-159,-159,-159,-2977,-2977,-2977,-2977,"
                    "2525,2525,2525,2525,-273,-273,-273,-256,-256,348,348,348,-1454,-1454,"
                    "1487,1487,65,65,-875,550,550,-665,798,798,139,-1001,657,657,-188,"
                    "219 im=0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,"
                    "0,0,0,0,0,0,9751,9751,9751,9751,9751,9751,9751,9751,9751,9751,9751,"
                    "9751,9751,9751,9751,9751,9751,9751,9751,9751,9751,9751,9751,9751,9751,"
                    "9751,-6835,-6835,-6835,-6835,-6835,-6835,-6835,-6835,-6835,-6835,"
                    "-6835,-6835,-2349,-2349,-2349,-2349,-2349,-2349,-2349,-2349,5046,5046,"
                    "5046,5046,5046,5046,-1976,-1976,-1976,-1976,-1976,396,396,396,396,"
                    "-400,-400,-400,-400,-1176,-1176,-1176,2353,2353,-997,-997,-997,-541,"
                    "-541,519,519,-662,-662,1245,-608,-608,-725,880,880,-415,486,-286,-286,"
                    "-649,949\r\n"
                    "# BODE done=1\r\n";

                hsend("NS 128");
                host_fifo_fill(0U);
                for (i = 0; i < 1024; i++) {
                    host_fifo_push((u32)(((i % 100) < 50) ? 100U : 900U));
                }
                hsend("BODE 128");
                bad += hcheck("BODE 128 reply byte-identical to the pre-change snapshot",
                              (g_out_len == (u32)(sizeof(snap128) - 1U))
                              && (memcmp(g_out, snap128, sizeof(snap128) - 1U) == 0));
            }

            /* ① 256 点：三行都在、n=256、四个列表各 256 个数、done=1，且两条长行
             *   真的塞进单行缓冲（SCOPE_BODE_LINE_MAX = 6176，static）—— 缓冲不够
             *   就是写穿，在 host 上往往表现为后面某条无关判据突然红，很难查。
             *   首点 100、末点 19953 也钉住（256 点 r≈1.0210：100,102,104,106…）。 */
            hsend("NS 128");
            host_fifo_fill(0U);
            for (i = 0; i < 1024; i++) {
                host_fifo_push((u32)(((i % 100) < 50) ? 100U : 900U));
            }
            hsend("BODE 256");
            {
                const char *l1 = strstr(g_out, "# BODE n=256 f=100,102,104,");
                const char *l2 = strstr(g_out, "# BODE re=");
                const char *l3 = strstr(g_out, "# BODE done=");
                const char *fa = (l1 != NULL) ? strstr(l1, " a=") : NULL;
                const char *im = (l2 != NULL) ? strstr(l2, " im=") : NULL;
                const char *n1 = (l1 != NULL) ? strchr(l1, '\n') : NULL;
                const char *n2 = (l2 != NULL) ? strchr(l2, '\n') : NULL;

                bad += hcheck("BODE 256 ok: n=256, three lines in order, done=1",
                              (g_last_rc == 0U)
                              && (l1 != NULL) && (l2 != NULL) && (l3 != NULL)
                              && (l1 < l2) && (l2 < l3)
                              && (strstr(l3, "done=1") != NULL)
                              && ((fa != NULL) && (im != NULL))
                              && (strstr(g_out, ",19953 a=") != NULL));
                bad += hcheck("BODE 256: 256 numbers in every list (255 commas x 4)",
                              (hcount_between(l1, fa, ',') == 255U)
                              && (hcount_between(fa, l2, ',') == 255U)
                              && (hcount_between(l2, im, ',') == 255U)
                              && (hcount_between(im, l3, ',') == 255U));
                bad += hcheck("BODE 256: both long lines fit SCOPE_BODE_LINE_MAX",
                              (n1 != NULL) && (n2 != NULL)
                              && ((u32)(n1 - l1) < SCOPE_BODE_LINE_MAX)
                              && ((u32)(n2 - l2) < SCOPE_BODE_LINE_MAX));
            }

            /* ---- ⑥ 板级回归（2026-12-02 cap_20261202_025009 / _025755）--------
             * 板级症状：位流有 W7（idx33=MAGIC）但没载 zip 软核 ⇒ frame_grab 每帧
             * 武装 tap 后 rvz_fetch 白等满 RVZ_SPIN（≈223 ms）；BODE 每点 2 帧
             * ⇒ 128 点整场 65.8 s、256 点 >60 s 无回包（看起来就是卡死）。
             * 修法：BODE 扫频期间不武装（g_bode_busy）。host 的假软核**会**正常
             * 发布（见下面 W7 块的 CAP ⇒ rvz=ok），所以"有没有武装"在这里可观测：
             * 发布计数一动不动 + rvz=skip ⇒ 整段真的跳过了。 */
#if SCOPE_RVZIP_EN
            {
                u32 pub0 = g_host_pub_cnt;

                hsend("NS 1024");
                host_fifo_fill(0U);
                for (i = 0; i < 1024; i++) {
                    host_fifo_push((u32)(((i % 100) < 50) ? 100U : 900U));
                }
                hsend("BODE 4");
                bad += hcheck("BODE sweep does not arm the W7 tap (no publish, rvz=skip)",
                              (g_last_rc == 0U)
                              && (g_host_pub_cnt == pub0)
                              && (g_rvz_state == (u8)RVZ_ST_SKIP));
                hsend("STAT");
                bad += hcheck("BODE leaves STAT rvz=skip",
                              strstr(g_out, " rvz=skip") != NULL);
            }
#endif

            /* ---- ⑦ 单点硬超时：判定本身直测（不用真把板子卡住）----
             * pt_limit 的算式在 fn_bode 里（500 ms + 4 个名义帧时长）；这里钉
             * "400 ms 通过 / 401 ms 超时"，并证明它是**闭区间外**才触发。 */
            {
                u32 tt = g_ms;

                g_ms = tt + 400U;
                bad += hcheck("BODE per-point timeout: 400 ms passes, 401 ms trips",
                              (bode_pt_overtime(tt, 400U) == 0)
                              && (bode_pt_overtime(tt, 399U) == 1));
                g_ms = tt;
            }

            /* ============ ⑧ J2-B：`BODE <n> auto` / `BODE auto`（PL 扫频器）======
             * 契约：arm 立刻返回（host 只判"没有阻塞等待"：回包无表、ST.busy=1、
             * ndone 还是 0）；`BODE auto` 忙 ⇒ 409 带进度、错 ⇒ 500/503、
             * done ⇒ 逐点读 78 号出三行（只有 a=，**没有** re=/im=）。
             * 假模型见 §3a 的 host_bode_*：进度由 host_bode_advance() 显式推进，
             * 不做"读一次 ST 就往前走一格"的副作用，判据才能确定性复现。 */
            {
                u32 k2, arms0 = g_host_bode_arms;
                const char *pa;
                int same = 1;

                g_host_bode_present = 1U;
                g_host_bode_fault   = 0U;
                mmio_wr(IDX_BODE_CFG, BODE_CFG_DEFAULT | BODE_CFG_ABORT);

                /* ① arm：一行回包、字段固定、立刻返回 */
                hsend("BODE 4 auto");
                bad += hcheck("BODE 4 auto -> OK with fixed descriptor line",
                              (g_last_rc == 0U)
                              && (strstr(g_out, "# OK BODE auto n=4 f0=100 "
                                               "ratio_q16=0x0005d7ea armed=1") != NULL));
                bad += hcheck("BODE 4 auto returns immediately (no table, PL busy, ndone=0)",
                              (strstr(g_out, "# BODE n=") == NULL)
                              && (strstr(g_out, "# BODE a=") == NULL)
                              && ((mmio_rd(IDX_BODE_ST) & BODE_ST_BUSY) != 0U)
                              && ((mmio_rd(IDX_BODE_ST) & BODE_ST_DONE) == 0U)
                              && (BODE_ST_NDONE(mmio_rd(IDX_BODE_ST)) == 0U)
                              && (g_host_bode_ndone == 0U)
                              && (g_host_bode_arms == arms0 + 1U));

                /* ② ★ 2026-12-02 上板补：PL 只 mux tuning/amp，shape/offset/en 不过 mux
                 *   ⇒ arm 必须把 idx22 按 BODE 口径写一次（正弦/off=128/en=1/amp=128），
                 *   且走 awg_program 的非粗调分支（idx51 置成 f0 的细调增量）。 */
                {
                    u32 cfg22 = mmio_rd(IDX_AWG_CFG);

                    bad += hcheck("BODE 4 auto writes idx22 to the BODE shape (sine/off/en/amp)",
                                  ((cfg22 & 0x3U) == AWG_SHAPE_SINE)
                                  && ((cfg22 & AWG_CFG_EN) != 0U)
                                  && (((cfg22 >> 16) & 0xFFU) == SCOPE_BODE_OFF)
                                  && (((cfg22 >> 8) & 0xFFU) == SCOPE_BODE_AMP)
                                  && (mmio_rd(IDX_REC_DDS) != 0U));  /* 非粗调 ⇒ tuning 路径 */
                }

                /* STAT 末尾的 bauto=：busy=1 / ndone=0 / n=4；且仍排在 denv= 之后 */
                hsend("STAT");
                {
                    const char *pd = strstr(g_out, " denv=");
                    const char *pb = strstr(g_out, " bauto=");

                    bad += hcheck("STAT appends bauto=<st>/<ndone>/<n> at the very end",
                                  (pd != NULL) && (pb != NULL) && (pd < pb)
                                  && (strstr(pb, " bauto=1/0/4") != NULL));
                }

                /* ② 重复 arm：409，而且正在跑的配置一个字都不许被覆盖 */
                hsend("BODE 8 auto");
                bad += hcheck("BODE 8 auto while busy -> 409, running config untouched",
                              (g_last_rc == (u32)ERR_STATE)
                              && (strstr(g_out, "# ERR 409 busy (BODE auto already running)") != NULL)
                              && (mmio_rd(IDX_BODE_N) == 4U)
                              && (mmio_rd(IDX_BODE_F0) == 100U)
                              && (g_host_bode_arms == arms0 + 1U));

                /* ③ 忙时取表：409 + 进度 <ndone>/<n>，不等待 */
                host_bode_advance(2U);
                hsend("BODE auto");
                bad += hcheck("BODE auto while busy -> 409 busy (auto sweep 2/4)",
                              (g_last_rc == (u32)ERR_STATE)
                              && (strstr(g_out, "# ERR 409 busy (auto sweep 2/4)") != NULL));

                /* ④ 跑完：三行；第 1 行 n=/f=，第 2 行只有 a=，第 3 行 done=1 */
                host_bode_advance(2U);
                hsend("BODE auto");
                pa = strstr(g_out, "# BODE a=");
                if (pa == NULL) {
                    same = 0;
                } else {
                    pa += 9;   /* strlen("# BODE a=") */
                    for (k2 = 0U; k2 < 4U; k2++) {
                        u32 got = 0U;

                        if (*pa == ',') { pa++; }
                        while ((*pa >= '0') && (*pa <= '9')) {
                            got = (got * 10U) + (u32)(*pa - '0');
                            pa++;
                        }
                        if (got != (u32)host_bode_vpp_of(k2)) { same = 0; }
                    }
                }
                bad += hcheck("BODE auto done: n=4, f list (PL recurrence, not pinned), a= per point",
                              (g_last_rc == 0U)
                              && (strstr(g_out, "# BODE n=4 f=100,584,3413,19944\r\n") != NULL)
                              && (strstr(g_out, "# BODE a=") != NULL)
                              && (strstr(g_out, "# BODE done=1") != NULL)
                              && (same != 0));
                bad += hcheck("BODE auto line 2 has a= only (no re=/im=: PL computes vpp only)",
                              (strstr(g_out, "re=") == NULL)
                              && (strstr(g_out, "im=") == NULL));
                bad += hcheck("BODE auto acks with abort (done cleared, idle again)",
                              ((mmio_rd(IDX_BODE_ST) & (BODE_ST_DONE | BODE_ST_BUSY)) == 0U)
                              && ((g_host_bode_cfg & BODE_CFG_ABORT) != 0U));

                /* ⑤ ★ n=256：BODE_ST[15:8] 的 ndone **饱和到 255**（不回绕）。
                 *   固件判完成只看 done，不看 ndone —— 这条钉住"255/256 也必须照发三行"。 */
                hsend("BODE 256 auto");
                bad += hcheck("BODE 256 auto -> OK (arm)", g_last_rc == 0U);
                host_bode_advance(256U);
                {
                    u32 st256 = mmio_rd(IDX_BODE_ST);

                    bad += hcheck("BODE_ST ndone saturates at 255 for n=256 (not wrap)",
                                  ((st256 & BODE_ST_DONE) != 0U)
                                  && ((st256 & BODE_ST_BUSY) == 0U)
                                  && (BODE_ST_NDONE(st256) == 255U)
                                  && (BODE_ST_CUR(st256) == 255U));
                }
                hsend("STAT");
                bad += hcheck("STAT bauto=2/255/256 after n=256 done",
                              strstr(g_out, " bauto=2/255/256") != NULL);
                hsend("BODE auto");
                bad += hcheck("BODE auto still emits three lines when ndone=255 (n=256)",
                              (g_last_rc == 0U)
                              && (strstr(g_out, "# BODE n=256 f=100,102,104,") != NULL)
                              && (strstr(g_out, ",19541\r\n") != NULL)   /* f 末点 = PL 递推 */
                              && (strstr(g_out, "# BODE a=") != NULL)
                              && (strstr(g_out, "# BODE done=1") != NULL)
                              && ((mmio_rd(IDX_BODE_ST) & (BODE_ST_DONE | BODE_ST_BUSY)) == 0U));

                /* ⑥ cfg_err → 500（直接写非法 N 再 arm，绕开固件自己的 4..256 校验） */
                mmio_wr(IDX_BODE_N, 300U);
                mmio_wr(IDX_BODE_CFG, BODE_CFG_DEFAULT | BODE_CFG_ARM);
                hsend("BODE auto");
                bad += hcheck("BODE auto cfg_err -> 500 hw_fail (distinct text)",
                              (g_last_rc == (u32)ERR_HW)
                              && (strstr(g_out, "# ERR 500 hw_fail (BODE auto cfg_err") != NULL));

                /* ⑦ pop_err → 503（扫频期间被别的命令弹了 FIFO） */
                g_host_bode_fault = 1U;
                hsend("BODE 4 auto");
                host_bode_advance(1U);
                hsend("BODE auto");
                bad += hcheck("BODE auto pop_err -> 503 fifo_conflict (distinct text)",
                              (g_last_rc == (u32)ERR_TIMEOUT)
                              && (strstr(g_out, "# ERR 503 fifo_conflict (BODE auto pop_err") != NULL)
                              && (strstr(g_out, "stall_err") == NULL));
                g_host_bode_fault = 0U;

                /* ⑧ stall_err → 503（采样看门狗超时） */
                g_host_bode_fault = 2U;
                hsend("BODE 4 auto");
                host_bode_advance(1U);
                hsend("BODE auto");
                bad += hcheck("BODE auto stall_err -> 503 sample_stall (distinct text)",
                              (g_last_rc == (u32)ERR_TIMEOUT)
                              && (strstr(g_out, "# ERR 503 sample_stall (BODE auto stall_err") != NULL)
                              && (strstr(g_out, "pop_err") == NULL));
                g_host_bode_fault = 0U;

                /* ⑨ idle：重新成功 arm 一次（清掉上面三个粘连错误位）后立刻 abort */
                hsend("BODE 4 auto");
                mmio_wr(IDX_BODE_CFG, BODE_CFG_DEFAULT | BODE_CFG_ABORT);
                hsend("BODE auto");
                bad += hcheck("BODE auto idle -> 409 idle",
                              (g_last_rc == (u32)ERR_STATE)
                              && (strstr(g_out, "# ERR 409 idle (no completed auto sweep)") != NULL));

                /* ⑩ 老位流：72..78 未译码 ⇒ 501，不许假装 armed */
                g_host_bode_present = 0U;
                hsend("BODE 4 auto");
                bad += hcheck("BODE 4 auto -> 501 when idx72..78 are not decoded",
                              (g_last_rc == (u32)ERR_NOT_IMPL)
                              && (strstr(g_out, "# ERR 501 not_impl") != NULL));
                g_host_bode_present = 1U;

                /* ⑪ 参数错：`<n> auto` 的 n 也必须是 4..256 */
                hsend("BODE 3 auto");
                bad += hcheck("BODE 3 auto -> 400", g_last_rc == (u32)ERR_BAD_ARG);
            }

            hsend("NS 1024");            /* 还原默认帧长 */
        }

        /* ---- (10) v2.3 Tier2：RVLOAD / FEATX（软核桥）------------------
         * 四条档案判据的输入全在这里：#19 rv= / #20 plseq / #22 featver /
         * #1 FEATX mismatch。假 IROM + 假软核见 §3a 的 host_rv_serve()。 */
        {
            u32 fv = 0U, cnt = 0U, mis = 0U, it = 0U, pl0 = 0U, pl1 = 0U;

            hsend("STAT");
            bad += hcheck("STAT tail rv=0x53434f50",
                          strstr(g_out, " rv=0x53434f50") != NULL);
            bad += hcheck("STAT tail plseq=", strstr(g_out, " plseq=") != NULL);
            bad += hcheck("STAT tail featver (boot image) = 0x46540000",
                          strstr(g_out, " featver=0x46540000") != NULL);
            (void)hfield(" plseq=", &pl0);

            /* RVLOAD：空参 = 内置载入镜像（145 字 + Hann + 头字） */
            hsend("RVLOAD");
            bad += hcheck("RVLOAD reply is the archive line",
                          strstr(g_out, "# RVLOAD words=145 cnt=145 "
                                        "featver=0x46540001 magic=0x53434f50 hann=1")
                          != NULL);
            bad += hcheck("RVLOAD rc=0", g_last_rc == 0U);

            hsend("STAT");
            bad += hcheck("STAT featver after RVLOAD = 0x46540001",
                          strstr(g_out, " featver=0x46540001") != NULL);
            (void)hfield(" plseq=", &pl1);
            bad += hcheck("STAT plseq grew across the two STATs (#20)", pl1 > pl0);

            /* ★ v1.13.0（M.3）：FEATX 现在走**常驻分派器的任务字 3**，
             * 不再需要 builtin 镜像（旧路径在 IROM=2048 的 core_v18 上会把
             * word 8192 回卷到 word 0、把分派器写死）。先换成 dispatch 镜像 +
             * 让假位流报出"邮箱软核可达"（bit4），再做正判据。 */
            g_host_rtl_caps = (19U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                            | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT | RTL_CAP_RV_TASK_OK;
            hsend("RVLOAD dispatch");
            /* FEATX：ARM 取一帧（同时 arm tap）→ 投 task 3 → 软核发布十项
             * → ARM 读结果区比对 → mismatch=0 */
            host_fifo_fill(SCOPE_NS_MAX);
            hsend("FEATX");
            bad += hcheck("FEATX (task 3) reply line 1 = mismatch=0 items=10",
                          strstr(g_out, "# FEATX mismatch=0 items=10") != NULL);
            bad += hcheck("FEATX reply line 2 = rv/featver/plseq",
                          (strstr(g_out, "# FEATX rv=0x53434f50 "
                                          "featver=0x46540003 plseq=") != NULL));
            bad += hcheck("FEATX rc=0", g_last_rc == 0U);
            (void)hfield(" mismatch=", &mis);
            (void)hfield(" items=", &it);
            bad += hcheck("FEATX parsed mismatch=0 items=10", (mis == 0U) && (it == 10U));

            /* 故障注入：软核看到的第一点被改 ⇒ 真的算出非 0 mismatch */
            g_host_rv_bad = 1U;
            host_fifo_fill(SCOPE_NS_MAX);
            hsend("FEATX");
            (void)hfield(" mismatch=", &mis);
            bad += hcheck("FEATX injected mismatch != 0 (and items=10)",
                          (g_last_rc == 0U) && (mis != 0U) && (mis <= 10U)
                          && (strstr(g_out, " items=10") != NULL));
            g_host_rv_bad = 0U;

            /* 显式 hex 参数（≤64 B 一行放得下 5 个 8 位字）：words/cnt 一致 */
            hsend("RVLOAD 00000013 00100093");
            bad += hcheck("RVLOAD explicit 2 words -> words=2 cnt=2",
                          strstr(g_out, "# RVLOAD words=2 cnt=2") != NULL);
            bad += hcheck("RVLOAD explicit rc=0", g_last_rc == 0U);

            hsend("RVLOAD 123456789");
            bad += hcheck("RVLOAD 9 hex digits -> 400 bad_arg",
                          (g_last_rc == (u32)ERR_BAD_ARG)
                          && (strstr(g_out, "# ERR 400 bad_arg") != NULL));
            hsend("RVLOAD 12345678 zz");
            bad += hcheck("RVLOAD non-hex arg -> 400 bad_arg",
                          (g_last_rc == (u32)ERR_BAD_ARG));
            host_fifo_fill(SCOPE_NS_MAX);
            hsend("FEATX 1");
            bad += hcheck("FEATX rejects an extra arg (arity 405)",
                          g_last_rc == (u32)ERR_ARITY);

            /* ★★ v1.13.0（M.3）：FEATX 只在**常驻分派器 + 邮箱软核可达**下成立 ★★
             * 深包络镜像没有 task 3 的 body ⇒ 501，且**一个 IROM 词都不写**。
             * 分派器下则必须真的走通 task 3（正判据），且全程不写 IROM ——
             * "FEATX 会把分派器冲掉"那条限制到此为止。 */
            {
                u32 iw0;

                hsend("RVLOAD deep");
                iw0 = g_host_irom_writes;
                hsend("FEATX");
                bad += hcheck("A3 FEATX under the deep image -> 501 not_impl",
                              (g_last_rc == (u32)ERR_NOT_IMPL)
                              && (hout_has("builtin image") != 0));
                bad += hcheck("A3 the refusal writes no IROM word (deep image intact)",
                              g_host_irom_writes == iw0);

                g_host_rtl_caps = (19U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                                | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT | RTL_CAP_RV_TASK_OK;
                hsend("RVLOAD dispatch");
                iw0 = g_host_irom_writes;
                host_fifo_fill(SCOPE_NS_MAX);
                hsend("FEATX");
                bad += hcheck("A3 FEATX under the dispatcher runs via task 3 (mismatch=0)",
                              (g_last_rc == 0U)
                              && (strstr(g_out, "# FEATX mismatch=0 items=10") != NULL));
                bad += hcheck("A3 the dispatcher is NOT clobbered by FEATX (0 IROM writes)",
                              g_host_irom_writes == iw0);
                g_host_rtl_caps = 0U;
                hsend("RVLOAD");         /* 还原内置镜像，别把深包络镜像留给后面 */
                bad += hcheck("A3 restore builtin image after the A3 checks",
                              (g_last_rc == 0U)
                              && (strstr(g_out, "# RVLOAD words=145 cnt=145") != NULL));
            }

            /* 还原内置镜像，别让后面的 housekeeping 看到 2 字垃圾镜像 */
            hsend("RVLOAD");
            bad += hcheck("RVLOAD restores the built-in image",
                          (g_last_rc == 0U)
                          && (strstr(g_out, "# RVLOAD words=145 cnt=145") != NULL));
        }
    }

    /* =========================================================================
     * v2.5：UART1 RX（§4b）的 host 判据   假 UART 见 §3a（g_host_uart_*）。
     * 锁死五件事：分片拼行 + CRLF、裸 LF、未知命令复用 404、超长行丢弃计数、
     * urx_rate 窗口，最后是"RX 关 ⇒ 纯 no-op"（宏=0 的编译走 #else 那条）。
     * ====================================================================== */
    {
#if SCOPE_UART_RX_ENABLE
        u32 b0, n0, rr, re;
#else
        u32 b0;
#endif
#if SCOPE_UART_RX_ENABLE
        /* (1) 分片到达 + CRLF：ST / AT\r / \n 三片，第三片之后才执行一次 STAT */
        host_uart_rx_clear();
        host_out_reset();
        b0 = g_urx_bytes;
        host_uart_rx_inject("ST");
        uart_rx_poll();
        bad += hcheck("RX no dispatch before terminator", g_out_len == 0U);
        host_uart_rx_inject("AT\r");
        uart_rx_poll();
        bad += hcheck("RX line assembled across fragments (CRLF)",
                      strncmp(g_out, "# STAT ", 7) == 0);
        host_uart_rx_inject("\n");
        uart_rx_poll();
        bad += hcheck("RX counts all 6 bytes incl CRLF", (g_urx_bytes - b0) == 6U);

        /* (2) 裸 \n 也认（boot-script 的行尾契约就是 CR/LF 都行） */
        host_out_reset();
        host_uart_rx_inject("VER\n");
        uart_rx_poll();
        bad += hcheck("RX bare LF dispatches", strstr(g_out, "# VER fw=") != NULL);

        /* (3) 未知命令走**现有** 404：证明复用的是 scope_exec_line()，不是新解析器 */
        host_out_reset();
        host_uart_rx_inject("BOGUS\n");
        uart_rx_poll();
        bad += hcheck("RX unknown cmd -> existing 404",
                      (g_last_rc == (u32)ERR_NO_CMD)
                      && (strstr(g_out, "# ERR 404") != NULL));

        /* (4) 超长行（>SCOPE_LINE_MAX-1）：丢弃到行尾、只计一次、不执行。
         * ★ 假 RX FIFO 只有 64 深：边灌边收，否则第 65 个字节起会被静默丢弃，
         *   连行尾的 \r 都进不去（第一版就是这么误报的）。 */
        host_out_reset();
        n0 = g_urx_over;
        for (b0 = 0U; b0 < 100U; b0++) {
            host_uart_rx_inject_byte((u8)'Z');
            if (host_uart_rx_pending() >= 32U) { uart_rx_poll(); }
        }
        host_uart_rx_inject("\r");
        while (host_uart_rx_pending() != 0U) { uart_rx_poll(); }
        bad += hcheck("RX overlong line dropped + counted once",
                      (g_urx_over == (n0 + 1U)) && (g_out_len == 0U));

        /* (5) urx_rate：开窗 → 灌 300 B → g_ms 前进 1000 → 300 B/s。
         * 用空格填：可打印、不触发分派（行永远不结束），正好只测字节计数。
         * 同样要边灌边收（FIFO 64 深）。 */
        host_uart_rx_clear();
        g_urx_rate    = 0U;
        g_urx_rate_on = 0U;
        uart_rx_poll();                       /* 开窗：b0 = 当前字节数 */
        b0 = g_urx_bytes;
        for (n0 = 0U; n0 < 300U; n0++) {
            host_uart_rx_inject_byte((u8)' ');
            if (host_uart_rx_pending() >= 32U) { uart_rx_poll(); }
        }
        while (host_uart_rx_pending() != 0U) { uart_rx_poll(); }
        rr = g_urx_bytes - b0;
        g_ms += SCOPE_URX_RATE_WIN_MS;        /* 窗口到期 */
        uart_rx_poll();                       /* 结算 + 重开 */
        bad += hcheck("urx_rate = bytes in the last 1000 ms",
                      (rr == 300U) && (g_urx_rate == 300U));

        /* (6) urxe：ISR 的 OVER|FRAMING 各 +1，W1C 之后不重复数 */
        host_uart_rx_clear();
        host_uart_rx_inject("\r");            /* 清掉 (5) 留下的超长行状态 */
        uart_rx_poll();
        re = g_urx_err;
        g_host_uart_isr = UART_ISR_OVER | UART_ISR_FRAMING;
        uart_rx_poll();
        bad += hcheck("urxe counts OVER+FRAMING once", (g_urx_err - re) == 2U);
        uart_rx_poll();
        bad += hcheck("urxe W1C clears (no double count)", (g_urx_err - re) == 2U);

        /* (7) RX 关：一个字节都不收、不执行、FIFO 不动（= 宏=0 的空函数行为） */
        host_uart_rx_clear();
        host_out_reset();
        b0 = g_urx_bytes;
        g_host_urx_off = 1U;
        host_uart_rx_inject("STAT\n");
        uart_rx_poll();
        bad += hcheck("RX off is a pure no-op", (g_urx_bytes == b0)
                      && (g_out_len == 0U) && (host_uart_rx_pending() == 5U));
        g_host_urx_off = 0U;
        while (host_uart_rx_pending() != 0U) { uart_rx_poll(); }   /* 清场 */
#else
        /* 宏=0 的编译：uart_rx_poll() 必须是空函数 —— 灌 VER 也不收、不执行 */
        host_uart_rx_clear();
        host_out_reset();
        b0 = g_urx_bytes;
        host_uart_rx_inject("VER\n");
        uart_rx_poll();
        bad += hcheck("RX off build: uart_rx_poll is a no-op",
                      (g_urx_bytes == b0) && (g_out_len == 0U)
                      && (host_uart_rx_pending() == 4U));
#endif
    }

    /* =========================================================================
     * v3.1：第二条串口 = PS UART0(EMIO) 的 host 判据   假 UART 见 §3a（g_host_u[]）。
     * 锁死这几件事：两个实例都被初始化成"收发都开"、EMIO 口能执行命令、
     * STAT 只追加的 pux/puxe/puxr 与 EMIO 口的计数一致、超长行在 EMIO 口
     * 单独计数（不污染 urx 的老计数）、两个口同时来命令时**一次只执行一条**。
     * 为什么这些判据值得存在：v3.1 的全部风险都在"两个实例共用一个实现"上 ——
     * 端口号传错、行状态被对方覆盖、镜像漏写，都不会崩，只会悄悄不工作。
     * ====================================================================== */
    {
#if SCOPE_UART_RX_ENABLE && SCOPE_UART0_EMIO_ENABLE
        u32 v, b0, n0;

        /* (1) 两个实例的 CR：都是 TXEN|RXEN（0x14），且 DIS 位为 0 */
        bad += hcheck("UART0(EMIO) CR = TXEN|RXEN (same as UART1)",
                      ((g_host_u[URX_PORT_EMIO].cr & (UART_CR_TXEN | UART_CR_RXEN))
                       == (UART_CR_TXEN | UART_CR_RXEN))
                      && ((g_host_u[URX_PORT_EMIO].cr
                           & (UART_CR_RXDIS | UART_CR_TXDIS)) == 0U)
                      && (g_host_u[URX_PORT_MIO].cr
                          == g_host_u[URX_PORT_EMIO].cr));
        bad += hcheck("uart0_bringup armed the mirror (ok=1 mirror=1)",
                      (g_uart0_ok == 1U) && (g_uart0_mirror == 1U));

        /* (2) EMIO 口收命令、走同一个 scope_exec_line() */
        host_uart_rx_clear();
        host_uart0_rx_clear();
        host_out_reset();
        host_uart0_rx_inject("VER\n");
        uart_rx_poll();
        bad += hcheck("EMIO RX dispatches through scope_exec_line",
                      strstr(g_out, "# VER fw=") != NULL);

        /* (3) 字节计数按口分开：EMIO 灌 "STAT\r\n" = 6 B，pux 必须 +6、urx 不动 */
        host_uart0_rx_clear();
        host_out_reset();
        b0 = g_rx[URX_PORT_EMIO].bytes;
        {
            u32 m0 = g_urx_bytes;
            host_uart0_rx_inject("STAT\r\n");
            uart_rx_poll();                  /* \r 处执行一条，剩 \n */
            uart_rx_poll();                  /* 空行 */
            bad += hcheck("EMIO byte count goes to pux only",
                          (g_rx[URX_PORT_EMIO].bytes - b0) == 6U
                          && (g_urx_bytes == m0));
            bad += hcheck("EMIO command replied (# STAT)",
                          strncmp(g_out, "# STAT ", 7) == 0);
        }

        /* (4) STAT 尾部有 pux=/puxe=/puxr=，且 pux 就是 EMIO 口的字节数 */
        hsend("STAT");
        v = 0xFFFFFFFFUL;
        bad += hcheck("STAT tail has pux=", hfield(" pux=", &v) == 0);
        bad += hcheck("STAT pux == EMIO RX bytes", v == g_rx[URX_PORT_EMIO].bytes);
        bad += hcheck("STAT tail has puxe= and puxr=",
                      (hfield(" puxe=", &v) == 0) && (hfield(" puxr=", &v) == 0));

        /* (5) 超长行在 EMIO 口单独计数：EMIO 的 over +1，MIO 的 over 不动 */
        host_uart0_rx_clear();
        host_out_reset();
        {
            u32 o0 = g_rx[URX_PORT_EMIO].over;
            u32 m0 = g_urx_over;
            for (n0 = 0U; n0 < 100U; n0++) {
                host_uart0_rx_inject("Z");
                if (host_uart0_rx_pending() >= 32U) { uart_rx_poll(); }
            }
            host_uart0_rx_inject("\r");
            while (host_uart0_rx_pending() != 0U) { uart_rx_poll(); }
            bad += hcheck("EMIO overlong line counted on its own port only",
                          (g_rx[URX_PORT_EMIO].over == (o0 + 1U))
                          && (g_urx_over == m0) && (g_out_len == 0U));
        }

        /* (6) 两口同时来命令：一次轮询只执行**一条**（先 MIO，后 EMIO） */
        host_uart_rx_clear();
        host_uart0_rx_clear();
        host_out_reset();
        host_uart_rx_inject("VER\n");
        host_uart0_rx_inject("STAT\r\n");
        uart_rx_poll();
        bad += hcheck("two ports: 1st poll runs MIO command only",
                      (strstr(g_out, "# VER fw=") != NULL)
                      && (strstr(g_out, "# STAT ") == NULL)
                      && (host_uart0_rx_pending() != 0U));
        host_out_reset();
        uart_rx_poll();
        bad += hcheck("two ports: 2nd poll runs the EMIO command",
                      strncmp(g_out, "# STAT ", 7) == 0);

        /* 清场：EMIO 口别把半行留给后面的判据 */
        host_uart0_rx_clear();
        g_rx[URX_PORT_EMIO].len      = 0U;
        g_rx[URX_PORT_EMIO].dirty    = 0U;
        g_rx[URX_PORT_EMIO].overlong = 0U;
#endif
    }

    /* =========================================================================
     * W7：RVZ-v1 软核压缩（契约 = docs/规格_W7软核压缩.md）
     * 假 rv_zip 见 §3a（host_zip_freeze()：C 参考编码器 + tap/结果区/握手）。
     * 这一块锁死五件事：
     *   (1) 端到端：CAP 取一帧 → 软核压 → ARM 拉结果区 + 重算 CRC + 解压 →
     *       与**同一帧**逐点相等 ⇒ STAT 的 rvz=ok（判据 ② 的 host 复现）；
     *   (2) 三种失败各落到自己的状态：badcrc（CRC 注入）/ badcmp（编码器看到的
     *       第 0 点被改）/ badlen（len=0 与 len>RV_ZIP_MAX_WORDS）；
     *   (3) 解压器的 5 个负码各归各位（魔数/版本/块数/长度/位宽）；
     *   (4) 规格 §9 的 5 组向量：每行 `name len crc32hex`（与 Python 侧逐字节对拆）
     *       + encode→decode 往返一致；
     *   (5) 老位流（idx33=0）⇒ rvz=none，且固件对 idx26..33 **只多读一次**
     *       （就是那次 idx33 探针；之后整段跳过）。
     * 另有 NS != 1024 的 skip 判据与 `RVLOAD zip` 的 img= 标签。
     * ====================================================================== */
#if SCOPE_RVZIP_EN
    {
        u32 v2, w0, ops0;
        static const char *const vec_name[5] = {
            "ramp", "square", "tri100", "lcg", "dc"
        };

        g_host_zip_ver    = RV_ZIP_VER_MAGIC;
        g_host_zip_badcrc = 0U;
        g_host_zip_badcmp = 0U;
        g_host_zip_badlen = 0U;
        /* ★ v1.4.2（J.1）：把"假的 IROM 里跑着 1280 字的 zip 镜像"摆出来
         * （featver 0x46540001 + idx59=1280）。只摆 featver 是不够的 ——
         * 内置 FEATX 镜像也发布 0x46540001，但它是 145 字、没有 zip 体。 */
        host_zip_image_on();
        hsend("NS 1024");
        hsend("ENV 0");
        hsend("FMT 0");

        /* ---- (1) 端到端 rvz=ok（判据 ②：1024/1024 逐点相等）---- */
        host_fifo_fill(1024U);
        hsend("CAP");
        hsend("STAT");
        bad += hcheck("W7 CAP->STAT: rvz=ok (softcore compress == ARM frame)",
                      strstr(g_out, " rvz=ok") != NULL);
        /* rvzn/rvzf 的自洽：rvzf 必须**正好**是同一个式子的整数结果，
         * rvzc 必须是这次硬件发布的那一个 CRC（不是随手打的十六进制）。 */
        {
            char needle[40];

            (void)snprintf(needle, sizeof needle, " rvzc=%08x", g_host_res_crc);
            bad += hcheck("W7 STAT rvzn/rvzc/rvzf are the published len/CRC/formula",
                          (hfield(" rvzn=", &v2) == 0)
                          && (v2 > 0U) && (v2 <= RV_ZIP_MAX_WORDS)
                          && (hfield(" rvzf=", &w0) == 0)
                          && (w0 == ((1000U * v2 * 4U) / 2048U))
                          && (strstr(g_out, needle) != NULL));
        }

        /* ---- (1b) ★ v3.3（W1 链路）：FMT 3 = 直接把 RVZ 流发出去（协议 §3.7）----
         * 三条锁：
         *   ① 帧长 = 13 + 4*len（len = 上面 STAT 刚报的 rvzn）；
         *   ② flags.bit4(RVZ)=1、bit3(PACK12)=0、ns 字段仍是 **1024**（样本数）；
         *   ③ payload 与 g_rvz_words 的前 4*len 字节**逐字节相同** —— 即 ARM 把
         *      软核算出来的那条流原样转发，没有重新编码/重排一次。
         * 再钉一条 STAT：这一帧之后 fmt= 必须立刻变 3（请求档 == 实际档）。 */
        hsend("FMT 3");
        bad += hcheck("W1 FMT 3 accepted", strstr(g_out, "# OK FMT 3") != NULL);
        host_fifo_fill(1024U);
        hsend("CAP");
        {
            u32 i, okpay = 1U, nsfield, wantlen;
            u8 f3 = (u8)g_out[10];

            wantlen = 4U * g_rvz_words_n;
            nsfield = (u32)((u8)g_out[7]) | ((u32)((u8)g_out[8]) << 8);
            bad += hcheck("W1 FMT3 frame len = 13 + 4*len (RVZ payload)",
                          (g_rvz_words_n > 0U)
                          && (g_tx_bytes == (SCOPE_PKT_OVERHEAD + wantlen)));
            bad += hcheck("W1 FMT3 flags: RVZ=1 PACK12=0, ns field still 1024",
                          ((f3 & SCOPE_FLAG_RVZ) != 0U)
                          && ((f3 & SCOPE_FLAG_PACK12) == 0U) && (nsfield == 1024U));
            for (i = 0U; i < wantlen; i++) {
                if ((u8)g_out[11U + i] != ((const u8 *)g_rvz_words)[i]) { okpay = 0U; }
            }
            bad += hcheck("W1 FMT3 payload == softcore RVZ stream (byte for byte)",
                          (wantlen != 0U) && (okpay != 0U));
            /* 软核的流必须是 v2（规格 §11）：52 5A 02 40。这一条把"板子发的到底是
             * 哪一版"从推断变成判据 —— ARM 两种都能解，所以只有流头能证明。 */
            bad += hcheck("W7-v2 softcore stream header = 52 5A 02 40 (ver 2, 64 blocks)",
                          (wantlen >= 8U)
                          && (((const u8 *)g_rvz_words)[0] == 0x52U)
                          && (((const u8 *)g_rvz_words)[1] == 0x5AU)
                          && (((const u8 *)g_rvz_words)[2] == 0x02U)
                          && (((const u8 *)g_rvz_words)[3] == 0x40U));
        }
        hsend("STAT");
        bad += hcheck("W1 STAT fmt=3 after a real RVZ frame",
                      (hfield(" fmt=", &v2) == 0) && (v2 == 3U));

        /* ---- (1c) ★ F2（v1.0.0）：FMT 3 的压缩流**不比 FMT 2 小就不发** ----
         * 近 Nyquist 的假帧（g_host_wave_alt：0/4095 逐点交替）残差位宽拉满，
         * 4*len ≥ 1536 = FMT 2 的 payload 长度 ⇒ 必须回落 FMT 2（1549 B、
         * flags=PACK12、STAT fmt=2），而安静帧仍走 FMT 3（RVZ、fmt=3）。
         * ★ 这不会动摇上面的 rvz 判据：那几帧的压缩流已经被逐点证明过了。 */
        {
            u32 fmtv = 0U, rvzn = 0U, capb;
            u8  f2f;

            g_host_wave_alt = 1U;
            host_fifo_fill(1024U);
            hsend("CAP");
            f2f  = (u8)g_out[10];
            capb = g_tx_bytes;
            hsend("STAT");
            bad += hcheck("F2 near-Nyquist frame: RVZ stream is NOT smaller than FMT2",
                          (hfield(" rvzn=", &rvzn) == 0) && ((rvzn * 4U) >= 1536U));
            bad += hcheck("F2 near-Nyquist FMT3 falls back to FMT2 (1549 B, PACK12, no RVZ)",
                          (capb == (SCOPE_PKT_OVERHEAD + 1536U))
                          && ((f2f & SCOPE_FLAG_PACK12) != 0U)
                          && ((f2f & SCOPE_FLAG_RVZ) == 0U));
            bad += hcheck("F2 STAT fmt=2 after the near-Nyquist fallback",
                          (hfield(" fmt=", &fmtv) == 0) && (fmtv == 2U));

            g_host_wave_alt = 0U;
            host_fifo_fill(1024U);
            hsend("CAP");
            f2f  = (u8)g_out[10];
            capb = g_tx_bytes;
            hsend("STAT");
            bad += hcheck("F2 quiet frame still goes FMT3 (RVZ, smaller than 1536 B)",
                          ((f2f & SCOPE_FLAG_RVZ) != 0U)
                          && (capb < (SCOPE_PKT_OVERHEAD + 1536U))
                          && (hfield(" fmt=", &fmtv) == 0) && (fmtv == 3U));
        }
        hsend("FMT 0");

        /* ---- (2) 三种失败注入 ---- */
        g_host_zip_badcrc = 1U;
        host_fifo_fill(1024U);
        hsend("CAP");
        hsend("STAT");
        bad += hcheck("W7 injected CRC flip -> rvz=badcrc",
                      strstr(g_out, " rvz=badcrc") != NULL);
        g_host_zip_badcrc = 0U;

        g_host_zip_badcmp = 1U;
        host_fifo_fill(1024U);
        hsend("CAP");
        hsend("STAT");
        bad += hcheck("W7 injected sample mismatch (CRC still valid) -> rvz=badcmp",
                      strstr(g_out, " rvz=badcmp") != NULL);
        g_host_zip_badcmp = 0U;

        g_host_zip_len0 = 1U;            /* len = 0：0 个字 = 边界 */
        host_fifo_fill(1024U);
        hsend("CAP");
        hsend("STAT");
        bad += hcheck("W7 len=0 boundary -> rvz=badlen",
                      strstr(g_out, " rvz=badlen") != NULL);
        g_host_zip_len0   = 0U;
        g_host_zip_badlen = RV_ZIP_MAX_WORDS + 1U;   /* 1025 > 结果区上限 */        host_fifo_fill(1024U);
        hsend("CAP");
        hsend("STAT");
        bad += hcheck("W7 len>RV_ZIP_MAX_WORDS boundary -> rvz=badlen",
                      strstr(g_out, " rvz=badlen") != NULL);
        g_host_zip_badlen = 0U;

        /* ---- (3) 解压器的 5 个负码（直接喂合成的坏流，不经过硬件路径）---- */
        {
            u8  z[16];
            u16 y[4];
            int r1, r2, r3, r4, r5;

            memset(z, 0, sizeof z);
            z[0] = 0x52U; z[1] = 0x5AU; z[2] = 0x01U; z[3] = 0x20U;
            z[4] = 0x00U; z[5] = 0x04U;              /* N = 1024 */
            y[0] = 0U;
            z[0] = 0x00U;                            /* 魔数坏 */
            r1 = rvz_decode(z, 8U, y, RV_ZIP_NS_REQUIRED);
            z[0] = 0x52U; z[2] = 0x03U;              /* 版本坏（0x02 现在是合法 v2） */
            r2 = rvz_decode(z, 8U, y, RV_ZIP_NS_REQUIRED);
            z[2] = 0x01U; z[3] = 0x1FU;              /* 块数坏 */
            r3 = rvz_decode(z, 8U, y, RV_ZIP_NS_REQUIRED);
            z[3] = 0x20U; z[4] = 0x00U; z[5] = 0x02U;   /* 头里的 N=512 != 1024 */
            r4 = rvz_decode(z, 8U, y, RV_ZIP_NS_REQUIRED);
            z[4] = 0x00U; z[5] = 0x04U; z[8] = 0x0FU;   /* 块位宽 15 > 14 */
            r5 = rvz_decode(z, 9U, y, RV_ZIP_NS_REQUIRED);
            bad += hcheck("W7 rvz_decode reports -1..-5 (magic/ver/blocks/len/width)",
                          (r1 == -1) && (r2 == -2) && (r3 == -3)
                          && (r4 == -4) && (r5 == -5));
        }

        /* ---- (3b) v2 解码路径（规格 §11）：分派 / 互解 / 逃逸块 / 全零块 / 负码 ----
         * 假软核现在发的是 v2 流（host_zip_freeze → rvz2_encode），所以上面那些
         * "rvz=ok" 判据走的已经是 rvz_decode_v2()。这里再把单点边界钉死：
         *   · 同一批 tri100 样本，v1 流（792 B）与 v2 流（448 B）都解回原值；
         *   · dc：首块 w=12 ⇒ 逃逸块 H=0x8C、24 B 原值、其余 63 个块头全 0、共 96 B；
         *   · 全 0：64 个块头全 0（bits=0），8+64 = 72 B；
         *   · 负码 -1..-5 在 v2 侧逐条成立（含逃逸位宽 != 12、块头保留位 != 0）。 */
        {
            u8  vb[2048];
            u8  z2[16];
            u16 vv[RV_ZIP_NS_REQUIRED];
            u16 vd[RV_ZIP_NS_REQUIRED];
            u16 vd1[RV_ZIP_NS_REQUIRED];
            u32 i, n1, n2, okc = 1U, okz = 1U;
            int c1, c2, c3, c4, c5, c6, c7;

            for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                u32 t = i % 100U;
                u32 h = (t < 50U) ? t : (100U - t);

                vv[i] = (u16)(200U + ((3600U * h) / 50U));
            }
            n1 = rvz_encode(vv, RV_ZIP_NS_REQUIRED, vb, (u32)sizeof vb);
            if ((n1 == 0U) || (rvz_decode(vb, n1, vd1, RV_ZIP_NS_REQUIRED) != 0)) {
                okc = 0U;
            }
            n2 = rvz2_encode(vv, RV_ZIP_NS_REQUIRED, vb, (u32)sizeof vb);
            if ((n2 == 0U) || (rvz_decode(vb, n2, vd, RV_ZIP_NS_REQUIRED) != 0)) {
                okc = 0U;
            }
            for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                if ((vd[i] != vv[i]) || (vd1[i] != vv[i])) { okc = 0U; }
            }
            bad += hcheck("W7-v2 v1/v2 cross: tri100 792 B (v1) / 448 B (v2) both decode back",
                          (okc != 0U) && (n1 == 792U) && (n2 == 448U));

            for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) { vv[i] = 2048U; }
            n2 = rvz2_encode(vv, RV_ZIP_NS_REQUIRED, vb, (u32)sizeof vb);
            if ((n2 != 96U) || (vb[8] != 0x8CU)) { okz = 0U; }
            for (i = 1U; i < RVZ2_BLOCKS; i++) {         /* 后面 63 个块头 bits=0 */
                if (vb[32U + i] != 0x00U) { okz = 0U; }
            }
            if (rvz_decode(vb, n2, vd, RV_ZIP_NS_REQUIRED) != 0) { okz = 0U; }
            for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                if (vd[i] != 2048U) { okz = 0U; }
            }
            for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) { vv[i] = 0U; }
            n2 = rvz2_encode(vv, RV_ZIP_NS_REQUIRED, vb, (u32)sizeof vb);
            if ((n2 != 72U) || (vb[8] != 0x00U)) { okz = 0U; }
            for (i = 8U; i < 72U; i++) {
                if (vb[i] != 0x00U) { okz = 0U; }
            }
            bad += hcheck("W7-v2 escape block (H=0x8C / 24 B raw / 96 B) + zero block (72 B)",
                          okz != 0U);

            for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                vv[i] = (u16)((i * 4U) & 0xFFFU);
            }
            n2 = rvz2_encode(vv, RV_ZIP_NS_REQUIRED, vb, (u32)sizeof vb);
            memcpy(z2, vb, 16U); z2[0] = 0x00U;                    /* 魔数 */
            c1 = rvz_decode(z2, n2, vd, RV_ZIP_NS_REQUIRED);
            memcpy(z2, vb, 16U); z2[2] = 0x03U;                    /* 版本 */
            c2 = rvz_decode(z2, n2, vd, RV_ZIP_NS_REQUIRED);
            memcpy(z2, vb, 16U); z2[3] = 0x20U;                    /* 块数 */
            c3 = rvz_decode(z2, n2, vd, RV_ZIP_NS_REQUIRED);
            memcpy(z2, vb, 16U); z2[4] = 0x00U; z2[5] = 0x02U;     /* N=512 */
            c4 = rvz_decode(z2, n2, vd, RV_ZIP_NS_REQUIRED);
            memcpy(z2, vb, 16U); z2[8] = 0x0AU;                    /* 非逃逸 w=10 */
            c5 = rvz_decode(z2, n2, vd, RV_ZIP_NS_REQUIRED);
            memcpy(z2, vb, 16U); z2[8] = 0x8BU;                    /* 逃逸 w=11 */
            c6 = rvz_decode(z2, n2, vd, RV_ZIP_NS_REQUIRED);
            memcpy(z2, vb, 16U); z2[8] = 0x10U;                    /* 块头保留位 */
            c7 = rvz_decode(z2, n2, vd, RV_ZIP_NS_REQUIRED);
            bad += hcheck("W7-v2 rvz_decode reports -1..-5 (+escape width, +reserved bits)",
                          (c1 == -1) && (c2 == -2) && (c3 == -3) && (c4 == -4)
                          && (c5 == -5) && (c6 == -5) && (c7 == -5));
        }

        /* ---- (4) 规格 §9（v1）/ §11.5（v2）的 5 组向量：打印 `name len crc32hex` ----
         * 格式与 Python（sim/gen_rv_zip.py）**完全一致**：空格分隔、len = 字节数、
         * CRC 小写 8 位十六进制。v1 的 5 行与 sim/zip_vectors.txt 逐行对拆；
         * v2 的 5 行（前缀 `v2-`）与 gen_rv_zip.py --selftest 打出来的那 5 行对拆，
         * 而且这里把 len+CRC32 直接钉成常量 —— 软核程序（prog_zip.hex）在
         * tb_rv_zip_prog 里逐字比对过 Python，所以这条判据同时钉住了三边。
         * 同时自己做一遍 encode→decode 往返：C 侧自洽，Python 侧只要字节一致就等价。 */
        {
            u8  vb[2048];
            u8  vb2[2048];
            u16 vv[RV_ZIP_NS_REQUIRED];
            u16 vd[RV_ZIP_NS_REQUIRED];
            u32 k, i, nb, cc, nb2, cc2, s, ok5 = 1U, ok5b = 1U;
            static const u32 v2_want_len[5] = {
                80U, 112U, 448U, 1608U, 96U
            };
            static const u32 v2_want_crc[5] = {
                0xFEDAC5EBUL, 0x9E4289BAUL, 0x146B7B0DUL, 0x45EF8D4CUL,
                0xEBB0CFC4UL
            };

            for (k = 0U; k < 5U; k++) {
                switch (k) {
                case 0U:                             /* ramp   = (i*4) & 0xFFF */
                    for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                        vv[i] = (u16)((i * 4U) & 0xFFFU);
                    }
                    break;
                case 1U:                             /* square = 200 / 3800 */
                    for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                        vv[i] = (u16)((i < 512U) ? 200U : 3800U);
                    }
                    break;
                case 2U:                             /* tri100：100 点三角 */
                    for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                        u32 t = i % 100U;
                        u32 h = (t < 50U) ? t : (100U - t);

                        vv[i] = (u16)(200U + ((3600U * h) / 50U));
                    }
                    break;
                case 3U:                             /* lcg：种子 1664525 */
                    s = 1664525U;
                    for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                        s = (s * 1103515245U) + 12345U;
                        vv[i] = (u16)((s >> 16) & 0xFFFU);
                    }
                    break;
                default:                             /* dc = 2048 */
                    for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) { vv[i] = 2048U; }
                    break;
                }
                nb = rvz_encode(vv, RV_ZIP_NS_REQUIRED, vb, (u32)sizeof vb);
                cc = crc32_le(vb, nb);
                printf("%s %u %08x\n", vec_name[k], (unsigned)nb, (unsigned)cc);
                if ((nb == 0U)
                    || (rvz_decode(vb, nb, vd, RV_ZIP_NS_REQUIRED) != 0)) {
                    ok5 = 0U;
                } else {
                    for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                        if (vd[i] != vv[i]) { ok5 = 0U; }
                    }
                }
                nb2 = rvz2_encode(vv, RV_ZIP_NS_REQUIRED, vb2, (u32)sizeof vb2);
                cc2 = crc32_le(vb2, nb2);
                printf("v2-%s %u %08x\n", vec_name[k], (unsigned)nb2, (unsigned)cc2);
                if ((nb2 != v2_want_len[k]) || (cc2 != v2_want_crc[k])
                    || (rvz_decode(vb2, nb2, vd, RV_ZIP_NS_REQUIRED) != 0)) {
                    ok5b = 0U;
                } else {
                    for (i = 0U; i < RV_ZIP_NS_REQUIRED; i++) {
                        if (vd[i] != vv[i]) { ok5b = 0U; }
                    }
                }
            }
            bad += hcheck("W7 spec-9 vectors: 5 lines + encode/decode round-trip",
                          ok5 != 0U);
            bad += hcheck("W7-v2 spec-11.5 vectors: 5 lines match Python (len+CRC32) + round-trip",
                          ok5b != 0U);
        }

        /* ---- (5) NS != 1024：tap 根本不会冻结 ⇒ rvz=skip（规格 §3.2 的前提）---- */
        host_fifo_fill(512U);
        hsend("NS 512");
        hsend("CAP");
        hsend("STAT");
        bad += hcheck("W7 NS != 1024 -> rvz=skip", strstr(g_out, " rvz=skip") != NULL);
        hsend("NS 1024");

        /* ---- (6) 老位流：idx33 读 0 ⇒ rvz=none，且**只有那一次探针读** ---- */
        g_host_zip_ver = 0U;
        rvz_feat_forget();
        ops0 = g_host_zip_ops;
        host_fifo_fill(1024U);
        hsend("CAP");
        hsend("STAT");
        bad += hcheck("W7 old bitstream (idx33=0) -> rvz=none rvzn=0 rvzc=0 rvzf=0",
                      (strstr(g_out, " rvz=none") != NULL)
                      && (strstr(g_out, " rvzn=0") != NULL)
                      && (strstr(g_out, " rvzc=00000000") != NULL)
                      && (strstr(g_out, " rvzf=0") != NULL));
        bad += hcheck("W7 old bitstream: idx26..33 read exactly once (the idx33 probe)",
                      (g_host_zip_ops - ops0) == 1U);
        /* ★ v3.3（W1）：**FMT 3 在没有压缩流时必须回落 FMT 2**（协议 §3.7）。
         * 这里就是"老位流（idx33=0）"这个最常用的现场：用户敲了 FMT 3，位流没有
         * W7 ⇒ 不能发空 payload，也不能假装成功；发 FMT 2（1536 B）并让 STAT 的
         * fmt= 报 2。判据逐位看 flags 与帧长，不看字符串。 */
        hsend("FMT 3");
        host_fifo_fill(1024U);
        hsend("CAP");
        {
            u32 fv2 = 0U;
            u8 f2b = (u8)g_out[10];

            bad += hcheck("W1 FMT3 without W7 falls back to FMT2 (bit3 set, 1536 B)",
                          ((f2b & SCOPE_FLAG_PACK12) != 0U)
                          && ((f2b & SCOPE_FLAG_RVZ) == 0U)
                          && (g_tx_bytes == (SCOPE_PKT_OVERHEAD + 1536U)));
            hsend("STAT");
            bad += hcheck("W1 STAT fmt=2 after the FMT3->FMT2 fallback",
                          (hfield(" fmt=", &fv2) == 0) && (fv2 == 2U));
        }
        hsend("FMT 0");
        g_host_zip_ver = RV_ZIP_VER_MAGIC;
        rvz_feat_forget();

        /* ---- (7) RVLOAD 的词源标签 img=<builtin|hex|dispatch>（只追加字段）----
         * ★ v1.4.1（C.1）：`zip` 这个词源退役了 —— 它那条判据改成"必须明确 501"。 */
        hsend("RVLOAD");
        bad += hcheck("RVLOAD img= tag: builtin", strstr(g_out, " img=builtin") != NULL);
        hsend("RVLOAD 00000013 00100093");
        bad += hcheck("RVLOAD img= tag: hex", strstr(g_out, " img=hex") != NULL);
        hsend("RVLOAD dispatch");
        {
            char zneedle[48];

            (void)snprintf(zneedle, sizeof zneedle, " words=%u cnt=%u",
                           (unsigned)RV_DISPATCH_WORDS, (unsigned)RV_DISPATCH_WORDS);
            bad += hcheck("RVLOAD dispatch loads the resident dispatcher (img=dispatch)",
                          (g_last_rc == 0U)
                          && (strstr(g_out, " img=dispatch") != NULL)
                          && (strstr(g_out, "featver=0x46540003") != NULL)
                          && (strstr(g_out, zneedle) != NULL));
        }
        /* ★ v1.4.1（C.1）：退役不是"删掉词源"就完事 —— 老脚本还在打 `RVLOAD zip`，
         * 它必须收到**明确的 501 + 该用哪个**，而不是 500（"我没载入"）或 400。 */
        hsend("RVLOAD zip");
        bad += hcheck("C1 RVLOAD zip is retired -> 501 not_impl with a pointer",
                      (g_last_rc == (u32)ERR_NOT_IMPL)
                      && (hout_has("retired") != 0)
                      && (hout_has("RVLOAD dispatch") != 0));
        hsend("RVLOAD");                 /* 还原内置载入镜像（留给 housekeeping） */

        /* ---- (8) ★ v1.3.0（P0-1）：**"位流有能力" ≠ "镜像在"** ------------------
         * 2026-12-02 真板：位流有 W7 窗口、软核却在跑 `RVLOAD deep` 的深包络镜像
         * ⇒ 每一条 1024 点取帧命令都 arm tap、然后白等满 RVZ_SPIN ≈222 ms 才判 skip。
         * 这一节把两件事各钉一条，用量都是假模型自己的计数（不看字符串猜）：
         *   ① deep 镜像在跑 ⇒ CAP 之后 rvz=skip，且 **tap 武装次数 = 0**、
         *      idx26..33 的**读**一次都不多（与"老位流一个字节都不碰"同一把尺子）；
         *   ② 再 `RVLOAD zip` ⇒ 同一条 CAP 立刻回到 rvz=ok ⇒ 缓存失效真的生效
         *      （不清缓存的话这里会永远停在 skip —— 正是 P0-1 要防的第二种回归）。 */
        {
            u32 arms0, arms1, ops1, w2 = 0U, tasks0;

            hsend("RVLOAD deep");        /* featver 变成 0x46540002 = 深包络镜像 */            bad += hcheck("P0-1 RVLOAD deep publishes featver=0x46540002",
                          (g_last_rc == 0U)
                          && (strstr(g_out, "featver=0x46540002") != NULL));
            arms0 = g_host_tap_arms;
            host_fifo_fill(1024U);
            hsend("CAP");                /* 第一次：缓存刚被 RVLOAD 清空 ⇒ 会探一次 idx33 */
            hsend("STAT");
            bad += hcheck("P0-1 W7 bitstream + deep image: CAP reports rvz=skip",
                          strstr(g_out, " rvz=skip") != NULL);
            bad += hcheck("P0-1 deep image: the RVZ tap is NEVER armed (0 arms)",
                          g_host_tap_arms == arms0);
            bad += hcheck("P0-1 deep image: rvzn/rvzc/rvzf stay 0 (no fake numbers)",
                          (hfield(" rvzn=", &w2) == 0) && (w2 == 0U)
                          && (hfield(" rvzf=", &w2) == 0) && (w2 == 0U)
                          && (strstr(g_out, " rvzc=00000000") != NULL));
            /* 探针只许发生一次：判定缓存住之后，后面的帧一个 W7 寄存器都不读 */
            ops1 = g_host_zip_ops;
            host_fifo_fill(1024U);
            hsend("CAP");
            hsend("STAT");
            bad += hcheck("P0-1 deep image: still rvz=skip on the 2nd frame",
                          strstr(g_out, " rvz=skip") != NULL);
            bad += hcheck("P0-1 deep image: after the probe idx26..33 is not touched again",
                          g_host_zip_ops == ops1);

            /* ★★ v1.4.1（B.1/B2）：换成**常驻分派器 + bit4** ⇒ 同一条 CAP 必须回到
             * rvz=ok，而且必须是**任务字那条路**跑出来的。这一步同时钉三件事：
             *   ① P0-1 的缓存失效（deep 那份 NOIMG 判定必须被忘掉）；
             *   ② B.1 的顺序（arm → 帧冻结（drain 完）→ 写 idx79 → 等 ACK）——
             *      假分派器只在"有冻结帧且任务字到达"时才压，顺序错就压不出来；
             *   ③ 帧流里**不许**多一个 ASCII 字节（quiet 路径；多一行就会把
             *      2061 B 的帧算成 2061+ 而 CRC 崩）。
             * ★ caps.bit4 是硬条件：core_v13/v14 的邮箱寄存器在、软核够不着，
             *   那时 rv_img_zip_mode 必须回 0（走 NOIMG/skip，而不是等 ACK 超时）。 */
            g_host_rtl_caps = (15U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                            | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT | RTL_CAP_RV_TASK_OK;
            hsend("RVLOAD dispatch");    /* 换镜像 ⇒ 旧判定必须失效 */
            bad += hcheck("B1 RVLOAD dispatch publishes featver=0x46540003 (img=dispatch)",
                          (g_last_rc == 0U)
                          && (strstr(g_out, "featver=0x46540003") != NULL)
                          && (strstr(g_out, " img=dispatch") != NULL));
            arms1  = g_host_tap_arms;
            tasks0 = g_host_task_runs;
            hsend("FMT 1");              /* 二进制 LE16 = 2061 B/帧：好数，能当尺子 */
            host_fifo_fill(1024U);
            hsend("CAP");
            w2 = g_tx_bytes;             /* 这一条命令发了多少字节（下一句 STAT 会重算） */
            hsend("STAT");
            bad += hcheck("B2 dispatcher + bit4: same CAP is back to rvz=ok (cache invalidated)",
                          strstr(g_out, " rvz=ok") != NULL);
            bad += hcheck("B1 exactly ONE RVZ task posted for one frame",
                          g_host_task_runs == (tasks0 + 1U));
            bad += hcheck("B1 the tap is armed exactly once again",
                          g_host_tap_arms == (arms1 + 1U));
            bad += hcheck("B1 the task-word path writes NOTHING into the frame stream",
                          w2 == (SCOPE_PKT_OVERHEAD + (SCOPE_NS_MAX * 2U)));
            bad += hcheck("B1 one task word per frame (no duplicate for the same frame)",
                          g_host_rv_task_writes != 0U);
            /* A.2：`STAT denv=` 必须说"分派器在位"，而不是 `none`。
             * （桶数要是 0：这一段还没跑过 FMT 6。） */
            bad += hcheck("A2 STAT denv= says dispatch (not none) under the dispatcher",
                          strstr(g_out, " denv=dispatch/") != NULL);

            hsend("RVLOAD");             /* 还原内置载入镜像（featver 0x46540001） */
            g_host_rtl_caps = 0U;
            hsend("FMT 0");              /* 还原这一段开头的格式（文本） */
        }

        /* ---- (9) ★ v1.4.2（J.1）：`0x46540001` ≠ "会压缩" ----
         * 内置 FEATX 镜像（145 字）也发布 0x46540001，但它没有 zip 体、永远不会发布
         * idx30。老判据只看 featver ⇒ `RVLOAD`（给 FEATX 用）之后每个 1024 点取帧
         * 都会 arm tap 再白等 RVZ_SPIN（≈200 ms/帧）才 skip —— v1.2.0 那个病的入口
         * 换成了 `RVLOAD` + `CAP`。
         * 三条判据各自可观测（顺序就是"越早越便宜"）：
         *   ① STAT rvz=skip；② tap **一次都没武装**；③ rvzs 全 0（这条路上从不读 idx32）。 */
        {
            u32 arms_j;

            hsend("RVLOAD");             /* 145 字，featver 0x46540001 */
            bad += hcheck("J1 the builtin image really is 145 words",
                          (g_last_rc == 0U) && (strstr(g_out, "words=145") != NULL));
            arms_j = g_host_tap_arms;
            host_fifo_fill(1024U);
            hsend("CAP");
            hsend("STAT");
            bad += hcheck("J1 builtin image (145 words) is NOT a zip image: rvz=skip",
                          strstr(g_out, " rvz=skip") != NULL);
            bad += hcheck("J1 builtin image: the RVZ tap is NEVER armed (0 arms)",
                          g_host_tap_arms == arms_j);
            bad += hcheck("J1 builtin image: rvzs=00000000 (idx32 was never read)",
                          strstr(g_out, " rvzs=00000000") != NULL);
        }

        /* ---- (10) ★ v1.4.2（M.4a）：分派器"装死" —— quiet 路径唯一的失败面 ----
         * 帧已经取完、正在发帧流；此时投任务字、等 ACK 会超时（20 ms）。
         * 三条判据：帧**仍完整发出**（2061 B，说明一个 ASCII 都没插进去）、
         * rvz=skip、`rvzs` 的 bit31 置位（0x8000_0000|错误码，正常 idx32 值 bit31 恒 0）。 */
        {
            u32 nb;

            g_host_rtl_caps = (15U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                            | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT | RTL_CAP_RV_TASK_OK;
            hsend("RVLOAD dispatch");
            g_host_rv_ack_dead = 1U;
            hsend("FMT 1");
            host_fifo_fill(1024U);
            hsend("CAP");
            nb = g_tx_bytes;
            hsend("STAT");
            bad += hcheck("M4a dead dispatcher: the frame still goes out intact (2061 B)",
                          nb == (SCOPE_PKT_OVERHEAD + (SCOPE_NS_MAX * 2U)));
            bad += hcheck("M4a dead dispatcher: rvz=skip (not ok / not badcmp)",
                          strstr(g_out, " rvz=skip") != NULL);
            bad += hcheck("M4a dead dispatcher: rvzs bit31 set (error code, not idx32)",
                          strstr(g_out, " rvzs=8000") != NULL);
            bad += hcheck("M4a dead dispatcher: no stale rvzn/rvzc left behind",
                          (strstr(g_out, " rvzn=0 ") != NULL)
                          && (strstr(g_out, " rvzc=00000000") != NULL));
            g_host_rv_ack_dead = 0U;
        }

        /* ---- (11) ★ v1.4.2（M.4b/M.4c）：分派器下另外两个前置判据 ----
         * M.4b：分派器 + **bit4=0**（core_v13/v14 的真实状态）⇒ `denv=none`
         *       （FMT 6 会 501，所以这里报 dispatch 就是骗人）。
         * M.4c：分派器 + bit4 + **没有冻结记录** ⇒ FMT 6 回 500（不是 503），且不发帧。 */
        g_host_rtl_caps = (14U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                        | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT;   /* 没 bit4 */
        hsend("STAT");
        bad += hcheck("M4b dispatcher + bit4=0: STAT denv=none (FMT6 would 501)",
                      strstr(g_out, " denv=none/") != NULL);
        g_host_rtl_caps = (15U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                        | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT | RTL_CAP_RV_TASK_OK;
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);      /* 收掉任何冻结记录 */
        {
            u32 fr1 = g_frames;

            hsend("FMT 6");
            hsend("CAP");
            bad += hcheck("M4c dispatcher + bit4 + no frozen record: FMT6 -> 500 hw_fail",
                          (g_last_rc == (u32)ERR_HW)
                          && (hout_has("no frozen record") != 0));
            bad += hcheck("M4c ... and it sends no frame at all", g_frames == fr1);
        }
        g_host_rtl_caps = 0U;

        /* ---- (12) ★ v1.4.2（M.5）：`STAT` 自描述一致性 ----
         * `featver` 与 `denv` 是同一件事的两面（`deep_env_hdr()` 与 `rv_img_zip_mode()`
         * 各判一半），三份镜像各钉一次：builtin→none / deep→img / dispatch+bit4→dispatch。
         * 任何一处漂移都会让现场看到"featver 说能跑、denv 说没有"这种自相矛盾。 */
        {
            int okb, okd, okx;

            hsend("RVLOAD");
            hsend("STAT");
            okb = (strstr(g_out, " featver=0x46540001") != NULL)
               && (strstr(g_out, " denv=none/") != NULL);
            hsend("RVLOAD deep");
            hsend("STAT");
            okd = (strstr(g_out, " featver=0x46540002") != NULL)
               && (strstr(g_out, " denv=img/") != NULL);
            g_host_rtl_caps = (15U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                            | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT | RTL_CAP_RV_TASK_OK;
            hsend("RVLOAD dispatch");
            hsend("STAT");
            okx = (strstr(g_out, " featver=0x46540003") != NULL)
               && (strstr(g_out, " denv=dispatch/") != NULL);
            g_host_rtl_caps = 0U;
            bad += hcheck("M5 STAT featver <-> denv agree for all three images",
                          (okb != 0) && (okd != 0) && (okx != 0));
            hsend("RVLOAD");             /* 还原内置镜像给后面的 housekeeping */
        }
    }
#endif /* SCOPE_RVZIP_EN */

    /* =========================================================================
     * v3.4（W4）：`FMT 4` + `CAP` = 深存储记录（idx65..70）
     * 假 deep_mem 见 §3a：arm 锁存 pre/post、force 立刻 done、回读图案
     * ((addr*7)&0xFFF)<<4。锁四件事：
     *   ① FMT 域扩到 0..4（FMT 5 在 W5A 里单独验，FMT 6 在 J1 段里验，
     *      域外仍是 7 ⇒ 400），FMT 4 被接受；
     *   ② `PRE 2` ⇒ pre=2048、post=1024 ⇒ n=3072 = **3 帧**，逐帧 2061 B（FMT 1 帧型）；
     *   ③ 帧体逐点等于 idx68/69 的回读值（证明走的是深存储通道，不是 g_samp 残留）；
     *   ④ 收尾行 `# DEEP n=3072 frames=3`；老位流（无 W4 寄存器面）⇒ 501。
     * ====================================================================== */
    {
        u32 f, j, k, okpay = 1U, tx_want, s0, s1, sq0;
        const u32 fsz = SCOPE_PKT_OVERHEAD + (SCOPE_NS_MAX * 2U);   /* 2061 */

        hsend("TRG 0");
        hsend("NS 1024");
        hsend("ENV 0");
        hsend("FMT 4");
        bad += hcheck("W4 FMT 4 accepted (deep record mode)",
                      (g_last_rc == 0U) && (strstr(g_out, "# OK FMT 4") != NULL));
        hsend("FMT 7");
        bad += hcheck("W4 FMT 7 rejected (FMT domain 0..6)",
                      g_last_rc == (u32)ERR_BAD_ARG);
        host_fifo_fill(1024U);
        hsend("PRE 2");
        bad += hcheck("W4 PRE 2 remembers the 2-frame pre-trigger depth", g_pre == 2U);
        hsend("FMT 4");
        /* ★ A6：深存储的 pre 现在是**硬要求**（攒不够就 503）。PRE 2 ⇒ pre=2048
         * 个历史点 = 2 个 FIFO 深度 ⇒ 假模型必须能回放两帧（HOST_SRC_MAX=2048），
         * 否则 deep_capture 会诚实地报 deep_short。 */
        host_fifo_fill(2048U);
        sq0 = g_seq;
        hsend("CAP");
        tx_want = 3U * fsz;
        bad += hcheck("W4 CAP+FMT4 ends with '# DEEP n=3072 frames=3'",
                      hout_has("# DEEP n=3072 frames=3") != 0);
        bad += hcheck("W4 CAP+FMT4 sends (pre+post)/1024 = 3 packets of FMT1 size",
                      (g_tx_bytes >= tx_want) && (g_tx_bytes <= (tx_want + 80U)));
        /* 帧体逐点：payload 起点 = 帧基址 + 11（13 B 头尾里的 11 B 头） */
        for (f = 0U; (f < 3U) && (okpay != 0U); f++) {
            for (j = 0U; j < SCOPE_NS_MAX; j++) {
                u32 off = (f * fsz) + 11U + (2U * j);
                u32 code = (u32)(u8)g_out[off] | ((u32)(u8)g_out[off + 1U] << 8);

                k = (f * SCOPE_NS_MAX) + j;
                if (code != ((k * 7U) & 0xFFFU)) { okpay = 0U; break; }
            }
        }
        bad += hcheck("W4 deep frames carry mem[addr] verbatim (idx68/69 readback)",
                      okpay != 0U);
        s0 =  (u32)(u8)g_out[3] | ((u32)(u8)g_out[4] << 8)
            | ((u32)(u8)g_out[5] << 16) | ((u32)(u8)g_out[6] << 24);
        s1 =  (u32)(u8)g_out[fsz + 3U] | ((u32)(u8)g_out[fsz + 4U] << 8)
            | ((u32)(u8)g_out[fsz + 5U] << 16) | ((u32)(u8)g_out[fsz + 6U] << 24);
        bad += hcheck("W4 deep frames increment seq (frame0 = old seq, frame1 = +1)",
                      (s0 == sq0) && (s1 == (sq0 + 1U)));
        /* 老位流：idx65..70 没译码 ⇒ 探针读回 0 ⇒ 必须 501，而不是发垃圾帧 */
        g_host_deep_present = 0U;
        host_fifo_fill(1024U);
        hsend("CAP");
        bad += hcheck("W4 CAP+FMT4 without the W4 register file -> 501 not_impl",
                      g_last_rc == (u32)ERR_NOT_IMPL);
        g_host_deep_present = 1U;

        /* ★ A6（v1.0.0）：预触发排水**不足**必须报错，不许 arm/回 OK。
         * host_fifo_fill(0) 同时清空 FIFO 与回放源 ⇒ 一个历史样本都攒不到。 */
        host_fifo_fill(0U);
        hsend("CAP");
        bad += hcheck("A6 pre-trigger underrun -> 503 deep_short (no arm, no OK)",
                      (g_last_rc == (u32)ERR_TIMEOUT)
                      && (strstr(g_out, "deep_short") != NULL)
                      && (strstr(g_out, "pre_have=0") != NULL));

        /* 修复夹具（不是固件行为）：上一条 CAP 把回放源清空了，若紧接着 PRE 1，
         * frame_grab 会武装 W7 tap 却一个样本也弹不出来 ⇒ 假软核留着一个"已武装
         * 但没录满"的 tap，后面 ETS 扫描一弹样本就发布，撞上"ETS 期间不武装"的
         * 判据。补一帧数据让 PRE 1 正常收敛。 */
        host_fifo_fill(1024U);
        hsend("FMT 1");                  /* 还原，后面的 housekeeping 用 */
        hsend("PRE 1");
    }

    /* =========================================================================
     * v3.11（J1）：`FMT 6` + `CAP` = 全深度 MIN/MAX 包络（软核扫、1024 个桶）
     * 假硬件见 §3a：idx16 写 = 一次记录区读、idx17 = ((k*7)&0xFFF)<<4（与 idx69
     * 同一个图案）；"假软核"（host_deep_serve）按描述字算 1024 个桶、发布到
     * rv_zip 的结果区。这一节钉住 8 件事：
     *   ① FMT 域 0..6：`FMT 6` 被接受、`FMT 7` 仍 400（`FMT 7` 的两条在 W1/W4 段）；
     *   ② 没有深包络镜像（featver != 0x46540002）⇒ **501**，不发帧；
     *   ③ 没有 idx20 魔术（老位流）⇒ **501**，不发帧；
     *   ④ 记录**没冻结**（done=0）⇒ **500**（不是 503：这不是等超时）；
     *   ⑤ `RVLOAD deep` 能灌进镜像并发布 featver=0x46540002；
     *   ⑥ 正常：**2 帧** ENV（各 2061 B = PKT_MAX）+ 收尾行
     *      `# DEEP_ENV buckets=1024 n=<n> groups=<G> min=.. max=..`；
     *   ⑦ 逐桶逐点：payload 的 (min,max) == 假记录区同桶的 min/max（n=3072 ⇒ G=3，
     *      然后伪造成满环 depth=0 ⇒ n=131072、G=128 再验一次——这是"全深度"那档，
     *      固件从 idx70 的 17 位回绕里还原出 131072）；
     *   ⑧ `STAT denv=img/1024`、一次 CAP 只扫一次（描述字 seq 递增）。
     * ====================================================================== */
    {
        u32 fv = 0U, f, i, b, mn, mx, w, okpay = 1U, sq0, scans0, pub0, fr0, len0;
        const u32 fsz = (SCOPE_PKT_OVERHEAD + (SCOPE_NS_MAX * 2U));   /* 2061 */
        char line[128];

        hsend("TRG 0");
        hsend("NS 1024");
        hsend("ENV 0");

        /* ---- ① FMT 6 在域内 ---- */
        hsend("FMT 6");
        bad += hcheck("J1 FMT 6 accepted (full-depth envelope)",
                      (g_last_rc == 0U) && (strstr(g_out, "# OK FMT 6") != NULL));

        /* ---- ②b ★ v1.4.0（B1）最难的那条：镜像在、但位流的 **bit4=0** ----
         * 这就是 core_v13/v14 的真实状态：`idx79/80` 的**寄存器**在（PS 侧读写都好），
         * 但 `board/soc_bus.sv` 的 `mmio_idx = addr[7:2]` 只有 6 位 ⇒ 软核永远
         * 产生不了 79/80 ⇒ 写任务字下去没有软核会认。
         * 固件必须在**写之前**就判出来并回 501；否则它写下去、等 20 ms、回 503，
         * 现场会把 503 当成"软核挂了"去查一个不存在的问题。
         * 判据：featver=分派器 + caps.bit4=0 ⇒ 501，且**一个字节都不许写进 idx79**。 */
        /* ① v1.4.0：`RVLOAD dispatch` 能把常驻分派器装进去并发布 featver=0x46540003
         *    （镜像是**一次装载**的，之后换功能只写 idx79） */
        hsend("RVLOAD dispatch");
        bad += hcheck("B1 RVLOAD dispatch publishes featver=0x46540003 (img=dispatch)",
                      (g_last_rc == 0U)
                      && (strstr(g_out, "featver=0x46540003") != NULL)
                      && (strstr(g_out, " img=dispatch") != NULL));
        g_host_rtl_caps = (14U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                        | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT;   /* 有 bit1，没 bit4 */
        /* 先造一份**冻结记录**：`deep_env_capture()` 的顺序是
         *   ①idx20 魔术 → ②featver → ③**记录必须已冻结** → ④n → ⑤描述字/邮箱，
         * 不先冻结就会先撞 500（那样测不到 bit4 这道门）。 */
        host_fifo_fill(1024U);
        hsend("FMT 4");
        host_fifo_fill(2048U);
        hsend("CAP");
        host_fifo_fill(1024U);
        g_host_rv_task_writes = 0U;
        hsend("FMT 6");
        hsend("CAP");
        bad += hcheck("B1 dispatcher image + caps.bit4=0 -> 501 not_impl (no silent 503)",
                      (g_last_rc == (u32)ERR_NOT_IMPL)
                      && (hout_has("CPU-reachable") != 0));
        bad += hcheck("B1 the refusal happens BEFORE writing idx79 (0 writes)",
                      g_host_rv_task_writes == 0U);

        /* ---- ②c ★ v1.4.1（B.1/A.2）：同一颗位流、把 bit4 补上 ⇒ 任务字那条路
         * 必须**真的跑完**，而且 STAT 必须说 `dispatch/1024`。
         * 这两条正是 v1.4.0 交出去的两个缺口：
         *   · 分派器下 FMT 6 走邮箱（这里由假分派器的 task 2 服务）；
         *   · `denv=` 只会说 none（A.2 的三态头修的就是它）。
         * ★ 记录还冻结着（上一个 501 没有动它），所以直接再跑一次 FMT 6。 */
        g_host_rtl_caps = (15U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                        | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT | RTL_CAP_RV_TASK_OK;
        host_fifo_fill(1024U);
        hsend("FMT 6");
        hsend("CAP");
        bad += hcheck("B1 dispatcher + bit4: FMT6 CAP rc=0 (task 2 really ran)",
                      g_last_rc == 0U);
        bad += hcheck("B1 dispatcher + bit4: FMT6 CAP -> 1024 buckets via task 2",
                      hout_has("# DEEP_ENV buckets=1024") != 0);
        hsend("STAT");
        bad += hcheck("A2 STAT denv=dispatch/1024 after a real envelope run",
                      strstr(g_out, " denv=dispatch/1024") != NULL);
        bad += hcheck("A2 STAT denv= no longer claims img under the dispatcher",
                      strstr(g_out, " denv=img/") == NULL);

        g_host_rv_img = 1U;                 /* 还原内置镜像：紧接的 ② 要靠它回 501 */
        host_rv_serve();                    /* 同上：让 idx55 立刻回到 FEATVER_LOADED */
        g_host_rtl_caps = 0U;
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);   /* 收尾：不留冻结记录 */
        hsend("FMT 6");

        /* ---- ② 镜像没载入（现在是内置 FEATX 镜像）⇒ 501 ---- */
        host_fifo_fill(1024U);
        fr0 = g_frames;
        hsend("CAP");
        bad += hcheck("J1 FMT6 without the deep image -> 501 not_impl",
                      (g_last_rc == (u32)ERR_NOT_IMPL)
                      && (hout_has("deep image") != 0) && (g_frames == fr0));

        /* ---- ⑤ 灌深包络镜像：featver 必须是镜像自己写的 0x46540002 ---- */
        hsend("RVLOAD deep");
        {
            char needle[48];

            (void)snprintf(needle, sizeof needle, "words=%u cnt=%u",
                           (unsigned)RV_DEEP_WORDS, (unsigned)RV_DEEP_WORDS);
            bad += hcheck("J1 RVLOAD deep loads the image (featver=0x46540002, img=deep)",
                          (g_last_rc == 0U)
                          && (strstr(g_out, "featver=0x46540002") != NULL)
                          && (strstr(g_out, " img=deep") != NULL)
                          && (strstr(g_out, needle) != NULL));
        }

        /* ---- ③ 老位流：idx20 没译码 ⇒ 501（且必须在"发帧"之前失败）---- */
        g_host_dp_present = 0U;
        fr0 = g_frames;
        hsend("CAP");
        bad += hcheck("J1 FMT6 without idx20 (old bitstream) -> 501 not_impl",
                      (g_last_rc == (u32)ERR_NOT_IMPL)
                      && (hout_has("DP_ID") != 0) && (g_frames == fr0));
        g_host_dp_present = 1U;

        /* ---- ④ 记录没冻结 ⇒ 500 hw_fail（abort 把 done/depth 清掉）---- */
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        fr0 = g_frames;
        hsend("CAP");
        bad += hcheck("J1 FMT6 without a frozen record -> 500 hw_fail (not 503)",
                      (g_last_rc == (u32)ERR_HW)
                      && (hout_has("no frozen record") != 0) && (g_frames == fr0));

        /* ---- 重新录一份：PRE 2 + FMT 4 + CAP ⇒ n = 3072、G = 3 ---- */
        host_fifo_fill(2048U);
        hsend("PRE 2");
        hsend("FMT 4");
        hsend("CAP");
        bad += hcheck("J1 a FMT4 CAP leaves a frozen 3072-point record",
                      (g_last_rc == 0U) && (hout_has("# DEEP n=3072 frames=3") != 0));

        /* ---- ⑥⑦ 正常路径：FMT 6 + CAP ---- */
        hsend("FMT 6");
        scans0 = g_host_dp_scans;
        pub0   = g_host_pub_cnt;
        len0   = g_host_res_len;      /* 上一条 W7 帧留下的 len（PS ack 不清它） */
        sq0    = g_seq;
        hsend("CAP");
        line[0] = '\0';
        bad += hcheck("J1 CAP+FMT6: 2 ENV frames (2061 B each) + '# DEEP_ENV' trailer",
                      (g_tx_bytes >= (2U * fsz)) && (g_tx_bytes <= ((2U * fsz) + 128U))
                      && (hline_after("# DEEP_ENV ", line, (u32)sizeof line) != 0));
        bad += hcheck("J1 trailer: buckets=1024 n=3072 groups=3",
                      (hfield_in(line, " buckets=", &w) == 0) && (w == 1024U)
                      && (hfield_in(line, " n=", &w) == 0) && (w == 3072U)
                      && (hfield_in(line, " groups=", &w) == 0) && (w == 3U));
        bad += hcheck("J1 trailer min/max are the global extremes of the record",
                      (hfield_in(line, " min=", &mn) == 0)
                      && (hfield_in(line, " max=", &mx) == 0)
                      && (mn <= mx) && (mx <= SCOPE_ADC_MASK));
        /* 帧头：两帧都是 ENV（bit0=1、bit3/4/5=0）、ns=1024、seq 连续 */
        for (f = 0U; (f < SCOPE_DENV_FRAMES) && (okpay != 0U); f++) {
            const u32 base = f * fsz;

            w = (u32)(u8)g_out[base + 7U] | ((u32)(u8)g_out[base + 8U] << 8);
            if (w != SCOPE_NS_MAX) { okpay = 0U; }
            if (((u8)g_out[base + 10U]
                 & (u8)(SCOPE_FLAG_ENV | SCOPE_FLAG_PACK12 | SCOPE_FLAG_RVZ
                        | SCOPE_FLAG_ETS)) != (u8)SCOPE_FLAG_ENV) { okpay = 0U; }
            /* seq 在帧头的偏移 3..6（A5 5A | ver | seq[4] | ns[2] | ch | flags） */
            w = (u32)(u8)g_out[base + 3U] | ((u32)(u8)g_out[base + 4U] << 8)
              | ((u32)(u8)g_out[base + 5U] << 16) | ((u32)(u8)g_out[base + 6U] << 24);
            if (w != (sq0 + f)) { okpay = 0U; }
        }
        bad += hcheck("J1 both frames: flags=ENV only, ns field 1024, seq increments",
                      okpay != 0U);
        /* 逐桶：payload 第 i 对 = g_env[2i]=min / g_env[2i+1]=max，而它必须等于
         * 记录区里 [b*G, b*G+G) 的 min/max（b = f*512 + i）。 */
        okpay = 1U;
        for (f = 0U; (f < SCOPE_DENV_FRAMES) && (okpay != 0U); f++) {
            for (i = 0U; (i < SCOPE_DENV_PAIRS) && (okpay != 0U); i++) {
                u32 off = (f * fsz) + 11U + (4U * i);
                u32 pmn = (u32)(u8)g_out[off] | ((u32)(u8)g_out[off + 1U] << 8);
                u32 pmx = (u32)(u8)g_out[off + 2U] | ((u32)(u8)g_out[off + 3U] << 8);
                u32 emn = 0xFFFU, emx = 0U, k;

                b = (f * SCOPE_DENV_PAIRS) + i;
                for (k = 0U; k < 3U; k++) {          /* n=3072 ⇒ G=3 */
                    u32 v = host_dp_word((b * 3U) + k) >> SCOPE_ADC_SHIFT;

                    if (v < emn) { emn = v; }
                    if (v > emx) { emx = v; }
                }
                if ((pmn != emn) || (pmx != emx)) { okpay = 0U; }
            }
        }
        bad += hcheck("J1 1024 buckets == per-bucket min/max of the record (G=3)",
                      okpay != 0U);
        bad += hcheck("J1 exactly one softcore scan per CAP (descriptor seq)",
                      g_host_dp_scans == (scans0 + 1U));
        /* ★★ 今天（2026-12-02 上板）那个坑的反向判据 ★★
         * 假软核按真 RTL 建模：**不发布 idx30**（rv_zip 的发布被 tap_busy 门控，
         * 而 J1 不 arm tap）⇒ res_done 恒 0、res_len 根本没人写、W7 的 pub_cnt 不涨。
         * 在这个前提下 FMT 6 仍然必须成功（上面那几条已经跑通了）—— 这条把它明说
         * 出来，免得以后有人把完成信号"顺手"改回 res_done：那样这里会立刻 503。 */
        bad += hcheck("J1 FMT6 succeeds although the softcore never publishes idx30",
                      (g_host_res_done == 0U) && (g_host_res_len == len0)
                      && (g_host_pub_cnt == pub0));
        hsend("STAT");
        bad += hcheck("J1 STAT denv token is 'img/1024' after a successful envelope",
                      strstr(g_out, " denv=img/1024") != NULL);
        bad += hcheck("J1 STAT fmt=1 (ENV frames have no new frame type)",
                      (hfield(" fmt=", &fv) == 0) && (fv == 1U));

        /* ---- ⑦ 全深度档：depth 的 17 位回绕（0 ⇒ 131072、G=128）----
         * 固件里只有这一条路能把 n 推到 131072，而没有任何命令能造出满环记录
         * （FMT 4 的 pre ≤ 8192）⇒ 直接改假模型的 depth（与 g_mm[] 那些 poke 同一种
         * 手法），判据是"固件真的从回绕值还原出 131072"。 */
        g_host_deep_done  = 1U;
        g_host_deep_depth = 0U;                     /* 满环 ⇒ n = 131072 */
        hsend("CAP");
        line[0] = '\0';
        okpay = 0U;
        if (hline_after("# DEEP_ENV ", line, (u32)sizeof line) != 0) {
            if ((hfield_in(line, " n=", &w) == 0) && (w == 131072U)) { okpay |= 1U; }
            if ((hfield_in(line, " groups=", &w) == 0) && (w == 128U)) { okpay |= 2U; }
        }
        bad += hcheck("J1 full ring: depth=0 (17-bit wrap) -> n=131072 groups=128",
                      okpay == 3U);
        bad += hcheck("J1 full ring still sends exactly 2 frames",
                      (g_tx_bytes >= (2U * fsz)) && (g_tx_bytes <= ((2U * fsz) + 128U)));
        /* 抽三个人工点核对满环档的桶（G=128：桶 0 / 511 / 1023 的开头与结尾）*/
        {
            static const u32 probe_b[6] = { 0U, 0U, 511U, 511U, 1023U, 1023U };
            static const u32 probe_i[6] = { 0U, 127U, 0U, 127U, 0U, 127U };
            u32 q, ok6 = 1U;

            for (q = 0U; q < 6U; q++) {
                u32 bb = probe_b[q];
                u32 idx = probe_i[q];
                u32 off = (bb / SCOPE_DENV_PAIRS) * fsz;      /* 帧基址 */
                u32 poff = off + 11U + (4U * (bb % SCOPE_DENV_PAIRS));
                u32 pmn = (u32)(u8)g_out[poff] | ((u32)(u8)g_out[poff + 1U] << 8);
                u32 pmx = (u32)(u8)g_out[poff + 2U] | ((u32)(u8)g_out[poff + 3U] << 8);
                u32 v   = host_dp_word((bb * 128U) + idx) >> SCOPE_ADC_SHIFT;

                /* 桶内的极值不一定在探针点上，但 min <= v <= max 必须成立 */
                if ((pmn > v) || (v > pmx)) { ok6 = 0U; }
            }
            bad += hcheck("J1 full ring: bucket min <= record point <= bucket max",
                          ok6 != 0U);
        }

        /* ---- ⑧ ★ v1.3.0（P2-5）：`PRE 127` = 整环（131072 点）------------------
         * 硬件侧 deep_pre/deep_post 都是 **17 位**（board/rec_mmio.sv:477，上限
         * 131072），卡人的一直是固件：SCOPE_PRE_MAX 原来 = 8 ⇒ pre ≤ 8192、
         * n ≤ 9216，命令层根本造不出满环。这一节钉四件事：
         *   ① `PRE 128` 回 400（再大就要被 deep_mem 钳 post 并置 cfg_err，不能悄悄截短）；
         *   ② `PRE 127` 过域检查（g_pre == 127）—— 参数没被拒，后面的 503 是数据不够；
         *   ③ `FMT 4` + `CAP` 真的把 pre=130048 / post=1024 写进 idx65/66（17 位装得下，
         *      和 = 131072 正好一圈）；host 假 FIFO 只喂得出 2048 个样本，所以它在
         *      排水阶段诚实报 503 deep_short，文案里的 `want=130048` 就是证据；
         *   ④ 满环记录的 `FMT 6`：收尾行 n=131072 / groups=128，且 ARM 写给软核的
         *      描述字里 n 就是 131072、桶数 = 1024（"描述字与期望一致"这条口径）。
         * ★ **不**在这里把 128 帧 × 2061 B ≈ 263 KB 真发出来：g_out 只有 24 KB，
         *   而且那 263 KB 验的是链路吞吐，与"PRE 能填满整环"是两件事。
         * ★ ③ 之后那份满环记录在真板上是真实录出来的（depth 的 17 位回绕成 0）；
         *   host 上只能像 ⑦ 那样把假模型摆成"满环已冻结"（喂不到 130048 个样本），
         *   判的仍然是**固件**的 n 换算与描述字 —— 不是假模型的除算法。 */
        {
            u32 nn = 0U, gg = 0U;

            hsend("PRE 128");
            bad += hcheck("P2-5 PRE 128 -> 400 bad_arg (deep_mem would clamp post)",
                          (g_last_rc == (u32)ERR_BAD_ARG)
                          && (strstr(g_out, "# ERR 400") != NULL)
                          && (g_pre != 128U));      /* 被拒的那次不许改深度 */

            /* 假 FIFO 灌空：让 PRE 的第一帧就短，免得它真去发 128 帧 */
            host_fifo_fill(0U);
            hsend("PRE 127");
            bad += hcheck("P2-5 PRE 127 is inside the domain (g_pre=127, not 400)",
                          (g_last_rc != (u32)ERR_BAD_ARG) && (g_pre == 127U));
            bad += hcheck("P2-5 PRE 127 then fails on data, not on the parameter (503)",
                          g_last_rc == (u32)ERR_TIMEOUT);

            /* ③ 17 位映射：pre = 127×1024 = 130048、post = 1024 */
            hsend("FMT 4");
            host_fifo_fill(1024U);
            hsend("CAP");
            bad += hcheck("P2-5 PRE 127 + FMT4 writes pre=130048 post=1024 (17-bit fits)",
                          (g_host_deep_pre == 130048U) && (g_host_deep_post == 1024U)
                          && ((g_host_deep_pre + g_host_deep_post) == 131072U));
            bad += hcheck("P2-5 the host fake runs dry -> 503 deep_short wants 130048",
                          (g_last_rc == (u32)ERR_TIMEOUT)
                          && (hout_has("want=130048") != 0));

            /* ④ 满环记录 ⇒ FMT 6 的 n / G 与描述字 */
            hsend("FMT 6");                 /* 前置：深包络镜像还在（featver 0x46540002） */
            g_host_deep_done  = 1U;
            g_host_deep_depth = 0U;         /* 17 位回绕 ⇒ 满环 131072 */
            hsend("CAP");
            line[0] = '\0';
            bad += hcheck("P2-5 full ring: FMT6 trailer n=131072 groups=128",
                          (hline_after("# DEEP_ENV ", line, (u32)sizeof line) != 0)
                          && (hfield_in(line, " n=", &nn) == 0) && (nn == 131072U)
                          && (hfield_in(line, " groups=", &gg) == 0) && (gg == 128U));
            bad += hcheck("P2-5 the descriptor handed to the softcore carries n=131072",
                          (g_host_irom[RV_DP_N_WORD & 0x3FFFU] == 131072U)
                          && ((g_host_irom[RV_DP_REQ_WORD & 0x3FFFU] & 0xFFFFU)
                              == SCOPE_DENV_BUCKETS));
        }

        /* ---- ⑨ ★ v1.3.1（P2-5）：`PRE 127` 等 done 的上限必须随 n 缩放 ---------
         * 上板 cap_20261202_183230：`PRE 127` + `FMT 4` + `CAP` 在 **500 ms** 就回
         * `503 deep_timeout`（`STAT pst=127` 证明 127 帧真的在录）。整环 131072 点
         * @116,432 Sa/s = **1.126 s** ⇒ 500 ms 必然不够；上限改成
         *     500 + 2 × (n × 1000 / fs)   （板上 fs≈116,432 ⇒ n=131072 约 2.8 s；
         *      host 假模型 fshw=18,432 ⇒ 同一算式约 14.7 s —— 算式一样，只差 fs）
         * 这一节钉三件事（假模型的"done 何时来"由夹具控制，缺省仍是立刻）：
         *   ① 记录在 **600 ms** 才 done ⇒ 必须**不**报 503（旧代码 500 ms 就放弃，
         *      600 正好落在"旧上限之外、新上限之内"这条缝里）；
         *   ② 永远不 done ⇒ 到点仍自己退出、回 503，文案带**实测毫秒数**与 n
         *      （有限等待 + 可诊断，不许变成"无限等"）；
         *   ③ 整个等待期间**一直在喂狗**：host 上 wdt_feed() 只记次数，次数必须
         *      ≥ 等待毫秒数（= 最坏喂狗间隔 1 ms ≪ ARM 私有看门狗的 2 s）。
         * ★ 假 FIFO 靠 g_host_src_budget 循环供样本，才走得到 130048 点的排水；
         *   记录点数仍由固件自己算（127×1024+1024），这里不替它算。 */
        {
            u32 feeds0, feeds1, wms = 0U, wn = 0U;
            const u32 dsz = SCOPE_PKT_OVERHEAD + (SCOPE_NS_MAX * 2U);   /* 2061 */

            /* ① done 在 600 ms 才来 ⇒ 不许 503 */
            host_fifo_fill(0U);
            hsend("PRE 127");            /* 参数检查过了就行（第一帧无数据 ⇒ 503） */
            hsend("FMT 4");
            host_fifo_fill(1024U);
            g_host_src_budget         = 130048U + 8U;
            g_host_deep_done_after_ms = 600U;
            feeds0 = g_host_wdt_feeds;
            hsend("CAP");
            bad += hcheck("P0-2 PRE 127: done at 600 ms is NOT a 503 (the 500 ms cap is gone)",
                          g_last_rc == 0U);
            bad += hcheck("P0-2 PRE 127: the whole ring is read back (128 x 2061 B frames)",
                          g_tx_bytes >= (128U * dsz));
            bad += hcheck("P0-2 the 600 ms wait was watchdog-fed (>= 1 feed/ms)",
                          (g_host_wdt_feeds - feeds0) >= 600U);

            /* ② 永远不 done ⇒ 到点仍回 503，文案带 ms 与 n */
            host_fifo_fill(1024U);
            g_host_src_budget         = 130048U + 8U;
            g_host_deep_done_after_ms = 0x7FFFFFFFU;   /* 实际上永不到 */
            feeds0 = g_host_wdt_feeds;
            hsend("CAP");
            line[0] = '\0';
            bad += hcheck("P0-2 never-done still exits with 503 (bounded wait, not infinite)",
                          g_last_rc == (u32)ERR_TIMEOUT);
            bad += hcheck("P0-2 the 503 names the real wait and n (no done in <ms> ms, n=131072)",
                          (hline_after("# ERR 503", line, (u32)sizeof line) != 0)
                          && (hfield_in(line, " in ", &wms) == 0) && (wms > 500U)
                          && (hfield_in(line, " n=", &wn) == 0) && (wn == 131072U));
            feeds1 = g_host_wdt_feeds;
            bad += hcheck("P0-2 the whole wait was watchdog-fed (feeds >= waited ms, gap << 2 s)",
                          ((feeds1 - feeds0) >= wms) && (wms > 2000U));
            g_host_deep_done_after_ms = 0U;
            g_host_src_budget         = 0U;
        }
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);      /* 收尾：不留一份假冻结记录 */
        hsend("FMT 1");                             /* 还原，后面 ETS 段假设 FMT 1 */
        hsend("PRE 1");
        hsend("RVLOAD");                            /* 还原常规镜像（featver 0x46540001），
                                                     * 免得后面的段以为深包络镜像还在 */
    }

    /* =========================================================================
     * ★ v1.3.2（A1）：`CAP t` —— 深存储**等真硬件触发**，不是 force 换层皮
     * 假硬件：idx81 RTL_CAPS（`g_host_rtl_caps`，缺省 0 = core_v12）、
     *         idx65.bit3 闸门电平（`g_host_deep_trigopen`）、
     *         写 idx65 带 FORCE 的次数（`g_host_deep_force_writes`，判据的观测口）。
     * 四件事必须钉住（前三条都是"看起来成功、语义已经错了"的失败模式）：
     *   ① 位流没有 RTL_CAPS.bit0 ⇒ 501 not_impl（**不许**写完再试：老位流会把
     *      bit3 静默忽略，回出来的预触发区是上一轮的残留，而帧长/CRC 全对）；
     *   ② 没有触发源（TRG 0）⇒ 400（不许悄悄退回 force 把命令跑完）；
     *   ③ 有闸门时 `CAP t` **一次 FORCE 都不写**，且收尾把闸门放回 0
     *      （不收回的话后续 `PRE n` 会不等触发就开写）；
     *   ④ 闸门开着但信号永远不来沿 ⇒ 到点退出、回 503 **no trigger**
     *      （与"沿来了但没录满"的 no done 必须能分辨，现场才知道查哪一头）。
     * 反面对照：`CAP`（force 模式）必须**写一次** FORCE —— 否则"两条路径"其实是
     * 同一份代码，这一整段判据就什么也没证明。
     * ====================================================================== */
    {
        u32 fw0;

        /* ★ 先把 PRE 钉成 1（pre=1024 ⇒ n=2048 = **2 帧**）。`PRE 1` 自己会发一帧，
         * 所以要先喂 FIFO；而且必须在 `TRG 1` **之前**做，否则它会去等触发。 */
        host_fifo_fill(1024U);
        hsend("FMT 4");
        hsend("PRE 1");
        hsend("TRG 1 R");

        /* ① core_v12：idx81 读回 0 ⇒ 501（而不是写 bit3 试试看） */
        g_host_rtl_caps = 0U;
        host_fifo_fill(2048U);
        hsend("CAP t");
        bad += hcheck("A1 CAP t on a bitstream without RTL_CAPS.bit0 -> 501 not_impl",
                      (g_last_rc == (u32)ERR_NOT_IMPL)
                      && (strstr(g_out, "RTL_CAPS.bit0") != NULL));

        /* ② core_v13 在位、但没有触发源 ⇒ 400 */
        g_host_rtl_caps = (13U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN;
        hsend("TRG 0");
        host_fifo_fill(2048U);
        hsend("CAP t");
        bad += hcheck("A1 CAP t without TRG 1 -> 400 bad_arg (no silent force fallback)",
                      g_last_rc == (u32)ERR_BAD_ARG);

        /* ③ 触发模式：不写 FORCE、闸门开过又收回、收尾行带 mode=t */
        hsend("TRG 1 R");
        host_fifo_fill(2048U);
        g_host_deep_done_after_ms = 5U;        /* 沿在 arm 之后 5 ms 才来 */
        fw0 = g_host_deep_force_writes;
        hsend("CAP t");
        bad += hcheck("A1 CAP t completes off a real edge (done 5 ms after arm)",
                      g_last_rc == 0U);
        bad += hcheck("A1 CAP t ends with '# DEEP n=2048 frames=2 ... mode=t'",
                      (hout_has("# DEEP n=2048 frames=2") != 0)
                      && (hout_has("mode=t") != 0));
        bad += hcheck("A1 CAP t never writes DEEP_CTL.FORCE (this is the whole point)",
                      g_host_deep_force_writes == fw0);
        bad += hcheck("A1 CAP t leaves the sampler gate closed again (idx65.bit3 = 0)",
                      g_host_deep_trigopen == 0U);
        bad += hcheck("A1 CAP t clears the sticky fired on the way out (PRE n waits again)",
                      (g_mm[IDX_TRIG_ST] & TRIG_ST_FIRED) == 0U);

        /* ④ 闸门开着、但永远不来沿 ⇒ 503 no trigger（不是 no done） */
        host_fifo_fill(2048U);
        g_host_deep_done_after_ms = 0U;        /* 永不到 ⇒ 等价于"信号没有沿" */
        hsend("CAP t");
        bad += hcheck("A1 CAP t with no edge -> 503 deep_timeout (no trigger in ...)",
                      (g_last_rc == (u32)ERR_TIMEOUT)
                      && (strstr(g_out, "no trigger in") != NULL));
        bad += hcheck("A1 the no-trigger 503 is NOT the no-done wording",
                      strstr(g_out, "no done in") == NULL);

        /* ⑤ 反面对照：force 模式必须写一次 FORCE、回包 mode=f */
        host_fifo_fill(2048U);
        fw0 = g_host_deep_force_writes;
        hsend("CAP");
        bad += hcheck("A1 plain CAP still forces exactly once (mode=f, not mode=t)",
                      (g_last_rc == 0U) && ((g_host_deep_force_writes - fw0) == 1U)
                      && (hout_has("mode=f") != 0)
                      && (hout_has("mode=t") == 0));

        g_host_rtl_caps = 0U;                  /* 还原 core_v12 语义给后面的段 */
        hsend("TRG 0");
        hsend("FMT 1");
    }

    /* =========================================================================
     * v3.5（W5A）：`FMT 5` + `CAP` = ETS 放大视图（256 相位步 × 4 个采样间隔）
     * 假硬件见 §3a：idx71 是**简单影子**（写什么读什么，全 32 位不钳位），
     * ETS 扫描期间 host_frame_arm() 按 `idx71 / ets_step_for_awg()`（= k）把
     * "当前输入波形"重写成 w(i + k/256)（w = 周期 4 个采样间隔的 12 位余弦）。
     * ★ v3.8：步长不再是常量 —— 假硬件与固件**共用** `ets_step_for_awg()`，
     *   所以这一节同时钉住"步长公式"本身（§5.5 那条 0x400000 判据）。
     * 判据（任务书的 ①②③④ 全在，另加三条硬锁）：
     *   ① `CAP` 发 1536 B 的 12 bit 打包 payload + 收尾 `# ETS phases=..` 行；
     *      flags = PACK12|ETS、ns 字段仍是 1024；逐 bin 解回来 == 固件的重建缓冲
     *      == 假模型的等效时间波形（三方对齐）；
     *   ② 重建视图的相邻差分 RMS < 原始帧的（256× 细分真的更细：实测 8 vs 1899）；
     *   ③ `ENV 1` 回落 FMT 1（525 B 包络帧、无 PACK12/ETS 位、STAT fmt=1）；
     *      `PRE 1` 也回落 FMT 1（2061 B LE16 帧、STAT fmt=1）；
     *   ④ `FMT 6` → 400（域是 0..5；这一条在 W1/W4 两段各钉过一次）；
     *   ⑤ 256 个相位步 k·step **全到**（假硬件记 bitmask），扫完 idx71 必须回 0；
     *      且 `step` 必须等于 inc/256（spp=4 ⇒ 0x400000，不是旧的 0x1000000）；
     *   ⑥ 扫描期间**不武装 W7 tap**（假软核一次都没发布 ⇒ pub_cnt 不涨）；
     *   ⑦ 老位流（idx71 读回恒 0）⇒ 501 not_impl，不发垃圾帧。
     * ====================================================================== */
    {
        u32 fv = 0U, ph = 0U, per = 0U, rms = 0U, zero = 0U, i, okpay = 1U;
        u32 stp = 0U;
        u64 raw2 = 0ULL;
        u32 raw_rms, pub0, wr0, z;
        const u32 pay_bytes = (SCOPE_ETS_BINS * 12U) / 8U;   /* 1536 */
        const u32 frame_bytes = SCOPE_PKT_OVERHEAD + pay_bytes;   /* 1549 */
        /* ★ v3.10：多了 ` drop=` 字段（最多 6+10 B）⇒ 行缓冲 128→192；
         * ★ A20（v1.0.0）：再 192→**256**（收尾行又追加了几个诊断字段，
         *   留足余量）。"payload 之后只有短短一行"这条语义不变
         *   （256 远小于一帧 1549 B），host 判据的尾部上界同步用 256。 */
        char ets[384];
        u8  f5 = 0U;

        hsend("TRG 0");
        hsend("NS 1024");
        hsend("ENV 0");
        /* AWG 29106 Hz = fs/4 ⇒ 4.0 样本/周期，正是 ETS 要放大的那档。
         * 它只影响回包里的 awg=<0|1>（重建时 DDS 有没有拥有 DAC），不影响扫描。 */
        hsend("AWG 29106 200 128 0");

        hsend("FMT 5");
        bad += hcheck("W5A FMT 5 accepted (ETS magnified view)",
                      (g_last_rc == 0U) && (strstr(g_out, "# OK FMT 5") != NULL));

        for (z = 0U; z < SCOPE_ETS_PHASES; z++) { g_host_ets_seen[z] = 0U; }
        g_host_ets_seen_cnt = 0U;
        host_fifo_fill(1024U);
        wr0  = g_host_ets_wr;
        pub0 = g_host_pub_cnt;
        hsend("CAP");
        f5 = (u8)g_out[10];
        /* 收尾行在 1536 B 二进制 payload 之后 ⇒ 必须拷出来再按名字取（见 hline_after） */
        ets[0] = '\0';
        bad += hcheck("W5A CAP+FMT5: 1536 B payload + '# ETS phases=256 span=4' trailer",
                      (g_tx_bytes > frame_bytes)
                      && (g_tx_bytes < (frame_bytes + 256U))
                      && (hline_after("# ETS phases=", ets, (u32)sizeof ets) != 0)
                      && (strstr(ets, "# ETS phases=256 span=4 samples") != NULL));
        bad += hcheck("W5A FMT5 flags: PACK12|ETS set, ENV/RVZ clear, ns field 1024",
                      ((f5 & SCOPE_FLAG_PACK12) != 0U)
                      && ((f5 & SCOPE_FLAG_ETS) != 0U)
                      && ((f5 & SCOPE_FLAG_ENV) == 0U)
                      && ((f5 & SCOPE_FLAG_RVZ) == 0U)
                      && ((((u32)(u8)g_out[7]) | ((u32)(u8)g_out[8] << 8))
                          == SCOPE_ETS_BINS));
        /* 逐 bin 解回 payload（LSB-first 12 bit，与 FMT 2 同一套解包）：三方对齐 */
        for (i = 0U; (i < SCOPE_ETS_BINS) && (okpay != 0U); i++) {
            u32 kk, rr = 0U;

            for (kk = 0U; kk < 12U; kk++) {
                u32 bp = (i * 12U) + kk;

                if ((((u32)(u8)g_out[11U + (bp >> 3)]) >> (bp & 7U)) & 1U) {
                    rr |= (1U << kk);
                }
            }
            if ((u16)rr != g_ets_bin[i]) { okpay = 0U; }
            if (rr != host_ets_wave(i))  { okpay = 0U; }
        }
        bad += hcheck("W5A payload == g_ets_bin == w(j) (1024 bins, 1/256 interval step)",
                      okpay != 0U);
        bad += hcheck("W5A trailer fields: phases=256 span=4 samples",
                      (hfield_in(ets, " phases=", &ph) == 0) && (ph == SCOPE_ETS_PHASES)
                      && (hfield_in(ets, " span=", &ph) == 0)
                      && (ph == (SCOPE_ETS_SPAN * 1U)));
        bad += hcheck("W5A trailer fields: period_bins=1024 zero=2 (one whole period)",
                      (hfield_in(ets, " period_bins=", &per) == 0) && (per == 1024U)
                      && (hfield_in(ets, " zero=", &zero) == 0) && (zero == 2U));
        /* ★ v1.4.3：自洽性闸门的**正判据** —— 这一帧的 step 与视图一致，所以
         * period_bins 保持 1024、pb_bad=0、pb_exp 落在期望值附近。
         * ★ pb_exp 不是恒 1024：host 的 inc 是 2^30+0x60d37d（fine 档），
         *   step = round(inc/256) = 4219091 ⇒ 2^32/step = 1018（整数商）。
         *   真板 coarse 那档 step=4194304 ⇒ 正好 1024。所以这里判"5% 内 + 没被判坏"，
         *   而不是钉死 1024 —— 钉死会让判据依赖仿真夹具的具体 inc。 */
        {
            u32 e1 = 0U, b1 = 0U, p1 = 1U;
            int d1;

            d1 = hfield_in(ets, " pb_exp=", &e1);
            okpay = ((d1 == 0) && (e1 != 0U)
                  && (e1 > 1024U || (1024U - e1) * 20U <= 1024U)
                  && (e1 <= 1024U || (e1 - 1024U) * 20U <= 1024U)
                  && (hfield_in(ets, " pb_bad=", &b1) == 0) && (b1 == 0U)
                  && (hfield_in(ets, " period_bins=", &p1) == 0) && (p1 == 1024U)) ? okpay : 0U;
        }
        bad += hcheck("V1.4.3 trailer: pb_exp within 5% of 1024, pb_bad=0 (view agrees)",
                      okpay != 0U);
        /* ★ v1.4.3：自洽性闸门的**负判据** —— 让 step 与视图不符（2^21 ⇒ 期望 2048，
         * 而假硬件的视图仍是 1024 bins/周期）：必须报 period_bins=0 + pb_bad=1，
         * 且 pb_exp 如实给 2048。没有这一条，那条新分支就是"只写过没验过"。 */
        g_host_ets_step_bad = 1U;
        host_fifo_fill(1024U);
        hsend("CAP");
        {
            char ets2[512];

            if (hline_after("# ETS phases=", ets2, (u32)sizeof ets2) != 0) {
                u32 e2 = 0U, b2 = 0U, p2 = 1U;

                okpay = ((hfield_in(ets2, " period_bins=", &p2) == 0) && (p2 == 0U)
                      && (hfield_in(ets2, " pb_exp=", &e2) == 0) && (e2 == 2048U)
                      && (hfield_in(ets2, " pb_bad=", &b2) == 0) && (b2 == 1U)) ? okpay : 0U;
            } else {
                okpay = 0U;
            }
        }
        bad += hcheck("V1.4.3 inconsistent ramp -> period_bins=0 pb_exp=2048 pb_bad=1",
                      okpay != 0U);
        g_host_ets_step_bad = 0U;
        /* ★ v3.9：帧起点补偿量从"假设 1024"改成"用 ADC_CNT 量出来"。
         * 假硬件**不丢样本** ⇒ (idxk − idx0) = 1024k ⇒
         *   off_k = k·step − 1024k·inc = k·(step − 1024·inc) = k·delta
         * 与旧公式**逐位相同**，所以上面那些逐 bin 的判据一条都不用改。
         * 这两条新的钉住两件事：
         *   ① 假模型的时间基真的在按"每帧 1024 个转换"走（dN 的期望值）；
         *   ② 新公式在 host 上还原成旧公式（抽 0/1/127/255 四点反解回步号）。 */
        {
            u32 dn = 0U;

            bad += hcheck("W5A dN = 1024*(phases-1) on the host fake (no drops)",
                          (hfield_in(ets, " dN=", &dn) == 0)
                          && (dn == (SCOPE_ETS_GRAB * (SCOPE_ETS_PHASES - 1U))));
        }
        /* ★ v3.10：`drop=` 是"非帧内样本量"，账目必须闭合，且宿主假硬件不丢样本。
         * 这条把三件事钉在一起（只追加，不改上面那条 dN 判据）：
         *   ① 收尾行真的带 ` drop=`，位置在 ` dN=` 之后（hfield_in 按名字取，不靠顺序）；
         *   ② 恒等式 dN == 1024×(phases−1) + drop 在真实的 dN/drop 上成立；
         *   ③ 假硬件（每帧正好 1024 个转换）⇒ drop 必须是 0，不能把"没记账"藏进去。 */
        {
            u32 dn = 0U, dr = 1U;

            bad += hcheck("W5A dN == 1024*(phases-1) + drop, drop=0 on the host fake",
                          (hfield_in(ets, " dN=", &dn) == 0)
                          && (hfield_in(ets, " drop=", &dr) == 0)
                          && (dr == 0U)
                          && (dn == ((SCOPE_ETS_GRAB * (SCOPE_ETS_PHASES - 1U)) + dr)));
        }
        {
            const u32 probe_k[4] = { 0U, 1U, 127U, SCOPE_ETS_PHASES - 1U };
            u32 dlt = ets_delta_for_awg();
            u32 q, same = 1U;

            for (q = 0U; q < 4U; q++) {
                if (ets_k_of_phase(probe_k[q] * dlt) != probe_k[q]) { same = 0U; }
            }
            bad += hcheck("W5A off_k == k*delta on the host fake (identical to the old formula)",
                          same != 0U);
        }
        /* ★ v3.8（W5A 收尾）：**步长公式本身**。上板拿到的 phase_off 增量必须按
         * "当前信号每周期几个采样点"算，而不是写死：
         *   偏置 d 让波形提前 d/inc 个采样间隔 ⇒ step = inc/256。
         * 粗调档（idx51 写 0、inc 来自 div 常量表）是最容易漏掉的一条分支 ——
         * `AWG 28935` 在 fs=115740 时正好落在 fs/4 的粗调网格上（div=2）。
         * 旧常量 2^24 是"1/256 个**周期**" = spp/256 个采样间隔，本板 spp=4..116 ⇒ 偏大 16…29 倍。 */
        hsend("AWG 28935 200 128 tri");
        bad += hcheck("W5A step (coarse div=2): inc=2^30 => step=0x400000, x256 == inc",
                      (g_awg_inc == 0U)
                      && (ets_step_for_awg() == 0x00400000UL)
                      && ((ets_step_for_awg() * 256U) == 0x40000000UL));
        /* inc=2^30 时 1024·inc = 2^40 ≡ 0 (mod 2^32) ⇒ 帧起点天然对齐，delta == step */
        bad += hcheck("W5A delta == step when 1024*inc == 0 mod 2^32 (frame-aligned)",
                      ets_delta_for_awg() == ets_step_for_awg());
        hsend("AWG 29106 200 128 tri");     /* 细调档：spp≈3.98，inc≈1.08e9 */
        bad += hcheck("W5A step (fine): step x256 == inc (+-128) via u64, not the old 2^24",
                      (g_awg_inc != 0U)
                      && (ets_step_for_awg() != (u32)SCOPE_ETS_STEP)
                      && (((ets_step_for_awg() * 256U) + 128U) >= g_awg_inc)
                      && ((ets_step_for_awg() * 256U) <= (g_awg_inc + 128U)));
        /* ★ 第二条：非整数周期档必须真的减掉 1024·inc（否则 255 帧累计漂几个周期） */
        bad += hcheck("W5A delta = step - 1024*inc (frame advance compensated, mod 2^32)",
                      (ets_delta_for_awg() != ets_step_for_awg())
                      && (ets_delta_for_awg()
                          == (u32)(ets_step_for_awg()
                                   - (u32)((u64)g_awg_inc * (u64)SCOPE_ETS_GRAB))));
        bad += hcheck("W5A trailer step=/delta= == what the RTL was given",
                      (hfield_in(ets, " step=", &stp) == 0)
                      && (stp == ets_step_for_awg())
                      && (hfield_in(ets, " delta=", &stp) == 0)
                      && (stp == ets_delta_for_awg()));
        /* ② 判据：同一波形按 **1 个采样间隔**直采的相邻差分 RMS。
         * 注意这就是"原始帧"本身：k=0 那一帧假硬件给的是 v[i] = w(i + 0/256) = w(i)，
         * 也就是 ADC 一帧里的 1024 个样本 —— 所以这条比的正是"重建视图 vs 原始帧"。
         * 期望：重建 ≈ 8 码、原始 ≈ 1899 码 ⇒ 约 256× 更细。 */
        for (i = 1U; i < SCOPE_ETS_BINS; i++) {
            s32 d = (s32)host_ets_wave(i * SCOPE_ETS_PHASES)
                  - (s32)host_ets_wave((i - 1U) * SCOPE_ETS_PHASES);

            raw2 += (u64)(d * d);
        }
        raw_rms = isqrt_u64(raw2 / (u64)(SCOPE_ETS_BINS - 1U));
        bad += hcheck("W5A trailer rms << raw-frame rms (reconstruction is 256x finer)",
                      (hfield_in(ets, " rms=", &rms) == 0)
                      && (rms >= 1U) && (rms <= 20U)
                      && (raw_rms > 1000U) && ((rms * 50U) < raw_rms));
        bad += hcheck("W5A all 256 phase steps k*delta walked (no hole in the grid)",
                      (g_host_ets_seen_cnt == SCOPE_ETS_PHASES)
                      && ((g_host_ets_wr - wr0) >= (SCOPE_ETS_PHASES + 2U)));
        bad += hcheck("W5A idx71 restored to 0 after the scan (phase_off=0)",
                      g_host_ets_phase == 0U);
        bad += hcheck("W5A ETS scan does not arm the W7 tap (no softcore publish)",
                      g_host_pub_cnt == pub0);
        hsend("STAT");
        bad += hcheck("W5A STAT fmt=5 after a real ETS frame",
                      (hfield(" fmt=", &fv) == 0) && (fv == 5U));

        /* ---- ③ FMT 5 在 ENV 1 / PRE 下回落 FMT 1（与 FMT 4 一样）---- */
        hsend("ENV 1");
        hsend("FMT 5");
        host_fifo_fill(1024U);
        hsend("CAP");
        bad += hcheck("W5A FMT5+ENV1 falls back to the FMT1 envelope (525 B, ENV set, no PACK12/ETS)",
                      (g_tx_bytes == (SCOPE_PKT_OVERHEAD + 512U))
                      && (((u8)g_out[10] & (u8)SCOPE_FLAG_ENV) != 0U)
                      && (((u8)g_out[10]
                           & (u8)(SCOPE_FLAG_PACK12 | SCOPE_FLAG_ETS)) == 0U));
        hsend("STAT");
        bad += hcheck("W5A STAT fmt=1 after the FMT5+ENV1 fallback",
                      (hfield(" fmt=", &fv) == 0) && (fv == 1U));

        hsend("ENV 0");
        hsend("FMT 5");
        host_fifo_fill(1024U);
        hsend("PRE 1");
        bad += hcheck("W5A FMT5+PRE falls back to a FMT1 LE16 frame (2061 B)",
                      (g_tx_bytes == (SCOPE_PKT_OVERHEAD + (SCOPE_NS_MAX * 2U)))
                      && (((u8)g_out[10]
                           & (u8)(SCOPE_FLAG_PACK12 | SCOPE_FLAG_ETS)) == 0U));
        hsend("STAT");
        bad += hcheck("W5A STAT fmt=1 after the FMT5->FMT1 fallback on PRE",
                      (hfield(" fmt=", &fv) == 0) && (fv == 1U));

        /* ---- ⑦ 老位流：idx71 没译码（读回恒 0）⇒ 501，不假装扫过 ---- */
        g_host_ets_present = 0U;
        host_fifo_fill(1024U);
        hsend("CAP");
        bad += hcheck("W5A CAP+FMT5 without idx71 -> 501 not_impl",
                      (g_last_rc == (u32)ERR_NOT_IMPL)
                      && (hout_has("ETS_PHASE") != 0));
        g_host_ets_present = 1U;
        hsend("FMT 1");                  /* 还原，后面的 housekeeping 用 */
    }

    /* =========================================================================
     * ★ v1.15.0：`REC` / `DEEPWIN` —— 深存储拆成"武装/冻结"与"按窗回读"
     * 假硬件见 §3a：DEEP_FEED 由 `g_host_rtl_caps` 的 bit2 **现算**（不是单独开关）；
     * feed 路径的 done 由"arm 之后又转了多少次转换（idx40 差分）"决定，所以判据用
     * host_fifo_fill() 推进 idx40。锁六件事：
     *   ① 参数面：n 域 / t|w 标志 / 参数个数（REC 与 DEEPWIN 各一组）；
     *   ② core_v20（无 DEEP_FEED）：非阻塞 501；带 w 退回"边排空边等"，
     *      且**真的排空**（g_host_pops 涨）、不发帧；
     *   ③ 非阻塞 feed 路径：armed=1 立刻返回、**一个样本都不排空、不发帧**；
     *   ④ STAT 的 rec= 五元组：armed → warm → done 的转变，early=0/1 两条路；
     *   ⑤ 窗口读：逐点 == 假记录区图案 ((k*7)&0xFFF)、ns=min(1024,剩余)、
     *      seq 连续、trailer 五个字段；
     *   ⑥ 边界：len 16 下界 / 8192 上界 / start+len>n / 未冻结 500 / 无译码 501 /
     *      满环 depth=0 ⇒ n=131072；STOP 对"武装未 done"中止、对"已 done"保留。
     * 反面对照：老路径必须排空（pops > 0），feed 路径必须一次都不排空（pops == 0）。
     * ====================================================================== */
    {
        u32 fr0, pops0, f, j, k, okpay, w, sq0;
        const u32 fsz = SCOPE_PKT_OVERHEAD + (SCOPE_NS_MAX * 2U);   /* 2061 */
        char tw[224];

        /* 收掉任何残留的冻结记录；回到 FMT 1 / TRG 0；先把位流钉成 core_v20 */
        g_host_rtl_caps           = 0U;
        g_host_deep_present       = 1U;
        g_host_deep_done_after_ms = 0U;
        g_host_deep_feed_trig_fix = 0xFFFFFFFFU;
        g_host_deep_trig          = 0U;
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        hsend("FMT 1");
        hsend("TRG 0");

        /* ---- ① 参数面 ---- */
        hsend("REC");
        bad += hcheck("REC without n -> 405 bad_arity", g_last_rc == (u32)ERR_ARITY);
        hsend("REC 128");
        bad += hcheck("REC 128 -> 400 (n domain is 0..127)",
                      g_last_rc == (u32)ERR_BAD_ARG);
        hsend("REC 2 x");
        bad += hcheck("REC 2 x -> 400 (only t|w flags exist)",
                      g_last_rc == (u32)ERR_BAD_ARG);
        hsend("REC 2 t w extra");
        bad += hcheck("REC with a 4th argument -> 405 bad_arity",
                      g_last_rc == (u32)ERR_ARITY);
        hsend("DEEPWIN");
        bad += hcheck("DEEPWIN without args -> 405 bad_arity",
                      g_last_rc == (u32)ERR_ARITY);
        hsend("DEEPWIN 0");
        bad += hcheck("DEEPWIN with one arg -> 405 bad_arity",
                      g_last_rc == (u32)ERR_ARITY);
        hsend("DEEPWIN 0 15");
        bad += hcheck("DEEPWIN len 15 -> 400 (len domain is 16..8192)",
                      g_last_rc == (u32)ERR_BAD_ARG);
        hsend("DEEPWIN 0 8193");
        bad += hcheck("DEEPWIN len 8193 -> 400 (upper bound)",
                      g_last_rc == (u32)ERR_BAD_ARG);
        hsend("DEEPWIN x 16");
        bad += hcheck("DEEPWIN non-numeric start -> 400", g_last_rc == (u32)ERR_BAD_ARG);

        /* ---- ② core_v20：没有 DEEP_FEED ---- */
        hsend("STAT");
        bad += hcheck("STAT rec=0/0/0/0/0 before any REC (frozen record aborted)",
                      strstr(g_out, " rec=0/0/0/0/0") != NULL);
        fr0   = g_frames;
        pops0 = g_host_pops;
        hsend("REC 2");
        bad += hcheck("REC (nonblocking) without DEEP_FEED -> 501 not_impl",
                      (g_last_rc == (u32)ERR_NOT_IMPL)
                      && (hout_has("nonblocking arm needs core_v21") != 0));
        bad += hcheck("REC 501 sends no frame and drains nothing",
                      (g_frames == fr0) && (g_host_pops == pops0));

        /* ---- ③ core_v20 + w：退回"边排空边等"（不发帧，但**真的排空**）---- */
        host_fifo_fill(2048U);
        g_host_deep_force_writes = 0U;
        pops0 = g_host_pops;
        fr0   = g_frames;
        hsend("REC 2 w");
        bad += hcheck("REC 2 w on core_v20 falls back to drain-while-waiting (rc 0)",
                      g_last_rc == 0U);
        bad += hcheck("REC blocking trailer: armed=0 pre=2048 post=1024 mode=f "
                      "done=1 n=3072 frames=3",
                      (hout_has("# REC armed=0 pre=2048 post=1024 mode=f done=1 "
                                "n=3072 frames=3 trig=") != 0)
                      && (hout_has(" early=0") != 0)
                      && (hout_has(" ms=") != 0));
        bad += hcheck("REC blocking never sends a sample frame (reply is one text line)",
                      g_frames == fr0);
        bad += hcheck("REC blocking force mode wrote DEEP_CTL.FORCE exactly once",
                      g_host_deep_force_writes == 1U);
        bad += hcheck("REC on core_v20 really drained the FIFO (fallback path)",
                      (g_host_pops - pops0) >= 1024U);
        hsend("STAT");
        bad += hcheck("STAT rec=0/1/1/0/<trig> after a fallback REC (warm from drain)",
                      strstr(g_out, " rec=0/1/1/0/") != NULL);

        /* ---- ④ DEEPWIN 边界与前置（先于窗口读）---- */
        hsend("DEEPWIN 3000 73");       /* n=3072 ⇒ start+len=3073 > n */
        bad += hcheck("DEEPWIN start+len > n -> 400 bad_arg",
                      g_last_rc == (u32)ERR_BAD_ARG);
        hsend("DEEPWIN 3072 16");       /* start >= n */
        bad += hcheck("DEEPWIN start >= n -> 400 bad_arg",
                      g_last_rc == (u32)ERR_BAD_ARG);
        g_host_deep_present = 0U;       /* 老位流：idx68 未译码 */
        hsend("DEEPWIN 0 16");
        bad += hcheck("DEEPWIN without idx68 (old bitstream) -> 501 not_impl",
                      (g_last_rc == (u32)ERR_NOT_IMPL)
                      && (hout_has("DEEP_ADDR") != 0));
        g_host_deep_present = 1U;
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        hsend("DEEPWIN 0 16");
        bad += hcheck("DEEPWIN without a frozen record -> 500 hw_fail (not 503)",
                      (g_last_rc == (u32)ERR_HW)
                      && (hout_has("no frozen record") != 0));

        /* 重新录一份（④把 ③ 的记录 abort 掉了）：同一份 fallback 记录供窗口读用。 */
        host_fifo_fill(2048U);
        hsend("REC 2 w");
        bad += hcheck("fallback record re-armed for the window reads (n=3072)",
                      (g_last_rc == 0U)
                      && (hout_has("# REC armed=0 pre=2048 post=1024 mode=f done=1 "
                                   "n=3072 frames=3 trig=") != 0));

        /* ---- ⑤ 窗口读：逐点图案 / ns=min(1024,剩余) / seq / trailer ----
         * 记录来自 ③：n=3072（PRE 2 + post 1024），假记录区图案 ((k*7)&0xFFF)。 */
        sq0 = g_seq;
        hsend("DEEPWIN 100 2048");      /* 2 帧：1024 + 1024，正好覆盖 100..2147 */
        tw[0] = '\0';
        okpay = 1U;
        for (f = 0U; (f < 2U) && (okpay != 0U); f++) {
            for (j = 0U; j < SCOPE_NS_MAX; j++) {
                u32 off = (f * fsz) + 11U + (2U * j);
                u32 code = (u32)(u8)g_out[off] | ((u32)(u8)g_out[off + 1U] << 8);

                k = 100U + (f * SCOPE_NS_MAX) + j;
                if (code != ((k * 7U) & 0xFFFU)) { okpay = 0U; break; }
            }
        }
        bad += hcheck("DEEPWIN 2 frames carry mem[addr] verbatim (window 100..2147)",
                      (okpay != 0U)
                      && (g_tx_bytes >= (2U * fsz))
                      && (g_tx_bytes <= ((2U * fsz) + 96U)));
        bad += hcheck("DEEPWIN trailer: start/len/n/frames/first_seq",
                      (hline_after("# DEEPWIN ", tw, (u32)sizeof tw) != 0)
                      && (hfield_in(tw, " start=", &w) == 0) && (w == 100U)
                      && (hfield_in(tw, " len=", &w) == 0) && (w == 2048U)
                      && (hfield_in(tw, " n=", &w) == 0) && (w == 3072U)
                      && (hfield_in(tw, " frames=", &w) == 0) && (w == 2U)
                      && (hfield_in(tw, " first_seq=", &w) == 0) && (w == sq0));
        {
            u32 s0 = (u32)(u8)g_out[3] | ((u32)(u8)g_out[4] << 8)
                   | ((u32)(u8)g_out[5] << 16) | ((u32)(u8)g_out[6] << 24);
            u32 s1 = (u32)(u8)g_out[fsz + 3U] | ((u32)(u8)g_out[fsz + 4U] << 8)
                   | ((u32)(u8)g_out[fsz + 5U] << 16) | ((u32)(u8)g_out[fsz + 6U] << 24);

            bad += hcheck("DEEPWIN frames increment seq (first_seq, +1, ...)",
                          (s0 == sq0) && (s1 == (sq0 + 1U)));
        }
        /* 尾部窗口：start=3000 len=72 ⇒ 1 帧 ns=72（**部分帧**，不是 1024） */
        hsend("DEEPWIN 3000 72");
        okpay = 1U;
        for (j = 0U; j < 72U; j++) {
            u32 off = 11U + (2U * j);
            u32 code = (u32)(u8)g_out[off] | ((u32)(u8)g_out[off + 1U] << 8);

            if (code != (((3000U + j) * 7U) & 0xFFFU)) { okpay = 0U; break; }
        }
        bad += hcheck("DEEPWIN partial frame: ns=72 (13+2*72 bytes) + trailer, ends at n",
                      (okpay != 0U)
                      && (g_tx_bytes >= (13U + (2U * 72U)))
                      && (g_tx_bytes <= ((13U + (2U * 72U)) + 80U)));
        /* 最小窗口 len=16 */
        hsend("DEEPWIN 16 16");
        bad += hcheck("DEEPWIN len=16 (lower bound) -> one ns=16 frame",
                      (g_tx_bytes >= (13U + 32U))
                      && (g_tx_bytes <= ((13U + 32U) + 80U))
                      && (hout_has("# DEEPWIN start=16 len=16 n=3072 frames=1") != 0));

        /* ---- ⑥ core_v21 / DEEP_FEED：非阻塞武装 + STAT 五元组 ---- */
        g_host_rtl_caps = (21U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                        | RTL_CAP_DEEP_FEED;
        hsend("TRG 0");
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        host_fifo_fill(1024U);
        pops0 = g_host_pops;
        fr0   = g_frames;
        hsend("REC 2");
        bad += hcheck("REC 2 on core_v21 arms nonblocking: armed=1 pre=2048 mode=f done=0 trig=0",
                      (g_last_rc == 0U)
                      && (hout_has("# REC armed=1 pre=2048 post=1024 mode=f done=0 trig=0") != 0));
        bad += hcheck("REC nonblocking sends no frame and drains no FIFO sample",
                      (g_frames == fr0) && (g_host_pops == pops0));
        hsend("STAT");
        bad += hcheck("STAT rec=1/0/0/0/<trig> right after a nonblocking arm",
                      strstr(g_out, " rec=1/0/0/0/") != NULL);
        /* force 模式 done 在"触发后 post 个样本" ⇒ 推 1024 个转换就冻结 */
        host_fifo_fill(1024U);
        hsend("STAT");
        bad += hcheck("STAT rec=0/1/1/0/ once force+post samples streamed in",
                      strstr(g_out, " rec=0/1/1/0/") != NULL);
        /* 这条记录 n=3072 ⇒ DEEPWIN 在 feed 路径上同样可读 */
        hsend("DEEPWIN 1024 1024");
        okpay = 1U;
        for (j = 0U; j < SCOPE_NS_MAX; j++) {
            u32 off = 11U + (2U * j);
            u32 code = (u32)(u8)g_out[off] | ((u32)(u8)g_out[off + 1U] << 8);

            if (code != (((1024U + j) * 7U) & 0xFFFU)) { okpay = 0U; break; }
        }
        bad += hcheck("DEEPWIN reads the feed-path record too (pattern exact, n=3072)",
                      (okpay != 0U)
                      && (hout_has("# DEEPWIN start=1024 len=1024 n=3072 frames=1") != 0));

        /* ---- ⑦ t 模式：预热 warm 的实时转变 + done 后收闸门 ---- */
        hsend("TRG 1 R");
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        host_fifo_fill(1024U);
        hsend("REC 2 t");
        bad += hcheck("REC 2 t nonblocking arms and reports mode=t",
                      (g_last_rc == 0U)
                      && (hout_has("# REC armed=1 pre=2048 post=1024 mode=t done=0 trig=0") != 0));
        host_fifo_fill(1024U);          /* delta = 1024 < pre */
        hsend("STAT");
        bad += hcheck("STAT rec= armed but warm=0 before pre samples streamed in",
                      strstr(g_out, " rec=1/0/0/0/") != NULL);
        host_fifo_fill(1024U);          /* delta = 2048 == pre */
        hsend("STAT");
        bad += hcheck("STAT rec= warm=1 once pre samples streamed in (not done yet)",
                      strstr(g_out, " rec=1/1/0/0/") != NULL);
        host_fifo_fill(1024U);          /* delta = 3072 == n ⇒ done */
        hsend("STAT");
        bad += hcheck("STAT rec=0/1/1/0/ after trigger+post (early=0 on a warm record)",
                      strstr(g_out, " rec=0/1/1/0/") != NULL);
        bad += hcheck("t-mode record closes the trigger gate and clears sticky fired",
                      (g_host_deep_trigopen == 0U)
                      && ((g_mm[IDX_TRIG_ST] & TRIG_ST_FIRED) == 0U));

        /* ---- ⑧ early=1：触发早于预热完成 ---- */
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        host_fifo_fill(1024U);
        g_host_deep_feed_trig_fix = 512U;      /* 沿在预热完成前就来了 */
        hsend("REC 2 t");
        host_fifo_fill(2048U);                 /* delta 2048 >= 512+1024 ⇒ done */
        hsend("STAT");
        bad += hcheck("STAT rec=0/0/1/1/ when the edge came before warm (early=1)",
                      strstr(g_out, " rec=0/0/1/1/") != NULL);
        g_host_deep_feed_trig_fix = 0xFFFFFFFFU;

        /* ---- ⑨ feed 路径的阻塞版：不发帧、不排空、trailer 字段齐全 ---- */
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        host_fifo_fill(1024U);
        g_host_deep_done_after_ms = 1U;        /* 时间夹具：1 ms 后 done（无转换）*/
        pops0 = g_host_pops;
        fr0   = g_frames;
        hsend("REC 1 w");
        bad += hcheck("REC 1 w on core_v21: blocking trailer armed=0 pre=1024 n=2048 "
                      "mode=f done=1 early=0",
                      (g_last_rc == 0U)
                      && (hout_has("# REC armed=0 pre=1024 post=1024 mode=f done=1 "
                                   "n=2048 frames=2 trig=") != 0)
                      && (hout_has(" early=0") != 0));
        bad += hcheck("feed-path blocking REC drains zero FIFO samples (decoupled take)",
                      (g_host_pops == pops0) && (g_frames == fr0));
        /* t 模式 + 时间夹具：从 arm 起 0 个转换就 done ⇒ 预热没完成 ⇒ early=1 */
        host_fifo_fill(1024U);
        hsend("REC 2 t w");
        bad += hcheck("blocking t-mode with the edge before warm reports early=1",
                      (g_last_rc == 0U) && (hout_has(" early=1") != 0));
        g_host_deep_done_after_ms = 0U;

        /* ---- ⑩ 满环：depth=0 ⇒ n=131072（17 位字段回绕）---- */
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        g_host_deep_depth = 0U;                /* 满环 */
        g_host_deep_done  = 1U;
        g_host_deep_trig  = 0x1234U;
        hsend("DEEPWIN 131056 16");
        bad += hcheck("DEEPWIN on a full ring (depth=0) -> n=131072, last 16 points",
                      (g_last_rc == 0U)
                      && (hout_has("# DEEPWIN start=131056 len=16 n=131072 frames=1") != 0));
        hsend("DEEPWIN 131057 16");            /* start+len = 131073 > 131072 */
        bad += hcheck("DEEPWIN full-ring boundary start+len > 131072 -> 400",
                      g_last_rc == (u32)ERR_BAD_ARG);
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);

        /* ---- ⑪ STOP 语义：武装未 done ⇒ 中止；已 done ⇒ 保留 ---- */
        host_fifo_fill(1024U);
        hsend("REC 2 t");                      /* 武装、不推进 ⇒ 未 done */
        bad += hcheck("REC arms again after a finished record (armed, not done)",
                      (g_last_rc == 0U) && (hout_has(" done=0 trig=0") != 0));
        hsend("STOP");
        hsend("STAT");
        bad += hcheck("STOP aborts an armed-not-done record (rec=0/0/0/0/...)",
                      strstr(g_out, " rec=0/0/0/0/") != NULL);
        hsend("DEEPWIN 0 16");
        bad += hcheck("after STOP-abort there is no frozen record -> 500",
                      (g_last_rc == (u32)ERR_HW)
                      && (hout_has("no frozen record") != 0));
        /* 已 done 的记录：STOP 只是停连续出帧，记录必须留着 */
        host_fifo_fill(1024U);
        hsend("REC 1");
        host_fifo_fill(1024U);                 /* force+post ⇒ done */
        hsend("STOP");
        hsend("STAT");
        bad += hcheck("STOP keeps a finished record (rec done stays 1)",
                      (g_last_rc == 0U)
                      && (strstr(g_out, " rec=0/1/1/0/") != NULL));
        hsend("DEEPWIN 0 16");
        bad += hcheck("the preserved record is still readable after STOP",
                      (g_last_rc == 0U)
                      && (hout_has("# DEEPWIN start=0 len=16 n=2048 frames=1") != 0));

        /* 还原：位流夹具回到 core_v20、无冻结记录、TRG 0 / FMT 1 给 housekeeping */
        g_host_rtl_caps = 0U;
        g_host_deep_trig = 0U;
        mmio_wr(IDX_DEEP_CTL, DEEP_CTL_ABORT);
        hsend("TRG 0");
        hsend("FMT 1");
    }

    /* =========================================================================
     * ★ v1.16.0：预览包络（ENV 1）走软核 task 4 + ARM 参考核对/回落 + STAT envrv
     * ★ v1.16.0 P2b：NS 泛化到 [128,1024] —— task 4 的 k=step=NS/128（1..8），
     *   drain NS 点后再 pad 弹掉 1024-NS 点让 tap 录满冻结；软核只读 tap 前 128*step 点；
     *   NS<128 仍走 ARM（env_build 的复制语义）；NS=64 与短帧都回落 arm。
     * 假硬件：core_v23 的 RTL_CAPS = 0x0000_173F（core 23 + bit5 ENV_TASK + bit4 邮箱可达；
     *   旧 core_v22 = 0x163F，bit5 也在但旧 dispatcher 只认 k=0 ⇒ k=step 被拒 ⇒ 自动回落）、
     * 常驻分派器（featver 0x46540003，`RVLOAD dispatch` 装进 IROM ⇒ g_host_rv_img=3）、
     * 假 task 4 = host_env_serve(step)（§3a：读冻结 tap 前 128*step 点、step 点一桶、
     *   结果字 (max<<16)|min 推 idx29、idx30=128 发布；tap_ready=0 时 ACK done 但不发布）。
     * 假板 tap 在"第 1024 个被弹出的样本"落盘时冻结（host_zip_freeze）⇒ 只有 drain+pad
     *   正好 1024 pops 才会发布；漏 pad 就会 arm（判据 ⑤ 的 envrv=rv 就是在证明 pad 生效）。
     * ★ host 是**开发构建**（SCOPE_RVZIP_EN=1，RVZ 分支在编）：只要 idx33=MAGIC 且
     *   featver=分派器，RVZ 就先占 tap（契约：开发构建里 FEATX/RVZ 优先，ENV 回 ARM）。
     *   要测 ENV 真拿到 tap 的路径，夹具把 idx33 拨 0 + g_host_tap_force=1（模拟
     *   产品构建里 RVZ 整段不编、但 core_v23 的 tap 硬件仍在）；判据 ⑧ 再把 idx33
     *   拨回 MAGIC，验证 RVZ 占 tap 时 ENV 确实回落 ARM。
     * 判据（task-17 的八类 + task-22 的 NS 泛化）：
     *   ① core_v23 + ENV1 + NS1024：envrv=rv，k=8，帧 128 对 == 软核结果 == ARM 参考；
     *   ② 注入软核结果错 1 桶：envrv=bad，发出去的帧 == ARM 参考（不静默错）；
     *   ③ 注入 task 超时/无 ACK：envrv=arm，帧仍正确、不挂死、下一帧恢复；
     *      （另钉 res_done 残留：旧 res_done=1 + 本次不发布 ⇒ 必须 arm，不许拿旧值）
     *   ④ 老位流（无 bit5）：envrv=arm，tap/task 零额外写；
     *   ⑤ NS∈{512,233,128,1022}：envrv=rv，k=step（4/1/1/7），帧==参考，pad 后 tap 冻结；
     *   ⑤b NS=64（<128）：envrv=arm，不 arm/不 pad/不发 task，帧==参考（复制语义）；
     *   ⑤c 短帧（n<NS）：envrv=arm、握手清干净、不 pad，下一帧恢复 rv；
     *   ⑤d core_v22 旧 dispatcher（只认 k=0）：k=step 回 err ⇒ 自动回落 arm、下一帧恢复；
     *   ⑥ ENV 0：envrv=none，无 task；
     *   ⑦ 非预览命令（MEAS）即使 ENV 1 也不 arm/task/改 envrv；
     *   ⑧ 开发构建 FEATX/RVZ 占用 tap 时 ENV 回落 ARM。
     * 另钉：假板去重（同一任务字重写不重跑）与 epoch（每帧换 epoch 才重跑）、
     *   失败后握手已清（res_done/tap_ready=0，下一帧还能冻结）、task 字 k=step。
     * ====================================================================== */
    {
        u16 ref[SCOPE_ENV_VALS];
        u32 arms0, tasks0, writes0, envruns0, pub0, wlast = 0U, ops0;
        const u32 caps22 = (22U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                         | RTL_CAP_RV_TASK | RTL_CAP_DEEP_FEED | RTL_CAP_CPU_RD_EXT
                         | RTL_CAP_RV_TASK_OK | RTL_CAP_ENV_TASK;
        const u32 caps23 = (23U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                         | RTL_CAP_RV_TASK | RTL_CAP_DEEP_FEED | RTL_CAP_CPU_RD_EXT
                         | RTL_CAP_RV_TASK_OK | RTL_CAP_ENV_TASK;

        hsend("TRG 0");
        hsend("NS 1024");
        hsend("ENV 0");
        hsend("FMT 1");
        g_host_zip_badcrc = 0U;
        g_host_zip_badcmp = 0U;
        g_host_zip_badlen = 0U;
        g_host_env_bad_bucket = 0U;
        g_host_env_no_publish = 0U;
        g_host_env_old_dispatch = 0U;
        g_host_rv_ack_dead = 0U;
        g_host_tap_force = 0U;
        g_host_zip_ver = RV_ZIP_VER_MAGIC;
        rvz_feat_forget();

        /* ---- 0) 初始 envrv=none，且它排在 rec= 之后、整行最后 ---- */
        hsend("STAT");
        bad += hcheck("ENV-init STAT: ' envrv=none' is the last field (after rec=)",
                      (strstr(g_out, " rec=") != NULL)
                      && (strstr(g_out, " envrv=none") != NULL)
                      && (strstr(g_out, " rec=") < strstr(g_out, " envrv=none"))
                      && (henv_stat_ends("none") != 0));

        /* ---- 1) core_v23 夹具：caps=0x173F + 常驻分派器 + tap 可用（RVZ 让位）---- */
        g_host_rtl_caps = caps23;
        g_host_tap_force = 1U;
        hsend("RVLOAD dispatch");
        bad += hcheck("ENV fixture: core_v23 caps = 0x173F + dispatcher image loaded",
                      (g_last_rc == 0U) && (g_host_rtl_caps == 0x173FU)
                      && (strstr(g_out, "featver=0x46540003") != NULL));
        g_host_zip_ver = 0U;         /* idx33=0 ⇒ rvz_feature()=NONE，ENV 才拿得到 tap */
        rvz_feat_forget();
        hsend("ENV 1");

        /* ---- ① core_v23 + ENV1 + NS1024：envrv=rv，k=8，帧==软核==参考 ---- */
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        arms0 = g_host_tap_arms;
        tasks0 = g_host_task_runs;
        writes0 = g_host_rv_task_writes;
        envruns0 = g_host_env_runs;
        pub0 = g_host_pub_cnt;
        hsend("CAP");
        printf("\n");   /* 帧体没有换行：先补一个，让下面的 ok 行独立可数（只影响 host 控制台） */
        bad += hcheck("ENV1 rv: 525 B envelope frame (13 + 256*2, ns=256, no PACK12/RVZ)",
                      (g_last_rc == 0U) && (henv_frame_eq(ref) != 0));
        bad += hcheck("ENV1 rv: frame 128 pairs == ARM reference (computed independently)",
                      henv_frame_eq(ref) != 0);
        bad += hcheck("ENV1 rv: task 4 ran exactly once (1 tap arm, +1 task, +1 publish)",
                      (g_host_tap_arms == (arms0 + 1U))
                      && (g_host_env_runs == (envruns0 + 1U))
                      && (g_host_task_runs == (tasks0 + 1U))
                      && (g_host_rv_task_writes == (writes0 + 1U))
                      && (g_host_pub_cnt == (pub0 + 1U)));
        bad += hcheck("ENV1 rv: task word = {k=8 (step), epoch, task=4} (k = NS/128 = 8)",
                      ((g_host_rv_task & 0xFFFFU) == (u32)RV_TASK_ENV)
                      && (((g_host_rv_task >> 24) & 0xFFU) == 8U));
        {
            u32 p, okcs = 1U;

            for (p = 0U; p < SCOPE_ENV_PAIRS; p++) {
                u32 want = ((u32)ref[(2U * p) + 1U] << 16) | (u32)ref[2U * p];

                if (g_host_res[p] != want) { okcs = 0U; }
            }
            bad += hcheck("ENV1 rv: softcore result words == (max<<16)|min of the reference",
                          okcs != 0U);
        }
        bad += hcheck("ENV1 rv: ack cleared res_done/tap_ready (next frame can freeze)",
                      (g_host_res_done == 0U) && (g_host_tap_ready == 0U)
                      && (g_host_res_len == SCOPE_ENV_PAIRS));
        hsend("STAT");
        bad += hcheck("ENV1 rv: STAT ends with ' envrv=rv' after rec=",
                      (strstr(g_out, " rvz=none") != NULL)
                      && (henv_stat_ends("rv") != 0));
        {
            const char *pp = strstr(g_out, " period=");
            const char *pd = strstr(g_out, " denv=");
            const char *pb = strstr(g_out, " bauto=");
            const char *pr = strstr(g_out, " rec=");
            const char *pe = strstr(g_out, " envrv=");

            bad += hcheck("STAT field order kept: period -> denv -> bauto -> rec -> envrv",
                          (pp != NULL) && (pd != NULL) && (pb != NULL)
                          && (pr != NULL) && (pe != NULL)
                          && (pp < pd) && (pd < pb) && (pb < pr) && (pr < pe));
        }

        /* ---- ② 注入软核结果错 1 桶：envrv=bad，发出去的帧 == ARM 参考 ---- */
        g_host_env_bad_bucket = 1U;
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        hsend("CAP");
        printf("\n");
        bad += hcheck("ENV1 bad: the frame sent is the ARM reference (no silent wrong bucket)",
                      henv_frame_eq(ref) != 0);
        {
            u32 w0 = ((u32)ref[1] << 16) | (u32)ref[0];

            bad += hcheck("ENV1 bad: the softcore result really differed from the reference",
                          (g_host_res[0] != w0));
        }
        hsend("STAT");
        bad += hcheck("ENV1 bad: softcore got 1 bucket wrong -> STAT envrv=bad",
                      (g_last_rc == 0U) && (henv_stat_ends("bad") != 0));
        g_host_env_bad_bucket = 0U;

        /* ---- ③ 注入"分派器装死"：ACK 超时 ⇒ envrv=arm，帧仍正确、不挂死、下一帧恢复 ---- */
        g_host_rv_ack_dead = 1U;
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        hsend("CAP");
        printf("\n");
        bad += hcheck("ENV1 timeout: dead dispatcher -> frame still sent (525 B, ARM reference)",
                      (g_last_rc == 0U) && (henv_frame_eq(ref) != 0));
        bad += hcheck("ENV1 timeout: handshake cleared so the next frame can freeze",
                      (g_host_res_done == 0U) && (g_host_tap_ready == 0U));
        hsend("STAT");
        bad += hcheck("ENV1 timeout: STAT envrv=arm (not rv, not bad)",
                      henv_stat_ends("arm") != 0);
        g_host_rv_ack_dead = 0U;
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        envruns0 = g_host_env_runs;
        hsend("CAP");
        printf("\n");
        bad += hcheck("ENV1 recovery: the next frame is envrv=rv and task 4 runs again",
                      (g_last_rc == 0U) && (henv_frame_eq(ref) != 0)
                      && (g_host_env_runs == (envruns0 + 1U)));
        hsend("STAT");
        bad += hcheck("ENV1 recovery: STAT envrv=rv after the timeout",
                      henv_stat_ends("rv") != 0);

        /* ---- ③b res_done 残留：旧 res_done=1 + 本次"不发布" ⇒ 必须 arm，不拿旧值 ---- */
        g_host_env_no_publish = 1U;
        g_host_res_done = 1U;
        g_host_res_len  = SCOPE_ENV_PAIRS;
        for (wlast = 0U; wlast < SCOPE_ENV_PAIRS; wlast++) { g_host_res[wlast] = 0xDEADBEEFU; }
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        hsend("CAP");
        printf("\n");
        bad += hcheck("ENV1 stale res_done: frame falls back to the ARM reference (no 0xDEADBEEF)",
                      henv_frame_eq(ref) != 0);
        hsend("STAT");
        bad += hcheck("ENV1 stale res_done: cleared before arming -> publish missed -> envrv=arm",
                      (g_last_rc == 0U) && (henv_stat_ends("arm") != 0));
        g_host_env_no_publish = 0U;

        /* ---- ④ 老位流（core_v21，无 bit5）：envrv=arm，tap/task 零额外写 ---- */
        g_host_rtl_caps = (21U << RTL_CAPS_CORE_SHIFT) | RTL_CAP_TRIGOPEN
                        | RTL_CAP_RV_TASK | RTL_CAP_CPU_RD_EXT | RTL_CAP_RV_TASK_OK;
        g_host_zip_ver = 0U;
        rvz_feat_forget();
        arms0 = g_host_tap_arms;
        writes0 = g_host_rv_task_writes;
        envruns0 = g_host_env_runs;
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        hsend("CAP");
        printf("\n");
        bad += hcheck("ENV old bitstream (no bit5): envrv=arm, frame == ARM reference",
                      (g_last_rc == 0U) && (henv_frame_eq(ref) != 0));
        hsend("STAT");
        bad += hcheck("ENV old bitstream: STAT envrv=arm", henv_stat_ends("arm") != 0);
        bad += hcheck("ENV old bitstream: zero extra tap/task writes (no arm, no task 4)",
                      (g_host_tap_arms == arms0) && (g_host_rv_task_writes == writes0)
                      && (g_host_env_runs == envruns0));
        ops0 = g_host_zip_ops;
        host_fifo_fill(1024U);
        hsend("CAP");
        printf("\n");
        bad += hcheck("ENV old bitstream: 2nd frame touches idx26..33 zero times (no extra MMIO)",
                      (g_host_zip_ops == ops0) && (g_host_tap_arms == arms0)
                      && (g_host_rv_task_writes == writes0) && (g_host_env_runs == envruns0));

        /* ---- ⑤ NS∈[128,1024] 走软核：k=step=NS/128；drain NS + pad(1024-NS) 让 tap 冻结 ----
         * 每个 NS 钉三件事：① 帧 525 B 且 128 对 == ARM 参考（step=n/128，只用前 128*step 点）、
         * 软核结果 128 字逐桶 == 参考；② 只 arm 1 次、task 4 跑 1 次、发布 +1、任务字
         * k=step（512→4、233→1、128→1、1022→7）；③ STAT envrv=rv 且 ack 清干净。
         * NS=233/1022 不是 128 的整数倍：参考与软核都只覆盖前 128*step 点（233→前 128、
         * 1022→前 896），pad 把 tap 喂到 1024 才冻结（漏 pad 就等不到发布 ⇒ envrv 不会是 rv）。*/
        g_host_rtl_caps = caps23;
        g_host_zip_ver = 0U;
        rvz_feat_forget();
        {
            static const u32 ns_tab[4] = { 512U, 233U, 128U, 1022U };
            u32 ti;

            for (ti = 0U; ti < 4U; ti++) {
                u32 ns = ns_tab[ti], step = ns / 128U;
                char cmd[24], what[128];

                (void)snprintf(cmd, sizeof cmd, "NS %u", (unsigned)ns);
                hsend(cmd);
                arms0 = g_host_tap_arms;
                writes0 = g_host_rv_task_writes;
                envruns0 = g_host_env_runs;
                pub0 = g_host_pub_cnt;
                host_fifo_fill(1024U);
                henv_ref(g_host_src, ns, ref);
                hsend("CAP");
                printf("\n");
                (void)snprintf(what, sizeof what,
                               "ENV NS=%u rv: k=%u (step), 1 arm/pub, 525 B frame == ARM reference",
                               (unsigned)ns, (unsigned)step);
                bad += hcheck(what, (g_last_rc == 0U) && (henv_frame_eq(ref) != 0)
                                    && (g_host_tap_arms == (arms0 + 1U))
                                    && (g_host_env_runs == (envruns0 + 1U))
                                    && (g_host_pub_cnt == (pub0 + 1U))
                                    && (g_host_rv_task_writes == (writes0 + 1U))
                                    && (((g_host_rv_task >> 24) & 0xFFU) == step)
                                    && ((g_host_rv_task & 0xFFFFU) == (u32)RV_TASK_ENV));
                {
                    u32 p, okcs = 1U;

                    for (p = 0U; p < SCOPE_ENV_PAIRS; p++) {
                        u32 w2 = ((u32)ref[(2U * p) + 1U] << 16) | (u32)ref[2U * p];

                        if (g_host_res[p] != w2) { okcs = 0U; }
                    }
                    (void)snprintf(what, sizeof what,
                                   "ENV NS=%u rv: 128 softcore words == reference (step %u, first %u pts)",
                                   (unsigned)ns, (unsigned)step, (unsigned)(128U * step));
                    bad += hcheck(what, okcs != 0U);
                }
                hsend("STAT");
                (void)snprintf(what, sizeof what,
                               "ENV NS=%u rv: STAT envrv=rv; ack cleared res_done/tap_ready",
                               (unsigned)ns);
                bad += hcheck(what, (henv_stat_ends("rv") != 0)
                                    && (g_host_res_done == 0U) && (g_host_tap_ready == 0U)
                                    && (g_host_res_len == SCOPE_ENV_PAIRS));
            }
        }

        /* ---- ⑤b NS=64（<128）：走 ARM（env_build 复制语义），不 arm / 不 pad / 不发 task ---- */
        hsend("NS 64");
        arms0 = g_host_tap_arms;
        writes0 = g_host_rv_task_writes;
        envruns0 = g_host_env_runs;
        pub0 = g_host_pub_cnt;
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 64U, ref);
        hsend("CAP");
        printf("\n");
        bad += hcheck("ENV NS=64 (<128): ARM fallback, frame == reference (replication, 525 B)",
                      (g_last_rc == 0U) && (henv_frame_eq(ref) != 0));
        hsend("STAT");
        bad += hcheck("ENV NS=64: envrv=arm; no tap arm / no pad / no task 4",
                      (henv_stat_ends("arm") != 0)
                      && (g_host_tap_arms == arms0) && (g_host_rv_task_writes == writes0)
                      && (g_host_env_runs == envruns0) && (g_host_tap_arm == 0U)
                      && (g_host_pub_cnt == pub0));
        hsend("NS 1024");

        /* ---- ⑤c 短帧（n=512 < NS=1024）：不 pad、不发 task，握手清干净，下一帧恢复 ---- */
        arms0 = g_host_tap_arms;
        envruns0 = g_host_env_runs;
        host_fifo_fill(512U);
        henv_ref(g_host_src, 512U, ref);
        hsend("CAP");                    /* 只要到 512 点：env_try=1 已 arm，但 n<want */
        printf("\n");
        bad += hcheck("ENV short frame (n=512 < NS=1024): frame == ARM reference (525 B)",
                      (g_last_rc == 0U) && (henv_frame_eq(ref) != 0));
        hsend("STAT");
        bad += hcheck("ENV short frame: envrv=arm, no task 4, handshake cleared (no pad)",
                      (henv_stat_ends("arm") != 0)
                      && (g_host_env_runs == envruns0)
                      && (g_host_tap_arms == (arms0 + 1U))
                      && (g_host_res_done == 0U) && (g_host_tap_ready == 0U));
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        envruns0 = g_host_env_runs;
        hsend("CAP");
        printf("\n");
        bad += hcheck("ENV short-frame recovery: next frame envrv=rv, k=8, frame == reference",
                      (g_last_rc == 0U) && (henv_frame_eq(ref) != 0)
                      && (g_host_env_runs == (envruns0 + 1U))
                      && (((g_host_rv_task >> 24) & 0xFFU) == 8U));
        hsend("STAT");
        bad += hcheck("ENV short-frame recovery: STAT envrv=rv",
                      henv_stat_ends("rv") != 0);

        /* ---- ⑤d core_v22 旧 dispatcher（只认 k=0）：k=step 回 err ⇒ 自动回落 ARM、不挂死 ---- */
        g_host_rtl_caps = caps22;
        g_host_zip_ver = 0U;
        rvz_feat_forget();
        g_host_env_old_dispatch = 1U;
        arms0 = g_host_tap_arms;
        envruns0 = g_host_env_runs;
        pub0 = g_host_pub_cnt;
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        hsend("CAP");
        printf("\n");
        bad += hcheck("ENV old core_v22 dispatcher (k=0 only): k=8 err -> frame == ARM reference",
                      (g_last_rc == 0U) && (henv_frame_eq(ref) != 0)
                      && (g_host_env_runs == envruns0) && (g_host_pub_cnt == pub0)
                      && (g_host_tap_arms == (arms0 + 1U))
                      && (((g_host_rv_task >> 24) & 0xFFU) == 8U));
        hsend("STAT");
        bad += hcheck("ENV old core_v22 dispatcher: envrv=arm, handshake cleared (safe fallback)",
                      (henv_stat_ends("arm") != 0)
                      && (g_host_res_done == 0U) && (g_host_tap_ready == 0U));
        g_host_env_old_dispatch = 0U;
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        envruns0 = g_host_env_runs;
        hsend("CAP");
        hsend("STAT");
        bad += hcheck("ENV after old-dispatcher fallback: next frame back to envrv=rv",
                      (g_last_rc == 0U) && (henv_stat_ends("rv") != 0)
                      && (g_host_env_runs == (envruns0 + 1U)));

        /* ---- ⑥ ENV 0：envrv=none，无 task 4 ---- */
        hsend("ENV 0");
        hsend("STAT");
        bad += hcheck("ENV 0: writing ENV 0 resets envrv to none",
                      henv_stat_ends("none") != 0);
        arms0 = g_host_tap_arms;
        writes0 = g_host_rv_task_writes;
        envruns0 = g_host_env_runs;
        host_fifo_fill(1024U);
        hsend("CAP");                    /* ENV 0 + FMT 1 ⇒ 原始 1024 点帧（2061 B） */
        hsend("STAT");
        bad += hcheck("ENV 0: no task 4 / no tap arm on the raw frame, envrv stays none",
                      (g_last_rc == 0U) && (henv_stat_ends("none") != 0)
                      && (g_host_tap_arms == arms0)
                      && (g_host_rv_task_writes == writes0)
                      && (g_host_env_runs == envruns0));

        /* ---- ⑦ 非预览命令（MEAS）即使 ENV 1 也不 arm/task/改 envrv ---- */
        hsend("ENV 1");
        arms0 = g_host_tap_arms;
        writes0 = g_host_rv_task_writes;
        envruns0 = g_host_env_runs;
        host_fifo_fill(1024U);
        hsend("MEAS");
        bad += hcheck("MEAS is not a preview caller: ENV 1 does not arm tap / post task 4",
                      (g_last_rc == 0U) && (g_host_tap_arms == arms0)
                      && (g_host_rv_task_writes == writes0)
                      && (g_host_env_runs == envruns0));
        hsend("STAT");
        bad += hcheck("MEAS leaves envrv=none (non-preview callers do not update it)",
                      henv_stat_ends("none") != 0);

        /* ---- ⑧ 开发构建：RVZ / FEATX 占用 tap 时 ENV 回落 ARM ---- */
        g_host_rtl_caps = caps23;
        g_host_zip_ver = RV_ZIP_VER_MAGIC;
        rvz_feat_forget();
        host_fifo_fill(1024U);
        henv_ref(g_host_src, 1024U, ref);
        arms0 = g_host_tap_arms;
        tasks0 = g_host_task_runs;
        envruns0 = g_host_env_runs;
        hsend("CAP");                    /* ENV 1 + FMT 1 + 1024 点：RVZ 先占 tap */
        printf("\n");
        bad += hcheck("RVZ priority: RVZ takes the tap (1 arm, +1 task), ENV frame == ARM ref",
                      (g_last_rc == 0U) && (henv_frame_eq(ref) != 0)
                      && (g_host_tap_arms == (arms0 + 1U))
                      && (g_host_task_runs == (tasks0 + 1U))
                      && (g_host_env_runs == envruns0));
        hsend("STAT");
        bad += hcheck("STAT: envrv=arm while rvz=ok (dev build RVZ priority)",
                      (hout_has(" rvz=ok") != 0) && (henv_stat_ends("arm") != 0));
        host_fifo_fill(1024U);
        envruns0 = g_host_env_runs;
        hsend("FEATX");
        bad += hcheck("FEATX under ENV 1: task 3 takes the tap, no task 4, FEATX still exact",
                      (g_last_rc == 0U)
                      && (strstr(g_out, "# FEATX mismatch=0 items=10") != NULL)
                      && (g_host_env_runs == envruns0));

        /* ---- ⑨ 假板去重 / epoch：同一 32 位任务字重写不重跑；新 epoch 才重跑 ---- */
        g_host_zip_ver = 0U;             /* 回到 ENV 拿 tap 的夹具 */
        rvz_feat_forget();
        host_fifo_fill(1024U);
        envruns0 = g_host_env_runs;
        pub0 = g_host_pub_cnt;
        hsend("CAP");
        hsend("STAT");
        bad += hcheck("ENV dedup fixture: one ENV frame -> envrv=rv, one task 4 run/pub",
                      (g_last_rc == 0U) && (henv_stat_ends("rv") != 0)
                      && (g_host_env_runs == (envruns0 + 1U))
                      && (g_host_pub_cnt == (pub0 + 1U)));
        {
            u32 runs1 = g_host_env_runs, pub1 = g_host_pub_cnt, ack1 = g_host_rv_ack;
            u32 epoch1 = (g_host_rv_task >> 16) & 0xFFU;

            wlast = g_host_rv_task;
            mmio_wr(IDX_RV_TASK, wlast);   /* 同一 32 位字重写（不是固件路径，测假板） */
            bad += hcheck("fake dispatcher de-dupes: same task word does not re-run/re-publish",
                          (g_host_env_runs == runs1) && (g_host_pub_cnt == pub1)
                          && (g_host_rv_ack == ack1));
            host_fifo_fill(1024U);
            hsend("CAP");
            hsend("STAT");
            bad += hcheck("new epoch runs again: next frame has a different epoch, envrv=rv",
                          (g_last_rc == 0U) && (henv_stat_ends("rv") != 0)
                          && (((g_host_rv_task >> 16) & 0xFFU) != epoch1)
                          && (g_host_env_runs == (runs1 + 1U)));
        }

        /* 还原：位流夹具回到 core_v21 + 常规镜像；ENV 0 / FMT 1 / NS 1024 给 housekeeping */
        g_host_rtl_caps = 0U;
        g_host_zip_ver = RV_ZIP_VER_MAGIC;
        g_host_tap_force = 0U;
        g_host_env_bad_bucket = 0U;
        g_host_env_no_publish = 0U;
        g_host_env_old_dispatch = 0U;
        g_host_rv_ack_dead = 0U;
        hsend("RVLOAD");
        hsend("ENV 0");
        hsend("FMT 1");
        hsend("NS 1024");
    }

    housekeeping();

    {
        u32 i, meta, hz;
        for (i = 0U; i < 1024U; i++) {
            g_samp[i] = (u16)(((i % 32U) < 16U) ? 3900U : 3100U);
        }
        host_out_reset();
        g_envrv_got = 0U;
        frame_bin_measured_env(1024U, 0U);
        meta = 11U + 512U;
        hz = (u32)(u8)g_out[meta + 12U] | ((u32)(u8)g_out[meta + 13U] << 8)
           | ((u32)(u8)g_out[meta + 14U] << 16) | ((u32)(u8)g_out[meta + 15U] << 24);
        bad += hcheck("measured preview: envelope + same-frame RMS and period",
                      (g_tx_bytes == 545U) && (((u8)g_out[10] & 0x41U) == 0x41U)
                      && ((u8)g_out[meta + 6U] == 0U) && ((u8)g_out[meta + 7U] == 25U)
                      && (hz == (frame_fs_hz() * 1000U + 16U) / 32U));

        g_samp[232] = 4095U;
        host_out_reset();
        frame_bin_measured_env(233U, 0U);
        meta = 11U + 464U;
        bad += hcheck("measured preview: partial final bucket preserves the last sample",
                      (g_tx_bytes == 497U)
                      && ((u8)g_out[meta - 2U] == 0xFFU) && ((u8)g_out[meta - 1U] == 0x0FU)
                      && ((u8)g_out[meta + 16U] == 233U));
    }

    {
        u32 i, bin = 5U, peak_q3, offset;
        u32 seq = g_seq;
        for (i = 0U; i < 256U; i++) {
            g_samp[i] = (u16)(2600 + (700 * fft_cos_q15((i * bin * 4U) % FFT_FULL_IDX)) / 32767);
        }
        host_out_reset();
        frame_bin_measured_env(256U, 0U);
        host_out_reset();
        spectrum_send();
        offset = 11U + 2U * bin;
        peak_q3 = (u32)(u8)g_out[offset] | ((u32)(u8)g_out[offset + 1U] << 8);
        bad += hcheck("board spectrum sends original seq and normalized single-sided peak",
                      (g_tx_bytes == 279U) && ((u8)g_out[10] == SCOPE_FLAG_SPEC)
                      && ((u8)g_out[3] == (u8)seq) && ((u8)g_out[275] == bin)
                      && (peak_q3 >= 5550U) && (peak_q3 <= 5650U) && (g_seq == seq));
    }

    printf("== %s (%d failure(s)) ==\n", (bad == 0) ? "PASS" : "FAIL", bad);
    return (bad == 0) ? 0 : 1;
}
#endif /* SCOPE_HOST_TEST */
