# SPDX-License-Identifier: MIT
# =============================================================================
# scripts/build_fw.ps1  --  build the ARM firmware that runs on the Zynq PS.
#
#   usage:  powershell -NoProfile -File scripts\build_fw.ps1
#           powershell -NoProfile -File scripts\build_fw.ps1 -Host
#           powershell -NoProfile -File scripts\build_fw.ps1 -FastBaud
#           powershell -NoProfile -File scripts\build_fw.ps1 -Twice
#           powershell -NoProfile -File scripts\build_fw.ps1 -FwVer 0.4.1 -BitTag core_w5ai -XdcVer v1
#
#   Version single source (-FwVer / -BitTag / -XdcVer):
#     the three strings are injected as
#         -DSCOPE_FW_VER="..."  -DSCOPE_BIT_TAG="..."  -DSCOPE_XDC_VER="..."
#     into BOTH the arm-none-eabi-gcc lines and the host cl line
#     (sw\ps\scope_v1.h declares them as #ifndef overrides since 2026-12-01).
#     Resolution order per value: the parameter, then FW_VER / BIT_TAG / XDC_VER
#     from the environment, then `git describe --tags --abbrev=0` (leading "v"
#     stripped; only for the firmware version), then the built-in default
#     1.0.0 / core_w5ai / v1.  sw\build_v1.sh resolves them the same way, so
#     both entry points stamp the same VER triple.
#
#   After a successful link it prints exactly one
#       [build_fw] ELF sha256=<hash>
#   line and APPENDS a record (timestamp, sha256, the three version strings and
#   the arm-gcc version) to artifacts\logs\fw_manifest.txt, so a flashed ELF can
#   always be traced back to the toolchain and the source revision that made it.
#
#   -Twice builds the same inputs a second time, compares the two ELF sha256
#   values and prints [build_fw] reproducible=yes|no.  It is a REPORT only: a
#   mismatch never fails the build (reproducibility is observed, not enforced).
#
#   -FastBaud adds -DSCOPE_UART_FAST_BAUD=2 (CD=6 / BAUDGEN=8) to the compiler
#   lines, so the console runs at 1,843,200 baud -- the only fast rate measured
#   on the board (sw\ps\scope_v1.h section 9d).  After flashing such an ELF the
#   PC side MUST match, otherwise every byte is garbage:
#       python tools\capture.py --fast ...        (or --baud 1843200)
#       python tools\scope_serial.py --baud 1843200 ...
#   Without -FastBaud nothing changes: the macro stays 0 (115200) and the command
#   lines are exactly the ones used before this switch existed.
#
# What it does
#   Compiles and links (exactly as the bring-up bench script did):
#       sw\ps\scope_v1.c  +  sw\ps\estim.c  +  sw\ps\start_ps_sd.S  +  sw\ps\link_ps_v1.ld
#       -> sw\build\v1\scope_v1.elf
#   estim.c is the W2 frequency-estimator module (MEAS/FFT tail fields, v2.6);
#   it is a separate translation unit with its own .bss/.rodata.
#   then prints arm-none-eabi-size output and a before/after table of
#   .text / .data / .bss / total so a size regression is visible at a glance.
#
#   -Host also builds the SCOPE_HOST_TEST binary with MSVC and runs it.  The
#   run must print the line:
#       == PASS (0 failure(s)) ==
#   vcvars64.bat is located with vswhere.exe; if that fails, the known
#   VS 2022 BuildTools path is used.  If cl.exe cannot be found, the host part
#   is skipped with a clear message and the firmware build still succeeds.
#
# Tools
#   ARM_GCC environment variable overrides the compiler path; arm-none-eabi-size
#   is taken from the same directory.
#
# Exit codes: 0 = build OK (and host self-test OK when -Host was asked for);
#             1 = compile/assemble/link or host self-test failed;
#             2 = the ARM toolchain itself is missing.
#
# Pure ASCII on purpose: Windows PowerShell 5.1 parses .ps1 files as ANSI, and a
# non-ASCII byte in here breaks parsing on a non-UTF-8 code page.
# =============================================================================
param(
    # The PowerShell automatic variable $Host is read-only, so the switch is
    # named HostTest and exposed as -Host through this alias.
    [Alias('Host')]
    [switch] $WithHostTest,

    # Fast console lane: puts -DSCOPE_UART_FAST_BAUD=2 on the ARM compiler lines
    # and on the host cl line (see the usage block above).
    [switch] $FastBaud,

    # Version triple -> -DSCOPE_FW_VER / -DSCOPE_BIT_TAG / -DSCOPE_XDC_VER.
    # An empty string means "resolve it" (env var, git tag, built-in default).
    [string] $FwVer = '',
    [string] $BitTag = '',
    [string] $XdcVer = '',

    # Build twice with identical inputs and compare the ELF sha256. Prints
    # reproducible=yes|no; never fails the build on a mismatch.
    [switch] $Twice,

    # ★ v1.9.0（T2）：产品固件只保留包络 —— 定义 SCOPE_NO_RVZ 后：
    #   `FMT 3`（RVZ）一律 501、`STAT` 不再报 rvz* 五个字段。命令表仍是 21 条
    #   （`RVLOAD` 保留：它是装载/调试通道，不属于 RVZ 功能）。
    #   测试构建（-Host）不要带这个开关：485 条判据必须原样保留。
    [switch] $NoRvz,

    # ★ v1.10.0：产品极简构建。同时定义 SCOPE_NO_RVZ 与 SCOPE_NO_RVLOAD：
    #   从 PS 灌程序的能力（`RVLOAD`）与 RVZ 表面一并从产品固件里去掉（软核镜像已固化进 IROM）。
    # ★ v1.12.0（T5）：还要把冻结区（AWG/BODE/DAC）与 W7 RVZ 路径也从产品固件里去掉，
    #   详见下面的 -NoAwg / -NoBode / -NoRvzip 三个开关。
    [switch] $ProdMin,

    # ★ v1.12.0（T5）：把**冻结区**整段移出产品固件（测试构建照旧保留全部代码/判据）。
    #   -NoAwg   -> SCOPE_NO_AWG   ：`AWG`/`DAC` 命令 404，DAC 影子/频率律/探测不编
    #   -NoBode  -> SCOPE_NO_BODE  ：`BODE` 命令 404，扫频/频点表/跨模式不编
    #   -NoRvzip -> SCOPE_RVZIP_EN=0：整条 W7 RVZ 路径不编（产品 `FMT 3` 早已 501）
    #   ★ -NoRvzip 是 v1.12.0 把 IROM 收到 2048 的**前提**：产品不再投 RV_TASK_RVZ，
    #     软核就不会写 IROM 的 RVZ staging（word 4096..4127，见交接坑 #11）。
    [switch] $NoAwg,
    [switch] $NoBode,
    [switch] $NoRvzip
)

