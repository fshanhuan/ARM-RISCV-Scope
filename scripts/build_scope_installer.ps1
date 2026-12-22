# SPDX-License-Identifier: MIT
[CmdletBinding()]
param(
    [string] $Python = 'python',
    [string] $InnoCompiler,
    [string] $BuildDir = 'artifacts\windows-build',
    [string] $OutDir = 'dist'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Push-Location -LiteralPath $root

function Invoke-Checked {
    param([string] $Program, [string[]] $Arguments)
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program exited with code $LASTEXITCODE" }
}

function Get-BuildFile {
    param([string] $Path, [string] $Url, [string] $Sha256)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        Invoke-Checked 'curl.exe' @('--fail', '--location', '--silent', '--show-error',
                                  '--max-time', '45', '--retry', '3', '--retry-all-errors',
                                  '--output', "$Path.download", $Url)
        if ($Sha256 -and (Get-FileHash -LiteralPath "$Path.download").Hash -ne $Sha256) {
            throw "Download checksum mismatch for $Url"
        }
        Move-Item -LiteralPath "$Path.download" -Destination $Path
    }
    if ($Sha256 -and (Get-FileHash -LiteralPath $Path).Hash -ne $Sha256) {
        throw "Cached file checksum mismatch for $Path"
    }
}

