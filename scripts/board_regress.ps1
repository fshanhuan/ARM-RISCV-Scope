<#
.SYNOPSIS
    board_regress.ps1 —— 一条命令刷板 + 跑固定判据，给"这颗位流/这份固件到底行不行"一份可复核的结论。

.DESCRIPTION
    为什么需要它（2026-12-02 的教训）：这一天在真板上抓到的四个 bug，**帧长/CRC/回包格式全都正常，
    只有数值是错的** ——
      · rv_zip 的 tap_busy 门控：软核算完了，帧一个没有（回 503）
      · 位流有 W7 但 zip 镜像没载：每帧白等 222 ms（128 点 = 57 s，"看着像死机"）
      · PL 扫频器的 vpp 用 16 位左对齐字相减：a= 27578 而不是 ~1720（量纲差 16 倍）
      · PS 抢读：每桶差一个点，而长度/CRC 自洽
    这四类都不会让"回包对不上"这种低级断言变红，只能靠**逐桶相等**、**量纲落在 12 位码值域**、
    **rvz=skip 且 res_done=0** 这类判据。这个脚本就是把它们固化成每次发版都跑一遍的东西。

    它按段做这几件事（每件都是"刷一次板 + 固定命令 + 断言"，任一 FAIL 记一次失败，最后统一汇总）：
      A. 整环包络：PRE 127 -> FMT 4（128 帧）-> FMT 6 -> 用 tools/verify_deep_env.py 逐桶比对
      B. PL 自主扫频：BODE 256 auto -> 轮询 -> 取表 -> 用 tools/verify_bode.py 校验形状/量纲/范围
      C. ETS 回归：AWG hz=fshw/4（inc=2^30）+ FMT 5 -> 必须 p=4 / period_bins=1024（AWG 流水线的守护判据）
      D. 深存储真触发：CAP t -> 接缝上必须真跨阈值 + force 反面对照（tools/verify_deep_trig.py）
      E. 跨模式一致性：同一份抓包里 BODE 256（ARM）与 256 auto（PL）的 a= 对得上（verify_bode 的 C6）
      F. 整环真触发（**opt-in**，-Only F）：PRE 127 => CAP t => FMT 6，约 2.5 min 纯 UART
      G. 常驻分派器（**默认就跑**，3 条）：上电即跑分派器 => 三轮 FMT 4/6
         + 末尾一条 FMT 3（RVZ 走 task 1，判 STAT rvz=ok 与 tools/verify_rvz.py 独立解码）；
         **plseq 必须单调涨**
      H. REC / DEEPWIN / STAT rec=（**默认就跑**，3 条，v1.15.0 新增）：非阻塞 REC 只录不发
         -> REC 阻塞版 done=1 -> PRE 2 + FMT 4 CAP 完整回读做参照 -> DEEPWIN 1024 1024 /
         0 16 按窗回读 -> STAT，用 diag/verify_rec_deepwin.py 判 H.1/H.2/H.3
      I. 预览包络走软核（**默认就跑**，6 条，v1.16.0 新增）：NS∈[128,1024] 走软核、NS<128
         回落 ARM。NS 1024/512/233 + FMT 2 + ENV 1 的预览帧（525 B / 128 对）必须合法且
         STAT envrv=rv -> NS 64 + ENV 1 回 envrv=arm -> ENV 0 后 envrv=none ->
         NS 1024 的 CAP×3 + PRE 2 多帧稳态全部 rv、无坏帧，用 diag/verify_env_rv.py
         判 I.1–I.6

.PARAMETER Bit / Elf / Ps7
    位流 / 固件 / ps7_init 的路径（仓库相对）。三者**必须同源**，缺一个就报错退出（历史教训）。
    缺省是**当前发行态**（v1.16.0 = `core_v23`）。
    ★ H 段（REC/DEEPWIN）要求 **core_v21 及以后**的位流（`RTL_CAPS.bit2 = DEEP_FEED`）：
      老位流的非阻塞 `REC` 按契约回 `501 not_impl (nonblocking arm needs core_v21)`，
      那一条会如实判 H.1 FAIL —— 不是脚本判错，是这颗位流没有 DEEP_FEED。
    ★ I 段（预览包络走软核）要求 **core_v23 及以后**的位流（`RTL_CAPS.bit5 = ENV_TASK`
      = 0x20，整字 `0x0000_173F`；常驻分派器的 task 4 支持 `k = step = NS/128` ∈ 1..8）
      + **固件 1.16.0（NS∈[128,1024] 走软核那版）**（STAT 末尾有 `envrv=`）：
      NS 1024/512/233 应 `rv`、NS 64（<128）应 `arm`。老位流（core_v22 及以前，k≠0 被
      dispatcher 回 err）或首版固件（只 NS=1024 走软核）：NS 512/233 会回落 `arm`，
      I.2/I.3 如实判 FAIL；无 bit5/老固件则整段回落（或 STAT 没有 `envrv=`），
      I.1/I.2/I.3/I.6 判 FAIL —— 不是脚本判错。NS 64（I.4）在任何版本下都该是 `arm`。

.PARAMETER Only
    A / B / C / D / E / F / G / H / I 里只跑一个（调试时用）；**只有 F 是 opt-in**，
    A-G 里除 B/C/E（冻结区）之外的部分与 H、I 都参与默认跑法（默认 30 条：
    21 + H 段 3 条 + I 段 6 条）。

    ★ **发版前必须跑一次 `-Only F`**（v1.4.2 起写进流程）：F 段是唯一验"整环 131072 点
    真触发"的判据，约 2.5 min 纯 UART，代价小到没理由漏。v1.4.1 就漏跑过一次
    （见 `docs/上板记录_v1.md` §25.6），所以把它写在这里，而不是靠记性。

.PARAMETER KeepGoing
    某一步失败后继续跑后面的（默认失败即停）。

.PARAMETER SkipFrozen
    **v1.6.0 起的产品门槛**：跳过 B / C / E 三段 —— 三者都依赖 DAC
    （B 与 E 要 PL 扫频器驱动 DAC，C 要 AWG 自产信号给 ETS 做自证）。
    跳过**不是删除**：`-Only B` / `-Only C` / `-Only E` 仍可整跑，代码、RTL、判据全留在"冻结区"
    （见 `docs/冻结_DAC_v1.6.0.md`）。
    产品门槛因此 = A5 + D5 + G3 + H3 + I6 = **22 条**（段 F 仍单独 `-Only F` 跑 3 条；
    不带 -SkipFrozen 的完整跑法 30 条）。
    ★ v1.9.0（T2）：RVZ 的 G.5–G.7 已从全部跑法里**删除**（产品固件里 `FMT 3` 回 501），不再是冻结而是不存在。
    ★ v1.15.0：H 段（REC/DEEPWIN）**不依赖 DAC 扫频链**，所以跟着产品门槛一起跑；
      `-Only H` 单独跑一次刷板 + 约 35 s 抓包。
    ★ v1.16.0：I 段（预览包络走软核）只读 `STAT envrv=` + 解析 ENV 帧，**不依赖 DAC**，
      也跟着产品门槛一起跑；`-Only I` 单独跑一次刷板 + 约 25 s 抓包（≈35 s 含刷板）。
      它要求 core_v23 + 固件 1.16.0（NS∈[128,1024] 走软核那版，见 `.PARAMETER Bit`）；
      缺省 ELF 是产品构建即可。

.EXAMPLE
    powershell -NoProfile -File scripts\board_regress.ps1
    powershell -NoProfile -File scripts\board_regress.ps1 -Only C
    powershell -NoProfile -File scripts\board_regress.ps1 -Only D
    powershell -NoProfile -File scripts\board_regress.ps1 -Only H
    powershell -NoProfile -File scripts\board_regress.ps1 -Only I
    powershell -NoProfile -File scripts\board_regress.ps1 -SkipFrozen
