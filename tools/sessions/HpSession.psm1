# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Shared helpers for the guided measurement sessions in tools/sessions (Windows PowerShell 5.1).

.DESCRIPTION
    Prompts, the output folder, the power plan (the only system setting a session changes: it
    switches to High performance and restores exactly the plan that was active), running native programs without PowerShell turning their standard error
    into errors, and small checks. Native programs are started through
    System.Diagnostics.Process, so that "$ErrorActionPreference = 'Stop'" never throws a
    NativeCommandError, and so that environment variables (QT_SCALE_FACTOR) can be set for the
    child process only.
#>

Set-StrictMode -Version 3.0

$script:AssumeYes = $false
# Answers given up front by run-all.ps1 (HP_SESSION_ANSWERS names a JSON file), and the scripted
# test mode (-AutoAnswer, or "scripted": true in the answers file).
$script:Answers = $null
$script:Scripted = $false

# The High performance plan that ships with Windows.
$script:HighPerformanceGuid = '8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c'

function Set-HpAssumeYes {
    <# Answer "yes" to every question (for dry runs of the scripts, not for real sessions). #>
    param([bool]$Value)
    $script:AssumeYes = $Value
}

function Initialize-HpAnswers {
    <#
    Reads the answers file named by HP_SESSION_ANSWERS, if the variable is set. run-all.ps1 sets
    it for its child sessions only, so that they ask nothing it has already asked. With answers:
    routine "go ahead with this step?" questions (Confirm-HpStep without -Key) are answered yes;
    a question with a -Key takes the answer of that key; every other question (hands-on steps:
    unplug now, what did the screen reader say) is still asked. Answers never make a result
    count as prepared: rig-check still judges every check it can read.
    #>
    $path = $env:HP_SESSION_ANSWERS
    if ([string]::IsNullOrWhiteSpace($path)) { return }
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "HP_SESSION_ANSWERS names a file that does not exist: $path"
    }
    $obj = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
    $h = @{}
    foreach ($p in $obj.PSObject.Properties) { $h[$p.Name] = $p.Value }
    $script:Answers = $h
    if ($h.ContainsKey('scripted') -and $h['scripted'] -eq $true) { $script:Scripted = $true }
}

function Test-HpAnswers {
    <# True when the session runs with answers given up front (HP_SESSION_ANSWERS). #>
    return ($null -ne $script:Answers)
}

function Get-HpAnswer {
    <# The up-front answer for -Key, or $null when there is none. #>
    param([Parameter(Mandatory)][string]$Key)
    if ($null -eq $script:Answers -or -not $script:Answers.ContainsKey($Key)) { return $null }
    return $script:Answers[$Key]
}

function Set-HpScripted {
    <#
    Scripted test mode (-AutoAnswer): every question, hands-on ones included, takes its default
    answer without waiting. For end-to-end tests of the scripts only; never evidence.
    #>
    param([bool]$Value)
    $script:Scripted = $Value
}

