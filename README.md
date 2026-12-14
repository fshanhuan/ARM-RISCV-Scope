# EES331 示波器 / 记录仪（v1.16.0 · core_v23：预览包络交给软核 task 4（NS∈[128,1024]）+ ARM 参考核对/回落；PC 1.16.0；产品命令 20 条）

Zynq-7020（xc7z020）上的开源示波器/记录仪：**PC 伴随式台架仪器**。
板上只负责采集、触发、计算；PC 负责显示、导出、历史。启动方式是
**JTAG / 串口下载**（`rst -system` → `fpga -file` → `dow` → `con`），
不做 SD / QSPI / PCAP 自启动。

- `fs = fclk/312`。**实测** `fclk ≈ 36,324,338 Hz`、`fs = fshw = 116,424 Sa/s`
  （`PLCLK fps100=31200` 证明 312.00 拍/次转换）；`36,111,110 / 115,740` 是丢失项目的
  名义值，只作固件兜底，见 [`docs/上板记录_v1.md`](docs/上板记录_v1.md) §7.3
- **`RATE 1 104` 时是 349.3 kSa/s**（单通道 3×，`fs=349,272`）—— 这个数**只在 `RATE 1 104`
  下成立**，`RATE 1` 就回到 116.4 kSa/s（见 [`docs/协议_v1.md`](docs/协议_v1.md) §2.5-5）
- 一帧 ≤1024 点。**实测**控制台吞吐 `11.16 KB/s`（115200 8N1 上限 11.25 KB/s）：
  整帧 1024 点 / 2060 B 线上数据 ≈ 5.6 fps，`ENV 1` 包络档 512 B ≈ 22 fps
- **三通道**：XADC 上电即 3 路连续序列（`{AD11, AD10, AD2}`），`CH 0|1|2` 在运行时切换
  并回读自证（`# OK CH 1 rb41=0x000021a0 rb49=0x00000c04`）。**只有 AD11 外部接了信号**，
  AD10/AD2 的两对脚已进 ADC 但外部悬空（读到的是浮空噪声）
- **命令通道（2026-11-30 实测，旧结论已推翻）**：
  - ✅ **JTAG 邮箱可用**：A9 跑着就能 `mwr` 写 `g_jtag_line/len/req`，固件下一圈执行；
    板子不停、不重烧、不改固件。工具：`tools/jtag_shell.py`、`tools/live_capture.py`、
    `scope_serial.py --transport mailbox`（GUI 旋钮真的能改板子设置）。
    旧 README 说"xsdb 停不下核、命令不走邮箱"——**那是错的**，原因是当时用了别的固件的邮箱地址。
  - ❌ **PS UART1 的 RX 收不到东西**：发 474 字节后 `STAT` 仍报 `urx=0`，串口只能出不能进。
  - ⚠ **第二条串口（PS UART0 → EMIO → A16/A17 = J8 的 PL_RS232）已实现**：固件自证
    `# UART0 emio ok ... uartclk=0x00001003 aper=0x017c000d`；**外部 USB-TTL 的线测还没做**。
  - 📦 **boot-script**（`dow` 与 `con` 之间写 OCM `0x1F000`）仍在用，是**批量/回归**通道，
    9 份夹具里 8 份就是它抓的。
  - 通道选型的来龙去脉见 [`docs/决策_PL_UART命令通道.md`](docs/决策_PL_UART命令通道.md)（§8 是实测修订）
- 接口契约是 [`SPEC.md`](SPEC.md)，**所有交付物与它冲突时以它为准**；
  文档地图见 [`docs/README.md`](docs/README.md)，三条命令上手见 [`docs/QUICKSTART.md`](docs/QUICKSTART.md)

---

## 快速开始（5 条命令）

**当前诚实状态（v1.16.0）**：第二轮功能集（W3 采样率 / W4 深存储 / W5A ETS / W7 软核压缩 /
AWG / FFT / BODE / MEAS / RVLOAD / FEATX）已在 EES-331 真板上跑通，v1.1.0 叠加
**J1 全深度 min/max 包络**（`FMT 6`，软核读口），v1.2.0 把 **`BODE` 点数上限做到 256**
（纯固件），v1.3.0 换新位流 **`core_v12`**：**P0-1 判据修正**（`rvz` 三态）、
**P2-5 整环 `PRE 127`（131072 点）**、**J2 阶段 B 的 PL 扫频器**（`BODE <n> auto`）。
v1.3.1 是**纯固件补丁**（位流 `core_v12` 一个字节没变）：`BODE auto` 取表后 `awg_off()`
交还软件 DAC，另加一条命令的上板回归 `scripts\board_regress.ps1`（12 条判据）。
**v1.3.2 是 `core_v13` 位流 + 配套固件**：深存储第一次能"等真硬件沿"（`CAP t`），
并放入软核任务字邮箱（`idx79/80`）作为"无复位切换功能"的地基。细节见
[`CHANGELOG.md`](CHANGELOG.md) 的 v1.3.2 段与 [`docs/上板记录_v1.md`](docs/上板记录_v1.md) §23。
**v1.4.0 换 `core_v15`**：软核**常驻**了 —— `RVLOAD dispatch` 装一次，之后换功能只写一个
`idx79` 任务字 + 等 ACK，不停核、不重写 IROM、不复位（`STAT plseq` 单调涨就是证据）；
同一颗位流还修掉两个"看不见"的缺陷（MMIO 索引 6→7 位、`RTL_CAPS` 位宽截断）。
**v1.4.1 是纯固件/工具**（位流仍是 `core_v15`）：RVZ 也走任务字、`RVLOAD zip` 退役
（腾 5,120 B OCM）、`STAT denv=` 三态、`FEATX` 在错的镜像下明确 501。
**v1.4.2 是"检测加固版"**（位流仍 `core_v15`）：修掉 `RVLOAD` 之后 `CAP` 每帧白等
≈200 ms 的活病（`0x46540001` 不再等于"会压缩"），并把靠人记的东西变成机器判据
（`.ps1` 编码检查、`docs/门禁清单.md`、`FMT 3` 的 payload 与结果区对账、CI 与门禁的
关系、发版前必跑 `-Only F`）；顺带定案 `period_bins`（输入不同 + 1 LSB 敏感，
**不是**算法双稳）与 `tb_bus`（陈旧台子，已修并进门禁）。
**v1.4.3 是 `FMT 5` 的诚实化**（位流仍 `core_v15`）：重建出的周期与"命令的相位斜坡"不符时
`period_bins` 报 0、`pb_bad=1` 并给出 `pb_exp=`，ETS 放大视图**不再冒充正常**；上板段 C 由
"判据带"改成真判。**v1.5.0 是收尾交付版**（位流不变；固件与 v1.4.3 功能相同，只差版本字符串
2 个字节）：口径收成一份**结项说明**，修掉本文件与 `QUICKSTART` 里手打的旧数字，并重跑四层验证
（47 门禁 / 485 宿主 / 25+3 上板）。
**接手先读 [`docs/结项_最终交付.md`](docs/结项_最终交付.md)**（交付物、四个数字、已知限制、M 清单）；
下一轮任务表在 [`docs/交接_v1.16.0_与_后续计划.md`](docs/交接_v1.16.0_与_后续计划.md) §5（当前唯一入口）。

**v1.6.0 把 DAC 这条链冻结了**：产品是**示波器**（看外部信号），不是"自己发信号"的仪器 ⇒
`AWG` / `BODE` 扫频 / 依赖 AWG 自证的 ETS 路径**移出产品范围与上板门槛**；代码、RTL、寄存器、
判据**一条不删**（`-Only B/C/E` 仍可整跑）。上板回归完整跑法当时 **25 条**、产品门槛 **17 条**
（v1.6.0 之后一段时间是 21 / 13；v1.16.0 的口径是 28 / 20）+ 段 F 3 条。意义：唯一"中高"风险（ETS 2×/3× 压缩）
随这条链一起移出产品范围。详见 [`docs/冻结_DAC_v1.6.0.md`](docs/冻结_DAC_v1.6.0.md)。

