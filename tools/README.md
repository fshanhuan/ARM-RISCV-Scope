# tools/ —— 上位机 + 上板工具（D2/D3）

Zynq-7020 台架示波器的 PC 侧两件套：

## Windows 安装版

双击 `dist/EES331-Scope-Setup-1.17.2-x64.exe`，从开始菜单打开「EES331 示波器」。可以直接试用模拟演示、回放 `.bin` 抓包，或选择板卡的 COM 口和命令通道。操作步骤见 [Windows 使用指南](windows/UserGuide.txt)。

v1.17.2 修复：预览期间按 0.8 秒限流周期补查 `STAT`，时基变化造成的包络引擎回落（如 `NS<128` → `arm`）、`bad` 恢复和首帧未算完都会自动刷新标签；未知 `envrv` 在 tooltip 中明确提示无法识别。`APP_VERSION` 升到 1.17.2。

v1.16.0 新增：示波器页「包络预览（ENV 1）」旁边加**包络引擎状态**标签，来源是固件 `STAT` 末尾
新增的 `envrv=<none|arm|rv|bad>`——预览开时 `rv` 显示「包络引擎：RISC-V 软核 · 每帧与 ARM 核对」，
`arm`/`bad` 分别显示「包络引擎：ARM 回落（软核未生效）」/「包络引擎：ARM 回落（软核核对失败）」，
`none`、未知取值、老固件没有该字段或关闭预览时显示「包络引擎：—」；连续预览/重新打开预览后补查
`STAT` 刷新标签（发出即忘、不阻塞；首帧未算完时看到 ENV 帧后自动限流重试），提示条与 `run_status()`
同步带「包络预览 22 fps · 软核」。
ENV 帧格式完全不变（128 对、525 B）；`scope_serial.py` 的 STAT 解析/显示容错 `envrv`，老 GUI/CLI
与老固件（无 `envrv`）照常工作。`APP_VERSION` 升到 1.16.0。

v1.15.0 新增：示波器页「包络预览（ENV 1）」默认开（约 22 fps，包络帧下平均值/RMS/频率显示「—」，
切频谱/测量前自动发 ENV 0）；深记录页「触发记录」走固件 `REC <n> [t] [w]` 非阻塞武装 →
每 200 ms 轮询 `STAT` 的 `rec=` → done 后先 `STOP` 再取 `FMT 6 + CAP` 包络 → 视口防抖 100 ms 用
`DEEPWIN <start> <len>` 取回样点级窗口（底层包络带 + 上层折线双层渲染；窗口帧严格按 0..4095
12 位码校验，越界报「帧口径不一致」）；另有「连续触发记录」、「取消武装」、「导出当前视口」、
「导出原始记录（慢，约 23 s）」。老固件（fw<1.15 或 REC 回 404/501）自动回退
到原有 PRE+CAP 流程并提示。命令登记表新增 `REC` / `DEEPWIN`，`STAT` 追加 `rec=<armed>/<warm>/<done>/<early>/<trig>`。

重新构建需要 Windows x64、Python 3.12 x64 和 Inno Setup 6.7。使用 PowerShell 7 在仓库根目录运行以下命令。若编译器位于自定义目录，可用 `-InnoCompiler` 提供 `ISCC.exe` 路径。

```powershell
pwsh -NoProfile -File scripts/build_scope_installer.ps1 -Python C:\Path\To\python.exe
```

构建输出在 `dist/`，包含安装器和配套的 `.sha256` 校验文件。安装器内置 Qt、Python 和串口运行库，JTAG 邮箱模式需要另行安装 Vivado XSDB。

## 源码工具

