// SPDX-License-Identifier: Apache-2.0
`timescale 1ns / 1ps

/* =============================================================================
 * rec_mmio.sv — 记录仪外设的 MMIO 块（SPEC v1 裁剪版，2026-11-28）
 * -----------------------------------------------------------------------------
 * 来源：2026-11-22 GitHub 快照，原样留档在 board/rec_mmio_11-22.sv（422 行）。
 *       11-28 的 40 KB / 50+ idx 版本已丢失，本文件按 SPEC v1 §2「保留原 idx
 *       编号、不重新编号」从 11-22 版裁剪而来：**号不动、语义不动、端口不动**，
 *       只删掉 v1 不做的外设（I2C / 探测 / 显示 / 测量 / 文本层 / 扫描器）。
 *
 * 保留（idx 与 11-22 逐一对应，行号见 docs/寄存器表_v1.md）：
 *   0x88 / idx34  DAC 码值        WO  {24'b0, dac[7:0]} → DAC0832 直通
 *   0x8C / idx35  ADC 队头        RO  {16'b0, adc[15:0]}（只窥视，不弹）
 *   0x90 / idx36  ADC 状态        RO  bit0 full bit1 ovf bit2 有数据
 *   0x94 / idx37  ADC 深度        RO  FIFO 里现成的样本数
 *   0x98 / idx38  ADC 控制        WO  bit0 en bit1 clr_ovf bit2 pop（无读回）
 *   0x9C / idx39  ADC 通道        WO  {ch1_en, ch1[6:0], ch0[6:0]}（无读回，H5）
 *   0xA0 / idx40  ADC 计数        RO  32 位，≈10.25 h 回绕 @116,424 Sa/s
 *   0xA4 / idx41  ADC 最新值      RO  {16'b0, adc_last}
 *   0xAC / idx43  触发阈值        WO  16 位（无读回）
 *   0xB0 / idx44  触发控制        WO  bit0 en bit1 clear bit3:2 mode
 *   0xB4 / idx45  触发状态        RO  bit0 fired bit1 above
 *   0xB8 / idx46  触发计数        RO  32 位
 *   0xBC / idx47  PRE_DEPTH       RW  [9:0] 预留深度（★占位：v1 不做真预触发搬移）
 *   0xC0 / idx48  RATE_DIV        RW  [8:0] 抽取比 1..256（写 0 当 1），fs = fclk/312/R
 *   0xC4 / idx49  FRAME_NS        RW  [10:0] 帧长 16..1024（越界钳位）
 *   0xC8 / idx50  GCTL            RW  写：bit0 RUN bit1 STOP bit2 RESET(单拍) bit3 ARM
 *                                     读：bit0 run bit1 armed bit2 trig_wait
 *   0xD8 / idx54  FRAME_ST        RO  {frame_cnt[15:0], sticky, 4'b0, frame_pos[10:0]}
 *                                     边界脉冲的粘滞位 + 帧计数/帧内位置（v1 新增只读）
 *   0xE8 / idx58  单次同步读对    RO  {8'b0, dac_byte_eff, adc_last[7:0]}
 *   0xD0 / idx52  SYS_ID    ※v1 新增  RO  32'h5343_4F50 魔术
 *   0xD4 / idx53  SYS_VER   ※v1 新增  RO  {fw_major, fw_minor, bit_build, xdc_ver}
 *
 * ★ 2026-12-01（W3）：**索引空间 6 位 → 7 位**（idx 0..127），并新增
 *   0x100 / idx64  SAMPLE_PERIOD  RW  "每个采样节拍多少拍"，8..4095，复位 312（0x138）
 *      312 = 三通道序列（4 × 3 × 26）⇒ fs = fclk/312 ≈ 115.7 kSa/s（现状）
 *      104 = 单通道序列（4 × 1 × 26）⇒ fs = fclk/104 ≈ 347.2 kSa/s（3 倍）
 *   为什么扩：16..63 已被 rec_mmio（16..58）/ rv_bridge（21、55..63）/
 *   rv_zip（26..33）/ 固件影子占满，W3+W4+W5 还要继续加号 ⇒ 从 64 起开"第二页"。
 *   影响谁：`board_top.sv` 的 `bus_mmio_idx`/`ext_idx`、`board_top_ps_rec.sv` 的
 *   `m_addr[8:2]`（原来是 [7:2]）、`rv_bridge`/`rv_zip` 的四个 idx 端口，
 *   以及所有接这些端口的 TB（只改位宽）。
 *   **0..63 逐位不变**：偏移、复位值、读回、副作用、时序全部照旧。
 *
 * ★ 2026-12-01（W4）：新增 **idx65..70 深存储**（0x104..0x118）的寄存器面：
 *   65 DEEP_CTL   W bit0=arm(写 1 产生一拍 arm 脉冲) bit1=force trig(单拍)
 *                    bit2=abort/clear(单拍)；R = {done, armed, cfg_err}
 *                    ★ core_v13（2026-12-07）加 **bit3 = 预触发放行（电平）**：
 *                      1 = 等触发期间 FIFO 照写（深存储因此真的有 pre 历史）；
 *                      0 = 老行为（触发前一个样本都不进 FIFO）。
 *                      每次写 idx65 都按整字更新 ⇒ 只带 bit2 的 ABORT 天然清它。
 *                      板级 → xadc_sampler.trig_open（TRIG_OPEN_EN=1），
 *                      **只放行写闸门、不动 trigger_unit.enable**。
 *   66 DEEP_PRE   RW [16:0] 预触发点数，复位 0
 *   67 DEEP_POST  RW [16:0] 触发后点数，复位 1024（= 一帧）
 *   68 DEEP_ADDR  RW [16:0] 回读偏移；**写它的同拍**把 mem[addr] 打进读寄存器
 *   69 DEEP_DATA  R  上一条锁存的那个 16 位字（{16'h0, data}）
 *   70 DEEP_ST    R  {trig_ptr[15:0], depth[15:0]}（诊断；规格写的是两个 17 位字段
 *                    共 34 位，装不进 32 位寄存器 ⇒ 取每个字段的低 16 位）
 *   深存储本体在 `board/deep_mem.sv`（131072×16 = 2 Mb = 64 块 RAMB36），由
 *   board_top_ps_rec 例化 —— 它要采样器的写侧抽头（fifo_wr/fifo_wdata）与
 *   trigger_unit.fired，这两样都不在本模块手里。本模块只做"存配置 / 出单拍命令 /
 *   收状态"，与 idx47..50 的分工完全一样。
 *
 * ★ 2026-12-01（W5A）：新增 **idx71 `ETS_PHASE`（0x11C，RW，复位 0）**：
 *   32 位相位偏置，全 32 位可写可读（读回 = 当前影子值）。它**直接送**
 *   `awg_dds.phase_off`，在 DDS 里只参与"查表用哪个相位"（`ph_out = ph + phase_off`），
 *   **不进**相位累加器 ⇒ 改它不改 AWG 频率、只平移输出相位（运行中改 = 相位跳变，
 *   这是 ETS 的特性）。是"等效时间采样第一步"的硬件半边：固件循环 256 个相位步
 *   （每步 2^32/256）各采一帧，交错重建出 256× 时间分辨率。
 *   ★ 这一号**没有**"只写/只读"的拆分，也没有动作位：写什么读什么，一个纯粹的水平
 *     寄存器。固件侧 `FMT 5` 是另一路的工作，RTL 只负责这个字段。
 *
 * ★★ J2（2026-12-02）：新增 **idx72..78 `BODE` 扫频器的寄存器面**（PS 专页）。
 *   本模块只做"存配置 / 出单拍命令 / 收状态"，扫频状态机与 256×16 结果表在
 *   `board/bode_eng.sv`（它要 FIFO 的 level/rd_data 与 AWG 的 tuning，
 *   这两样都不在本模块手里）—— 与 idx65..70 对 deep_mem 的分工逐字同型。
 *     72 BODE_CFG   RW  bit0 arm（单拍）bit1 abort（单拍）[23:8] settle_us
 *     73 BODE_F0    RW  起始频率 Hz（u32）
 *     74 BODE_RATIO RW  等比因子 Q16（与固件 bode_freq_list 同口径）
 *     75 BODE_N     RW  点数 1..256（**不钳位**，越界由 bode_eng 报 cfg_err）
 *     76 BODE_AMP   RW  AWG 幅度 0..255
 *     77 BODE_ST    RO  bit0 busy bit1 done bit2 cfg_err bit3 pop_err bit4 stall_err
 *                       [15:8]=ndone [23:16]=cur
 *     78 BODE_TBL   RW  写 = 设表地址；读 = 该点 vpp（16 位）
 *   ★ 为什么是 72 起（核实记录）：本文件到 W5A 为止最大译码号是 71；`board/` 目录
 *     下的所有 .sv 里 72..79 出现 0 次；`docs/寄存器表_v1.csv` 寄存器行到 71 结束。
 *     唯一的重叠是 `docs/决策_ETS_TDC方案.md:49` 的一条**文档级计划**
 *     （TDC 直方图想用 72..75，RTL 一行没有）。BODE 要 7 个号，取舍见下面
 *     "J2 的偏离"一节。
 *   ★ 软核到不了这 7 个号（6 位索引 ⇒ 最大 63）⇒ 它们和 64..71 一样是 PS 专页，
 *     这正是 docs/决策_J2_BODE.md §7.3 的架构判断（CPU 不参与）。
 *
 * ★★ core_v13（2026-12-07）：第二页再往上加号（`79/80` 留给 RV 邮箱，`81` 是能力字）：
 *     81 RTL_CAPS   RO  能力位图（**只读常量**，写无效）：bit0 预触发放行 /
 *                       bit1 RV_TASK 邮箱 / bit2 深存储写使能解耦（DEEP_FEED，core_v21）/
 *                       bit3 软核读口扩展 / bit4 邮箱 CPU 侧可达 /
 *                       bit5 预览包络任务（ENV_TASK，v1.16.0）/ bit[15:8] = core 序号 23
 *                       （core_v23）。位定义与**为什么必须有它**见下面
 *                       RTL_CAPS localparam 的注释（一句话：老位流对未译码 idx 是
 *                       "写静默丢弃"，固件不先探能力就会拿到一帧看起来正常、
 *                       其实预触发区是垃圾的数据）。
 *     79/80 不在本模块译码：`RV_TASK`/`RV_ACK` 属于软核桥（`board/rv_bridge.sv`），
 *       因为那里才有 PS 写口与软核读/写口，本模块**没有**"PS 正在读"之外的第二视图。
 *       本模块的 rdata 是纯 OR（`rd_adc | rd_sys | rv_rdata`），所以那两号由 rv_bridge
 *       的读 mux 贡献，不需要在这里再译一次（重复译码会变成两处判断）。
 *
 * ★ 2026-11-29：idx47..50 从"仅占号"变成**真有 RTL**（v1 采集引擎的寄存器面）：
 *   47/48/49 是纯配置影子（这里存，采样器用）；50 是命令/状态（单拍动作）；
 *   54 是只读状态（帧边界粘滞位 + frame_cnt/frame_pos）。
 *   ★ 读回：CSV 上 47/48/49 标 readback=N，本版**给它们加了读回**（调试必需，
 *     固件还没用它们，所以不影响任何在跑的软件）；50 按 SPEC 读回 run/armed/trig_wait。
 *   ★ 新增端口 adc_run / adc_rate_div / adc_frame_ns / adc_acq_reset 给采样器，
 *     adc_frame_stb / adc_frame_cnt / adc_frame_pos 从采样器回来。
 *
 * v1 已占号、但 RTL 本版未接（需在板级新增端口，见 docs/寄存器表_v1.md §5）：
 *   idx60..63 IROM 写窗口
 *   警告：写这些 idx 在本文件里**没有任何效力**（读恒 0、写丢弃），
 *        固件/上位机必须先用 idx52 魔术判"寄存器窗口是否为本版"。
 *
 * ★★ 2026-11-29（v2 / RTL-A）：上面那张"未接"清单里的 **idx22 与 idx51 接上了**。
 *   idx22 `AWG_CFG`（RW 写侧，按表 B 位域）：shape/en/div/amp/offset/duty → 板级
 *       `awg_dds`；**没有读回**（与 idx38/39/43/44 一样是"只写"，读恒 0）。
 *       ★ 复位 = 0x0000_0000（关）⇒ 上电 DDS 不抢 DAC，v1 的 `DAC n`（idx34）
 *         行为逐字节不变。代价：`AWG <hz>` 只写 div/en 而不写 amp 时 amp=0，
 *         输出是 offset 的平直线 —— 固件必须把 amp/offset 一起写（契约 §3 也是这么写的）。
 *   idx51 `REC_DDS`（只写）：32 位 DDS 频率字（= 每个采样点的相位增量）。
 *       非 0 ⇒ 硬件 DDS 拥有 DAC（**H4**），idx34 的写被忽略；写 0 交还软件。
 *   idx38 **bit3 `blk`**（v1 忽略 bit3+）：块门控，latch 后送 xadc_sampler。
 *       注意 H3 的连带效应没有变：idx38 的 bit0..2 解码一个字都没改，所以**任何**
 *       bit2=0 的写都会把 en 写成 wdata[0] —— 想"打开块门控且保持采样"，写
 *       **0xB**（= en|clr_ovf|blk），不要写 0xA（= clr_ovf|blk，会把 en 关掉）。
 *     idx38 另外**新加了一个读回视图**：bit3 = blk 影子（其余位 0）。
 *       v1 里 idx38 读恒 0；契约 §3 明说 bit3 是给判据 #2 用的软件影子，
 *       所以这里破例给了 bit3（其它位仍然读 0，固件按位取不会受影响）。
 *
 * 删除（11-22 有、v1 不做）：
 *   idx16..25 I2C（HDMI / 音频，含 i2c_mmio 例化）
 *   idx26..31 上电探测结果      idx32/33/42 显示列缓冲、bank、提交
 *   idx47..50 窗内 min/max/mean/cnt（测量单元）
 *   idx51 文本层字符写（0xCC）  idx52..57/59 DAC↔ADC 扫描器
 *   只被这些逻辑驱动的输出端口（h_ 、a_ 、col_ 、text_ 、disp_commit 、sweep_ 前缀）
 *   在本文件里全部钉 0；只被它们使用的输入用一条与门吃掉（_unused_v1）。
 * ============================================================================= */
`default_nettype none