**v1.16.0 换颗新位流 `core_v23`：预览包络（`ENV 1`）交给软核 `task 4` 算（`NS∈[128,1024]`）+ ARM 每帧参考核对/回落。**
`RTL_CAPS` 核心号 22→**23**（整字 **`0x0000_173F`**；`core_v22` 首次置 bit5 = `ENV_TASK`，`core_v23` 保持能力位、
只升核号；低 5 位 `1_1111` / bit2 `DEEP_FEED` 不变）；位流内容变化来自**重新生成的 1280 字分派器镜像**：
task 4 支持 **`NS∈[128,1024]`**，任务字 **`k = step = NS/128`（1..8）**；`dispatcher` 71→**74** + zip 120 +
deep 30 + featx 78 + `body_env` 28→**27** = **329 字**；**`NS<128` 回落 ARM**。固件 **1.16.0** 在预览帧上：
清残留 → arm tap → `fifo_drain(NS)` → **pad 弹掉 `1024−NS` 个样本让 tap 冻结** → 投 `task 4`（`k=step`）→
读 128 字结果（`(max<<16)|min`；每 `step` 点一桶、128 桶、只读前 `128*step` 个样本、尾部丢弃）→ 与 ARM
`env_build()` 参考**逐桶核对**：相等发软核结果（`STAT envrv=rv`）、不等发参考并报 `bad`、
不可用/失败/超时/老位流/首版 `core_v22`/`NS<128`/短帧/RVZ 或 FEATX 占 tap/ETS·BODE 扫描发参考并报 `arm`；
`ENV 0` 置 `none`；`STAT` 行尾追加 **`envrv=<none|arm|rv|bad>`**（整行最后）。**老位流（无 bit5）零额外 MMIO、
直接回落 ARM**；**命令表不变**（23 条 / 产品 20 条）；`FMT 6`（task 2 深包络）保持现状。PC **1.16.0** 新增
「**包络引擎**」状态标签（`rv`=软核·每帧与 ARM 核对 / `arm`=ARM 回落 / `bad`=核对失败回落 / `—`；
截图 `artifacts/demo/chk_env_engine_{rv,arm,bad}.png`；本版未再改，安装包 `3ED89571…` 仍有效）。
**修复**：①（自 v0.1.0-rebuild 起）`ENV 1` 预览包络帧从未置 `flags.bit0`（ENV）—— 256 个交错 MIN/MAX
被标成普通 256 点 LE16 帧；v1.15 的 22 fps「包络预览」实际发的就是这种帧；v1.16.0 修掉
（`flags | SCOPE_FLAG_ENV`，host `henv_frame_eq()` / W5A 回落判据加"必须置 ENV 位"）。
② 首版 task 4 写死 `NS=1024`：真板 GUI 默认时基 `0.2 ms/div × 10 = 2 ms` ⇒ **NS≈233**，首版让真板 GUI
预览一律 `envrv=arm`（首次联调 11 ok / 1 fail，唯一红；根因见 §39.4.5）；v1.16.0 扩到 `NS∈[128,1024]` + `core_v23` 修掉。
**上板迭代**：首版 `core_v22`（只 NS=1024）首跑 **14/6** → 修 ENV `flags.bit0` + 接回 DAC→AD11 回环 →
**20/20 + F 3/3** → GUI NS=233 → 扩 NS + `core_v23` → 最终 **`-SkipFrozen` 22/22 + `-Only F` 3/3**
（原文 §39.4.6）；**默认 30 条整跑本次未跑**（同 v1.15.0 口径）。
**判据**：离线门禁 **47 项**（TB 17 套；`tb_rv_dispatch_prog` **116 pass**、`tb_rv_task` 7、
`tb_deep_trigopen` 9）、host 自测 **591 ok / 0 fail**（实际执行 599）、上板回归默认 **30 条**
（`-SkipFrozen` 产品门槛 **22 条** = A5+D5+G3+H3+**I6**，`-Only F` 另 3 条；上板新增 **I 段** 6 条：
NS 1024/512/233→`rv`、NS 64→`arm`、`ENV 0`→`none`、多帧→`rv`，判据在 `diag/verify_env_rv.py`）。
详见 [`CHANGELOG.md`](CHANGELOG.md) v1.16.0 段、
[`docs/上板记录_v1.md`](docs/上板记录_v1.md) §39 与 [`docs/交接_v1.16.0_与_后续计划.md`](docs/交接_v1.16.0_与_后续计划.md)。

**v1.15.0 换颗新位流 `core_v21`：深存储写使能解耦（`DEEP_FEED`）+ 固件 `REC`/`DEEPWIN` + PC 触发前后回看。**
`board/xadc_sampler.sv` 新增**只给深存储用**的 `deep_wr/deep_wdata`（判决式
`run && 抽取相位命中 && (!trig_en || fired || trig_open)`，**不含** FIFO `!full`、**不含**块门控），
`board_top_ps_rec` 把 `deep_mem.wr_en/wr_data` 改接它们 ⇒ **FIFO 满 / `PROD 2` 块收满期间深存储照写**
（旧行为是"FIFO 停、深存储一起停"，录满整环必须全程排空 FIFO）；FIFO 那一路（含 W7 弹出 tap）**一个字没动**。
`RTL_CAPS` 核心号 20→**21**（`0x0000_151F`，**bit2 首次置 1 = `DEEP_FEED`**，旧计划给 R14 但从未实现）。
固件 **1.15.0** 加两条命令：**`REC <n> [t] [w]`**（默认**非阻塞**武装深记录、不发帧，之后看 `STAT rec=`）、
**`DEEPWIN <start> <len>`**（从**已冻结**记录按窗回读，一次 ≤8192 点/8 帧，帧型 = `FMT 1` LE16）；
`STAT` 行尾追加 `rec=<armed>/<warm>/<done>/<early>/<trig>`。命令表 **23 条（产品 20 条）**。
PC **1.15.0**：示波器页「包络预览（ENV 1）」默认开（≈22 fps）；深记录页「触发记录」= 非阻塞 `REC`
→ 轮询 `STAT rec=` → done 后 `FMT 6 + CAP` 包络概览 → 视口防抖 `DEEPWIN` 取原始点（双层渲染）→
「取消武装」/「连续触发记录」/「导出当前视口」/「导出原始记录（≈23 s）」；**老固件（fw<1.15 或 REC 回 404/501）自动回退**老 `PRE+CAP` 流程。
**判据**（v1.15.0 当时）：离线门禁 **47 项**、host **536 ok**、上板回归默认 24 条（`-SkipFrozen` 产品门槛 16 条 =
A5+D5+G3+**H3**，`-Only F` 另 3 条）；上板新增 **H 段**（`REC`/`DEEPWIN`/`STAT rec=` 3 条，判据在
`diag/verify_rec_deepwin.py`）。详见 [`CHANGELOG.md`](CHANGELOG.md) v1.15.0 段与
[`docs/上板记录_v1.md`](docs/上板记录_v1.md) §38。

**v1.14.0 换颗新位流 `core_v20`：B 档删掉「ARM → DRAM」的 AXI 死路径。**
RTL 只改 `board/board_top_ps_rec.sv` 的 `AXIL_EN` **1→0**（DRAM 不再走 `dram_shared` 的 AXI 借用口，
`axil_slave`/`ps_ctrl` 不再例化）+ `fpga/build_min.tcl` 的 `core` 分支**摘掉 `SEG_DRAM`**
（`0x4000_0000` 不再映射）+ `RTL_CAPS` 核心号 18→**20**（`0x0000_141B`）。
**两处必须成对改**：只关 `AXIL_EN` 而留地址段 ⇒ 该从口"映射了但永不响应"，PS 一读就把 AXI 互连锁死
（只能断电）；摘掉后该地址由互连直接回 **DECERR → A9 data abort**，可恢复。
**功能零变化**：产品固件从不访问 `0x4000_0000`（MMIO 基址 `0x4001_0000`）；
**固件代码一行没动**（三个固件只差编译进去的 `bit=core_v20` 字符串，大小/text/bss 逐项相同）。
资源：LUT 38,264→**38,229**（−35）、FF 30,462→**30,455**（−7），BRAM 76.5 / DSP 15 不变；
WNS **1.309** / WHS **0.007**（真实 1.609 / 0.107，路径变化来自布局布线，不单独当优化成果）。
另修掉 `tools/capture.py` 的"xsdb + hw_server 继承管道 ⇒ 子进程超时后永久阻塞"（交接坑 #25）。
PC 安装包升到 **1.14.1**（`EES331-Scope-Setup-1.14.1-x64.exe`，40,759,593 B，sha256 `ebc5eaec…c417b706`；含上位机工作流升级、冷启动修复与纵轴单位修正）。
**判据没变**：47 / 485 / 13+3 / 21。详见 [`CHANGELOG.md`](CHANGELOG.md) v1.14.0 段。

**v1.13.0 换颗新位流 `core_v19`：FEATX 走任务字（task 3）+ PC 安装包 + 维护护栏。**
RTL 只改 `board/rec_mmio.sv` 的 `RTL_CAPS` 核心号 18→**19**（`0x0000_131B`，一行常量）；
位流内容的变化来自**重新生成的 `sim/prog_dispatch.hex`**（1280 字，常驻分派器新增 **task 3 = FEATX**，
布局 64+120+30+78=292 字、CRC 表 1024..1279 不变）。**`FEATX` 不再需要 `RVLOAD builtin` 镜像**：
PS 先 arm `rv_zip` tap、再投任务字，软核 body 读 `idx26/27` 的**冻结 tap 帧**算十项特征、
写 `idx29`/发布 `idx30`（`res_len=10`）⇒ **全程 0 次 IROM 写**（旧路径的 word 8192 在 IROM 2048 下
会回卷写死分派器）。固件新增 **`PLCLK RT`**：N=200 次「写 `idx79` → 轮询 `idx80`」，
用 A9 Global Timer 量**板上"PS 写任务字 → 读到 ACK"的往返**（不是 PL 内部锁存延迟）；
`PLCLK` 本来只读诊断 ⇒ **命令表条数不变**（产品 18 / 全量 21）。
PC 端首次交付 **Windows 安装包**（Release **第二附件**，`EES331-Scope-Setup-1.13.0-x64.exe`，
38,882,245 B，sha256 `a22524e0…1304dc427`）+ GUI 新增 `--auto-cmd`/`--shot`，
真板 GUI 联调 206 帧 / 坏帧 0 / fps=20.0。维护护栏：T4c 删 18 文件、M.5 `check_doc_counts` 扩到
**6 量**、M.6 `check_ps1` 扫 **12 个 `.ps1`**。
**判据没变**：47 / 485 / 13+3 / 21（`tb_rv_dispatch_prog` 75→81 pass 是 task 3 新判据，门禁项数不变）。
详见 [`CHANGELOG.md`](CHANGELOG.md) v1.13.0 段。