$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root

$out = 'sw\build\v1'
$elf = Join-Path $out 'scope_v1.elf'

# --- version triple: parameter > env > git tag > built-in default -----------
# sw\build_v1.sh resolves the same three values with the same order, so the
# POSIX and the PowerShell entry point stamp an identical VER line.
function Get-GitTagVersion {
    # More than one candidate on purpose: this machine's PATH git can be a
    # broken install (STATUS_DLL_NOT_FOUND), and a build must not silently fall
    # back to the default just because the first `git` it found is unusable.
    $candidates = New-Object System.Collections.ArrayList
    $found = Get-Command 'git' -ErrorAction SilentlyContinue
    if ($found -and $found.Source) { [void]$candidates.Add($found.Source) }
    [void]$candidates.Add('D:\tools\MinGit\cmd\git.exe')
    foreach ($gitExe in $candidates) {
        if (-not $gitExe) { continue }
        if (-not (Test-Path -LiteralPath $gitExe -PathType Leaf)) { continue }
        $lines = @(& $gitExe 'describe' '--tags' '--abbrev=0' 2>&1)
        if ($LASTEXITCODE -ne 0) { continue }
        $tag = ''
        foreach ($line in $lines) {
            $text = ([string]$line).Trim()
            if ($text) { $tag = $text; break }
        }
        if (-not $tag) { continue }
        return ($tag -replace '^v', '')
    }
    return $null
}

