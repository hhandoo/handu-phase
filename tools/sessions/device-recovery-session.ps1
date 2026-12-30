# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Guided device-recovery session: takeover by an exclusive-mode stream, unplug and replug,
    default-device change and rate change, with the device manager's events recorded.

.DESCRIPTION
    Starts the device-session mode of hp-timing-harness:

        hp-timing-harness --device-session --out <Out>\device-events.csv

    which plays digital silence through the device manager and writes one CSV row per
    device-manager event to a new file (columns utc_iso8601, qpc_ticks, kind, detail,
    stream_state, rate, period and the running recoveries, losses and underruns; see
    docs/building.md) until it reads "quit" on its standard input. A line "mark <text>" makes it
    write a marker row. The script sends a marker before and after every step
    ("mark unplug 3 start", "mark unplug 3 end") and tells you what to do in between. At the end
    it sends "quit" and counts, per step, the losses and recoveries between the markers.

    A step is flagged, and the session fails, when the stream was not running again at the end
    of the step, when a takeover did not happen (the second, exclusive-mode harness could not
    open the device: "takeover N failed" marker), or when a takeover or unplug step shows no
    loss at all ("no disturbance seen": the change did not reach the device manager, so the step
    shows nothing about recovery).

    Steps (counts are parameters):
      takeover  another application opens the device in exclusive mode, then closes it. With
                HP_ALLOW_EXCLUSIVE_TEST=1 set by you, the script can start a second
                hp-timing-harness in exclusive mode for 10 s (digital silence); otherwise use any
                application that takes exclusive mode. Both "Allow applications to take
                exclusive control of this device" and "Give exclusive mode applications
                priority" must be on in the interface's Advanced properties, or the takeover
                cannot happen while the session's shared-mode stream runs.
      unplug    unplug the USB audio interface, wait, plug it back in.
      default   change the default output device (needs a second output device), alternately
                away from the interface and back to it.
      rate      change the interface's format in the Sound control panel (Advanced tab),
                alternately to 44100 Hz and back to 48000 Hz.

    The script changes no setting itself; you make each change by hand. No admin rights.

.PARAMETER Harness
    Path of the 64-bit hp-timing-harness.exe with the --device-session mode.
.PARAMETER Out
    Output folder; default .\device-recovery-session-<timestamp>.
.PARAMETER Unplugs
    Unplug and replug cycles (default 10).
.PARAMETER DefaultChanges
    Default-device changes (default 10: five away and five back).
.PARAMETER RateChanges
    Rate changes (default 2: to 44100 Hz and back).
.PARAMETER Takeovers
    Exclusive-mode takeovers (default 3).
.PARAMETER SettleSeconds
    Wait after each change before its end marker (default 5).
.PARAMETER Simulate
    Run the device session on the simulated device (hp-timing-harness --device-session
    --simulate) and the rig-check probe with --simulate: a test of this script, never evidence.
    No takeover by a second, exclusive-mode harness is started. The simulated device is never
    disturbed, so its takeover and unplug steps are flagged "no disturbance seen".
.PARAMETER AutoAnswer
    Test hook: every question, the hands-on steps included, takes its default answer without
    waiting (nothing is unplugged or changed). Used with -Simulate by run-all.ps1 -Simulate, so
    that the whole script runs with no one at the machine. The summary says SCRIPTED.
.PARAMETER Summarize
    Only summarise an existing device-events CSV file and exit (no device is used).