**v1.12.0 换颗新位流 `core_v18`：IROM 收到 2048 + 产品固件第一次裁冻结区。**
`IROM_WORDS` 8192→**2048**（= 8 KB；`DRAM_WORDS` 8192 不变）⇒ BRAM **82.5→76.5（−6.0 块，54.6%）**；
`RTL_CAPS` 核心号 18（`0x0000_121B`）。**为什么这次敢收 2048**：v1.12.0 起**所有设备构建
（凡非 `-Host`）都定义 `SCOPE_RVZIP_EN=0`**，产品/全量设备固件都不再投 RVZ 任务，软核不再写
IROM word 4096..4127 的 staging（v1.11.0 坑 #11 至此关闭）。产品固件第一次裁掉 `BODE`/`FEATX`
（→ `404 no_such_cmd`），**`AWG`/`DAC` 故意保留**——上板 D 段真触发判据用 `AWG 1 200 128 sq`
当确定沿激励（v1.12.0 第一版把 AWG 也裁了，结果 D.2/D.3 空抓，所以 AWG 必须留）；
**产品命令表 **18** 条（v1.12.0 当时；全量设备固件与测试固件仍是 **21** 条）。另有 T4b 退役 20 个悬空工具（106,269 B）、
T6 三条相位敏感判据允许重采≤3 次（**判据不放松**）、M.4 门禁墙钟 12 min→**9 min 50 s**。
**判据没变**：47 / 485 / 13+3 / 21。详见 [`CHANGELOG.md`](CHANGELOG.md) v1.12.0 段。

**v1.11.0 换颗新位流 `core_v17`：T3 存储收缩 + T4 仓库清理。** T3 把 `board_top_ps_rec.sv` 的
默认参数 `IROM_WORDS` 16384→**8192**、`DRAM_WORDS` 32768→**8192**（逻辑一行没动）⇒
BRAM **114.5→82.5（−32 块，81.8%→58.9%）**、WNS 1.846 / WHS 0.018（真实 2.146 / 0.118）；
`RTL_CAPS` 核心号 17（`0x0000_111B`）。T4 清掉仓库 **49 个零引用文件（525,007 B）**。
**门禁 47 / host 485 / 上板 13+3 一个数没变**。为什么 IROM 只能收在 8192、不能收 2048：
软核 RVZ 的块残差暂存区在 IROM word 4096..4127，再小会地址回卷**静默改写 dispatcher 代码** ——
见 [`docs/交接_v1.11.0_与_后续计划.md`](docs/交接_v1.11.0_与_后续计划.md) 坑 #11。

**v1.10.0 把“从 PS 灌程序”也撤了。** 软核镜像自 v1.7.0 起就固化在 IROM（上电即跑分派器），所以 `RVLOAD` 从产品固件里移除（回 **404**）；`build_fw.ps1 -ProdMin` = `-NoRvz` + 不编 `RVLOAD`。产品门槛 **14 → 13 条**（A5+D5+G3），完整 22 → 21；测试固件仍 485 条。

**v1.9.0 把 RVZ 从产品固件里真正撤掉了。** `build_fw.ps1 -NoRvz` 定义 `SCOPE_NO_RVZ`：`FMT 3` 回 **501**、`STAT` 不再报 `rvz*` 五个字段；**测试固件不带这个宏 ⇒ 485 条判据零损失**。完整跑法 25 → 22 条（G.5–G.7 不再存在），产品门槛仍 14 条。

**v1.8.0 把 RVZ 压缩也冻结了**（产品只保留包络）：压缩与包络二选一时，**包络留、压缩走** ——
RVZ 是"更快一点"（实测 1.7×，噪声上还会膨胀），包络是"能不能看全环"（63.6×，23 s → 0.37 s）。
上板门槛里的 G.5–G.7（RVZ 三条）改为 `[FREEZE]`：产品门槛 **17 → 14 条**；
完整跑法当时仍是 **25 条**、门禁仍是 47 项（RVZ 台子照跑，当解冻保险）。代码一行没删。
（后来 v1.9.0 起完整跑法 22 条、v1.10.0 起 **21 条**，产品门槛 **13 条**。）
详见 [`docs/冻结_RVZ_v1.8.0.md`](docs/冻结_RVZ_v1.8.0.md)。

**v1.7.0 换颗新位流 `core_v16`：软核上电即跑分派器。** 把常驻分派器（1280 字，
与 `RVLOAD dispatch` 灌的那份**逐字相同**）直接固化进 IROM，于是**启动不再依赖 PS/ARM 灌镜像**
（上板实测：未发任何 `RVLOAD` 时 `featver=0x46540003`、`plseq` 已在涨）。`RVLOAD dispatch` 保留
为带版本校验的冗余动作，`RVLOAD deep` 照旧可用。**注意边界**：这是"启动自治"，不是"干活自治" ——
任务字 `idx79` 仍由 ARM 写。详见 [`docs/决策_软核自主启动_v1.7.0.md`](docs/决策_软核自主启动_v1.7.0.md)。
档案 22 项判据 **19/22 已真板 PASS**；#4/#6 是契约黑名单，#15 在本硬件上物理不成立（环路上没有模拟低通）。
七份真板夹具重放全部 0 FAIL。**"已验证 / 未达标 / 未做"三张清单在文末「当前状态」**，
不把 SKIP 当成 PASS。

前置条件（缺了只影响对应步骤）：

| 步骤 | 需要什么 | 怎么给 |
|---|---|---|
| 1 / 2 / 4 / 5（离线） | **Python 3.9+**；第 3 条真实抓包还要 `pyserial` | `python` 在 PATH 上；`scripts\offline_gate.ps1` 另外认 `$env:PYTHON` |
| 3（上板） | EES-331 板卡、Vivado 2025.2 + `xsdb`、位流 + ELF | 位流/ELF 在 `artifacts/`，**不在 git 里**，要先用 `fpga/build_min.tcl` 重新综合；`--xsdb` 或 `$env:XSDB` 指到 `xsdb.bat` |
| 5 的仿真 / 固件段（可选） | `iverilog` + `vvp`、`arm-none-eabi-gcc` | `$env:IVERILOG` / `$env:VVP` / `$env:ARM_GCC`；缺了那几行只是 SKIP，SKIP 不算 PASS |

**本机 git（2026-12-01 实测）**：`E:\Git\cmd\git.exe` 的 DLL 全部缺失，一跑就
`0xC0000135`（`STATUS_DLL_NOT_FOUND`）。在本仓库一律用 **`D:\tools\MinGit\cmd\git.exe`**；
要恢复系统 git，重装 Git for Windows（只补 `git.exe` 不解决问题）。

```powershell
# 1. 装依赖（只装 Python 包；iverilog / ARM gcc / Vivado / xsdb 只有可选步骤才需要）
python -m pip install pyserial

# 2. 离线自查：打印将发给 xsdb 的 Tcl，不碰板子、不写文件
python tools\capture.py --dry-run

# 3. 上板：一条命令完成 flash + 预置命令 + 抓串口（需要板子）
python tools\capture.py --cap 8 --cmds "VER,PLCHK,STAT,CAP"
#    抓包落在 artifacts\logs\cap_<stamp>.bin / .txt（另有 ts_<stamp>.txt 行时间戳），artifacts/ 不入库

# 4. 不接板子复现验收判据：重放真板抓包（这一份是 v1 固件时代抓的）
python diag\accept.py --transport raw --replay-file diag\fixtures\real_20261129_153907.txt
#    末行应为 10 PASS / 109 SKIP / 0 FAIL（退出码 0）：
#    10 = 这份抓包当时能判过的判据（含 2 条 v1 原生判据）；
#    109 = 当时的固件没有 v2 功能（MEAS/FFT/BODE/RVLOAD/FEATX），逐项 SKIP；
#    0 FAIL = 没有一条判据真的挂掉。要看 19/22 的真板证据，见下面的“真板证据”。

# 5. 全套离线回归（不需要板子；缺工具的行标 SKIP，SKIP 不算 PASS）
powershell -NoProfile -File scripts\offline_gate.ps1
```

> 上板回归一条命令：`powershell -NoProfile -File scripts\board_regress.ps1` —— 刷板 +
> **A 整环包络 / B PL 自主扫频 / C ETS 回归 / D 深存储真触发 / E BODE 跨模式 / G 常驻分派器 / H REC+DEEPWIN / I 预览包络走软核**共 **30 条判据**（`PASS (30 checks)`；A5+B4+C3+D5+E1+G3+**H3**+**I6**；需要**全量设备固件** `-Elf sw\build\v1\scope_v1_full.elf`；`-Only F` 另加整环真触发 3 条；`-SkipFrozen` 的产品门槛是 **A5+D5+G3+H3+I6 = 22 条**，用产品固件）。
> 需要板子与串口，位流/ELF 由脚本自己烧（**v1.16.0 要求 `core_v23` 三件套**；
> `board_regress.ps1` 的缺省值已切 `core_v23`，若你手上是旧脚本就显式传 `-Bit/-Ps7/-BitTag`）；**不进离线门禁**，理由见
> [`docs/上板记录_v1.md`](docs/上板记录_v1.md) §22.6。

证据与细节：[`docs/交付_v0.2.0.md`](docs/交付_v0.2.0.md)（交付结论）、
[`docs/上板记录_v1.md`](docs/上板记录_v1.md) §7（逐项实测数字、P1/P2 记录）、
[`diag/evidence/p1_20261129.md`](diag/evidence/p1_20261129.md)（P1 原始记录；抓包本体在
`artifacts/logs/`，未入库）。

