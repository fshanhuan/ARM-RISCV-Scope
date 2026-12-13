# diag/ —— v1 门禁（验收框架）

SPDX-License-Identifier: MIT

四个工具 + 一份判据表：

| 文件 | 干什么 | 需要板子？ |
|---|---|---|
| `accept.py` | 9 套回归 + 22 项内联判据，每套之前自动跑 8 条状态复位 | 否（`--transport fake` 离线跑）/ 是（上板结论） |
| `reset_state.py` | 8 条状态复位（`STOP / PROD 0 / DDS OFF / DACW 0 / AWG OFF / LVL 2048 / TRG 0 / EDGE R`） | 否（`--dry`） |
| `chk_timing.py` | 解析 `reports/timing_*.rpt`：WNS / WHS / 失败端点数 / 最差 hold 路径；`[Synth 8-7186]` 红线 | 否 |
| `verify_rec_deepwin.py` | v1.15.0 的 `REC` / `DEEPWIN` / `STAT rec=` 判据（H.1 只录不发 / H.2 按窗回读 == 记录 / H.3 字段自洽）；`--selftest` 用合成字节流自证解析 | 否（`--selftest`）/ 是（判真 `.bin` 抓包） |
| `README.md` | 本文件 | — |

## 0. 判据从哪来（不许自己发明）

判据**不是**本目录设计的，是照抄幸存档案：

| 内容 | 出处 |
|---|---|
| 22 项内联判据的「验收项 / 实测」原文 | `D:\FPGA_项目档案_20261128\01_状态与决策\03_验收清单_P0-P5_重建.md` §内联检查（22 项） |
| 9 套回归的套件名与通过数（38/17/5/9/6/7/6/rc=0/4） | 同上 §门禁：9 套回归 |
| 8 条状态复位的命令与顺序 | `01_现状与不变量_重建.md` §1「★ 门禁自带状态复位」 |
| `cnt64l == cnt` 附加不变量 | 同文件 §2.10 |
| WHS < 0.015 必须处理、`[Synth 8-7186]` 必须为 0 | `02_构建台账_重建.md` §红线 |

原 `_diag/` 目录（40 多个脚本）随工程误删，只活下来汇总表；**套件的逐项判据原文没有幸存**。
所以本框架的诚实做法是：能复现的判据（内联表里有原文的）就真判，不能复现的记 `SKIP` 并写原因，
绝不拿"套件总数对上了"冒充 PASS。

## 1. 快速开始

```powershell
$py = 'C:\Users\14000\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'
cd D:\work\ees331_scope2

# ① 判定逻辑本身对不对（无板、无界面，退出码 0/1）
& $py diag\accept.py --selftest

# ② 全量跑一遍（离线：内置应答表）
& $py diag\accept.py --transport fake

# ③ 只看/验证复位（不发一个字节 / 自检逻辑）
& $py diag\reset_state.py --dry
& $py diag\reset_state.py --selftest

# ④ REC / DEEPWIN 判据：先自证解析，再判一份真抓包（要 .bin，文本帧在 .txt 里已被打碎）
& $py diag\verify_rec_deepwin.py --selftest
& $py diag\verify_rec_deepwin.py artifacts\logs\cap_XXXX.bin

# ④ 时序闸门（没有报表目录时退出码 2，不会假装通过）
& $py diag\chk_timing.py --selftest
& $py diag\chk_timing.py --hold-floor 0.015
```

上板时（有板 + 位流 + 固件）：

```powershell
& $py diag\accept.py --transport serial --port COM13      # 命令与帧都走串口
& $py diag\accept.py --transport jtag   --port COM13      # 命令走 JTAG 邮箱，回复走 UART1 TX
& $py diag\reset_state.py --transport serial --port COM13 --profile v1
```

`--transport` 缺省是 `fake`。**`fake` 的 PASS 不是上板结论**，脚本会在头部和结尾各打一行提醒
（SPEC §6 对 `accept.py` 的要求只是 `--selftest` 退出码 0）。

