# QUICKSTART —— 三条命令上手（v1.16.0）

> 目标：**5 分钟内看到波形**，或者在没有板子的机器上**确认仓库是绿的**。
> 细节都指向别的文档，这里只给最短路径。文档地图见 [`README.md`](README.md)。

## 0. 前置

| 项 | 要求 | 说明 |
|---|---|---|
| Python | **3.9+** | 离线工具/自测只需要标准库；真实抓包再 `pip install pyserial` |
| PowerShell | Windows PowerShell 5.1+ / pwsh 7+ | 本仓库的脚本是 `.ps1` |
| git | 任意可用版本 | 本机 `E:\Git\cmd\git.exe` 的 DLL 缺失（`0xC0000135`），一律用 `D:\tools\MinGit\cmd\git.exe` |
| 板子（只有上板才要） | EES-331（Zynq-7020）+ Vivado 2025.2 | 位流/ELF **不在 git 里**，要自己构建（§2） |

**环境变量**（都可选；设了就不用在命令行里写死路径，脚本/工具按名字认）：

| 变量 | 给谁 | 不设时的行为 |
|---|---|---|
| `DSH_PYTHON` | `scripts\offline_gate.ps1`、`dev_env.ps1` | 依次找 `PYTHON` / `python` / `python3` / 常见安装路径 |
| `IVERILOG` | 离线门禁的仿真段、`tools/check_*.py` | 找 PATH 上的 `iverilog`；找不到就那几项 **SKIP**（SKIP 不算 PASS） |
| `ARM_GCC` | `scripts\build_fw.ps1`（编固件） | 找 PATH 上的 `arm-none-eabi-gcc` |
| `SERIAL_PORT` | `tools/capture.py`、`scope_serial.py`、`jtag_shell.py`、`live_capture.py` | 缺省 `COM13`（PS UART1） |
| `XSDB` | `capture.py` / `jtag_shell.py` / `live_capture.py` | 缺省 `D:\vivado\2025.2\Vivado\bin\xsdb.bat` |

> 例：`$env:DSH_PYTHON = 'C:\Python39\python.exe'`；`$env:SERIAL_PORT = 'COM13'`。
> 波特率：缺省 **115200**；快档（固件用 `-DSCOPE_UART_FAST_BAUD=2` 编过时）用
> `--fast` 或 `--baud 1843200`（**1,843,200 是唯一实测可达的快档**；档 1 是它的废弃别名）。

---

## 1. 取代码

```powershell
& D:\tools\MinGit\cmd\git.exe clone <this-repo> ees331_scope2
cd ees331_scope2
```

## 2. 下载位流 + ELF（有板子才需要；**不用 Vivado GUI**）

```powershell
# 先看它会做什么（不碰板子、不写文件）
python tools\board_flash.py --dry
# 真下载：位流 + ELF + ps7_init 一条龙（v1.16.0 的交付位流是 core_v23，显式给路径）
python tools\board_flash.py --bit artifacts\core_v23\min_proj\min_proj.runs\impl_1\soc_min_wrapper.bit
# 或者用 capture.py 一条命令：flash + 预置命令 + 抓串口
#   ★ capture.py **没有默认位流**：不给 --bit 只列出现有位流并 exit 2；
#     --elf / --ps7 也都要给，少一个就会静默烧错东西
python tools\capture.py --cap 8 --cmds "VER,PLCHK,STAT,CAP"
```

> `artifacts\` 里的位流/ELF **不入库**。要自己构建：
> `fpga\build_min.tcl`（Vivado 批处理，见 [`位流与构建清单.md`](位流与构建清单.md)）与
> `scripts\build_fw.ps1`（ARM 固件，`-Host` 可只跑 host 自测）。
> 抓包落在 `artifacts\logs\cap_<stamp>.bin/.txt`（`live_capture.py` 还会写 `.bin`，二进制帧离线解码必须用它）。

## 3. 烧板后第一眼看 `# VER`

```powershell
python tools\jtag_shell.py --cmd "VER" --from-banner COM13
#   期望： # VER fw=1.16.0 bit=core_v23 xdc=v1
python tools\scope_serial.py --port COM13 --baud 115200      # GUI（旋钮走 JTAG 邮箱）
```

判读（**三条就够**）：

1. `# VER` 有回 → 命令通道通（JTAG 邮箱在线）。**上电 ≥1 s 再发命令**；首条 `STAT`
   若 `fshw=0` 或 `fsbad=1` **属正常**（500 ms 测量窗口还没滚完），第二次再看。
2. `STAT` 里 `fclk≈36,326,6xx fshw≈116,43x`（文档常量是 `36,324,338 / 116,424`，
   差 +0.006% 属测量窗口噪声，别当故障）→ 时基对；`fshw` 掉到 **110,138 那种**
   才是 **FCLK0/ps7_init 配错**，不是"开机早期不稳"，等也不会好。
3. `PLCHK ok=1` → PL/采集链活着；`lvl` 恒 0、`cnt` 不涨才是"PL 活着但没采"。
4. 看预览包络是谁算的：`STAT` 行尾 `envrv=rv`（软核 task 4，ARM 已逐桶核对；`NS∈[128,1024]`）/
   `arm`（ARM 回落：`NS<128`、短帧、老位流/`core_v22`、RVZ/FEATX 占 tap、ETS/BODE 扫描、`PROD 2`+`NS<1024`）/
   `bad`（软核结果与参考不等，已发 ARM 参考）/ `none`（还没发过 ENV 帧或刚 `ENV 0`）。
   **GUI 默认时基 2 ms ⇒ NS≈233**；`core_v23` + 固件 1.16.0 下应 `rv`，`NS 64` 应 `arm`（契约，不是故障）。

