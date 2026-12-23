# 变更记录

格式参考 [Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)，版本号从 `0.1.0`
重建基线起算。每个版本单列"未做"，避免把 SKIP 当成 PASS。

## 固件与上位机 v1.19.0

- 实时频谱由 ARM 从同一采集窗口计算。打开频谱后按需回传，波形继续回传测量包络。
- 单次捕获或停止后支持读取板上最近一帧的频谱。模拟、回放与旧固件的本地分析保持可用。

## 上位机 v1.18.3

- Windows 程序和安装包使用浅色示波器图标，重打安装包并更新下载入口。交付文件、校验值和验收结果见[最终交付](docs/结项_最终交付.md)。
- 保留 v1.18.2 的浅色工作区、原始样点 FFT、历史浏览模式和团队页。配套 v1.18.0 固件连接后默认使用同帧测量包络，原始采集为显式选择。
- 从仍在采集的板卡重新连接时先结束上一会话的采集。已连接时读取版本与状态会保留当前预览模式。
- 深记录以新采集配置确认后的采样率标注时间轴。

## [PC v1.17.2] - 2026-12-15

- 修复「包络引擎」状态在时基变化后不刷新：预览期间按 0.8 秒限流周期补查 `STAT`，`NS<128` 回落 `arm`、`bad` 恢复和首帧未算完都会自动跟上；未知 `envrv` 的 tooltip 明确提示无法识别。未改固件、位流或协议。
- 上位机 `APP_VERSION="1.17.2"`，安装包 `EES331-Scope-Setup-1.17.2-x64.exe`（40,807,308 B，sha256 `fde34033…e20c345d`，同名 `.sha256` 旁文件在 `dist\`）。
- 验证：`test_scope_instrument.py` 17/17、`gui_smoke.py` 108/108、`scope_serial.py --selftest` 42 项、真板 GUI 12 ok / 0 fail；真板时基切换 `rv -> arm -> rv` 4 ok / 0 fail。

## [PC v1.17.1] - 2026-12-15

- 历史页按上位机运行秒数定位帧，缩小后显示同通道相邻帧，空白区不连线。
- 深记录显示模拟触发时刻或真板轮询估计区间，保留触发相对时间轴，保存时间信息到记录和视口元数据。
- 未改固件或硬件。板端未提供触发时间戳，未接板复测。

## [PC v1.17.0] - 2026-12-15

- 重排示波器工具栏、波形、测量和通信状态区。原有去直流读数标为「交流 RMS」。
- 增加 100 ms、1 s、无限余辉和彩色密度。密度按显示帧累计，包络帧仅表示每桶极值范围。
- 滚轮横向缩放，Ctrl + 滚轮纵向缩放，左键平移，双击复位。缩放仅影响显示。
- 缓存最近 500 帧，支持快照浏览和 10 帧/秒回放。修复抓包内 STOP 回执提前暂停文件回放的问题。
- 底栏显示接收和绘制帧率、读取吞吐量、坏帧、CRC 错误与序号跳变。桌面测试改用独立设置。
- 未做硬件、固件或协议变更。验证使用模拟信号、模拟设备和已有真板抓包，未连接实物复测。

## [v1.16.0] - 2026-12-14

**预览包络（`ENV 1`）改由软核常驻分派器 `task 4` 计算（终版位流 `core_v23`，`NS∈[128,1024]`）+ ARM 每帧参考核对/回落（固件 1.16.0 + PC 1.16.0）。**
`RTL_CAPS` 核心号 **22→23**、整字 **`0x0000_173F`**（`core_v22` 首次置 bit5 = `ENV_TASK`；
`core_v23` 保持能力位、只升核号；低 5 位 `1_1111`、bit2 `DEEP_FEED` 不变；RTL 只改 `RTL_CAPS` 一行常量）。
位流内容变化来自**重新生成的 1280 字分派器镜像**：task 4 支持 **`NS∈[128,1024]`**，
任务字 **`k = step = NS/128`（1..8）**；`dispatcher` 71→**74** + zip 120 + deep 30 + featx 78 +
`body_env` 28→**27** = **329 字**；body 只读冻结 tap 的**前 `128*step` 个样本**，每 `step` 点一桶（128 桶）、
尾部丢弃（与 ARM `env_build()` 的 `step=n/128` 逐桶相等）；**`NS<128` 回落 ARM**。
固件 1.16.0 在预览帧上：清残留（`idx30=0`）→ arm tap → `fifo_drain(NS)` → **pad 弹掉 `1024−NS` 个样本让 tap 冻结**
→ 投 `task 4`（`k=step`）→ 等 ACK done（quiet、50 ms）→ 读 128 字结果（`(max<<16)|min`）→ 与 ARM
`env_build()` 参考**逐桶核对**：相等→发软核结果（`envrv=rv`）、不等→发参考并报 `bad`、
不可用/失败/超时/老位流/首版 `core_v22`/`NS<128`/短帧/RVZ·FEATX 占 tap/ETS·BODE 扫描→发参考并报 `arm`；
`ENV 0` 置 `none`；`STAT` 行尾追加 **`envrv=<none|arm|rv|bad>`**（整行最后）。
**老位流（无 bit5）零额外 MMIO、直接回落 ARM**；`MEAS`/`FFT`/`BODE`/`ETS`/深存储等**非预览**调用
不 arm tap / 不投 task 4 / 不改 `envrv`；`FMT 6`（深包络 task 2）**保持现状**。
**PC 1.16.0** 新增「包络引擎」状态标签（`rv` = 软核·每帧与 ARM 核对 / `arm` = ARM 回落 /
`bad` = 核对失败回落 / `—`），截图 `artifacts/demo/chk_env_engine_{rv,arm,bad}.png`；本版未再改，
安装包 `EES331-Scope-Setup-1.16.0-x64.exe`（40,777,380 B / `3ED89571…2284AD78`）仍有效。
**判据**：离线门禁 **47 项**（TB **17 套**；`tb_rv_dispatch_prog` 81→100→**116 pass**、`tb_rv_task` 7、
`tb_deep_trigopen` 9）、host 自测 **591 ok / 0 fail**（实际执行 599；v1.15.0 是 536）、
上板默认 **30 条**（`-SkipFrozen` 产品门槛 **22 条** = A5+D5+G3+H3+**I6**、`-Only F` 3 条；
新增 **I 段 6 条**：NS 1024/512/233→`rv`、NS 64→`arm`、`ENV 0`→`none`、多帧→`rv`；
判据本体 `diag/verify_env_rv.py`）。
**上板迭代**（详见 [`docs/上板记录_v1.md`](docs/上板记录_v1.md) **§39.4**）：首版 `core_v22`（只 NS=1024）
首跑 **14/6** → 修 ENV `flags.bit0` + 接回 DAC→AD11 回环 → **20/20 + F 3/3** → 真板 GUI 联调发现默认
时基 **NS=233** → 扩 NS + `core_v23` → 最终 **22/22 + F 3/3**（原文 §39.4.6）；**默认 30 条整跑未跑**。

### 修复

- **（自 v0.1.0-rebuild 起）`ENV 1` 预览包络帧从未置 `flags.bit0`（ENV）**：`frame_bin_env()` 原样写
  flags，而预览分支只传 TRIG/OVF ⇒ **256 个交错 MIN/MAX 被标成普通 256 点 LE16 帧**
  （帧长同为 525 B，长度/CRC 全对，只有这一位错）。v1.15 的 22 fps「包络预览」实际发的就是这种帧
  —— 当时真板 GUI 检查只看勾选状态、没看帧 flags，所以漏到了 v1.16.0 的首轮上板才被
  **I 段**（`diag/verify_env_rv.py`）抓住。v1.16.0 **修掉**：预览分支 `flags | SCOPE_FLAG_ENV`；
  host `henv_frame_eq()` 与 W5A 回落判据都加上"**必须置 ENV 位**"。修后 I 段通过
  （`CAP×3 + PRE 2` 5 帧全部 `rv`、每组 STAT `envrv=rv`；NS 512→`arm`、`ENV 0`→`none`；
  ENV 帧 525 B/128 对合法）。**首跑 14/6 的另 3 条红（D.2/D.3/H.3）= 硬件回环没接，不是代码回归**：
  `DAC 0`/`DAC 255` 下 ADC 三路 CH 都读到 ~1600 的悬空噪声；回环接回（`DAC 0→ADC≈5`、`DAC 255→ADC≈3133`）
  后重跑 **D.2/D.3/H.3 全过**。
- **首版 task 4 写死 NS=1024（GUI 默认时基 NS=233 用不上软核）**：真板 GUI 联调（首次失败现场；同名日志已被终版 12/0 重跑覆盖）
  11 ok / 1 fail —— 预览包络期望 `envrv=rv`、实际 `arm`；GUI 默认时基 `0.2 ms/div × 10 = 2 ms` ⇒
  NS≈233（不是 1024），首版 `g_ns==1024` 才启用 softcore ⇒ 真板 GUI 预览一律回落 ARM。
  v1.16.0 **修掉**：task 4 支持 **`NS∈[128,1024]`**（`k=step=NS/128` 1..8；`NS<128` 回落 ARM）、
  固件 `env_pad_to_tap()` pad 到 1024、`core_v23` 重出位流；I 段扩到 6 条并加入 **NS=233**（I.3）与
  **NS=64**（I.4）；PC 1.16.0 无需改动。

### 变更

- **`board/rec_mmio.sv`**：`RTL_CAPS` 核心号 **22→23** ⇒ 整字 **`0x0000_173F`**
  （`{16'h0000, 8'd23, 3'b001, 5'b1_1111}`；低 5 位 `1_1111`、bit4、bit5 一个没变；bit2 仍是 `DEEP_FEED`）。
  **RTL 只改这一行常量**。位号固件侧定死 `RTL_CAP_ENV_TASK = 0x20`（**不要改位号**）。
- **`sim/gen_rv_dispatch.py` / `sim/prog_dispatch.hex` / `sw/ps/rv_dispatch_prog.h`**：task 4 支持
  任意 `NS∈[128,1024]`：`dispatcher` 71→**74** 字（`k=step` 校验 1..8、`k=0` 或 `k>8` ⇒ ACK err 不跑体、
  `step` 送进 **s4**）+ zip 120 + deep 30 + featx 78 + **`body_env` 28→27** = **329 字**
  （全部 < word 1024，CRC 表 1024..1279 不变；仍是 1280 字镜像）。body：`s4=step`；先写 `idx28=0`
  取帧（`tap_ready=1` 才受理）→ 读 `idx26/27` 的 tap（`v = data >> 4`）→ 桶 p = `[p*step, p*step+step)`、
  128 桶、**只读前 `128*step` 个样本（尾部丢弃）** → `(max<<16)|min` 逐字写 `idx29` ×128 → 写 `idx30=128`
  发布。`RV_TASK_ENV 0x0004U` / `RV_ENV_ITEMS 128U` / `RV_ENV_STEP_MAX 8U`；
  `gen_rv_dispatch.py --selftest` 的 step=8/4/1、k=0/9 用例全过。
- **`sw/ps/scope_v1.c` / `scope_v1.h`**：预览包络走 task 4（方案 A）+ NS 泛化 + ARM 参考核对/回落：
  - 启用条件：`ENV 1` ∧ `NS∈[128,1024]` ∧ `want==g_ns` ∧ 非 FEATX/RVZ 取帧 ∧ 非 ETS/BODE 扫描 ∧
    `RTL_CAPS.bit5=ENV_TASK` ∧ `bit4` ∧ `FEATVER==0x46540003` ∧ tap 未被 RVZ/FEATX 占用；
  - **只有 `res_done==1 && res_len==128 && res_err==0` 才算发布成功**（只看 ACK done 不够）；
  - `NS<1024` 时 `env_pad_to_tap()` 再弹掉 `1024−NS` 个样本让 tap 冻结（不进 `g_samp`/不算帧）；
  - `k = step = NS/128` 投任务；`NS<128` / 短帧 / pad 失败 / 超时 / 未发布 / `core_v22` 回 err ⇒
    清握手、回 ARM 参考（`envrv=arm`）；
  - `ENV 0` 清回 `none`；`env_build()` 留在固件里做参考与回退（**不是死代码**）；
  - `STAT` 行尾追加 `envrv=<none|arm|rv|bad>`（整行最后；`rec=` 仍是它前面的一个）；
  - **命令表不变**（**23 条 / 产品 20 条**）；host 自测 **536→591 ok**（实际执行 599），0 fail；
    新增判据覆盖 `envrv` 四态、丢发布回退、FEATX/RVZ 占 tap 回落、`ENV 0` 清状态、去重/重请求、
    ENV 帧 `flags.bit0` 必置、NS 1024/512/233/1022/64 与短帧、旧 `core_v22` dispatcher 回落与恢复。
- **`sim/tb_rv_dispatch_prog.sv`**：task 4 扩到 step=8/4/1 三档（128 桶逐桶 == TB 独立参考、且三档结果
  不同）+ 去重（同 `{task=4,epoch=12,k=8}`）+ 新 epoch 重跑 + `k=0`/`k=9` 拒绝 ⇒ **81→100→116 pass**
  （真 myCPU + 真 board_top）。
- **`sim/tb_rv_task.sv`**：核心号断言 21→22→**23** 并钉 `RTL_CAPS.bit5`（`0x0000_173F`）⇒ **7 pass**。
- **`sim/tb_deep_trigopen.sv`**：`idx81` 断言升 `0x0000_163F`→**`0x0000_173F`** ⇒ **9 pass**。
- **`diag/verify_env_rv.py`（新增）**：解析抓包 `.bin`，判 **I.1–I.6**（NS 1024→`rv`、NS 512→`rv`、
  NS 233→`rv`、NS 64→`arm`、`ENV 0`→`none`、多帧稳态→`rv`）；带 `--selftest`（正/反例）。
- **`scripts/board_regress.ps1`**：**I 段 6 条**（默认参与）；默认总数 **28→30**，`-SkipFrozen` 产品门槛
  **20→22**，`-Only` 增加 `I`；缺省三件套切 **`core_v23`**；既有 A–H 判据语义/期望值**一条没动**。
- **`scripts/build_fw.ps1` / `release.ps1`**：缺省 `-BitTag` 切 `core_v23`；release 的 purpose/evidence
  映射补 `core_v23`（evidence = 上板记录 §39）。
- **`.github/workflows/ci.yml`**：`tb_rv_dispatch_prog` 期望 100→**116 pass**。
- **`tools/`**：`scope_instrument.py` 新增「包络引擎」状态标签（`rv`/`arm`/`bad`/`—`，读 `STAT envrv=`）；
  `scope_serial.py` 登记 `envrv` 与 task 4；`scope_desktop.py` `APP_VERSION="1.16.0"`；
  `tools/README.md` 与 `tools/windows/UserGuide.txt` 同步；**PC 1.16.0 本版未再改**（安装包仍有效）。
  **GUI 自测（不进离线门禁）**：`test_scope_instrument.py` 14/14、`gui_smoke` 108/108、
  无头驱动 demo 46/46 / board 26/26 / legacy 6/6 / replay 4/4 / replay_saved 2/2；
  截图 `artifacts/demo/chk_env_engine_{rv,arm,bad}.png`；真板 GUI 联调：首跑 11 ok / 1 fail（唯一红 = NS=233 → 坑 #36，已修），
  终版 `gui_board_v116.log` **12 ok / 0 fail**（`envrv=rv`）。
- **文档**：`docs/协议_v1.md`（§2.5-3 `envrv=`、§2.5-7 预览包络 NS∈[128,1024]/k=step、§2.5-20.1 任务字/
  硬顺序/超时）、`docs/寄存器表_v1.md`（§16.2 / §16.2c `ENV_TASK`（core_v23）、§16.4a、§16.5）、
  `docs/位流与构建清单.md`（十七颗 + `core_v23` 终版行 + `core_v22` 迭代行 + 三个固件新身份）、
  `docs/上板记录_v1.md` **§39**（含 §39.4 首跑 14/6 → 修复 → 20/20 + F 3/3 → GUI NS=233 → 22/22 + F 3/3）、
  `docs/交接_v1.16.0_与_后续计划.md`（新增）、
  `README` / `docs/README` / `QUICKSTART` / `门禁清单` / `发版检查单` / `结项_最终交付` 同步 v1.16.0。

### 验证

| 项 | 结果 |
|---|---|
| 位流 `core_v23` | 4,045,691 B，sha256 `3F6AF6E1…09542E`；WNS **1.667** / WHS **0.020**（真实 1.967/0.120）、TNS/THS 0；时序门通过后才写位流；DRC 62 条全 Warning / 0 Error；LUT 38,245 / FF 30,464 / BRAM 76.5 / DSP 15 |
| 离线门禁 | **47 项 PASS**（TB 17 套；`tb_rv_dispatch_prog` **116 pass**、`tb_rv_task` 7 pass、`tb_deep_trigopen` 9 pass） |
| 宿主自测 | **591 ok / 0 fail**（实际执行 599；v1.15.0 是 536、fixed core_v22 是 574） |
| 上板 | 首跑（`core_v22`）**14/6** → 修 ENV `flags.bit0` + 接回回环 → **20/20 + F 3/3** → GUI NS=233 → 扩 NS + `core_v23` → 最终 **`-SkipFrozen` 22/22 + `-Only F` 3/3**（原文 §39.4.6）；默认 30 条整跑未跑 |
| GUI（不进 gate） | 单测 14/14、`gui_smoke` 108/108、demo 46/46、board 26/26、legacy 6/6、replay 4/4、replay_saved 2/2；真板 GUI 联调 首跑 11 ok / 1 fail（NS=233 → 坑 #36，已修）→ 终版 12 ok / 0 fail |

### 身份（v1.16.0）

| 项 | 值 |
|---|---|
| 位流 `core_v23` | 4,045,691 B，sha256 `3F6AF6E17DD17DB073A5F8C025C5C4F25CFD17FA87B81BB537D60F5E9009542E`（2026-12-14 23:10:20 出位流） |
| 产品固件 | `fw=1.16.0 bit=core_v23 xdc=v1`，ELF sha256 `E0B6EA31B834113C07BE608228116D92B0EF7092B547EAE45D21C3A698682896`（210,668 B，`text 44,932 / data 72 / bss 28,720`；20 条命令；OCM 余 1,456 B（4K 对齐）、`_sd_buf_size` 57,328 B；`reproducible=yes`） |
| 全量设备固件 | ELF sha256 `CCE8AEBCF1E477F896C98FA13897EBAA9ED2D80261CDDEE8D8BD537B305ED66A`（241,652 B，`text 58,508 / data 72 / bss 39,720`；23 条命令；OCM 余 632 B、`_sd_buf_size` 32,752 B） |
| 测试固件 | `scope_host_test.exe` 391,680 B，sha256 `1CBD1A6E236271DD7A51AE12239E0AD81AE45017D35031590CCA1F08039023F3`；host **591 ok / 0 fail**（实际执行 599） |
| PC 上位机 | `APP_VERSION="1.16.0"`；安装包 `EES331-Scope-Setup-1.16.0-x64.exe`（Release 第二附件；**40,777,380 B，sha256 `3ED89571…2284AD78`**；`.sha256` 旁文件在 `dist\`；本版未再改） |
| 迭代位流 `core_v22` | 4,045,691 B，sha256 `11F2B8DA00C5E9ABAB6403FB48F3D4DEFCF2502316E71412CD4DF32E0D73B902`；WNS 2.060 / WHS 0.027（真实 2.360/0.127）；DRC 62 条全 Warning / 0 Error；LUT 38,252 / FF 30,464 / BRAM 76.5 / DSP 15（首版/迭代，见 §39.4；交付只认 `core_v23`） |

### 未做

- **默认 30 条整跑**（完整 A–I 一次跑完，含 B/C/E 冻结区，需全量设备固件 `-Elf sw\build\v1\scope_v1_full.elf`）：
  本次只跑 `-SkipFrozen` 22 + `-Only F` 3（与 v1.15.0 同口径）；30 条留待发版前/下次整跑留档。
- **最终上板原文**：`core_v23` 的 `-SkipFrozen` 22/22、`-Only F` 3/3、I 段 `envrv=` 序列与首验
  `# VER`/`# STAT` —— 见 [`docs/上板记录_v1.md`](docs/上板记录_v1.md) §39.4.6。
- **主 zip 的 sha256 与大小**：见 Release 页与 `dist\*.sha256`（安装包 1.16.0：
  40,777,380 B / sha256 `3ED89571…2284AD78`）。
- **`NS<128` 仍走 ARM**（`env_build` 的"复制"语义；软核不接）；**`NS` 上界仍 1024**；
  开发构建（`-Host` 或带 `RVZ`/`FEATX`）RVZ/FEATX 优先占 tap、ETS/BODE 扫描期间 **ENV 回落 ARM**；
  全量固件 4K 对齐余量 **632 B**（产品 1,456 B）；**host exe 非逐字节确定**（PE 时间戳）。
- PL 流水 min/max、100 MHz 提频（W3）、连续 Rolling、PL 对照等 ——
  见 [`docs/交接_v1.16.0_与_后续计划.md`](docs/交接_v1.16.0_与_后续计划.md) §5。

## [v1.15.0] - 2026-12-14

**深存储写使能解耦（`DEEP_FEED`，换位流 `core_v21`）+ 触发前后回看（固件 `REC`/`DEEPWIN` + PC 1.15.0）。**
三处 RTL 改动把"深存储写使能"从 FIFO 的 `do_wr`（含 `!full` 与块门控）里拆出来：
`board/xadc_sampler.sv` 新增只给深存储用的 `deep_wr/deep_wdata`（判决式
`run && 抽取相位命中 && (!trig_en || fired || trig_open)`，**不含** FIFO `!full`、**不含**块门控；
另开独立抽取相位 `deep_ph`），`board_top_ps_rec.sv` 把 `deep_mem.wr_en/wr_data` 改接它们，
`board/rec_mmio.sv` 的 `RTL_CAPS` 核号 **20→21** 并**首次置 bit2 = `DEEP_FEED`**（`0x0000_151F`）。
FIFO 那一路（含 W7 弹出 tap）**一个字没动** ⇒ 不接新线的 13 套老 TB 逐拍不变。
**固件 1.15.0** 加 **`REC <n> [t] [w]`**（默认非阻塞武装、不发帧、不排空 FIFO）与
**`DEEPWIN <start> <len>`**（已冻结记录按窗回读，≤8192 点/8 帧），`STAT` 行尾追加
`rec=<armed>/<warm>/<done>/<early>/<trig>`；命令表 **21→23 条**（产品构建 **18→20 条**），
host 自测 **485→536 ok**。**PC 1.15.0**：ENV 包络预览默认开、触发记录 → 包络概览 →
`DEEPWIN` 视口细节（双层渲染）、取消武装/连续触发记录/导出当前视口、老固件自动回退。
**判据**：离线门禁 **47 项**、host **536 ok**、上板默认 **24 条**（产品门槛 **16 条** = A5+D5+G3+**H3**）、
段 F **3 条**；上板原文见 [`docs/上板记录_v1.md`](docs/上板记录_v1.md) §38（**`-SkipFrozen` 16/16 PASS**，
含 H.1–H.3；段 F **3/3 PASS**（`# DEEP n=131072 frames=128 trig=46652 mode=t`），见 38.5）。

### 变更

- **`board/xadc_sampler.sv`**：新增 `deep_wr` / `deep_wdata` 两根输出（只引出、不反馈既有逻辑）
  + 独立抽取相位 `deep_ph`。为什么必须独立：FIFO 那一路的 `rate_ph` 推进条件带 `blk_ok`
  （块停写时冻结，这是既有语义不能改），深写若复用它，`RATE_DIV>1` 时块门控期间深写会被
  "冻结的相位"一起卡住，正好违背本项要求。触发闸门语义不变：`trig_en=1 / trig_open=0`
  时触发前零深写，`fired` 后两路一起恢复。
- **`board/board_top_ps_rec.sv`**：`deep_mem.wr_en/wr_data` ← `adc_deep_wr/adc_deep_wdata`
  （原来是 `adc_fifo_wr/fifo_wdata`）；`fifo_wr/fifo_wdata` 端口保留给既有 TB/门禁。
- **`board/rec_mmio.sv`**：`RTL_CAPS` 核号 20→21、bit2 = `DEEP_FEED` ⇒ `0x0000_151F`；
  注释写清"bit2 在 core_v13 的编号表里曾计划给 R14，但从未实现，本次正式改给 `DEEP_FEED`"。
- **`sim/tb_deep_trigopen.sv`**：新增 T8（FIFO 满且无人弹时深写照写）、T9（`PROD 2` 块门控期间
  深写照写，`RATE_DIV=2`）、T10（`trig_en=1/trig_open=0` 触发前零深写、`fired` 后恢复）；
  `idx81` 断言升 `0x0000_151F` ⇒ **9 pass**。
- **`sim/tb_rv_task.sv`**：核心号 21 + `RTL_CAPS.bit2` 断言 ⇒ **7 pass**。
- **`sw/ps/scope_v1.c` / `scope_v1.h`**：新增 `REC`/`DEEPWIN` 两条命令与 `fn_rec`/`fn_deepwin`；
  记录状态 10 个 `u32`（`armed/warm/done/early/feed/pre/n/mode/cnt/trig_ctl`）+ `STAT rec=`；
  行缓冲 448→**512 B**（` rec=1/1/1/1/65535` 最坏 18 B 仍留够）；`RTL_CAP_DEEP_FEED = 0x4`。
  老位流（无 bit2）：非阻塞 `REC` 回 `501 not_impl (nonblocking arm needs core_v21)`，
  带 `w` 退回"边排空边等" —— **绝不静默降级**。
- **`diag/accept.py`**：`CMD_NAMES`/`CMD_COUNT` 21→**23**（`REC` 紧跟 `PRE`、`DEEPWIN` 紧跟 `REC`），
  新增"HELP 行序 = `CMDS[]`"判据；selftest PASS。
- **`diag/verify_rec_deepwin.py`（新增）**：H.1 非阻塞 `REC` 只录不发 / H.2 `DEEPWIN` 窗口与
  `CAP` 回读同一区间逐点相等（含 0/16 边界）/ H.3 `REC` 字段 + `STAT rec=` 自洽；带 `--selftest`。
- **`scripts/board_regress.ps1`**：新增 **H 段（默认参与，3 条）**；默认总数 **21→24**，
  `-SkipFrozen` 产品门槛 **13→16**，`-Only` 增加 `H`。既有 A–G 判据语义/期望值**一条没动**。
- **`scripts/build_fw.ps1` / `release.ps1`**：缺省 `-BitTag` 切 `core_v21`；release 的
  purpose/evidence 映射补 `core_v21`（evidence = 上板记录 §38）。
