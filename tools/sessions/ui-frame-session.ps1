# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Guided UI frame-time session with handuphase --measure on the reference machine (RIG-B).

.DESCRIPTION
    The six runs of docs/measurements/m2.5-ui.md: QT_SCALE_FACTOR 1.0, 1.5 and 2.0, each with a
    1920x1080 window (device pixels) and full screen, 64 tracks, 20 s of measurement:

        handuphase --measure 20 --out FILE.json --tracks 64 (--window 1920x1080 | --fullscreen)

    rig-check first, then the High performance plan for the runs (restored at the end). The
    summary records the plan in effect during the runs; the session counts as prepared only when
    rig-check found every check met and High performance was active before and after the runs.
    QT_SCALE_FACTOR is set in the environment of the application's process only; no display
    setting is changed. The measure mode makes no sound (no audio device), reads and writes no
    settings and never runs the update check. Do not touch the mouse or keyboard during a run.

    Writes one JSON report per run, summary.md (the table of m2.5-ui.md) and summary.csv.
    Exit code 0 when every run produced a report, 1 otherwise, 2 when the session could not
    start.

.PARAMETER App
    Path of handuphase.exe (a release build with HP_BUILD_UI=ON, or the deployed package).
.PARAMETER Out
    Output folder; default .\ui-frame-session-<timestamp>.
.PARAMETER Seconds
    Measurement length per run (default 20).
.PARAMETER Tracks
    Tracks of the demonstration session (default 64).
.PARAMETER Scales
    QT_SCALE_FACTOR values (default 1.0, 1.5, 2.0), each from 0.5 to 4. Under
    "powershell -File" give them as one comma-separated argument: -Scales 1.0,1.5,2.0 (separate
    arguments would bind to other parameters).
.PARAMETER Simulate
    A short test of this script (run-all -Simulate uses 2 s runs at one scale): the runs are
    real, but the session never counts as prepared and its summary says SIMULATED.
.PARAMETER Yes
    Assume "yes" for every question (dry runs of this script only).
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$App,
    [string]$Out,
    [ValidateRange(1, 600)][int]$Seconds = 20,
    [ValidateRange(1, 64)][int]$Tracks = 64,
    [string[]]$Scales = @('1.0', '1.5', '2.0'),
    [switch]$Simulate,
    [switch]$Yes
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3.0
if (-not (Get-Module HpSession)) { Import-Module (Join-Path $PSScriptRoot 'HpSession.psm1') -DisableNameChecking }
Set-HpAssumeYes $Yes.IsPresent

