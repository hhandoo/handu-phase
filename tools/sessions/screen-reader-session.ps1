# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Guided screen-reader session: Narrator and NVDA on the application's transport, track list
    and mixer.

.DESCRIPTION
    Starts handuphase on the demonstration session with three tracks (Kick, Snare, Hats):

        handuphase --tracks 3 --settings-dir <Out>\settings

    The settings folder is a new one inside -Out holding settings.json with the update check
    off, so the first-start question does not appear, no request is made, and your own settings
    and layout are not touched. The application makes no sound (no audio device is used).

    Then, for Narrator (Win+Ctrl+Enter starts and stops it) and for NVDA if it is installed, the
    script walks you through a list of checks: the transport buttons, each of the three track
    names, the arm, mute and solo toggles and their states, a fader's value before and after
    moving it with the keyboard, and the meters. For each check it asks what the screen reader
    said (free text) and whether that was correct, and writes screen-reader-results.csv.

    Switch between the application (to do the step) and this window (to answer) with Alt+Tab.

.PARAMETER App
    Path of handuphase.exe.
.PARAMETER Out
    Output folder; default .\screen-reader-session-<timestamp>.
.PARAMETER Readers
    Screen readers to go through (default Narrator, NVDA). NVDA is skipped if it is not found.
.PARAMETER AutoAnswer
    Test hook: every question takes its default answer without waiting, so that the whole
    script runs with no one listening (run-all.ps1 -Simulate). The application is started and
    closed as in a real session, but nothing is heard: each row's "heard" says SCRIPTED and its
    "mode" column is "scripted", never evidence.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$App,
    [string]$Out,
    [ValidateSet('Narrator', 'NVDA')][string[]]$Readers = @('Narrator', 'NVDA'),
    [switch]$AutoAnswer
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3.0
if (-not (Get-Module HpSession)) { Import-Module (Join-Path $PSScriptRoot 'HpSession.psm1') -DisableNameChecking }

try {
    $exe = Resolve-HpExecutable -Path $App -What 'handuphase'
} catch {
    Write-Host "screen-reader-session: $($_.Exception.Message)" -ForegroundColor Red
    exit 2
}
$Out = New-HpOutDir -Out $Out -Prefix 'screen-reader-session'
if ($AutoAnswer) { Set-HpScripted $true }
$mode = $(if (Test-HpScripted) { 'scripted' } else { 'by hand' })
$csvFile = Join-Path $Out 'screen-reader-results.csv'