- **`tools/`**：`scope_instrument.py` 加 ENV 包络预览（默认开）、触发记录/包络概览/`DEEPWIN`
  视口（双层渲染、防抖 100 ms、取消武装、连续触发记录、导出视口/原始记录）、老固件回退；
  `scope_serial.py` 登记 `REC`/`DEEPWIN` 与 `STAT rec`；`scope_desktop.py` `APP_VERSION="1.15.0"`；
  `test_scope_instrument.py` 10 项、`gui_smoke` 108 项、无头驱动 demo 45 / board 19 / legacy 5 /
  replay 4 / replay_saved 2 全过（脚本在 `artifacts/gui_check/`，**不进离线门禁**）。
- **文档**：`docs/协议_v1.md`（§2.5-22/23、`STAT rec=`）、`docs/寄存器表_v1.md`（§12.4 / §16.2b
  `DEEP_FEED`）、`docs/位流与构建清单.md`（十五颗 + `core_v21` 行 + 三个固件新身份）、
  `docs/上板记录_v1.md` **§38**、`docs/交接_v1.15.0_与_后续计划.md`（新增）、
  `README` / `docs/README` / `QUICKSTART` / `门禁清单` / `发版检查单` / `结项_最终交付` 同步 v1.15.0。

### 验证

| 项 | 结果 |
|---|---|
| 位流 `core_v21` | 4,045,691 B，sha256 `A9347C87…E3C528BB`；WNS **1.825** / WHS **0.008**（真实 2.125/0.108）、TNS/THS 0；时序门通过后才写位流；DRC **62 条全 Warning / 0 Error**；LUT 38,262 / FF 30,464 / BRAM 76.5 / DSP 15 |
| 离线门禁 | **47 项 PASS**（TB 17 套；`tb_deep_trigopen` **9 pass**、`tb_rv_task` 7 pass、`tb_rv_dispatch_prog` 81 pass） |
| 宿主自测 | **536 ok / 0 fail**（v1.14.0 是 485） |
| 上板 | 产品门槛 **16/16 PASS**（`-SkipFrozen`：A5+D5+G3+**H3**；H.1/H.2/H.3 全过）；默认整跑 24 条待整跑；**段 F 3/3 PASS**（`trig=46652`；见上板记录 §38.5） |
| GUI（不进 gate） | 单测 10/10、`gui_smoke` 108/108、demo 45/45、board 19/19、legacy 5/5、replay 4/4、replay_saved 2/2 |

### 身份（v1.15.0）

| 项 | 值 |
|---|---|
| 位流 `core_v21` | 4,045,691 B，sha256 `A9347C87886253C5120F3CBCB4E0BCDC571426C9198B903C7DEDD016E3C528BB`（2026-12-14 01:06:41 出位流） |
| 产品固件 | `fw=1.15.0 bit=core_v21 xdc=v1`，ELF sha256 `6D55BE95AC8C34EB68E6DCB4FB7974941D5A95D8CD9F0943F06D9EDC92C13E2E`（204,528 B，`text 43,740 / data 72 / bss 29,912`；20 条命令） |
| 全量设备固件 | ELF sha256 `CC3E7DC45BF858EC656FBCB49E3F9DA8837E76E4EAE23FE03E7E1EE11CAB869C`（235,500 B，`text 57,304 / data 72 / bss 40,928`；23 条命令） |
| 测试固件 | `scope_host_test.exe` 376,320 B，sha256 `0EDCA62A8D35BBE2402A3A67320CFFC12C95E6C74AC47DD6E081C21F05B249F7` |
| PC 上位机 | `APP_VERSION="1.15.0"`；安装包 `EES331-Scope-Setup-1.15.0-x64.exe`（Release 第二附件；40,811,542 B，sha256 `662322AF…969792E2`） |

### 未做

- **默认 24 条整跑**（完整 A–H 一次跑完）的原文留档；段 F 3/3 已回填上板记录 §38.5。
- PL 流水 min/max、100 MHz 提频（W3）、连续 Rolling —— 见
  [`docs/交接_v1.15.0_与_后续计划.md`](docs/交接_v1.15.0_与_后续计划.md) §5。
- PC 安装包 1.15.0 的签名/自动更新评估、`teach/` 取舍、M.7 抖动复测、CI 观察 —— 同上 §5。
- 深存储记录区不扩（131,072 点维持；"更长窗口"已决策不做）。

## [v1.14.1] - 2026-12-12

**PC 上位机补丁：修掉「FPGA 未配置时自动下载」在 Windows 上的假失败，补 `run_tcl` 自测。**
位流 `core_v20`、三个固件 ELF、门禁/上板判据**全部与 v1.14.0 相同**（sha 不变），所以本版
**没有重跑上板门槛**；只改 PC 侧 `tools/` 与版本号。离线门禁 **47 PASS**、host **485 ok**、
`test_scope_instrument.py` **6/6 PASS**。

### 修复

- **`tools/scope_board_boot.py` `run_tcl()`（坑 #27）**：原来用
  `TemporaryDirectory(...)` + `cwd=临时目录` + `stdout=PIPE` 跑 `vivado`/`xsdb`。
  - `hw_server` 被 vivado/xsdb 拉起后**长期存活并继承 cwd** ⇒ 临时目录删不掉，
    `TemporaryDirectory` 退出抛 `PermissionError [WinError 32]`。**实测 DONE 探针已经跑完，
    却因为清理失败把整条检查变成"无法确认板卡状态"** —— 也就是 v1.14.0 安装包里
    「FPGA 未配置时自动下载」会假失败。
  - `hw_server` 还继承 `stdout` 管道 ⇒ 超时后 `subprocess.run` 再 `communicate()` 等不到 EOF
    （与 v1.14.0 坑 #25 同一类）。
  - 现在：`tempfile.mkdtemp()` + `shutil.rmtree(ignore_errors=True)`、`stdout/stderr` 写临时文件、
    `Popen` + `wait(timeout)`（超时 `kill()` 后立即抛错，不再阻塞）。
- **`tools/scope_instrument.py` `record_hint()`**：深记录页已有记录时再改「记录深度 / 触发边沿 /
  触发电平」，现在给 `记录参数已修改 · 重新采集后生效` 的提示 + tooltip（记录图不会即时变，
  以前没有反馈）。纯 UI 文案，不影响判据。
- **`tools/scope_instrument.py` 纵轴单位**：电压校准打开后，原来标签是
  `幅度 (V)(x0.001)`（把单位写进文本 + pyqtgraph 自动 SI 前缀，用户要自己换算）。
  改成用 pyqtgraph 的 `setLabel(..., units="V")`：0.2…0.8 V 显示为 **`幅度 (mV)` + 200…800**，
  LSB 档关掉自动前缀（否则会出现 `4.1 kLSB`）。波形/频谱/深记录/全览四个纵轴统一。

### 新增自测

- `tools/test_scope_instrument.py`：新增 `test_run_tcl_captures_output_and_times_out`
  （正常捕获输出 / 超时快速返回 / `EES331_ERROR=` 行提取）⇒ **6/6 PASS**。
- 本轮另做了**不进 gate** 的上位机无头驱动（脚本在 `artifacts/gui_check/`）：
  demo 模式 **19 项**（游标/FFT/显示同步/校准/保存波形/深记录/选区/保存记录/立即记录）、
  抓包回放 **4 项**、保存包回放 **2 项**、**真板端到端 6 项**（数据源对话框 → 自检/下载 →
  「● 板卡在线 1.14.0 / core_v20」→ 连续采集 8 帧，采样率 116.53 kSa/s）。

### 真实板上验证（v1.14.1 的修复本身）

| 检查 | 结果 |
|---|---|
| 冷启动 `pl_configured(xsdb)`（先杀掉 hw_server，3121 无人监听） | **True**，31 s |
| `download_release(xsdb, <发布目录>)`（真实 `rst -system → fpga → dow → con`） | **7.2 s**，`board_flash: done` |
| 下载后回读 | `# VER fw=1.14.0 bit=core_v20 xdc=v1` |

### 身份（v1.14.1）

| 项 | 值 |
|---|---|
| 位流 `core_v20` | 与 v1.14.0 **相同**：4,045,691 B，sha256 `086CDA1F6D873D522EE51730AB6373AA249CDAEC01A155CDD33B1C766195A3BF` |
| 产品固件 `fw=1.14.0 bit=core_v20 xdc=v1` | 与 v1.14.0 **相同**：ELF sha256 `D86CBB56AB690CC6E77EBED34A576F7ADDEC06BC16867C58AB51684AEF33FD71`（189,792 B） |
| 全量设备固件 | 与 v1.14.0 **相同**：`8A1B56A6FB4DAC153B1F2316F010ED0A7D263BAC602723ADC7B87836CE9FF424`（220,744 B） |
| PC 安装包 | `EES331-Scope-Setup-1.14.1-x64.exe`，**40,759,593 B**，sha256 `EBC5EAECBA1F2C4402ADD87170183983C385EDE4E47D244E647AC248C417B706` |

### 未做

- 同 v1.14.0：冻结区 B/C/E 整跑与完整 21 条、M.7 抖动复测、PC 安装包签名/自动更新评估、
  `teach/` 取舍（见 [`docs/交接_v1.14.0_与_后续计划.md`](docs/交接_v1.14.0_与_后续计划.md) §5 与 §9）。

## [v1.14.0] - 2026-12-12

**B 档：删掉「ARM → DRAM」的 AXI 死路径**。换 `core_v20`：`board_top_ps_rec.sv` 的
`AXIL_EN` **1→0**（DRAM 不再走 `dram_shared` 的 AXI 借用口，`axil_slave` / `ps_ctrl` 不再例化）
\+ `fpga/build_min.tcl` 的 `core` 分支 `_map` **摘掉 `SEG_DRAM 0x4000_0000 64K`**（只留
`SEG_MMIO 0x40010000 4K`）+ `RTL_CAPS` 核心号 **19→20**（整字 **`0x0000_141B`**，低 5 位能力位不变）。
两处必须**成对**改：只关 `AXIL_EN` 而留地址段会得到"映射了但永不响应"的从口，PS 一读
`0x4000_0000` 就把 AXI 互连锁死（只能断电）；摘掉地址段后该地址由互连直接回 **DECERR →
A9 data abort**，可恢复（审计见 [`docs/死路径审计_AXI到DRAM.md`](docs/死路径审计_AXI到DRAM.md)）。
**固件代码一行没动**：三个固件与 v1.13.0 逐字节只差编译进去的 `bit=` 标签字符串
（大小 / text / data / bss **逐项相同**）。
**判据一条没动**：离线门禁 **47 项**、host **485 ok**、上板产品门槛 **13/13**、段 F **3/3**。
资源：LUT 38,264→**38,229**（−35）、FF 30,462→**30,455**（−7）、BRAM **76.5** / DSP **15** 不变；
WNS 0.983→**1.309**、WHS 0.026→**0.007**（真实 **1.609 / 0.107**），路径来自布局布线，
**不单独当优化成果**；DRC **62 条全 Warning、0 Error**。

### 变更

- **`board/board_top_ps_rec.sv`**：`.AXIL_EN (1)` → **`(0)`**。改后 `board_top` 走 `g_dram_single`
  支路：DRAM 只保留 CPU 读写口，AXI 侧输出钉 0（`ps_hold` / `ps_irq_to_cpu` / `alive_clr` /
  `irq_ps_clr` 恒 0）。功能等价性：`PS_HOLD_INIT=1'b0` 且无主机会写 HOLD ⇒ `cpu_rst_eff`
  退化为 `cpu_rst | boot_busy | cpu_hold`，与改前一致；产品固件不用 PLIC、不读这两个标志。
- **`fpga/build_min.tcl`**：`core` 分支 `_map` 摘掉 `SEG_DRAM`，只留 `SEG_MMIO`。
  遗留一条 `CRITICAL WARNING: [BD 41-1356] Slave segment </slave_0/s_axil/reg0> is not assigned`
  —— 这正是本改动的目的（该从口不占地址），`bd_validate` 仍 **passed**；
  脚本化 `exclude_bd_addr_seg` 两种写法都不成立（未映射的段不在 Data 空间里），
  要消掉只能在 GUI Address Editor 手工点 Exclude ⇒ **决定保留提示、不动 BD 结构**。
- **PC 上位机工作流升级（并入分支上的 `180b0d5`）**：数据源新增「连接板卡 · USB-JTAG 与串口」
  \+「FPGA 未配置时自动下载」（用 Vivado 检查 FPGA 的 `DONE`，确认未配置才经 XSDB 下位流 +
  ARM 固件，选解压后的板卡发布目录）；新增「显示同步」（周期波形上升沿对齐画面起点）、
  「深记录」页（单次触发 / 全览包络 / 原始波形 / 一键把 CSV+包络+抓包+截图+设置存进同一目录）；
  新增 `tools/scope_instrument.py`（1390 行仪表盘）与 `tools/test_scope_instrument.py`
  （334 行，PySide6 venv 下 **5/5 PASS**）。`tools/scope_serial.py` / `tools/windows/UserGuide.txt`
  同步改写按键说明。**这组改动不改协议、不改固件、不改判据。**
- **`board/rec_mmio.sv`**：`RTL_CAPS` 核心号 19→20 ⇒ 整字 **`0x0000_141B`**；注释同步。
  `sim/tb_rv_task.sv`（F/G 两处核心号断言）与 `sim/tb_deep_trigopen.sv`（T7）同步 ⇒ 实测
  **7/7、6/6 PASS**。
- **`sw/ps/ps_axil_test.c` / `ps_irq_test.c` / `riscv_loader.c`**：文件头加 `@dead` 注记
  （窗口已移除，**不要再烧到板上**；`sw/build_ps_app.ps1` 的缺省 `-App` 仍是 `ps_axil_test`，
  所以只标注不删文件）。
- **`tools/capture.py`**（坑 #25 的修复）：`xsdb` 的 stdout/stderr 不再接匿名管道，改写临时文件。
  原因：`xsdb.bat` 在 3121 没人监听时会自己拉一个 `hw_server`，该子进程继承 stdout 管道并长期存活；
  `subprocess.run(..., capture_output=True, timeout=300)` 超时后只 kill 掉 `cmd` 包装，
  随后内部 `communicate()` 等管道 EOF 会**永久阻塞**（实测卡 20+ 分钟，板上什么都没坏）。
  现在 `Popen`+`wait(timeout)`，超时 kill 后立即收尾，`FL:` 行仍照常打印。
- **`scripts/build_fw.ps1` / `scripts/board_regress.ps1` / `scripts/release.ps1`**：缺省位流标签
  与位流/`ps7_init` 路径切到 **`core_v20`**；`release.ps1` 的 purpose/evidence 映射补 `core_v20`。
- **`tools/scope_desktop.py`**：`APP_VERSION = "1.14.0"`（与固件 `fw=1.14.0` 的 major.minor 对齐）。
- **文档**：新增 [`docs/死路径审计_AXI到DRAM.md`](docs/死路径审计_AXI到DRAM.md) 与本版交接；
  `位流与构建清单`（十四颗 + `core_v20` 行 + 三个固件新身份）、`上板记录_v1.md` **§37**、
  `寄存器表_v1.md`、`README` / `docs/README` / `QUICKSTART` / `发版检查单` 同步到 v1.14.0。

### 身份（v1.14.0）

| 项 | 值 |
|---|---|
| 位流 `core_v20` | 4,045,691 B，sha256 `086CDA1F6D873D522EE51730AB6373AA249CDAEC01A155CDD33B1C766195A3BF`（2026-12-11 23:23:03 出位流） |
| 产品固件 `fw=1.14.0 bit=core_v20 xdc=v1` | 189,792 B，ELF sha256 `D86CBB56AB690CC6E77EBED34A576F7ADDEC06BC16867C58AB51684AEF33FD71`（18 条） |
| 全量设备固件 | 220,744 B，ELF sha256 `8A1B56A6FB4DAC153B1F2316F010ED0A7D263BAC602723ADC7B87836CE9FF424`（21 条） |
| 测试固件（host） | `scope_host_test.exe` 359,424 B，sha256 `EC3F032F1D33595B0CAC1BADCC22C4E8B352D59E66BBE9918D66A59F172042A1`；**485 ok / 0 fail** |
| PC 安装包 | `EES331-Scope-Setup-1.14.0-x64.exe`，40,758,570 B，sha256 `73B88D516E3A48EB76B0D1D51389B586EF2FE8FBCFC8FEC4D0A0FA3BD2646094` |

**邮箱地址组（产品固件）**：`# MB line=0x00009cec len=0x00009ce8 req=0x00009ce4` —— 与 v1.13.0
产品固件**相同**（B 档不改 `.bss` 布局）。★ 这组地址是**按 ELF 走**的：全量设备固件是
`0xd1f4/0xd1f0/0xd1ec`（v1.13.0 那份抓包就是它），两版一直不矛盾，只是固件身份不同
（见交接坑 #21 的补充说明）。

### 上板证据（`core_v20` + `fw=1.14.0` 产品固件）

- **产品门槛 13/13 PASS**（`board_regress.ps1 -SkipFrozen`）：A.1 `# VER fw=1.14.0 bit=core_v20 xdc=v1`、
  A.2 上电即跑分派器（`featver=0x46540003`，未 RVLOAD）、A.3/A.4/A.5 整环 131072 点 / 128 帧 /
  逐桶 1024 比对；D.2 `# DEEP n=3072 frames=3 trig=15934 mode=t`、D.3 接缝真跨越、
  D.4 force `trig=8710 mode=f`、D.5 反面对照；G.1 `plseq 8866819→24061886` 单调、G.2/G.3 三轮
  FMT 4/6 各 1024 桶正确。
- **段 F 3/3 PASS**（`-Only F`）：F.1 `# DEEP n=131072 frames=128 trig=57606 mode=t`、
  F.2 整环接缝真跨越（pre=130048 ±2）、F.3 `FMT 6` 逐桶 1024/1024（见上板记录 §37.3）。
- **B/C/E 冻结区本版未整跑**（需要 DAC 回环 + 外部条件，产品口径不含它们）。

### 未做

- **冻结区 B / C / E 整跑**与**完整 21 条**（`-Elf` 全量设备固件）：本版只按产品口径验收
  （13 + F3），与 v1.6.0 起的冻结口径一致；要做用 `-Only B/C/E`、`board_regress.ps1`（缺省 `-Elf`
  仍是产品 ELF，整跑 21 条要显式给全量 ELF）。
- **M.7 抖动复测**、PC 安装包签名/自动更新评估、`teach/` 取舍：仍挂在后续计划里（见交接 §5）。

## [v1.13.0] - 2026-12-11

**文档收口 + 两件遗留功能（M.3 / M.7）+ PC 端交付 + 维护护栏**：换 `core_v19`（RTL 只改
`board/rec_mmio.sv` 一行常量 `RTL_CAPS` 核心号 18→19 ⇒ **`0x0000_131B`**，位流内容的变化来自
**重新生成的 `sim/prog_dispatch.hex`** —— 常驻分派器新增 **task 3（FEATX）**）；
`FEATX` 从此走任务字、读 `rv_zip` 冻结 tap 帧（**全程 0 次 IROM 写**，不再需要"先 RVLOAD builtin 镜像"）；
固件新增 **`PLCLK RT`** 子命令，在板上量"写 idx79 → 读到 ACK"的往返延迟；
PC 端出 **Windows 安装包**（Release 第二附件）并完成真板 GUI 联调；
维护护栏 M.5/M.6 把 `check_doc_counts` 扩到 **6 个量**、`check_ps1` 扫到 **12 个 `.ps1`**，
T4c 退役 **18 个**悬空工具。
**判据一条没动**：离线门禁 **47 项**、host **485 ok**、上板产品门槛 **13** + 段 F **3**（完整 **21**）。

### 变更

- **`board/rec_mmio.sv`**：`RTL_CAPS` 核心号 18→19 ⇒ 整字 **`0x0000_131B`**（低 5 位能力位一个没变）。
  这是本版 RTL **唯一**的改动，一行常量；`sim/tb_rv_task.sv` / `sim/tb_deep_trigopen.sv` 的核心号断言
  同步（两台实测 **7/7、6/6 PASS**）。
- **`sim/prog_dispatch.hex` / `sw/ps/rv_dispatch_prog.h` 重新生成**（1280 字，
  sha256 `4B051FF386B4807CB58334CA263FC10B2D5E458303A60D68BC9E525AB67B10C4`）：
  分派器新增 **task 3 = FEATX**（`idx79[15:0] = 0x0003`，`k` 必须 0，否则 ACK `err`）。
  布局：dispatcher **64** + zip **120** + deep **30** + featx **78** = 292 字，全部 < word 1024；
  CRC 表 1024..1279 不变。`board_top_ps_rec.sv` 的 `IROM_INIT` 指向它 ⇒ 位流内容跟着变
  （`core_v19` sha256 `E9D50963C658A9332BFFE3858584F2E52431231440B699A4B0E0CC6166EA8C2C`，
  4,045,691 B，2026-12-11 02:05:58 出位流）。
- **M.3：`FEATX` 走任务字（task 3）**：PS 先 arm `rv_zip` tap（`idx32`）再投任务；body 读
  `idx26/27` 的**冻结 tap 帧** → 算十项特征（min/max/sum/zc/zcf/zcl/above/alm/almn/trig）→
  逐项写 `idx29`、`idx30` 发布 `res_len=10`；PS 读回与 ARM 的 `feat10()` 比对 →
  `# FEATX mismatch=N items=10`。**为什么改读 rv_zip tap 而不是 IROM 数据窗**：core_v18 起
  IROM=2048 字，旧 FEATX 帧缓冲在 word 8192，会回卷覆盖 word 0 把分派器镜像写死
  （v1.4.1「FEATX 冲掉分派器」的换皮）⇒ 现在 **FEATX 全程 0 次 IROM 写**。
  产品固件仍无 `FEATX`（`404`）；**M.3 只对全量设备/测试构建有意义**。
  **板上自证**（全量设备固件，mailbox 发 `FEATX`）：`# FEATX mismatch=0 items=10` /
  `# FEATX rv=0x53434F50 featver=0x46540003 plseq=435756664` ⇒ task 3 真板跑通、十项逐项一致。
- **M.7：固件新增 `PLCLK RT` 子命令（板上切换延迟实测）**：N=200 次
  「`epoch++` → 写 `idx79 = RV_TASK_WORD(task 2, epoch, k=1)` → 轮询 `idx80`」，
  记 taken（`busy|done`）与 done（`done=1`）；时基 = A9 Global Timer 333.33 MHz（1 计数 = 3 ns；
  PMCCNTR 本固件实测不可用）。输出：
  `# PLCLK RT n=200 task=2 k=1 taken_min=.. taken_avg=.. taken_max=.. done_min=.. done_avg=.. done_max=.. src=gt`。
  `PLCLK` 本来 `argc=-1`（只读诊断），**命令表条数不变**（产品 **18**、全量 **21**）。
  **指标定义（别混口径）**：这是 **PS 写 `idx79` → PS 读到 ACK 的往返**（含 AXI 写/读延迟 +
  软核分派轮询；done 段另含任务体时间），**不是** PL 内部锁存延迟；台子的 1.02–1.35 µs
  只是 taken 段（37..42 拍 @36.326 MHz），**不能当板上数**。
  板上实测（见上板记录 §36.3）：taken **2,432 / 2,445 / 2,462 ns**（min/avg/max，**≈2.43–2.46 µs 往返**）、
  done ≈ **652,288 / 652,384 / 653,600 ns**（≈0.65 ms，含任务体）——这一行就是 M.7 的"板上数"。
- **A：PC 端交付**
  - `tools/scope_desktop.py` 的 `APP_VERSION = "1.13.0"`（发行前与固件 `fw=` 的 major.minor 对齐）；
    `tools/scope_serial.py` 新增 `--auto-cmd / --auto-cmd-delay`（无人值守发命令）+
    `--shot`（打印帧数/坏帧/CRC）；`--frames` 标注为 GUI 忽略（headless 专用）。
  - **Windows 安装包**：`dist\EES331-Scope-Setup-1.13.0-x64.exe`，**38,882,245 B**，
    sha256 `A22524E08E289F8F30041E04FD7F1EF3B1F4083D2C802651F5BB9631304DC427`
    （同名 `.sha256` sidecar 已写）。构建链：Inno Setup **6.7.3**（GitHub immutable release，pinned sha）
    + Python 3.12 venv + PySide6/numpy/pyqtgraph/pyserial/PyInstaller；静默安装 → `--selftest` →
    `--sim --shot` → 卸载，全链路 exit 0。
  - `scripts/release.ps1` 新参数 `-PcInstaller`：主 zip 仍 **11 条目**，PC 安装包作为
    **Release 第二附件**复制到 OutDir 并打 sha256。
  - **真板 GUI 联调**（跑在 v1.12 全量固件上）：`--auto-cmd STAT --auto-cmd "PROD 1"` →
    **206 帧、坏帧 0（CRC 0）、fps=20.0、seq=#207、ns=256**，截图
    `artifacts/demo/gui_mailbox_real.png`。根因：GUI 原来**没有自动发命令入口**
    （没人点 CAP/PROD ⇒ 板不主动出帧），mailbox 通道本身是通的。
    真板 GUI（v1.13.0，产品固件）：**77 帧、坏帧 0（CRC 0）、fps=7.0、seq=#333、ns=1024**，
    截图 `artifacts\demo\gui_mailbox_v1130.png`（见上板记录 §36.4；本版 mailbox 地址组换成
    `0x9cec/0x9ce8/0x9ce4`，因为 `.bss` 变了）。
  - 工具自测：`gui_smoke` **108 checks PASS**、`scope_serial --selftest` **39 项 PASS**、
    真板抓包 headless 导出 CSV/PNG 通过。
- **B：维护护栏**
  - **T4c**：删 **18 文件 / 61,131 B**（ILA 抓取 11 + A9 调试 3 + 烧 PL/探链 2 + `fat32_verify` 1 +
    `check_inst_ports` 1），新增 `tools/README_手工工具.md` 登记 KEEP/LABEL（含 `teach/` 说明：
    `README.md`/`SPEC.md` 仍引用，暂不删）。
  - **M.5**：`tools/check_doc_counts.py` 从 3 量扩到 **6 量**（门禁 47 / host 485 / 上板 21 /
    **TB 17 套** / **命令 产品 18、全量 21**），真值运行时从 `scripts/offline_gate.ps1` 与
    `sw/ps/scope_v1.c` 的 `CMDS[]` 现算、不写死；selftest **7/7 PASS**。
  - **M.6**：`tools/check_ps1.py` 改为扫**所有 git 跟踪的 `.ps1`**（9 → **12**，新增
    `sim/run_mem.ps1`、`sim/run_msim.ps1`、`sw/build_ps_app.ps1`），修复 `sim/run_mem.ps1`
    缺 UTF-8 BOM；check_ps1 **PASS（12 个）**。
  - 门禁仍 **47 项**（M.5/M.6 扩的是既有项内部，不加项）。

### 三个固件身份（别混）