## 2. 输出怎么读

```
== t_batch1: 3 PASS / 35 SKIP / 0 FAIL ==
```

* `PASS`：判据真的被执行，且数据/回复满足判据原文。
* `FAIL`：判据被执行，**数据不满足**（坏 CRC、帧数不够、`fshw` 偏离、串口没回复……）。
* `SKIP`：**判据没有被判定**，后面必须跟一句原因。四类原因：
  1. **v1 没这个功能**（SPEC §3 明确第二轮再加的 `FFT`/`BODE`/`THD`/`CAL`/`WIFI`/`RVLOAD`/`FEATX`/`MEAS`/`DACW`/`DDS`）；
  2. **v1 里"有命令但没实现"**：`AWG` 在 `sw/ps/scope_v1.c:fn_awg` 里直接返回 `ERR_NOT_IMPL`
     （编码待 `docs/寄存器表_v1`），所以一切依赖"波形会动"的判据（#12/#13/#21）目前无法判定；
  3. **判据要的量在 v1 回复里没有字段**（`duty=`/`gap=`/`blk=`/`alm=`/`pst=`/`plseq`/`cnt64l` —— 都属于 11-22 固件）；
  4. **必须真实物理输入**（链路吞吐需要真实时序；GUI 测试需要 GUI；周期数需要 DAC 出波形）。

**SKIP ≠ PASS，也 ≠ FAIL。** 它说的是"这一项今天没判"，所以汇总表里套件判定有一条硬规则：

| 套件状态 | 判定 |
|---|---|
| 有任意 `FAIL` | `FAIL` |
| 无 `FAIL`，但有 `SKIP` 或一个都没执行 | `SKIP`（**不许**用部分覆盖冒充 PASS） |
| 全部执行且全 `PASS` | `PASS` |

这也是为什么现在 9 套全判 `SKIP`：档案的逐项判据原文丢了，v1 又只保留 14 条命令（其中 `AWG` 未实现），
覆盖不满就是覆盖不满。等 v1 把某项功能补齐（或档案逐项判据被恢复），把对应条目的
`impl` 从 `"skip"` 解开即可，判定规则会自动把它算进 PASS。

退出码：`0` = 无 FAIL；`1` = 有 FAIL；`2` = 传输/参数错误（setup 失败，不是判据失败）。

想亲眼确认"闸门真的会红"（不靠读代码相信）：

```powershell
& $py diag\accept.py --transport fake --fault crc   # 注入坏 CRC ⇒ #8/#10 FAIL，退出码 1
& $py diag\accept.py --transport fake --fault fshw  # 注入 fshw 偏离 ⇒ #3 FAIL，退出码 1
```

## 3. 怎么加一项判据

三步，别改判定规则。

**① 写判据函数**（放在 `# ---- 可实现项 ----` 区）。签名固定 `fn(transport, ctx)`：

```python
def c23_my_check(t, ctx):
    """#23 判据原文（照抄档案，别改写）。"""
    reply = t.send("STAT")
    kv = parse_kv(reply)
    if int(kv["rate"]) != 1:
        return False, "rate=%s 期望 1" % kv["rate"]     # False ⇒ FAIL，detail 会打印出来
    return True, "rate=1"                               # True  ⇒ PASS
```

* 返回值 `(bool, detail)`：`detail` 是给人看的实测摘要（对齐档案「实测」列的写法）。
* 需要"当前传输/版本下根本测不了"就 `raise SkipCheck("原因")`，会自动落成 `SKIP`。
* 传输层坏了（串口掉了、帧读不出）会抛 `TransportError`，落成 `FAIL` 且文案是"传输错误"。

**② 登记到 `INLINE`**（编号必须与档案一一对应，`--selftest` 会检查 1..22 连续无重复）：

```python
Criterion(23, "判据原文", "档案实测原文", "impl", fn=c23_my_check, needs_frames=True),
```