module rec_mmio (
    input  wire         clk,
    input  wire         rst,

    /* ---- 通用扩展口（来自 board_top.sv 的 EXT_MMIO）----
     * ★ W3（2026-12-01）：idx 从 **6 位扩到 7 位**（0..127 = 字节偏移 0x000..0x1FC）。
     *   低位语义逐位不变：0..63 的偏移、复位值、读回、副作用一个字都没改
     *   （只是比较位宽从 6 位变 7 位，case 项从 6'dNN 写成 7'dNN，数值同一个）。
     *   新空间从 idx64 / 0x100 起是"第二页"。为什么要扩：16..63 已经被
     *   rec_mmio / rv_bridge / rv_zip / 固件影子占满，W3/W4/W5 都需要新号。 */
    input  wire         we,
    input  wire  [6:0]  idx,
    input  wire  [31:0] wdata,
    output logic [31:0] rdata,

    /* ---- HDMI 那一路 I2C 引脚（v1 已裁剪，输出钉 0）---- */
    output logic        h_scl_oe,
    output logic        h_sda_oe,
    input  wire         h_sda_rd,

    /* ---- 音频那一路 I2C 引脚（v1 已裁剪，输出钉 0）---- */
    output logic        a_scl_oe,
    output logic        a_sda_oe,
    input  wire         a_sda_rd,

    /* ---- 上电自动探测的结果（外部 i2c_probe 给；v1 不用）---- */
    input  wire  [15:0] f_h,   input wire  [6:0] addr_h,
    input  wire  [ 7:0] id00_h, idf5_h, idf6_h,
    input  wire         pd_h,  input wire  h_busy,
    input  wire  [15:0] f_a,   input wire  [6:0] addr_a,
    input  wire  [ 7:0] id00_a, idf5_a, idf6_a,
    input  wire         pd_a,  input wire  a_busy,
    input  wire  [ 7:0] health,

    /* ---- S3 显示子系统：列缓冲写口（v1 已裁剪，输出钉 0）---- */
    output logic        col_wr,
    output logic [ 9:0] col_col,
    output logic [ 9:0] col_min,
    output logic [ 9:0] col_max,
    input  wire         col_wr_bank,
    output logic        disp_commit,   // 单拍：CPU 提交一帧（v1 删除，钉 0）

    /* ---- S6 文本层：单个字符单元写口（v1 已裁剪，输出钉 0）---- */
    output logic        text_we,
    output logic [ 5:0] text_addr,
    output logic [ 4:0] text_data,

    /* ---- S2：DAC0832 直通输出 ---- */
    output logic        dac_wr,
    output logic [ 7:0] dac_data,

    /* ---- v2 RTL-A：idx22 AWG_CFG / idx51 REC_DDS → 板级的 awg_dds ----
     * 位域与 docs/寄存器表_v1.md 表 B 逐位一致（shape[1:0] en[2] div[7:4]
     * amp[15:8] offset[23:16] duty[31:24]）；`dds_tuning` 就是 idx51 的 32 位写数据。 */
    output logic [ 1:0] awg_shape,
    output logic        awg_en,
    output logic [ 3:0] awg_div,
    output logic [ 7:0] awg_amp,
    output logic [ 7:0] awg_offset,
    output logic [ 7:0] awg_duty,
    output logic [31:0] dds_tuning,

    /* ---- S2：XADC 采样器控制/读出 ---- */
    output logic        adc_en,        // bit0：启动轮询
    output logic        adc_clr_ovf,   // 写 1 清溢出（单拍）
    output logic        adc_rd_en,     // 写 1 弹出一个样本（单拍）
    output logic [ 6:0] adc_ch0,
    output logic [ 6:0] adc_ch1,
    output logic        adc_ch1_en,
    input  wire  [15:0] adc_rd_data,   // FIFO 队头（只窥视，不弹）
    input  wire  [15:0] adc_last,      // 最新一次转换结果（不受 FIFO 满影响）
    input  wire  [10:0] adc_level,
    input  wire         adc_full,
    input  wire         adc_ovf,
    input  wire  [31:0] adc_cnt,

    /* ---- v1 采集引擎（2026-11-29）：idx47..50 的寄存器面 ----
     * 前 4 根送 xadc_sampler（抽取比/帧长/RUN 闸门/RESET 单拍）；
     * 后 3 根从采样器回来，进 idx54 FRAME_ST（帧边界粘滞位 + 帧计数/帧内位置）。
     * ★ 这些是**板级内部边带**，不改变 AXI 从口的端口形状。 */
    output logic        adc_run,        // GCTL.run：1 = 允许写 FIFO
    output logic [8:0]  adc_rate_div,   // idx48 RATE_DIV：1..256（0 当 1）
    output logic [10:0] adc_frame_ns,   // idx49 FRAME_NS：16..1024
    output logic        adc_acq_reset,  // GCTL.RESET：单拍清 FIFO+计数
    /* ---- W3（2026-12-01）：idx64 SAMPLE_PERIOD → xadc_sampler.period ----
     * "每个采样节拍多少拍"。复位 312（三通道），写 104 = 单通道（3 倍速）。
     * 本模块负责**钳位**（8..4095）与读回；采样器里再钳一次（防单模块误用）。 */
    output logic [15:0] adc_period,     // idx64 SAMPLE_PERIOD：8..4095，复位 312
    /* v2：idx38.bit3 块门控（`PROD 2`）。1 = 采样器只填**一块** frame_ns 就停写，
     * 直到 GCTL.RESET 重新武装；0 = 与 v1 逐拍一致（连续写）。 */
    output logic        adc_blk,
    input  wire         adc_frame_stb,  // 采样器：每收满 NS 个样本一拍
    input  wire  [15:0] adc_frame_cnt,  // 采样器：已完成帧数
    input  wire  [10:0] adc_frame_pos,  // 采样器：当前帧内位置

    /* ---- W4（2026-12-01）：idx65..70 深存储的寄存器面 ----
     * 深存储本体在 `board/deep_mem.sv`（131072×16 的环形记录 + 真预触发 + 回读窗），
     * 由 board_top_ps_rec 例化：它要采样器的写侧抽头（fifo_wr/fifo_wdata）和
     * trigger_unit 的 fired，这两样都不在本模块手里。这里只存配置、出单拍命令、
     * 收状态 —— 与 idx47..50 对 xadc_sampler 的分工逐字一样。
     * ★ 三个动作位各是**一拍脉冲**（不是电平）：bit0 arm / bit1 force-trig /
     *   bit2 abort。deep_mem 对 arm/trig 取上升沿，所以"每次写 1 都重新武装"，
     *   固件不需要先写 0（电平的话第二次写 1 就没有边沿了，板上会表现为
     *   "第二次采集永远不 arm"，极难查）。 */
    output logic        deep_arm,       // idx65.bit0：一拍 arm 脉冲
    output logic        deep_force,     // idx65.bit1：一拍强制触发脉冲
    output logic        deep_abort,     // idx65.bit2：一拍 abort/clear 脉冲
    /* ★ core_v13（2026-12-07）：idx65.bit3 = **预触发放行电平**（deep_trigopen）。
     * 它是**电平**而不是单拍脉冲：深存储要在整段"等触发"期间保持 FIFO 照写。
     * 板级把它接到 xadc_sampler.trig_open（TRIG_OPEN_EN=1），只放行写闸门、
     * 不动 trigger_unit.enable —— 语义见 board/xadc_sampler.sv 文件头
     * 「core_v13 预触发放行」。
     * ★ 它跟着 idx65 的**整字**一起更新（每次写 idx65 都写 `wdata[3]`）⇒
     *   `DEEP_CTL.ABORT`（只带 bit2 的写）天然把它清 0，不需要额外的清逻辑。 */
    output logic        deep_trigopen,
    output logic [16:0] deep_pre,       // idx66 DEEP_PRE：预触发点数
    output logic [16:0] deep_post,      // idx67 DEEP_POST：触发后点数（复位 1024）
    output logic [16:0] deep_rd_addr,   // idx68 DEEP_ADDR：回读偏移（写它的同拍有效）
    output logic        deep_rd_en,     // idx68 写选通 → deep_mem.rd_en
    input  wire  [15:0] deep_rd_data,   // idx69 DEEP_DATA：上一条锁存的字
    input  wire         deep_done,      // deep_mem 状态
    input  wire         deep_armed,
    input  wire         deep_cfg_err,
    input  wire  [16:0] deep_trig_ptr,  // idx70 DEEP_ST
    input  wire  [16:0] deep_depth,

    /* ---- W5A（2026-12-01）：idx71 ETS_PHASE → awg_dds.phase_off ----
     * 32 位相位偏置，**全宽可写可读**（没有钳位、没有动作位）。板级直接把它接到
     * `awg_dds.phase_off`；DDS 里只做 `ph_out = ph + phase_off` 的查表偏置，
     * 所以本寄存器**不改变 AWG 频率**，只平移输出相位（ETS 的时间轴）。
     * 复位 0 ⇒ 上电与"没有这个功能"逐点相同。 */
    output logic [31:0] ets_phase,      // idx71 ETS_PHASE：AWG 输出相位偏置

    /* ---- J2（2026-12-02）：idx72..78 = BODE 扫频器 `board/bode_eng.sv` 的寄存器面 ----
     * 与 idx65..70 对 deep_mem 的分工**逐字同型**：本模块只"存配置 / 出单拍命令 /
     * 收状态"，扫频的状态机与 256×16 的结果表都在 bode_eng 里（它要 FIFO 的
     * level/rd_data 与 AWG 的 tuning，这两样都不在本模块手里）。
     * ★ 为什么是 72..78（核实记录见文件头 "J2" 那一段）：
     *   rec_mmio 原来解到 71（W5A ETS_PHASE），72..127 一个号都没译码。 */
    output logic        bode_arm,        // idx72.bit0：**单拍**（写 1 触发一次）
    output logic        bode_abort,      // idx72.bit1：**单拍**（写 1 停）
    output logic [31:0] bode_f0,         // idx73 起始频率 Hz
    output logic [31:0] bode_ratio_q16,  // idx74 等比因子 Q16
    output logic [ 8:0] bode_n,          // idx75 点数（1..256，**不钳位**，越界由 bode_eng 报 cfg_err）
    output logic [ 7:0] bode_amp,        // idx76 AWG 幅度
    output logic [15:0] bode_settle_us,  // idx72[23:8] settle（µs，0 = 不等）
    output logic [ 7:0] bode_tbl_addr,   // idx78 表地址（写 = 设地址）
    output logic        bode_tbl_wr,     // idx78 写选通（单拍，与地址同拍）
    input  wire  [15:0] bode_vpp,        // idx78 读：该点的 vpp
    input  wire         bode_busy,       // idx77 状态位段
    input  wire         bode_done,
    input  wire         bode_cfg_err,
    input  wire         bode_pop_err,
    input  wire         bode_stall_err,
    input  wire  [ 7:0] bode_ndone,
    input  wire  [ 7:0] bode_cur,

    /* ---- v3.0（2026-11-30）：XADC 序列器运行时重配（DRP 写通道）----
     * 为什么需要：BD 里的 `xadc_wiz:3.3` 的 SEQUENCER_MODE 是禁用参数，永远
     *   single-channel 启动；要用 {AD11,AD10,AD2} 三通道只能在运行时用 DRP 写
     *   0x41（序列器模式）/0x48（通道使能）。寄存器面就是下面的 idx23/24/25。
     * 号的选择：docs/寄存器表_v1.md §6 的空号里挑 **23/24/25**（0x5C/0x60/0x64）——
     *   不碰 55/56/57（软核发布视图）、不碰 60..63（IROM 写窗口）、不碰 21。
     * ★ 这三根是**板级内部边带**，和 idx47..50 一样：不改变 AXI 从口的形状。 */
    output logic [ 6:0] cfg_addr,       // idx23 CFG_ADDR：7 位 DRP 地址（有读回）
    output logic [15:0] cfg_data,       // idx24 CFG_DATA：16 位写数据（有读回）
    output logic        cfg_go,         // idx25 CFG_GO：写 1 → 单拍请求一次 DRP 写
    input  wire         cfg_done,       // 采样器：DRP 写完成（单拍，DRDY 收到）
    input  wire         cfg_busy,       // 采样器：写通道还在排队/进行

    /* ---- S4：触发单元配置与结果 ---- */
    output logic [15:0] trig_th,
    output logic [ 1:0] trig_mode,
    output logic        trig_en,
    output logic        trig_clear,     // 单拍
    input  wire         trig_fired,
    input  wire         trig_above,
    input  wire  [31:0] trig_cnt,

    /* ---- S6：窗内测量结果（v1 已裁剪，输入不用）---- */
    input  wire  [15:0] meas_min,
    input  wire  [15:0] meas_max,
    input  wire  [15:0] meas_mean,
    input  wire  [31:0] meas_cnt,

    /* ---- S2b：DAC↔ADC 传输曲线扫描器（v1 已裁剪，输出钉 0）----
     * start/abort 按"电平"输出，扫描器内部取上升沿 —— 这样 MMIO 只写一次 1
     * 就能触发一轮，不需要软件再写 0 复位（VIO 那一路同样是电平）。
     * ★ 两路都是电平，在 board_top_rec 里相或；所以任何一路保持高电平时，
     *   另一路的"上升沿"就传不进去了。正常用法是软件那路只在启动瞬间写 1。 */
    output logic        sweep_start,
    output logic        sweep_abort,
    output logic        sweep_play,
    output logic [ 7:0] sweep_ptr,
    output logic [15:0] sweep_settle,
    output logic [ 3:0] sweep_avg,
    input  wire         sweep_busy,
    input  wire         sweep_done,
    input  wire  [ 8:0] sweep_ndone,
    input  wire  [ 7:0] sweep_cur_code,
    input  wire  [15:0] sweep_rd_avg,
    input  wire         sweep_rd_ok,
    /* dac_byte = 真正送到 DAC 引脚的那个字节（可能是扫描/三角波/MMIO 三者之一）
     * ★ H6：PS 变体里 board_top_ps_rec 把它硬接 8'hFF，不可作为 DAC 回读判据 */
    input  wire  [ 7:0] dac_byte_eff,

    /* ---- v2.3 Tier2：软核桥（board/rv_bridge.sv）的只读视图 ----
     * 这里**只**把它的读数据并进本模块的读 mux；idx55/56/57/59/21/60..63 的写口
     * 与安全门全在 rv_bridge 里（它要看到 PS 的 we/idx/wdata，还要拿 IROM 口）。
     * ★ 为什么不在本模块里译码这些 idx：本模块**没有**"PS 正在读"的选通，
     *   写 IROM 又必须挂在"CPU 停机"这个跨模块条件上（ps_ctrl.HOLD / rv_bridge.HOLD），
     *   把两个写口混在一个 always_ff 里会让安全门变成两处判断。 */
    input  wire  [31:0] rv_rdata,

    /* ---- ★ core_v13（2026-12-07）：**软核专用的第二读视图**（idx≥64 白名单）----
     * 为什么需要：本模块唯一的读 mux 用的是 `idx`（板级 = "PS 优先"两主 mux），
     *   PS 发事务那一拍软核的 idx 会被抢走 ⇒ 读到的可能是**邻居寄存器**的值。
     *   软核要 pacing（读采样节拍/深存储状态）时，必须有一条不被抢的译码。
     * ★ 这张表是**只读白名单、默认拒绝**（不在表里 = 恒 0）：
     *   64 SAMPLE_PERIOD / 65 DEEP_CTL 读视图 / 70 DEEP_ST / 81 RTL_CAPS。
     *   为什么不做成"全放开"：全放开等于把 rec_mmio 的**整个**读面交给有野指针的核
     *   （它读 idx43/44 就会看到触发阈值/模式，读 idx22 就看到 DAC 配置），
     *   一旦将来有人把某一号的读数据接到写决策上，就变成"软核间接改了配置"。
     *   白名单只放"只读、且不影响任何配置判决"的 4 个号，加号必须逐条审。
     * ★ 写权限**完全不在这张表里**：CPU 写口只有 rv_bridge 那 5+1 条（见那里）。 */
    input  wire  [ 6:0] cpu_rd_idx,
    output logic [31:0] cpu_rd_data
);

    /* ---------------------- v1 版本 / 魔术（只读常量，不占端口） ----------------------
     * 三件套必须能配对读出，所以打包进一个 32 位字（idx53），魔术单独一个（idx52）：
     *   idx52 = 32'h5343_4F50 (= ASCII "SCOP")，与 sw/ps/scope_v1.h 的 SCOPE_RTL_MAGIC 同值
     *   idx53 = {fw_major, fw_minor, bit_build, xdc_ver} = 0x00_01_00_01
     *           → fw=0.1（patch 在 v1 恒 0，由软件补零显示成 0.1.0）、bit=b0、xdc=v1
     * 这两个 idx 在 11-22 里是扫描控制/扫描状态（已删），见 docs/寄存器表_v1.md §5。
     * ------------------------------------------------------------------------------ */
    localparam logic [7:0]  V1_FW_MAJOR  = 8'd0;
    localparam logic [7:0]  V1_FW_MINOR  = 8'd1;
    localparam logic [7:0]  V1_BIT_BUILD = 8'd0;              // SPEC: bit=b0
    localparam logic [7:0]  V1_XDC_VER   = 8'd1;              // SPEC: xdc=v1
    localparam logic [31:0] V1_MAGIC     = 32'h5343_4F50;
    localparam logic [31:0] V1_VER_WORD  = {V1_FW_MAJOR, V1_FW_MINOR, V1_BIT_BUILD, V1_XDC_VER};

    /* ---------------------- idx81 RTL_CAPS（core_v13 起，2026-12-07 新增）---------------------     * 一句话：**固件用来探测"这颗位流有没有这个能力"的唯一手段**。
     * 为什么必须有它（不是可选的）：老位流对未译码的 idx 是"写静默丢弃、读回 0"。
     *   若固件在旧位流上写 idx65.bit3（预触发放行）而不先探能力，硬件会**静默忽略**
     *   那一笔，然后照常回一帧"预触发区是环里残留的垃圾/短帧"的数据 —— 这是
     *   本项目最怕的**静默错帧**（结果看起来完全正常，判据全过、数据是错的）。
     *   有了 idx81，固件可以先探 bit0 再决定是否走真触发路径，走不了就退回 force。
     * 位定义（**每一位都是恒定的常量，不是任何寄存器的回读**）：
     *   bit0 = 深存储预触发放行（idx65.bit3 / trig_open）支持      —— core_v13 T1
     *   bit1 = RV_TASK/RV_ACK 邮箱（idx79/80）支持                 —— core_v13 T2
     *   bit2 = **深存储写使能解耦（DEEP_FEED）支持**                —— **core_v21（本项）**
     *          `xadc_sampler.deep_wr` 不含 FIFO `!full`、不含块门控 ⇒ FIFO 满 / PROD 2
     *          块收满期间深存储照写。**固件按 `RTL_CAP_DEEP_FEED = 0x4` 探这一位**
     *          （位号是固件侧定死的，**不要动**）。语义见 docs/寄存器表_v1.md §16.2b。
     *          ★ 历史：这一位在 core_v13 时曾**计划**给"IROM 异步复位 R14 已修"，
     *            但 R14 只做了分析、没改 RTL ⇒ 一直是 0，从未有固件依赖它。
     *            core_v21 直接把它改给 DEEP_FEED（R14 仍未做，别再往上叠）。
     *   bit3 = 软核读口扩展（idx≥64 只读白名单）支持                 —— core_v13 T4
     *   bit4 = 邮箱 CPU 侧可达（分派器/任务字软核真的够得着）          —— core_v15
     *   bit5 = **预览包络任务（ENV_TASK，idx79 task 0x0004）支持**       —— core_v22 首次置 1；
     *          **core_v23（本项）**保持 bit5、只升核号：task 4 的 `k = step = n/128`
     *          （1..8，任意 NS∈[128,1024]）是**镜像行为**（dispatcher 把 step 送进 s4、
     *          body_env 只读前 128*step 个 tap 样本）⇒ RTL 只改本行常量。
     *          常驻分派器镜像里有 `body_env`（读冻结 tap 帧 1024 点 → 128 桶
     *          `{max<<16, min}` 12 位码 → idx29 push → idx30=128 发布，与 ARM
     *          `env_build()` 的 pairs 逐桶相等）。**固件按 `RTL_CAP_ENV_TASK = 0x20`
     *          探这一位**（位号由固件侧定死，**不要动**）。语义见
     *          docs/寄存器表_v1.md §16.2c。这是 bit5 第一次被使用（core_v21 及以前
     *          恒 0，没有固件依赖它）；旧位流没有 bit5 ⇒ 固件必须回退、绝不静默
     *          把 task 4 投过去（分派器会回 err ACK 或镜像里根本没有 body_env）。
     *   bit[7:6] = 0（保留）
     *   bit[15:8] = core 序号 = 23（core_v23 = 预览包络支持任意 NS（k=step 1..8）；
     *                core_v22 = 首版预览包络 / ENV_TASK（固定 1024 点、step=8），已被 core_v23 取代；
     *                core_v21 = 深存储写使能解耦 / DEEP_FEED；
     *                core_v20 = B 档：删掉 ARM→DRAM 的 AXI 死路径；
     *                core_v19 是 19、core_v18 是 18、core_v17 是 17、core_v16 是 16）
     *   bit[31:16] = 0（保留；将来若扩就往上加，0x4654_xxxx 留给 RV 发布寄存器）
     *   ★ 各提交的实测值：T1 = 0x0000_0D01、T2 = 0x0000_0D03、T4 = 0x0000_0D0B、
     *     **core_v14 = 0x0000_0E0B**（T4 的读口扩展 + core 号升到 14）、
     *     **core_v15 = 0x0000_0F1B**（CPU 侧 MMIO 索引 6→7 位，`idx79/80` 从软核真正可达
     *     ⇒ 这才让 bit1 名副其实；固件只认新立的 bit4）。
     *     bit2 在 core_v20 及以前恒 0（R14 只做了分析、没改 RTL，理由见交接报告）⇒
     *     固件只按 bit0/bit1/bit3 分支，**不要**因为 bit2=0 判"位流不可用"。
     *     **core_v19 = 0x0000_131B**（M.3 FEATX 走任务字 + M.7 不含 RTL 改动）、
     *     **core_v20 = 0x0000_141B**（B 档删 ARM→DRAM：AXIL_EN=0 + BD 无 SEG_DRAM；
     *     低 5 位能力位一个没变）、
     *     **core_v21 = 0x0000_151F**（深存储写使能解耦：bit2 DEEP_FEED 置 1，核心号 20→21）、
     *     **core_v22 = 0x0000_163F**（首版预览包络：bit5 ENV_TASK 首次置 1，核心号 21→22；
     *     固定 1024 点 / step=8，已被 core_v23 取代）、
     *     **core_v23 = 0x0000_173F**（预览包络支持任意 NS∈[128,1024]：k=step 1..8，
     *     核心号 22→23；低 5 位、bit4、bit5 一个没变，整字 =
     *     `{16'h0000, 8'd23, 3'b001, 5'b1_1111}`；行为变化来自重新生成的 1280 字镜像：
     *     dispatcher 71→74、body_env 28→27 字 = 329 字）。
     * ★ 为什么 bit0 必须是常量 1 而不是 `deep_trigopen_r` 的回读：能力是"这颗位流
     *   有没有这段电路"，不是"现在这个位开没开"。回读电平会让固件在"PS 刚写
     *   ABORT 把电平清 0"之后误判成"位流没有这个能力"，直接退回 force。
     * ------------------------------------------------------------------------------ */
    /* ★ 位宽的坑（2026-12-07 踩过）：低 5 位都用到了（bit0/1/2/3/4），所以最后一个
 *   字段必须是 **5 位**；写成 `4'b1_1011` 会被截断成 `1011`，bit4 **静默消失**
 *   （iverilog 只给一句 `extra digits ... truncated to 4 bits` 的警告，
 *   读回 0x0F0B 而不是 0x0F1B —— `tb_rv_task` 就是这么抓到的）。
 *   ★ core_v22 起：bit5 是低 5 位之上的下一字段 `[7:5]` 的最低位 —— 写 `3'b001`，
 *   不是 `4'b0001`（`[7:4]` 只有 4 位会把 bit7 挤掉；bit5 是 `0x20`）。
 *   core_v23 只把核号 22→23：整字 = `{16'h0000, 8'd23, 3'b001, 5'b1_1111}`
 *   = **0x0000_173F**。 */
