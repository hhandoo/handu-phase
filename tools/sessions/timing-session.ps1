# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Guided live-edit timing session with hp-timing-harness on the reference machine (RIG-A).

.DESCRIPTION
    1. rig-check (rig\rig.txt), then the High performance power plan.
    2. Shared mode: -Runs runs of -Minutes minutes, --period 480 (-SharedPeriod), -Edits graph
       edits, --events per run.
    3. Only if HP_ALLOW_EXCLUSIVE_TEST is '1' in the environment (set by you before starting the
       script; the script never sets it): exclusive mode, -Runs runs, --mode exclusive
       --period 256 (-ExclusivePeriod) --events.
    4. When the session is elevated, each run is wrapped in "wpr -start CPU -start Audio
       -filemode" / "wpr -stop", if the output drive has 30 GB free (-NoTrace skips the traces).
    5. The power plan is restored, and summary.txt gets one line per run, the power plan in
       effect during the runs and whether the session counts as prepared: only when rig-check
       found every check met and the High performance plan was active before and after the runs.

    The device receives digital silence only. Each run is a separate harness invocation
    (--runs 1), so every run has its own log, events file and trace. Nothing else is changed.
    No admin rights are needed; elevation only adds the traces.

    Exit code 0 when every run passed, 1 otherwise, 2 when the session could not start.

.PARAMETER Harness
    Path of the 64-bit hp-timing-harness.exe (a release build).
.PARAMETER Out
    Output folder; default .\timing-session-<timestamp>.
.PARAMETER Runs
    Runs per mode (default 3).
.PARAMETER Minutes
    Length of one run in minutes (default 10); fractions are allowed (rounded to whole seconds).
.PARAMETER Edits
    Graph edits per run (default 100).
.PARAMETER Device
    Device id for --device; default: the default output device.
.PARAMETER Modes
    Which steps to run: shared, exclusive or both (default). run-all.ps1 runs them as two
    stages. The exclusive step still needs HP_ALLOW_EXCLUSIVE_TEST=1.
.PARAMETER NoTrace
    Do not record WPR traces even when elevated.
.PARAMETER Simulate
    Pass --simulate (no device; tests this script only, never evidence). Skips the exclusive step.
.PARAMETER Yes
    Assume "yes" for every question (dry runs of this script only).
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Harness,
    [string]$Out,
    [ValidateRange(1, 100)][int]$Runs = 3,
    [ValidateRange(0.01, 600)][double]$Minutes = 10,
    [ValidateRange(0, 100000)][int]$Edits = 100,
    [int]$SharedPeriod = 480,
    [int]$ExclusivePeriod = 256,
    [string]$Device,
    [ValidateSet('shared', 'exclusive')][string[]]$Modes = @('shared', 'exclusive'),
    [switch]$NoTrace,
    [switch]$Simulate,
    [switch]$Yes
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3.0
if (-not (Get-Module HpSession)) { Import-Module (Join-Path $PSScriptRoot 'HpSession.psm1') -DisableNameChecking }
Set-HpAssumeYes $Yes.IsPresent

$TraceFreeBytes = 30GB

try {
    $exe = Resolve-HpExecutable -Path $Harness -What 'hp-timing-harness'
} catch {
    Write-Host "timing-session: $($_.Exception.Message)" -ForegroundColor Red
    exit 2
}
$Out = New-HpOutDir -Out $Out -Prefix 'timing-session'
$summaryFile = Join-Path $Out 'summary.txt'
$seconds = [int][math]::Max(1, [math]::Round($Minutes * 60))
$elevated = Test-HpElevated
$wpr = Get-Command 'wpr.exe' -ErrorAction SilentlyContinue
$trace = $elevated -and -not $NoTrace -and $null -ne $wpr
$exclusiveAllowed = ($env:HP_ALLOW_EXCLUSIVE_TEST -eq '1')

Write-HpStep 'live-edit timing session'
Write-HpNote "harness: $exe"
Write-HpNote "output:  $Out"
if ($Modes -contains 'shared') {
    Write-HpNote ("plan:    shared mode {0} x {1} s at period {2}, {3} edits, --events" -f $Runs, $seconds, $SharedPeriod, $Edits)
} else {
    Write-HpNote 'plan:    no shared-mode step (-Modes)'
}
if ($Modes -notcontains 'exclusive') {
    Write-HpNote '         no exclusive step (-Modes)'
} elseif ($Simulate) {
    Write-HpNote '         SIMULATED device (--simulate): a test of this script, never evidence; no exclusive step'
} elseif ($exclusiveAllowed) {
    Write-HpNote ("         then exclusive mode {0} x {1} s at period {2} (HP_ALLOW_EXCLUSIVE_TEST=1 is set)" -f $Runs, $seconds, $ExclusivePeriod)
} else {
    Write-HpNote '         no exclusive step: HP_ALLOW_EXCLUSIVE_TEST is not 1 (set it yourself before starting, if wanted)'
}
Write-HpNote $(if ($trace) { '         WPR trace per run (elevated session)' } elseif ($NoTrace) { '         no traces (-NoTrace)' } elseif (-not $elevated) { '         no traces (not elevated)' } else { '         no traces (wpr.exe not found)' })
Write-HpNote 'The device receives digital silence only. Do not use the machine during the runs.'