* `impl="skip"` 时 `reason` 必填（自检会查空原因）。
* `transports=("serial",)` 表示只在真实链路下跑；其它传输自动 SKIP 并复用 `reason`。
* `needs_frames=True`：`jtag` 传输不支持抓帧，会自动 SKIP。

**③ 挂到套件上**（同一判据可被多个套件复用）：

```python
Suite("t_batch1", 38, "== t_batch1: 38 PASS / 0 FAIL ==", (3, 8, 10, 23), "…")
```

**④ 给 `--selftest` 加一条坏数据断言**（不写这条，等于没验证判定逻辑）：

```python
(("crc",), 23, "坏 CRC"),        # 故障注入表里加一行
```

`--selftest` 会先用"好假设备"断言可实现项 PASS，再用 `FakeTransport(faults=...)`
注入坏帧/坏 STAT，断言它们**必须** FAIL。现有注入：`crc` / `fshw` / `pre_short` / `no_frames`。

## 4. 22 项内联判据的现状

`impl` 列是本框架对 **v1** 的判定，不是对 11-22 的判定。

| # | 判据（档案原文） | v1 下的状态 |
|---|---|---|
| 1 | 软核帧内特征与 ARM 一致（`FEATX mismatch=0`） | SKIP：v1 无 `FEATX`/软核特征块 |
| 2 | `PROD 2` 自动开 PL 块门控（`blk=1`） | SKIP：v1 无寄存器读回命令，影子不可观测 |
| 3 | `STAT` 报硬件采样率（`fs = fclk/312`） | **PASS 可判**（`fshw == fclk/312 ±1 count`） |
| 4 | `PROD 2` 下 `CALFS` 被拒绝 | SKIP：`CALFS` 不在 v1 |
| 5 | `STAT` 有 `duty=` / `gap=` | SKIP：v1 STAT 无这两个字段 |
| 6 | `WIFI GAP 60` 生效 | SKIP：`WIFI` 不在 v1 |
| 7 | 控制台吞吐 ≥6.5 KB/s | 仅真实链路（`serial`）；`fake` 下 SKIP |
| 8 | `PROD 1` 出帧 + CRC | **PASS 可判**（16 帧，CRC-16/CCITT-FALSE，核对 ns 字段） |
| 9 | `PROD 1` 占空比 ≥50% | SKIP：duty 口径同 #5 |
| 10 | `PRE 4` 返回 4 帧 | **PASS 可判**（帧数 + CRC + seq 不重复） |
| 11 | 每帧是完整三角波（`periods=256`） | SKIP：前提是 11-22 的默认锯齿 DAC（`DACW 0`），v1 无；周期算法在 `--selftest` 里自证 |
| 12 | 四帧内容不同（连续历史） | SKIP：`AWG` 未实现 ⇒ DAC 静态 ⇒ 四帧必然相同 |
| 13 | AWG 线性度 `F2000/F1000 ≈ 2.0` | SKIP：`AWG` 未实现（`ERR_NOT_IMPL`），给不出两档输出 |
| 14 | `BODE` 返回 8 个频点 | SKIP：`BODE` 不在 v1 |
| 15 | 幅频单调滚降 | SKIP：依赖 #14 |
| 16 | 越界触发报警（`alm=1 almn=133`） | SKIP：v1 无 ALM 字段 |
| 17 | 报警可关闭（`alm=0`） | SKIP：同 #16 |
| 18 | 安全态计数存在（粘滞 `pst=0`） | SKIP：v1 无 `pst` |
| 19 | 软核 magic 可见（`rv=53434f50`） | SKIP：v1 `VER` 只报 fw/bit/xdc |
| 20 | 软核在发布帧（`plseq` 增长） | SKIP：v1 无 plseq |
| 21 | `PROD 2` 帧里有真实数据（非 0 平线） | SKIP：`AWG` 未实现 ⇒ 帧是平线；帧数/CRC 由 #8/#10 覆盖 |
| 22 | `RVLOAD` 写 IROM 后新程序在跑 | SKIP：`RVLOAD` 不在 v1 |