try {
    if (-not $InnoCompiler) {
        $onPath = Get-Command ISCC.exe -ErrorAction SilentlyContinue
        $candidates = @(
            $onPath.Source
            "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
            "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
            "$env:ProgramFiles\Inno Setup 6\ISCC.exe"
        )
        $InnoCompiler = $candidates | Where-Object {
            $_ -and (Test-Path -LiteralPath $_ -PathType Leaf)
        } | Select-Object -First 1
    }
    # Inno Setup 6.7.x 去哪拿（2026-03 起官方下载搬到 GitHub immutable release，
    # files.jrsoftware.org/is/6/ 只剩 .issig 签名文件，直接下 .exe 会 404）：
    #   https://github.com/jrsoftware/issrc/releases/download/is-6_7_3/innosetup-6.7.3.exe
    #   sha256 = 9C73C3BAE7ED48D44112A0F48E66742C00090BDB5BEF71D9D3C056C66E97B732（10,592,232 B）
    # 静默装到当前用户（不要管理员/UAC）：
    #   innosetup-6.7.3.exe /VERYSILENT /CURRENTUSER /NORESTART /SUPPRESSMSGBOXES
    if (-not $InnoCompiler) { throw 'Install Inno Setup 6.7 or provide -InnoCompiler.' }

    $build = (New-Item -ItemType Directory -Path $BuildDir -Force).FullName
    $release = (New-Item -ItemType Directory -Path $OutDir -Force).FullName
    $packaging = Join-Path $root 'tools\windows'
    $venv = Join-Path $build 'venv'
    $py = Join-Path $venv 'Scripts\python.exe'
    if (-not (Test-Path -LiteralPath $py)) {
        Invoke-Checked $Python @('-m', 'venv', $venv)
    }
    # Windows PowerShell 5.1 会把原生命令参数里的双引号吃掉（`== "win32"` 会变成
    # `== win32`，Python 报 NameError），所以 Python 代码里的字符串一律用**单引号**
    # （在外层单引号字符串里写成两个单引号）。
    Invoke-Checked $py @('-c', 'import sys, sysconfig; assert sys.platform == ''win32'' and sysconfig.get_platform() == ''win-amd64'' and sys.version_info[:2] == (3, 12), ''Use Windows x64 Python 3.12''')
    Invoke-Checked $py @('-m', 'pip', 'install', '--disable-pip-version-check',
                         '-r', (Join-Path $packaging 'requirements.txt'))

    $version = (& $py -c 'import sys; sys.path.insert(0, ''tools''); from scope_desktop import APP_VERSION; print(APP_VERSION)').Trim()
    if ($LASTEXITCODE -ne 0 -or $version -notmatch '^\d+\.\d+\.\d+$') {
        throw 'Cannot read APP_VERSION from scope_desktop.py.'
    }
    $icon = Join-Path $packaging 'ees331.ico'
    $assets = Join-Path $root 'tools\assets'
    $appDist = Join-Path $build 'pyinstaller-dist'
    Invoke-Checked $py @('-m', 'PyInstaller', '--noconfirm', '--onedir', '--windowed', '--noupx',
                         '--name', 'EES331-Scope', '--icon', $icon, '--add-data', "$icon;windows", '--add-data', "$assets;assets",
                         '--exclude-module', 'PyQt5', '--exclude-module', 'PyQt6',
                         '--exclude-module', 'PySide2', '--distpath', $appDist,
                         '--workpath', (Join-Path $build 'pyinstaller-work'), '--specpath', $build,
                         (Join-Path $root 'tools\scope_desktop.py'))

    $messages = Join-Path $build 'ChineseSimplified.isl'
    Get-BuildFile $messages 'https://raw.githubusercontent.com/jrsoftware/issrc/is-6_7_3/Files/Languages/Unofficial/ChineseSimplified.isl' '7D544B9BB1D142CFA11F2E5D3CC8ABE2E55F8E066C5124E3772675AA236E1278'
    Get-BuildFile (Join-Path $build 'GPL-3.0.txt') 'https://raw.githubusercontent.com/qt/qtbase/v6.8.3/LICENSES/GPL-3.0-only.txt' '8CEB4B9EE5ADEDDE47B31E975C1D90C73AD27B6B165A1DCD80C7C545EB65B903'
    Get-BuildFile (Join-Path $build 'LGPL-3.0.txt') 'https://raw.githubusercontent.com/qt/qtbase/v6.8.3/LICENSES/LGPL-3.0-only.txt' 'DA7EABB7BAFDF7D3AE5E9F223AA5BDC1EECE45AC569DC21B3B037520B4464768'
    Get-BuildFile (Join-Path $build 'pySerial.txt') 'https://raw.githubusercontent.com/pyserial/pyserial/v3.5/LICENSE.txt' 'F91CB9813DE6A5B142B8F7F2DEDE630B5134160AEDAEAF55F4D6A7E2593CA3F3'

    $appDir = Join-Path $appDist 'EES331-Scope'
    $licenses = (New-Item -ItemType Directory -Force -Path (Join-Path $appDir 'licenses')).FullName
    $basePython = (& $py -c 'import sys; print(sys.base_prefix)').Trim()
    $site = Join-Path $venv 'Lib\site-packages'
    $notices = @{
        'EES331-MIT.txt' = (Join-Path $root 'LICENSES\MIT.txt')
        'Python.txt' = (Join-Path $basePython 'LICENSE.txt')
        'NumPy.txt' = (Join-Path $site 'numpy-2.2.6.dist-info\LICENSE.txt')
        'pyqtgraph.txt' = (Join-Path $site 'pyqtgraph-0.14.0.dist-info\licenses\LICENSE.txt')
        'colorama.txt' = (Join-Path $site 'colorama-0.4.6.dist-info\licenses\LICENSE.txt')
        'PyInstaller.txt' = (Join-Path $site 'pyinstaller-6.22.0.dist-info\licenses\COPYING.txt')
        'pySerial.txt' = (Join-Path $build 'pySerial.txt')
        'GPL-3.0.txt' = (Join-Path $build 'GPL-3.0.txt')
        'LGPL-3.0.txt' = (Join-Path $build 'LGPL-3.0.txt')
        'ThirdParty.txt' = (Join-Path $packaging 'ThirdParty.txt')
    }
    foreach ($notice in $notices.GetEnumerator()) {
        Copy-Item -LiteralPath $notice.Value -Destination (Join-Path $licenses $notice.Key)
    }
    $guide = [System.IO.File]::ReadAllText((Join-Path $packaging 'UserGuide.txt'))
    [System.IO.File]::WriteAllText((Join-Path $appDir 'UserGuide.txt'), $guide,
                                  [System.Text.UTF8Encoding]::new($true))

    Invoke-Checked $InnoCompiler @('/Qp', "/DAppVersion=$version", "/DAppDir=$appDir",
                                   "/DReleaseDir=$release", "/DChineseMessages=$messages",
                                   (Join-Path $packaging 'scope.iss'))
    $setup = Join-Path $release "EES331-Scope-Setup-$version-x64.exe"
    $digest = (Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash.ToLowerInvariant()
    [System.IO.File]::WriteAllText("$setup.sha256", "$digest  $([System.IO.Path]::GetFileName($setup))`n")
    Write-Host "Installer: $setup"
    Write-Host "SHA256:    $digest"
} finally {
    Pop-Location
}
