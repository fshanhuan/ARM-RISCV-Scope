/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 EES331 scope2 contributors -- 裸机固件 v1 接口常量 */
/* =============================================================================
 * sw/ps/scope_v1.h -- 固件 v1 的**唯一常量表**：寄存器 idx、OCM 地址、帧格式、
 *                    采样率换算、错误码。
 * -----------------------------------------------------------------------------
 * 为什么把常量全塞进一个头：
 *   11-22 那版把 idx 散落在 monitor.c 的 1.2 万行里，改一个号要全文件搜；而且
 *   PC 侧（tools/scope_serial.py）、RTL（board/rec_mmio.sv）、文档三处各有一份，
 *   一旦不一致就是"读错寄存器、还不报错"。v1 只允许**一处**定义：这里。
 *   谁要改号，先改 `docs/寄存器表_v1.csv`，再改这里，最后改 board/rec_mmio.sv。
 *
 * ★★ idx 的权威来源：`docs/寄存器表_v1.csv`（2026-11-28，S2 反推）★★
 *   下面每一个号都抄自那个文件，不是猜的。两条**必须记住**的坑：
 *
 *   ① board_top.sv 只把 **idx>=16** 转发给 rec_mmio；idx0..15 是 SoC 核心寄存器
 *      （rtl/soc_map.sv：idx0=TXDATA、idx2=RXDATA、idx5=BOOTREQ……）。
 *      所以**任何新功能都不许用 0..15** —— 写 idx0 会把字节发到串口 TX，写
 *      idx5 会触发重新引导。v1 的新寄存器因此落在 42 与 47..54。
 *      （代价：11-22 里 idx47..50 是 MEAS_MIN/MAX/MEAN/CNT，v1 整体删掉了窗内
 *        测量，把那四个号**重新分配**给 预触发深度/采样率/帧长/全局控制。）
 *
 *   ② idx22(AWG_CFG) 和 idx51(REC_DDS) 在 11-22 版里原本是 I2C_A_TX / TEXT_PUT
 *      （I2C 与文本层在 v1 已整体删除），v1 **重新分配**给波形发生器 / DDS。
 *      写这两个号不会打到别的功能上。
 *      ★ 2026-11-29（v2.1）：board/rec_mmio.sv 已经译码这两个号（→ board/awg_dds.sv），
 *      所以 `AWG` 命令真的能出波形；但**两个号仍然只写**（读回 0，和 idx34/38/39/43/44
 *      一样），固件必须自己留影子（§2b）。再老的 v1 位流上写进去只是被丢弃 ——
 *      `AWG` 仍回 OK（回包里有 inc/div 可对账），"位流有没有 AWG"由 `BODE` 探测。
 *
 *   ③ 5 个常用寄存器**没有读回通路**（34 DAC / 38 ADC_CTL / 39 ADC_CH /
 *      43 TRIG_TH / 44 TRIG_CTL，CSV 的 readback 列 = N）。所以 STAT 里所有
 *      "配置"字段（rate/ns/ch/trg/lvl/run/env/fmt）**只能来自软件影子**；
 *      只有 cnt(idx40) / ovf(idx36) 是真读回来的。
 *
 * 编译期可覆盖项：SCOPE_MMIO_BASE / SCOPE_FW_VER / SCOPE_BIT_TAG / SCOPE_XDC_VER
 *                 （build_v1.sh 支持 `-D`）。
 * ============================================================================= */
#ifndef SCOPE_V1_H
#define SCOPE_V1_H

/* -----------------------------------------------------------------------------
 * 0. 基本类型
 *   本固件**不依赖 BSP**（-nostdlib、无 xil_types.h），自己定义最小类型集合。
 *   如果哪天要和 Xilinx 头混编（XIL_TYPES_H 已定义同名 typedef 会冲突），
 *   定义 SCOPE_HAVE_XIL_TYPES 即可跳过。
 * -------------------------------------------------------------------------- */
#ifndef SCOPE_HAVE_XIL_TYPES
typedef unsigned char      u8;
typedef unsigned short     u16;
typedef unsigned int       u32;
typedef unsigned long long u64;
typedef signed short       s16;
typedef signed int         s32;
typedef signed long long   s64;
#endif

#ifndef NULL
#define NULL ((void *)0)
#endif

/* -----------------------------------------------------------------------------
 * 1. MMIO 基址与寄存器索引
 *   编址：addr = base + idx*4。base 由 BD 决定，**任何地方不得硬编码**。
 *     旧 BD 0x4004_0000 / 新 BD 0x4001_0000（PS 变体，见 board_top_ps_rec.sv
 *     与 tools/ps/arm_drain.tcl 头注释）。缺省按新 BD。
 * -------------------------------------------------------------------------- */
#ifndef SCOPE_MMIO_BASE
#define SCOPE_MMIO_BASE 0x40010000UL
#endif

#define SCOPE_REG_ADDR(idx) (SCOPE_MMIO_BASE + (((u32)(idx)) << 2))
#define SCOPE_REG_OFF(idx)  (((u32)(idx)) << 2)

/* =============================================================================
 * A. 寄存器表（逐行抄 docs/寄存器表_v1.csv；列 = idx/偏移/名/读写/复位/读回）
 *    ★ 读回 N 的那些**读出来是 0**，别拿它当判据（11-22 踩过：等一个永远不
 *      变的位，表现成"卡死"）。
 *
 *  ADC / FIFO（PS 变体：xadc_sampler 供数，FIFO 深 1024）
 *   35 / 0x8C  ADC_DATA   R    -           Y  {16'h0, adc[15:0]} **只窥视队头**
 *   36 / 0x90  ADC_ST     R    -           Y  bit0 full bit1 overflow bit2 有数据
 *   37 / 0x94  ADC_LVL    R    -           Y  [10:0] FIFO 现有样本数
 *   38 / 0x98  ADC_CTL    W    0x00000001  N  bit0 en bit1 clr_ovf bit2 pop；★H3
 *   39 / 0x9C  ADC_CH     W    0x0000161B  N  {ch1_en[15] ch1[14:8] ch0[6:0]}；★H5
 *   40 / 0xA0  ADC_CNT    R    -           Y  32 位累计转换数（≈10.25 h 回绕 @116,424 Sa/s）
 *   41 / 0xA4  ADC_LAST   R    -           Y  {16'h0, adc_last}（FIFO 满也更新）
 *   42 / 0xA8  PL_CYCCNT  R    -           Y  自由运行 FCLK0 拍数（32 位）：
 *                                             读两次测 fclk；Δcyc/Δidx40 = 每样本拍数
 *                                             （设计 312）；GCTL.RESET **不清**它
 *
 *  DAC / DDS
 *   34 / 0x88  DAC        W    0x000000FF  N  dac[7:0] → DAC0832；立即生效
 *   51 / 0xCC  REC_DDS    W    0x00000000  N  非 0 = HW 接管 DAC（H4）；写 0 交还
 *   58 / 0xE8  ADC_PAIR   R    -           Y  {8'h0, dac_byte_eff, adc_last[7:0]}
 *                                             PS 变体 dac_byte_eff 硬接 8'hFF（H6）
 *
 *  触发
 *   43 / 0xAC  TRIG_TH    W    0x00000800  N  [15:0] 阈值；无读回
 *   44 / 0xB0  TRIG_CTL   W    0x00000000  N  bit0 en bit1 clear(单拍) bit3:2 mode；无读回
 *   45 / 0xB4  TRIG_ST    R    -           Y  bit0 fired bit1 above
 *   46 / 0xB8  TRIG_CNT   R    -           Y  32 位累计触发次数
 *
 *  v1 采集引擎（11-22 的 MEAS_* 已删除，这四个号重新分配；**2026-11-29 起 RTL 已实现**）
 *   47 / 0xBC  TRIG_PRE   RW   0x00000000  Y  [9:0] 预触发深度 0..1023（v1 只存配置，
 *                                              不做真预触发搬移）；读回 bit10 = PRE_OK
 *   48 / 0xC0  RATE_DIV   RW   0x00000001  Y  [8:0] 抽点比 1..256（写 0 当 1，>256 钳 256）
 *   49 / 0xC4  FRAME_NS   RW   0x00000400  Y  [10:0] 每帧点数 16..1024（越界钳位）
 *   50 / 0xC8  GCTL       RW   0x00000001  Y* 写 1 动作：bit0 RUN bit1 STOP
 *                                              bit2 RESET(单拍) bit3 ARM
 *                                              读视图：bit0 run bit1 armed bit2 trig_wait
 *                                              ★ RTL 复位 run=1（自由采样，不是 CSV 写的 0）
 *                                              ★ RESET 清 wp/rp/level/ovf/sample_cnt，**不动 run**
 *   52 / 0xD0  SYS_ID     R    0x53434F50  Y  "SCOP"：读到它就说明 AXI 活着
 *   53 / 0xD4  SYS_VER    R    0x00010001  Y  {fw_major, fw_minor, bit_build, xdc_ver}
 *                                              缺省 = 0.1 / b0 / v1（patch 由软件补 .0）
 *
 *  波形发生器 / DDS（v2.1：RTL 已实现，见 board/awg_dds.sv 与 §2b）
 *   22 / 0x58  AWG_CFG    RW   0x00000000  N  [1:0]shape [2]en [7:4]div [15:8]amp
 *                                              [23:16]offset [31:24]duty（只写，无读回）
 *
 *  IROM 热加载窗口（v1 不做 RVLOAD，只留号防撞）
 *   60 / 0xF0  IROM_WDATA W    ...        N
 *   61 / 0xF4  IROM_ADDR  RW   ...        N
 *   62 / 0xF8  IROM_CMD   W    ...        N   唯一能改 CPU 取指内容的寄存器
 *   63 / 0xFC  IROM_ST    R    ...        N
 * ========================================================================== */
/* -----------------------------------------------------------------------------
 * v2.0 追加号（docs/SPEC_v2_增量.md §3）：**只追加，不挪 v1 的号**。
 *   32   ALM_ST    R bit0=alm [31:16]=almn 低 16 位
 *   33   PST_CNT   R 保护态粘滞计数
 * ★ 这 2 个号在 board/rec_mmio.sv 里**没有译码**（default: 读回 0 / 写丢弃），
 *   而且 W7 起 32/33 归软核结果区状态（写 idx32 = 武装 tap），所以那两个
 *   "影子写"已经删了（§10.5）。判据只从 STAT 的尾字段取。
 * ★★ v3.11（J1，2026-12-02）：**16..20 不再是 MEAS/ALM 的固件影子** ★★
 *   v2.0 把 16..19 当 MEAS_MIN/MAX/MEAN/CNT、20 当 ALM_CTL，全是"写进去被丢弃"
 *   的影子。J1 需要一段连续的 5 个号（地址/数据/状态/控制/魔术）当**软核读口**，
 *   这 5 个正好是 6 位页里唯一连续的空号段，于是：
 *     · idx16..20 = `RV_DP_*`（见下面 v3.11 段；RTL 由 deep_mem 的读口译码）；
 *     · MEAS/LVL 的数据只留在软件影子里（`g_meas_min/max/mean/cnt`、`g_alm_ctl`），
 *       STAT 的字段名/顺序/数值一个都没变；
 *     · 原来那 5 笔"影子写"**必须删**（已删）：idx16 的写现在是**一次读脉冲**、
 *       idx19 的写是 DP 的 done 控制 —— 留着它们等于每帧往深存储读口打一拳。
 * -------------------------------------------------------------------------- */
#define IDX_ALM_ST       32   /* v2 遗留号（W7：idx32 写 = 武装 tap ⇒ 该影子写已删，见 §10.5） */
#define IDX_PST_CNT      33   /* v2 遗留号（W7：idx33 只读；同上，已无引用点） */
#define IDX_AWG_CFG      22   /* csv: AWG_CFG  v2.1 RTL 已译码（只写，无读回，见 §2b） */
#define IDX_DAC          34   /* csv: DAC      W, 复位 0xFF */
#define IDX_ADC_DATA     35   /* csv: ADC_DATA R, 只窥视不弹 */
#define IDX_ADC_ST       36   /* csv: ADC_ST   R */
#define IDX_ADC_LVL      37   /* csv: ADC_LVL  R */
#define IDX_ADC_CTL      38   /* csv: ADC_CTL  W, ★H3：绝不能写 0x2 */
#define IDX_ADC_CH       39   /* csv: ADC_CH   W, ★H5：无读回 */
#define IDX_ADC_CNT      40   /* csv: ADC_CNT  R */
#define IDX_ADC_LAST     41   /* csv: ADC_LAST R */
#define IDX_PL_CYCCNT    42   /* v1 新增（2026-11-29）：自由运行 fclk 拍数，用于实测 fclk */
#define IDX_TRIG_TH      43   /* csv: TRIG_TH  W, 无读回 */
#define IDX_TRIG_LVL     IDX_TRIG_TH   /* 旧名兼容（SPEC 叫"触发电平"） */
#define IDX_TRIG_CTL     44   /* csv: TRIG_CTL W, 无读回 */
#define IDX_TRIG_ST      45   /* csv: TRIG_ST  R */
#define IDX_TRIG_CNT     46   /* csv: TRIG_CNT R */
#define IDX_TRIG_PRE     47   /* csv: TRIG_PRE RW, RTL 已实现（11-29），有读回 */
#define IDX_RATE_DIV     48   /* csv: RATE_DIV RW, RTL 已实现（11-29），有读回 */
#define IDX_FRAME_NS     49   /* csv: FRAME_NS RW, RTL 已实现（11-29），有读回 */
#define IDX_GCTL         50   /* csv: GCTL     RW, RTL 已实现（11-29），部分读回 */
#define IDX_REC_DDS      51   /* csv: REC_DDS  W,  ★H4：非 0 硬件接管 DAC（v2.1 RTL 已译码） */
#define IDX_SYS_ID       52   /* csv: SYS_ID   R, 魔术 0x53434F50 */
#define IDX_MAGIC        IDX_SYS_ID    /* 旧名兼容 */
#define IDX_SYS_VER      53   /* csv: SYS_VER  R */
#define IDX_VER          IDX_SYS_VER   /* 旧名兼容 */
/* idx54：CSV 里**没有这一行**（表从 53 直接跳到 58），但 2026-11-29 的 RTL
 * 已经把它实现成只读 FRAME_ST（帧计数/帧边界粘滞位/帧内位置，见
 * board/rec_mmio.sv）。v1 固件不读它，宏名保留 "UNUSED" 只是历史；补 CSV 时
 * 别改号。 */
#define IDX_FRAME_ST_UNUSED 54
#define IDX_ADC_PAIR     58   /* csv: ADC_PAIR R */
#define IDX_DAC_BYTE     IDX_ADC_PAIR  /* 旧名兼容（H6 判据不可用） */
#define IDX_IROM_W0      60
#define IDX_IROM_W1      61
#define IDX_IROM_W2      62
#define IDX_IROM_W3      63

/* ---- v3.11（J1，2026-12-02）：全深度包络的**软核读口** idx16..20 ---------------
 * 契约（docs/寄存器表_v1.md §14；RTL = board/rv_deep.sv，读的是 board/deep_mem.sv
 * 的 131072×16 记录区）：
 *
 *   idx 名字          读写  语义
 *   16  RV_DP_ADDR    RW   [16:0] 记录区偏移；**写 = 单拍发一次读**
 *   17  RV_DP_DATA    RO   [15:0] 读回数据，写 idx16 后**下一拍**有效
 *   18  RV_DP_ST      RO   bit0 valid bit1 done bit2 res_err
 *   19  RV_DP_CTL     W    bit0 置 done、bit1 清 done；读视图同 idx18
 *   20  RV_DP_ID      RO   0x4450_3031（"DP01"）
 *
 * 为什么需要它：ARM 读深存储要走 `idx68` 写地址 + `idx69` 读字 = **两次 MMIO
 *   事务/点**；扫 131072 点 ≈ 26 万次 MMIO（~0.5 s，期间串口全停）。软核有
 *   "写地址就得到数据"的两笔口子，且本来闲着 ⇒ 全深度 min/max 包络交给它算，
 *   ARM 只读 1024 个结果字（2 帧 ENV，见 §3.10）。
 * ★ 数据是**左对齐 16 位**（12 位码在 [15:4]，与 FIFO/idx69 同口径），所以软核
 *   每个点 `>> SCOPE_ADC_SHIFT` 一次再比 —— 结果区里存的就是 12 位码。
 * ★ idx20 是只读魔术：老位流（没译码这一段）读 0 ⇒ `FMT 6`+`CAP` 回 501
 *   not_impl，**不假装**扫过（与 FMT 4 的 DEEP_PRE/POST 探针同一套纪律）。
 * ★ 这 5 个号的"固件影子"历史见上面 v2.0 段 —— 影子写已删，别再写回去。
 */