---

## 真板证据（七份夹具，全部 0 FAIL）

| 夹具（`diag/fixtures/`） | PASS / SKIP | 本夹具 PASS 的判据（去重） |
|---|---|---|
| `real_20261129_150312` | 8 / 111 | #3 #7 #8 #10 |
| `real_20261129_153907` | 10 / 109 | #3 #7 #8 #10 #102 #103 |
| `real_20261129_181716` | 9 / 110 | #3 #5 #9 #16 #17 #18 #101 |
| `real_20261129_222209` | 16 / 103 | #2 #3 #5 #7 #9 #10 #11 #12 #13 #14 #16 #18 #101 |
| `real_20261129_221837` | 3 / 116 | #7 #21 |
| `real_20261129_222851` | 15 / 104 | #2 #3 #5 #7 #8 #9 #16 #17 #18 #101 #102 #103 |
| `real_20261129_235014` | 12 / 107 | #1 #3 #5 #9 #16 #18 #19 #20 #22 #101 |

复现一条（不需要板子）：

```powershell
python diag\accept.py --transport raw --replay-file diag\fixtures\real_20261129_235014.txt
```

分数是本次重放的 PASS 总数（同一条判据在批处理与 inline 组里可能各判一次）；
每份夹具另有一条 `#0` PLCHK 前置（不算档案 22 项）。19 项档案 PASS 的并集是
#1 #2 #3 #5 #7 #8 #9 #10 #11 #12 #13 #14 #16 #17 #18 #19 #20 #21 #22；
`#101`/`#102`/`#103` 是额外不变量。

---

## 目录结构

| 路径 | 内容 | 许可 |
|---|---|---|
| `rtl/` `board/` | SystemVerilog RTL、板级顶层、MMIO 寄存器、触发/采集/显示 | Apache-2.0 |
| `fpga/` | Vivado 构建脚本（`build_min.tcl`）、约束入口 | Apache-2.0 |
| `sw/` | PS 固件（C99，`sw/ps/` 下 `.c/.h/.ld/.S`）、串口命令层 | Apache-2.0 |
| `sim/` `msim/` `wave/` | testbench、ModelSim 运行目录、黄金波形 | Apache-2.0 |
| `tools/` | PC 侧工具：`scope_serial.py`（串口客户端）、`board_flash.py`（下载）等 | MIT |
| `diag/` | 诊断与验收：`accept.py`（22 项判据）、`reset_state.py`、`chk_timing.py` | MIT |
| `scripts/` | 运维脚本：`dev_env.ps1`（环境体检）、`backup.ps1`（异地备份）、`board_regress.ps1`（上板回归：刷板 + **30 条判据**，缺省已切 `core_v23` 三件套；旧脚本请显式传）、`offline_gate.ps1`（离线门禁 **47 项**）、`release.ps1`（打包，含 PC 安装包第二附件 `-PcInstaller`） | MIT |
| `docs/` | 寄存器表、协议、决策记录；**先看 [`docs/README.md`](docs/README.md)（文档索引）与 [`docs/QUICKSTART.md`](docs/QUICKSTART.md)（三条命令）**；`docs/_legacy_11-22/` 是上一版文档（**只读**）。提频/降延迟/ETS 的方案见 [`docs/计划_提频与降延迟_v2.md`](docs/计划_提频与降延迟_v2.md)（v1 是保守版，`计划_提频与降延迟_v1.md` 里的分频算术仍有效） | CC BY 4.0 |
| `syn/` `teach/` | 综合/教学材料 | Apache-2.0 |
| `artifacts/` | 构建产物（位流等），**不入库** | — |
| `.github/workflows/ci.yml` | Windows CI：自检 + `iverilog` 语法检查 | MIT |
| `LICENSE` `NOTICE` `LICENSES/` `THIRD_PARTY.md` `CONTRIBUTING.md` | 仓库治理 | — |

根目录的 `SPEC.md` 是唯一的接口契约（硬件事实 H1–H8、目录归属、代码约定）。

---

## 5 分钟上手

```powershell
# 1. 取代码
git clone <this-repo> ees331_scope2
cd ees331_scope2

# 2. 环境体检：python / iverilog / git / Vivado 在不在、什么版本
powershell -NoProfile -File scripts/dev_env.ps1
#   缺什么它会打印安装提示，不会自动装。Vivado 只有要生成位流时才必需。

# 3. 先备份再动手（-WhatIf 只演一遍，不写盘、不删文件）
powershell -NoProfile -File scripts/backup.ps1 -WhatIf
powershell -NoProfile -File scripts/backup.ps1 -Destination E:\backup\ees331_scope2
#   必须指向另一块盘；归档按时间戳保留最近 10 份（有 7-Zip 就出 .7z，
#   没有就退回 Compress-Archive / python zipfile 的 .zip）。

# 4. 上板：串口/JTAG 下载（板子接好后，先看它要执行什么）
python tools/board_flash.py --dry
python tools/board_flash.py

# 5. 自检（无硬件也能跑，全部返回 0 才算过）
python tools/scope_serial.py --selftest
python diag/accept.py --selftest
python diag/chk_timing.py --selftest
iverilog -g2012 -o nul board/rec_mmio.sv
```

### PC 上位机（Windows 安装包，无板也能试用）

Release 页的**第二个附件**是 Windows 安装包 `EES331-Scope-Setup-1.16.0-x64.exe`（附 `.sha256`，
**不进主 zip**；源码 `APP_VERSION="1.16.0"`，由 `scripts\build_scope_installer.ps1` 构建；
**40,777,380 B，sha256 `3ED89571…2284AD78`**）。装好后从开始菜单
打开「EES331 示波器」，选「模拟演示」即可无板看波形、拖游标、
算 FFT、导出 CSV / 截图；连板选「连接板卡 · USB-JTAG 与串口」，可勾选「FPGA 未配置时自动下载」
（软件检查 FPGA 的 `DONE`，确认未配置才经 XSDB 下位流 + ARM 固件）；「显示同步」把周期波形的
上升沿对齐画面起点；示波器页「包络预览（ENV 1）」**默认开**（桶级 min/max，预览 ≈22 fps；
包络帧下平均值/RMS/频率显示「—」，切频谱/测量前自动发 `ENV 0`；GUI 默认时基 2 ms ⇒ **NS=233**，
`core_v23` + 固件 1.16.0 下「包络引擎」应显示 `rv`——首版 `core_v22` 只接 NS 1024，会显示 `arm`，见 §39.4.5）。
「深记录」页做**触发记录/触发前后回看**：`REC <n> t` 非阻塞武装 → 每 ≈200 ms 轮询 `STAT rec=` →
done 后 `FMT 6 + CAP` 包络概览 + 触发竖线 → 视口缩放/平移防抖 100 ms 用 `DEEPWIN` 取原始样点
（底层包络带 + 上层折线双层渲染）；另有「连续触发记录」「取消武装」「导出当前视口」
「导出原始记录（慢，约 23 s）」；示波器页新增「**包络引擎**」状态标签（`rv`=软核·每帧与 ARM 核对 /
`arm`=ARM 回落 / `bad`=核对失败回落 / `—`，读 `STAT envrv=`）；仍可把 CSV+包络+窗口+抓包+截图+设置存进同一目录。
**老固件（fw<1.15 或 `REC` 回 404/501）自动回退**到原 `PRE+CAP` 流程并提示。
回放 `.bin` 抓包或连板（JTAG 邮箱 / PL UART）见
[`tools/windows/UserGuide.txt`](tools/windows/UserGuide.txt)；源码跑法 `python tools\scope_serial.py --sim`。
连板用的是交付产品固件（`fw=1.16.0`，**20 条命令**）：`RVLOAD`/`BODE`/`FEATX` 回 404，
`AWG`/`DAC` 保留；命令栏按板卡 `HELP` 的列表用，别假设那三条存在。

常用串口命令（`\n` 结尾，≤64 字节，回复以 `# ` 开头；下表按 `sw/ps/scope_v1.c` 的
`CMDS[]` 顺序共 **23 条**）：

> ★ **v1.12.0 起产品固件只有 20 条**：`RVLOAD` / `BODE` / `FEATX` 三条不在产品构建里
> （回 `# ERR 404 no_such_cmd (try HELP)`），**`AWG` / `DAC` 保留**（上板 D 段真触发判据
> 要用 `AWG 1 200 128 sq` 当"确定沿"激励）。**全量设备固件**（板级冻结区 B/C/E 回归、完整
> 23 条整跑）与**测试固件**（`-Host`，host 自测 **591 ok / 0 fail**，实际执行 599）仍是全 **23 条**。
> ★ `REC` / `DEEPWIN` 是 v1.15.0 新增的**两条**，插在 `PRE` 之后、`PROD` 之前
> （`HELP` 行序 = `CMDS[]` 顺序；`diag/accept.py` 的 `CMD_COUNT` 同值 23）。
> ★ v1.16.0 **没有改命令表**（仍是 23 / 产品 20）：预览包络走软核是同一批命令的内部实现变化，
> 观测量是 `STAT` 行尾新增的 `envrv=<none|arm|rv|bad>`（整行最后）。

