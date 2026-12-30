# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Runs every owner's session on the reference machine with one command: all questions at the
    start, then rig check, cold start, the hands-on parts, UI frame times and timing.

.DESCRIPTION
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\sessions\run-all.ps1 [-Out DIR]

    1. Asks every question once, before anything runs: whether the branch is trusted, the
       by-hand confirmations that rig-check cannot read itself (found by a read-only
       "rig-check -QuestionsOnly" first), a note, whether to go on when the rig is not prepared,
       whether exclusive-mode tests are allowed (type YES), which hands-on parts to do in this
       sitting, and for cold start whether the application was started since this boot. Then
       it says how long each part takes and when you may walk away.
    2. Runs the stages in this order, each in its own PowerShell process with the session
       script of tools/sessions:
         rig               rig-check.ps1 (with the device probe), its record kept
         cold-start        cold-start-session.ps1, if this boot has no cold-start run and the
                           application was not started in it (other runs would warm the caches)
         recovery          device-recovery-session.ps1 (hands-on: unplug, replug, ...)
         screen-readers    screen-reader-session.ps1 (hands-on: listen and answer)
         -- "you can leave now" --
         ui                ui-frame-session.ps1
         timing-shared     timing-session.ps1 -Modes shared
         timing-exclusive  timing-session.ps1 -Modes exclusive, only if you typed YES
       A failing stage does not stop the others. Each session still writes its own rig.txt at
       its start, without asking anything: a result counts only with the record made at the
       start of its own session.
    3. Writes <Out>\run-all-state.json (every stage with its result, exit code, folder and time)
       and <Out>\RESULTS.md (one table of every stage with its key numbers, and the next
       action).

    The sessions ask nothing that was asked at the start: run-all writes the answers to
    <Out>\run-all-answers.json and names it in HP_SESSION_ANSWERS for its child processes only
    (see HpSession.psm1); the file is deleted at the end. Routine "go ahead with this step?"
    questions are answered yes. Hands-on questions (unplug now, what did the screen reader say)
    are still asked when you get there. The answers never make a result count as prepared:
    rig-check still judges every check it can read.

    HP_ALLOW_EXCLUSIVE_TEST=1 is set only after you type YES to the exclusive-mode question,
    and only for the child processes of the exclusive timing stage and of the device-recovery
    stage (its takeover steps). For every other child it is removed. An answers file given
    with -Answers cannot allow exclusive mode.

    Rerunning the same command resumes: the stages that are done are skipped and only what is
    left runs, for example the second and third cold-start runs after a reboot. That is why
    -Out defaults to a fixed folder, hp-sessions next to the repository folder
    (<repository>\..\hp-sessions; from a linked worktree, next to the main working tree, never
    inside the repository). The rig check runs at the start of every sitting.

    Every session that starts handuphase records this boot, whatever its output folder and also
    in a simulated or dry run, in one record per user
    (%LOCALAPPDATA%\handuPHASE-sessions\app-started-boots.txt). A real cold start is refused in
    a boot found there: run -Simulate or -Yes only when the next real cold start comes after a
    reboot anyway.

    The power plan is the only setting the sessions change; each session restores it itself.
    run-all also reads the plan before the first stage and restores it after every stage and
    at the end if a stage left it changed (for example a session that was killed), and also
    when Ctrl+C stops it. If a previous run-all was killed during a stage, the next one says so
    and restores the plan that was active before that stage.

    Exit code 0 when every stage that ran passed, 1 otherwise, 2 when nothing could start.

.PARAMETER Out
    Output folder for all sittings; default <repository>\..\hp-sessions (with -Simulate
    hp-sessions-simulate, with -Yes hp-sessions-dry-run), fixed so that a rerun resumes. From a
    linked worktree <repository> is the main working tree.
.PARAMETER Harness
    hp-timing-harness.exe; default <repository>\build\win-ui\src\tools\hp-timing-harness.exe.
.PARAMETER App
    handuphase.exe; default <repository>\build\win-ui\release-dry-run\package\handuphase.exe
    (the deployed package of the release dry run).
.PARAMETER Only
    Run just these stages (comma-separated), also when they are done (except a cold start with
    all its runs, which only -Redo starts again); the rig check always runs first. Names: rig,
    cold-start, recovery, screen-readers, ui, timing-shared, timing-exclusive, and the groups
    timing (both timing stages) and hands-on.
.PARAMETER Redo
    Run these stages again although they are done, together with whatever is left. -Redo
    cold-start moves the cold-start folder aside (cold-start-old-<time>) and starts the three
    boots again.
.PARAMETER Answers
    A JSON file with answers to the questions at the start, for unattended checks of this
    script; a question it does not answer is asked. Keys: trustedBranch, onAC, wifiOff,
    bluetoothOff (true/false), antivirus, rigNote (text), continueIfNotPrepared, recovery,
    screenReaders, secondOutputDevice, applicationStartedThisBoot, start (true/false). It
    cannot allow exclusive mode.
.PARAMETER Device
    Device id passed to the rig-check probe and the timing runs (default: the default output
    device).
.PARAMETER Simulate
    End-to-end test of the scripts, never evidence: rig-check -Simulate; timing on the
    simulated device, 1 run of 6 s; UI runs of 2 s at the three scales; one cold start with
    the boot check bypassed; device recovery on the simulated device (--device-session
    --simulate) and the screen-reader walk-through in their scripted -AutoAnswer mode, so that
    no one is needed.
    No exclusive mode. Everything is marked SIMULATED. It starts handuphase, so the boot is
    recorded as used and the next real cold start needs a reboot first.
.PARAMETER Yes
    Dry run without any question: the sessions run with -Yes (or -AutoAnswer), nothing is
    confirmed by hand, so the rig is never prepared and nothing is evidence. No exclusive mode.
    It is NOT short: the real lengths on the real device (3 x 10 min of shared timing, the six
    UI runs, a cold start, a scripted recovery session of a few minutes), and its cold start
    and UI runs use up the boot for a real cold start. Use -Simulate for a short test.
.PARAMETER TestStopAfter
    Test hook: throws after the named stage, to check that an interrupted run-all restores the
    power plan and keeps its state.