| 身份 | 构建命令 | ELF sha256 | 大小 / 段 | 命令表 | 用途 |
|---|---|---|---|---|---|
| **产品固件** `fw=1.13.0 bit=core_v19 xdc=v1` | `build_fw.ps1 -ProdMin -FwVer 1.13.0 -BitTag core_v19` | `BAADA0DF2D7BFB3986C6A875FAC80CBFF9100877D6D49F6ACA7F08E552D997EF` | **189,792 B**；`text 40,164 / data 72 / bss 29,392`（总 69,628） | **18 条**（`RVLOAD`/`BODE`/`FEATX` → 404；`AWG`/`DAC` 保留） | 上板产品门槛 13 + 段 F 3、发版交付 |
| **全量设备固件** | `build_fw.ps1 -FwVer 1.13.0 -BitTag core_v19`（**不带** `-ProdMin`） | `8B05DB0EEA84E16837D8103153472E9C9FF018F6601C1A8253D70709EDD4150E` | **220,744 B**；`text 53,740 / data 72 / bss 40,392` | 21 条 | **只用于板级冻结区回归（B/C/E 段）、完整 21 条整跑、以及 `FEATX`（task 3）**；仍有 `RVLOAD`，但 IROM 只有 2048 字（>2048 字的装载会回卷）——**不要当真装载通道用** |
| **测试固件** | `build_fw.ps1 -Host` | `97099F90590AE8AE3931942E32E394D35859881EFBA5AA19ACD9442DB3A69454` | **359,424 B**（`sw\build\v1\scope_host_test.exe`） | 21 条全量 | host 自测 **485 ok / 0 fail**（逐位保留；`-Host` 与 `-ProdMin`/`-NoRvz` 互斥） |

对照 v1.12.0 产品固件（185,428 B，sha `5791F6D2…7C97CD`）：本版产品 ELF **+4,364 B**
（M.7 的 `PLCLK RT` + FEATX 固件改动）。**身份只认 sha256**；大小/text/bss 换版本必须重新读。

### 验证

- 位流 `core_v19`：4,045,691 B，sha256 `E9D50963…66EA8C2C`；WNS **0.983** / WHS **0.026**
  （真实 **1.283 / 0.126**，R1 UU 0.300/0.100 已扣）、TNS/THS **0**；
  DRC **62 条全 Warning / 0 Error**；LUT **38,264** / FF **30,462** / BRAM **76.5**
  （RAMB36 76 + RAMB18 1）/ DSP **15**；Vivado 2025.2、`-jobs 1`、`-srcset core -stage bit`
- 相对 `core_v18`：BRAM **不变（76.5）**、LUT 38,290→38,264（−26）、FF/DSP 不变；
  WNS 2.461→**0.983** 是**布局布线波动**，既不是退化也不是优化成果（两颗都过门）
- `sim/gen_rv_dispatch.py --selftest` **PASS**（task 3 判据含"k≠0 ⇒ ACK err"）；
  `tb_rv_dispatch_prog` **75 → 81 pass**（+6 条 task 3 判据，LAT 原文
  `# LAT ack: n=6 min=31 mean=43 max=57 (cycles) @ 36.326 MHz => 0.85/1.18/1.57 us`）；
  `tb_rv_prog` **19**、`tb_rv_task` **7**、`tb_deep_trigopen` **6** 不变
- 测试固件（`-Host`）：**485 ok / 0 fail**；离线门禁 **47 项**（17 套 TB + 30 项 python/其它，
  M.4 并行后墙钟 ≈8–10 min）
- 上板（`core_v19` + `fw=1.13.0`）：产品门槛 **13/13**、段 F **3/3**、完整 **21/21** 与 trig 值
  见上板记录 §36.2（lead 上板后补）
- CI：v1.12.0 提交上已全绿（Actions run 48597050889）；**v1.13.0 以 push 后 Actions 为准**

### 未做 / 决策

- **"更长窗口"仍不做**（用户已拍板）：131,072 点维持不变，2^18 差 6.5 块 BRAM36，两条真路都不做。
- **`FEATX` 不产品化**：产品固件仍 `404 no_such_cmd`；M.3 只服务全量设备/测试构建。
- **PC 安装包未代码签名、无自动更新**：下一轮评估（签名 / 自动更新 / 卸载残留）。
- **`teach/` 目录取舍未定**：`README.md`/`SPEC.md` 仍引用，本轮只登记不删。
- M.7 板上数字与 GUI 真板 v1.13.0 截图由 lead 上板后补（§36.3 / §36.4 占位）。
- T4c 之后的"剩余独立工具"没有新批次；仓库清理到此为止（下一轮按需）。

## [v1.12.0] - 2026-12-11

**把 v1.11.0 铺的地基花掉，并第一次"裁产品固件"**：`IROM_WORDS` 8192→**2048**
（设备固件一律不再投 RVZ 任务 ⇒ staging 回卷风险消失），BRAM **82.5→76.5（−6.0 块）**，
`RTL_CAPS` 核心号 17→**18**（`0x0000_121B`）；产品固件用编译开关裁掉 `BODE`/`FEATX`
（→ `404 no_such_cmd`，**`AWG`/`DAC` 故意保留**，见下），T4b 退役 20 个悬空工具，
T6 给三条相位敏感判据加"重采≤3 次"（判据不放松），M.4 把完整门禁墙钟从 ≈12 min 压到
**9 min 50 s**；另修好 CI（补漏的 `rtl/sext.sv` + 钉死 iverilog **12.0**，待 GitHub Actions 复核）。
**判据一条没动**：离线门禁 47 项、host 485 ok、上板产品门槛 13 + 段 F 3（完整 21）全部照旧。

### 变更

- **`board/board_top_ps_rec.sv`**：默认参数 `IROM_WORDS` 8192→**2048**（= 8 KB，32 b/字），
  `DRAM_WORDS` 保持 **8192**；逻辑一行没动（`board/board_top.sv` 仿真默认值仍是 16384）。
  资源：BRAM **82.5→76.5（−6.0 块，58.9%→54.6%）**，其它资源基本不动（LUT 38,276→**38,290**、
  FF 30,462 不变、DSP 15 不变）。**2048 为什么这次安全了**：v1.11.0 不能收 2048 是因为软核
  RVZ 程序的块残差暂存区在 IROM word **4096..4127**（`sim/gen_rv_zip.py` 的 `STAGING_WORD=4096`），
  而当时产品固件仍投 `RV_TASK_RVZ` ⇒ `sync_mem_dp` 地址回卷会静默改写 dispatcher
  （交接_v1.11.0 坑 #11）。v1.12.0 起**所有设备构建（凡非 `-Host`）都定义 `SCOPE_RVZIP_EN=0`**
  ⇒ 产品/全量设备固件都不再投 RVZ 任务，4096 那一块**不再被写**；2048 字里只放
  代码（0..206）+ CRC 表（1024..1279），够。
- **`board/rec_mmio.sv`**：`RTL_CAPS` 核心号 17→18，整字 **`0x0000_121B`**（低 5 位能力位不变）。
  `sim/tb_rv_task.sv` / `sim/tb_deep_trigopen.sv` 的核心号断言同步（两台实测 **7/7、6/6 PASS**）。
- **`scripts/build_fw.ps1`**：缺省 `-BitTag` = `core_v18`；新增 `SCOPE_RVZIP_EN=0` 的统一定义
  （凡非 `-Host` 构建），`-ProdMin` 现在 = `-NoRvz` + 不编 `RVLOAD`（`SCOPE_NO_RVLOAD`，
  `FEATX` 随它缺省一起裁）+ `-NoBode` + `-NoRvzip`。**`-ProdMin` 故意不带 `-NoAwg`**：
  上板产品门槛 D 段要 `AWG 1 200 128 sq` 当"确定沿"激励（没有 AWG 就没有可等的触发沿，
  v1.12.0 第一版实测 D.2/D.3 空抓，见 §现场证据）；`-NoAwg` 开关仍存在，单测/换外部激励时可用。
- **`sw/ps/scope_v1.c` / `.h`**：`SCOPE_NO_BODE` 把 `BODE` 整段（12 点档案表 / 253 档 Q16 频点表 /
  ARM 扫频 / `auto` 取表 / `g_bode_line`）移出产品构建 ⇒ `BODE` → `404 no_such_cmd`；
  `SCOPE_NO_FEATX`（缺省跟随 `SCOPE_NO_RVLOAD`）⇒ `FEATX` → `404`；**`AWG`/`DAC` 不裁**。
  产品固件命令表 **18 条**（21 条里 `RVLOAD`/`BODE`/`FEATX` 三条不在）。
- **T4b 仓库清理**：退役 20 个悬空手工工具（SD/FAT 手工工具、`sw/app` 容器脚本、ILA 生成器、
  2 个 shim 头），共 **106,269 B**；跟踪文件 **812→792**。全部零门禁/CI/产品构建引用。
- **T6 相位敏感判据加固**：`D.3` / `D.5` / `F.2` 三条**判据一条没放松**（仍要
  `verify_deep_trig` 返回 0），只允许**重采最多 3 次**（每次 `CAP t` 的触发落点自然不同），
  PASS 行报"第 N 次 · trig=…"；计数不变（D 段 5、F 段 3）。本版实测三条都是**第 1 次即过**。
- **M.4 门禁减重**：`tb_rv_deep_prog`（≈8.5 min）改为**最早编译 + 后台并行**，其余 46 项同时跑，
  最后统一结算；**47 项判据/期望值/计数一个没变**。完整门禁墙钟 **≈12 min → 9 min 50 s**，
  实测末行 `== offline_gate: PASS (47 checks) ==`。顺带记一条坑（见交接 #14）：
  后台启动不能用 `Start-Process`（Windows PowerShell 5.1 会把环境变量名大小写拍平），
  改用 .NET `System.Diagnostics.Process`。
- **CI 修复（"钉死 iverilog 版本"的落地）**：根因两个 ——
  ① `.github/workflows/ci.yml` 里 `tb_rv_prog` 的显式源清单**漏了 `rtl\sext.sv`**
  （LSU 6 个 + WBU 2 个实例，本机可逐字复现 `Unknown module type: sext`）；
  ② chocolatey 的 `iverilog` 包**只有 11.0**，11.0 解析不了 SV 隐式参数端口
  （`module Reg #(WIDTH = 1)` ⇒ `rtl/Reg.sv:6: syntax error`），所以"钉 choco 的版本"修不好。
  改为**固定 URL + SHA256** 安装官方 12.0（`https://bleyer.org/icarus/iverilog-v12-20220611-x64_setup.exe`，
  sha256 `A614057374DFAED5DA0FE454CDEB410E54981FD85DBD28BD472F4CCB765DEB84`）并补 `sext.sv`；
  本机用同一 12.0 逐套复跑 7 套 TB（**5/5/6/5/7/19/75**）全过。**CI 最终结论以 push 后 Actions 为准**
  （文档口径："已修、待 CI 复核"）。
- **`scripts/board_regress.ps1`**：缺省 `-Bit` / `-Ps7` / `-BitTag` 全部 `core_v18`；
  `-Elf` 缺省仍是产品 ELF，完整 21 条整跑要显式传**全量设备固件** `-Elf sw\build\v1\scope_v1_full.elf`
  （产品固件没有 B/C/E 段要的命令）。
- **`scripts/release.ps1`**：purpose / evidence 映射表加 `core_v18`（evidence = 上板记录 §35）。

### 现场证据（`fw=1.12.0 bit=core_v18`，产品构建）

```text
# VER fw=1.12.0 bit=core_v18 xdc=v1
[PASS] A.1 VER 位流标签 = core_v18
[PASS] A.2 上电即跑分派器（featver=0x46540003，未 RVLOAD）
[PASS] A.3 记录区 = 131072 点 / 128 帧
[PASS] A.4 DEEP_ENV 桶数/分组正确
[PASS] A.5 逐桶比对 1024/1024
[PASS] D.1 位流标签 = core_v18（CAP t 需要 RTL_CAPS.bit0）
[PASS] D.2 收尾行 n=3072 / frames=3 / mode=t  (# DEEP n=3072 frames=3 trig=15939 mode=t)
[PASS] D.3 接缝上是真跨越（第 1 次即过 · trig=15939）  (verify_deep_trig)
[PASS] D.4 force 模式照样回一份完整记录（mode=f）  (# DEEP n=3072 frames=3 trig=8669 mode=f)
[PASS] D.5 反面对照：force 的接缝不是跨越（第 1 次即过）  (verify_deep_trig)
[PASS] G.1 plseq 连续增长（软核没被复位）  (8671746 -> 23864852)
[PASS] G.2 三轮 FMT 6 都跑出了 1024 桶（邮箱每次都真的跑了任务）
[PASS] G.3 三轮切换之后结果仍逐桶正确（1024/1024）  (verify_deep_env)
== board_regress: PASS (13 checks) ==

[PASS] F.1 整环触发记录 n=131072 / 128 帧 / mode=t  (# DEEP n=131072 frames=128 trig=60777 mode=t)
[PASS] F.2 整环接缝上是真跨越（第 1 次即过 · trig=60777）  (verify_deep_trig)
[PASS] F.3 FMT 6 吃的就是这份触发式记录（逐桶 1024/1024）  (verify_deep_env)
== board_regress: PASS (3 checks) ==
```

- 段 F 与 D.3/D.5 的 `trig` 值：`D.2/D.3 trig=15939 mode=t`、`D.4 trig=8669 mode=f`、
  `F.1/F.2 trig=60777 mode=t`（相位敏感判据的结论**必须**带 `trig`，见 T6）。
- **完整 21 条整跑**（用全量设备固件 `-Elf sw\build\v1\scope_v1_full.elf`）：
  **`== board_regress: PASS (21 checks) ==`**（A5+B4+C3+D5+E1+G3；B.4 第 1 次、
  D.2/D.3 `trig=15951`、D.4 `trig=8669`、E.1 跨模式 `|Δa|/a ≤ 2.00%`、
  G.1 `plseq 8,763,046 → 23,956,070`；原文见上板记录 §35.5）。
- **产品固件 404 实机证据**：`BODE` / `FEATX` / `RVLOAD` 回 `# ERR 404 no_such_cmd (try HELP)`；
  `AWG` / `DAC` 仍可用（`# OK AWG hz=1 … mode=fine`、`# OK DAC 128 dds=0`，
  实机原文见上板记录 §35.6；`AWG` 保留是 D 段激励需要，见坑 #13）。

### 三个固件身份（别混）

| 身份 | 构建命令 | ELF sha256 | 大小 / 段 | 命令表 | 用途 |
|---|---|---|---|---|---|
| **产品固件** `fw=1.12.0 bit=core_v18 xdc=v1` | `build_fw.ps1 -ProdMin -FwVer 1.12.0 -BitTag core_v18` | `5791F6D2FDCBE026E753D6F1B96B381A3F81A4B3720000829B6A04DBAF7C97CD` | **185,428 B**；`text 39,128 / data 72 / bss 30,432`（总 69,632） | **18 条**（`RVLOAD`/`BODE`/`FEATX` → 404；`AWG`/`DAC` 保留） | 上板产品门槛 13 + 段 F 3、发版交付 |
| **全量设备固件** | `build_fw.ps1 -FwVer 1.12.0 -BitTag core_v18`（**不带** `-ProdMin`） | `D387DCC186C258DF32891C0F91E7AFE2A20E699C1C57CD0D775010169A6FCFA1` | **215,280 B**；`text 52,512 / data 72 / bss 41,624` | 21 条 | **只用于板级冻结区回归（B/C/E 段）与完整 21 条整跑**；仍有 `RVLOAD`，但 IROM 只有 2048 字（>2048 字的装载会回卷）——**不要当真装载通道用** |
| **测试固件** | `build_fw.ps1 -Host` | `BB56FAFAFCA432727A56A64585BD25156F9FFA96BD36EFAB1D2D6F424EE256E2` | —（host 侧可执行） | 21 条全量 | host 自测 **485 ok / 0 fail**（逐位保留；`-Host` 与 `-ProdMin`/`-NoRvz` 互斥） |

对照 v1.11.0 产品固件（220,892 B）：本版产品 ELF **−35,464 B**（`text −8,712`、`bss −15,856`）。
**身份只认 sha256**；大小/text/bss 换版本必须重新读（v1.10.0 抄旧数的教训见 v1.11.0 段）。

### 验证

- 产品固件：编过（`== build_fw: PASS (firmware) ==`）；sha256 / 大小见上表
- 全量设备固件：编过；sha256 / 大小见上表（仅板级冻结区与完整 21 条用）
- 测试固件（`-Host`）：**485 ok / 0 fail**
- 上板产品门槛 **13 / 13**、段 F **3 / 3**；完整 21 条见 §35 补记
- 离线门禁 **47 项 PASS**，墙钟 **≈9 min 50 s**（M.4）
- 时序：WNS **2.461** / WHS **0.025**（真实 **2.761 / 0.125**，R1 UU 0.300/0.100 已扣）；
  DRC **62 条全 Warning / 0 Error**；资源 LUT **38,290** / FF **30,462** / BRAM **76.5**
  （RAMB36 76 + RAMB18 1）/ DSP **15**
- 相对 `core_v17`：BRAM **82.5→76.5（−6.0 块）**、IROM 8192→**2048** 字（−192 Kb）、
  DRAM 8192 不变；WNS 1.846→2.461（**布局布线波动，别当优化成果**）

### 未做 / 决策

- **"更长窗口"：已决策不做**（用户拍板）。理由：深存储本体 131,072 点已占 64 块 BRAM36
  （2,048 样本/块），2^18 = 262,144 点还要 **+64 块**，而本颗余量只有 **57.5 块** ⇒ **差 6.5 块**；
  两条"真路"（3×12bit 打包、写侧 2× 抽点）**都不做**。131,072 点维持不变。
- 完整 21 条整跑已实测（用全量设备固件）：`PASS (21 checks)`，B/C/E 冻结区也给结论；
  产品 404 实机原文已补（§35.5 / §35.6）。
- **CI**：已修 + 已钉 iverilog 12.0，**最终结论等 push 后 Actions 复核**；在那之前 CI 仍只当"快子集"。
- **T4c 剩余独立工具取舍**、**M.3 FEATX 任务字**、**M.7 板级切换延迟** 留到下一轮
  （见 [`docs/交接_v1.12.0_与_后续计划.md`](docs/交接_v1.12.0_与_后续计划.md) §8）。

## [v1.11.0] - 2026-12-10

**第一次为"深存储扩容"腾 BRAM**：T3 把 `board_top_ps_rec.sv` 的默认参数
`IROM_WORDS` 16384→**8192**、`DRAM_WORDS` 32768→**8192**（逻辑一行没动），
BRAM **114.5→82.5（−32.0 块，81.8%→58.9%）**；`RTL_CAPS` 核心号 16→17（`0x0000_111B`）。
同时 T4 清掉仓库 **49 个零引用文件 / 525,007 B**（跟踪文件 861→812）。
**判据一条没动**：离线门禁 47 项、host 485 ok、上板 13+3 全部照旧。

### 变更

- **`board/board_top_ps_rec.sv`**：只改两个默认参数，`IROM_WORDS` 16384→**8192**、
  `DRAM_WORDS` 32768→**8192**；`board/board_top.sv` 的默认值保持 16384/32768（仿真台子不受影响）。
  **IROM 为什么不能收 2048**：软核的 RVZ 压缩程序把块残差暂存区定在 IROM word **4096..4127**
  （`sim/gen_rv_zip.py` 的 `STAGING_WORD=4096`）；产品固件 `-ProdMin` 只关 `SCOPE_NO_RVZ`/
  `SCOPE_NO_RVLOAD`，`SCOPE_RVZIP_EN` 仍 = 1 ⇒ 每帧照旧投 `RV_TASK_RVZ`，软核照旧写 4096..4127。
  IROM < 4128 字时 `sync_mem_dp` 地址位回卷 ⇒ 4096 落到 word 0，**静默改写 dispatcher 代码**。
  8192 是同时容纳代码(0..206)/CRC 表(1024..1279)/暂存区(4096..4127) 的最小安全值。
- **`board/rec_mmio.sv`**：`RTL_CAPS` 核心号 16→17，整字 **`0x0000_111B`**（低 5 位能力位不变）。
- **`sim/tb_rv_task.sv` / `sim/tb_deep_trigopen.sv`**：核心号断言 16→17、整字 0x101B→0x111B 同步。
- **T4 仓库清理（49 文件 / 525,007 B，全部零门禁/CI/产品构建引用）**：
  A 未综合 `.sv` 4 个 / 46,822 B；B `sw/app/` 7 个 / 46,202 B；C SD/FAT 栈 30 个 / 366,568 B
  （**保留** `sw/ps/start_ps_sd.S` 产品固件源与 `sw/ps/sd_cd.c`）；D ILA/旧工具 8 个 / 65,415 B。
  跟踪文件数 **861→812**。
- **`scripts/build_fw.ps1`**：缺省 `-BitTag` = `core_v17`。
- **`scripts/board_regress.ps1`**：缺省 `-Bit` / `-Ps7` / `-BitTag` 全部 `core_v17`。
- **`scripts/release.ps1`**：purpose / evidence 映射表加 `core_v17`（evidence = 上板记录 §34）。

### 现场证据（`fw=1.11.0 bit=core_v17`，产品构建）

```text
# VER fw=1.11.0 bit=core_v17 xdc=v1
[PASS] A.1 VER 位流标签 = core_v17
[PASS] A.2 上电即跑分派器（featver=0x46540003，未 RVLOAD）
[PASS] A.3 记录区 = 131072 点 / 128 帧
[PASS] A.4 DEEP_ENV 桶数/分组正确
[PASS] A.5 逐桶比对 1024/1024
[PASS] D.2 收尾行 n=3072 / frames=3 / mode=t  (# DEEP n=3072 frames=3 trig=15099 mode=t)
[PASS] D.4 force 模式照样回一份完整记录 (# DEEP n=3072 frames=3 trig=8681 mode=f)
[PASS] G.1 plseq 连续增长（软核没被复位）(8915071 -> 13896280 -> 18879825 -> 23863822 -> 24016680)
== board_regress: PASS (13 checks) ==
[PASS] F.1 整环触发记录 n=131072 / 128 帧 / mode=t (# DEEP n=131072 frames=128 trig=59914 mode=t)
== board_regress: PASS (3 checks) ==
```

- 段 F：`F.2 整环接缝上是真跨越（pre=130048 ±2）`、`F.3 FMT 6 吃的就是这份触发式记录（逐桶 1024/1024）`。
- 完整 21 条整跑：见上板记录 §34 的补记（本篇写时只实测了产品门槛 13 条 + 段 F 3 条）。

### 验证

- 产品固件：编过、**零告警**；ELF sha256 `7307E1F2E398C6D5289812558FC128A8FF94B2F23FE8C48F2B7559247B80A38A`（220,892 B）
- 测试固件（`-Host`）：**485 ok / 0 fail**
- 上板产品门槛 **13 / 13**、段 F **3 / 3**
- 离线门禁 **47 项 PASS**（T4 删除未触及任何判据）
- TB：`tb_rv_task` **7/7**、`tb_deep_trigopen` **6/6** PASS
- 时序：WNS **1.846** / WHS **0.018**（真实 **2.146 / 0.118**，R1 UU 0.300/0.100 已扣）；
  DRC **73 条全 Warning / 0 Error**；资源 LUT 38,276 / FF 30,462 / BRAM 82.5 / DSP 15

### ELF 身份数字更正（v1.10.0 的旧数作废）

v1.10.0 交接 / 结项里写的 ELF 身份（**228,580 B、`text 55,796 / bss 46,528`**）是**从 v1.9.0 抄来的旧数**。
本版用 `-ProdMin -FwVer 1.10.0 -BitTag core_v16` 逐字节复现了 v1.10.0 产品 ELF：
sha256 仍是 `E654282032156FB538CE9A0CE7ED3467E993A1CFCFE6323A313F2BC48AD73407`（**sha 对**），
但文件其实是 **220,892 B、`text 47,840 / data 76 / bss 46,288`**。
⇒ **身份只认 sha256**；大小/text/bss 换版本必须重新读。v1.11.0 起 `docs/位流与构建清单.md` §4 以新数为准。

### 未做

- **T4b**：T4 删除后悬空的纯手工工具（`sw/build_ps_sd.ps1`、`tools/ps/*`、`sw/mkapp.py` 等）留到下一轮。
- **深存储 2^18 扩容**：BRAM 余量 57.5 块恰好等于扩容所需 57 块（理论刚好、零富裕），**本版没有做**，另开一轮 place 试算。
  （★ 更正：v1.11.0 交接 §2.1 已把账算清 —— 2^18 = 128 块，需再 **+64 块**，余量 57.5 块 ⇒ **差 6.5 块、不可行**；
  v1.12.0 已决策**不做更长窗口**，见 [`docs/交接_v1.12.0_与_后续计划.md`](docs/交接_v1.12.0_与_后续计划.md) §4。）
- **IROM 2048**：要等产品不投 RVZ 任务（`-DSCOPE_RVZIP_EN=0`）或删 `rv_zip.sv` 之后才能走，本版无收益。

## [v1.10.0] - 2026-12-10

**“从 PS 灌程序”这条设计撤掉了**：`RVLOAD` 从产品固件里移除（回 `404 no_such_cmd`）。
软核镜像自 v1.7.0 起就**固化在 IROM**（上电即跑分派器），PS 侧装载已无必要。
同样用编译开关：`build_fw.ps1 -ProdMin` ⇒ 定义 `SCOPE_NO_RVZ` + `SCOPE_NO_RVLOAD`；
**测试固件不带开关 ⇒ 485 条判据零损失**。

### 变更

- **`sw/ps/scope_v1.c`**：`SCOPE_NO_RVLOAD` 下不编 `fn_rvload`、命令表里那一行，
  以及只服务于它的辅助函数（`rv_release_forget` / `parse_hex32` / `rvz_feat_forget`）。
  **保留** `rv_irom_word` / `rv_hold_enter` / `rv_hold_exit`：`FMT 6` 在**没有 bit4 的老位流上
  仍要自己装一次深包络镜像**（core_v16 有 bit4，走任务字，不用它们）。
- **`scripts/build_fw.ps1`**：新增 `-ProdMin`（= `-NoRvz` + 不编 `RVLOAD`）；与 `-Host` 互斥。
- **`scripts/board_regress.ps1`**：
  - `A.2` 从“`RVLOAD deep` 装载”改成 **“上电即跑分派器”**（未发任何加载命令时 `featver=0x46540003`、`denv=dispatch`）；
  - `G.1`（`RVLOAD dispatch`）删除，G 段剩 **3 条**（`plseq` 单调 / 三轮 1024 桶 / 逐桶正确）；
  - A/G/F 三段的命令行里去掉 `RVLOAD`（F 段也不再需要先装深包络镜像）。
- 产品门槛 **14 → 13 条**（A5 + D5 + G3）；完整跑法 **22 → 21 条**；段 F 仍 3 条。

### 现场证据（`fw=1.10.0 bit=core_v16`，`-ProdMin` 构建）

```text
[RVLOAD]
# ERR 404 no_such_cmd (try HELP)          ← 命令已不存在
# VER fw=1.10.0 bit=core_v16 xdc=v1
# STAT … featver=0x46540003 denv=dispatch/0 …   ← 一个加载命令都没发，分派器已在跑
```

