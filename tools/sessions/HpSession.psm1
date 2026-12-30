# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Shared helpers for the guided measurement sessions in tools/sessions (Windows PowerShell 5.1).

.DESCRIPTION
    Prompts, the output folder, the power plan (the only system setting a session changes, and
    always restored), running native programs without PowerShell turning their standard error
    into errors, and small checks. Native programs are started through
    System.Diagnostics.Process, so that "$ErrorActionPreference = 'Stop'" never throws a
    NativeCommandError, and so that environment variables (QT_SCALE_FACTOR) can be set for the
    child process only.
#>

Set-StrictMode -Version 3.0

$script:AssumeYes = $false

# Power plans that ship with Windows.
$script:HighPerformanceGuid = '8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c'
$script:BalancedGuid = '381b4222-f694-41f0-9685-ff5bb260df2e'

function Set-HpAssumeYes {
    <# Answer "yes" to every question (for dry runs of the scripts, not for real sessions). #>
    param([bool]$Value)
    $script:AssumeYes = $Value
}

function Write-HpStep {
    param([Parameter(Mandatory)][string]$Text)
    Write-Host ''
    Write-Host "== $Text" -ForegroundColor Cyan
}

function Write-HpNote {
    param([Parameter(Mandatory)][string]$Text)
    Write-Host "   $Text"
}

function Write-HpWarn {
    param([Parameter(Mandatory)][string]$Text)
    Write-Host "   WARNING: $Text" -ForegroundColor Yellow
}

function Confirm-HpStep {
    <#
    Asks "Proceed? [y]es / [s]kip / [q]uit". Returns $true for yes, $false for skip; throws
    "aborted by the person running the session" for quit. With Set-HpAssumeYes it returns $true.
    #>
    param([Parameter(Mandatory)][string]$Question)
    if ($script:AssumeYes) {
        Write-Host "   $Question [y/s/q] y (assumed)"
        return $true
    }
    while ($true) {
        $answer = Read-Host "   $Question [y]es / [s]kip / [q]uit"
        if ($null -eq $answer) { throw 'no answer (end of input)' }
        switch -Regex ($answer.Trim()) {
            '^(y|yes)$' { return $true }
            '^(s|skip|n|no)$' { return $false }
            '^(q|quit)$' { throw 'aborted by the person running the session' }
        }
    }
}

function Read-HpYesNo {
    <# A plain yes/no question; returns $true or $false. With Set-HpAssumeYes it returns $Default. #>
    param([Parameter(Mandatory)][string]$Question, [bool]$Default = $true)
    if ($script:AssumeYes) {
        Write-Host "   $Question [y/n] $(if ($Default) { 'y' } else { 'n' }) (assumed)"
        return $Default
    }
    while ($true) {
        $answer = Read-Host "   $Question [y/n]"
        if ($null -eq $answer) { throw 'no answer (end of input)' }
        switch -Regex ($answer.Trim()) {
            '^(y|yes)$' { return $true }
            '^(n|no)$' { return $false }
        }
    }
}

function Read-HpText {
    param([Parameter(Mandatory)][string]$Question, [string]$Default = '')
    if ($script:AssumeYes) {
        Write-Host "   $Question $Default (assumed)"
        return $Default
    }
    $answer = Read-Host "   $Question"
    if ($null -eq $answer) { throw 'no answer (end of input)' }
    return $answer
}

function Wait-HpEnter {
    param([Parameter(Mandatory)][string]$Text)
    if ($script:AssumeYes) {
        Write-Host "   $Text (continuing)"
        return
    }
    if ($null -eq (Read-Host "   $Text Press Enter when done")) { throw 'no answer (end of input)' }
}

function New-HpOutDir {
    <# Creates the output folder: -Out if given, else .\<Prefix>-yyyyMMdd-HHmmss. Returns its full path. #>
    param([string]$Out, [Parameter(Mandatory)][string]$Prefix)
    if ([string]::IsNullOrWhiteSpace($Out)) {
        $Out = Join-Path (Get-Location).Path ("{0}-{1}" -f $Prefix, (Get-Date -Format 'yyyyMMdd-HHmmss'))
    }
    if (-not (Test-Path -LiteralPath $Out)) {
        [void](New-Item -ItemType Directory -Path $Out)
    }
    return (Resolve-Path -LiteralPath $Out).Path
}