#define IDX_RV_DP_ADDR   16
#define IDX_RV_DP_DATA   17
#define IDX_RV_DP_ST     18
#define IDX_RV_DP_CTL    19
#define IDX_RV_DP_ID     20

#define RV_DP_ID_MAGIC     0x44503031UL   /* "DP01"：读到它 = 这颗位流有这个口 */
#define RV_DP_ST_VALID     0x1U
#define RV_DP_ST_DONE      0x2U
#define RV_DP_ST_RES_ERR   0x4U
#define RV_DP_CTL_SET_DONE 0x1U
#define RV_DP_CTL_CLR_DONE 0x2U

/* IROM 尾部的**输入描述字**（16374..16377）。为什么正好是这 4 个字：
 * RVLOAD 只写到 16373（ITEMS）与 16368（头字），Hann 表止于 16367 ⇒ 16374..16377
 * 是 IROM 尾部唯一的 4 连空号，且紧贴已有的邮箱区（16368..16373）。
 *   {16'h4A31, buckets} · n · flags · seq
 * flags：bit0 = 有符号比较（本版只用无符号 ⇒ 0）、bit1 = abs（**本版不做**，
 * 置了固件就回 400，绝不静默降级成"忘了取绝对值"）。 */
#define RV_DP_REQ_WORD    16374U
#define RV_DP_N_WORD      16375U
#define RV_DP_FLAGS_WORD  16376U
#define RV_DP_SEQ_WORD    16377U
#define RV_DP_REQ_MAGIC   0x4A31U
#define SCOPE_DENV_FLAG_SIGNED 0x1U
#define SCOPE_DENV_FLAG_ABS    0x2U

/* ---- v3.4（W3/W4）：第二页 idx64..70（docs/寄存器表_v1.md §11/§12）-------------
 * 索引空间从 6 位扩到 7 位（PS/AXI 侧能访问 0..127），**0..63 逐位不变**。
 *   64 SAMPLE_PERIOD RW [15:0] 采样节拍拍数（钳 8..4095，复位 312）
 *   65 DEEP_CTL      RW 写 bit0=arm(单拍) bit1=force trig(单拍) bit2=abort(单拍)；
 *                      读 bit2=done bit1=armed bit0=cfg_err
 *   66 DEEP_PRE      RW [16:0] 预触发点数（arm 时锁存）
 *   67 DEEP_POST     RW [16:0] 触发后点数（复位 1024，arm 时锁存）
 *   68 DEEP_ADDR     RW [16:0] 相对记录区起点的偏移；**写它同一拍**把 mem[addr]
 *                      打进读寄存器（不动写指针）
 *   69 DEEP_DATA     R  {16'h0, 上一个 idx68 写操作锁存的那个 16 位字}
 *   70 DEEP_ST       R  {trig_ptr[15:0], depth[15:0]}（诊断）
 * ★ 软核（CPU）数据口只到 0..63，第二页只有 PS 能访问 —— 这正是固件的通道。 */
#define IDX_SAMPLE_PERIOD 64
#define IDX_DEEP_CTL      65
#define IDX_DEEP_PRE      66
#define IDX_DEEP_POST     67
#define IDX_DEEP_ADDR     68
#define IDX_DEEP_DATA     69
#define IDX_DEEP_ST       70

/* ---- v1.3.2（A1）：idx81 RTL_CAPS —— **这颗位流有哪些能力**（只读，写无效）----
 * 为什么需要它：固件到这一轮为止**没有任何办法问"位流里有没有某个功能"**。
 *   `bit=core_v12` 那个 tag 是 build_fw.ps1 编译期塞进去的字符串，不是板上读出来的
 *   ⇒ 拿一颗老位流烧上去，固件照样自称 v1.3.1，写下去的新位被静默忽略，然后
 *   回一份"看起来正常、内容却是垃圾"的数据（本工程最常见的静默错帧）。
 * 用法（照 `rvz_feature()` 的三态纪律）：**先读 caps，没有能力就回 501 not_impl**，
 *   绝不"写下去试试看"。
 *   bit0 = DEEP_CTL.bit3（深存储触发闸门放开）已实现
 *   bit1 = idx79/80 `RV_TASK`/`RV_ACK` 邮箱已实现
 *   bit2 = IROM 异步复位（R14）已修
 *   bit3 = 软核读口扩展（R2）已做
 *   [15:8] = core 序号（12 / 13 / …）
 * ★ 位是**常量**而不是控制位回读 —— 它的语义是"支持/不支持",不是"现在开着没有"。 */
#define IDX_RTL_CAPS      81
#define RTL_CAP_TRIGOPEN    0x1U
#define RTL_CAP_RV_TASK     0x2U
/* ★ v1.15.0（core_v21）：bit2 从这一版起 = **DEEP_FEED**（见下面那一段）。
 * 旧的 `RTL_CAP_IROM_ARST` 名字保留（同值 0x4）：v1.3.2 的编号表里 bit2 写的是
 * "IROM 异步复位（R14）已修"，但**从没有**任何已发布核在 RTL_CAPS 里置过这一位
 * （core_v15..v20 的 caps 实测都是 0x…1B / 0x…1，即 bit0/1/3/4）⇒ core_v21 把它
 * 重新分配给 DEEP_FEED。固件里**不要**再拿 RTL_CAP_IROM_ARST 判 IROM 复位，
 * 新代码一律用 RTL_CAP_DEEP_FEED。 */
#define RTL_CAP_IROM_ARST   0x4U
#define RTL_CAP_CPU_RD_EXT  0x8U
/* ★ v1.15.0：`RTL_CAPS.bit2 = DEEP_FEED = 0x0000_0004` —— 深存储记录区由采样流
 *   **直接喂**（`deep_mem.wr_en` 不再跟 FIFO 的 `!full`/弹出走），于是固件可以在
 *   `REC` 武装之后**立刻返回**、采集期间一个 FIFO 样本都不排空。
 * 为什么这一位的语义必须"先读 caps 再决定路径"（与 rvz_feature() 同一条纪律）：
 *   core_v20 及以前没有它 ⇒ 深存储还是"FIFO 满就停写"的老形态，固件必须
 *   "边排空边等 done"（= `CAP t` 的那套），否则记录永远收不满、done 永远不来。
 *   不带这一位探测就按新路径跑 ⇒ 老位流上 `REC` 会静默卡到超时；
 *   反过来按老路径跑新位流 ⇒ 能跑但白排空、失去"武装后立刻返回"的意义。
 * ⇒ 固件判据：有 bit2 = 解耦路径（非阻塞可用、不排空）；没有 bit2 = 老路径
 *   （`REC` 不带 `w` 一律 501，带 `w` 退回边排空边等）。 */
#define RTL_CAP_DEEP_FEED   0x4U
/* ★ v1.4.0（B1）：`bit4 = 邮箱**在 CPU 侧真的可达**`。
 * 为什么 bit1 不够（这是本项目自己踩的坑，写在这里免得再犯）：core_v13/v14 的
 *   `rv_bridge` 里**寄存器**是做了的（PS 写 79、读 80 都正常），但**软核的地址通路
 *   没打通** —— `board/soc_bus.sv` 的 `mmio_idx = addr[7:2]` 只有 6 位，
 *   ⇒ 软核永远产生不了 79/80，`cpu_rd_idx==79` 是**死条件**。
 *   于是 `bit1=1` 只说明"寄存器存在"，不说明"软核够得着"；
 *   拿 bit1 当"可用"判据的固件会写下去然后等一个永远不来的 ACK（超时，而不是 501）。
 * ⇒ 从此：**bit1 = 寄存器存在，bit4 = 软核可达**。固件只认 bit4。
 *   core_v15 起 bit4=1（`RTL_CAPS = 0x0000_0F1B`）。 */
#define RTL_CAP_RV_TASK_OK  0x10U
/* ★ v1.16.0（core_v22）：`bit5 = ENV_TASK = 0x20` —— 常驻分派器多了一个
 *   **task 4（0x0004）= 预览包络**：软核从 rv_zip 的冻结 tap 帧（1024 点）算
 *   128 对 MIN/MAX（结果字 `(max<<16)|min`，12 位码，每 8 点一桶），推进
 *   rv_zip 结果区（idx28/29/30，len=128），PS 按深包络同一读法读回。
 *   core_v22 整字 = 0x0000_163F（核号 22 + bit0/1/2/3/4/5）。
 * ☆ 为什么单独一位而不是"有 bit4 就算会"：bit4 只说"邮箱软核可达"，task 4
 *   是新加的**功能**；老分派器镜像（core_v21 及以前）有 bit4、没有 task 4，
 *   拿 bit4 当判据会让每一条 ENV 帧都白等一次 ACK 超时（50 ms/帧），再退回 ARM。
 *   所以固件启用 ENV 软核路径必须 **bit5 && bit4 && featver==分派器** 三者同时成立；
 *   任缺其一 ⇒ 老位流/老镜像：**不碰 tap/task**，直接走 ARM 参考。 */
#define RTL_CAP_ENV_TASK    0x20U
#define RTL_CAPS_CORE_SHIFT 8
#define RTL_CAPS_CORE_MASK  0xFFU

/* ---- v1.4.0（B1）：软核**任务字邮箱**（idx79 / idx80，core_v13 起在位）----
 * 为什么需要它：在这个版本之前，PS 跟软核说话只有 **IROM 一条通道**，而 IROM 绑在
 *   `HOLD` 上（`rv_hold_enter()` 把 CPU 按在复位里、交出 IROM；`rv_hold_exit()` 放行后
 *   **CPU 从 0x0 重新跑**）。所以每次"换个功能"都是"停核 + 重写 + 重启"，
 *   连 J1 只改 4 个描述字也一样。邮箱把这条路改成"写 1 个字 + 等 ACK"。
 *
 * idx79 `RV_TASK`（PS 写 / 软核读**第二读视图**）：
 *   [15:0]  task id：0x0000 空闲 / 0x0001 RVZ 压缩 / 0x0002 深包络 /
 *           **0x0003 FEATX 十项特征（v1.13.0 / M.3）**
 *   [31:16] **epoch**：PS 每次请求自增（写满回绕；0 只给"空闲"用）
 *   ★ 为什么必须有 epoch：常驻分派器只在"任务字**整个 32 位**变了"时才动作。
 *     没有 epoch 的话，连着两次相同 task 的请求，第二次会被当成重复跳过 ⇒
 *     PS 拿到**上一轮的旧桶**，而长度/格式全对（静默错帧）。
 *
 * idx80 `RV_ACK`（软核写 / PS 读）：
 *   [15:0]  认下的 task id
 *   [23:16] 认下的 epoch 低 8 位（回显 idx79[23:16]）
 *   [24]    busy（正在跑）
 *   [25]    done（跑完）
 *   [26]    err（不认识的 task id）
 *   ★ PS 的判据：`[15:0]==task && [23:16]==(epoch&0xFF) && [24]==0` ⇒ 切换完成；
 *     `[25]==1` ⇒ 结果就绪。 */
#define IDX_RV_TASK       79
#define IDX_RV_ACK        80

#define RV_TASK_IDLE      0x0000U
#define RV_TASK_RVZ       0x0001U
#define RV_TASK_DEEPENV   0x0002U
/* ★ v1.13.0（M.3）：FEATX 走任务字。**不再需要** RVLOAD builtin 镜像；
 *   body 在常驻分派器里，读 rv_zip 的冻结 tap 帧（idx26/27），把十项特征
 *   推进结果区（idx28/29/30，len=10），PS 再读回来自己比对。
 *   task 字 [31:24] 必须为 0（FEATX 没有 k；帧长固定 SCOPE_NS_MAX=1024）。 */
#define RV_TASK_FEATX     0x0003U
#define RV_FEATX_ITEMS    10U      /* 结果区里的特征字数（== RV_ITEM_COUNT） */
/* ★ v1.16.0：预览包络走 task 4（core_v22 起 / RTL_CAPS.bit5 = RTL_CAP_ENV_TASK）。
 *   `sw/ps/rv_dispatch_prog.h` 由 sim/gen_rv_dispatch.py 生成时定义 RV_TASK_ENV；
 *   这里 `#ifndef` 兜底，生成头还没重生成时也能编（值必须与契约一致：0x0004）。
 *   ★ P2b（v1.16.0 收口，core_v23）：**k = step = g_ns/128 ∈ 1..8**（不是 0！）：
 *     任务字 = RV_TASK_WORD(RV_TASK_ENV, epoch, step)；软核只读 tap 前 128*step 个样本，
 *     每 step 点一桶、128 桶、结果字 (max<<16)|min（12 位码，无左对齐）。
 *     k=0 或 k>8 ⇒ 软核回 ACK err、不跑体（旧 core_v22 dispatcher 只认 k=0）——
 *     固件因此把"core_v22 + k=step"的 ACK err 当普通失败处理：清握手、回 ARM 参考，
 *     不会挂死，也不会发错帧（老位流/老镜像自动回落）。
 *   NS 覆盖：软核只接 NS∈[128,1024]（step = NS/128；ARM env_build 的 n≥128 口径）；
 *     NS<128 走 ARM（env_build 的"复制"语义），不 arm tap / 不 pad / 不发 task 4。
 *     注意 NS 与 128*step 不必相等（如 NS=233 ⇒ step=1，只用前 128 点；NS=1022 ⇒
 *     step=7，只用前 896 点）—— ARM 参考与软核读的都是"前 128*step 个样本"，逐桶相等。 */
#ifndef RV_TASK_ENV
#define RV_TASK_ENV       0x0004U
#endif
/* task 4 的 k 上限（= 1024/128）。新生成头若自带 RV_ENV_STEP_MAX 用它的；没有就兜底。
 * 固件只用这一个名字判 k 域；不要用旧头的 RV_ENV_STEP（旧头里它是"1024 点固定 step=8"
 * 的说明常量，语义已变，别再引用）。 */
#ifndef RV_ENV_STEP_MAX
#define RV_ENV_STEP_MAX   8U
#endif

#define RV_ACK_TASK_MASK  0x0000FFFFU
#define RV_ACK_EPOCH_SHIFT 16
#define RV_ACK_EPOCH_MASK 0x000000FFU
#define RV_ACK_BUSY       0x01000000U
#define RV_ACK_DONE       0x02000000U
#define RV_ACK_ERR        0x04000000U

/* 等 ACK 的上限（ms）。切换本身是"分派器转一圈"，μs 级；给 20 ms 是三个数量级的余量，
 * 同时也是**有限**的：分派器没在跑（镜像没载 / 核被按住）就一定超时并回 503。 */
#define SCOPE_RV_ACK_TIMEOUT_MS 20U

/* 常驻分派器镜像的 featver（`idx55`，由**镜像自己**在装载时发布）。
 * 号段约定：0x46540000 = boot、0x46540001 = 内置常规镜像、0x46540002 = 深包络镜像、
 * **0x46540003 = 常驻分派器**。`deep_env_capture()` 靠它选路径：
 *   0x46540003 ⇒ 写任务字（不再停核、不再写 IROM）；
 *   0x46540002 ⇒ 老路径（HOLD + IROM 描述字），保留兼容。 */
#define RV_DISPATCH_FEATVER  0x46540003UL

/* ---- W5A（2026-12-01）：第二页 idx71 ETS_PHASE（docs/寄存器表_v1.md §13）-----
 *   71 ETS_PHASE  RW  [31:0] 相位偏置，**原样存、原样读回**（不钳位、无动作位）
 * ★ 只改 `awg_dds` 的**查表相位**（`ph_out = ph + phase_off`）：
 *   不改频率、不改 valid/code 的更新时刻；运行中写 ⇒ 输出相位跳变（这正是 ETS 要的）。
 * `2^32/256` = `0x0100_0000` 正好是 1/256 个周期 ⇒ 256 步拼成一张等效时间网格。
 * ★ 复位值 0 ⇒ 与加这个寄存器之前**逐点相同**；固件用完必须写回 0（见 ets_capture）。
 * ★ 老位流（rec_mmio 没译码 71）读回 0 ⇒ 固件写一个非零相位再读回来自证，
 *   对不上就回 501，**不假装**做过（与 FMT 4 的 DEEP_PRE/POST 探针同一套纪律）。 */