### 验证

- 产品固件：编过、**零告警**；`RVLOAD` → 404 实机实测
- 测试固件（`-Host`）：**485 ok / 0 fail**
- 上板产品门槛 **13 / 13**、段 F **3 / 3**
- 离线门禁 **47 项 PASS**

### 未做

- `RVLOAD` 的**代码仍在**（开关化），测试构建里仍用它做“镜像装载”路径的回归。
- `FMT 6` 的“老位流自装镜像”分支保留（core_v16 不走到，但 core_v13/v14 需要）。

## [v1.9.0] - 2026-12-10

**T2 落地：产品固件只保留包络 —— 用编译开关，而不是删代码。**
`-DSCOPE_NO_RVZ`（`build_fw.ps1 -NoRvz`）下：
`FMT 3`（RVZ）一律 **501 not_impl**、`STAT` 不再报 `rvz*` 五个字段。
**测试固件不带这个宏 ⇒ 485 条判据一条不动**，RVZ 作为"历史编解码库"的回归继续存在。

### 为什么用开关而不是删代码

前两次尝试的实测结论（都回滚了，主分支保持绿）：

1. 删"命令表 + `STAT` 五行 + `fn_rvload`(203 行)"：固件能编过，但**宿主判据跑到 277 条中止**；
2. 再把三个 unused 辅助函数删掉：**链接失败**（`rvz_feat_forget` 被宿主模型 `host_zip_image_on` 引用）；
3. 想把 RVZ 测试段整体 `#if 0`：**C1075 大括号不匹配**——RVZ 测试与包络测试**共用一个作用域**。

⇒ 真删需要先拆作用域、再退约 100 条判据，属重构；开关能达到同样的产品效果，且**回归网零损失**。

### 变更

- **`sw/ps/scope_v1.c`**：三处 `#ifdef SCOPE_NO_RVZ` —— `fn_env` 里 `FMT 3` → 501、
  `fn_stat` 的 `rvz*` 五行、`rvz_names` 表。
- **`scripts/build_fw.ps1`** 新增 `-NoRvz`（定义 `SCOPE_NO_RVZ`）；**与 `-Host` 互斥**（测试构建必须保留 RVZ 判据）。
- **`scripts/board_regress.ps1`**：G 段删掉 `FMT 3` 步骤与 G.5–G.7 三条（产品固件里它已不存在），
  G 段剩 **G.1–G.4**；完整跑法 **25 → 22 条**，产品门槛**仍是 14 条**。
- 文档：`冻结_RVZ_v1.8.0.md` 补"T2 已用开关落地"、协议/结项/README/发版检查单/产品报告同步。

### 现场证据（`fw=1.9.0 bit=core_v16`，产品构建）

```text
# VER fw=1.9.0 bit=core_v16 xdc=v1
[FMT 3]
# ERR 501 not_impl (FMT 3 RVZ removed from product build since v1.9.0; use FMT 6 envelope)
[FMT 2]
# OK FMT 2
# STAT … fmt=2 … featver=0x46540003 denv=dispatch/0     ← 没有 rvz= 字段
```

### 验证

- 产品固件：编过、零告警；**上板产品门槛 14/14**、段 F **3/3**
- 测试固件（`-Host`，不带宏）：**485 ok / 0 fail**
- 离线门禁：**47 项 PASS**（RVZ 的 RTL 台子照跑；改的是产品固件表面，RTL 一行没动）

### 未做

- **RVZ 的代码/RTL/判据仍完整保留**（开关化）：要彻底删除仍是一次独立重构（拆作用域 + 退判据）。
- `RVLOAD` 保留在命令表里（21 条）：它是装载/调试通道，不属于 RVZ 功能。

## [v1.8.0] - 2026-12-10

**范围再收窄：RVZ 压缩冻结，产品只保留包络。** 压缩与包络二选一时：**包络留、压缩走**。
上板门槛里的 RVZ 三条（G.5–G.7）改为 `[FREEZE]` ⇒ **产品门槛 17 → 14 条**。
**代码、RTL、判据一条没删**；位流不变（`core_v16`）、固件不改。

### 为什么是"包络留、压缩走"

| | RVZ（`FMT 3`，无损） | 包络（`FMT 6`，有损） |
|---|---|---|
| 对象 | 一帧 1024 点（1,536 B） | 整环 131,072 点（262,144 B） |
| 实测倍数 | **1.7×**（板级 908 B）；斜坡 27×，**噪声 0.84×（膨胀）** | **63.6×**（4,122 B） |
| 回答的问题 | 能不能**更快** | 能不能**看全环**（23 s → 0.37 s） |

- 在 11.16 KB/s 的链路上，"看全环"是硬约束；RVZ 只改变速度，**不改变能看到什么**。
- RVZ 信号相关：噪声上从 1,536 B 涨到 1,832 B，没有稳定的产品承诺可讲。

### 变更

- **`scripts/board_regress.ps1`**：G.5–G.7（RVZ 任务字 / 独立解码 / payload 对账）包进
  `if (-not $frozenSkip)`；`-SkipFrozen` 从 17 条变 **14 条**（A5+D5+G4）。完整跑法仍 25 条。
- **`docs/冻结_RVZ_v1.8.0.md`（新）**：为什么留包络、冻结面、解冻成本、**T2 未做的原因与清单**。
- 口径同步：`README` / `结项`（能力表加"压缩传输（冻结）"行、门槛 14）/ `发版检查单` /
  `门禁清单`（RVZ 两套台子归入冻结区）/ `产品报告`（版本历史）。

### 上位机要不要改：**这一版不用**

- `scope_serial.py` / `scope_desktop.py` / `capture.py` / `jtag_shell.py` 里 `FMT 3` / `rvz` 命中数都是 **0**
  —— GUI 从来不发 RVZ、也不显示 `rvz=` 字段。
- `tools/protocol.py`、`plot_capture.py`、`verify_rvz.py` 的 RVZ **解码器必须保留**：
  历史抓包里还有 RVZ 帧，删了解码器 = 老数据再也回放不了。
- 真正要改 GUI 的时点是 **T2 落地时**（固件删掉 `FMT 3`/`RVLOAD`/`rvz=` 字段），清单写在冻结文档 §4。

### T2（代码级删除）为什么没跟这一版一起做

做过实验，结论具体：只删"命令表一行 + STAT 三行 + `fn_rvload`"时固件能编过（3 个 unused 告警），
但**宿主判据跑到 277 条就崩**（485 → 中止）——因为测试还在发 `RVLOAD`/`FMT 3`。
固件里 `RVLOAD` **97 处**、`FMT 3` **21 处**，且 485 条里有一批围着假 IROM 与 RVZ 编解码建。
正确做法是连测试一起退（预计 485 → 约 420）+ 改 A.2/G.1 判据 + 协议 21→19 条，
**是一整轮的量**，所以没混进这一版。`scope_v1.c` 已回滚，主分支保持绿。

### 验证

- 离线门禁 **47 项 PASS**（RVZ 两套台子照跑，算解冻保险）
- 宿主自测 **485 ok / 0 fail**（固件未改）
- 上板产品门槛 **14 / 14 PASS**；段 F **3 / 3 PASS**

## [v1.7.0] - 2026-12-09

**换颗新位流：把常驻分派器固化进 IROM，软核上电即跑，启动不再依赖 PS/ARM 灌镜像。**
这是第一次真正更换位流（`core_v15` → **`core_v16`**）。

### 变更

- **`board/board_top_ps_rec.sv`**：`IROM_INIT` 缺省 `"prog.hex"`（145 字 stub）→
  **`"prog_dispatch.hex"`（1280 字常驻分派器）**。
- **`fpga/build_min.tcl`**：构建时把 `sim/prog_dispatch.hex` 拷进工程源目录（`prog.hex` 照拷，
  供历史配置/回退用）。
- **`board/rec_mmio.sv`**：`RTL_CAPS` 核心号 **15 → 16** ⇒ 读回 `0x0000_101B`；
  两个断言核心号的台子跟着改：`sim/tb_rv_task.sv`（`F core number`）、
  `sim/tb_deep_trigopen.sv`（`T7 core number`）。
  ★ 这不是"顺手改一下"：核心号一变，这两条判据立刻红（`0x10` vs 期望 `0x0f`）——
  **是判据把改动抓住了**，而不是靠人记得去改。
- **`scripts/build_fw.ps1` / `scripts/board_regress.ps1`**：缺省位流标签 `core_v15` → `core_v16`。

### 为什么改动这么小：镜像本来就是同一份

`sim/prog_dispatch.hex` 与 `RVLOAD dispatch` 灌进去的 `sw/ps/rv_dispatch_prog.h`
**1280 字逐字相同**（本版实测比对）。所以这一步不是换程序，只是把同一份程序
**从"每次开机由 ARM 灌"改成"开机就在 ROM 里"**。

### 效果（上板实测，`fw=1.7.0 bit=core_v16`）

- **一个 `RVLOAD` 都没发**时：`# STAT … featver=0x46540003 … denv=dispatch/0 … plseq=6702580`，
  两次相隔的 `STAT` 里 `plseq` **6,702,580 → 6,874,828** 在涨 —— 软核确实从 IROM 直接跑分派器。
- 产品门槛 **17/17 PASS**、段 F **3/3 PASS**、门禁 **47 项 PASS**、宿主 **485 ok**。
- 位流：sha256 `38FE081F214F1A418D3A22D3951F45A3D23E0865FD9F7EEC460736FF1710D19A`，
  WNS **2.709** / WHS **0.026**（真实 3.009 / 0.126）、DRC **0 Error**、LUT 38,314 / BRAM 114.5。
  ★ 比 `core_v15` 的 1.388 高 1.3 ns **不是设计变快**（RTL 只改了常量与 BRAM 初值），
  是同设计不同次布局布线的正常波动，别写成"优化成果"。

### 边界（不要误读）

- **"启动不依赖 ARM" ≠ "干活不依赖 ARM"**：分派器上电即在跑，但它是空转等人下任务的 ——
  `idx79` 任务字仍由 ARM 写。要让软核独立干活，得固化一个"有活自己干"的程序（本版没做）。
- `RVLOAD dispatch` **保留**（现在是带版本校验的冗余动作，判据仍用它验链路）；
  `RVLOAD deep` 照旧可用（IROM 的 B 口在 `cpu_hold` 期间仍归 PS 写窗口）。
- `PS_HOLD_INIT` 仍是 0（**不要**改回 1）。

### 未做

- **没有加 A.0 门禁**："上电即跑分派器"目前是人工一次抓包（`上板记录 §30.2`）。
  建议下一轮把它做成 `board_regress` 的固定判据（会让上板条数 17→18）。
- 冻结的 DAC 链一行没动；`FEATX` 走任务字（M.3）、门禁减重（M.4）、F.2 相位敏感仍待办。

## [v1.6.0] - 2026-12-09

**范围收窄：DAC 整条链冻结。** 产品是**示波器**（看外部信号），不是"自己发信号"的仪器。
`AWG` / `BODE` 扫频 / 依赖 AWG 自证的 ETS 路径**移出产品范围与上板门槛**；代码、RTL、寄存器、
判据**一条不删**。位流不变（`core_v15`），固件只差版本字符串（与 v1.5.0 差 2 字节）。

### 冻结（本版唯一变更）

- **`scripts\board_regress.ps1` 新增 `-SkipFrozen`**：默认跑法跳过 **B**（PL 扫频 4 条）、
  **C**（ETS+AWG 3 条）、**E**（跨模式 BODE 1 条）——三段都依赖 DAC ——并打印 `[FREEZE]` 两行。
  显式 `-Only B/C/E` 一律照跑，所以"冻结区"不会变成盲区。
- **产品门槛变化**：上板 25 条 → **17 条**（A5 + D5 + G7）；段 F 3 条不变。
  **离线门禁仍是 47 项**：`tb_ets_phase`（`awg_dds` 相位链）与 `tb_bode_eng`（PL 扫频器）照跑 ——
  成本已付，且它们是将来"真删 DAC"时唯一的护栏。
- **`docs\冻结_DAC_v1.6.0.md`（新）**：冻结面清单（命令 / 寄存器 `idx22,34,51,58,71,72..78` /
  RTL `awg_dds.sv`+`bode_eng.sv`+`dac0832.sv` / TB / 上板段）、门槛对照表、解冻成本、
  对外口径（能说/不能说）、四条注意事项。
- 口径同步：`README` / `产品报告` / `结项`（能力矩阵两行标冻结、限制 #1/#2 标"产品外"）/
  `门禁清单` / `发版检查单` / `docs\README` 索引。

### 为什么冻结（而不是删除、也不是保持原样）

- **产品定位**：示波器的价值是"看清外部信号"，DAC 是"驱动外部"——本质是另一台仪器
  （函数发生器 + 扫频仪），而它的幅度/偏置/相位校准证据链从未建立，留在范围内就是**承诺了撑不住的东西**。
- **它拖着唯一的中高风险**：ETS 偶发 2×/3× 压缩，整条链在 `awg_dds` → `idx71 ETS_PHASE` → DAC 相消上。
  冻结后该风险**移出产品范围**，`分析_period_bins_双稳.md` 的 M.1/M.2 从"必须做"降为"可选考古"。
- **不删的理由**：删 RTL ⇒ 重综合 ⇒ 25+3 条上板证据与所有 sha 文档全部重写，换回的只是几个 % LUT，
  而瓶颈是 BRAM（81.8%），删 DAC 救不了它。**冻结让位流、证据、历史版本全部保持有效。**

### 验证（本版实跑，跑在 `fw=1.6.0` 那颗 ELF 上）

- 离线门禁 **47 项 PASS**；宿主自测 **485 ok / 0 fail**
- 上板产品门槛 **17 / 17 PASS**（`-SkipFrozen`，`[FREEZE]` 跳过生效）
- 段 F **3 / 3 PASS**
- **一条要记住的现场事实**：F.2 对触发位置敏感 —— 同一份固件，`trig=64093` 那次判
  `T4 跨越两侧不稳`（FAIL），重跑 `trig=28843` PASS。它是既有的判据性质（不是本版改动），
  说明 F.2 对输入波形的相位敏感；已记入 `上板记录 §29.4` 与冻结文档 §6。

### 未做

- 没有删任何 DAC 代码/RTL；没有出新位流。
- `FEATX` 走任务字（M.3）、门禁减重（M.4）、F.2 相位敏感加固（新增，建议随 M.4 一起做）仍在待办。

## [v1.5.0] - 2026-12-08

**收尾交付版：功能一行没动，把"交出去的东西是什么"变成可查的东西。**
位流仍是 `core_v15`；固件与 v1.4.3 **逐字节只差 2 个字节**（都在 `# VER fw=` 字符串里）；
新增一份结项说明，把散落各处的手打旧数字（`QUICKSTART` 还写着"43 项 PASS / fw=1.4.1"）收口，
并重跑四层验证。

### 交付（本版唯一实质新增）

- **`docs/结项_最终交付.md`（新）**：交付清单与 sha256、能力表、四个数字与复核方法、从零复现、
  **已知限制 8 条**（每条写清影响面与绕开办法）、接手 M 清单、坑清单、版本线。
  与交接文档分工：结项答"交出去的是什么"，交接答"下一轮做什么"。
- **口径统一**：`README.md` / `docs/README.md` / `docs/QUICKSTART.md` / `docs/产品报告_v1.md`
  的状态与入口全部指到 v1.5.0；`QUICKSTART` 三处手打数字修正（`43 项`→`47 项`、
  `fw=1.4.1`→`fw=1.5.0`、交付位流 `core_v1`→`core_v15`）。
- **`docs/发版检查单.md`**：补"手打数字最容易漂的三处"与 §10 仓库元数据（description/topics）。
- **`scripts/release.ps1`**：`core_v15` 的 purpose/evidence 跟上（`v1.4.0–v1.5.0`、加 §28）。
- **`docs/上板记录_v1.md` §28**：v1.5.0 全新读数。

### 固件

- `fw=1.5.0 bit=core_v15 xdc=v1`，ELF sha256
  `9F9F5A3F07508C95A3A3A78F62B596DF6C98B6AAF76A586263D031ADC73F5075`，
  `text 56,044 / data 76 / bss 46,280`（与 v1.4.3 段大小完全相同）。
- **与 v1.4.3 的 ELF 只差 2 个字节**：逐个字节比对，差异全在 `# VER fw=` 的
  `1.4.3`→`1.5.0` 上（功能代码、数据、调试信息一致）。

### 验证（v1.5.0 实跑，不复用 v1.4.3 的读数）

- **离线门禁 47 项 PASS**（17 套 TB + 30 项 python/其它，零 SKIP）
- **宿主自测 485 ok / 0 fail**；`check_ps1` 13 个 `.ps1` PASS；`check_doc_counts` PASS
- **上板默认 25 条 PASS**（A5+B4+C3+D5+E1+G7）；**段 F 3/3 PASS**（`trig=58221`）
- **C.1 这一轮直接撞上"视图被压缩"**：`period_bins=0 pb_exp=1024 pb_bad=1 zero=4` ——
  自洽性闸门当场判"不可信"，判据仍 PASS（`period_bins=0 ⇔ pb_bad=1`），
  **而不是报一个 1024 混过去**。这也补上了 v1.4.3 §27.4 里"`pb_bad=1` 分支没上板复现"的空缺。

### 未做（= 已写进结项 §5 的已知限制，不是漏项）

- ETS 2×/3× 压缩的**底层真因**仍未定位（判断办法：看 `pb_bad`）；`FEATX` 走任务字（M.3）、
  门禁减重（M.4）、`check_doc_counts`/`check_ps1` 扫描面（M.5/M.6）、板级切换延迟（M.7）。

## [v1.4.3] - 2026-12-08

**这一版把 `FMT 5`（ETS 放大视图）从"能出图但读数不可判"变成"可判 + 会自曝"**：
固件新增**自洽性闸门** —— 重建出来的周期与"命令的相位斜坡"不符时，`period_bins` 报 **0**、
`pb_bad=1`，并在收尾行追加 `pb_exp=`（期望值）。另外把 CI 的超时压线、产品报告的对外口径
一并收口。位流仍是 `core_v15`（没换）。

### 修复（`FMT 5` 的"2 个/3 个周期"）

- **现象**：同一会话两条 `FMT 5 CAP`，`step/delta/p/dN/drop` 逐位相同，`period_bins` 却是
  1024 与 512（甚至 341）—— 全库 66 条 `# ETS` 记录里 1024 有 19 条、512 有 13 条、341 有 2 条。
- **定案（v1.4.2 的 K.1）**：**不是估算器双稳**。固件那套整数公式是纯函数，53/53 条满足
  `period == (2048+zero/2)/zero`、5/5 条逐位复现；变的是输入 —— 两条 `CAP` 的 1024 个 bin
  逐点不同（`max|Δ|=1729`、1021/1024 个 bin）。
- **真因**：`zero` 从 2 变成 4/6 ⇒ 重建出来**是 2 个/3 个周期**，而命令的 `step` 只说 1 个
  ⇒ **这张图的"bin 排列"与相位斜坡不符，图本身是错的**（视图被压缩 2×/3×）。
- **修法（本版）**：`ets_capture()` 里算 `pb_exp = 2^32/step`（期望 bin 数；`step=4194304`
  ⇒ 1024），实测差 > 5% 就把 `period_bins` 置 0 并置 `pb_bad=1`。收尾行追加
  `pb_exp=` / `pb_bad=` 两个字段（追加式，PC 侧按名字取）。
  ★ 只在 `awg=1` 时判（DDS 拥有 DAC ⇒ 频率是我们写的，期望值才成立）；`awg=0` 是外部信号，
  期望不可知 ⇒ 保持旧行为。
- **`board_regress` 段 C 因此从"带"改成真判**：`pb_exp=1024` + `period_bins ∈ {1024, 0}` +
  `period_bins=0 ⇔ pb_bad=1` + `zero ≥ 2`。以前那一节把 `period_bins` 塞进"判据带"并回显，
  本质是绕过了一个未知。
- **未解的底层根因（重要）**：2×/3× 压缩来自哪里仍未定位（怀疑 `idx71` 在 `p=1` 那档没落到
  DDS，或 DAC 侧相位没精确相消）。本版只做到"**不再冒充正常**"——
  `pb_bad=1` 的抓包不要用来判断波形形状。要定位得示波器/ILA 看 DAC 引脚或相位累加器。

### 变更（CI 与流程）

- **CI 的 `timeout-minutes` 20 → 40**：末尾那步就是完整的 47 项门禁，本机 ≈12 min
  （`tb_rv_deep_prog` 一套 ≈8.5 min），2 核 runner 上原来压线。**调大而不是砍步骤** ——
  砍掉就等于"CI 不再跑完整门禁"。
- **`offline_gate.ps1` 新增 `-SkipSlow`**：跳过的只有 `tb_rv_deep_prog`，且**记成 SKIP
  （不算 PASS）**，明写在 usage 头里"只给本地迭代、发版前必须跑完整 47 项"。
- **新增 `docs/发版检查单.md`**：把"① 固件 → ② host → ③ 门禁 → ④ 上板 → ⑤ `-Only F`
  → ⑥ 从 tag 重建 ELF 比 sha → ⑦ Release 三重哈希"七步收成一页，附每步的期望数字。
  `dist/` 是 gitignore 的本地输出、最新资产在 GitHub Releases 也写在这页。

### 文档

- **`docs/产品报告_v1.md` 刷新到 v1.4.3 口径**（它是对外那份）：位流表换成 `core_v15`、
  门禁/宿主/上板三个计数、v1.4.x 的"软核常驻"定位、缺陷表补 v1.4.0–v1.4.3 四条、
  诚实清单补"ETS 视图偶发 2×/3× 压缩""板级延迟缺数字""门禁 12 min"。
- `docs/协议_v1.md`：§2.5-19c 收尾行字段表补 `pb_exp=`/`pb_bad=`；§3.8 的
  "2026-12-07 更正"改成"2026-12-08 收口"（写明真因与闸门）；§9-11 同步。
- `docs/分析_period_bins_双稳.md`：补"v1.4.3 按 §7 的建议实现了闸门，底层压缩仍未定位"。

### 身份

- 位流 **`core_v15`（未变）**：sha256
  `C20EF4CD787E58E4A3C7FC15AD97BE243DD2F6D68818E9EA41D671F795E9DEF6`（4,045,691 B），
  WNS 1.388 / WHS 0.020、DRC 73 全 Warning 0 Error。
- 固件 **`fw=1.4.3 bit=core_v15 xdc=v1`**：ELF sha256
  `78AC438A51BFBFCE9EF2C69C7998AEED326DCFA46A0C9535E499794F04179800`
  （`text 56,044 / data 76 / bss 46,280`；v1.4.2 是 55,864 / 76 / 46,456）。
- host 自测 **485 ok / 0 fail**（新增 ETS 闸门的正/负两条判据；v1.4.2 实测 484、v1.4.1 是 472）。
- 离线门禁 **47 项**（17 套 TB；本版未增删，`-SkipSlow` 只是可选项）。
- 上板默认 25 条（A5+B4+C3+D5+E1+**G7**）、`-Only F` 3 条。
- OCM：`_irq_stack_top 0x18BB8` ⇒ 真实余量 `0x19000 − 0x18BB8` = **0x448 = 1,096 B**。

## [v1.4.2] - 2026-12-07

**这一版只做"检测加固"，产品行为只有一处真修复**：`0x46540001` 不再等于"会压缩"
（`RVLOAD` + `CAP` 曾经每帧白等 ≈200 ms），以及把过去靠人记的东西变成机器判据
（`.ps1` 编码、门禁 TB 登记、CI 与门禁的关系、发版前必跑 F、Release 的 core 表）。

### 修复

- **★ `RVLOAD`（145 字 FEATX 镜像）之后，每个 1024 点取帧都会白等 ≈200 ms**
  （v1.4.1 的活病，根因是 v1.3.0 留下的判据过时）：`rv_img_zip_mode()` 的模式 1
  原来只认 `featver == 0x46540001`，而**内置 FEATX 镜像也发布这个值** —— 于是
  `rvz_feature()` 报 READY、每帧 `rvz_ack()` + `rvz_arm()`、`rvz_fetch()` 空转
  `RVZ_SPIN`（200,000 次 AXI 读）再判 skip。`RVLOAD zip` 退役后 `0x46540001`
  已经没有"会压缩"的含义了。
  修法：模式 1 额外要求 **`idx59 RV_WORDS == 1280`**（zip 镜像字数；builtin 145、
  deep 72、分派器 1280 但走 `0x46540003` 的模式 2）。
  host 判据：`J1` 四条（skip / **tap 一次都没武装** / `rvzs=00000000` / `words=145`）。
- **`NOIMG` / `NONE` 两条路径把 `rvzs` 一并清零**：以前 `rvz=skip` 会带着上一帧的
  `rvzs`（"没有压缩流"却报着一个 tap 现场）。现在 `rvzs=00000000` 就是
  **"tap 一次都没武装"** 的签名，板级判据直接读它。

### 检测加固（每条都对着一次真实事故）

- **`tools/check_ps1.py`（新，门禁项）**：含中文的 `.ps1` 必须 UTF-8 BOM，
  且每个 `.ps1`（递归 `scripts/`、`tools/`、仓库根）必须过 `PSParser`。
  同一天两次事故都能被它抓住：① `board_regress.ps1` 的 BOM 被 `edit` 吃掉 ⇒
  `powershell -File` 报"Try 缺少 Catch"；② `build_fw.ps1` **从来没 BOM** ⇒ PS 5.1
  按 ANSI 读时汉字的字节对把**换行吃掉**，下一行 `$BitTag = 'core_v15'` 被并进注释，
  构建"成功"但固件印 `bit=`（空）。顺手补了 `tools/ps/sd_session.ps1`、
  `tools/ps/host/build_and_run.ps1` 的 BOM。
- **`tools/analyze_ets_period.py`（新，门禁项，9 条自测）**：把固件 `period_bins` /
  `rms` / `zero` 的算术在 python 里**逐行复算**。它定案了那个悬了两周的 512/341：
  **不是算法双稳** —— 同一会话两条 `FMT 5 CAP` 的 1024 个 bin **逐点不同**
  （`max|Δ|=1729`、**1021/1024** 个 bin、`zero 4→6`），而 **5/5** 条记录离线复算与
  固件上报**逐位全等**；全量 38 份抓包 / 53 条 `# ETS` 满足
  `period == (2048 + zero/2)/zero`（**53/53**）。根因是这套视图的**过零裕量只有
  1 LSB**（某帧 801/802/803 三个 bin `|bin−mid|=1`，同一处抖出 3 次过零把 `zc` 从 4
  抬到 6 ⇒ 512 变 341），而 `period_bins` 是 `2048/zc` 的**整档跳变**。
  报告：`docs/分析_period_bins_双稳.md`（含"要真判它得先改成弱过零报 0"的建议）。
