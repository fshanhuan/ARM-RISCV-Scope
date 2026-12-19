# 贡献指南（CONTRIBUTING）

本项目是 Zynq-7020 上的开源示波器/记录仪，**PC 伴随式台架仪器**：板上只负责
采集、触发、计算，PC 负责显示、导出、历史。所有接口以 `SPEC.md` 为准 ——
交付物与 SPEC 冲突时，以 SPEC 为准。

- 仓库根：本目录
- 硬约束：`SPEC.md` §0 的 H1–H8（硬件事实）、§1（目录归属）、§5（代码约定）
- 基线：11-22 快照；`docs/_legacy_11-22/` 是上一版文档，**只读，不要修改**

---

## 1. 许可与签核（DCO，不用 CLA）

本项目**不使用 CLA**（贡献者许可协议）。取而代之的是 **DCO 1.1**
（Developer Certificate of Origin，https://developercertificate.org/）：
你在每个 commit 上用一个 `Signed-off-by` 尾注声明「我有权提交这段代码，
并同意它按本仓库的许可发布」。

提交时必须带 `-s`：

```bash
git commit -s -m "board: fix ADC pop path for idx35 peek"
```

生成的尾注形如（姓名与邮箱必须与 `git config user.name/user.email` 一致）：

```
Signed-off-by: ShanehanFeng <you@example.com>
```

PR 里所有 commit 都要有签核；漏了不用重写历史，补一个空提交或
`git rebase --signoff` 即可：

```bash
git rebase --signoff origin/scope-v1  # 给整条分支补签
```

**没有 `Signed-off-by` 的 PR 不会被合并。**

---

## 2. 许可分层（你的文件该用哪个 SPDX）

| 目录 | 许可 | 文件头要求 |
|---|---|---|
| `rtl/` `board/` `fpga/` `sw/` | Apache-2.0 | `SPDX-License-Identifier: Apache-2.0` |
| `tools/` `diag/` `scripts/` | MIT | `SPDX-License-Identifier: MIT` |
| `docs/` | CC BY 4.0 | 文末一句 `License: CC BY 4.0` |

SPDX 头放在**文件前 3 行内**，例如 SystemVerilog：

```systemverilog
// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 ShanehanFeng
```

Python：

```python
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 ShanehanFeng
```

PowerShell 脚本**必须纯 ASCII**（PS 5.1 按 ANSI 读脚本，中文会炸）。

引用了第三方代码 → 必须同时更新 `THIRD_PARTY.md`（见其第 5 节）；GPL 代码
不能直接进入 Apache-2.0 目录，先看 `THIRD_PARTY.md` §4 的隔离方案。

---

## 3. 提交流程

1. **开 Issue 或先说清楚**：改寄存器语义、改协议、改 H1–H8 相关的常量，
   必须先在 Issue 里对齐 —— 这几处最容易把别人的交付物弄坏。
2. **切分支**：从 `scope-v1` 建立工作分支，例如 `git switch -c fix/adc-pop-idx35 scope-v1`。
3. **只改 SPEC §1 里归属你的文件**：不要顺手改别人的文件，不要碰
   `docs/_legacy_11-22/`。
4. **本地自检**：见第 5 节；没有硬件也要能跑 `--selftest`。
5. **提交信息**：`<区域>: <做了什么>`，正文写「为什么」和「怎么验证的」。
   例：`sw: clear REC_DDS before software DAC write (H4)`。
6. **开 PR**：填 PR 模板里的检查项，贴自检输出（命令 + 尾几行）。
7. **Review**：至少一位维护者 approve；CI 必须全绿（`.github/workflows/ci.yml`）。

不要 `git commit --amend` 别人的提交，不要 `push --force` 到共享分支。

---

## 4. 代码约定速查（细节见 SPEC §5）

- **Python**：3.9+，UTF-8；**模块加载时不得 import Qt / 打开串口**（全部延迟
  到 `main()`）；每个脚本必须有 `--selftest`，无硬件、无界面、返回码 0/1。
- **C**：C99；**不用 malloc**，静态分配；单文件 ≤2000 行；命令用
  `struct {name, argc, help, fn}` 表驱动。
- **SystemVerilog**：SV-2012，`default_nettype none`，`always_ff`/`logic`/
  同步复位，与 11-22 风格一致。
- **PowerShell**：纯 ASCII；破坏性操作前先打印绝对路径。
- **寄存器**：`addr = base + idx*4`，**不得硬编码 base**，一律用宏；**不得改
  idx 编号**。
- **硬件红线**：`ADC_CTL`(idx38) 绝不写 `0x2`（H3）；`REC_CH`(idx39) 无读回
  （H5）；`REC_DDS`(idx51) 非 0 时硬件接管 DAC（H4）；`dac_byte_eff`(idx58)
  恒 `0xFF`（H6）；开机标志放 `0x1FFF0` 而非 `.bss`（H8）。

---

## 5. PR 检查项（对应 SPEC §6，逐条打勾）

在 PR 描述里复制这一段，跑完再勾：

- [ ] `board/rec_mmio.sv`：`iverilog -g2012 -o nul board/rec_mmio.sv` → 0 error
- [ ] `sw/ps/scope_v1.c`：`arm-none-eabi-gcc -fsyntax-only -I sw/ps ...` → 0 error / 0 warning
- [ ] `tools/scope_serial.py --selftest` → 退出码 0
- [ ] `tools/board_flash.py --dry` → 打印完整命令序列、退出码 0
- [ ] `diag/accept.py --selftest` → 22 项判据全部可执行、退出码 0
- [ ] `diag/chk_timing.py --selftest` → 用假报表跑通、退出码 0
- [ ] `fpga/build_min.tcl`：语法走查通过（无 Vivado 时）；有 Vivado 时能生成位流
- [ ] 所有新增源文件有 SPDX 头（或 `docs/` 文末 `License: CC BY 4.0`）
- [ ] 每个 commit 都有 `Signed-off-by`（`git log --format=%B` 自查）
- [ ] 若引入外部代码：`THIRD_PARTY.md` 已更新，`NOTICE` 已同步
- [ ] 未修改 `docs/_legacy_11-22/`
- [ ] 未提交构建产物（`*.bit` `*.dcp` `artifacts/` 等，`.gitignore` 已覆盖）

本地一次跑完（pwsh，工程根）：

```powershell
python tools/scope_serial.py --selftest
python diag/accept.py --selftest
python diag/chk_timing.py --selftest
python tools/board_flash.py --dry
iverilog -g2012 -o nul board/rec_mmio.sv
```

> 本机 `python` 是 Store 别名，要用
> `C:\Users\14000\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe`；
> iverilog 在 `D:\eda_tools\iverilog\bin\iverilog.exe`。`scripts/dev_env.ps1`
> 会把这些路径与实际版本打印出来。

---

## 6. 报告问题

- 带日志：`git -C . rev-parse HEAD`、`python scripts/... --version`、串口参数
  （COM 口、波特率）、以及 `VER` 命令输出的三件套 `fw/bit/xdc`。
- 涉及硬件行为（尤其是 H1–H8）请附上复现步骤和你测到的数值，不要只写
  「不工作」。