#define IDX_ETS_PHASE     71

/* ---- J2-B（2026-12-02）：PL 扫频器 `board/bode_eng.sv` 的 PS 专页 idx72..78 ------
 * 契约 = `board/bode_eng.sv` 文件头（RTL 是唯一来源；本段只是固件侧的镜像）。
 *   72 BODE_CFG    RW  bit0 arm（**单拍**：写 1 触发一次）bit1 abort（单拍：写 1 停）
 *                      [23:8] settle_us；[7:2]/[31:24] 保留。**整字读回**
 *                      复位 0x0003_E800（settle = 1000 µs = 1 ms）
 *   73 BODE_F0     RW  起始频率 Hz（> 0x00FF_FFFF 由 RTL 钳位）
 *   74 BODE_RATIO  RW  等比因子 Q16。与固件 `bode_freq_list()` **逐位同口径**：
 *                      f <- (f·ratio + 32768) >> 16
 *   75 BODE_N      RW  点数 1..256。**不钳位**（9 位影子），越界由 bode_eng 在 arm 时
 *                      置 cfg_err
 *   76 BODE_AMP    RW  AWG 幅度 0..255（复位 128 = 单位增益）
 *   77 BODE_ST     RO  bit0 busy / bit1 done / bit2 cfg_err / bit3 pop_err /
 *                      bit4 stall_err / [15:8] ndone / [23:16] cur
 *                      ★ ndone 是 **8 位、n=256 时饱和到 255**（不回绕）⇒ done 后可能是
 *                      255/256；判完成只看 done(bit1)+BODE_N，**不要用 ndone 判完**。
 *   78 BODE_TBL    RW  **写 = 设表地址（0..255）；读 = 该点 vpp**。
 *                      ★ vpp 是 **12 位 ADC 码值（0..4095）**，与 `MEAS vpp`/`a=` 同量纲
 *                      （RTL 已在 12 位码上取 min/max，见 bode_eng 文件头 §vpp 量纲）；
 *                      固件**直接透传，不要再右移 4**（右移会把 vpp 缩小 16 倍）。
 *                      地址写在**同一拍**把该点锁进 bode_eng 的读寄存器（下一拍起
 *                      读回有效）；扫频进行中读表是旧值，正常用法是 done=1 后逐点读。
 * ★ 这是 **PS 专页**：软核的 MMIO 索引只有 6 位（board/soc_bus.sv:107），
 *   物理上到不了 72..78 —— 所以"系统自主扫频"里的"自主"在 PL，不在软核
 *   （docs/决策_J2_BODE.md §7.2/§7.3）。固件只用 PS 通道访问这 7 个号。
 * ★ 为什么是 7 个号：CFG/F0/RATIO/N/AMP/ST/TBL，一个都不能少；72..79 里 79 留空，
 *   号段取舍的核实记录在 `board/rec_mmio.sv` 文件头 J2 段与 `board/bode_eng.sv`
 *   §偏离第 1 条。 */
#define IDX_BODE_CFG      72
#define IDX_BODE_F0       73
#define IDX_BODE_RATIO    74
#define IDX_BODE_N        75
#define IDX_BODE_AMP      76
#define IDX_BODE_ST       77
#define IDX_BODE_TBL      78

/* BODE_CFG 的位/复位值（与 board/rec_mmio.sv 的 32'h0003_E800 同源）。
 * ★★ 为什么固件**不能**只写 `BODE_CFG_ARM`：72 号是"整字读回 + 整字覆盖"的影子，
 *   而 settle 就在同一个字的 [23:8]。只写 bit0 会把 settle 清成 0（= 不等，
 *   bode_eng 直接进 FLUSH），所以"arm 且 settle 保持默认 1 ms"必须写成
 *   `BODE_CFG_DEFAULT | BODE_CFG_ARM` = 0x0003_E801。这是本固件对任务书
 *   "再写 72 = bit0（settle 用默认 1 ms，不要改）"的字面解释（见 fn_bode 的
 *   bode_auto_arm 注释）。abort 同理带默认 settle 字段，免得影子漂成 0。 */
#define BODE_CFG_ARM         0x00000001UL
#define BODE_CFG_ABORT       0x00000002UL
#define BODE_CFG_SETTLE_SHIFT 8U
#define BODE_CFG_SETTLE_US   1000U
#define BODE_CFG_DEFAULT     (BODE_CFG_SETTLE_US << BODE_CFG_SETTLE_SHIFT)

/* BODE_ST 的位段（读 idx77）。 */
#define BODE_ST_BUSY      0x01U
#define BODE_ST_DONE      0x02U
#define BODE_ST_CFG_ERR   0x04U
#define BODE_ST_POP_ERR   0x08U
#define BODE_ST_STALL_ERR 0x10U
#define BODE_ST_NDONE(st) (((st) >> 8) & 0xFFU)   /* 8 位；n=256 时饱和 255，不用于判完成 */
#define BODE_ST_CUR(st)   (((st) >> 16) & 0xFFU)

/* `BODE <n> auto` / `BODE auto` 的单行缓冲（**不是** fn_bode 的 6176 B 缓冲）。
 * 按**格式化最坏值**算（f 是 24 位、可能被钳到 0xFFFFFF ⇒ 每数最多 8 位）：
 *   第 1 行 "# BODE n="(10)+n(≤3)+" f="(3)+256×(8 位+',')=2304 ⇒ **2320 B**（含 NUL）；
 *   第 2 行 "# BODE a="(10)+256×(4 位+',')=1280                   ⇒ **1290 B**（含 NUL）。
 * 取 2560（向上取到 32 的倍数），只有 2.5 KB .bss；fn_bode 的 6176 B 缓冲不动、不共享。 */
#define SCOPE_BODE_AUTO_LINE_MAX 2560U

/* v3.4（W3）：SAMPLE_PERIOD 的两个已标定取值（docs §11.2）。
 *   312 = 4(DCLK→ADCCLK) × 3(序列通道) × 26(ADCCLK/conv) ⇒ fs = fclk/312
 *   104 = 4 × 1 × 26                                  ⇒ fs = fclk/104（3×）
 * ★ 312 → 104 **必须同时**把序列器改成单通道（见 XADC_CFG49_*），否则节拍快了
 *   3 倍、ADC 还在轮三路 ⇒ 帧里是三个通道交织，不是 3 倍单通道数据。 */
#define SCOPE_PERIOD_TRI  312U
#define SCOPE_PERIOD_ONE  104U
#define SCOPE_PERIOD_DEF  SCOPE_PERIOD_TRI

/* ---- v2.3 Tier2：软核桥（board/rv_bridge.sv）---------------------------------
 * 这些 idx 的**读**由 rv_bridge 译码、写由 rv_bridge 的安全门把关：
 *   55 FEATVER  R  软核特征版本（载入镜像 0x46540001 / 固化镜像 0x46540000）
 *   56 PLSEQ    R  软核发布帧序号（每次发布 +1）
 *   57 RV_MAGIC R  0x53434F50
 *   59 RV_WORDS R  软核自报的 IROM 字数
 *   21 RV_RESULT R {items[31:24], mismatch[23:16], seq[15:0]}（FEATX 的回执）
 *   60..63 见上（IROM 写窗口；60 的读 = IROM[61] 回读，仅在 CPU 停机时有效）
 * --------------------------------------------------------------------------- */
#define IDX_RV_RESULT    21
#define IDX_FEATVER      55
#define IDX_PLSEQ        56
#define IDX_RV_MAGIC     57
#define IDX_RV_WORDS     59

#define RV_MAGIC             0x53434F50UL
#define RV_FEATVER_BOOT      0x46540000UL
#define RV_FEATVER_LOADED    0x46540001UL
#define RV_ITEM_COUNT        10U

/* IROM 字地址（与 sim/gen_rv_prog.py 的头部注释、board/rv_bridge.sv 同一张表） */
#define RV_FRAME_WORD    8192U    /* 1024 x 32b 帧缓冲（低 12 位 = 样本） */
#define RV_FEAT_ARM      9232U    /* ARM 算的 10 项特征（ARM -> 软核） */
#define RV_FEAT_RV       9248U    /* 软核算的 10 项特征（软核 -> ARM，审计） */
#define RV_HANN_WORD     16240U   /* 128 点 Q15 Hann 表（RVLOAD 一起载） */
#define RV_HANN_N        128U
#define RV_HDR_WORD      16368U   /* {16'hA55A, words} */
#define RV_CFG_WORD      16369U   /* {ns[10:0]} */
#define RV_REQ_WORD      16370U   /* {16'hF00D, seq} */
#define RV_ACK_WORD      16371U
#define RV_MIS_WORD      16372U
#define RV_ITEMS_WORD    16373U

/* ---- W7（2026-12-01）：RVZ-v1 软核帧压缩（idx 26..33）--------------------------
 * 契约 = `docs/规格_W7软核压缩.md`（**唯一来源**，位号/字节序/CRC 定义都不许自己改）。
 * 数据通路：`rv_zip.tap`（2048x16 双缓冲）→ **PS 写 idx32 武装** → 从下一个**被弹出的**
 *   FIFO 样本开始录 → 第 1024 个弹出样本落盘那一拍冻结；软核把冻结帧压成 0.2–0.8 KB，
 *   ARM 只读结果、自己解压、与**同一帧** `(sample >> 4)` 逐点比对。压缩是 frame_grab()
 *   之后的一步，**不改变取数语义**（规格 §10 明说不替代）。
 *
 *   idx  名字          读写  语义
 *   26   RV_TAP_ADDR   RW   [9:0] 冻结缓冲内的样本号（CPU 或 PS 写）
 *   27   RV_TAP_DATA   R    {16'h0, tap[rd_sel][addr]}；组合/一拍寄存、无副作用、不弹队
 *   28   RV_RES_ADDR   RW   PS 写 = 结果区读地址（同拍把该字打进读寄存器）
 *                           CPU 写 = 结果区写指针，**同时清 tap_ready**
 *   29   RV_RES_DATA   RW   CPU 写 = 压进结果区（wptr++，越过 1023 置 res_err）
 *                           PS 读 = 由 idx28 写操作锁存的那个字
 *   30   RV_RES_LEN    RW   CPU 写 = 压缩流字数（发布：res_done=1、pub_cnt++、清 res_err）
 *                           PS 写 0 = 应答（清 res_done）并清 tap_ready / tap_drop
 *   31   RV_RES_CRC    RW   CPU 写 = CRC-32/ISO-HDLC（规格 §5）
 *   32   RV_RES_ST     RW   写 = **武装 tap**（PS 专用、值任意：从**下一个被弹出的**样本
 *                           开始录一整帧，第 1024 个弹出样本落盘时冻结；写不动
 *                           tap_ready / res_done / tap_drop）
 *                           读 = 状态（见下面 RV_RES_ST_* 位）
 *   33   RV_ZIP_VER    R    0x525A0001；**老位流读到 0 ⇒ 固件整段跳过，一个字节都不多读**
 *
 * ★ 老位流（rec_mmio 没译码 26..33）对未实现 idx 返回 0 ⇒ 固件只在 idx33 == MAGIC
 *   时才**可能**走 W7（还要 idx55 的"镜像在"证书，见下）；判定结果缓存在
 *   `g_rvz_feat` 里（三态，最多读一次 idx33 + 一次 idx55）。
 * ★★ v1.3.0（P0-1）：**"位流有能力" ≠ "软核镜像在"** ★★
 *   只判 idx33 是不够的：`RVLOAD deep` / `RVLOAD`（FEATX）/ 固化镜像都会把 IROM 里
 *   的程序换掉，而这几份程序都**不发布压缩流**（idx30/31 永远不会被写）⇒ 每一条
 *   1024 点取帧命令都会白等满 RVZ_SPIN（≈222 ms/帧，2026-12-02 真板实测）。
 *   所以"要不要 arm RVZ tap"必须**同时**要求 idx55 FEATVER == 0x46540001（载入的
 *   zip 镜像自己发布的值）；判定结果缓存在 `g_rvz_feat` 里，**换镜像（RVLOAD）后
 *   必须失效**（`rvz_feat_forget()`，见 scope_v1.c 的 rvz_feature 段）。
 * ★ idx32/33 在 v2.0 曾是 ALM_ST / PST_CNT 的"固件影子"（RTL 从未译码）。W7 位流上
 *   idx33 是只读状态、**idx32 的写 = 武装 tap** ⇒ 那两笔影子写已在 2026-12-01 删除：
 *   否则每次 STAT 都替固件武装 tap，下一次 frame_grab 的 fifo_flush_stale() 会把
 *   1024 个陈旧样本录进 tap ⇒ 冻出一帧旧数据 ⇒ rvz=badcmp。STAT 的字段/数值不变
 *   （alm/almn/pst 仍来自软件影子 g_alm/g_almn/g_pst）。见 docs/寄存器表_v1.md §10.5。
 */
#define IDX_RV_TAP_ADDR   26
#define IDX_RV_TAP_DATA   27
#define IDX_RV_RES_ADDR   28
#define IDX_RV_RES_DATA   29
#define IDX_RV_RES_LEN    30
#define IDX_RV_RES_CRC    31
#define IDX_RV_RES_ST     32
#define IDX_RV_ZIP_VER    33

#define RV_ZIP_VER_MAGIC   0x525A0001UL  /* idx33 的魔术（"RZ" | ver 1） */
#define RV_ZIP_MAX_WORDS   1024U         /* 结果区字数上限（越界 = res_err） */
#define RV_ZIP_NS_REQUIRED 1024U         /* tap 只在 FIFO 填满 1024 点时冻结 */
#define RV_ZIP_BLOCKS      32U           /* 规格 §4.1：B = 32 块 */
#define RV_ZIP_BLOCK_LEN   32U           /* 每块 32 个残差 */
#define RV_ZIP_W_MAX       14U           /* 单块残差位宽上限（规格 §4.3） */
/* v1.0.0：**可被 -D 覆盖**（build_fw.ps1 可能注入 =0 做"没有 W7 软核"的构建）；
 * 缺省 1 = 整条 W7 路径编进镜像。用 #ifndef 而不是直接 #define，否则 -D 会被
 * 头文件里的重定义盖掉（-Wmacro-redefined / MSVC C4005）。 */
#ifndef SCOPE_RVZIP_EN
#define SCOPE_RVZIP_EN     1             /* 编译开关：0 = 整条 W7 路径不编进镜像 */
#endif

/* ---- v1.12.0（T5）：冻结区裁剪开关（`scripts/build_fw.ps1 -ProdMin` 注入）-------
 * 三个开关只做一件事：把**冻结区**（AWG/DAC/BODE/FEATX）从产品固件里整段裁掉，
 * 产品构建 `-ProdMin` 同时定义 SCOPE_NO_AWG / SCOPE_NO_BODE（外加既有的
 * SCOPE_NO_RVZ / SCOPE_NO_RVLOAD / SCOPE_RVZIP_EN=0）；测试构建 `-Host`
 * **一个都不带** ⇒ 冻结区代码与全部判据原样保留（脚本拒绝把两者混用；v1.15.0 起 host 总数 536）。
 *   SCOPE_NO_AWG   ：不编 `AWG`/`DAC` 命令、DAC 影子/频率律/探测（hw 仍在，命令 404）
 *   SCOPE_NO_BODE  ：不编 `BODE` 命令、频点表/ARM 扫频 + PL 扫频器入口
 *   SCOPE_NO_FEATX ：不编 `FEATX`（它只服务 RVLOAD 载入的内置镜像）
 * ★ SCOPE_NO_FEATX **默认跟随 SCOPE_NO_RVLOAD**：FEATX 的 IROM 信箱协议只有
 *   `RVLOAD` 载入的镜像（featver 0x46540001）实现；v1.10.0 起产品构建的
 *   RVLOAD 已经 404，FEATX 在产品上必然回 501 "needs RVLOAD builtin image"，
 *   留着只是死代码。仍允许单独 `-DSCOPE_NO_FEATX` 做实验（不是 build 脚本的参数，
 *   手搓编译时才用）。测试构建两个宏都没有 ⇒ FEATX 与其判据照旧。 */
#if defined(SCOPE_NO_RVLOAD) && !defined(SCOPE_NO_FEATX)
#define SCOPE_NO_FEATX
#endif