#>
[CmdletBinding()]
param(
    [string]$Out,
    [string]$Harness,
    [string]$App,
    [string[]]$Only = @(),
    [string[]]$Redo = @(),
    [string]$Answers,
    [string]$Device,
    [switch]$Simulate,
    [switch]$Yes,
    [string]$TestStopAfter
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3.0
Import-Module (Join-Path $PSScriptRoot 'HpSession.psm1') -DisableNameChecking -Force

$StageOrder = @('rig', 'cold-start', 'recovery', 'screen-readers', 'ui', 'timing-shared', 'timing-exclusive')
$StageTitle = @{
    'rig' = 'rig check'; 'cold-start' = 'cold start'; 'recovery' = 'device recovery'
    'screen-readers' = 'screen readers'; 'ui' = 'UI frame times'
    'timing-shared' = 'timing, shared mode'; 'timing-exclusive' = 'timing, exclusive mode'
}
$Groups = @{ 'timing' = @('timing-shared', 'timing-exclusive'); 'hands-on' = @('recovery', 'screen-readers'); 'all' = $StageOrder }
$DoneResults = @('PASS', 'FAIL', 'NOT PREPARED', 'FAIL (not prepared)', 'SIMULATED (pass)', 'SIMULATED (fail)', 'DRY RUN (pass)', 'DRY RUN (fail)')
$HighPerformance = Get-HpHighPerformanceGuid

# --- paths and mode -------------------------------------------------------------------------
$mode = $(if ($Simulate) { 'simulate' } elseif ($Yes) { 'dry-run' } else { 'real' })
$interactive = -not $Yes
$git = Invoke-HpProcess -FilePath 'git.exe' -Arguments @('-C', $PSScriptRoot, 'rev-parse', '--show-toplevel')
$repo = $(if ($git.ExitCode -eq 0 -and $git.StdOut.Trim()) { [System.IO.Path]::GetFullPath($git.StdOut.Trim()) } else { Get-HpRepoRoot })
# The main working tree (also when this script runs from a linked worktree inside it), for the
# default output folder, which must not land inside the repository.
$mainRepo = $repo
$common = Invoke-HpProcess -FilePath 'git.exe' -Arguments @('-C', $PSScriptRoot, 'rev-parse', '--path-format=absolute', '--git-common-dir')
if ($common.ExitCode -eq 0 -and $common.StdOut.Trim()) {
    $commonDir = [System.IO.Path]::GetFullPath($common.StdOut.Trim())
    if ((Split-Path -Leaf $commonDir) -eq '.git') { $mainRepo = Split-Path -Parent $commonDir }
}
if (-not $Harness) { $Harness = Join-Path $repo 'build\win-ui\src\tools\hp-timing-harness.exe' }
if (-not $App) { $App = Join-Path $repo 'build\win-ui\release-dry-run\package\handuphase.exe' }
$outGiven = -not [string]::IsNullOrWhiteSpace($Out)
if (-not $outGiven) {
    $Out = Join-Path (Split-Path -Parent $mainRepo) $(switch ($mode) { 'simulate' { 'hp-sessions-simulate' } 'dry-run' { 'hp-sessions-dry-run' } default { 'hp-sessions' } })
}
$Out = [System.IO.Path]::GetFullPath($Out)
$stateFile = Join-Path $Out 'run-all-state.json'
$resultsFile = Join-Path $Out 'RESULTS.md'
$answersFile = Join-Path $Out 'run-all-answers.json'
$shell = (Get-Process -Id $PID).Path

# The command to run again (on screen; RESULTS.md names no folder).
$again = 'powershell -NoProfile -ExecutionPolicy Bypass -File tools\sessions\run-all.ps1'
$againShown = $again + $(if ($outGiven) { " -Out `"$Out`"" } else { '' })
$againFile = $again + $(if ($outGiven) { ' -Out <this folder>' } else { '' })
if ($Simulate) { $againShown += ' -Simulate'; $againFile += ' -Simulate' }
if ($Yes) { $againShown += ' -Yes'; $againFile += ' -Yes' }

# Real (simulated) run parameters, used for the time estimates too.
$timingRuns = $(if ($Simulate) { 1 } else { 3 })
$timingMinutes = $(if ($Simulate) { 0.1 } else { 10 })
$uiSeconds = $(if ($Simulate) { 2 } else { 20 })
# Simulate uses all three scales too, so that the test passes several values to the session.
$uiScales = @('1.0', '1.5', '2.0')
$coldRuns = $(if ($Simulate) { 1 } else { 3 })

function Expand-StageList([string[]]$Names) {
    $set = New-Object System.Collections.Generic.List[string]
    foreach ($n in @($Names | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim().ToLowerInvariant() } | Where-Object { $_ })) {
        if ($Groups.ContainsKey($n)) {
            foreach ($g in $Groups[$n]) { if (-not $set.Contains($g)) { $set.Add($g) } }
        } elseif ($StageOrder -contains $n) {
            if (-not $set.Contains($n)) { $set.Add($n) }
        } else {
            throw "unknown stage '$n' (stages: $($StageOrder -join ', '); groups: timing, hands-on, all)"
        }
    }
    return , $set.ToArray()
}

function ConvertTo-HashData($o) {
    if ($null -eq $o) { return $null }
    if ($o -is [System.Management.Automation.PSCustomObject]) {
        $h = @{}
        foreach ($p in $o.PSObject.Properties) { $h[$p.Name] = ConvertTo-HashData $p.Value }
        return $h
    }
    if ($o -is [System.Collections.IEnumerable] -and $o -isnot [string]) {
        return , @($o | ForEach-Object { ConvertTo-HashData $_ })
    }
    return $o
}

function Read-State {
    if (Test-Path -LiteralPath $stateFile) {
        $s = ConvertTo-HashData (Get-Content -LiteralPath $stateFile -Raw | ConvertFrom-Json)
        if (-not $s.ContainsKey('stages') -or $null -eq $s['stages']) { $s['stages'] = @{} }
        if (-not $s.ContainsKey('appStartedBoots') -or $null -eq $s['appStartedBoots']) { $s['appStartedBoots'] = @() }
        if (-not $s.ContainsKey('inProgress')) { $s['inProgress'] = $null }
        return $s
    }
    return @{ format = 'handuPHASE-run-all-state'; version = 1; mode = $mode; stages = @{}; appStartedBoots = @(); inProgress = $null }
}

function Save-State {
    $tmp = "$stateFile.tmp"
    ConvertTo-Json -InputObject $script:state -Depth 10 | Set-Content -LiteralPath $tmp -Encoding UTF8
    Move-Item -LiteralPath $tmp -Destination $stateFile -Force
}

function Get-Stage([string]$Name) {
    if ($script:state.stages.ContainsKey($Name)) { return $script:state.stages[$Name] }
    return $null
}

function Test-StageDone([string]$Name) {
    $s = Get-Stage $Name
    return ($null -ne $s -and $DoneResults -contains [string]$s.result)
}

function Get-Stamp { return (Get-Date -Format 'yyyyMMdd-HHmmss') }
function Get-Utc { return (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ') }

function Get-Verdict([bool]$Ok, [bool]$Prepared) {
    $word = $(if ($Ok) { 'pass' } else { 'fail' })
    if ($script:mode -eq 'simulate') { return "SIMULATED ($word)" }
    if ($script:mode -eq 'dry-run') { return "DRY RUN ($word)" }
    if (-not $Ok) { return $(if ($Prepared) { 'FAIL' } else { 'FAIL (not prepared)' }) }
    return $(if ($Prepared) { 'PASS' } else { 'NOT PREPARED' })
}

function Restore-PlanIfChanged([string]$When) {
    if ([string]::IsNullOrEmpty($script:planAtStart.Guid)) { return }
    $now = Get-HpPowerPlan
    if ($now.Guid -ne '' -and $now.Guid -ne $script:planAtStart.Guid) {
        Write-HpWarn ("the power plan is {0} {1}; restoring {2} ({3})" -f $now.Name, $When, $script:planAtStart.Name, $script:planAtStart.Guid)
        Exit-HpHighPerformance -Restore $script:planAtStart.Guid
    }
}

# --- results of each stage, read from the session's own files ----------------------------------
function Read-RigResult([string]$Dir) {
    $file = Join-Path $Dir 'rig.txt'
    if (-not (Test-Path -LiteralPath $file)) { return @{ prepared = $false; numbers = 'no rig.txt written'; reasons = @() } }
    $lines = @(Get-Content -LiteralPath $file)
    $reasons = @($lines | Where-Object { $_ -like 'not prepared: *' } | ForEach-Object { $_.Substring(14) })
    $prepared = @($lines | Where-Object { $_ -eq 'prepared: yes' }).Count -gt 0
    return @{ prepared = $prepared; numbers = $(if ($prepared) { 'every check met' } else { 'not met: ' + ($reasons -join '; ') }); reasons = $reasons }
}

function Read-TimingResult([string]$Dir) {
    $file = Join-Path $Dir 'summary.txt'
    if (-not (Test-Path -LiteralPath $file)) { return @{ found = $false; prepared = $false; numbers = 'no summary.txt written' } }
    $lines = @(Get-Content -LiteralPath $file)
    $runs = New-Object System.Collections.Generic.List[string]
    foreach ($l in $lines) {
        if ($l -match '^((shared|exclusive)-run\d+): (PASS|FAIL|SKIPPED)') {
            $name = $Matches[1]; $v = $Matches[3]
            if ($l -match 'late starts (\d+), deadline misses (\d+)') {
                $runs.Add(('{0} {1}: late starts {2}, misses {3}' -f $name, $v, $Matches[1], $Matches[2]))
            } else {
                $runs.Add(('{0} {1}' -f $name, $v))
            }
        }
    }
    $prepared = @($lines | Where-Object { $_ -like 'session prepared: yes*' }).Count -gt 0
    $notes = @($lines | Where-Object { $_ -match '^(stopped|exclusive mode): ' -and $_ -notmatch '\(-Modes\)' })
    $text = $(if ($runs.Count -gt 0) { $runs -join '; ' } else { 'no runs' })
    if ($notes.Count -gt 0) { $text += ' (' + ($notes -join '; ') + ')' }
    return @{ found = $true; prepared = $prepared; numbers = $text }
}

function Read-UiResult([string]$Dir) {
    $csv = Join-Path $Dir 'summary.csv'
    $md = Join-Path $Dir 'summary.md'
    if (-not (Test-Path -LiteralPath $csv)) { return @{ found = $false; prepared = $false; numbers = 'no summary.csv written' } }
    $parts = New-Object System.Collections.Generic.List[string]
    foreach ($r in @(Import-Csv -LiteralPath $csv)) {
        if ($r.Ok -eq 'True') {
            $p99 = ($r.Work -split '/')[2].Trim()
            $parts.Add(('scale {0} {1}: work p99 {2} ms' -f $r.Scale, $r.Window, $p99))
        } else {
            $parts.Add(('scale {0} {1}: {2}' -f $r.Scale, $r.Window, $r.Note))
        }
    }
    $prepared = (Test-Path -LiteralPath $md) -and (@(Get-Content -LiteralPath $md | Where-Object { $_ -like 'Session prepared: yes*' }).Count -gt 0)
    return @{ found = $true; prepared = $prepared; numbers = $(if ($parts.Count -gt 0) { $parts -join '; ' } else { 'no runs' }) }
}

function Get-ColdRows {
    $file = Join-Path $script:coldDir $(if ($script:Simulate) { 'cold-start-simulated.csv' } else { 'cold-start-results.csv' })
    if (-not (Test-Path -LiteralPath $file)) { return , @() }
    return , @(Import-Csv -LiteralPath $file)
}

function Read-ColdResult {
    $rows = Get-ColdRows
    $parts = @($rows | ForEach-Object { 'boot {0}: {1} ms ({2}{3})' -f $_.run, $_.process_to_first_frame_ms, $_.result, $(if ($_.rig_prepared -ne 'yes') { ', not prepared' } else { '' }) })
    return @{
        rows = $rows
        prepared = (@($rows | Where-Object { $_.rig_prepared -ne 'yes' }).Count -eq 0)
        ok = (@($rows | Where-Object { $_.result -ne 'PASS' }).Count -eq 0)
        numbers = $(if ($parts.Count -gt 0) { ($parts -join '; ') + (" (goal under 1500 ms; {0} of {1} runs)" -f $rows.Count, $script:coldRuns) } else { "no run yet (0 of $($script:coldRuns))" })
    }
}

function Read-RecoveryResult([string]$Dir) {
    $file = Join-Path $Dir 'summary.txt'
    if (-not (Test-Path -LiteralPath $file)) { return @{ found = $false; prepared = $false; numbers = 'no summary.txt written' } }
    $lines = @(Get-Content -LiteralPath $file)
    $flags = @{}
    foreach ($l in $lines) { if ($l -match '^\s*FLAGGED (\S+) ') { $flags[$Matches[1]] = 1 + $(if ($flags.ContainsKey($Matches[1])) { $flags[$Matches[1]] } else { 0 }) } }
    $parts = New-Object System.Collections.Generic.List[string]
    foreach ($l in $lines) {
        if ($l -match '^(\S+): (\d+) step\(s\), \d+ with a loss, losses (\d+), recoveries (\d+), not running again at the end of the step (\d+)') {
            $step = $Matches[1]
            $parts.Add(('{0}: {1} step(s), losses {2}, recoveries {3}, not running again {4}, flagged {5}' -f $step, $Matches[2], $Matches[3], $Matches[4], $Matches[5], $(if ($flags.ContainsKey($step)) { $flags[$step] } else { 0 })))
        }
    }
    foreach ($l in $lines) { if ($l -like 'skipped: *' -or $l -eq 'no marked steps found' -or $l -eq 'no events file was written') { $parts.Add($l) } }
    $prepared = @($lines | Where-Object { $_ -like 'rig prepared: yes*' }).Count -gt 0
    return @{ found = $true; prepared = $prepared; numbers = $(if ($parts.Count -gt 0) { $parts -join '; ' } else { 'no steps' }) }
}

function Read-ScreenReaderResult([string]$Dir) {
    $file = Join-Path $Dir 'screen-reader-results.csv'
    if (-not (Test-Path -LiteralPath $file)) { return @{ found = $false; numbers = 'no results written' } }
    $rows = @(Import-Csv -LiteralPath $file)
    $parts = New-Object System.Collections.Generic.List[string]
    foreach ($g in ($rows | Group-Object reader)) {
        $notRun = @($g.Group | Where-Object { $_.correct -eq 'not run' })
        if ($notRun.Count -gt 0 -and $g.Count -eq $notRun.Count) { $parts.Add(('{0}: not run ({1})' -f $g.Name, $(if ($notRun[0].check -eq 'installed') { 'not installed' } else { $notRun[0].expected }))); continue }
        $yes = @($g.Group | Where-Object { $_.correct -eq 'y' }).Count
        $no = @($g.Group | Where-Object { $_.correct -eq 'n' }).Count
        $parts.Add(('{0}: {1} of {2} correct, {3} not correct' -f $g.Name, $yes, $g.Count, $no))
    }
    return @{ found = $true; numbers = $(if ($parts.Count -gt 0) { $parts -join '; ' } else { 'no checks recorded' }) }
}

# --- stage runner ---------------------------------------------------------------------------
$child = $null
function Stop-ChildTree($Process, [string]$Stage) {
    <# A child that did not end in time: stop it with everything it started (harness, app). #>
    $id = $null
    try { $id = $Process.Id } catch { }
    if ($null -ne $id) {
        $tk = Join-Path $env:SystemRoot 'System32\taskkill.exe'
        [void](Invoke-HpProcess -FilePath $tk -Arguments @('/PID', "$id", '/T', '/F') -TimeoutSeconds 30)
    }
    try { if (-not $Process.HasExited) { $Process.Kill() } } catch { }
    # A WPR trace is not a process of the tree: cancel the one a stopped timing session may have
    # left recording (an error when none is recording, which is ignored).
    if ($script:elevated -and $Stage -like 'timing-*') {
        $wpr = Get-Command 'wpr.exe' -ErrorAction SilentlyContinue
        if ($null -ne $wpr) {
            Write-HpWarn 'cancelling a WPR trace the stopped timing stage may have left recording (wpr -cancel)'
            [void](Invoke-HpProcess -FilePath $wpr.Source -Arguments @('-cancel') -TimeoutSeconds 60)
        }
    }
}

function Invoke-Stage([string]$Name, [string]$ScriptName, [string[]]$Arguments, [bool]$Exclusive, [string]$Dir) {
    $rel = $(if ($Dir -and $Dir.StartsWith($script:Out)) { $Dir.Substring($script:Out.Length).TrimStart('\').Replace('\', '/') } else { '' })
    $script:state.inProgress = @{ stage = $Name; started = (Get-Utc); planAtStart = $script:planAtStart.Guid; planName = $script:planAtStart.Name; dir = $rel }
    Save-State
    Write-Host ''
    Write-Host ('#' * 78) -ForegroundColor Cyan
    Write-Host ("# stage {0}: {1}" -f $Name, $StageTitle[$Name]) -ForegroundColor Cyan
    Write-Host ('#' * 78) -ForegroundColor Cyan
    $argv = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot $ScriptName)) + $Arguments
    $envChild = @{ HP_SESSION_ANSWERS = $script:answersFile; HP_ALLOW_EXCLUSIVE_TEST = $(if ($Exclusive) { '1' } else { $null }) }
    $p = Start-HpProcess -FilePath $script:shell -Arguments $argv -Environment $envChild
    $script:child = $p
    $code = -1
    try {
        while (-not $p.WaitForExit(250)) { }
        $p.WaitForExit()
        $code = $p.ExitCode
    } finally {
        if (-not $p.HasExited) {
            # Stopped (Ctrl+C reaches the session too): give it time to restore the plan itself.
            if (-not $p.WaitForExit(30000)) { Stop-ChildTree $p $Name }
        }
        $p.Dispose()
        $script:child = $null
        Restore-PlanIfChanged "after the stage $Name"
    }
    $script:state.inProgress = $null
    return $code
}

$ranStages = New-Object System.Collections.Generic.List[string]
function Set-StageResult([string]$Name, [string]$Result, [int]$ExitCode, [string]$Dir, [string]$Numbers) {
    $script:ranStages.Add($Name)
    $rel = $(if ($Dir) { $Dir.Substring($script:Out.Length).TrimStart('\').Replace('\', '/') } else { '' })
    $script:state.stages[$Name] = @{ result = $Result; exitCode = $ExitCode; dir = $rel; finished = (Get-Utc); numbers = $Numbers }
    Save-State
    Write-Host ''
    Write-Host ("   stage {0}: {1} (exit code {2}){3}" -f $Name, $Result, $ExitCode, $(if ($Numbers) { " - $Numbers" } else { '' })) -ForegroundColor $(if ($Result -eq 'PASS' -or $Result -eq 'PREPARED') { 'Green' } else { 'Yellow' })
}

# --- questions --------------------------------------------------------------------------------
$pre = @{}
function Read-Line([string]$Question) {
    $a = Read-Host "   $Question"
    if ($null -eq $a) { throw 'no answer (end of input)' }
    return $a.Trim()
}
function Get-YesNo([string]$Question, [string]$Key, $Default = $null) {
    if ($Key -and $script:pre.ContainsKey($Key)) {
        $v = ($script:pre[$Key] -eq $true)
        Write-Host ("   {0} {1} (from the answers file)" -f $Question, $(if ($v) { 'y' } else { 'n' }))
        return $v
    }
    $hint = $(if ($null -eq $Default) { '[y/n]' } elseif ($Default) { '[Y/n]' } else { '[y/N]' })
    while ($true) {
        $a = Read-Line "$Question $hint"
        if ($a -eq '' -and $null -ne $Default) { return [bool]$Default }
        if ($a -match '^(y|yes)$') { return $true }
        if ($a -match '^(n|no)$') { return $false }
    }
}
function Get-Text([string]$Question, [string]$Key) {
    if ($Key -and $script:pre.ContainsKey($Key)) {
        $v = [string]$script:pre[$Key]
        Write-Host ("   {0} {1} (from the answers file)" -f $Question, $v)
        return $v
    }
    return (Read-Line $Question)
}

function Format-Minutes([double]$Seconds) {
    if ($Seconds -lt 90) { return ('about {0:N0} s' -f $Seconds) }
    return ('about {0:N0} min' -f ($Seconds / 60))
}

# --- start -----------------------------------------------------------------------------------
if (-not (Test-Path -LiteralPath $Out)) { [void](New-Item -ItemType Directory -Path $Out) }
$state = Read-State
if ($state.mode -ne $mode) {
    Write-Host ("run-all: {0} holds {1} results; this is a {2} run. Use another -Out." -f $Out, $state.mode, $mode) -ForegroundColor Red
    exit 2
}
$coldDir = Join-Path $Out 'cold-start'
$planAtStart = Get-HpPowerPlan
$os = Get-CimInstance Win32_OperatingSystem
$bootKey = $os.LastBootUpTime.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
$elevated = Test-HpElevated

Write-HpStep 'handuPHASE owner''s sessions: run-all'
Write-HpNote "output folder: $Out"
Write-HpNote ("mode:          {0}" -f $(switch ($mode) { 'simulate' { 'SIMULATED: an end-to-end test of the scripts, never evidence' } 'dry-run' { 'DRY RUN (-Yes): no questions, never evidence' } default { 'real sessions on the reference machine' } }))
Write-HpNote ("power plan:    {0} ({1})" -f $planAtStart.Name, $planAtStart.Guid)
Write-HpNote ("this boot:     {0}" -f $bootKey)

# A previous run-all that was killed during a stage.
if ($null -ne $state.inProgress) {
    $ip = $state.inProgress
    $ipDir = $(if ($ip.ContainsKey('dir') -and $ip.dir) { $ip.dir } else { '' })
    if (Test-StageDone $ip.stage) {
        # A rerun (-Redo, -Only) of a finished stage: the earlier result stands.
        Write-HpWarn ("the previous run-all was stopped during a rerun of the stage {0} (started {1}); the earlier result, {2}, is kept{3}" -f $ip.stage, $ip.started, (Get-Stage $ip.stage).result, $(if ($ipDir) { "; the unfinished folder $ipDir is not used" } else { '' }))
    } else {
        Write-HpWarn ("the previous run-all was stopped during the stage {0} (started {1}); that stage is not done{2}" -f $ip.stage, $ip.started, $(if ($ipDir) { "; the unfinished folder $ipDir is not used" } else { '' }))
    }
    $now = Get-HpPowerPlan
    if ($ip.planAtStart -and $now.Guid -eq $HighPerformance -and $ip.planAtStart -ne $now.Guid) {
        Write-HpWarn ("High performance is still active from that stage; restoring {0} ({1})" -f $ip.planName, $ip.planAtStart)
        Exit-HpHighPerformance -Restore $ip.planAtStart
        $planAtStart = Get-HpPowerPlan
    }
    if (-not (Test-StageDone $ip.stage)) { $state.stages[$ip.stage] = @{ result = 'INTERRUPTED'; exitCode = -1; dir = ''; finished = (Get-Utc); numbers = 'stopped before it ended' } }
    $state.inProgress = $null
    Save-State
}

if ($Answers) {
    $pre = ConvertTo-HashData (Get-Content -LiteralPath $Answers -Raw | ConvertFrom-Json)
    if ($pre.ContainsKey('allowExclusive')) {
        Write-HpWarn 'the answers file cannot allow exclusive mode; that question is asked (its key is ignored)'
        $pre.Remove('allowExclusive')
    }
}

# Which stages run in this sitting.
try {
    $onlyList = Expand-StageList $Only
    $redoList = Expand-StageList $Redo
} catch {
    Write-Host "run-all: $($_.Exception.Message)" -ForegroundColor Red
    exit 2
}
$plan = [ordered]@{}   # stage -> 'run' or a reason it does not run
foreach ($s in $StageOrder) {
    if ($s -eq 'rig') { continue }
    if ($onlyList.Count -gt 0 -and $onlyList -notcontains $s) { $plan[$s] = 'not selected (-Only)'; continue }
    if (($onlyList -contains $s) -or ($redoList -contains $s)) { $plan[$s] = 'run'; continue }
    if (Test-StageDone $s) { $plan[$s] = "done earlier: $((Get-Stage $s).result)"; continue }
    $plan[$s] = 'run'
}
if ($mode -ne 'real' -and $plan['timing-exclusive'] -eq 'run') {
    $plan['timing-exclusive'] = $(if ($mode -eq 'simulate') { 'not run in a simulated run (exclusive mode is never simulated)' } else { 'not run in a dry run (no exclusive mode without a typed YES)' })
}
$runAny = @($plan.Values | Where-Object { $_ -eq 'run' }).Count -gt 0 -or $onlyList -contains 'rig'

# Cold start: one run per boot, before anything else starts the application.
# Only -Redo starts the three boots again; -Only cold-start of a finished cold start does not.
$coldReset = ($redoList -contains 'cold-start') -and (Test-StageDone 'cold-start')
if ($plan['cold-start'] -eq 'run' -and -not $coldReset -and (Test-StageDone 'cold-start') -and (Get-ColdRows).Count -ge $coldRuns) {
    $plan['cold-start'] = "done earlier: $((Get-Stage 'cold-start').result) (-Redo cold-start starts the boots again)"
}
$appStartedThisBoot = Get-HpAppStartedBoot
if ($plan['cold-start'] -eq 'run' -and -not $Simulate) {
    $rows = $(if ($coldReset) { @() } else { Get-ColdRows })
    $markers = @()
    if (-not $coldReset -and (Test-Path -LiteralPath $coldDir)) {
        $markers = @(Get-ChildItem -LiteralPath $coldDir -Filter 'boot*.started' -File | ForEach-Object { (Get-Content -LiteralPath $_.FullName -TotalCount 1).Trim() })
    }
    if ($rows.Count -ge $coldRuns) {
        $plan['cold-start'] = 'done earlier'
    } elseif (@($rows | Where-Object { $_.boot_utc -eq $bootKey }).Count -gt 0 -or $markers -contains $bootKey) {
        $plan['cold-start'] = 'not in this boot: it already has a cold-start run or attempt (reboot first)'
    } elseif (@($state.appStartedBoots) -contains $bootKey) {
        $plan['cold-start'] = 'not in this boot: the application was already started in it (reboot first)'
    } elseif ($null -ne $appStartedThisBoot) {
        # Also a simulated or dry run, whatever its output folder.
        $plan['cold-start'] = "not in this boot: handuphase was already started in it ($appStartedThisBoot; reboot first)"
    }
}

# Executables, for the stages that need them.
# The rig check, which runs whenever anything runs, probes the device with the harness.
$needHarness = $runAny
$needApp = ($plan['cold-start'] -eq 'run') -or ($plan['screen-readers'] -eq 'run') -or ($plan['ui'] -eq 'run')
$missing = $false
if ($runAny -and $needHarness) {
    try { $Harness = Resolve-HpExecutable -Path $Harness -What 'hp-timing-harness' } catch {
        Write-Host "run-all: $($_.Exception.Message)" -ForegroundColor Red
        Write-Host '   hp-timing-harness.exe comes from the UI build (docs/building.md, "User interface"); in the'
        Write-Host '   repository folder, from an x64 Native Tools Command Prompt:'
        Write-Host '     cmake --preset win-msvc-release -B build/win-ui -DHP_BUILD_UI=ON -DCMAKE_PREFIX_PATH=<Qt>/6.12.1/msvc2022_64'
        Write-Host '     cmake --build build/win-ui'
        Write-Host '   or name another one with -Harness.'
        $missing = $true
    }
}
if ($runAny -and $needApp) {
    try { $App = Resolve-HpExecutable -Path $App -What 'handuphase' } catch {
        Write-Host "run-all: $($_.Exception.Message)" -ForegroundColor Red
        Write-Host '   handuphase.exe is taken from the deployed package of the release dry run (docs/release.md),'
        Write-Host '   made from that build (the two commands above), from an x64 Native Tools Command Prompt:'
        Write-Host '     python -I tools/release/dry_run.py --build-dir build/win-ui --out build/win-ui/release-dry-run'
        Write-Host '   (without --trim, which removes the package), or name another one with -App.'
        $missing = $true
    }
}
if ($missing) { exit 2 }

# --- all questions, once, before anything runs ------------------------------------------------
$ans = @{ scripted = ($mode -ne 'real') }
# The keys answered by a file written in advance (-Answers): rig.txt says so for its checks.
$ans['answersFromFile'] = @($pre.Keys | ForEach-Object { [string]$_ })
$allowExclusive = $false
$continueIfNotPrepared = $true
$startNow = $true
if ($runAny) {
    Write-HpStep $(if ($interactive) { 'questions (all of them, now; nothing runs before you have answered)' } else { 'no questions (-Yes): a dry run, nothing is confirmed by hand' })

    # Exclusive mode: only a typed YES, never in a simulated or dry run.
    $needsExclusive = ($plan['timing-exclusive'] -eq 'run') -or ($plan['recovery'] -eq 'run')
    if ($needsExclusive) {
        if ($mode -ne 'real') {
            Write-HpNote ("exclusive mode: not used in a {0} run" -f $(if ($mode -eq 'simulate') { 'simulated' } else { 'dry' }))
        } else {
            Write-HpNote 'Exclusive-mode tests open the audio interface in exclusive mode: while each of those runs lasts'
            Write-HpNote '(about 10 minutes per timing run, 10 s per recovery takeover), no other application can use'
            Write-HpNote 'the device and all other sound on it stops. The device receives digital silence only.'
            $ex = Read-Line 'Allow exclusive-mode tests? Type YES to allow, anything else to refuse'
            $allowExclusive = ($ex -ceq 'YES')
            Write-HpNote $(if ($allowExclusive) { 'exclusive mode allowed for the exclusive timing runs and the recovery takeovers' } else { 'exclusive mode not allowed: the exclusive timing stage is left for another sitting' })
        }
    }
    if (-not $allowExclusive -and $plan['timing-exclusive'] -eq 'run') {
        $plan['timing-exclusive'] = 'not allowed in this sitting (you did not type YES)'
    }

    # Hands-on parts.
    foreach ($h in @(@{ Stage = 'recovery'; Key = 'recovery'; Q = 'Do the device recovery now (you unplug and replug the audio interface, change the default device and its rate)?' },
            @{ Stage = 'screen-readers'; Key = 'screenReaders'; Q = 'Do the screen readers now (you listen to Narrator and NVDA and type what they say)?' })) {
        if ($plan[$h.Stage] -ne 'run' -or $onlyList -contains $h.Stage -or -not $interactive) { continue }
        if (-not (Get-YesNo $h.Q $h.Key $true)) { $plan[$h.Stage] = 'not in this sitting (your choice)' }
    }
    if ($plan['recovery'] -eq 'run' -and $mode -eq 'real') {
        $ans['secondOutputDevice'] = Get-YesNo 'For the default-device steps: is there a second output device besides the audio interface?' 'secondOutputDevice' $true
    }

    # Cold start: the application must not have run in this boot.
    if ($plan['cold-start'] -eq 'run' -and $mode -eq 'real') {
        $started = Get-YesNo ("Has handuphase, or anything else of this build, been started since this boot ({0})?" -f $os.LastBootUpTime.ToString('yyyy-MM-dd HH:mm')) 'applicationStartedThisBoot'
        if ($started) {
            $plan['cold-start'] = 'not in this boot: the application was already started in it (reboot first)'
            $state.appStartedBoots = @(@($state.appStartedBoots) + $bootKey)
            Save-State
            Add-HpAppStartedBoot 'started by hand (answered at the start of run-all)'
        }
        $ans['coldStartFresh'] = -not $started
    }
    $runAny = @($plan.Values | Where-Object { $_ -eq 'run' }).Count -gt 0 -or $onlyList -contains 'rig'
    if (-not $runAny) { Write-HpNote 'nothing to run in this sitting' }
}
if ($runAny) {
    # The rig check's questions, only when something runs.
    if ($interactive) {
        # Trusted branch.
        $br = Invoke-HpProcess -FilePath 'git.exe' -Arguments @('-C', $repo, 'rev-parse', '--abbrev-ref', 'HEAD')
        $st = Invoke-HpProcess -FilePath 'git.exe' -Arguments @('-C', $repo, 'status', '--porcelain', '--untracked-files=no')
        $changed = @($st.StdOut -split "`n" | Where-Object { $_.Trim() -ne '' }).Count
        Write-HpNote ("branch {0}, commit {1}, {2}" -f $br.StdOut.Trim(), (Get-HpCommit -Repo $repo), $(if ($changed -eq 0) { 'working tree clean' } else { "$changed tracked file(s) changed" }))
        Write-HpNote 'Only trusted branches may run on the reference machine (your own, or reviewed and merged).'
        $ans['trustedBranch'] = Get-YesNo 'Is this a trusted branch?' 'trustedBranch'

        # The by-hand confirmations that rig-check cannot read itself.
        Write-HpNote 'reading which checks need a confirmation by hand (read only)...'
        $qFile = Join-Path $Out 'rig-questions.json'
        $qArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $PSScriptRoot 'rig-check.ps1'), '-QuestionsOnly', $qFile)
        $qr = Invoke-HpProcess -FilePath $shell -Arguments $qArgs -Environment @{ HP_SESSION_ANSWERS = $null } -TimeoutSeconds 120
        if ($qr.ExitCode -eq 0 -and (Test-Path -LiteralPath $qFile)) {
            # ConvertFrom-Json gives a JSON array as one object: enumerate it.
            $parsed = Get-Content -LiteralPath $qFile -Raw | ConvertFrom-Json
            $questions = @($parsed | ForEach-Object { $_ })
            Remove-Item -LiteralPath $qFile -Force
            if ($questions.Count -eq 0) { Write-HpNote 'none: rig-check reads the power source, Wi-Fi, Bluetooth and antivirus state itself' }
            foreach ($q in $questions) {
                Write-HpNote "rig-check cannot read: $($q.reason)"
                if ($q.kind -eq 'text') { $ans[$q.key] = Get-Text $q.question $q.key } else { $ans[$q.key] = Get-YesNo $q.question $q.key }
            }
        } else {
            Write-HpWarn "the read-only detection failed (exit code $($qr.ExitCode)); checks rig-check cannot read stay unknown"
        }
        $ans['rigNote'] = Get-Text 'Anything else running or unusual (other apps)? Enter for none' 'rigNote'

        if ($mode -eq 'real') {
            Write-HpNote 'A session on an unprepared rig is not evidence.'
            $continueIfNotPrepared = Get-YesNo 'If the rig check finds the machine not prepared, go on anyway with every result marked not evidence? (n: stop, so you can fix it)' 'continueIfNotPrepared' $false
        }
    }
    $ans['continueIfNotPrepared'] = $continueIfNotPrepared

    # Times, and when to walk away.
    $stageSeconds = @{
        'rig' = 45
        'cold-start' = 60
        'recovery' = $(if ($Simulate) { 60 } else { 15 * 60 })
        'screen-readers' = $(if ($Simulate) { 30 } else { $(if ((Test-Path (Join-Path ${env:ProgramFiles(x86)} 'NVDA\nvda.exe')) -or (Test-Path (Join-Path $env:ProgramFiles 'NVDA\nvda.exe'))) { 30 * 60 } else { 15 * 60 }) })
        'ui' = 30 + 2 * $uiScales.Count * ($uiSeconds + 10)
        'timing-shared' = 30 + $timingRuns * ($timingMinutes * 60 + 10 + $(if ($elevated) { 60 } else { 0 }))
        'timing-exclusive' = 30 + $timingRuns * ($timingMinutes * 60 + 10 + $(if ($elevated) { 60 } else { 0 }))
    }
    $who = @{
        'rig' = 'nothing to do; do not use the machine'
        'cold-start' = 'hands off: the window opens and closes by itself'
        'recovery' = $(if ($mode -eq 'real') { 'YOU: unplug, replug, change the default device and the rate when asked' } else { 'scripted, no one needed' })
        'screen-readers' = $(if ($mode -eq 'real') { 'YOU: listen and type what the screen reader says' } else { 'scripted, no one needed' })
        'ui' = 'away from the machine: no mouse or keyboard'
        'timing-shared' = 'away from the machine'
        'timing-exclusive' = 'away from the machine; no other sound on the device'
    }
    if ($mode -eq 'dry-run') {
        Write-HpWarn 'a dry run (-Yes) is not short: it runs the real lengths on the real device (the times below),'
        Write-HpWarn 'starts handuphase, which leaves this boot unusable for a real cold start, and none of it is'
        Write-HpWarn 'evidence. For a short test of the scripts use -Simulate. Ctrl+C stops it.'
    }
    Write-HpStep 'the plan for this sitting'
    $t = Get-Date
    $leaveAt = $null
    $lastHandsOn = $(if ($plan['screen-readers'] -eq 'run') { 'screen-readers' } elseif ($plan['recovery'] -eq 'run') { 'recovery' } elseif ($plan['cold-start'] -eq 'run') { 'cold-start' } else { 'rig' })
    foreach ($s in $StageOrder) {
        $what = $(if ($s -eq 'rig') { 'run' } else { $plan[$s] })
        if ($what -eq 'run') {
            $t = $t.AddSeconds($stageSeconds[$s])
            Write-Host ("   {0,-17} {1,-15} {2}" -f $s, (Format-Minutes $stageSeconds[$s]), $who[$s])
            if ($s -eq $lastHandsOn) { $leaveAt = $t }
        } else {
            Write-Host ("   {0,-17} {1}" -f $s, $what) -ForegroundColor DarkGray
        }
    }
    if ($null -ne $leaveAt) {
        Write-HpNote ("You can walk away after {0}, at about {1:HH:mm} if you start now; everything should be done at about {2:HH:mm}." -f $StageTitle[$lastHandsOn], $leaveAt, $t)
    }
    if ($elevated) {
        $free = Get-HpFreeBytes -Path $Out
        Write-HpNote ("traces: a WPR trace per timing run (elevated); {0:N0} GB free on the output drive, 30 GB needed per run" -f ($free / 1GB))
    } else {
        Write-HpNote 'traces: none (not elevated; start run-all from an elevated prompt for WPR traces)'
    }
    if ($interactive) {
        $startNow = Get-YesNo 'Start now?' 'start' $true
    }
}

