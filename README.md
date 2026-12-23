# EES331 Scope · 基于 ARM 与 RISC-V 软核的示波器

**把 EES-331（Zynq-7020）开发板变成一台由 Windows 操作的开源数字示波器与触发记录仪。**

在电脑上实时查看板端包络与同帧测量值，一键设置时基和触发。用单次捕获冻结波形，或在深记录里查看触发前后的原始样点，再保存 CSV 或截图。没有板卡也能试用模拟波形和回放真板抓包。

[**下载 Windows 安装包**](https://github.com/fshanhuan/ARM-RISCV-Scope/releases/download/v1.19.0/EES331-Scope-Setup-1.19.0-x64.exe) ·
[板卡发布包](https://github.com/fshanhuan/ARM-RISCV-Scope/releases/download/v1.19.0/EES331-Board-1.19.0.zip) ·
[快速开始](#快速开始) ·
[Windows 使用指南](tools/windows/UserGuide.txt)

![EES331 Scope 示波器界面，显示实时波形、采集设置和测量读数](figures/scope/oscilloscope.png)

*上位机 v1.18.3 真板界面，CH 0 的约 1 kHz 回环波形已通过单次触发捕获。*

## 用 Scope 做什么

| 场景 | 操作 |
| --- | --- |
| **观察实时波形** | 一键设置时基、垂直刻度和边沿触发，也支持手动调节、Auto／Normal 连续预览和 Single 单次捕获。 |
| **测量与分析** | 查看 ARM 随包络回传的频率、峰峰值、平均值、交流 RMS 和采样率。支持游标测时间差，v1.19.0 固件支持 ARM 完整频谱。 |
| **捕获偶发事件** | 武装一次触发记录，查看触发前后的整段包络，再拖动选区回读原始样点。也可设置连续触发记录。 |
| **回看与导出** | 沿时间轴浏览当前会话最近 500 帧，或打开保存的 `.bin` 抓包。可导出 CSV、截图或深记录的当前选区。 |

## 快速开始

### 无板体验

1. [下载安装包](https://github.com/fshanhuan/ARM-RISCV-Scope/releases/download/v1.19.0/EES331-Scope-Setup-1.19.0-x64.exe)（Windows 10 1809+ / Windows 11，x64）。
2. 从开始菜单打开「EES331 示波器」，选择「模拟演示」。也可以选择「回放原始抓包」，打开仓库里的[真板抓包样例](diag/fixtures/live_20261130_104518.bin)。
3. 在「示波器」页试用时基、游标和频谱，切到「深记录」页试用触发记录。

当前交付版为 **Windows 上位机 v1.19.0**，板卡配套 **固件 v1.19.0（`core_v23`）**。[发布页与校验文件](https://github.com/fshanhuan/ARM-RISCV-Scope/releases/tag/v1.19.0) · [v1.18.3 交付与验收记录](docs/结项_最终交付.md)

<details>
<summary>从源码运行 Windows 上位机</summary>

安装 Python 3.12 x64 后，在 PowerShell 运行以下命令。

```powershell
git clone --branch scope-v1 https://github.com/fshanhuan/ARM-RISCV-Scope.git
cd ARM-RISCV-Scope
py -3.12 -m pip install PySide6-Essentials==6.8.3 pyqtgraph==0.14.0 pyserial==3.5
py -3.12 tools/scope_desktop.py --sim
```

</details>

### 连接板卡

准备 EES-331、USB-JTAG、控制台串口和 Vivado 2025.2 的 XSDB。解压[板卡发布包](https://github.com/fshanhuan/ARM-RISCV-Scope/releases/download/v1.19.0/EES331-Board-1.19.0.zip)，从上位机选择「USB-JTAG 与串口」、对应的 COM 口和 XSDB 路径。需要冷启动时，勾选「FPGA 未配置时自动下载」并指定解压后的发布目录。板卡在线后点「运行」。[上板步骤](docs/QUICKSTART.md) · [连接说明](tools/windows/UserGuide.txt)

### 构建 v1.19.0 固件

```powershell
powershell -File scripts/build_fw.ps1 -ProdMin -FwVer 1.19.0 -BitTag core_v23
```

使用 `core_v23` 位流、配套的 `ps7_init.tcl` 和新生成的 `sw/build/v1/scope_v1.elf` 启动板卡。
新固件通过 `VER live=1` 声明实时测量能力。上位机默认用 `ENV 2` 接收包络与同帧读数。支持 `VER spec=1` 的固件会在打开「频谱」时回传 ARM 完整频谱。波形继续使用包络。深记录仍可按需读取原始窗口。
[实时测量协议](docs/协议_v1.md#v1180-实时测量扩展)

## 触发记录

在「深记录」页设置深度、触发边沿和电平，点「触发记录」。界面上方显示整段最小值／最大值包络，拖动选区即可在下方查看对应的原始样点。两个视图以触发点为 `Δt = 0`，可单独导出当前选区。

![EES331 Scope 深记录界面，上方是整段包络，下方是以触发点为零点的原始样点](figures/scope/trigger-record.png)

*模拟触发记录，上方阴影为当前选区。*

## 板卡规格

| 项目 | 实测或配置 |
| --- | --- |
| 平台 | EES-331 · Zynq-7020 · 12 位 XADC |
| 实时采样率 | 默认 **116.4 kSa/s**，单通道快档（`RATE 1 104`）实测 **349.3 kSa/s** |
| 深记录 | 最多 **131,072 点**，默认采样率下覆盖约 **1.13 秒**。先读整段包络，再按窗回读原始样点 |
| 波形预览 | 在 115200 baud 下，1024 点原始帧约 **5.6 帧/s**，最小值／最大值包络约 **22 帧/s** |

XADC 输入通道采用轮询，当前验证接线使用 **AD11（CH 0）**。板卡没有抗混叠低通。深记录以样点位置标记触发，真板触发在会话中的时刻以主机轮询估算的区间显示。[真板记录](docs/上板记录_v1.md) · [协议与测量条件](docs/协议_v1.md)

## 工程文档

FPGA 负责采样、触发和深存储。ARM 固件负责板卡控制、测量与数据传输，片上 RISC-V 软核参与包络计算。Qt 上位机根据测量结果调整采集参数，负责显示、回放和导出。

[文档索引](docs/README.md) · [接口规格](SPEC.md) · [位流与构建清单](docs/位流与构建清单.md) · [原 RISC-V SoC 工程](https://github.com/fshanhuan/ARM-RISCV-Scope/tree/main)

RTL 与固件采用 [Apache-2.0](LICENSE)，上位机与工具采用 [MIT](LICENSES/MIT.txt)，文档采用 [CC BY 4.0](LICENSES/CC-BY-4.0.txt)。位流及第三方组件的许可详见 [NOTICE](NOTICE) 和 [THIRD_PARTY.md](THIRD_PARTY.md)。