- **`verify_rvz.py` 的 `--expect-len/--expect-crc` 从"只打印"改成硬判**，板上
  `G.6` 因此升级成 **`G.7`**：拿 `STAT` 的 `rvzn/rvzc` 去硬判**线上 payload** 的
  字节数与 `crc32`。依据是 `frame_bin_rvz()` 把结果区 `g_rvz_words[0..4*len)`
  **逐字节原样**发出去 ⇒ 结果区快照 == 串口字节流 == 协议解码器，三方对齐。
  上板实测 `rvzn=224 / rvzc=918ec493` 与线上 payload 完全一致。
- **`tb_bus` 收尸，并进第 1 类门禁**：4 项失败只有 1 个根因 —— 台子停在 v1.0.0 骨架
  （`2d2cc35` 之后没动过），没有 commit **`2c306f1`** 给 `board_top` 新加的
  `cpu_hold` / `irom_win_*` 端口；`cpu_rst_eff = ... | cpu_hold` 于是变成 **x**，
  CPU 一条指令都没跑（`pc=0`、`mcycle` 却到 300088）。
  按"这颗台子里没有 `rv_bridge`"的语义把输入接死（**四条判据一个字符没改**）：
  4/4 PASS、8,200 拍、连跑三次逐字节相同。**修好就跑** —— 它烂了三周就是因为没人跑。
- **`tb_rv_dispatch_prog` 新增 `# LAT` 统计**：切换延迟从"37..42 拍"这种单点变成
  `n=5 min=37 mean=41 max=49` 拍 ⇒ **1.02 / 1.13 / 1.35 µs** @36.326 MHz。最后那个
  49 拍是"紧跟上一个 body"的样本（旧口径只报 4 个切换点，看不到这条尾巴）。
- **`docs/门禁清单.md`（新）**：门禁里 **17 套** TB（附 pass 数）+ 其余 **45 套**
  为什么不在 + 进门禁的四个条件 + 加新 TB 的五步 + `tb_bus` 的完整根因。
- **CI 与门禁对齐**（`.github/workflows/ci.yml`）：补 4 个自测（`verify_deep_trig` /
  `verify_bode` / `verify_rvz --selftest`、`check_ps1`）与 2 套 TB（`tb_rv_task`
  0.23 s、`tb_rv_dispatch_prog` **85.5 s**），并在顶部写清"CI 是快子集、完整 47 项用
  `offline_gate.ps1`"——顺带记下"CI 末尾那步就是完整门禁，本机 ≈12 min，`timeout` 20 min
  在 2 核 runner 上不宽裕"（要不要砍那一步是行为决定，留给下一轮）。
- **`release.ps1` 的 core 表补全**：`-PrintRow -Core core_v15` 不再打
  `purpose=? / evidence=?`；"当前板上这颗"从 `core_w5ai` 移到 `core_v15`。
- **"发版前必须跑一次 `-Only F`"写进 `board_regress.ps1` 的 `-Only` 说明**：
  v1.4.1 就漏跑过（`docs/上板记录_v1.md` §25.6 记着），代价只有 2.5 min，没理由靠记性。

### 文档

- `docs/协议_v1.md`：§3.2 与 §9 新增 **两条已知行为** —— ① `PRE` 在 CSV 档下发的是
  **文本帧**（`PRE 127` = 587 KB / 128 行，不是"丢了 128 帧"）；② `period_bins` 的
  512/341 是"输入不同 + 1 LSB 敏感"，不是算法双稳。
- `docs/分析_period_bins_双稳.md`（新，K.1 报告）；`docs/门禁清单.md`（新，M.2）。
- `docs/README.md` 索引补 `门禁清单.md`。

### 未做（明确写）

- **`period_bins` 仍不进判据带之外**：要做成可判的量得先让固件在"弱过零"时报 0
  （报告 §7 有方案），那是行为变更，留给下一版。
- **R14（IROM 异步复位）仍然不做**（`RTL_CAPS.bit2` 恒 0），理由见 `docs/寄存器表_v1.md` §16.6。
- **板级切换延迟**仍只有台子数字（1.02/1.13/1.35 µs）；示波器/GPO 测量没做。
- CI 的 `timeout-minutes: 20` 没动（见上）。

### 身份

- 位流 **`core_v15`（未变）**：sha256
  `C20EF4CD787E58E4A3C7FC15AD97BE243DD2F6D68818E9EA41D671F795E9DEF6`（4,045,691 B），
  WNS 1.388 / WHS 0.020、DRC 73 全 Warning 0 Error。
- 固件 **`fw=1.4.2 bit=core_v15 xdc=v1`**：ELF sha256
  `C225826170C68BC367038683A45D0FE8C165B06A20AA71E041FCAB131F151040`
  （`text 55,864 / data 76 / bss 46,456`；v1.4.1 是 55,840 / 76 / 46,480）。
- host 自测 **484 ok / 0 fail**（v1.4.1 是 472；+12：J1×4、M4a×4、M4b×1、M4c×2、M5×1）。
- 离线门禁 **47 项**（17 套 TB + 30 项 python/其它；v1.4.1 是 43 项）。
- 上板默认 25 条（A5+B4+C3+D5+E1+**G7**）、`-Only F` 3 条。

## [v1.4.1] - 2026-12-07

**把 v1.4.0 交出去的四件事一起收口**：RVZ 也走任务字（B1 的另一半）、退役
`RVLOAD zip` 腾出 OCM、`STAT denv=` 不再说谎、`FEATX` 在错的镜像下明确 501。
**位流没换**（仍是 `core_v15`）—— 这一版全部是固件 + 工具 + 文档。

### 新增（B1：RVZ 走任务字；v1.4.0 只做了深包络那半）

- **`rv_img_can_zip()` → `rv_img_zip_mode()`**（1 = 内置 zip 镜像自己轮询
  `idx32`；2 = 常驻分派器，由 PS 投 `task 1`；0 = 压不了）。分派器还要 `RTL_CAPS.bit4`。
- **`rv_task_run()` 拆成 `rv_task_post()` + `rv_task_wait()`**：RVZ 的投递与等完之间
  **必须**夹着 `fifo_drain()` —— 分派器的 zip 体一进去就写 `idx28` 取帧，而
  `tap_ready` 要等第 1024 个样本被弹出才立起来（`board/rv_zip.sv:232-240`）。
  顺序错了的症状是"体跑完了、`idx30` 发布被 `tap_busy` 挡掉"（`rv_zip.sv:292`）⇒
  `res_done` 永远 0 ⇒ 每帧白等 222 ms。所以硬顺序是
  **ack(`idx30=0`) → arm(`idx32`) → 这一帧弹完 → post(`idx79`) → wait(done) → 拉结果**。
- **帧内投递不许说话**（`quiet=1`）：那时正在发二进制帧流，插一行 ASCII 会让 PC 侧
  CRC 当场崩。失败只落在 `STAT` 上：`rvz=skip` + `rvzs` 最高位置 1（正常值 bit31 恒 0）。
- **`rvz_fetch()` 多一个 `spin_max`**：任务字模式下传 **1**（已经等过 ACK done，
  发布必然已经发生）；再等 200 ms 只会把真故障伪装成"慢"。
- **host 假模型里真的建了分派器**（v1.4.0 只记账）：`g_host_rv_ack` /
  `g_host_zip_pending` / `g_host_task_runs`，冻结之后**等任务字**才压。这是唯一能
  在离线判"顺序对不对"的手段 —— 顺序错 → 永远 pending → 固件超时 → 判据红。

### 修复（三处"说谎"）

- **A.2 `STAT denv=` 三态**：原来只认 `0x46540002` ⇒ 载分派器时报 `none`，而 `FMT 6`
  明明能跑（task 2）。现在 `none / img / dispatch` 三态，判据在 `deep_env_hdr()` 一处。
  载分派器跑完一轮后是 **`denv=dispatch/1024`**（上板实证，见 §上板记录 25.3）。
- **A.3 `FEATX` 的前置判据**：只在内置载入镜像（`featver=0x46540001`）下成立。
  以前是"撞上去再说"：深包络镜像/分派器都不认 `0xF00D`，于是白等 200 ms 回 503；
  更糟的是这条命令**已经把 1024 字帧数据写进 IROM** ⇒ 常驻分派器被写成垃圾
  （现场只看到"FEATX 超时"）。现在：**写 IROM 之前**就 501 + 指路，
  host 判据用 IROM 写计数钉住"一个词都不写"。
- **A.4 `capture.py` 开头"丢帧"是误判**：`-Only F` 抓包里 `PRE 127` 那份 587 KB
  **全是 CSV 文本帧**（`CAP <seq> 1024 v0,v1,…`），二进制帧解析器当然数不到。
  实测：`cap_20261207_213810.bin` 587,618 B 文本 + 130 帧二进制（128×FMT 4 + 2×ENV），
  一帧没丢。**已知行为，不必修**。

### 变更（C.1：`RVLOAD zip` 退役，OCM −4,528 B）

- 删掉 `#include "rv_zip_prog.h"` 与 `zip` 词源；`RVLOAD zip` 回
  `501 not_impl (RVLOAD zip retired in v1.4.1: use RVLOAD dispatch)`。
  理由：那份镜像 **5,120 B const**，而它能做的事分派器全会（RVZ = task 1）。
  文件本身留在仓库（`tb_rv_zip_prog`、`gen_drift` 仍拿它比对），只是**不编进固件**。
- OCM：`_irq_stack_top` **0x19CA0 → 0x18AF0**（−4,528 B）、`_sd_buf_base` 0x1A000 → **0x19000**、
  `_sd_buf_size` 0x5FF0 → **0x6FF0**（28,656 B）。E.1 的目标是 `≤ 0x19600`，现在低 **0xB10**。
  余量（4 KB 对齐后的真实值）= `0x19000 − 0x18AF0` = **1,296 B**；离 `0x1A000` 的绝对余量 = **5,392 B**。

### 工具 / 门禁 / 上板回归

- **新增 `tools/verify_rvz.py`**（含 `--selftest` 3/3）：用 `protocol.py` 里**自己那份**
  RVZ 解码器把抓包里的 `FMT 3` 帧解出来，判 flags（bit4 置 / bit3 清 / bit0 清）、
  ns、点数与 12 位范围。固件的 `rvz=ok` 是"软核自己发布的流"自证，这一条是
  "串口上那帧 payload 也合法"的**独立**证据（两份实现互证）。
- **`verify_deep_env.py` 修一处误判**：参照帧只认 **LE16 普通帧**（`flags == 0`）。
  `FMT 2/3/5` 也是"非包络帧"，但它们不是"把记录区按顺序吐出来"的那一档 ——
  段 G 末尾加一条 `FMT 3 CAP` 后，RVZ 的 1024 点混进参照，`--expect-n 3072` 直接判错
  （实测报 "FMT 4 一共吐了 10240 点"）。
- **`board_regress` 段 G 从 4 条涨到 6 条**：G.5 `STAT rvz=ok`（分派器下 RVZ 真的
  走任务字、且逐点比对通过）、G.6 `verify_rvz.py` 独立解码。**上板 6/6 PASS**。
- **`build_fw.ps1` 的缺省 `-BitTag` 从 `core_w5ai` 改成 `core_v15`**：不带参数编出来的
  就是与板上那颗同源的发行固件（`fw=1.4.1 bit=core_v15`，ELF sha 逐字节可复现
  = `2A04D56F…`）。以前缺省是 `core_w5ai`，一不显式给 `-BitTag` 就印出错的 `bit=`。
- **`build_fw.ps1` 补 UTF-8 BOM**（它是含中文的 `.ps1`，之前没有 BOM 是侥幸）：
  Windows PowerShell 5.1 按 ANSI 读 BOM-less 文件时，某些汉字的字节对会把**换行吃掉**，
  于是**下一行代码被并进上一行注释**。本轮实测到的症状：`$BitTag` 的缺省赋值被吞，
  编出来的固件印 `bit=`（空）而构建"成功"。带 BOM 后一切正常 ——
  这就是 `docs/交接_v1.4.0` §8 第 3 条坑的**另一个变种**（不是写坏文件，是**静默改语义**）。
- 上板默认 **24 条**（A5+B4+C3+D5+E1+G6）、`-Only F` +3；`board_regress.ps1` 的缺省
  三件套也一并改成当前发行态（`core_v15` + 它的 `ps7_init.tcl` + `-BitTag core_v15`）。

### 未做（明确写）

- **`period_bins` 双稳态仍未定位**：同一会话、数字参数逐位相同的两条 `FMT 5 CAP`
  给出 512 和 341（抓包 `cap_20261207_190528`）。要定位得上示波器看 DAC 引脚
  （怀疑 4 样点/周期时的台阶/毛刺）。段 C 因此只判确定性三条。
- **R14（IROM 异步复位）仍然不做**（`RTL_CAPS.bit2` 恒 0）：三条理由见
  `docs/寄存器表_v1.md` §16.6 —— 接 `cpu_rst_eff` 会丢 RVLOAD 的写、给读数据加
  异步复位会破坏 1R1W BRAM 推断、"释放瞬间读到旧字"在 `myCPU.sv:335-345` 里不可达。
- **`tb_bus` 那 4 项陈旧失败**：修前修后一样、不在门禁里；要么修，要么标 legacy。
- **板级"切换延迟"仍只有 1 ms 分辨率**（台子 37..42 拍 ≈ 1 µs）。要真数字得加
  GPIO 翻转 + 示波器。

### 身份

- 位流 **`core_v15`**（**未变**）：sha256
  `C20EF4CD787E58E4A3C7FC15AD97BE243DD2F6D68818E9EA41D671F795E9DEF6`（4,045,691 B），
  WNS 1.388 / WHS 0.020、DRC 73 全 Warning 0 Error。
- 固件 **`fw=1.4.1 bit=core_v15 xdc=v1`**：ELF sha256
  `2A04D56F0C59EFA0D67847DFB03FE9E13C18862F2AAA3282E969B103EC8A7472`
  （text 55,840 / data 76 / bss 46,480）。
- host 自测 **472 ok / 0 fail**（v1.4.0 是 457；+15 条新的 B1/B2/A2/A3/C1 判据）。
- 离线门禁 **43 项**（16 套 TB；本版新增 `verify_rvz --selftest`，TB 未增删）；上板默认 **24 条**（A5+B4+C3+D5+E1+G6）、
  `-Only F` +3。

## [v1.4.0] - 2026-12-07

**软核终于"常驻"了**：`RVLOAD dispatch` 装一次，之后每换一个功能只是**写一个 `idx79`
任务字 + 等 ACK** —— 不停核、不重写 IROM、不复位。这是 v1.1 起就挂在债务清单上的
"无复位切换功能"，到这一版才真正落地。顺带把 A 的三处遗留收口，并为塞下新镜像
腾出了 OCM。

### 新增（B1：常驻分派器）

- **`sim/gen_rv_dispatch.py` → `sim/prog_dispatch.hex` + `sw/ps/rv_dispatch_prog.h`**：
  1280 字的常驻镜像 = 57 字分派器 + 120 字 RVZ 体 + 30 字深包络体（补到 1024）
  + 256 字 CRC32 表（zip 体里 `0x0002_1000` 是绝对地址，表必须钉在 word 1024）。
  两段函数体**位置无关**（内部只有 PC 相对跳转，`lui` 全是数据/MMIO 地址），
  所以放在非零偏移上只需要补**一个词**（尾部哨兵 `j` 改成 `j <done>`）。
- **任务字 / ACK 契约**（`docs/寄存器表_v1.md` §16.4a）：

  | idx | 方向 | 位域 |
  |---|---|---|
  | 79 `RV_TASK` | PS 写 / 软核读（第二视图） | `[15:0]` task（1=RVZ / 2=深包络 / 0=空闲）、`[23:16]` epoch、`[31:24]` k=n/1024 |
  | 80 `RV_ACK` | 软核写 / PS 读 | `[15:0]` task、`[23:16]` epoch 回显、`[24]` busy、`[25]` done、`[26]` err |

  ★ **epoch 是正确性必需的**：分派器只在"任务字整个 32 位变了"时才动作，没有 epoch
  的话"同 task 的第二次请求"会被当成重复跳过 ⇒ PS 拿到**上一轮的旧结果**，而长度/格式
  全对（静默错帧）。★ **`k` 走任务字是为了彻底不写 IROM**（写 IROM 必须 `HOLD=1`，
  那正是要消灭的"停核重载"），所以 `n` 是**运行时输入**而不是生成时的常量。
- **`RVLOAD dispatch`**：装载常驻镜像（`featver=0x46540003`）。`deep_env_capture()`
  按 featver 选路：分派器 ⇒ 邮箱；`0x46540002` ⇒ 老路径（HOLD + 描述字，保留兼容）。
- **`tb_rv_dispatch_prog`（新门禁项，75 pass）**：真 myCPU + 真 `board_top`，一次装载、
  三次切换 + 一次"同 task 新 epoch"重请求。硬证据：**IROM 窗口全程只写 1281 次**
  （1280 字 + 头字）、**HOLD 只上升 1 次**、**`idx56 PLSEQ` 全程只增不减**、
  第二次 RVZ 输出与第一次**逐位相同**、深包络 `k=1` ⇒ 1024 桶 == 单样本参考
  （证明 `n` 真是运行时的）、PS 撞拍 `idx79` 571 次 0 次错。
  实测：认下 **37..42 拍**（< 1 ms）、RVZ 跑完 51,020 拍（1.405 ms）、
  深包络 n=1024 跑完 23,722 拍（0.65 ms）。

### 修复（两个都是"看不见"的那种）

- **★★ 软核根本够不着 `idx79/80`**（core_v13 的缺陷，本轮由 `tb_rv_dispatch_prog`
  用真 CPU 跑出死循环后定位）：`board/soc_bus.sv:107` 的 `mmio_idx = addr[7:2]`
  **只有 6 位**，`board_top` 又零扩展成 7 位 ⇒ 软核**永远产生不了 79/80**，
  `rv_bridge` 里 `cpu_rd_idx == 79` 是死条件。实测：CPU 读 `0x1000_013C`（idx79）
  被板级译成 **idx15**（命中 CLINT 的 `MTIMECMPH`，读回 0）；CPU 写 `0x1000_0140`
  （idx80）落在 `rv_deep` 的 `DP_ADDR` 上。**PS 侧一直是好的**，所以 `tb_rv_task`
  （只驱动 PS 侧 + 手工给 `cpu_rd_idx`）全绿，掩盖了这个洞。
  修法：`mmio_idx` 扩到 7 位（`addr[8:2]`）、`board_top` 去掉零扩展。
  副作用：`0x1000_0100..0x1000_017F` 从"别名回 0..63"变成真正的 idx64..127；
  既有 CPU 程序全在 `0x00..0xFC` 内（`sim/scan_mmio_alias.py` 扫了 112 处 CPU 侧
  MMIO 访问，只有 3 处落在新页，都是新代码），`tb_rv_deep_prog` 112 /
  `tb_rv_zip_prog` 23 / `tb_rv_prog` 19 重新钉过。
- **`RTL_CAPS` 的 bit4 静默丢失**：低 5 位都用上之后写成 `4'b1_1011` 会被截断成
  `1011`，读回 `0x0F0B` 而不是 `0x0F1B`。iverilog 只给一句
  `extra digits ... truncated to 4 bits` 的警告 —— `tb_rv_task` 抓到了。
  修法：最后一个字段改 5 位，并在 RTL 里写清这个坑。
- **`RTL_CAPS.bit1` 从"邮箱可用"降级为"寄存器存在"**，另立 **`bit4` = 邮箱在 CPU 侧
  可达**。固件只认 bit4（`RTL_CAP_RV_TASK_OK`）。core_v13/v14 的 bit1=1 但 bit4=0，
  固件遇到这种位流**在写任务字之前**就回 501（判据：`g_host_rv_task_writes == 0`），
  而不是写下去等 20 ms 再回 503 —— 后者会让现场去查一个不存在的"软核挂了"。

### 变更（OCM：为塞下 5 KB 的常驻镜像）

`.sd_buf` 必须 ≥16 KB（`sw/ps/link_ps_v1.ld` 的 ASSERT），而 v1.3.2 的余量只剩 **24 B**。
两处"两组缓冲从不同时存在"的合并，共腾出 **10,752 B**：

- **`BODE` 的单行缓冲两块合一**（6,176 + 2,560 → 6,176，省 **2,560 B**）：
  `fn_bode` 的两个 auto 分支都是 **tail `return`**，进分支时它自己的缓冲一个字节都没用；
  两边都"从 b[0] 重写整行 → `uart_puts` → 丢掉"，从不读残留。
- **FFT 工作区与估计器暂存共用同一块 8 KB**（省 **8,192 B**）：`scope_v1.c` 的
  `g_fft_re/g_fft_im` 改为指向 `estim.c` 的 `est_re/est_im`（`estim.h` 里 `extern`）。
  `fn_fft`（用 `g_fft_*`）与 MEAS/BODE 的估计器（用 `est_*`）从不同时存在。
  ★ **硬契约**：`fn_fft` 里必须**先把 `g_fft_re/im` 用完（bin/mag/thd 全算完），
  再调 `est_*`**；反过来就在自己的数据上写。代码里两处都写了注释。

结果：`.sd_buf` 余量 24 B → 见下（`_irq_stack_top` 到 `_sd_buf_base` 的距离）。

### 未做（明确写：**RVZ 还**没走任务字）

- **`rvz_fetch()` 仍是"arm tap → 等 res_done"的老路**，所以 `rvz_feature()` **不**把
  常驻分派器算成"能压 RVZ"（第一版我算进去了，是错的）：算进去会让每帧 arm tap 起来
  白等 `RVZ_SPIN`（≈222 ms/帧）最后还是 skip —— 正是 v1.2.0 那个"看着像死机"的病。
  正确接法是 **先 `idx32` arm tap、再写 `idx79 = task 1`**（zip 体一进来就消费
  `tap_ready`，而 `rv_zip.sv:292` 的 idx30 发布被 `tap_busy` 门控）。
  ⇒ 用 `RVLOAD dispatch` 时 `STAT rvz=` 会如实报 `skip`（分派器里虽然有 zip 体，
  但固件今天不点这道菜）。
- **R14（IROM 异步复位）仍然没做**（`RTL_CAPS.bit2 = 0`）：评估结论见
  `docs/寄存器表_v1.md` §16.6 —— 接 `cpu_rst_eff` 会丢写、给读数据加异步复位会破坏
  1R1W BRAM 推断、而"释放瞬间读到旧字"在 myCPU 里不可达。**无可复现竞态 ⇒ 不改**。
- `idx56 PLSEQ` 现在是**每圈轮询 +1（约 2 MHz）**，不再是 `fs/1024 ≈ 113 Hz`。
  判据只判"增长"，没问题；但日志里看到的数值会大很多（实测 20047）。
- 分派器的"认下"与"跑完"是**两个**时间量（认下 ~40 拍、跑完 0.65–1.4 ms）。
  固件把"认下"当切换完成、"done"当结果就绪，两个上限分开（`SCOPE_RV_ACK_TIMEOUT_MS`
  = 20 ms 与调用方的 4000 ms）。

### 工具 / 门禁 / 上板回归

- **离线门禁 41 → 42 项**：+`tb_rv_dispatch_prog`（75 pass）；`gen_drift` 从 7 个生成物
  涨到 **9 个**（+`prog_dispatch.hex`、`rv_dispatch_prog.h`），并挂上
  `gen_rv_dispatch.py --selftest`。
- **`board_regress` 新增两节（都 opt-in）**：
  - **段 F 整环真触发**（`-Only F`）：`PRE 127` → `CAP t` → `FMT 6`，验"n=131072 时
    跨越仍落在 `pre±2`"+"`FMT 6` 吃的就是这份触发式记录（逐桶 1024/1024）"。
    实测跨越在 `v[130047]`（`pre-1`）、记录里 **2 处**跨越（1 Hz 方波 × 1.13 s，
    物理上正确 —— 旧判据文案写的"恰好 1 处"已改）。
  - **段 G 常驻分派器**（`-Only G`）：`RVLOAD dispatch` 一次 + 三轮
    `FMT 4 CAP` / `FMT 6 CAP`，判 **`plseq` 连续增长**（复位就会归零）、三轮都出
    1024 桶、最后一轮仍逐桶正确。

### 身份

- 位流 **`core_v15`**：sha256
  `C20EF4CD787E58E4A3C7FC15AD97BE243DD2F6D68818E9EA41D671F795E9DEF6`
  （4,045,691 B）；**WNS 1.388 / WHS 0.020**、DRC **73 条全 Warning、0 Error**；
  LUT **38,330** / FF **30,465** / BRAM 114.5 / DSP 15。
- 固件 **`fw=1.4.0 bit=core_v15 xdc=v1`**：ELF sha256
  `FA8FC88C9EEC3E523278448F0C3CF87E0622828D9E19E3C590D4099A5F5AB37F`（host 自测 457 ok / 0 fail）。

## [v1.3.2] - 2026-12-07

**一颗新位流 + 配套固件。一句话：深存储第一次能"等真硬件沿"了** ——
在此之前（v1.0.0～v1.3.1）`FMT 4` 的触发时刻永远是固件写 `DEEP_CTL.force` 决定的，
`TRG 1` 对深存储等于无效；`trig_ptr` 永远贴住 arm 点，"预触发"其实是同一个自由运行环
的相邻两截。同时把 B1 的**地基**（软核任务字邮箱）放进这颗位流，为下一轮"无复位切换
功能"铺好通道。

### 修复（A1：这是本版最值得写的一段）

- **`TRG 1` 之后、触发之前一个样本都不进 FIFO**：`xadc_sampler` 的写闸门是
  `wr_en = run && (!trig_en || trig_fired)`，而 `deep_mem.wr_en` 接的正是 `fifo_wr`
  ⇒ **预触发历史在物理上不存在**。原计划（交接 §2 A1）写的是"纯固件：不写 force
  改等 done"，**这个计划是错的** —— 不写 force 只会得到一份"接缝位置随机、预触发区
  是上一轮残留"的记录，而帧长/CRC 全对（本项目最怕的静默错帧）。
- **修法（RTL，`core_v13`）**：`idx65.bit3` `TRIGOPEN`（**电平**寄存器）把写闸门里
  "等触发"那一半旁路掉：`trig_ok = !trig_en || trig_fired || trig_open`。
  **`trigger_unit.enable` 一个字节没动**（仍然只有 `trig_en & adc_run`）⇒
  "触发判定开着"和"FIFO 照写"第一次能同时成立。
  `TRIG_OPEN_EN` 参数默认 0 ⇒ 不接这根线的 13 套老 TB 逐拍不变。
- **固件（`CAP t`）**：读 `idx81 RTL_CAPS` 自证（**没有就 501，绝不"写完再试"**）→
  置 bit3 → 排空 pre 个**真**样本 → 清 `fired` → `arm|bit3`（**不写 force**）→
  等 done（上限 = `deep_timeout_ms(n) + SCOPE_DEEP_TRIGWAIT_MS(2000)`）→
  收回 bit3 **并把 `fired` 一起收回**。
  超时文案按 `idx45.TRIG_ST.fired` 分成 `no trigger in`（信号没来）与 `no done in`
  （沿来了但没录满）—— 现场才知道该查信号还是该查排空。
