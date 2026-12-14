`timescale 1ns / 1ps

/* =============================================================================
 * tb_deep_trigopen.sv — core_v13 T1：深存储"真触发"的预触发放行位（idx65.bit3）
 * -----------------------------------------------------------------------------
 * 被测的是**板级真实链路**（与 board_top_ps_rec.sv §3b/§3d 的接法逐根一致）：
 *
 *     rec_mmio（idx43 TH / idx44 CTL / idx65 DEEP_CTL / idx66/67 PRE/POST /
 *                idx68/69 回读 / idx70 DEEP_ST / idx81 RTL_CAPS）
 *        │ trig_th / trig_mode / trig_en / trig_clear / deep_trigopen
 *        ▼
 *     trigger_unit（sample_valid = 采样器的转换节拍打一拍，sample = adc_last）
 *        │ fired
 *        ├──> rec_mmio（idx45/46 读真实状态）
 *        └──> deep_mem.trig（与 idx65.bit1 的 force 相或）
 *     xadc_sampler（TRIG_GATE=1, TRIG_OPEN_EN=1, BLK_EN=1）：
 *        trig_ok = !trig_en || trig_fired || trig_open    ← A1 新增的那一位
 *        fifo_wr / fifo_wdata ──> （历史回接，core_v21 起仅作对照观测）
 *        deep_wr / deep_wdata ──> deep_mem.wr_en / wr_data   ← ★ core_v21 的专用通路
 *
 * 为什么用"脚本化 DRP 从机"而不是真 XADC：本台要的是**确定的样本序列**
 * （1000 → 2500 台阶），真 XADC 的片内温度通道给不出这种台阶；行为级从机完全
 * 可控，与 tb_trig_gate / tb_acq_engine 同路数。
 *
 * 采样节拍用 CLK_HZ/POLL_HZ = 16000/1000 = **16 拍**（板级是 312 拍）；
 * 只改"多久轮询一次"，DRP 四步状态机、写闸门、深存储逻辑一字不动。
 *
 * 用例（每例一行 [PASS]/[FAIL]，末尾汇总，有 FAIL 用 $fatal 非零退出）：
 *   T1 老行为不变：trig_en=1 / fired=0 / trig_open=0 ⇒ 32 个转换一个样本都不进
 *      FIFO/深存储，但 ADC_CNT 照常 +32（= 今天 `PRE n` 等触发那套的语义）；
 *   T2 新行为：trig_en=1 / trig_open=1 ⇒ 即使 fired=0，32 个转换照常写 32 个
 *      样本（预触发历史开始积累），且 fired 仍是 0；
 *   T3 端到端真触发：先放行、arm、喂 8 个低于阈值的样本、第 9 个跨阈 ⇒
 *      done=1、depth=pre+post、trig_ptr 落在"arm 之后 pre+1 个样本"附近；
 *   T4 预触发区是真的：回读记录区 —— 触发点之前的样本全部低于阈值（触发样本
 *      自己落在 trig_ptr-1，见下面 T3 的边沿时序推导），触发之后全部高于阈值；
 *   T5 ablate：把 trig_open 恒 0 重跑 —— ① 没有跨阈时永远冻不住（写入 0、done=0）；
 *      ② 有跨阈时虽然会冻，但 trig_ptr 紧贴 arm（trig_off ≤ 2，force 同形）⇒
 *      证明这一位是承重的，不是装饰；
 *   T6 ABORT 清位：写 idx65 = ABORT（只带 bit2）⇒ deep_trigopen 回 0、done 清 0；
 *   T7 idx81 RTL_CAPS 的 bit0 = 1、bit2 = 1（DEEP_FEED）、bit5 = 1（ENV_TASK）、
 *      core 号 = 23（core_v23 整字 = 0x0000_173F；位定义见 rec_mmio 的
 *      localparam），且**写 idx81 不改变它**（只读）。
 *   T8 ★ core_v21：**FIFO 满且无人弹**时深存储照写 —— 不排空 FIFO 把 level 顶到
 *      1024，再喂 32 个转换：FIFO 写入数 0、level 不动、无 `deep_wr` 停顿
 *      （32 个转换 = 32 个深写）；core_v20 及以前这里会因为 `!full` 一起停；
 *   T9 ★ core_v21：**块门控（PROD 2）期间**深存储照写 —— frame_ns=16、RATE_DIV=2、
 *      写 idx38 bit3 进块模式：FIFO 正好收 16 个就停（blk_stop），之后 16 个转换
 *      里 FIFO 再写 0 个、深写照旧 8 个（RATE_DIV=2 的抽取相位**没被块门控冻结**，
 *      这是"独立 deep_ph"承重的证据）；
 *   T10 ★ core_v21：trig_en=1 / trig_open=0 ⇒ 触发前**零深写**，fired=1 之后恢复写
 *      （说明解耦没有把触发闸门一起放开）。
 *
 * 跑法（工程根目录，.vvp 一定编到 %TEMP%，不要留在仓库里）：
 *   iverilog -g2012 -o %TEMP%\tb_deep_trigopen.vvp sim\tb_deep_trigopen.sv ^
 *       board\rec_mmio.sv board\xadc_sampler.sv board\trigger_unit.sv board\deep_mem.sv
 *   vvp %TEMP%\tb_deep_trigopen.vvp
 *
 * ★★ 一个必须写进报告/M 级判据的时序事实（T4 的判据就按它钉）：
 *   `trigger_unit.fired` 是在"样本拍打一拍"之后才置 1 的寄存器（trigger_unit.sv:93-96），
 *   而 deep_mem 对 trig 取上升沿（deep_mem.sv:219-227）。所以 trig_ptr 指向的是
 *   **跨阈样本的下一个地址** ⇒ 那个跨阈样本本身落在 `trig_ptr-1`。
 *   于是"记录区在触发点之前全在阈值下"必须读成 `[trig_ptr-pre, trig_ptr-1)`，
 *   `[trig_ptr, trig_ptr+post)` 全在阈值上。上板判据若写成 `[trig_ptr-pre, trig_ptr)`
 *   会**恰好差一个样本**（跨阈样本自己被算进 pre 区），这不是 RTL 错。
 * ============================================================================= */
module tb_deep_trigopen;

    localparam int CLK_HZ  = 16_000;
    localparam int POLL_HZ = 1_000;      // PERIOD = 16 拍
    localparam int SEQN    = 64;
    localparam int TH      = 2048;       // 触发阈值（12 位码的半量程）
    localparam int PRE     = 8;          // idx66
    localparam int POST    = 16;         // idx67

    logic clk = 1'b0;
    logic rst = 1'b1;
    always #10 clk = ~clk;               // 20 ns 周期

    /* ------------------------------ MMIO 写口 ------------------------------ */
    logic        we    = 1'b0;
    logic [6:0]  idx_i = 7'd0;
    logic [31:0] wdata = 32'd0;
    logic [31:0] rdata;

    /* --------------------- rec_mmio <-> xadc_sampler 边带 -------------------- */
    logic        adc_en, adc_clr_ovf, adc_rd_en;
    logic [6:0]  adc_ch0, adc_ch1;
    logic        adc_ch1_en;
    logic [15:0] adc_rd_data, adc_last;
    logic [10:0] adc_level;
    logic        adc_full, adc_ovf;
    logic [31:0] adc_cnt;
    logic        adc_run, adc_acq_reset;
    logic [8:0]  adc_rate_div;
    logic [10:0] adc_frame_ns;
    logic        adc_frame_stb;
    logic [15:0] adc_frame_cnt;
    logic [10:0] adc_frame_pos;
    logic        adc_blk;              // ★ T9：idx38.bit3 块门控（rec_mmio → 采样器）

    /* ------------------------- 触发三根线（板级同名） ------------------------ */
    logic [15:0] trig_th;
    logic [ 1:0] trig_mode;
    logic        trig_en, trig_clear;
    logic        trig_fired, trig_above;
    logic [31:0] trig_cnt;

    /* ---------------------------- 深存储边带（板级同名） ---------------------------- */
    logic        adc_fifo_wr;
    logic [15:0] adc_fifo_wdata;
    /* ★ core_v21：深存储**专用**写使能/数据（DEEP_FEED）—— 与 FIFO 那一路解耦。
     *   TB 照 board_top_ps_rec 的接法：deep_mem.wr_en/wr_data 接这两根，
     *   fifo_wr/fifo_wdata 只留作对照观测（证明 FIFO 那一路没被改动）。 */
    logic        adc_deep_wr;
    logic [15:0] adc_deep_wdata;
    logic        deep_arm, deep_force, deep_abort, deep_trigopen;
    logic [16:0] deep_pre, deep_post, deep_rd_addr;
    logic        deep_rd_en;
    logic [15:0] deep_rd_data;
    logic        deep_done, deep_armed, deep_cfg_err;
    logic [16:0] deep_trig_ptr, deep_depth;
    wire         deep_trig = trig_fired | deep_force;

    logic        adc_sample_stb;
    logic        adc_stb_q;
    logic        adc_run_q;

    /* ------------------------------ XADC DRP ------------------------------- */
    logic [6:0]  drp_daddr;
    logic        drp_den, drp_dwe;
    logic [15:0] drp_di, drp_do;
    logic        drp_drdy;

    /* ============================ 被测：rec_mmio ============================ */
    rec_mmio u_rec (
        .clk (clk), .rst (rst),
        .we (we), .idx (idx_i), .wdata (wdata), .rdata (rdata),

        .h_scl_oe (), .h_sda_oe (), .h_sda_rd (1'b1),
        .a_scl_oe (), .a_sda_oe (), .a_sda_rd (1'b1),
        .f_h (16'd0), .addr_h (7'd0),
        .id00_h (8'd0), .idf5_h (8'd0), .idf6_h (8'd0),
        .pd_h (1'b0), .h_busy (1'b0),
        .f_a (16'd0), .addr_a (7'd0),
        .id00_a (8'd0), .idf5_a (8'd0), .idf6_a (8'd0),
        .pd_a (1'b0), .a_busy (1'b0),
        .health (8'h55),

        .col_wr (), .col_col (), .col_min (), .col_max (),
        .col_wr_bank (1'b0), .disp_commit (),
        .text_we (), .text_addr (), .text_data (),

        .dac_wr (), .dac_data (),
        .adc_en (adc_en), .adc_clr_ovf (adc_clr_ovf), .adc_rd_en (adc_rd_en),
        .adc_ch0 (adc_ch0), .adc_ch1 (adc_ch1), .adc_ch1_en (adc_ch1_en),
        .adc_rd_data (adc_rd_data), .adc_last (adc_last),
        .adc_level (adc_level), .adc_full (adc_full), .adc_ovf (adc_ovf),
        .adc_cnt (adc_cnt),
        .adc_blk (adc_blk),                 // ★ T9：idx38.bit3 块门控

        .adc_run (adc_run), .adc_rate_div (adc_rate_div),
        .adc_frame_ns (adc_frame_ns), .adc_acq_reset (adc_acq_reset),
        .adc_frame_stb (adc_frame_stb),
        .adc_frame_cnt (adc_frame_cnt), .adc_frame_pos (adc_frame_pos),

        /* ★ core_v13 T1：idx65.bit3 预触发放行 → 采样器 trig_open */
        .deep_trigopen (deep_trigopen),
        .deep_arm (deep_arm), .deep_force (deep_force), .deep_abort (deep_abort),
        .deep_pre (deep_pre), .deep_post (deep_post),
        .deep_rd_addr (deep_rd_addr), .deep_rd_en (deep_rd_en),
        .deep_rd_data (deep_rd_data),
        .deep_done (deep_done), .deep_armed (deep_armed), .deep_cfg_err (deep_cfg_err),
        .deep_trig_ptr (deep_trig_ptr), .deep_depth (deep_depth),

        .trig_th (trig_th), .trig_mode (trig_mode),
        .trig_en (trig_en), .trig_clear (trig_clear),
        .trig_fired (trig_fired), .trig_above (trig_above), .trig_cnt (trig_cnt),

        .meas_min (16'd0), .meas_max (16'd0), .meas_mean (16'd0), .meas_cnt (32'd0),

        .sweep_start (), .sweep_abort (), .sweep_play (),
        .sweep_ptr (), .sweep_settle (), .sweep_avg (),
        .sweep_busy (1'b0), .sweep_done (1'b0), .sweep_ndone (9'd0),
        .sweep_cur_code (8'd0), .sweep_rd_avg (16'd0), .sweep_rd_ok (1'b0),
        .dac_byte_eff (8'hFF),
        .rv_rdata (32'h0)
    );

    /* ========================= 被测：xadc_sampler ========================= */
    xadc_sampler #(
        .CLK_HZ       (CLK_HZ),
        .POLL_HZ      (POLL_HZ),
        .FIFO_AW      (10),
        .ACQ_EN       (1'b1),       // 板级也是这么传的
        .TRIG_GATE    (1'b1),       // 触发闸门：wr_en = run && (!trig_en || fired || open)
        .TRIG_OPEN_EN (1'b1),       // ★ A1 新增：放行 trig_open
        .BLK_EN       (1'b1),       // ★ T9 起打开块门控（blk 默认 0 ⇒ 其它用例逐拍不变）
        .CFG_EN       (1'b0)        // DRP 写通道与本项无关，关掉
    ) u_adc (
        .clk (clk), .rst (rst),
        .en  (adc_en), .ch0 (adc_ch0), .ch1 (adc_ch1), .ch1_en (adc_ch1_en),
        .daddr (drp_daddr), .den (drp_den), .dwe (drp_dwe), .di (drp_di),
        .do_ (drp_do), .drdy (drp_drdy),

        .rd_en (adc_rd_en), .clr_ovf (adc_clr_ovf),
        .rd_data (adc_rd_data), .level (adc_level),
        .full (adc_full), .overflow (adc_ovf), .sample_cnt (adc_cnt),
        .last_data (adc_last), .sample_stb (adc_sample_stb),
        /* ★ core_v21：FIFO 抽头只留作对照（板级深存储已不接它） */
        .fifo_wr (adc_fifo_wr), .fifo_wdata (adc_fifo_wdata),
        /* ★ core_v21：深存储专用写使能/数据 → deep_mem（逐根照抄板级 §3d） */
        .deep_wr (adc_deep_wr), .deep_wdata (adc_deep_wdata),

        .run       (adc_run),
        .rate_div  (adc_rate_div),
        .frame_ns  (adc_frame_ns),
        .acq_reset (adc_acq_reset),
        .trig_en    (trig_en),
        .trig_fired (trig_fired),
        .trig_open  (deep_trigopen),      // ★ 与板级逐根一致（rec_mmio 的 bit3）
        .blk        (adc_blk),            // ★ T9：块门控（默认 0 ⇒ 其它用例不变）
        .frame_stb (adc_frame_stb),
        .frame_cnt (adc_frame_cnt),
        .frame_pos (adc_frame_pos),
        .cfg_addr (7'd0), .cfg_data (16'd0), .cfg_req (1'b0),
        .cfg_done (), .cfg_busy ()
    );

    /* ====================== 被测：trigger_unit（+ 板级清触发） ======================
     * 下面这一小段是 board_top_ps_rec.sv「3b. v1 触发闸门」的**逐行照抄**：
     * sample_valid 打一拍、enable = trig_en & RUN、clear = CTL.clear | RESET | RUN 下降沿。
     * ========================================================================= */
    wire trig_run_fall = adc_run_q & ~adc_run;
    wire trig_clr      = trig_clear | adc_acq_reset | trig_run_fall;

    always_ff @(posedge clk) begin
        if (rst) begin
            adc_stb_q <= 1'b0;
            adc_run_q <= 1'b0;
        end else begin
            adc_stb_q <= adc_sample_stb;
            adc_run_q <= adc_run;
        end
    end

    trigger_unit #(.HOLDOFF(64)) u_trig (
        .clk          (clk),
        .rst          (rst),
        .sample       (adc_last),
        .sample_valid (adc_stb_q),
        .threshold    (trig_th),
        .mode         (trig_mode),
        .enable       (trig_en & adc_run),
        .clear        (trig_clr),
        .trig         (),
        .fired        (trig_fired),
        .trig_cnt     (trig_cnt),
        .last_sample  (),
        .above        (trig_above)
    );

    /* ============================ 被测：deep_mem ============================
     * ★ core_v21：wr_en 接**深存储专用** `deep_wr`（不含 FIFO full / 块门控），
     *   与板级 board_top_ps_rec §3d 逐根一致。数据仍是同一拍 `rx`。 */
    deep_mem #(.AW (17)) u_deep (
        .clk      (clk),
        .rst      (rst),
        .wr_en    (adc_deep_wr),
        .wr_data  (adc_deep_wdata),
        .arm      (deep_arm),
        .abort    (deep_abort),
        .trig     (deep_trig),
        .pre      (deep_pre),
        .post     (deep_post),
        .rd_addr  (deep_rd_addr),
        .rd_en    (deep_rd_en),
        .rd_data  (deep_rd_data),
        .done     (deep_done),
        .armed    (deep_armed),
        .cfg_err  (deep_cfg_err),
        .trig_ptr (deep_trig_ptr),
        .depth    (deep_depth)
    );

    /* ============================ 脚本化 DRP 从机 ============================
     * seq_run=0 时恒给 0（低于阈值，不会误触发）；=1 时按 seq_mem 的顺序每次 den
     * 取一个样本。drdy 比 den 晚 2 拍（采样器在 WAIT 态等它）。
     * ★ seq_idx 只在 seq_run=1 时前进 ⇒ "第几个样本"与 seq_mem 的下标严格对齐。
     * ====================================================================== */
    logic [15:0] seq_mem [0:SEQN-1];
    logic        seq_run = 1'b0;
    int          seq_idx = 0;

    logic [2:0]  drp_dly;
    logic [15:0] drp_do_r;
    logic        drp_drdy_r;

    always @(posedge clk) begin
        if (rst) begin
            drp_dly    <= 3'd0;
            drp_drdy_r <= 1'b0;
            drp_do_r   <= 16'd0;
            seq_idx    <= 0;
        end else begin
            drp_dly    <= {drp_dly[1:0], drp_den};
            drp_drdy_r <= drp_dly[1];
            if (drp_den) begin
                drp_do_r <= (seq_run && (seq_idx < SEQN)) ? seq_mem[seq_idx] : 16'd0;
                if (seq_run && (seq_idx < (SEQN - 1))) seq_idx <= seq_idx + 1;
            end
        end
    end

    assign drp_do   = drp_do_r;
    assign drp_drdy = drp_drdy_r;

    /* ------------------------- 观测：转换次数 / 深存储写入次数 -------------------------
     * ★ wp_shadow 必须与 deep_mem 的 `wr_ok = wr_en && !done` **逐拍同义**：
     *   done=1 之后采样器照常 deep_wr，但 deep_mem 的写指针停住。若这里只数
     *   adc_deep_wr，冻结之后 shadow 会越跑越远，`base` 就不等于 deep_mem 的 base
     *   （本台第一次跑就是这么错的：trig_off 算成 -6）。
     * ★ fw_cnt / dw_cnt 是**原始**使能计数（不带 done 门控），T8/T9/T10 用它们
     *   分别证明"FIFO 不再写"与"深存储照写"这两件事同时成立。 */
    int cap_cnt    = 0;
    int wr_cnt     = 0;         // 采样器到深存储的写入尝试（含冻结后的）
    int wp_shadow  = 0;         // = deep_mem.wptr（冻结后不再 +1）
    int fw_cnt     = 0;         // FIFO 使能脉冲数（= do_wr，含 full 前）
    int dw_cnt     = 0;         // 深存储使能脉冲数（= deep_wr，不含 full/blk 门控）
    always @(posedge clk) begin
        if (adc_sample_stb) cap_cnt <= cap_cnt + 1;
        if (adc_deep_wr)    wr_cnt  <= wr_cnt  + 1;
        if (adc_deep_wr && !deep_done) wp_shadow <= wp_shadow + 1;
        if (adc_fifo_wr)    fw_cnt  <= fw_cnt  + 1;
        if (adc_deep_wr)    dw_cnt  <= dw_cnt  + 1;
    end

    /* trig_ptr 是 17 位（idx70 只给低 16 位）；本台总点数 < 65536 ⇒ 直接当整数用。
     * 差值按 17 位模回绕算，免得将来用例跨过 131072 时出现负数。 */
    function automatic int off17(input int ptr, input int base);
        int d;
        d = ptr - base;
        if (d < 0) d = d + 131072;
        off17 = d;
    endfunction

    /* ------------------------------ 计分 ------------------------------ */
    int pass_cnt = 0;
    int fail_cnt = 0;
    int case_err = 0;

    task automatic chk(input string nm, input int got, input int exp);
        if (got == exp) $display("  ok   %-58s = %0d", nm, got);
        else begin
            $display("  FAIL %-58s = %0d  (expect %0d)", nm, got, exp);
            case_err++;
        end
    endtask

    task automatic chk_ge(input string nm, input int got, input int lo);
        if (got >= lo) $display("  ok   %-58s = %0d  (>= %0d)", nm, got, lo);
        else begin
            $display("  FAIL %-58s = %0d  (expect >= %0d)", nm, got, lo);
            case_err++;
        end
    endtask

    task automatic chk_range(input string nm, input int got, input int lo, input int hi);
        if ((got >= lo) && (got <= hi)) $display("  ok   %-58s = %0d  ([%0d..%0d])", nm, got, lo, hi);
        else begin
            $display("  FAIL %-58s = %0d  (expect [%0d..%0d])", nm, got, lo, hi);
            case_err++;
        end
    endtask

    task automatic case_done(input string nm);
        if (case_err == 0) begin
            pass_cnt++;
            $display("[PASS] %s", nm);
        end else begin
            fail_cnt++;
            $display("[FAIL] %s  (%0d checks failed)", nm, case_err);
        end
    endtask

    /* ------------------------------ MMIO 读写 ------------------------------
     * we 在 negedge 拉高一个整拍 ⇒ rec_mmio 在中间那个 posedge 恰好采到一次。
     * ---------------------------------------------------------------------- */
    task automatic mmio_wr(input [6:0] i, input [31:0] d);
        @(negedge clk);
        we    = 1'b1;
        idx_i = i;
        wdata = d;
        @(negedge clk);
        we    = 1'b0;
    endtask

    task automatic mmio_rd(input [6:0] i, output [31:0] d);
        @(negedge clk);
        idx_i = i;               // rdata 是组合的，靠 idx 选
        @(negedge clk);
        d = rdata;
    endtask

    task automatic rd32(input [6:0] i, output int v);
        logic [31:0] rv;
        mmio_rd(i, rv);
        v = rv;
    endtask

    /* 深存储回读一个字：写 idx68 = 偏移（同拍发读），下一拍 idx69 = mem[偏移]。
     * 偏移是**相对记录区起点**（= trig_ptr - pre）的 17 位值，与 deep_mem 端口契约一致。 */
    task automatic deep_read(input int off, output int v);
        logic [31:0] rv;
        mmio_wr(7'd68, off[16:0]);
        mmio_rd(7'd69, rv);
        v = rv & 32'hFFFF;
    endtask

    /* 等 n 个转换节拍（在 negedge 采样，level / adc_cnt / wp_shadow 已含这 n 次的结果） */
    task automatic wait_caps(input int n);
        int t;
        t = cap_cnt + n;
        while (cap_cnt < t) @(negedge clk);
    endtask

    /* 等 done=1（或超时）。max_caps 是"最多等多少个 clk 拍"。 */
    task automatic wait_done(input int max_caps, output bit ok);
        int guard;
        ok = 1'b0;
        guard = 0;
        while (!deep_done && (guard < max_caps)) begin
            @(negedge clk);
            guard++;
        end
        if (deep_done) ok = 1'b1;
    endtask

    task automatic seq_fill(input int base, input int n, input [15:0] v);
        int i;
        for (i = 0; i < n; i++) seq_mem[base + i] = v;
    endtask

    task automatic seq_start();
        seq_idx = 0;
        seq_run = 1'b1;
    endtask

    /* 把"采集侧"恢复到一个干净的起点：STOP → RESET（清 FIFO/fired/frame） */
    task automatic acq_clean();
        seq_run = 1'b0;
        mmio_wr(7'd50, 32'h2);          // STOP
        mmio_wr(7'd50, 32'h4);          // RESET（acq_reset 同时清 fired）
        mmio_wr(7'd48, 32'd1);          // RATE_DIV = 1
        mmio_wr(7'd43, TH[15:0]);       // 阈值
        mmio_wr(7'd66, PRE[16:0]);      // 预触发点数
        mmio_wr(7'd67, POST[16:0]);     // 触发后点数
        /* ★ T9 起打开 BLK_EN。块门控那个用例自己负责把 blk 拉高/拉回 0；
         *   这里**不能**顺手清 idx38 —— 写 0 会同时把 ADC en 关掉（H3），
         *   而 T5a 等用例并不重写 idx38=1。 */
        mmio_wr(7'd44, 32'h0);          // TRIG_CTL: en=0（需要触发的用例再显式开）
    endtask

    /* =========================================================================
     * T1：trig_en=1 / fired=0 / trig_open=0 ⇒ 老行为（一个样本都不写）
     * ====================================================================== */
    task automatic t1_old_behavior;
        int l0, l1, c0, c1, st, v;
        case_err = 0;
        $display("---- T1: trig_en=1, trig_open=0 -> no write, ADC_CNT keeps counting ----");

        acq_clean();
        mmio_wr(7'd65, 32'h0);          // ★ trig_open=0（老固件的写法）
        mmio_wr(7'd44, 32'h1);          // TRIG_CTL: en=1, mode=rise
        mmio_wr(7'd38, 32'h1);          // ADC en=1（绝不写 0x2，见 H3）
        mmio_wr(7'd50, 32'h1);          // RUN=1

        wait_caps(2);
        l0 = adc_level; c0 = adc_cnt; v = wp_shadow;
        wait_caps(32);
        l1 = adc_level; c1 = adc_cnt;
        chk("T1 trig_open=0: 32 conversions -> FIFO writes", l1 - l0, 0);
        chk("T1 trig_open=0: 32 conversions -> deep writes", wp_shadow - v, 0);
        chk("T1 trig_open=0: ADC_CNT still +32",              c1 - c0, 32);
        rd32(7'd45, st);
        chk("T1 trig_open=0: TRIG_ST.fired", st & 1, 0);

        case_done("T1 old behavior: gate == !trig_en||fired (no pre-history)");
    endtask

    /* =========================================================================
     * T2：trig_en=1 / trig_open=1 ⇒ 即使 fired=0 也照写（预触发历史开始积累）
     * ====================================================================== */
    task automatic t2_open_writes;
        int l0, l1, c0, c1, st, v;
        case_err = 0;
        $display("---- T2: trig_en=1, trig_open=1 -> writes continue with fired=0 ----");

        acq_clean();
        mmio_wr(7'd65, 32'h8);          // ★ trig_open=1（bit0/1/2 全 0：不 arm/不 force/不 abort）
        mmio_wr(7'd44, 32'h1);          // en=1, mode=rise
        mmio_wr(7'd38, 32'h1);
        mmio_wr(7'd50, 32'h1);          // RUN=1

        wait_caps(2);
        l0 = adc_level; c0 = adc_cnt; v = wp_shadow;
        wait_caps(32);
        l1 = adc_level; c1 = adc_cnt;
        chk("T2 trig_open=1: 32 conversions -> FIFO writes", l1 - l0, 32);
        chk("T2 trig_open=1: 32 conversions -> deep writes", wp_shadow - v, 32);
        chk("T2 trig_open=1: ADC_CNT +32",                   c1 - c0, 32);
        rd32(7'd45, st);
        chk("T2 trig_open=1: TRIG_ST.fired still 0",         st & 1, 0);

        case_done("T2 new behavior: trig_open alone opens the write gate");
    endtask

    /* =========================================================================
     * T3 + T4：端到端真触发 + 记录区内容是真的
     * ====================================================================== */
    task automatic t3_real_trigger;
        int base, tp, dep, v, k, nb, na, bad_pre, bad_post;
        int region_len;
        bit ok;
        case_err = 0;
        $display("---- T3/T4: arm -> %0d pre samples -> crossing -> %0d post samples ----", PRE, POST);

        acq_clean();
        mmio_wr(7'd65, 32'h8);          // trig_open=1
        mmio_wr(7'd44, 32'h1);          // en=1, mode=rise

        /* 8 个低于阈值，之后全是跨阈后的高电平（seq_idx 只在 seq_run=1 时前进） */
        seq_fill(0, PRE, 16'd1000);
        seq_fill(PRE, SEQN - PRE, 16'd2500);
        seq_start();

        /* arm：bit3 保持 1（预触发放行），bit0 是一拍 arm 脉冲。
         * ★ arm 之前 RUN=0 ⇒ 这一拍不可能有样本写入 ⇒ base = 当前 wp_shadow。 */
        mmio_wr(7'd65, 32'h9);
        base = wp_shadow;
        mmio_wr(7'd50, 32'h1);          // RUN=1

        wait_done(4000, ok);
        chk("T3 done after crossing", deep_done, 1);
        chk("T3 armed cleared on freeze", deep_armed, 0);
        chk("T3 cfg_err", deep_cfg_err, 0);

        /* DEEP_ST = {trig_ptr[15:0], depth[15:0]}；本用例远小于 65536 点 ⇒ 无回绕 */
        rd32(7'd70, v);
        tp  = v >> 16;
        dep = v & 32'hFFFF;
        chk("T3 depth == pre+post", dep, PRE + POST);
        chk_range("T3 trig_off = trig_ptr - arm_base", off17(tp, base), PRE, PRE + 2);
        $display("       (trig_ptr=%0d base=%0d trig_off=%0d, expect ~%0d = pre+1)",
                 tp, base, off17(tp, base), PRE + 1);

        /* ---- T4：回读记录区。偏移 0 = trig_ptr - pre；偏移 pre-1 = 跨阈样本 ----
         * 为什么跨阈样本在 trig_ptr-1：fired 是**打一拍**的寄存器，deep_mem 对 trig
         * 取上升沿 ⇒ 触发那一拍 wptr 已经把这个样本算进去了（见文件头）。 */
        region_len = PRE + POST;
        bad_pre  = 0;
        bad_post = 0;
        for (k = 0; k < PRE - 1; k++) begin
            deep_read(k, v);
            if (v >= TH) bad_pre++;
        end
        deep_read(PRE - 1, v);          // 跨阈样本自己
        nb = v;
        for (k = PRE; k < region_len; k++) begin
            deep_read(k, v);
            if (v < TH) bad_post++;
        end
        deep_read(PRE, v);
        na = v;

        chk("T4 pre region [trig_ptr-pre, trig_ptr-1) all < TH", bad_pre, 0);
        chk_ge("T4 crossing sample at trig_ptr-1 >= TH", nb, TH);
        chk("T4 post region [trig_ptr, trig_ptr+post) all >= TH", bad_post, 0);
        chk_ge("T4 first post sample >= TH", na, TH);

        case_done("T3/T4 real trigger: pre-history is real, crossing is inside the record");
    endtask

    /* =========================================================================
     * T5：ablate —— trig_open 恒 0
     *   ① 没有跨阈时：写入 0、done 永远 0（"冻不住"）
     *   ② 有跨阈时：会冻，但 trig_ptr 紧贴 arm（trig_off ≤ 2）⇒ 没有预触发历史
     * ====================================================================== */
    task automatic t5_ablate;
        int l0, base, v, tp;
        bit ok;
        case_err = 0;
        $display("---- T5: ablate trig_open=0 (no crossing, then crossing) ----");

        /* ---- ① 老行为下没有任何写入 ⇒ 也不可能冻结 ---- */
        acq_clean();
        mmio_wr(7'd65, 32'h0);          // trig_open=0
        mmio_wr(7'd44, 32'h1);
        seq_fill(0, SEQN, 16'd1000);    // 全程低于阈值：没有跨阈
        seq_start();
        mmio_wr(7'd65, 32'h1);          // arm（bit3=0）
        base = wp_shadow;
        mmio_wr(7'd50, 32'h1);          // RUN=1
        wait_caps(64);
        l0 = adc_level;
        chk("T5a trig_open=0 no crossing: FIFO writes", l0, 0);
        chk("T5a trig_open=0 no crossing: deep writes", wp_shadow - base, 0);
        chk("T5a trig_open=0 no crossing: done stays 0", deep_done, 0);

        /* ---- ② 同样的跨阈序列：会冻，但没有 pre 历史（trig_off≈0 = force 同形） ---- */
        acq_clean();
        mmio_wr(7'd65, 32'h0);          // trig_open=0
        mmio_wr(7'd44, 32'h1);
        seq_fill(0, PRE, 16'd1000);
        seq_fill(PRE, SEQN - PRE, 16'd2500);
        seq_start();
        mmio_wr(7'd65, 32'h1);          // arm（bit3=0）
        base = wp_shadow;
        mmio_wr(7'd50, 32'h1);          // RUN=1
        wait_done(4000, ok);
        if (!deep_done) begin
            $display("  note: T5b did not freeze (done=0) -- 更严格地说明没有 trig_open 时采不到触发");
            chk("T5b trig_open=0 crossing: done (0 = never freezes)", deep_done, 0);
        end else begin
            rd32(7'd70, v);
            tp = v >> 16;
            chk_range("T5b trig_open=0 crossing: trig_off (0 = frozen at arm)", off17(tp, base), 0, 2);
            $display("       (trig_ptr=%0d base=%0d trig_off=%0d -> 与 force 同形：没有 pre 历史)",
                     tp, base, off17(tp, base));
            chk("T5b trig_open=0 crossing: done", deep_done, 1);
        end

        case_done("T5 ablate: without trig_open there is no pre-trigger history");
    endtask

    /* =========================================================================
     * T6：ABORT 清 deep_trigopen 与 done
     *   ★ 承接 T5b：那时 done=1、trigopen=0。先写 idx65 = 0xC（bit3 open + bit2
     *     abort）：一笔写同时证明"abort 真的清 done"和"bit3 真的置得起来"。
     *     再写 idx65 = 0x4（只带 bit2）证明它把 bit3 清回 0。
     * ====================================================================== */
    task automatic t6_abort_clears;
        case_err = 0;
        $display("---- T6: ABORT clears done; idx65.bit3 follows the whole word ----");

        chk("T6 entering: done (from T5b)", deep_done, 1);
        chk("T6 entering: deep_trigopen",   deep_trigopen, 0);

        mmio_wr(7'd65, 32'hC);          // open=1 + abort：清 done，置 open
        @(negedge clk);                 // abort 是"写口一拍 → deep_mem 下一拍才清"，等一拍再判
        chk("T6 after open+abort: deep_trigopen", deep_trigopen, 1);
        chk("T6 after open+abort: done",          deep_done, 0);

        mmio_wr(7'd65, 32'h4);          // ★ 只带 ABORT
        @(negedge clk);
        chk("T6 after ABORT (bit2 only): deep_trigopen", deep_trigopen, 0);
        chk("T6 after ABORT (bit2 only): done",          deep_done, 0);
        chk("T6 after ABORT (bit2 only): armed",         deep_armed, 0);

        case_done("T6 ABORT (bit2 only) clears the pre-trigger open bit");
    endtask

    /* =========================================================================
     * T7：idx81 RTL_CAPS —— core_v23 起原型 = 0x0000_173F
     *     （核心号 23 + bit2 DEEP_FEED + bit5 ENV_TASK）
     * ====================================================================== */
    task automatic t7_rtl_caps;
        int v, v2;
        case_err = 0;
        $display("---- T7: idx81 RTL_CAPS (core_v23 = 0x0000_173F), write has no effect ----");

        rd32(7'd81, v);
        $display("       (idx81 read = 0x%08x; core_v23 整字 = 0x0000_173F)", v);
        /* ★ T7 是**唯一**判整字的地方：能力位现在齐了（bit0/1/2/3/4 全 1），
         *   core_v22 首次把 bit5 也置 1（低 5 位一个没变），core_v23 只把核号
         *   22→23（能力位仍一个没变），所以直接钉 0x0000_173F
         *   —— 核心号或任何能力位再动一位，这里立刻红。 */
        chk("T7 RTL_CAPS whole word", v, 32'h0000_173F);
        chk("T7 bit0 = deep_trigopen supported", (v >> 0) & 1, 1);
        /* ★ core_v21：bit2 = DEEP_FEED（深存储写使能解耦）。
         *   固件按 0x4 探这一位，位号是固件侧定死的 ⇒ 这里钉死 bit2。 */
        chk("T7 bit2 = DEEP_FEED (deep write decoupled)", (v >> 2) & 1, 1);
        /* ★ core_v22 起：bit5 = ENV_TASK（预览包络任务 0x0004，固件按 0x20 探）。 */
        chk("T7 bit5 = ENV_TASK (preview envelope)", (v >> 5) & 1, 1);
        chk("T7 core number [15:8] = 23",        (v >> 8) & 32'hFF, 23);
        chk("T7 [31:16] reserved = 0",           (v >> 16) & 32'hFFFF, 0);
        chk("T7 [7:6] reserved = 0",             (v >> 6) & 32'h3, 0);
        /* ★ core_v15：bit4 = 邮箱在 CPU 侧可达（不是"寄存器存在"，那是 bit1 的事）。
         *   这一位就是那个 6 位 MMIO 索引缺陷的产物：core_v13/v14 的 bit1=1 但够不着。 */
        chk("T7 bit4 = RV_TASK CPU-reachable",   (v >> 4) & 1, 1);

        /* 只读：写任意值都不许改它（写 idx81 在 rec_mmio 的两个写 case 里都没有
         * 译码项 ⇒ 落在 default 上，什么都不做） */
        mmio_wr(7'd81, 32'hDEAD_BEEF);
        rd32(7'd81, v2);
        chk("T7 write idx81 does not change it", v2, v);
        mmio_wr(7'd81, 32'hFFFF_FFFF);
        rd32(7'd81, v2);
        chk("T7 write idx81 (all ones) does not change it", v2, v);
        chk("T7 bit2 still 1 after writes", (v2 >> 2) & 1, 1);

        case_done("T7 RTL_CAPS readable, constant, write-ignored");
    endtask

    /* =========================================================================
     * T8（core_v21）：FIFO 满且无人弹 ⇒ 深存储照写
     *   core_v20 及以前 `deep_mem.wr_en` 接 `do_wr`（含 `!full`）⇒ FIFO 一满，
     *   深存储跟着停在 1024 点，要录满 131072 点必须全程排空 FIFO。
     *   本用例**故意不弹**：把 FIFO 顶满，再喂 32 个转换 ——
     *   FIFO 那一路 0 写、level 不动；深存储那一路 32 写。两件事同时成立才算解耦。
     * ====================================================================== */
    task automatic t8_full_feed;
        int l0, dw0, fw0, w0, c0, guard;
        case_err = 0;
        $display("---- T8: FIFO full + nobody pops -> deep writes continue ----");

        acq_clean();
        seq_run = 1'b0;                 // 样本值不重要（全 0 也不会触发）
        mmio_wr(7'd65, 32'h8);          // trig_open=1（本用例不判触发，纯放行）
        mmio_wr(7'd44, 32'h0);          // trig_en=0
        mmio_wr(7'd38, 32'h1);          // ADC en=1，blk=0
        mmio_wr(7'd50, 32'h1);          // RUN=1；PS 不写 idx38.bit2 ⇒ 没人弹 FIFO

        /* 等 FIFO 填满：1024 个样本 × 16 拍/样本 ≈ 16k 拍。 */
        guard = 0;
        while (!adc_full && (guard < 200000)) begin
            @(negedge clk);
            guard++;
        end
        chk("T8 FIFO reached full (nobody pops)", adc_full, 1);
        chk("T8 FIFO level == depth",             adc_level, 1024);

        l0 = adc_level; dw0 = dw_cnt; fw0 = fw_cnt; w0 = wp_shadow; c0 = adc_cnt;
        wait_caps(32);                  // 满着再喂 32 个转换
        chk("T8 full: FIFO level unchanged",                  adc_level, l0);
        chk("T8 full: FIFO writes during 32 conversions",     fw_cnt - fw0, 0);
        chk("T8 full: deep writes during 32 conversions",     dw_cnt - dw0, 32);
        chk("T8 full: deep_mem wptr advanced",                wp_shadow - w0, 32);
        chk("T8 full: ADC_CNT still +32",                     adc_cnt - c0, 32);

        case_done("T8 FIFO-full no longer stalls the deep store (DEEP_FEED)");
    endtask

    /* =========================================================================
     * T10（core_v21）：解耦**没有**把触发闸门一起放开
     *   trig_en=1 / trig_open=0：触发前零深写（与 T1 的 FIFO 语义一致），
     *   跨阈后 fired=1 ⇒ 深写立刻恢复。这是"deep_wr 仍含触发闸门"的正面证据；
     *   只测 T8/T9 会漏掉"顺手把 !trig_en 也删了"这个改错。
     * ====================================================================== */
    task automatic t10_trig_gate_kept;
        int dw0, fw0, guard, st;
        case_err = 0;
        $display("---- T10: trig_en=1/trig_open=0 -> zero deep write before fired ----");

        acq_clean();
        seq_fill(0, PRE, 16'd1000);             // 前 PRE 个低于阈值
        seq_fill(PRE, SEQN - PRE, 16'd2500);    // 之后全部跨阈
        seq_start();
        mmio_wr(7'd65, 32'h0);          // trig_open=0
        mmio_wr(7'd44, 32'h1);          // TRIG en=1（判沿开着）
        mmio_wr(7'd38, 32'h1);          // ADC en=1
        mmio_wr(7'd50, 32'h1);          // RUN=1

        wait_caps(4);                   // 触发前（前 8 个低电平）
        dw0 = dw_cnt; fw0 = fw_cnt;
        wait_caps(2);
        chk("T10 before fired: deep writes", dw_cnt - dw0, 0);
        chk("T10 before fired: FIFO writes", fw_cnt - fw0, 0);

        guard = 0;
        while (!trig_fired && (guard < 4000)) begin
            @(negedge clk);
            guard++;
        end
        chk("T10 crossing produced fired", trig_fired, 1);

        dw0 = dw_cnt; fw0 = fw_cnt;
        wait_caps(8);
        rd32(7'd45, st);
        chk("T10 after fired: deep writes resume",   dw_cnt - dw0, 8);
        chk("T10 after fired: FIFO writes resume",   fw_cnt - fw0, 8);
        chk("T10 after fired: TRIG_ST.fired",        st & 1, 1);

        case_done("T10 trigger gate still gates deep_wr (decoupling is not a bypass)");
    endtask

    /* =========================================================================
     * T9（core_v21）：块门控（PROD 2）期间深存储照写
     *   frame_ns=16、RATE_DIV=2、ADC_CTL=0x9（en=1 + blk=1）：
     *   FIFO 正好收 16 个就 blk_stop；之后 16 个转换里 FIFO 再写 0 个，
     *   深存储按 RATE_DIV=2 照写 8 个 —— 这说明深写用的是**独立的抽取相位**
     *   `deep_ph`，没有跟着被块门控冻结的 `rate_ph` 一起停（那是本项最容易写错的点）。
     * ====================================================================== */
    task automatic t9_block_feed;
        int l0, dw0, fw0, guard;
        case_err = 0;
        $display("---- T9: block gating (PROD 2) -> deep writes continue ----");

        acq_clean();
        mmio_wr(7'd48, 32'd2);          // RATE_DIV=2（顺带证明深写的抽取相位不被块停冻结）
        mmio_wr(7'd49, 32'd16);         // FRAME_NS=16 ⇒ 一块 16 个样本
        mmio_wr(7'd65, 32'h8);          // trig_open=1（与块门控是两件独立的事）
        mmio_wr(7'd44, 32'h0);          // trig_en=0
        seq_run = 1'b0;
        mmio_wr(7'd38, 32'h9);          // ★ ADC_CTL: en=1 + blk=1（bit3，PROD 2 语义）
        mmio_wr(7'd50, 32'h1);          // RUN=1

        guard = 0;
        while ((adc_level < 16) && (guard < 200000)) begin
            @(negedge clk);
            guard++;
        end
        @(negedge clk);                 // blk_stop 与最后一个样本同拍置起
        chk("T9 block filled exactly frame_ns", adc_level, 16);
        chk("T9 frame_stb pulses at block end (frame_cnt>0)", adc_frame_cnt, 1);

        l0 = adc_level; dw0 = dw_cnt; fw0 = fw_cnt;
        wait_caps(16);                  // 块停写后继续来 16 个转换
        chk("T9 block-gated: FIFO level unchanged",                 adc_level, l0);
        chk("T9 block-gated: FIFO writes during 16 conversions",    fw_cnt - fw0, 0);
        chk("T9 block-gated: deep writes during 16 conversions (=16/2)", dw_cnt - dw0, 8);

        mmio_wr(7'd50, 32'h2);          // STOP
        mmio_wr(7'd38, 32'h1);          // 退出块模式（blk=0，en 保持）

        case_done("T9 block gating no longer stalls the deep store (DEEP_FEED)");
    endtask

    /* ================================ 主流程 ================================ */
    initial begin
        $display("================================================================");
        $display(" tb_deep_trigopen : idx65.bit3 pre-trigger write gate (board wiring)");
        $display(" clk %0d ns, PERIOD = %0d cycles (CLK_HZ/POLL_HZ = %0d/%0d)",
                 20, CLK_HZ / POLL_HZ, CLK_HZ, POLL_HZ);
        $display(" pre=%0d post=%0d TH=%0d", PRE, POST, TH);
        $display("================================================================");

        repeat (8) @(negedge clk);
        rst = 1'b0;
        repeat (4) @(negedge clk);

        t1_old_behavior();
        t2_open_writes();
        t3_real_trigger();
        t5_ablate();
        t6_abort_clears();
        t7_rtl_caps();
        t8_full_feed();
        t10_trig_gate_kept();
        t9_block_feed();

        $display("");
        $display("==================================================================");
        $display("== RESULT: %0d pass / %0d fail ==", pass_cnt, fail_cnt);
        $display("==================================================================");
        if (fail_cnt != 0) $fatal(1, "tb_deep_trigopen: %0d case(s) FAILED", fail_cnt);
        $finish;
    end

    /* 看门狗：任何一步卡死都不能让回归"挂着不返回" */
    initial begin
        #20_000_000;
        $display("== RESULT: TIMEOUT ==");
        $fatal(1, "tb_deep_trigopen: timeout (20 ms sim time)");
    end

endmodule