localparam logic [31:0] RTL_CAPS = {16'h0000, 8'd23, 3'b001, 5'b1_1111};  // = 0x0000_173F（core_v23）

    /* ------------------------------ S2：DAC / XADC ------------------------------
     * ★ 读 ADC_DATA 只是"窥视队头"，不会弹出 —— 和其它只读寄存器一致。
     *   真正的弹出是写 ADC_CTL 的 bit2，和 UART 的 RXDATA/RXPOP 是同一套用法：
     *   读操作在本设计里没有读选通信号（扩展口只有 ext_we），所以"读即弹"
     *   根本没法实现，改成显式 POP 位反而更清楚。
     * ---------------------------------------------------------------------- */
    logic        adc_en_r, adc_ch1_en_r, adc_clr_ovf_r, adc_rd_en_r;
    logic [6:0]  adc_ch0_r, adc_ch1_r;
    logic [7:0]  dac_data_r;
    /* v2 RTL-A 新增：AWG_CFG(22) / REC_DDS(51) / 块门控(38.bit3) 的影子寄存器 */
    logic [ 1:0] awg_shape_r;
    logic        awg_en_r;
    logic [ 3:0] awg_div_r;
    logic [ 7:0] awg_amp_r, awg_offset_r, awg_duty_r;
    logic [31:0] dds_tuning_r;
    logic        blk_r;

    always_ff @(posedge clk) begin
        if (rst) begin
            dac_wr        <= 1'b0;
            /* ★ core_e1（2026-11-29 真板暴露）：复位值从 8'hFF 改成 **8'h00**。
             * 以前这里是 0xFF（"满量程 3.98V"的老写法），而 dac0832 的 dac_d 复位是
             * 0x00 ⇒ 两者不一致；而 idx58 `pair=` 现在读的是**引脚上锁着的字节**
             * （dac_d），所以 0xFF 只会在"DAC 影子"里出现、永远不会到引脚上。
             * 真板上 core_d1 的 `pair=0x0000ff04` 就是这条 0xFF 影子留下的假签名
             * —— 它会跟"老位流（H6 硬接 0xFF）"撞车，让判据误判。
             * 改成 0x00 之后"上电 pair 高字节 = 0x00 = 真的有 0 V 在引脚上"，
             * 判据可以放心用 0xFF 认老位流。 */
            dac_data_r    <= 8'h00;
            /* v2：AWG/REC_DDS/块门控复位值按 `docs/寄存器表_v1.md` 表 B：
             *   22 = 0x0000_0000（DDS 关，DAC 仍归 idx34）
             *   51 = 0x0000_0000（软件控制 DAC）
             *   38.bit3 = 0（不做块门控 = v1 的连续写）
             * ⇒ 上电这一组**不改变任何 v1 行为**。 */
            awg_shape_r   <= 2'd0;
            awg_en_r      <= 1'b0;
            awg_div_r     <= 4'd0;
            awg_amp_r     <= 8'd0;
            awg_offset_r  <= 8'd0;
            awg_duty_r    <= 8'd0;
            dds_tuning_r  <= 32'd0;
            blk_r         <= 1'b0;
            adc_en_r      <= 1'b1;   // 默认自由采样：这样不打软件也能从 JTAG 看到样本
            adc_clr_ovf_r <= 1'b0;
            adc_rd_en_r   <= 1'b0;
            /* 默认通道：AD11 = VAUX11 = DRP 0x1B（7 系列 XADC：VAUXn 地址 = 7'h10 + n）。
             * ch1 默认关掉 —— AD6(V13/W13) 在 bank 35 上是 1.8 V 专用，3.3 V 板子上
             * 用不了（place 会报 BIVC-1），所以自环只用 AD11 一个通道。 */
            adc_ch0_r     <= 7'h1B;
            adc_ch1_r     <= 7'h16;
            adc_ch1_en_r  <= 1'b0;
        end else begin
            /* 单拍请求，默认全清 */
            dac_wr        <= 1'b0;
            adc_clr_ovf_r <= 1'b0;
            adc_rd_en_r   <= 1'b0;

            if (we) begin
                case (idx)
                    7'd22: begin
                        /* v2：AWG_CFG 写侧。位域照表 B：shape[1:0] en[2] div[7:4]
                         * amp[15:8] offset[23:16] duty[31:24]，一位都不搬。
                         * ★ core_e1（2026-11-29）：**加了读回**（见下面 rd_adc 的 7'd22）——
                         * 表 B 标的是 RW，固件写了什么应该能读回来对账（AWG 回包里
                         * 打 inc/div 就是同一个思路）。读回返回这 6 个字段拼成的影子。 */
                        awg_shape_r  <= wdata[1:0];
                        awg_en_r     <= wdata[2];
                        awg_div_r    <= wdata[7:4];
                        awg_amp_r    <= wdata[15:8];
                        awg_offset_r <= wdata[23:16];
                        awg_duty_r   <= wdata[31:24];
                    end
                    7'd51: begin
                        /* v2：REC_DDS = 32 位相位增量。非 0 ⇒ 硬件 DDS 拥有 DAC（H4）；
                         * 写 0 ⇒ 交还软件（idx34）—— 固件 `DAC n` 的老规矩"先写 51=0"
                         * 从此**真的有作用**了。 */
                        dds_tuning_r <= wdata;
                    end
                    7'd34: begin
                        dac_data_r <= wdata[7:0];
                        dac_wr     <= 1'b1;
                    end
                    7'd38: begin
                        /* ★ 2026-11-17 上板实测抓到的真 bug（症状：上电 5 s 后采样永久停住）
                         *   ADC_CTL 的 bit2 是**单拍弹出选通**，不是配置位。原来这一句写成
                         *       adc_en_r <= wdata[0];
                         *   于是软件想"弹出 1 个样本"就写 4 → bit0=0 → 顺手把采样器关了。
                         *   板上表现：adc_cnt 停在 1024（= FIFO 深度，引导窗口里灌满就再没增加）、
                         *   adc_level 恒 0、meas_cnt 不再增长，而 CPU 其实一直在正常跑。
                         *   这就是"看起来软件在跑、其实一个样本都没进来"的经典陷阱。
                         *   规则：**只有不含 bit2 的写才改 en**；弹出永远不动 en。
                         * ★ SPEC H3 是硬约束，固件**不许写 0x2**：0x2 只有 bit1(clr_ovf)+bit0=0，
                         *   而 bit2=0 时 en 会被写成 wdata[0]=0 —— **0x2 真的会关掉 ADC**。
                         *   （2026-11-28 tb_rec_mmio_v1 实测复现：写 0x2 后 adc_en=0。）
                         *   正确写法：清溢出且保持采样 = 0x3（en=1 + clr_ovf=1）；
                         *             弹出 = 0x4（bit2=1，不动 en）或 0x5（en=1 + 弹出）。
                         *   ★ 2026-11-29（v2）：**bit3 = 块门控 blk 接上了**（latched，
                         *   `PROD 2` 用）。bit0..2 的解码**一个字节都没动**，所以 H3 原样
                         *   保留：任何 bit2=0 的写仍然把 en 写成 wdata[0]，包括 0xA
                         *   （clr_ovf|blk）—— 想"块门控 + 保持采样"必须写 **0xB**
                         *   （en|clr_ovf|blk），这与 docs/协议_v1.md L914 的
                         *   "ADC_CTL = 0x3，块门控要带上 |(blk<<3)" 完全一致。
                         *   bit4+ 仍然全忽略。 */
                        if (!wdata[2]) adc_en_r  <= wdata[0];
                        adc_clr_ovf_r <= wdata[1];
                        adc_rd_en_r   <= wdata[2];   // 单拍选通，下一拍自动清（见上面默认赋值）
                        blk_r         <= wdata[3];   // v2：块门控电平（0 = v1 行为）
                    end
                    7'd39: begin
                        adc_ch1_en_r <= wdata[15];
                        adc_ch1_r    <= wdata[14:8];
                        adc_ch0_r    <= wdata[6:0];
                    end
                    default: ;
                endcase
            end
        end
    end

    assign dac_data     = dac_data_r;
    assign adc_en       = adc_en_r;
    assign adc_clr_ovf  = adc_clr_ovf_r;
    assign adc_rd_en    = adc_rd_en_r;
    assign adc_ch0      = adc_ch0_r;
    assign adc_ch1      = adc_ch1_r;
    assign adc_ch1_en   = adc_ch1_en_r;
    /* v2 RTL-A：AWG/REC_DDS/块门控的寄存器面 → 板级 */
    assign awg_shape    = awg_shape_r;
    assign awg_en       = awg_en_r;
    assign awg_div      = awg_div_r;
    assign awg_amp      = awg_amp_r;
    assign awg_offset   = awg_offset_r;
    assign awg_duty     = awg_duty_r;
    assign dds_tuning   = dds_tuning_r;
    assign adc_blk      = blk_r;

    /* ------------------ v1 采集引擎寄存器：idx47/48/49/50/54 ------------------
     * 本块只做"存配置 + 出单拍命令 + 收状态"，抽点/写闸门/帧边界全部在
     * xadc_sampler 里（见该文件头"v1 采集引擎"）。所以这里**不碰数据通路**，
     * ADC 的 DRP 序列一个节拍都不受影响。
     *
     * ★ idx47 PRE_DEPTH 的**占位语义**（v1 明确不做）：
     *   只把"预留深度"记下来并给出状态位 bit10 = PRE_OK（pre_depth <= frame_ns，
     *   即"这辈预留深度放得进一帧"）。**不**做真正的预触发搬移：不把触发前的
     *   样本从 FIFO 搬到别处、不把 FIFO 分段、不因预触发而丢样本。
     *   将来做真预触发时，PRE_DEPTH 就是"触发点前面留多少个样本"的配置。
     *   固件不要拿它当"已经能预触发"的判据，只能当配置影子。
     *
     * ★ idx50 GCTL 是"写 1 动作 / 读状态"的双视图（与固件 GCTL_* 宏一致）：
     *   写 bit0=RUN bit1=STOP bit2=RESET(单拍) bit3=ARM；
     *   读 bit0=run bit1=armed bit2=trig_wait。
     *   ★ 复位值 = **RUN=1（自由采样）**，不是 CSV 建议的 0：
     *     这是本版唯一一处"不按 CSV 建议复位值"的地方，理由是**不破坏既有固件流程** ——
     *     固件 `state_defaults()` 里 `g_run=1`，但只有 `PROD 1/2` 才写 GCTL_RUN；
     *     `CAP`/`PRE` 上电后直接排 FIFO，从不先写 RUN。若复位改成 0，`CAP` 会立刻
     *     `fifo_timeout`（FIFO 永远空），而 STAT 的 run= 读的是影子，界面还会显示
     *     run=1 —— 看起来像硬件坏了。docs/寄存器表_v1.md §3 明说 47..50 的语义/复位值
     *     是"建议"，这里按兼容性定 1；要"上电即停"就把下面这行改回 1'b0（一处）。
     *   ★ ADC 转换本身不受 RUN 影响，所以 run=0 时 STAT 的 fshw 照样能测。
     * ---------------------------------------------------------------------- */
    logic [ 9:0] pre_depth_r;
    logic [ 8:0] rate_div_r;
    logic [10:0] frame_ns_r;
    /* ★ W3（2026-12-01）：idx64 SAMPLE_PERIOD 的影子（"每个采样节拍多少拍"）。
     * 复位 312 = 三通道序列（4 × 3 × 26）；写 104 = 单通道（4 × 1 × 26）⇒ 3 倍速。
     * 钳位 8..4095（写 0 / 0xFFFF 都被夹住，绝不允许"0 拍一次"把节拍发生器打爆）。 */
    logic [15:0] period_r;
    /* ★ W4（2026-12-01）：idx65..68 的影子。
     *   pre/post/addr 是 17 位（2^17 = 131072 个点）；post 复位 **1024 = 一帧**，
     *   语义上就是"老的 1024 点一帧"，所以复位后不动深存储也与改前同义。
     *   arm/force/abort 是**一拍脉冲**（见端口注释），不在这里常驻。 */
    logic [16:0] deep_pre_r, deep_post_r, deep_addr_r;
    logic        deep_arm_r, deep_force_r, deep_abort_r;
    /* ★ core_v13（2026-12-07）：idx65.bit3 预触发放行电平（见端口注释）。
     * 复位 0 = 与"没有这个功能"逐拍一致（老固件从不写 bit3）。 */
    logic        deep_trigopen_r;
    /* ★ W5A（2026-12-01）：idx71 ETS_PHASE 的影子（32 位全宽，复位 0）。
     * 没有钳位：相位偏置本来就是个"模 2^32"的圆，任何值都合法（`0xFFFF_FFFF` 就是
     * -1 LSB 相位），钳位只会把 ETS 的等间隔网格搞乱。 */
    logic [31:0] ets_phase_r;
    logic        gctl_run_r, gctl_armed_r, gctl_wait_r, acq_reset_r;
    logic        frame_lat_r;
    wire         pre_ok = (pre_depth_r <= frame_ns_r);

    always_ff @(posedge clk) begin
        if (rst) begin
            pre_depth_r  <= 10'd0;
            rate_div_r   <= 9'd1;        // fs = fclk/312
            frame_ns_r   <= 11'd1024;    // 默认一整帧 1024 点
            period_r     <= 16'd312;     // W3：三通道序列（idx64 复位值 = 0x138）
            deep_pre_r   <= 17'd0;       // W4：预触发点数复位 0（不留历史）
            deep_post_r  <= 17'd1024;    // W4：触发后点数复位 1024（= 老的一帧）
            deep_addr_r  <= 17'd0;       // W4：回读偏移
            deep_arm_r   <= 1'b0;
            deep_force_r <= 1'b0;
            deep_abort_r <= 1'b0;
            deep_trigopen_r <= 1'b0;     // core_v13：预触发放行复位 0（老行为）
            ets_phase_r  <= 32'd0;       // W5A：复位 0 ⇒ 相位偏置 0（与改前逐点相同）
            gctl_run_r   <= 1'b1;        // 自由采样上电（见上面 §GCTL 的取舍说明）
            gctl_armed_r <= 1'b0;
            gctl_wait_r  <= 1'b0;
            acq_reset_r  <= 1'b0;
            frame_lat_r  <= 1'b0;
        end else begin
            acq_reset_r  <= 1'b0;        // 单拍，默认清
            deep_arm_r   <= 1'b0;        // W4：三个动作位都是单拍，默认清
            deep_force_r <= 1'b0;
            deep_abort_r <= 1'b0;
            if (adc_frame_stb) frame_lat_r <= 1'b1;   // 帧边界粘滞位

            if (we) begin
                case (idx)
                    7'd47: pre_depth_r <= wdata[9:0];    // 0..1023，占位记录
                    7'd48: begin
                        /* 1..256；写 0 当 1；超过 256 钳到 256（9 位能装 511） */
                        if      (wdata[8:0] == 9'd0)   rate_div_r <= 9'd1;
                        else if (wdata[8:0] > 9'd256)  rate_div_r <= 9'd256;
                        else                           rate_div_r <= wdata[8:0];
                    end
                    7'd49: begin
                        /* 16..1024；越界钳位（11 位能装 2047） */
                        if      (wdata[10:0] < 11'd16)   frame_ns_r <= 11'd16;
                        else if (wdata[10:0] > 11'd1024) frame_ns_r <= 11'd1024;
                        else                             frame_ns_r <= wdata[10:0];
                    end
                    7'd50: begin
                        /* RESET 单拍：清采集侧计数（FIFO 由采样器清）并收回 ARM；
                         * **不改 run** —— 复位 ≠ 停，软件可以 RESET 后继续采。 */
                        if (wdata[2]) begin
                            acq_reset_r  <= 1'b1;
                            frame_lat_r  <= 1'b0;
                            gctl_armed_r <= 1'b0;
                            gctl_wait_r  <= 1'b0;
                        end
                        /* STOP：停写 FIFO 并取消 ARM；与 RUN 同写时 STOP 优先 */
                        if (wdata[1]) begin
                            gctl_run_r   <= 1'b0;
                            gctl_armed_r <= 1'b0;
                            gctl_wait_r  <= 1'b0;
                        end else if (wdata[0]) begin
                            gctl_run_r   <= 1'b1;
                        end
                        /* ARM：只置"等触发"状态，**不参与写闸门**（SPEC 只要求
                         * RUN=0 停写）。★ 2026-11-29 起板级（board_top_ps_rec）
                         * 已把 trigger_unit 的 fired 接到本模块的 trig_fired，
                         * 所以 armed/trig_wait 会在真触发的那一拍被清掉；
                         * 写闸门那条 `run && (!trig_en || trig_fired)` 在
                         * xadc_sampler 里（TRIG_GATE=1），不在这里。 */
                        if (wdata[3]) begin
                            gctl_armed_r <= 1'b1;
                            gctl_wait_r  <= 1'b1;
                        end
                    end
                    /* ---- W3（2026-12-01）：idx64 SAMPLE_PERIOD（第二页第一号）----
                     * 写：钳到 8..4095（写 0 当 8；>4095 当 4095）。为什么下限是 8
                     * 而不是 1：一个采样节拍至少要容得下 DRP 的 IDLE→ISSUE→WAIT→CAP
                     * （4 拍）再加上看门狗余量，否则 tick 会比状态机还快，读会被下一
                     * 次 tick 打断。上限 4095 是 16 位寄存器的"可读回整数"边界
                     * （再大也没意义：4095 拍 @36 MHz 已经是 8.8 kSa/s）。
                     * 读：{16'b0, period_r}（"读回 = 当前值"，写进去的钳位结果）。 */
                    7'd64: begin
                        if      (wdata[15:0] < 16'd8)    period_r <= 16'd8;
                        else if (wdata[15:0] > 16'd4095) period_r <= 16'd4095;
                        else                             period_r <= wdata[15:0];
                    end
                    /* ---- W4（2026-12-01）：idx65..68 深存储 ----
                     * 65 是"写动作 / 读状态"的双视图（与 idx50 GCTL 同一套写法）：
                     *   写 bit0=arm、bit1=force trig、bit2=abort/clear（各一拍）；
                     *   读 bit2=done bit1=armed bit0=cfg_err（= {done, armed, cfg_err}
                     *   这个拼接的自然位序，见读 mux）。
                     * 66/67 原样存 17 位（钳位/越界判断在 deep_mem 里做：它才知道
                     *   环长 131072，而且"钳 post 保 pre"要用到 pre，放在寄存器面
                     *   会变成两处各算一次、迟早不一致）。68 只存影子，同拍读由
                     *   下面的组合 assign 直接把 wdata[16:0] 送给 deep_mem。 */
                    7'd65: begin
                        deep_arm_r   <= wdata[0];
                        deep_force_r <= wdata[1];
                        deep_abort_r <= wdata[2];
                        /* ★ core_v13（2026-12-07）：bit3 = 预触发放行（**电平**）。
                         * 每次写 idx65 都跟着整字更新 ⇒ 只带 bit2 的 ABORT 写
                         * 天然把它清 0（固件不需要额外写一条清位）。 */
                        deep_trigopen_r <= wdata[3];
                    end
                    7'd66: deep_pre_r  <= wdata[16:0];
                    7'd67: deep_post_r <= wdata[16:0];
                    7'd68: deep_addr_r <= wdata[16:0];
                    /* ---- W5A（2026-12-01）：idx71 ETS_PHASE ----
                     * 纯水平寄存器：32 位全宽存，读回同一个值。**没有**单拍动作、
                     * 没有钳位、不影响任何状态机 —— 它只喂 awg_dds.phase_off。
                     * 写它的下一拍 DDS 的查表相位就偏了（输出相位跳变，是 ETS 的特性）。 */
                    7'd71: ets_phase_r <= wdata;
                    default: ;
                endcase
            end else if (gctl_armed_r && trig_fired) begin
                /* 触发到了：离开等待态 */
                gctl_armed_r <= 1'b0;
                gctl_wait_r  <= 1'b0;
            end
        end
    end

    assign adc_run       = gctl_run_r;
    assign adc_rate_div  = rate_div_r;
    assign adc_frame_ns  = frame_ns_r;
    assign adc_acq_reset = acq_reset_r;
    assign adc_period    = period_r;      // W3：idx64 → xadc_sampler.period

    /* ---- W4（2026-12-01）：idx65..70 → board/deep_mem.sv ----
     * ★ idx68 的"写地址即读数据"必须是**同一拍**：PS 写 idx68 那一拍，deep_mem
     *   的读地址口直接拿 wdata[16:0]（组合），下一拍 mem[addr] 就进了它的读寄存器
     *   ⇒ PS 紧接着读 idx69 拿到的是新字。若改成"先存影子、下一拍再发读选通"，
     *   两次 MMIO 之间就多了一拍空窗，固件按"写-读"背靠背发起时会读到上一个字。
     *   组合路径：AXI wdata → deep_mem 读地址 → BRAM（36 MHz 下余量很大；
     *   W3 若真跑到 100 MHz，这里是最该先看的一根）。 */
    assign deep_pre     = deep_pre_r;
    assign deep_post    = deep_post_r;
    assign deep_arm     = deep_arm_r;
    assign deep_force   = deep_force_r;
    assign deep_abort   = deep_abort_r;
    assign deep_trigopen = deep_trigopen_r;   // core_v13：idx65.bit3 → 采样器 trig_open
    assign deep_rd_en   = we && (idx == 7'd68);
    assign deep_rd_addr = deep_rd_en ? wdata[16:0] : deep_addr_r;

    /* W5A：idx71 ETS_PHASE 的影子 → 板级 → awg_dds.phase_off（同一个值，无组合加工） */
    assign ets_phase    = ets_phase_r;

    /* ------------------------------ S4 触发寄存器 ------------------------------
     * 只有 th/mode/en/clear 四个位域；没有"触发窗宽/迟滞"（11-22 就没有）。
     * ★ 2026-11-29 起 idx45/46 不再是常量：trig_fired/trig_above/trig_cnt 由板级
     *   （board_top_ps_rec 的 trigger_unit）给，是**真实**触发状态；
     *   trig_clear 是单拍，板级把它（与 GCTL.RESET、RUN 下降沿）一起送进
     *   trigger_unit.clear，同时清 fired 与 TRIG_CNT。
     * ---------------------------------------------------------------------- */
    always_ff @(posedge clk) begin
        if (rst) begin
            trig_th    <= 16'h0800;     // 默认阈值 = 半量程（12 位 0x800 附近）
            trig_mode  <= 2'd0;         // 上升沿
            trig_en    <= 1'b0;
            trig_clear <= 1'b0;
        end else begin
            trig_clear <= 1'b0;
            if (we) begin
                case (idx)
                    7'd43: trig_th <= wdata[15:0];
                    7'd44: begin
                        trig_en    <= wdata[0];
                        trig_mode  <= wdata[3:2];
                        if (wdata[1]) trig_clear <= 1'b1;
                    end
                    default: ;
                endcase
            end
        end
    end

    /* ------------------ v3.0：idx23/24/25 XADC 配置写通道（DRP）------------------
     * 一句话：**把"单通道 IP"在运行时改成三通道连续序列的唯一入口**。
     *   idx23 CFG_ADDR  RW  [6:0] DRP 地址（例：0x41 = Config Reg 1、0x48 = 序列器通道使能）
     *   idx24 CFG_DATA  RW  [15:0] DRP 写数据
     *   idx25 CFG_GO    W bit0=1 触发一次写（单拍）；R bit1=done bit2=busy
     * 语义细节（固件与 TB 都按这个来）：
     *   · 写 CFG_ADDR/CFG_DATA 只更新影子，**不产生任何 DRP 动作**（可随时写）；
     *   · 写 CFG_GO.bit0 ⇒ 采样器在**它读状态机的空闲拍**插入一次 DRP 写；
     *   · 读 CFG_GO.bit1 = done **粘滞**（写完置 1，下一次写 CFG_GO.bit0 清 0，
     *     写 CFG_GO.bit3 也能清）；bit2 = busy（采样器还在排队/进行）；
     *   · 没有"DRP 异常"位：采样器的 256 拍看门狗一超时就放弃，done 永远不置
     *     ⇒ 固件靠**超时**判失败（宁可报错，也不假装写成功）。
     * ★ 复位：三个影子都清 0，done 清 0。**复位不会自动重配序列器**（固件负责）。
     * ★ 硬件侧：XADC 的配置寄存器在 rst/reset_in 时会从 INIT_* 重新载入 ⇒
     *   序列器回到 single-channel。固件靠**读回 0x41/0x48** 自证，不靠假设。
     * ------------------------------------------------------------------------- */
    logic [ 6:0] cfg_addr_r;
    logic [15:0] cfg_data_r;
    logic        cfg_go_r;              // 单拍请求
    logic        cfg_done_l;            // done 粘滞位
    /* case-equality：老 TB 上这两根悬空（z）时当 0 处理，不污染读回值 */
    wire         cfg_done_i = (cfg_done === 1'b1);
    wire         cfg_busy_i = (cfg_busy === 1'b1);

    always_ff @(posedge clk) begin
        if (rst) begin
            cfg_addr_r <= 7'd0;
            cfg_data_r <= 16'd0;
            cfg_go_r   <= 1'b0;
            cfg_done_l <= 1'b0;
        end else begin
            cfg_go_r <= 1'b0;                   // 默认单拍
            if (cfg_done_i) cfg_done_l <= 1'b1; // 完成 ⇒ 置粘滞
            if (we) begin
                case (idx)
                    7'd23: cfg_addr_r <= wdata[6:0];
                    7'd24: cfg_data_r <= wdata[15:0];
                    7'd25: begin
                        /* bit0 = 发一次写；同拍清掉上一次的 done（新的开始） */
                        if (wdata[0]) begin
                            cfg_go_r   <= 1'b1;
                            cfg_done_l <= 1'b0;
                        end
                        /* bit3 = 只清 done（不发起写，调试/复位用） */
                        if (wdata[3]) cfg_done_l <= 1'b0;
                    end
                    default: ;
                endcase
            end
        end
    end

    assign cfg_addr = cfg_addr_r;
    assign cfg_data = cfg_data_r;
    assign cfg_go   = cfg_go_r;

    /* ---------------- J2（2026-12-02）：idx72..78 BODE 扫频器（bode_eng）----------------
     * 号的选择（**核实依据，写在这里免得后人再查一遍**）：
     *   · 本模块的写/读 case 到 W5A 为止最大是 71（`7'd71 ETS_PHASE`），72..127
     *     一个都没有 ⇒ 72 起是干净的新页；
     *   · `board/` 目录下所有 .sv 文件里 `7'd72..7'd79` 的出现次数 = **0**（rv_deep 认
     *     16..20、rv_bridge 认 21/55..63、rv_zip 认 26..33，都不与 72..78 相交）；
     *   · `docs/寄存器表_v1.csv` 与 `docs/寄存器表_v1.md` 的寄存器行到 71 结束，
     *     72 以后没有登记项；**唯一的"计划"标注**是
     *     `docs/决策_ETS_TDC方案.md:49`「给 PS 的窗口：`idx 72..75`
     *     （ADDR/DATA/CTL/ST）」——那是 TDC 直方图的**文档级计划，RTL 一行没有**。
     *     本次 BODE 需要 7 个号（6 个配置/状态 + 1 个表口），72..79 里放得下但要
     *     与那条计划重叠，取舍见 `board/bode_eng.sv` 文件头 §偏离：**先用 72..78，
     *     把 79 空着**；TDC 落地时那条计划应挪到 80..83（文档任务，不在本次范围）。
     *   · 软核到不了这里（`soc_bus.sv:107` 的索引 6 位、`board_top.sv:335` 零扩展
     *     ⇒ CPU 侧 6 位号空间最大 63）⇒ 这一段是**PS 专页**，与 J2 的架构判断一致。
     *
     * 位的约定（写 → 影子 → bode_eng）：
     *   72 bit0=arm bit1=abort（都是**单拍**：写 1 就触发一次，不需要先写 0 ——
     *      与 idx65 三个动作位同一套理由：电平的话第二次写 1 就没有边沿了）；
     *      [23:8]=settle_us（µs，复位 1000 = 1 ms）。
     *   73/74/75/76 纯影子，**不做任何钳位**：越界（N=0/N>256/ratio=0）由 bode_eng
     *      在 arm 那一拍判 cfg_err，读回仍是固件写进去的原值 —— 固件因此能看出
     *      "我自己写错了什么"，而不是拿到一个被悄悄改过的值。
     *   78 写 = 设表地址（bode_eng 里打一拍，**下一拍起**读回有效）。
     * ------------------------------------------------------------------------- */
    logic [31:0] bode_cfg_r;        // idx72 影子（整字读回）
    logic [31:0] bode_f0_r;         // idx73
    logic [31:0] bode_ratio_r;      // idx74
    logic [ 8:0] bode_n_r;          // idx75（9 位：装得下 0..511，好让 bode_eng 判 >256）
    logic [ 7:0] bode_amp_r;        // idx76
    logic [ 7:0] bode_tbl_addr_r;   // idx78 地址影子
    logic        bode_arm_r, bode_abort_r;   // 单拍

    always_ff @(posedge clk) begin
        if (rst) begin
            /* 复位值：settle = 1000 µs（1 ms，见 docs/决策_J2_BODE.md §2 的取舍），
             * 其余全 0 ⇒ "没配置就 arm" 一定被 cfg_err 拒掉（N=0 / ratio=0 / f0=0
             * 三条都会命中）。这比"复位后默认就扫某个频率"安全得多。 */
            bode_cfg_r      <= 32'h0003_E800;   // = {8'h00, 16'd1000, 8'h00}
            bode_f0_r       <= 32'd0;
            bode_ratio_r    <= 32'd0;
            bode_n_r        <= 9'd0;
            bode_amp_r      <= 8'd128;          // 与 awg_dds 的"单位增益"同值
            bode_tbl_addr_r <= 8'd0;
            bode_arm_r      <= 1'b0;
            bode_abort_r    <= 1'b0;
        end else begin
            bode_arm_r   <= 1'b0;               // 两个动作位都是单拍，默认清
            bode_abort_r <= 1'b0;
            if (we) begin
                case (idx)
                    7'd72: begin
                        bode_cfg_r   <= wdata;
                        bode_arm_r   <= wdata[0];
                        bode_abort_r <= wdata[1];
                    end
                    7'd73: bode_f0_r       <= wdata;
                    7'd74: bode_ratio_r    <= wdata;
                    7'd75: bode_n_r        <= wdata[8:0];
                    7'd76: bode_amp_r      <= wdata[7:0];
                    7'd78: bode_tbl_addr_r <= wdata[7:0];
                    default: ;
                endcase
            end
        end
    end

    assign bode_arm       = bode_arm_r;
    assign bode_abort     = bode_abort_r;
    assign bode_f0        = bode_f0_r;
    assign bode_ratio_q16 = bode_ratio_r;
    assign bode_n         = bode_n_r;
    assign bode_amp       = bode_amp_r;
    assign bode_settle_us = bode_cfg_r[23:8];
    /* 表地址口：**写的那一拍用 wdata 本身**，其余时间用影子 —— 与 idx68
     * `deep_rd_addr = deep_rd_en ? wdata[16:0] : deep_addr_r` 同一写法。
     * 为什么必须同拍：bode_eng 的读口是"寄存器读"，它在写选通那一拍就用这个
     * 地址去读表；若这里只给影子（下一拍才更新），读出来的是**上一个地址**
     * 的点（差一格）。 */
    assign bode_tbl_addr  = bode_tbl_wr ? wdata[7:0] : bode_tbl_addr_r;
    /* 表地址的"写选通"必须与**写数据**同拍（不是影子），与 idx68 的
     * `deep_rd_en = we && (idx == 7'd68)` 同一写法：固件写 TBL 的那一拍就把
     * 地址锁进 bode_eng 的读寄存器，下一拍起读回生效。 */
    assign bode_tbl_wr    = we && (idx == 7'd78);

    /* ---------------------- idx42 PL_CYCCNT（2026-11-29 新增）----------------------
     * 一句话：**fclk 的绝对频率只能靠它量**。
     * 为什么需要：固件里的 SCOPE_FCLK_HZ 一直是常量 36,111,110（来自丢失项目的
     * 实测值），而"FCLK0 源 PLL ÷ 除数"反推并不唯一 —— 拿常量去除 312 再跟实测
     * fshw 比，比的其实是"常量对不对"，不是"PL 到底在按什么时钟跑"。
     * 这颗计数器是**自由运行**的 fclk 拍数：PS 读两次、用 Global Timer 卡时间，
     * fclk = Δcyc/Δt 就是实测值；再拿 Δcyc/ΔADC_CNT 就是**每个样本的真实拍数**
     * （设计意图 312，见 SPEC H1）。两者都是纯增量，读多少次都不改任何行为。
     * 复位只跟 rst 走（GCTL.RESET 不清它 —— 那清的是采集状态，不是时钟域计数器），
     * 32 位在 32.9 MHz 下 130 s 回绕，测量窗口远小于它。
     * 11-22 的 idx42 是 disp_commit（显示层，v1 整体裁掉了），故本版可安全征用。
     * ---------------------------------------------------------------------- */
    logic [31:0] cyc_cnt;
    always_ff @(posedge clk) begin
        if (rst) begin
            cyc_cnt <= 32'd0;
        end else begin
            cyc_cnt <= cyc_cnt + 32'd1;
        end
    end

    /* --------------------- v1 裁剪：被删外设的输出全部钉 0 ---------------------
     * 端口为了"与 11-22 逐位一致"而保留（板级顶层不用改），但 v1 不再驱动：
     *   I2C         h_scl_oe h_sda_oe a_scl_oe a_sda_oe      （开漏 oe，钉 0 = 不驱动总线）
     *   显示        col_wr col_col col_min col_max disp_commit
     *   文本层      text_we text_addr text_data
     *   扫描器      sweep_start sweep_abort sweep_play sweep_ptr sweep_settle sweep_avg
     * 若将来恢复某个功能，删掉对应的 assign 并把 case 加回来即可。
     * ---------------------------------------------------------------------- */
    assign h_scl_oe     = 1'b0;
    assign h_sda_oe     = 1'b0;
    assign a_scl_oe     = 1'b0;
    assign a_sda_oe     = 1'b0;

    assign col_wr       = 1'b0;
    assign col_col      = 10'd0;
    assign col_min      = 10'd0;
    assign col_max      = 10'd0;
    assign disp_commit  = 1'b0;

    assign text_we      = 1'b0;
    assign text_addr    = 6'd0;
    assign text_data    = 5'd0;

    assign sweep_start  = 1'b0;
    assign sweep_abort  = 1'b0;
    assign sweep_play   = 1'b0;
    assign sweep_ptr    = 8'd0;
    assign sweep_settle = 16'd0;
    assign sweep_avg    = 4'd0;

    /* 只被删掉的逻辑用过的输入：用一条恒 0 的与门"吃掉"，免综合报 unused
     * （与 board_top_ps_rec.sv 里 _unused_drp 的写法一致，且不进网表逻辑） */
    logic _unused_v1;
    assign _unused_v1 = &{1'b0,
                          h_sda_rd, a_sda_rd,
                          f_h, addr_h, id00_h, idf5_h, idf6_h, pd_h, h_busy,
                          f_a, addr_a, id00_a, idf5_a, idf6_a, pd_a, a_busy,
                          health, col_wr_bank,
                          meas_min, meas_max, meas_mean, meas_cnt,
                          sweep_busy, sweep_done, sweep_ndone, sweep_cur_code,
                          sweep_rd_avg, sweep_rd_ok};

    /* idx58 的 ADC 侧只有低 8 位（老版本 write 的是整个 16 位 adc_last，但
     * {8'b0, 8 位 DAC, 16 位 ADC} 共 32 位刚好塞满，11-22 里被静默截断）。
     * ★ 这里显式取低 8 位，并在文件外先算好 —— 避免把常量位选写进 always_comb
     *   （iverilog 对 always_* 里的常量位选只发 sorry、行为与其他仿真器不一致）。 */
    logic [7:0] adc_last_b;
    assign adc_last_b = adc_last[7:0];

    /* idx70 DEEP_ST 的 32 位打包值。★ 与 idx58 的 adc_last_b 同一个理由：
     * `{trig_ptr[15:0], depth[15:0]}` 这种**常量位选**不能写进 always_comb ——
     * iverilog 只发一句 `sorry: constant selects ... all bits will be included`
     * 然后按"全部位"算（这里恰好截断成同样的 32 位，行为对；但换个拼接顺序就会
     * 静默错位），本仓库的规矩是一律"先 assign、再进 case"。 */
    logic [31:0] deep_st_w;
    assign deep_st_w = {deep_trig_ptr[15:0], deep_depth[15:0]};

    /* ==================== ★ core_v13 T4：软核专用的第二读视图 ====================
     * 结构与 rv_zip / rv_bridge 的 `cpu_rd_*` 逐字同型（译码用 `cpu_rd_idx`
     * = board_top 的 ext_idx），但这里是本模块的**只读白名单**：
     *   64 SAMPLE_PERIOD  —— 软核可以按采样节拍自己定节奏（只读，改不了）
     *   65 DEEP_CTL 读视图 —— {done, armed, cfg_err}：等深存储冻结
     *   70 DEEP_ST       —— {trig_ptr[15:0], depth[15:0]}：诊断
     *   81 RTL_CAPS      —— 能力位图
     * 默认拒绝（返回 0），**不**回"邻居寄存器的值" —— 那正是 `rvz=badcmp`
     * 那一类静默错帧的成因。为什么不做成"全放开"：全放开等于把 rec_mmio 的整个
     * 读面交给一个有野指针的核（它能读到 idx22 DAC 配置、idx43/44 触发配置），
     * 将来任何一条"读值参与写决策"的改动都会变成"软核间接改了配置"。
     * ★ 写权限完全不在这里：CPU 写口只有 rv_bridge 那 5+1 条。
     * ========================================================================== */
    always_comb begin
        cpu_rd_data = 32'b0;
        case (cpu_rd_idx)
            7'd64: cpu_rd_data = {16'b0, period_r};
            7'd65: cpu_rd_data = {29'b0, deep_done, deep_armed, deep_cfg_err};
            7'd70: cpu_rd_data = deep_st_w;
            7'd81: cpu_rd_data = RTL_CAPS;
            default: cpu_rd_data = 32'b0;
        endcase
    end

    /* ------------------------------ 读数据选择 ------------------------------
     * ★ 本设计**没有读选通**（扩展口只有 ext_we），所以"读即弹"无法实现；
     *   所有 RO 寄存器都是纯窥视，弹出走 idx38 bit2。读未实现的 idx 恒 0。
     * ---------------------------------------------------------------------- */
    logic [31:0] rd_adc;
    always_comb begin
        rd_adc = 32'b0;
        case (idx)
            7'd35: rd_adc = {16'b0, adc_rd_data};
            /* v2 core_e1：idx22 AWG_CFG 的读回影子（表 B 标 RW）。
             * 位域与写侧**逐位对齐**：{duty[31:24], offset[23:16], amp[15:8],
             * div[7:4], 1'b0[3], en[2], shape[1:0]}。读回值 = 最后一次写进去的东西，
             * 上电 = 0x0000_0000（与表 B 的复位值一致）。 */
            7'd22: rd_adc = {awg_duty_r, awg_offset_r, awg_amp_r,
                             awg_div_r, 1'b0, awg_en_r, awg_shape_r};
            /* v2：idx38 的读回视图。v1 里 idx38 读恒 0（无读回）；契约 §3 要求
             * bit3 = blk 的**软件影子**（判据 #2 就判它），所以这里破例只给 bit3，
             * 其余位仍读 0 —— 按位取的固件看不出差别（v1 读到的 0 位还是 0）。 */
            7'd38: rd_adc = {28'b0, blk_r, 3'b0};
            7'd36: rd_adc = {29'b0, (adc_level != 11'd0), adc_ovf, adc_full};
            7'd37: rd_adc = {21'b0, adc_level};
            7'd40: rd_adc = adc_cnt;
            7'd41: rd_adc = {16'b0, adc_last};
            /* v3.0：XADC 配置写通道。23/24 回读影子（"写进去的就是读出来的"，
             * TB 的"写-读自洽"就判这两条）；25 的 bit2=busy bit1=done（粘滞）。 */
            7'd23: rd_adc = {25'b0, cfg_addr_r};
            7'd24: rd_adc = {16'b0, cfg_data_r};
            7'd25: rd_adc = {29'b0, cfg_busy_i, cfg_done_l, 1'b0};
            /* idx42 PL_CYCCNT：自由运行的 fclk 拍数（纯增量读，无副作用）。
             * 32 位在 32.9 MHz 下 130 s 回绕 —— 测量窗口别开到分钟级。 */
            7'd42: rd_adc = cyc_cnt;
            7'd45: rd_adc = {30'b0, trig_above, trig_fired};
            7'd46: rd_adc = trig_cnt;
            /* v1 采集引擎（2026-11-29）。CSV 上 47/48/49 标 readback=N，
             * 本版给读回是为了调试/自检；固件目前不读它们，行为不变。 */
            7'd47: rd_adc = {16'b0, 5'b0, pre_ok, pre_depth_r};  // bit10=PRE_OK
            7'd48: rd_adc = {23'b0, rate_div_r};
            7'd49: rd_adc = {21'b0, frame_ns_r};
            7'd50: rd_adc = {29'b0, gctl_wait_r, gctl_armed_r, gctl_run_r};
            /* ★ W3（2026-12-01）idx64 SAMPLE_PERIOD：读回 = 当前值（= 被钳过的
             * 影子，不是最后一次写进去的原始 wdata —— 写 0 读回 8，写 0xFFFF
             * 读回 4095）。固件据此知道自己真的拿到了多少拍。 */
            7'd64: rd_adc = {16'b0, period_r};
            /* ★ W4（2026-12-01）idx65..70 深存储。
             *   65 读：{done, armed, cfg_err} ⇒ bit2=done bit1=armed bit0=cfg_err
             *      （与规格里 `{done, armed, cfg_err}` 的拼接顺序逐位一致）；
             *      写侧 bit0=arm / bit1=force / bit2=abort，读写位序不同，别混。
             *   66/67/68 读回影子（"写什么读什么"）；69 读的是 **idx68 写操作
             *      锁存的那个字**（deep_mem 的读寄存器，1 拍延迟已于 idx68 那拍消掉）。
             *   70 诊断：{trig_ptr[15:0], depth[15:0]}。
             *      ★ 规格写的是 {trig_ptr[16:0], depth[16:0]} = 34 位 > 32 位寄存器，
             *        装不进 ⇒ 两个字段各取低 16 位对称打包（两个 bit16 都丢掉）。
             *        这是**诊断**字段，判据不依赖 bit16（满环 131072 点时 depth 的
             *        17 位本来就会回绕成 0，见 board/deep_mem.sv 文件头）。 */
            7'd65: rd_adc = {29'b0, deep_done, deep_armed, deep_cfg_err};
            7'd66: rd_adc = {15'b0, deep_pre_r};
            7'd67: rd_adc = {15'b0, deep_post_r};
            7'd68: rd_adc = {15'b0, deep_addr_r};
            7'd69: rd_adc = {16'b0, deep_rd_data};
            7'd70: rd_adc = deep_st_w;
            /* ★ W5A（2026-12-01）idx71 ETS_PHASE：读回 = 当前影子值（写什么读什么，
             * 全 32 位；`0xFFFF_FFFF` 也原样读回，不做任何符号/钳位加工）。 */
            7'd71: rd_adc = ets_phase_r;
            /* ★ J2（2026-12-02）idx72..78 BODE 扫频器。
             *   72 读回 = **整个配置字**（写什么读什么，含 settle 字段）；
             *   73/74/75/76 读回 = 原样影子（不钳位，见写口的说明）；
             *   77 ST：bit0 busy / bit1 done / bit2 cfg_err / bit3 pop_err /
             *      bit4 stall_err / [15:8] ndone / [23:16] cur（位序见 bode_eng 头）；
             *   78 读 = 表里当前地址那个点的 vpp（16 位，高 16 位 0）。 */
            7'd72: rd_adc = bode_cfg_r;
            7'd73: rd_adc = bode_f0_r;
            7'd74: rd_adc = bode_ratio_r;
            7'd75: rd_adc = {23'b0, bode_n_r};
            7'd76: rd_adc = {24'b0, bode_amp_r};
            7'd77: rd_adc = {8'b0, bode_cur, bode_ndone, 3'b0,
                             bode_stall_err, bode_pop_err, bode_cfg_err,
                             bode_done, bode_busy};
            7'd78: rd_adc = {16'b0, bode_vpp};
            /* ★ core_v13（2026-12-07）idx81 RTL_CAPS：**只读常量**（写无效，
             * 由本 case 之外的写口"没人译码"天然保证：写 idx81 落在 default 上）。
             * 位定义见文件头前面的 RTL_CAPS localparam。 */
            7'd81: rd_adc = RTL_CAPS;
            /* idx54 FRAME_ST（v1 新增只读状态，占"留号未用"的 54）：
             *   [31:16] frame_cnt   已完成帧数
             *   [15]    frame_lat   帧边界粘滞位（GCTL.RESET 清）
             *   [14:11] 0
             *   [10:0]  frame_pos   当前帧已收样本数（0..NS-1） */
            7'd54: rd_adc = {adc_frame_cnt, frame_lat_r, 4'b0, adc_frame_pos};
            7'd58: rd_adc = {8'b0, dac_byte_eff, adc_last_b};
            default: rd_adc = 32'b0;
        endcase
    end

    /* v1 新增：魔术 + 版本三件套（纯常量，没有任何副作用） */
    logic [31:0] rd_sys;
    always_comb begin
        rd_sys = 32'b0;
        case (idx)
            7'd52: rd_sys = V1_MAGIC;
            7'd53: rd_sys = V1_VER_WORD;
            default: rd_sys = 32'b0;
        endcase
    end

    assign rdata = rd_adc | rd_sys | rv_rdata;

endmodule

`default_nettype wire