$summary = New-Object System.Collections.Generic.List[string]
$summary.Add("hp-timing-harness session, $((Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ'))")
$summary.Add("harness: $(ConvertTo-HpDisplayPath $exe)")
$summary.Add("commit: $(Get-HpCommit)")
$results = New-Object System.Collections.Generic.List[object]
$restorePlan = $null
$rigPrepared = $false
$planBefore = $null
$highBefore = $false
$wprRunning = $false

function Invoke-WprCommand([string[]]$Arguments, [string]$Log) {
    $r = Invoke-HpProcess -FilePath $script:wpr.Source -Arguments $Arguments -LogFile $Log
    return ($r.ExitCode -eq 0)
}

function Invoke-TimingRun([string]$Mode, [int]$Index, [int]$Period) {
    $name = '{0}-run{1}' -f $Mode, $Index
    $log = Join-Path $script:Out "$name.log"
    $events = Join-Path $script:Out "$name-events.csv"
    $runArgs = @('--runs', '1', '--seconds', "$script:seconds", '--edits', "$script:Edits", '--period', "$Period", '--events', $events)
    if ($Mode -eq 'exclusive') { $runArgs = @('--mode', 'exclusive') + $runArgs }
    if ($script:Device) { $runArgs += @('--device', $script:Device) }
    if ($script:Simulate) { $runArgs += '--simulate' }

    Write-HpStep ("{0} run {1} of {2}: {3} s, period {4}" -f $Mode, $Index, $script:Runs, $script:seconds, $Period)
    Write-HpNote ("command: hp-timing-harness {0}" -f ($runArgs -join ' '))
    if (-not (Confirm-HpStep 'Start this run?')) {
        $script:results.Add([pscustomobject]@{ Name = $name; Result = 'SKIPPED'; Line = "${name}: SKIPPED" })
        return
    }
    $etl = ''
    if ($script:trace) {
        $free = Get-HpFreeBytes -Path $script:Out
        if ($free -lt $script:TraceFreeBytes) {
            Write-HpWarn ("only {0:N1} GB free on the output drive (30 GB needed for a trace)" -f ($free / 1GB))
            if (-not (Confirm-HpStep 'Run without a trace?')) {
                $script:results.Add([pscustomobject]@{ Name = $name; Result = 'SKIPPED'; Line = "${name}: SKIPPED (no space for the trace)" })
                return
            }
        } elseif (Invoke-WprCommand @('-start', 'CPU', '-start', 'Audio', '-filemode') $log) {
            $script:wprRunning = $true
            $etl = Join-Path $script:Out "$name.etl"
        } else {
            Write-HpWarn 'wpr -start failed (another trace running? "wpr -cancel" stops it); running without a trace'
        }
    }
    $end = (Get-Date).AddSeconds($script:seconds + 5)
    Write-HpNote ("running until about {0:HH:mm:ss}..." -f $end)
    try {
        $r = Invoke-HpProcess -FilePath $script:exe -Arguments $runArgs -LogFile $log
    } finally {
        if ($script:wprRunning) {
            Write-HpNote 'stopping the trace (this can take a minute)...'
            if (-not (Invoke-WprCommand @('-stop', $etl) $log)) {
                Write-HpWarn 'wpr -stop failed; see the log'
                [void](Invoke-WprCommand @('-cancel') $log)
                $etl = ''
            }
            $script:wprRunning = $false
        }
    }
    Write-Host $r.StdOut
    if ($r.StdErr) { Write-Host $r.StdErr -ForegroundColor Yellow }

    $device = ''
    if ($r.StdOut -match 'run 1: device "([^"]*)", (\d+) Hz, period (\d+) frames') {
        # The device's own name stays in the run's log; the summary has the format only.
        $device = ('device opened, {0} Hz, period {1}' -f $Matches[2], $Matches[3])
    }
    $counters = ''
    $verdict = 'FAIL'
    if ($r.StdOut -match '(?m)^\s*(callbacks .*?) -> (PASS|FAIL)\s*$') {
        $counters = $Matches[1]
        $verdict = $Matches[2]
    } elseif ($r.StdOut -match 'could not open the device') {
        $counters = 'could not open the device'
    } else {
        $counters = "no result line (exit code $($r.ExitCode))"
    }
    if ($r.ExitCode -ne 0 -and $verdict -eq 'PASS') { $verdict = 'FAIL' } # never trust a PASS line over the exit code
    $gate = ''
    if ($r.StdOut -match '(?m)^\s*gate: (.*)$') { $gate = $Matches[1].Trim() }
    $line = '{0}: {1} | {2} | {3} | exit code {4} | trace {5}' -f $name, $verdict, $device, $counters, $r.ExitCode, $(if ($etl) { Split-Path $etl -Leaf } else { 'none' })
    if ($gate) { $line += " | gate: $gate" }
    if ($script:Simulate) { $line += ' | SIMULATED, not evidence' }
    $script:results.Add([pscustomobject]@{ Name = $name; Result = $verdict; Line = $line })
    Write-Host "   $name -> $verdict" -ForegroundColor $(if ($verdict -eq 'PASS') { 'Green' } else { 'Yellow' })
}