---

## 4. 没板子也能跑（`scripts\offline_gate.ps1`）

```powershell
powershell -NoProfile -File scripts\offline_gate.ps1
#   期望最后：47 项 PASS（缺 iverilog/ARM gcc 的项标 SKIP；SKIP 不算 PASS）
```

单件自测（都无 Qt、无硬件依赖）：

```powershell
python tools\scope_serial.py --selftest     # 期望最后一行：scope_serial.py 自测全部通过（无 Qt、无硬件依赖）
python tools\protocol.py                    # 期望最后一行：protocol.py 自测全部通过
python tools\plot_capture.py --selftest     # 期望最后一行：== RESULT: 17 pass / 0 fail ==
```

重放真板夹具（复现历史判据，不需要板子）：

```powershell
python diag\accept.py --transport raw --replay-file diag\fixtures\real_20261129_235014.txt
```

---

## 5. 下一步

- 想改命令/帧：读 [`协议_v1.md`](协议_v1.md) §2–§3；
- 想改寄存器/RTL：先看 [`寄存器表_v1.md`](寄存器表_v1.md)（**新号必须先登记**）；
- 想知道"现在到底成没成"：[`上板记录_v1.md`](上板记录_v1.md) + `../README.md` 的"当前状态"；
- 接手上手：**先读 [`结项_最终交付.md`](结项_最终交付.md)**（交付物 + 四个数字 + 已知限制 + 接手 M 清单）；
  下一轮的具体任务见 [`交接_v1.16.0_与_后续计划.md`](交接_v1.16.0_与_后续计划.md) §5
  （深包络 / PL 对照 → 100 MHz 提频 → 连续 Rolling，其余见该节表）。
- ★ **上板要区分两种固件**（身份表见 [`位流与构建清单.md`](位流与构建清单.md) §4，共三个身份）：发版与产品门槛用产品固件（`build_fw.ps1 -ProdMin`，20 条命令）；完整 23 条整跑
  与冻结区 B/C/E 用全量设备固件（`build_fw.ps1` 不带 `-ProdMin`，`board_regress.ps1 -Elf …`）。
  产品固件里 `RVLOAD`/`BODE`/`FEATX` → `404 no_such_cmd`，`AWG`/`DAC` 保留。

## 6. PC 上位机（Windows 安装包，无板也能看波形）

Release 页的**第二个附件**是 Windows 安装包 `EES331-Scope-Setup-1.16.0-x64.exe`（附同名 `.sha256`；
**不进主 zip**；源码 `APP_VERSION="1.16.0"`，安装包由 `scripts\build_scope_installer.ps1` 构建；
**40,777,380 B，sha256 `3ED89571…2284AD78`**）。双击安装到当前用户（`PrivilegesRequired=lowest`，不需要管理员）→ 开始菜单
「EES331 示波器」→「模拟演示」可以练习运行、停止、时基和触发，也可以回放 `.bin` 抓包。
连板用「USB-JTAG 与串口」或「PL UART」。看到「板卡在线」后，点「运行」开始采集。
用 USB-JTAG 时，可勾选「FPGA 未配置时自动下载」并选择解压后的板卡发布目录。程序用 Vivado 检查 FPGA 的 DONE 状态，确认未配置后才通过 XSDB 下载位流和 ARM 固件。
自由采集时可勾选「显示同步」，让上位机把周期波形的上升沿对齐到画面起点。原始样点和导出时间轴保留原样。
示波器页的「**包络引擎**」状态标签显示最近一个预览包络帧的来历：`rv`=软核·每帧与 ARM 核对 /
`arm`=ARM 回落 / `bad`=核对失败回落 / `—`（还没有预览帧）。
「深记录」页可单次触发、浏览全览包络和原始波形，并把抓包、CSV、截图和设置保存到同一目录。按键与读数说明见
[`../tools/windows/UserGuide.txt`](../tools/windows/UserGuide.txt)。

不装包的源码跑法：

```powershell
python tools\scope_serial.py --sim                                   # GUI 演示（无板）
python tools\scope_serial.py --sim --headless --frames 8 --out artifacts\logs\pc_sim.csv
```

连板时板卡跑的是交付产品固件（`fw=1.16.0`，**20 条命令**）：`RVLOAD`/`BODE`/`FEATX` → `404 no_such_cmd`，
`AWG`/`DAC` 保留；命令栏按板卡 `HELP` 的列表用，别假设那三条存在。v1.15.0 起另有
`REC <n> [t] [w]`（非阻塞武装深记录）与 `DEEPWIN <start> <len>`（按窗回读），
`STAT` 行尾多一个 `rec=<armed>/<warm>/<done>/<early>/<trig>`；**v1.16.0 起再追加
`envrv=<none|arm|rv|bad>`（整行最后一个）**——预览包络（`ENV 1`）在 `NS∈[128,1024]` 时由软核 task 4 算
（`k=step=NS/128`）、ARM 逐桶核对，其余情况（`NS<128`/短帧/老位流/`core_v22` 等）回落 ARM 并如实报 `arm`。
命令条数不变（23 / 产品 20）。

License: CC BY 4.0