/* ★ SCOPE_NO_AWG **隐含** SCOPE_NO_BODE：BODE 的每个频点都先用 `awg_program()`
 *   把 DDS 配到该频点再去测（fn_bode 的循环第一行），AWG 面裁掉之后 BODE 不可能
 *   独立成立。反过来不成立 —— 只裁 BODE（-NoBode）时 AWG/DAC 命令仍然可用，
 *   测试构建里两条命令各有判据。
 *   `-ProdMin` 本来就同时定义两者；这条映射是为了单独 `-NoAwg` 的手搓构建也
 *   能编过（否则 fn_bode 会引用已被裁掉的 awg_* 函数，直接编译错误）。 */
#if defined(SCOPE_NO_AWG) && !defined(SCOPE_NO_BODE)
#define SCOPE_NO_BODE
#endif

/* idx32 RV_RES_ST 的位（规格 §2） */
#define RV_RES_ST_TAP_READY 0x1U   /* 冻结缓冲里有一整帧等软核压 */
#define RV_RES_ST_RES_DONE  0x2U   /* 软核已发布结果，等 PS 应答 */
#define RV_RES_ST_RES_ERR   0x4U   /* 结果区写越界（正常永不发生） */
#define RV_RES_ST_TAP_DROP  0x8U   /* 有一帧被丢弃（粘滞，idx30 写时清） */
#define RV_RES_ST_PUB_SHIFT 8      /* [15:8]  pub_cnt（软核发布次数，8 位回绕） */
#define RV_RES_ST_SEQ_SHIFT 16     /* [31:16] tap_seq（冻结那帧的 sample_cnt[15:0]） */

/* ---- v3.0（2026-11-30）：XADC 序列器运行时重配（DRP 写通道，RTL 在 board 目录） ----
 * 为什么需要：BD 里的 `xadc_wiz:3.3` 的 CONFIG.SEQUENCER_MODE 是**禁用参数**
 *   （[IP_Flow 19-3374] ... ignored），它永远 single-channel 启动；单通道转换哪一路
 *   由 CONFIG.SINGLE_CHANNEL_SELECTION 的 INIT 值定死（现在 = VAUXP11 ⇒ INIT_40=0x001B）。
 *   要用档案的 {AD11, AD10, AD2} 三通道，只能在运行时用 DRP 写配置寄存器。
 * 寄存器面（docs/寄存器表_v1.md §9，RTL = board/rec_mmio.sv 的 v3.0 段）：
 *   23 CFG_ADDR  RW  [6:0]  DRP 地址（0x41 = Config Reg 1，0x48 = 序列器通道使能）
 *   24 CFG_DATA  RW  [15:0] DRP 写数据
 *   25 CFG_GO    W   bit0=1 触发一次 DRP 写（单拍）
 *                R   bit1=done（粘滞）bit2=busy
 * 号的选择：docs/寄存器表_v1.md §6 的空号里挑 23/24/25（0x5C/0x60/0x64），
 *   不碰 21（RV_RESULT）/55/56/57（软核发布）/60..63（IROM 窗口）。
 * ---------------------------------------------------------------------------------- */
#define IDX_XADC_CFG_ADDR 23   /* 7 位 DRP 地址，有读回 */
#define IDX_XADC_CFG_DATA 24   /* 16 位写数据，有读回 */
#define IDX_XADC_CFG_GO   25   /* W bit0=GO；R bit1=done bit2=busy */

/* DRP 地址与目标值（依据 UG480 + xadc_wiz 的 variables.ttcl:190-219 与 xgui:4140）：
 *   0x41 bit[15:12] = 序列器模式：0=默认 1=单次序列 2=连续序列 3=单通道
 *        v3.0 的位流由 IP 直接生成 `INIT_41=0x21A0`（SEQ=2, 连续序列），
 *        固件再写一遍同一个值 = 把"序列器必须是连续序列"这件事钉死在软件侧
 *        （复位后 INIT 会重载，重载值虽然也是 0x21A0，但不该依赖它）。
 *   0x49 bit[n] = 使能 VAUXn（★ VAUX 的使能在 **0x49**，不是 0x48！）
 *        bit11=VAUX11(AD11) bit10=VAUX10(AD10) bit2=VAUX2(AD2) ⇒ 0x0C04。
 *        依据：xadc_wiz 的 `calculate_output_registers` 把 VAUXPn_VAUXNn 全部累加进
 *        `bitmap_higher`（= INIT_49），而 TEMPERATURE→bit8、VP_VN→bit11 进
 *        `bitmap_lower`（= INIT_48）。IP 生成的 `.INIT_49(16'h0C04)` 与此一致。
 *   0x48 = 片内通道使能（温度/电压/VP_VN），本板**不写**（IP 生成 INIT_48=0x0000，
 *        因为 CHANNEL_ENABLE_VP_VN=false，序列正好 3 路：VAUX2→VAUX10→VAUX11）。 */
#define XADC_DRP_CFG41    0x41U
#define XADC_DRP_CFG48    0x48U
#define XADC_DRP_CFG49    0x49U
#define XADC_CFG41_SEQ3   0x31A0U   /* 单通道（旧位流/复位后自证用） */
#define XADC_CFG41_SEQ2   0x21A0U   /* 连续序列（v3.0 位流的 INIT_41 值） */
#define XADC_CFG49_TRI    0x0C04U   /* AD11 | AD10 | AD2 */
#define XADC_CFG49_AD11   0x0800U   /* VAUX11 单通道（period=104 + CH 0） */
#define XADC_CFG49_AD10   0x0400U   /* VAUX10 单通道（period=104 + CH 1） */
#define XADC_CFG49_AD2    0x0004U   /* VAUX2  单通道（period=104 + CH 2） */
#define XADC_SEQ_MASK     0xF000U   /* 0x41 的 [15:12] = 序列器模式 */

/* v3.4（W4）：DEEP_CTL(idx65) 的位（docs/寄存器表_v1.md §12.2）。
 * 写侧三个动作位都是**一拍脉冲**（写 1 就产生一次动作，不需要先写 0 —— 电平
 * 语义下第二次写 1 没有边沿，表现是"第二次采集永远不 arm"）。
 *   读侧：bit2=done bit1=armed bit0=cfg_err（打的是**同一个** idx65）。 */
#define DEEP_CTL_ARM      0x1U
#define DEEP_CTL_FORCE    0x2U
#define DEEP_CTL_ABORT    0x4U
/* ★ v1.3.2（A1）：bit3 = TRIGOPEN —— **电平寄存器**（不是单拍动作位）：
 *   1 = 把采样器的写闸门 `wr_en = run && (!trig_en || trig_fired)` 里的"等触发"
 *   那一半**旁路掉**，让 FIFO 在触发之前就照常进样本。
 *   为什么需要它（这是 A1 的全部理由）：`trig_en` 这一位同时管两件事 ——
 *   `trigger_unit.enable`（判边沿）和采样器写闸门（挡样本）。于是 `TRG 1` 之后
 *   触发之前**一个样本都不进 FIFO**，而 `deep_mem.wr_en` 接的就是 `fifo_wr`
 *   ⇒ **预触发历史在物理上不存在**，`trig_ptr` 前的 pre 个点全是上一轮的残留。
 *   放开闸门之后"判边沿"照旧（仍由 trig_en 管），"攒历史"和"等触发"第一次能同时成立。
 *   每次写 idx65 都会跟着这一位整字更新，所以 `DEEP_CTL.ABORT`（只带 bit2 的写）
 *   天然把它清 0；只清闸门、不动记录区就写 `IDX_DEEP_CTL = 0`（三个动作位全 0）。
 *   ★ 老位流（core_v12 及以前）没译码这一位 ⇒ 写下去被静默忽略 ⇒ 固件必须先用
 *     `IDX_RTL_CAPS` 的 bit0 探测，否则会回一份"预触发区是垃圾"的记录。 */
#define DEEP_CTL_TRIGOPEN 0x8U
#define DEEP_RD_CFGERR    0x1U
#define DEEP_RD_ARMED     0x2U
#define DEEP_RD_DONE      0x4U
/* ★ v1.3.1（P2-5）：这个 500 只是**底座**，不是等 done 的全部上限。
 *   真正用的上限 = deep_timeout_ms(n) = SCOPE_DEEP_TIMEOUT_MS + 2×(n×1000/fs)
 *   （算式与理由见 scope_v1.c §11.7a2）。为什么必须随 n 缩放：深存储的 done
 *   只在"记录区收满"之后才来，录满整环 131072 点 @116,432 Sa/s 本身就要 1.126 s
 *   ⇒ 写死 500 ms 会让 `PRE 127` 永远 503（2026-12-02 上板 cap_20261202_183230）。 */
#define SCOPE_DEEP_TIMEOUT_MS 500U   /* 等 done 的固定底座（W4 的老常量） */
/* ★ v1.3.2（A1）：触发式深存储（`CAP t`）在 deep_timeout_ms(n) 之上**再加**的
 * "等触发"余量（ms）。两条时间必须分开算，因为它们是两段独立的时间：
 *   ① 等触发：从 arm 到第一个真沿 —— 由**信号源**决定，与 n 无关；
 *   ② 录满记录：从触发到 done —— 由 n 和 fs 决定（= deep_timeout_ms 那一项）。
 * 取 2000 ms：板级判据用的 1 Hz 方波，最坏要等半个周期 500 ms 才来沿；再留 4×。
 * ★ 仍然是**有限**的：没触发就一定退出并回 503（文案写 `no trigger`），
 *   不会变成"无限等"。 */
#define SCOPE_DEEP_TRIGWAIT_MS 2000U

#define SCOPE_DEEP_DEPTH  131072U    /* 记录区深度 2^17（满环时 idx70.depth 回绕成 0） */
#define SCOPE_DEEP_FRAME  SCOPE_NS_MAX  /* 一帧 1024 点（沿用 FMT 1 帧型） */

/* ---- v1.15.0：`REC` / `DEEPWIN` 两个新命令的参数域 -------------------------
 * 这两个命令把 `FMT 4` 的深存储从"一整条 CAP 回读 128 帧（≈23 s）"拆成
 * **武装/冻结**与**按窗回读**两步，GUI 的"记录页"靠它们边采集边看：
 *   REC <n> [t] [w]   武装一次记录（pre = 1024×n + post = 1024），默认立刻返回；
 *   DEEPWIN <s> <len> 从**已冻结**的记录里读一段（≤ 8 帧），窗口可任意平移。
 * 域与深存储本身**同源**（都是 1024 点/帧、记录区 2^17）：
 *   · n = 0..127 ⇒ pre 最多 130048，+post 1024 = 131072 = 整环；
 *     `n=0` 在这里兜底成 **1 帧历史**（pre=1024），与 `PRE 0` 的语义无关；
 *   · DEEPWIN 一次最多 8192 点 = 8 帧；下一段换个 start 继续读 —— 为什么不能
 *     一次读完 131072：@115200 整环要 23 s，而且窗口读的意义就是"只看这一段"。
 * 下限 16 = NS 的最小帧长（协议 §2.5-6），比它更短的窗口开不出一帧。 */
#define SCOPE_REC_PRE_FRAMES  127U       /* pre = 1024×n 的 n 上界（== SCOPE_PRE_MAX） */
#define SCOPE_REC_POST        1024U      /* 触发后固定一帧（与 FMT 4 / PRE 同口径） */
#define SCOPE_DEEPWIN_LEN_MIN 16U        /* == NS 下限 */
#define SCOPE_DEEPWIN_LEN_MAX 8192U      /* 8 帧：一次窗口读的传输上限 */

/* 三个通道的 DRP 结果寄存器地址（VAUXn 地址 = 0x10 + n；与 idx39 的 ch0 同口径） */
#define XADC_CH_AD11      0x1BU    /* VAUX11 = J5-9/10  = A18/A19 */
#define XADC_CH_AD10      0x1AU    /* VAUX10 = J12-1/2 = B16/B17 */
#define XADC_CH_AD2       0x12U    /* VAUX2  = J21-1/2 = C15/B15 */
#define RV_CODE_MAX_WORDS 4096U   /* SPEC_v2 §2.4 的 RVLOAD 上限 */

/* idx62 IROM_CMD 的位（docs/寄存器表_v1.md 表 B + Tier2 追加的 HOLD/CLR） */
#define IROM_CMD_WR      0x1U
#define IROM_CMD_INC     0x2U
#define IROM_CMD_HOLD    0x4U
#define IROM_CMD_CLR     0x8U
/* idx63 IROM_ST 的位 */
#define IROM_ST_BUSY     0x1U
#define IROM_ST_DONE     0x2U
#define IROM_ST_HELD     0x4U
#define IROM_ST_ERR      0x8U

/* RTL 侧魔术：读 idx52 得到它就说明 AXI 通路活着（banner 用它做自检） */
#define SCOPE_RTL_MAGIC   0x53434F50UL
/* "还没读过 MMIO" 的哨兵：banner 现在挪到**任何** mmio_* 之前，所以它拿不到
 * 真正的 magic，只能传这个值并打成 magic=UNREAD（读完后由 banner_post 补一行）。 */
#define SCOPE_MAGIC_UNREAD 0xFFFFFFFFUL

/* -----------------------------------------------------------------------------
 * 2. ADC 控制位的语义（H3 是**硬约束**，写错了会把 ADC 关掉还不报错）
 *      bit0 = en       启动采样轮询
 *      bit1 = clr_ovf  写 1 清溢出（单拍）
 *      bit2 = pop      写 1 弹出 1 个样本（单拍；与 en 同拍写时 en 被忽略）
 *      bit3+ = blk     块门控（| (blk<<3)），v1 固定 0
 *   ★ 绝不能写 0x2：它 = clr_ovf 且 en=0 ⇒ 顺手把 ADC 关了（2026-11-17 上板踩过，
 *     症状是 adc_cnt 停在 1024、level 恒 0、CPU 却在正常跑）。
 *   ★ 任何带 bit2 的写都不会改 en，所以"弹一个"可以放心写 0x4。
 * -------------------------------------------------------------------------- */
#define ADC_CTL_EN        0x1U
#define ADC_CTL_CLR_OVF   0x2U
#define ADC_CTL_POP       0x4U
#define ADC_CTL_BLK_SHIFT 3
#define ADC_CTL_EN_CLR    0x3U   /* 安全的一次性写：en=1 且清溢出（不是 0x2！） */
#define ADC_CTL_BLK(b)    (((u32)(b)) << ADC_CTL_BLK_SHIFT)

#define ADC_ST_FULL       0x1U
#define ADC_ST_OVF        0x2U
#define ADC_ST_LEVEL      0x4U

/* ---- v2.0：ALM_CTL（idx20）/ ALM_ST（idx32）位域 -------------------------
 * ALM_CTL = bit0 en | bit1 clr(单拍) | margin<<8（margin 单位 = 12 位码）。
 * 判据：越界样本 = code > g_lvl + margin 或 code < g_lvl - margin。
 * en=0 ⇒ 完全不检测（alm 保持 0、almn 不涨）；clr=1 ⇒ 单拍清 alm/almn。
 * 缺省 margin = 64 码 ≈ 64/4096 × 1.0 V ≈ 16 mV（XADC 内部通道满量程按 1 V 算），
 * 足够把"噪声带内"的样本判成不越界、把"离开噪声带"的判成越界。 */
#define ALM_CTL_EN        0x1U
#define ALM_CTL_CLR       0x2U
#define ALM_CTL_MARGIN_SHIFT 8
#define ALM_CTL_MARGIN_MAX   0x0FFFU
#define SCOPE_ALM_MARGIN_DEF 64U
#define ALM_ST_ALM        0x1U

/* ---- v2.0：FFT 允许的点数（docs/SPEC_v2_增量.md §2.2）-------------------
 * 128 是与档案对齐的档位（丢失项目自己的软件 FFT 就是 128 点 Hann + Q15），
 * 256/512/1024 是 v2 的扩展；四档都用同一张 1024 点旋转因子表（抽取复用）。 */
#define SCOPE_FFT_MIN     128U   /* 允许集最小档（也是 ns≤128 时的缺省） */
#define SCOPE_FFT_256     256U
#define SCOPE_FFT_MID     512U
#define SCOPE_FFT_MAX     1024U
#define SCOPE_FFT_MAXPTS  SCOPE_FFT_MAX   /* 工作区按最大档开 */