| # | 命令 | 作用 |
|---|---|---|
| 1 | `HELP` | 列出命令表 |
| 2 | `VER` | fw/bit/xdc 版本三元组 |
| 3 | `STAT` | 一行给出全部状态（v1.15.0 起行尾多 `rec=<armed>/<warm>/<done>/<early>/<trig>`；**v1.16.0 起再追加 `envrv=<none|arm|rv|bad>`，是整行最后一个**） |
| 4 | `PLCHK` | PL 活着没：SYS_ID/SYS_VER + ADC 链 |
| 5 | `PLCLK` | FCLK0/SLCR 的 `clk/act/div/sel`（`+ TICK <ms>` 量窗口） |
| 6 | `RATE <1..256>` | 采样率分频 |
| 7 | `NS <16..1024>` | 每帧点数 |
| 8 | `ENV <0\|1>` | 预览包络（256 值 = 128 对 MIN-MAX，帧 525 B）；**v1.16.0 起 `NS∈[128,1024]` 时由软核 `task 4` 算（`k=step=NS/128`，只覆盖前 `128*step` 点）、ARM 逐桶核对/回落**（`STAT envrv=`：`rv`/`bad`/`arm`/`none`），`NS<128` 走 ARM |
| 9 | `CH <0\|1\|2>` | 输入通道 |
| 10 | `LVL <0..4095> [margin] [0\|1]` | 触发/报警电平 |
| 11 | `TRG [0\|1] [R\|F]` | 触发开关与边沿 |
| 12 | `CAP` | 按当前档取一帧 |
| 13 | `MEAS` | 窗内 min/max/vpp/mean |
| 14 | `FFT [128\|256\|512\|1024]` | 定点 FFT 峰值/THD |
| 15 | `PRE <0..127>` | 预触发 n 帧、连续出 n+1 帧（`0` = 等一次触发再取一帧；`FMT 4` 下是深存储的 pre = n×1024，`127` = **整环 131072**） |
| 16 | **`REC <0..127> [t] [w]`** | **（v1.15.0 新）** 武装一次深记录：默认**非阻塞**（立即回 `armed=1 pre=… post=1024 mode=… done=0 trig=0`、**不发帧**）；`t` = 等真硬件触发；`w` = 阻塞等到 done 并回一行 `armed=0 … done=1 n=… frames=… trig=… ms=… early=…`。需要 `RTL_CAPS.bit2 = DEEP_FEED`（`core_v21`）才支持非阻塞；老位流不带 `w` 回 `501 not_impl (nonblocking arm needs core_v21)`、带 `w` 退回"边排空边等"。`STOP` 可中止未 done 的武装 |
| 17 | **`DEEPWIN <start> <len>`** | **（v1.15.0 新）** 从**已冻结**的记录按窗回读：`0 ≤ start < n`、`16 ≤ len ≤ 8192`、`start+len ≤ n`；回 `⌈len/1024⌉` 帧（`FMT 1` LE16，最后一帧可部分）+ 收尾 `# DEEPWIN start=… len=… n=… frames=… first_seq=…`。窗口可平移反复读；没冻结回 `500`、老位流 `501` |
| 18 | `PROD <0\|1\|2>` | 连续出帧；`2` = 触发 + 块门控 |
| 19 | `DAC <0..255>` | 软件 DAC（清 `REC_DDS` 与使能） |
| 20 | `AWG <hz> [amp] [off] [shape]` | DDS 波形：`0-3` / `sin` / `tri` / `sq` / `saw`。**产品固件保留**（冻结区命令，不作产品承诺；但 D 段真触发判据靠它给确定沿） |
| 21 | `BODE [points]` / `BODE <n> auto` / `BODE auto` | 扫 AWG->FFT：ARM 路径点数 **4..256**（默认 12 点档案频点，扫频期间通道被占 ≈9.4 s）；**`auto` 子模式交给 PL 扫频器**（arm **≤5 ms 返回**、`BODE auto` 取表，不占命令通道；`a=` 只有幅值、没有相位）；**扫完交还软件 DAC**。**v1.12.0 起产品固件里没有 `BODE`（404）**，全量设备固件仍有 |
| 22 | `RVLOAD [deep\|dispatch\|hex…]` | **（产品固件 404）** 写 IROM 并启动 RV 软核。词源：无参 = 内置载入镜像（`FEATX` 要用它）、`deep` = 深包络镜像、**`dispatch` = 常驻分派器**（装一次之后换功能只写 `idx79` 任务字，见 [`docs/协议_v1.md`](docs/协议_v1.md) §2.5-20.1）、`hex…` = 自测。**`zip` 自 v1.4.1 退役**（回 `501` 并指路）。★ 全量设备固件仍有它，但 IROM 只有 **2048 字**（>2048 字的装载会回卷）⇒ **别当真装载通道用** |
| 23 | `FEATX` | **（产品固件 404）** 软核 10 项特征与 ARM 比对（打 mismatch）。**只在内置载入镜像（`featver=0x46540001`）下成立**：其它镜像下在写 IROM 之前就回 `501`（v1.4.1 起） |

> `STOP` = `PROD 0`、`EDGE` = `TRG`、`FMT` = `ENV` 是别名，不占 23 条名额（产品固件 20 条时也不占）。
> ★ `REC` 的 `t`/`w` 与 `PRE` 的预触发语义**互不影响**（`REC` 不读也不写 `g_pre`）；`DEEPWIN` 的
> `n` 从 `idx70 depth` 反推（0 = 满环 131072）。完整契约见 [`docs/协议_v1.md`](docs/协议_v1.md) §2.5-22/23。
> ★ `ENV 1` 的预览帧在 `NS∈[128,1024]`、非短帧、非 ETS/BODE 扫描、非 `PROD 2` 块门控且 `NS<1024`、
> tap 没被 RVZ/FEATX 占用、且位流带 `RTL_CAPS.bit5`（`core_v23`；`core_v22` 只认 k=0 → 回落）时才走软核；
> 其余情况**按契约回落 ARM 并如实报 `envrv=arm`**（不是错，见
> [`docs/协议_v1.md`](docs/协议_v1.md) §2.5-7 与 [`docs/交接_v1.16.0_与_后续计划.md`](docs/交接_v1.16.0_与_后续计划.md) §8）。

> `tools/`、`diag/`、`sw/` 下的脚本与固件由并行子任务产出；如果某个文件
> 还不存在，说明对应子任务尚未合入，CI 里这些步骤会自动跳过。

硬件红线（写代码前必须知道，细节见 `SPEC.md` §0）：
`ADC_CTL`(idx38) **绝不能写 `0x2`**；`REC_CH`(idx39) 无读回；`REC_DDS`(idx51)
非 0 时硬件接管 DAC（`AWG` 走的就是这条）；`dac_byte_eff`(idx58) 在 v1 位流里恒
`0xFF`，`core_e1` 起是引脚锁存的那一字节；开机标志放 OCM `0x1FFF0` 而不是 `.bss`。

---

## 许可

| 范围 | 许可 | 全文 |
|---|---|---|
| `rtl/` `board/` `fpga/` `sw/` | Apache License 2.0 | [`LICENSE`](LICENSE) |
| `tools/` `diag/` `scripts/` | MIT | [`LICENSES/MIT.txt`](LICENSES/MIT.txt) |
| `docs/` | CC BY 4.0 | [`LICENSES/CC-BY-4.0.txt`](LICENSES/CC-BY-4.0.txt) |

- 位流（`.bit`）由 AMD/Xilinx Vivado 生成，**受 AMD EULA 约束**，不属于上述
  开源许可；详见 [`NOTICE`](NOTICE) 第 2 节。
- 第三方组件：**有 4 处 vendored 代码**（`sw/coremark`、`sw/freertos`、`sw/ps/sdps`、
  `sim/wavedrom/vendor`）+ 若干"仅参考"项目，逐条见 [`THIRD_PARTY.md`](THIRD_PARTY.md)
  与 [`NOTICE`](NOTICE) 第 3 节。
- 贡献方式：DCO 签核（`git commit -s`），不用 CLA，见 [`CONTRIBUTING.md`](CONTRIBUTING.md)。

---

## 当前状态 —— **v1.16.0**

一条能用的示波器产品线（**v1.16.0 = v1.15.0 + 预览包络交给软核 `task 4`（`core_v23`，`NS∈[128,1024]`）+ ARM 每帧参考核对/回落 + PC 包络引擎显示**；
v1.15.0 = v1.14.1 + 深存储写使能解耦（`core_v21`）+ 固件 `REC`/`DEEPWIN` + PC 触发前后回看；
v1.14.1 = v1.14.0 + PC 上位机冷启动修复（位流/固件不变）；v1.14.0 = v1.13.0 + B 档删掉 ARM→DRAM 死路径（`core_v20`，功能零变化）；
v1.13.0 = v1.12.0 + M.3 `FEATX` 走任务字（`core_v19`）+ M.7 `PLCLK RT` + PC 安装包/GUI 联调 + T4c/M.5/M.6；
v1.12.0 = v1.11.0 + IROM 2048（`core_v18`）+ 产品固件裁冻结区 + T4b + T6 + M.4；
v1.11.0 = v1.10.0 + T3 存储收缩（`core_v17`）+ T4 仓库清理；
v1.10.0 = v1.9.0 + 撤 `RVLOAD`；v1.9.0 = v1.8.0 + 产品固件撤 RVZ；v1.8.0 = v1.7.0 + RVZ 冻结；
v1.7.0 = v1.6.0 + 上电即跑分派器 `core_v16`；v1.4.3 = v1.4.2 + ETS 自洽性闸门；
v1.3.2 = v1.3.0 + `core_v13`；v1.3.0 = v1.2.0 + P0-1/P2-5/J2-B；v1.2.0 = v1.1.0 + J2 阶段 A；
v1.1.0 = v1.0.0 + J1）：
采样/触发/测量/FFT/扫频/波形发生器 + ETS 放大视图 + 深存储 + PL 软核帧压缩 +
**J1 全深度 min/max 包络（现在真的能整环）** + **BODE 256 点（ARM 逐点扫 / PL 后台扫两种）**
+ **v1.4.0 的软核常驻（不停核换功能）** + **v1.15.0 的触发前后回看（`REC`/`DEEPWIN`）**
+ **v1.16.0 的预览包络软核计算（`ENV_TASK` / task 4，NS∈[128,1024]；ARM 逐桶核对与回落）** + 上位机可调参，
在三通道与两条串口上都有真板证据。
**产品报告见 [`docs/产品报告_v1.md`](docs/产品报告_v1.md)**；版本变更见 [`CHANGELOG.md`](CHANGELOG.md)；
下一轮入口见 [`docs/交接_v1.16.0_与_后续计划.md`](docs/交接_v1.16.0_与_后续计划.md)。