#>
[CmdletBinding(DefaultParameterSetName = 'Session')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Session')][string]$Harness,
    [Parameter(ParameterSetName = 'Session')][string]$Out,
    [Parameter(ParameterSetName = 'Session')][ValidateRange(0, 100)][int]$Unplugs = 10,
    [Parameter(ParameterSetName = 'Session')][ValidateRange(0, 100)][int]$DefaultChanges = 10,
    [Parameter(ParameterSetName = 'Session')][ValidateRange(0, 100)][int]$RateChanges = 2,
    [Parameter(ParameterSetName = 'Session')][ValidateRange(0, 100)][int]$Takeovers = 3,
    [Parameter(ParameterSetName = 'Session')][ValidateRange(0, 60)][int]$SettleSeconds = 5,
    [Parameter(ParameterSetName = 'Session')][switch]$Simulate,
    [Parameter(ParameterSetName = 'Session')][switch]$AutoAnswer,
    [Parameter(Mandatory, ParameterSetName = 'Summarize')][string]$Summarize
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3.0
if (-not (Get-Module HpSession)) { Import-Module (Join-Path $PSScriptRoot 'HpSession.psm1') -DisableNameChecking }

function Read-DeviceEvents([string]$Path) {
    $first = Get-Content -LiteralPath $Path -TotalCount 1
    if ($null -ne $first -and $first -match '(^|,)"?kind"?(,|$)') {
        $rows = @(Import-Csv -LiteralPath $Path)
    } else {
        $rows = @(Import-Csv -LiteralPath $Path -Header 'utc', 'kind', 'detail', 'state')
    }
    $stateColumn = $null
    if ($rows.Count -gt 0) {
        foreach ($name in @('state', 'stream_state', 'manager_state', 'stream')) {
            if ($rows[0].PSObject.Properties[$name]) { $stateColumn = $name; break }
        }
    }
    foreach ($r in $rows) {
        [pscustomobject]@{
            Utc = $(if ($r.PSObject.Properties['utc_iso8601']) { [string]$r.utc_iso8601 } else { [string]$r.utc })
            Kind = ([string]$r.kind).Trim().ToLowerInvariant()
            Detail = ([string]$r.detail).Trim()
            State = $(if ($stateColumn) { ([string]$r.$stateColumn).Trim() } else { '' })
        }
    }
}

function Get-RecoverySummary([string]$Path) {
    <# Per step and instance: the events between "<step> <i> start" and "<step> <i> end". #>
    $events = @(Read-DeviceEvents $Path)
    $instances = New-Object System.Collections.Generic.List[object]
    $current = $null
    foreach ($e in $events) {
        if ($e.Kind -eq 'mark') {
            if ($e.Detail -match '^(\S+)\s+(\d+)\s+start\b') {
                $current = [pscustomobject]@{ Step = $Matches[1]; Index = [int]$Matches[2]; Lost = 0; Recovered = 0; Other = @{}; EndState = ''; Ended = $false; Failed = '' }
                $instances.Add($current)
            } elseif ($null -ne $current -and $e.Detail -match ('^{0}\s+{1}\s+failed\b:?\s*(.*)$' -f [regex]::Escape($current.Step), $current.Index)) {
                $current.Failed = $(if ($Matches[1]) { $Matches[1] } else { 'failed' })
            } elseif ($null -ne $current -and $e.Detail -match ('^{0}\s+{1}\s+end\b' -f [regex]::Escape($current.Step), $current.Index)) {
                $current.EndState = $e.State
                $current.Ended = $true
                $current = $null
            }
            continue
        }
        if ($null -eq $current) { continue }
        switch ($e.Kind) {
            'lost' { $current.Lost++ }
            'recovered' { $current.Recovered++ }
            default {
                if (-not $current.Other.ContainsKey($e.Kind)) { $current.Other[$e.Kind] = 0 }
                $current.Other[$e.Kind]++
            }
        }
        if ($e.State) { $current.EndState = $e.State }
    }
    $isUnrecovered = { param($i) -not $i.Ended -or $i.Recovered -lt $i.Lost -or ($i.EndState -and $i.EndState -notmatch '^(running|Running)$') }
    # Takeover and unplug always take the stream away; a step with no loss saw no disturbance.
    $isUndisturbed = { param($i) ($i.Step -eq 'takeover' -or $i.Step -eq 'unplug') -and $i.Lost -eq 0 -and -not $i.Failed }
    $lines = New-Object System.Collections.Generic.List[string]
    $lines.Add("device-recovery summary of $(Split-Path -Leaf $Path)")
    foreach ($g in ($instances | Group-Object Step)) {
        $withLoss = @($g.Group | Where-Object { $_.Lost -gt 0 }).Count
        $losses = ($g.Group | Measure-Object Lost -Sum).Sum
        $recoveries = ($g.Group | Measure-Object Recovered -Sum).Sum
        $notRecovered = @($g.Group | Where-Object { & $isUnrecovered $_ })
        $failed = @($g.Group | Where-Object { $_.Failed })
        $undisturbed = @($g.Group | Where-Object { & $isUndisturbed $_ })
        $other = @{}
        foreach ($i in $g.Group) { foreach ($k in $i.Other.Keys) { if (-not $other.ContainsKey($k)) { $other[$k] = 0 }; $other[$k] += $i.Other[$k] } }
        $otherText = (($other.Keys | Sort-Object | ForEach-Object { '{0} {1}' -f $_, $other[$_] }) -join ', ')
        $lines.Add(('{0}: {1} step(s), {2} with a loss, losses {3}, recoveries {4}, not running again at the end of the step {5}{6}{7}' -f
                $g.Name, $g.Count, $withLoss, $losses, $recoveries, $notRecovered.Count,
                $(if ($otherText) { "; other events: $otherText" } else { '' }),
                $(if ($notRecovered.Count -gt 0) { '; see ' + (($notRecovered | ForEach-Object { '{0} {1}' -f $_.Step, $_.Index }) -join ', ') } else { '' })))
        foreach ($f in $failed) {
            $lines.Add(('  FLAGGED {0} {1}: the change did not happen ({2})' -f $f.Step, $f.Index, $f.Failed))
        }
        foreach ($u in $undisturbed) {
            $lines.Add(('  FLAGGED {0} {1}: no disturbance seen (no loss between its markers)' -f $u.Step, $u.Index))
        }
    }
    if ($instances.Count -eq 0) { $lines.Add('no marked steps found') }
    $unrecoveredTotal = @($instances | Where-Object { & $isUnrecovered $_ }).Count
    $flaggedTotal = @($instances | Where-Object { $_.Failed -or (& $isUndisturbed $_) }).Count
    return [pscustomobject]@{ Lines = $lines; Unrecovered = $unrecoveredTotal; Flagged = $flaggedTotal; Steps = $instances.Count }
}

if ($PSCmdlet.ParameterSetName -eq 'Summarize') {
    $s = Get-RecoverySummary (Resolve-Path -LiteralPath $Summarize).Path
    $s.Lines | ForEach-Object { Write-Host $_ }
    if ($s.Unrecovered -gt 0 -or $s.Flagged -gt 0 -or $s.Steps -eq 0) { exit 1 }
    exit 0
}

try {
    $exe = Resolve-HpExecutable -Path $Harness -What 'hp-timing-harness'
} catch {
    Write-Host "device-recovery-session: $($_.Exception.Message)" -ForegroundColor Red
    exit 2
}
$Out = New-HpOutDir -Out $Out -Prefix 'device-recovery-session'
$eventsFile = Join-Path $Out 'device-events.csv'
$summaryFile = Join-Path $Out 'summary.txt'
# Never a real exclusive-mode stream in a simulated session.
$exclusiveAllowed = ($env:HP_ALLOW_EXCLUSIVE_TEST -eq '1') -and -not $Simulate
if ($AutoAnswer) { Set-HpScripted $true }
$scripted = Test-HpScripted

Write-HpStep 'device-recovery session'
Write-HpNote "harness: $exe"
Write-HpNote "events:  $eventsFile"
Write-HpNote ("steps:   {0} takeover(s), {1} unplug(s), {2} default-device change(s), {3} rate change(s)" -f $Takeovers, $Unplugs, $DefaultChanges, $RateChanges)
Write-HpNote 'The device receives digital silence only. You make every change by hand; the script changes nothing.'
if ($Simulate) { Write-HpNote 'SIMULATED device (--simulate): a test of this script, never evidence' }
if ($scripted) { Write-HpNote 'SCRIPTED (-AutoAnswer): the hands-on steps are answered automatically; nothing is changed' }

$session = $null
function Send-Line([string]$Text) {
    if ($null -eq $script:session -or $script:session.HasExited) { throw 'the device session has ended' }
    $script:session.StandardInput.WriteLine($Text)
    $script:session.StandardInput.Flush()
}
function Send-Mark([string]$Text) {
    Send-Line "mark $Text"
    Write-HpNote "marked: $Text"
}
function Wait-Settle([int]$Seconds = $script:SettleSeconds) {
    Write-HpNote "waiting $Seconds s for the device manager..."
    Start-Sleep -Seconds $Seconds
}

$exitCode = 0
$rigPrepared = $false
$skipped = New-Object System.Collections.Generic.List[string]
try {
    Write-HpStep 'step 1: rig check'
    $rigArgs = @{ Harness = $exe }
    if ($Simulate) { $rigArgs['Simulate'] = $true }
    $rigPrepared = Invoke-HpRigCheck -Out $Out -Arguments $rigArgs

    Write-HpStep 'step 2: start the device session'
    $sessionArgs = @('--device-session', '--out', $eventsFile)
    if ($Simulate) { $sessionArgs += '--simulate' }
    Write-HpNote ("command: hp-timing-harness {0}" -f ($sessionArgs -join ' '))
    if (-not (Confirm-HpStep 'Start it now (digital silence through the default output device)?')) {
        throw 'the device session was not started'
    }
    $session = Start-HpProcess -FilePath $exe -Arguments $sessionArgs -RedirectInput
    Start-Sleep -Seconds 3
    if ($session.HasExited) {
        throw "the device session ended at once (exit code $($session.ExitCode)); does this hp-timing-harness have --device-session?"
    }
    Send-Mark 'session start'

    # --- takeover ---
    if ($Takeovers -gt 0) {
        Write-HpStep "takeover by an exclusive-mode stream ($Takeovers times)"
        Write-HpNote 'In the Sound control panel (Playback, the interface, Properties, Advanced), both "Allow applications'
        Write-HpNote 'to take exclusive control of this device" and "Give exclusive mode applications priority" must be on;'
        Write-HpNote 'without the second, the exclusive stream cannot take the device from this session.'
        if ($exclusiveAllowed) {
            Write-HpNote 'HP_ALLOW_EXCLUSIVE_TEST=1 is set: a second hp-timing-harness takes the device in exclusive mode for 10 s.'
        } else {
            Write-HpNote 'Use any application that takes exclusive mode on the interface, start its playback, then stop it.'
        }
        if (Confirm-HpStep 'Do the takeover steps?' -HandsOn:(-not $exclusiveAllowed)) {
            for ($i = 1; $i -le $Takeovers; $i++) {
                Send-Mark "takeover $i start"
                if ($exclusiveAllowed) {
                    $r = Invoke-HpProcess -FilePath $exe -Arguments @('--mode', 'exclusive', '--runs', '1', '--seconds', '10', '--edits', '0') `
                        -LogFile (Join-Path $Out "takeover-$i.log") -TimeoutSeconds 60
                    if ($r.ExitCode -ne 0 -or $r.StdOut -match 'could not open the device') {
                        # The takeover did not happen (for example AUDCLNT_E_DEVICE_IN_USE when
                        # "Give exclusive mode applications priority" is off).
                        Write-HpWarn "the exclusive stream did not run (exit code $($r.ExitCode)); see takeover-$i.log. This step is flagged."
                        Send-Mark "takeover $i failed: exclusive harness exit code $($r.ExitCode)"
                    } else {
                        Write-HpNote "exclusive stream ended (exit code $($r.ExitCode))"
                    }
                } else {
                    Wait-HpEnter "Takeover $i of ${Takeovers}: start exclusive-mode playback, let it play about 10 s, then stop it."
                }
                Wait-Settle
                Send-Mark "takeover $i end"
            }
        } else { $skipped.Add('takeover') }
    }

    # --- unplug ---
    if ($Unplugs -gt 0) {
        Write-HpStep "unplug and replug the USB audio interface ($Unplugs times)"
        if (Confirm-HpStep 'Do the unplug steps?' -HandsOn) {
            for ($i = 1; $i -le $Unplugs; $i++) {
                Send-Mark "unplug $i start"
                Wait-HpEnter "Unplug $i of ${Unplugs}: unplug the USB audio interface now and wait about 5 s."
                Send-Mark "unplug $i unplugged"
                Wait-HpEnter 'Plug it back in and wait until Windows shows it again (about 10 s).'
                Wait-Settle
                Send-Mark "unplug $i end"
            }
        } else { $skipped.Add('unplug') }
    }

    # --- default device ---
    if ($DefaultChanges -gt 0) {
        Write-HpStep "default output device changes ($DefaultChanges)"
        Write-HpNote 'Needs a second output device. Change the default in Settings > System > Sound (Output),'
        Write-HpNote 'or with the speaker icon in the taskbar.'
        if (Confirm-HpStep 'Is there a second output device, and do the default-device steps?' -Key 'secondOutputDevice') {
            for ($i = 1; $i -le $DefaultChanges; $i++) {
                $toward = if ($i % 2 -eq 1) { 'to the other output device' } else { 'back to the USB audio interface' }
                Send-Mark "default $i start"
                Wait-HpEnter "Default change $i of ${DefaultChanges}: make the default output $toward."
                Wait-Settle
                Send-Mark "default $i end"
            }
            if ($DefaultChanges % 2 -eq 1) { Wait-HpEnter 'Make the USB audio interface the default output again.' }
        } else { $skipped.Add('default') }
    }

    # --- rate ---
    if ($RateChanges -gt 0) {
        Write-HpStep "device rate changes ($RateChanges)"
        Write-HpNote 'In the Sound control panel: Playback, the interface, Properties, Advanced, Default Format.'
        if (Confirm-HpStep 'Do the rate steps?' -HandsOn) {
            if (-not $scripted -and (Read-HpYesNo 'Open the Sound control panel now?' -Routine)) {
                $cp = Start-HpProcess -FilePath (Join-Path $env:SystemRoot 'System32\control.exe') -Arguments @('mmsys.cpl')
                $cp.Dispose()
            }
            for ($i = 1; $i -le $RateChanges; $i++) {
                $rate = if ($i % 2 -eq 1) { '44100 Hz' } else { '48000 Hz' }
                Send-Mark "rate $i start"
                Wait-HpEnter "Rate change $i of ${RateChanges}: set the Default Format to $rate and press Apply."
                Wait-Settle
                Send-Mark "rate $i end"
            }
            if ($RateChanges % 2 -eq 1) { Wait-HpEnter 'Set the Default Format back to 48000 Hz and press Apply.' }
        } else { $skipped.Add('rate') }
    }
    Send-Mark 'session end'
} catch {
    Write-Host "device-recovery-session: $($_.Exception.Message)" -ForegroundColor Red
    $exitCode = 1
} finally {
    if ($null -ne $session) {
        if (-not $session.HasExited) {
            try { $session.StandardInput.WriteLine('quit'); $session.StandardInput.Flush() } catch { }
            if (-not $session.WaitForExit(15000)) {
                Write-HpWarn 'the device session did not quit; stopping it'
                try { $session.Kill() } catch { }
            }
        }
        Write-HpNote "device session exit code: $($session.ExitCode)"
        $session.Dispose()
    }
}

$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("device-recovery session, $((Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')), commit $(Get-HpCommit)")
$lines.Add(("rig prepared: {0} (rig\rig.txt)" -f $(if ($rigPrepared -and -not $Simulate -and -not $scripted) { 'yes' } else { 'NO (not evidence)' })))
if ($Simulate) { $lines.Add('SIMULATED device (--simulate): a test of this script, not evidence') }
if ($scripted) { $lines.Add('SCRIPTED (-AutoAnswer): no change was made by hand, not evidence') }
foreach ($s in $skipped) { $lines.Add("skipped: $s") }
if (Test-Path -LiteralPath $eventsFile) {
    $s = Get-RecoverySummary $eventsFile
    foreach ($l in $s.Lines) { $lines.Add($l) }
    if ($s.Unrecovered -gt 0 -or $s.Flagged -gt 0 -or $s.Steps -eq 0) { $exitCode = 1 }
} else {
    $lines.Add('no events file was written')
    $exitCode = 1
}
Set-Content -LiteralPath $summaryFile -Value $lines -Encoding UTF8
Write-HpStep 'summary'
$lines | ForEach-Object { Write-HpNote $_ }
Write-HpNote "written: $summaryFile"
exit $exitCode