| 文件 | 作用 | 需要 | 自检 |
|---|---|---|---|
| `scope_serial.py` | 示波器上位机：波形/游标/包络/FFT/CSV 导出；命令可走 JTAG 邮箱 | pyqtgraph + PyQt5（可选）、pyserial（仅 `--port`）、xsdb（仅 `--transport mailbox`） | `--selftest` |
| `board_flash.py` | 上板：ps7_init + xsdb 烧 bit + dow elf + con，等 UART banner | xsdb（仅真烧）、pyserial（仅 banner） | `--selftest` |
| `jtag_cmd.py` | 经 JTAG 邮箱下发**一条**命令（地址从 banner 抓） | xsdb、pyserial（仅 `--from-banner`） | `--dry` |
| `jtag_shell.py` | 经 JTAG 邮箱**连续**下发（一个常驻 xsdb，串口常开；`--stdin` 即交互式）。实板验证：A9 不停、不重烧、不改固件 | xsdb、pyserial | `--dry-run` |
| `live_capture.py` | 经 JTAG 邮箱跑一批命令，产出 `accept.py --transport raw` 能吃的 `.bin/.txt`（`src=mailbox` 标记让 #7 吞吐、#9 duty 自动 SKIP） | xsdb、pyserial | `--dry-run` |
| `protocol.py` | 三档协议编解码（纯标准库，被上面两个 import） | 无 | 无参数运行即自测 |
| `README.md` | 本文件 | — | — |

三个脚本都遵守 SPEC §5：**模块加载时不 import Qt、不打开串口**，所以
`--selftest` 在没有板子、甚至没有 PyQt 的机器上也返回 0。

Python 解释器（本机）：
`C:\Users\14000\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe`
（PATH 里的 `python` 是 Store 别名，不可用。）

```powershell
$py = "C:\Users\14000\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe"
& $py -m pip install pyserial pyqtgraph PyQt5    # 已有可跳过
```

---

## 1. scope_serial.py

### 1.1 三种跑法

```powershell
# 无板演示（内置伪造帧源，三角波 + 触发）
& $py tools\scope_serial.py --sim

# 真串口
& $py tools\scope_serial.py --port COM13 --transport serial

# 真机改设置：波形仍从 COM13 进，命令走 JTAG 邮箱（地址取自抓包或 banner）
& $py tools\scope_serial.py --port COM13 --transport mailbox `
      --mb-from-capture artifacts\logs\cap_20261130_011842.txt

# 自检（不需要 Qt / 板子 / 串口 / xsdb）
& $py tools\scope_serial.py --selftest

# 无界面抓 200 帧导 CSV（CI / 无显示器时用）
& $py tools\scope_serial.py --sim --headless --frames 200 --out artifacts\cap.csv
```

### 1.2 命令行参数

| 参数 | 默认 | 说明 |
|---|---|---|
| `--sim` / `--port COM13` | 二选一必填 | 数据源 |
| `--baud` | 115200 | 8N1 |
| `--sim-format bin\|csv` | bin | 仿真源发二进制帧还是 `CAP ...` 文本帧 |
| `--shape sine\|triangle\|square\|noise` | triangle | 仿真波形 |
| `--period` | 64 | 仿真波形周期（样点），`fs/period` 就是基频 |
| `--noise` | 6.0 | 噪声 sigma（LSB 0..4095） |
| `--no-trigger` | off | 仿真源不模拟触发（波形会"跑"） |
| `--ns` | 256 | 仿真帧长（16..1024） |
| `--env` | off | 从包络模式（ENV 1）开始 |
| `--trig-pos` | 0.5 | 触发标记在帧内的位置比例，见 §3.3 |
| `--transport dry\|serial\|mailbox` | dry | 命令通道（mailbox = JTAG 邮箱，真机能改设置） |
| `--mb-line/--mb-len/--mb-req 0xADDR` | — | 邮箱三个地址（三个一起给才生效；换编译就变，别跨镜像复用） |
| `--mb-from-capture TXT` | — | 从抓包 `.txt` 的 `# MB line=.. len=.. req=..` 取地址 |
| `--xsdb PATH` | Vivado 2025.2 | mailbox 用的 xsdb（后台线程只起一个常驻进程） |
| `--fs` | 115740 | 采样率，默认 `fclk/312` |
| `--out-dir` | artifacts | CSV / 截图落盘目录 |
| `--headless --frames N --out P` | — | 无界面抓取（`--frames` 只在 headless 模式生效，GUI 忽略） |
| `--autoquit 2` / `--shot P` / `--offscreen` | — | 演示与无头验证（`--shot` 会把状态栏、解出帧数/坏帧/CRC 打到 stdout） |
| `--auto-cmd CMD` / `--auto-cmd-delay S` | 可重复 / 3.0 | **无人值守 GUI 联调**：窗口显示后自动经当前 transport 发命令（如 `--auto-cmd STAT --auto-cmd "PROD 1"`），不点按钮也能验证 mailbox 命令通道与出帧 |
| `--selftest` | — | 无依赖自检 |

