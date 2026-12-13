`timescale 1ns / 1ps
`default_nettype none

/* =============================================================================
 * xadc_sampler.sv — XADC 采样器（DRP 读 + 双通道交替 + FIFO）
 * -----------------------------------------------------------------------------
 * 板上 XADC 的两路模拟输入（EES-331 手册 §16，J5 排针）：
 *   J5-9/10  = ADC 辅助通道 11（AD11）→ FPGA 脚 A18 / A19 → DADDR = 0x1B
 *   J5-13/14 = ADC 辅助通道 6 （AD6 ）→ FPGA 脚 V13 / W13 → DADDR = 0x16
 *   量程 0–1 V，**超过 1.0 V 有损坏风险**（接信号源前必须分压并实测）。
 *
 * ★ 本模块**不写 XADC 配置寄存器**，理由很实在：
 *   XADC 的序列器配置（0x48/0x4A/0x4B 等）一旦写错，整颗 ADC 直接不转换，
 *   而上板之前无法验证 —— 那是最难查的一类错（"读回来的永远是 0"）。
 *   默认配置下 XADC 会连续扫描全部通道（片内温度/电压 + 辅助通道），
 *   读某个通道的 DRP 得到的永远是**该通道最近一次转换结果**。
 *   代价：每通道的有效新数据率 = 1 MSPS / 序列长度（约 17）≈ 59 kSPS。
 *   对数据记录仪（慢信号）完全够用；要更高再单独配置序列器。
 *
 * ★ POLL_HZ 决定的是**轮询**速率，不是转换速率：
 *   轮询快了只是重复读到同一个值，不会出错，只是浪费总线。
 *   这点必须写清楚 —— 否则软件里看到"相邻样本一模一样"会误判成 ADC 坏了。
 *
 * ★ 为什么 FIFO 放在 PL 而不是让 CPU 每次读 DRP：
 *   DRP 读有 DRDY 握手，CPU 逐次轮询会占满总线且抖动大；
 *   FIFO 让 CPU 按块取，采集节拍完全由硬件决定 —— 这正是"记录仪时基不抖"的来源。
 *
 * ★ 结构上有一条硬规矩：**一个寄存器只能在一个 always 块里被赋值**。
 *   第一版把 FIFO 写指针同时放在状态机和 FIFO 块里，两个 always 抢同一个 wp ——
 *   综合会报多驱动，仿真里表现为指针乱跳。现在状态机只产生"该写了"这个**条件**
 *   （do_wr 组合自 st），指针与计数全部交给下面的 FIFO 块。
 *
 * ★ 2026-11-29 v1 采集引擎（`ACQ_EN=1` 时启用；板级 board_top_ps_rec 传 1）
 *   ── 采样节拍：tick 每 `period` 拍一次（见下面「W3 运行时 period」）。
 *   ── 2026-12-01 之前它是编译期常量 `PERIOD = CLK_HZ/POLL_HZ`：板级传
 *      `CLK_HZ=36_111_000`（PS FCLK_CLK0 实测值）/ `POLL_HZ=115_740`，
 *      整数除法 36_111_000/115_740 = **312** ⇒ fs = 36_111_000/312
 *      = 115,740.4 Sa/s（STAT 实测报 115740，与 SPEC I2 的 fclk/312 一致）。
 *      312 = 4（DCLK→ADCCLK）× 3（序列通道）× 26（ADCCLK/conv），见 SPEC H1。
 *      ★ 这里只改"多久轮询一次"，DRP 的 4 步状态机与 XADC 序列器配置一个字没动。
 *
 * ★ W3（2026-12-01）：**采样节拍变成运行时寄存器** `idx64 SAMPLE_PERIOD` ⇒ 端口
 *   `period[15:0]`（`rec_mmio` 出，复位 312，钳在 8..4095）。同一颗位流两种模式：
 *     · period = **312** ⇒ 三通道序列（4 × 3 × 26）⇒ fs = fclk/312 ≈ 115.7 kSa/s（现状）
 *     · period = **104** ⇒ 单通道序列（4 × 1 × 26）⇒ fs = fclk/104 ≈ 347.2 kSa/s（3 倍）
 *   （fclk = 36.111 MHz 时 104 ⇒ 347,221 Sa/s；题面写的 349 kSa/s 是 fclk≈36.3 MHz 的口径。）
 *   ── 312/104 只是**两种已标定的取值**，寄存器本身不认"通道数"：它只数拍。
 *      换序列（DRP 0x41/0x48，见下 v3.0）与换 period 是两件独立的事，必须一起改才对。
 *   ── 只有节拍发生器（`ph`/`tick`）消费 `period`；DRP 状态机、FIFO、抽取/帧边界
 *      一个字都没动 ⇒ 改 period **不碰** FIFO 指针/帧计数，也不需要复位任何东西。
 *   ── `period` 悬空（z/x，老 TB 不接这根线）时退回 `PERIOD_DEF = CLK_HZ/POLL_HZ`，
 *      所以 tb_xadc_sampler / tb_acq_engine / tb_trig_gate / tb_awg / tb_recorder /
 *      tb_xadc_cfg 逐拍行为与改前完全一致（tb_trig_gate 就靠它拿 16 拍）。
 *   ── 合法窗口 8..4095 在这里**再钳一次**（rec_mmio 已经钳过）：越界值不许变成
 *      "0 拍一次"（那会让节拍发生器每拍都 tick，等于把 DRP 状态机拖死在 S_IDLE）。
 *   ── 全文件**只有节拍计数器**用过 312/PERIOD；**DRP/配置写的 256 拍看门狗不改**，
 *      它等的是 DRP 握手（2~3 拍），不是采样节拍 —— 与 period 无关，改它反而是错。
 *   ── `RATE_DIV` 抽取：抽点放在**转换结果 → FIFO 写**之间：第 1、1+R、1+2R…
 *      个转换结果进 FIFO，其余丢弃（不进 FIFO、不增 level），有效采样率 fs/R。
 *   ── `FRAME_NS` 帧边界：每收满 NS 个**真正入 FIFO 的样本**打一拍 `frame_stb`；
 *      边界样本本身照常写入，所以第 NS+1 个样本不会丢（FIFO 仍是环形）。
 *   ── `GCTL.RUN`：0 时真的不写 FIFO；转换照常跑，`sample_cnt` 照常涨。
 *   ── `GCTL.RESET`：单拍清 FIFO 指针/level/overflow/sample_cnt/帧计数。
 *   ── `sample_cnt`（idx40 ADC_CNT）从 v1 起按**真实转换次数**计（cap_now 一次 +1），
 *      与 RATE_DIV / RUN / FIFO 满无关 —— 固件读 idx40 的差分就是硬件实际采样率 fs。
 *      旧语义是"每写一次 FIFO +1"，RATE_DIV>1 时会把它报小 RATE 倍、FIFO 满时会停住。
 * ★ 2026-11-29 v1 触发闸门（`TRIG_GATE=1` 时启用；板级 board_top_ps_rec 传 1）
 *   ── 写闸门从 `run` 扩展成 `run && (!trig_en || trig_fired)`：
 *      · `trig_en=0`（默认）⇒ 与只有 RUN 的旧行为**逐拍一致**；
 *      · `trig_en=1` 且 `fired=0` ⇒ 一个样本都不进 FIFO，但 `sample_cnt`（ADC_CNT）
 *        仍按真实转换次数 +1（判据来源：固件读 idx40 的差分就知道 ADC 还在转）；
 *      · `fired` 是 trigger_unit 的粘滞位，由板级（TRIG_CTL.clear / GCTL.RESET /
 *        RUN 下降沿）送进它的 `clear`，本模块只消费它，不产生它。
 *   ── `TRIG_GATE=0`（默认）时把两个触发输入换成常数 ⇒ 不接这两根线的老 TB
 *      （tb_acq_engine / tb_xadc_sampler / tb_recorder）行为完全不变，也不会被
 *      悬空的 z 污染写闸门。
 *   ── 抽取相位 `rate_ph` 在闸门关着时**不推**：触发前的转换结果既不进 FIFO 也不
 *      吃掉抽取相位，触发后的第一个入选点仍按 R 的节拍来（与 RUN=0 的取舍一致）。
 * ★★ core_v13（2026-12-07）：**core_v13 预触发放行**（`TRIG_OPEN_EN=1`，板级传 1）
 *   —— 修的是"深存储的预触发历史在物理上不存在"。
 *   ── 病根：上面那条闸门让 `trig_en` 一位同时管两件事：① trigger_unit 的
 *      `enable = trig_en & adc_run`（要不要判触发）② 写闸门（要不要往 FIFO 写）。
 *      `TRG 1` 之后、触发之前写闸门是关的 ⇒ 一个样本都不进 FIFO；而
 *      `deep_mem.wr_en` 接的就是这里的 `fifo_wr` ⇒ 深存储的环里**没有**触发前的
 *      真实样本，所谓"真触发"只能靠软件 force 伪造。
 *   ── 改法：加一根**只放行写闸门**的 `trig_open`（板级 = idx65.bit3）：
 *          trig_ok = !trig_en || trig_fired || trig_open
 *      `trigger_unit.enable` **一个字节都没动**（仍然只有 `trig_en & run`）⇒
 *      "触发判定开着"和"FIFO 照写"第一次能同时成立，预触发历史就是真的。
 *   ── 为什么不直接把 `trig_en` 从写闸门里删掉：那会改掉老 TB 逐拍语义
 *      （tb_trig_gate T2 就钉着"跨阈前零写入"），而且固件 `PRE n` 等触发那套
 *      依赖"触发前不写 FIFO"。所以按本仓库的既有写法用**参数默认值挡掉**：
 *      `TRIG_OPEN_EN=0`（默认）⇒ `trig_open_e` 恒 0 ⇒ 与改前**逐拍一致**；
 *      板级显式 `.TRIG_OPEN_EN(1'b1)` 才启用。
 *   ── `trig_open` 悬空（z）时 case-equality 吃掉 ⇒ 当 0 处理（写闸门保持关），
 *      不会把 z 传进 `do_wr`/`rate_ph`。
 * ★ `ACQ_EN=0`（默认）**完全保持 2026-11-28 之前的旧行为**：每个转换结果都写 FIFO。
 *   为什么留这个开关：`sim/tb_xadc_sampler.sv` / `sim/tb_recorder.sv` 不传新参数，
 *   它们验证的是"轮询/通道交替/FIFO 满与溢出"本身，不该被 v1 的抽取语义改红。
 *   板级（board_top_ps_rec）是唯一的 v1 实例，显式 `.ACQ_EN(1'b1)`。
 *
 * ★ 2026-11-29 v2 块门控（`BLK_EN=1` 时启用；板级 board_top_ps_rec 传 1）
 *   —— 输入 `blk` 来自 `idx38.bit3`（`PROD 2`），判据 #2/#21 的硬件前提。
 *   ── 语义：`blk=1` 时引擎**只填一块**：`frame_ns` 个样本真的进 FIFO 后**停止写**，
 *      直到 `acq_reset`（GCTL.RESET）重新武装。转换照常跑、`sample_cnt`（ADC_CNT）
 *      照常涨 —— 与 `run=0` 的"停写不停转"完全同一套语义。
 *   ── "正好 frame_ns 个"怎么保证：块门控**复用帧边界** `frame_pos`，
 *      在 `frame_pos == frame_ns-1` 的那个样本写进去之后把 `blk_stop` 置起，
 *      于是 `frame_stb`（块完成）与 `blk_stop` 同拍发生 —— `frame_stb` 就是天然的
 *      "块完成"信号，不需要新端口。块内 `frame_ns <= 1024 = FIFO 深度`，所以
 *      FIFO 满与"块收满"同时到达，`do_wr` 的 `!full` 不会先一步把最后几个样本吃掉。
 *   ── `ovf` 在块模式下**保持 0**：块收满后 `blk_stop=1` 直接把 `do_wr`/`wr_ovf`
 *      一起闸掉（`wr_ovf` 也带 `blk_ok`），所以"收满之后继续转换"不会误置溢出。
 *      前提是块开始时 FIFO 是空的（`PROD 2` 的流程本来就是 RESET → RUN → blk）。
 *   ── 武装时机：`rst` / `acq_reset` / `blk` 的**上升沿**都会清 `blk_stop`；
 *      `blk` 落回 0 也清（这样下次再置 1 一定是新块）。
 *   ── `blk` 上升沿**同时清 FIFO 指针/level/overflow**（core_e1 修的 off-by-one/死锁）：
 *      块采集的语义是"从这一刻重新收一块"，残留样本丢掉；这样块内样本数
 *      ≤ frame_ns ≤ 深度，永远碰不到 `full`，也就不再依赖"先写 0xB 再 RUN"的调用顺序。
 *      `sample_cnt`（ADC_CNT）**不**清 —— 它数的是转换次数，不是块内样本数。
 *   ── `blk=0` 时 `blk_ok` 恒 1 ⇒ 写闸门/抽取相位与改前**逐拍一致**。
 *   ── `BLK_EN=0`（默认）把 `blk` 换成常数 0 ⇒ 不接这根线老 TB
 *      （tb_acq_engine / tb_trig_gate）行为完全不变，也不会被悬空的 z 污染。
 *
 * ★★ core_v21（2026-12-14）：**深存储写使能解耦**（`deep_wr/deep_wdata` 两根新输出）
 *   —— 修的是"FIFO 满 / 块门控期间深存储被迫跟着停"。
 *   ── 病根：core_v20 之前 `deep_mem.wr_en` 接的是 `fifo_wr`（= `do_wr`），而 `do_wr`
 *      含 `!full` 与 `blk_ok` ⇒ FIFO 满（没人弹）或块收满时深存储一起停写，
 *      要录满 131072 点必须全程排空 FIFO（docs/寄存器表_v1.md §12.4 的旧前提）。
 *   ── 改法：在采样器里再引出一路**只给深存储用**的写使能，判决与 FIFO 那一路
 *      **同源但解耦**：
 *          deep_wr = run && 抽取相位命中 && (!trig_en || trig_fired || trig_open)
 *      它**不看** `full`、**不看**块门控 `blk/blk_stop`；`deep_wdata` 与
 *      `fifo_wdata` 同源（同一拍 `rx`，12 位左对齐 16 位）。FIFO 那一路
 *      （do_wr / wr_ovf / 指针 / level / 帧 / ovf）**一个字都没动** ⇒ 老 TB 逐拍不变。
 *   ── 为什么要一根**独立的抽取相位** `deep_ph`（不复用 `rate_ph`）：`rate_ph` 的
 *      推进条件含 `blk_ok`，块停写时它被冻结（这是 FIFO 的旧语义，不能改）；
 *      若 deep_wr 直接复用 `dec_sel`，RATE_DIV>1 时块门控期间深写会被"冻结的
 *      相位"一起卡住，正好违背本项要求。`deep_ph` 只在"深写候选拍"推进
 *      （`cap_now && acq_run && trig_ok`），与 FIFO 相位在闸门全开时逐拍一致，
 *      只在块门控/FIFO 满这类"FIFO 不走、深存储照走"的拍上分道。
 *   ── `deep_wr` 仍受触发闸门约束（`!trig_en || fired || trig_open`）：
 *      `trig_en=1 / trig_open=0` 时触发前**零深写**（预触发历史靠 trig_open 放行），
 *      与 FIFO 那一路的触发语义一致；fired 之后两路一起恢复。
 *   ── 兼容：两根新输出**只引出、不反馈**任何既有逻辑 ⇒ 不接它们的 13 套老 TB
 *      逐拍行为不变；板级 `board_top_ps_rec` 显式接 `deep_mem.wr_en/wr_data`。
 *
 * ★ 2026-11-30 v3.0 配置写通道（`CFG_EN=1` 时启用；板级 board_top_ps_rec 传 1）
 *   —— 为什么必须走 DRP 写：BD 里的 `xadc_wiz:3.3` 的 `CONFIG.SEQUENCER_MODE`
 *   是**禁用参数**（`[IP_Flow 19-3374] ... ignored`），它永远在 single-channel
 *   模式启动，转换哪一路由 `CONFIG.SINGLE_CHANNEL_SELECTION` 的 INIT 值决定
 *   （现在是 `VAUXP11_VAUXN11` ⇒ INIT_40=0x001B）。想在不改 IP 参数的前提下
 *   用 {AD11, AD10, AD2} 三通道，只能在**运行时**用 DRP 写配置寄存器：
 *       · 0x41 bit[15:12] = 序列器模式（2 = 连续序列；3 = 单通道）
 *       · 0x48 bit[n]     = 使能 VAUXn（bit 11/10/2 = AD11/AD10/AD2）
 *   依据：`D:\vivado\2025.2\data\ip\xilinx\xadc_wiz_v3_3\ttcl\variables.ttcl:190-219`
 *   （`seq_mode = C_CONFIGURATION_R1 的第 1 个十六进制字符` ⇒ 就是 bit[15:12]）
 *   与 UG480 的 Configuration Register 1 / Sequencer Channel Selection 两表。
 *
 *   协议（与 rec_mmio 的 idx23/24/25 一一对应）：
 *     `cfg_req` 单拍 ⇒ 本模块把 `cfg_addr/cfg_data` 锁进影子，置 `cfg_busy`；
 *     真正的 DRP 写只在**读状态机的空闲拍**插入（见下），完成后 `cfg_done` 打一拍。
 *
 *   ★★ 仲裁规则（一句话）：**读优先、写只用空闲拍**。
 *     在 `S_IDLE` 里，`tick`（该发起一次转换结果读）优先；只有"本拍无 tick"
 *     才发起 DRP 写。因此：
 *       · 读的 DEN/DRDY 握手一拍都不动，采样节拍永远是 period 拍（判据 fshw 跟着 period 走）；
 *       · 写最多等一个轮询周期（312 拍 ≈ 8.6 us @36 MHz，104 拍 ≈ 2.9 us），
 *         固件等 done 的时间尺度是 ms；
 *       · 写只会出现在 `S_IDLE`（新状态 `S_CFG_WAIT` 里只有 DRDY 等待），
 *         不可能插进 `S_ISSUE/S_WAIT/S_CAP` 中间去抢 DADDR/DI。
 *     写通路自己也有 256 拍看门狗：DRP 不回应就放弃（`cfg_done` 不置），
 *     绝不让配置通道把整颗采样器拖死。
 *
 *   ★ 复位（rst / XADC 的 reset_in）会把 XADC 配置重新载入 INIT_* ⇒ 序列器
 *     回到 single-channel（0x31A0）。这是"固件重配、复位后失效"的物理原因，
 *     固件侧用**读回自证**（读 0x41/0x48）来判定，不靠假设。
 *
 *   ★ `CFG_EN=0`（默认）把 `cfg_req` 换成常数 0（并用 case-equality 防 z）⇒
 *     不接这几根线的老 TB（tb_acq_engine / tb_awg / tb_recorder / tb_trig_gate /
 *     tb_xadc_sampler）逐拍行为与改前完全一致。
 *
 * ★★ R4（v1.0.0）：溢出位 `ovf` 的语义 —— **一次溢出只置一次**
 * -----------------------------------------------------------------------------
 *   置位：`wr_ovf && !overflow`（粘滞）。`wr_ovf` = "本拍本该写 FIFO、但 FIFO 满 ⇒
 *        这个样本被丢了"，所以 `ovf` 的含义是"**自上次清以来丢过样本**"，
 *        不是"现在满"。粘滞位只在"从没溢出过"的那一拍翻 1，之后一直保持。
 *   三条清法（都在本文件里，别只记一条）：
 *     1) `clr_ovf`     —— PS 写 ADC_CTL.bit1（rec_mmio idx2），**单拍**；
 *     2) `GCTL.RESET`  —— `acq_reset` 单拍：清 FIFO 指针/level/ovf/ADC_CNT/帧计数；
 *     3) `blk` 的**上升沿**（`blk_rise`）—— 块采集的新块起点，顺手清掉上一块的溢出。
 *   另外复位（`rst`）也清。三条清法的优先级都高于本拍置位（它们是整个 always 块的
 *   外层分支，见下面 FIFO 那个 always_ff）。
 *
 *   ★★ 一条必读的现象（**不是 bug，别去"修"**）：
 *      **FIFO 在没人排空时会故意一直保持满**。写侧 `!full` 是硬闸门（满了就不写、
 *      而且每一拍"想写但满"都成立 ⇒ `wr_ovf` 恒成立）。
 *      ⇒ 上电后最多 1024 个样本（1024 × 312 拍 ≈ 8.8 ms @36 MHz）FIFO 就满了，
 *        `ovf` 立刻 = 1。这是**正常现象**。而且清掉 ovf 之后，只要 FIFO 还满着，
 *        下一个采样节拍（period=312 ⇒ ≤8.6 µs @36 MHz）就会再次真的溢出 ⇒ ovf
 *        又被置起来。"ovf 清了马上又回来"说明的是"FIFO 还是满的、还在丢样本"，
 *        不是粘滞位没清干净。
 *      ⇒ **判"是否真的溢出"之前先 `GCTL.RESET`**（让 FIFO 从空开始，最好再
 *        `RUN=0` 停下来），否则读到的 ovf 只说明"上电以来丢过样本"，在 PS 还没
 *        开始排空的阶段永远为真。
 * ============================================================================= */