if (-not $FwVer)  { $FwVer  = [string]$env:FW_VER }
if (-not $FwVer)  { $FwVer  = Get-GitTagVersion }
if (-not $FwVer)  { $FwVer  = '1.0.0' }
if (-not $BitTag) { $BitTag = [string]$env:BIT_TAG }
# ★ v1.16.0：缺省位流标签 = **当前源树状态**（`core_v23` —— ENV_TASK 那颗：
#   （软核 task 4 = 预览包络：NS 128..1024，k=step=NS/128，读 tap 前 128*step 点 → 128 对；ARM 每帧参考核对+回落）
#   `RTL_CAPS` 核心号 23（`0x0000_173F`），bit2 = DEEP_FEED / bit5 = ENV_TASK）。
#   以前缺省是 `core_w5ai`：不带 -BitTag 编出来的固件会印 `bit=core_w5ai`，
#   与板上那颗对不上 —— 而 `fw=/bit=` 这串正是"三件套同源"的自证（见 docs/位流与构建清单 §4）。
#   要编历史固件仍可显式 `-BitTag core_v18`（或设 `$env:BIT_TAG`）。
if (-not $BitTag) { $BitTag = 'core_v23' }
if (-not $XdcVer) { $XdcVer = [string]$env:XDC_VER }
if (-not $XdcVer) { $XdcVer = 'v1' }

# The \"...\" form is REQUIRED.  With plain "..." the Windows CRT strips the
# quotes and the macro becomes `#define SCOPE_FW_VER 0.4.0` (three tokens, a
# compile error in every use); only the backslash-escaped form reaches the C
# preprocessor as a string literal.  Verified against arm-none-eabi-gcc and
# cl.exe on 2026-12-01.
$verDefs = @(
    ('-DSCOPE_FW_VER=\"'  + $FwVer  + '\"'),
    ('-DSCOPE_BIT_TAG=\"' + $BitTag + '\"'),
    ('-DSCOPE_XDC_VER=\"' + $XdcVer + '\"')
)

# ★ v1.9.0（T2）：产品构建只保留包络 —— 加 -NoRvz 时定义 SCOPE_NO_RVZ。
#   只有设备侧编译带它；`-Host` 的测试构建**绝不能**带（485 条判据要原样保留）。
if ($ProdMin) { $NoRvz = $true }
if ($NoRvz) {
    if ($WithHostTest) {
        Write-Output '[build_fw] error: -NoRvz/-ProdMin 与 -Host 互斥（测试构建必须保留全部判据）'
        exit 2
    }
    $verDefs += '-DSCOPE_NO_RVZ'
    Write-Output '[build_fw] rvz: OFF (SCOPE_NO_RVZ — product build keeps envelope only; FMT 3 -> 501)'
}
if ($ProdMin) {
    $verDefs += '-DSCOPE_NO_RVLOAD'
    Write-Output '[build_fw] rvload: OFF (SCOPE_NO_RVLOAD — no PS-side image loading; dispatcher is baked in IROM)'
}