### 1.3 界面怎么用

- **主图**：网格 + 波形；`ENV 1` 时改画 MIN/MAX 包络（两条线 + 填充），x 轴变"包络 bin"。
- **游标**：两条可拖竖线，顶上一行实时读数
  `A=#64 (+553.0 µs)  B=#160 (+1382.4 µs)  Δt = 829.4 µs / 96 样点  ΔV = -2406 LSB`
  （`Δt = 样点差 × 1e6/fs`，所以 `fs` 是准的，读数才准）
- **触发标记**：粉色虚线 `TRG`，位置见 §3.3。
- **控制面板**：抽取倍率（`RATE`）、每帧采样点数（`NS`）、输入通道（`CH`）、触发电平（`LVL`）、预触发帧数（`PRE`）各有「应用设置」按钮。另有触发开关（`TRG`）、触发边沿（`EDGE`）、包络显示（`ENV`）以及 `CAP`、`PROD 1`、`STOP`。
  另外有手敲命令行（回车发送，走 SPEC §3 的命令表）。
- **导出 CSV / FFT / 截图 / 清屏**：右上一排。FFT 会在下方展开第二个图（Hann 窗，numpy）。
- **日志框**：每条命令与回复（`# ...`）都打印，dry-run 也在这里显示；mailbox
  模式下 `[tx] ... (queued)` 表示已入队、`[mb]` 行是后台线程的回包/失败/地址发现。
- **状态栏**：`fps / bad(CRC) / fs / ns / seq / RAW|ENV / transport`，transport
  会写成 `mailbox(COM13 line=0x6dfc)`；还没地址时是 `mailbox(no addresses yet)`。

### 1.4 接自己的串口 / 命令通道

命令通道是**可插拔的 transport**，三选一（`--transport`）：

| transport | 行为 | 什么时候用 |
|---|---|---|
| `dry`（默认） | 只 `[dry-run] CMD` 打印 | 接板前验证命令拼装 |
| `serial` | 写 `CMD\n` 到同一个串口 TX；**这块板上是空写**（PS UART1 RX 无信号），只有把 PL UART 接过来才有意义 | 调试 PL UART 路径 |
| `mailbox` | 后台线程经 xsdb 写 `g_jtag_line/len/req`，GUI 不卡；回包仍从 UART 流看 | 真机正式路径 |

**注意**：PS UART1 的 RX 引脚没有信号（发 474 B 后 `STAT` 仍报 `urx=0`），所以板上
收不到串口命令 —— `--transport serial` 在这块板上是**往空处写**，状态栏/一次性警告
都会这么说。能改板子设置的只有 **JTAG 邮箱** `--transport mailbox`
（`g_jtag_line[64]/len/req`：xsdb 的 `mwr -force` 在 A9 运行中就能写，req 必须最后写；
实现复用 `tools\jtag_shell.py` 的 `build_tcl()`/`mb_from_capture()`）。

`mailbox` 的线程边界：**GUI 线程只入队**（有界 64 条，满了返回 False 并记日志），
一个 worker 线程独占 JtagLink 的 `start()/send()/close()`；`close()` 幂等，重复调用
不会把 link 关两次。地址按优先级取：`--mb-line/--mb-len/--mb-req` ->
`--mb-from-capture` -> 从 GUI 正在读的串口流里自动抓 `# MB ...`（适合"先开界面、
后复位板子"）。一个地址都没有时 `send()` 返回 False 并在日志里说清楚怎么补，
不会崩、也不会偷偷连 xsdb。