function ConvertTo-HpArgument {
    <# Quotes one argument by the rules of CommandLineToArgvW / the MSVC runtime. #>
    param([AllowEmptyString()][string]$Value)
    if ($Value -ne '' -and $Value -notmatch '[\s"]') {
        return $Value
    }
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.Append('"')
    $backslashes = 0
    foreach ($c in $Value.ToCharArray()) {
        if ($c -eq '\') {
            $backslashes++
        } elseif ($c -eq '"') {
            [void]$sb.Append([char]'\', 2 * $backslashes + 1)
            [void]$sb.Append('"')
            $backslashes = 0
        } else {
            if ($backslashes -gt 0) { [void]$sb.Append([char]'\', $backslashes) }
            [void]$sb.Append($c)
            $backslashes = 0
        }
    }
    if ($backslashes -gt 0) { [void]$sb.Append([char]'\', 2 * $backslashes) }
    [void]$sb.Append('"')
    return $sb.ToString()
}

function New-HpStartInfo {
    param(
        [Parameter(Mandatory)][string]$FilePath,
        [string[]]$Arguments = @(),
        [hashtable]$Environment = @{},
        [switch]$RedirectOutput,
        [switch]$RedirectInput
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $FilePath
    $psi.Arguments = (($Arguments | ForEach-Object { ConvertTo-HpArgument $_ }) -join ' ')
    $psi.UseShellExecute = $false
    $psi.WorkingDirectory = (Get-Location).Path
    foreach ($key in $Environment.Keys) {
        # Only the child process sees these.
        $psi.EnvironmentVariables[$key] = [string]$Environment[$key]
    }
    if ($RedirectOutput) {
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
    }
    if ($RedirectInput) {
        $psi.RedirectStandardInput = $true
    }
    return $psi
}

function Invoke-HpProcess {
    <#
    Runs a program to completion and returns @{ ExitCode; StdOut; StdErr }. Standard output and
    error are captured (and written to -LogFile if given); nothing is thrown for a non-zero exit
    code or for output on standard error.
    #>
    param(
        [Parameter(Mandatory)][string]$FilePath,
        [string[]]$Arguments = @(),
        [hashtable]$Environment = @{},
        [string]$LogFile,
        [int]$TimeoutSeconds = 0
    )
    $psi = New-HpStartInfo -FilePath $FilePath -Arguments $Arguments -Environment $Environment -RedirectOutput
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    try {
        [void]$p.Start()
        $outTask = $p.StandardOutput.ReadToEndAsync()
        $errTask = $p.StandardError.ReadToEndAsync()
        if ($TimeoutSeconds -gt 0) {
            if (-not $p.WaitForExit($TimeoutSeconds * 1000)) {
                try { $p.Kill() } catch { }
                $p.WaitForExit()
            }
        } else {
            $p.WaitForExit()
        }
        $p.WaitForExit() # flushes the asynchronous reads
        $result = [pscustomobject]@{ ExitCode = $p.ExitCode; StdOut = $outTask.Result; StdErr = $errTask.Result }
    } finally {
        $p.Dispose()
    }
    if ($LogFile) {
        $text = "> $FilePath $($psi.Arguments)`r`n$($result.StdOut)"
        if ($result.StdErr) { $text += "--- stderr ---`r`n$($result.StdErr)" }
        $text += "--- exit code $($result.ExitCode) ---`r`n"
        Add-Content -LiteralPath $LogFile -Value $text -Encoding UTF8
    }
    return $result
}

function Start-HpProcess {
    <# Starts a program and returns the Process object (not waited for). #>
    param(
        [Parameter(Mandatory)][string]$FilePath,
        [string[]]$Arguments = @(),
        [hashtable]$Environment = @{},
        [switch]$RedirectInput
    )
    $psi = New-HpStartInfo -FilePath $FilePath -Arguments $Arguments -Environment $Environment -RedirectInput:$RedirectInput
    return [System.Diagnostics.Process]::Start($psi)
}

function Test-HpElevated {
    $id = [System.Security.Principal.WindowsIdentity]::GetCurrent()
    return (New-Object System.Security.Principal.WindowsPrincipal($id)).IsInRole(
        [System.Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Test-HpPe64 {
    <# True if the file is a PE image for x64 (machine 0x8664). #>
    param([Parameter(Mandatory)][string]$Path)
    $fs = [System.IO.File]::OpenRead($Path)
    try {
        $br = New-Object System.IO.BinaryReader($fs)
        if ($br.ReadUInt16() -ne 0x5A4D) { return $false }
        $fs.Position = 0x3C
        $pe = $br.ReadInt32()
        $fs.Position = $pe
        if ($br.ReadUInt32() -ne 0x00004550) { return $false }
        return ($br.ReadUInt16() -eq 0x8664)
    } finally {
        $fs.Dispose()
    }
}

function Resolve-HpExecutable {
    <# Resolves and checks an executable path; throws with a clear message if it is not usable. #>
    param([Parameter(Mandatory)][string]$Path, [Parameter(Mandatory)][string]$What)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "$What not found: $Path"
    }
    $full = (Resolve-Path -LiteralPath $Path).Path
    if (-not (Test-HpPe64 -Path $full)) {
        throw "$What is not a 64-bit (x64) Windows program: $full"
    }
    return $full
}

function Get-HpPowerPlan {
    <# Returns @{ Guid; Name } of the active power plan (read with powercfg, no admin needed). #>
    $r = Invoke-HpProcess -FilePath 'powercfg.exe' -Arguments @('/getactivescheme')
    if ($r.ExitCode -eq 0 -and $r.StdOut -match '([0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})\s*\(([^)]*)\)') {
        return [pscustomobject]@{ Guid = $Matches[1].ToLowerInvariant(); Name = $Matches[2] }
    }
    return [pscustomobject]@{ Guid = ''; Name = 'unknown' }
}

function Set-HpPowerPlan {
    param([Parameter(Mandatory)][string]$Guid)
    $r = Invoke-HpProcess -FilePath 'powercfg.exe' -Arguments @('/setactive', $Guid)
    return ($r.ExitCode -eq 0)
}

function Enter-HpHighPerformance {
    <#
    Switches to the High performance plan and returns the plan GUID to restore afterwards: the
    plan that was active, or Balanced if High performance was already active. Pass the result
    to Exit-HpHighPerformance in a finally block, before anything else in it.
    #>
    $before = Get-HpPowerPlan
    $restore = $before.Guid
    if ($restore -eq '' -or $restore -eq $script:HighPerformanceGuid) {
        $restore = $script:BalancedGuid
    }
    Write-HpNote "power plan now: $($before.Name) ($($before.Guid)); switching to High performance"
    if (-not (Set-HpPowerPlan -Guid $script:HighPerformanceGuid)) {
        Write-HpWarn 'could not switch to High performance (is the plan present? "powercfg /list")'
    }
    return $restore
}

function Exit-HpHighPerformance {
    param([string]$Restore)
    if ([string]::IsNullOrEmpty($Restore)) { return }
    if (Set-HpPowerPlan -Guid $Restore) {
        Write-Host "   power plan restored: $Restore"
    } else {
        Write-Host "   WARNING: could not restore the power plan $Restore; run: powercfg /setactive $Restore" -ForegroundColor Yellow
    }
}

function Get-HpHighPerformanceGuid { return '8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c' }

function Get-HpFreeBytes {
    param([Parameter(Mandatory)][string]$Path)
    $root = [System.IO.Path]::GetPathRoot((Resolve-Path -LiteralPath $Path).Path)
    return (New-Object System.IO.DriveInfo($root)).AvailableFreeSpace
}

function Get-HpRepoRoot {
    <# The repository this script folder belongs to (tools/sessions -> ../..). #>
    return (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
}

function Get-HpCommit {
    param([string]$Repo = (Get-HpRepoRoot))
    $r = Invoke-HpProcess -FilePath 'git.exe' -Arguments @('-C', $Repo, 'rev-parse', 'HEAD')
    if ($r.ExitCode -ne 0) { return 'unknown' }
    return $r.StdOut.Trim()
}

function Invoke-HpRigCheck {
    <#
    Runs rig-check.ps1 into <Out>\rig, in its own PowerShell process on this console, and
    returns $true if the rig is prepared. If it is not, asks whether to go on (the results are
    then not evidence). -Arguments: more rig-check parameters (a value of $true is a switch).
    #>
    param([Parameter(Mandatory)][string]$Out, [hashtable]$Arguments = @{})
    $rigOut = Join-Path $Out 'rig'
    $argv = @('-NoProfile', '-File', (Join-Path $PSScriptRoot 'rig-check.ps1'), '-Out', $rigOut, '-PlanSetLater')
    if ($script:AssumeYes) { $argv += '-Yes' }
    foreach ($k in $Arguments.Keys) {
        $v = $Arguments[$k]
        if ($v -is [bool] -or $v -is [switch]) {
            if ($v) { $argv += "-$k" }
        } else {
            $argv += @("-$k", [string]$v)
        }
    }
    $shell = (Get-Process -Id $PID).Path
    $p = Start-HpProcess -FilePath $shell -Arguments $argv
    try {
        $p.WaitForExit()
        $code = $p.ExitCode
    } finally {
        $p.Dispose()
    }
    $prepared = ($code -eq 0)
    if (-not $prepared) {
        Write-HpWarn "the rig is not prepared (see $rigOut\rig.txt); results of this session are not evidence"
        if (-not (Confirm-HpStep 'Continue anyway?')) {
            throw 'stopped: the rig is not prepared'
        }
    }
    return $prepared
}

Export-ModuleMember -Function *-Hp*
