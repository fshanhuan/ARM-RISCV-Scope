`timescale 1ns / 1ps

/* =============================================================================
 * tb_rv_task.sv — core_v13 T2：RV_TASK / RV_ACK 邮箱 + 第二读视图 + 写白名单
 * -----------------------------------------------------------------------------
 * 被测的是**板级真实链路**（与 board_top_ps_rec.sv 的三处 mux / 四个例化逐根同构）：
 *
 *   PS 侧（AXI）                        软核侧（EXT_MMIO）
 *   ps_we/ps_idx/ps_wdata  ──┐          cpu_we/cpu_idx/cpu_wdata ──┐
 *                            ▼                                      ▼
 *   mmio_idx = ps_sel ? ps_idx : cpu_idx      ← 与 board_top_ps_rec.sv 的
 *                                              "PS 优先"两主 mux 逐字同义
 *   rec_mmio（rdata = rd_adc|rd_sys|rv_rdata）
 *     ├─ rv_bridge（idx21/55..63 发布口 + IROM 窗口 + **idx79/80 邮箱**）
 *     ├─ rv_zip   （idx26..33，W7 的 CPU 数据通路；自带第二读视图）
 *     └─ rv_deep  （idx16..20，J1 的 CPU 数据通路；自带第二读视图）
 *   ext_rdata（软核读值）= 16..20 → rv_deep 的软核视图
 *                        / 26..33 → rv_zip  的软核视图
 *                        / **≥64**  → rv_bridge 的软核视图（79/80 邮箱）
 *                                    | rec_mmio 的软核只读白名单（64/65/70/81）
 *                        / 其它    → mmio_rdata_comb（PS 优先，老行为）
 *
 * 用例（每例一行 [PASS]/[FAIL]，末尾汇总，有 FAIL 用 $fatal 非零退出）：
 *   A PS 写 idx79 RV_TASK → 软核视图读得到同一个字；PS 自己回读也一致；
 *   B **主动撞拍**：PS 每拍在发 idx37（FIFO level）事务，同一拍软核读 idx79
 *     ⇒ 软核必须仍读到任务字；同时打印"若走 PS 优先 mux 会读到什么"（证据：
 *     那个值确实是 idx37 的 level，不是任务字 —— 没有第二视图就会静默认错任务）；
 *   C 软核写 idx80 RV_ACK → PS 读得到；软核自己回读也一致；
 *   D 写白名单：软核写 idx79 / idx64 / idx43 / idx22 一律被丢弃（task/ack 不变）；
 *     软核写 idx55（既有白名单项）仍然有效 ⇒ 新加的一条没有把老表顶掉；
 *   E 既有窗口不受影响：软核写 idx26/idx31（rv_zip）与 idx16/idx19（rv_deep）
 *     照旧生效，并且在 PS 撞拍时它们的第二视图也照旧给对值；
 *   F idx81 RTL_CAPS 的 bit1 = 1（T2 提交时整字 = 0x0000_0D03；
 *     core_v21 = 0x0000_151F；core_v22 = 0x0000_163F；core_v23 = 0x0000_173F：
 *     核号 23 + bit5 ENV_TASK + bit4 邮箱可达，低 5 位与 bit4/bit5 不变）。
 *   G（T4）软核读 idx≥64 白名单：64/65/70/81 读得到（跟着 PS 写走、撞拍也对），
 *     72/82/127 恒 0（**不是**邻居寄存器的值）；bit3=1、bit2=0（R14 未做）。
 *
 * 跑法（工程根目录，.vvp 一定编到 %TEMP%）：
 *   iverilog -g2012 -o %TEMP%\tb_rv_task.vvp sim\tb_rv_task.sv ^
 *       board\rec_mmio.sv board\rv_bridge.sv board\rv_zip.sv board\rv_deep.sv
 *   vvp %TEMP%\tb_rv_task.vvp
 * ============================================================================= */
module tb_rv_task;

    logic clk = 1'b0;
    logic rst = 1'b1;
    always #10 clk = ~clk;               // 20 ns

    /* --------------------------- PS 侧（AXI 事务的等效） --------------------------- */
    logic        ps_sel  = 1'b0;         // 1 = PS 正在发一笔事务（读或写）
    logic        ps_we   = 1'b0;
    logic [ 6:0] ps_idx  = 7'd0;
    logic [31:0] ps_wdata = 32'd0;

    /* ------------------------------ 软核侧 --------------------------------- */
    logic        cpu_we    = 1'b0;
    logic [ 6:0] cpu_idx   = 7'd0;
    logic [31:0] cpu_wdata = 32'd0;

    /* ------------------------ "PS 优先" 两主 mux（板级同构） ------------------------ */
    wire [6:0] mmio_idx = ps_sel ? ps_idx : cpu_idx;

    /* ------------------------------ 各模块输出 ------------------------------ */
    logic [31:0] mmio_rdata_comb;        // rec_mmio 的读数据（含 rv_rdata）
    logic [31:0] rv_rd_data;             // rv_bridge 的 PS 读视图
    logic [31:0] rv_cpu_rd_data;         // rv_bridge 的**软核**读视图（本项新增）
    logic [31:0] rv_zip_rd_data;
    logic [31:0] rv_zip_cpu_rd_data;
    logic [31:0] rv_deep_rd_data;
    logic [31:0] rv_deep_cpu_rd_data;
    logic [31:0] rv_all_rdata;
    logic [31:0] ext_rdata;              // 软核读值（板级 §2 的 mux）
    /* ★ T4：rec_mmio 的软核只读白名单视图（idx64/65/70/81） */
    logic [31:0] rec_cpu_rd_data;

    /* rv_deep 的深存储读口（本台不连 deep_mem：只验证"软核写 idx16 照旧发读、
     * 地址照旧对，idx17 照旧读回 deep_rd_data"） */
    logic        rvdeep_rd_en;
    logic [16:0] rvdeep_rd_addr;
    /* 观测：rv_deep 真的发过几次读（E 例用它判"CPU 写 idx16 = 发一次读"） */
    int          deep_rd_cnt = 0;
    always @(posedge clk) if (rvdeep_rd_en) deep_rd_cnt <= deep_rd_cnt + 1;
    wire  [15:0] rvdeep_rd_data = 16'hBEEF;

    /* 观测用：采一个可辨的 FIFO level（撞拍时 idx37 会返回它） */
    logic [10:0] adc_level = 11'h2A5;
    logic        adc_full  = 1'b0;
    logic        adc_ovf   = 1'b0;
    logic [31:0] adc_cnt   = 32'h0;

    /* ============================== rec_mmio ============================== */
    rec_mmio u_rec (
        .clk (clk), .rst (rst),
        .we (ps_we), .idx (mmio_idx), .wdata (ps_wdata), .rdata (mmio_rdata_comb),
        .rv_rdata (rv_all_rdata),
        /* ★ T4：软核只读白名单视图（译码用 cpu_idx，不被 PS 事务抢） */
        .cpu_rd_idx (cpu_idx), .cpu_rd_data (rec_cpu_rd_data),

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

        .adc_en (), .adc_clr_ovf (), .adc_rd_en (),
        .adc_ch0 (), .adc_ch1 (), .adc_ch1_en (),
        .adc_rd_data (16'd0), .adc_last (16'd0),
        .adc_level (adc_level), .adc_full (adc_full), .adc_ovf (adc_ovf),
        .adc_cnt (adc_cnt),

        .adc_run (), .adc_rate_div (), .adc_frame_ns (), .adc_acq_reset (),
        .adc_frame_stb (1'b0), .adc_frame_cnt (16'd0), .adc_frame_pos (11'd0),
        .adc_blk (),

        .deep_arm (), .deep_force (), .deep_abort (), .deep_trigopen (),
        .deep_pre (), .deep_post (), .deep_rd_addr (), .deep_rd_en (),
        .deep_rd_data (16'd0),
        /* ★ T4 的 G 例要判软核能不能读到深存储状态：给几个可辨的非零值 */
        .deep_done (1'b1), .deep_armed (1'b0), .deep_cfg_err (1'b0),
        .deep_trig_ptr (17'h00007), .deep_depth (17'h00018),

        .trig_th (), .trig_mode (), .trig_en (), .trig_clear (),
        .trig_fired (1'b0), .trig_above (1'b0), .trig_cnt (32'd0),

        .meas_min (16'd0), .meas_max (16'd0), .meas_mean (16'd0), .meas_cnt (32'd0),

        .sweep_start (), .sweep_abort (), .sweep_play (),
        .sweep_ptr (), .sweep_settle (), .sweep_avg (),
        .sweep_busy (1'b0), .sweep_done (1'b0), .sweep_ndone (9'd0),
        .sweep_cur_code (8'd0), .sweep_rd_avg (16'd0), .sweep_rd_ok (1'b0),
        .dac_byte_eff (8'hFF),

        .cfg_addr (), .cfg_data (), .cfg_go (),
        .cfg_done (1'b0), .cfg_busy (1'b0),

        .bode_arm (), .bode_abort (), .bode_f0 (), .bode_ratio_q16 (),
        .bode_n (), .bode_amp (), .bode_settle_us (),
        .bode_tbl_addr (), .bode_tbl_wr (),
        .bode_vpp (16'd0), .bode_busy (1'b0), .bode_done (1'b0),
        .bode_cfg_err (1'b0), .bode_pop_err (1'b0), .bode_stall_err (1'b0),
        .bode_ndone (8'd0), .bode_cur (8'd0),
        .ets_phase ()
    );

    /* ============================== rv_bridge ============================== */
    rv_bridge u_rv (
        .clk  (clk), .rst (rst),
        .rd_idx  (mmio_idx), .rd_data (rv_rd_data),
        .cpu_rd_idx (cpu_idx), .cpu_rd_data (rv_cpu_rd_data),   // ★ T2 第二视图
        .ps_we   (ps_we), .ps_idx (ps_idx), .ps_wdata (ps_wdata),
        .cpu_we  (cpu_we), .cpu_idx (cpu_idx), .cpu_wdata (cpu_wdata),
        .irom_we (), .irom_addr (), .irom_wdata (), .irom_rd (),
        .irom_rdata (32'h0),
        .cpu_hold ()
    );

    /* =============================== rv_zip =============================== */
    rv_zip u_zip (
        .clk  (clk), .rst (rst),
        .rd_idx (mmio_idx), .rd_data (rv_zip_rd_data),
        .cpu_rd_idx (cpu_idx), .cpu_rd_data (rv_zip_cpu_rd_data),
        .ps_we (ps_we), .ps_idx (ps_idx), .ps_wdata (ps_wdata),
        .cpu_we (cpu_we), .cpu_idx (cpu_idx), .cpu_wdata (cpu_wdata),
        .pop_en (1'b0), .pop_data (16'd0),
        .acq_reset (1'b0), .sample_cnt (adc_cnt)
    );

    /* =============================== rv_deep =============================== */
    rv_deep u_deep (
        .clk  (clk), .rst (rst),
        .rd_idx (mmio_idx), .rd_data (rv_deep_rd_data),
        .cpu_rd_idx (cpu_idx), .cpu_rd_data (rv_deep_cpu_rd_data),
        .ps_we (ps_we), .ps_idx (ps_idx), .ps_wdata (ps_wdata),
        .cpu_we (cpu_we), .cpu_idx (cpu_idx), .cpu_wdata (cpu_wdata),
        .deep_rd_en (rvdeep_rd_en), .deep_rd_addr (rvdeep_rd_addr),
        .deep_rd_data (rvdeep_rd_data), .deep_cfg_err (1'b0)
    );

    assign rv_all_rdata = rv_rd_data | rv_zip_rd_data | rv_deep_rd_data;

    /* 与 board_top_ps_rec.sv §2 的 ext_rdata 逐字同构（T4 版：idx≥64 走两张白名单的或） */
    assign ext_rdata = ((cpu_idx >= 7'd16) && (cpu_idx <= 7'd20))
                       ? rv_deep_cpu_rd_data
                       : ((cpu_idx >= 7'd26) && (cpu_idx <= 7'd33))
                         ? rv_zip_cpu_rd_data
                         : (cpu_idx >= 7'd64)
                           ? (rv_cpu_rd_data | rec_cpu_rd_data)
                           : mmio_rdata_comb;

    /* ------------------------------ 计分 ------------------------------ */
    int pass_cnt = 0;
    int fail_cnt = 0;
    int case_err = 0;

    task automatic chk(input string nm, input int got, input int exp);
        if (got == exp) $display("  ok   %-58s = 0x%08x", nm, got);
        else begin
            $display("  FAIL %-58s = 0x%08x  (expect 0x%08x)", nm, got, exp);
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

    /* ------------------------------ 总线动作 ------------------------------ */
    task automatic ps_write(input [6:0] i, input [31:0] d);
        @(negedge clk);
        ps_sel = 1'b1; ps_we = 1'b1; ps_idx = i; ps_wdata = d;
        @(negedge clk);
        ps_we = 1'b0;
        ps_sel = 1'b0;
    endtask

    /* PS 读：真实板级没有读选通，读是"idx 组合译码 + 下一拍采"；这里用 ps_sel
     * 模拟"Axi 正在发这笔读事务"的那几拍。 */
    task automatic ps_read(input [6:0] i, output logic [31:0] d);
        @(negedge clk);
        ps_sel = 1'b1; ps_we = 1'b0; ps_idx = i;
        @(negedge clk);
        d = mmio_rdata_comb;
        ps_sel = 1'b0;
    endtask

    /* 软核读：ext_idx 恒为 cpu_idx（第二视图），与 PS 事务无关。 */
    task automatic cpu_read(input [6:0] i, output logic [31:0] d);
        @(negedge clk);
        cpu_idx = i;
        @(negedge clk);
        d = ext_rdata;
    endtask

    /* 软核写：EXT_MMIO 的写选通是**单拍**（board_top 的 ext_we）。 */
    task automatic cpu_write(input [6:0] i, input [31:0] d);
        @(negedge clk);
        cpu_we = 1'b1; cpu_idx = i; cpu_wdata = d;
        @(negedge clk);
        cpu_we = 1'b0;
    endtask

    logic [31:0] rdv;

    /* =========================================================================
     * A：PS 写 idx79 → 软核视图读到同一个字
     * ====================================================================== */
    task automatic case_a_task_delivery;
        logic [31:0] task_word;
        case_err = 0;
        task_word = 32'h0007_0001;      // [31:16]=参数 7、[15:0]=task id 1
        $display("---- A: PS write idx79 (RV_TASK) -> CPU view reads the same word ----");

        ps_write(7'd79, task_word);
        cpu_read(7'd79, rdv);
        chk("A cpu view idx79 == task word", rdv, task_word);

        ps_read(7'd79, rdv);
        chk("A PS readback idx79 == task word", rdv, task_word);

        /* 换一个 task id 再写一次：软核必须看到新字（不是锁死的第一笔） */
        ps_write(7'd79, 32'h0000_0002);
        cpu_read(7'd79, rdv);
        chk("A cpu view idx79 after 2nd write", rdv, 32'h0000_0002);

        case_done("A RV_TASK: PS write, CPU read (second view)");
    endtask

    /* =========================================================================
     * B：主动撞拍 —— PS 每拍都在发 idx37 事务，软核同一拍读 idx79
     * ====================================================================== */
    task automatic case_b_collision;
        logic [31:0] naive;
        int i;
        int bad;
        case_err = 0;
        $display("---- B: PS transacting idx37 every cycle while CPU reads idx79 ----");

        ps_write(7'd79, 32'h00AB_0009);
        bad = 0;
        naive = 32'h0;
        for (i = 0; i < 8; i++) begin
            @(negedge clk);
            ps_sel = 1'b1; ps_we = 1'b0; ps_idx = 7'd37;   // PS 在等 FIFO level
            cpu_idx = 7'd79;                               // 软核同时读任务字
            @(negedge clk);
            naive = mmio_rdata_comb;                       // 若走 PS 优先 mux 会读到的值
            if (ext_rdata !== 32'h00AB_0009) bad++;
        end
        ps_sel = 1'b0;

        chk("B CPU read under PS collision: mismatches", bad, 0);
        chk("B naive (PS-priority) path would return idx37 level", naive, 32'h0000_02A5);
        $display("       (PS 优先 mux 那一拍 = 0x%08x = idx37 的 level；第二视图 = 0x00ab0009)",
                 naive);

        ps_read(7'd79, rdv);
        chk("B task word intact after collision", rdv, 32'h00AB_0009);

        case_done("B collision: CPU view is immune to the PS-priority mux");
    endtask

    /* =========================================================================
     * C：软核写 idx80 RV_ACK → PS 读得到
     * ====================================================================== */
    task automatic case_c_ack;
        case_err = 0;
        $display("---- C: CPU writes idx80 (RV_ACK) -> PS reads it ----");

        cpu_write(7'd80, 32'h0000_0009);
        ps_read(7'd80, rdv);
        chk("C PS reads ack", rdv, 32'h0000_0009);

        cpu_read(7'd80, rdv);
        chk("C CPU reads back its own ack", rdv, 32'h0000_0009);

        cpu_write(7'd80, 32'h0000_000A);
        ps_read(7'd80, rdv);
        chk("C PS reads updated ack", rdv, 32'h0000_000A);

        case_done("C RV_ACK: CPU write, PS read");
    endtask

    /* =========================================================================
     * D：写白名单 —— 只有 idx80 是新的 CPU 写权限
     * ====================================================================== */
    task automatic case_d_whitelist;
        logic [31:0] t0, a0;
        case_err = 0;
        $display("---- D: CPU write whitelist (only idx80 new; config writes stay PS-only) ----");

        ps_write(7'd79, 32'h0011_0003);
        ps_read(7'd80, a0);
        ps_read(7'd79, t0);

        /* 这些写必须**全部被丢弃**（rv_bridge 的 CPU 写 case 里没有它们） */
        cpu_write(7'd79, 32'hDEAD_BEEF);   // RV_TASK 是 PS 写，CPU 只能读
        cpu_write(7'd64, 32'h0000_0068);   // SAMPLE_PERIOD（采样率）
        cpu_write(7'd43, 32'h0000_0123);   // TRIG_TH（触发）
        cpu_write(7'd22, 32'h0000_00FF);   // AWG_CFG（DAC）

        ps_read(7'd79, rdv);
        chk("D idx79 unchanged after CPU writes", rdv, t0);
        ps_read(7'd80, rdv);
        chk("D idx80 unchanged after CPU writes", rdv, a0);

        /* 既有白名单项照旧：CPU 写 idx55 必须真的改 featver（新加一条没顶掉老表） */
        cpu_write(7'd55, 32'h4654_0001);
        ps_read(7'd55, rdv);
        chk("D idx55 (existing CPU write) still works", rdv, 32'h4654_0001);

        /* idx56 是"+1 计数器"：写两次应该 +2（证明 case 分支没有串） */
        ps_read(7'd56, rdv);
        t0 = rdv;
        cpu_write(7'd56, 32'h0);
        cpu_write(7'd56, 32'h0);
        ps_read(7'd56, rdv);
        chk("D idx56 plseq +2", rdv, t0 + 2);

        case_done("D whitelist: only idx80 added, config writes still refused");
    endtask

    /* =========================================================================
     * E：既有窗口（idx16..20 / idx26..33）不受影响，且撞拍时也对
     * ====================================================================== */
    task automatic case_e_existing_windows;
        int i;
        int bad;
        int n0;
        case_err = 0;
        $display("---- E: existing CPU windows (rv_zip 26..33 / rv_deep 16..20) unchanged ----");

        /* rv_zip：idx26 tap 地址，CPU 写、两路都读得到 */
        cpu_write(7'd26, 32'h0000_0123);
        cpu_read(7'd26, rdv);
        chk("E rv_zip idx26 CPU view", rdv, 32'h0000_0123);
        ps_read(7'd26, rdv);
        chk("E rv_zip idx26 PS view", rdv, 32'h0000_0123);

        /* rv_zip idx31 CRC：CPU 写、两路读 */
        cpu_write(7'd31, 32'hC0FF_EE01);
        cpu_read(7'd31, rdv);
        chk("E rv_zip idx31 CPU view", rdv, 32'hC0FF_EE01);

        /* rv_deep：CPU 写 idx16 = 发一次读，地址必须送出去；idx17 读回 deep_rd_data */
        n0 = deep_rd_cnt;
        cpu_write(7'd16, 32'h0000_0042);
        @(negedge clk);
        chk("E rv_deep idx16 sent exactly one read", deep_rd_cnt - n0, 1);
        chk("E rv_deep last read address", rvdeep_rd_addr, 17'h00042);
        cpu_read(7'd17, rdv);
        chk("E rv_deep idx17 CPU view", rdv, 32'h0000_BEEF);

        /* 撞拍下这两个窗口也必须对（W7/J1 的历史判据） */
        bad = 0;
        for (i = 0; i < 8; i++) begin
            @(negedge clk);
            ps_sel = 1'b1; ps_we = 1'b0; ps_idx = 7'd37;
            cpu_idx = 7'd26;
            @(negedge clk);
            if (ext_rdata !== 32'h0000_0123) bad++;
        end
        ps_sel = 1'b0;
        chk("E rv_zip idx26 under PS collision: mismatches", bad, 0);

        bad = 0;
        for (i = 0; i < 8; i++) begin
            @(negedge clk);
            ps_sel = 1'b1; ps_we = 1'b0; ps_idx = 7'd37;
            cpu_idx = 7'd17;
            @(negedge clk);
            if (ext_rdata !== 32'h0000_BEEF) bad++;
        end
        ps_sel = 1'b0;
        chk("E rv_deep idx17 under PS collision: mismatches", bad, 0);

        case_done("E existing CPU windows still correct (also under PS collision)");
    endtask

    /* =========================================================================
     * F：idx81 RTL_CAPS 的 bit1
     * ====================================================================== */
    task automatic case_f_rtl_caps;
        case_err = 0;
        $display("---- F: idx81 RTL_CAPS bit1 = RV_TASK mailbox supported ----");

        ps_read(7'd81, rdv);
        $display("       (idx81 read = 0x%08x; T2 提交时 = 0x0000_0D03、T4 起 = 0x0000_0D0B、core_v21 = 0x0000_151F、core_v22 = 0x0000_163F、core_v23 = 0x0000_173F)", rdv);
        chk("F bit0 (deep trigopen)", (rdv >> 0) & 1, 1);
        chk("F bit1 (RV task mailbox)", (rdv >> 1) & 1, 1);
        /* ★ core_v21：核心号 20→21（bit2 = DEEP_FEED 同时置 1）；
         *   ★ core_v22：核心号 21→22，首次置 bit5 = ENV_TASK（task 4 预览包络）；
         *   ★ core_v23：核心号 22→23，task 4 支持任意 NS（k=step 1..8），能力位不变。 */
        chk("F core number [15:8]", (rdv >> 8) & 32'hFF, 23);
        chk("F bit2 (DEEP_FEED)", (rdv >> 2) & 1, 1);
        chk("F bit5 (ENV_TASK, task 4 preview envelope)", (rdv >> 5) & 1, 1);

        case_done("F RTL_CAPS bit1 set");
    endtask

    /* =========================================================================
     * G（T4）：软核读口扩展 —— idx≥64 只读白名单
     *   允许的读得到（64/65/70/81，且在 PS 撞拍时也对）；
     *   不在表里的恒 0（**不是**邻居寄存器的值：idx72 在 PS 侧明明是 0x0003E800）。
     * ====================================================================== */
    task automatic case_g_cpu_read_table;
        int i;
        int bad;
        case_err = 0;
        $display("---- G: CPU read whitelist for idx>=64 (64/65/70/81; others read 0) ----");

        /* idx64 SAMPLE_PERIOD：读得到，且跟着 PS 写（只读视图，不是固化常量） */
        cpu_read(7'd64, rdv);
        chk("G idx64 (period reset 312) via CPU view", rdv, 32'h0000_0138);
        ps_write(7'd64, 32'h0000_01F4);          // 500 拍
        cpu_read(7'd64, rdv);
        chk("G idx64 follows the PS write (500)", rdv, 32'h0000_01F4);

        /* idx65 DEEP_CTL 读视图 {done, armed, cfg_err}：本台把 done 钉成 1 */
        cpu_read(7'd65, rdv);
        chk("G idx65 deep state via CPU view (done=1)", rdv, 32'h0000_0004);

        /* idx70 DEEP_ST {trig_ptr[15:0], depth[15:0]} = {7, 0x18} */
        cpu_read(7'd70, rdv);
        chk("G idx70 DEEP_ST via CPU view", rdv, 32'h0007_0018);

        /* idx81 RTL_CAPS：T4 起 bit3 也置 1；core_v14 把 core 号从 13 升到 14
         * （core_v21 是 21 = 0x0000_151F；core_v22 是 22 = 0x0000_163F；
         *   core_v23 现在是 23 = 0x0000_173F：核心号 22→23，能力位一个没变） */
        cpu_read(7'd81, rdv);
        $display("       (idx81 via CPU view = 0x%08x; core_v23 整字 = 0x0000_173F)", rdv);
        chk("G idx81 RTL_CAPS via CPU view", rdv, 32'h0000_173F);
        chk("G bit3 = CPU read port extended", (rdv >> 3) & 1, 1);
        /* ★ core_v21：bit2 从"IROM R14（一直没做、恒 0）"改给 DEEP_FEED（深存储写使能解耦）。
         *   固件按 0x4 探这一位，位号是固件侧定死的。 */
        chk("G bit2 = 1 (DEEP_FEED, core_v21)", (rdv >> 2) & 1, 1);
        /* ★ core_v22 起：bit5 = ENV_TASK（固件按 0x20 探；core_v23 保持不变）。 */
        chk("G bit5 = 1 (ENV_TASK, core_v22+)", (rdv >> 5) & 1, 1);
        chk("G bit4 = 1 (mailbox CPU-reachable, core_v15)", (rdv >> 4) & 1, 1);

        /* 不在表里的 idx≥64：恒 0，且**不是**邻居的值 */
        ps_read(7'd72, rdv);
        chk("G PS view idx72 BODE_CFG is nonzero", rdv, 32'h0003_E800);
        cpu_read(7'd72, rdv);
        chk("G idx72 NOT in the CPU table -> 0 (not the neighbour)", rdv, 32'h0000_0000);
        cpu_read(7'd82, rdv);
        chk("G idx82 (unused) -> 0", rdv, 32'h0000_0000);
        cpu_read(7'd127, rdv);
        chk("G idx127 (top of 7-bit space) -> 0", rdv, 32'h0000_0000);

        /* 撞拍：PS 在发 idx72 事务时，软核读 idx64 仍必须是 500 */
        bad = 0;
        for (i = 0; i < 8; i++) begin
            @(negedge clk);
            ps_sel = 1'b1; ps_we = 1'b0; ps_idx = 7'd72;
            cpu_idx = 7'd64;
            @(negedge clk);
            if (ext_rdata !== 32'h0000_01F4) bad++;
        end
        ps_sel = 1'b0;
        chk("G idx64 under PS collision: mismatches", bad, 0);

        /* 两张表按位或不能互相踩：idx79 仍来自 rv_bridge 的表 */
        ps_write(7'd79, 32'h00CD_000B);
        cpu_read(7'd79, rdv);
        chk("G idx79 still from rv_bridge's table", rdv, 32'h00CD_000B);

        case_done("G CPU read whitelist (idx>=64) works and defaults to 0");
    endtask

    /* ================================ 主流程 ================================ */
    initial begin
        $display("================================================================");
        $display(" tb_rv_task : RV_TASK/RV_ACK mailbox + second read view (board wiring)");
        $display("================================================================");

        repeat (6) @(negedge clk);
        rst = 1'b0;
        repeat (4) @(negedge clk);

        case_a_task_delivery();
        case_b_collision();
        case_c_ack();
        case_d_whitelist();
        case_e_existing_windows();
        case_f_rtl_caps();
        case_g_cpu_read_table();

        $display("");
        $display("==================================================================");
        $display("== RESULT: %0d pass / %0d fail ==", pass_cnt, fail_cnt);
        $display("==================================================================");
        if (fail_cnt != 0) $fatal(1, "tb_rv_task: %0d case(s) FAILED", fail_cnt);
        $finish;
    end

    initial begin
        #2_000_000;
        $display("== RESULT: TIMEOUT ==");
        $fatal(1, "tb_rv_task: timeout (2 ms sim time)");
    end

endmodule