> ★ 下面这些条目写的是 **v1.3.x 时代的实测数字**（功能一个都没退：v1.4.x 只加不减），
> 其中"位流/固件身份、门禁条数、上板条数、`RVLOAD zip`、`rvz` 判据名"这几处已按
> **v1.16.0** 更新；要看 v1.4.x–v1.16.0 到底加了什么，看 [`CHANGELOG.md`](CHANGELOG.md) 的前几节。

- **22 项档案判据 19 项真板 PASS**；`#4 CALFS` / `#6 WIFI` 是 SPEC §3 契约黑名单（永远不做），
  `#15 幅频滚降` 在本硬件上物理不成立（环路里没有模拟低通，实测 100 Hz…20 kHz 全平）。
  额外三条不变量 `#101 cnt64l==cnt`、`#102 触发链路`、`#103 RATE 抽点` 全部 PASS。
- 位流 `artifacts/core_v23/.../impl_1/soc_min_wrapper.bit`（**v1.16.0 当前板上这颗**：
  `IROM_WORDS` **2048** / `DRAM_WORDS` **8192** 不变，含 W3+W4+W5A+W7 + `DEEP_FEED` + `ENV_TASK`；RTL 只改
  `board/rec_mmio.sv` 的 `RTL_CAPS` 核心号 22→23（`core_v22` 首次置 bit5 = `ENV_TASK`；`core_v23` 保持能力位只升核号），
  位流内容变化来自**重新生成的 1280 字分派器镜像**（task 4 支持 `NS∈[128,1024]`、`k=step`；dispatcher 74 + `body_env` 27 = 329 字），sha256
  `3F6AF6E17DD17DB073A5F8C025C5C4F25CFD17FA87B81BB537D60F5E9009542E`（4,045,691 B，2026-12-14 23:10:20 出位流），**WNS 1.667 / WHS 0.020 / 0 failing**，DRC 62 条全 Warning / 0 Error；
  表里的 WNS/WHS 已扣掉我们加的 UU（0.300/0.100），**真实余量 setup 1.967 / hold 0.120 ns**。时序门仍是
  **`WNS ≥ 0.30` 且 `WHS ≥ 0.00`**（= 真实 hold ≥0.10 ns，即"保留 100 ps 之后不许负"）。
  LUT **38,245**（71.89%）/ FF **30,464**（28.63%）/ BRAM **76.5** / DSP **15**；
  `RTL_CAPS` 核心号 23（`0x0000_173F`，**bit5 = `ENV_TASK`**；低 5 位 `1_1111` 与 bit2 `DEEP_FEED` 不变）。
  **迭代位流 `core_v22`**（首版，只 NS=1024；§39.4）：WNS 2.060 / WHS 0.027（真实 2.360/0.127）、
  LUT 38,252 / FF 30,464 / BRAM 76.5 / DSP 15（首跑 14/6 → 修 flags.bit0 + 接回环 → 20/20 + F 3/3 → GUI NS=233 → 换 `core_v23`）；
  `core_v21`（v1.15.0）WNS 1.825 / WHS 0.008（真实 2.125/0.108）、LUT 38,262 / FF 30,464；
  `core_v20`（v1.14.0/v1.14.1）WNS 1.309 / WHS 0.007（真实 1.609/0.107）、LUT 38,229 / FF 30,455；
  `core_v19`（v1.13.0）WNS 0.983 / WHS 0.026（真实 1.283/0.126）、BRAM 76.5；
  `core_v18`（v1.12.0）WNS 2.461 / WHS 0.025（真实 2.761/0.125）、BRAM 76.5
  （WNS 变化是布局布线波动 + 负载变化，不单独当优化指标）；`core_v17`（v1.11.0）WNS 1.846 / WHS 0.018、BRAM 82.5；
  `core_v16`（v1.7.0–v1.10.0）WNS 2.709 / WHS 0.026（真实 3.009/0.126）、BRAM 114.5；
  `core_v13`（v1.3.2）是 A1 深触发的位流；`core_v12`（2.108/0.017，真实 2.408/0.117）
  是 v1.3.0/v1.3.1 那颗；`core_v11`（0.631/0.026）是 v1.1.0/v1.2.0 共用那颗 —— 都只作历史对照
- 固件 **v1.16.0**（产品构建 `-ProdMin`）**`fw=1.16.0 bit=core_v23 xdc=v1`**，ELF sha256
  `E0B6EA31B834113C07BE608228116D92B0EF7092B547EAE45D21C3A698682896`（**210,668 B**，
  `text 44,932 / data 72 / bss 28,720`；OCM 余 **1,456 B**（4K 对齐）、`_sd_buf_size` **57,328 B**；`reproducible=yes`），
  **产品命令表 20 条**（本版不改命令表；`RVLOAD`/`BODE`/`FEATX` → `404 no_such_cmd`；`AWG`/`DAC` 保留；`REC`/`DEEPWIN` 在）；
  host 自测 **591 ok / 0 fail**（实际执行 599，行首口径同旧 536/574）
- 全量设备固件（**不随 Release 交付**，只给板级冻结区 B/C/E、完整 23 条整跑与 `FEATX` 用）：
  `sw\build\v1\scope_v1_full.elf`，sha256
  `CCE8AEBCF1E477F896C98FA13897EBAA9ED2D80261CDDEE8D8BD537B305ED66A`
  （**241,652 B**，`text 58,508 / data 72 / bss 39,720`；OCM 余 **632 B**（4K 对齐）、`_sd_buf_size` 32,752 B），23 条命令。
  ★ 它的 `RVLOAD` 在 IROM 2048 下**不能当真装载通道**（>2048 字会回卷）。
- 测试固件（`-Host`，23 条全量，`sw\build\v1\scope_host_test.exe` 391,680 B，
  sha256 `1CBD1A6E236271DD7A51AE12239E0AD81AE45017D35031590CCA1F08039023F3`）：
  host 自测 **591 ok / 0 fail**（实际执行 599；与上面同一组判据，逐位保留）
- **PC 上位机 1.16.0**（`APP_VERSION="1.16.0"`）：Release **第二附件**
`EES331-Scope-Setup-1.16.0-x64.exe`（+ `.sha256`；**不进主 zip**，由
`scripts\build_scope_installer.ps1` 构建，**40,777,380 B，sha256 `3ED89571…2284AD78`**）；
  装完选「模拟演示」即可无板看波形/导出。源码跑法 `python tools\scope_serial.py --sim`；无人值守发命令
  `--auto-cmd`。GUI 本版改动：示波器页新增「**包络引擎**」状态标签（`rv`=软核·每帧与 ARM 核对 /
  `arm`=ARM 回落 / `bad`=核对失败回落 / `—`，读 `STAT envrv=`；截图
  `artifacts/demo/chk_env_engine_{rv,arm,bad}.png`）。**本版未再改**（安装包仍有效）；真板 GUI 默认时基
  2 ms ⇒ **NS=233**，`core_v23` + 固件 1.16.0 下预览包络应显示 `rv`（首版 `core_v22` 会 `arm`，§39.4.5）。
  **未代码签名**（SmartScreen 会提示未知发布者）。
  本版 GUI 自测：`tools/test_scope_instrument.py` **14/14**、`tools/gui_smoke.py` **108/108**、
  无头驱动 demo **46/46** / board **26/26** / legacy **6/6** / replay **4/4** / replay_saved **2/2**
  （脚本在 `artifacts/gui_check/`，**不进** 47 项离线门禁）。
