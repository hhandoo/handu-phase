# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Load the x64 MSVC developer environment into the following GitHub Actions steps.

.DESCRIPTION
    Finds the newest Visual Studio installation with the x64 C++ tools through vswhere (which is
    preinstalled on GitHub-hosted Windows runners), runs its vcvars64.bat, and appends every
    environment variable that changed to the file named by GITHUB_ENV. No third-party action is
    needed. With -Clang the Visual Studio LLVM tools directory is put first on PATH, so the
    clang-cl that matches the installed MSVC libraries is used.

    Exit codes: 0 success, 2 configuration error.
#>
[CmdletBinding()]
param(
    [switch] $Clang
)

Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'
$name = 'export_msvc_env'

if (-not $env:GITHUB_ENV) {
    Write-Host "${name}: GITHUB_ENV is not set; this script is meant for GitHub Actions"
    exit 2
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    Write-Host "${name}: vswhere not found at $vswhere"
    exit 2
}
$install = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
    Select-Object -First 1
if (-not $install) {
    Write-Host "${name}: no Visual Studio installation with the x64 C++ tools was found"
    exit 2
}
$vcvars = Join-Path $install 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path -LiteralPath $vcvars)) {
    Write-Host "${name}: $vcvars not found"
    exit 2
}
Write-Host "${name}: using $install"

$before = @{}
Get-ChildItem env: | ForEach-Object { $before[$_.Name] = $_.Value }

$dump = & cmd.exe /d /s /c "`"$vcvars`" >nul && set"
if ($LASTEXITCODE -ne 0) {
    Write-Host "${name}: vcvars64.bat failed with exit code $LASTEXITCODE"
    exit 2
}

$after = @{}
foreach ($line in $dump) {
    $index = $line.IndexOf('=')
    if ($index -gt 0) { $after[$line.Substring(0, $index)] = $line.Substring($index + 1) }
}

if ($Clang) {
    $llvm = Join-Path $install 'VC\Tools\Llvm\x64\bin'
    if (-not (Test-Path -LiteralPath (Join-Path $llvm 'clang-cl.exe'))) {
        Write-Host "${name}: clang-cl not found in $llvm"
        exit 2
    }
    $pathKey = @($after.Keys | Where-Object { $_ -ieq 'PATH' })[0]
    $after[$pathKey] = "$llvm;$($after[$pathKey])"
}

$count = 0
foreach ($key in $after.Keys) {
    $value = $after[$key]
    if ($before.ContainsKey($key) -and $before[$key] -ceq $value) { continue }
    $delimiter = "EOF_" + [guid]::NewGuid().ToString('N')
    Add-Content -LiteralPath $env:GITHUB_ENV -Encoding utf8 -Value "$key<<$delimiter`n$value`n$delimiter"
    $count++
}
Write-Host "${name}: exported $count environment variable(s)"
exit 0