> 为什么 GUI 用一个 `GuiJtagLink` 子类而不是直接 `JtagLink`：Windows 的 COM 句柄
> 是独占的，`SerialSource` 已经打开 COM13 收波形；`JtagLink.start()` 再 open 一次
> 会 `Access is denied`。所以 GUI 只保留它的 xsdb 半边，回包由串口流
> (`SerialSource -> StreamDecoder`) 显示 —— 数据方向不用改。

### 1.5 CSV 导出格式

文件是 UTF-8 **带 BOM**（Excel 在中文 Windows 上直接双击不乱码），`#` 开头是元数据：

```
# scope_serial.py v0.1.0 CSV 导出
# exported_at=2026-11-28T23:51:35
# source=sim(ns=256 shape=triangle env=0 fmt=bin trg=1 noise=6.0)
# fclk=36111110 fs=115740 rate=1 ns=256 ch=0 env=0
# trigger=1 edge=R level=2048 pre=0
# frames=50 bad_frames=0 protocol=v1
seq,idx,t_us,adc
0,0,0.000000,3254
```

三种表头，按捕获内容自动选：

| 情况 | 表头 |
|---|---|
| 全是普通帧 | `seq,idx,t_us,adc` |
| 全是包络帧 | `seq,bin,t_us,min,max` |
| 两者混在一起 | `seq,idx,t_us,adc,role`（`role=raw/min/max`，长表） |

---

## 2. board_flash.py

上板序列固定四步（SPEC §0，不做 SD/QSPI/PCAP 自启动）：

```
rst -system        # 复位 PS+PL
fpga -file <bit>   # 配置 PL
dow <elf>          # 下载 PS ELF 到 OCM
con                # 放开 CPU
```

### 2.1 用法

```powershell
# 只看会执行什么（本机没板子时的默认验证路径，恒返回 0）
& $py tools\board_flash.py --dry --bit artifacts\fake.bit --elf artifacts\fake.elf

# 真烧 + 等 banner
& $py tools\board_flash.py --bit build\top.bit --elf sw\app.elf --com COM13

# 自检：Tcl 四步、路径引号、banner 匹配/超时
& $py tools\board_flash.py --selftest
```

| 参数 | 默认 | 说明 |
|---|---|---|
| `--bit` / `--elf` | `artifacts\fake.bit/.elf` | 位流 / ELF |
| `--com` | `COM13` | banner 串口；空串 `--com ""` 表示不等 |
| `--xsdb` | `D:\vivado\2025.2\Vivado\bin\xsdb.bat` | xsdb |
| `--timeout` | 30 s | banner 超时 |
| `--xsdb-timeout` | 180 s | xsdb 进程超时 |
| `--expect` | `READY|SCOPE|HELLO` | banner 正则（大小写不敏感） |
| `--mode file\|eval` | file | file=写临时 .tcl 传路径；eval=`xsdb -eval "<tcl>"` |
| `--tcl-out` | — | 把生成的 Tcl 存一份 |
| `--no-banner` | off | 不等 banner |
| `--dry` | off | 只打印命令 + Tcl，不跑 xsdb、不开串口、不落临时文件 |

### 2.2 生成的 Tcl 长这样

```tcl
# Generated by board_flash.py v0.1.0 -- Zynq-7020 boot sequence (SPEC 0).
#   Steps: rst -system -> fpga -file -> dow -> con. One-shot JTAG download;
#   no SD/QSPI/PCAP autoboot logic. ...

set bit_file "D:/work/ees331_scope2/artifacts/fake.bit"
set elf_file "D:/work/ees331_scope2/artifacts/fake.elf"

puts "board_flash: 1/4 rst -system"
rst -system
...
con
puts "board_flash: done (bit+elf downloaded, waiting for UART banner)"
```

路径处理：反斜杠统一换成正斜杠，再用 Tcl 双引号包起来，对 `"` `[` `]` `$` 做转义；
`selftest` 里用 tkinter 的 Tcl 解释器真的 eval 一遍再 compare，不是只做字符串比对。