$exitCode = 0
try {
    Write-HpStep 'step 1: rig check'
    $rigArgs = @{ Harness = $exe }
    if ($Device) { $rigArgs['Device'] = $Device }
    if ($Simulate) { $rigArgs['Simulate'] = $true }
    $rigPrepared = Invoke-HpRigCheck -Out $Out -Arguments $rigArgs

    Write-HpStep 'step 2: power plan'
    if (Confirm-HpStep 'Switch to the High performance plan for the runs (restored at the end)?') {
        $restorePlan = Enter-HpHighPerformance
    } else {
        $summary.Add('power plan: not switched by the session')
    }
    $planBefore = Format-HpPowerPlan
    $highBefore = Test-HpHighPerformance
    if (-not $highBefore) {
        Write-HpWarn "the power plan for the runs is $planBefore, not High performance; the runs are not evidence"
        if (-not (Confirm-HpStep 'Run anyway?' -Key 'continueIfNotPrepared')) { throw 'stopped: the power plan is not High performance' }
    }

    if ($Modes -contains 'shared') {
        for ($i = 1; $i -le $Runs; $i++) { Invoke-TimingRun 'shared' $i $SharedPeriod }
    } else {
        $summary.Add('shared mode: not run (-Modes)')
    }

    if ($Modes -notcontains 'exclusive') {
        $summary.Add('exclusive mode: not run (-Modes)')
    } elseif ($Simulate) {
        $summary.Add('exclusive mode: not run (simulated session)')
    } elseif ($exclusiveAllowed) {
        Write-HpStep 'exclusive mode'
        Write-HpNote 'Exclusive mode stops all other audio on the device for the length of each run.'
        if (Confirm-HpStep 'Run the exclusive-mode step?') {
            for ($i = 1; $i -le $Runs; $i++) { Invoke-TimingRun 'exclusive' $i $ExclusivePeriod }
        } else {
            $summary.Add('exclusive mode: skipped by the person running the session')
        }
    } else {
        $summary.Add('exclusive mode: not run (HP_ALLOW_EXCLUSIVE_TEST is not 1)')
    }
} catch {
    Write-Host "timing-session: $($_.Exception.Message)" -ForegroundColor Red
    $summary.Add("stopped: $($_.Exception.Message)")
    $exitCode = 1
} finally {
    # Read the plan the runs ended with, restore it first, then anything else.
    $planAfter = ''
    $highAfter = $false
    if ($null -ne $planBefore) {
        $planAfter = Format-HpPowerPlan
        $highAfter = Test-HpHighPerformance
    }
    Exit-HpHighPerformance -Restore $restorePlan
    if ($wprRunning -and $wpr) {
        [void](Invoke-HpProcess -FilePath $wpr.Source -Arguments @('-cancel'))
    }
    if ($null -ne $planBefore) {
        $summary.Add("power plan during the runs: $planBefore at the start, $planAfter at the end")
    }
    $prepared = $rigPrepared -and $highBefore -and $highAfter -and -not $Simulate
    $summary.Add(("session prepared: {0} (rig check {1}, rig\rig.txt; High performance during the runs: {2})" -f `
            $(if ($prepared) { 'yes' } else { 'NO (not evidence)' }), $(if ($rigPrepared) { 'met' } else { 'not met' }),
            $(if ($highBefore -and $highAfter) { 'yes' } else { 'no' })))
    foreach ($r in $results) { $summary.Add($r.Line) }
    $passed = @($results | Where-Object { $_.Result -eq 'PASS' }).Count
    $summary.Add(("result: {0} of {1} runs passed{2}" -f $passed, $results.Count, $(if ($Simulate) { ' (simulated: not evidence)' } else { '' })))
    Set-Content -LiteralPath $summaryFile -Value $summary -Encoding UTF8
    Write-HpStep 'summary'
    $summary | ForEach-Object { Write-Host "   $_" }
    Write-HpNote "written: $summaryFile"
}
if ($exitCode -eq 0 -and ($results.Count -eq 0 -or @($results | Where-Object { $_.Result -ne 'PASS' }).Count -gt 0)) {
    $exitCode = 1
}
exit $exitCode
