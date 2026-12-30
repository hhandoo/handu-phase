# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Record the conditions of the reference machine and say whether it is prepared.

.DESCRIPTION
    Writes rig.txt to the output folder: OS build, processor, memory, commit and branch, power
    plan, AC or battery, Wi-Fi and Bluetooth radio state, antivirus real-time state, heavy
    processes, CPU load over 10 s, display scale, whether a WPR trace can be recorded, and the
    default render device with the rate and period its shared-mode stream runs at.

    Everything is read only: the script changes no setting. The device probe (only with
    -Harness) opens the default output device in shared mode for about 2 s and plays digital
    silence. No admin rights are needed.

    Exit code 0: prepared. Exit code 1: not prepared; the reasons are listed on screen and in
    rig.txt. Facts that cannot be read are "unknown": a warning normally, a reason for "not
    prepared" with -Strict.

.PARAMETER Out
    Output folder; default .\rig-check-<timestamp>.
.PARAMETER Harness
    Path of hp-timing-harness.exe for the device probe. Without it the device is not probed.
.PARAMETER NoDeviceProbe
    Do not open the device even if -Harness is given.
.PARAMETER Simulate
    Probe with --simulate (tests this script only; the device facts are then not real).
.PARAMETER PlanSetLater
    The calling session switches to High performance itself, so the current plan is recorded
    but not judged.
.PARAMETER Strict
    Unknown facts make the rig "not prepared".
.PARAMETER MaxCpuPercent
    Highest average CPU load over the 10 s sample for a quiet machine (default 10).
.PARAMETER HeavyProcess
    More process names (without .exe) that count as heavy, for example game launchers.
.PARAMETER Yes
    Assume "yes" for every question (dry runs of this script only).