编码：xsdb 的 `source` 按**系统 ANSI 编码**读文件（中文 Windows = cp936），不是 UTF-8。
所以生成的 Tcl 注释一律 ASCII、文件按本地编码落盘（纯 ASCII 时字节完全一致）；
带中文的路径也能正确往返（`selftest` 里有 `D:\项目 档案\...` 的用例）。
编不进去的字符（例如 emoji 路径）会直接报错并建议改用 `--mode eval`，不会写出半个坏文件。

### 2.3 banner 等待

- **先开串口再烧**：`con` 之后 banner 往往立刻出来，晚开串口会漏掉开头几行。
- `reader.read()` 循环到正则命中或超时，打印 `命中 'READY'，用时 2.31 s（共收 512 字节）`。
- 分片到达没问题：`BannerWaiter` 保留跨 chunk 的尾部字节。
- 超时会打印最近收到的 200 字节内容，方便判断板子到底跑到哪。
- xsdb 输出里出现 `ERROR` 但退出码是 0 时只告警（xsdb 有这种坏习惯）。

### 2.4 jtag_cmd.py —— 经 JTAG 邮箱下发一条命令

**为什么需要它**：PS UART1 的 RX 引脚没有信号（命令通道在这块板上是空写），
命令只能从 JTAG 邮箱进（固件轮询 `g_jtag_line[64] / g_jtag_len / g_jtag_req`，
写 `req=1` 才算提交）。`board_flash.py` 只负责"把程序放上去"，`jtag_cmd.py`
负责"放上去之后发命令"。

**邮箱地址每次编译都会变**（`.data.mailbox` 里的三个符号），所以**不许写死**：
从固件 banner 的 `# MB line=0x.. len=0x.. req=0x..` 那一行抓。抓法有两种：

```powershell
# ① 自动：先复位板子让固件重打 banner，脚本自己抓三个地址
& $py tools\jtag_cmd.py --cmd "STAT" --from-banner COM13

# ② 手动：banner 已经打过了（或从串口日志里抄的地址），直接给
& $py tools\jtag_cmd.py --cmd "VER" --mb-line 0x2718 --mb-len 0x2714 --mb-req 0x2710

# 只看看会生成什么 Tcl（不开 xsdb、不碰板子；CI 用这个）
& $py tools\jtag_cmd.py --cmd "CAP" --mb-line 0x2718 --mb-len 0x2714 --mb-req 0x2710 --dry
```

| 参数 | 默认 | 说明 |
|---|---|---|
| `--cmd` | 必填 | 命令字符串（≤63 B，不含 `\n`），如 `STAT` / `VER` / `PLCHK` |
| `--from-banner COM` | — | 从该串口读 banner，正则抓 `# MB line=... len=... req=...` |
| `--mb-line` / `--mb-len` / `--mb-req` | — | 三个符号地址（十进制或 `0x..`）；给了就不再读 banner |
| `--banner-timeout` | 25 s | 等 banner 的最长时间 |
| `--xsdb` | `D:\vivado\2025.2\Vivado\bin\xsdb.bat` | xsdb 路径 |
| `--dry` | off | 只打印 Tcl，退出码 0 |

- **写成三步、顺序不能换**：先写 `line[]`（按 32 位小端打包，最多 16 个 word），
  再写 `len`，**最后**写 `req=1`。先写 `req` 会让固件读到半截命令。
- 用 `targets -set -filter {name =~ "APU*"}`（APU 层）而不是 A9 核：CPU 在跑的时候
  xsdb 的 `mrd` 会被拒绝，但 APU 层的 `mwr -force` 写通路可用；读回校验交给固件
  （它会回 `# OK` / `# ERR`），回复从 UART1 TX 出来 —— 所以 `--from-banner` 那条链路
  同时也是看回复的那条。
- **别在 halted 状态用 `mrd` 读 `0x4001_xxxx`**（见 `docs/上板记录_v1.md` §3：会把 DAP 打进粘滞态）。

---

## 3. 协议（SPEC §4 的实现口径）

### 3.1 二进制帧