# Each check: what to do in the application, and what a correct announcement contains.
$checks = @(
    @{ Id = 'transport-play'; Area = 'transport'; Do = 'Move to the Play button (Tab or the screen reader''s navigation).'; Expect = 'Play, button (description: Starts playback)' },
    @{ Id = 'transport-stop'; Area = 'transport'; Do = 'Move to the Stop button.'; Expect = 'Stop, button' },
    @{ Id = 'transport-start'; Area = 'transport'; Do = 'Move to the |< button.'; Expect = 'Return to start, button' },
    @{ Id = 'transport-record'; Area = 'transport'; Do = 'Move to the Rec button.'; Expect = 'Record, button' },
    @{ Id = 'transport-state'; Area = 'transport'; Do = 'Move to the transport state text.'; Expect = 'Transport state: Stopped' },
    @{ Id = 'transport-play-state'; Area = 'transport'; Do = 'Press Play (Space on the Play button), then move to the transport state text, then press Stop.'; Expect = 'Transport state: Playing' },
    @{ Id = 'transport-position'; Area = 'transport'; Do = 'Move to the position display.'; Expect = 'Position, with the time' },
    @{ Id = 'track-1'; Area = 'tracks'; Do = 'In the Tracks list, move to the first track.'; Expect = 'Kick, with its kind (Audio track)' },
    @{ Id = 'track-2'; Area = 'tracks'; Do = 'Move to the second track.'; Expect = 'Snare, with its kind' },
    @{ Id = 'track-3'; Area = 'tracks'; Do = 'Move to the third track.'; Expect = 'Hats, with its kind' },
    @{ Id = 'arm-before'; Area = 'mixer'; Do = 'In the Mixer, move to the R button of channel Kick.'; Expect = 'Arm Kick, toggle button, not pressed' },
    @{ Id = 'arm-after'; Area = 'mixer'; Do = 'Press Space on it.'; Expect = 'Arm Kick, pressed (on)' },
    @{ Id = 'mute-before'; Area = 'mixer'; Do = 'Move to the M button of channel Kick.'; Expect = 'Mute Kick, toggle button, not pressed' },
    @{ Id = 'mute-after'; Area = 'mixer'; Do = 'Press Space on it.'; Expect = 'Mute Kick, pressed (on)' },
    @{ Id = 'solo-before'; Area = 'mixer'; Do = 'Move to the S button of channel Kick.'; Expect = 'Solo Kick, toggle button, not pressed' },
    @{ Id = 'solo-after'; Area = 'mixer'; Do = 'Press Space on it.'; Expect = 'Solo Kick, pressed (on)' },
    @{ Id = 'track-states'; Area = 'tracks'; Do = 'Go back to Kick in the Tracks list.'; Expect = 'Kick, armed, muted, soloed' },
    @{ Id = 'toggles-off'; Area = 'mixer'; Do = 'Press Space again on R, M and S of Kick, listening to each.'; Expect = 'each announced as not pressed (off)' },
    @{ Id = 'fader-before'; Area = 'mixer'; Do = 'Move to the fader of channel Kick.'; Expect = 'Volume Kick, slider, with its value in dB' },
    @{ Id = 'fader-after'; Area = 'mixer'; Do = 'Press the Up arrow three times (or Page Up once).'; Expect = 'Volume Kick, with the new, higher value in dB' },
    @{ Id = 'meters'; Area = 'meters'; Do = 'Move to the timeline (the area with the waveforms and the level meters).'; Expect = 'Timeline, Waveforms of 3 tracks with level meters' }
)

Write-HpStep 'screen-reader session'
Write-HpNote "application: $exe"
Write-HpNote "results:     $csvFile"
Write-HpNote ('{0} checks per screen reader; readers: {1}' -f $checks.Count, ($Readers -join ', '))
if ($mode -eq 'scripted') { Write-HpNote 'SCRIPTED (-AutoAnswer): nothing is listened to; the answers are not evidence' }

$nvda = $null
foreach ($candidate in @((Join-Path ${env:ProgramFiles(x86)} 'NVDA\nvda.exe'), (Join-Path $env:ProgramFiles 'NVDA\nvda.exe'))) {
    if ($candidate -and (Test-Path -LiteralPath $candidate)) { $nvda = $candidate; break }
}

$settingsDir = Join-Path $Out 'settings'
[void](New-Item -ItemType Directory -Path $settingsDir -Force)
$settingsJson = '{"format": "handuPHASE-settings", "version": 1, "updateCheck": "off"}'
Set-Content -LiteralPath (Join-Path $settingsDir 'settings.json') -Value $settingsJson -Encoding ASCII

