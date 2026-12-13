`timescale 1ns / 1ps
/* ★ R7（v1.0.0）：本文件加入 `` `default_nettype none ``（文件末尾有对应的
 *   `` `default_nettype wire ``）。理由：Vivado 在 default_nettype none 下会拒绝
 *   `input logic`（`[Synth 8-6735]`），而 iverilog 静默通过 —— 这个坑已经吃掉两颗
 *   位流（rv_zip / deep_mem，2026-12-01）。端口因此一律写 `input wire`；
 *   输出仍保留 `output logic`（那是寄存器输出，与 nettype 无关）。 */
`default_nettype none

/* =============================================================================
 * board/board_top_ps_rec.sv -- S5：把**记录仪的 MMIO** 挂到 Zynq PS 的 AXI 上
 * -----------------------------------------------------------------------------
 * 目的：让 A9（ARM）能通过 AXI 读记录仪的寄存器/FIFO —— 这是"ARM 排空 + CSV"的
 *       硬件前提。现有的 `board_top_ps` 只把 **DRAM** 挂出去，MMIO 还在 CPU 私有总线上，
 *       ARM 看不见（原因见 docs/记录仪_HDMI_方案.md §31）。
 *
 * 结构：
 *     PS7 M_AXI_GP0 ──┬─ axi_interconnect M00 ─> s_axil_*       ─> board_top(AXIL_EN=1) ─> DRAM
 *                     └─ axi_interconnect M01 ─> s_axil_mmio_*  ─> axil_slave ─> rec_mmio
 *
 * 两个关键取舍（都为了"先跑通、可验证"）：
 *   1. **CPU 不在 AXI 回路上**：记录仪的采集寄存器仍然只由 PS 写（rec_mmio 的 we
 *      永远是 PS 的），CPU 只能**读**（idx40/54）和往软核桥写"发布寄存器"；
 *      IROM 里放 RISC-V 程序（prog.hex，IROM_BOOT=0），v2.3 起它上电就跑
 *      （PS_HOLD_INIT=0），发布 magic/plseq/featver 并处理 FEATX 请求。
 *   2. **ADC 用真 XADC**（VAUX11 = AD11，J5-9/J5-10），不需要 DMA。
 *      ★ core_e2 起 **XADC 不在本模块里**（见文件末尾 core_e2 的说明）：它挪到了
 *      `fpga/scope_top.sv`，本模块只出数字的 DRP 边带（drp_daddr/den/dwe/di →
 *      drp_do/drdy）。原因：模拟输入不能过 fabric，否则综合会插 IBUF、模拟开关断开。
 *
 * 时钟/复位（**S5 的硬约束**）：fclk 与 periph_resetn 都来自 PS。
 *   必须先让 PS 把 FCLK0 打开、把 peripheral_aresetn 释放，ARM 才能访问 —— 否则
 *   从端不出响应。axil_slave 现在有 64 拍超时保护（回 SLVERR），不会再锁死 PS 互连。
 *
 * ★ 2026-11-29 采样率修正：`CLK_HZ/POLL_HZ` 现在按 **PS 实测 fclk = 36,111,000 Hz**
 *   来算，并且整数除法必须正好是 312：
 *       36_111_000 / 115_740 = 312（余 120，整数除法 = 312）
 *   ⇒ 采样节拍 = 312 拍 = SPEC H1 的 4(DCLK→ADCCLK) × 3(序列通道) × 26(conv/ADCCLK)，
 *     fs = 36_111_000/312 = 115,740.4 Sa/s ⇒ `STAT fshw=` 应为 115740。
 *   旧值 50_000_000/200_000 = 250 拍 ⇒ 真板上实际写 FIFO 是 ~144.4 kHz（fclk=36.111M），
 *   比 115.74 kHz 快 25%，这就是固件判 `fsbad=1` 的根因。
 *   ★ `board/board_top.sv` 的 CLK_HZ 默认值**不动**（仍是 50 MHz ——
 *     tb_board_top_uart / tb_console / tb_boot / tb_irq / tb_clint 都依赖它）；
 *     36.111 MHz 只从这里传下去，且**只影响采样器分频**，不影响 board_top 内部。
 *
 * ★★ W3（2026-12-01）：**采样节拍变成运行时寄存器**，`CLK_HZ/POLL_HZ` 降级成"默认值"。
 *   `rec_mmio` 新增 `idx64 SAMPLE_PERIOD`（0x100，RW，复位 312 = 0x138，钳 8..4095），
 *   经 `adc_period` 接到 `xadc_sampler.period`。同一颗位流两种模式：
 *       312（三通道，4×3×26）⇒ fs = fclk/312 ≈ 115.7 kSa/s —— 上电默认，与改前逐拍一致
 *       104（单通道，4×1×26）⇒ fs = fclk/104 ≈ 347.2 kSa/s —— 3 倍，零时序风险
 *   `CLK_HZ/POLL_HZ` 两个参数**保留**但只用来算"period 端口悬空时的默认值"
 *   （PERIOD_DEF，312），不再参与正常运行；老 TB 不接 period 时逐拍不变。
 *   ★ 顺带把 MMIO 索引从 6 位扩到 7 位（0..127）：`m_addr[8:2]`，0..63 逐位不变。
 *
 * ★★ 2026-11-29 v2（RTL-A + RTL-B 的前半）：DAC 通路复原 + 波形发生器 + 块门控。
 *   三件事，一个位流：
 *   1) **DAC 真的接出去了**（v1 这里是 `.dac_wr()`/`.dac_data()` 悬空、`.dac_byte_eff(8'hFF)`）：
 *        idx34（软件 DAC）与 awg_dds（硬件波形）经 §3c 的二选一 mux 进 dac0832，
 *        13 根引脚（8 数据 + 5 控制）出现在本模块端口上，由 `fpga/dac_pins.xdc` 约束。
 *        ⇒ **H6 作废**：`idx58` 的 `dac_byte_eff` 现在是**真的**送到 DAC 的那个字节
 *        （mux 输出），`PLCHK pair=` 从此可以当 DAC 观测口用（以前恒 0xFF）。
 *   2) **awg_dds**（idx22 AWG_CFG / idx51 REC_DDS）：DDS 按采样节拍出正弦/三角/方波/锯齿。
 *        优先级：`AWG_CFG.en` **赢过** idx34；`REC_DDS != 0` 也表示 DDS 拥有 DAC（H4）。
 *   3) **块门控**（idx38.bit3 → xadc_sampler.blk）：`PROD 2` 时只填一块 frame_ns 就停写，
 *        `ovf` 保持 0。采样器里 `BLK_EN=1` 打开；BLK_EN=0 的老 TB 行为不变。
 *   ★ 复位顺序没变：`rst = ~periph_resetn`，DAC0832 复位到 8'h00（0 V，见 dac0832.sv）。
 *
 * ★★ 2026-11-29 core_e1（真板 core_d1 暴露的最严重一条）：**模拟前端接回来了**。
 *   core_d1 真板上 DAC/AWG 的寄存器面全对（`pair=0x4D`、AWG 接管都成立），但
 *   `MEAS min=2553 max=2570` = **41.8 °C 的片内温度**，一个样本都不是 AD11 ——
 *   因为 2026-11-19「方案 A」为了"不改端口"做了三件事，之后没还原：
 *     ① 采样器的 `.ch0/.ch1/.ch1_en` 硬钉 0x00/0x00/0 ⇒ rec_mmio 的 idx39 形同虚设；
 *     ② XADC `.INIT_48(16'h0100)` = 序列器只开片内温度；
 *     ③ `.VAUXP/.VAUXN` 全钉 0、顶层没有任何模拟端口。
 *   core_e1 只接回 **AD11 一路**（A18/A19 = VAUXP11/N11 = J5-9/J5-10）：
 *     ① `.ch0(adc_ch0) .ch1(adc_ch1) .ch1_en(adc_ch1_en)`（复位即 0x1B = AD11）；
 *     ② `.INIT_48(16'h011B)`（bit8 使能 + 通道 0x1B），INIT_41/42 一位没动；
 *     ③ 新端口 `adc_p11/adc_n11` + `vauxp_bus/vauxn_bus`，其余 15 对仍钉 0。
 *   ⇒ `CH 0/1/2`、`idx39` 从此真的生效；判据 #11/#12/#13/#14/#15/#21 全部吊在这上面。
 *
 * ★★ J2（2026-12-02）：**BODE 自主扫频器的硬件半边**（`board/bode_eng.sv`）。
 *   一句话：ARM 写一次描述字（f0 / 等比 Q16 / 点数 / 幅度）+ arm 就返回，PL 在
 *   后台按等比序列逐点改 AWG → 等 settle → 弹 1024 个样本算 min/max（vpp）→ 存表。
 *   **软核不参与**（6 位 MMIO 索引到不了 idx72..78，见 docs/决策_J2_BODE.md §7.2）。
 *   本文件只改三处（都不动既有契约）：
 *     ① idx72..78 的边带接进 rec_mmio（§3 的 u_rec 端口列表）；
 *     ② FIFO 弹出通路合并：`adc_rd_en_total = adc_rd_en | adc_rd_en_bode`，
 *        采样器的 `rd_en` 与 rv_zip 的 tap 抽头都改用它（**多一个主、不另开路径**）；
 *     ③ tuning/amp 的 2:1 mux，并且**先打一拍**再给 awg_dds（§3e）——
 *        `u_awg` 是全设计最差 setup 路径，mux 打进组合链会直接压穿 WNS。
 *   互斥：bode_eng 忙时如果固件那一路弹了 FIFO（`CAP`/`MEAS` 的 fifo_drain），
 *   bode_eng **立刻收工**并置 ST.pop_err，绝不产出一张静默少样本的表（§3e ②）。
 *   顶层端口、BD、XDC **一个都没动**（全部端口在模块内部）。
 * ============================================================================= */