| 偏移 | 长度 | 字段 | 说明 |
|---|---|---|---|
| 0 | 1 | `A5` | 前导 1 |
| 1 | 1 | `5A` | 前导 2 |
| 2 | 1 | `ver` | `0x01` |
| 3 | 4 | `seq` | LE32，帧序号（回绕用 `&0xFFFFFFFF`） |
| 7 | 2 | `ns` | LE16，payload 里的 **uint16 个数** |
| 9 | 1 | `ch` | 通道 0/1/2 |
| 10 | 1 | `flags` | 见下 |
| 11 | `ns*2` | `payload` | LE16 采样值 0..4095 |
| `11+2ns` | 2 | `crc16` | CCITT-FALSE，覆盖 `ver`..`payload` 末尾 |

`flags`：bit0 包络（MIN/MAX 交错）、bit1 触发帧、bit2 溢出。

CRC16-CCITT-FALSE：`init=0xFFFF, poly=0x1021`，MSB first、不反转、xorout=0。
已知向量：`crc16(b"123456789") == 0x29B1`（自测里断言）。

### 3.2 包络帧已定稿：`ns=256` / payload 512 B / 128 对

以前 SPEC §4 同时写"256 对 MIN/MAX"和"512 字节"，12 bit 下这两个数不能同时成立
（256 对 = 1024 B）。**2026-11-29 固件定稿**：`ns=256` → **128 对** → **payload 512 B**
（整帧 525 B，`flags.bit0=1`）。

工具的口径和它一致、而且不猜：payload 恒为 `ns` 个 LE16，`flags.bit0=1` 时解释成交错
(min,max) 对，所以 **对数 = ns//2**、**值个数 = ns**。于是：

| 固件发 | ns 字段 | payload | 对数 | 帧长 |
|---|---|---|---|---|
| **v1 定稿（现状）** | 256 | 512 B | 128 对 | 525 B |
| 若改发 256 对 | 512 | 1024 B | 256 对 | 1037 B |

解析器两种都能吃（长度全由帧头 `ns` 驱动），**不需要按 `flags.bit0` 切宽度**。

v1.16.0 起预览包络（ENV 1）由片上 RISC-V 软核 task 4 计算、ARM 每帧用参考值核对并在
不一致/不可用时回落，但 **ENV 帧格式/大小完全不变**（仍 128 对、525 B）；引擎来源只通过
`STAT` 末尾 `envrv=<none|arm|rv|bad>` 上报——`scope_serial.py` 按名字解析并显示在固件状态栏，
`scope_instrument.py` 显示在「包络预览」旁的引擎状态标签里。

### 3.3 触发位置

协议头里没有"触发点在帧内第几个样点"这个字段，界面的 `TRG` 线按 `--trig-pos`
（默认 50%）画。等 S3 固件把触发偏移放进 flags 之外的空位（或 `PRE` 语义定下来）再改成真值。

### 3.4 CSV 档

```
CAP <seq> <n> v0,v1,...,v{n-1}\n
```

值 `0..4095` 十进制。解析器会校验 `n == len(values)`，不匹配算坏帧。

### 3.5 文本档

`<CMD> [args]\n`（ASCII、≤64 B），回复 `# ...`；出错 `# ERR <code> <msg>`。
`protocol.parse_reply()` 把 `# OK/# ERR/# VER/# STAT/# HELP` 都解析成 dict
（`fw=0.1.0` 那种多点的值保持字符串，不会被当成 float）。

---

## 4. 常见问题

**没有 PyQt5 / pyqtgraph？**
`--selftest`、`--headless` 照样能用；直接 `--sim` 会给出安装提示并退出码 2：
```
[启动失败] 界面需要 pyqtgraph + PyQt5，当前导入失败：...
  安装：<python> -m pip install pyqtgraph PyQt5
```

**没有显示器/远程会话想验证界面？**
`--offscreen --autoquit 2 --shot out.png`。注意 Qt 的 offscreen 平台在部分 Python
发行版里找不到字体，截图上文字会是空白——设 `QT_QPA_FONTDIR=C:\Windows\Fonts` 即可
（正常桌面运行不需要）。

