<#
.SYNOPSIS
    构建并发布 托盘我的笔记 到 D:\syn\tools\TrayNote

.DESCRIPTION
    1. 用 CMake 构建 Release（默认执行，可用 -SkipBuild 跳过）
    2. 把构建产物同步到项目 dist 目录
    3. 把 dist\TrayNote.exe 复制到 D:\syn\tools\TrayNote\dist\

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\发布.ps1

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\发布.ps1 -SkipBuild
#>
[CmdletBinding()]
param(
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'

$AppName     = 'TrayNote'
$ExeName     = 'TrayNote.exe'
$ProjectRoot = $PSScriptRoot
$BuildDir    = Join-Path $ProjectRoot 'build'
$BuildExe    = Join-Path $BuildDir "Release\$ExeName"
$DistExe     = Join-Path $ProjectRoot "dist\$ExeName"
$TargetDir   = Join-Path 'D:\syn\tools' $AppName
$TargetDist  = Join-Path $TargetDir 'dist'

function Write-Step([string]$Message) {
    Write-Host "==> $Message" -ForegroundColor Cyan
}

function Find-CMake {
    $cmd = Get-Command cmake -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $bundled = Get-ChildItem 'C:\Program Files\Microsoft Visual Studio\*\*\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe' -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending | Select-Object -First 1
    if ($bundled) { return $bundled.FullName }
    throw '未找到 cmake：请安装 CMake 或 Visual Studio（含 C++ 桌面开发工作负载）'
}

if (-not $SkipBuild) {
    Write-Step '构建 Release'
    # 清掉小写代理变量，避免 MSVC 报 MSB6001（HTTPS_PROXY 关键字重复）
    foreach ($name in 'https_proxy', 'http_proxy', 'all_proxy', 'no_proxy') {
        Remove-Item -Path "Env:$name" -ErrorAction SilentlyContinue
    }

    $cmake = Find-CMake
    if (-not (Test-Path -LiteralPath (Join-Path $BuildDir 'CMakeCache.txt'))) {
        & $cmake -S $ProjectRoot -B $BuildDir -G 'Visual Studio 18 2026' -A x64
        if ($LASTEXITCODE -ne 0) { throw 'cmake 配置失败' }
    }
    & $cmake --build $BuildDir --config Release
    if ($LASTEXITCODE -ne 0) { throw '构建失败' }

    if (-not (Test-Path -LiteralPath $BuildExe)) { throw "未找到构建产物：$BuildExe" }
    New-Item -ItemType Directory -Path (Split-Path -Parent $DistExe) -Force | Out-Null
    Copy-Item -LiteralPath $BuildExe -Destination $DistExe -Force
} elseif (-not (Test-Path -LiteralPath $DistExe)) {
    throw "dist 目录里没有 $ExeName，且指定了 -SkipBuild，无法发布"
}

Write-Step "发布到 $TargetDist"
New-Item -ItemType Directory -Path $TargetDist -Force | Out-Null
Copy-Item -LiteralPath $DistExe -Destination (Join-Path $TargetDist $ExeName) -Force

$published = Get-Item -LiteralPath (Join-Path $TargetDist $ExeName)
$hash = (Get-FileHash -LiteralPath $published.FullName -Algorithm SHA256).Hash.Substring(0, 16)
Write-Host "完成：$($published.FullName)" -ForegroundColor Green
Write-Host ('  {0:N1} KB  {1:yyyy-MM-dd HH:mm:ss}  SHA256 {2}...' -f ($published.Length / 1KB), $published.LastWriteTime, $hash)