另有一条**附加不变量**（不属于那 22 项，单独一组 `invariants` 打出来，更不容易被误读）：

| # | 判据 | 状态 |
|---|---|---|
| 101 | `cnt64l == cnt` | SKIP：v1 的 `STAT` 只报 `cnt=`，没有 64 位视图 |

`fake` 下合计：**3 PASS / 19 SKIP / 0 FAIL**（22 项）。上板后 #7 会从 SKIP 变成实判。

## 5. 9 套回归的现状

| 套件 | 档案 | 本框架 | 为什么 |
|---|---|---|---|
| `t_batch1` | 38 PASS | 3 PASS / 35 SKIP | 逐项判据原文丢失，只能复用 #3/#8/#10 |
| `t_batch2` | 17 PASS | 0 PASS / 17 SKIP | 判据原文缺失，且历史判据依赖 `PROD 2` 真实数据 / MEAS / WIFI |
| `t_fft` | 5 PASS | 5 SKIP | `FFT` 不在 v1 |
| `t_m3` | 9 PASS | 9 SKIP | 9 项围绕 `DACW`/`SINE`/形状/分频，v1 的 `AWG` 未实现 |
| `t_bode` | 6 PASS | 6 SKIP | `BODE` 不在 v1 |
| `t_meas` | 7 PASS | 7 SKIP | `MEAS` 不在 v1 |
| `t_cal` | 6 PASS | 6 SKIP | `CAL`/`AUTOCAL` 不在 v1 |
| `t6_gui` | rc=0 | 1 SKIP | GUI 不在 v1 交付范围 |
| `t09_thd_offline` | 4 PASS | 4 SKIP | `THD` 不在 v1 |

每套之前都会跑复位，并打一行 `== t_xxx:reset: PASS  # RESET ok (…) ==`。
档案里的最高水位是 9 套全 PASS + 22 项全 PASS；本框架**没有**回到那个数字，
差距全部写成 SKIP 原因，不写成假 PASS。

## 6. 复位：两个 profile

档案原样的 8 条命令必须在 `legacy` profile 下一条不删（复现历史门禁用）：

```
STOP / PROD 0 / DDS OFF / DACW 0 / AWG OFF / LVL 2048 / TRG 0 / EDGE R
```

v1 只保留 SPEC §3 的 14 条命令，`DDS`/`DACW` 都不在了、`AWG` 虽然占了个命令位但
`fn_awg` 直接返回 `ERR_NOT_IMPL`，所以 `--profile v1`（`accept.py` 默认）做等价替换：

| 档案写法 | v1 发送 | 说明 |
|---|---|---|
| `DDS OFF` | （跳过） | v1 无 `DDS`；`DAC` 写入由固件先清 idx51（H4） |
| `DACW 0` | `DAC 0` | v1 无波形参数命令；软件 DAC 归零 |
| `AWG OFF` | （跳过） | v1 的 `AWG` 未实现（`ERR_NOT_IMPL`），没有波形发生器可关 |

于是 v1 profile 是 **6 条执行 + 2 条显式跳过**，汇总行会如实写出来：
`# RESET ok (8 commands: 6 executed / 2 skipped)`。

回应判定：`# OK …` 与 `# ACK …` 都算确认，`# ERR …` 判失败。
（依据：幸存日志 `_diag/logs/t_batch1_reset.log` 里 `DDS OFF` 回的是 `# ACK DDS OFF`，
当时只认 `# OK` 所以被记成 FAIL；重建清单里 8 条复位是 PASS，说明后来接受了 `# ACK`。）

## 7. 时序闸门

```powershell
& $py diag\chk_timing.py --dir reports --hold-floor 0.015            # 门禁口径
& $py diag\chk_timing.py reports\timing_m3.rpt --hold-floor 0.015    # 单份
& $py diag\chk_timing.py --dir reports --synth-log reports\synth.log # 顺带查 8-7186
```

每份报表打印一行 `WNS / WHS / setup 失败端点 / hold 失败端点 / PASS|FAIL`，
下一行是最差 hold 路径（slack + Source → Destination），再列出每条违反。