# ★ v1.12.0（T5）：冻结区与 W7 RVZ 路径也走编译开关。产品构建全开、测试构建全留。
# ★ v1.12.0：`-ProdMin` **不关 AWG/DAC** —— 上板产品门槛 D 段（深存储真触发）用
#   `AWG 1 200 128 sq` 当**确定沿**的激励源：产品固件没有 AWG，就没有可等的触发沿，
#   `CAP t` 会空抓到超时（v1.12.0 第一版实测：D.2/D.3 无 `# DEEP` 收尾行）。
#   DAC/AWG 留在产品固件里，符合 v1.6.0 冻结口径（命令仍在、可用、不作承诺）。
#   `-NoAwg` 开关仍保留（单测/将来换外部激励时用），只是 `-ProdMin` 不带它。
if ($ProdMin) { $NoBode = $true; $NoRvzip = $true }
# ★ v1.12.0：IROM 收到 2048 后，**所有设备构建**（凡非 -Host）都必须关掉 W7 RVZ 任务路径
#   —— 它在运行期会写 IROM 的 staging（word 4096..4127），2048 字时 sync_mem_dp 地址回卷
#   会把 dispatcher 代码 word 0..31 静默改写（交接坑 #11）。板上路径本来就不需要它
#   （v1.9.0 起产品 `FMT 3` 已 501、v1.10.0 起 `RVLOAD` 已 404）；RVZ 只作为 host 侧
#   历史编解码回归保留（`-Host` 的 485 条判据，SCOPE_HOST_TEST 下 RVZIP_EN 仍=1）。
if (-not $WithHostTest) { $NoRvzip = $true }
if ($NoAwg) {
    if ($WithHostTest) {
        Write-Output '[build_fw] error: -NoAwg/-ProdMin 与 -Host 互斥（测试构建必须保留全部判据）'
        exit 2
    }
    $verDefs += '-DSCOPE_NO_AWG'
    Write-Output '[build_fw] awg/dac: OFF (SCOPE_NO_AWG — frozen DAC surface left out of the product build; AWG/DAC -> 404)'
}
if ($NoBode) {
    if ($WithHostTest) {
        Write-Output '[build_fw] error: -NoBode/-ProdMin 与 -Host 互斥（测试构建必须保留全部判据）'
        exit 2
    }
    $verDefs += '-DSCOPE_NO_BODE'
    Write-Output '[build_fw] bode: OFF (SCOPE_NO_BODE — frozen BODE surface left out of the product build; BODE -> 404)'
}
if ($NoRvzip) {
    if ($WithHostTest) {
        Write-Output '[build_fw] error: -NoRvzip/-ProdMin 与 -Host 互斥（测试构建必须保留全部判据）'
        exit 2
    }
    $verDefs += '-DSCOPE_RVZIP_EN=0'
    Write-Output '[build_fw] rvzip: OFF (SCOPE_RVZIP_EN=0 — no RV_TASK_RVZ from the product firmware; IROM staging untouched)'
}

$defaultArmGcc = 'D:\tools\arm-none-eabi\bin\arm-none-eabi-gcc.exe'
$armGcc = $env:ARM_GCC
if (-not $armGcc) { $armGcc = $defaultArmGcc }
if (-not (Test-Path -LiteralPath $armGcc -PathType Leaf)) {
    Write-Output ('[build_fw] error: arm-none-eabi-gcc not found: ' + $armGcc)
    Write-Output '[build_fw] hint: set ARM_GCC to the compiler executable.'
    exit 2
}
$sizeExe = Join-Path (Split-Path -Parent $armGcc) 'arm-none-eabi-size.exe'
if (-not (Test-Path -LiteralPath $sizeExe -PathType Leaf)) {
    Write-Output ('[build_fw] error: arm-none-eabi-size not found next to the compiler: ' + $sizeExe)
    exit 2
}

function ConvertFrom-SizeOutput {
    param([object[]] $Output)
    foreach ($line in $Output) {
        $match = [regex]::Match([string]$line,
            '^\s*(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+([0-9a-fA-F]+)\s+\S')
        if ($match.Success) {
            return [pscustomobject]@{
                Text  = [int64]$match.Groups[1].Value
                Data  = [int64]$match.Groups[2].Value
                Bss   = [int64]$match.Groups[3].Value
                Total = [int64]$match.Groups[4].Value
            }
        }
    }
    return $null
}