#>
[CmdletBinding()]
param(
    [string]$Out,
    [string]$Harness,
    [switch]$NoDeviceProbe,
    [switch]$Simulate,
    [switch]$PlanSetLater,
    [switch]$Strict,
    [double]$MaxCpuPercent = 10,
    [string[]]$HeavyProcess = @(),
    [switch]$Yes
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3.0
if (-not (Get-Module HpSession)) { Import-Module (Join-Path $PSScriptRoot 'HpSession.psm1') -DisableNameChecking }
Set-HpAssumeYes $Yes.IsPresent

$Out = New-HpOutDir -Out $Out -Prefix 'rig-check'
$rigFile = Join-Path $Out 'rig.txt'
$lines = New-Object System.Collections.Generic.List[string]
$notPrepared = New-Object System.Collections.Generic.List[string]
$unknown = New-Object System.Collections.Generic.List[string]

function Add-Fact([string]$Key, [string]$Value) {
    $script:lines.Add(('{0}: {1}' -f $Key, $Value))
    Write-HpNote ('{0}: {1}' -f $Key, $Value)
}
function Add-NotPrepared([string]$Reason) {
    $script:notPrepared.Add($Reason)
    Write-HpWarn "not prepared: $Reason"
}
function Add-Unknown([string]$Reason) {
    $script:unknown.Add($Reason)
    Write-HpWarn "unknown: $Reason"
}

Write-HpStep 'rig check: records the conditions of this machine (read only)'
Write-HpNote "output: $rigFile"
Write-HpNote 'Nothing is changed. Wi-Fi and Bluetooth are switched off by you, by hand, if needed.'
if (-not (Confirm-HpStep 'Read the machine conditions now?')) {
    Write-HpNote 'rig check skipped'
    exit 1
}

Add-Fact 'checked (UTC)' ((Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ'))
Add-Fact 'checked (local)' ((Get-Date).ToString('yyyy-MM-dd HH:mm:ss zzz'))

# --- OS, processor, memory ------------------------------------------------------------------
Write-HpStep 'operating system, processor and memory'
try {
    $os = Get-CimInstance Win32_OperatingSystem
    $cv = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
    $ubr = if ($cv.PSObject.Properties['UBR']) { $cv.UBR } else { '?' }
    $display = if ($cv.PSObject.Properties['DisplayVersion']) { $cv.DisplayVersion } else { '?' }
    Add-Fact 'os' ("{0}, version {1}, build {2}.{3}" -f $os.Caption, $display, $os.BuildNumber, $ubr)
    $build = [int]$os.BuildNumber
    if ($build -ne 26100 -and $build -ne 26200) {
        Add-Fact 'os note' 'outside the planned 24H2/25H2 window (an accepted limit of the reference machine)'
    }
    Add-Fact 'last boot' ($os.LastBootUpTime.ToString('yyyy-MM-dd HH:mm:ss'))
    Add-Fact 'memory' ("{0:N0} GB" -f ($os.TotalVisibleMemorySize / 1MB))
} catch {
    Add-Unknown "operating system: $($_.Exception.Message)"
}
try {
    foreach ($cpu in @(Get-CimInstance Win32_Processor)) {
        Add-Fact 'processor' ("{0}; {1} cores, {2} logical processors" -f $cpu.Name.Trim(), $cpu.NumberOfCores, $cpu.NumberOfLogicalProcessors)
    }
} catch {
    Add-Unknown "processor: $($_.Exception.Message)"
}

# --- commit -------------------------------------------------------------------------------------
Write-HpStep 'source tree'
$repo = Get-HpRepoRoot
$commit = Get-HpCommit -Repo $repo
Add-Fact 'commit' $commit
$branch = Invoke-HpProcess -FilePath 'git.exe' -Arguments @('-C', $repo, 'rev-parse', '--abbrev-ref', 'HEAD')
Add-Fact 'branch' $(if ($branch.ExitCode -eq 0) { $branch.StdOut.Trim() } else { 'unknown' })
$status = Invoke-HpProcess -FilePath 'git.exe' -Arguments @('-C', $repo, 'status', '--porcelain', '--untracked-files=no')
if ($status.ExitCode -eq 0) {
    $changed = @($status.StdOut -split "`n" | Where-Object { $_.Trim() -ne '' }).Count
    Add-Fact 'working tree' $(if ($changed -eq 0) { 'clean (tracked files)' } else { "$changed tracked file(s) changed" })
} else {
    Add-Unknown 'git status'
}
if ($commit -eq 'unknown') { Add-Unknown 'commit' }
Write-HpNote 'Only trusted branches may run on the reference machine (your own, or reviewed and merged).'
if ($Yes) {
    Add-Fact 'trusted branch' 'not asked (-Yes)'
} elseif (Read-HpYesNo 'Is the branch above a trusted branch?') {
    Add-Fact 'trusted branch' 'yes, confirmed by the person running the check'
} else {
    Add-Fact 'trusted branch' 'no'
    Add-NotPrepared 'the branch is not a trusted branch'
}

# --- power ----------------------------------------------------------------------------------------
Write-HpStep 'power plan and power source'
$plan = Get-HpPowerPlan
Add-Fact 'power plan' ("{0} ({1})" -f $plan.Name, $plan.Guid)
if ($plan.Guid -eq '') {
    Add-Unknown 'power plan'
} elseif ($plan.Guid -ne (Get-HpHighPerformanceGuid)) {
    if ($PlanSetLater) {
        Add-Fact 'power plan note' 'the session switches to High performance for its runs and restores the plan afterwards'
    } else {
        Add-NotPrepared 'the power plan is not High performance'
    }
}
try {
    Add-Type -AssemblyName System.Windows.Forms
    $ps = [System.Windows.Forms.SystemInformation]::PowerStatus
    Add-Fact 'power source' ("{0} (battery: {1})" -f $ps.PowerLineStatus, $ps.BatteryChargeStatus)
    if ($ps.PowerLineStatus -eq [System.Windows.Forms.PowerLineStatus]::Offline) {
        Add-NotPrepared 'running on battery, not on AC'
    } elseif ($ps.PowerLineStatus -ne [System.Windows.Forms.PowerLineStatus]::Online) {
        Add-Unknown 'power source'
    }
} catch {
    Add-Unknown "power source: $($_.Exception.Message)"
}

# --- radios ---------------------------------------------------------------------------------------
Write-HpStep 'Wi-Fi and Bluetooth (read only)'
$radioState = @{}
try {
    # Windows.Devices.Radios gives the radio switch state itself; read only.
    Add-Type -AssemblyName System.Runtime.WindowsRuntime
    $null = [Windows.Devices.Radios.Radio, Windows.System.Devices, ContentType = WindowsRuntime]
    $asTask = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
        $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
    } | Select-Object -First 1
    $listType = [System.Collections.Generic.IReadOnlyList[Windows.Devices.Radios.Radio]]
    $task = $asTask.MakeGenericMethod($listType).Invoke($null, @([Windows.Devices.Radios.Radio]::GetRadiosAsync()))
    if ($task.Wait(5000)) {
        foreach ($radio in $task.Result) {
            Add-Fact ("radio {0}" -f $radio.Kind) ("{0} ({1})" -f $radio.State, $radio.Name)
            $kind = [string]$radio.Kind
            $state = [string]$radio.State
            if (-not $radioState.ContainsKey($kind) -or $state -eq 'On') { $radioState[$kind] = $state }
        }
    }
} catch {
    Add-Fact 'radio api' "not available ($($_.Exception.Message))"
}
$wifiAdapters = @()
try {
    $wifiAdapters = @(Get-NetAdapter -ErrorAction Stop | Where-Object {
        $_.PhysicalMediaType -match '802\.11' -or $_.InterfaceDescription -match 'Wi-?Fi|Wireless|WLAN'
    })
    foreach ($a in $wifiAdapters) {
        Add-Fact 'wi-fi adapter' ("{0}: {1}" -f $a.Name, $a.Status)
    }
    if ($wifiAdapters.Count -eq 0) { Add-Fact 'wi-fi adapter' 'none' }
} catch {
    Add-Fact 'wi-fi adapter' "not readable ($($_.Exception.Message))"
}
$btDevices = @()
try {
    # Get-PnpDevice reports "no matching objects" as an error when there is no Bluetooth device.
    $btDevices = @(Get-PnpDevice -PresentOnly -ErrorAction Stop | Where-Object { $_.Class -eq 'Bluetooth' })
    $btRadios = @($btDevices | Where-Object { $_.FriendlyName -match 'Adapter|Radio|Wireless|Bluetooth' -and $_.InstanceId -match '^USB\\|^PCI\\|^BTH\\MS_|^ACPI' })
    foreach ($d in $btRadios) {
        Add-Fact 'bluetooth device' ("{0}: {1}" -f $d.FriendlyName, $d.Status)
    }
    if ($btDevices.Count -eq 0) { Add-Fact 'bluetooth device' 'none' }
} catch {
    Add-Fact 'bluetooth device' "not readable ($($_.Exception.Message))"
}
# Wi-Fi
if ($radioState.ContainsKey('WiFi')) {
    if ($radioState['WiFi'] -eq 'On') { Add-NotPrepared 'Wi-Fi is on' }
} elseif ($wifiAdapters.Count -eq 0) {
    # no Wi-Fi hardware: nothing to switch off
} elseif (@($wifiAdapters | Where-Object { $_.Status -eq 'Up' }).Count -gt 0) {
    Add-NotPrepared 'Wi-Fi is on (an adapter is connected)'
} elseif (@($wifiAdapters | Where-Object { $_.Status -eq 'Disconnected' }).Count -gt 0) {
    Add-Unknown 'Wi-Fi adapter disconnected, but its radio may still be on'
}
# Bluetooth
if ($radioState.ContainsKey('Bluetooth')) {
    if ($radioState['Bluetooth'] -eq 'On') { Add-NotPrepared 'Bluetooth is on' }
} elseif ($btDevices.Count -eq 0) {
    # no Bluetooth hardware
} elseif (@($btDevices | Where-Object { $_.Status -eq 'OK' }).Count -gt 0) {
    Add-Unknown 'Bluetooth devices are working; whether the radio is off cannot be read'
}

# --- antivirus ------------------------------------------------------------------------------------
Write-HpStep 'antivirus real-time protection (read only)'
$avKnown = $false
try {
    $mp = Get-MpComputerStatus -ErrorAction Stop
    Add-Fact 'built-in antivirus real-time protection' $(if ($mp.RealTimeProtectionEnabled) { 'on' } else { 'off' })
    $avKnown = $true
} catch {
    Add-Fact 'built-in antivirus' "status not readable ($($_.Exception.Message))"
}
try {
    $products = @(Get-CimInstance -Namespace 'root/SecurityCenter2' -ClassName AntiVirusProduct -ErrorAction Stop)
    foreach ($p in $products) {
        # productState: the second byte holds the scanner state (0x10 = real-time on).
        $scanner = ([int]$p.productState -shr 8) -band 0xFF
        $rt = if (($scanner -band 0x10) -ne 0) { 'on' } else { 'off' }
        Add-Fact 'registered antivirus' ("{0}: real-time {1} (productState 0x{2:X6})" -f $p.displayName, $rt, [int]$p.productState)
        $avKnown = $true
    }
} catch {
    Add-Fact 'registered antivirus' "not readable ($($_.Exception.Message))"
}
if (-not $avKnown) { Add-Unknown 'antivirus real-time state' }

# --- heavy processes and CPU load --------------------------------------------------------------
Write-HpStep 'heavy processes and CPU load over 10 s (do not use the machine meanwhile)'
$heavyNames = @(
    # compilers and build tools
    'cl', 'link', 'lib', 'clang', 'clang-cl', 'clang++', 'lld-link', 'ld.lld', 'gcc', 'g++', 'cc1', 'cc1plus',
    'msbuild', 'ninja', 'cmake', 'ctest', 'devenv', 'mspdbsrv', 'vbcscompiler', 'rustc', 'cargo', 'javac', 'gradle',
    # browsers
    'msedge', 'chrome', 'firefox'
) + $HeavyProcess
$running = @(Get-Process | Where-Object { $heavyNames -contains $_.ProcessName.ToLowerInvariant() } |
        Group-Object ProcessName | ForEach-Object { "{0} x{1}" -f $_.Name, $_.Count })
Add-Fact 'heavy processes' $(if ($running.Count -eq 0) { 'none' } else { $running -join ', ' })
if ($running.Count -gt 0) { Add-NotPrepared "heavy processes are running: $($running -join ', ')" }

$logical = [Environment]::ProcessorCount
$before = @{}
foreach ($p in Get-Process) {
    try { $before[$p.Id] = @{ Name = $p.ProcessName; Cpu = $p.TotalProcessorTime.TotalMilliseconds } } catch { }
}
$samples = New-Object System.Collections.Generic.List[double]
$watch = [System.Diagnostics.Stopwatch]::StartNew()
try {
    for ($i = 0; $i -lt 10; $i++) {
        $t = Get-CimInstance Win32_PerfFormattedData_PerfOS_Processor -Filter "Name='_Total'"
        $samples.Add([double]$t.PercentProcessorTime)
        Start-Sleep -Milliseconds 1000
    }
} catch {
    Write-HpWarn "processor counter not readable: $($_.Exception.Message)"
}
$elapsedMs = $watch.Elapsed.TotalMilliseconds
$busy = New-Object System.Collections.Generic.List[string]
$sumMs = 0.0
foreach ($p in Get-Process) {
    if (-not $before.ContainsKey($p.Id) -or $p.Id -eq 0) { continue }
    try { $ms = $p.TotalProcessorTime.TotalMilliseconds - $before[$p.Id].Cpu } catch { continue }
    if ($ms -lt 0) { continue }
    $sumMs += $ms
    $share = 100.0 * $ms / ($elapsedMs * $logical)
    if ($share -ge 1.0 -and $p.Id -ne $PID) {
        $busy.Add(("{0} {1:N1} %" -f $p.ProcessName, $share))
    }
}
if ($samples.Count -gt 0) {
    $avg = ($samples | Measure-Object -Average).Average
    $max = ($samples | Measure-Object -Maximum).Maximum
} else {
    $avg = 100.0 * $sumMs / ($elapsedMs * $logical)
    $max = $avg
}
Add-Fact 'cpu load over 10 s' ("average {0:N1} %, highest second {1:N1} % ({2} logical processors)" -f $avg, $max, $logical)
Add-Fact 'processes over 1 % of the machine' $(if ($busy.Count -eq 0) { 'none' } else { $busy -join ', ' })
$topMemory = @(Get-Process | Sort-Object WorkingSet64 -Descending | Select-Object -First 5 |
        ForEach-Object { '{0} {1:N0} MB' -f $_.ProcessName, ($_.WorkingSet64 / 1MB) })
Add-Fact 'largest processes by memory' ($topMemory -join ', ')
if ($avg -gt $MaxCpuPercent) {
    Add-NotPrepared ("CPU load {0:N1} % is above {1} % (the machine is not quiet)" -f $avg, $MaxCpuPercent)
}

# --- display ----------------------------------------------------------------------------------
Write-HpStep 'displays'
try {
    $screens = [System.Windows.Forms.Screen]::AllScreens
    Add-Fact 'monitors' $screens.Count
    foreach ($vc in @(Get-CimInstance Win32_VideoController | Where-Object { $_.CurrentHorizontalResolution })) {
        Add-Fact 'display resolution' ('{0}x{1} at {2} Hz' -f $vc.CurrentHorizontalResolution, $vc.CurrentVerticalResolution, $vc.CurrentRefreshRate)
    }
    $wm = Get-ItemProperty 'HKCU:\Control Panel\Desktop\WindowMetrics' -ErrorAction SilentlyContinue
    if ($null -ne $wm -and $wm.PSObject.Properties['AppliedDPI']) {
        Add-Fact 'display scale (primary, at sign-in)' ("{0} % ({1} dpi)" -f [math]::Round($wm.AppliedDPI * 100 / 96), $wm.AppliedDPI)
    }
} catch {
    Add-Unknown "displays: $($_.Exception.Message)"
}

# --- tracing ------------------------------------------------------------------------------------
Write-HpStep 'performance trace (WPR)'
$elevated = Test-HpElevated
$wpr = Get-Command 'wpr.exe' -ErrorAction SilentlyContinue
Add-Fact 'elevated' $(if ($elevated) { 'yes' } else { 'no' })
Add-Fact 'wpr' $(if ($wpr) { $wpr.Source } else { 'not found' })
Add-Fact 'trace available' $(if ($elevated -and $wpr) { 'yes' } else { 'no (needs an elevated session and wpr.exe)' })

# --- audio device -------------------------------------------------------------------------------
Write-HpStep 'default render device'
if ($Harness -and -not $NoDeviceProbe) {
    $exe = Resolve-HpExecutable -Path $Harness -What 'hp-timing-harness'
    Write-HpNote 'The probe opens the default output device in shared mode for about 2 s and plays digital silence.'
    if (Confirm-HpStep 'Probe the device now?') {
        $probeArgs = @('--runs', '1', '--seconds', '2', '--edits', '0')
        if ($Simulate) { $probeArgs += '--simulate' }
        $r = Invoke-HpProcess -FilePath $exe -Arguments $probeArgs -LogFile (Join-Path $Out 'device-probe.log') -TimeoutSeconds 60
        if ($r.StdOut -match 'run 1: device "([^"]*)", (\d+) Hz, period (\d+) frames') {
            $rate = [int]$Matches[2]
            Add-Fact 'default render device' $Matches[1]
            Add-Fact 'shared-mode stream' ("{0} Hz, period {1} frames{2}" -f $rate, $Matches[3], $(if ($Simulate) { ' (SIMULATED, not the device)' } else { '' }))
            if ($rate -ne 48000) { Add-NotPrepared "the device runs at $rate Hz, not 48000 Hz" }
        } else {
            Add-Fact 'default render device' "probe failed (exit code $($r.ExitCode)); see device-probe.log"
            Add-NotPrepared 'the default output device could not be opened'
        }
    } else {
        Add-Unknown 'default render device (probe skipped)'
    }
} else {
    Add-Unknown 'default render device (not probed: give -Harness)'
}

# --- note -------------------------------------------------------------------------------------
Write-HpStep 'note'
if ($Yes) {
    Add-Fact 'note from the person running the check' 'not asked (-Yes)'
} else {
    $note = Read-HpText 'Anything else running or unusual (antivirus state if unknown, other apps)? Enter for none'
    Add-Fact 'note from the person running the check' $(if ([string]::IsNullOrWhiteSpace($note)) { 'none' } else { $note.Trim() })
}

# --- verdict ------------------------------------------------------------------------------------
$reasons = New-Object System.Collections.Generic.List[string]
foreach ($r in $notPrepared) { $reasons.Add($r) }
if ($Strict) { foreach ($u in $unknown) { $reasons.Add("unknown: $u") } }
$lines.Add('')
foreach ($u in $unknown) { $lines.Add("unknown: $u") }
if ($reasons.Count -eq 0) {
    $lines.Add('prepared: yes' + $(if ($Strict) { ' (strict)' } else { '' }))
} else {
    $lines.Add('prepared: no' + $(if ($Strict) { ' (strict)' } else { '' }))
    foreach ($r in $reasons) { $lines.Add("not prepared: $r") }
}
Set-Content -LiteralPath $rigFile -Value $lines -Encoding UTF8

Write-HpStep 'result'
if ($reasons.Count -eq 0) {
    Write-Host '   PREPARED' -ForegroundColor Green
    if ($unknown.Count -gt 0) { Write-HpNote "$($unknown.Count) fact(s) unknown; -Strict would fail on them" }
    Write-HpNote "written: $rigFile"
    exit 0
}
Write-Host '   NOT PREPARED:' -ForegroundColor Yellow
foreach ($r in $reasons) { Write-Host "   - $r" }
Write-HpNote "written: $rigFile"
exit 1
