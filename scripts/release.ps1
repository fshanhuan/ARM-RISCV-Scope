# SPDX-License-Identifier: MIT
# =============================================================================
# scripts/release.ps1 -- assemble one Windows release zip for ees331_scope2.
#
#   usage:
#     pwsh -NoProfile -File scripts\release.ps1 -Core core_w5ai
#     pwsh -NoProfile -File scripts\release.ps1 -Core core_w5ai -DryRun -PrintRow
#     pwsh -NoProfile -File scripts\release.ps1 -Core core_v1 -Tag v1.0.0
#     pwsh -NoProfile -File scripts\release.ps1 -Core core_v18 -Tag v1.13.0 `
#          -PcInstaller dist\EES331-Scope-Setup-1.13.0-x64.exe
#
#   -Core is MANDATORY and has NO default on purpose.  A tool that silently
#   picks a bitstream already burned the wrong core twice in this project, so a
#   missing -Core is an error (exit 2), never a guess.
#
#   -PcInstaller is OPTIONAL: the Windows setup is the SECOND attachment on the
#   Release page and must NOT go into the main zip (the zip keeps its 11
#   entries).  When given, it is copied into -OutDir and its sha256/size are
#   printed next to the zip's.  Build it first with
#   scripts\build_scope_installer.ps1 (Inno Setup 6.7.x + Windows x64 Python
#   3.12); its version comes from tools\scope_desktop.py APP_VERSION.
#
# What goes into the zip (entry names are ASCII only -- a Chinese file name
# makes Windows/7-Zip unpack "??????.md" because of the zip UTF-8 flag):
#
#   LICENSE  NOTICE  THIRD_PARTY.md  CHANGELOG.md  README.md   (repo root)
#   QUICKSTART.md   <- docs\QUICKSTART.md
#   BITSTREAMS.md   <- docs\位流与构建清单.md
#   soc_min_wrapper.bit  scope_v1.elf  ps7_init.tcl  MANIFEST.txt
#
# Programming the board after unzip -- give capture.py ALL THREE paths:
#
#   python tools\capture.py --bit soc_min_wrapper.bit --elf scope_v1.elf --ps7 ps7_init.tcl
#
#   --bit / --elf / --ps7 must be passed together.  capture.py has defaults, and
#   a ps7_init.tcl from a different core initialises the PS for a different
#   design, which silently programs/boots the wrong thing (the exact bug that
#   bit this project twice).  The ps7_init.tcl in this zip is always the one
#   from the SAME core build as the .bit -- never mix, never borrow.
#
# Bitstreams do NOT go into git (artifacts/ is ignored, one .bit is ~4 MB): the
# .bit ships only inside this zip as a Release page attachment.  What lives in
# git is docs\位流与构建清单.md (a.k.a. BITSTREAMS.md here) with the sha256s.
#
# Exit codes:
#   0 = zip built (or -DryRun validated; nothing written).
#   1 = unexpected failure (I/O, zip error).
#   2 = an input file is missing / bad argument -- nothing was packed.
#
# This file is UTF-8 **with BOM** on purpose: it contains Chinese and Windows
# PowerShell 5.1 parses .ps1 files as ANSI when there is no BOM (mojibake).
# =============================================================================