/* =============================================================================
 * 2b. v2.1：AWG_CFG(22) / REC_DDS(51) 的位域与频率律
 * -----------------------------------------------------------------------------
 * 位域**逐字**抄 docs/寄存器表_v1.md 表 B（也是 board/rec_mmio.sv 的译码）：
 *   [1:0] shape 0=正弦 1=三角 2=方波 3=锯齿
 *   [2]   en          1 = DDS 拥有 DAC（**赢过** idx34）
 *   [7:4] div         1..15（写 0 当 1）；**只影响粗调**频率
 *   [15:8] amp        幅度，128 = 单位增益（code = offset + ((raw−128)·amp)>>7）
 *   [23:16] offset    直流偏置（码值），128 = 中点
 *   [31:24] duty      方波占空比 = duty/256（正弦/三角/锯齿不用）
 *
 * ★ 频率律（唯一来源：board/awg_dds.sv 的 `inc = tuning != 0 ? tuning :
 *   2^32/(2·div)`，相位**每个 sample_tick 推进一步**，sample_tick = 每次 XADC
 *   转换 = fclk/312）：
 *     细调（idx51 ≠ 0）：f = inc × fs_conv / 2^32     ← 固件主用这条
 *     粗调（idx51 == 0）：inc = 2^32/(2·div)，f = fs_conv/(2·div)（div 1..15）
 *   fs_conv = fclk/312（**不除 RATE_DIV**：抽点只决定进 FIFO 的样本数，DAC/DDS
 *   仍按每个转换更新；RATE_DIV>1 时帧里"每周期样本数"会 ×rate，判据 #11/#13 要求 R=1）。
 *   ★ 这**不是**"相位每个 sample_tick/div 推进一步"：那种写法配上
 *   inc=2^32/(2·div) 会得到 fs/(2·div²)，与契约的 fout=fs/(2·div) 差一个 div，
 *   也凑不出 #11 的 256 周期。RTL 的实现（本固件按它写）与契约公式一致。
 * ========================================================================== */
#define AWG_SHAPE_SINE    0U
#define AWG_SHAPE_TRI     1U
#define AWG_SHAPE_SQUARE  2U
#define AWG_SHAPE_SAW     3U
#define AWG_CFG_SHAPE(s)  (((u32)(s)) & 0x3U)
#define AWG_CFG_EN        0x4U
#define AWG_CFG_DIV(d)    ((((u32)(d)) & 0x0FU) << 4)
#define AWG_CFG_AMP(a)    ((((u32)(a)) & 0xFFU) << 8)
#define AWG_CFG_OFF(o)    ((((u32)(o)) & 0xFFU) << 16)
#define AWG_CFG_DUTY(d)   ((((u32)(d)) & 0xFFU) << 24)
#define AWG_DIV_MIN       1U
#define AWG_DIV_MAX       15U
#define AWG_AMP_DEF       128U    /* 单位增益 */
#define AWG_OFF_DEF       128U    /* 量程中点 */
#define AWG_DUTY_DEF      128U    /* 方波 50%，其它形状不用 */
#define AWG_SHAPE_DEF     AWG_SHAPE_SINE

/* ---- v2.1：BODE 扫频（docs/SPEC_v2_增量.md §2.3；docs/协议_v1.md §2.5 第 19 条）--
 * 默认 12 点 = 档案 `_t6csv/bode.csv` 的 12 个频点（100 Hz … 19,953 Hz，等比）。
 * ★ 每个频点两套口径（**故意不同，别混**；2026-11-29 晚按真板结果改过）：
 *   `a=`   = 测量帧的**时域峰峰值**（12 位码，`max−min`，与 `MEAS` 的 vpp 同口径）。
 *            测量帧长度 = `max(NS,128)`（默认 1024）：100 Hz 覆盖 0.88 个周期，
 *            1.1 kHz 以上 ≥1 个周期 ⇒ 峰峰值 = 该频点的真实摆幅，与 FFT bin 对齐无关。
 *            （用 128 点时 100 Hz 只有 0.11 个周期，峰峰值最坏只剩 ~34%，会假 FAIL。）
 *   `re=`/`im=` = 同一帧**前 128 点**的 128 点 Hann + Q15 FFT 的实部/虚部（未归一化）。
 *            低频点必然落在 DC/低 bin（100/162/262/424 Hz → bin 0，686/1110 → bin 1），
 *            被频谱泄漏主导 —— 这是 128 点分辨率的上限，**不是 bug**，别拿它算 #15。
 * 两者都不是新数学：vpp 就是一遍 min/max，FFT 复用 `fft_prepare()+fft_run()`。 */
#define SCOPE_BODE_PTS_DEF      12U
#define SCOPE_BODE_PTS_MIN      4U
/* ★ J2 三阶段：16 → **32**（v1.1.1-dev）→ **128**（v1.2.0-dev 阶段 B）→ **256**（阶段 C）。
 * 纯固件、零位流：点数只是 `fn_bode()` 里的**软件数组**（f/vpp/re/im）+ 一张 Q16 档位表，
 *   不是 RTL 的深度；每点仍然是"改一个频率 → 取两帧"，位流里一个寄存器都不用碰。
 * 为什么 256 现在可以：回包仍是**三行文本**，格式不动的前提下一行要装得下所有数。
 *   256 点最长的 re/im 行按格式化上限 = **6157 B**（算式见下面 LINE_MAX），把缓冲放大到
 *   6176 并挪进 .bss 即可；再往上（512 点）就是 ~12.3 KB/行，那才需要分帧/改二进制。
 * 为什么 256 点必须逐点喂狗：板级实测 **36.8 ms/点**（2026-12-02，cnt 差分；256 点
 *   共 9.43 s）⇒ 256 点 ≈ **9.4 s**，**远超** A9 私有看门狗的 2 s 超时（SCOPE_WDT_LOAD）；
 *   所以 `fn_bode()` 的循环体里每点 wdt_feed() ——
 *   那不是"把狗关掉"：真卡在 wait_ms/frame_grab 里就执行不到那一行，照样 2 s 复位。 */
#define SCOPE_BODE_PTS_MAX      256U
/* BODE 回包**单行**缓冲（★不是帧！帧还是 ≤SCOPE_NS_MAX 点）。
 * 256 点的两行长行，按**格式化上限**算（不是实测值）：
 *   第 1 行 "# BODE n="(10) + npts(≤3) + " f="(3) + 256×(≤5 位 + ',')=1535
 *          + " a="(3) + 256×(≤4 位 + ',')=1279                        ⇒ 2834 B（含 NUL）
 *   第 2 行 "# BODE re="(10) + 256×(≤11 位 + ',')=3071 + " im="(4) + 3071 ⇒ 6157 B（含 NUL）
 * 为什么按 11 位算：fmt_snum()→fmt_num() 对 s32 最多吐 10 位数字，加负号 = 11；
 *   实际 |re|,|im| ≤ 2^19 只要 6 位、上板 128 点实测那行 1299 B —— 这里按**最坏值**开，
 *   免得以后换 FFT 刻度时溢出。6176 = 6157 向上取到 32 的倍数。
 * ★★ 这个缓冲是 **static**（见 fn_bode 的注释）：留在栈上 ⇒ 6 KB 主栈必然爆掉。
 * ★ 800（32 点）/3104（128 点）都只是当时点数的值；256 点下会写穿，别改回去。
 *   （"每数 6 B"这种按**实测**算的办法已经付过一次账：每行有**两个**列表，
 *    且 s32 的格式化上限是 11 个字符。这里只按格式化上限算。） */
#define SCOPE_BODE_LINE_MAX     6176U
#define SCOPE_BODE_N            128U   /* re/im 的 FFT 点数（档案档位）；也是 vpp 窗口下限 */
#define SCOPE_BODE_AMP          AWG_AMP_DEF   /* 固定幅度：单位增益 */
#define SCOPE_BODE_OFF          AWG_OFF_DEF   /* 固定偏置：中点 */
#define SCOPE_BODE_SETTLE_PRD   5U     /* settle ≥5 个周期 */
#define SCOPE_BODE_SETTLE_MINMS 10U    /* 另见 scope_v1.c §10c 的 FIFO 深度论证 */
/* BODE **单点**硬超时（安全网；2026-12-02 上板的教训：一条命令不能把命令通道焊死）。
 * 判据：该点从 settle 开始到 FFT/喂狗走完的 `g_ms` 增量 > 本上限 ⇒ 503 bode_timeout。
 * 上限 = 本宏 + 4 个**名义帧时长**（`nv*1000/fs`，见 fn_bode 里的算式）：
 *   · 默认配置：实测 36.8 ms/点 ⇒ 上限 ≈535 ms（约 14× 余量）；
 *   · 为什么不用固定 500 ms：RATE 大时一帧就 >250 ms（RATE 32 ⇒ 1024 点 ≈283 ms），
 *     固定值会把**合法**的慢配置打成 503；随 RATE 增长的那一项是有界的，不会无限。 */
#define SCOPE_BODE_PT_TIMEOUT_MS 500U
#define SCOPE_BODE_F_LO         100U
#define SCOPE_BODE_F_HI         19953U
#define SCOPE_BODE_ARCH_PTS     12U    /* 档案频点个数 */

/* 触发控制位（idx44） */
#define TRIG_EN           0x1U
#define TRIG_CLR          0x2U
/* 触发状态读回（idx45，只读）。bit0 fired 是**粘滞位**：一次触发后一直高，
 * 直到 TRIG_CTL.clear / GCTL.RESET / RUN 下降沿。v1.3.2（A1）用它区分
 * "等到超时是因为信号没来沿"（fired=0）还是"沿来了但没录满"（fired=1）。 */
#define TRIG_ST_FIRED     0x1U
#define TRIG_ST_ABOVE     0x2U
#define TRIG_MODE_RISING  0U
#define TRIG_MODE_FALLING 1U
#define TRIG_MODE_ANY     2U
#define TRIG_MODE_LEVEL   3U

/* 全局控制位（idx0，B 段） */
#define GCTL_RUN          0x1U
#define GCTL_STOP         0x2U
#define GCTL_RESET        0x4U
#define GCTL_ARM          0x8U

/* XADC 结果是**左对齐 16 位**，12 位码在 [15:4]（rec_capture.h 踩过的坑）。
 * ★ 这两个宏描述的是 **XADC 寄存器里**的摆放，**不是**"PC 侧拿到 payload 还要
 *   `>>4`"：`fifo_drain()`（`scope_v1.c`）读 `idx35` 时已经做过
 *   `(raw >> SCOPE_ADC_SHIFT) & SCOPE_ADC_MASK`，所以 UART 上那一帧里的 16 位字
 *   **就是右对齐的 12 位码**（上板实测 2542…2573，低 4 位一直在变；
 *   如果照着"左对齐"再右移 4 位会得到 158…160 的一条平线）。
 *   上位机/工具（`tools/plot_capture.py`）就是按"已经是码"来画的，别二次移位。 */
#define SCOPE_ADC_SHIFT   4
#define SCOPE_ADC_MASK    0x0FFFU

/* -----------------------------------------------------------------------------
 * 3. 采样率：fs = fclk / 312 / rate，312 = 4 分频 × 3 通道 × 26 周期（H1）
 *    ★ 2026-11-29 修正：fclk **不再是常量**。上板实测（JTAG 档，FCLK0 = 0x0100_0121，
 *      DIVISOR0=33、SRCSEL=IO PLL）是 **36,324,338 Hz**（= fs 116,424 × 312），
 *      对应 fs = 116,424 Sa/s；以前写死的 36,111,110（丢失项目的名义值）与之差
 *      0.59%，拿它当判据会让 `fsbad` 误报一次。
 *      ★ 别把这个数写成 36,363,636：那是 BD 向 Vivado **申请**的纸面值
 *        （`PCW_FPGA0_PERIPHERAL_FREQMHZ=36.363636`），不是量出来的。
 *      现在 STAT 的 `fclk=` 来自窗口实测（idx42 自由运行拍数 / 窗口时长），
 *      下面这几个宏只在"实测不可用"（老位流没有 idx42）时兜底。
 * -------------------------------------------------------------------------- */
#define SCOPE_FCLK_HZ     36111110UL             /* 兜底常量（老位流/文档参考值） */
#define SCOPE_FCLK_NOM    SCOPE_FCLK_HZ
#define SCOPE_FS_DEN      312UL                  /* 4 × 3 × 26，见 H1 */
#define SCOPE_FS_HW       (SCOPE_FCLK_HZ / SCOPE_FS_DEN)   /* 理论值：只作文档/参考，STAT 的 fshw= 用实测（§3b） */
#define SCOPE_FS_OF(rate) (SCOPE_FCLK_HZ / (SCOPE_FS_DEN * (u32)(rate)))

/* -----------------------------------------------------------------------------
 * 3b. 实测采样率（`STAT` 的 `fshw=` 只能来自实测，不许再用 SCOPE_FS_HW）
 *   为什么必须实测：SCOPE_FS_HW 就是 fclk/312 的常量，拿它去"验证" fclk/312 是
 *   循环论证 —— 无论 PL 是不是真按这个速率产生样本，它都是这个数。
 *   实测方法：同一个窗口里读两次 idx40(ADC_CNT) 和 idx42(PL_CYCCNT)，用窗口内
 *   的差值算速率与时钟；delta 用 u64 中间量防溢出。
 *     · 窗口 ≥500 ms（1 kHz tick 量化；200 ms 时上电死区会吃掉 10%，见 §5b ⑥）
 *     · 最多每 600 ms 重算一次（STAT 只读缓存，绝不阻塞 500 ms）
 *     · fclk = Δidx42/Δt；每样本拍数 = Δidx42/Δidx40（×100，31200 = 312.00）
 *     · 有 idx42 ⇒ 比每样本拍数与 312（比值判据，窗口/时基误差一起抵消）；
 *       老位流没有 idx42 ⇒ 退回与理论值 fclk/(312*rate) 比绝对值
 *     · 任一判据偏差 >2% ⇒ STAT 追加 `fsbad=1`
 * ★ idx40 的语义（board/xadc_sampler.sv，2026-11-29 起）：sample_cnt 在**每次
 *   转换**上 +1，与 FIFO 满、RATE_DIV、RUN 都无关（只有"写进 FIFO"才带 !full 闸门）。
 *   所以测量窗口**只读 idx40 差分**，不需要（也不许）抽干 FIFO —— 抽干只会让紧接着
 *   的 CAP 取不到完整一帧。旧 RTL 是"每写一次 FIFO +1"、FIFO 满就停（上板症状
 *   "adc_cnt 停在 1024"），那条老办法已随 RTL 一起作废；细节见 scope_v1.c §5b。
 * -------------------------------------------------------------------------- */
#define SCOPE_FS_WIN_MS     500U    /* 测量窗口 ≥ 500 ms（200 ms 时上电死区会吃掉 10%，见 §5b ⑥） */
#define SCOPE_FS_PERIOD_MS  600U    /* 重算节流：最多 600 ms 一次 */
#define SCOPE_FS_TOL_PCT    2U      /* 实测 vs 理论允许偏差（%） */
#define SCOPE_CNT_INVALID   0xFFFFFFFFUL  /* AXI 没配好时 idx40 恒定读回的哨兵值 */

/* -----------------------------------------------------------------------------
 * 4. OCM 布局（链接区 0x0..0x2E000，见 sw/ps/link_ps_v1.ld；H7）
 *      0x0000_0000  .text/.rodata/.data/.bss
 *      ↓            .stack 6 KB → _stack_top
 *      ↓            .irq_stack 2 KB → _irq_stack_top
 *      ↓            [_irq_stack_top, 0x1FFF0)  SD 缓冲/预留（NOLOAD，不算段）
 *      0x0001_F000  开机脚本窗口 3,008 B（**不在任何段里**，见 §4b）
 *      0x0001_FFF0  开机标志 8 B（**不被任何段覆盖**，H8）
 *      0x0002_0000  历史 SD DMA 缓冲起点（v1 不再用 DMA，只留号）
 *      0x0002_E000  链接区结束（再往上不是我们的）
 * -------------------------------------------------------------------------- */