if (-not $startNow) {
    Write-HpNote 'nothing was run'
    exit 0
}

# --- stages -----------------------------------------------------------------------------------
$exitCode = 0
$leaveShown = $false
$rigStopped = $false
$stopReason = ''
try {
    if ($runAny) {
        ConvertTo-Json -InputObject $ans -Depth 4 | Set-Content -LiteralPath $answersFile -Encoding UTF8

        # a. rig check, its record kept.
        $dir = Join-Path $Out ("rig\" + (Get-Stamp))
        $a = @('-Out', $dir, '-Harness', $Harness, '-PlanSetLater')
        if ($Device) { $a += @('-Device', $Device) }
        if ($Simulate) { $a += '-Simulate' }
        if ($Yes) { $a += '-Yes' }
        $code = Invoke-Stage 'rig' 'rig-check.ps1' $a $false $dir
        $rig = Read-RigResult $dir
        $rigResult = $(if ($mode -eq 'simulate') { 'SIMULATED' } elseif ($mode -eq 'dry-run') { 'DRY RUN' } elseif ($rig.prepared) { 'PREPARED' } else { 'NOT PREPARED' })
        if ($code -ne 0 -and $code -ne 1) { $rigResult = 'ERROR' }
        Set-StageResult 'rig' $rigResult $code $dir $rig.numbers
        if ($TestStopAfter -eq 'rig') { throw 'test hook: stopped after the stage rig (-TestStopAfter)' }
        if (-not $rig.prepared -and -not $continueIfNotPrepared) {
            $rigStopped = $true
            Write-HpWarn 'the rig is not prepared and you chose to stop: no other stage runs'
            foreach ($s in @($plan.Keys)) { if ($plan[$s] -eq 'run') { $plan[$s] = 'not run: the rig was not prepared' } }
        }

        foreach ($s in $StageOrder) {
            if ($s -eq 'rig' -or $plan[$s] -ne 'run') { continue }
            if (-not $leaveShown -and @('ui', 'timing-shared', 'timing-exclusive') -contains $s) {
                # d. Everything from here on runs by itself.
                $leaveShown = $true
                Write-Host ''
                Write-Host ('=' * 78) -ForegroundColor Green
                Write-Host '   You can leave now. The rest runs by itself; do not use the machine until it is done.' -ForegroundColor Green
                Write-Host ('=' * 78) -ForegroundColor Green
            }
            $stamp = Get-Stamp
            switch ($s) {
                'cold-start' {
                    if ($coldReset -and (Test-Path -LiteralPath $coldDir)) {
                        $aside = Join-Path $Out "cold-start-old-$stamp"
                        Move-Item -LiteralPath $coldDir -Destination $aside
                        Write-HpNote "the earlier cold-start runs were moved to $(Split-Path -Leaf $aside)"
                    }
                    $a = @('-App', $App, '-Out', $coldDir, '-Runs', "$coldRuns")
                    if ($Simulate) { $a += '-Simulate' }
                    if ($Yes) { $a += '-Yes' }
                    # The session records the boot as used just before it starts the application.
                    $code = Invoke-Stage $s 'cold-start-session.ps1' $a $false ''
                    $c = Read-ColdResult
                    if ($code -eq 2) { $res = 'ERROR' }
                    elseif ($c.rows.Count -lt $coldRuns) { $res = ('REMAINING ({0} of {1} runs left)' -f ($coldRuns - $c.rows.Count), $coldRuns) }
                    else { $res = Get-Verdict $c.ok $c.prepared }
                    Set-StageResult $s $res $code $coldDir $c.numbers
                }
                'recovery' {
                    $dir = Join-Path $Out "recovery\$stamp"
                    $a = @('-Harness', $Harness, '-Out', $dir)
                    if ($Simulate) { $a += @('-Simulate', '-AutoAnswer', '-Takeovers', '1', '-Unplugs', '1', '-DefaultChanges', '2', '-RateChanges', '2', '-SettleSeconds', '1') }
                    elseif ($Yes) { $a += '-AutoAnswer' }
                    $code = Invoke-Stage $s 'device-recovery-session.ps1' $a ($allowExclusive -and $mode -eq 'real') $dir
                    $r = Read-RecoveryResult $dir
                    if ($Simulate) { $r.numbers += ' (the simulated device is never disturbed, so its takeover and unplug steps are flagged)' }
                    $res = $(if ($code -eq 2 -or -not $r.found) { 'ERROR' } else { Get-Verdict ($code -eq 0) $r.prepared })
                    Set-StageResult $s $res $code $dir $r.numbers
                }
                'screen-readers' {
                    $dir = Join-Path $Out "screen-readers\$stamp"
                    $a = @('-App', $App, '-Out', $dir)
                    if ($mode -ne 'real') { $a += '-AutoAnswer' }
                    $code = Invoke-Stage $s 'screen-reader-session.ps1' $a $false $dir
                    $r = Read-ScreenReaderResult $dir
                    # No timing is measured: rig-check does not apply.
                    $res = $(if ($code -eq 2 -or -not $r.found) { 'ERROR' } else { Get-Verdict ($code -eq 0) $true })
                    Set-StageResult $s $res $code $dir $r.numbers
                }
                'ui' {
                    $dir = Join-Path $Out "ui\$stamp"
                    # One comma-separated argument: under "powershell -File" separate values would
                    # bind to other parameters of the session.
                    $a = @('-App', $App, '-Out', $dir, '-Seconds', "$uiSeconds", '-Scales', ($uiScales -join ','))
                    if ($Simulate) { $a += '-Simulate' }
                    if ($Yes) { $a += '-Yes' }
                    $code = Invoke-Stage $s 'ui-frame-session.ps1' $a $false $dir
                    $r = Read-UiResult $dir
                    $res = $(if ($code -eq 2 -or -not $r.found) { 'ERROR' } else { Get-Verdict ($code -eq 0) $r.prepared })
                    Set-StageResult $s $res $code $dir $r.numbers
                }
                { $_ -eq 'timing-shared' -or $_ -eq 'timing-exclusive' } {
                    $m = $(if ($s -eq 'timing-shared') { 'shared' } else { 'exclusive' })
                    $dir = Join-Path $Out "$s\$stamp"
                    $a = @('-Harness', $Harness, '-Out', $dir, '-Modes', $m, '-Runs', "$timingRuns", '-Minutes', "$timingMinutes")
                    if (-not $elevated) { $a += '-NoTrace' }
                    if ($Device) { $a += @('-Device', $Device) }
                    if ($Simulate) { $a += '-Simulate' }
                    if ($Yes) { $a += '-Yes' }
                    $code = Invoke-Stage $s 'timing-session.ps1' $a ($m -eq 'exclusive' -and $allowExclusive -and $mode -eq 'real') $dir
                    $r = Read-TimingResult $dir
                    $res = $(if ($code -eq 2 -or -not $r.found) { 'ERROR' } else { Get-Verdict ($code -eq 0) $r.prepared })
                    Set-StageResult $s $res $code $dir $r.numbers
                }
            }
            if ($TestStopAfter -eq $s) { throw "test hook: stopped after the stage $s (-TestStopAfter)" }
        }
    }
} catch {
    $stopReason = $_.Exception.Message
    Write-Host "run-all: $stopReason" -ForegroundColor Red
    $exitCode = 1
} finally {
    # Ctrl+C, an error or a killed session: put the power plan back first.
    if ($null -ne $child) {
        if (-not $child.HasExited -and -not $child.WaitForExit(30000)) { Stop-ChildTree $child $(if ($null -ne $state.inProgress) { $state.inProgress.stage } else { '' }) }
    }
    Restore-PlanIfChanged 'at the end of run-all'
    if ($null -ne $state.inProgress) {
        $ip = $state.inProgress
        $state.stages[$ip.stage] = @{ result = 'INTERRUPTED'; exitCode = -1; dir = ''; finished = (Get-Utc); numbers = 'stopped before it ended' }
        $state.inProgress = $null
    }
    Save-State
    if (Test-Path -LiteralPath $answersFile) { Remove-Item -LiteralPath $answersFile -Force }

    # --- RESULTS.md ---------------------------------------------------------------------------
    $planEnd = Get-HpPowerPlan
    $md = New-Object System.Collections.Generic.List[string]
    $md.Add('# Owner''s sessions: results')
    $md.Add('')
    $md.Add(('Written by `tools/sessions/run-all.ps1` at {0}, commit {1}.' -f (Get-Utc), (Get-HpCommit -Repo $repo)))
    if ($mode -eq 'simulate') { $md.Add(''); $md.Add('**SIMULATED**: an end-to-end test of the scripts. Nothing here is evidence.') }
    if ($mode -eq 'dry-run') { $md.Add(''); $md.Add('**DRY RUN** (`-Yes`): nothing was confirmed by hand. Nothing here is evidence.') }
    $md.Add('')
    $md.Add('| Stage | Result | Exit code | Key numbers | Finished (UTC) | Folder |')
    $md.Add('|---|---|---|---|---|---|')
    foreach ($s in $StageOrder) {
        $st = Get-Stage $s
        $why = $(if ($s -ne 'rig' -and $plan.Contains($s) -and $plan[$s] -ne 'run' -and $plan[$s] -notlike 'done earlier*') { $plan[$s] } else { '' })
        if ($s -eq 'cold-start' -and (Get-ColdRows).Count -gt 0 -and ($null -eq $st -or -not (Test-StageDone $s))) {
            # The runs of earlier boots, also when this sitting made none.
            $c = Read-ColdResult
            $md.Add(('| {0} | {1} | {2} | {3} | {4} | {5} |' -f $StageTitle[$s], ('REMAINING ({0} of {1} runs left)' -f ($coldRuns - $c.rows.Count), $coldRuns),
                    $(if ($null -ne $st) { $st.exitCode } else { '' }), (($c.numbers + $(if ($why) { "; $why" } else { '' })) -replace '\|', '/'),
                    $(if ($null -ne $st) { $st.finished } else { '' }), 'cold-start'))
        } elseif ($null -eq $st) {
            $label = $(if ($s -eq 'timing-exclusive' -and $mode -eq 'simulate') { 'not simulated' } elseif ($s -eq 'timing-exclusive' -and $mode -eq 'dry-run') { 'not run in a dry run' } else { 'remaining' })
            $md.Add(('| {0} | {1} | | {2} | | |' -f $StageTitle[$s], $label, $why))
        } else {
            $numbers = [string]$st.numbers
            if ($why -and -not (Test-StageDone $s)) { $numbers = $(if ($numbers) { "$numbers; $why" } else { $why }) }
            $md.Add(('| {0} | {1} | {2} | {3} | {4} | {5} |' -f $StageTitle[$s], $st.result, $st.exitCode, ($numbers -replace '\|', '/'), $st.finished, $st.dir))
        }
    }
    $md.Add('')
    $md.Add(('Power plan: {0} ({1}) at the start of this sitting, {2} ({3}) at the end.' -f $planAtStart.Name, $planAtStart.Guid, $planEnd.Name, $planEnd.Guid))
    if ($stopReason) { $md.Add(''); $md.Add("Stopped: $stopReason") }

    # The next action.
    $next = New-Object System.Collections.Generic.List[string]
    if ($mode -ne 'real') {
        $next.Add('This was not a real session. For the real sessions run: `powershell -NoProfile -ExecutionPolicy Bypass -File tools\sessions\run-all.ps1`')
    }
    $rigNow = Get-Stage 'rig'
    if ($rigStopped) {
        $next.Add(('Prepare the machine ({0}), then run the same command again: `{1}`' -f ((Read-RigResult (Join-Path $Out $rigNow.dir)).reasons -join '; '), $againFile))
    }
    $errors = @($StageOrder | Where-Object { $st = Get-Stage $_; $null -ne $st -and ($st.result -eq 'ERROR' -or $st.result -eq 'INTERRUPTED') })
    if ($errors.Count -gt 0) { $next.Add(('Stage(s) {0} did not finish; see their output, fix the cause, then run the same command again: `{1}`' -f ($errors -join ', '), $againFile)) }
    # This boot can still give a cold start only if nothing has started the application in it.
    $coldMarkers = @()
    if (Test-Path -LiteralPath $coldDir) {
        $coldMarkers = @(Get-ChildItem -LiteralPath $coldDir -Filter 'boot*.started' -File | ForEach-Object { (Get-Content -LiteralPath $_.FullName -TotalCount 1).Trim() })
    }
    $bootUsed = ($mode -eq 'real') -and (($coldMarkers -contains $bootKey) -or (@($state.appStartedBoots) -contains $bootKey) -or
        (@((Get-ColdRows) | Where-Object { $_.boot_utc -eq $bootKey }).Count -gt 0) -or ($null -ne (Get-HpAppStartedBoot)))
    $coldLeft = -not (Test-StageDone 'cold-start') -and $errors -notcontains 'cold-start'
    # Every stage that is not done, also those left out with -Only.
    $later = @($StageOrder | Where-Object { $_ -ne 'rig' -and -not ($_ -eq 'cold-start' -and $bootUsed) -and -not (Test-StageDone $_) -and $errors -notcontains $_ -and
            -not ($_ -eq 'timing-exclusive' -and $mode -ne 'real') })
    $handsLeft = @($later | Where-Object { $_ -eq 'recovery' -or $_ -eq 'screen-readers' })
    if ($later.Count -gt 0) {
        $text = 'Still to do: {0}. Run the same command again: `{1}`' -f (($later | ForEach-Object { $StageTitle[$_] }) -join '; '), $againFile
        if ($handsLeft.Count -gt 0 -and $mode -eq 'real') { $text += ' (when you can be at the machine for the hands-on parts)' }
        if ($later -contains 'timing-exclusive' -and $mode -eq 'real') { $text += ' and type YES at the exclusive-mode question' }
        $next.Add($text)
    }
    if ($coldLeft -and $bootUsed) {
        $left = $coldRuns - (Get-ColdRows).Count
        $next.Add(('Reboot, sign in, wait until the desktop has settled, then run the same command again as the first thing: `{0}` ({1} cold-start run(s) left)' -f $againFile, $left))
    }
    $notPrepared = @($StageOrder | Where-Object { $st = Get-Stage $_; $null -ne $st -and ([string]$st.result -like '*not prepared*' -or [string]$st.result -eq 'NOT PREPARED') -and $_ -ne 'rig' })
    if ($notPrepared.Count -gt 0) { $next.Add(('Not evidence (the rig was not prepared): {0}. Prepare the machine and rerun them with `-Redo {1}`' -f (($notPrepared | ForEach-Object { $StageTitle[$_] }) -join ', '), ($notPrepared -join ','))) }
    $failed = @($StageOrder | Where-Object { $st = Get-Stage $_; $null -ne $st -and $st.result -eq 'FAIL' })
    if ($failed.Count -gt 0) { $next.Add(('Failed: {0}. Look at their summaries; after a fix, rerun with `-Redo {1}`' -f (($failed | ForEach-Object { $StageTitle[$_] }) -join ', '), ($failed -join ','))) }
    if ($next.Count -eq 0) {
        $next.Add('Nothing is left: every stage is done. Publish the summaries, not the `*.log` files.')
    } elseif ($mode -ne 'real' -and $next.Count -eq 1) {
        $next.Add(('Nothing is left in this {0} run; a rerun of the same command skips every stage that is done.' -f $(if ($mode -eq 'simulate') { 'simulated' } else { 'dry' })))
    }
    $md.Add('')
    $md.Add('## Next')
    $md.Add('')
    $i = 0
    foreach ($n in $next) { $i++; $md.Add("$i. $n") }
    Set-Content -LiteralPath $resultsFile -Value $md -Encoding UTF8

    Write-HpStep 'results'
    $md | ForEach-Object { Write-Host "   $_" }
    Write-HpNote "written: $resultsFile"
    Write-HpNote "same command: $againShown"
}
# Exit code 1 when a stage that ran in this sitting did not pass.
foreach ($s in $ranStages) {
    if ([string](Get-Stage $s).result -match 'FAIL|ERROR|INTERRUPTED|fail|NOT PREPARED') { $exitCode = 1 }
}
exit $exitCode