function Get-ElfSize {
    param([string] $SizeExe, [string] $Elf)
    $output = @(& $SizeExe $Elf 2>&1)
    if ($LASTEXITCODE -ne 0) { return $null }
    return (ConvertFrom-SizeOutput -Output $output)
}

function Show-SizeRow {
    param([string] $Name, [object] $Before, [object] $After)
    $beforeText = '-'
    $afterText = '-'
    $deltaText = '-'
    if ($null -ne $Before) { $beforeText = [string]$Before }
    if ($null -ne $After) { $afterText = [string]$After }
    if ($null -ne $Before -and $null -ne $After) {
        $delta = [int64]$After - [int64]$Before
        if ($delta -gt 0) { $deltaText = '+' + $delta }
        else { $deltaText = [string]$delta }
    }
    Write-Output ('   {0,-6} {1,10} {2,10} {3,10}' -f $Name, $beforeText, $afterText, $deltaText)
}

# --- firmware ---------------------------------------------------------------
$common = @('-mcpu=cortex-a9', '-mfloat-abi=soft', '-marm')
# -FastBaud adds exactly one -D and nothing else.  $baudDef is empty for the
# default build, so its command lines (and the ELF they produce) are byte-for-byte
# the same as before this switch existed.  No -U is needed: the header's default
# is already SCOPE_UART_FAST_BAUD=0.
$baudDef = @()
if ($FastBaud) {
    $baudDef = @('-DSCOPE_UART_FAST_BAUD=2')
    Write-Output '[build_fw] baud: FAST (-DSCOPE_UART_FAST_BAUD=2 -> 1843200); the PC side must use --fast or --baud 1843200'
}
$ccArgs = @('-std=c99', '-Os', '-g', '-ffreestanding', '-fno-builtin',
            '-fno-common', '-fno-stack-protector', '-ffunction-sections',
            '-fdata-sections', '-Wall', '-Wextra',
            '-Isw\ps', '-Isw\ps\port') + $common + $baudDef + $verDefs +
          @('-c', 'sw\ps\scope_v1.c', '-o', "$out\scope_v1.o")

# v2.6 (W2): the frequency estimators live in their own translation unit
# (sw\ps\estim.c, interface = sw\ps\estim.h).  Same flags as scope_v1.c so the
# "0 warning" bar applies to it too.  It owns ~10 KB of .bss (est_re/est_im +
# est_cross) and ~2.3 KB of .rodata (cos/log2/atan tables).
$estArgs = @('-std=c99', '-Os', '-g', '-ffreestanding', '-fno-builtin',
             '-fno-common', '-fno-stack-protector', '-ffunction-sections',
             '-fdata-sections', '-Wall', '-Wextra',
             '-Isw\ps') + $common + $baudDef + $verDefs +
           @('-c', 'sw\ps\estim.c', '-o', "$out\estim.o")

$ldArgs = @('-nostdlib', '-Wl,--gc-sections', '-Wl,--no-warn-rwx-segments',
            '-T', 'sw\ps\link_ps_v1.ld',
            '-Wl,-Map,sw\build\v1\scope_v1.map') + $common +
          @("$out\scope_v1.o", "$out\estim.o", "$out\start_ps_sd.o",
            '-o', "$out\scope_v1.elf", '-lgcc')