# "powershell -File" passes -Scales 1.0,1.5,2.0 as one string: split it.
$Scales = @($Scales | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$culture = [System.Globalization.CultureInfo]::InvariantCulture
foreach ($sc in $Scales) {
    $v = 0.0
    if (-not [double]::TryParse($sc, [System.Globalization.NumberStyles]::Float, $culture, [ref]$v) -or $v -lt 0.5 -or $v -gt 4) {
        Write-Host "ui-frame-session: not a scale factor from 0.5 to 4: '$sc'" -ForegroundColor Red
        exit 2
    }
}
if ($Scales.Count -eq 0) {
    Write-Host 'ui-frame-session: no scale factor given (-Scales)' -ForegroundColor Red
    exit 2
}
Write-HpNote ("scales:      {0}" -f ($Scales -join ', '))

try {
    $exe = Resolve-HpExecutable -Path $App -What 'handuphase'
} catch {
    Write-Host "ui-frame-session: $($_.Exception.Message)" -ForegroundColor Red
    exit 2
}
$Out = New-HpOutDir -Out $Out -Prefix 'ui-frame-session'

$windows = @(
    @{ Label = '1920x1080'; Args = @('--window', '1920x1080'); Tag = 'window' },
    @{ Label = 'full screen'; Args = @('--fullscreen'); Tag = 'fullscreen' }
)

Write-HpStep 'UI frame-time session'
Write-HpNote "application: $exe"
Write-HpNote "output:      $Out"
Write-HpNote ("runs:        {0} scale(s) x 2 windows, --measure {1} --tracks {2}" -f $Scales.Count, $Seconds, $Tracks)
Write-HpNote 'Each run opens the application, scrolls and zooms the timeline by itself and exits.'
Write-HpNote 'Do not touch the mouse or keyboard during a run.'

$rows = New-Object System.Collections.Generic.List[object]
$restorePlan = $null
$rigPrepared = $false
$planBefore = $null
$highBefore = $false
$exitCode = 0
$bootRecorded = $false

function New-FailedRow([string]$Scale, [string]$Window, [string]$Note) {
    # Same columns as a measured row, so that summary.csv keeps one header.
    return [pscustomobject]@{
        Scale = $Scale; Window = $Window; Ok = $false; Dpr = ''; Dense = ''; Frames = ''; Interval = ''; Work = ''
        WorkOver = ''; Stalls = ''; StallMs = ''; ColdStart = ''; Dropped = ''; Note = $Note
    }
}

function Format-Stats($s) {
    return ('{0:N2} / {1:N2} / {2:N2} / {3:N2}' -f $s.p50_ms, $s.p95_ms, $s.p99_ms, $s.max_ms)
}

try {
    Write-HpStep 'step 1: rig check'
    $rigPrepared = Invoke-HpRigCheck -Out $Out -Arguments @{ NoDeviceProbe = $true }

    Write-HpStep 'step 2: power plan'
    if (Confirm-HpStep 'Switch to the High performance plan for the runs (restored at the end)?') {
        $restorePlan = Enter-HpHighPerformance
    }
    $planBefore = Format-HpPowerPlan
    $highBefore = Test-HpHighPerformance
    if (-not $highBefore) {
        Write-HpWarn "the power plan for the runs is $planBefore, not High performance; the runs are not evidence"
        if (-not (Confirm-HpStep 'Run anyway?' -Key 'continueIfNotPrepared')) { throw 'stopped: the power plan is not High performance' }
    }

    foreach ($scale in $Scales) {
        foreach ($w in $windows) {
            $name = 'scale{0}-{1}' -f ($scale -replace '\.', '_'), $w.Tag
            $json = Join-Path $Out "$name.json"
            $runArgs = @('--measure', "$Seconds", '--out', $json, '--tracks', "$Tracks") + $w.Args
            Write-HpStep ("run: QT_SCALE_FACTOR={0}, {1}" -f $scale, $w.Label)
            Write-HpNote ("command: handuphase {0}" -f ($runArgs -join ' '))
            if (-not (Confirm-HpStep 'Start this run (hands off the mouse and keyboard)?')) {
                $rows.Add((New-FailedRow $scale $w.Label 'skipped'))
                continue
            }
            if (-not $bootRecorded) { Add-HpAppStartedBoot 'ui-frame-session'; $bootRecorded = $true }
            $r = Invoke-HpProcess -FilePath $exe -Arguments $runArgs -Environment @{ QT_SCALE_FACTOR = $scale } `
                -LogFile (Join-Path $Out "$name.log") -TimeoutSeconds ($Seconds + 120)
            if ($r.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $json)) {
                Write-HpWarn "exit code $($r.ExitCode); see $name.log"
                $rows.Add((New-FailedRow $scale $w.Label "exit code $($r.ExitCode)"))
                continue
            }
            $j = Get-Content -LiteralPath $json -Raw | ConvertFrom-Json
            $win = $j.window
            $share = 0
            if ($win.main_device_width * $win.main_device_height -gt 0) {
                $share = [math]::Round(100.0 * $win.dense_device_width * $win.dense_device_height / ($win.main_device_width * $win.main_device_height))
            }
            $windowLabel = if ($win.fullscreen) { 'full screen {0}x{1}' -f $win.main_device_width, $win.main_device_height } else { '{0}x{1}' -f $win.main_device_width, $win.main_device_height }
            $row = [pscustomobject]@{
                Scale = $scale
                Window = $windowLabel
                Ok = $true
                Dpr = $win.device_pixel_ratio
                Dense = ('{0}x{1} ({2} %)' -f $win.dense_device_width, $win.dense_device_height, $share)
                Frames = $j.frame_interval.count
                Interval = (Format-Stats $j.frame_interval)
                Work = (Format-Stats $j.frame_work_time)
                WorkOver = $j.frame_work_over_16_7ms
                Stalls = $j.stalls_over_threshold
                StallMs = $j.stall_threshold_ms
                ColdStart = [math]::Round($j.cold_start.process_to_first_frame_ms)
                Dropped = $j.samples_over_capacity
                Note = ''
            }
            $rows.Add($row)
            Write-HpNote ("frames {0}, work p50/p95/p99/max {1} ms, work > 16.7 ms {2}, intervals > {3} ms {4}" -f $row.Frames, $row.Work, $row.WorkOver, $row.StallMs, $row.Stalls)
        }
    }
} catch {
    Write-Host "ui-frame-session: $($_.Exception.Message)" -ForegroundColor Red
    $exitCode = 1
} finally {
    # Read the plan the runs ended with, then restore it before anything else.
    $planAfter = ''
    $highAfter = $false
    if ($null -ne $planBefore) {
        $planAfter = Format-HpPowerPlan
        $highAfter = Test-HpHighPerformance
    }
    Exit-HpHighPerformance -Restore $restorePlan
    $prepared = $rigPrepared -and $highBefore -and $highAfter -and -not $Simulate
    $md = New-Object System.Collections.Generic.List[string]
    $md.Add("# UI frame-time session, $((Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ'))")
    $md.Add('')
    $md.Add("Application: ``$(ConvertTo-HpDisplayPath $exe)``; commit $(Get-HpCommit).")
    if ($Simulate) { $md.Add('SIMULATED: a short test of the script (-Simulate), not evidence.'); $md.Add('') }
    $md.Add("Session prepared: $(if ($prepared) { 'yes' } else { 'NO (not evidence)' }) (rig check $(if ($rigPrepared) { 'met' } else { 'not met' }), rig/rig.txt; power plan during the runs: $(if ($null -ne $planBefore) { "$planBefore at the start, $planAfter at the end" } else { 'not read' })).")
    $md.Add("Command: ``handuphase --measure $Seconds --out FILE.json --tracks $Tracks`` with ``--window 1920x1080`` or ``--fullscreen``; QT_SCALE_FACTOR for the run only.")
    $md.Add('')
    $md.Add('| Scale | Window | Device pixel ratio | Dense view (device px) | Frames | Interval p50 / p95 / p99 / max (ms) | Work p50 / p95 / p99 / max (ms) | Work > 16.7 ms | Intervals over the stall threshold | Cold start (ms) | Samples over capacity |')
    $md.Add('|---|---|---|---|---|---|---|---|---|---|---|')
    $csv = New-Object System.Collections.Generic.List[object]
    foreach ($r in $rows) {
        if ($r.Ok) {
            $md.Add(('| {0} | {1} | {2} | {3} | {4} | {5} | {6} | {7} | {8} (> {9} ms) | {10} | {11} |' -f $r.Scale, $r.Window, $r.Dpr, $r.Dense, $r.Frames, $r.Interval, $r.Work, $r.WorkOver, $r.Stalls, $r.StallMs, $r.ColdStart, $r.Dropped))
        } else {
            $md.Add(('| {0} | {1} | {2} | | | | | | | | |' -f $r.Scale, $r.Window, $r.Note))
        }
        $csv.Add($r)
    }
    Set-Content -LiteralPath (Join-Path $Out 'summary.md') -Value $md -Encoding UTF8
    $csv | Export-Csv -LiteralPath (Join-Path $Out 'summary.csv') -NoTypeInformation -Encoding UTF8
    Write-HpStep 'summary'
    $md | ForEach-Object { Write-Host $_ }
    Write-HpNote "written: $(Join-Path $Out 'summary.md')"
}
if ($exitCode -eq 0 -and ($rows.Count -eq 0 -or @($rows | Where-Object { -not $_.Ok }).Count -gt 0)) { $exitCode = 1 }
exit $exitCode