**`fs` 从哪来？**
默认 `115740 = fclk/312 = 36111110/312`（H1，写死常量带注释）。
收到 `# STAT fs=...` 回复后，界面会用回复里的值覆盖。

**为什么 `--transport serial` 板上没反应？**
这块板上 PS UART1 的 RX 引脚没有信号，串口命令是**往空处写**（固件一个字节都收不到）；
要改板子设置请用 `--transport mailbox`（JTAG 邮箱）。串口这条路径只在有人把 PL UART
接过来之后才有意义。

**坏帧计数一直涨？**
先看 `bad(CRC)` 还是坏长度：CRC 错多半是波特率/地线/流控；坏长度多半是固件 `ns`
和实际 payload 不一致。`StreamDecoder.bad_samples` 里存了最近 16 条原因。

---

## 5. 自检输出与期望

```powershell
& $py tools\scope_serial.py --selftest     # 39 项，退出码 0
& $py tools\board_flash.py --selftest      # 24 项，退出码 0
& $py tools\board_flash.py --dry --bit artifacts\fake.bit --elf artifacts\fake.elf
& $py tools\protocol.py                    # 20 项，退出码 0

# jtag_cmd.py 没有 --selftest（它只需 xsdb + 板子），离线验证用 --dry：
& $py tools\jtag_cmd.py --cmd "STAT" --mb-line 0x2718 --mb-len 0x2714 --mb-req 0x2710 --dry   # 印出 Tcl，退出码 0
```

`scope_serial.py --selftest` 的关键断言：sim 200 帧全解出、**坏帧 = 0**、
点数 = `ns*200`、seq 无缺口、CRC 独立复算一致、注入 3 个坏 CRC 被计数且能重同步、
包络 128 对且 min ≤ max、CSV 行数/表头/元数据、FFT 峰值落在 `fs/64`
（numpy 缺失时该项 `[SKIP]`，不算失败）；STAT 按名字解析含 v1.16 `envrv=`（老行缺字段为
None、显示行不出现 `envrv=`；未知取值保留原文不崩）。

mailbox 那组断言全部用假 link（**不需要 xsdb、不需要串口**）：没地址时 `send()`
返回 False 且日志说清怎么补；3 条命令按 FIFO 到达 `link.send()`；回包/失败都
变成事件（失败不会静默丢）；`close()` 停 worker 且 link 只关一次、可重复调用；
地址优先级（显式 > 抓包 > banner 自动抓，跨块也能拼出来）。

`gui_smoke.py` 现在跑两遍 `run_gui()`（106 项断言）：第一遍 dry-run 跑完整场景，
第二遍 `--transport mailbox` + 假 link，验证 offscreen 窗口能建、状态栏带上
`mailbox(COM13 line=0x...)`、旋钮命令真的经后台 worker 到 link、关窗停线程。

---

## 6. 已知未完成项

1. **GUI 的 mailbox 通道只在离线验证过**：`scope_serial.py` 的 `MailboxTransport`
   会在后台线程里起一个常驻 xsdb 并写邮箱，但"GUI 点一下 -> 板子真的变"这一步
   要上板做（见 §2.4 的邮箱命令）；离线只有假 link 的单测/冒烟覆盖。
2. **真板全链路未验证**（本机没有板子）：xsdb `connect` 的等待、Tcl 序列、邮箱
   时序已有 `jtag_shell.py` 的实板记录，但 GUI 进程里的 `GuiJtagLink` 是新的
   组合（COM13 归 SerialSource、xsdb 只写内存），第一次上板请盯着日志。
3. **触发偏移**是占位（`--trig-pos`），等固件给真值。
4. **界面只在 offscreen 下截图验证**过（波形/游标/包络/网格/状态栏都渲染正确），
   没在真人桌面上点过按钮；按钮回调逻辑靠 dry-run 与 mailbox 假 link 两条路径覆盖。
5. ~~`ENV` 的 256 对 vs 512 字节二义性~~ **已定稿**（§3.2）：`ns=256` / 128 对 / 512 B payload。

---

License: MIT（本目录按 SPEC §5 使用 MIT）
