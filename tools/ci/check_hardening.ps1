# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Verify the hardening flags of Windows PE binaries with dumpbin /headers /loadconfig.

.DESCRIPTION
    For every given .exe or .dll (directories are searched recursively) this script checks:
      - DLL characteristics: High Entropy Virtual Addresses, Dynamic base, NX compatible,
        Control Flow Guard
      - extended DLL characteristics: CET compatible
      - load configuration: a non-zero Security Cookie (/GS), Guard Flags 'CF instrumented',
        and the Dependent Load Flag value (unless -NoDependentLoadFlag is given, for sanitizer
        builds whose run-time DLL is found through PATH)
      - no section is both writable and executable
    dumpbin is taken from -DumpbinPath, then PATH, then the newest Visual Studio installation
    found by vswhere.

    Exit codes: 0 all binaries pass, 1 findings, 2 usage or configuration error.

.EXAMPLE
    pwsh -NoProfile -File tools/ci/check_hardening.ps1 -Path out/build/win-msvc-release/tests/hp_core_tests.exe
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string[]] $Path,

    # Expected /DEPENDENTLOADFLAG value (hexadecimal, as set by HP_WIN_DEPENDENT_LOAD_FLAG).
    [string] $ExpectDependentLoadFlag = '0xA00',

    # Skip the Dependent Load Flag check (sanitizer builds).
    [switch] $NoDependentLoadFlag,

    [string] $DumpbinPath
)

Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'
$name = 'check_hardening'

function Find-Dumpbin {
    if ($DumpbinPath) {
        if (Test-Path -LiteralPath $DumpbinPath -PathType Leaf) { return $DumpbinPath }
        return $null
    }
    $onPath = Get-Command dumpbin -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($onPath) { return $onPath.Source }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { return $null }
    $installs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    foreach ($install in @($installs)) {
        if (-not $install) { continue }
        $candidate = Get-ChildItem -Path (Join-Path $install 'VC\Tools\MSVC') -Directory -ErrorAction SilentlyContinue |
            Sort-Object Name -Descending |
            ForEach-Object { Join-Path $_.FullName 'bin\Hostx64\x64\dumpbin.exe' } |
            Where-Object { Test-Path -LiteralPath $_ } |
            Select-Object -First 1
        if ($candidate) { return $candidate }
    }
    return $null
}

function ConvertFrom-Hex([string] $text) {
    $clean = $text.Trim()
    if ($clean -match '^0[xX]') { $clean = $clean.Substring(2) }
    return [Convert]::ToUInt64($clean, 16)
}