# One build = CC x2 + AS + LD.  Factored out so -Twice runs *exactly* the same
# steps again.  The result is published in $script:buildRc because a PowerShell
# function cannot "return" a boolean without its Write-Output lines ending up in
# the pipeline as well (that trap would make every build look successful).
function Invoke-FirmwareBuild {
    New-Item -ItemType Directory -Force -Path $out | Out-Null

    Write-Output ('[build_fw] CC   sw\ps\scope_v1.c -> ' + "$out\scope_v1.o")
    & $armGcc @ccArgs
    $ccRc = $LASTEXITCODE
    Write-Output ('[build_fw] CC   rc=' + $ccRc)
    if ($ccRc -ne 0) {
        Write-Output '[build_fw] FAILED: scope_v1.c did not compile.'
        $script:buildRc = 1
        return
    }

    Write-Output ('[build_fw] CC   sw\ps\estim.c -> ' + "$out\estim.o")
    & $armGcc @estArgs
    $estRc = $LASTEXITCODE
    Write-Output ('[build_fw] CC   rc=' + $estRc)
    if ($estRc -ne 0) {
        Write-Output '[build_fw] FAILED: estim.c did not compile.'
        $script:buildRc = 1
        return
    }

    Write-Output ('[build_fw] AS   sw\ps\start_ps_sd.S -> ' + "$out\start_ps_sd.o")
    & $armGcc @common '-c' 'sw\ps\start_ps_sd.S' '-o' "$out\start_ps_sd.o"
    $asRc = $LASTEXITCODE
    Write-Output ('[build_fw] AS   rc=' + $asRc)
    if ($asRc -ne 0) {
        Write-Output '[build_fw] FAILED: start_ps_sd.S did not assemble.'
        $script:buildRc = 1
        return
    }

    Write-Output ('[build_fw] LD   -> ' + $elf)
    & $armGcc @ldArgs
    $ldRc = $LASTEXITCODE
    Write-Output ('[build_fw] LD   rc=' + $ldRc)
    if ($ldRc -ne 0) {
        Write-Output '[build_fw] FAILED: link failed.'
        $script:buildRc = 1
        return
    }

    $script:buildRc = 0
}

New-Item -ItemType Directory -Force -Path $out | Out-Null

$beforeSize = $null
if (Test-Path -LiteralPath $elf -PathType Leaf) {
    $beforeSize = Get-ElfSize -SizeExe $sizeExe -Elf $elf
}

Write-Output ('[build_fw] ver: fw=' + $FwVer + ' bit=' + $BitTag + ' xdc=' + $XdcVer)
$script:buildRc = 1
Invoke-FirmwareBuild
if ($script:buildRc -ne 0) { exit 1 }

# --- P7: one sha256 line + a manifest record ---------------------------------
$sha1 = (Get-FileHash -LiteralPath $elf -Algorithm SHA256).Hash.ToLowerInvariant()
Write-Output ('[build_fw] ELF sha256=' + $sha1)

$logDir = Join-Path $root 'artifacts\logs'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$manifestPath = Join-Path $logDir 'fw_manifest.txt'
$gccVersionLine = (@(& $armGcc '--version' 2>&1) | Select-Object -First 1)
if (-not $gccVersionLine) { $gccVersionLine = 'unknown' }
$manifestLine = ((Get-Date).ToString('yyyy-MM-ddTHH:mm:sszzz') + '  sha256=' + $sha1 +
                 '  fw=' + $FwVer + '  bit=' + $BitTag + '  xdc=' + $XdcVer +
                 '  gcc=' + ([string]$gccVersionLine).Trim())
Add-Content -LiteralPath $manifestPath -Value $manifestLine
Write-Output ('[build_fw] manifest: ' + $manifestPath)

# --- P7: optional second build -- report only, never fails the build --------
if ($Twice) {
    Write-Output ''
    Write-Output '== reproducibility: building a second time with identical inputs =='
    $script:buildRc = 1
    Invoke-FirmwareBuild
    if ($script:buildRc -ne 0) {
        Write-Output '[build_fw] reproducible=no (the second build FAILED)'
    }
    else {
        $sha2 = (Get-FileHash -LiteralPath $elf -Algorithm SHA256).Hash.ToLowerInvariant()
        Write-Output ('[build_fw] ELF sha256(2nd)=' + $sha2)
        if ($sha2 -eq $sha1) {
            Write-Output '[build_fw] reproducible=yes'
        }
        else {
            Write-Output '[build_fw] reproducible=no'
            Write-Output ('[build_fw]   first=' + $sha1 + ' second=' + $sha2)
        }
    }
}

