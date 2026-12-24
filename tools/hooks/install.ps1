# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Install the handuPHASE pre-commit hook into this clone (Windows).

.DESCRIPTION
    Writes a small shim to the clone's hooks directory that runs tools/hooks/pre-commit from the
    working tree (Git for Windows runs hooks with its bundled sh). An existing pre-commit hook
    that is not the shim is kept unless -Force is given.

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools/hooks/install.ps1
#>
[CmdletBinding()]
param(
    [switch] $Force
)

Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'

$root = (& git rev-parse --show-toplevel)
if ($LASTEXITCODE -ne 0 -or -not $root) {
    Write-Host 'install: not inside a git clone'
    exit 2
}
Push-Location -LiteralPath $root
try {
    $hooksDir = (& git rev-parse --git-path hooks)
    if ($LASTEXITCODE -ne 0 -or -not $hooksDir) {
        Write-Host 'install: cannot find the hooks directory'
        exit 2
    }
    $hooksDir = [System.IO.Path]::GetFullPath((Join-Path $root $hooksDir))
    $target = Join-Path $hooksDir 'pre-commit'
    $marker = 'handuPHASE pre-commit shim'

    if ((Test-Path -LiteralPath $target) -and -not $Force) {
        $existing = Get-Content -LiteralPath $target -Raw
        if ($existing -notmatch [regex]::Escape($marker)) {
            Write-Host "install: $target already exists and is not the handuPHASE shim; rerun with -Force to replace it"
            exit 1
        }
    }

    New-Item -ItemType Directory -Force -Path $hooksDir | Out-Null
    $shim = "#!/bin/sh`n# $marker (installed by tools/hooks/install.ps1)`nroot=`$(git rev-parse --show-toplevel) || exit 2`nexec sh `"`$root/tools/hooks/pre-commit`" `"`$@`"`n"
    # LF line endings and no byte-order mark, so that sh can run the file.
    [System.IO.File]::WriteAllText($target, $shim, (New-Object System.Text.UTF8Encoding($false)))
    Write-Host "install: pre-commit hook installed at $target"
    exit 0
} finally {
    Pop-Location
}