- **v1.4.1 只改了固件/工具（位流一个字节没变）**：RVZ 也走任务字（`rv_img_zip_mode()` 的
  2 号模式：arm → 这一帧弹完 → 写 `idx79` → 等 ACK done）、**`RVLOAD zip` 退役**（回 501 指路，
  一次腾 5,120 B OCM ⇒ `_irq_stack_top` 0x19CA0→0x18AF0、真实余量 864 B→**1,296 B**）、
  `STAT denv=` 三态（`none`/`img`/**`dispatch`**）、`FEATX` 前置判据（错的镜像下 501 且不写 IROM）；
  另外新增 `tools/verify_rvz.py`（FMT 3 帧的独立解码判据），`board_regress` 段 G 4→**6** 条
- 固件 **v1.4.1 / 21 条命令 = 当时的契约上限**（产品构建现在只 20 条（v1.12.0–v1.14.x 是 18 条），
  全量设备/测试构建仍 **23 条**（v1.15.0 起；此前 21 条）；含 `CH`/`MEAS`/`FFT`/`BODE`/`RVLOAD`/`FEATX`；J1 的 `FMT 6`、
  `BODE` 的点数与 `auto` 子模式都只是参数值，不占命令），**`fw=1.4.1 bit=core_v15 xdc=v1`**
  （ELF sha256 `2A04D56F0C59EFA0D67847DFB03FE9E13C18862F2AAA3282E969B103EC8A7472`，
  `text 55,840 / data 76 / bss 46,480`），host 自测 485 ok / 0 FAIL（v1.4.1 当时）
- **P0-1 判据修正（v1.3.0 最值钱的一处，v1.4.1 又扩了一档）**：`rvz` 判据从"只看位流有没有 W7"
  改成三态 `NONE`/`NOIMG`/`READY`；v1.4.1 起这个函数叫 **`rv_img_zip_mode()`**
  （`0` = 压不了 / `1` = 内置 zip 镜像自轮询 `idx32` / `2` = 常驻分派器投 `task 1`，还要 `RTL_CAPS.bit4`）。
  装 `RVLOAD deep` 之后 `STAT rvz=skip` 且 **`rvzs=0`** —— tap 一次都不武装，每帧不再白等
  222 ms；`BODE 128` 在 **25 s 窗口内**正常回包（这条链在 BODE 补丁之前要 ≈57 s）。
  `RVLOAD` 每条出口统一清缓存（含失败路径）
- **P2-5：`PRE` 0..127（131072 整环）**：`pre = 1024×k`，`PRE 127` ⇒ pre 130048 + post 1024
  = **131072**；`deep_capture()` 的等 done 超时改成 `500 + 2×(n×1000/fs)`（n=131072 ⇒ 2.75 s，
  旧的 500 ms 必然超时）。实测 `# DEEP n=131072 frames=128` +
  `# DEEP_ENV buckets=1024 n=131072 groups=128 min=573 max=2671`，`tools/verify_deep_env.py`
  逐桶 **1024/1024 完全相等**；代价是回读 128 帧 ≈**23 s** @115200
- **J1 全深度 min/max 包络**（`FMT 6`）：软核扫**已冻结**的记录区（`n` 点，按 1024 个桶算 min/max，
  写 4 KB 结果区），ARM 读出后发 **2 帧 ENV**（每帧 512 对，2061 B）+ 一行 `# DEEP_ENV`。
  前置：先 `RVLOAD deep` 装镜像（`featver=0x46540002`，没装 ⇒ `501`），再 `PRE n` + `FMT 4` + `CAP`
  冻结一帧（`done=0` 时 `FMT 6` 直接 `500`，不许扫正在写的环）；`n` 必须是 1024 的倍数。
  v1.1.0 实测 **n=3072（G=3）** 与 **n=9216（G=9，`PRE 8` 的最大记录）**；v1.3.0 补上
  **n=131072 整环**（见上一条）。失败码 `501`（无镜像/无 DP 窗口）、`503 deepenv_timeout`、
  `503 deep_timeout`（深存储本身没录满）、`500 hw_fail`（cfg_err / 结果区溢出 / depth 不合法）
- **J2 阶段 A：`BODE` 点数 4..256**（纯固件）：`n=12` 走档案那 12 个频点，`n>12` 走
  Q16 等比频点；**回包格式一个字没改**（还是三行），256 点实测 **2497 / 2971 / 13 B**、`done=1`。
  板上逐档量过：128/160/192/224/256 = **4.72 / 5.89 / 7.07 / 8.24 / 9.42 s**（36.8 ms/点，逐点
  `wdt_feed()`）。**ARM 扫 256 点仍会占住约 9.4 s**（`fn_bode()` 里出不来）；要"不占通道"用下面的 `auto`
- **J2 阶段 B：`BODE <n> auto` / `BODE auto`（新位流才有的能力）**：PL 扫频器
  `board/bode_eng.sv` 占 **`idx72..78`**（PS 专页，软核到不了）。`BODE 256 auto` 写描述字
  **≤5 ms 返回**，PL 自己扫 256 点（settle 1 ms + 抓 1024 点算 min/max，写 256×16 表）；
  `BODE auto` 取表发三行。实测 `# OK BODE auto n=256 f0=100 ratio_q16=0x0001055f armed=1` →
  `# BODE n=256 f=…` / `# BODE a=3095,3094,…` / `# BODE done=1`。`a=` 是 **12 位 ADC 码值**，
  与 `MEAS vpp` 同量纲；**没有相位**（第 2 行只有 `a=`，`re=/im=` 仍走 ARM 路径）。
  `ndone` 8 位在 n=256 时饱和到 255：`STAT bauto=2/255/256` 是正常完成，
  **判完成看 `done` + `BODE_N`，不看 `ndone==n`**；与取帧抢 FIFO 时置 `pop_err` 收工
- 门禁 `scripts\offline_gate.ps1` **47 项**（v1.4.2 加了 `check_ps1`、`analyze_ets_period --selftest`
  与 `tb_bus` 三套；v1.4.1 加了 `verify_rvz --selftest`；v1.3.2 加了
  `tb_deep_trigopen`、`tb_rv_task` 与两个判据自检；此前是 `tb_rv_deep_prog` 112 pass、
  `tb_bode_eng` 13 pass；**v1.16.0 起 `tb_rv_dispatch_prog` 81→100→116 pass**（task 4 的 step=4/1、k=0/9 新判据），
  `tb_rv_task` 7 pass、`tb_deep_trigopen` 9 pass，项数仍是 47、TB 仍 **17 套**）、
  `diag/test_raw_replay.py` 32 项、
  `tools/gui_smoke.py` **108** 项、`tools/scope_serial.py --selftest` **39** 项、
  `tools/protocol.py`（自测，含 FMT 5 + 三条坏帧禁令）与
  `tools/plot_capture.py --selftest`（**17 项**）
- 真板夹具 **9 份**（8 份 boot-script + 1 份**交互式** `live_20261130_104518`，18 PASS / 0 FAIL）

### ✅ 已验证（真板证据）

| 项 | 证据（原文/数字） |
|---|---|
| 时基 | `fshw == fclk/312`：`fclk=36,324,338`、`fshw=116,424`；`RATE 1 104` ⇒ 349.3 kSa/s（`PLCLK TICK 1000` 的 ADC_CNT 差分同值） |
| 三通道 | `CH 0/1/2` 切换 + 回读自证 `rb41=0x21A0 rb49=0x0C04`；第二条串口 PS UART0→EMIO→A16/A17 已实现（**外部 dongle 线测未做**） |
| 触发/命令 | `PROD 0/STOP` 之后取帧自愈；`PLCHK` 的 `trig=/tcnt=` 补齐硬件触发链路证据；`BODE 12` 出 12 个频点（`n=12` 走档案表） |
| BODE 256 点（ARM） | `BODE 256` 三行 **2497 / 2971 / 13 B** + `done=1`，整条 **9.42 s**（128→256 五档 4.72/5.89/7.07/8.24/9.42 s）；v1.2.0 修掉每帧白等 W7 tap 222 ms（**修前同一个 128 点命令 65.8 s**）；期间与之后 `STAT rvz=skip`、后续命令照常（上板记录 §20） |
| BODE auto（PL） | `# OK BODE auto n=256 f0=100 ratio_q16=0x0001055f armed=1` → `# BODE n=256 f=…` / `# BODE a=3095,3094,…` / `# BODE done=1`；`a=` 是 **12 位 ADC 码值**（与 `MEAS vpp` 同量纲）、**无相位**；arm **≤5 ms 返回**；`STAT bauto=2/255/256`（`ndone` 8 位在 n=256 饱和）判完成看 `done`+`BODE_N`；**扫完表后固件 `awg_off()` 交还软件 DAC**（`idx22.en=0`+`idx51=0`，上板记录 §21.4 / §22.2） |
| P0-1 `rvz` 三态 | `RVLOAD deep` 后 `featver=0x46540002`、`STAT rvz=skip` 且 **`rvzs=0`**（tap 一次都没武装）；`BODE 128` 在 **25 s 窗口内**正常回包（这条链在 BODE 补丁之前 ≈57 s，上板记录 §21.2） |
| 整环深存储 | `PRE 127` → `# DEEP n=131072 frames=128` → `# DEEP_ENV buckets=1024 n=131072 groups=128 min=573 max=2671`；`tools/verify_deep_env.py` 同一份冻结记录**逐桶 1024/1024 完全相等**；回读 128 帧 ≈23 s @115200（上板记录 §21.3） |
| 帧型 | `FMT 1/2/3/4/5/6` 全部上线：`FMT 3` 真板 `rvz=ok`（帧 `flags=0x10`(RVZ)，协议解码 1024 点；v1.4.1 起分派器下也走这条 = `task 1`）、`FMT 4` `# DEEP n=3072 frames=3`、`FMT 5` `period_bins=1024 zero=2 rms=18…24`、`FMT 6` 见下一行 |
| J1 全深度包络 | `FMT 6`：先 `RVLOAD deep`（`featver=0x46540002`）+ `PRE n`/`FMT 4`/`CAP` 冻结一帧，再 `FMT 6` 出 **2 帧 ENV**（512 对/帧，2061 B）+ `# DEEP_ENV`；实测 **n=3072（G=3）**、**n=9216（G=9）** 与 **n=131072（整环）** 三种深度，`tools/verify_deep_env.py` 用同一份冻结记录**逐桶比对 1024/1024 桶完全相等** |
| W7 软核压缩 | `RVLOAD dispatch`（`task 1`）产出同一份流：v1.4.1 实测 `STAT rvz=ok rvzn=228 rvzc=7783b8f1 rvzf=445`（912 B / 44.5%），`tools/verify_rvz.py` 独立解码 1024 点；v2 流头 `52 5A 02 40`；29 kHz 三角 1608 B、稀疏折点 448 B、1 kHz 自环 1068 B（`RVLOAD zip` 自 v1.4.1 退役） |
| 快档串口 | 28 个候选速率逐一试读，**只有 `--baud 1843200` 能读出 `# VER/# PLCHK/# STAT`**；`--fast` = 同义 |

### ⚠️ 未达标（有数、有原因，**不是** PASS）

| 项 | 实测 | 原因（已定位） |
|---|---|---|
| `FMT 3` 压缩比（目标 ≤800 B） | 真板自环 **1068 B**（2:1）、最差 **1608 B** | **信息量下限 ≈640 B**：8 位 DAC 量化把二阶差分抬到 ±30…60，参考编码器算同一帧也是 1048–1060 B；块 16 + 逃逸只把最差档从 1832 压到 1608（−12%），1 kHz 档几乎不动（+0.4%） |
| `FMT 3` 一定更小 | **不成立** | 白噪声 1621 B（v2）/ 1845 B（v1）、`BODE` 过渡 1704 B，都 > `FMT 2` 的 **1549 B** ⇒ 固件 v1.0.0 起按 **min** 选档，自动回落 `FMT 2` |
| 单帧端到端 ≤5 ms | 现在 **10–13.5 ms** | 传输已够（@1.8432 M 下 921 B 才 ≤5 ms），**采集窗口 8.85 ms** 是瓶颈 ⇒ 要 W3 的 100 MHz 域（1.07 ms，**未做**） |
| ETS 形状 | 与理想三角残差 **≈15%**（395 码） | `rms=` 只量相邻 bin 差分（18…24 码，1.1%）；平台/台阶是确定性形状偏差，根因未定位（上板记录 §17.7） |

### ⛔ 未做（明确不在 v1.3.1 里）

- **`BODE auto` 的相位表**：PL 每点只算时域 `max−min`，`re=/im=` 仍只有 ARM 路径
  `BODE <n>`（128 点 FFT）。要"256 点幅相表"得在 PL 里加 FFT 或回传原始样本，不在本版；
  `a=`/`f=` 的数值也没有参考仪器做逐点比对（只验了量纲与回包形态）。
- **J3 监护/自恢复**（看 `PLSEQ`/短帧、异常发 `fault`）、**R5 的完整 AWG 打拍重构**（本版只做了
  lite：`awg_dds` 两级流水）、**`R2/R3/R9/R14` 四笔正确性债务**（软核读口扩展、WSTRB、
  4 KB 窗别名、IROM 异步复位）—— 都在 v1.1 计划里，v1.3.0/v1.3.1 一笔没还。
- **W3 的 100 MHz 快速时钟域**（做完才谈单帧 ≤5 ms）、**W5B 随机 ETS/TDC 时间戳**（台架没有
  >Nyquist 信号源）、**W6 换介质**（UART 已够 50 fps，不值得立项）。
- `#4 CALFS` / `#6 WIFI`：SPEC §3 契约黑名单；`#15 幅频滚降`：缺模拟低通，本硬件物理不成立。
- **整环的回读代价**：`PRE 127` + `FMT 4` 要回 128 帧 ≈23 s，期间命令通道被占；"边录边看图"
  要等深存储窗口读，不在本版。
- **外部 USB-TTL dongle 的线测**（第二条串口只做了自证）；**CI 尚未在 GitHub 上真跑**；
  B17/B15 未单独量线；CP2103 不枚举（从未枚举成功）。

### 预览包络走软核（v1.16.0）的边界

| # | 边界 | 表现 | 判断/绕开 |
|---|---|---|---|
| 1 | **`NS∈[128,1024]` 走软核；`NS<128`、短帧、非预览命令不启用** | `NS 128..1024` 投 `task 4`（`k=step=NS/128`；`NS` 与 `128*step` 不必相等，尾部丢弃）；`NS<128`（`env_build` 复制语义）、短帧、`MEAS`/`FFT`/`BODE`/`ETS`/深存储都走 ARM | `STAT envrv=`：`NS 1024/512/233` 应 `rv`（I.1–I.3）、`NS 64` 应 `arm`（I.4）、`ENV 0` 后 `none`（I.5） |
| 2 | **老位流（`core_v21` 及以前无 bit5）零额外 MMIO；`core_v22`（只认 k=0）收到 `k=step` 回 err** | 前者读一次 `RTL_CAPS` 就判不可用、不写 tap/task；后者按普通失败清握手、回 ARM 参考；`envrv=arm`（老固件连 `envrv=` 都没有） | 先看 `VER`/`RTL_CAPS`；要 `envrv=rv` 必须换 `core_v23` + 固件 1.16.0（NS∈[128,1024] 那版） |
| 3 | **开发构建里 RVZ/FEATX 优先占 tap；ETS/BODE 扫描中；`PROD 2` 块门控且 `NS<1024`** | 这一帧 ENV 按契约让路回 ARM（`envrv=arm`）；产品构建整条 RVZ 路径不编，不受影响 | 看 `envrv=`；`FEATX`/`FMT 3` 与 `ENV 1` 同时用、ETS/BODE 扫描中、`PROD 2`+`NS<1024` 的回落是**设计行为** |
| 4 | **软核失败/超时/未发布/pad 失败不让预览挂死** | 50 ms quiet 超时（等待里喂狗）；失败路径照常发 ARM 参考帧（525 B 或 CSV 包络，字节完整）、`envrv=arm`；下一帧清握手后软核恢复即回 `rv` | 抓包里按 `STAT envrv=` 判；`bad` 只表示"软核发布了但与参考不等"——此时发的是 **ARM 参考**，不是错值 |
| 5 | **`FMT 6`（深包络，task 2）保持现状** | `FMT 6` 仍走 `deep_env_capture()`（131072→1024 桶），不发预览包络帧、不改 `envrv` | 两条路互不影响；深包络仍要 `PRE n`+`FMT 4`+`CAP` 冻结一帧 |
| 6 | **全量固件 OCM 余量 632 B（4K 对齐）** | 全量设备固件再加静态缓冲的余地很小 | 链接脚本 ASSERT 兜底；要加缓冲先看 `scope_v1*.map`；产品固件余 **1,456 B**（4K 对齐） |
| 7 | **老固件（≤1.15.0）的 ENV 预览帧缺 `flags.bit0`**（v1.16.0 已修） | 老固件发的 ENV 帧 525 B/CRC 都对，但 `flags` 没置 ENV 位；I 段判据与读帧 flags 的工具会如实报缺位 | 要正确 ENV 标志 / I 段就 fw 1.16.0；PC 1.16.0 连老固件仍可用（`STAT` 无 `envrv=` 时「包络引擎」标签显示 `—`） |
| 8 | **`core_v22` 已被 `core_v23` 取代**（只支持 NS=1024；迭代） | 拿 `core_v22` 跑 I 段：NS 512/233 会回落 `arm`，I.2/I.3 如实红；NS 1024 也因 `k=step` 被拒（err）回落 `arm` | 交付/验收只认 `core_v23`；`core_v22` 的 20/20 + F 3/3 只作 §39.4 迭代记录 |

### 已知限制（组 6 的五条物理限制，写代码前必须知道）

| # | 限制 | 量/后果 | 规避 |
|---|---|---|---|
| 1 | **没有抗混叠低通** | Nyquist 只到 **58.2 kHz**（312 档）/ **175 kHz**（`RATE 1 104` 档），>Nyquist 的信号会**混叠**到低频；`RATE` 是纯抽取（无 FIR） | 输入先外部低通；或把 `RATE` 降到信号 ≤fs/2 的档；看包络用 `ENV 1` |
| 2 | **ETS 只对 AWG 自产信号成立**，且**只有 spp=4.000** 时"一屏一周期" | 外部信号相位不可编程 ⇒ `awg=0`，图只能当预览；`spp≠4` 时 `period_bins≈1024×spp/4`；且 `p=4` 只当 `hz == fshw/(2*div)` 为整数时成立（不变式） | 用 `AWG 29107`（312 档，= `STAT` 里 `fshw/4` 的整数部分）；104 档同理取该档 `fshw/4` 的整数部分，**别写死**（写死 `AWG 29106` 会落到 fine 档：`p=1`、`period_bins=512`） |
| 3 | **三路是轮询，不是同时采样** | 相邻通道时偏 **≈2.86 µs**、每路刷新 **≈8.59 µs** | 跨通道比相位要先扣 2.86 µs；要同时性只能上多 ADC（不在本板） |
| 4 | **`FMT 3` 可能比 `FMT 2` 更大** | 白噪声 1621 B > 1549 B；过渡帧 1704 B | 固件已按 min 选档（v1.0.0）；上位机别假设"`flags.bit4=1` 一定更短" |
| 5 | **速率/时基五小条** | ①`period` 下限 **104**（<104 读到重复样本）②`fsbad` 只比"每样本拍数"比值，**检不出整体时钟偏慢** ③`cnt` 回绕 **10.25 h**（312 档）/ **3.42 h**（`RATE 1 104`）④`ovf=` 是上电起粘滞位，开机很快即 1 属正常 ⑤`gap=` 在 `PRE` 连发期间不可信 | 每 <3.4 h 读一次 `STAT`；判溢出前先 `GCTL.RESET`；判时基用 `PLCLK fclk_m=` |
