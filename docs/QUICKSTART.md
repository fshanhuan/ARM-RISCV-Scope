# 快速开始

当前交付为 **Windows 上位机 v1.19.0** 和 **板端固件 v1.19.0（`core_v23`）**。[全部下载与校验](https://github.com/fshanhuan/ARM-RISCV-Scope/releases/tag/v1.19.0)

## 无板体验

1. [下载并运行 Windows 安装包](https://github.com/fshanhuan/ARM-RISCV-Scope/releases/download/v1.19.0/EES331-Scope-Setup-1.19.0-x64.exe)。需要 Windows 10 1809 或更新版本、x64。
2. 从开始菜单打开「EES331 示波器」，选择「模拟演示」，或用「回放原始抓包」打开[真板样例](../diag/fixtures/live_20261130_104518.bin)。
3. 在「示波器」页试用时基、触发与频谱，在「深记录」页查看触发点前后的样点。

## 连接 EES-331

1. 解压[板卡启动包](https://github.com/fshanhuan/ARM-RISCV-Scope/releases/download/v1.19.0/EES331-Board-1.19.0.zip)。目录内应有 `soc_min_wrapper.bit`、`scope_v1.elf` 和 `ps7_init.tcl`。
2. 连接 USB-JTAG 和控制台串口。在上位机选择「USB-JTAG 与串口」，选择 COM 口和 Vivado 2025.2 的 `bin\xsdb.bat`。
3. 冷启动时勾选「FPGA 未配置时自动下载」，板卡发布目录指向解压目录。连接后应能看到 `VER` 中的 `fw=1.19.0 bit=core_v23 xdc=v1` 、`live=1` 和 `spec=1`。看到「板卡在线」后点「运行」。
4. 配套固件默认回传板端包络和同帧测量。打开「频谱」即可查看 ARM 计算的同帧完整 FFT。单次捕获后也可读取冻结帧的频谱。

[Windows 使用指南](../tools/windows/UserGuide.txt)包含串口设置、启动信息和深记录操作。

## 从源码运行

在仓库根目录使用 Windows x64 Python 3.12：

```powershell
py -3.12 -m pip install -r tools/windows/requirements.txt
py -3.12 tools/scope_desktop.py --sim
```

构建固件、安装包及运行检查的命令见[发版检查单](发版检查单.md)。[v1.16.0 历史启动与诊断说明](https://github.com/fshanhuan/ARM-RISCV-Scope/blob/v1.16.0/docs/QUICKSTART.md)
