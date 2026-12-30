# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Guided cold-start measurement: process creation to the application's first frame, one run
    per boot, three boots.

.DESCRIPTION
    Run it once after each reboot, as the first thing after signing in (wait until the desktop
    has settled). Each time it measures this boot's start, appends the result to
    cold-start-results.csv in -Out and says how many runs remain. You reboot by hand between
    runs; the script registers nothing to run at sign-in and changes nothing that survives it.

    The measurement is the one of docs/measurements/m2.5-ui.md:

        handuphase --measure 2 --out FILE.json --tracks 64 --window 1920x1080

    and the figure is cold_start.process_to_first_frame_ms from the report. The goal is under
    -GoalMs (1500 ms) in every run, with the High performance plan, which the script switches
    to for the run and then restores.

    Because the results accumulate over several boots, -Out defaults to a fixed folder,
    .\cold-start-session, not to a timestamped one. Use the same -Out for all three runs.

    Just before the application is started, the script writes boot<N>.started with this boot's
    time. A boot that has such a marker never gets another run, even when the first attempt
    failed or wrote no result: a second start in the same boot would read the files from the
    cache and would not be a cold start. Every session script that starts handuphase (this
    one, also with -Simulate or -Yes, the UI frame-time and the screen-reader sessions) also
    records the boot in one record per user, whatever its output folder:
    %LOCALAPPDATA%\handuPHASE-sessions\app-started-boots.txt. A boot found there gets no run
    either. A run counts as prepared only when rig-check found every check met and the High
    performance plan was active during the run.

.PARAMETER App
    Path of handuphase.exe.
.PARAMETER Out
    Output folder shared by all runs; default .\cold-start-session.
.PARAMETER Runs
    Runs wanted, one per boot (default 3).
.PARAMETER GoalMs
    Goal for process creation to first frame (default 1500).
.PARAMETER Simulate
    A test of this script: the one-run-per-boot check is bypassed, the run is written to
    cold-start-simulated.csv (not to cold-start-results.csv) and is marked SIMULATED, never
    evidence. Its files are named simulated-boot<N>.*. The application is still started, so the
    boot is recorded as used in the shared record of application starts (see below), and a real
    cold start in the same boot is refused.
.PARAMETER Yes
    Assume "yes" for every question (dry runs of this script only).
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$App,
    [string]$Out,
    [ValidateRange(1, 20)][int]$Runs = 3,
    [ValidateRange(100, 60000)][int]$GoalMs = 1500,
    [switch]$Simulate,
    [switch]$Yes
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3.0
if (-not (Get-Module HpSession)) { Import-Module (Join-Path $PSScriptRoot 'HpSession.psm1') -DisableNameChecking }
Set-HpAssumeYes $Yes.IsPresent

try {
    $exe = Resolve-HpExecutable -Path $App -What 'handuphase'
} catch {
    Write-Host "cold-start-session: $($_.Exception.Message)" -ForegroundColor Red
    exit 2
}
if ([string]::IsNullOrWhiteSpace($Out)) { $Out = Join-Path (Get-Location).Path 'cold-start-session' }
$Out = New-HpOutDir -Out $Out -Prefix 'cold-start-session'
$resultsFile = Join-Path $Out $(if ($Simulate) { 'cold-start-simulated.csv' } else { 'cold-start-results.csv' })
$markerPrefix = $(if ($Simulate) { 'simulated-boot' } else { 'boot' })

$os = Get-CimInstance Win32_OperatingSystem
$boot = $os.LastBootUpTime
$bootKey = $boot.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
$uptime = (Get-Date) - $boot

$previous = @()
if (Test-Path -LiteralPath $resultsFile) { $previous = @(Import-Csv -LiteralPath $resultsFile) }
# Boots in which the application was already started by this script (boot<N>.started).
$startedBoots = @{}
foreach ($m in @(Get-ChildItem -LiteralPath $Out -Filter "$markerPrefix*.started" -File -ErrorAction SilentlyContinue)) {
    $startedBoots[(Get-Content -LiteralPath $m.FullName -TotalCount 1).Trim()] = $m.Name
}

function Show-Results($rows) {
    if (@($rows).Count -eq 0) { return }
    Write-HpStep 'results so far'
    foreach ($r in $rows) {
        Write-HpNote ('run {0}: boot {1}, process to first frame {2} ms (process to main {3} ms, main to first frame {4} ms) -> {5}' -f $r.run, $r.boot_utc, $r.process_to_first_frame_ms, $r.process_to_main_ms, $r.main_to_first_frame_ms, $r.result)
    }
}

Write-HpStep 'cold-start session (one run per boot)'
Write-HpNote "application: $exe"
Write-HpNote "results:     $resultsFile"
Write-HpNote ("this boot:   {0} (up {1:N0} min)" -f $bootKey, $uptime.TotalMinutes)
if ($Simulate) { Write-HpNote 'SIMULATED: a test of this script; the one-run-per-boot check is bypassed; never evidence' }
Show-Results $previous