function Test-HpScripted { return $script:Scripted }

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
    With up-front answers (run-all): a question with -Key takes that answer; one without -Key is
    a routine step and is answered yes, except a -HandsOn question (the person may have to skip
    a hands-on step at the machine), which is still asked. In scripted mode it returns $true.
    #>
    param([Parameter(Mandatory)][string]$Question, [string]$Key, [switch]$HandsOn)
    if ($script:AssumeYes) {
        Write-Host "   $Question [y/s/q] y (assumed)"
        return $true
    }
    if ($null -ne $script:Answers) {
        if ($Key -and $script:Answers.ContainsKey($Key)) {
            $v = ($script:Answers[$Key] -eq $true)
            Write-Host "   $Question [y/s/q] $(if ($v) { 'y' } else { 's' }) (answered at the start of run-all)"
            return $v
        }
        if (-not $Key -and -not $HandsOn) {
            Write-Host "   $Question [y/s/q] y (routine step, answered by run-all)"
            return $true
        }
    }
    if ($script:Scripted) {
        Write-Host "   $Question [y/s/q] y (scripted)"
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
    <#
    A plain yes/no question; returns $true or $false. With Set-HpAssumeYes it returns $Default.
    With up-front answers: the answer of -Key if there is one; -Routine questions get $Default;
    any other question is still asked (hands-on and factual questions). Scripted: $Default.
    #>
    param([Parameter(Mandatory)][string]$Question, [bool]$Default = $true, [string]$Key, [switch]$Routine)
    if ($script:AssumeYes) {
        Write-Host "   $Question [y/n] $(if ($Default) { 'y' } else { 'n' }) (assumed)"
        return $Default
    }
    if ($null -ne $script:Answers) {
        if ($Key -and $script:Answers.ContainsKey($Key)) {
            $v = ($script:Answers[$Key] -eq $true)
            Write-Host "   $Question [y/n] $(if ($v) { 'y' } else { 'n' }) (answered at the start of run-all)"
            return $v
        }
        if ($Routine) {
            Write-Host "   $Question [y/n] $(if ($Default) { 'y' } else { 'n' }) (routine step, answered by run-all)"
            return $Default
        }
    }
    if ($script:Scripted) {
        Write-Host "   $Question [y/n] $(if ($Default) { 'y' } else { 'n' }) (scripted)"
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
    <# A free-text question. Up-front answer of -Key if there is one; scripted: $Default. #>
    param([Parameter(Mandatory)][string]$Question, [string]$Default = '', [string]$Key)
    if ($script:AssumeYes) {
        Write-Host "   $Question $Default (assumed)"
        return $Default
    }
    if ($null -ne $script:Answers -and $Key -and $script:Answers.ContainsKey($Key)) {
        $v = [string]$script:Answers[$Key]
        Write-Host "   $Question $v (answered at the start of run-all)"
        return $v
    }
    if ($script:Scripted) {
        Write-Host "   $Question $Default (scripted)"
        return $Default
    }
    $answer = Read-Host "   $Question"
    if ($null -eq $answer) { throw 'no answer (end of input)' }
    return $answer
}

function Wait-HpEnter {
    <# A hands-on step: always waits for Enter, also with up-front answers (not when scripted). #>
    param([Parameter(Mandatory)][string]$Text)
    if ($script:AssumeYes) {
        Write-Host "   $Text (continuing)"
        return
    }
    if ($script:Scripted) {
        Write-Host "   $Text (scripted: continuing)"
        return
    }
    if ($null -eq (Read-Host "   $Text Press Enter when done")) { throw 'no answer (end of input)' }
}

function Test-HpAnswerFromFile {
    <#
    True when the up-front answer of -Key came from an answers file written in advance
    (run-all -Answers), not typed at the machine at the start of run-all.
    #>
    param([Parameter(Mandatory)][string]$Key)
    $f = Get-HpAnswer 'answersFromFile'
    return ($null -ne $f -and @($f) -contains $Key)
}

# --- boots in which the application was started -------------------------------------------------
# One record per user, shared by every output folder and every mode (real, simulated, dry run),
# so that a test run cannot leave a warm boot that a real cold start would take for a cold one.

function Get-HpBootKey {
    <# The time of the last boot, UTC, as yyyy-MM-ddTHH:mm:ssZ. #>
    $os = Get-CimInstance Win32_OperatingSystem
    return $os.LastBootUpTime.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
}

function Get-HpAppBootsFile {
    return (Join-Path $env:LOCALAPPDATA 'handuPHASE-sessions\app-started-boots.txt')
}

function Add-HpAppStartedBoot {
    <#
    Records that handuphase is about to be started (or was started) in this boot, with -What
    saying by whom. Call it just before the application starts.
    #>
    param([Parameter(Mandatory)][string]$What)
    $file = Get-HpAppBootsFile
    $dir = Split-Path -Parent $file
    if (-not (Test-Path -LiteralPath $dir)) { [void](New-Item -ItemType Directory -Path $dir -Force) }
    $line = "{0}`t{1}`t{2}" -f (Get-HpBootKey), (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ'), ($What -replace '\s+', ' ')
    Add-Content -LiteralPath $file -Value $line -Encoding ASCII
}

function Get-HpAppStartedBoot {
    <#
    The first record of an application start in this boot ("<time> by <what>"), or $null when
    none is recorded.
    #>
    $file = Get-HpAppBootsFile
    if (-not (Test-Path -LiteralPath $file)) { return $null }
    $key = Get-HpBootKey
    foreach ($l in @(Get-Content -LiteralPath $file)) {
        $f = $l -split "`t"
        if ($f.Count -ge 3 -and $f[0] -eq $key) { return ('{0} by {1}' -f $f[1], $f[2]) }
    }
    return $null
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
        # Only the child process sees these. A value of $null removes the variable for the child.
        if ($null -eq $Environment[$key]) {
            $psi.EnvironmentVariables.Remove($key)
        } else {
            $psi.EnvironmentVariables[$key] = [string]$Environment[$key]
        }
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
        # The program's file name only, not its folder (which may be under a home folder).
        $text = "> $(Split-Path -Leaf $FilePath) $($psi.Arguments)`r`n$($result.StdOut)"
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
    Switches to the High performance plan and returns the GUID of the plan to restore
    afterwards, which is exactly the plan that was active. Returns $null, and changes nothing,
    when High performance is already active or the active plan cannot be read. Pass the result
    to Exit-HpHighPerformance in a finally block, before anything else in it.
    #>
    $before = Get-HpPowerPlan
    if ($before.Guid -eq $script:HighPerformanceGuid) {
        Write-HpNote "power plan: High performance is already active; nothing to switch or restore"
        return $null
    }
    if ($before.Guid -eq '') {
        Write-HpWarn 'the active power plan cannot be read; the session does not switch it (it could not restore it)'
        return $null
    }
    Write-HpNote "power plan now: $($before.Name) ($($before.Guid)); switching to High performance"
    if (-not (Set-HpPowerPlan -Guid $script:HighPerformanceGuid)) {
        Write-HpWarn 'could not switch to High performance (is the plan present? "powercfg /list")'
        # Make sure the plan is the one that was active, whatever powercfg did.
        if ((Get-HpPowerPlan).Guid -eq $before.Guid) { return $null }
    }
    return $before.Guid
}

function Test-HpHighPerformance {
    <# True if the High performance plan is active now. #>
    return ((Get-HpPowerPlan).Guid -eq $script:HighPerformanceGuid)
}

function Format-HpPowerPlan {
    <# "Name (GUID)" of the active plan, for summaries. #>
    $p = Get-HpPowerPlan
    return ('{0} ({1})' -f $p.Name, $(if ($p.Guid) { $p.Guid } else { 'unknown' }))
}

function ConvertTo-HpDisplayPath {
    <#
    A path for summaries: relative to the repository when it is inside it, otherwise only the
    file name, so that no home folder or account name is written.
    #>
    param([Parameter(Mandatory)][string]$Path)
    $repo = (Get-HpRepoRoot).TrimEnd('\') + '\'
    if ($Path.StartsWith($repo, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $Path.Substring($repo.Length).Replace('\', '/')
    }
    return ('{0} (outside the repository)' -f (Split-Path -Leaf $Path))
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

function Get-HpHighPerformanceGuid { return $script:HighPerformanceGuid }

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
    returns $true if the rig is prepared (every check met; a check that cannot be read makes it
    not prepared). If it is not, asks whether to go on (the results are then not evidence; with
    up-front answers, the answer "continueIfNotPrepared" decides).
    The power plan is recorded but judged by the session itself, during its runs
    (Test-HpHighPerformance). -Arguments: more rig-check parameters (a value of $true is a
    switch).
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
        if (-not (Confirm-HpStep 'Continue anyway?' -Key 'continueIfNotPrepared')) {
            throw 'stopped: the rig is not prepared'
        }
    }
    return $prepared
}

Initialize-HpAnswers

Export-ModuleMember -Function *-Hp*