#define SCOPE_OCM_LINK_BASE  0x00000000UL
#define SCOPE_OCM_LINK_LEN   0x0002E000UL
#define SCOPE_BOOTREC_ADDR   0x0001FFF0UL   /* 8 B：[0]=magic|flags [4]=payload */
#define SCOPE_BOOTREC_MAGIC  0x53434F00UL   /* "SCO" + flags 在低 8 位 */
#define SCOPE_BOOTREC_MASK   0xFFFFFF00UL
#define SCOPE_BR_WARM        0x01U          /* bit0：上次运行留下的（热重入） */
#define SCOPE_BR_FAULT       0x02U          /* bit1：上次死在异常里 */
#define SCOPE_BR_WDT         0x04U          /* bit2：上次是看门狗复位 */
#define SCOPE_SD_BUF_LEGACY  0x00020000UL   /* 11-22 版 SD 缓冲起点，v1 仅记录 */
#define SCOPE_SD_BUF_MAX     0x00004000UL   /* 16 KB：link_ps_v1.ld 会 ASSERT 够大 */
#define SCOPE_SD_BUF_CEIL    0x0001FFF0UL   /* SD 缓冲上界 = 开机标志之前 */

/* -----------------------------------------------------------------------------
 * 4b. 开机脚本通道（2026-11-29 新增）—— 解决"JTAG halt 不了运行中的 A9"
 *     背景：g_jtag_line/len/req 在 .bss，启动代码会清零，所以"con 之前预置命令"
 *     必被清掉；而固件跑起来以后 `dow`/`mwr` 又被 Cannot halt processor core
 *     拒掉 ⇒ 邮箱根本写不进去，一次上电只能跑零条命令。
 *
 *     解法：`dow` 之后、`con` 之前（核还停在复位，`mwr -force` 写得动）由 xsdb
 *     往 OCM 的**固定地址**预置一个脚本；固件 main() 在 banner 之后、进轮询循环
 *     之前消费一次。布局：
 *
 *       0x0001_F000  u32   magic = SCOPE_SCRIPT_MAGIC（"SCRP"）
 *       0x0001_F004  u32   len   = 正文字节数（1..SCOPE_SCRIPT_MAX_LEN）
 *       0x0001_F008  ...   正文：NUL 分隔的命令文本，**最后一条也以 NUL 结尾**
 *
 *     ★ 这块地址**不属于任何链接段**（link_ps_v1.ld 里 .bss/.stack/.irq_stack
 *       都止于 0x6000 左右，再往上是 v1 不用的 .sd_buf 预留跨度）：
 *       .bss 清零和 start_ps_sd.S 都碰不到它。
 *       上界 0x1F000+8+3000 = 0x1FBC0，离开机标志 0x1FFF0 还有 0x430。
 *     ★ 生成二进制 / xsdb Tcl：tools/mb_script.py（--build / --tcl / --selftest）。
 * -------------------------------------------------------------------------- */
#define SCOPE_SCRIPT_ADDR      0x0001F000UL    /* magic 字（提交点） */
#define SCOPE_SCRIPT_MAGIC     0x50524353UL    /* 内存里的字节 = "SCRP" */
#define SCOPE_SCRIPT_LEN_ADDR  (SCOPE_SCRIPT_ADDR + 0x4UL)   /* u32 正文字节数 */
#define SCOPE_SCRIPT_BODY_ADDR (SCOPE_SCRIPT_ADDR + 0x8UL)   /* NUL 分隔正文 */
#define SCOPE_SCRIPT_MAX_LEN   3000U           /* 正文上限（字节） */
#define SCOPE_SCRIPT_MAX_CMDS  64U             /* 一次最多执行几条 */

/* -----------------------------------------------------------------------------
 * 5. 规模上限 / 命令语法（放在协议常量之前：SCOPE_PKT_MAX 要用 SCOPE_NS_MAX）
 * -------------------------------------------------------------------------- */
#define SCOPE_NS_MIN      16U
#define SCOPE_NS_MAX      1024U
/* ★ v3.4（W3）：g_samp 的**容量**（不是帧长上限！）。
 * 为什么是 2×：`FFT` 的 fp= 用双帧相位差法，要求 y1[t]=x[t0+t]、y2[t]=x[t0+n+t]
 * 两帧**严格相邻**。2026-12-01 之前 fn_fft 连调两次 frame_grab(n)，两次之间的
 * rvz 校验（~1.6 ms ≈ 186 个样本 @115.7 kSa/s）把两帧推开了，真板 AWG 1 kHz
 * 实测 fp=1053（偏 5.3%）。现在改成**一次 frame_grab(2n)**、把 g_samp 的前 n 个
 * 当第一帧、后 n 个当第二帧 —— 唯一的连续取数入口 FIFO 是"边到边弹"，2048 个
 * 样本在时间上真的相邻。
 * ★ 帧长上限仍是 SCOPE_NS_MAX（NS 命令域 16..1024、包头 ns 字段、SCOPE_PKT_MAX
 *   全部按它算）；只有这一块缓冲变大。 */
#define SCOPE_SAMP_MAX    (SCOPE_NS_MAX * 2U)   /* 2048 */
#define SCOPE_ENV_PAIRS   128U      /* 预览包络的**对数**（= ns/2；见 §6 的取舍） */
#define SCOPE_ENV_VALS    (SCOPE_ENV_PAIRS * 2U)  /* 帧头 ns 字段 = 256 个 u16 */
/* ★ v1.16.0 P2b：软核预览包络的 NS 下限。`env_build()` 在 n≥128 时是 step=n/128 分桶、
 * 只覆盖前 128*step 点；n<128 时退化成"复制"（p%n）⇒ 软核不接（NS<128 走 ARM 参考）。
 * 上界是 SCOPE_NS_MAX；step = g_ns/128 ∈ 1..8（== RV_ENV_STEP_MAX）。*/
#define SCOPE_ENV_NS_MIN  128U
/* ---- v3.11（J1）：FMT 6 的桶数与帧数（**契约数字**，不是实现细节）-------------
 *   BUCKETS 1024  软核算的桶数（固定；G = n/1024 = 每桶点数）
 *   FRAMES  2     回包的帧数（每帧 ns=1024 ⇒ payload 2048 B ⇒ 整包 2061 = PKT_MAX）
 *   PAIRS   512   每帧的 MIN/MAX 对数（= 1024 个 u16）
 * 为什么必须 2 帧：协议 §3.5 的 ENV 帧长恒为 `ns*2`、且 `ns <= 1024`（包头 ns
 *   是 16 位但固件的帧长上限就是 SCOPE_NS_MAX）⇒ 一帧最多 1024 个 u16 = 512 对，
 *   1024 个桶只能分两帧（2×2061 B ≈ 358 ms @115200，比一帧 FMT 1 还慢一倍 ——
 *   这是"全深度"的价格，不是实现选择）。
 * ★ g_env 按"预览 256 u16"与"FMT6 每帧 1024 u16"的**较大者**开（2 KB），
 *   两个用途共用一块缓冲：env_build 只填前 256 个，denv 填满 1024 个。 */
#define SCOPE_DENV_BUCKETS 1024U
#define SCOPE_DENV_FRAMES  2U
#define SCOPE_DENV_PAIRS   (SCOPE_DENV_BUCKETS / SCOPE_DENV_FRAMES)   /* 512 */
#define SCOPE_DENV_VALS    (SCOPE_DENV_PAIRS * 2U)                    /* 1024 */
#define SCOPE_ENV_BUF      ((SCOPE_ENV_VALS > SCOPE_DENV_VALS)         \
                            ? SCOPE_ENV_VALS : SCOPE_DENV_VALS)
/* 等软核发布结果的上限：131072 点 ≈ 103 ms（9.5 条/点、CPI≈3），取 4000 ms ⇒
 * 39 倍余量。**超时只说明"软核没启动/没认这个请求"**，不是"扫描慢"。 */
#define SCOPE_DENV_TIMEOUT_MS 4000U
#define SCOPE_RATE_MIN    1U
#define SCOPE_RATE_MAX    256U
#define SCOPE_LVL_MAX     4095U
#define SCOPE_CH_MAX      2U
/* ★ v1.3.0（P2-5）：`PRE n` 的上界 8 → **127**。
 * 为什么是 127：深存储的 pre/post 都是 **17 位**（board/rec_mmio.sv:477，上限
 *   131072），而固件里 pre = 1024×n、post = 1024（一帧）⇒ n = 127 时
 *   pre = 127×1024 = 130048，n_total = 130048 + 1024 = **131072 = 正好一圈整环**
 *   （idx70.depth 的 17 位字段回绕成 0 = 满环，见 deep_env_capture 的 n 反推）。
 *   再大（PRE 128 ⇒ 132096）就会被 RTL 钳 post 并置 cfg_err（board/deep_mem.sv:39-43），
 *   所以命令层直接把它挡在 400，别让用户拿到一份"被悄悄截短"的记录。
 * ★ `PRE 0` 的语义一个字没变：0 = 等一次触发再取一帧（不是 CAP）。 */
#define SCOPE_PRE_MAX     127U
#define SCOPE_LINE_MAX    64U       /* 一条命令 ≤64 字节，含 '\n'（SPEC §3） */
#define SCOPE_ARG_MAX     6         /* 一条命令最多几个参数 */
#define SCOPE_FIFO_GUARD  200000UL  /* 等"FIFO 有数据"的上限，超时=取完了 */
/* v2.4：取测量帧前排空"陈旧样本"的循环上限 = 2 × FIFO 深度
 * （board/xadc_sampler.sv 的 FIFO_AW=10 ⇒ 1024）。正常最多弹 1024 次，2 倍留
 * 余量；坏位流/假模型让 ADC_ST.level 恒 1 时也有界退出 —— 排空不是死循环，
 * 剩下的交给 fifo_drain 按原逻辑收工。 */
#define SCOPE_STALE_GUARD 2048U
#define SCOPE_HINT_MS     5000U     /* 邮箱空时的提示间隔 */
#define SCOPE_HINT_FIRST  2000U     /* 开机后第一次提示 */
#define SCOPE_LOOPS_PER_MS 60UL     /* 时基兜底：667 MHz 下约 1 ms 的循环数 */

/* -----------------------------------------------------------------------------
 * 6. 串口协议 v1 常量（SPEC §4）
 *   三档同一物理链路。CSV 档是给人看/给 Serial Studio 的；二进制档是全速。
 *
 *   二进制包：
 *     A5 5A | ver(1)=0x01 | seq(4 LE) | ns(2 LE) | ch(1) | flags(1) |
 *     payload | crc16(2, LE)
 *     crc16 = CCITT-FALSE，init 0xFFFF，poly 0x1021，覆盖 ver..payload 末尾
 *
 *   payload 的长度由 flags 的**帧型位**唯一决定（v3.3 起有三档，v3.5 起四档）：
 *     bit0=0 且 bit3=0 且 bit4=0：payload = ns*2 字节（ns 个 LE16；FMT 1）
 *     bit0=1（包络）             ：payload = ns*2 字节（ns 个 LE16，交错 MIN/MAX）
 *     bit3=1（PACK12，FMT 2/5）  ：payload = ceil(12*ns/8) 字节，12 bit LSB-first
 *     bit4=1（RVZ，FMT 3）       ：payload = 4*len 字节（RVZ-v1 流，长度自带）
 *     bit5=1（ETS，只配 FMT 5）  ：**不是**长度位，是"来源位"—— 它必须与 bit3 同时
 *                                  出现（payload 仍是 12 bit 打包），单独出现就是坏帧。
 *
 *   ★★ ENV（包络）帧到底发多少：SPEC §4 有**两个数字互相矛盾** ★★
 *     "256 对 MIN/MAX（512 字节）"：12 位采样下 256 对 = 512 个 u16 = 1024 字节。
 *     而 §4 又规定 payload = ns*2 字节、PC 侧 tools/protocol.py 按"payload 恒为
 *     ns 个 LE16、包络时对数 = ns/2"解析（它对两种都收）。
 *     本固件选 **ns=256 → 128 对 → payload 512 字节**，理由：
 *       · 512+13 字节 @115200 ≈ 45 ms ⇒ 22 fps，正好是 SPEC 的预览档目标
 *         （若发 1024 字节就只有 11 fps，预览会明显卡）；
 *       · 一屏约 800 列，128 对已经比列还少，再翻倍也看不出差别。
 *     要改成 256 对（1024 B）只需把 SCOPE_ENV_PAIRS 改 256 —— 一个常量。
 *     包络取的是**每桶的 MIN/MAX，交错排列**，值域仍 0..4095（全 12 位）。
 * -------------------------------------------------------------------------- */
#define SCOPE_SYNC0       0xA5U
#define SCOPE_SYNC1       0x5AU
#define SCOPE_PROTO_VER   0x01U
#define SCOPE_PKT_OVERHEAD 13U      /* 2+1+4+2+1+1 头 + 2 CRC */
#define SCOPE_PKT_MAX     (SCOPE_PKT_OVERHEAD + (SCOPE_NS_MAX * 2U))

#define SCOPE_FLAG_ENV    0x01U     /* bit0 包络（MIN-MAX 交错） */
#define SCOPE_FLAG_TRIG   0x02U     /* bit1 触发帧 */
#define SCOPE_FLAG_OVF    0x04U     /* bit2 溢出过 */
/* ★ v3.3（W1 链路）：bit3/bit4 是**帧型位**，原来文档写"3..7 保留必须写 0"，
 *   现在这两位有了定义（`docs/协议_v1.md` §3.5/§3.6）。两位互斥，且都**只改变
 *   payload 的编码方式**，不改变 ns/ch/CRC 的任何语义：
 *     bit3 PACK12 = payload 是 12 bit 打包（FMT 2，1.5 B/样本，无压缩）
 *     bit4 RVZ    = payload 是 W7 的 RVZ-v1 压缩流（FMT 3，4*len 字节）
 *   两者都不与 bit0(ENV) 同时出现：包络帧永远走 LE16 那条老路（FMT 1 语义）。 */
#define SCOPE_FLAG_PACK12 0x08U     /* bit3 12 bit 打包（FMT 2 / FMT 5 的 payload） */
#define SCOPE_FLAG_RVZ    0x10U     /* bit4 RVZ-v1 压缩流（FMT 3） */
/* ★ v3.5（W5A）：bit5 = ETS **来源位**（不是新的 payload 编码）。
 * 为什么不能只置 bit5：§3.5 的长度规则是"bit3 ⇒ ceil(12*ns/8)"，只置 bit5 会让
 *   解码器按 bit0=0/bit3=0 算出 ns*2 = 2048 B，而实际只有 1536 B ⇒ 整帧被当成
 *   坏帧丢掉（或者更糟：把 CRC 位置算错）。所以 FMT 5 的帧**同时**置 bit3 与 bit5：
 *     bit3 决定长度与解码方式（12 bit LSB-first，与 FMT 2 逐字节同一套），
 *     bit5 只回答"这 1024 个值是不是相位扫描重建出来的等效时间视图"。
 *   好处：老的 PC 解码器（tools/protocol.py 的 decode_frame，只认 bit0/3/4）
 *   拿到 bit5 会忽略它、按 PACK12 正常解出 1024 个值 —— 一个字节都不用改。
 * 互斥：bit5 不许与 bit0（ENV）、bit4（RVZ）同时出现；bit5=1 而 bit3=0 是坏帧。 */
#define SCOPE_FLAG_SPEC   0x80U     /* Standalone spectrum referencing a measured frame */
#define SCOPE_FLAG_MEAS   0x40U     /* ENV 2: board measurements after the envelope */
#define SCOPE_FLAG_ETS    0x20U     /* bit5 ETS 重建视图（FMT 5，只与 bit3 同现） */

/* FMT 的合法档位：0=CSV，1=二进制 LE16（老档），2=二进制 12 bit 打包，3=RVZ 压缩，
 * 4=深存储记录（v3.4 / W4：只对 `CAP` 有意义 —— 它把 idx65..70 的 131072 点环形
 * 记录按 1024 点一帧连续发出来，帧体仍是 FMT 1 的二进制 LE16），
 * 5=ETS 放大视图（v3.5 / W5A：只对 `CAP` 有意义 —— 256 个相位步各取一帧、
 * 交错重建 1024 点 × 4 个采样间隔，见 docs/协议_v1.md §3.8），
 * 6=全深度包络（v3.11 / J1：只对 `CAP` 有意义 —— 软核把**整段**深存储记录扫成
 * 1024 个桶的 min/max，回包 = **2 帧 ENV**（每帧 512 对）+ 一行收尾，
 * 见 docs/协议_v1.md §3.10；PC 侧 tools/protocol.py 一行都不用改）。
 * ⇒ 参数域 0..6；7 及以后回 400（TDC 直方图要用 7，见 docs/决策_ETS_TDC方案.md）。 */