Write-Output ''
Write-Output ('[build_fw] arm-none-eabi-size ' + $elf)
$sizeOut = @(& $sizeExe $elf 2>&1)
$sizeRc = $LASTEXITCODE
foreach ($line in $sizeOut) { Write-Output ([string]$line) }
if ($sizeRc -ne 0) {
    Write-Output ('[build_fw] FAILED: arm-none-eabi-size rc=' + $sizeRc)
    exit 1
}
$afterSize = ConvertFrom-SizeOutput -Output $sizeOut

Write-Output ''
Write-Output '== firmware size (bytes) =='
if ($null -eq $beforeSize) {
    Write-Output '   before: (no previous ELF -- first build)'
}
else {
    Write-Output ('   before: text={0} data={1} bss={2} total={3}' -f
                  $beforeSize.Text, $beforeSize.Data, $beforeSize.Bss, $beforeSize.Total)
}
if ($null -eq $afterSize) {
    Write-Output '   after : (could not parse the size output)'
    Write-Output '   WARNING: size regression check is unavailable for this build.'
}
else {
    Write-Output ('   after : text={0} data={1} bss={2} total={3}' -f
                  $afterSize.Text, $afterSize.Data, $afterSize.Bss, $afterSize.Total)
}
Write-Output ('   {0,-6} {1,10} {2,10} {3,10}' -f 'sec', 'before', 'after', 'delta')
if ($null -ne $afterSize) {
    Show-SizeRow -Name 'text' -Before $(if ($null -ne $beforeSize) { $beforeSize.Text } else { $null }) -After $afterSize.Text
    Show-SizeRow -Name 'data' -Before $(if ($null -ne $beforeSize) { $beforeSize.Data } else { $null }) -After $afterSize.Data
    Show-SizeRow -Name 'bss' -Before $(if ($null -ne $beforeSize) { $beforeSize.Bss } else { $null }) -After $afterSize.Bss
    Show-SizeRow -Name 'total' -Before $(if ($null -ne $beforeSize) { $beforeSize.Total } else { $null }) -After $afterSize.Total
}

# --- optional host self-test (MSVC) -----------------------------------------
function Find-VcVars64 {
    $vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $lines = @(& $vswhere '-latest' '-property' 'installationPath' 2>&1)
        foreach ($line in $lines) {
            $install = ([string]$line).Trim()
            if ($install) {
                $candidate = Join-Path $install 'VC\Auxiliary\Build\vcvars64.bat'
                if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
            }
        }
    }
    $fallback = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
    if (Test-Path -LiteralPath $fallback -PathType Leaf) { return $fallback }
    return $null
}

function Find-ClExe {
    param([string] $VcVarsPath)
    $cmd = Get-Command 'cl.exe' -ErrorAction SilentlyContinue
    if ($cmd -and $cmd.Source) { return $cmd.Source }
    if (-not $VcVarsPath) { return $null }
    # <VS>\VC\Auxiliary\Build\vcvars64.bat -> <VS>\VC\Tools\MSVC\<ver>\bin\Hostx64\x64\cl.exe
    $buildDir = Split-Path -Parent $VcVarsPath          # ...\VC\Auxiliary\Build
    $auxDir = Split-Path -Parent $buildDir              # ...\VC\Auxiliary
    $vcDir = Split-Path -Parent $auxDir                 # ...\VC
    $toolsDir = Join-Path $vcDir 'Tools\MSVC'
    if (-not (Test-Path -LiteralPath $toolsDir -PathType Container)) { return $null }
    $versions = @(Get-ChildItem -LiteralPath $toolsDir -Directory -ErrorAction SilentlyContinue |
                  Sort-Object Name -Descending)
    foreach ($version in $versions) {
        $candidate = Join-Path $version.FullName 'bin\Hostx64\x64\cl.exe'
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
    }
    return $null
}