module xadc_sampler #(
    /* ★ W3：这两个参数**不再是节拍本身**，只用来算"老 TB 不接 period 时的默认值"
     *   `PERIOD_DEF = CLK_HZ/POLL_HZ`（见下面「轮询节拍」）。板级仍然传
     *   36_111_000 / 115_740 ⇒ PERIOD_DEF = 312，与改前完全同值；
     *   真正跑的节拍由端口 `period` 决定（idx64，复位 312）。 */
    parameter int CLK_HZ  = 50_000_000,
    parameter int POLL_HZ = 200_000,
    parameter int FIFO_AW = 10,         // 1024 深 × 16 位 = 2 KB
    parameter bit ACQ_EN  = 1'b0,       // 0 = 旧行为（兼容老 TB）；1 = v1 采集引擎
    parameter bit TRIG_GATE = 1'b0,     // 0 = 写闸门只有 RUN（兼容老 TB）；1 = 再与触发
    /* ★ core_v13（2026-12-07）：预触发放行位。0 = 老行为（逐拍不变），
     *   1 = 把 `trig_open` 并进写闸门（见下面「core_v13 预触发放行」）。
     *   默认 0 与 TRIG_GATE / BLK_EN / CFG_EN / ACQ_EN 完全同一套套路：
     *   不接这根线的 13 套老 TB 行为逐拍不变。 */
    parameter bit TRIG_OPEN_EN = 1'b0,  // 0 = 忽略 trig_open（兼容老 TB）；1 = 预触发历史照写
    parameter bit BLK_EN    = 1'b0,     // 0 = 忽略 blk（兼容老 TB）；1 = v2 块门控生效
    parameter bit CFG_EN    = 1'b0      // 0 = 忽略 cfg_*（兼容老 TB）；1 = v3 DRP 写通道
) (
    input  wire         clk,
    input  wire         rst,

    input  wire         en,
    /* ---- W3（2026-12-01）：采样节拍 = "每个采样节拍多少拍"（idx64 SAMPLE_PERIOD）----
     * 板级接 rec_mmio 的 idx64 影子（复位 312，RW，钳 8..4095）。
     * 312 = 三通道 / 104 = 单通道（见文件头「W3 运行时 period」）。
     * ★ 悬空（z/x）⇒ 退回 PERIOD_DEF（= CLK_HZ/POLL_HZ），老 TB 逐拍不变。 */
    input  wire  [15:0] period,
    input  wire  [6:0]  ch0,
    input  wire  [6:0]  ch1,
    input  wire         ch1_en,

    /* ---- XADC DRP ---- */
    output logic [6:0]  daddr,
    output logic        den,
    output logic        dwe,
    output logic [15:0] di,
    input  wire  [15:0] do_,
    input  wire         drdy,

    /* ---- v3.0 配置写通道（DRP 低优先级写；CFG_EN=0 时整组被忽略）----
     * 用途：运行时把 XADC 序列器从 single-channel 改成连续序列 + 三通道使能，
     * 见文件头「v3.0 配置写通道」。仲裁规则：读优先、写只用空闲拍。 */
    input  wire  [6:0]  cfg_addr,       // DRP 地址（rec_mmio idx23）
    input  wire  [15:0] cfg_data,       // DRP 写数据（rec_mmio idx24）
    input  wire         cfg_req,        // 单拍：请求一次 DRP 写（rec_mmio idx25.bit0）
    output logic        cfg_busy,       // 1 = 已受理、还没完成（含排队）
    output logic        cfg_done,       // 单拍：DRDY 收到 = 写真的落地了

    /* ---- FIFO 读出侧 ---- */
    input  wire         rd_en,
    input  wire         clr_ovf,
    output logic [15:0] rd_data,
    output logic [FIFO_AW:0] level,
    output logic        full,
    output logic        overflow,
    output logic [31:0] sample_cnt,

    /* ---- ★ W4（2026-12-01）：FIFO **写入侧**抽头（给 board/deep_mem.sv）----
     * `fifo_wr` = 本模块内部的 `do_wr`（已经含 run / 触发闸门 / 块门控 / !full），
     * `fifo_wdata` = 刚拿到的转换结果 `rx`。两条 assign，**判决/指针/mem 一个
     * 字都没动**：深存储只是"旁听"真正进 FIFO 的那个样本。
     * ★ 与 W7 的 tap 不冲突：那个抽的是**弹出**（rd_en && level!=0，在顶层合成），
     *   这个抽的是**写入**；一个在队列入口、一个在出口，是同一股数据流的两端。 */
    output logic        fifo_wr,
    output logic [15:0] fifo_wdata,

    /* ---- 最新一次转换结果（独立于 FIFO）----
     * ★ 为什么需要它：FIFO 一旦满了就不再写入，rd_data(=队头) 会**永远停在**
     *   第一次填满时的内容。调试阶段（软件还没跑、只能靠 JTAG 看）就完全看不到
     *   "现在输入是什么电压"。这一路每转换一次就更新，直接反映当前值。
     *   软件正常工作时仍然读写 FIFO，两者互不影响。 */
    output logic [15:0] last_data,

    /* 每拿到一次新转换结果给一拍（给 trigger_unit 用：触发判定必须踩在样本节拍上） */
    output logic        sample_stb,

    /* ---- v1 采集引擎（ACQ_EN=0 时以下输入全部被忽略、输出无意义）----
     * 控制全部来自 rec_mmio 的 idx47..50；抽点/写闸门/帧边界都做在这颗模块里，
     * 因为 FIFO 就在这里 —— 把 FIFO 搬出去反而多一层握手，还容易踩"一个寄存器
     * 两个 always 抢着赋值"的老坑。 */
    input  wire         run,            // GCTL.RUN：0 = 停止写 FIFO（转换不停）
    input  wire  [8:0]  rate_div,       // idx48 RATE_DIV：1..256，写 0 当 1
    input  wire  [10:0] frame_ns,       // idx49 FRAME_NS：16..1024（这里再钳一次）
    input  wire         acq_reset,      // GCTL.RESET 单拍：清 FIFO/计数/帧状态
    /* ---- v1 触发闸门（TRIG_GATE=1 时才生效，见文件头）---- */
    input  wire         trig_en,        // idx44 TRIG_CTL.bit0
    input  wire         trig_fired,     // trigger_unit.fired（粘滞，等 clear）
    /* ---- ★ core_v13（2026-12-07）：预触发放行（TRIG_OPEN_EN=1 时才生效）----
     * 板级接 rec_mmio 的 `deep_trigopen`（idx65.bit3）。语义**只**是"放行写闸门"：
     *   · 它不进 trigger_unit 的 `enable`（那个仍然只有 `trig_en & run`）；
     *   · 它不改抽点/帧边界/ADC_CNT 任何一处。
     * 为什么需要它：`trig_en=1` 时老写闸门是 `!trig_en || fired`，于是"等触发"
     *   期间一个样本都不进 FIFO ⇒ 深存储的预触发历史在物理上不存在（深存储的
     *   wr_en 就是 fifo_wr）。要"触发判定开着 + FIFO 照写"，只能把这两件事解耦，
     *   这就是这一位。详见文件头「core_v13 预触发放行」。 */
    input  wire         trig_open,
    /* ---- v2 块门控（BLK_EN=1 时才生效，见文件头）---- */
    input  wire         blk,            // idx38.bit3：1 = 只填一块 frame_ns 就停写
    output logic        frame_stb,      // 每收满 NS 个入队样本打一拍（块模式下 = 块完成）
    output logic [15:0] frame_cnt,      // 已完成的帧数（16 位回绕）
    output logic [10:0] frame_pos,      // 当前帧已收样本数（0..NS-1）

    /* ---- ★ core_v21（2026-12-14）：深存储专用写使能/数据（DEEP_FEED）----
     * 只给 board/deep_mem.sv 用，与 FIFO 写入那一路**同源但解耦**：
     *   deep_wr = run && 抽取相位命中 && (!trig_en || trig_fired || trig_open)
     * 判决式里**不含** FIFO `full`、**不含**块门控 `blk/blk_stop`；数据 = 同一拍 `rx`。
     * 为什么单开这两根而不复用 fifo_wr/fifo_wdata：见文件头「core_v21 深存储写使能解耦」。
     * ★ 只引出、不反馈任何既有逻辑 ⇒ 不接它们的 13 套老 TB 逐拍行为不变。 */
    output logic        deep_wr,
    output logic [15:0] deep_wdata
);

    /* ★ W3：原来的 `localparam int PERIOD = CLK_HZ/POLL_HZ` **已删除**，
     *   节拍改由端口 `period` 决定；下面「轮询节拍」里保留 `PERIOD_DEF`（同一条算式）
     *   只作为"period 悬空时老 TB 的默认值"，不再参与正常运行。 */
    localparam logic [FIFO_AW:0] DEPTH = (1 << FIFO_AW);

    /* ------------------------------ 轮询节拍 ------------------------------
     * tick 每 `period_i` 拍一次（period_i = 端口 period 钳到 8..4095）。
     *
     * ★ W3（2026-12-01）：节拍从编译期常量变成运行时寄存器，这里是**唯一**消费
     *   它的地方。DRP 状态机、FIFO、抽取/帧边界都不看 `period` ⇒ 运行中改 period
     *   只改"下一次 tick 什么时候来"，FIFO 指针/帧计数/ADC_CNT 全都不受影响。
     *
     * ★ PERIOD_DEF 只用于"period 悬空（z/x）"的老 TB：见 case-equality。
     *   `(^period === 1'bx)` 对 z 向量为真（任何一位是 x/z，归约会得到 x）。
     *
     * ★ 比较用 `>=` 而不是 `==`（**这是运行时可改的关键**）：
     *   若 period 在计数中途**变小**，ph 可能已经超过新的 period-1；用 `==` 就要
     *   等 ph 数到 65535 再绕回（表现为"写完新 period 后采样停半分钟"），这在板上
     *   看起来就是死锁。`>=` 让它下一拍就落拍。恒定 period 时 ph 单调 0..period-2，
     *   两种写法**逐拍等价**，所以老 TB 的节拍一个不差。
     *
     * ★ `ph` 在 tick 那一拍归零（不是"减 period"）：改 period 后节拍相位从 0 重来，
     *   不会出现"0 间隔"（tick 之间至少隔着新的 period 拍，因为落拍后 ph=0）。
     * -------------------------------------------------------------------- */
    localparam int PERIOD_DEF = (CLK_HZ / POLL_HZ < 2) ? 2 : (CLK_HZ / POLL_HZ);

    /* period 的硬窗口：8..4095（与 rec_mmio idx64 的钳位一致，这里再钳一次） */
    wire [15:0] period_clamped = (period < 16'd8)    ? 16'd8    :
                                 (period > 16'd4095) ? 16'd4095 : period;
    /* 悬空（z/x）⇒ 老 TB 的默认值；★ 只有"没接"才走这条路，写 0 不算（写 0 钳到 8） */
    wire [15:0] period_i = (^period === 1'bx) ? PERIOD_DEF[15:0] : period_clamped;

    logic [15:0] ph;
    logic        tick;

    always_ff @(posedge clk) begin
        if (rst) begin
            ph   <= 16'd0;
            tick <= 1'b0;
        end else begin
            tick <= 1'b0;
            if (ph >= (period_i - 16'd1)) begin
                ph   <= 16'd0;
                tick <= en;
            end else begin
                ph <= ph + 16'd1;
            end
        end
    end

    /* ------------------------------ DRP 状态机 ------------------------------
     * IDLE → ISSUE（den 一拍）→ WAIT（等 drdy）→ CAP（数据已被 FIFO 块取走）
     * v3：多两个状态给配置写通道 —— CFG_WAIT 只等 DRDY，不碰读通路。
     * ---------------------------------------------------------------- */
    typedef enum logic [2:0] { S_IDLE, S_ISSUE, S_WAIT, S_CAP, S_CFG_WAIT } st_t;
    st_t         st;
    logic        ch_sel;
    logic [15:0] rx;
    logic [ 7:0] wdog;

    /* ---- v3.0 配置写通道的影子 + 仲裁（见文件头「v3.0 配置写通道」）----
     * cfg_pend 的置位/清除单独一个 always 块：这颗模块的硬规矩是
     * "一个寄存器只在一个 always 块里被赋值"。 */
    logic [6:0]  cfg_a;                 // 锁存的 DRP 地址
    logic [15:0] cfg_d;                 // 锁存的 DRP 写数据
    logic        cfg_pend;              // 1 = 有一次写还在排队/进行
    logic        cfg_abort;             // 单拍：写超时（状态机置，cfg_pend 块清 pending）
    /* CFG_EN=0 时恒 0；case-equality 顺便把老 TB 上悬空的 z/x 吃掉。
     * （与 TRIG_GATE / BLK_EN 同一套写法：不接这几根线的 TB 行为逐拍不变。） */
    wire         cfg_req_i = CFG_EN ? (cfg_req === 1'b1) : 1'b0;

    assign cfg_busy = cfg_pend;

    always_ff @(posedge clk) begin
        if (rst) begin
            cfg_a    <= 7'd0;
            cfg_d    <= 16'd0;
            cfg_pend <= 1'b0;
        end else begin
            /* 新请求优先于"同拍完成"：同一拍两者都成立时，把新请求锁进来
             * （旧写已经完成，cfg_done 照发；下一次再发一遍新地址）。 */
            if (cfg_req_i) begin
                cfg_a    <= cfg_addr;
                cfg_d    <= cfg_data;
                cfg_pend <= 1'b1;
            end else if (cfg_done) begin
                cfg_pend <= 1'b0;       // 正常完成
            end else if (cfg_abort) begin
                cfg_pend <= 1'b0;       // 看门狗放弃（done 不置 ⇒ 固件会超时判失败）
            end
        end
    end

    /* 状态机只做"该不该写"这个决定，不碰指针 */
    wire cap_now = (st == S_CAP);            // 本拍刚拿到一次转换结果

    /* ---------------------- v1 采集引擎：抽取 / RUN 闸门 / 帧边界 ----------------------
     * ★ 位置纪律：抽点与写闸门都放在**这里**（cap_now 之后、FIFO 之前）。
     *   上面的 DRP 状态机与 XADC 序列器一波不动 ⇒ 采样节拍只由 `period`（idx64）决定；
     *   RATE_DIV 只决定"哪些转换结果进 FIFO"，不改 ADC 的转换率。
     * ★ ACQ_EN=0 时把控制输入换成常数，老 TB 的行为与改前逐拍相同。
     * ---------------------------------------------------------------------------- */
    wire [8:0]  rate_div_i = ACQ_EN ? rate_div  : 9'd1;
    wire [10:0] frame_ns_i = ACQ_EN ? frame_ns  : 11'd1024;
    wire        acq_run    = ACQ_EN ? run       : 1'b1;   // 1 = 允许写
    wire        acq_rst    = ACQ_EN ? acq_reset : 1'b0;   // 单拍清空

    /* 触发闸门（见文件头「v1 触发闸门」/「core_v13 预触发放行」）：
     *   TRIG_GATE=0 ⇒ 恒 1，写闸门只剩 RUN，与改前逐拍一致；
     *   TRIG_GATE=1 ⇒ !trig_en || trig_fired || trig_open_e。
     * 参数为 0 时三元式选常数分支，老 TB 上悬空的 trig_*（z）不会污染 do_wr。
     * ★ core_v13 合稿时改成普通三元式（原稿写的是 `trig_open === 1'b1`）：
     *   case-equality 在 Vivado 综合里不是可依赖的语法（`[Synth 8-…] case equality`
     *   这一类问题要到综合中段才报，一次构建 50 min）。仿真里"忘了接线"的兜底
     *   改为由 TB 显式驱动 0 —— `tb_deep_trigopen` 就是这么做的。 */
    wire        trig_open_e = TRIG_OPEN_EN ? trig_open : 1'b0;
    wire        trig_ok    = (TRIG_GATE && ACQ_EN) ? (!trig_en || trig_fired || trig_open_e) : 1'b1;

    wire [8:0]  rate_n = (rate_div_i == 9'd0)  ? 9'd1   :
                         (rate_div_i > 9'd256) ? 9'd256 : rate_div_i;
    wire [10:0] ns_n   = (frame_ns_i < 11'd16)   ? 11'd16   :
                         (frame_ns_i > 11'd1024) ? 11'd1024 : frame_ns_i;

    /* ---- v2 块门控（见文件头「v2 块门控」）----
     * BLK_EN=0 ⇒ blk_i 恒 0 ⇒ blk_stop 永远 0、blk_rise 永远 0 ⇒ blk_ok 恒 1
     * （老行为逐拍不变）。BLK_EN=1 时 blk_i 直接就是 idx38.bit3。 */
    wire        blk_i  = (BLK_EN && ACQ_EN) ? blk : 1'b0;
    logic       blk_q;                  // 上一拍的 blk（找上升沿 = 重新武装）
    logic       blk_stop;               // 1 = 本块已收满 frame_ns 个样本，停写
    wire        blk_rise = blk_i && !blk_q;

    /* 块门开的条件：不在"收满"态，且不在"上升沿那一拍"。
     * ★ 上升沿那一拍也要闸掉：那一拍 frame_pos 正被清零，若同时写一个样本，
     *   这个样本不落在新块的计数里 ⇒ 块会变成 frame_ns+1 个。闸掉一拍就没这问题，
     *   代价只是块起点晚一个转换周期（115.7 kHz 下 ~8.6 us，无感）。
     * ★★ 2026-11-29 core_e1 修（真板/审查提出的 off-by-one + 死锁）：
     *   原来 blk_stop 依赖 do_wr、而 do_wr 依赖 !full ⇒ 若 blk 在 FIFO **非空**时
     *   才拉高（固件 RUN 之后才写 0xB，中间已经进了 k 个样本），块只能再写 1024-k
     *   个就满，`frame_pos` 永远到不了 frame_ns-1 ⇒ frame_stb/blk_stop 永不置位、
     *   满了还想写 ⇒ **ovf=1 且块永远不结束**（frame_ns=1024 时必现）。
     *   修法：blk 上升沿在 FIFO 块里把 指针/level/overflow **一起清**（见下面
     *   `blk_rise` 分支），把这一刻当成"新采集起点"。块内最多写 frame_ns ≤ 1024
     *   = 深度 个样本 ⇒ 永远碰不到 full ⇒ 不再依赖调用顺序（RTL 不假设固件先写
     *   0xB 再 RUN）。代价（明确接受）：blk 上升沿会丢掉 FIFO 里已有的样本 ——
     *   那本来就是"上一段采集的残渣"，块采集的语义就是"从这一刻重新收一块"。 */
    wire        blk_ok = !(blk_i && blk_stop) && !blk_rise;

    /* 抽取相位：0 = 本拍的转换结果入选。每来一次转换结果，要么"写并重装 R-1"，
     * 要么"跳过并减 1"。R=1 时永远为 0（每个转换结果都进 FIFO）。
     * 相位在 GCTL.RESET 时归零；RUN=0 时**不推**（停了就不该偷偷吃掉抽取相位），
     * 这样 RUN 恢复后的第一个入选点仍按 R 的节拍来。 */
    logic [8:0] rate_ph;
    wire        dec_sel = !ACQ_EN || (rate_ph == 9'd0);

    always_ff @(posedge clk) begin
        if (rst || acq_rst) begin
            rate_ph <= 9'd0;
        end else if (cap_now && acq_run && trig_ok && blk_ok) begin
            rate_ph <= dec_sel ? (rate_n - 9'd1) : (rate_ph - 9'd1);
        end
    end

    /* blk_ok 与 trig_ok 同一位置：闸门关着时既不写、也不吃掉抽取相位/触发相位。 */
    wire do_wr  = cap_now && dec_sel && acq_run && trig_ok && blk_ok && !full;   // 真的写进 FIFO
    wire wr_ovf = cap_now && dec_sel && acq_run && trig_ok && blk_ok &&  full;   // 想写但满了 —— 溢出就是这么丢的

    /* 帧边界：只在"样本真的进了 FIFO"时推进，所以 RATE_DIV / FIFO 满 / RUN=0
     * 都不会让帧长和实际收到的点数对不上。边界那个样本本身照常写入
     * （do_wr 与 frame_stb 同拍），因此 FIFO 里的样本一个不少。 */
    always_ff @(posedge clk) begin
        if (rst || acq_rst) begin
            frame_pos <= 11'd0;
            frame_cnt <= 16'd0;
            frame_stb <= 1'b0;
        end else begin
            frame_stb <= 1'b0;                       // 默认单拍
            if (blk_rise) begin
                /* v2：blk 上升沿 = 新块开始，帧内位置归零。
                 * 否则若 blk 在帧中途拉高，这一块只会收到"半个帧"，
                 * "正好 frame_ns 个样本"就不成立了。blk=0 时这条永远不生效。 */
                frame_pos <= 11'd0;
            end else if (do_wr) begin
                if (frame_pos == (ns_n - 11'd1)) begin
                    frame_pos <= 11'd0;
                    frame_cnt <= frame_cnt + 16'd1;
                    frame_stb <= 1'b1;               // 第 NS 个样本处打一拍
                end else begin
                    frame_pos <= frame_pos + 11'd1;
                end
            end
        end
    end

    /* ---- v2 块门控状态：块收满就停（见文件头「v2 块门控」）----
     * 置位条件用**帧边界的同一个判据**（frame_pos 到头且本拍真的写进去了），
     * 所以"进 FIFO 的样本数"恰好等于 frame_ns，一点都不多、一点都不少；
     * 而且这一拍 frame_stb 也正好拉高 ⇒ frame_stb = 块完成信号，不必新增端口。
     * 清除：rst / GCTL.RESET / blk 上升沿（新块）/ blk 回 0（退出块模式）。 */
    always_ff @(posedge clk) begin
        if (rst || acq_rst) begin
            blk_q    <= 1'b0;
            blk_stop <= 1'b0;
        end else begin
            blk_q <= blk_i;
            if (!blk_i) begin
                blk_stop <= 1'b0;                       // 非块模式：闸门常开
            end else if (!blk_q) begin
                blk_stop <= 1'b0;                       // blk 上升沿 = 重新武装一块
            end else if (do_wr && (frame_pos == (ns_n - 11'd1))) begin
                blk_stop <= 1'b1;                       // 第 frame_ns 个样本已入 FIFO
            end
        end
    end

    always_ff @(posedge clk) begin
        if (rst) begin
            st       <= S_IDLE;
            daddr    <= 7'h16;
            den      <= 1'b0;
            dwe      <= 1'b0;
            di       <= 16'd0;
            ch_sel   <= 1'b0;
            rx       <= 16'd0;
            wdog     <= 8'd0;
            cfg_done <= 1'b0;
            cfg_abort<= 1'b0;
        end else begin
            den       <= 1'b0;
            cfg_done  <= 1'b0;
            cfg_abort <= 1'b0;

            case (st)
                S_IDLE: begin
                    wdog <= 8'd0;
                    /* ★ 仲裁：读优先。tick 那一拍一定发读（采样节拍一拍不差）；
                     *   只有"本拍没有 tick"时才把排队的 DRP 写插进来。 */
                    if (tick) begin
                        daddr <= ch_sel ? ch1 : ch0;
                        dwe   <= 1'b0;              // 读：DWE 必须为 0（防上次写残留）
                        den   <= 1'b1;
                        st    <= S_ISSUE;
                    end else if (cfg_pend && !cfg_done && !cfg_abort) begin
                        /* 写：DEN 一拍 + DWE 保持到 DRDY（UG480：写由 DEN&DWE 同拍发起） */
                        daddr <= cfg_a;
                        di    <= cfg_d;
                        dwe   <= 1'b1;
                        den   <= 1'b1;
                        st    <= S_CFG_WAIT;
                    end
                end

                S_ISSUE: st <= S_WAIT;

                S_WAIT: begin
                    if (drdy) begin
                        rx <= do_;
                        st <= S_CAP;
                    end else if (wdog == 8'hFF) begin
                        /* 看门狗：DRP 没回应也要往前走，不能把整条链路卡死。
                         * 256 拍 = 5.12 us @50MHz，远大于 DRP 的 2~3 拍延迟。
                         * ★ 与 `period`（idx64）**无关**：它等的是 DRP 握手，不是采样
                         *   节拍；period 最小时（8 拍）也远比 256 小，所以不用改。 */
                        st <= S_IDLE;
                    end else begin
                        wdog <= wdog + 8'd1;
                    end
                end

                S_CAP: begin
                    ch_sel <= ch1_en ? ~ch_sel : 1'b0;
                    st     <= S_IDLE;
                end

                /* v3：配置写的"等 DRDY"。★ 这里**不产生 cap_now**（cap_now 只认 S_CAP），
                 * 所以配置字的读回绝不会被当成一个样本写进 FIFO。 */
                S_CFG_WAIT: begin
                    if (drdy) begin
                        dwe      <= 1'b0;
                        cfg_done <= 1'b1;    // 单拍：DRP 写真的完成了
                        st       <= S_IDLE;
                    end else if (wdog == 8'hFF) begin
                        dwe       <= 1'b0;
                        cfg_abort <= 1'b1;   // 超时放弃：done 不置（固件会判失败）
                        st        <= S_IDLE;
                    end else begin
                        wdog <= wdog + 8'd1;
                    end
                end

                default: st <= S_IDLE;
            endcase
        end
    end

    /* ------------------------------ FIFO ------------------------------
     * 环形缓冲 + 显式计数。level 直接就是软件要的"现在能取多少样本"。
     * ---------------------------------------------------------------- */
    logic [15:0] mem [0:(1 << FIFO_AW) - 1];
    logic [FIFO_AW-1:0] wp, rp;
    logic [FIFO_AW:0]   cnt;

    logic do_rd;
    assign do_rd = rd_en && (cnt != '0);

    assign sample_stb = cap_now;
    assign full    = (cnt == DEPTH);
    assign level   = cnt;
    assign rd_data = mem[rp];

    /* ★ W4（2026-12-01）：写侧抽头 = FIFO 的"入口"，只引出、不参与任何判决。
     *   深存储（board/deep_mem.sv）拿这两根做 131072 点环形记录；
     *   FIFO 自己的 wp/rp/cnt/mem 与上面那套逻辑一个字都没动。 */
    assign fifo_wr    = do_wr;
    assign fifo_wdata = rx;

    /* ------------------------------------------------------------------------
     * ★★ core_v21（2026-12-14）：深存储专用写使能（DEEP_FEED）—— 与 FIFO 解耦
     * ------------------------------------------------------------------------
     * 判决式（**照本项规格钉死，别往里加 `!full` / `blk_ok`**）：
     *   deep_wr = acq_run && 抽取相位命中 && (!trig_en || trig_fired || trig_open)
     * 数据 `deep_wdata` 与 `fifo_wdata` 同源：同一拍的 `rx`（12 位左对齐 16 位）。
     *
     * ★ 为什么单开一根抽取相位 `deep_ph`（不直接用 `dec_sel`）：`rate_ph` 的推进
     *   条件带 `blk_ok`，块收满（`blk_stop=1`）时会被冻结 —— 那是 FIFO 的旧语义，
     *   不能改（改了 tb_trig_gate/tb_recorder 的逐拍行为就变了）。若深写复用被冻结
     *   的 `dec_sel`，RATE_DIV>1 时块门控期间深写就跟着停了，正好违背本项要求。
     *   `deep_ph` 只在"深写候选拍"（`cap_now && acq_run && trig_ok`）推进，
     *   闸门全开（`blk_ok=1`）时与 `rate_ph` 逐拍一致；只在"FIFO 停、深存储照写"
     *   的拍上分道 —— 这正是解耦要的。
     * ★ 触发闸门复用同一个 `trig_ok`（含 TRIG_GATE/ACQ_EN 参数挡板）：
     *   `trig_en=1 / trig_open=0` ⇒ 触发前零深写；`fired` 之后两路一起恢复。
     * --------------------------------------------------------------------- */
    logic [8:0] deep_ph;
    wire        deep_hit = !ACQ_EN || (deep_ph == 9'd0);

    always_ff @(posedge clk) begin
        if (rst || acq_rst) begin
            deep_ph <= 9'd0;
        end else if (cap_now && acq_run && trig_ok) begin
            deep_ph <= deep_hit ? (rate_n - 9'd1) : (deep_ph - 9'd1);
        end
    end

    assign deep_wr    = cap_now && deep_hit && acq_run && trig_ok;
    assign deep_wdata = rx;

    /* W7 的 tap 抽在**顶层**做（`adc_rd_en && level != 0` 与 `adc_rd_data`，
     * 见 board/board_top_ps_rec.sv §2c），所以这里不需要额外端口：
     * 抓"弹出"而不是"写入"是按构造对齐的前提，理由见 board/rv_zip.sv 端口注释。 */

    always_ff @(posedge clk) begin
        if (rst) begin
            wp         <= '0;
            rp         <= '0;
            cnt        <= '0;
            overflow   <= 1'b0;
            sample_cnt <= 32'd0;
            last_data  <= 16'd0;
        end else if (acq_rst) begin
            /* GCTL.RESET：清 FIFO 指针/level/溢出/ADC_CNT。
             * ★ mem 不清：它不参与"空/非空"判定（level 才是判据），
             *   也绝不能为了清内容去动 RAM 的推断模板（[Synth 8-7186] 的坑）。 */
            wp         <= '0;
            rp         <= '0;
            cnt        <= '0;
            overflow   <= 1'b0;
            sample_cnt <= 32'd0;
        end else if (blk_rise) begin
            /* ★★ core_e1：blk 上升沿 = 新块的起点 ⇒ FIFO 从"空"开始。
             * 为什么必须在这里清（而不是只清 frame_pos）：
             *   块内要写满 frame_ns 个样本，而 frame_ns 可以正好等于 FIFO 深度
             *   （1024）。若 blk 拉高时 FIFO 里还有 k 个残留样本，块写到 1024-k 个
             *   就 full，do_wr 被 !full 挡住 ⇒ frame_pos 到不了头 ⇒ frame_stb /
             *   blk_stop 永不置位、ovf 又照置 ⇒ **块死锁**。清零后块内最多
             *   frame_ns ≤ 1024 个样本，永远碰不到 full，也就不再依赖固件的写法顺序。
             * ★ 只清指针/level/溢出，**不清 sample_cnt（ADC_CNT）**：ADC_CNT 是
             *   转换次数计数器（STAT fshw= 的判据），不该被块门控清掉。
             * ★ mem 不清（理由同上：不做 RAM 的模板改动）。 */
            wp         <= '0;
            rp         <= '0;
            cnt        <= '0;
            overflow   <= 1'b0;
        end else begin
            if (cap_now) last_data <= rx;    // 最新值，与 FIFO 是否满无关

            /* ★ ADC_CNT(idx40) 按**真实转换次数**计：cap_now 一次 +1，
             *   与 RATE_DIV / RUN / FIFO 满都无关。固件读 idx40 的差分
             *   就是硬件实际转换率（fclk/period，period=312 时即 fclk/312），这正是
             *   STAT fshw= 的判据。
             *   旧写法（只在 do_wr 里 +1）在 RATE_DIV>1 时会把实测速率报小
             *   RATE 倍，FIFO 满时还会停住（老上板症状"adc_cnt 卡在 1024"）。 */
            if (cap_now) sample_cnt <= sample_cnt + 32'd1;

            if (do_wr) begin
                mem[wp]    <= rx;
                wp         <= wp + 1'b1;
            end
            if (do_rd) rp <= rp + 1'b1;

            /* 计数：同拍读写各不改变总数 */
            case ({do_wr, do_rd})
                2'b10:   cnt <= cnt + 1'b1;
                2'b01:   cnt <= cnt - 1'b1;
                default: ;
            endcase

            /* ★ R4（v1.0.0）：**一次溢出只置一次**（粘滞位）。
             *   带 `&& !overflow` ⇒ 只在"当前不是 1"时翻 1，之后保持到被清；
             *   清法三条（优先级都高于这里）：clr_ovf（ADC_CTL.bit1 单拍）/
             *   GCTL.RESET（上面的 acq_rst 分支）/ blk_rise（上面的块起点分支）。
             *   ★ 清完 FIFO 还满 ⇒ 下一个采样节拍会**真的**再次溢出、又置 1 ——
             *     那是正确的，见文件头「R4：溢出位的语义」。 */
            if (wr_ovf && !overflow)         overflow <= 1'b1;
            if (clr_ovf)                    overflow <= 1'b0;
        end
    end

endmodule

`default_nettype wire