#define SCOPE_FMT_MAX     6U
#define SCOPE_FMT_DEEP    4U
#define SCOPE_FMT_ETS     5U
#define SCOPE_FMT_DEEPENV 6U

/* ---- W5A：ETS 放大视图的规模（全部是"契约数字"，不是实现细节）---------------
 *   SCOPE_ETS_PHASES  相位步数（每步 1/256 个**采样间隔**）
 *   SCOPE_ETS_SPAN    视图覆盖的**采样间隔数**（= 4）
 *   SCOPE_ETS_BINS    输出点数 = PHASES × SPAN = 1024
 *   为什么 SPAN 是 4：fs = 116,425 Sa/s、AWG 最高档 29,106 Hz ⇒ **4.0 样本/周期**
 *   ⇒ 一个周期正好 = 4 个采样间隔 ⇒ 1024 bin 的视图里能看到一整个周期，
 *   分辨率 = 1/256 采样间隔（等效 29.8 MSa/s）。
 *   GRAB = 每一帧真正要取的原始点数（一个采样间隔的 256 个相位 bin 只用其中
 *   前 SPAN 个样本 ⇒ 取 SPAN 个就够；但 frame_grab 的语义/短帧判据按一帧走，
 *   取 SCOPE_ETS_GRAB=1024 与其它命令一致，且不依赖 NS 的当前值）。 */
#define SCOPE_ETS_PHASES  256U
#define SCOPE_ETS_SPAN    4U
#define SCOPE_ETS_BINS    (SCOPE_ETS_PHASES * SCOPE_ETS_SPAN)   /* 1024 */
/* ★ v3.8：**这个常量不再是步长**，只是"没有 AWG 时"的回落值 / 老位流探针值。
 *   真正的步长 = inc/256，由 `ets_step_for_awg()` 在运行时算（scope_v1.c §2b）：
 *   偏置 d 让波形沿时间轴提前 d/inc 个**采样间隔**，要 1/256 个采样间隔 ⇒
 *   step = inc/256（= 2^24/spp）。写死 2^24 只在 spp=256 时对，本板 spp=2..116。 */
#define SCOPE_ETS_STEP    0x01000000UL        /* 回落值：无 AWG 时用（= 1/256 周期@spp=256） */
#define SCOPE_ETS_GRAB    SCOPE_NS_MAX        /* 每步取一帧 = 1024 点 */
/* 整条扫描的时间预算：256 × (8.8 ms 采集 + 开销) ≈ 2.3 s；给 8 s 上限只是为了
 * "坏位流不挂死"（每个相位步喂一次狗，正常路径远不会碰到这个上限）。 */
#define SCOPE_ETS_TIMEOUT_MS 8000U

/* CRC16/CCITT-FALSE 参数（不要改成反射版，PC 侧按这个校） */
#define SCOPE_CRC_INIT    0xFFFFU
#define SCOPE_CRC_POLY    0x1021U

/* -----------------------------------------------------------------------------
 * 7. 版本三件套（编译期宏；build_v1.sh 可用 -D 覆盖）
 *    VER 必须把这三个**配对**打出来，别只打 fw —— 11-22 出过"程序/位流/xdc
 *    不是同一批"的糊涂账（症状是寄存器行为对不上文档）。
 * -------------------------------------------------------------------------- */
/* v1.0.0：三个版本串都改成 **#ifndef 可覆盖**（build_fw.ps1 用 -DSCOPE_FW_VER=… 注入
 * 交付版本；缺省值就是本次交付的 1.0.0 / core_w5ai / v1）。 */
#ifndef SCOPE_FW_VER
#define SCOPE_FW_VER "1.0.0"
#endif
#ifndef SCOPE_BIT_TAG
#define SCOPE_BIT_TAG "core_w5ai"
#endif
#ifndef SCOPE_XDC_VER
#define SCOPE_XDC_VER "v1"
#endif

/* -----------------------------------------------------------------------------
 * 8. 错误码（# ERR <code> <msg>）
 *    4xx = 命令本身有问题，5xx = 硬件/状态不配合。PC 侧按码分流即可。
 * -------------------------------------------------------------------------- */
#define ERR_BAD_ARG     400     /* 参数越界/不是数字 */
#define ERR_ARITY       405     /* 参数个数不对 */
#define ERR_NO_CMD      404     /* 没有这条命令 */
#define ERR_STATE       409     /* 当前状态不允许（例如未实现/忙） */
#define ERR_HW          500     /* 寄存器/总线异常 */
#define ERR_NOT_IMPL    501     /* v1 明确不做 */
#define ERR_TIMEOUT     503     /* 等 FIFO/等触发超时 */

/* -----------------------------------------------------------------------------
 * 9. PS 侧寄存器（UART1 / SLCR / 私有定时器 / 私有看门狗）
 *    都是 UG585 里的固定地址，与 board/rec_mmio.sv 无关。
 * -------------------------------------------------------------------------- */
/* UART1（Cadence UART），MIO48=TX / MIO49=RX */
#define SCOPE_UART1_BASE   0xE0001000UL

/* -----------------------------------------------------------------------------
 * 9a. ★ v3.1（2026-11-30）：第二条串口 = PS **UART0** 走 **EMIO** → PL 的 A16/A17
 * -----------------------------------------------------------------------------
 * 为什么是 UART0/EMIO：UART1 的 **RX 在真板上收不到任何字节**（固件已开 RXEN、
 * 主循环真的在读 FIFO，STAT 报 urx=0 urxe=0 urxr=0，发 474 B 也没有变化 ⇒
 * RX net 没接到 FTDI 的 TX）。而 UART1 的 **TX 是唯一的控制台**（COM13），
 * 一个字节都不许动。UART0 从 EMIO 引到 J8 的 PL_RS232（板上 CP2103 USB-TTL
 * 桥）⇒ 还是同一颗 PS 硬件 UART，不需要新 MMIO 桥，也不需要位软 UART。
 *
 *   基地址：UART0 = 0xE000_0000、UART1 = 0xE000_1000。
 *     两处独立来源：Vitis 头 `embeddedsw\...\testDefines.h:91-92`
 *     （IOU_APB_LOW_BASE_UART0/1）+ UG585 §19 的 PS 外设地址表。
 *   EMIO 只决定"信号从哪只脚出来"（Vivado 里 PS7 的
 *   CONFIG.PCW_UART0_UART0_IO=EMIO），**寄存器面完全一样**：
 *   CR/MR/ISR/SR/FIFO/BAUDGEN/BAUDDIV 的偏移在两个实例上逐位相同。
 *
 * ★★ 上板前必须知道的四件事（每条都有本机证据，不是猜的）★★
 *   1) **APER 时钟门**（SLCR 0xF800012C）：
 *        bit20 = UART0_CPU_1XCLKACT，bit21 = UART1_CPU_1XCLKACT
 *      依据：Vivado 自己生成的 ps7_init.c 的逐字段注释
 *        D:\vivado\2025.2\data\embeddedsw\sample_sdt\zc702\sdt\ps7_init.c:425-430
 *        （`UART0_CPU_1XCLKACT ==> 0XF800012C[20:20]`、`UART1 ==> [21:21]`）。
 *      我们板上真正跑的 ps7_init（artifacts/ps7/ps7_init_axil.tcl:35）写的是
 *        mask_write 0XF800012C 0x01FFCCCD 0x016C000D
 *      ⇒ **bit20=0（UART0 的门关着）**、bit21=1（UART1 开着）。
 *      APER 门关 = 外设的 APB 时钟没有 ⇒ 第一次读 0xE000_0000 会**挂死**
 *      （和 PS 访问没时钟的 PL 互连是同一种病）。所以"开 UART0"的第一步
 *      必须是这一位，而且必须在**任何** UART0 寄存器访问之前。
 *      ★ 千万别写成 bit21 —— 那是 UART1 的位（本仓的经典混淆点）。
 *   2) **UART 参考时钟的实例开关**（SLCR 0xF8000154）：
 *        bit0 = CLKACT0（UART0）、bit1 = CLKACT1（UART1）、
 *        [5:4] = SRCSEL、[13:8] = DIVISOR
 *      依据：同一份 ps7_init.c:312-325 的逐字段注释。
 *      真板 `PLCLK` 打出来的 `uartclk=0x00001002` decode：
 *        bit0=0（**UART0 的参考时钟没开**）、bit1=1、SRCSEL=0、DIVISOR=0x10=16。
 *      ⇒ 只开 APER 位还不够：UART0 会有寄存器时钟、却没有波特率时钟，
 *        表现是"能读寄存器、发不出也收不到"。**bit0 必须一起置 1**。
 *   3) 两个实例共用**同一路** UART 参考时钟 ⇒ CD/BAUDGEN **必须共用**：
 *      · SLCR 只有**一个** UART_CLK_CTRL（0xF8000154）—— 没有 UART0/UART1
 *        各一个分频器（testDefines.h:180 的注释原文就是 "UART Reference
 *        Clock Control"，单数）；
 *      · PS7 的 IP 里也只有**一组** `PCW_UART_PERIPHERAL_CLKSRC /
 *        _DIVISOR0 / _FREQMHZ`（component.xml 实测：没有
 *        PCW_UART0_PERIPHERAL_CLKSRC 这种属性）。
 *      ⇒ 同一个时钟、同一条公式 baud = CLK/(CD*(BAUDGEN+1))，所以 UART0 用
 *        SCOPE_UART_CD=6 / SCOPE_UART_BAUDGEN=124 就是 115200，
 *        **不需要**另算一套（v3.3 的快档同理：CD/BAUDGEN 由 §9d 的宏统一给出，
 *        两个口仍然共用同一套，只是这一套的值随编译开关变）。
 *        ADR-003 §6 第 7 条也把 "86.4 MHz / 124 / 6" 钉成实测锚点：
 *        动了整条回复链一起偏（**缺省档**必须保持这三个数）。
 *   4) **回包镜像**：uart_putc() 写 UART1 的同时也写 UART0（同一字节），
 *      这样 COM13 仍看得到全部输出、J8 那个口也看得到。g_tx_bytes_all 只
 *      自增一次（它是 UART1 链路的 duty 分子，不能因为镜像翻倍）。
 * -------------------------------------------------------------------------- */
#define SCOPE_UART0_BASE   0xE0000000UL   /* UART0：EMIO → PL A16/A17（J8/CP2103） */
#define SLCR_APER_CLK_CTRL_OFST 0x12CU    /* bit20=UART0_CPU_1XCLKACT bit21=UART1 */
#define SLCR_APER_UART0_CPU_1X   (1UL << 20)   /* ★ UART0，不是 bit21！ */
#define SLCR_APER_UART1_CPU_1X   (1UL << 21)   /* 仅注释/自检用，固件不改它 */
#define UART_CLK_CTRL_CLKACT0    0x00000001UL  /* 0xF8000154 bit0：UART0 参考时钟 */
#define UART_CLK_CTRL_CLKACT1    0x00000002UL  /* 0xF8000154 bit1：UART1 参考时钟 */

/* v3.1：第二条串口（UART0/EMIO）的**总开关**。
 *   1（缺省）= 初始化 UART0（先开两个门，再按 UART1 同一套 CD/BAUDGEN 配）、
 *              每圈轮询它、并把 uart_putc 的每个字节镜像过去；
 *   0        = 退回 v2.5 的单口行为：UART0 的寄存器**一个都不碰**（连门都不开）。
 * 上板诊断顺序：J8 那个口没反应 → 先确认"插上 USB 到底有没有第二个 COM 口"
 * （没有 = CP2103/跳线/驱动的问题，不是固件），再怀疑引脚方向；**不要**为了
 * 排查就删代码 —— 关这个开关不会改变 COM13 的任何一个字节。 */
#ifndef SCOPE_UART0_EMIO_ENABLE
#define SCOPE_UART0_EMIO_ENABLE 1
#endif

#define UART_CR_OFST       0x00U
#define UART_MR_OFST       0x04U
#define UART_ISR_OFST      0x14U    /* 中断状态；bit5=OVER bit6=FRAMING（W1C） */
#define UART_SR_OFST       0x2CU    /* Channel Status（见下面 SR 位） */
#define UART_FIFO_OFST     0x30U
#define UART_BAUDGEN_OFST  0x18U
#define UART_BAUDDIV_OFST  0x34U
#define UART_SR_RXOVR      0x01U    /* bit0 RX FIFO 到达 trigger 电平（**不是**溢出）*/
#define UART_SR_RXEMPTY    0x02U    /* bit1 RX FIFO 空 */
#define UART_SR_RXFULL     0x04U    /* bit2 RX FIFO 满 */
#define UART_SR_TXEMPTY    0x08U    /* bit3 TX FIFO 空 */
#define UART_SR_TXFULL     0x10U    /* bit4 TX FIFO 满 */
#define UART_ISR_OVER      0x20U    /* bit5 接收溢出（FIFO 满又来字节，丢字节）*/
#define UART_ISR_FRAMING   0x40U    /* bit6 帧错误（停止位不对）*/
#define UART_MR_8N1        0x20U

/* -----------------------------------------------------------------------------
 * 9b. UART_CR（0x00）的位 —— **UG585 Table 19-4** 的编号
 * -----------------------------------------------------------------------------
 * 逐位依据（不是猜的）：
 *   ① UG585 Table 19-4 "UART Control Register (CR)"：bit2=RXEN、bit3=RXDIS、
 *      bit4=TXEN、bit5=TXDIS、bit6/7=TXRST/RXRST（复位位自清）。
 *   ② 本机 Xilinx 驱动头（同一份编号，可逐行核对）：
 *      D:\vivado\2025.2\data\embeddedsw\XilinxProcessorIPLib\drivers\
 *      uartps_v3_17\src\xuartps_hw.h:88-97
 *        XUARTPS_CR_RXRST=0x01  XUARTPS_CR_TXRST=0x02
 *        XUARTPS_CR_RX_EN=0x04  XUARTPS_CR_RX_DIS=0x08
 *        XUARTPS_CR_TX_EN=0x10  XUARTPS_CR_TX_DIS=0x20
 *      （同一个文件 276-285 行还有 SR 位：RXOVR=0x01 / RXEMPTY=0x02 /
 *        RXFULL=0x04 / TXEMPTY=0x08 / TXFULL=0x10；**SR 没有 FIFO 字节数字段**，
 *        这决定了 §9c 的轮询只能"RXEMPTY 判空 + 逐字节读 + 每次上限 N"。）
 *   ③ 复位值：芯片复位 CR=0x128（= RXDIS(bit3)|TXDIS(bit5)|STOPBRK(bit8)）。
 *      任务书给的上板观察是"ps7_init 之后读回 0x114"（= RXEN|TXEN|STOPBRK，
 *      即两个方向都已打开）；这个数本仓 docs 里没有独立记录，上板时可用
 *      `PLCLK`/直接 mrd 0xE0001000 复核 —— 但无论 0x114 还是 0x128，结论不变：
 *      **写 0x4 之后 RXEN=1、RXDIS=0，接收器是开着的**。
 *
 * ★★ 与仓库里旧说法的矛盾（以证据为准，记在这里免得下次又翻案）★★
 *   · 旧 uart_init() 的注释把 0x4 说成"只开 TXEN"。按上表 0x4 是 **RXEN**
 *     （bit2），TXEN 是 0x10（bit4）。所以旧代码实际**打开的是接收器**；
 *     TX 之所以照发，是因为 TXDIS(bit5)=0，旧代码写 0x4 时 bit5 也是 0。
 *     真板上"写 0x4 后 banner 正常"就是反证：TX 不由 TXEN 这一位门控。
 *   · sw/ps/port/xil_shim.c:35-37（以及 ps_irq_test.c / ps_axil_test.c /
 *     riscv_loader.c）把 bit2 注释成 TXEN、bit4 注释成 RXEN —— **注释的位号反了**；
 *     但写出的值 0x14 两位都置 1，两种说法下都是"两个方向都开"，行为一直对。
 *   · docs/决策_PL_UART命令通道.md §3 第 5 条也记着"本仓有两套说法"，并引
 *     Xilinx uartps 头给出 RX_EN=0x04 / TX_EN=0x10 —— 与上面的 ①② 一致。
 *   ⇒ 历史结论"RX 一开就 ~71,000 假字节/秒"不是接收器坏，而是**接收器一直开着、
 *     引脚上没信号**（悬空收噪声）。现在显式开关 + 计数，就是为了把这件事量化。
 * -------------------------------------------------------------------------- */