$hostState = 'none'
if ($WithHostTest) {
    Write-Output ''
    Write-Output '== firmware host self-test (SCOPE_HOST_TEST) =='
    $vcvars = Find-VcVars64
    $clExe = Find-ClExe -VcVarsPath $vcvars
    if (-not $vcvars -or -not $clExe) {
        $hostState = 'skipped'
        Write-Output '[build_fw] host self-test SKIPPED: cl.exe (Visual Studio C++ tools) not found.'
        Write-Output '[build_fw] looked for vcvars64.bat via vswhere.exe and at the VS 2022 BuildTools path.'
        Write-Output '[build_fw] the ARM firmware build above is still valid; this is not a build failure.'
    }
    else {
        $hostExe = Join-Path (Join-Path $root $out) 'scope_host_test.exe'
        $includeDir = Join-Path $root 'sw\ps'
        $sourceFile = Join-Path $root 'sw\ps\scope_v1.c'
        $estimFile  = Join-Path $root 'sw\ps\estim.c'
        # Same lane as the ARM build: -FastBaud must reach the host compiler too,
        # or the host self-test would validate a different baud constant.
        $hostBaudDef = ''
        if ($FastBaud) { $hostBaudDef = ' /DSCOPE_UART_FAST_BAUD=2' }
        # Same three version macros as the ARM build, same \"...\" escaping:
        # cl.exe needs the quotes to survive its own argv parsing, otherwise
        # /DSCOPE_FW_VER=0.4.0 would define three tokens instead of a string.
        $hostVerDef = ' /DSCOPE_FW_VER=\"' + $FwVer + '\" /DSCOPE_BIT_TAG=\"' +
                      $BitTag + '\" /DSCOPE_XDC_VER=\"' + $XdcVer + '\"'
        $clLine = 'cl /nologo /utf-8 /W3 /DSCOPE_HOST_TEST' + $hostBaudDef +
                  $hostVerDef + ' /I"' + $includeDir + '" "' +
                  $sourceFile + '" "' + $estimFile + '" /Fe"' + $hostExe +
                  '" /link /OUT:"' + $hostExe + '"'
        # Same command the bench script ran: activate vcvars64, then one cl line.
        $cmdText = '"' + $vcvars + '" >nul 2>&1 && ' + $clLine

        Write-Output ('[build_fw] host: ' + $clLine)
        Push-Location -LiteralPath $out
        $compileOut = @(& cmd.exe /c $cmdText 2>&1)
        $compileRc = $LASTEXITCODE
        Pop-Location
        if ($compileRc -ne 0) {
            Write-Output ('[build_fw] host compile FAILED rc=' + $compileRc)
            foreach ($line in ($compileOut | Select-Object -Last 20)) {
                Write-Output ('  ' + [string]$line)
            }
            exit 1
        }

        $hostRun = @(& $hostExe 2>&1)
        $hostRc = $LASTEXITCODE
        $passLines = @($hostRun | ForEach-Object { [string]$_ } |
                       Where-Object { $_ -match '== PASS \(0 failure\(s\)\) ==' } |
                       Select-Object -Last 1)
        if ($hostRc -ne 0 -or $passLines.Count -eq 0) {
            Write-Output ('[build_fw] host self-test FAILED rc=' + $hostRc)
            foreach ($line in ($hostRun | Select-Object -Last 20)) {
                Write-Output ('  ' + [string]$line)
            }
            exit 1
        }
        Write-Output ('[build_fw] host: ' + ([string]$passLines[0]).Trim())
        $hostState = 'passed'
    }
}

Write-Output ''
if ($hostState -eq 'passed') {
    Write-Output ('== build_fw: PASS (firmware + host self-test) ==')
}
elseif ($hostState -eq 'skipped') {
    Write-Output ('== build_fw: PASS (firmware; host self-test skipped -- no cl.exe) ==')
}
else {
    Write-Output ('== build_fw: PASS (firmware) ==')
}
exit 0