#>
[CmdletBinding()]
param(
    [string] $Bit = 'artifacts\core_v23\min_proj\min_proj.runs\impl_1\soc_min_wrapper.bit',
    [string] $Elf = 'sw\build\v1\scope_v1.elf',
    [string] $Ps7 = 'artifacts\core_v23\min_proj\min_proj.gen\sources_1\bd\soc_min\ip\soc_min_processing_system7_0_0\ps7_init.tcl',
    [ValidateSet('', 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I')][string] $Only = '',
    [string] $BitTag = 'core_v23',
    [switch] $KeepGoing,
    [switch] $SkipFrozen
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Set-Location $root

$py = $env:DSH_PYTHON
if (-not $py -or -not (Test-Path $py)) {
    $py = 'C:\Users\14000\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'
}
if (-not (Test-Path $py)) {
    Write-Host "board_regress: ERROR 找不到 python（设 `$env:DSH_PYTHON，或检查 $py）" -ForegroundColor Red
    exit 2
}

$script:fails = New-Object System.Collections.ArrayList
$script:pass = 0

function Say  { param([string]$Text, [string]$Color = 'Gray') Write-Host $Text -ForegroundColor $Color }
function Pass { param([string]$Name, [string]$Note = '')
    $script:pass++
    Say ("  [PASS] {0}{1}" -f $Name, $(if ($Note) { "  ($Note)" } else { '' })) 'Green'
}
function Fail { param([string]$Name, [string]$Why)
    [void]$script:fails.Add(("{0}: {1}" -f $Name, $Why))
    Say ("  [FAIL] {0}  -- {1}" -f $Name, $Why) 'Red'
}
function Need-File { param([string]$Path, [string]$Label)
    if (-not (Test-Path $Path)) {
        Say ("board_regress: ERROR 缺 {0}: {1}" -f $Label, $Path) 'Red'
        Say "  三件套（--bit/--elf/--ps7）必须同源，缺一个就是烧错东西。" 'Yellow'
        exit 2
    }
}

Need-File $Bit '位流'; Need-File $Elf 'ELF'; Need-File $Ps7 'ps7_init.tcl'

# ---- 刷板 + 抓包 ------------------------------------------------------------------
# capture.py 每次都会重新烧板；它把文本与原始字节都写进 artifacts/logs/cap_<stamp>.{txt,bin}。
# 我们按"运行前后 mtime 变化"取这一次的产物，绝不去猜文件名。
function Invoke-Capture {
    param([string]$Tag, [int]$CapSec, [string]$Cmds)
    $before = @{}
    Get-ChildItem 'artifacts\logs\cap_*.txt' -ErrorAction SilentlyContinue | ForEach-Object { $before[$_.Name] = $true }
    Say ("  [capture] {0}  (cap={1}s)" -f $Tag, $CapSec) 'DarkGray'
    & $py 'tools\capture.py' --bit $Bit --elf $Elf --ps7 $Ps7 --cap $CapSec --cmds $Cmds 2>&1 | Out-Null
    if ($LASTEXITCODE -ne 0) { throw ("capture.py 退出码 {0}" -f $LASTEXITCODE) }
    $new = Get-ChildItem 'artifacts\logs\cap_*.txt' | Where-Object { -not $before.ContainsKey($_.Name) } |
           Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $new) { throw 'capture.py 跑完但没产出新的 cap_*.txt' }
    $bin = [System.IO.Path]::ChangeExtension($new.FullName, '.bin')
    return [pscustomobject]@{ Txt = $new.FullName; Bin = $bin; Stamp = $new.BaseName }
}

# 抓包里既文本又二进制：按 latin-1 读整份，再用正则捞 `# ...` 行。
# ★ 不能用 `(?m)^#`：`# DEEP` / `# DEEP_ENV` / `# ETS` 这些收尾行是**紧贴二进制帧尾**的
#   （payload 最后一个字节不是换行），所以它们不在行首。改成任意位置的 `#` 标记。
# （不能用 Get-Content：二进制帧里没有换行，会把一整段粘成一行。）
function Get-CapText { param([string]$Path)
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    [System.Text.Encoding]::GetEncoding(28591).GetString($bytes)   # 28591 = latin-1
}
function Get-ReplyLine { param([string]$Text, [string]$Pattern)
    $m = [regex]::Matches($Text, '#' + '\s?' + $Pattern + '[^\r\n]*')
    if ($m.Count -eq 0) { return $null }
    return $m[$m.Count - 1].Value
}

Say ''
$stop = $false
Say '== board_regress: 刷板 + 固定判据 ==' 'Cyan'
Say ("   bit = {0}" -f $Bit)
Say ("   elf = {0}" -f $Elf)
Say ("   ps7 = {0}" -f $Ps7)
Say ''

# ==================================================================================
# A. 整环包络：PRE 127 -> FMT 4 -> FMT 6 -> 逐桶比对
# ==================================================================================
if (($Only -eq '' -or $Only -eq 'A') -and -not $stop) {
    Say '[A] 整环 min/max 包络（PRE 127 => n=131072, G=128）' 'Cyan'
    try {
        $c = Invoke-Capture -Tag 'deep-full-ring' -CapSec 170 `
            -Cmds 'VER,STAT,PRE 127,FMT 4,CAP,FMT 6,CAP'
        $text = Get-CapText $c.Txt

        $ver = Get-ReplyLine $text 'VER\s'
        if ($ver -and $ver -match ('bit=' + [regex]::Escape($BitTag))) { Pass ("A.1 VER 位流标签 = {0}" -f $BitTag) } else { Fail 'A.1 VER 位流标签' ("实际: " + $ver) }

        # ★ v1.10.0：软核镜像已固化在 IROM，不再由 PS 灌（RVLOAD 从产品固件撤掉）。
        #   改成“上电就在跑分派器”：未发任何加载命令时 featver 就是 0x46540003。
        $st = Get-ReplyLine $text 'STAT\s'
        if ($st -and $st -match 'featver=0x46540003' -and $st -match 'denv=dispatch') {
            Pass 'A.2 上电即跑分派器（featver=0x46540003，未 RVLOAD）'
        } else { Fail 'A.2 上电即跑分派器' ("实际: " + $st) }
        $deep = Get-ReplyLine $text 'DEEP n='
        if ($deep -and $deep -match 'n=131072' -and $deep -match 'frames=128') {
            Pass 'A.3 记录区 = 131072 点 / 128 帧'
        } else { Fail 'A.3 DEEP 收尾行' ("实际: " + $deep) }

        $envl = Get-ReplyLine $text 'DEEP_ENV\s'
        if ($envl -and $envl -match 'buckets=1024' -and $envl -match 'n=131072' -and $envl -match 'groups=128') {
            Pass 'A.4 DEEP_ENV 桶数/分组正确'
        } else { Fail 'A.4 DEEP_ENV 收尾行' ("实际: " + $envl) }

        # ★ 最关键的一条：软核扫出来的 1024 个桶，必须与 FMT 4 吐出的 131072 点重算结果逐桶相等。
        $vio = & $py 'tools\verify_deep_env.py' $c.Bin --expect-n 131072 2>&1
        if ($LASTEXITCODE -eq 0 -and ($vio -join "`n") -match '1024/1024') {
            Pass 'A.5 逐桶比对 1024/1024' 'verify_deep_env'
        } else {
            Fail 'A.5 逐桶比对' (($vio | Select-Object -Last 3) -join ' | ')
        }
    } catch {
        Fail 'A 整环包络' $_.Exception.Message
        if (-not $KeepGoing) { $stop = $true }
    }
}

# ==================================================================================
# 冻结区（v1.6.0）：B / C / E 都依赖 DAC，已移出产品门槛（`-SkipFrozen` 跳过）。
#   保留不删的理由与解冻成本见 docs/冻结_DAC_v1.6.0.md。
# ==================================================================================
$frozenSkip = ($SkipFrozen -and $Only -eq '')
if ($frozenSkip) {
    Say ''
    Say '[FREEZE] 跳过 B（PL 扫频）/ C（ETS+AWG）/ E（跨模式 BODE）—— 三者都要 DAC。' 'DarkGray'
    Say '[FREEZE] 要整跑冻结区：-Only B / -Only C / -Only E（代码与判据都还在，不算产品门槛）' 'DarkGray'
}

# ==================================================================================
# B. PL 自主扫频：BODE 256 auto -> 轮询 -> 取表 -> 校验
# ==================================================================================
if (($Only -eq '' -or $Only -eq 'B') -and -not $stop -and -not $frozenSkip) {
    Say ''
    Say '[B] PL 自主扫频（BODE 256 auto，arm 立即返回 => done => 取表）' 'Cyan'
    try {
        $c = Invoke-Capture -Tag 'bode-auto-arm' -CapSec 10 `
            -Cmds 'VER,AWG 29107 200 128 tri,BODE 256 auto,STAT'
        $text = Get-CapText $c.Txt

        $arm = Get-ReplyLine $text 'OK BODE auto'
        if ($arm -and $arm -match 'n=256' -and $arm -match 'armed=1') {
            Pass 'B.1 arm 立即返回（armed=1）'
        } else { Fail 'B.1 BODE auto arm' ("实际: " + $arm) }

        $mb = Get-ReplyLine $text 'MB line='
        if (-not $mb) { throw '抓包里没有 `# MB line=...`，无法用 JTAG 邮箱轮询' }
        if ($mb -notmatch 'line=(0x[0-9a-fA-F]+)\s+len=(0x[0-9a-fA-F]+)\s+req=(0x[0-9a-fA-F]+)') {
            throw ("MB 行格式不认识: " + $mb)
        }
        $mbLine = $Matches[1]; $mbLen = $Matches[2]; $mbReq = $Matches[3]

        # 扫频 256 点 ≈ 2.6 s（settle 1 ms + 1024 点 ≈ 8.8 ms）；给 6 s 再问。
        Start-Sleep -Seconds 6
        $st = & $py 'tools\jtag_shell.py' --cmd 'STAT' --mb-line $mbLine --mb-len $mbLen --mb-req $mbReq 2>&1
        $stLine = ($st | Where-Object { $_ -match '# STAT ' } | Select-Object -Last 1)
        if ($stLine -and $stLine -match 'bauto=(\d+)/(\d+)/(\d+)') {
            $stBits = [int]$Matches[1]; $ndone = [int]$Matches[2]; $nb = [int]$Matches[3]
            if (($stBits -band 1) -eq 0 -and ($stBits -band 2) -ne 0 -and $nb -eq 256) {
                Pass 'B.2 扫频完成（done 置位，busy 清零）' ("bauto=$stBits/$ndone/$nb")
            } else {
                Fail 'B.2 扫频完成' ("bauto=$stBits/$ndone/$nb（期望 bit1 置、bit0 清、n=256）")
            }
            if ($ndone -eq 255) { Pass 'B.3 ndone 8 位饱和到 255（n=256 不回绕）' }
            elseif ($ndone -le 255) { Fail 'B.3 ndone 饱和' ("ndone=$ndone（n=256 时应为 255）") }
        } else {
            Fail 'B.2 STAT bauto 字段' ("实际: " + $stLine)
        }

        # ★ T6（v1.12.0）：B.4 的取表走 `jtag_shell.py`（每次自己起一个 xsdb），
        #   xsdb/hw_server 启动偶发闪断会让 python 打 traceback；旧代码没有 2>&1，
        #   在 $ErrorActionPreference='Stop' 下会把它当异常抛出、整节 FAIL。
        #   这里：① stderr 并进输出；② 判"取到 `# BODE done=1`"；③ 失败重读最多 3 次。
        #   判据（verify_bode.py）与计数（B 段 4 条）都不变。
        $tbl = $null; $tblPath = $null; $tblTries = 3; $tblUsed = 0
        for ($i = 1; $i -le $tblTries; $i++) {
            $tblUsed = $i
            $tbl = & $py 'tools\jtag_shell.py' --cmd 'BODE auto' `
                --mb-line $mbLine --mb-len $mbLen --mb-req $mbReq 2>&1
            $tblPath = Join-Path $env:TEMP ('board_regress_bode_' + $c.Stamp + '_try' + $i + '.txt')
            ($tbl | Out-File -FilePath $tblPath -Encoding utf8)
            if (($tbl -join "`n") -match '# BODE done=1') { break }
            if ($i -lt $tblTries) {
                Say ("  [retry] B.4 取表没拿到完整表（第 {0} 次）=> 重读一次" -f $i) 'Yellow'
            }
        }
        $vtxt = & $py 'tools\verify_bode.py' $tblPath --verbose 2>&1
        if ($LASTEXITCODE -eq 0) {
            Pass 'B.4 取表三行自洽（点数/单调/量纲/12 位域）' ("verify_bode · 第 {0} 次" -f $tblUsed)
        } else {
            Fail 'B.4 取表校验' (($vtxt | Select-Object -Last 4) -join ' | ')
        }
        Say ("  [info] 表原文: {0}" -f $tblPath) 'DarkGray'
    } catch {
        Fail 'B PL 自主扫频' $_.Exception.Message
        if (-not $KeepGoing) { $stop = $true }
    }
}

# ==================================================================================
# C. ETS 回归（AWG 两级流水的守护判据）
# ==================================================================================
# ★ 为什么不再写死 `AWG 29107`：29107×4 = 116,428，只有**实测 fshw 正好是 116,428**
#   时它才撞上 inc = 0x40000000（那才 p=4、ETS 网格才对齐）。fshw 每次上电在
#   116,42x..116,43x 之间漂 —— 2026-12-01 的旧抓包里 `step` 出现过 4194052 / 4194340 /
#   4194160 三个值（都对应 p=1、ETS 形状散成两半），2026-12-07 实测 fshw=116,432 ⇒
#   `AWG 29107` 得到 step=4194160、p=1、period_bins=512，C.1 就这么红的。
#   **这不是回归**：同一条命令在历史的 12 次抓包里过了 6 次、红了 6 次。
#   现在先问一次 STAT 拿 fshw，再按 hz = fshw/4 发 AWG ⇒ inc 必然正好是 2^30。
#   换掉的只是"魔数"，判据（p=4 / period_bins=1024 / awg=1 / vpp 落域）一个字没松。
if (($Only -eq '' -or $Only -eq 'C') -and -not $stop -and -not $frozenSkip) {
    Say ''
    Say '[C] ETS 回归（AWG hz=fs_conv/4 => inc=2^30 => p=4 / period_bins=1024）' 'Cyan'
    try {
        $c0 = Invoke-Capture -Tag 'ets-probe' -CapSec 8 -Cmds 'STAT'
        $t0 = Get-CapText $c0.Txt
        $stat0 = Get-ReplyLine $t0 'STAT\s'
        # ★ 用 [regex]::Match 而不是 -match：`$Matches` 是**全局**的，连续两次 -match
        #   会被后一次覆盖（第一次上板就踩了：fclk 拿到了 period 的值 312，
        #   于是 hz=0、一条正弦都没有、C.1/C.2/C.3 一起红）。
        $mf = [regex]::Match([string]$stat0, 'fclk=(\d+)')
        $mp = [regex]::Match([string]$stat0, 'period=(\d+)')
        if (-not ($mf.Success -and $mp.Success)) {
            throw ('STAT 里没有 fclk=/period=，无法算 AWG 频点: ' + $stat0)
        }
        $fclk = [int]$mf.Groups[1].Value
        $period = [int]$mp.Groups[1].Value
        # ★ 必须逐位照抄固件 `awg_fs_conv()`（fclk/period，**整数除法**）再除 4：
        #   粗调网格的判据是 `hz == fs_conv/(2·div)` 的整数商，而 `mode=coarse` 是
        #   "inc 正好 2^30 / p=4" 的**唯一**入口（细调路径的 inc 是任意整数，
        #   v2 很小 ⇒ p=1 ⇒ ETS 的 256 步网格对不齐）。拿 STAT 的 `fshw=`（实测
        #   采样率）去算会差 1 Hz，于是走成细调 —— 这一条第一版就是这么踩的。
        $fsconv = [int][math]::Floor($fclk / $period)
        $hz = [int][math]::Floor($fsconv / 4)
        Say ("  [info] fclk={0} period={1} => fs_conv={2} => AWG hz={3}（div=2，inc 应为 0x40000000）" `
             -f $fclk, $period, $fsconv, $hz) 'DarkGray'

        # ★★ 为什么还要重试：`fclk` 是**每次上电/每次 STAT 实测**出来的数，两次抓包
        #   之间会漂 1 Hz；而 fs_conv 一变，"hz == fs_conv/4 的整数商"就可能差 1，
        #   于是 AWG 落到**细调**分支（旧抓包里 step=4194052/4194340 全是这一支）。
        #   AWG 的回包自带 `mode=coarse|fine` ⇒ 拿它当循环条件，最多再试 2 次，
        #   每次都**用本次抓包里的 STAT**重算 hz（同一份抓包里 fclk 是自洽的）。
        $text = $null; $ets = $null; $awgLine = $null
        for ($try = 1; $try -le 3; $try++) {
            $c = Invoke-Capture -Tag ("ets-regress-try{0}" -f $try) -CapSec 45 `
                -Cmds ("STAT,AWG {0} 200 128 tri,FMT 5,CAP,MEAS" -f $hz)
            $text = Get-CapText $c.Txt
            $ets = Get-ReplyLine $text 'ETS\s'
            $awgLine = Get-ReplyLine $text 'AWG\s'
            # 对齐那三条对上了就收工；否则用**本次抓包**的 STAT 重算 hz 再试
            if ($ets -and ($ets -match 'p=4') -and ($ets -match 'step=4194304') `
                -and ($ets -match 'delta=4194304')) { break }
            if ($try -ge 3) { break }
            $st2 = Get-ReplyLine $text 'STAT\s'
            $m2f = [regex]::Match([string]$st2, 'fclk=(\d+)')
            $m2p = [regex]::Match([string]$st2, 'period=(\d+)')
            if (-not ($m2f.Success -and $m2p.Success)) { break }
            $fs2 = [int][math]::Floor([int]$m2f.Groups[1].Value / [int]$m2p.Groups[1].Value)
            $hz = [int][math]::Floor($fs2 / 4)
            Say ("  [retry] 这一轮没对上（p/step/delta）=> fs_conv={0} 重算 hz={1} 再试" -f $fs2, $hz) 'Yellow'
        }

        # ★★ C.1 判**确定性的那部分**：`p=4` + `step=4194304` + `delta=4194304`。
        #   这三条才是"AWG 两级流水没把相位搞错"的直接证据（step 由 inc/256 决定、
        #   delta = step − 1024·inc，两者相等才说明 256 个相位步是均匀铺开的）。
        #   `period_bins`（一屏几个周期）**不是**确定性的：2026-12-07 实测到
        #   `AWG 29107` 与 `AWG 29108` 回包**逐字段相同**（f=29108 div=2
        #   inc=0x40000000 mode=coarse），一次给 1024/zero=2、一次给 512/zero=4，
        #   rms 都是 25–26；历史 12 份抓包里也是 6 次 1024、6 次 512。
        #   ★ v1.4.2（K.1）**定案**：这不是"算法双稳"——同一会话两条 `FMT 5 CAP` 的
        #     1024 个 bin **逐点不同**（max|Δ|=1729、1021/1024 个 bin），而固件公式
        #     （纯整数纯函数）离线复算 5/5 条记录**逐位全等**；根因是这套视图的
        #     **过零裕量只有 1 LSB**，而 `period_bins = 2048/zc` 是整档跳变。
        #     见 `docs/分析_period_bins_双稳.md`（工具 `tools/analyze_ets_period.py`）。
        #   所以 period_bins 进**判据带**（512/1024 二者之一）并原样回显，
        #   不再拿它当 FAIL 条件 —— 但也不假装它一定是 1024。
        #   ★ v1.4.3：**不再靠"带"来兜**。固件现在自己判"视图与命令的相位斜坡一致吗"
        #     （`pb_exp = 2^32/step`；差 > 5% ⇒ `period_bins=0 pb_bad=1`）。
        #     所以这一节可以**真判**了：
        #       ① `pb_exp=1024`（命令值本身对：step=2^22、4 样点/周期）；
        #       ② `period_bins ∈ {1024, 0}`（要么数对一个整周期，要么**明确**说不可信）；
        #       ③ `period_bins=0` ⇔ `pb_bad=1`（0 的原因必须是"重建坏了"，不是"没信号"——
        #          没信号那条路上 `zero<2`，而这里 `zero` 恒为 2/4/6）。
        #     以前这一节只判 p/step/delta、period_bins 进"带"并回显 —— 那是在**绕过**
        #     一个未知；现在是拿固件新增的自洽性闸门判它。
        $etsOk = $ets -and ($ets -match 'p=4') -and ($ets -match 'step=4194304') `
                 -and ($ets -match 'delta=4194304')
        $mPbExp = [regex]::Match($ets, 'pb_exp=(\d+)')
        $mPbBad = [regex]::Match($ets, 'pb_bad=(\d+)')
        $mPb    = [regex]::Match($ets, 'period_bins=(\d+)')
        $mZero  = [regex]::Match($ets, 'zero=(\d+)')
        if ($etsOk -and $mPbExp.Success -and $mPb.Success -and $mPbBad.Success) {
            $pbExp = [int]$mPbExp.Groups[1].Value
            $pbBad = [int]$mPbBad.Groups[1].Value
            $pbVal = [int]$mPb.Groups[1].Value
            $zeroN = if ($mZero.Success) { [int]$mZero.Groups[1].Value } else { -1 }
            $pbInBand = ($pbVal -eq 1024) -or ($pbVal -eq 0)
            $pbWhyOk  = ($pbVal -eq 0) -eq ($pbBad -eq 1)
            if (($pbExp -eq 1024) -and $pbInBand -and $pbWhyOk -and ($zeroN -ge 2)) {
                Pass 'C.1 AWG 两级流水：p=4 / step=delta=0x400000 / 自洽性闸门' `
                     ("period_bins=$pbVal pb_exp=$pbExp pb_bad=$pbBad zero=$zeroN")
            } else {
                Fail 'C.1 AWG 两级流水（自洽性闸门）' `
                     ("period_bins=$pbVal pb_exp=$pbExp pb_bad=$pbBad zero=$zeroN  实际: $ets")
            }
        } else {
            Fail 'C.1 AWG 两级流水（p=4 / step / delta / pb_exp）' ("实际: " + $ets + "  (hz=$hz)")
        }

        if ($ets -and $ets -match 'awg=1') { Pass 'C.2 ETS 用的是 AWG 自产信号（awg=1）' }
        else { Fail 'C.2 ETS awg 标志' ("实际: " + $ets) }

        $meas = Get-ReplyLine $text 'MEAS\s'
        if ($meas -and $meas -match 'vpp=(\d+)') {
            $vpp = [int]$Matches[1]
            if ($vpp -gt 500 -and $vpp -lt 4096) {
                Pass 'C.3 MEAS vpp 落在 12 位码值域' ("vpp=$vpp")
            } else {
                Fail 'C.3 MEAS vpp 量纲' ("vpp=$vpp（期望 500..4095）")
            }
        } else { Fail 'C.3 MEAS 回包' ("实际: " + $meas) }
    } catch {
        Fail 'C ETS 回归' $_.Exception.Message
        if (-not $KeepGoing) { $stop = $true }
    }
}

# ==================================================================================
# D. 深存储**真触发**（CAP t）：接缝上必须真的跨阈值（v1.3.2 / A1）
# ==================================================================================
# 为什么这一条值得单独刷两次板：v1.3.1 及以前深存储的"触发"是**软件 force**
# （arm 之后立刻冻结），而 `CAP t` 之后两条路的回包**长得一模一样**（同样 3 帧、
# 同样收尾行、CRC 全对）。唯一的差别是"记录的 pre/post 接缝上有没有真的跨阈值"，
# 所以这里既做正向判据（mode=t 必须跨），也做**反面对照**（mode=f 必须不跨）——
# 反面对照才是"不是 force 换层皮"的证据。
#
# 波形选 1 Hz 方波（`AWG 1 200 128 sq`）：记录只有 3072 点 ≈ 26 ms，比半个周期
# 500 ms 短得多 ⇒ 一段记录里最多只有一个沿。
#   · 触发模式：那个沿必然落在接缝上；
#   · force 模式：接缝落在方波平台的随机相位上，只有 ~2.6% 的概率正好压在沿上
#     （真撞上了 D.5 会 FAIL 并提示"重跑一次"——这是概率，不是 bug）。
# ★ `PRE` 必须在 `TRG 1` **之前**：`PRE n` 在 trig_en=1 时是"等 n 次触发再取帧"，
#   放在后面会一直等触发，抓包直接超时。
if (($Only -eq '' -or $Only -eq 'D') -and -not $stop) {
    Say ''
    Say '[D] 深存储真触发（CAP t：接缝上跨阈值 + force 反面对照）' 'Cyan'
    try {
        # ---- D.1..D.3 触发模式 ----
        # ★ T6（v1.12.0）：D.3 是**相位敏感**判据 —— 同一固件、不同 `trig` 落点会让
        #   "接缝两侧各稳 64 点"翻转（历史实测：F.2 在 trig=64093 FAIL、28843/54124/57641 PASS）。
        #   这里**不放松判据**（仍要 verify_deep_trig 返回 0），而是允许"重采最多 3 次"：
        #   每次 `CAP t` 的触发落点由硬件自然不同，只要有一次干净就算 PASS；三次都不干净
        #   才 FAIL，并报出最后一次的 `trig`。计数不变（D 段仍是 5 条）。
        $c = $null; $vt = $null; $d3ok = $false; $d3tries = 3; $d3used = 0
        for ($i = 1; $i -le $d3tries; $i++) {
            $d3used = $i
            $tag = if ($i -eq 1) { 'deep-trig' } else { 'deep-trig-retry' + $i }
            $c = Invoke-Capture -Tag $tag -CapSec 40 `
                -Cmds 'VER,AWG 1 200 128 sq,LVL 2048,PRE 2,FMT 4,TRG 1 R,CAP t,STAT'
            $vt = & $py 'tools\verify_deep_trig.py' $c.Bin --pre 2048 --mode t --stable 64 2>&1
            if ($LASTEXITCODE -eq 0) { $d3ok = $true; break }
            if ($i -lt $d3tries) {
                Say ("  [retry] D.3 接缝不稳（第 {0} 次）=> 重采一次（判据不变，只换触发落点）" -f $i) 'Yellow'
            }
        }
        $text = Get-CapText $c.Txt
        $deep = Get-ReplyLine $text 'DEEP n='
        $trigTxt = ''
        if ($deep -and ($deep -match 'trig=(\d+)')) { $trigTxt = 'trig=' + $Matches[1] }

        $ver = Get-ReplyLine $text 'VER\s'
        if ($ver -and $ver -match ('bit=' + [regex]::Escape($BitTag))) {
            Pass ("D.1 位流标签 = {0}（CAP t 需要 RTL_CAPS.bit0）" -f $BitTag)
        } else { Fail 'D.1 VER 位流标签' ("实际: " + $ver) }

        if ($deep -and $deep -match 'n=3072' -and $deep -match 'frames=3' -and $deep -match 'mode=t') {
            Pass 'D.2 收尾行 n=3072 / frames=3 / mode=t' $deep.Trim()
        } else { Fail 'D.2 DEEP 收尾行' ("实际: " + $deep) }

        if ($d3ok) {
            Pass 'D.3 接缝上是真跨越（阈值两侧各稳 64 点）' `
                ("verify_deep_trig · 第 {0} 次 · {1}" -f $d3used, $trigTxt)
        } else {
            Fail ("D.3 真触发判据（重采 {0} 次仍不稳）" -f $d3tries) `
                ((($vt | Where-Object { $_ -match '^(T[0-9]|==)' }) -join ' | ') + ' | 最后 ' + $trigTxt)
        }
    } catch {
        Fail 'D.1-3 触发式 CAP t' $_.Exception.Message
        if (-not $KeepGoing) { $stop = $true }
    }
    if (-not $stop) {
        try {
            # ---- D.4..D.5 反面对照：同样的波形、同样的阈值，但走 force ----
            # ★ T6（v1.12.0）：D.5 与 D.3 是同一个概率的两面 —— force 模式的接缝落在
            #   方波平台的随机相位上，约 2.6% 的概率正好压在沿上（历史注释就写过
            #   "真撞上会 FAIL，重跑一次"）。判据不放松，只允许重采最多 3 次；
            #   D.4 的收尾行要求不变。计数不变（D 段仍是 5 条）。
            $c2 = $null; $vf = $null; $d5ok = $false; $d5tries = 3; $d5used = 0
            for ($i = 1; $i -le $d5tries; $i++) {
                $d5used = $i
                $tag = if ($i -eq 1) { 'deep-force' } else { 'deep-force-retry' + $i }
                $c2 = Invoke-Capture -Tag $tag -CapSec 40 `
                    -Cmds 'AWG 1 200 128 sq,LVL 2048,PRE 2,FMT 4,CAP,STAT'
                $vf = & $py 'tools\verify_deep_trig.py' $c2.Bin --pre 2048 --mode f 2>&1
                if ($LASTEXITCODE -eq 0) { $d5ok = $true; break }
                if ($i -lt $d5tries) {
                    Say ("  [retry] D.5 force 接缝偶然压在沿上（第 {0} 次）=> 重采一次（判据不变）" -f $i) 'Yellow'
                }
            }
            $text2 = Get-CapText $c2.Txt

            $deep2 = Get-ReplyLine $text2 'DEEP n='
            if ($deep2 -and $deep2 -match 'mode=f') {
                Pass 'D.4 force 模式照样回一份完整记录（mode=f）' $deep2.Trim()
            } else { Fail 'D.4 force DEEP 收尾行' ("实际: " + $deep2) }

            if ($d5ok) {
                Pass 'D.5 反面对照：force 的接缝不是跨越（证明 D.3 不是自证）' `
                    ("verify_deep_trig · 第 {0} 次" -f $d5used)
            } else {
                Fail ("D.5 force 反面对照（重采 {0} 次仍压到沿）" -f $d5tries) `
                    (($vf | Where-Object { $_ -match '^(T[0-9]|==)' }) -join ' | ')
            }
        } catch {
            Fail 'D.4-5 force 反面对照' $_.Exception.Message
        }
    }
}

# ==================================================================================
# E. 跨模式数值一致性：同一份抓包里 `BODE 256`（ARM）与 `BODE 256 auto`（PL）
#    两条**完全不同的实现**量同一个物理信号；离线判据 = tools/verify_bode.py 的 C6
# ==================================================================================
# 为什么值得单独一条：到今天为止门禁只看"回得齐不齐"（长度/单调/量纲/范围），
# 从来没有一条判据问"两条实现量出来的增益对得上吗"。v1.3.1 让 `BODE auto` 也按
# BODE 口径写 idx22，两条路径第一次可比 ⇒ 现在可以互相对拍。
# ★ 必须要求 C6 是 **[PASS]**，不能只看退出码：C6 的 SKIP 不改变退出码
#   （没有可比数据 = 这条门禁没判），而"频点表整体错档"会走 SKIP 而不是 FAIL。
if (($Only -eq '' -or $Only -eq 'E') -and -not $stop -and -not $frozenSkip) {
    Say ''
    Say '[E] 跨模式数值一致性（BODE 256 ARM vs BODE 256 auto）' 'Cyan'
    try {
        # ARM 扫 256 点 ≈9.4 s，随后 auto 只写描述字 + arm 就返回；两次回包落在同一个 cap。
        $c = Invoke-Capture -Tag 'bode-cross' -CapSec 40 `
            -Cmds 'VER,BODE 256,BODE 256 auto,STAT'
        $text = Get-CapText $c.Txt

        $arm = Get-ReplyLine $text 'OK BODE auto'
        if (-not ($arm -and $arm -match 'n=256' -and $arm -match 'armed=1')) {
            throw ('BODE 256 auto 没武装: ' + $arm)
        }

        # 用 JTAG 邮箱把 auto 的三行取回来，**追加进同一个 cap 文件** ——
        # C6 要的就是"一份文件里两种模式都在"。
        $mb = Get-ReplyLine $text 'MB line='
        if (-not $mb) { throw '抓包里没有 `# MB line=...`，无法用 JTAG 邮箱取 auto 表' }
        if ($mb -notmatch 'line=(0x[0-9a-fA-F]+)\s+len=(0x[0-9a-fA-F]+)\s+req=(0x[0-9a-fA-F]+)') {
            throw ("MB 行格式不认识: " + $mb)
        }
        $mbLine = $Matches[1]; $mbLen = $Matches[2]; $mbReq = $Matches[3]
        Start-Sleep -Seconds 2
        $tbl = & $py 'tools\jtag_shell.py' --cmd 'BODE auto' --mb-line $mbLine --mb-len $mbLen --mb-req $mbReq 2>&1
        $autoLines = @($tbl | Where-Object { $_ -match '# BODE ' })
        if ($autoLines.Count -ne 3) {
            Say ("  [warn] auto 取表只拿到 {0} 行（期望 3 行），C6 会 SKIP" -f $autoLines.Count) 'Yellow'
        }
        $autoLines | Add-Content -Path $c.Txt -Encoding UTF8

        $vtxt = & $py 'tools\verify_bode.py' $c.Txt --verbose 2>&1
        $c6 = @($vtxt | Where-Object { $_ -match '\]\s+C6' }) | Select-Object -Last 1
        if ($LASTEXITCODE -eq 0 -and $c6 -match '\[PASS\]') {
            Pass 'E.1 跨模式 a= 一致（BODE 256 vs 256 auto）' `
                 (($c6 -replace '^\s*\[PASS\]\s*C6\s*', '') -replace ' —— .*$', '')
        } else {
            Fail 'E.1 跨模式 a= 一致' ($c6 + ' | ' + (($vtxt | Select-Object -Last 3) -join ' | '))
        }
        Say ("  [info] 合并抓包: {0}（ARM 来自 UART，auto 来自 JTAG，同一份文件）" -f $c.Txt) 'DarkGray'
    } catch {
        Fail 'E 跨模式一致性' $_.Exception.Message
        if (-not $KeepGoing) { $stop = $true }
    }
}

# ==================================================================================
# F. 整环真触发（opt-in，只有 -Only F 才跑；约 2.5 min 纯 UART 时间）
# ==================================================================================
# 为什么单独一节而不是并进 D：`PRE 127` 自己要先吐 128 帧（≈23 s），`CAP t` 再回读
# 128 帧（≈23 s），一次 50 s 上下。默认跑它会让"改完跑一遍"从 10 min 变成 13 min，
# 而它验的东西（n=131072 时触发点仍落在 pre 上、`FMT 6` 吃这份触发式记录）风险很低：
# 段 D 已经在 n=3072 上钉了同一套判据，段 A 已经在 n=131072 上钉了 force 路径。
# 所以做成 **`-Only F` 显式跑**，并在文档里写明它的存在。
if ($Only -eq 'F') {
    Say ''
    Say '[F] 整环真触发（PRE 127 => n=131072 + FMT 6 交叉验证）' 'Cyan'
    try {
        # ★ T6（v1.12.0）：F.2 与 D.3 同源，都是**相位敏感**判据（历史实测 F.2 在
        #   trig=64093 FAIL、28843/54124/57641 PASS）。判据不放松，只允许"重采最多 3 次"；
        #   每次 CAP t 的触发落点由硬件自然不同。三次都不干净才 FAIL 并报最后 trig。
        #   计数不变（F 段仍是 3 条）。
        $c = $null; $vt = $null; $f2ok = $false; $f2tries = 3; $f2used = 0
        for ($i = 1; $i -le $f2tries; $i++) {
            $f2used = $i
            $tag = if ($i -eq 1) { 'deep-trig-full' } else { 'deep-trig-full-retry' + $i }
            $c = Invoke-Capture -Tag $tag -CapSec 150 `
                -Cmds 'AWG 1 200 128 sq,LVL 2048,PRE 127,FMT 4,TRG 1 R,CAP t,FMT 6,CAP,STAT'
            $vt = & $py 'tools\verify_deep_trig.py' $c.Bin --pre 130048 --mode t --stable 64 2>&1
            if ($LASTEXITCODE -eq 0) { $f2ok = $true; break }
            if ($i -lt $f2tries) {
                Say ("  [retry] F.2 整环接缝不稳（第 {0} 次）=> 重采一次（判据不变，只换触发落点）" -f $i) 'Yellow'
            }
        }
        $text = Get-CapText $c.Txt
        $deep = Get-ReplyLine $text 'DEEP n='
        $trigTxt = ''
        if ($deep -and ($deep -match 'trig=(\d+)')) { $trigTxt = 'trig=' + $Matches[1] }

        if ($deep -and $deep -match 'n=131072' -and $deep -match 'frames=128' -and $deep -match 'mode=t') {
            Pass 'F.1 整环触发记录 n=131072 / 128 帧 / mode=t' $deep.Trim()
        } else { Fail 'F.1 整环触发收尾行' ("实际: " + $deep) }

        if ($f2ok) {
            Pass 'F.2 整环接缝上是真跨越（pre=130048 ±2）' `
                ("verify_deep_trig · 第 {0} 次 · {1}" -f $f2used, $trigTxt)
        } else {
            Fail ("F.2 整环触发判据（重采 {0} 次仍不稳）" -f $f2tries) `
                ((($vt | Where-Object { $_ -match '^(T[0-9]|==)' }) -join ' | ') + ' | 最后 ' + $trigTxt)
        }

        $vio = & $py 'tools\verify_deep_env.py' $c.Bin --expect-n 131072 2>&1
        if ($LASTEXITCODE -eq 0 -and ($vio -join "`n") -match '1024/1024') {
            Pass 'F.3 FMT 6 吃的就是这份触发式记录（逐桶 1024/1024）' 'verify_deep_env'
        } else {
            Fail 'F.3 FMT 6 交叉验证' (($vio | Select-Object -Last 3) -join ' | ')
        }
    } catch {
        Fail 'F 整环真触发' $_.Exception.Message
    }
}

# ==================================================================================
# G. B1：常驻分派器 —— **装一次，之后换功能不停核、不复位**
# ==================================================================================
# 这一节验的是 v1.4.0 的主线："功能切换不再复位软核"。判据只有一条是**硬证据**：
# `STAT plseq` 必须**连续增长**。plseq 是软核自己每圈轮询写一次的计数器
# （`rv_bridge` 每收一次写就 +1），**软核一复位它就归零** —— 所以三个来回之后
# 它还在单调涨，就证明这中间没有一次 `HOLD`/重启。
# ★ v1.10.0：不再需要 `RVLOAD dispatch`（镜像固化在 IROM）；每一轮都是 `FMT 4 CAP` + `FMT 6 CAP`，
#   走的是"写一个 idx79 任务字 + 等 ACK"，**没有 rv_hold_enter/exit**。
if (($Only -eq '' -or $Only -eq 'G') -and -not $stop) {
    Say ''
    Say '[G] 常驻分派器（上电即跑 => 三轮 FMT 4/6，plseq 必须单调涨）' 'Cyan'
    try {
        $c = Invoke-Capture -Tag 'rv-dispatch' -CapSec 70 `
            -Cmds ('PRE 2,STAT,' +
                   'FMT 4,CAP,FMT 6,CAP,STAT,FMT 4,CAP,FMT 6,CAP,STAT,FMT 4,CAP,FMT 6,CAP,STAT,' +
                   'STAT')
        $text = Get-CapText $c.Txt


        # 三次 STAT 的 plseq
        $pl = @()
        foreach ($m in [regex]::Matches($text, 'plseq=(\d+)')) { $pl += [int]$m.Groups[1].Value }
        if ($pl.Count -ge 2) {
            $mono = $true
            for ($i = 1; $i -lt $pl.Count; $i++) { if ($pl[$i] -le $pl[$i - 1]) { $mono = $false } }
            if ($mono) {
                Pass 'G.1 plseq 连续增长（软核没被复位）' (($pl -join ' -> '))
            } else {
                Fail 'G.1 plseq 单调' ("实际: " + ($pl -join ' -> ') + "（回落 = 复位过）")
            }
        } else { Fail 'G.1 plseq' ("STAT 里的 plseq 少于 2 个: " + ($pl -join ',')) }

        $envl = @([regex]::Matches($text, '#\s?DEEP_ENV[^\r\n]*'))
        if ($envl.Count -eq 3 -and (($envl | Where-Object { $_.Value -match 'buckets=1024' -and $_.Value -match 'n=3072' }).Count -eq 3)) {
            Pass 'G.2 三轮 FMT 6 都跑出了 1024 桶（邮箱每次都真的跑了任务）'
        } else {
            Fail 'G.2 三轮 DEEP_ENV' ("实际 $(($envl.Count)) 条: " + (($envl | ForEach-Object { $_.Value }) -join ' | '))
        }

        $vio = & $py 'tools\verify_deep_env.py' $c.Bin --expect-n 3072 --last 2>&1
        if ($LASTEXITCODE -eq 0 -and ($vio -join "`n") -match '1024/1024') {
            Pass 'G.3 三轮切换之后结果仍逐桶正确（1024/1024）' 'verify_deep_env'
        } else {
            Fail 'G.3 切换后结果' (($vio | Select-Object -Last 3) -join ' | ')
        }

    } catch {
        Fail 'G 常驻分派器' $_.Exception.Message
        if (-not $KeepGoing) { $stop = $true }
    }
}

# ==================================================================================
# H. REC / DEEPWIN / STAT rec=（v1.15.0 新增，**默认参与**，3 条）
# ==================================================================================
# 为什么这一版必须加一节：深存储从"`CAP` 一条命令"拆成"`REC` 武装/冻结 + `DEEPWIN`
# 按窗回读"之后，多出三处**回包长度/CRC 全都正常、只有行为错**的失败面（本仓最怕
# 的静默错帧）：
#   ① 非阻塞 `REC` 回了 `armed=1` 却顺手发了帧 —— GUI 记录页会收到一堆没人要的帧；
#   ② `DEEPWIN start=<s>` 的窗口没落在 s 说的偏移上（start 没生效 / 帧对齐错位）——
#      回读波形整体平移，点数与 CRC 依然全对；
#   ③ `REC` 阻塞版的 `n/frames` 与 `STAT rec=` 说的不是同一条记录。
# 判据本体在 `diag/verify_rec_deepwin.py`（H.1 只录不发 / H.2 按窗回读 == CAP 回读的
# 同一区间 / H.3 字段自洽 + STAT 一致，另有 `--selftest` 合成字节流自证解析）。
# 这一节只负责：刷一次板 + 跑固定命令 + 把 **.bin**（不是 .txt：二进制帧只在 .bin 里）
# 交给它判，然后按 H.x PASS 前缀逐条记账。
#
# 为什么用 `REC 2 t w`（真触发）而不是 force：`REC` 的 t 路径与 `CAP t` 共用闸门/超时，
# 是 v1.15.0 新写的分支；1 Hz 方波 + `LVL 2048` 保证 1 s 内必来沿（与 D 段同一套信号）。
# ★ `TRG 0` 必须放在 `PRE 2` **之前**：`PRE n` 在 trig_en=1 时是"等 n 次触发再取帧"，
#   不放掉会白等两个 1 Hz 周期；后面 `FMT 4` 的 `CAP`（force）不看闸门。
# ★ 记录时序：`REC 2 t w` 冻结的是"REC 那条记录"；紧接着 `PRE 2` + `FMT 4` + `CAP`
#   会**再录一份**并完整回读（3 帧 = 3072 点），`DEEPWIN` 读的就是这**最后一份**冻结
#   记录 —— 所以 H.2 的"同一条记录"参照是 CAP 回读的那 3 帧，不是 REC 那份。
# ★ 非阻塞 `REC 2` 放在**最后一条**（force，不碰闸门）有两个理由：
#   ① 它后面没有别的命令要 arm ⇒ 不测"武装中再武装"这条 RTL 没验证过的路径；
#   ② H.1 的窗口 = "该命令回显 → 下一条命令回显"，放在末条时窗口就是"回显 → [SCRIPT END]",
#      判"只录不发"最干净。锁定 done=1 的那条记录由前面的阻塞版负责，互不干扰。
# 命令顺序：REC 阻塞 t w(H.3) -> TRG 0 -> PRE 2/FMT 4/CAP(H.2 参照) -> DEEPWIN 1024 1024
#           (H.2a) -> DEEPWIN 0 16(H.2b) -> STAT(H.3) -> REC 2 非阻塞(H.1)
if (($Only -eq '' -or $Only -eq 'H') -and -not $stop) {
    Say ''
    Say '[H] REC / DEEPWIN / STAT rec=（只录不发 + 按窗回读 == 记录 + 字段自洽）' 'Cyan'
    try {
        $c = Invoke-Capture -Tag 'rec-deepwin' -CapSec 35 `
            -Cmds ('AWG 1 200 128 sq,LVL 2048,TRG 1 R,STAT,REC 2 t w,TRG 0,' +
                   'PRE 2,FMT 4,CAP,DEEPWIN 1024 1024,DEEPWIN 0 16,STAT,REC 2')
        $text = Get-CapText $c.Txt

        # ★ 报告让 verifier 另写一份 UTF-8 文件、再用 `Get-Content -Encoding UTF8` 读：
        #   PS 5.1 抓 native stdout 时按**控制台代码页**解码，中文 FAIL 文案在
        #   cp936/65001 混用的环境里会变乱码（判据前缀虽是 ASCII、不受影响，但人看的
        #   原因不能花）。抓包路径仍是 .bin（二进制帧只在 .bin 里）。
        $vRep = Join-Path $env:TEMP ('board_regress_h_' + $c.Stamp + '.txt')
        # ★ 不把 stderr 并进 stdout（`2>&1`）：PS 5.1 会把 native stderr 当
        #   NativeCommandError，配上 `$ErrorActionPreference='Stop'` 会抛假异常。
        #   真出错（traceback）时它照常打到控制台，报告文件缺席会在下一行 throw。
        & $py 'diag\verify_rec_deepwin.py' $c.Bin --report $vRep | Out-Null
        if (-not (Test-Path $vRep)) { throw ('verify_rec_deepwin 没写出报告: ' + $vRep) }
        $vlines = @(Get-Content $vRep -Encoding UTF8)
        $vtext = ($vlines -join "`n")

        # ★ 逐条按 `H.x PASS` 前缀记账（3 条），而不是只看退出码：这样一条红的时候
        #   另外两条的 PASS 不会被吞掉，汇总里的条数也与 A-G 同口径。
        $checks = [ordered]@{
            'H.1' = '非阻塞 REC 只录不发（armed=1/done=0，命令之间 0 帧）'
            'H.2' = 'DEEPWIN start=1024/len=1024 与 CAP 回读第 2 帧逐点相等（含 0/16 边界）'
            'H.3' = 'REC 阻塞版字段自洽 + STAT rec= 与回包一致'
        }
        foreach ($cid in $checks.Keys) {
            if ($vtext -match ('(?m)^' + [regex]::Escape($cid) + '\s+PASS')) {
                Pass ("{0} {1}" -f $cid, $checks[$cid])
            } else {
                $why = @($vlines | Where-Object { $_ -match ('^' + [regex]::Escape($cid) + '\s+FAIL') })
                if ($why.Count -eq 0) { $why = @($vlines | Select-Object -Last 4) }
                Fail ("{0} {1}" -f $cid, $checks[$cid]) (($why -join ' | ') -replace '\s+', ' ')
            }
        }
        # 老位流（core_v20 及以前）没有 DEEP_FEED：非阻塞 REC 按契约回 501，
        # H.1 会如实红 —— 这里把 501 原文回显出来，避免看的人以为是脚本判错。
        $rec501 = Get-ReplyLine $text 'ERR 501'
        if ($rec501) {
            Say ("  [info] 抓包里有 501: {0}（H 段要求 core_v21+ 的 DEEP_FEED 位流）" -f $rec501) 'Yellow'
        }
        Say ("  [info] 抓包: {0}" -f $c.Txt) 'DarkGray'
    } catch {
        Fail 'H REC/DEEPWIN' $_.Exception.Message
        if (-not $KeepGoing) { $stop = $true }
    }
}


# ==================================================================================
# I. 预览包络走软核（v1.16.0 新增，**默认参与**，6 条）
# ==================================================================================
# 为什么这一版必须加一节：v1.16.0 起 `ENV 1` 的预览包络由软核 **task 4** 算，ARM 每帧
# 用 `env_build()` 的参考值逐桶核对：相等 => 发软核结果、`STAT envrv=rv`；不一致 =>
# 发 ARM 参考、`envrv=bad`；不可用/超时/老位流 => 发 ARM 参考、`envrv=arm`；`ENV 0`
# 写后 => `none`。帧格式**一个字没变**（525 B / 128 对 MIN/MAX / flags.bit0 / ns 字段
# = 256 个 u16）—— 所以"帧长/CRC/对序全对，但包络其实是 ARM 算的（回落了）"这种静默
# 失败面只能靠 `STAT envrv=` 判。
# ★ v1.16.0 修订（P4b）：软核 task 4 从"只接 NS=1024"扩到 **NS∈[128,1024]**（任务字
#   `k = step = g_ns/128`，1..8；只算前 128*step 个 tap 样本，与 ARM `env_build` 逐桶
#   相等）；**NS<128 仍回落 ARM**（`env_build` 对 n<128 是"复制成 128 对"语义，软核不接）。
#   GUI 默认时基 NS=233（step=1）—— 首版只让 NS=1024 走软核时，真板 GUI 预览一律
#   envrv=arm，所以判据必须钉住 NS 512（step=4）与 NS 233（step=1）也拿到 rv。
#   判据本体在 `diag/verify_env_rv.py`：
#   I.1 NS 1024 + ENV 1：ENV 帧合法（525 B / 128 对 / crc_ok / 0<=mn<=mx<=4095）且
#       STAT envrv=rv（step=8）；
#   I.2 NS 512 + ENV 1：ENV 帧合法且 STAT envrv=rv（step=4，非 1024 的软核路径）；
#   I.3 NS 233 + ENV 1：ENV 帧合法且 STAT envrv=rv（step=1，GUI 默认时基）；
#   I.4 NS 64 + ENV 1：ENV 帧仍合法（n<128 复制成 128 对 / 525 B 不变）且 STAT
#       envrv=arm（NS<128 按契约回落 ARM）；
#   I.5 ENV 0 之后：STAT envrv=none（状态清回）；
#   I.6 多帧稳态：重新 ENV 1 后的 NS 1024 多帧块（CAP×3 + PRE 2 = 4 组 / 5 帧），
#       全部 ENV 合法、无坏帧，每组后 STAT 都 envrv=rv —— 证明 tap/ACK/去重稳态没问题。
# 为什么序列里先 `FMT 2`：ENV 1 时 FMT 2 按契约回落 FMT 1 的二进制包络（STAT fmt=1），
# 这里顺带钉住"回落之后仍是 ENV 帧、不是 PACK12 帧"；`TRG 0` 是为了 `PRE 2` 不白等触发。
# `STOP` 放开头：`STOP` 清 GCTL.RUN 后 CAP/PRE 靠 frame_grab 的自愈写回 RUN（v3.2），
# 同时清掉可能残留的 REC 武装，保证这一节起于干净状态。
# 抓包（.bin）交给 verifier 判，按 `I.x PASS` 前缀逐条记账（与 H 段同一写法：报告写
# UTF-8 文件、再 `Get-Content -Encoding UTF8` 读，绕开 PS 5.1 native stdout 的中文解码）。
# ★ 老位流（core_v22 及以前：dispatcher 对 k≠0 回 err）或首版固件（只 NS=1024 走软核）：
#   NS 512/233 会回落 `arm`，I.2/I.3 会如实 FAIL；无 bit5/老固件则整段回落（或 STAT 没有
#   `envrv=`），I.1/I.2/I.3/I.6 判 FAIL —— 不是脚本判错。I 段要求 core_v23 + 新固件。
if (($Only -eq '' -or $Only -eq 'I') -and -not $stop) {
    Say ''
    Say '[I] 预览包络走软核（NS 1024/512/233 => envrv=rv；NS 64 => arm；ENV 0 => none；多帧 rv 稳态）' 'Cyan'
    try {
        $c = Invoke-Capture -Tag 'env-rv' -CapSec 25 `
            -Cmds ('STOP,NS 1024,FMT 2,ENV 1,TRG 0,' +
                   'CAP,STAT,NS 512,CAP,STAT,NS 233,CAP,STAT,NS 64,CAP,STAT,' +
                   'ENV 0,STAT,NS 1024,ENV 1,' +
                   'CAP,STAT,CAP,STAT,CAP,STAT,PRE 2,STAT,' +
                   'ENV 0,NS 1024,ENV 0')
        $text = Get-CapText $c.Txt

        # ★ 与 H 段同一纪律：没有 `2>&1`（PS 5.1 会把 native stderr 当异常抛），
        #   报告文件缺席下一行就 throw；抓包路径是 .bin（二进制帧只在 .bin 里）。
        $vRep = Join-Path $env:TEMP ('board_regress_i_' + $c.Stamp + '.txt')
        & $py 'diag\verify_env_rv.py' $c.Bin --report $vRep | Out-Null
        if (-not (Test-Path $vRep)) { throw ('verify_env_rv 没写出报告: ' + $vRep) }
        $vlines = @(Get-Content $vRep -Encoding UTF8)
        $vtext = ($vlines -join "`n")

        # 逐条按 `I.x PASS` 前缀记账（6 条）：一条红的时候另外五条的 PASS 不会被吞掉。
        $checks = [ordered]@{
            'I.1' = 'NS 1024 + ENV 1：ENV 帧 525 B/128 对合法且 STAT envrv=rv（step=8）'
            'I.2' = 'NS 512 + ENV 1：ENV 帧合法且 STAT envrv=rv（step=4，非 1024 软核路径）'
            'I.3' = 'NS 233 + ENV 1：ENV 帧合法且 STAT envrv=rv（step=1，GUI 默认时基）'
            'I.4' = 'NS 64 + ENV 1：ENV 帧合法（复制 128 对）且 STAT envrv=arm（NS<128 回落 ARM）'
            'I.5' = 'ENV 0 之后 STAT envrv=none（状态清回）'
            'I.6' = '多帧稳态：NS 1024 的 CAP×3 + PRE 2（5 帧）全合法无坏帧、每组 STAT 都 envrv=rv'
        }
        foreach ($cid in $checks.Keys) {
            if ($vtext -match ('(?m)^' + [regex]::Escape($cid) + '\s+PASS')) {
                Pass ("{0} {1}" -f $cid, $checks[$cid])
            } else {
                $why = @($vlines | Where-Object { $_ -match ('^' + [regex]::Escape($cid) + '\s+FAIL') })
                if ($why.Count -eq 0) { $why = @($vlines | Select-Object -Last 5) }
                Fail ("{0} {1}" -f $cid, $checks[$cid]) (($why -join ' | ') -replace '\s+', ' ')
            }
        }

        # 诊断回显：把"契约边界"和"脚本判错"分开（与 H 段回显 501 同一个用意）。
        if ($text -notmatch 'envrv=') {
            Say '  [info] 抓包里没有任何 envrv=：固件 < 1.16.0（STAT 还没有这个字段）；I 段需要 fw 1.16.0 + core_v23。' 'Yellow'
        } elseif ($vtext -match 'I\.[1236] FAIL[^\r\n]*envrv=arm') {
            Say ('  [info] NS 1024/512/233 的 STAT 报了 envrv=arm：软核 task 4 没生效/只生效了一部分。' +
                 '确认位流是 core_v23（RTL_CAPS=0x0000_173F，bit5 ENV_TASK，dispatcher 支持 k=step 1..8）' +
                 '+ 固件 1.16.0（NS∈[128,1024] 走软核）；旧 core_v22 对 k≠0 回 err → NS 512/233 回落 ARM；' +
                 '开发/主机假板里 FEATX/RVZ 占用 tap 时也会回落 ARM。') 'Yellow'
        }
        Say ("  [info] 抓包: {0}" -f $c.Txt) 'DarkGray'
    } catch {
        Fail 'I 预览包络软核' $_.Exception.Message
        if (-not $KeepGoing) { $stop = $true }
    }
}

Say ''
Say '================================================================' 'Cyan'
if ($script:fails.Count -eq 0) {
    Say ("== board_regress: PASS ({0} checks) ==" -f $script:pass) 'Green'
    exit 0
}
Say ("== board_regress: FAIL ({0} pass / {1} fail) ==" -f $script:pass, $script:fails.Count) 'Red'
foreach ($f in $script:fails) { Say ("   * {0}" -f $f) 'Red' }
exit 1