function Test-Binary([string] $dumpbin, [string] $file, [UInt64] $expectedFlag) {
    # stderr is not redirected: in Windows PowerShell 5.1 that turns native stderr lines into
    # terminating errors under ErrorActionPreference=Stop.
    $output = & $dumpbin /nologo /headers /loadconfig $file | Out-String
    if ($LASTEXITCODE -ne 0) {
        return @("${file}: dumpbin failed with exit code $LASTEXITCODE")
    }
    $findings = New-Object System.Collections.Generic.List[string]
    $opts = [System.Text.RegularExpressions.RegexOptions]::Multiline

    if (-not [regex]::IsMatch($output, '^\s*PE signature found\s*$', $opts)) {
        return @("${file}: not a PE image")
    }

    $characteristics = [ordered]@{
        'High Entropy Virtual Addresses' = '/HIGHENTROPYVA'
        'Dynamic base'                   = '/DYNAMICBASE'
        'NX compatible'                  = '/NXCOMPAT'
        'Control Flow Guard'             = '/guard:cf'
        'CET compatible'                 = '/CETCOMPAT'
    }
    foreach ($entry in $characteristics.GetEnumerator()) {
        $pattern = '^\s+' + [regex]::Escape($entry.Key) + '\s*$'
        if (-not [regex]::IsMatch($output, $pattern, $opts)) {
            $findings.Add("${file}: '$($entry.Key)' is not set (link with $($entry.Value))")
        }
    }

    $cookie = [regex]::Match($output, '^\s*([0-9A-Fa-f]+)\s+Security Cookie\s*$', $opts)
    if (-not $cookie.Success -or (ConvertFrom-Hex $cookie.Groups[1].Value) -eq 0) {
        $findings.Add("${file}: no security cookie in the load configuration (compile with /GS)")
    }

    if (-not [regex]::IsMatch($output, '^\s+CF instrumented\s*$', $opts)) {
        $findings.Add("${file}: Guard Flags do not include 'CF instrumented' (compile and link with /guard:cf)")
    }

    if (-not $NoDependentLoadFlag) {
        $flag = [regex]::Match($output, '^\s*([0-9A-Fa-f]+)\s+Dependent Load Flag\s*$', $opts)
        if (-not $flag.Success) {
            $findings.Add("${file}: no Dependent Load Flag in the load configuration (link with /DEPENDENTLOADFLAG)")
        } else {
            $actual = ConvertFrom-Hex $flag.Groups[1].Value
            if ($actual -ne $expectedFlag) {
                $findings.Add(("{0}: Dependent Load Flag is 0x{1:X}, expected 0x{2:X}" -f $file, $actual, $expectedFlag))
            }
        }
    }

    $sections = [regex]::Matches($output, '^\s*(\S+) name\s*$(?<body>(?:\r?\n(?!SECTION HEADER).*)*)', $opts)
    foreach ($section in $sections) {
        if ([regex]::IsMatch($section.Groups['body'].Value, '^\s+Execute\b.*\bWrite\s*$', $opts)) {
            $findings.Add("${file}: section $($section.Groups[1].Value) is both writable and executable")
        }
    }

    return $findings.ToArray()
}

try {
    $expected = [UInt64]0
    if (-not $NoDependentLoadFlag) { $expected = ConvertFrom-Hex $ExpectDependentLoadFlag }
} catch {
    Write-Host "${name}: -ExpectDependentLoadFlag '$ExpectDependentLoadFlag' is not a hexadecimal value"
    exit 2
}

$dumpbin = Find-Dumpbin
if (-not $dumpbin) {
    Write-Host "${name}: dumpbin not found (use -DumpbinPath, a developer prompt, or install the MSVC tools)"
    exit 2
}

$files = New-Object System.Collections.Generic.List[string]
foreach ($item in $Path) {
    if (Test-Path -LiteralPath $item -PathType Container) {
        # Filter on the extension explicitly: Windows PowerShell 5.1 ignores -Include together
        # with -LiteralPath, which would return every file in the tree.
        Get-ChildItem -LiteralPath $item -Recurse -File |
            Where-Object { ($_.Extension -eq '.exe' -or $_.Extension -eq '.dll') -and
                           $_.FullName -notmatch '[\\/](CMakeFiles|_deps)[\\/]' } |
            ForEach-Object { $files.Add($_.FullName) }
    } elseif (Test-Path -LiteralPath $item -PathType Leaf) {
        $files.Add((Resolve-Path -LiteralPath $item).Path)
    } else {
        Write-Host "${name}: $item does not exist"
        exit 2
    }
}
if ($files.Count -eq 0) {
    Write-Host "${name}: no .exe or .dll files found in: $($Path -join ', ')"
    exit 2
}

$loadFlagText = 'not checked'
if (-not $NoDependentLoadFlag) { $loadFlagText = ('0x{0:X}' -f $expected) }
Write-Host "${name}: using $dumpbin; expected Dependent Load Flag: $loadFlagText"

$total = 0
foreach ($file in $files) {
    $result = @(Test-Binary $dumpbin $file $expected)
    if ($result.Count -eq 0) {
        Write-Host "${name}: ${file}: ok"
    } else {
        foreach ($finding in $result) { Write-Host $finding }
    }
    $total += $result.Count
}

Write-Host "${name}: $($files.Count) binar$(if ($files.Count -eq 1) { 'y' } else { 'ies' }) checked, $total finding(s)"
if ($total -gt 0) { exit 1 }
exit 0