#define UART_CR_RXRST      0x00000001U   /* bit0 接收器复位（自清） */
#define UART_CR_TXRST      0x00000002U   /* bit1 发送器复位（自清） */
#define UART_CR_RXEN       0x00000004U   /* bit2 接收使能 */
#define UART_CR_RXDIS      0x00000008U   /* bit3 接收关闭 */
#define UART_CR_TXEN       0x00000010U   /* bit4 发送使能 */
#define UART_CR_TXDIS      0x00000020U   /* bit5 发送关闭 */

/* -----------------------------------------------------------------------------
 * 9c. RX 方向的**总开关** + 轮询参数（2026-11-30）
 * -----------------------------------------------------------------------------
 * SCOPE_UART_RX_ENABLE
 *   1（缺省）= uart_init() 显式写 TXEN|RXEN（0x14，两位 DIS 写 0），并让
 *              uart_rx_poll() 每圈收字节、拼行、走**和 boot-script 完全相同**
 *              的 scope_exec_line() 分派路径。
 *   0       = 退回"只发不收"：CR 写 TXEN|RXDIS（0x18，TX 路径不变：TXDIS=0），
 *              uart_rx_poll() 编译成空函数（一个 UART 寄存器都不读）。
 *   ★ 为什么 0 不是照抄旧的 0x4：0x4 其实是 RXEN（见 §9b），那样"关 RX"根本没
 *     关掉，只是没人读 FIFO。0x18 才是真的关。TX 的字节流不受影响。
 * -------------------------------------------------------------------------- */
#ifndef SCOPE_UART_RX_ENABLE
#define SCOPE_UART_RX_ENABLE 1
#endif

/* 每次 uart_rx_poll() 最多处理的字节数。
 * 取 64 = Zynq UART 的 RX FIFO 深度：一次调用最多清空一个"满 FIFO"，
 * 既不会让一次轮询无限占着主循环（115200 下 64 B ≈ 5.6 ms 线时），
 * 也不会因为半个 FIFO 没读完而在下一次调用里反复进中断式忙等。
 * 悬空噪声最坏 71 kB/s ≈ 每圈 64 B 也能被这个上限切成有界的块，
 * TX 回包/出帧仍有确定的机会插进来（见 scope_v1.c §4b）。 */
#define SCOPE_URX_BUDGET   64U
/* urx_rate 的窗口：最近 1000 ms 的字节/秒（与 duty 的窗口同一种写法）。 */
#define SCOPE_URX_RATE_WIN_MS 1000U
/* 波特率：**实测在 `ps7_init` 之后 UART 参考时钟 = 86.4 MHz**（不是 62.5 MHz）。
 * 证据（2026-11-29 上板）：跑完 ps7_init 后 UART1 BAUDGEN 被设为 124、BAUDDIV=6；
 * 由 JTAG 直接往 TX FIFO 写 32 个 0x55，PC 在 115200 下逐字节收全 32 个 0x55。
 * 反推 clk = 115200 x 6 x (124+1) = 86.4 MHz。
 * 旧的 62.5 MHz 假设（BAUDGEN=89）在真板上给出 ~160 kbaud，PC 端 0 字节 —— 这就是
 * "banner 不出" 的根因。115200 = 86.4e6/(6*(124+1))，误差 0。
 * 注意：**不跑 ps7_init 时 BootROM 的时钟档不同**，那时这个值不成立；v1 的上板流程
 * 一律带 ps7_init（tools/board_flash.py --ps7-init），所以按 86.4 MHz 写死。 */
#define SCOPE_UART_CLK_HZ  86400000UL

/* -----------------------------------------------------------------------------
 * 9d. ★ v3.3（W1 链路）：快档 = **编译期开关，默认关**（0 = 115200）
 * -----------------------------------------------------------------------------
 * 为什么默认关：快档是"可选构建"，不是新的缺省。115200 仍是交付口径 ——
 *   夹具、accept.py、现场 PC、老位流全都按 115200 建链；把缺省改掉等于一次性
 *   推翻整条验证链（而且改错一个字节，连 banner 都收不到，看起来像板子坏了）。
 *
 * 数值（两个口共用同一路参考时钟，所以 CD/BAUDGEN 必须共用一套）：
 *   baud = CLK / (CD * (BAUDGEN + 1))
 *
 *   档位  CD  BAUDGEN   实际 baud   能不能用
 *   0      6    124       115200    默认档（交付口径）：任何主机/工具都能用
 *   1      6      8      1843200    废弃别名（= 档 2）：原 3.456 M 那组 CD=5 跑不起来，
 *                                  现在三宏与档 2 相同，只为旧构建参数不造坏 ELF
 *   2      6      8      1843200    **唯一实测可用**：真板 28 个候选速率逐一试读，
 *                                  只有它读出 # VER / # PLCHK / # STAT
 *
 * ★ 档 1 是 2026-12-01 白天的"1.6 M"口径：按 86.4 MHz 算 86.4e6/(6×9) 正好
 *   真板上 CD=6/BAUDGEN=8 的**实测线路速率是 1,843,200**（不是算术上的 1.6 M），
 *   （= 档 2 的标定值）⇒ 档 1 只留作"算术 vs 实测"的对照，**新代码一律用档 2**。
 *   档 1/档 2 分频逐位相同，唯一区别是 SCOPE_UART_BAUD 的标定值（它只进 STAT 的
 *   duty=/gap= 与 banner，不影响链路本身；档 1 的 1.6 M 会让 duty 偏 15%）。
 * ★ 3.456 M 档**算术上不可达**（原档 1 就是它，已据此改掉）：
 *   86.4e6 / 3.456e6 = 25 = 5×5 ⇒ 需要 CD=5，而 Cadence UART 要求 CD ≥ 6
 *   ⇒ 在 CD ≥ 6 的约束下 3.456 M 没有整数格点。
 * ★ 快档下 PC 侧**必须同步**，否则收到的全是乱码：
 *     tools/capture.py --fast                 （等价 --baud 1843200；显式 --baud 优先）
 *     tools/scope_serial.py --baud 1843200
 *   而且板子里必须是 `scripts/build_fw.ps1 -FastBaud` 编出来的 ELF ——
 *   那个开关只加一个 -DSCOPE_UART_FAST_BAUD=2，其他编译参数一个不动。
 * ★ 每字节 8N1 = 10 bit：115200 ⇒ 86.8 µs / 11.5 KB/s；1,843,200 ⇒ 5.4 µs /
 *   184.3 KB/s（16 倍）。理论线路时间见 docs/协议_v1.md §4.5。
 * ★ duty=/gap= 两个 STAT 字段用的就是 SCOPE_UART_BAUD，所以切档后
 *   它们的百分比/毫秒仍然自洽（换了宏，不是换了公式）。
 * -------------------------------------------------------------------------- */
#ifndef SCOPE_UART_FAST_BAUD
#define SCOPE_UART_FAST_BAUD 0    /* 0=115200（默认） 1=1.6M 名义档（不可靠） 2=1,843,200（唯一实测可用） */
#endif
#if (SCOPE_UART_FAST_BAUD < 0) || (SCOPE_UART_FAST_BAUD > 2)
#error "SCOPE_UART_FAST_BAUD must be 0 (115200), 1 (1600000, unreliable) or 2 (1843200, measured)"
#endif

#if SCOPE_UART_FAST_BAUD == 1
/* 档 1：**已废弃的别名，等同档 2**。原来这里是 CD=5/BAUDGEN=4/3,456,000，而本板
 *   Cadence UART 要求 CD ≥ 6 ⇒ 那组值从来跑不起来（3.456 M 在 CD≥6 下无整数格点）。
 *   现在三个宏与档 2 逐位相同，唯一目的是让旧的 `-DSCOPE_UART_FAST_BAUD=1` 构建
 *   **不至于造出一颗坏 ELF**；`SCOPE_UART_BAUD` 也给成实测值，否则 STAT 的
 *   duty=/gap= 会偏 15%。**新代码请用档 2。** */
#define SCOPE_UART_CD      6U
#define SCOPE_UART_BAUDGEN 8U
#define SCOPE_UART_BAUD    1843200UL
#elif SCOPE_UART_FAST_BAUD == 2
/* ★★ 实测标定（2026-12-01 深夜，真板）：这组值（CD=6, BAUDGEN=8）出来的
 *   **实际线路速率是 1,843,200 baud**，不是注释里按 86.4 MHz 算的 1.6 M。
 *   证据：把 FAST_BAUD=2 构建烧上板后，用 ELF 里的邮箱符号驱动命令、
 *   在 28 个候选速率上逐一试读，只有 `--baud 1843200` 能读出 `# VER` / `# PLCHK`
 *   / `# STAT`（其余 27 个全部无回包）。⇒ 参考时钟不是 86.4 MHz；
 *   "115200 能通" 只锁定乘积、锁不住 ref 本身（见 docs\决策_PL_UART命令通道.md §10）。
 *   ⇒ 这里必须以**实测值**为准：SCOPE_UART_BAUD 只用于 duty= 的分子与回包，
 *     写错会让 STAT 的 duty 偏 15%，不会影响链路本身。 */
#define SCOPE_UART_CD      6U
#define SCOPE_UART_BAUDGEN 8U
#define SCOPE_UART_BAUD    1843200UL /* 实测：1,843,200（不是 1.6 M） */
#else
#define SCOPE_UART_CD      6U
#define SCOPE_UART_BAUDGEN 124U      /* 86.4e6 / (6 * 115200) - 1 = 124 */
#define SCOPE_UART_BAUD    115200UL  /* 实际线路速率：CLK/(CD*(BAUDGEN+1)) = 115200 */
#endif
#define SCOPE_UART_TX_GUARD 50000U  /* 等 TX FIFO 的上限，防外设异常挂死打印 */

/* SLCR（系统级控制寄存器，PS 私有） */
#define SLCR_BASE          0xF8000000UL
#define SLCR_UNLOCK_OFST   0x08U
#define SLCR_LOCK_OFST     0x04U
#define SLCR_UNLOCK_KEY    0xDF0DU
#define SLCR_LOCK_KEY      0x767BU
#define LVL_SHFTR_EN_OFST  0x900U   /* PS→PL 电平位移器；=0xF 全开，否则 PS-PL 不通 */
#define FPGA_RST_CTRL_OFST 0x240U   /* PL 各 FCLK 域复位；=0 释放 */
/* FCLK0 = FPGA0_CLK_CTRL @ 0xF8000140（UG585 §30.3.2）。
 * ★ 旧值 0x128 是错的（0xF8000128 不是这个寄存器），所以以前 banner 的
 *   "fclk0_act" 读的根本不是 FCLK0 —— 诊断一直不可信。真板实测的"半开"值是
 *   FPGA0_CLK_CTRL = 0x00003C01（CLKACT=0，DIV0=1，DIV1=60）。
 * 字段：DIVISOR0=[5:0]，DIVISOR1=[13:8]，SRCSEL=[19:16]，CLKACT=[24]。
 * 平时只读；唯一的写路径是 scope_v1.c 的 pl_clk_ensure()（应急使能）。 */
#define FPGA0_CLK_CTRL_OFST 0x140U
#define FPGA0_DIV0_MASK     0x0000003FUL
#define FPGA0_DIV1_MASK     0x00003F00UL
#define FPGA0_DIV1_SHIFT    8U
#define FPGA0_SRCSEL_MASK   0x000F0000UL
#define FPGA0_SRCSEL_SHIFT  16U
#define FPGA0_CLKACT        (1UL << 24)   /* bit24：1 = FCLK0 在跑 */

/* 另外三个 SLCR 时钟寄存器（PLCLK 里一起打出来）：FCLK0 到底是哪个 PLL
 * 除出来的，只有把源 PLL 配置和 ARM/UART 分频一起读出来才能反推。
 * 全部是 PS 私有寄存器，读它们不经过 PL 互连，挂死现场也能用。 */
#define ARM_CLK_CTRL_OFST   0x120U   /* [13:8] CPU 分频，[5:4] SRCSEL */
#define UART_CLK_CTRL_OFST  0x154U   /* [13:8] UART 分频，[5:4] SRCSEL */
#define PLL_ARM_CTRL_OFST   0x110U   /* ARM PLL  */
#define PLL_DDR_CTRL_OFST   0x114U   /* DDR PLL  */
#define PLL_IO_CTRL_OFST    0x118U   /* IO  PLL  */

/* Cortex-A9 私有：Global Timer（64 位向上计数，CPU/2 = 333.33 MHz） */
#define A9_GT_BASE         0xF8F00200UL
#define A9_GT_CNT_LO_OFST  0x00U
#define A9_GT_CNT_HI_OFST  0x04U
#define A9_GT_CTRL_OFST    0x08U
#define A9_GT_INC_OFST     0x18U
#define A9_GT_EN           0x1U
#define SCOPE_GT_HZ        333333333UL   /* = 667 MHz / 2；只用来换算，不许它精确 */
#define SCOPE_US_PER_TICK  1000U

/* Cortex-A9 私有：看门狗（计数时钟也是 CPU/2） */
#define A9_WDT_BASE        0xF8F00600UL
#define A9_WDT_LOAD_OFST   0x20U
#define A9_WDT_CNT_OFST    0x24U
#define A9_WDT_CTRL_OFST   0x28U
#define A9_WDT_ISR_OFST    0x2CU
#define A9_WDT_RST_OFST    0x30U
#define A9_WDT_DIS_OFST    0x34U
#define A9_WDT_CTRL_EN     0x1U
#define A9_WDT_CTRL_RST    0x2U        /* 复位模式（不是中断模式） */
#define A9_WDT_DIS_KEY1    0x12345678UL
#define A9_WDT_DIS_KEY2    0x87654321UL

/* -----------------------------------------------------------------------------
 * 10. JTAG 命令邮箱（H2 是 11-22 的历史结论；2026-11-30 起 UART1 RX 已显式
 *     打开并做成第二个命令入口，见 §9c 与 scope_v1.c §4b；JTAG 邮箱保留不删）
 *     协议：PC/JTAG 端
 *       1) 把命令文本（不含 '\0'）逐字节写进 g_jtag_line[]
 *       2) 写 g_jtag_len = 字节数（1..63）
 *       3) 写 g_jtag_req = 1  ← 这一步才是"投递"
 *     固件在 poll_cmd() 里看到 req != 0 就取走（先清 req 再处理，避免重入），
 *     处理完把 len 清 0。
 *
 *     ★ 三个符号**绝不能 static**（这是硬要求，不是风格问题）：
 *       · 链接器会丢：-ffunction-sections + --gc-sections 下，没有被 C 代码
 *         引用到的 static 符号会被 gc 掉，JTAG 端用 nm 就找不到地址；
 *       · 链接器会重排：即便没丢，static 的排布/对齐顺序也不保证，JTAG 脚本
 *         按 ELF 符号表查到的地址虽然自洽，但换一次编译就变，脚本没法缓存；
 *         更糟的是 static + 常量折叠会让它落进 .rodata，JTAG 写进去等于写只读段。
 *       所以它们必须是**外部链接、非 static、volatile、显式放进 .data.mailbox**
 *       （link_ps_v1.ld 里 KEEP 这个段，双保险）。
 * -------------------------------------------------------------------------- */
#define SCOPE_JTAG_LINE_MAX 64U
extern volatile char g_jtag_line[SCOPE_JTAG_LINE_MAX];
extern volatile u32  g_jtag_len;
extern volatile u32  g_jtag_req;

/* 命令入口（供 host 自测与将来别的输入源复用） */
int  scope_poll_cmd(void);        /* 处理一条邮箱命令：0=处理了，1=邮箱空 */
int  scope_exec_line(char *line); /* 直接执行一行（调试/自测用），返回错误码或 0 */

/* -----------------------------------------------------------------------------
 * 11. 可移植开关
 *    SCOPE_HOST_TEST    定义后：MMIO 换成内存假模型，uart 输出走 stdout，
 *                       并在文件末尾提供一个 main() 跑命令解析/收发自测。
 *    SCOPE_UART_RX_ENABLE 见 §9c：1 = 收+发，0 = 只发不收（编译期硬开关）。
 *    ★ 旧的 SCOPE_UART_KEEP_RX 已退役：它当时只是"照抄 0x14"的对比开关，
 *      现在 SCOPE_UART_RX_ENABLE=1 写的就是 0x14，效果相同且位号有据（§9b）。
 * -------------------------------------------------------------------------- */
/* #define SCOPE_HOST_TEST */

#endif /* SCOPE_V1_H */
