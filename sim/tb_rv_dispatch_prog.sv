// SPDX-License-Identifier: Apache-2.0
`timescale 1ns / 1ps

/* =============================================================================
 * sim/tb_rv_dispatch_prog.sv — D1 常驻分派器镜像的端到端仿真（门禁项）
 * -----------------------------------------------------------------------------
 * 真 myCPU（`-I rtl` + rtl\*.sv）+ 整块 board_top + 真 board/rv_bridge.sv
 * （idx79/80 邮箱 + idx55..63 发布口 + IROM 写窗口）+ 真 board/rv_deep.sv
 * （idx16..20）+ 行为模型 idx26..33（rv_zip 的 tap/结果面，**含 tap_ready/
 * tap_busy 门控**，照 board/rv_zip.sv:224-304 的门控语义写，不是"随便收"）。
 * 只跑一个镜像：sim/prog_dispatch.hex（1280 字），**装载一次**、之后靠写
 * idx79 一个任务字切功能。
 *
 * 为什么这个台子必须存在
 * ----------------------
 * v1.3.2 的 core_v13 只做了寄存器面（idx79/80 + 软核第二读视图），固件到今天
 * 还是 `HOLD=1` + 重灌 IROM。这个台子就是"写 1 字换功能"的软件半边唯一硬证据：
 * 真 CPU、真总线、真邮箱 RTL，IROM 只写一次，ACK 按契约出现，两次 RVZ 输出逐位
 * 相同，深包络的 n 是**运行时**从任务字拿的。
 *
 * 契约（软核侧实现；固件按同一张表读）
 * -----------------------------------
 *   idx79 RV_TASK（PS 写 / 软核读第二视图）
 *     [15:0]  task id  0x0001 RVZ / 0x0002 深包络 / 0x0003 FEATX /
 *             0x0004 预览包络 ENV（v1.16.0）/ 0x0000 空闲
 *     [23:16] epoch    PS 每次请求 +1（8 位回绕）—— 用来区分"同一任务的两次请求"
 *     [31:24] k = n/1024（1..128，深包络用）/ step = n/128（1..8，预览包络 ENV 用）；
 *             RVZ/FEATX/空闲必须 0
 *   idx80 RV_ACK（软核写 / PS 读）
 *     [15:0]  认下的 task id        [23:16] 回显 epoch
 *     [24] busy  [25] done  [26] err   [31:27] 恒 0
 *   顺序：认下 → {epoch, task, busy=1}；跑完 → {epoch, task, done=1}；
 *         未知 task 或非法 k → {epoch, task, err=1}（不跑任何体）。
 *   去重：比**整个 32 位**任务字 ⇒ 同 task **同 epoch** 才是重复；
 *         **同 task 新 epoch 必须重跑**（否则 PS 拿到上一轮的旧桶）。
 *
 * 钉住的 7 件事（D2 的 1..6 + 新契约）
 * -----------------------------------
 *  1. **装载一次**：IROM 上电内容 = 0（TB 先清零）；`rv_bridge` 的 idx60/61/62
 *     窗口在 HOLD 期间**一次性**灌 1280 字 + 头字（= RVLOAD 的动作），TB 记账
 *     `n_irom_we == 1281`，此后再无一次窗口写；HOLD 只上升过 1 次。
 *  2. **切 3 次**：task=1(RVZ, epoch1) → 逐字比对 sim/zip_ref.hex（112 字）+ CRC；
 *     task=2(k=3, epoch2) → 逐点比对 sim/deep_env_ref.hex 第 0..1023 行
 *     （ramp n=3072/G=3）+ 真 rv_deep 的 idx19 done；task=1(epoch3) 再来 →
 *     与第一次 RVZ 输出**逐位相同**。
 *  3. **没有复位**：
 *       · idx56 PLSEQ：分派器每圈轮询写一次、rv_bridge 硬件 +1，三次切换前后
 *         **连续增长**（TB 全程采样，回落一次就红）；
 *       · 分派器的身份发布（idx55/57/59）只在**启动时**执行一次 —— TB 数 CPU 对
 *         这三号的写次数，必须各为 1。CPU 一旦重启（HOLD/复位），它会把这三条
 *         重跑一遍 ⇒ 计数变 2。这是比"计数器"更硬的"没重启"证据。
 *  4. **去重 / 重请求**：同 task 同 epoch 重写 ⇒ 不许跑（done 计数、idx29 push、
 *     ACK 全不动）；**同 task 新 epoch ⇒ 必须跑第二遍**（done 计数 +1、push +112）。
 *  5. **不认识的 task / 非法 k**：task=7、深包络 k=0、深包络 k=129、RVZ k=2、
 *     ENV k=0、ENV k=9 ⇒ ACK[26]=1、id/epoch 原样回显、busy=done=0，任何功能体都不跑。
 *  6. **切换延迟**：PS 写 idx79 → ACK{task, epoch, busy=1}（认下）≤ 36324 拍
 *     （1 ms @ 36.324 MHz）。★ 同时照实打印"干活耗时"（认下 → done）：RVZ 与
 *     深包络的函数体本身是毫秒量级，所以"id+epoch 对上 && busy=0"对它们**不可能**
 *     在 1 ms 内 —— 那是干活时间，不是切换机制。两个数分开报，不混。
 *     ★★ K.3（2026-12-07）：单点值（"切换1 认下 40 拍"）说明不了抖动，而板级只能
 *     到 1 ms 分辨率 —— 这台子的这组统计是**唯一**能给出 µs 级切换延迟的地方。
 *     所以每次"认下"都记一次拍数（写 idx79 → ACK 首条 busy/done，见下面的
 *     `tw_armed/lat_*` 记账块），收尾多打一行：
 *         # LAT ack: n=<k> min=<a> mean=<b> max=<c> (cycles)  @ 36.326 MHz => ...
 *     均值 = 总和/个数（整数拍），µs 按 1e6/36.326e6 的比例算到 0.01 µs。
 *     ★ 这行是**统计**，不是判据：判据仍然是上面那条"≤ 1 ms"，75 条一条不少。
 *  7. **n 是运行时值**：深包络 k=3（n=3072）与 k=1（n=1024）各跑一次，分别比对
 *     两套不同的参考桶 ⇒ n 不是被烤进镜像的常量（否则第二次必红）。
 *  8. **v1.16.0 task 4（ENV 预览包络，P1b 起支持任意 NS）**：PS 先 arm idx32，再投
 *     {k=step,epoch,task=4}（step = n/128 = 1..8）。body_env 按 s4=step 读冻结 tap
 *     帧的前 128*step 个样本（桶 p = [p*step, p*step+step)）→ 128 字 `(max<<16)|min`
 *     （12 位码）→ idx29 推 128 字 → idx30=128 发布（res_done=1/tap_busy=0）。
 *     台子跑 step=8（n=1024）、step=4（n=512）、step=1（n=128）三档：128 桶逐桶 ==
 *     TB 独立参考、且 step=4/1 与 step=8 的结果不同（证明 step 是运行时输入）；
 *     同 {task=4,epoch=12,k=8} 重写不重跑，新 epoch 必须再跑一遍；
 *     ENV 带 k=0 / k=9（step 越界）→ err ACK 且不跑任何体。
 *
 * 另外顺手钉住（便宜且有价值）：
 *   · **PS 撞拍 idx79**：PS 视图（rd_idx）钉成 idx37 时，软核读 idx79 必须仍拿到
 *     任务字（走 rv_bridge 的 cpu_rd_idx/cpu_rd_data 第二视图）。
 *   · 深包络的 idx30 发布**被 tap_busy 门控丢掉**（真板 rv_zip.sv:292 的行为，
 *     不是失败）：深包络的完成信号是 idx19 + ACK done。
 *   · ACK[31:27] 全程恒 0。
 *
 * 跑法（仓库根目录，`-I rtl` 必需：board_top.sv 里 include "para.sv"）：
 *   iverilog -g2012 -I rtl -s tb_rv_dispatch_prog -o %TEMP%\t.vvp ^
 *       sim/tb_rv_dispatch_prog.sv board/board_top.sv board/rv_bridge.sv ^
 *       board/rv_deep.sv board/rec_mmio.sv board/axil_slave.sv board/soc_bus.sv ^
 *       board/sync_mem.sv board/sync_mem_dp.sv board/dram_shared.sv ^
 *       board/reset_sync.sv board/ps_ctrl.sv board/uart_tx.sv board/uart_rx.sv ^
 *       board/trigger_unit.sv board/awg_dds.sv board/dac0832.sv ^
 *       board/xadc_sampler.sv board/boot_loader.sv rtl\*.sv
 *   vvp %TEMP%\t.vvp        # 工作目录 = 仓库根（$readmemh 用相对路径）
 * ============================================================================= */

module tb_rv_dispatch_prog;

    localparam int IROM_WORDS   = 16384;
    localparam int IMAGE_WORDS  = 1280;          // sim/prog_dispatch.hex
    localparam int HDR_WORD     = 16368;         // {16'hA55A, words}
    localparam int BUCKETS      = 1024;
    localparam int DEEP_WORDS   = 131072;
    localparam int N_DEEP_REF   = 5120;          // 5 vectors x 1024 (0..1023 used)
    localparam int N_ZIP_REF    = 112;           // tri100 v2 stream = 112 words
    localparam int LAT_LIMIT    = 36324;         // 1 ms @ 36.324 MHz
    localparam int JOB_LIMIT    = 400000;        // 8 ms 兜底（深包络 n=3072 约 2 ms）
    localparam int TMO_NS       = 200_000_000;   // 整场 200 ms 兜底

    localparam logic [31:0] FEATVER_DISP = 32'h4654_0003; // 常驻分派器镜像
    localparam logic [31:0] RV_MAGIC     = 32'h5343_4F50; // "SCOP"
    localparam logic [31:0] ZIP_VER      = 32'h525A_0001;

    localparam logic [15:0] TASK_IDLE    = 16'h0000;
    localparam logic [15:0] TASK_ZIP     = 16'h0001;
    localparam logic [15:0] TASK_DEEP    = 16'h0002;
    localparam logic [15:0] TASK_FEATX   = 16'h0003;    // v1.13.0 / M.3
    localparam logic [15:0] TASK_ENV     = 16'h0004;    // v1.16.0: preview envelope

    // idx80 RV_ACK bits
    localparam logic [31:0] ACK_BUSY = 32'h0100_0000;    // bit24
    localparam logic [31:0] ACK_DONE = 32'h0200_0000;    // bit25
    localparam logic [31:0] ACK_ERR  = 32'h0400_0000;    // bit26
    localparam int          ACK_EP_SHIFT = 16;

    logic clk = 1'b0;
    logic rstn = 1'b0;
    logic rv_rst = 1'b1;              // rv_bridge 单独先出复位（窗口要用它）
    always #10 clk = ~clk;            // 50 MHz（判据按拍数，与主频无关）

    integer pass_cnt = 0;
    integer fail_cnt = 0;
    integer i, k, a;
    logic [31:0] dat, dat2;

    task automatic check(input string what, input bit cond);
        begin
            if (cond) begin
                pass_cnt = pass_cnt + 1;
                $display("[PASS] %s", what);
            end else begin
                fail_cnt = fail_cnt + 1;
                $display("[FAIL] %s", what);
            end
        end
    endtask

    /* =========================================================================
     * board_top：EXT_MMIO=1，IROM 初值文件留空（"上电内容 = 0"由 TB 写，
     * 镜像由下面的 RVLOAD 动作灌进去 —— 这样"装载一次"才是真的）
     * ====================================================================== */
    logic        ext_we;
    logic [6:0]  ext_idx;
    logic [31:0] ext_wdata, ext_rdata;

    logic        cpu_hold;
    logic        irom_we, irom_rd;
    logic [31:0] irom_addr, irom_wdata, irom_rdata;
    logic [31:0] rv_rd_data;                 // rv_bridge 的 PS 读口

    logic        ps_we = 1'b0;
    logic [6:0]  ps_idx = 7'd0;
    logic [31:0] ps_wdata = 32'd0;

    logic        ps_task_rd = 1'b0;
    logic [6:0]  ps_task_idx = 7'd0;

    board_top #(
        .IROM_WORDS   (IROM_WORDS),
        .DRAM_WORDS   (32768),
        .IROM_INIT    (""),
        .IROM_BOOT    (0),
        .AXIL_EN      (0),
        .EXT_MMIO     (1),
        .PS_HOLD_INIT (1'b0)
    ) u_board (
        .sys_clk   (clk),
        .btn_rst_n (rstn),
        .uart_rx   (1'b1),
        .uart_tx   (),
        .led       (),
        .irq_ps    (),
        .axil_aclk    (clk),
        .axil_aresetn (rstn),
        .s_axil_awaddr (32'b0), .s_axil_awprot (3'b0),
        .s_axil_awvalid(1'b0),  .s_axil_awready(),
        .s_axil_wdata  (32'b0), .s_axil_wstrb (4'b0),
        .s_axil_wvalid (1'b0),  .s_axil_wready(),
        .s_axil_bresp  (),      .s_axil_bvalid(),
        .s_axil_bready (1'b0),
        .s_axil_araddr (32'b0), .s_axil_arprot (3'b0),
        .s_axil_arvalid(1'b0),  .s_axil_arready(),
        .s_axil_rdata  (),      .s_axil_rresp (),
        .s_axil_rvalid (),      .s_axil_rready (1'b0),
        .ext_we    (ext_we),
        .ext_idx   (ext_idx),
        .ext_wdata (ext_wdata),
        .ext_rdata (ext_rdata),
        .cpu_hold        (cpu_hold),
        .irom_win_we     (irom_we),
        .irom_win_addr   (irom_addr),
        .irom_win_wdata  (irom_wdata),
        .irom_win_rd     (irom_rd),
        .irom_win_rdata  (irom_rdata)
    );

    /* ---- 软核桥（真 RTL）：idx79 RV_TASK / idx80 RV_ACK / 发布口 / IROM 窗口 ---- */
    logic [31:0] rv_cpu_rd_data;             // ★ idx79/80 的第二读视图

    rv_bridge u_rv (
        .clk         (clk),
        .rst         (rv_rst),
        .rd_idx      (rd_idx),
        .rd_data     (rv_rd_data),
        .cpu_rd_idx  (ext_idx),
        .cpu_rd_data (rv_cpu_rd_data),
        .ps_we       (ps_we),
        .ps_idx      (ps_idx),
        .ps_wdata    (ps_wdata),
        .cpu_we      (ext_we),
        .cpu_idx     (ext_idx),
        .cpu_wdata   (ext_wdata),
        .irom_we     (irom_we),
        .irom_addr   (irom_addr),
        .irom_wdata  (irom_wdata),
        .irom_rd     (irom_rd),
        .irom_rdata  (irom_rdata),
        .cpu_hold    (cpu_hold)
    );

    /* =========================================================================
     * deep_mem 行为模型（1R1W 读半，时序同 board/deep_mem.sv:261-268）
     * ====================================================================== */
    logic [15:0] deep_mem [0:DEEP_WORDS-1];
    logic [16:0] deep_rd_addr;
    logic        deep_rd_en;
    logic [15:0] deep_rd_data;

    always_ff @(posedge clk) begin
        if (!rstn) deep_rd_data <= 16'd0;
        else if (deep_rd_en) deep_rd_data <= deep_mem[deep_rd_addr];
    end

    /* =========================================================================
     * 真 board/rv_deep.sv（idx16..20）
     * ====================================================================== */
    logic [6:0]  rd_idx;                     // PS 视图（真板 = mmio_idx，PS 优先）
    logic [31:0] rv_deep_rd_data;
    logic [31:0] rv_deep_cpu_rd_data;

    rv_deep u_deep (
        .clk          (clk),
        .rst          (~rstn),
        .rd_idx       (rd_idx),
        .rd_data      (rv_deep_rd_data),
        .cpu_rd_idx   (ext_idx),
        .cpu_rd_data  (rv_deep_cpu_rd_data),
        .ps_we        (ps_we),
        .ps_idx       (ps_idx),
        .ps_wdata     (ps_wdata),
        .cpu_we       (ext_we),
        .cpu_idx      (ext_idx),
        .cpu_wdata    (ext_wdata),
        .deep_rd_en   (deep_rd_en),
        .deep_rd_addr (deep_rd_addr),
        .deep_rd_data (deep_rd_data),
        .deep_cfg_err (1'b0)
    );

    /* =========================================================================
     * idx26..33 行为模型：rv_zip 的 tap 双缓冲 + 结果区 + 寄存器面
     * -------------------------------------------------------------------------
     * 门控**照真 RTL**（board/rv_zip.sv:224-304）：
     *   · PS 写 idx32  ⇒ tap_ready=1（"武装一帧"；真 RTL 要录满 1024 个弹出样本，
     *     这里把"录满"压成一次武装）
     *   · CPU 写 idx28 ⇒ res_wptr=0；**只有 tap_ready=1 时**才 tap_ready<=0、
     *                    tap_busy<=1（真 RTL 靠这条防误启动）
     *   · CPU 写 idx30 && tap_busy ⇒ res_len/res_done=1/pub_cnt++/tap_busy<=0
     *                    （深包络不 arm tap ⇒ 这一写被丢掉）
     *   · PS 写 idx30（应答）⇒ res_done<=0、tap_ready<=0
     * ====================================================================== */
    logic [15:0] tap [0:1023];               // tap = tri100 向量 << 4
    logic [31:0] res_mem [0:1023];
    logic [9:0]  tap_addr, res_wptr, res_rd;
    logic [15:0] res_len;
    logic [31:0] res_crc;
    logic        tap_ready, tap_busy, res_done, res_err, tap_drop;
    logic [7:0]  pub_cnt;
    logic [15:0] tap_seq;

    logic [31:0] zip_st;
    logic [31:0] zip_cpu_rd_data;

    always_comb zip_st = {tap_seq, pub_cnt, 4'h0, tap_drop, res_err, res_done, tap_ready};

    always_ff @(posedge clk) begin
        if (!rstn) begin
            tap_addr  <= 10'd0;
            res_wptr  <= 11'd0;
            res_rd    <= 10'd0;
            res_len   <= 16'd0;
            res_crc   <= 32'd0;
            tap_ready <= 1'b0;
            tap_busy  <= 1'b0;
            res_done  <= 1'b0;
            res_err   <= 1'b0;
            tap_drop  <= 1'b0;
            pub_cnt   <= 8'd0;
            tap_seq   <= 16'h0;
        end else begin
            /* ---- PS 写 idx32：武装一帧 ---- */
            if (ps_we && (ps_idx == 7'd32)) begin
                if (!tap_ready && !tap_busy) begin
                    tap_ready <= 1'b1;
                    tap_seq   <= 16'hBEEF;
                end else begin
                    tap_drop <= 1'b1;
                end
            end
            /* ---- PS 写 idx28：结果区读地址 ---- */
            if (ps_we && (ps_idx == 7'd28)) res_rd <= ps_wdata[9:0];
            /* ---- PS 写 idx30：应答，清 res_done ---- */
            if (ps_we && (ps_idx == 7'd30)) begin
                res_done  <= 1'b0;
                tap_ready <= 1'b0;
            end
            if (ext_we) begin
                case (ext_idx)
                    7'd26: tap_addr <= ext_wdata[9:0];
                    7'd28: begin
                        res_wptr <= 11'd0;
                        if (tap_ready) begin      // ★ 只有真的冻了一帧才受理
                            tap_ready <= 1'b0;
                            tap_busy  <= 1'b1;
                        end
                        res_err <= 1'b0;
                    end
                    7'd29: begin
                        if (res_wptr < 11'd1024) begin
                            res_mem[res_wptr[9:0]] <= ext_wdata;
                            res_wptr <= res_wptr + 11'd1;
                        end else begin
                            res_err <= 1'b1;
                        end
                    end
                    7'd30: begin
                        if (tap_busy) begin       // ★ 真 RTL：`&& tap_busy`
                            res_len  <= ext_wdata[15:0];
                            res_done <= 1'b1;
                            res_err  <= 1'b0;
                            pub_cnt  <= pub_cnt + 8'd1;
                            tap_busy <= 1'b0;
                        end
                    end
                    7'd31: res_crc <= ext_wdata;
                    default: ;
                endcase
            end
        end
    end

    function automatic [31:0] zip_cpu_view(input [6:0] idx);
        begin
            zip_cpu_view = 32'b0;
            case (idx)
                7'd26: zip_cpu_view = {22'b0, tap_addr};
                7'd27: zip_cpu_view = {16'b0, tap[tap_addr]};
                7'd28: zip_cpu_view = {21'b0, res_wptr};
                7'd29: zip_cpu_view = res_mem[res_rd];
                7'd30: zip_cpu_view = {16'b0, res_len};
                7'd31: zip_cpu_view = res_crc;
                7'd32: zip_cpu_view = zip_st;
                7'd33: zip_cpu_view = ZIP_VER;
                default: zip_cpu_view = 32'b0;
            endcase
        end
    endfunction

    /* =========================================================================
     * 板级两主读 mux（照 board_top_ps_rec.sv:325-336 的形状，区间互斥）
     *   16..20 -> rv_deep 的 **cpu 视图**      26..33 -> rv_zip 的 cpu 视图
     *   79..80 -> rv_bridge 的 **cpu 视图**     其它    -> rv_bridge 的 PS 视图
     * ====================================================================== */
    always_comb begin
        if ((ext_idx >= 7'd16) && (ext_idx <= 7'd20))
            ext_rdata = rv_deep_cpu_rd_data;
        else if ((ext_idx >= 7'd26) && (ext_idx <= 7'd33))
            ext_rdata = zip_cpu_view(ext_idx);
        else if ((ext_idx >= 7'd79) && (ext_idx <= 7'd80))
            ext_rdata = rv_cpu_rd_data;
        else
            ext_rdata = rv_rd_data;
    end

    /* ---- ★ PS 撞拍发生器：steal_on 时 PS 视图钉成 idx37（PS 优先 mux） ---- */
    logic        steal_on = 1'b0;
    logic [31:0] steal_reads, steal_bad;
    logic [31:0] steal_cpu_data, steal_ps_data, steal_task;
    logic        steal_captured = 1'b0;

    assign rd_idx = steal_on ? 7'd37
                             : (ps_task_rd ? ps_task_idx : ext_idx);

    /* =========================================================================
     * 记账 / 监视器
     * ====================================================================== */
    logic [31:0] cyc;
    logic        cpu_hold_q = 1'b0;
    logic [31:0] n_hold_rise;                // cpu_hold 0->1 次数（必须 == 1）
    logic [31:0] n_irom_we;                  // idx62 窗口写次数（装载后必须不变）
    logic [31:0] n_poll79;                   // CPU 读 idx79 的次数
    logic [31:0] n_dp_done;                  // CPU 写 idx19.bit0 次数
    logic [31:0] n_push29, n_pub30;          // CPU 写 idx29 / 被受理的 idx30
    logic [31:0] n_w28;                      // CPU 写 idx28 次数（取走帧次数）
    logic [31:0] n_feat_wr, n_magic_wr, n_words_wr;  // 身份发布次数（必须各 1）
    logic [31:0] n_read13c;                  // CPU 读 0x1000_013C（=idx79 的地址）次数
    logic [31:0] n_alias15;                  // 其中被板级译码别名成 idx15 的次数
    logic [31:0] ack_q;
    logic [31:0] n_ack_ev;                   // ack_r 变化次数
    logic [31:0] n_done_ev;                  // ACK[25] 0->1 次数（跑完次数）
    logic [31:0] ack_resv_bad;               // ACK[31:27] 非 0 的次数
    logic [31:0] pl_prev, plseq_bad;         // idx56 回落次数（必须 0）

    /* ★★ K.3：每次"认下"的切换延迟统计（写 idx79 → ACK 首条 busy/done）
     * -------------------------------------------------------------------------
     * 为什么要有它：原来"认下 40 拍"只是**一个采样点**（文档里记的 4 个切换点是
     *   37..42 拍），而板级只能到 1 ms 分辨率（差 3 个数量级）。这组统计就是 µs 级
     *   数字的唯一来源。
     * 口径（与既有的 cyc_ack 同源，所以每个事件都能跟那 4 条判据里的数逐个对上）：
     *   · 起点：PS 真的把任务字写进 idx79 的那一拍（`ps_we && ps_idx==79`），
     *     时间戳取 `cyc`，与 send_task 里 `t0 = cyc` 是**同一个值**；
     *   · 终点：这次写之后 ACK 的**第一条** busy=1 或 done=1 的 ACK
     *     （= 分派器"认下来了"；done=1 只在任务瞬间完成时才会是首条）；
     *   · 去重/非法请求的 err ACK、空闲 task=0 的 ACK=0 都**不是**认下 ⇒ 不采样
     *     （它们没有 busy/done，分派器没有"接下"任何功能体）；
     *   · 采样后撤臂，同一个任务后续的 done 事件不会再记一次（那是干活耗时）。
     * ★ 不新增判据：这里只统计，绿色的还是原来那 75 条（不要为了这行改判据）。 */
    logic        tw_armed;                   // 已写 idx79、还没看到首条 busy/done
    logic [31:0] tw_cyc;                     // 那次写的 cyc 时间戳（= send_task 的 t0）
    integer      lat_n;                      // 采样个数 k
    integer      lat_min;                    // 最小拍数
    integer      lat_max;                    // 最大拍数
    integer      lat_sum;                    // 拍数总和（均值 = 总和/个数，整数）
    integer      lat_mean;                   // lat_sum / lat_n（收尾时算一次）

    always @(posedge clk) begin
        if (!rstn) begin
            cyc          <= 32'd0;
            cpu_hold_q   <= 1'b0;
            n_hold_rise  <= 32'd0;
            n_irom_we    <= 32'd0;
            n_poll79     <= 32'd0;
            n_dp_done    <= 32'd0;
            n_push29     <= 32'd0;
            n_pub30      <= 32'd0;
            n_w28        <= 32'd0;
            n_feat_wr    <= 32'd0;
            n_magic_wr   <= 32'd0;
            n_words_wr   <= 32'd0;
            n_read13c    <= 32'd0;
            n_alias15    <= 32'd0;
            ack_q        <= 32'd0;
            n_ack_ev     <= 32'd0;
            n_done_ev    <= 32'd0;
            ack_resv_bad <= 32'd0;
            pl_prev      <= 32'd0;
            plseq_bad    <= 32'd0;
            /* K.3：延迟统计清零。min 用 "比任何拍数都大" 的哨兵起头，
             * 第一次采样会把它顶掉（lat_n==0 时无条件赋 min/max）。 */
            tw_armed     <= 1'b0;
            tw_cyc       <= 32'd0;
            lat_n        <= 0;
            lat_min      <= 32'h7FFF_FFFF;
            lat_max      <= 0;
            lat_sum      <= 0;
            lat_mean     <= 0;
            steal_reads  <= 32'd0;
            steal_bad    <= 32'd0;
            steal_captured <= 1'b0;
        end else begin
            cyc <= cyc + 32'd1;

            /* ---- HOLD 上升沿 ---- */
            cpu_hold_q <= cpu_hold;
            if (cpu_hold && !cpu_hold_q) n_hold_rise <= n_hold_rise + 32'd1;

            /* ---- IROM 窗口写 ---- */
            if (irom_we) n_irom_we <= n_irom_we + 32'd1;

            /* ---- CPU 侧 MMIO 动作 ---- */
            if (ext_we) begin
                case (ext_idx)
                    7'd19: if (ext_wdata[0]) n_dp_done <= n_dp_done + 32'd1;
                    7'd28: n_w28 <= n_w28 + 32'd1;
                    7'd29: n_push29 <= n_push29 + 32'd1;
                    7'd30: if (tap_busy) n_pub30 <= n_pub30 + 32'd1;
                    7'd55: n_feat_wr  <= n_feat_wr  + 32'd1;
                    7'd57: n_magic_wr <= n_magic_wr + 32'd1;
                    7'd59: n_words_wr <= n_words_wr + 32'd1;
                    default: ;
                endcase
            end
            if (u_board.perip_ren && u_board.bus_hit_mmio &&
                (u_board.bus_mmio_idx == 7'd79)) begin
                n_poll79 <= n_poll79 + 32'd1;
                /* 撞拍：PS 视图 = idx37，CPU 必须仍拿到任务字 */
                if (steal_on) begin
                    steal_reads <= steal_reads + 32'd1;
                    if (u_board.perip_rdata !== u_rv.task_r) begin
                        steal_bad <= steal_bad + 32'd1;
                        if (!steal_captured) begin
                            steal_captured <= 1'b1;
                            steal_cpu_data <= u_board.perip_rdata;
                            steal_ps_data  <= rv_rd_data;
                            steal_task     <= u_rv.task_r;
                        end
                    end
                end
            end
            /* ★ 证据探针：CPU 真的在读 0x1000_013C 吗？板级给它的是什么号？
             *   现位流（core_v13）里 soc_bus 的 mmio_idx 只有 6 位，
             *   0x1000_013C 被别名成 idx15（CLINT MTIMECMPH）⇒ 读回 0，
             *   rv_bridge 的 cpu_rd_idx 永远是 15，第二读视图不成立。 */
            if (u_board.perip_ren && u_board.bus_hit_mmio &&
                (u_board.perip_addr == 32'h1000_013C)) begin
                n_read13c <= n_read13c + 32'd1;
                if (u_board.bus_mmio_idx == 7'd15) n_alias15 <= n_alias15 + 32'd1;
            end

            /* ---- ACK 事件 ---- */
            ack_q <= u_rv.ack_r;
            if (u_rv.ack_r !== ack_q) begin
                n_ack_ev <= n_ack_ev + 32'd1;
                if (u_rv.ack_r[25] && !ack_q[25]) n_done_ev <= n_done_ev + 32'd1;
                if (u_rv.ack_r[31:27] != 5'd0) begin
                    ack_resv_bad <= ack_resv_bad + 32'd1;
                    $display("       [mon] ACK[31:27] 不是 0: 0x%08x", u_rv.ack_r);
                end
                /* ---- ★ K.3：本次 ACK 是"认下"吗？是就记一拍数 ----
                 * 只有"刚写过 idx79 且还没等到首条响应" + "ACK 带 busy 或 done"
                 * 才算；err（去重拒绝/非法任务）与空闲 task=0 的 ACK=0 都不算。
                 * `cyc - tw_cyc` 与 wait_ack 里的 `cyc - t0` 是同一口径。 */
                if (tw_armed && (u_rv.ack_r[24] || u_rv.ack_r[25])) begin
                    lat_n   <= lat_n + 1;
                    lat_sum <= lat_sum + (cyc - tw_cyc);
                    if ((lat_n == 0) || ((cyc - tw_cyc) < lat_min))
                        lat_min <= cyc - tw_cyc;
                    if ((lat_n == 0) || ((cyc - tw_cyc) > lat_max))
                        lat_max <= cyc - tw_cyc;
                    tw_armed <= 1'b0;
                end
            end

            /* ---- ★ K.3：PS 写 idx79 → 起一次延迟计时（时间戳与 send_task 的 t0 同源）---- */
            if (ps_we && (ps_idx == 7'd79)) begin
                tw_armed <= 1'b1;
                tw_cyc   <= cyc;
            end

            /* ---- idx56 PLSEQ：只许增不许减 ---- */
            if ((cyc[7:0] == 8'd0)) begin
                if (u_rv.plseq_r < pl_prev) plseq_bad <= plseq_bad + 32'd1;
                pl_prev <= u_rv.plseq_r;
            end
        end
    end

    /* =========================================================================
     * PS 侧访问任务（negedge 起、negedge 撤 —— 避开 posedge 竞争）
     * ====================================================================== */
    task automatic ps_write(input [6:0] idx, input [31:0] wd);
        begin
            @(negedge clk);
            ps_idx   = idx;
            ps_wdata = wd;
            ps_we    = 1'b1;
            @(negedge clk);
            ps_we    = 1'b0;
        end
    endtask

    function automatic [31:0] ps_view(input [6:0] idx);
        begin
            if ((idx >= 7'd16) && (idx <= 7'd20)) ps_view = rv_deep_rd_data;
            else if ((idx >= 7'd26) && (idx <= 7'd33)) ps_view = zip_cpu_view(idx);
            else ps_view = rv_rd_data;          // 55..63 / 79 / 80
        end
    endfunction

    task automatic ps_read(input [6:0] idx, output [31:0] d);
        begin
            @(negedge clk);
            ps_task_idx = idx;
            ps_task_rd  = 1'b1;
            @(negedge clk);
            d = ps_view(idx);
            ps_task_rd  = 1'b0;
        end
    endtask

    task automatic win_word(input [13:0] wa, input [31:0] wd);
        begin
            ps_write(7'd60, wd);
            ps_write(7'd61, {18'b0, wa});
            ps_write(7'd62, 32'h5);            // wr | HOLD
        end
    endtask

    /* =========================================================================
     * 任务字投递 + ACK 等待
     * ====================================================================== */
    function automatic [31:0] task_word(input [15:0] tid, input [7:0] ep,
                                        input [7:0] kk);
        task_word = {kk, ep, tid};             // [31:24] k, [23:16] epoch, [15:0] id
    endfunction

    task automatic send_task(input [31:0] word, output [31:0] t0);
        begin
            @(negedge clk);
            ps_idx   = 7'd79;
            ps_wdata = word;
            ps_we    = 1'b1;
            t0       = cyc;
            @(negedge clk);
            ps_we    = 1'b0;
        end
    endtask

    /* need_done=0: 认下（id+epoch 对上 && busy=1）
       need_done=1: 跑完（id+epoch 对上 && done=1 && busy=0） */
    task automatic wait_ack(input [15:0] tid, input [7:0] ep, input bit need_done,
                            input [31:0] t0, input integer limit,
                            output integer ncyc, output bit ok);
        begin
            ok   = 1'b0;
            ncyc = -1;
            while (!ok && ((cyc - t0) < limit)) begin
                @(posedge clk);
                if ((u_rv.ack_r[15:0] == tid) &&
                    (u_rv.ack_r[23:16] == {24'b0, ep}) &&
                    (need_done ? (u_rv.ack_r[25] && !u_rv.ack_r[24])
                               : (u_rv.ack_r[24] == 1'b1))) begin
                    ok   = 1'b1;
                    ncyc = cyc - t0;
                end
            end
            if (!ok) ncyc = cyc - t0;
        end
    endtask

    /* 等 err ACK（busy=0、done=0、err=1、id+epoch 回显） */
    task automatic wait_err(input [15:0] tid, input [7:0] ep,
                            input [31:0] t0, input integer limit,
                            output integer ncyc, output bit ok);
        begin
            ok   = 1'b0;
            ncyc = -1;
            while (!ok && ((cyc - t0) < limit)) begin
                @(posedge clk);
                if ((u_rv.ack_r[15:0] == tid) &&
                    (u_rv.ack_r[23:16] == {24'b0, ep}) &&
                    u_rv.ack_r[26]) begin
                    ok   = 1'b1;
                    ncyc = cyc - t0;
                end
            end
            if (!ok) ncyc = cyc - t0;
        end
    endtask

    /* 从结果字重算 CRC32（逐位，poly 0xEDB88320）—— 独立于软核的查表实现 */
    task automatic crc32_words(input integer cnt, output [31:0] crc);
        integer ii, bb, bitn;
        logic [31:0] c, w;
        begin
            c = 32'hFFFF_FFFF;
            for (ii = 0; ii < cnt; ii = ii + 1) begin
                w = ref_zip[ii];
                for (bb = 0; bb < 4; bb = bb + 1) begin
                    c = c ^ ((w >> (8 * bb)) & 32'hFF);
                    for (bitn = 0; bitn < 8; bitn = bitn + 1)
                        c = (c & 32'h1) ? ((c >> 1) ^ 32'hEDB8_8320) : (c >> 1);
                end
            end
            crc = c ^ 32'hFFFF_FFFF;
        end
    endtask

    /* =========================================================================
     * 数据：镜像 / 两套参考 / tap / 深记录内容
     * ====================================================================== */
    logic [31:0] img      [0:IMAGE_WORDS-1];
    logic [31:0] ref_deep [0:N_DEEP_REF-1];
    logic [31:0] ref_zip  [0:N_ZIP_REF-1];
    logic [31:0] ref_g1   [0:BUCKETS-1];     // 深包络 k=1 的参考（单样本桶）
    logic [31:0] res_featx [0:9];            // FEATX 结果区读回的十项（task 3）
    logic [31:0] ref_env  [0:127];           // ENV step=8 参考（task 4，n=1024）
    logic [31:0] ref_env4 [0:127];           // ENV step=4 参考（n=512）
    logic [31:0] ref_env1 [0:127];           // ENV step=1 参考（n=128）
    logic [15:0] code_g1;
    integer ref_zip_n;
    logic [31:0] zip_run1 [0:BUCKETS-1];     // 第一次 RVZ 的结果（第三次逐位比）
    integer zip_len1;
    logic [31:0] zip_crc1;
    logic [31:0] exp_zip_crc;

    function automatic [15:0] tri100_tap(input integer kk);
        integer t_mod, v;
        begin
            t_mod = kk % 100;
            v = 200 + (3600 * ((t_mod < 50) ? t_mod : (100 - t_mod))) / 50;
            tri100_tap = v[15:0] << 4;
        end
    endfunction

    initial begin
        for (k = 0; k < 1024; k = k + 1) tap[k] = tri100_tap(k);
        for (a = 0; a < DEEP_WORDS; a = a + 1)
            deep_mem[a] = ((a * 7) & 32'h0000_0FFF) << 4;   // gen_rv_deep.dp_word
        for (k = 0; k < BUCKETS; k = k + 1) begin
            /* k=1 (n=1024, G=1): 一个桶就是一个样本 ⇒ min=max=code */
            code_g1 = 16'((k * 7) & 32'h0000_0FFF);
            ref_g1[k] = {code_g1, code_g1};
        end
        /* v1.16.0：预览包络参考 —— 左对齐 tap 字 → 128 桶，每桶 step 点，
         * 结果字 = {max[15:0], min[15:0]}（12 位码）。这是 ARM env_build() 的
         * g_env[2p]=min / g_env[2p+1]=max 打包后的样子，TB 自己算（不借软核）。
         * P1b：step=8/4/1 三档（n=1024/512/128；只覆盖前 128*step 个样本，尾部丢弃）。 */
        begin : env_ref_build
            integer p, q;
            logic [15:0] v16, mn16, mx16;
            for (p = 0; p < 128; p = p + 1) begin
                mn16 = 16'hFFFF;
                mx16 = 16'h0000;
                for (q = 0; q < 8; q = q + 1) begin
                    v16 = tap[p * 8 + q] >> 4;
                    if (v16 < mn16) mn16 = v16;
                    if (v16 > mx16) mx16 = v16;
                end
                ref_env[p] = {mx16, mn16};
                mn16 = 16'hFFFF;
                mx16 = 16'h0000;
                for (q = 0; q < 4; q = q + 1) begin
                    v16 = tap[p * 4 + q] >> 4;
                    if (v16 < mn16) mn16 = v16;
                    if (v16 > mx16) mx16 = v16;
                end
                ref_env4[p] = {mx16, mn16};
                v16 = tap[p] >> 4;
                ref_env1[p] = {v16, v16};
            end
        end
        for (k = 0; k < N_ZIP_REF; k = k + 1) ref_zip[k] = 32'hxxxx_xxxx;
        $readmemh("sim/zip_ref.hex", ref_zip);
        ref_zip_n = 0;
        while ((ref_zip_n < N_ZIP_REF) && (ref_zip[ref_zip_n] !== 32'hxxxx_xxxx))
            ref_zip_n = ref_zip_n + 1;
        for (k = 0; k < N_DEEP_REF; k = k + 1) ref_deep[k] = 32'hxxxx_xxxx;
        $readmemh("sim/deep_env_ref.hex", ref_deep);
        $readmemh("sim/prog_dispatch.hex", img);
    end

    /* =========================================================================
     * 主流程
     * ====================================================================== */
    integer cyc_ack, cyc_done;
    bit     ok_ack, ok_done;
    logic [31:0] t0, t_ack;
    logic [31:0] plseq_at [0:6];
    integer mi, mism, first_bad;
    logic [31:0] ack_word;
    logic [31:0] push_at [0:6];

    initial begin
        /* ---- 0) 上电：BRAM 内容 = 0（真 BRAM 上电就是 0，仿真里是 X） ---- */
        for (i = 0; i < IROM_WORDS; i = i + 1)
            u_board.irom_inst.mem[i] = 32'h0;

        rstn   = 1'b0;
        rv_rst = 1'b1;
        repeat (20) @(posedge clk);

        /* ---- 1) 先放 rv_bridge 出复位（IROM 窗口要它的 hold_r） ---- */
        rv_rst = 1'b0;
        repeat (2) @(posedge clk);

        $display("== tb_rv_dispatch_prog: ONE image (sim/prog_dispatch.hex), epoch task words ==");
        check("装载前 IROM[0] = 0（上电内容真的是 0，不是 $readmemh 预置）",
              u_board.irom_inst.mem[0] === 32'h0);
        check("sim/zip_ref.hex 载入 112 字（tri100 v2 参考流）", ref_zip_n == 112);
        check("sim/deep_env_ref.hex 第 0..1023 行是 ramp n=3072 参考",
              (ref_deep[0] !== 32'hxxxx_xxxx) && (ref_deep[1023] !== 32'hxxxx_xxxx));

        /* ---- 2) 撤板级复位，立刻 HOLD -------------------------------------
         * sync_mem_dp 的写在 reset 里被忽略（board/sync_mem_dp.sv:87-95），所以
         * 不能"板级还复位就把镜像灌进去"。真板的顺序也是：复位撤销 → CPU 在跑
         * 旧程序 → PS 写 HOLD。本台子 IROM 上电是 0，为了不在这几拍里执行非法
         * 指令，先把 IROM[0] 摆成 `j .`（原地打转），再撤复位、再 HOLD；随后
         * RVLOAD 会把它覆盖成镜像第 0 字。这几拍在**装载之前**，不计入"切换时
         * 复位"的判据（那条从第一次放行开始算）。 */
        u_board.irom_inst.mem[0] = 32'h0000_006F;         // j .
        rstn = 1'b1;
        repeat (2) @(posedge clk);
        ps_write(7'd62, 32'h4);                           // HOLD=1（CPU 交给窗口）
        repeat (4) @(posedge clk);

        check("HOLD 已生效（cpu_hold=1，CPU 在复位里，IROM 口交给窗口）",
              (cpu_hold === 1'b1) && (n_hold_rise == 32'd1));
        check("装载前 IROM[0] 还是 `j .`、窗口一次都没写过",
              (u_board.irom_inst.mem[0] === 32'h0000_006F) && (n_irom_we == 32'd0));

        /* ---- 3) RVLOAD：1280 字 + 头字，一次灌完 ---- */
        for (i = 0; i < IMAGE_WORDS; i = i + 1) win_word(14'(i), img[i]);
        win_word(14'(HDR_WORD), {16'hA55A, 16'(IMAGE_WORDS)});
        $display("       RVLOAD done: n_irom_we=%0d (expect %0d)", n_irom_we,
                 IMAGE_WORDS + 1);
        check("IROM 窗口写恰好 1281 次（1280 字 + 头字）",
              n_irom_we == 32'(IMAGE_WORDS + 1));
        check("IROM[0] 就是镜像第 0 字（分派器的第一条指令）",
              u_board.irom_inst.mem[0] === img[0]);
        ps_read(7'd60, dat);                        // idx61 此刻指着头字
        check("IROM 头字 {0xA55A,1280} 回读一致", dat === {16'hA55A, 16'(IMAGE_WORDS)});

        /* ---- 4) 撤 HOLD —— CPU 只启动这一次 ---- */
        check("撤 HOLD 前 CPU 一直在复位里（n_poll79 = 0）", n_poll79 == 32'd0);
        ps_write(7'd62, 32'h0);                     // 放行
        repeat (4) @(posedge clk);
        check("HOLD = 0 后 CPU 放行", cpu_hold === 1'b0);

        /* ---- 5) 身份发布：证明真 CPU 从 0x0 跑起来了 ---- */
        t0 = cyc;
        dat = 32'h0;
        while ((dat !== FEATVER_DISP) && ((cyc - t0) < 200000)) ps_read(7'd55, dat);
        check("idx55 FEATVER = 0x46540003（常驻分派器镜像在跑）", dat === FEATVER_DISP);
        ps_read(7'd57, dat);
        check("idx57 RV_MAGIC = 0x53434F50", dat === RV_MAGIC);
        t0 = cyc;
        dat2 = 32'h0;
        while ((dat2 !== 32'd1280) && ((cyc - t0) < 200000)) ps_read(7'd59, dat2);
        check("idx59 RV_WORDS = 1280（读 IROM 头字）", dat2 === 32'd1280);
        check("装载后到身份发布之间没有新的 IROM 窗口写",
              n_irom_we == 32'(IMAGE_WORDS + 1));
        plseq_at[0] = u_rv.plseq_r;
        push_at[0]  = n_push29;

        /* =====================================================================
         * ★★ 可达性门：软核到底能不能读到 idx79？
         * ---------------------------------------------------------------------
         * core_v13 的 rv_bridge 里有 RV_TASK/RV_ACK 寄存器和第二读视图，
         * 但**地址通路**是 board_top/soc_bus 给的：`mmio_idx = addr[7:2]` 只有
         * 6 位（0..63），board_top 再零扩展成 7 位。所以 CPU 读 0x1000_013C
         * （idx79）会被别名成 idx15（CLINT MTIMECMPH，board_top.sv:807-829 的
         * case 命中），**根本走不到 ext_rdata**，rv_bridge 的 cpu_rd_idx 也永远
         * 只有 15。这一段先在真 RTL 上量出这件事，再决定跑不跑协议：
         *   · 可达（有人把译码修成 [8:2]）⇒ 继续跑下面 6 项判据（全绿）；
         *   · 不可达 ⇒ 打印 BLOCKED（**不是 PASS**）并 $fatal，退出码 1。
         * 这样这个台子既能当今天的问题证据，也能当修好之后的门禁。
         * ================================================================== */
        repeat (20000) @(posedge clk);
        $display("");
        $display("---- mailbox reachability probe ----");
        $display("       CPU 读 0x1000_013C (=idx79): %0d 次；其中板级译成 idx15: %0d 次",
                 n_read13c, n_alias15);
        $display("       CPU 读 bus_mmio_idx==79: %0d 次   task_r=0x%08x  ack_r=0x%08x",
                 n_poll79, u_rv.task_r, u_rv.ack_r);
        $display("       rv_bridge.cpu_rd_data=0x%08x（idx79 第二读视图；可达时应等于 task_r）",
                 rv_cpu_rd_data);

        if (n_poll79 == 32'd0) begin
            $display("");
            $display("== tb_rv_dispatch_prog: BLOCKED (0 fail, 0 protocol check run) ==");
            $display("BLOCKED: 软核读不到 idx79 —— 位流里 rv_bridge 有 RV_TASK/RV_ACK 寄存器，");
            $display("         但 CPU 数据口的 MMIO 索引只有 6 位：");
            $display("           rtl/soc_bus.sv:107      assign mmio_idx = addr[7:2];   // 0..63");
            $display("           board/board_top.sv:335  assign bus_mmio_idx = {1'b0, bus_mmio_idx6};");
            $display("         所以 0x1000_013C 被别名成 idx15（CLINT MTIMECMPH），读回 0；");
            $display("         0x1000_0140 被别名成 idx16（rv_deep 的 DP_ADDR）。");
            $display("         证据：CPU 读 0x1000_013C %0d 次、每次都落在 bus_mmio_idx==%0d，",
                     n_read13c, (n_alias15 == n_read13c) ? 32'd15 : 32'd0);
            $display("               而 bus_mmio_idx==79 出现 0 次；ACK 从未被写过（0x%08x）。",
                     u_rv.ack_r);
            $display("         修法（二选一，见报告）：");
            $display("           A. rtl/soc_bus.sv 的 mmio_idx 扩到 7 位 + addr[8:2]，");
            $display("              board/board_top.sv 去掉 bus_mmio_idx6 的零扩展（要重做位流）；");
            $display("           B. 任务字/ACK 改走 DRAM 邮箱（PS 经 AXI 写 DRAM，不用重做位流）。");
            $display("         ★ 这不是 PASS：下面一条协议判据都没有跑。");
            $fatal(1, "tb_rv_dispatch_prog BLOCKED: CPU-side MMIO index is 6 bit (idx79/80 unreachable)");
        end
        check("软核确实能读 idx79（bus_mmio_idx==79 出现过）", n_poll79 > 32'd0);
        check("软核读 idx79 拿到的就是任务字寄存器（第二读视图成立）",
              rv_cpu_rd_data === u_rv.task_r);
        $display("       mailbox reachable: OK");

        /* =====================================================================
         * 切换 1：task=1 {epoch 1, k=0} (RVZ)
         * ================================================================== */
        $display("");
        $display("---- switch 1: idx79 = {k=0, epoch=1, task=1} (RVZ) ----");
        ps_write(7'd32, 32'h1);                     // PS 武装一帧（真板同款）
        repeat (2) @(posedge clk);
        send_task(task_word(TASK_ZIP, 8'd1, 8'd0), t0);
        wait_ack(TASK_ZIP, 8'd1, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        check($sformatf("切换1 认下: ACK{id=1,epoch=1,busy=1}，%0d 拍 (< 1 ms)", cyc_ack),
              ok_ack && (cyc_ack <= LAT_LIMIT));
        wait_ack(TASK_ZIP, 8'd1, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("切换1 完成: ACK{id=1,epoch=1,done=1,busy=0}", ok_done);
        ack_word = u_rv.ack_r;
        $display("       认下 %0d 拍 / 跑完 %0d 拍 (%0.3f ms)；ACK=0x%08x",
                 cyc_ack, cyc_done, cyc_done * 1000.0 / 36324338.0, ack_word);
        $display("       ★ 若按'id+epoch 对上 && busy==0'判切换完成，得到的是**干活耗时** %0d 拍（函数体是毫秒量级，不是切换机制）", cyc_done);
        check("切换1 干活耗时在 4 ms 内", cyc_done <= 4 * 36324);

        ps_read(7'd30, dat);
        ps_read(7'd31, dat2);
        crc32_words(ref_zip_n, exp_zip_crc);
        $display("       len=%0d  crc=0x%08x (ref 0x%08x)  pushes=%0d  pub_cnt=%0d",
                 dat, dat2, exp_zip_crc, n_push29, pub_cnt);
        check("RVZ len = 参考字数 (112)", dat == 32'(ref_zip_n));
        check("RVZ CRC32 = 参考字流的 CRC32", dat2 === exp_zip_crc);
        mism = 0;
        first_bad = -1;
        for (mi = 0; mi < ref_zip_n; mi = mi + 1) begin
            if (res_mem[mi] !== ref_zip[mi]) begin
                mism = mism + 1;
                if (first_bad < 0) first_bad = mi;
            end
        end
        $display("       compare %0d words: %0d mismatch", ref_zip_n, mism);
        for (mi = 0; mi < 3; mi = mi + 1)
            $display("         [%3d] got %08x  ref %08x", mi, res_mem[mi], ref_zip[mi]);
        if (first_bad >= 0)
            $display("       first bad word %0d: got 0x%08x want 0x%08x", first_bad,
                     res_mem[first_bad], ref_zip[first_bad]);
        check("RVZ 结果区逐字 == sim/zip_ref.hex（112 字）", mism == 0);
        check("每帧只写 1 次 idx28（声明取走这一帧）", n_w28 == 32'd1);
        check("RVZ 一帧 push 次数 = 参考字数（112）", n_push29 == 32'(ref_zip_n));
        for (mi = 0; mi < ref_zip_n; mi = mi + 1) zip_run1[mi] = res_mem[mi];
        zip_len1 = ref_zip_n;
        zip_crc1 = dat2;
        plseq_at[1] = u_rv.plseq_r;
        check("切换1 后 idx56 PLSEQ 在涨（软核还活着）", plseq_at[1] > plseq_at[0]);

        /* =====================================================================
         * 切换 2：task=2 {epoch 2, k=3} → n=3072
         * ================================================================== */
        $display("");
        $display("---- switch 2: idx79 = {k=3, epoch=2, task=2} (deep n=3072 G=3) ----");
        send_task(task_word(TASK_DEEP, 8'd2, 8'd3), t0);
        wait_ack(TASK_DEEP, 8'd2, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        check($sformatf("切换2 认下: ACK{id=2,epoch=2,busy=1}，%0d 拍 (< 1 ms)", cyc_ack),
              ok_ack && (cyc_ack <= LAT_LIMIT));
        wait_ack(TASK_DEEP, 8'd2, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("切换2 完成: ACK{id=2,epoch=2,done=1,busy=0}", ok_done);
        $display("       认下 %0d 拍 / 跑完 %0d 拍 (%0.3f ms)；ACK=0x%08x",
                 cyc_ack, cyc_done, cyc_done * 1000.0 / 36324338.0, u_rv.ack_r);
        check("切换2 干活耗时在 4 ms 内", cyc_done <= 4 * 36324);

        ps_read(7'd18, dat);
        ps_read(7'd19, dat2);
        $display("       idx18=0x%08x (done=%0b valid=%0b res_err=%0b)  idx19=0x%08x  n_dp_done=%0d  pub_cnt=%0d",
                 dat, dat[1], dat[0], dat[2], dat2, n_dp_done, pub_cnt);
        check("idx18[1] done = 1（真 rv_deep 的完成信号）", dat[1] === 1'b1);
        check("idx19 读回与 idx18[2:0] 一致", dat2[2:0] === dat[2:0]);
        check("深包络 body 只置了一次 idx19.bit0", n_dp_done == 32'd1);
        check("深包络的 idx30 被 tap_busy 门控丢掉（不是失败，是契约）",
              pub_cnt == 8'd1);

        mism = 0;
        first_bad = -1;
        for (mi = 0; mi < BUCKETS; mi = mi + 1) begin
            if (res_mem[mi] !== ref_deep[mi]) begin
                mism = mism + 1;
                if (first_bad < 0) first_bad = mi;
            end
        end
        $display("       compare 1024 buckets vs deep_env_ref.hex[0..1023]: %0d mismatch",
                 mism);
        for (mi = 0; mi < 3; mi = mi + 1)
            $display("         [%4d] got %08x  ref %08x  %s", mi, res_mem[mi],
                     ref_deep[mi], (res_mem[mi] === ref_deep[mi]) ? "ok" : "BAD");
        $display("         [%4d] got %08x  ref %08x  %s", 1023, res_mem[1023],
                 ref_deep[1023], (res_mem[1023] === ref_deep[1023]) ? "ok" : "BAD");
        if (first_bad >= 0)
            $display("       first bad bucket %0d: got 0x%08x want 0x%08x", first_bad,
                     res_mem[first_bad], ref_deep[first_bad]);
        check("1024 个桶逐点 == 参考（ramp n=3072 G=3，k=3 来自任务字）", mism == 0);
        plseq_at[2] = u_rv.plseq_r;
        push_at[2]  = n_push29;
        check("切换2 后 idx56 PLSEQ 继续涨", plseq_at[2] > plseq_at[1]);
        check("深包络跑完 ACK done 事件 +1", n_done_ev == 32'd2);

        /* =====================================================================
         * 切换 3：再 task=1 {epoch 3} —— 输出必须与第一次逐位相同
         * ================================================================== */
        $display("");
        $display("---- switch 3: idx79 = {k=0, epoch=3, task=1} (RVZ again) ----");
        ps_write(7'd32, 32'h1);                     // 重新武装一帧
        repeat (2) @(posedge clk);
        send_task(task_word(TASK_ZIP, 8'd3, 8'd0), t0);
        wait_ack(TASK_ZIP, 8'd3, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        check($sformatf("切换3 认下: ACK{id=1,epoch=3,busy=1}，%0d 拍 (< 1 ms)", cyc_ack),
              ok_ack && (cyc_ack <= LAT_LIMIT));
        wait_ack(TASK_ZIP, 8'd3, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("切换3 完成: ACK{id=1,epoch=3,done=1,busy=0}", ok_done);
        $display("       认下 %0d 拍 / 跑完 %0d 拍 (%0.3f ms)", cyc_ack, cyc_done,
                 cyc_done * 1000.0 / 36324338.0);

        ps_read(7'd30, dat);
        ps_read(7'd31, dat2);
        $display("       len=%0d crc=0x%08x  pushes=%0d pub_cnt=%0d", dat, dat2,
                 n_push29, pub_cnt);
        check("第二次 RVZ 的 len 与第一次相同", dat == 32'(zip_len1));
        check("第二次 RVZ 的 CRC 与第一次相同", dat2 === zip_crc1);
        mism = 0;
        first_bad = -1;
        for (mi = 0; mi < zip_len1; mi = mi + 1) begin
            if (res_mem[mi] !== zip_run1[mi]) begin
                mism = mism + 1;
                if (first_bad < 0) first_bad = mi;
            end
        end
        check("第二次 RVZ 输出与第一次**逐位相同**", mism == 0);
        if (first_bad >= 0)
            $display("       first different word %0d: got 0x%08x want 0x%08x",
                     first_bad, res_mem[first_bad], zip_run1[first_bad]);
        plseq_at[3] = u_rv.plseq_r;
        push_at[3]  = n_push29;
        check("三次切换的三个采样点 PLSEQ 严格递增（连续增长，不归零）",
              (plseq_at[1] > plseq_at[0]) && (plseq_at[2] > plseq_at[1]) &&
              (plseq_at[3] > plseq_at[2]));
        check("三次切换的 push 总数 = 1248（112+1024+112）", n_push29 == 32'd1248);

        /* =====================================================================
         * 去重：同一个任务字（同 task 同 epoch）重写 —— 不许跑第二遍
         * ================================================================== */
        $display("");
        $display("---- de-dupe: write the SAME word {epoch=3,task=1} again ----");
        ack_word = u_rv.ack_r;
        send_task(task_word(TASK_ZIP, 8'd3, 8'd0), t0);
        repeat (60000) @(posedge clk);
        $display("       ack 0x%08x -> 0x%08x   pushes %0d -> %0d   done_ev %0d",
                 ack_word, u_rv.ack_r, push_at[3], n_push29, n_done_ev);
        check("去重: 同 {task,epoch} 重写 -> ACK 字完全不变", u_rv.ack_r === ack_word);
        check("去重: 没有第二次 idx29 push（60000 拍观察窗）", n_push29 == push_at[3]);
        check("去重: done 事件数不变", n_done_ev == 32'd3);
        check("去重: 分派器仍在轮询 idx79（不是在别处死等）", n_poll79 > 32'd1000);

        /* =====================================================================
         * 重请求：同 task **新 epoch** —— 必须跑第二遍
         * ================================================================== */
        $display("");
        $display("---- re-request: SAME task=1 but NEW epoch=4 ----");
        ps_write(7'd32, 32'h1);                     // 再武装一帧
        repeat (2) @(posedge clk);
        send_task(task_word(TASK_ZIP, 8'd4, 8'd0), t0);
        wait_ack(TASK_ZIP, 8'd4, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        check($sformatf("重请求 认下: ACK{id=1,epoch=4,busy=1}，%0d 拍", cyc_ack), ok_ack);
        wait_ack(TASK_ZIP, 8'd4, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("重请求 完成: ACK{id=1,epoch=4,done=1}", ok_done);
        repeat (2) @(posedge clk);                  // 让监视器把 done 事件记账落下来
        $display("       pushes %0d -> %0d, done_ev=%0d, pub_cnt=%0d",
                 push_at[3], n_push29, n_done_ev, pub_cnt);
        check("★ 同 task + 新 epoch 必须重跑（done 事件 +1）", n_done_ev == 32'd4);
        check("★ 同 task + 新 epoch 真的又压了一帧（push +112）",
              n_push29 == push_at[3] + 32'd112);
        mism = 0;
        for (mi = 0; mi < zip_len1; mi = mi + 1)
            if (res_mem[mi] !== zip_run1[mi]) mism = mism + 1;
        check("重请求的输出与第一次逐位相同", mism == 0);
        ps_read(7'd30, dat);
        check("重请求的 len 仍是 112", dat == 32'd112);
        plseq_at[4] = u_rv.plseq_r;
        push_at[4]  = n_push29;

        /* =====================================================================
         * n 是运行时值：深包络 k=1（n=1024, G=1）
         * ================================================================== */
        $display("");
        $display("---- deep again: idx79 = {k=1, epoch=5, task=2} → n=1024 (G=1) ----");
        send_task(task_word(TASK_DEEP, 8'd5, 8'd1), t0);
        wait_ack(TASK_DEEP, 8'd5, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("k=1 的深包络跑完: ACK{id=2,epoch=5,done=1}", ok_done);
        repeat (2) @(posedge clk);                  // 同上：等记账
        $display("       跑完 %0d 拍 (%0.3f ms)", cyc_done,
                 cyc_done * 1000.0 / 36324338.0);
        mism = 0;
        first_bad = -1;
        for (mi = 0; mi < BUCKETS; mi = mi + 1) begin
            if (res_mem[mi] !== ref_g1[mi]) begin
                mism = mism + 1;
                if (first_bad < 0) first_bad = mi;
            end
        end
        $display("       compare 1024 buckets vs k=1 单样本参考: %0d mismatch", mism);
        if (first_bad >= 0)
            $display("       first bad bucket %0d: got 0x%08x want 0x%08x", first_bad,
                     res_mem[first_bad], ref_g1[first_bad]);
        check("★ k=1: 1024 个桶 == 单样本参考（n 真的是运行时从任务字来的）",
              mism == 0);
        check("k=1 的桶与 k=3 的桶不同（不是同一份旧结果）",
              res_mem[0] !== ref_deep[0]);
        check("深包络第二次跑完 ACK done 事件 +1", n_done_ev == 32'd5);
        plseq_at[5] = u_rv.plseq_r;
        push_at[5]  = n_push29;

        /* =====================================================================
         * ★ v1.13.0（M.3）：切换 4 —— task=3 {epoch 11} FEATX 走任务字
         * ---------------------------------------------------------------------
         * body（gen_rv_prog.build_featx_body）读**冻结的 tap 帧**（idx26 = 地址,
         * idx27 = {16'h0, tap[a]}），算十项特征，推进 rv_zip 结果区
         * （idx28=0 → idx29 十次 → idx30=10 发布）。台子就按这个顺序钉：
         *   · PS 先 arm tap（idx32），再写任务字；
         *   · ACK 顺序 busy → done 与 RVZ 一致；
         *   · 结果区 len=10、res_done=1；
         *   · 十个特征字 == TB 里**第三份独立实现**（下面的 featx_check 块），
         *     所以"软核算对了"不是拿软核自己的输出对照自己；
         *   · 只写 1 次 idx28（没有第二次"取帧"）。
         * ================================================================== */
        $display("");
        $display("---- switch 4: idx79 = {k=0, epoch=11, task=3} (FEATX ten features) ----");
        ps_write(7'd32, 32'h1);                     // PS 武装 tap 帧（同 RVZ）
        repeat (2) @(posedge clk);
        send_task(task_word(TASK_FEATX, 8'd11, 8'd0), t0);
        wait_ack(TASK_FEATX, 8'd11, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        check($sformatf("切换4(Featx) 认下: ACK{id=3,epoch=11,busy=1}，%0d 拍 (< 1 ms)", cyc_ack),
              ok_ack && (cyc_ack <= LAT_LIMIT));
        wait_ack(TASK_FEATX, 8'd11, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("切换4(Featx) 完成: ACK{id=3,epoch=11,done=1,busy=0}", ok_done);
        $display("       认下 %0d 拍 / 跑完 %0d 拍 (%0.3f ms)；ACK=0x%08x",
                 cyc_ack, cyc_done, cyc_done * 1000.0 / 36324338.0, u_rv.ack_r);
        repeat (2) @(posedge clk);                  // 等监视器把 done 事件记账落下来
        check("FEATX 跑完 ACK done 事件 +1", n_done_ev == 32'd6);

        ps_read(7'd30, dat);
        ps_read(7'd32, dat2);
        $display("       FEATX res_len=%0d  idx32.res_done=%0b  pub_cnt=%0d  pushes=%0d",
                 dat, dat2[1], pub_cnt, n_push29);
        check("FEATX 发布 res_len=10 且 idx32.res_done=1（结果区）",
              (dat == 32'd10) && (dat2[1] === 1'b1));

        /* 第三份特征实现（不借软核、也不借 ARM 的 C 代码） */
        begin : featx_check
            integer jj, fbad;
            logic [31:0] vv, pv, fmn, fmx, fsum, fzcf, fzcl, fab, fal;
            logic [31:0] ref_featx [0:9];

            vv = (tap[0] >> 4);
            fmn = vv; fmx = vv; fsum = 0; fzcf = 0; fzcl = 0; fab = 0; fal = 0;
            pv  = vv;
            for (jj = 0; jj < 1024; jj = jj + 1) begin
                vv = (tap[jj] >> 4);
                if (vv < fmn) fmn = vv;
                if (vv > fmx) fmx = vv;
                fsum = fsum + vv;
                if (vv > 32'd2048) fab = fab + 1;
                if ((vv < 32'd1536) || (vv > 32'd2560)) fal = fal + 1;
                if (jj != 0) begin
                    if ((pv < 32'd2048) && (vv >= 32'd2048)) fzcf = fzcf + 1;
                    if ((pv >= 32'd2048) && (vv < 32'd2048)) fzcl = fzcl + 1;
                end
                pv = vv;
            end
            ref_featx[0] = fmn;  ref_featx[1] = fmx;  ref_featx[2] = fsum;
            ref_featx[3] = fzcf + fzcl; ref_featx[4] = fzcf; ref_featx[5] = fzcl;
            ref_featx[6] = fab;  ref_featx[7] = (fal != 0) ? 32'd1 : 32'd0;
            ref_featx[8] = fal;  ref_featx[9] = (fzcf != 0) ? 32'd1 : 32'd0;
            for (jj = 0; jj < 10; jj = jj + 1) begin
                ps_write(7'd28, jj);                // PS 结果区读地址
                ps_read(7'd29, dat);                // 该字
                res_featx[jj] = dat;
                $display("       featx[%0d] got %08x  ref %08x  %s", jj, dat,
                         ref_featx[jj],
                         (dat === ref_featx[jj]) ? "ok" : "BAD");
            end
            fbad = 0;
            for (jj = 0; jj < 10; jj = jj + 1)
                if (res_featx[jj] !== ref_featx[jj]) fbad = fbad + 1;
            check("FEATX 十项特征逐字 == TB 独立参考（同一 tap 帧）", fbad == 0);
        end
        check("FEATX 只写 1 次 idx28（取走这一帧）", n_w28 == 32'd6);
        push_at[5] = n_push29;                      // 后面非法请求的"不跑任何体"基线
        plseq_at[5] = u_rv.plseq_r;

        /* =====================================================================
         * ★ v1.16.0：切换 5 —— task=4 {epoch 12, k=step=8} 预览包络（ENV，n=1024）
         * ---------------------------------------------------------------------
         * body_env（gen_rv_dispatch.build_env_body）读**冻结的 tap 帧**（idx26/27），
         * k 现在是 step = n/128（1..8），dispatcher 把它送进 s4；每 step 点一桶
         * （桶 p = 样本 [p*step, p*step+step)），共 128 桶；每桶一个结果字
         * `(max << 16) | min`（12 位码，与深包络结果字同构），idx29 推 128 字，
         * idx30=128 发布。台子钉：
         *   · PS 先 arm tap（idx32）再投任务（与 task 3 同款前提）；
         *   · ACK 顺序 busy → done；
         *   · 结果区 len=128、res_done=1、发布后 tap_busy=0；
         *   · step=8：128 桶逐桶 == TB 第三份独立实现（下面的 env_check 块，8 点 min/max）；
         *   · 后面再跑 step=4 / step=1：各自 128 桶 == 参考，且与 step=8 不同；
         *   · 只写 1 次 idx28、push 恰好 128 次；
         *   · 去重（同 {task=4,epoch=12,k=8} 重写不跑）与重请求（新 epoch=13 再跑）。
         * ================================================================== */
        $display("");
        $display("---- switch 5: idx79 = {k=step=8, epoch=12, task=4} (ENV n=1024) ----");
        ps_write(7'd32, 32'h1);                     // PS 武装一帧（真板同款）
        repeat (2) @(posedge clk);
        send_task(task_word(TASK_ENV, 8'd12, 8'd8), t0);
        wait_ack(TASK_ENV, 8'd12, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        check($sformatf("切换5(ENV) 认下: ACK{id=4,epoch=12,busy=1}，%0d 拍 (< 1 ms)", cyc_ack),
              ok_ack && (cyc_ack <= LAT_LIMIT));
        wait_ack(TASK_ENV, 8'd12, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("切换5(ENV) 完成: ACK{id=4,epoch=12,done=1,busy=0}", ok_done);
        $display("       认下 %0d 拍 / 跑完 %0d 拍 (%0.3f ms)；ACK=0x%08x",
                 cyc_ack, cyc_done, cyc_done * 1000.0 / 36324338.0, u_rv.ack_r);
        repeat (2) @(posedge clk);                  // 等监视器把 done 事件记账落下来
        check("ENV 跑完 ACK done 事件 +1", n_done_ev == 32'd7);

        ps_read(7'd30, dat);
        ps_read(7'd32, dat2);
        $display("       ENV res_len=%0d  idx32.res_done=%0b  tap_busy=%0b  pub_cnt=%0d  pushes=%0d",
                 dat, dat2[1], tap_busy, pub_cnt, n_push29);
        check("ENV 发布 res_len=128 且 idx32.res_done=1（结果区）",
              (dat == 32'd128) && (dat2[1] === 1'b1));
        check("ENV 发布后 tap_busy 已清 0（idx30=128 真的被受理）", tap_busy === 1'b0);
        check("ENV 只写 1 次 idx28（取走这一帧）", n_w28 == 32'd7);
        check("ENV step=8 push 恰好 128 次（128 桶）",
              n_push29 == push_at[5] + 32'd128);

        begin : env_check
            integer jj, ebad;
            logic [15:0] v16, mn16, mx16;
            logic [31:0] want32;
            ebad = 0;
            for (jj = 0; jj < 128; jj = jj + 1) begin
                mn16 = 16'hFFFF;
                mx16 = 16'h0000;
                for (k = 0; k < 8; k = k + 1) begin
                    v16 = tap[jj * 8 + k] >> 4;
                    if (v16 < mn16) mn16 = v16;
                    if (v16 > mx16) mx16 = v16;
                end
                want32 = {mx16, mn16};
                ps_write(7'd28, jj);                // PS 结果区读地址
                ps_read(7'd29, dat);                // 该桶结果字
                if (dat !== want32) begin
                    ebad = ebad + 1;
                    if (ebad <= 4)
                        $display("       env[%0d] got %08x want %08x BAD", jj, dat, want32);
                end
                if (dat !== ref_env[jj]) ebad = ebad + 1;
            end
            $display("       compare 128 ENV(step=8) buckets vs TB 8-point min/max reference: %0d mismatch",
                     ebad);
            check("ENV step=8：128 桶逐桶 == TB 独立 8 点 min/max 参考（(max<<16)|min）",
                  ebad == 0);
        end

        /* ---- ENV 去重：同 {task=4, epoch=12, k=8} 重写 -> 不许跑第二遍 ---- */
        $display("");
        $display("---- ENV de-dupe: write the SAME {k=8,epoch=12,task=4} again ----");
        ack_word = u_rv.ack_r;
        send_task(task_word(TASK_ENV, 8'd12, 8'd8), t0);
        repeat (60000) @(posedge clk);
        $display("       ack 0x%08x -> 0x%08x   pushes %0d -> %0d   done_ev %0d",
                 ack_word, u_rv.ack_r, push_at[5] + 32'd128, n_push29, n_done_ev);
        check("ENV 去重: 同 {task=4,epoch=12,k=8} 重写 -> ACK 字完全不变",
              u_rv.ack_r === ack_word);
        check("ENV 去重: 没有第二次 idx29 push",
              n_push29 == push_at[5] + 32'd128);
        check("ENV 去重: done 事件数不变", n_done_ev == 32'd7);

        /* ---- ENV 重请求：同 task=4 新 epoch=13 -> 必须再跑一遍 ---- */
        $display("");
        $display("---- ENV re-request: SAME task=4 but NEW epoch=13 (k=8) ----");
        ps_write(7'd32, 32'h1);                     // 再武装一帧
        repeat (2) @(posedge clk);
        send_task(task_word(TASK_ENV, 8'd13, 8'd8), t0);
        wait_ack(TASK_ENV, 8'd13, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        check($sformatf("ENV 重请求 认下: ACK{id=4,epoch=13,busy=1}，%0d 拍", cyc_ack), ok_ack);
        wait_ack(TASK_ENV, 8'd13, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("ENV 重请求 完成: ACK{id=4,epoch=13,done=1}", ok_done);
        repeat (2) @(posedge clk);
        check("ENV 同 task + 新 epoch 必须重跑（done 事件 +1）", n_done_ev == 32'd8);
        check("ENV 同 task + 新 epoch 又推 128 字", n_push29 == push_at[5] + 32'd256);
        check("ENV 重请求只再写 1 次 idx28", n_w28 == 32'd8);
        begin : env_check2
            integer jj, ebad2;
            logic [15:0] v16, mn16, mx16;
            logic [31:0] want32;
            ebad2 = 0;
            for (jj = 0; jj < 128; jj = jj + 1) begin
                mn16 = 16'hFFFF;
                mx16 = 16'h0000;
                for (k = 0; k < 8; k = k + 1) begin
                    v16 = tap[jj * 8 + k] >> 4;
                    if (v16 < mn16) mn16 = v16;
                    if (v16 > mx16) mx16 = v16;
                end
                want32 = {mx16, mn16};
                ps_write(7'd28, jj);
                ps_read(7'd29, dat);
                if (dat !== want32) ebad2 = ebad2 + 1;
                if (dat !== ref_env[jj]) ebad2 = ebad2 + 1;
            end
            check("ENV 重请求的 128 桶与第一次逐桶相同（== 参考）", ebad2 == 0);
        end
        ps_read(7'd30, dat);
        check("ENV 重请求的 len 仍是 128", dat == 32'd128);

        /* =====================================================================
         * ★ P1b：切换 6/7 —— task=4 的 k=step 支到 4 与 1（任意 NS）
         * ---------------------------------------------------------------------
         * k = idx79[31:24] 现在是 step = n/128（1..8）：dispatcher 把 k 送进 s4，
         * body_env 只读前 128*step 个 tap 样本（桶 p = [p*step, p*step+step)，
         * 尾部丢弃 —— 与 ARM env_build() 的 step=n/128 逐桶相等）。
         *   · step=4（epoch=15，n=512）：128 桶 == ref_env4（TB 独立 4 点参考）；
         *   · step=1（epoch=16，n=128）：128 桶 == ref_env1（每桶 1 点，min=max）；
         *   · 两档都必须与 step=8 的结果不同（证明 step 是运行时输入，不是写死 8）；
         *   · 发布/ACK/tap_busy/idx28/push 语义与 step=8 完全同构。
         * ================================================================== */
        $display("");
        $display("---- switch 6: idx79 = {k=step=4, epoch=15, task=4} (ENV n=512) ----");
        ps_write(7'd32, 32'h1);                     // PS 武装一帧
        repeat (2) @(posedge clk);
        send_task(task_word(TASK_ENV, 8'd15, 8'd4), t0);
        wait_ack(TASK_ENV, 8'd15, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        check($sformatf("切换6(ENV step=4) 认下: ACK{id=4,epoch=15,busy=1}，%0d 拍 (< 1 ms)", cyc_ack),
              ok_ack && (cyc_ack <= LAT_LIMIT));
        wait_ack(TASK_ENV, 8'd15, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("切换6(ENV step=4) 完成: ACK{id=4,epoch=15,done=1,busy=0}", ok_done);
        $display("       认下 %0d 拍 / 跑完 %0d 拍 (%0.3f ms)；ACK=0x%08x",
                 cyc_ack, cyc_done, cyc_done * 1000.0 / 36324338.0, u_rv.ack_r);
        repeat (2) @(posedge clk);
        check("ENV step=4 跑完 ACK done 事件 +1", n_done_ev == 32'd9);
        ps_read(7'd30, dat);
        ps_read(7'd32, dat2);
        $display("       ENV step=4 res_len=%0d res_done=%0b tap_busy=%0b pub_cnt=%0d pushes=%0d",
                 dat, dat2[1], tap_busy, pub_cnt, n_push29);
        check("ENV step=4 发布 res_len=128 且 idx32.res_done=1、tap_busy=0",
              (dat == 32'd128) && (dat2[1] === 1'b1) && (tap_busy === 1'b0));
        check("ENV step=4 只写 1 次 idx28（取走这一帧）", n_w28 == 32'd9);
        check("ENV step=4 push 恰好 128 次", n_push29 == push_at[5] + 32'd384);
        begin : env_check4
            integer jj, ebad4, ediff4;
            ebad4 = 0;
            ediff4 = 0;
            for (jj = 0; jj < 128; jj = jj + 1) begin
                ps_write(7'd28, jj);
                ps_read(7'd29, dat);
                if (dat !== ref_env4[jj]) begin
                    ebad4 = ebad4 + 1;
                    if (ebad4 <= 4)
                        $display("       env4[%0d] got %08x want %08x BAD", jj, dat, ref_env4[jj]);
                end
                if (dat !== ref_env[jj]) ediff4 = ediff4 + 1;
            end
            $display("       compare 128 ENV(step=4) buckets vs TB 4-point reference: %0d mismatch, %0d differ from step=8",
                     ebad4, ediff4);
            check("ENV step=4：128 桶 == TB 独立 4 点参考，且与 step=8 结果不同（step 是运行时值）",
                  (ebad4 == 0) && (ediff4 > 0));
        end

        $display("");
        $display("---- switch 7: idx79 = {k=step=1, epoch=16, task=4} (ENV n=128) ----");
        ps_write(7'd32, 32'h1);                     // PS 武装一帧
        repeat (2) @(posedge clk);
        send_task(task_word(TASK_ENV, 8'd16, 8'd1), t0);
        wait_ack(TASK_ENV, 8'd16, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        check($sformatf("切换7(ENV step=1) 认下: ACK{id=4,epoch=16,busy=1}，%0d 拍 (< 1 ms)", cyc_ack),
              ok_ack && (cyc_ack <= LAT_LIMIT));
        wait_ack(TASK_ENV, 8'd16, 1'b1, t0, JOB_LIMIT, cyc_done, ok_done);
        check("切换7(ENV step=1) 完成: ACK{id=4,epoch=16,done=1,busy=0}", ok_done);
        $display("       认下 %0d 拍 / 跑完 %0d 拍 (%0.3f ms)；ACK=0x%08x",
                 cyc_ack, cyc_done, cyc_done * 1000.0 / 36324338.0, u_rv.ack_r);
        repeat (2) @(posedge clk);
        check("ENV step=1 跑完 ACK done 事件 +1", n_done_ev == 32'd10);
        ps_read(7'd30, dat);
        ps_read(7'd32, dat2);
        $display("       ENV step=1 res_len=%0d res_done=%0b tap_busy=%0b pub_cnt=%0d pushes=%0d",
                 dat, dat2[1], tap_busy, pub_cnt, n_push29);
        check("ENV step=1 发布 res_len=128 且 idx32.res_done=1、tap_busy=0",
              (dat == 32'd128) && (dat2[1] === 1'b1) && (tap_busy === 1'b0));
        check("ENV step=1 只写 1 次 idx28（取走这一帧）", n_w28 == 32'd10);
        check("ENV step=1 push 恰好 128 次", n_push29 == push_at[5] + 32'd512);
        begin : env_check1
            integer jj, ebad1, ediff1;
            ebad1 = 0;
            ediff1 = 0;
            for (jj = 0; jj < 128; jj = jj + 1) begin
                ps_write(7'd28, jj);
                ps_read(7'd29, dat);
                if (dat !== ref_env1[jj]) begin
                    ebad1 = ebad1 + 1;
                    if (ebad1 <= 4)
                        $display("       env1[%0d] got %08x want %08x BAD", jj, dat, ref_env1[jj]);
                end
                if (dat !== ref_env[jj]) ediff1 = ediff1 + 1;
            end
            $display("       compare 128 ENV(step=1) buckets vs TB 1-point reference: %0d mismatch, %0d differ from step=8",
                     ebad1, ediff1);
            check("ENV step=1：128 桶 == TB 独立单样本参考（min=max），且与 step=8 结果不同",
                  (ebad1 == 0) && (ediff1 > 0));
        end
        ps_read(7'd30, dat);
        check("ENV step=1 的 len 仍是 128", dat == 32'd128);

        push_at[5] = n_push29;                      // 后面非法请求的"不跑任何体"基线
        plseq_at[5] = u_rv.plseq_r;

        /* =====================================================================
         * 非法 k / 不认识的 task：err，且不跑任何体
         * ================================================================== */
        $display("");
        $display("---- invalid k / unknown task -> ACK err ----");

        // 深包络 k=0
        send_task(task_word(TASK_DEEP, 8'd6, 8'd0), t0);
        wait_err(TASK_DEEP, 8'd6, t0, LAT_LIMIT, cyc_ack, ok_ack);
        ack_word = u_rv.ack_r;
        $display("       {k=0,epoch=6,task=2} -> ACK=0x%08x (%0d 拍)", ack_word, cyc_ack);
        check("深包络 k=0 被拒: id=2, epoch=6, err=1, busy=0, done=0",
              ok_ack && (ack_word[15:0] == 16'd2) && (ack_word[23:16] == 8'd6) &&
              (ack_word[26] === 1'b1) && (ack_word[24] === 1'b0) &&
              (ack_word[25] === 1'b0));
        check("非法 k=0 在 1 ms 内被拒（不是卡死）", cyc_ack <= LAT_LIMIT);

        // 深包络 k=129
        send_task(task_word(TASK_DEEP, 8'd7, 8'd129), t0);
        wait_err(TASK_DEEP, 8'd7, t0, LAT_LIMIT, cyc_ack, ok_ack);
        ack_word = u_rv.ack_r;
        $display("       {k=129,epoch=7,task=2} -> ACK=0x%08x", ack_word);
        check("深包络 k=129 被拒（n 超过 131072）: err=1、epoch=7",
              ok_ack && (ack_word[23:16] == 8'd7) && (ack_word[26] === 1'b1));

        // RVZ 带 k
        send_task(task_word(TASK_ZIP, 8'd8, 8'd2), t0);
        wait_err(TASK_ZIP, 8'd8, t0, LAT_LIMIT, cyc_ack, ok_ack);
        ack_word = u_rv.ack_r;
        $display("       {k=2,epoch=8,task=1} -> ACK=0x%08x", ack_word);
        check("RVZ 带 k=2 被拒（RVZ 不需要 n）: err=1、epoch=8",
              ok_ack && (ack_word[23:16] == 8'd8) && (ack_word[26] === 1'b1));

        // ENV k 越界（P1b：k 是 step=n/128，必须 1..8）—— 且不跑任何体
        send_task(task_word(TASK_ENV, 8'd17, 8'd0), t0);
        wait_err(TASK_ENV, 8'd17, t0, LAT_LIMIT, cyc_ack, ok_ack);
        ack_word = u_rv.ack_r;
        $display("       {k=0,epoch=17,task=4} -> ACK=0x%08x", ack_word);
        check("ENV k=0 被拒（step 必须 1..8）: id=4, epoch=17, err=1, 不跑 body",
              ok_ack && (ack_word[15:0] == 16'd4) && (ack_word[23:16] == 8'd17) &&
              (ack_word[26] === 1'b1) && (ack_word[24] === 1'b0) &&
              (ack_word[25] === 1'b0));

        send_task(task_word(TASK_ENV, 8'd18, 8'd9), t0);
        wait_err(TASK_ENV, 8'd18, t0, LAT_LIMIT, cyc_ack, ok_ack);
        ack_word = u_rv.ack_r;
        $display("       {k=9,epoch=18,task=4} -> ACK=0x%08x", ack_word);
        check("ENV k=9 被拒（step>8 ⇒ n>1024）: id=4, epoch=18, err=1, 不跑 body",
              ok_ack && (ack_word[15:0] == 16'd4) && (ack_word[23:16] == 8'd18) &&
              (ack_word[26] === 1'b1) && (ack_word[24] === 1'b0) &&
              (ack_word[25] === 1'b0));

        // 未知 task
        send_task({8'h0, 8'd9, 16'h0007}, t0);      // {k=0, epoch=9, task=7}
        wait_err(16'h0007, 8'd9, t0, LAT_LIMIT, cyc_ack, ok_ack);
        ack_word = u_rv.ack_r;
        $display("       {k=0,epoch=9,task=7} -> ACK=0x%08x", ack_word);
        check("未知 task=7: id=7, epoch=9, err=1, busy=0, done=0",
              ok_ack && (ack_word[15:0] == 16'd7) && (ack_word[23:16] == 8'd9) &&
              (ack_word[26] === 1'b1) && (ack_word[24] === 1'b0) &&
              (ack_word[25] === 1'b0));

        repeat (20000) @(posedge clk);
        check("六次非法请求都没有跑任何功能体（push/w28/dp_done/pub 全不动）",
              (n_push29 == push_at[5]) && (n_w28 == 32'd10) &&
              (n_dp_done == 32'd2) && (pub_cnt == 8'd8));
        check("六次非法请求没有产生 done 事件", n_done_ev == 32'd10);

        /* ---- 空闲 task=0 ---- */
        $display("       idle task=0 ...");
        send_task(task_word(TASK_IDLE, 8'd0, 8'd0), t0);
        ack_word = 32'hFFFF_FFFF;
        while ((ack_word !== 32'h0) && ((cyc - t0) < LAT_LIMIT)) begin
            @(posedge clk);
            ack_word = u_rv.ack_r;
        end
        cyc_ack = cyc - t0;
        $display("       ACK=0x%08x  id=%0d epoch=%0d err=%0b busy=%0b done=%0b  (%0d 拍)",
                 ack_word, ack_word[15:0], ack_word[23:16], ack_word[26],
                 ack_word[24], ack_word[25], cyc_ack);
        check("空闲 task=0 的 ACK == 0（id/epoch/三个标志全 0）",
              ack_word === 32'h0);
        check("空闲任务在 1 ms 内被认下（不是卡死）", cyc_ack <= LAT_LIMIT);

        /* =====================================================================
         * PS 撞拍 idx79：PS 视图钉成 idx37，CPU 仍必须读到任务字
         * ================================================================== */
        $display("");
        $display("---- PS steals idx79 (PS view pinned to idx37) ----");
        /* 先写一个"未知任务"让 task_r 变成非 0 且分派器进入空转：
         * 第一次写 {epoch=0x0A, task=9} 有动作（err ACK），再写一次同值即去重、只轮询。 */
        send_task({8'h0, 8'd10, 16'h0009}, t0);
        wait_ack(16'h0009, 8'd10, 1'b0, t0, LAT_LIMIT, cyc_ack, ok_ack);
        send_task({8'h0, 8'd10, 16'h0009}, t0);     // 同一个值：去重，只轮询
        repeat (8) @(posedge clk);
        steal_on = 1'b1;
        repeat (4000) @(posedge clk);
        steal_on = 1'b0;
        $display("       steal: reads=%0d bad=%0d  task=0x%08x cpu=0x%08x ps=0x%08x",
                 steal_reads, steal_bad, u_rv.task_r,
                 steal_captured ? steal_cpu_data : 32'h0,
                 steal_captured ? steal_ps_data : 32'h0);
        check("撞拍期间 CPU 一直在读 idx79（样本非空）", steal_reads > 32'd10);
        check("撞拍期间 CPU 读到的**全部**是任务字（0 次错）", steal_bad == 32'd0);
        check("撞拍不是空测：任务字非 0（PS 视图是 idx37=0）", u_rv.task_r !== 32'h0);

        /* =====================================================================
         * 收尾：装载只发生过一次、HOLD 只上升过一次、计数器全程单调
         * ================================================================== */
        $display("");
        $display("---- final accounting ----");
        $display("       n_irom_we=%0d n_hold_rise=%0d n_feat_wr=%0d n_magic_wr=%0d n_words_wr=%0d",
                 n_irom_we, n_hold_rise, n_feat_wr, n_magic_wr, n_words_wr);
        $display("       n_ack_ev=%0d n_done_ev=%0d ack_resv_bad=%0d plseq_bad=%0d plseq=%0d",
                 n_ack_ev, n_done_ev, ack_resv_bad, plseq_bad, u_rv.plseq_r);
        $display("       n_poll79=%0d n_push29=%0d n_w28=%0d n_dp_done=%0d pub_cnt=%0d",
                 n_poll79, n_push29, n_w28, n_dp_done, pub_cnt);
        $display("       final ACK=0x%08x (task=0x%04x epoch=0x%02x)",
                 u_rv.ack_r, u_rv.ack_r[15:0], u_rv.ack_r[23:16]);

        /* ---- ★ K.3：切换延迟统计（唯一能给出 µs 级数字的地方）-----------------
         * 板级只能到 1 ms 分辨率（差 3 个数量级），所以这行就是那组数字的来源。
         * 口径见上面 `tw_armed/lat_*` 的注释：每个"认下"事件 = 写 idx79 →
         * ACK 首条 busy/done。均值按整数除（总和/个数，向下取整）。
         * µs = 拍数 × 1e6 / 36.326e6（= 拍数 / 36.326），保留到 0.01 µs。
         * ★ 本台子全程 10 次"认下"（RVZ x3 + 重请求 RVZ + 深包络 k=1 + FEATX +
         *   ENV x4：step=8/重请求/step=4/step=1，都是一次 PS 写 idx79 后软核的
         *   busy=1 响应）：前 4 个正好就是
         *   本文件里 4 条 "…认下"判据打印的 40/42/41/37 拍（口径同源，可以逐条
         *   对上），第 5 个（深包络 k=1，紧跟在上一个 body 之后发）实测 49 拍 ——
         *   旧的"只报单点"写法看不到这个尾巴，而它才是分派器轮询周期的真实抖动上限。
         * ★ 这不是判据：原有判据一条没动（v1.16.0 只新增 task 4 的判据），这行只是
         *   把抖动区间照实报出来。 */
        lat_mean = (lat_n > 0) ? (lat_sum / lat_n) : 0;
        $display("# LAT ack: n=%0d min=%0d mean=%0d max=%0d (cycles)  @ 36.326 MHz => min=%0.2f us mean=%0.2f us max=%0.2f us",
                 lat_n, lat_min, lat_mean, lat_max,
                 lat_min / 36.326, lat_mean / 36.326, lat_max / 36.326);

        check("★ 三次切换 + 重请求全程 IROM 窗口写仍然 1281 次（之后一次都没写）",
              n_irom_we == 32'(IMAGE_WORDS + 1));
        check("★ HOLD 全程只上升过 1 次（只装载一次，没有第二次停核）",
              n_hold_rise == 32'd1);
        check("★ 身份发布各执行 1 次（CPU 没有重启 —— 重启会重跑 prologue）",
              (n_feat_wr == 32'd1) && (n_magic_wr == 32'd1) && (n_words_wr == 32'd1));
        check("★ idx56 PLSEQ 全程只增不减（0 次回落）", plseq_bad == 32'd0);
        check("★ ACK[31:27] 全程恒 0", ack_resv_bad == 32'd0);
        check("整个测试里 CPU 读了 idx79 很多次（分派器真的在转）",
              n_poll79 > 32'd10000);
        check("跑完的 done 事件总数 = 10（RVZ x3 + 深包络 x2 + FEATX x1 + ENV x4）",
              n_done_ev == 32'd10);

        $display("");
        $display("== RESULT: %0d pass / %0d fail ==", pass_cnt, fail_cnt);
        if (fail_cnt != 0) begin
            $display("FAIL %0d", fail_cnt);
            $fatal(1, "tb_rv_dispatch_prog FAIL");
        end
        $display("PASS %0d", pass_cnt);
        $finish;
    end

    /* 兜底超时：报现场，别让 CI 挂死 */
    initial begin
        #(TMO_NS);
        $display("[FAIL] timeout: %0d ns 仿真时间用完", TMO_NS);
        $display("       ack=0x%08x task=0x%08x hold=%0b irom_we=%0d polls=%0d",
                 u_rv.ack_r, u_rv.task_r, cpu_hold, n_irom_we, n_poll79);
        $display("       res_wptr=%0d res_len=%0d pub_cnt=%0d deep_done=%0b",
                 res_wptr, res_len, pub_cnt, u_deep.done_r);
        fail_cnt = fail_cnt + 1;
        $display("== RESULT: %0d pass / %0d fail ==", pass_cnt, fail_cnt);
        $finish;
    end

endmodule