if ($Simulate) {
    # The boot checks are bypassed: a test of the script, not a cold start.
} elseif (@($previous | Where-Object { $_.boot_utc -eq $bootKey }).Count -gt 0 -or $startedBoots.ContainsKey($bootKey)) {
    Write-HpWarn 'this boot already has a run or an attempt; a second start would read the files from the cache'
    Write-HpNote ("{0} of {1} runs done. Reboot by hand, sign in, then run this script again with the same -Out." -f $previous.Count, $Runs)
    exit 0
} elseif ($null -ne ($appStarted = Get-HpAppStartedBoot)) {
    # Recorded by any session script, also a simulated or dry run with another -Out.
    Write-HpWarn "handuphase was already started in this boot ($appStarted); a start now would not be a cold start"
    Write-HpNote ("{0} of {1} runs done. Reboot by hand, sign in, then run this script again with the same -Out." -f $previous.Count, $Runs)
    exit 0
}
if ($previous.Count -ge $Runs) {
    Write-HpNote "all $Runs runs are done"
    exit 0
}
if (-not $Simulate) {
    if ($uptime.TotalMinutes -gt 30) {
        Write-HpWarn ("the machine has been up {0:N0} minutes; a cold start is best measured soon after signing in" -f $uptime.TotalMinutes)
    }
    Write-HpNote 'The run is only a cold start if handuphase has not been started since this boot.'
    if (-not (Read-HpYesNo 'Has handuphase NOT been started since this boot (nothing else of the build either)?' -Key 'coldStartFresh')) {
        Write-HpNote 'Then this boot cannot give a cold start. Reboot by hand and run the script again first thing.'
        exit 1
    }
}

$restorePlan = $null
$exitCode = 0
$runNumber = $previous.Count + 1
# Attempt numbers keep failed attempts' files apart from later runs.
$attempt = $startedBoots.Count + 1
try {
    Write-HpStep 'step 1: rig check (no device probe)'
    $rigPrepared = Invoke-HpRigCheck -Out (Join-Path $Out "$markerPrefix$attempt") -Arguments @{ NoDeviceProbe = $true }

    Write-HpStep 'step 2: power plan'
    if (Confirm-HpStep 'Switch to the High performance plan for the run (restored right after)?') {
        $restorePlan = Enter-HpHighPerformance
    }
    $planDuringRun = Format-HpPowerPlan
    $highDuringRun = Test-HpHighPerformance
    if (-not $highDuringRun) {
        Write-HpWarn "the power plan is $planDuringRun, not High performance; this run would not be evidence"
    }

    Write-HpStep "step 3: cold start, run $runNumber of $Runs"
    $json = Join-Path $Out "$markerPrefix$attempt.json"
    $runArgs = @('--measure', '2', '--out', $json, '--tracks', '64', '--window', '1920x1080')
    Write-HpNote ("command: handuphase {0}" -f ($runArgs -join ' '))
    Write-HpNote 'The window opens for about 3 s and closes by itself. Hands off the mouse and keyboard.'
    if (-not (Confirm-HpStep 'Start the application now?')) {
        throw 'the run was skipped'
    }
    # From here on this boot is used up, whatever the outcome.
    Set-Content -LiteralPath (Join-Path $Out "$markerPrefix$attempt.started") -Value $bootKey -Encoding ASCII
    Add-HpAppStartedBoot $(if ($Simulate) { 'cold-start-session -Simulate' } elseif ($Yes) { 'cold-start-session -Yes' } else { 'cold-start-session' })
    $r = Invoke-HpProcess -FilePath $exe -Arguments $runArgs -LogFile (Join-Path $Out "$markerPrefix$attempt.log") -TimeoutSeconds 120
    $highDuringRun = $highDuringRun -and (Test-HpHighPerformance)
    Exit-HpHighPerformance -Restore $restorePlan
    $restorePlan = $null
    if ($r.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $json)) {
        throw "the application exited with code $($r.ExitCode); see $markerPrefix$attempt.log (this boot cannot be used again)"
    }
    $j = Get-Content -LiteralPath $json -Raw | ConvertFrom-Json
    $first = [double]$j.cold_start.process_to_first_frame_ms
    $row = [pscustomobject]@{
        run = $runNumber
        boot_utc = $bootKey
        measured_utc = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
        uptime_s = [math]::Round($uptime.TotalSeconds)
        process_to_main_ms = [math]::Round([double]$j.cold_start.process_to_main_ms, 1)
        main_to_first_frame_ms = [math]::Round([double]$j.cold_start.main_to_first_frame_ms, 1)
        process_to_first_frame_ms = [math]::Round($first, 1)
        goal_ms = $GoalMs
        result = $(if ($first -ge 0 -and $first -lt $GoalMs) { 'PASS' } else { 'FAIL' })
        power_plan = $planDuringRun
        rig_prepared = $(if ($Simulate) { 'no (SIMULATED)' } elseif ($rigPrepared -and $highDuringRun) { 'yes' } else { 'no' })
        attempt = $attempt
        commit = (Get-HpCommit)
    }
    $row | Export-Csv -LiteralPath $resultsFile -NoTypeInformation -Encoding UTF8 -Append
    Write-HpNote ('process to first frame {0} ms -> {1}' -f $row.process_to_first_frame_ms, $row.result)
} catch {
    Write-Host "cold-start-session: $($_.Exception.Message)" -ForegroundColor Red
    $exitCode = 1
} finally {
    Exit-HpHighPerformance -Restore $restorePlan
}

$all = @()
if (Test-Path -LiteralPath $resultsFile) { $all = @(Import-Csv -LiteralPath $resultsFile) }
Show-Results $all
$remaining = [math]::Max(0, $Runs - $all.Count)
if ($remaining -gt 0) {
    Write-HpStep "$remaining run(s) remain"
    Write-HpNote 'Reboot by hand, sign in, wait until the desktop has settled, then run this script again'
    Write-HpNote "with the same -Out ($Out)."
} else {
    $failed = @($all | Where-Object { $_.result -ne 'PASS' }).Count
    Write-HpStep ("all {0} runs done: {1}" -f $all.Count, $(if ($failed -eq 0) { "every run under $GoalMs ms" } else { "$failed run(s) at or over $GoalMs ms" }))
    if ($failed -gt 0) { $exitCode = 1 }
}
exit $exitCode