红线（`02_构建台账`）：

* `WHS < --hold-floor` ⇒ 非 0。**默认 0.010，跑门禁必须显式给 0.015**（台账原文就这么写的）。
* `WNS < --wns-floor`（默认 0.0）、`TNS/THS 失败端点 > 0` ⇒ 同样非 0。
* `--synth-log` 里 `[Synth 8-7186]`（表没被推断成 RAM）计数必须为 0。
* 解析不出 WNS/WHS、目录里没有报表 ⇒ **非 0（2）**，绝不静默通过。

`check_timing` 的"未约束内部端点/无时钟必须为 0"不在这份文本报表里，要另跑 Vivado 的
`check_timing` 命令；本工具不假装能查。

## 8. 已知限制（诚实清单）

1. **`--transport jtag` 未实测**：本机有 `D:\vivado\2025.2\Vivado\bin\xsdb.bat`，但没板子。
   信箱三符号地址（`g_jtag_line`/`g_jtag_len`/`g_jtag_req`）在 11-22 里是每次从
   `sw/build/ps/*.map` 现读的，v1 的 map 还没有 ⇒ 必须用环境变量
   `SCOPE_MAILBOX_LINE/LEN/REQ` 显式给；缺了会**清晰报错**而不是瞎写。
   jtag 下不抓二进制帧（帧走 UART1 TX），相关判据自动 SKIP。
2. **`--transport serial` 未上板验证**：只验证了"没板子时给出清晰错误"（`COM99` → 退出码 2）。
3. **上板必须先 `FMT 1`**：v1 固件的输出档默认 `FMT 0` = CSV 档；判据函数里已经在
   `PROD`/`PRE` 前发了 `FMT 1`（二进制档，SPEC §4），手工验证时别忘了这一步。
4. **t_batch1/t_batch2 的 35/17 项永久缺失**，除非原 `_diag/t_batch*.py` 被恢复；不要把它们
   当"待办"往下拖，要按新功能重新设计判据并更新本 README。
5. **`AWG` 落地后要一起改三处**：#12（四帧内容不同）、#13（F2000/F1000≈2.0）、#21（非 0 平线），
   以及 `reset_state.py` 里 `AWG OFF` 的 v1 映射。`count_periods()` 已经是"从原始数据自己算"
   的口径（不信仪表读数，见 §5 那条经验），届时直接用。
6. **`fake` 传输不证明硬件**：它证明的是"帧格式、CRC、判定规则、复位流程、报告格式"没问题
   （`--selftest` 还会注入坏帧证明判据真的会红）。上板结论必须由 `--transport serial` 给出。

## 8. 离线重放 `--transport replay`（2026-11-29 新增）

板子不在手边时，用已经抓下来的会话日志把判据重跑一遍：

```
<python> diag\accept.py --transport replay --replay-file artifacts\logs\firstlight_XXXX.txt
```

- 日志来源：`probe.py --log`、`post_power.py --phase all`（两者都是台架临时脚本，未入仓；格式相同：banner + 若干 `[命令]` 小节）。
- **日志里没记录的命令会判 SKIP**（`ReplayTransport.send` 抛 `SkipCheck`），不会误判成 FAIL。
- CSV 帧（`CAP <seq> <n> v0,...`）会被重新编码成二进制帧喂给 `read_frames`，所以帧类判据也能跑。
- **诚实性**：`replay` 的 PASS 只证明"这份日志通过了这套判据"，不等于板子现在通过；输出里的 `传输` 行会写明 `replay（离线重放 xxx）`。
- 自检用的一份"理想首光"样例在 `artifacts/logs/firstlight_fixture.txt`（由 `D:\work\probe\make_fixture.py` 生成；该脚本是台架临时脚本，未入仓，仓库里不复现这个文件），
  跑出来是 **3 PASS / 114 SKIP / 0 FAIL**（触发/波形/软核类因 v1 无对应功能而 SKIP）。