[CmdletBinding()]
param(
    [string] $Core,
    [string] $FwElf  = 'sw\build\v1\scope_v1.elf',
    [string] $Tag    = 'v1.0.0',
    [string] $OutDir = 'dist',
    [string] $PcInstaller,
    [switch] $DryRun,
    [switch] $PrintRow
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
Set-Location -LiteralPath $root

# --- small helpers -----------------------------------------------------------

function Write-Info  { param([string]$m) Write-Host ('release: ' + $m) }
function Write-Dim   { param([string]$m) Write-Host ('  ' + $m) }
function Fail {
    param([string]$Message, [int]$Code)
    Write-Host ('release: ERROR  ' + $Message) -ForegroundColor Red
    exit $Code
}

function Resolve-Under {
    # Resolve $Path against $Base (repo root) and return the absolute path.
    param([string]$Base, [string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path)) { return $null }
    if ([System.IO.Path]::IsPathRooted($Path)) {
        return [System.IO.Path]::GetFullPath($Path)
    }
    return [System.IO.Path]::GetFullPath((Join-Path $Base $Path))
}

function Get-Sha256Upper {
    param([string]$Path)
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToUpperInvariant()
}

function Get-RelPath {
    param([string]$Path)
    $full = [System.IO.Path]::GetFullPath($Path)
    $base = [System.IO.Path]::GetFullPath($root).TrimEnd('\') + '\'
    if ($full.StartsWith($base, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $full.Substring($base.Length)
    }
    return $full
}

# --- timing / DRC parsers (both fail soft to '?') ----------------------------
#
# Vivado "report_timing_summary" prints, under "| Design Timing Summary", a
# header row then a dashes row then the numbers:
#
#   WNS(ns)  TNS(ns)  TNS Failing ...  WHS(ns)  THS(ns) ...
#   -------  -------  ------------...  -------  -------
#     0.854    0.000                 0    0.013    0.000   ...
#
# so: find the WNS/WHS/THS header, take the first all-numeric row after it, and
# read columns 0,1,4,5.  Any problem -> '?' rather than a wrong number.

function Read-TimingSummary {
    param([string]$Path)
    $fields = @{ WNS = '?'; WHS = '?'; TNS = '?'; THS = '?' }
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        return @{ Fields = $fields; Source = $null }
    }
    $lines = @(Get-Content -LiteralPath $Path)
    for ($i = 0; $i -lt $lines.Count; $i++) {
        $h = $lines[$i]
        if (($h -match 'WNS\(ns\)') -and ($h -match 'WHS\(ns\)') -and ($h -match 'THS\(ns\)')) {
            $stop = [Math]::Min($i + 6, $lines.Count - 1)
            for ($j = $i + 1; $j -le $stop; $j++) {
                $tok = @(($lines[$j].Trim() -split '\s+') | Where-Object { $_ -ne '' })
                if ($tok.Count -lt 8) { continue }
                $numeric = @($tok | Where-Object { $_ -match '^-?\d+(\.\d+)?$' })
                if ($numeric.Count -ne $tok.Count) { continue }
                return @{
                    Fields = @{ WNS = $tok[0]; TNS = $tok[1]; WHS = $tok[4]; THS = $tok[5] }
                    Source = $Path
                }
            }
        }
    }
    return @{ Fields = $fields; Source = $null }
}

function Read-DrcSummary {
    # Returns @{ Checks; Errors; Warnings } or $null.  Warnings includes
    # "Critical Warning"; "Checks found" (which counts report-rule limits too)
    # is preferred for the headline number, the per-severity sums are fallback.
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { return $null }
    $lines = @(Get-Content -LiteralPath $Path)
    $checks = $null
    foreach ($l in $lines) {
        if ($l -match 'Checks found:\s*(\d+)') { $checks = [int]$Matches[1]; break }
    }
    $err = 0; $warn = 0; $adv = 0; $rows = 0
    # Scan the per-rule rows straight out of the summary table.  Do NOT gate on
    # "REPORT SUMMARY"/"REPORT DETAILS": both strings also appear in the table
    # of contents ABOVE the table, so a section flag would stop at the TOC.
    foreach ($l in $lines) {
        if ($l -match '^\|\s*[A-Z][A-Z0-9_\-]*\s*\|\s*(Error|Critical Warning|Warning|Advisory)\s*\|\s*.*\|\s*(\d+)\s*\|\s*$') {
            $sev = $Matches[1]
            $n = [int]$Matches[2]
            $rows += $n
            if ($sev -eq 'Error') { $err += $n }
            elseif ($sev -eq 'Advisory') { $adv += $n }
            else { $warn += $n }
        }
    }
    if ($null -eq $checks) { $checks = $rows }
    if (($checks -eq 0) -and ($rows -eq 0)) { return $null }
    return @{ Checks = $checks; Errors = $err; Warnings = $warn; Advisory = $adv }
}

# --- 0. argument checks ------------------------------------------------------

if ([string]::IsNullOrWhiteSpace($Core)) {
    Write-Host 'release: ERROR  -Core is required and has no default (a guessed bitstream = wrong core burned).' -ForegroundColor Red
    Write-Host ''
    Write-Host '  usage: pwsh -NoProfile -File scripts\release.ps1 -Core <bitstream-dir> [-FwElf <elf>]'
    Write-Host '                                            [-Tag v1.0.0] [-OutDir dist] [-DryRun] [-PrintRow]'
    Write-Host '                                            [-PcInstaller <EES331-Scope-Setup-*.exe>]'
    Write-Host ''
    Write-Host '  e.g.   pwsh -NoProfile -File scripts\release.ps1 -Core core_w5ai'
    exit 2
}
if ([string]::IsNullOrWhiteSpace($Tag)) { Fail '-Tag must not be empty.' 2 }

# --- 0.5 optional PC installer (the SECOND Release attachment) ---------------
# It never enters the main zip: the zip keeps its fixed 11 entries.
$pc = $null
$pcItem = $null
$pcSha = $null
if (-not [string]::IsNullOrWhiteSpace($PcInstaller)) {
    $pc = Resolve-Under $root $PcInstaller
    if (-not (Test-Path -LiteralPath $pc -PathType Leaf)) {
        Fail ('-PcInstaller not found: ' + (Get-RelPath $pc) + ' (build it with scripts\build_scope_installer.ps1 first)') 2
    }
    $pcItem = Get-Item -LiteralPath $pc
    $pcSha = Get-Sha256Upper $pc
}

# --- 1. resolve the trio and require all three -------------------------------

$bitRel = 'artifacts\' + $Core + '\min_proj\min_proj.runs\impl_1\soc_min_wrapper.bit'
$ps7Rel = 'artifacts\' + $Core + '\min_proj\min_proj.gen\sources_1\bd\soc_min\ip\' +
          'soc_min_processing_system7_0_0\ps7_init.tcl'
$timRel = 'artifacts\' + $Core + '\timing_post_route.rpt'
$drcRel = 'artifacts\' + $Core + '\drc.rpt'

$bit = Resolve-Under $root $bitRel
$ps7 = Resolve-Under $root $ps7Rel
$elf = Resolve-Under $root $FwElf
$tim = Resolve-Under $root $timRel
$drc = Resolve-Under $root $drcRel

# Documents that are shipped (renamed to ASCII entries in the zip).  A missing
# doc is a repo defect, not a missing build product, so it exits 1.
$docPlan = @(
    @{ Src = 'LICENSE';                  Dst = 'LICENSE' },
    @{ Src = 'NOTICE';                   Dst = 'NOTICE' },
    @{ Src = 'THIRD_PARTY.md';           Dst = 'THIRD_PARTY.md' },
    @{ Src = 'CHANGELOG.md';             Dst = 'CHANGELOG.md' },
    @{ Src = 'README.md';                Dst = 'README.md' },
    @{ Src = 'docs\QUICKSTART.md';       Dst = 'QUICKSTART.md' },
    @{ Src = 'docs\位流与构建清单.md';   Dst = 'BITSTREAMS.md' }
)

$trioMissing = @()
if (-not (Test-Path -LiteralPath $bit -PathType Leaf)) { $trioMissing += ('bit          ' + $bitRel) }
if (-not (Test-Path -LiteralPath $elf -PathType Leaf)) { $trioMissing += ('elf          ' + (Get-RelPath $elf)) }
if (-not (Test-Path -LiteralPath $ps7 -PathType Leaf)) { $trioMissing += ('ps7_init.tcl ' + $ps7Rel) }

if ($trioMissing.Count -gt 0) {
    Write-Host ('release: ERROR  core ''' + $Core + ''' is incomplete -- nothing was packed.') -ForegroundColor Red
    if (-not (Test-Path -LiteralPath ('artifacts\' + $Core))) {
        Write-Host ('         artifacts\' + $Core + '\ does not exist at all (-Core typo ?)') -ForegroundColor Red
    }
    foreach ($m in $trioMissing) { Write-Host ('  missing  ' + $m) -ForegroundColor Red }
    Write-Host ''
    Write-Host '  required trio:'
    Write-Host ('    ' + $bitRel)
    Write-Host ('    ' + $FwElf)
    Write-Host ('    ' + $ps7Rel)
    Write-Host '  A release needs all three from the SAME build; a partial zip is never produced.'
    exit 2
}

$docMissing = @()
foreach ($d in $docPlan) {
    $p = Resolve-Under $root $d.Src
    if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { $docMissing += $d.Src }
}
if ($docMissing.Count -gt 0) {
    foreach ($m in $docMissing) { Write-Host ('  missing doc  ' + $m) -ForegroundColor Red }
    Fail 'release documents are missing in the repo (see list above); nothing was packed.' 1
}

# --- 2. hashes of the load-bearing pair --------------------------------------

$bitItem = Get-Item -LiteralPath $bit
$elfItem = Get-Item -LiteralPath $elf
$bitSha  = Get-Sha256Upper $bit
$elfSha  = Get-Sha256Upper $elf
$ps7Sha  = Get-Sha256Upper $ps7

Write-Info ('tag=' + $Tag + '  core=' + $Core + '  out=' + $OutDir)
Write-Info ('bit   ' + $bitRel)
Write-Dim  ('{0:N0} bytes  {1:yyyy-MM-dd HH:mm:ss}  sha256={2}' -f $bitItem.Length, $bitItem.LastWriteTime, $bitSha)
Write-Info ('elf   ' + (Get-RelPath $elf))
Write-Dim  ('{0:N0} bytes  {1:yyyy-MM-dd HH:mm:ss}  sha256={2}' -f $elfItem.Length, $elfItem.LastWriteTime, $elfSha)
Write-Info ('ps7   ' + $ps7Rel)
Write-Dim  ('{0:N0} bytes  sha256={1}  (same core build as the .bit)' -f (Get-Item -LiteralPath $ps7).Length, $ps7Sha)

if ($pc) {
    Write-Info ('pc    ' + (Get-RelPath $pc) + '  (SECOND Release attachment, NOT in the zip)')
    Write-Dim  ('{0:N0} bytes  {1:yyyy-MM-dd HH:mm:ss}  sha256={2}' -f $pcItem.Length, $pcItem.LastWriteTime, $pcSha)
} else {
    Write-Info 'pc    (none -- pass -PcInstaller <exe> to stage the Windows setup as the second attachment)'
}

# --- timing + DRC ------------------------------------------------------------

$timing = Read-TimingSummary $tim
if ($timing.Source) {
    Write-Info ('timing WNS={0} WHS={1} TNS={2} THS={3}   ({4})' -f `
        $timing.Fields.WNS, $timing.Fields.WHS, $timing.Fields.TNS, $timing.Fields.THS, $timRel)
} else {
    Write-Info ('timing WNS=? WHS=? TNS=? THS=?   (' + $timRel + ' not found / unparsed)')
}
$drcSummary = Read-DrcSummary $drc
if ($drcSummary) {
    Write-Info ('drc   checks={0} errors={1} warnings={2}   ({3})' -f `
        $drcSummary.Checks, $drcSummary.Errors, $drcSummary.Warnings, $drcRel)
} else {
    Write-Info ('drc   checks=? errors=? warnings=?   (' + $drcRel + ' not found / unparsed)')
}

# --- firmware version, excerpted from artifacts\logs\fw_manifest.txt ---------

$fwManRel = 'artifacts\logs\fw_manifest.txt'
$fwManPath = Resolve-Under $root $fwManRel
$fwVersion = '?'
$fwLine = $null
if (Test-Path -LiteralPath $fwManPath -PathType Leaf) {
    $fwLines = @(Get-Content -LiteralPath $fwManPath | Where-Object { $_.Trim() -ne '' })
    if ($fwLines.Count -gt 0) {
        $fwLine = $fwLines[$fwLines.Count - 1]
        if ($fwLine -match 'fw=([^\s]+)') { $fwVersion = $Matches[1] }
    }
}
Write-Info ('firmware version ' + $fwVersion + '   (from ' + $fwManRel + ')')

# --- 3. package plan ---------------------------------------------------------

$stageRoot = Join-Path (Resolve-Under $root $OutDir) '_stage'
$stage     = Join-Path $stageRoot $Tag
$zipPath   = Join-Path (Resolve-Under $root $OutDir) ('ees331-scope-' + $Tag + '-win.zip')

$plan = @()
foreach ($d in $docPlan) {
    $plan += @{ Src = (Resolve-Under $root $d.Src); Dst = $d.Dst }
}
$plan += @{ Src = $bit; Dst = 'soc_min_wrapper.bit' }
$plan += @{ Src = $elf; Dst = 'scope_v1.elf' }
$plan += @{ Src = $ps7; Dst = 'ps7_init.tcl' }

Write-Info ('package plan (' + ($plan.Count + 1) + ' entries, ASCII names only):')
foreach ($f in $plan) {
    Write-Dim ('{0,-24} {1,12:N0}  {2}' -f $f.Dst, (Get-Item -LiteralPath $f.Src).Length, (Get-RelPath $f.Src))
}
Write-Dim ('{0,-24} {1,12}  {2}' -f 'MANIFEST.txt', '(generated)', 'tag/core/hashes/programming hint')

# --- 4. -DryRun stops here ---------------------------------------------------

if ($DryRun) {
    Write-Info 'dry-run: staging and zip are NOT written.'
    if ($pc) {
        $pcDestDry = Join-Path (Resolve-Under $root $OutDir) (Split-Path -Leaf $pc)
        Write-Info ('would copy pc installer -> ' + (Get-RelPath $pcDestDry) + '  (main zip entries unchanged)')
    }
    if (-not $PrintRow) { exit 0 }
}

# --- 5. build the zip (skipped in dry-run) -----------------------------------

$pcOut = $null

if (-not $DryRun) {

    # Refuse to delete anything that is not inside <OutDir>\_stage\<Tag>.
    $outAbs = [System.IO.Path]::GetFullPath((Resolve-Under $root $OutDir)).TrimEnd('\')
    $stageAbs = [System.IO.Path]::GetFullPath($stage)
    if (-not $stageAbs.StartsWith($outAbs + '\_stage\', [System.StringComparison]::OrdinalIgnoreCase)) {
        Fail ('refusing to clean unexpected stage path: ' + $stageAbs) 1
    }

    try {
        if (Test-Path -LiteralPath $stageAbs) {
            Remove-Item -LiteralPath $stageAbs -Recurse -Force
            Write-Info ('cleaned stale stage ' + (Get-RelPath $stageAbs))
        }
        $null = New-Item -ItemType Directory -Path $stageAbs -Force

        foreach ($f in $plan) {
            Copy-Item -LiteralPath $f.Src -Destination (Join-Path $stageAbs $f.Dst) -Force
        }

        # ---- MANIFEST.txt (pure ASCII by construction) ----
        $sep = '==============================================================================='
        $m = New-Object System.Collections.Generic.List[string]
        $m.Add('ees331_scope2 -- release manifest')
        $m.Add($sep)
        $m.Add('')
        $m.Add(('tag                : ' + $Tag))
        $m.Add(('core               : ' + $Core))
        $m.Add(('bitstream built    : ' + $bitItem.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss') + '  (soc_min_wrapper.bit LastWriteTime, local time)'))
        $m.Add(('package built      : ' + (Get-Date).ToString('yyyy-MM-dd HH:mm:ss') + '  (local time)'))
        $m.Add(('packaged by        : scripts/release.ps1'))
        $m.Add(('firmware version   : ' + $fwVersion))
        if ($fwLine) {
            $m.Add(('firmware manifest  : ' + $fwManRel + ' (last line)'))
            $m.Add(('                     ' + $fwLine))
        } else {
            $m.Add(('firmware manifest  : ' + $fwManRel + ' (not found -- version unknown)'))
        }
        $m.Add('')
        $m.Add(('timing             : WNS=' + $timing.Fields.WNS + ' ns  WHS=' + $timing.Fields.WHS +
                ' ns  TNS=' + $timing.Fields.TNS + ' ns  THS=' + $timing.Fields.THS + ' ns'))
        $m.Add(('timing source      : ' + $timRel + '  (report_timing_summary, post route)'))
        if ($drcSummary) {
            $m.Add(('drc                : checks=' + $drcSummary.Checks + '  errors=' + $drcSummary.Errors +
                    '  warnings=' + $drcSummary.Warnings))
            $m.Add(('drc source         : ' + $drcRel))
        } else {
            $m.Add(('drc                : unknown (' + $drcRel + ' not parsed)'))
        }
        $m.Add('')
        $m.Add('files (name / bytes / sha256, uppercase hex)')
        foreach ($f in $plan) {
            $dst = Join-Path $stageAbs $f.Dst
            $len = (Get-Item -LiteralPath $dst).Length
            $sha = Get-Sha256Upper $dst
            $m.Add(('  {0,-22} {1,12}  {2}' -f $f.Dst, $len, $sha))
        }
        $m.Add(('  {0,-22} {1,12}  {2}' -f 'MANIFEST.txt', '(this file)', '(its own size/sha256 are not self-listed)'))
        $m.Add('')
        $m.Add($sep)
        $m.Add('board programming -- ALL THREE paths are required together:')
        $m.Add('')
        $m.Add('  python tools\capture.py --bit soc_min_wrapper.bit --elf scope_v1.elf --ps7 ps7_init.tcl')
        $m.Add('')
        $m.Add('  --bit, --elf and --ps7 must all be given.  capture.py has defaults, and a')
        $m.Add('  ps7_init.tcl taken from another core initialises the PS for another design:')
        $m.Add('  the board then runs the WRONG bitstream and still looks alive (this project')
        $m.Add('  hit that twice).  The ps7_init.tcl in this zip comes from the SAME build as')
        $m.Add('  soc_min_wrapper.bit -- keep them together.')
        $m.Add('')
        $m.Add('  Bitstreams are not in git (artifacts/ is ignored): this zip is the Release')
        $m.Add('  page attachment, and docs/BITSTREAMS.md is the in-git inventory of sha256s.')
        $m.Add('')

        $manifestPath = Join-Path $stageAbs 'MANIFEST.txt'
        $manifestText = ($m -join "`r`n") + "`r`n"
        $badChars = @($manifestText.ToCharArray() | Where-Object { [int]$_ -gt 126 -or ([int]$_ -lt 32 -and [int]$_ -ne 10 -and [int]$_ -ne 13) })
        if ($badChars.Count -gt 0) {
            Fail ('MANIFEST would contain non-ASCII characters (' + $badChars.Count + '); refusing to write a mojibake manifest.') 1
        }
        [System.IO.File]::WriteAllText($manifestPath, $manifestText, [System.Text.Encoding]::ASCII)
        Write-Info ('manifest ' + (Get-RelPath $manifestPath) + '  (' + $manifestText.Length + ' bytes, ASCII)')

        # ---- zip ----
        # CreateFromDirectory refuses/behaves inconsistently on an existing file,
        # so a stale zip from an earlier run is removed first, explicitly.
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        if (Test-Path -LiteralPath $zipPath) {
            Remove-Item -LiteralPath $zipPath -Force
            Write-Info ('removed existing zip ' + (Get-RelPath $zipPath))
        }
        [System.IO.Compression.ZipFile]::CreateFromDirectory(
            $stageAbs, $zipPath,
            [System.IO.Compression.CompressionLevel]::Optimal,
            $false,
            [System.Text.Encoding]::UTF8)

        # ---- list entries ----
        Write-Info ('zip entries (' + (Get-RelPath $zipPath) + '):')
        $zip = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
        try {
            foreach ($e in $zip.Entries) {
                Write-Dim ('{0,-24} {1,12:N0}' -f $e.FullName, $e.Length)
            }
            Write-Dim ('{0,-24} {1}' -f ('(' + $zip.Entries.Count + ' entries)'),
                       ('zip ' + ('{0:N0}' -f (Get-Item -LiteralPath $zipPath).Length) + ' bytes on disk'))
        } finally {
            $zip.Dispose()
        }

        $zipSha = Get-Sha256Upper $zipPath

        # staging has served its purpose; keep the tree clean (the zip is the product)
        Remove-Item -LiteralPath $stageAbs -Recurse -Force
        if (Test-Path -LiteralPath $stageRoot) {
            if (@(Get-ChildItem -LiteralPath $stageRoot -Force).Count -eq 0) {
                Remove-Item -LiteralPath $stageRoot -Force
            }
        }
        Write-Info ('staging removed ' + (Get-RelPath $stageAbs))

        # ---- optional: stage the PC installer as the SECOND Release attachment ----
        # It is deliberately not added to $plan: the main zip keeps its 11 entries.
        if ($pc) {
            $releaseDir = Resolve-Under $root $OutDir
            $pcDest = Join-Path $releaseDir (Split-Path -Leaf $pc)
            if ([System.IO.Path]::GetFullPath($pcDest) -ne [System.IO.Path]::GetFullPath($pc)) {
                Copy-Item -LiteralPath $pc -Destination $pcDest -Force
                Write-Info ('pc installer copied -> ' + (Get-RelPath $pcDest))
            } else {
                Write-Info ('pc installer already in ' + (Get-RelPath $pcDest))
            }
            $pcSidecar = $pc + '.sha256'
            if (Test-Path -LiteralPath $pcSidecar -PathType Leaf) {
                $sidecarDest = $pcDest + '.sha256'
                if ([System.IO.Path]::GetFullPath($sidecarDest) -ne [System.IO.Path]::GetFullPath($pcSidecar)) {
                    Copy-Item -LiteralPath $pcSidecar -Destination $sidecarDest -Force
                }
                $sidecarHash = (((Get-Content -LiteralPath $sidecarDest -TotalCount 1) -split '\s+') | Where-Object { $_ } | Select-Object -First 1)
                if ($sidecarHash -and ($sidecarHash.ToUpperInvariant() -ne (Get-Sha256Upper $pcDest))) {
                    throw ('PC installer sha256 sidecar does not match: ' + (Get-RelPath $sidecarDest))
                }
                Write-Info ('pc installer sha256 sidecar: ' + (Get-RelPath $sidecarDest))
            }
            $pcOut = Get-Item -LiteralPath $pcDest
            $pcOutSha = Get-Sha256Upper $pcDest
            Write-Info ('pc installer ' + $pcOut.Name + '  bytes=' + $pcOut.Length + '  sha256=' + $pcOutSha)
        }
    } catch {
        Fail ('packaging failed: ' + $_.Exception.Message) 1
    }
}

# --- 6. markdown row for docs\位流与构建清单.md ------------------------------
#
# Purpose / board-evidence columns come from the inventory doc itself; an
# unregistered core gets '?' so nobody mistakes a guess for a recorded fact.

$purposeMap = @{
    'core_e5'   = 'v0.3.2 交付线（19 命令基线）'
    'core_w7'   = 'W7 软核压缩（`rv_zip`）'
    'core_w345' = 'W3 + W4 + W5A（**无 DDS 插值**）'
    'core_w5ai' = 'W3 + W4 + W5A（带插值）+ W7'
    'core_v1'   = 'v1.0.0 交付（R4/R10/R11/R7/R1）'
    'core_v11'  = 'v1.1.0：J1 全深度包络（软核读口）；v1.2.0 是纯固件、位流未变'
    'core_v12'  = 'v1.3.0：P2-5 整环 + J2 PL 扫频器 + AWG 两级流水'
    'core_v13'  = 'v1.3.2：A1 深存储真触发（`idx65.bit3`）+ `idx81 RTL_CAPS` + B1 地基（`idx79/80` 邮箱）'
    'core_v15'  = 'v1.4.0–v1.6.0（位流未变）：常驻分派器 + T4 读口扩展 + `RTL_CAPS.bit4`；IROM 固化 145 字 stub'
    'core_v16'  = 'v1.7.0：IROM 固化常驻分派器（1280 字，与 `RVLOAD dispatch` 逐字相同）⇒ 软核上电即跑；`RTL_CAPS` 核心号 16（`0x0000_101B`）'
    'core_v17'  = 'v1.11.0：T3 存储收缩（IROM 16384→8192、DRAM 32768→8192，BRAM 114.5→82.5 = **−32.0 块**；IROM 仍容得下 RVZ staging 4096..4127 与 CRC 表）；`RTL_CAPS` 核心号 16→17（`0x0000_111B`）'
    'core_v18'  = 'v1.12.0：IROM 8192→2048（设备固件一律不编 W7 RVZ 任务 ⇒ 不再写 IROM staging）+ T5 产品固件裁掉 BODE/FEATX/RVLOAD（404；`AWG`/`DAC` 保留作 D 段激励）；`RTL_CAPS` 核心号 17→18（`0x0000_121B`）'
    'core_v20'  = 'v1.14.0：B 档 —— 删掉 ARM→DRAM 的 AXI 死路径（`AXIL_EN` 1→0 + BD 摘 `SEG_DRAM`）；`RTL_CAPS` 核心号 19→20（`0x0000_141B`），低 5 位能力位不变'
    'core_v21'  = 'v1.15.0：DEEP_FEED —— 深存储写使能与 FIFO full/块门控解耦（`RTL_CAPS.bit2`），记录速率不再受 ARM 排空限制；`RTL_CAPS` 核心号 20→21（`0x0000_151F`）'
    'core_v22'  = 'v1.16.0：ENV_TASK —— 软核 task 4 计算预览包络（tap 1024 点→128 对 MIN/MAX），ARM 每帧参考核对+回落；`RTL_CAPS` 核心号 21→22（`0x0000_163F`），bit5 = ENV_TASK'
    'core_v23'  = 'v1.16.0：ENV_TASK（task 4 k=step，NS 128..1024）—— 软核计算预览包络（tap 前 128*step 点→128 对 MIN/MAX），ARM 每帧参考核对+回落；`RTL_CAPS` 核心号 22→23（`0x0000_173F`），bit5 = ENV_TASK —— 当前板上这颗'
    'core_v19'  = 'v1.13.0：M.3 —— 常驻分派器加 **task 3（FEATX 十项特征）**，`FEATX` 不再需要内置镜像（改读 rv_zip tap 帧，RTL 只改核心号）；M.7 —— `PLCLK RT` 板上往返延迟实测；PC 端 Windows 安装包；`RTL_CAPS` 核心号 18→19（`0x0000_131B`）'
}
$evidenceMap = @{
    'core_e5'   = '上板记录 §10–§14'
    'core_w7'   = '上板记录 §15'
    'core_w345' = '上板记录 §16'
    'core_w5ai' = '上板记录 §17 + §17.6'
    'core_v1'   = '上板记录 §18'
    'core_v11'  = '上板记录 §19 + §20'
    'core_v12'  = '上板记录 §21'
    'core_v13'  = '上板记录 §23'
    'core_v15'  = '上板记录 §24 + §25 + §26 + §28'
    'core_v16'  = '上板记录 §30'
    'core_v17'  = '上板记录 §34'
    'core_v18'  = '上板记录 §35'
    'core_v19'  = '上板记录 §36'
    'core_v20'  = '上板记录 §37'
    'core_v21'  = '上板记录 §38'
    'core_v22'  = '上板记录 §39（中间构建：只支持 NS=1024）'
    'core_v23'  = '上板记录 §39'
}

if ($PrintRow) {
    $purpose  = if ($purposeMap.ContainsKey($Core))  { $purposeMap[$Core] }  else { '?' }
    $evidence = if ($evidenceMap.ContainsKey($Core)) { $evidenceMap[$Core] } else { '?' }

    $shortSha = if ($bitSha.Length -ge 17) {
        $bitSha.Substring(0, 8) + [char]0x2026 + $bitSha.Substring($bitSha.Length - 9)
    } else { $bitSha }

    $sizeText = '{0:N0}' -f $bitItem.Length

    $wns = $timing.Fields.WNS
    $wnsText = if ($wns -eq '?') { '?' } else { '**' + $wns + '**' }

    $drcText = '?'
    if ($drcSummary) {
        if ($drcSummary.Errors -eq 0) {
            $drcText = ($drcSummary.Checks.ToString() + ' 条全 **Warning**、**0 Error**')
        } else {
            $drcText = ($drcSummary.Checks.ToString() + ' 条（**' + $drcSummary.Errors + ' Error**、' +
                        $drcSummary.Warnings + ' Warning）')
        }
    }

    $row = '| `artifacts/' + $Core + '/.../soc_min_wrapper.bit` | ' + $purpose + ' | ' +
           $sizeText + ' | `' + $shortSha + '` | ' + $wnsText + ' | ' +
           $timing.Fields.WHS + ' | ' + $timing.Fields.TNS + ' | ' + $timing.Fields.THS + ' | ' +
           $drcText + ' | ' + $evidence + ' |'

    Write-Host ''
    Write-Host '--- markdown row for docs\位流与构建清单.md -------------------------------------'
    Write-Host $row
    Write-Host ('--- full sha256: ' + $bitSha + ' ---')
    Write-Host ''
}

if ($DryRun) { exit 0 }

Write-Host ('release: OK  ' + $zipPath + '  sha256=' + $zipSha)
if ($pcOut) {
    Write-Host ('release: PC installer (2nd attachment)  ' + $pcOut.FullName +
                '  bytes=' + $pcOut.Length + '  sha256=' + $pcOutSha)
}
exit 0