- **`CAP t` 是参数不是命令**：命令表仍是 **21 条**（`argc` 0 → -1）。`CAP` 一字不改，
  仍是 v1.3.1 的行为 —— 不让 `TRG 1` 顺带改变 `CAP` 的语义，否则 FMT 4 的老脚本会
  **无声地**变成"可能等 2 s 才回"。
- **收尾行只追加两个字段**：`# DEEP n=.. frames=.. trig=<u16> mode=<f|t>`。

### 新增（A2：两条 BODE 路径的跨模式对拍）

- `tools/verify_bode.py` 新增 **C6（跨模式）**：按回包形状识别实现（有 `re=/im=` ⇒ ARM，
  只有 `a=` ⇒ auto），同 n 两种模式都在才判；**按频率取最近点配对**（不按索引），
  `f ≥ 1 kHz` 判 `|Δa|/max(a) ≤ 2%`，`< 1 kHz` 只比比值 0.9–1.1（越界只 WARN）；
  没有共同 n / 一个点都没配上 ⇒ **SKIP（不算 PASS）**。自带 `--selftest` 6 例。
  顺带把 C4/C5 的分组改成 `(mode, n)`（混合抓包不会再把 ARM 与 auto 当成"重复性"
  按索引比）—— 14 份真实抓包逐行 diff：**单模式输出零变化**。
- 实测数据：n=256 的 `a=` 全表跨度只有 0.8–1.1%，C4 重复性 0.03–0.32% ⇒ 2% 容差有
  6 倍余量；真正贴边的是**频率配对**（PL 纯 Q16 递推末点 19541 vs ARM 钉的 19953 =
  2.065% > 2%）⇒ 真实跑出来必然是"配对 255 / 未配 1"。

### 新增（B1 的地基：软核任务字邮箱）

- `idx79 RV_TASK`：PS 写 / **软核第二读视图读**（`[15:0]` task id、`[31:16]` 参数）。
  **必须有第二读视图**：软核读 `idx ≥ 16` 走"PS 优先"的 mux，PS 正在发事务的那一拍
  会读到 PS 那个寄存器 —— 症状是"偶发认错任务"，而回包/长度/CRC 全都正常。
- `idx80 RV_ACK`：软核写 / PS 读。**这是 CPU 写白名单里唯一新增的一条** ——
  邮箱只告诉软核"该干哪件事"，**不给任何配置写权限**（`docs/规格_W7软核压缩.md:35`
  的铁律：DAC / 采样率 / 触发 / 通道）。
- `idx81 RTL_CAPS`（只读常量）：bit0 预触发放行 / bit1 邮箱 / bit2 IROM 异步复位 /
  bit3 软核读口扩展，`[15:8]` = core 序号。core_v13 读回 **`0x0000_0D03`**；
  core_v12 及以前没有译码 81 ⇒ 读回 0 = "什么能力都没有"，正好是固件要的三态判断。
  **为什么需要它**：`VER` 的 `bit=core_v12` 是**编译期字符串**，不是从板上读出来的，
  拿一颗老位流烧上去固件照样自称 v1.3.1、写下去的新位被静默忽略。

### 工具 / 门禁

- **`tools/verify_deep_trig.py`（新）**：判"这份记录到底是不是硬件沿定住的"——
  `mode=t` **本身不能证明什么**（force 也能回一份完整记录），承重的是
  **pre/post 接缝上有没有真跨过阈值** + 两侧各 64 点稳 + 台阶 ≥200 码；
  再配一次 `CAP`（force）的**反面对照**（接缝必须**不是**跨越）。
  `--selftest` 11 例，含"跨越偏 −1（RTL 实测偏移）必须仍 PASS""偏 −3 必须 FAIL"。
- **`scripts/offline_gate.ps1` 37 → 41 项**：+`tb_deep_trigopen`（6 pass，含消融：
  把闸门恒 0 ⇒ **冻不住**）、+`tb_rv_task`（6 pass，含 PS 每拍撞拍 8 拍 0 次错）、
  +两个判据的 `--selftest`。
- **`scripts/board_regress.ps1` 12 → 18 条判据**：新增**段 D**（真触发 5 条，含
  force 反面对照）与**段 E**（跨模式一致性），`-Only` 支持 `D`/`E`，
  `-BitTag` 参数化（换位流不用改断言）。
- **段 C 修掉两个"魔数依赖"**（都不是本版引入的回归）：`AWG 29107` 只有在实测
  `fclk/312 == 116,428` 时才撞上 `inc = 2^30`（历史 12 份抓包 6 次对 6 次不对），
  现在按固件 `awg_fs_conv()` 的整数除法算 `hz = fs_conv/4` 并在没对上时重试；
  `period_bins` 从 FAIL 条件降为判据带（见下面"未解"）。

### 身份

- 位流 **`core_v13`**：sha256
  `4ADFC49D841ECBACFD93FA776D139D1E8F52B73DA50BBD14F60E82434AAFD928`
  （4,045,691 B）；**WNS 3.029 / WHS 0.021**、TNS/THS 0、**DRC 73 条全 Warning、
  0 Error**；LUT 38,062（+15）/ FF 30,433 / BRAM 114.5 / DSP 15。
  （净 WNS/WHS 已扣 UU 0.300/0.100 ⇒ 真实 setup 3.329 / hold 0.121 ns。）
- 固件 **`fw=1.3.2 bit=core_v13 xdc=v1`**：ELF sha256
  `828E1AB2A47A94683BA7DEAFF860847452AF937C130C4FAB1F857E933D593AE8`。
  ★ **OCM 预算已经贴顶**：`.sd_buf` 必须 ≥16 KB（`sw/ps/link_ps_v1.ld` 的 ASSERT），
  本版 text +552 B 时 `_irq_stack_top` 从 0x1B000 涨到 0x1B010 ⇒ **直接链不上**
  （`SD buffer below 16 KB`）。是靠"把超时文案合并成一段 + 缩短三条错误串"才压回去的。
  下一版要加代码，得先腾空间（候选：`SCOPE_BODE_LINE_MAX` 6176 B，但那是按最坏
  `re=/im=` 行算出来的，**不能随便砍**）。

### 上板

`board_regress` 段 D（真触发）+ 段 E（跨模式）首次通过，细节与原始回包见
`docs/上板记录_v1.md` §23。核心证据：

```text
# DEEP n=3072 frames=3 trig=15936 mode=t
T3 PASS  跨越在 v[2047]，比接缝 pre=2048 偏 -1 个样本（容差 ±2）
     （整条记录共 1 处跨越；1 Hz 方波的一屏 3072 点应该恰好 1 处）
T4 PASS  跨越点两侧各 64 点都稳在阈值两侧（前 64 点 max=2031 / 后 64 点 min=2055）
T5 PASS  跨越点两侧均值差 763.5 码 >= 200
[PASS] C6  n=256：143 个 >=1 kHz 的点 |Δa|/a 全部 <= 2.00%（配对 255 / 未配 1）
```

### 未做 / 未解（**别当成已做**）

- **"无复位切换功能"仍然做不到**：`idx79/80` 只到 RTL 手递手，**常驻分派器程序与
  固件切换逻辑还没写**；`RVLOAD`（HOLD + IROM）仍是唯一装载路径。好消息是通道已经
  铺好，下一轮写分派器时**不需要再动 RTL**。
- **R14（IROM 异步复位）没做**（`RTL_CAPS.bit2 = 0`）：评估后判"无可复现竞态"——
  接 `cpu_rst_eff` 会让 RVLOAD 的写**整段丢掉**（`board_top.sv:575-580` 的不变量），
  给读数据加异步复位会破坏 1R1W BRAM 推断（`sync_mem_dp.sv:26-28`），而"HOLD 释放
  瞬间读到旧字"在 myCPU 里不可达（`myCPU.sv:335-345` 只在 `icache_req_r=1` 时消费
  `irom_data`，复位期间恒 NOP）。理由与行号在 `docs/寄存器表_v1.md` §16.6。
- **R2（软核读口扩展）没进这颗位流**：已单独提交在 `feat/core_v13` 分支（`1498d90`），
  **留作下一颗**（那一颗的 `RTL_CAPS` 会是 `0x0000_0D0B`）。
- **`period_bins` 双稳态（新发现的未解项）**：`AWG 29107` 与 `AWG 29108` 的 AWG 回包
  **逐字段相同**（`f=29108 div=2 inc=0x40000000 mode=coarse`），ETS 却分别给出
  `period_bins=1024/zero=2` 与 `512/zero=4`（`rms` 25–26）。历史 12 份抓包也是 6/6。
  段 C 因此只判确定性三条（`p=4` / `step=4194304` / `delta=4194304`），
  `period_bins` 进判据带并原样回显 —— **这条要下一轮定位，不要当成已解决**。
- **`CAP t` 只验到 `PRE 2`（n=3072）**：整环 `PRE 127` 的触发式采集没跑；
  `FMT 6` 吃"触发式记录"也没单独做成判据（它读的就是那份冻下来的环，应当成立）。
- `TLB`/`RV_TASK` 的端到端（切 3 次功能、`plseq` 连续增长）**没有判据** ——
  那要等分派器写出来才有意义。


## [v1.3.1] - 2026-12-02

**纯固件补丁：位流一个字节没变。** 一句话：**`BODE auto` 取完表把 DAC 交还软件** ——
扫频结束后板上不再留一路 sine；另外新增 `scripts\board_regress.ps1`，一条命令刷板 +
**12 条判据**，把 2026-12-02 抓到的四个"格式正常、只有数值错"的 bug 固化成发版必过的门。
位流仍是 `core_v12`（sha256 与 v1.3.0 逐字节相同），换的只有固件：
**`fw=1.3.1 bit=core_v12 xdc=v1`**。

### 修复

- **`BODE auto` 取表后补 `awg_off()`**：以前扫完 DDS 仍以 arm 时写下的 **sine / 100 Hz**
  驱动 DAC（`idx22.en=1`、`idx51=100 Hz` 细调），板上"扫完还有波形"，很容易被当成
  上一次 `AWG` 没关。现在与 ARM 路径的 `BODE <n>` 收尾一致（那边也 `awg_off()`）：
  `idx22.en=0` + `idx51=0`，**只摘 DDS、不重装 `dac_d`**（保留最后一次码值）。
- **源码注释里的版本标签**：6 处 `v1.3.1（P0-2）` → `v1.3.1（P2-5）`。深存储"等 done"上限
  随 n 缩放这件事在计划里的编号是 **P2-5**，不是 P0-2（P0-1 是 `rvz` 三态）。**纯注释**，
  不改变任何行为。

### 工具

- **`scripts\board_regress.ps1`（本版最值得写的一段）**：一条命令刷板 + 跑固定判据，
  正常输出 **`== board_regress: PASS (12 checks) ==`**。三段：
  - **A 整环包络**（`cap 170 s`）：`PRE 127` → `FMT 4`（128 帧）→ `FMT 6`，断言
    `VER bit=core_v12`、`RVLOAD featver=0x46540002 img=deep`、`# DEEP n=131072 frames=128`、
    `# DEEP_ENV buckets=1024 n=131072 groups=128`，并调 `tools\verify_deep_env.py` 做
    **逐桶 1024/1024** 比对（5 条）。
  - **B PL 自主扫频**（`cap 10 s`）：`BODE 256 auto` → 断言 arm 回包 `n=256 armed=1` →
    用 `tools\jtag_shell.py` 经 **JTAG 邮箱**轮询 `STAT`（`bauto` 的 done/busy/`ndone=255`）→
    `BODE auto` 取表 → 调 `tools\verify_bode.py` 校验点数/单调/量纲/12 位域（4 条）。
  - **C ETS 回归**（`cap 45 s`）：`AWG 29107` + `FMT 5` → 断言 `p=4`、`period_bins=1024`、
    `awg=1`、`MEAS vpp` 落在 **500..4095**（3 条）。
  - **为什么要有它**：2026-12-02 一天里抓到的四个 bug（`tap_busy` 门控、每帧 222 ms 白等、
    vpp 量纲 16×、PS 抢读）**全都是"帧长/CRC/回包格式正常、只有数值错"**，普通断言抓不到；
    这 12 条判据就是为它们写的（逐桶相等 / 量纲落域 / 表逐点自洽 / ETS 形状）。

### 身份

- 位流 **`core_v12` 未变**：sha256
  `31AE6EBB505771C0D2F3469F449C26A3DF7BCD0CD00249A37ECE4C365213433F`
  （WNS 2.108 / WHS 0.017 / DRC 73 Warning 0 Error），**本版没有重新综合**。
- 固件 **`fw=1.3.1 bit=core_v12 xdc=v1`**：ELF sha256
  `DA3E60DDD6FFB622C7BD2ADD48AE2D0E04FC4C96E3A99F444EE857F59C1B8026`
  （v1.3.0 是 `4CA33075…70FD2C`）。
- 宿主自测 **444 ok / 0 fail**；门禁 **37 项**（与 v1.3.0 同）。

### 备注

- **两个脚本坑**（都写进 `board_regress.ps1` 的注释了）：① 脚本必须存 **UTF-8 with BOM**，
  PowerShell 5.1 读无 BOM 的 UTF-8 会把中文读坏，报"字符串缺少终止符"；② 抓包里的
  `# DEEP` / `# DEEP_ENV` / `# ETS` 是**紧贴二进制帧尾**的、不在行首，正则不能用 `(?m)^#`。
- **`board_regress.ps1` 不进离线门禁**：它需要真板 + 串口（位流/ELF 由脚本自己烧），
  `scripts\offline_gate.ps1` 仍是 37 项、不碰板子。
- `docs\位流与构建清单.md` 未改（位流没变，清单里的 sha 仍有效）；`docs\协议_v1.md`、
  `docs\寄存器表_v1.md` 也未改（本版没有新命令、没有新寄存器）。

## [v1.3.0] - 2026-12-02

**新位流 `core_v12` + 三项功能（P0-1 / P2-5 / J2 阶段 B）+ 一个被门禁逼出来的性能修复
（AWG 流水）。** 一句话：**"位流有这个功能"不再当成"软核正在做"** —— `rvz` 判据改成三态，
装 `RVLOAD deep` 之后每帧 222 ms 的白等从根上没了；**`PRE` 上限 8 → 127**，131072 点
**整环**第一次在真板上录满、`FMT 6` 逐桶 1024/1024 全等；**扫频搬进 PL**
（`BODE <n> auto` 写描述字即返回）。代价写在明处：第一颗带 `bode_eng` 的 `core_v12`
**被时序门禁拦下（WNS 0.237 < 0.30，位流没写出来）**，给 `awg_dds` 插两级流水才回到
**WNS 2.108**。门禁 **37 项 PASS**，宿主自测 **444 ok / 0 fail**。

### 新增（P2-5 整环 + J2 阶段 B）

- **`PRE` 深度 0..8 → 0..127**（`pre = 1024×k`；`k=127` ⇒ `pre=130048` + 后触发 1024
  = **131072 点整环**，正好是 `deep_mem` 的容量）。这是 J1 的"全深度"第一次真的能造出
  全深度：v1.1.0/v1.2.0 只能用 `PRE 8` 造 `n ≤ 9216`，`FMT 6` 的 131072 分支只有离线
  自检覆盖过。
- **`deep_capture()` 等 done 的超时不再写死 500 ms**：改成
  `500 + 2×(n×1000/fs)`（`fs` 取当前档）。`n=131072` ⇒ **≈2.75 s**（板上 `503` 原文是
  `no done in 2772 ms`，同一量级）；旧的 500 ms **必然超时** —— 131072 点 @116.4 kSa/s
  光采集就 **1.13 s**，是旧上限的 2.25 倍。等待期间 `wdt_feed()`/`tick_poll()` 照常走，
  **不是把狗关掉**。
- **板上（一次抓包走完）**：`PRE 127` → `# DEEP n=131072 frames=128` →
  `# DEEP_ENV buckets=1024 n=131072 groups=128 min=573 max=2671`。再用
  `tools/verify_deep_env.py` 拿**同一份冻结记录**做 `FMT 4` / `FMT 6` 双视图重算，
  **1024 个桶逐桶完全相等（1024/1024）**。代价：回读 128 帧 × 2061 B ≈ **23 s**
  @115200 —— 这是"整环 = 128 帧"的物理带宽，不是卡住。
- **J2 阶段 B：PL 自主扫频器 `board/bode_eng.sv`（本颗新位流的主要新增）**：占
  `idx72..78`（`BODE_CFG / F0 / RATIO / N / AMP / ST / TBL`）。这段是 **PS 专页** ——
  软核只有 6 位 MMIO 窗口（`0..63`），碰不到这 7 个号，所以它与 J1 的软核读口、
  W7 的 tap **不抢号**。
- **`BODE <n> auto` / `BODE auto` 两步走**：前者校验 n、先按 BODE 口径写 `idx22`
  （正弦 / `off=128` / `en=1` / `amp=128`，否则会量到上一次 `AWG` 残留的三角波），
  再写 `idx73/74/75/76` 和 `idx72=0x0003_E801`（默认 1 ms settle + arm），**≤5 ms 返回**；
  后者读一次 `idx77`，`done=1` 时逐点读 `idx78` 的 **256×16 表**并发三行。
  PL 每点 **settle 1 ms + 抓 1024 点算 min/max**，扫频**不占 ARM、不占命令通道**。
- **`a=` 只有幅值、没有相位**：单位是 **12 位 ADC 码值（0..4095）**，与 `MEAS vpp`
  同一量纲（`BODE auto` 的第 2 行只有 `a=`，没有 `re=/im=`）；相位仍走 ARM 路径
  `BODE <n>`。`f=` 报 PL **递推的实际频点**（n=256 的末点是 19541 Hz，比名义表低 2.06%，
  因为硬件不钉末点）。
- **`STAT` 行尾新增 `bauto=<st>/<ndone>/<n>`**（在 `denv=` 之后、仍是整行最后）：
  `st` = `BODE_ST` 低 8 位（bit0 busy / bit1 done / bit2 cfg_err / bit3 pop_err /
  bit4 stall_err），`ndone` 是 8 位、**n=256 时饱和到 255** ⇒ 正常完成读到
  `bauto=2/255/256`。**判完成看 `done` + `BODE_N`（`idx75`），不要拿 `ndone==n`。**
- **抢 FIFO 时不产出"静默少样本"的表**：扫频期间任何 ARM 侧 FIFO 弹出都会让
  `bode_eng` 置 `pop_err` 收工（已完成点保留），`BODE auto` 回
  `503 fifo_conflict`。**宁可失败，不交一张少点的表。**

### 修复（P0-1：把"位流有这个功能"当成了"软核正在做"）

- **症状**：装了 `RVLOAD deep`（J1 的正常前置）之后，**每一条 1024 点取帧命令**都慢
  **≈222 ms/帧**；`BODE 128` 一场 **57 s**（v1.2.0 给 BODE 打补丁之前）、256 点 ≈**114 s**，
  在 60 s 抓包窗口里"看着像死机"。v1.2.0 的 `g_bode_busy` 只绕开了 BODE 这一条路，
  `CAP`/`PRE`/`FMT 6` 照样白等 —— 那是止血，不是根治。
- **根因**：`rvz_feature()` 只读 `idx33`（位流有没有 W7 窗口），**不看 `idx55`
  （zip 软核镜像在不在）**。而 `RVLOAD deep` 会把 IROM 换成深包络镜像、`idx55` 变成
  `0x46540002` ⇒ 下一帧 `frame_grab()` 仍然 arm RVZ tap，`rvz_fetch()` 跑满
  **`RVZ_SPIN=200000`** 次 AXI 读才判 `skip`（≈222 ms）。
- **修法：三态**。`RVZ_FEAT_NONE`（`idx33 != MAGIC`，老位流）/ `RVZ_FEAT_NOIMG`
  （有窗口、`idx55 != 0x46540001`，镜像不在）/ `RVZ_FEAT_READY`（两者都在）。
  `NOIMG` 与 `NONE` 一样**不 arm、不等**；`RVLOAD` 的**五条出口统一清缓存** ——
  失败路径也清，因为那时 IROM 已经半新半旧，**旧结论一律不可信**。
- **板上 A/B**：`RVLOAD deep` 后 `featver=0x46540002`，`STAT` 里 `rvz=skip` 且
  **`rvzs=0`（tap 一次都没武装）**；同一条 `BODE 128` 从 57 s 白等变成在 **25 s 窗口内
  正常回包**。`featver=0x46540001`（zip 镜像在位）时行为不变。

### 性能（R5-lite：AWG 两级流水，被门禁逼出来的）

- **第一颗 `core_v12` 被时序门禁拦下**：`bode_eng` 接进来后 WNS **0.237 < 0.30**，
  日志原文 `timing gate failed (WNS=0.237 WHS=0.008)`；两段式流程**没有写位流**
  （`impl_1/*.bit` 不存在）。**这是门禁价值的实证**：失败的位流没有机会被烧进板子，
  也不会留下"门禁红、产物还在"的脏 `.bit`。
- **最差路径在 `u_awg`**：`ph_reg → code_reg` 一条 **34 级组合逻辑**。给 `awg_dds` 的
  `ph → 波形 → amp` 链插 **2 级流水**（1 段 → 3 段），`code`/`valid` 延迟 **1 拍 → 3 拍**。
  DAC 更新周期 **8.6 µs**，**55 ns**（+2 拍 @36.36 MHz）只占 **0.6%**；`ph → code` 的
  映射**逐位不变**（同一拍算完的事分三拍做，不是换算法）。
- **WNS 0.237 → 2.108**（WHS 0.008 → 0.017），瓶颈回到已知的"深存储 BRAM → CPU"
  历史路径 —— 那条要动 `deep_mem` 结构，不在本版。
- **回归**：`tb_ets_phase` 按 `PIPE_LAT=3` 对齐、**期望值一字未改**；板上 `ETS` 仍
  `period_bins=1024 p=4 step=4194304`。

### 身份 / 门禁 / 自测

- 位流 **`core_v12`**：`artifacts/core_v12/min_proj/min_proj.runs/impl_1/soc_min_wrapper.bit`，
  **4,045,691 B**，sha256
  `31AE6EBB505771C0D2F3469F449C26A3DF7BCD0CD00249A37ECE4C365213433F`，
  2026-12-02 **19:24:19** 出。时序 **WNS 2.108 / WHS 0.017 / TNS 0 / THS 0**
  （真实余量 setup **2.408** / hold **0.117**，已扣掉 `0.300/0.100` 的 UU）；
  DRC **73 条全 Warning、0 Error**（`DPIP-1`/`DPOP-1`/`DPOP-2` 多数是 `u_bode` 的
  DSP 建议，`REQP-1839` 仍 20）；资源 **LUT 38,047 / FF 30,4xx / BRAM 114 / DSP 15**。
- 固件 **`fw=1.3.0 bit=core_v12 xdc=v1`**：`sw\build\v1\scope_v1.elf`，sha256
  `4CA3307570108616B20F7BC18B03E65FD072728BB26962551D233CAC8870FD2C`，
  `text 54,012 / data 76 / bss 56,504`。
- 门禁 **37 项 PASS**：新增 **`tb_rv_deep_prog` 112 pass**（真 CPU 跑 `prog_deep.hex`，
  5 组向量含 **131072 整环**）与 **`tb_bode_eng` 13 pass**；宿主自测 **444 ok / 0 fail**；
  `build_fw.ps1 -Twice` **reproducible=yes**。
- 上板验收：`VER/RVLOAD deep/PRE 127/FMT 4/FMT 6/BODE auto/ETS` 一次抓包走完，
  逐条原文见 [`docs/上板记录_v1.md`](docs/上板记录_v1.md) §21；位流身份见
  [`docs/位流与构建清单.md`](docs/位流与构建清单.md) §1。

### 未做

- **`BODE auto` 没有相位表**：PL 每点只算时域 `max−min`，`re=/im=` 仍只有 ARM 路径
  `BODE <n>` 有。256 点幅频表有了，**相频还是 128 点 FFT 那一套**。
- **`BODE auto` 的数值没做逐点参考比对**：本版验的是 arm/取表/量纲/回包完整性与
  命令通道不被占，`a=` 与 `f=` 的口径差（末点 19541 vs 19953）已写进协议，但没有
  参考仪器去判"这一点应该多少"。
- **512 点没做**：ARM 路径按格式化上限一行 ≈12.3 KB，要分帧或改二进制回包；
  PL 表只有 256 项，扩表是下一次位流的事。
- **J3 监护/自恢复没做**（v1.1 计划里的"中"优先级），`R2/R3/R9/R14` 四笔正确性债务
  **一笔没还**；`R5` 只做了 lite（AWG 流水，不是完整的 AWG 打拍重构）。W3 的 100 MHz
  域、W5B 的 TDC、W6 换介质都不在本版。
- **整环的回读代价没优化**：`PRE 127` + `FMT 4` 要回 128 帧 ≈23 s，期间命令通道被占；
  要"边录边看图"得等 W4 的窗口读。

## [v1.2.0] - 2026-12-02

**纯固件版本：位流仍是 v1.1.0 的 `core_v11`，一个字节没变。** `BODE` 点数上限 **4..16 → 256**
（中间到过 32 的是 `v1.1.1-dev` 开发档，未单独发版），并修掉一个**每帧 222 ms 的白等** ——
那 57 s～114 s 的"死机"不是扫频慢，是固件在等一个永远不会来的 W7 压缩结果。
修后 128 点 **65.8 s → 4.72 s**、256 点 **9.42 s**。门禁仍 **35 项 PASS**，
宿主自测 **403 ok / 0 fail**，`tools/protocol.py` 自测 **0 fail**。

### 新增（J2 阶段 A：BODE 256 点，零位流）

- **`BODE <n>`：`n = 4..256`**（原 4..16）。点数只是 `fn_bode()` 里的**软件数组**
  （`f/vpp/re/im`）加一张 Q16 档位表，**位流里一个寄存器都不用碰**；`n = 12` 仍走档案那 12 个
  频点，`n > 12` 一律走 Q16 等比频点（`round(10^(2.3/(n−1))×65536)`，**253 档 = 4..256**，
  表长跟 `SCOPE_BODE_PTS_MAX` 自动同步）。
- **回包格式一个字没改**：仍是三行 `# BODE n=… f=… a=…` / `# BODE re=… im=…` /
  `# BODE done=1`，逗号分隔、无空格，只是行变长。256 点三行实测 **2497 B / 2971 B / 13 B**
  （128 点第 1 行 1257 B）。