$results = New-Object System.Collections.Generic.List[object]
$proc = $null
try {
    Write-HpStep 'step 1: start the application'
    $appArgs = @('--tracks', '3', '--settings-dir', $settingsDir)
    Write-HpNote ("command: handuphase {0}" -f ($appArgs -join ' '))
    if (-not (Confirm-HpStep 'Start the application now?')) { throw 'the application was not started' }
    Add-HpAppStartedBoot 'screen-reader-session'
    $proc = Start-HpProcess -FilePath $exe -Arguments $appArgs
    Start-Sleep -Seconds 3
    if ($proc.HasExited) { throw "the application exited at once (exit code $($proc.ExitCode))" }

    foreach ($reader in $Readers) {
        Write-HpStep "screen reader: $reader"
        if ($reader -eq 'NVDA') {
            if (-not $nvda -and -not (Get-Process -Name 'nvda' -ErrorAction SilentlyContinue)) {
                Write-HpWarn 'NVDA is not installed here; its session stays open'
                $results.Add([pscustomobject]@{ reader = 'NVDA'; check = 'installed'; area = ''; action = ''; expected = 'NVDA installed'; heard = ''; correct = 'not run'; mode = $mode; utc = (Get-Date).ToUniversalTime().ToString('o') })
                continue
            }
            Write-HpNote 'Start NVDA (Ctrl+Alt+N, or from the Start menu), then switch to the application.'
        } else {
            Write-HpNote 'Start Narrator with Win+Ctrl+Enter, then switch to the application (Alt+Tab).'
        }
        if (-not (Confirm-HpStep "Go through the checks with ${reader}?")) {
            $results.Add([pscustomobject]@{ reader = $reader; check = 'session'; area = ''; action = ''; expected = ''; heard = ''; correct = 'skipped'; mode = $mode; utc = (Get-Date).ToUniversalTime().ToString('o') })
            continue
        }
        $n = 0
        foreach ($c in $checks) {
            $n++
            Write-Host ''
            Write-Host ("   [{0} {1}/{2}] {3}" -f $reader, $n, $checks.Count, $c.Do) -ForegroundColor Cyan
            Write-Host ("   expected: {0}" -f $c.Expect)
            $heard = Read-HpText 'What did the screen reader say? (Enter "-" if nothing, "skip" to skip)' -Default 'SCRIPTED: nothing was heard'
            if ($heard -eq 'skip') {
                $correct = 'skipped'
            } else {
                $correct = $(if (Read-HpYesNo 'Correct?') { 'y' } else { 'n' })
            }
            $results.Add([pscustomobject]@{
                    reader = $reader; check = $c.Id; area = $c.Area; action = $c.Do; expected = $c.Expect
                    heard = $heard; correct = $correct; mode = $mode; utc = (Get-Date).ToUniversalTime().ToString('o')
                })
            # Written after every answer, so an interrupted session keeps what was recorded.
            $results | Export-Csv -LiteralPath $csvFile -NoTypeInformation -Encoding UTF8
        }
        Write-HpNote "Stop $reader now if you like ($(if ($reader -eq 'Narrator') { 'Win+Ctrl+Enter' } else { 'NVDA+Q' }))."
    }
} catch {
    Write-Host "screen-reader-session: $($_.Exception.Message)" -ForegroundColor Red
} finally {
    if ($null -ne $proc) {
        if (-not $proc.HasExited) {
            [void]$proc.CloseMainWindow()
            if (-not $proc.WaitForExit(5000)) { try { $proc.Kill() } catch { } }
        }
        $proc.Dispose()
    }
    $results | Export-Csv -LiteralPath $csvFile -NoTypeInformation -Encoding UTF8
}

Write-HpStep 'summary'
foreach ($g in ($results | Group-Object reader)) {
    $yes = @($g.Group | Where-Object { $_.correct -eq 'y' }).Count
    $no = @($g.Group | Where-Object { $_.correct -eq 'n' }).Count
    $other = $g.Count - $yes - $no
    Write-HpNote ('{0}: {1} correct, {2} not correct, {3} skipped or not run{4}' -f $g.Name, $yes, $no, $other, $(if ($mode -eq 'scripted') { ' (SCRIPTED: not evidence)' } else { '' }))
    foreach ($r in ($g.Group | Where-Object { $_.correct -eq 'n' })) {
        Write-HpNote ('  not correct: {0}: heard "{1}", expected "{2}"' -f $r.check, $r.heard, $r.expected)
    }
}
Write-HpNote "written: $csvFile"
if (@($results | Where-Object { $_.correct -ne 'y' }).Count -gt 0 -or $results.Count -eq 0) { exit 1 }
exit 0