module board_top_ps_rec #(
    /* ★ v1.12.0（T3 第二步）：IROM 从 8192 再收到 **2048**。
     *   v1.11.0 先把 16384 收到 8192，当时不能继续收是因为**产品固件仍会投 RVZ 任务**：
     *   软核的 W7 压缩程序把块残差暂存区定在 IROM 窗口 word 4096..4127
     *   （`sim/gen_rv_zip.py` 的 STAGING_WORD=4096），IROM<4128 时 `sync_mem_dp` 的
     *   地址位会回卷（`addr[12:2]`），4096 落到 word 0 ⇒ 静默改写 dispatcher 代码。
     *   v1.12.0 起 `build_fw.ps1` 对**所有设备构建**都定义 `SCOPE_RVZIP_EN=0`
     *   （板上路径本来就不需要 RVZ），运行时不再有任何 IROM 数据窗口写入 ⇒ 2048 安全。
     *   镜像本身只用 1280 字（代码 0..206 + CRC 表 1024..1279），2048 装得下。
     *   DRAM 维持 8192（软核三支程序不访问 DRAM，只剩栈）。
     *   只改默认参数，一行逻辑都没动；TB 里显式传参的尺寸不受影响
     *   （board/board_top.sv 自己的默认值保持 16384/32768，仿真台子照旧）。 */
    parameter IROM_WORDS = 2048,
    parameter DRAM_WORDS = 8192,
    /* ★ v1.7.0：IROM 固化的镜像从 `prog.hex`（145 字 stub）换成 `prog_dispatch.hex`
     *   （1280 字常驻分派器，= `RVLOAD dispatch` 灌进去的那份，逐字相同）。
     *   效果：**上电就开始跑分派器**，软核启动不再依赖 PS/ARM 灌镜像；
     *   `RVLOAD dispatch` 因此变成"带版本校验的冗余动作"（保留无害、判据仍在），
     *   `RVLOAD deep` 照旧可用（IROM 的 B 口在 cpu_hold 期间仍归 PS 写窗口）。
     *   生成器：`sim/gen_rv_dispatch.py`（产出 `sim/prog_dispatch.hex`）；
     *   构建脚本 `fpga/build_min.tcl` 把它拷进工程源目录。 */
    parameter IROM_INIT  = "prog_dispatch.hex",
    parameter IROM_BOOT  = 0,
    parameter int CLK_HZ  = 36_111_000,   // = PS FCLK_CLK0 实测值（JTAG 启动档）
    parameter int POLL_HZ = 115_740       // = CLK_HZ/312（整数除法正好 312；W3 起只算默认值）
) (
    input  wire         fclk,             // PS FCLK_CLK0（XDC 按 36.36 MHz 约束；实测 36.111 MHz）
    input  wire         periph_resetn,    // PS peripheral_aresetn

    input  wire         uart_rx,
    output logic        uart_tx,
    output logic [6:0]  led,
    output logic        irq_ps,

    // ---------------- v2：DAC0832 的 13 根引脚（bank 35，见 fpga/dac_pins.xdc） ----------------
    // 数据总线顺序 = 手册 §17 的 D7..D0（不是顺序排的，引脚表在 dac_pins.xdc 里逐根列出）
    output logic [7:0]  dac_d,
    output logic        dac_cs_n,        // CS#   （低有效）
    output logic        dac_wr1_n,       // WR1#  （低有效）
    output logic        dac_wr2_n,       // WR2#  （低有效）
    output logic        dac_xfer_n,      // XFER# （低有效）
    output logic        dac_ile,         // BYTE2/ILE（高有效：1 = 输入锁存器透明）

    // ------------- v2 core_e2：XADC 已搬到板外（fpga/scope_top.sv） -------------
    // 为什么搬：模拟输入**不能过 fabric**。只要 XADC 在 BD 里，VAUXP/VN 就必须穿过
    //   IP 边界，综合会给顶层端口插 IBUF（core_e1 实测：VAUXP[11] 被 adc_p11_IBUF
    //   的数字输出驱动 ⇒ 模拟开关没接上、MEAS 恒 0）；而把 IBUF 关掉（IO_BUFFER_TYPE
    //   NONE）opt_design 又报 `DRC RPBF-1 IO port is missing a buffer`。
    //   ⇒ 唯一架构上正确的做法：XADC 放在**真正的顶层**（fpga/scope_top.sv），
    //   VAUXP/VN 由顶层端口**直连**。本模块只留**数字**的 DRP 边带：
    //     drp_daddr/drp_den/drp_dwe/drp_di  = 采样器 → XADC（本模块的输出）
    //     drp_do/drp_drdy                   = XADC → 采样器（本模块的输入）
    //   6 根线在 build_min.tcl §5.6c 里导出成 BD 端口，由 scope_top 与 XADC 对接。
    output logic [6:0]  drp_daddr,
    output logic        drp_den,
    output logic        drp_dwe,
    output logic [15:0] drp_di,
    input  wire  [15:0] drp_do,
    input  wire         drp_drdy,

    // ---------------- AXI4-Lite 从口 0：DRAM（接 board_top 的存储口） ----------------
    input  wire  [31:0] s_axil_awaddr,
    input  wire  [2:0]  s_axil_awprot,
    input  wire         s_axil_awvalid,
    output logic        s_axil_awready,
    input  wire  [31:0] s_axil_wdata,
    input  wire  [3:0]  s_axil_wstrb,
    input  wire         s_axil_wvalid,
    output logic        s_axil_wready,
    output logic [1:0]  s_axil_bresp,
    output logic        s_axil_bvalid,
    input  wire         s_axil_bready,
    input  wire  [31:0] s_axil_araddr,
    input  wire  [2:0]  s_axil_arprot,
    input  wire         s_axil_arvalid,
    output logic        s_axil_arready,
    output logic [31:0] s_axil_rdata,
    output logic [1:0]  s_axil_rresp,
    output logic        s_axil_rvalid,
    input  wire         s_axil_rready,

    // ---------------- AXI4-Lite 从口 1：记录仪 MMIO（rec_mmio 的寄存器） ----------------
    input  wire  [31:0] s_axil_mmio_awaddr,
    input  wire  [2:0]  s_axil_mmio_awprot,
    input  wire         s_axil_mmio_awvalid,
    output logic        s_axil_mmio_awready,
    input  wire  [31:0] s_axil_mmio_wdata,
    input  wire  [3:0]  s_axil_mmio_wstrb,
    input  wire         s_axil_mmio_wvalid,
    output logic        s_axil_mmio_wready,
    output logic [1:0]  s_axil_mmio_bresp,
    output logic        s_axil_mmio_bvalid,
    input  wire         s_axil_mmio_bready,
    input  wire  [31:0] s_axil_mmio_araddr,
    input  wire  [2:0]  s_axil_mmio_arprot,
    input  wire         s_axil_mmio_arvalid,
    output logic        s_axil_mmio_arready,
    output logic [31:0] s_axil_mmio_rdata,
    output logic [1:0]  s_axil_mmio_rresp,
    output logic        s_axil_mmio_rvalid,
    input  wire         s_axil_mmio_rready
);

    /* ★ W3（2026-12-01）：7 位 ⇒ PS 侧寄存器号 0..127（字节偏移 0x000..0x1FC）。
     *   取 m_addr[8:2]（原来是 [7:2]）；0..63 的偏移/语义/时序逐位不变，
     *   idx64 起是"第二页"（第一个号 = SAMPLE_PERIOD / 0x100）。 */
    localparam int unsigned MMIO_IDX_W = 7;   // 只用低 7 位当寄存器索引（m_addr[8:2]）

    logic rst;
    assign rst = ~periph_resetn;

    /* ================= 1. SoC 本体（CPU + IROM/DRAM + DRAM 的 AXI 从口） ================= */
    logic        ext_we;
    logic [6:0]  ext_idx;
    logic [31:0] ext_wdata;
    logic [31:0] ext_rdata;

    /* ★ J1（2026-12-02）：深存储只读窗口 idx16..20 的两路读数据（rv_deep，§3d）。
     *   rv_deep_rd_data     = PS 视图（走 `mmio_idx` 两主 mux，与 rv_bridge/
     *                         rv_zip 的读数据一起 OR 进 rec_mmio 的 rv_rdata）
     *   rv_deep_cpu_rd_data = 软核视图（idx 恒为 ext_idx，下面 §2 直接覆盖
     *                         ext_rdata ⇒ 不被 PS 事务抢读，理由见 §2 注释）
     *   声明放在这里是因为 §2 的 ext_rdata 赋值比 §3d 的例化更早。 */
    logic [31:0] rv_deep_rd_data;
    logic [31:0] rv_deep_cpu_rd_data;

    /* ---- v2.3 Tier2：软核桥的边带（IROM 窗口 + 发布寄存器读回） ---- */
    logic        rv_cpu_hold;
    logic        rv_irom_we;
    logic [31:0] rv_irom_addr;
    logic [31:0] rv_irom_wdata;
    logic        rv_irom_rd;
    logic [31:0] rv_irom_rdata;
    logic [31:0] rv_rd_data;
    /* ★ core_v13（2026-12-07）：rv_bridge 的**软核第二读视图**（idx79/80 邮箱）。
     * 与 rv_deep_cpu_rd_data / rv_zip_cpu_rd_data 同一套路：译码用 ext_idx，
     * 不被 PS 事务抢读（理由见 board/rv_bridge.sv 端口注释）。 */
    logic [31:0] rv_cpu_rd_data;
    /* ★ core_v13（2026-12-07 T4）：rec_mmio 的软核只读白名单视图（idx≥64 的一小撮：
     * idx64/65/70/81）。与 rv_bridge 的 cpu_rd_data 按位或 —— 两边表不重叠，
     * 都不在表里的 idx≥64 恒 0（**默认拒绝**，不回邻居的值）。 */
    logic [31:0] rec_cpu_rd_data;

    board_top #(
        .IROM_WORDS (IROM_WORDS),
        .DRAM_WORDS (DRAM_WORDS),
        .IROM_INIT  (IROM_INIT),
        .IROM_BOOT  (IROM_BOOT),
        .AXIL_EN    (0),        // ★ 2026-12-11（B 档）：关掉 DRAM 的 AXI 从口。
                                //   ARM 侧从不访问 0x4000_0000（产品固件 MMIO 基址是
                                //   0x4001_0000），BD 的 SEG_DRAM 已同时摘掉。
        .EXT_MMIO   (1),        // ★ v2.3：软核要读 idx40/54、写 idx55/56/57/59/21
        .PS_HOLD_INIT (1'b0)    // ★ v2.3：IROM 里的软核程序上电就跑（#20 靠它）
    ) u_top (
        .sys_clk   (fclk),
        .btn_rst_n (periph_resetn),
        .uart_rx   (uart_rx),
        .uart_tx   (uart_tx),
        .led       (led),
        .irq_ps    (irq_ps),

        .axil_aclk    (fclk),
        .axil_aresetn (periph_resetn),
        .s_axil_awaddr (s_axil_awaddr), .s_axil_awprot (s_axil_awprot),
        .s_axil_awvalid(s_axil_awvalid),.s_axil_awready(s_axil_awready),
        .s_axil_wdata  (s_axil_wdata),  .s_axil_wstrb (s_axil_wstrb),
        .s_axil_wvalid (s_axil_wvalid), .s_axil_wready(s_axil_wready),
        .s_axil_bresp  (s_axil_bresp),  .s_axil_bvalid(s_axil_bvalid),
        .s_axil_bready (s_axil_bready),
        .s_axil_araddr (s_axil_araddr), .s_axil_arprot (s_axil_arprot),
        .s_axil_arvalid(s_axil_arvalid),.s_axil_arready(s_axil_arready),
        .s_axil_rdata  (s_axil_rdata),  .s_axil_rresp (s_axil_rresp),
        .s_axil_rvalid (s_axil_rvalid), .s_axil_rready(s_axil_rready),

        /* ---- v2.3 Tier2：软核桥的 IROM 写窗口（见 §4） ---- */
        .cpu_hold        (rv_cpu_hold),
        .irom_win_we     (rv_irom_we),
        .irom_win_addr   (rv_irom_addr),
        .irom_win_wdata  (rv_irom_wdata),
        .irom_win_rd     (rv_irom_rd),
        .irom_win_rdata  (rv_irom_rdata),

        .ext_we    (ext_we),
        .ext_idx   (ext_idx),
        .ext_wdata (ext_wdata),
        .ext_rdata (ext_rdata)
    );

    /* ================= 2. AXI-Lite → rec_mmio 的桥 ================= */
    logic [31:0] m_addr, m_wdata, m_rdata;
    logic        m_req, m_we, m_gnt, m_rvalid;
    logic [3:0]  m_wstrb;
    logic [31:0] mmio_rdata_comb;      // rec_mmio 的组合读数据

    axil_slave #(.GNT_TMO(64)) u_mmio_bridge (
        .aclk (fclk), .aresetn (periph_resetn),
        .s_axil_awaddr (s_axil_mmio_awaddr), .s_axil_awprot (s_axil_mmio_awprot),
        .s_axil_awvalid(s_axil_mmio_awvalid),.s_axil_awready(s_axil_mmio_awready),
        .s_axil_wdata  (s_axil_mmio_wdata),  .s_axil_wstrb (s_axil_mmio_wstrb),
        .s_axil_wvalid (s_axil_mmio_wvalid), .s_axil_wready(s_axil_mmio_wready),
        .s_axil_bresp  (s_axil_mmio_bresp),  .s_axil_bvalid(s_axil_mmio_bvalid),
        .s_axil_bready (s_axil_mmio_bready),
        .s_axil_araddr (s_axil_mmio_araddr), .s_axil_arprot (s_axil_mmio_arprot),
        .s_axil_arvalid(s_axil_mmio_arvalid),.s_axil_arready(s_axil_mmio_arready),
        .s_axil_rdata  (s_axil_mmio_rdata),  .s_axil_rresp (s_axil_mmio_rresp),
        .s_axil_rvalid (s_axil_mmio_rvalid), .s_axil_rready(s_axil_mmio_rready),
        .m_addr (m_addr), .m_req (m_req), .m_we (m_we),
        .m_wdata (m_wdata), .m_wstrb (m_wstrb),
        .m_gnt (m_gnt), .m_rvalid (m_rvalid), .m_rdata (m_rdata)
    );

    /* ---- 简单总线从端：rec_mmio（当拍收，读打一拍） ---- */
    logic        mmio_rvalid_q;
    logic [31:0] mmio_rdata_q;
    logic [6:0]  mmio_idx;             // W3：6 → 7 位（PS 侧 addr[8:2]）

    /* ★ v2.3 Tier2：idx 的**读**视图是"PS 优先"的两主 mux。
     *   PS 在发事务的那一拍优先（它当拍要把 mmio_rdata_comb 采进 mmio_rdata_q），
     *   其余时间 CPU 的读地址直通 rec_mmio —— 软核程序就靠这条路读 idx40/idx54。
     *   写没有这个问题：rec_mmio 的写口仍旧只有 PS（下面 .we 就是 m_req&m_we），
     *   CPU 的写只去 rv_bridge 的发布口，碰不到采集配置。 */
    /* ★ W3（2026-12-01）：索引 6 → 7 位 ⇒ 取 `m_addr[8:2]`（原来是 `[7:2]`）。
     *   AXI 地址是字节地址，所以 idx = addr >> 2；bit2..8 = 7 位 = 0..127。
     *   0..63 的事务拿到与改前**完全相同**的 idx（高位为 0），逐位不变。 */
    assign mmio_idx = m_req ? m_addr[8:2] : ext_idx;
    assign m_gnt    = m_req;                 // rec_mmio 当拍就能收

    always_ff @(posedge fclk) begin
        if (rst) begin
            mmio_rvalid_q <= 1'b0;
            mmio_rdata_q  <= 32'h0;
        end else begin
            mmio_rvalid_q <= m_req & ~m_we;
            if (m_req & ~m_we) mmio_rdata_q <= mmio_rdata_comb;
        end
    end
    assign m_rvalid = mmio_rvalid_q;
    assign m_rdata  = mmio_rdata_q;

    /* CPU 的 MMIO 读值 = rec_mmio 的组合读 mux（含 rv_bridge 的软核寄存器）。
     * EXT_MMIO=1 时 board_top 的读 mux 在 idx>=16 就取这根线。 */
    /* ★ W7（2026-12-01）：idx26..33 是**软核的数据通路**，它也走这条
     * `mmio_idx` 两主 mux，而那个 mux 的优先级是"PS 优先"⇒ PS 发事务的那一拍
     * 软核读到的 idx 会被抢走（最坏读成 idx37 = FIFO level，奇数时 bit0=1 bit1=0，
     * 与"有一帧等我压"同形）。所以软核侧这 8 个号**用 rv_zip 自己的第二份译码**
     * 覆盖掉，PS 侧照旧走 mmio_rdata_comb（下面 §2c 的 cpu_rd_data）。
     * 其它 idx（0..25 / 34..63）仍然是"PS 优先"，与既有行为逐位一致。
     *
     * ★★ J1（2026-12-02）：idx16..20（深存储只读窗口，rv_deep）走**同一套路**。
     *   它们同样是软核的数据通路，而 idx16..20 以前是空号、现在由 rv_deep 译码：
     *   若让软核读 idx17（样本数据）时撞上 PS 事务，mmio_idx 会把 idx 抢成 PS
     *   的号，软核拿到的是别的寄存器 ⇒ 包络错 1 桶而帧长/CRC 全自洽（这台机器
     *   上 W7 的 `rvz=badcmp` 就是这么来的）。所以也用 ext_idx 第二份译码。
     *   ↑ 两个区间都不重叠：16..20 / 26..33，先判 16..20 只是行文顺序，无优先级
     *   含义（区间互斥）。 */
    assign ext_rdata = ((ext_idx >= 7'd16) && (ext_idx <= 7'd20))
                       ? rv_deep_cpu_rd_data
                       : ((ext_idx >= 7'd26) && (ext_idx <= 7'd33))
                         ? rv_zip_cpu_rd_data
                         /* ★ core_v13（2026-12-07）：idx≥64 走**软核第二视图**：
                          * rv_bridge 的白名单（79 RV_TASK / 80 RV_ACK）与 rec_mmio
                          * 的白名单（64/65/70/81）按位或。两边都不在表里 ⇒ 恒 0。
                          * 走 mmio_rdata_comb 的话，PS 一发事务就把 idx 抢走 ⇒
                          * 软核偶发认错任务 / 读到邻居寄存器，而结果看起来完全正常。
                          * ★ 默认拒绝是刻意的：**不许**回"邻居寄存器的值"（那正是
                          * rvz=badcmp 那一类静默错帧的成因）。要加号就加进两张表之一。 */
                         : (ext_idx >= 7'd64)
                           ? (rv_cpu_rd_data | rec_cpu_rd_data)
                           : mmio_rdata_comb;

    /* ================= 2b. v2.3 Tier2：软核桥（IROM 写窗口 + 发布寄存器）================= */
    rv_bridge u_rv (
        .clk        (fclk),
        .rst        (rst),
        .rd_idx     (mmio_idx),
        .rd_data    (rv_rd_data),
        /* ★ core_v13（2026-12-07）：软核第二读视图（RV_TASK/RV_ACK）。 */
        .cpu_rd_idx  (ext_idx),
        .cpu_rd_data (rv_cpu_rd_data),
        .ps_we      (m_req & m_we),
        .ps_idx     (m_addr[8:2]),
        .ps_wdata   (m_wdata),
        .cpu_we     (ext_we),
        .cpu_idx    (ext_idx),
        .cpu_wdata  (ext_wdata),
        .irom_we    (rv_irom_we),
        .irom_addr  (rv_irom_addr),
        .irom_wdata (rv_irom_wdata),
        .irom_rd    (rv_irom_rd),
        .irom_rdata (rv_irom_rdata),
        .cpu_hold   (rv_cpu_hold)
    );

    /* ================= 3. 记录仪 MMIO + 采样（真 XADC） ================= */
    logic [15:0] adc_rd_data, adc_last;
    logic [10:0] adc_level;
    logic        adc_full, adc_ovf;
    logic [31:0] adc_cnt;
    logic        adc_en, adc_clr_ovf, adc_rd_en;
    logic [6:0]  adc_ch0, adc_ch1;
    logic        adc_ch1_en;

    /* v1 采集引擎边带：rec_mmio（idx47..50 的寄存器面）↔ xadc_sampler */
    logic        adc_run, adc_acq_reset;
    logic [8:0]  adc_rate_div;
    logic [10:0] adc_frame_ns;
    /* ★ W3（2026-12-01）：idx64 SAMPLE_PERIOD → xadc_sampler.period。
     * 只在这一根线上跑："每个采样节拍多少拍"（复位 312 = 0x138，RW，钳 8..4095）。
     * 312 ⇒ fclk/312 ≈ 115.7 kSa/s（三通道）· 104 ⇒ fclk/104 ≈ 347.2 kSa/s（单通道）。 */
    logic [15:0] adc_period;
    logic        adc_blk;             // v2：idx38.bit3 块门控 → 采样器
    logic        adc_frame_stb;
    logic [15:0] adc_frame_cnt;
    logic [10:0] adc_frame_pos;

    /* ★ W4（2026-12-01）：深存储边带
     *   写侧抽头 ← xadc_sampler 的 deep_wr / deep_wdata（★ core_v21 起换成专用线）
     *   控制/回读 ↔ rec_mmio 的 idx65..70
     *   触发        ← trigger_unit 的 fired（粘滞位；上升沿由 deep_mem 自己取）
     *                 | rec_mmio 的 idx65.bit1（软件强制，单拍脉冲） */
    logic        adc_fifo_wr;
    logic [15:0] adc_fifo_wdata;
    /* ★★ core_v21（2026-12-14）：深存储**专用**写使能/数据（DEEP_FEED）。
     * 为什么另开两根而不继续用 adc_fifo_wr：那一根 = `do_wr`，含 FIFO `!full` 与
     * 块门控 `blk_ok` ⇒ FIFO 满 / 块收满时深存储被迫一起停（老 §12.4 的代价）。
     * 新的 `deep_wr` 不含这两项，判决式与数据来源见 board/xadc_sampler.sv 文件头
     * 「core_v21 深存储写使能解耦」；FIFO 那一路（含 W7 的弹出 tap）一个字没动。 */
    logic        adc_deep_wr;
    logic [15:0] adc_deep_wdata;
    logic        deep_arm, deep_force, deep_abort;
    /* ★ core_v13（2026-12-07）：idx65.bit3 = 预触发放行电平（rec_mmio → 采样器）。
     * 一根线直连，中间没有任何加工：写寄存器 = 下一拍写闸门就放行（或关掉）。 */
    logic        deep_trigopen;
    logic [16:0] deep_pre, deep_post, deep_rd_addr;
    logic        deep_rd_en;
    logic [15:0] deep_rd_data;
    logic        deep_done, deep_armed, deep_cfg_err;
    logic [16:0] deep_trig_ptr, deep_depth;
    wire         deep_trig;           // = trig_fired | deep_force（在 §3d 里 assign）
    /* ★ J1（2026-12-02）：深存储读口的**软核**那一主（rv_deep 输出，§3d 两主 mux）。
     *   PS 那一主是 rec_mmio 的 deep_rd_en/deep_rd_addr（idx68），下面 mux 里
     *   改叫 _ps，避免"两根线都叫 deep_rd_*"看不出谁是主。 */
    logic        deep_rd_en_cpu;
    logic [16:0] deep_rd_addr_cpu;

    /* ★ J2（2026-12-02）：BODE 扫频器（board/bode_eng.sv）的边带
     *   —— 描述字/状态 ↔ rec_mmio（idx72..78），FIFO 弹出 ↔ xadc_sampler，
     *   tuning/amp ↔ awg_dds（经 §3e 的 2:1 mux + **打一拍**）。
     *   声明放在这里是因为 rec_mmio 的例化（下面）比 §3e 更早。 */
    logic        bode_arm, bode_abort;
    logic [31:0] bode_f0, bode_ratio_q16;
    logic [ 8:0] bode_n;
    logic [ 7:0] bode_amp;
    logic [15:0] bode_settle_us;
    logic [ 7:0] bode_tbl_addr;
    logic        bode_tbl_wr;
    logic [15:0] bode_vpp;
    logic        bode_busy, bode_done, bode_cfg_err, bode_pop_err, bode_stall_err;
    logic [ 7:0] bode_ndone, bode_cur;
    logic [31:0] bode_tuning;         // bode_eng 的当前点频率字
    logic [ 7:0] bode_tune_amp;       // bode_eng 的幅度（idx76 的影子）
    logic        bode_owns;           // 1 = bode_eng 在驱动 tuning/amp
    logic        adc_rd_en_bode;      // bode_eng 的弹出单拍
    logic        adc_rd_en_total;     // = PS 弹出 | bode 弹出 → 采样器 rd_en

    /* v3.0 配置写通道边带：rec_mmio（idx23/24/25）↔ xadc_sampler（DRP 低优先级写）
     * 为什么要在板级连这一对：XADC 的序列器只能在运行时用 DRP 改，
     * 而 DRP 总线是采样器独占的 ⇒ 写请求必须交进采样器，由它在空闲拍插入。 */
    logic [ 6:0] adc_cfg_addr;
    logic [15:0] adc_cfg_data;
    logic        adc_cfg_go;
    logic        adc_cfg_done;
    logic        adc_cfg_busy;

    /* ================= 2c. W7（2026-12-01）：软核压缩的硬件半边 =================
     * `board/rv_zip.sv`：tap 2048×16 双缓冲（写 = 采样器 FIFO 写侧，读 = 软核）
     * + 结果区 1024×32（写 = 软核 push，读 = PS）+ idx26..33 的寄存器面。
     *
     * 读口与 u_rv 同源（`mmio_idx` = PS 优先的两主 mux）；PS 写口用 `m_req & m_we`
     * + `m_addr[8:2]` + `m_wdata`（与 u_rv 逐根一致）；软核写口用 EXT_MMIO 的
     * `ext_we/ext_idx/ext_wdata`。
     *
     * ★ idx 不重叠：rv_bridge 认 21/55..63，rv_zip 只认 26..33。rec_mmio 的读数据
     *   是纯 OR（`rdata = rd_adc | rd_sys | rv_rdata`，rec_mmio.sv:688），所以两路
     *   或起来直接送 `.rv_rdata` 就是对的，不需要给 rec_mmio 加端口。
     * ★ ext_we 只在 `bus_mmio_idx >= 16` 时有效（board_top 的 EXT_MMIO 译码），
     *   所以软核永远碰不到 0..15 的采集控制寄存器。 */
    logic [31:0] rv_zip_rd_data;
    logic [31:0] rv_zip_cpu_rd_data;
    logic [31:0] rv_all_rdata;
    /* ★ W7 tap 抽在**弹出**上（不是 FIFO 写入）：`pop_en` 必须与采样器内部的
     *   `do_rd = rd_en && (cnt != 0)` 逐拍同义，所以由顶层这三根现成信号合成；
     *   数据就是被弹出的那个队头样本。抓 pop 才按构造对齐 ARM 的那一帧
     *   （fifo_drain 是边到边弹，FIFO 永远不满，见 board/rv_zip.sv 端口注释）。
     * ★ J2（2026-12-02）：弹出通路现在有**两个主**（PS 的 idx38.bit2 与 bode_eng，
     *   见 §3e）⇒ tap 抽的是**合并后**的总弹出（谁弹的都算一次）。 */
    logic        adc_pop;
    assign adc_rd_en_total = adc_rd_en | adc_rd_en_bode;
    assign adc_pop = adc_rd_en_total && (adc_level != 11'd0);
    /* ★ J1：rv_deep（idx16..20 深存储只读窗口）的 PS 读视图也并进来 —— rec_mmio
     *   的读数据是纯 OR（`rdata = rd_adc | rd_sys | rv_rdata`，rec_mmio.sv:871），
     *   三路互不重叠（rv_bridge 认 21/55..63，rv_zip 认 26..33，rv_deep 认
     *   16..20），所以直接 OR 就是对的，不需要给 rec_mmio 加端口。 */
    assign rv_all_rdata = rv_rd_data | rv_zip_rd_data | rv_deep_rd_data;

    rv_zip u_zip (
        .clk        (fclk),
        .rst        (rst),
        .rd_idx     (mmio_idx),
        .rd_data    (rv_zip_rd_data),
        /* 软核专用读视图：idx 恒为 ext_idx（不被 PS 事务抢读） */
        .cpu_rd_idx  (ext_idx),
        .cpu_rd_data (rv_zip_cpu_rd_data),
        .ps_we      (m_req & m_we),
        .ps_idx     (m_addr[8:2]),
        .ps_wdata   (m_wdata),
        .cpu_we     (ext_we),
        .cpu_idx    (ext_idx),
        .cpu_wdata  (ext_wdata),
        /* tap 的写侧 = FIFO 的**弹出**（顶层合成，不改采样器端口） */
        .pop_en     (adc_pop),
        .pop_data   (adc_rd_data),
        .acq_reset  (adc_acq_reset),
        .sample_cnt (adc_cnt)
    );

    /* ================= 3a. v2：AWG / DAC 的二选一（H4 的落点） =================
     * 两个来源：
     *   · dac_sw_*  ← rec_mmio 的 idx34（软件 DAC，v1 的 `DAC n`）
     *   · awg_*     ← awg_dds（idx22 AWG_CFG / idx51 REC_DDS）
     * 选源规则（与 awg_dds.sv 文件头逐字一致）：
     *   dac_src_awg = awg_en | (dds_tuning != 0)
     *   ⇒ `AWG_CFG.en=1` **赢过** idx34；`REC_DDS != 0` 也让 DDS 拥有 DAC（H4）。
     *   要交还软件 DAC：写 idx22 的 en=0 **且** 写 idx51=0。
     * ★ J2（2026-12-02）：第二项现在比的是 **`awg_tuning_q`**（tuning 经过 §3e 的
     *   mux + 打拍之后的那个寄存器值），不再是 `dds_tuning` 本身 —— 因为 BODE
     *   扫频期间 DDS 看到的是 bode_eng 的频率字，而固件可能压根没写过 idx51。
     *   判据必须与 awg_dds 内部 `run = en | (tuning != 0)` 用同一根线，否则会出现
     *   一拍"tuning 非 0 但 DAC 仍选软件通路"的错位。idx51 的行为本身逐位不变。
     * ★ 写脉冲也跟着切：AWG 模式下 DAC 只在 `awg_valid`（每个采样节拍一拍）更新，
     *   idx34 的写脉冲根本到不了 dac0832 —— 这就是 H4 说的"idx34 写无效"。
     * ======================================================================= */
    logic [ 1:0] awg_shape;
    logic        awg_en;
    logic [ 3:0] awg_div;
    logic [ 7:0] awg_amp, awg_offset, awg_duty;
    logic [31:0] dds_tuning;
    /* ★ W5A（2026-12-01）：idx71 ETS_PHASE —— DDS 的输出相位偏置。
     * 一根线直连 rec_mmio.ets_phase → awg_dds.phase_off，中间没有任何加工：
     * 写寄存器 = 下一拍查表相位就偏了（ETS 靠这个平移时间轴）。 */
    logic [31:0] ets_phase;
    /* ★ J2（2026-12-02）：tuning / amp 的 2:1 mux（PS 的 idx51/idx22 vs bode_eng）
     * 与**必须存在的那一拍寄存器**（§3e）。
     *   awg_tuning_q / awg_amp_q 才是送进 awg_dds 的线 —— 频率字延迟 1 拍无害。 */
    logic [31:0] awg_tuning_mux, awg_tuning_q;
    logic [ 7:0] awg_amp_mux,    awg_amp_q;
    logic [ 7:0] awg_code;
    logic        awg_valid;
    logic        dac_sw_wr;           // rec_mmio → idx34 写脉冲（软件 DAC）
    logic [ 7:0] dac_sw_data;         // rec_mmio → idx34 影子
    logic        dac_src_awg;         // 1 = DDS 拥有 DAC
    logic [ 7:0] dac_mux_data;        // 真正送进 dac0832 的字节（也回 idx58）
    logic        dac_mux_wr;          // 真正送进 dac0832 的写脉冲

    /* ================= 3b. v1 触发闸门（2026-11-29） =================
     * 改前：trigger_unit 根本不在板级例化，rec_mmio 的 trig_fired/above/cnt 全钉 0，
     *       xadc_sampler 的写闸门只有 RUN ⇒ TRIG_CTL 写了等于没写，TRIG_ST 永远是 0。
     * 改后：
     *   trigger_unit 在**每个转换节拍**上判边沿/电平（sample_valid = 采样器的 cap_now
     *   打一拍，此时 adc_last 已是本次转换结果）；
     *   fired/above/cnt → rec_mmio（idx45/46 读真实值，idx50 ARM 也靠 fired 收尾）；
     *   trig_en/fired → xadc_sampler（TRIG_GATE=1：wr_en = run && (!trig_en || fired)）。
     * ★ fired 的清除 = TRIG_CTL.clear（单拍）| GCTL.RESET | RUN 下降沿：
     *   前两条是软件语义；RUN=0（STOP）也收回触发态，否则下次 RUN 一开闸门就自动开着，
     *   等于"上一轮的触发"漏到下一轮采集里。代价是 TRIG_CNT 跟着从 0 重新计 ——
     *   与 TRIG_CTL.clear 同一语义（trigger_unit 里 fired 与计数是同一条 clear）。
     * ================================================================= */
    logic [15:0] trig_th;
    logic [ 1:0] trig_mode;
    logic        trig_en, trig_clear;
    logic        trig_fired, trig_above;
    logic [31:0] trig_cnt;

    logic        adc_sample_stb;      // 采样器：每次转换结果一拍
    logic        adc_stb_q;           // 打一拍后 adc_last 已是本次结果
    logic        adc_run_q;

    wire         trig_run_fall = adc_run_q & ~adc_run;
    wire         trig_clr      = trig_clear | adc_acq_reset | trig_run_fall;

    always_ff @(posedge fclk) begin
        if (rst) begin
            adc_stb_q <= 1'b0;
            adc_run_q <= 1'b0;
        end else begin
            adc_stb_q <= adc_sample_stb;
            adc_run_q <= adc_run;
        end
    end

    trigger_unit #(.HOLDOFF(64)) u_trig (
        .clk          (fclk),
        .rst          (rst),
        .sample       (adc_last),
        .sample_valid (adc_stb_q),
        .threshold    (trig_th),
        .mode         (trig_mode),
        /* ★ RUN=0 时**不做触发判定**：ADC 转换在 STOP 之后照常跑，若不闸住，停机
         *   期间的一个边沿就会把 fired 置起来，下一次 RUN 一开闸门就直接写 ——
         *   看起来像"没触发就采了"。RUN 下降沿已经清过 fired，这里再从源头上挡住。 */
        .enable       (trig_en & adc_run),
        .clear        (trig_clr),
        .trig         (),
        .fired        (trig_fired),
        .trig_cnt     (trig_cnt),
        .last_sample  (),
        .above        (trig_above)
    );

    /* core_e2：DRP 的 6 根线现在是本模块的**端口**（不再在这里声明）——
     * XADC 在 fpga/scope_top.sv 里，这 6 根线经 BD 端口接回去。 */

    rec_mmio u_rec (
        .clk (fclk), .rst (rst),
        .we (m_req & m_we), .idx (mmio_idx), .wdata (m_wdata),
        .rdata (mmio_rdata_comb), .rv_rdata (rv_all_rdata),
        /* ★ core_v13（2026-12-07 T4）：软核只读白名单视图（idx≥64 的 64/65/70/81） */
        .cpu_rd_idx  (ext_idx),
        .cpu_rd_data (rec_cpu_rd_data),

        // I2C：本工程不接器件，全部钉住
        .h_scl_oe (), .h_sda_oe (), .h_sda_rd (1'b1),
        .a_scl_oe (), .a_sda_oe (), .a_sda_rd (1'b1),
        .f_h (16'h0000), .addr_h (7'h00),
        .id00_h (8'h00), .idf5_h (8'h00), .idf6_h (8'h00),
        .pd_h (1'b0), .h_busy (1'b0),
        .f_a (16'h0000), .addr_a (7'h00),
        .id00_a (8'h00), .idf5_a (8'h00), .idf6_a (8'h00),
        .pd_a (1'b0), .a_busy (1'b0),
        .health (8'h55),

        /* 显示/文本：本工程不接，输出悬空（v1 保留）
         * ★ DAC 从 v2 起**接上了**（见 §3c）：这里只是 rec_mmio 的"软件 DAC"侧，
         *   它要过 AWG/DAC 二选一 mux 才到 dac0832，所以先接内部网线。 */
        .col_wr (), .col_col (), .col_min (), .col_max (),
        .col_wr_bank (1'b0), .disp_commit (),
        .text_we (), .text_addr (), .text_data (),
        .dac_wr (dac_sw_wr), .dac_data (dac_sw_data),

        /* v2：AWG_CFG(22) / REC_DDS(51) → awg_dds */
        .awg_shape (awg_shape), .awg_en (awg_en), .awg_div (awg_div),
        .awg_amp (awg_amp), .awg_offset (awg_offset), .awg_duty (awg_duty),
        .dds_tuning (dds_tuning),
        /* ★ W5A（2026-12-01）：idx71 ETS_PHASE → awg_dds.phase_off（§3c 的 .phase_off） */
        .ets_phase (ets_phase),

        /* ★ J2（2026-12-02）：idx72..78 BODE 扫频器（bode_eng，见 §3e）。
         *   7 个号全是 PS 专页（软核 6 位索引到不了）⇒ 这里没有 CPU 写口。 */
        .bode_arm       (bode_arm),
        .bode_abort     (bode_abort),
        .bode_f0        (bode_f0),
        .bode_ratio_q16 (bode_ratio_q16),
        .bode_n         (bode_n),
        .bode_amp       (bode_amp),
        .bode_settle_us (bode_settle_us),
        .bode_tbl_addr  (bode_tbl_addr),
        .bode_tbl_wr    (bode_tbl_wr),
        .bode_vpp       (bode_vpp),
        .bode_busy      (bode_busy),
        .bode_done      (bode_done),
        .bode_cfg_err   (bode_cfg_err),
        .bode_pop_err   (bode_pop_err),
        .bode_stall_err (bode_stall_err),
        .bode_ndone     (bode_ndone),
        .bode_cur       (bode_cur),

        // ADC / FIFO
        .adc_en (adc_en), .adc_clr_ovf (adc_clr_ovf), .adc_rd_en (adc_rd_en),
        .adc_ch0 (adc_ch0), .adc_ch1 (adc_ch1), .adc_ch1_en (adc_ch1_en),
        .adc_rd_data (adc_rd_data), .adc_last (adc_last),
        .adc_level (adc_level), .adc_full (adc_full), .adc_ovf (adc_ovf),
        .adc_cnt (adc_cnt),

        // v1 采集引擎：idx47 PRE_DEPTH / idx48 RATE_DIV / idx49 FRAME_NS / idx50 GCTL
        .adc_run (adc_run), .adc_rate_div (adc_rate_div),
        .adc_frame_ns (adc_frame_ns), .adc_acq_reset (adc_acq_reset),
        /* ★ W3：idx64 SAMPLE_PERIOD（采样节拍，复位 312）→ 采样器 */
        .adc_period (adc_period),
        /* v2 块门控：idx38.bit3 → xadc_sampler.blk（`PROD 2`） */
        .adc_blk (adc_blk),
        .adc_frame_stb (adc_frame_stb),
        .adc_frame_cnt (adc_frame_cnt), .adc_frame_pos (adc_frame_pos),

        /* ★ W4（2026-12-01）：idx65..70 深存储 ↔ §3d 的 deep_mem */
        .deep_arm      (deep_arm),
        .deep_force    (deep_force),
        .deep_abort    (deep_abort),
        /* ★ core_v13（2026-12-07）：idx65.bit3 预触发放行 → 采样器 trig_open */
        .deep_trigopen (deep_trigopen),
        .deep_pre      (deep_pre),
        .deep_post     (deep_post),
        .deep_rd_addr  (deep_rd_addr),
        .deep_rd_en    (deep_rd_en),
        .deep_rd_data  (deep_rd_data),
        .deep_done     (deep_done),
        .deep_armed    (deep_armed),
        .deep_cfg_err  (deep_cfg_err),
        .deep_trig_ptr (deep_trig_ptr),
        .deep_depth    (deep_depth),

        /* v3.0 配置写通道（idx23/24/25）↔ 采样器（DRP 低优先级写） */
        .cfg_addr (adc_cfg_addr), .cfg_data (adc_cfg_data), .cfg_go (adc_cfg_go),
        .cfg_done (adc_cfg_done), .cfg_busy (adc_cfg_busy),

        // 触发/测量：触发三根线接真 trigger_unit（见上面的「3b. v1 触发闸门」）
        .trig_th (trig_th), .trig_mode (trig_mode), .trig_en (trig_en), .trig_clear (trig_clear),
        .trig_fired (trig_fired), .trig_above (trig_above), .trig_cnt (trig_cnt),
        .meas_min (16'h0), .meas_max (16'h0), .meas_mean (16'h0), .meas_cnt (32'h0),

        // S2b 扫描器：PS 版不接（没有 DAC 自环），输入全钉 0，输出悬空
        .sweep_start (), .sweep_abort (),
        .sweep_ptr (), .sweep_settle (), .sweep_avg (),
        .sweep_busy (1'b0), .sweep_done (1'b0), .sweep_ndone (9'd0),
        .sweep_cur_code (8'd0), .sweep_rd_avg (16'd0), .sweep_rd_ok (1'b0),
        /* ★ core_e1：这是**引脚上的字节**（dac0832 内锁存的 dac_d），不再是 mux 输入、
         *   也不再是 8'hFF。idx58 `pair=` 的高字节从此真的是"DAC 现在输出什么"。
         *   dac_d 是 dac0832 的寄存器输出，组合回读不会打环。 */
        .dac_byte_eff (dac_d)
    );

    xadc_sampler #(
        .CLK_HZ  (CLK_HZ),      // 36_111_000（PS 实测 fclk）—— ★ 只算 PERIOD_DEF 默认值
        .POLL_HZ (POLL_HZ),     // 115_740 ⇒ PERIOD_DEF = 312（period 端口悬空时才用）
        .FIFO_AW (10),
        /* ★ 打开 v1 采集引擎：RATE_DIV 抽取 / FRAME_NS 帧边界 /
         *   GCTL.RUN 写闸门 / GCTL.RESET 清空。老 TB 不传这个参数（默认 0），
         *   行为与 2026-11-28 的版本逐拍一致。 */
        .ACQ_EN  (1'b1),
        /* ★ 触发闸门（2026-11-29）：trig_en=0 时与只有 RUN 的旧行为逐拍一致；
         *   trig_en=1 时 wr_en = run && (!trig_en || trig_fired)。 */
        .TRIG_GATE (1'b1),
        /* ★ v2 块门控（2026-11-29）：`idx38.bit3` = blk。BLK_EN=0 时 blk 被换成常数，
         *   不接这根线的老 TB 行为逐拍一致。 */
        .BLK_EN (1'b1),
        /* ★ v3.0（2026-11-30）：DRP 配置写通道。这是"运行时把 single-channel IP
         *   改成 {AD11,AD10,AD2} 连续序列"的唯一入口（见 xadc_sampler 文件头）。 */
        .CFG_EN (1'b1),
        /* ★ core_v13（2026-12-07）：预触发放行（idx65.bit3 → trig_open）。
         *   参数置 1 才启用；老 TB 不传这个参数（默认 0）行为逐拍不变。
         *   它只把 `trig_open` 并进写闸门，**不动** trigger_unit.enable（见下面
         *   §3d 的说明与 board/xadc_sampler.sv 文件头）。 */
        .TRIG_OPEN_EN (1'b1)
    ) u_adc (
        .clk (fclk), .rst (rst),
        /* ★★ 2026-11-19 23:20 修：**`.en` 这一根被漏掉了**。
         * 第一版方案 A 把 `.en (adc_en)` 连同行尾的 `.ch0/.ch1` 一起替换时丢掉了它，
         * 于是 `en` 悬空 = 0 → `tick` 永远不响 → 采样状态机卡在复位态 → 不产生 DRDY
         * → 一个样本都没有（上板表现：`adc_cnt` 起始就是 0，排空程序读回 DEADBEEF）。
         * 网络表证据：`u_xadc/DEN = <const0>`、`DADDR = 0x16`（正好是状态机的复位值）。
         * ★ 教训：改端口连接时**必须逐项对照原列表**，漏一根输入 Vivado 不报错。 */
        .en  (adc_en),
        /* ★ W3（2026-12-01）：采样节拍 = idx64 SAMPLE_PERIOD（运行时寄存器）。
         * 复位 312 = 三通道 ⇒ 上电行为与改前**逐拍一致**；写 104 = 单通道 ⇒ 3 倍速。
         * 采样器内部只有节拍发生器消费它，FIFO/帧计数/ADC_CNT 都不受影响。 */
        .period (adc_period),
        /* ★★ core_e1（2026-11-29）：**通道选择交回 rec_mmio**。
         * v1「方案 A」把这三根硬钉成 0x00/0x00/0、只读片内温度（理由见上面的历史注释，
         * 那是"不改端口"的临时办法）。真板实测：`MEAS min=2553 max=2570` = 41.8 °C，
         * 即 AD11 从来没被转换过 ⇒ CH/idx39 全部无效。
         * 现在接 rec_mmio 的 idx39：复位值 = {ch1_en=0, ch1=0x16, ch0=0x1B}
         * ⇒ **上电即 AD11**（DRP 0x1B），`CH 0` 就是它；写 0x961B 则 AD11/AD6 轮转。 */
        .ch0 (adc_ch0), .ch1 (adc_ch1), .ch1_en (adc_ch1_en),
        .daddr (drp_daddr), .den (drp_den), .dwe (drp_dwe), .di (drp_di),
        .do_ (drp_do), .drdy (drp_drdy),
        /* ★ J2：弹出请求 = PS 那一路（idx38.bit2）| bode_eng 那一路（§3e）。
         *   采样器内部仍然是 `do_rd = rd_en && (cnt != 0)`，**一行没改**；
         *   两条路都只是"请求弹出"，谁也不会绕过队列。 */
        .rd_en (adc_rd_en_total), .clr_ovf (adc_clr_ovf),
        .rd_data (adc_rd_data), .level (adc_level),
        .full (adc_full), .overflow (adc_ovf), .sample_cnt (adc_cnt),
        .last_data (adc_last), .sample_stb (adc_sample_stb),
        /* ★ W4（2026-12-01）：FIFO **写入侧**抽头（历史端口，保留给既有 TB/门禁）。
         *   只引出、不改判决：FIFO 的指针/level/mem 模板一个字没动。
         * ★ core_v21：深存储**不再**接这里（它接下面那两根专用线）。 */
        .fifo_wr    (adc_fifo_wr),
        .fifo_wdata (adc_fifo_wdata),
        /* ★★ core_v21（2026-12-14）：深存储专用写使能/数据（DEEP_FEED）→ §3d deep_mem。
         *   deep_wr 与 fifo_wr 同源但**不含** `full` / 块门控 ⇒ FIFO 满或块收满时
         *   深存储照写；数据与 fifo_wdata 同源（同一拍 rx）。 */
        .deep_wr    (adc_deep_wr),
        .deep_wdata (adc_deep_wdata),

        /* v1 采集引擎：配置来自 rec_mmio 的 idx47..50，状态回 idx54 */
        .run       (adc_run),
        .rate_div  (adc_rate_div),
        .frame_ns  (adc_frame_ns),
        .acq_reset (adc_acq_reset),
        /* v1 触发闸门：TRIG_CTL.en / trigger_unit.fired */
        .trig_en   (trig_en),
        .trig_fired(trig_fired),
        /* ★ core_v13（2026-12-07）：预触发放行（idx65.bit3）。
         *   老条 `trig_en` 一位同时管"要不要判触发"和"要不要往 FIFO 写"，
         *   于是 TRG 1 之后、触发之前一个样本都不进 FIFO ⇒ 深存储的环里没有
         *   触发前的真实历史（deep_mem.wr_en 就是 fifo_wr）。这一根把两件事
         *   解耦：写闸门多一个 `|| trig_open`，而 trigger_unit.enable 一位都没动。 */
        .trig_open (deep_trigopen),
        /* ★★ core_e1 修（2026-11-29，综合日志抓到的**真 bug**）：
         *   core_d1 的这颗例化**漏了 `.blk(adc_blk)` 这一根**（Vivado 只在
         *   synth 里报 `[Synth 8-7071] port 'blk' is unconnected`，不报错 ⇒
         *   位流照样出，但块门控在板上**从来没生效**：blk 悬空被综合钉 0，
         *   `PROD 2` 等于还是连续写）。
         *   这与本文件 330 行那句"漏一根输入 Vivado 不报错"是同一个坑，记在这里。 */
        .blk       (adc_blk),
        .frame_stb (adc_frame_stb),
        .frame_cnt (adc_frame_cnt),
        .frame_pos (adc_frame_pos),
        /* v3.0 配置写通道：rec_mmio 的 idx23/24/25 → DRP 低优先级写 */
        .cfg_addr  (adc_cfg_addr),
        .cfg_data  (adc_cfg_data),
        .cfg_req   (adc_cfg_go),
        .cfg_done  (adc_cfg_done),
        .cfg_busy  (adc_cfg_busy)
    );

    /* ================= 3d. W4（2026-12-01）：深存储 =================
     * `board/deep_mem.sv`：131072 点（2^17）环形记录 + 真预触发 + 回读窗口。
     *
     * 数据流（一路旁听、一路命令/状态）：
     *   采样器`deep_wr`/`rx` ──(deep_wr/deep_wdata)──> deep_mem.wr_en/wr_data
     *     （★ core_v21 起换这根专用线；core_v20 及以前接的是 fifo_wr/fifo_wdata）
     *   trigger_unit.fired ─┐
     *   idx65.bit1 强制    ─┴─(或)─> deep_mem.trig（deep_mem 自己取上升沿）
     *   idx65/66/67/68 ──> deep_mem.arm/pre/post/rd_addr
     *   deep_mem.done/armed/cfg_err/trig_ptr/depth ──> idx65 读 / idx70
     *   deep_mem.rd_data ──> idx69
     *
     * 为什么 trig 要"fired | 强制"再送进去、而不是只送 fired：
     *   fired 是粘滞位（一次触发后一直高，等 clear）。硬件触发路径不动它；
     *   软件要"现在就冻结"时写 idx65.bit1，那个脉冲或进来就产生一次上升沿。
     *   两者都走 deep_mem 的同一个边沿检测 ⇒ 语义统一：**arm 之后的一次触发**。
     *   ★ 所以固件重新采集前必须先清 fired（TRIG_CTL.clear / GCTL.RESET /
     *     RUN 下降沿都会清），否则下一次 arm 时 fired 还高着，就没有新的上升沿。
     *
     * ★★ core_v21（2026-12-14）：**wr_en 不再接 `do_wr`，改接 `deep_wr`**（DEEP_FEED）。
     *   `do_wr` 含 run / 触发闸门 / 块门控 / `!full` ⇒ 老行为下 **FIFO 满时深存储也停**，
     *   要连续录满 131072 点，PS 必须同时排空 FIFO（旧 §12.4 的第 1 条代价）。
     *   `deep_wr = run && 抽取相位命中 && (!trig_en || fired || trig_open)`：
     *   **不含** `full`、**不含**块门控 ⇒ FIFO 满 / PROD 2 块收满期间深存储照写；
     *   触发闸门照旧（`trig_en=1 / trig_open=0` 时触发前零深写）。
     *   数据仍与 FIFO 同源（同一拍 `rx`），只是"要不要写"的判决解耦了。
     *   见 board/xadc_sampler.sv 文件头「core_v21 深存储写使能解耦」与 §12.4。
     *
     * ★★ core_v13（2026-12-07）：**预触发历史的前提 —— 写闸门必须放行**。
     *   `trig_en` 一位原来同时管两件事：
     *     ① trigger_unit 的 `enable = trig_en & adc_run`（要不要判触发）；
     *     ② 采样器的写闸门 `!trig_en || trig_fired`（要不要往 FIFO 写）。
     *   ⇒ `TRG 1` 之后、触发之前写闸门是关的，一个样本都不进 FIFO；而
     *     `deep_mem.wr_en` 接的就是这里的 `fifo_wr` ⇒ 环里根本没有触发前的
     *     真实样本。所谓"真触发"只能靠软件 `idx65.bit1` force 伪造，
     *     这就是 A1 记录的那件事（`docs/交接_v1.3.1_与_AB计划.md` §2 A1）。
     *   修法不是删掉闸门（会改掉 tb_trig_gate 钉住的"跨阈前零写入"，
     *   也破坏固件 `PRE n` 等触发的语义），而是**解耦**：
     *     · 新增 idx65.bit3 `deep_trigopen`（电平）→ 采样器 `trig_open`；
     *     · 写闸门变成 `!trig_en || trig_fired || trig_open`；
     *     · `trigger_unit.enable` **一个字节都没动**（仍然只有 `trig_en & run`）。
     *   ⇒ "触发判定开着"和"FIFO 照写"第一次能同时成立：先攒 pre 个真实样本，
     *     arm 之后在**同一路 adc_last** 上产生跨阈上升沿，深存储冻在
     *     触发点的 wptr 上，记录区里触发前后都是真波形。
     *   ★ 兼容：`TRIG_OPEN_EN=0`（参数默认）⇒ 采样器里 `trig_open_e` 恒 0 ⇒
     *     不接这根线的 13 套老 TB 逐拍不变；本板级显式置 1。
     *   ★ 代价（写清）：`trig_open=1` 期间 FIFO 一直在进样本 ⇒ 固件必须**持续
     *     排空**（老规矩不变，见 §12.4）；不过排空本来就必须做（否则 1024 点后
     *     深存储跟着停写）。反过来，不需要预触发历史的路径（`CAP`/`MEAS`）
     *     不要写 bit3 就行，老语义原样保留。
     *
     * ★★ J1（2026-12-02）：读口从"PS 独占"变成**两主**（CPU 经 rv_deep 的
     *   idx16、PS 经 rec_mmio 的 idx68），按下面的 mux 合并，**CPU 优先**：
     *     理由：软核扫 131072 点算包络时，**绝不能读错一个样本** —— 一旦某次
     *     rd_en 被 PS 的地址顶掉，软核拿到的是邻桶的字，包络就错 1 个桶，而
     *     帧长/CRC 仍全自洽（这台机器上 W7 `rvz=badcmp` 的同一类静默错帧）。
     *     反过来，PS 丢一次诊断读只是 idx69 里那个字晚一拍/换成邻字，固件在
     *     FMT 6 期间本来就不写 idx68（契约），代价可接受。
     *   ⇒ `deep_rd_en_m = cpu | ps`；地址在**同一拍**按 CPU 优先选。
     * ================================================================== */
    assign deep_trig = trig_fired | deep_force;

    /* ---- J1：软核侧的深存储只读窗口（idx16..20）----
     * 它自己译两份读 mux（PS 视图 / 软核视图，见 board/rv_deep.sv 不变量 2），
     * 写 idx16 的同拍从 deep_rd_en_cpu/deep_rd_addr_cpu 发一次单拍读。
     * 读数据 deep_rd_data 与 rec_mmio 共用（同一根线，deep_mem 的读寄存器）。 */
    rv_deep u_deep_win (
        .clk            (fclk),
        .rst            (rst),
        .rd_idx         (mmio_idx),
        .rd_data        (rv_deep_rd_data),
        .cpu_rd_idx     (ext_idx),
        .cpu_rd_data    (rv_deep_cpu_rd_data),
        .ps_we          (m_req & m_we),
        .ps_idx         (m_addr[8:2]),
        .ps_wdata       (m_wdata),
        .cpu_we         (ext_we),
        .cpu_idx        (ext_idx),
        .cpu_wdata      (ext_wdata),
        .deep_rd_en     (deep_rd_en_cpu),
        .deep_rd_addr   (deep_rd_addr_cpu),
        .deep_rd_data   (deep_rd_data),
        .deep_cfg_err   (deep_cfg_err)
    );

    /* ---- 深存储读口两主 mux（CPU 优先）：见 §3d 头部的理由 ----
     * ★ 地址与使能必须**同拍同源**：deep_mem 在 rd_en=1 的那一拍采 rd_addr
     *   （deep_mem.sv:154/261-268）。若让"使能或起来、地址另选"，PS 发读的那一
     *   拍 CPU 的地址会跟 PS 的选通混在一起，读出来的是谁都不认的字。
     *   PS 的那两根线来自 rec_mmio idx68，语义不变（写 idx68 = 同拍发读）。 */
    wire        deep_rd_en_ps   = deep_rd_en;        // rec_mmio idx68 送来的单拍选通
    wire [16:0] deep_rd_addr_ps = deep_rd_addr;      // 与它同拍有效
    wire        deep_rd_en_m    = deep_rd_en_cpu | deep_rd_en_ps;
    wire [16:0] deep_rd_addr_m  = deep_rd_en_cpu ? deep_rd_addr_cpu : deep_rd_addr_ps;

    deep_mem #(.AW (17)) u_deep (
        .clk      (fclk),
        .rst      (rst),
        .wr_en    (adc_deep_wr),
        .wr_data  (adc_deep_wdata),
        .arm      (deep_arm),
        .abort    (deep_abort),
        .trig     (deep_trig),
        .pre      (deep_pre),
        .post     (deep_post),
        .rd_addr  (deep_rd_addr_m),
        .rd_en    (deep_rd_en_m),
        .rd_data  (deep_rd_data),
        .done     (deep_done),
        .armed    (deep_armed),
        .cfg_err  (deep_cfg_err),
        .trig_ptr (deep_trig_ptr),
        .depth    (deep_depth)
    );

    /* ================= 3e. J2（2026-12-02）：BODE 扫频器 bode_eng =================
     * 一句话：**arm 一次、后台自己扫完**。寄存器面（idx72..78）在 rec_mmio，
     * 状态机 + 256×16 结果表在 `board/bode_eng.sv`，这里只做三件事：
     *   ① 把描述字/状态接过去；
     *   ② 把 bode_eng 的弹出请求并进**同一条** FIFO 弹出通路（不另开采样路径）；
     *   ③ tuning / amp 的 2:1 mux，**并且先把 mux 输出打一拍**再给 awg_dds。
     *
     * ★★★ 为什么 ②③ 要这样接（这两条是本模块最容易被改坏的地方）：
     *
     * ② FIFO 通路（复用 `fifo_drain` 那套，不另开采样路径）：
     *    `adc_rd_en_total = adc_rd_en(PS 写 idx38.bit2) | adc_rd_en_bode`
     *    → 采样器的 `rd_en`（那里仍是 `do_rd = rd_en && cnt != 0`，一行没改）。
     *    数据就是 `adc_rd_data`（= `mem[rp]` 的组合窥视），与 rv_zip 的 tap 抽头
     *    同一个口径：**弹出那一拍的队头**。所以 bode_eng 不需要第二个采样口，
     *    也不需要碰 FIFO 指针/level。
     *    ★ 互斥（做了，不是留给固件串行化）：bode_eng 的 `ps_pop` 接的就是
     *      `adc_rd_en`（固件那一路）。busy 期间只要它弹一次，bode_eng 立刻收工并
     *      置 `pop_err`（ST.bit3）—— 因为被抢走一个样本会让表**静默少样本**。
     *      反过来"busy 时挡掉 PS 的弹出"会改 idx38 的既有契约（H3 钉过的），
     *      代价更大。所以是"不挡、一撞就停 + 可见原因"。
     *
     * ③ 时序（`docs/决策_100MHz可行性.md` 第一条）：
     *    全设计 10 条最差 setup 路径**全部**在 u_awg（`ph_reg[0] → code_reg[*]`，
     *    26.207 ns，WNS 只剩 +0.854 ns）。给 `tuning` 加一级 mux 等于把一条新的
     *    组合路径塞进 DDS 的输入端，而 `tuning` 在 DDS 内部直接进 `inc`（相位
     *    加法器 → 查表 → 插值 DSP），所以**必须先把 mux 的输出打进一拍寄存器**：
     *         awg_tuning_mux = bode_owns ? bode_tuning : dds_tuning
     *         awg_tuning_q  <= awg_tuning_mux          // ← 这一拍是硬要求
     *         awg_dds.tuning = awg_tuning_q
     *    频率字延迟 1 拍**无害**：相位累加器只关心"每个 sample_tick 加多少"，
     *    晚一拍开始与早一拍开始，在 settle 之后完全等价（采样器周期 312 拍，
     *    1 拍只是 0.3% 的一个样本间隔）。
     *    `amp` 一起打拍、一起 mux：它进的是 awg_dds 的 `amp_scale`（一个 18 位
     *    乘法 + 钳位），同样在"查表前的乘法链"附近，而且 BODE 要求"幅度也由
     *    BODE_AMP 给"，所以两根本来就得成对切换。
     *    ★ 打拍之后 `awg_dds.tuning` 前只有 dds_tuning_r（rec_mmio 里的寄存器）
     *      与 bode_eng 的 tuning（也是寄存器）两级 D 触发器 + 1 个 LUT2 的 mux。
     *
     * ★ 谁赢：`bode_owns`（= bode_eng 的 busy）赢。扫频期间 PS 写 idx51/idx22.amp
     *   不生效（写进去的是影子，mux 不选它）；扫完/中止立刻交还 PS。
     *   shape/offset/duty/en **不过 mux**：BODE 不动它们，固件要先按 `AWG <hz>`
     *   那条路径把 idx22 写好（BODE 只接管"频率字 + 幅度"）。
     *
     * ★ DDS 拥有 DAC 的判据也要跟着换成**打拍后的值**（`awg_tuning_q`）：
     *   awg_dds 自己算的是 `run = en | (tuning != 0)`，板级 mux 必须用**它看到的那
     *   根线**，否则会出现"BODE 已经把 tuning 拉非 0、DAC 却还选着软件通路"的一拍
     *   错位（BODE 扫频时固件通常没写 awg_en）。
     * ======================================================================== */

    /* ---- tuning / amp 的 2:1 mux：BODE 优先 ---- */
    assign awg_tuning_mux = bode_owns ? bode_tuning   : dds_tuning;
    assign awg_amp_mux    = bode_owns ? bode_tune_amp : awg_amp;

    /* ---- ★ 硬要求：mux 之后**必须先打一拍**再进 awg_dds（理由见上面 ③）---- */
    always_ff @(posedge fclk) begin
        if (rst) begin
            awg_tuning_q <= 32'd0;
            awg_amp_q    <= 8'd0;
        end else begin
            awg_tuning_q <= awg_tuning_mux;
            awg_amp_q    <= awg_amp_mux;
        end
    end

    bode_eng #(
        .CLK_HZ     (CLK_HZ),               // 与采样器默认值同源（Hz → 相位字）
        .CYC_PER_US (CLK_HZ / 1_000_000),   // 1 µs = 36 拍 @36.111 MHz
        .CAP_NS     (1024),                 // 每点 1024 个样本（与一帧同长）
        .MAX_PTS    (256)                   // 表深 = 点数上限
    ) u_bode (
        .clk            (fclk),
        .rst            (rst),

        /* 描述字（rec_mmio idx72..76 的影子） */
        .cfg_f0         (bode_f0),
        .cfg_ratio_q16  (bode_ratio_q16),
        .cfg_n          (bode_n),
        .cfg_amp        (bode_amp),
        .cfg_settle_us  (bode_settle_us),
        .cfg_arm        (bode_arm),
        .cfg_abort      (bode_abort),
        .sample_period  (adc_period),       // idx64：只给采样看门狗定标
        /* ★ idx48 RATE_DIV 也要给它：抽取比 R 时"进 FIFO 的样本"间隔 = period×R 拍，
         *   看门狗不乘 R 会在 `RATE 256` 一档误报 stall_err（见 bode_eng 头）。 */
        .sample_rate_div (adc_rate_div),

        /* FIFO 弹出通路（与 frame_grab 共用，见上面 ②） */
        .fifo_level     (adc_level),
        .fifo_data      (adc_rd_data),
        .fifo_pop       (adc_rd_en_bode),
        .ps_pop         (adc_rd_en),        // 固件那一路的弹出 = 互斥检测的输入

        /* AWG（经上面的 mux + 打拍） */
        .tuning         (bode_tuning),
        .amp            (bode_tune_amp),
        .owns           (bode_owns),

        /* 结果表分页读口 */
        .tbl_addr       (bode_tbl_addr),
        .tbl_wr         (bode_tbl_wr),
        .tbl_rdata      (bode_vpp),

        /* 状态 → idx77 */
        .busy           (bode_busy),
        .done           (bode_done),
        .cfg_err        (bode_cfg_err),
        .pop_err        (bode_pop_err),
        .stall_err      (bode_stall_err),
        .ndone          (bode_ndone),
        .cur            (bode_cur)
    );

    /* ================= 3c. v2：DDS → DAC 的实线（RTL-A 的核心） =================
     *   idx34 ─┐
     *          ├─ mux（§3a 的 dac_src_awg）─> dac0832 ─> 13 根引脚 ─> DAC0832 芯片
     *   awg_dds┘                                   └─> dac_d（锁存后的引脚字节）→ idx58
     * ★ DDS 的节拍用 `adc_sample_stb`（**每次 XADC 转换一拍**，115.7 kHz），
     *   不是 `adc_frame_stb`：波形必须跟转换节拍同源，否则帧内周期数不可判（#11）。
     * ★★ core_e1：idx58 的 `dac_byte_eff` 改接 **dac_d**（dac0832 里锁存、真正推到
     *   引脚上的字节），不再接 mux 的输入侧。差别只在"复位/未写"的瞬间：
     *   接输入侧会读到 dac_data_r 的影子（老版本复位是 0xFF，真板上给了假的
     *   `pair=0x0000ff04`，与 H6 的老签名撞车）；接 dac_d 才是"引脚上到底是几"。
     * ★ W5A（2026-12-01）：`.phase_off` 接 `idx71 ETS_PHASE`（上面 §3a 的 ets_phase）。
     *   复位 0 ⇒ 与改前逐点相同；运行时改它只平移输出相位，不动频率（见 awg_dds 头）。
     * ======================================================================== */
    awg_dds u_awg (
        .clk    (fclk),
        .rst    (rst),
        .en     (awg_en),
        .shape  (awg_shape),
        .div    (awg_div),
        .amp    (awg_amp_q),            // ★ J2：经 §3e 的 mux + 打一拍
        .offset (awg_offset),
        .duty   (awg_duty),
        .tuning (awg_tuning_q),         // ★ J2：同 mux + 打一拍（时序硬要求）
        .phase_off (ets_phase),         // ★ W5A：idx71 ETS_PHASE
        .sample_tick (adc_sample_stb),
        .code   (awg_code),
        .valid  (awg_valid)
    );

    /* ★ J2：判据用**打拍后**的 `awg_tuning_q`（= awg_dds 真正看到的那根线），
     *   理由见 §3e 末尾。tuning_q 是寄存器输出，这里只是比较，不进 DDS 的乘法链。 */
    assign dac_src_awg  = awg_en | (awg_tuning_q != 32'd0);
    assign dac_mux_data = dac_src_awg ? awg_code  : dac_sw_data;
    assign dac_mux_wr   = dac_src_awg ? awg_valid : dac_sw_wr;

    /* DAC0832：直通模式，`dac_mux_wr` 一拍就把 `dac_mux_data` 锁进 dac_d。
     * ★ 实例名有意叫 u_dac_awg：它现在同时是"软件 DAC"和"波形发生器"的输出级，
     *   不再是 v1 里那个悬空的摆设。 */
    dac0832 u_dac_awg (
        .clk (fclk),
        .rst (rst),
        .data (dac_mux_data),
        .wr   (dac_mux_wr),
        .dac_d (dac_d),
        .dac_cs_n  (dac_cs_n),
        .dac_wr1_n (dac_wr1_n),
        .dac_wr2_n (dac_wr2_n),
        .dac_xfer_n(dac_xfer_n),
        .dac_ile   (dac_ile)
    );

    /* =====================================================================
     * core_e2（2026-11-29）：**本模块里不再有 XADC**
     * ---------------------------------------------------------------------
     * XADC 已搬到真正的顶层 `fpga/scope_top.sv`，原因（两条实测，都已查死）：
     *   1) 只要 XADC 在 BD/IP 里，VAUXP/VN 就必须穿过 IP 边界，综合会给顶层端口
     *      插 IBUF（core_e1 routed 网表：`u_xadc/VAUXP[11]` 被 `adc_p11_IBUF` 的
     *      数字输出驱动）⇒ 模拟开关没接上 ⇒ MEAS 恒 0 且无噪声；
     *   2) 把 IBUF 关掉（综合属性 IO_BUFFER_TYPE NONE）后，opt_design 又报
     *      `DRC RPBF-1 IO port is missing a buffer`（device port 必须有 IO cell）。
     *   ⇒ 模拟脚只能从**封装脚直连 XADC 原始引脚**，中间不能有任何 fabric。
     * 本模块现在只出**数字**的 DRP 边带（drp_daddr/den/dwe/di 出，drp_do/drdy 入），
     * 由 build_min.tcl §5.6c 导出成 BD 端口，scope_top 把 XADC 接在这 6 根线上。
     * 原来的 `ifdef REC_FAKE_DRP`（假 DRP 方波源）也一并删掉：它在本模块里驱动
     * drp_do/drp_drdy，与新的输入端口冲突；要复现旧的假 DRP 证据请用 v1 位流。
     * ================================================================== */


endmodule

`default_nettype wire