- **单行缓冲 320 → 6176 B，并改成 `static`**：按**格式化上限**算（每个 `s32` 最多 11 个字符，
  `10 + (256×11+255) + 4 + (256×11+255)` = **6157 B**，向上取到 32 的倍数）。
  留在栈上必然爆栈 —— 256 点时四个表 3,584 B + 缓冲 6,176 B ⇒ 栈帧 9,856 B，是 6 KB 主栈的
  **160%**。挪进 `.bss` 后 **`fn_bode` 栈帧 3424 B → 96 B**（`main→scope_poll_cmd→
  scope_exec_line→fn_bode→fft_run` 整条路径 **320 B ≈ 5%**）。代价：**`.bss` +7,968 B**、
  **`total` 98,300 → 106,496**；链接期 `SD buffer ≥ 16 KB` 断言仍成立（`_sd_buf_size = 24,560`）。
- **逐点喂狗**：板上实测 **36.8 ms/点** ⇒ 256 点 ≈ **9.4 s**，远超 A9 私有看门狗的 2 s
  （`SCOPE_WDT_LOAD`），所以每个频点在 settle + 两次 `frame_grab()` + min/max + 128 点 FFT
  **全走完之后** `wdt_feed()` 一次（与 `ETS` 的 256 步扫描同一写法），并 `tick_poll()` 让
  `g_ms`/节拍继续走。**这不是把狗关掉**：真卡在 `wait_ms()`/`frame_grab()` 里就执行不到那一行，
  2 s 后照样复位。代价：**整段 ≈9.4 s 命令通道被占**（主循环在 `fn_bode()` 里出不来，
  下一条命令要等扫完）。

### 修好（★ 本版最值钱的发现：每帧 222 ms 白等）

- **症状**：128 点一场 **65.8 s**；256 点在 60 s 抓包窗口里**一个字都没回**，看起来像死机
  （现场是重新烧板才"恢复"）。而同一抓包里 `STAT` 完全正常 —— `rvz=skip`、`pst=256`。
- **根因（七步）**：① `rvz_feature() != 0`（板上位流**有** W7）⇒ `frame_grab()` 对每个 1024 点帧
  都武装 RVZ tap（条件 `rvz_feature()!=0 && want==1024 && !g_ets_busy`）；② 板上**没载 zip 软核**
  ⇒ 软核不产出压缩流、`res_done` 永不置起；③ `rvz_fetch()` 的等待循环跑满
  **`RVZ_SPIN = 200000`** 次 AXI 读；④ ≈**222 ms/帧**（≈1.1 µs/次读）才判 `rvz=skip`
  （诚实：这一帧确实没有压缩流，不假装 `ok`）；⑤ BODE 每点两帧 ⇒ 128 点 = 256 帧 ≈ **57 s**；
  ⑥ 256 点 = 512 帧 ≈ **114 s**；⑦ 60 s 的窗口里截断 ⇒ 现场只剩"没回包"。
- **修法**：新增 `g_bode_busy`，BODE 扫描期间 `frame_grab` **不武装 tap**（与 `g_ets_busy`
  同一写法），BODE 的帧因此 `rvz=skip`。效果：128 点 **65.8 s → 4.72 s**、256 点 **9.42 s**。
- **另加单点硬超时** `SCOPE_BODE_PT_TIMEOUT_MS`（500 ms **+ 4 个名义帧时长**，默认 ≈**535 ms**，
  `RATE 32` 时 ≈1.06 s）：任何一点超时就 `# ERR 503 bode_timeout (point k took N ms)` 退出，
  DAC 照常交还、`g_bode_busy` 清零 —— **一条命令不允许把整机的命令通道焊死**。

### 身份 / 门禁

- 固件 **`fw=1.2.0 bit=core_v11 xdc=v1`**：`sw\build\v1\scope_v1.elf`，sha256
  `B53DE90A3554FB977F6AC5903F4602D0CE6F8F9A9CACF81567CC54680ECD8F8E`，
  `text 52,228 / data 76 / bss 54,192 / total 106,496`。
- 位流 **与 v1.1.0 的 `core_v11` 完全相同**（4,045,691 B，sha256
  `AE39D9593305B40096B53BE79199BF612376292C100E81C63FD650D3A0E05630`）——
  **本版纯固件，位流一个字节没变，不用重烧**。
- 门禁 **`offline_gate` 35 项 PASS**；宿主自测 **403 ok / 0 fail**；`tools/protocol.py` 0 fail。
- 上板验收（EES-331）：`BODE 256` 三行 2497 / 2971 / 13 B、`done=1`，之后 `STAT` 照常回包
  （`rvz=skip`）。详见 [`docs/上板记录_v1.md`](docs/上板记录_v1.md) §20。

### 未做

- **J2 阶段 B（自主/后台扫频、不占命令通道）仍需新位流**：现在 256 点要占住命令通道 ≈9.4 s。
  "≤5 ms 返回 + 后台扫"必须给 PL 加受门控的 `bode_eng`，方案、成本与两条硬约束见
  [`docs/决策_J2_BODE.md`](docs/决策_J2_BODE.md) §7（含"软核只有 6 位 MMIO 窗口、`16..63` 已被占满"）。
- 256 点只验了**回包完整性与耗时**，没做逐点幅相的参考比对：`a=` 仍是时域峰峰值、`re/im`
  仍是同帧前 128 点的 FFT，**两套刻度口径本版一个字没动**。
- 512 点没做：按格式化上限一行 ≈12.3 KB，那一步需要分帧或改二进制回包。

## [v1.1.0] - 2026-12-02

**J1「全深度 MIN/MAX 包络」进最终位流 `core_v11` + v1.1.0 固件。** 第一次上板失败
（`503 deepenv_timeout`），根因是 W7 tap 的发布门控；**修法纯固件、位流没重跑**，同一颗 `core_v11`
修完即过。修后三次抓包 `1024/1024` 桶逐桶全等；离线门禁 **35 项 PASS**（新增 `tb_rv_deep` **12 pass**），
宿主自测 **396 ok / 0 fail**。

### 新增（J1）

- **`FMT 6` = 全深度 MIN/MAX 包络**（只对 `CAP`）：软核扫**整份已冻结**的深存储记录，算 1024 个桶的
  min/max，回 **2 帧 ENV** + 收尾行 `# DEEP_ENV buckets=1024 n=<n> groups=<n/1024> min=<…> max=<…>`。
  `ENV` 位对它**没有影响**（它发的本来就是包络）；`PRE`/`PROD` 下回落 `FMT 1`（`STAT fmt=` 报 1）。
  前置不足一律显式失败：`idx20` 读回 0 ⇒ `501 not_impl`（不假装扫过）、4000 ms 等不到 DP done ⇒
  `503 deepenv_timeout`。
- **`board/rv_deep.sv`：软核深存储只读窗口 `idx16..20`** —— `RV_DP_ADDR(16) / RV_DP_DATA(17) /
  RV_DP_ST(18) / RV_DP_CTL(19) / RV_DP_ID(20)`，语义是 `写 idx16=偏移 → 下一拍读 idx17`
  （`idx17` 不做寄存，多插一级就会"包络整体滞后一个点"）；`idx18 = {res_err, done, valid}`、
  `idx19` 写 bit0 置 done / bit1 清 done、`idx20` 恒 `0x44503031`（"DP01"，位流探针）。
  读口是**两主 mux**（PS 视图 / 软核视图），两边互不污染。
- **`RVLOAD deep`**：深包络软核镜像 **72 字**，`featver` **`0x46540002`**（`sw/ps/rv_deep_prog.h`，
  由 `sim/gen_rv_deep.py` 生成；`--selftest` 用 RV32I 解释器真跑 n=3072 与 131072 两档并逐桶比对）。
- **`STAT` 行尾新增 `denv=<none|img>/<buckets>`**（**整行最后**，v3.10 及以前"最后一个字段是 `period`"
  的说法自本版起不成立）：`none/0` = 镜像不在位；`img/0` = 在位但没扫成功过；`img/1024` = 上次扫描
  真的发布了 1024 桶 —— **这是 `FMT 6` 唯一可信的成功判据**。
- **验收工具 `tools/verify_deep_env.py`**：同一份冻结记录，`FMT 4` 按顺序吐 `n` 点、`FMT 6` 出 1024 桶，
  PC 侧重算必须逐桶相等（能抓"软核读被 PS 抢一拍"这种每桶差一点的静默错）。退出码 0/1/2。

### 修好（上板当场抓到的两个坑）

- **坑 1：`tap_busy` 门控把"发布"静默吃掉** → `503 deepenv_timeout`（`cap_20261202_020218`）。
  `board/rv_zip.sv:292` 那条"写 `idx30` 即发布"被 `tap_busy` 门控，而 `tap_busy` 只有 ARM arm 过
  W7 tap 才为 1；J1 的软核不 arm tap、直接 `idx28/29` 压结果区 ⇒ `idx30` 写被丢弃 ⇒
  `idx32.bit1 res_done` 恒 0 ⇒ 固件白等 4 s。**软核其实已经算完、`idx19.bit0` 也置起来了。**
  修法（纯固件，未重跑位流）：完成判据改等 **DP 口 `idx18.bit1`**；结果区由 ARM 按 `写 idx28 → 读 idx29`
  自己读；不再读/校验 `idx30 res_len`；收尾写 `idx19.bit1` 清 done。宿主机新增**反向判据**
  "软核只置 DP done、从不发布 `idx30`，`FMT 6` 仍须成功"，把这个 bug 复现成红。
  **分界线：`idx28/29` 通用，`idx30/31/32.bit1` 只归 W7 tap。**
- **坑 2：软核读可能被 PS 抢一拍 ⇒ 必须有第二视图**。这种错帧长/CRC/收尾行全对，只有"同一份冻结记录
  的另一个视图"能判：所以判据固定为 **`FMT 4` 先、`FMT 6` 后**（`FMT 4` 会重新 arm 并捕获一帧，
  `FMT 6` 只扫冻结的那份、不重新 arm；顺序反了就是两份不同记录，比对不成立），再在 PC 侧逐桶重算。
  顺带一条判据纠正：**`STAT fmt=6` 不代表成功**（失败那次也是 6），成功看 `denv=img/1024` + 逐桶全等。

### 连带改动（J1 占号，必须知道）

- **`MEAS` 的 `MIN/MAX/MEAN/CNT` 与 `ALM_CTL` 的固件影子从 `idx16..20` 迁到软件**（`g_meas_*` /
  `g_alm_ctl`）。那 5 个号原本是 v2.0 的"写了被丢弃"影子，现在被 DP 窗口**真的译码**，留着就是
  每帧往 DP 口打一拳（**写 `idx16` = 发一次读、写 `idx19` = 改 `done`**）。
  **协议层一个字节都没变**：`MEAS` 回包与 `STAT alm/almn/pst` 原文不变；宿主改为判软件影子，
  并新增"`MEAS` 之后 `idx16..20` 一个都不许被写坏"。

### 身份 / 门禁

- 位流 **`core_v11`**：4,045,691 B，sha256
  `AE39D9593305B40096B53BE79199BF612376292C100E81C63FD650D3A0E05630`，**2026-12-02 02:00:23** 出；
  WNS **0.631** / WHS **0.026** / TNS 0 / THS 0（真实余量 setup **0.931**、hold **0.126**）；
  DRC **42 条全 Warning、0 Error**；LUT **37,661** / FF **30,049** / BRAM 114 / DSP 5
  （对比 `core_v1`：**+112 LUT、+20 FF**，其余不变）。**大小与 `core_v1` 相同，认 sha256，别认大小。**
- 固件 **`fw=1.1.0 bit=core_v11 xdc=v1`**：`sw\build\v1\scope_v1.elf`，sha256
  `2FFA5C8D80C5073445BA3F330EA32A3DE89F63E7B5E4A01056637A7084AC7363`，
  `text 51,000 / bss 43,128 / total 94,204`。（同路径的 v1.0.0 ELF 已被覆盖，复现旧版要重建。）
- 门禁 **`offline_gate` 35 项 PASS**（新增 `tb_rv_deep` 12 pass），宿主自测 **396 ok / 0 fail**。
- 上板验收：`cap_20261202_020913`（n=3072, G=3）、`cap_20261202_021105`（n=3072, G=3）、
  `cap_20261202_021255`（n=9216, G=9）三次 `verify_deep_env.py` 全 `1024/1024 桶逐桶相等`。
  详见 [`docs/上板记录_v1.md`](docs/上板记录_v1.md) §19。

### 未做

- **`n = 131072`（全环）只有离线自检覆盖**：`PRE` 上限 8 ⇒ 能造出的最大记录是 **n=9216**，
  没有命令能造出 `pre=130048`；真板未验全环。
- `FMT 6` 的触发/三路/`PROD` 场景未验（`PROD`/`PRE` 下按设计回落 `FMT 1`）。
- J2（BODE）、W3 的 100 MHz 域、W5B、W6 仍未做（见 README「未做」）；本版只新增
  `tools/verify_deep_env.py`，既有工具与脚本口径未动。

## [v1.0.0] - 2026-12-01

**接口层一致性批（文档 + 工具），固件/位流沿用 `core_w5ai` + v3.10/v3.11。**
这一版**不加功能**，只把"协议写的"和"固件/位流实际做的"对齐；凡是以前三处写法不同的
数字，这版统一到一个口径。

### 修好（协议 vs 实现）

- **RVZ 版本分派**：`FMT 3` 不再钉成 v1。**按流头 `b2` 分派**：v1（`52 5A 01 20`、
  32 块 × 32 样本、w≤14）与 v2（`52 5A 02 40`、64 块 × 16 样本、块头 bit7 逃逸、w≤9、
  逃逸块 24 B 原值）。解码步骤分成两套；错误码表按分支列条件。
- **`FMT 3` 不保证更小（取 min）**：`FMT 2` 恒 **1549 B**；`FMT 3` 白噪声 **1621 B（v2）/
  1845 B（v1）**、`BODE` 过渡 **1704 B**、v2 上限 **1608 B payload ⇒ 1621 B 帧** —— 都比
  `FMT 2` 大 ⇒ 固件从本版起按 min 选档，压缩流不比 1536 B 短就自动回落 `FMT 2`。
  `FMT 3` 的**信息量下限 ≈640 B**（8 位 DAC 量化，参考编码器同值 ⇒ 2:1 就是这条链路的现实上限）。
- **`STAT` 表按固件实打顺序重写**（`fclk … fmt / fsbad? / dbg / duty gap alm almn pst cnt64h
  cnt64l blk / rv plseq featver / urx* / pux* / rvz rvzn rvzc rvzf rvzs / period`），
  `period` 永远整行最后；满字段 **≈330 B ≈ 29 ms @115200**（旧文写 140 B / 12.2 ms）。
- **字段语义写实**：`ovf=` = 上电起粘滞位（开机很快即 1 属正常，判溢出前先 `GCTL.RESET`）；
  `pst=` = **已取帧数**（不是"保护态计数"）；`lvl=` = **电平阈值**（FIFO 占用看 `dbg=<st>/<level>`）；
  `fsbad` 只比"每样本拍数"比值，**检不出整体时钟偏慢**；`gap=` 在 `PRE` 连发期间不可信。
- **`PLCHK` 补 `pair=/trig=/tcnt=`**（DAC 输出字节 / 硬件触发状态 / 触发次数）。
- **`PLCLK` 摘要补全** `arm/uartclk/pll_*/fclk_m/fps100/fftus`。
- **错误码表 6 → 7**：补 **`405 bad_arity`**（个数错），与 `400 bad_arg`（值错）分界写死。
- **命令数 19 → 21** 四处（`HELP` 判据 / `PROD` 别名名额 / §6.1 / §7）。
- **`PRE` 统一 `0..8`**（固件 v1.0.0 放开 `PRE 0` = 等一次触发再取一帧；`FMT 4` 深存储
  共用这个深度，`PRE 0` = 无预触发历史）。
- **时基唯一口径**：`fclk=36,324,338`、`fshw=116,424`、`RATE 1 104 ⇒ fs=349,272`（349.3 kSa/s）；
  `36,111,110` 只作兜底常量。寄存器表里"本仓库量到 36,111,000"那句已改。
- **删掉"110 kSa/s 是开机早期 PLL 未稳"的旧说法**：实测整个会话都是 110,138 且无 `fsbad`
  ⇒ 是 **FCLK0/ps7_init 配错，不是瞬态**；同时保留"上电 ≥1 s 再发命令、首条 `STAT`
  若 `fshw=0`/`fsbad=1` 属正常"这条操作纪律。
- **`RATE 1 104` 的前提写到每一处 349.3 kSa/s**；`period` 物理下限 **104**（<104 读到重复样本）。
- **`AWG` 上限两档**：312 档 **58,211 Hz**、104 档 **174,635 Hz**，并注明 DAC 模拟通路
  实测只到 ~100–200 kHz。
- **`cnt` 回绕两档**：312 档 **10.25 h**、`RATE 1 104` **3.42 h** ⇒ "每 <3.4 h 读一次 `STAT`"。
- **`FMT 5` 前提补 `spp=4.000`**（如 `AWG 29106`）时一屏正好一周期；`# ETS` 收尾行补
  **`drop=`**（= `dN − 1024×(phases−1)`，帧间排空样本数）；补"**已知形状未达标**"（与理想三角
  残差 ≈15%，见上板记录 §17.7），并写明 `rms=` 只是**相邻 bin 差分**、不含形状偏差。
- **三路轮询**：协议加一行"相邻通道时偏 ≈2.86 µs、每路刷新 8.59 µs，**非同时采样**"。

### 工具

- `tools/protocol.py`：加 `FLAG_ETS=0x20` / `is_ets` / `encoding='pack12-ets'`；落实 §3.5 三条
  坏帧禁令（bit5-only、bit3|bit4 同置、三位与 bit0 同置 ⇒ 抛 `FrameError`）；`--selftest`
  补 FMT 5 与三条坏帧断言。
- 三个工具的 `--baud` 帮助统一："缺省 115200；档 1 与档 2 现在都是 **1,843,200**（档 1 是
  废弃别名，原 3.456 M 在 CD≥6 下不可达）；快档用 `--fast` 或 `--baud 1843200`"，并真的加了
  `--fast`（显式 `--baud` 优先）。
- `tools/plot_capture.py`：`# ETS` 自测样例改成 v3.10 的真板行（带 `drop=5100`），并断言
  `drop=` 能解析；自测 16 → **17 项**。
- 上板记录修掉 §17.6–§17.8 里 9 处被当成转义吃掉的字符（`\t\r\f\b`）与 4 处被压成单反引号
  的代码围栏。

### 文档 / 许可 / 索引

- README 升 **v1.0.0**，新增"**已验证 / 未达标 / 未做**"三节 + "**已知限制**"表（组 6 五条
  物理限制：无抗混叠 Nyquist 58/175 kHz、ETS 仅 AWG 自产且仅 spp=4.000、三路轮询、
  `FMT 3` 可能更大、速率/时基五小条）。
- 新建 [`docs/README.md`](docs/README.md)（文档索引）与 [`docs/QUICKSTART.md`](docs/QUICKSTART.md)
  （三条命令 / 离线门禁 / Python 3.9+ / 环境变量）。
- `THIRD_PARTY.md` / `NOTICE`：新增 **vendored 表**（`sw/coremark`（EEMBC 商标条款）、
  `sw/freertos`（MIT）、`sw/ps/sdps`（Xilinx MIT）、`sim/wavedrom/vendor`（MIT）），
  删掉"未 vendor 任何第三方代码"的错误表述。
- 版本归属标清：`dN=267240 / rms=22…24` 属 **v3.9**（上板记录 §17.5），
  `dN=266220 / drop=5100 / rms=18…19` 属 **v3.10**（§17.8）；§17.5 的"代价"段标注已被 §17.8 取代。

### 未做

- 不动 RTL/固件/脚本；W3 的 100 MHz 域、W5B、W6 仍未做（见 README「未做」）。

### v1.0.0 收口补充（2026-12-02）

**`core_v1` 位流出片并通过 9 项上板验收；为出这一颗，时序门限口径与构建流程一并定稿。**

- **时序硬门口径定稿**：`WNS ≥ 0.30 && WHS ≥ 0.10` → **`WNS ≥ 0.30 && WHS ≥ 0.00`**。理由：时序里
  已经先吃了我方自己下的 `set_clock_uncertainty -hold 0.10`，再要求"净值 ≥0.10"等价于要求
  **真实 hold ≥0.20 ns**；而历史四颗的真实 hold 是 **0.013 / 0.029 / 0.030 / 0.038 ns**，一颗都
  过不了。定稿后 `core_v1` 真实 hold **0.118 ns**，过门（真实 setup **0.896 ns**）。
- **位流生成改两段式**：`-stage bit` 由一条 `launch_runs -to_step write_bitstream` 拆成
  **route → 门禁 → write_bitstream**。改前位流在门禁**之前**落盘，出现过"门禁失败但 `.bit` 还在"
  的脏位流（上一颗 `WHS=0.018` 那颗）；改后语义是 **`impl_1/*.bit` 存在 ⇔ 门禁通过**。
- **新增 `-physopt 1` 可选开关（默认关）**：post-route phys_opt。`core_v1` 是 **0 条 hold 违例**
  （`Hold: 0 Failing Endpoints, Worst Slack 0.018`），phys_opt 的 hold 修复只作用于**负 slack**
  端点，这里没有对象可修；最差路径是 `FDRE → SRL16E` 同拍移位（数据 0.243 ns、逻辑 0 级、没有
  LUT/CARRY 可插），且 slice 已占 **96.6%** ⇒ 开着跑只多花时间。
- **`core_v1` 位流身份**：`artifacts/core_v1/min_proj/min_proj.runs/impl_1/soc_min_wrapper.bit`，
  **4,045,691 B**，sha256 `995ED411CFD02E5AD2B93C9432896DAF9661DEEFB63A2501207C9281A9D883B`；
  WNS/WHS **0.596 / 0.018**、TNS/THS 0/0、**DRC 42 条全 Warning / 0 Error**、
  LUT 37,549 / FF 30,029 / BRAM 114 / DSP 5 / IOB 21；出位流 **2026-12-02 00:43:21**，
  `-srcset core -stage bit -jobs 1 -out artifacts\core_v1`。
- **上板验收 9 项全过**（`core_v1` + `sw\build\v1\scope_v1.elf`，sha256
  `17C4DD79BEAACC332C9EDBF095E16A1C18A73D0041E80A48E83A58E5093617625`，
  `text 49,184 / data 76 / bss 40,848 / total 90,108`，banner `fw=1.0.0 bit=core_v1 xdc=v1`）：
  `VER` 标签已是 `bit=core_v1`（不再是 `b0`）、`PLCHK ok=1`、`RVLOAD zip` 1280 字 +
  `featver=0x46540001`、`FMT 3` 收益不足时正确回落 `FMT 2`（`STAT fmt=2`）、`FMT 4` 出
  `n=3072 frames=3`、`FMT 5` 出 `period_bins=1024 p=4`、`RATE 1 104` 自证 `period=104` 且
  `STAT fs=349296`（`fsbad=1` 是判据预期）、`RATE 1` 回 `period=312`、`ovf=1` 为上电粘滞位
  （未做 `GCTL.RESET`，符合既有判据）。详见
  [`docs/上板记录_v1.md`](docs/上板记录_v1.md) §18。
- **配方修正：`FMT 5` 的 coarse 档要用 `AWG 29107`，不是 `AWG 29106`**。`p=4` 只在
  `AWG 频率 == fshw/(2*div)` 为**整数**时成立；本机 `fshw=116,430…116,433` ⇒ `/4 = 29,107.5`，
  所以老配方 `AWG 29106` 现在落 **fine 档**（`inc=0x3fff03d5`、`p=1`、`period_bins=512`），
  `AWG 29107` 才是 coarse（`inc=0x40000000`、`step=4194304`、`p=4`、`period_bins=1024`）。
  正确写法是"取 `STAT` 里 `fshw/4` 的整数部分"，不要写死 29106。

## [v0.4.0] - 2026-12-01

**W3 / W4 / W5A / W7 四条主打一起进最终位流 `core_w5ai`。** 板上那颗位流
WNS 0.854 / DRC 0 Error；离线门禁 **33 项 PASS**，host 自测 **354 ok / 0 FAIL**，ARM 0 warning。

### W3：运行时采样率（`RATE <div> [104|312]`）

- MMIO 索引 **6→7 位**（`idx` 空间翻倍，W4/W5A/W7 的新寄存器才放得下）。
- `idx64 SAMPLE_PERIOD` 运行时改周期：三通道 **312** 拍/次、单通道 **104** 拍/次 = **3×**；
  `RATE <div> [104|312]` 切档，不用重烧位流。
- 实测单通道 **349.3 kSa/s**（`STAT` 的 `fshw=349313`），三通道 **116.4 kSa/s**。

### W4：深存储 + 真预触发

- `idx65..70` + `deep_mem` **131072×16** 环形缓冲。
- 真预触发：pre / post 两段都保留，触发点落在回读窗口中间而不是帧首。
- `FMT 4` 块回读，板上回 `# DEEP n=3072 frames=3`。

### W5A：ETS 等效采样

- `idx71 ETS_PHASE`；DDS 查表改**线性插值**（`board/awg_dds.sv`）。
- `FMT 5`：**1024 bin/周期** 的 ETS 视图；`step = inc/256`，帧起点 residue 对齐（`STAT` 的 `p=`）。
- 板上三连测（**v3.9 的读数**）：`period_bins=1024 rms=22…24 zero=2 step=4194304 delta=4194304 p=4 dN=267240`。
  （v3.10 修的"对齐后又重读序号"把这一组改成 `dN=266220 drop=5100 rms=18…19`，见上板记录 §17.8
  与 v1.0.0 那一节。）

### W7：软核 RVZ-v1 帧压缩

- 软核把一整帧压成 RVZ-v1 流（`board\rv_zip.sv` + **1280 字**镜像）；
  `RVLOAD zip` 回 `words=1280 cnt=1280 featver=0x46540001 img=zip`。
- `FMT 3` 直发压缩流（payload 就是软核结果区那条流，ARM 不重新编码）。
- 压缩比 **2:1**：真板帧 **1060–1096 B**，安静通道 **608 B**，29 kHz 三角最差 **1704 B**。
- **RVZ-v2**（块 16 + 12 bit 逃逸，三边一致）：29 kHz 三角 **1608 B**、稀疏折点帧 **448 B**、最坏 **1608 B**（v1 1832 B）；真板 `rvz=ok rvzn=402`。

### 位流与门禁

- `core_w5ai`（含 W3+W4+W5A+W7）：**WNS 0.854 / WHS 0.013 / TNS 0 / THS 0**，
  DRC **42 条全 Warning、0 Error**，BRAM **114–140**。
- 离线门禁 **33 项 PASS**；host 自测 **354 ok / 0 FAIL**；ARM **0 warning**。

### 未达 / 未做（已知）

- `FMT 3` 的 **≤800 B** 判据未达：归因 **8 位 DAC 量化**（同一帧参考编码器也是 1048–1060 B），
  不是编码器的损失。
- **W5B（TDC 时间戳）** 与 **W6（换介质）** 暂缓；**W3 的 100 MHz 快速时钟域未做**。

## [v0.3.2] - 2026-11-30

**一条命令从"永远 501"变回可用，加交互式判据第一次零 FAIL。** 位流仍是 core_e5（没动），
命令表仍 21 条。

### 修好

- **`BODE` 的 AWG 探针误判**（`# ERR 501 not_impl (AWG_CFG idx22 not decoded: idx58 unchanged)`）。
  `idx58` 的高字节其实是 **DAC 引脚锁存值**（`board/dac0832.sv`），只在一次 XADC 转换那一拍更新，
  而且 `awg_off()` 只把 DDS 摘下来、**不重装它** ⇒ 它保留上一次的码。旧探针又用"等 1 ms"来跨这次转换，
  而 `wait_ms` 等的是软件 `g_ms`——命令里第一次 `tick_poll()` 会把积压一次性吸收，可能几 µs 就返回；
  判据还是绝对值（0x00/0x4D）而不是"它变了"。合起来就是**复位后第一次通过、之后每次 501**。
  修法：主判据换成 `idx22` 的**写侧读回**（与喂给 AWG 的是同一组触发器，组合直出，不可能滞后），
  引脚字节只在"等一次真实转换（`ADC_CNT` 涨 ≥2）"之后作兜底；真的没有 AWG 的位流仍回 501。
  上板：`BODE 4` 连跑 5 次（含 MEAS/BODE/DAC 写入之后）全过，`BODE 12` 出 12 个频点。
- **交互式抓包里两条判据的测量口径**：
  - `#9`（`PROD 1` duty）在 `src=mailbox` 抓包上 SKIP：固件的 duty 是 1 s 窗口，而主机每条命令之间
    有 300 ms 静默，承载饱和窗口的 `STAT` 回来时窗口已经滚过去了（同一形状的 boot-script 抓包是 duty=90）。
  - `#13`（AWG 线性度）以前把**最后一条命令的帧流**也算进上一档 AWG 的字节范围（`PRE 4` 之后
    还有 `PROD 1` 的 108 帧噪声），于是 1017/13514 Hz；现在按传输声明决定"最后一节是否延伸到 EOF"，
    并且只取紧跟该 AWG 设置的帧 ⇒ **1017/2035 Hz = 2.00**。
- `--transport serial` 的文案不再复述旧结论，明确它是"这块板上的空写"，改设置请用
  `--transport mailbox`；传输本身保留（PL UART 接过来之后仍然是对的路径）。

### 新增夹具（门禁第 27 项）

`diag/fixtures/live_20261130_104518.{txt,bin}`：一份**完整的交互会话**（`CH 0` → 三点定标 →
三档 AWG + `PRE 4` → `BODE 12` → `PROD 2` → `STOP` → `MEAS` → `CAP` → `PROD 1`），
core_e5 + v0.3.2 上一次跑完：**18 PASS / 0 FAIL / 101 SKIP**。

### 数字

- 固件 `text=28,316 / data=72 / bss=20,760 / total=49,148`、host 自测 **269 项 ok / 0 FAIL**（+7）、ARM 0 warning；
- `offline_gate` **27 项 PASS**（新增活板夹具那条）；`accept --selftest` PASS；
  `scope_serial --selftest` 39、`gui_smoke` 106 不变；
- 八份 boot-script 夹具分数**一个字节都没变**。

### 未做（已知）

- L3 三通道物理接线、L4 `#15` 抗混叠低通（都要动硬件）；
- CI 仍未在真 GitHub 上跑过；`git push` 只差执行。


## [v0.3.1] - 2026-11-30

**两个“用起来才发现”的缺陷，加一处产品缺口收口**。命令表仍 21 条（两条都是语义修正，
没有新增命令）；位流**没动**（仍是 core_e5），只有固件与上位机变了。

### 修好

- **`PROD 0`/`STOP` 之后所有取帧命令都回 `# ERR 503`，直到重启。**
  `STOP`/`PROD 0` 清 `GCTL.RUN`，而 `CAP`/`PRE`/`MEAS`/`FFT`/`BODE` 只写 `ADC_CTL`、
  从不重新置 `RUN`（只有开机那次 `acq_start_clean()` 补过）⇒ 跑过一次连续出帧，
  整场会话的取帧就废了。修法：在**全仓唯一的取数入口** `frame_grab()` 入口无条件写一次
  `GCTL.RUN`（只置 run 位，不写 `RESET`、不动块门控），并把 `g_run` 置 1。
  上板证据：`STOP → MEAS/CAP/PRE 4` 全部出真帧，整段抓包 **0 个 `ERR 503`**；
  boot-script 与邮箱交互两条路径都验过。新增 5 条 host 判据，并做过变异验证
  （删掉修复那两行 ⇒ 5 条新判据 + 31 条取帧相关判据一起 FAIL）。
- **GUI 的旋钮在真板上是空写**（ADR-003 点名的产品缺口）。`--transport serial` 把命令写进
  UART1 TX，而这块板 UART1 的 RX 引脚上没有信号（`urx=0`）⇒ 点了等于没点。
  新增可用的 `--transport mailbox`：命令走 JTAG 邮箱，波形与回包仍从 COM13 进；
  GUI 线程只入队（实测 2 ms 返回），后台线程持有链接逐条发送。
  生产配置用 `GuiJtagLink`——**Windows 的 COM 句柄是独占的**，GUI 已经开着 COM13 收波形，
  传输层就不能再开同一个口，只能单独驱动 xsdb。
  上板证据：`NS 512` → 板子回 `# OK NS 512` → `STAT` 的 `ns=512`（两种链接都验）。

### 数字

- 固件 `text=28,172 / data=72 / bss=20,904 / total=49,148`、host 自测 **262 项 ok / 0 FAIL**、ARM 0 warning；
- `scope_serial.py --selftest` **39 项**（原 29）、`gui_smoke` **106 项**（原 97）、
  `offline_gate` **26 项 PASS**；
- 八份真板夹具分数**一个字节都没变**（8/111、10/109、9/110、16/103、3/116、15/104、12/107、11/108）。

### 未做（已知，不是回归）

- `BODE` 的“位流里有没有 AWG”探针仍会误判 `# ERR 501 not_impl`（AWG 明明在出三角波）：
  它在同一转换周期内连读两次 `idx58`。下一轮改成“两次读之间等 `ADC_CNT` 涨一次”。
- `live_capture` 的 #9（duty 窗口）在邮箱通道下没有意义，应像 #7 一样 SKIP。
- `--transport serial` 的提示文案还写着旧结论，未改（它确实仍是空写）。

## [v0.3.0] - 2026-11-30

第三轮：**`CH` 命令真的切通道 + 序列器扩到档案的三通道 `{AD11, AD10, AD2}`**。
命令表仍是 **21 条**（`CH` 语义改了，没有新增命令）；合并 pl-uart 的 UART0 之后
固件 `text=28,148 / bss=20,928 / total=49,148`、host 自测 **257 项 ok / 0 FAIL**、ARM 0 warning；
`offline_gate` **26 项 PASS**（原 23 + `jtag_shell --dry-run` + `live_capture --dry-run` +
`tb_xadc_cfg`）；八份真板夹具分数**一个字节都没变**
（8/111、10/109、9/110、16/103、3/116、15/104、12/107、11/108，全 0 FAIL）。
位流 **core_e5**：`soc_min_wrapper.bit` **4,045,691 B**，WNS **3.817** / WHS **0.029**，
DRC **0 Errors**（BIVC-1 / NSTD-1 / UCIO-1 全 0），综合 `adc_ibuf = 6`。

### 新增
- **XADC 配置写通道（DRP）**：`rec_mmio` 的 `idx23 CFG_ADDR` / `idx24 CFG_DATA` /
  `idx25 CFG_GO`（`bit0=GO`，读 `bit1=done`(粘滞) `bit2=busy`），`xadc_sampler`
  里新增 `CFG_EN` 分支：**读优先、写只在 `S_IDLE` 空闲拍插入**，写由 `DEN` 一拍 +
  `DWE` 保持到 `DRDY`，256 拍看门狗。位号与依据见 `docs/寄存器表_v1.md §9`。
- `sim/tb_xadc_cfg.sv`（新，5 个用例 / 31 条检查）：写-读自洽、只在空闲拍发起、
  busy/done 时序、**写不打断读**（相邻读 DEN 间隔恒 312 拍、`ADC_CNT == 读 DEN 次数`）、
  两次连续写的地址/数据配对、以及固件自证通路（idx39→idx41 读回配置寄存器）。
- BD 里把 `Vaux10` / `Vaux2` 也 `make_bd_intf_pins_external`；
  `fpga/dac_pins.xdc` 新增 B16/B17（AD10）与 C15/B15（AD2），全带 `IOSTANDARD LVCMOS33`。

### 变更
- **XADC 从上电就是连续序列 + 三通道**：`xadc_wiz` 的 `SEQUENCER_MODE` 是禁用参数，
  真正管用的是 `CONFIG.XADC_STARUP_SELECTION {channel_sequencer}`（**必须放在
  `CHANNEL_ENABLE_*` 之前设**，否则刚开的通道会被参数依赖清回 false）。生成的 IP HDL
  现在有 `vauxp2/vauxn2/vauxp10/vauxn10/vauxp11/vauxn11` 六个端口，
  `INIT_41=0x21A0`（SEQ=2 连续）、`INIT_48=0x0000`、`INIT_49=0x0C04`
  ⇒ 序列正好 3 路，对上 `fs=fclk/312` 里的 312 = 4×3×26。
  `CHANNEL_ENABLE_VP_VN=false` 是关键（否则序列变 4 路，每通道刷新 416 拍）。
- **`CH 1` / `CH 2` 从"只写影子"变成"真的切通道"**：先用新 CFG 寄存器把 XADC
  重写成**连续序列 + 三通道使能**（`0x49=0x0C04`、`0x41=0x21A0` —— **VAUX 的使能在
  0x49**，0x48 是片内通道），再**读回自证**（把 ch0 指到 0x41/0x49、读 idx41 比对），
  通过才写 `idx39` 到目标通道。两种 OK 形态：`# OK CH 1 rb41=0x000021a0 rb49=0x00000c04`
  （读回也拿到）或 `# OK CH 1 cfg=written no_cfg_readback`（写落地、配置读被 DRP 仲裁拒）。
  ERR 只留给真故障（写 5 ms 内无 done / 读回值与目标不符），措辞只说读到了什么。
- **★ 上板抓到的一个真坑（已修，纯固件）**：切完 ch0 后**死等 2 ms 再读 idx41 会读到上一个
  地址的旧值**（表现为"晚一拍"）。CHDBG 实测 2 ms 窗口内的完成次数：`0x00` 217~233、
  `0x1B` 226~127，而 `0x41` 0~19、`0x49` 0~1 ⇒ **配置地址的 DRP 读只有 ~1% 会被接受**。
  修法：`xadc_cfg_read` 改成**等 idx40（ADC_CNT）涨**（一次读真的走到 `S_CAP` 才 +1），
  再等一次要求两次一致；预算 60 ms / 3 轮。`CH` 最坏耗时 ~120 ms。
- `CH 0` 完全不碰 DRP（旧位流 `INIT_40=0x1B`、新位流序列里也有 VAUX11），所以
  AD11 那条读通路在任何情况下都还在。
- **`CH` 的耗时变成 0~120 ms**（两次配置读回各 60 ms 预算，最坏两次都超时）。
  命令循环和 2 s 看门狗都够用，但**`CH` 不能放进帧关键路径**，用秒表量命令序列的人
  会看到明显跳变 —— 这条要写进协议文档。

### 上板验证（2026-11-30 02:0x，e5 位流 + 本 ELF；lead 实测，非转述）
- `CH 1` / `CH 2` → `# OK CH 1 rb41=0x000021a0 rb49=0x00000c04`（与网表里的
  `INIT_41=0x21A0` / `INIT_49=0x0C04` **逐位一致**）⇒ 序列器配置真的可读可写。
- **帧形证明**（同一 AWG 设定，只改 `idx39`；二进制帧自己解析，不看 MEAS）：
  `AWG 29106 128 128 tri` 之后
  | 通道 | 4 帧峰峰值 | 说明 |
  |---|---|---|
  | CH 0（AD11，已接线） | 2050 / 1444 / 2160 / 1856 | 干净三角波 |
  | CH 1（AD10，悬空） | 128 / 97 / 78 / 116 | **有噪声、不是恒定值** ⇒ B16/B17 真的进了 ADC 多路开关 |
  | CH 2（AD2，悬空） | 490 / 340 / 225 / 493 | 同上（C15/B15） |
  | CH 0（恢复） | 2195 / 1847 / 1586 / 2348 | 干净三角波回来了 ⇒ 恢复路径没把采样器搞坏 |
- AD11 通路没退步：fs=fshw=116434/116436、`DAC 0/64/128/255` → mean 4/873/1743/3130、
  `PRE 4` adjacent-equal **0.6%**（门限 10%，core_e4 基线 0.8%）。

### 修复
- **`idx39` 的 `ch1=0x16` 是 AD6（bank 33、未约束、无模拟通路）**：`CH 1/2` 不再
  打开"AD11/AD6 交替"，改成"三通道序列 + 只读目标通道"，与档案的
  `{AD11, AD10, AD2}` 对齐（也是 `fs=fclk/312` 里那个 "3" 的物理含义）。

### 未做 / 未验证
- **B17（AD10N）/ B15（AD2N）从未在这块板上量过**：来自手册 §27 的接插件管脚表，
  且手册把 AD10N 印成 "AD10P"（笔误）。上板第一件事是量这两个脚。
- **XADC 吃不吃运行时 `0x41/0x49` 的 DRP 写**：IP 层面把 DRP 直连原语
  （生成的 `soc_min_xadc_0_0.v` 可证），但**没有真板数据**；固件用读回自证来兜底，
  失败时退回"诚实的单通道"。
- 模拟脚上仍会有 IBUF（wrapper 的普通 `input` 必然插，Xilinx 自己的参考设计也一样）；
  `fpga/build_min.tcl` 的判定仍是 **WARN**，不是 error。

## [v0.2.0] - 2026-11-29

第二轮功能集落地：**22 项档案判据里 19 项在 EES-331 真板上 PASS**，其余 3 项各有明确理由
（#4/#6 是 SPEC §3 契约黑名单，#15 在本硬件上物理不成立）。固件 **21 条命令**、host 自测
**223 项**；位流 `core_e4`（4,045,691 B，WNS 2.324 / WHS 0.028 / 0 failing）；
七份真板夹具（`diag/fixtures/`）全部 0 FAIL；`offline_gate` **21 项**、
`test_raw_replay` 32 项、`gui_smoke` 67 项。
交付报告见 [`docs/交付_v0.2.0.md`](docs/交付_v0.2.0.md)。

### 新增
- `AWG <hz> [amp] [off] [shape]`：DDS 波形发生器（`0-3` / `sin` / `tri` / `sq` / `saw`）。
- `BODE [points]`：扫 AWG->FFT 的幅频点，默认 12 点。
- `RVLOAD`：写 IROM 并启动 RV 软核。
- `FEATX`：软核 10 项帧内特征与 ARM 逐项比对（打 mismatch）。
- 软核桥：`idx55 FEATVER` / `idx56 PLSEQ` / `idx57 RV_MAGIC` / `idx60..63` IROM 写窗口
  （加两层安全门）。
- `PROD 2` 真块门控：`STAT blk=` 影子不再被综合钉 0，`#21` 用真帧证明门控确实生效。
- DAC 13 根引脚真正接出去：`board/dac0832.sv` 的引脚表落到 `fpga/dac_pins.xdc`。

### 变更
- `STAT` 尾部追加 `duty/gap/alm/almn/pst/cnt64h/cnt64l/blk/rv/plseq/featver`
  （只追加、老字段顺序不动）。
- `BODE` 的 `a=` 改成**时域峰峰值**（原来是 128 点 FFT 幅度，909 Hz bin 上纯泄漏，
  实测非单调 43792…654）。
- `AWG` 上限收到 `hz < fs/2`。
- 命令表 16 -> 21；host 自测 -> 223 项；`offline_gate` -> 21 项。

### 修复
- **模拟前端从来没接上**：`board_top_ps_rec.sv` 把 `xadc_sampler` 的 `.ch0/.ch1` 硬接
  `7'h00`、`INIT_48=0x0100`、`VAUXP/VAUXN=16'b0`，采到的是 XADC 片内温度 41.8 °C
  （`mean=2561`），`CH`（idx39）写了也不生效；现在改走 XADC Wizard 的 `VAUXP11` 单通道
  （AD11 = J5-9/10 = A18/A19）。
- **`xadc_sampler.blk` 漏接**：`board_top_ps_rec.sv` 里 core_d1 的例化漏了 `.blk(adc_blk)`，
  `PROD 2` 的块门控被综合钉 0（Vivado 只给一行 `[Synth 8-7071]` WARNING），位流照出、
  判据假绿；补上 `.blk`，并加 `sim/check_ports.py` 静态查例化端口。
- **A18/A19 与 13 根 DAC 脚同 bank 35、VCCO 冲突**：模拟脚不设 IOSTANDARD 会落
  LVCMOS18，与 DAC 的 LVCMOS33 撞 `DRC BIVC-1`；`fpga/dac_pins.xdc` 里给
  `Vaux11_0_v_p/Vaux11_0_v_n`（core_e1 时代叫 `adc_p11/adc_n11`）也约束
  `IOSTANDARD LVCMOS33`。
- **IBUF 夹在 IP 内部会切断模拟通路**（顶层 IBUF 无害）：core_e1 的 `adc_p11_IBUF_inst`
  把 `VAUXP[11]` 顶到数字侧，采样恒 0；改用 XADC Wizard 的 `Vaux11` 接口，`VAUXP/VAUXN`
  直接连模块边界端口，中间不放任何 buffer。
- **XADC Wizard 的 `CONFIG.SINGLE_CHANNEL_SELECTION` 默认 `TEMPERATURE`**：生成的
  `soc_min_xadc_0_0.v` 里没有 `vauxp11` 端口（`Synth 8-11365`）；
  `fpga/build_min.tcl` 改成 `CONFIG.SINGLE_CHANNEL_SELECTION {VAUXP11_VAUXN11}`。
- **`ps_ctrl.HOLD` 复位为 1 且无人清**：软核 CPU 一直在复位里，`plseq`/magic 从未可观测；
  `board/ps_ctrl.sv` 加 `HOLD_INIT` 参数、`board_top_ps_rec` 传 `PS_HOLD_INIT=0`。

### 未做
- `#4 CALFS` / `#6 WIFI`：SPEC §3 契约黑名单，永远不做。
- `#15 幅频滚降`：本硬件上物理不成立（环路 DAC->分压->XADC 直连、没有模拟低通，
  实测 100 Hz…20 kHz 峰峰值 3174…3191 完全平）。
- 交互式命令通道（PS UART1 RX）：命令仍只能 boot-script 预置。
- 三通道扫描 `{AD11, AD10, AD2}`：现在只开 AD11。

## [v0.1.2] - 2026-11-29

把 v1 从“真板能跑通”推到“换台机器也能复现、采集能力全量验收”：P0 可复现性收尾、
P1 采集能力上板验收、P2 交互通道调研。交付报告见
[`docs/交付_v0.2.0.md`](docs/交付_v0.2.0.md)（`v0.1.2` 的原文见 git 历史）。

### 修复
- **AXI 一访问就无响应的根因**：`fpga/build_min.tcl` 里 PS7 的 `C_AUX_RESET_HIGH` 由 `1`
  改为 `0`（`C_EXT_RESET_HIGH` 同步改 0）。BD 把 `proc_sys_reset.aux_reset_in` 钉成常量
  `1'b1`，高有效 = 永久按住复位 ⇒ `peripheral_aresetn` 永不释放，PS 访问 `0x4001_xxxx`
  永久等待；综合/实现/时序全绿，只有 AXI 不回。用原厂 `axi_gpio` 对照件复现并排除了
  IP 打包因素。
- **`STAT` 的 `fclk` 从常量变实测**：新增 PL `idx42 PL_CYCCNT`（自由运行 fclk 拍数），
  同一时间窗内量出 `fclk` 再算 `fs`。真板实测 `fclk=36,324,338`、`fshw=116,424`、
  `PLCLK fps100=31200`（= 312.00 拍/次转换）。
- **`fsbad` 改用比值判据**：优先 `Δidx42/Δidx40` 对 312（±2%），老位流才退回绝对比较；
  另用 `fs_meas_prime()` 先等 `idx40` 动起来，修掉开机首测被启动死区污染（曾误报 105,350）。
- **`PLCHK` 暴露触发/DAC 窗口**：一条文本行里给出 `pair=`（DAC 字节 + adc_last）、
  `trig=`/`tcnt=`（触发 fired 位与 idx46 `TRIG_CNT`），P1 的触发链与 H6 才判得了。
- **`PLCLK TICK <ms>` 窗口偏短**：`g_ms` 只在 `tick_poll()` 里前进，长命令（`CAP` 发 5 KB
  ≈ 0.45 s）后的第一拍把攒下的账一次补齐，“等 1000 ms”实际只等 553 ms；改为脚本运行器
  每条命令前结账、`TICK` 分支再结一次。修后四个 1 s 窗的 `dgt` 误差 <0.02%。
- **`accept.py` #10 自己先发 `STOP`**：活链路上 `STOP` 之后 FIFO 不再进样本，`PRE 4`
  必然只出 1 帧并 `ERR 503 fifo_timeout`；改成判据跑完再清场。
- 寄存器表纠偏：`board/rec_mmio.sv` 真实 507 行 / 27,939 B、补 `idx54 FRAME_ST`、
  `idx40` 回绕写 10.25 h；全仓 `D:\work\probe\*` 引用改成仓内路径或标注“台架脚本未入仓”。

### 新增
- `diag/accept.py --transport raw`：直接重放真板抓包做离线判定，坏帧必须 FAIL。
- 两份真板抓包进仓当回归夹具：`diag/fixtures/real_20261129_150312.{bin,txt}`
  （离线 8 PASS / 111 SKIP）、`real_20261129_153907.{bin,txt}`（离线 10 PASS / 109 SKIP）；
  `diag/test_raw_replay.py` 32 checks（含 5 个反向用例）锁住这次修的每一处。
- 两条 **v1 原生判据**（单列 `v1native` 组，不冒充档案 22 项）：#102 触发链（开触发后
  `tcnt` 增长、关后停止）、#103 RATE 抽点（`fshw` 不随 rate 漂、`fs` 按 rate 缩）。
- 工具入仓：`tools/capture.py`（boot-script 预置 + 抓串口）、`scripts/offline_gate.ps1`
  （16 项离线回归）、`scripts/build_fw.ps1`（固件构建 + host 自测）。
- `tools/uart_loop_probe.py`：JTAG 直写 PS 私有寄存器做 UART1 本地自环（不碰 PL 地址）。
- `docs/决策_PL_UART命令通道.md`：四条方案对比与推荐（先打穿 PS RX，PL UART 只作承接）。

### 变更
- CI 从 11 步扩到 21 步：新增 protocol / reset_state / test_raw_replay（两种 cwd）、
  两份真板夹具重放（断言 PASS 数与 PASS 判据 id 集合）、四套 TB 逐个编译运行；
  Summary 逐行列出每个门禁 RAN/SKIP。
- P1 采集能力（真板 10 次上板）全量验收：触发链、RATE 1/2/4/8、NS/ENV、`PRE 8`、
  流式 `ovf` 语义全部 PASS；**H6 现场确认**（`dac_byte_eff` 恒 `0xFF`）、
  **H4 不可测**（没有命令能写 idx51）。原始记录见
  [`diag/evidence/p1_20261129.md`](diag/evidence/p1_20261129.md)。
- P2.1 自环结论：TX 正常（COM13 收到 `41 5a`），`MR[7:6]=10` 的本地自环不进 RX FIFO；
  PS RX 软件侧到头了，下一步是物理层（量 MIO48 / 查 CP2103）。
- `scripts/backup.ps1` 不再硬依赖 7-Zip：7z → `Compress-Archive` → python `zipfile`
  三级回退，输出明确写出用的是哪个压缩器；保留异盘检查、`-Keep` 保留策略和
  “删前先打印绝对路径”的硬规则。

### 未做（诚实清单）
- **档案 22 项判据里 18 项在 v1 命令集内不可能 PASS**：需要第二轮功能（AWG / FFT / BODE /
  MEAS / 报警 / 软核桥 / RVLOAD / `PROD 2` 块门控）；SPEC §3 把 v1 冻结在 16 条命令并黑名单化。
- **PS UART1 RX 不可用**（SPEC H2）：命令仍只能靠 boot-script 窗口一次性预置；
  `--transport serial` 在真板上发不出命令，真板证据只能是 `--transport raw` 的抓包。
- **`core_c4` 变体里 DAC 没接**：`board_top_ps_rec.sv` 把 `.dac_wr()/.dac_data()` 悬空、
  `.dac_byte_eff` 钉 `8'hFF`，`DAC n` 只回 `# OK`；`CAP` 看到的是 XADC 活噪声，不是波形。

## [v0.1.1] - 2026-11-29

**首次在 EES-331 真板上把 v1 采集链跑通**，并用原始抓包留下可复现的证据。
当时的交付报告是 `docs/交付_v0.1.1.md`，已被 `docs/交付_v0.2.0.md` 取代。

### 新增
- 真板上电全链路：banner `# BOOT scope_v1 fw=0.1.1 bit=b0 xdc=v1` →
  `# PL post magic=0x53434f50` → 命令 → `STAT` 实测 `fshw == fclk/312` → `CAP` 真实帧 →
  `PRE 4`/`PROD 1` 共 23 帧、CRC 全对、seq 无重复。
- 位流 `core_c4`（含 `idx42 PL_CYCCNT`，4,045,691 B）。
- 真板抓包 `diag/fixtures/real_20261129_150312.{bin,txt}`（54,063 B），离线重放
  **8 PASS / 0 FAIL**（PLCHK 前置 1 + t_batch1 3 + inline 4）。
- 诊断位流留档：`fpga/{top_clkprobe,axiprobe,autoprobe_top}.sv`。
- 文档 `docs/上板记录_v1.md` §7：首次全链路证据、本轮定位到的根因
  （`C_AUX_RESET_HIGH` 极性、`fshw` 曾被拿常量比）与全部实测数字；
  顺带按实测更正 SPEC H1。

### 变更
- 命令通道定为 boot-script 预置：PS UART1 RX 坏死（SPEC H2）、xsdb 停不下运行中的 A9，
  只能在 `dow` 与 `con` 之间把命令写进 OCM `0x1F000`。
- 固件：banner 提前、FCLK0 自动使能、新增只读 `PLCLK` 查询。

### 未做
- 档案 22 项判据里只有 8 项能在真板抓包上判过，其余 SKIP —— v1 命令集内不可能达到
  “≥20 项 PASS”。
- `CAP` 是 XADC 活噪声，不是波形；波形发生器（`AWG`）未实现。
