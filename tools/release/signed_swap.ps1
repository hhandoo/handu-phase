# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
<#
.SYNOPSIS
    Signed-swap test: sign a copy of a deployed package with a throwaway test certificate, replace
    Qt6Core.dll with an unsigned copy, and check that every program still starts and exits normally.

.DESCRIPTION
    The test shows that signing a package does not stop a user from replacing a Qt library
    (ADR 0001, ADR 0013 item 11). Decision D-65 approves, for this test only, a local, throwaway,
    self-signed code-signing certificate in the current user's store. It is never used for a
    release and never published. This script creates it and removes it again, also when a step
    fails. New-SelfSignedCertificate puts the certificate into Cert:\CurrentUser\My and a copy
    (without the private key) into Cert:\CurrentUser\CA; the script removes it from every
    current-user store it is found in, and checks all of them afterwards. No administrator rights
    and no network access are needed.

    Steps:
      1. copy the package to a temporary folder next to it (same drive); the package itself is not
         changed. With -QtDir, the offscreen platform plug-in (platforms/qoffscreen.dll) is added to
         the copy, as in the dry run's test-only copy, so that handuphase.exe can run without a
         display;
      2. remove leftovers of an interrupted earlier run (certificates with the test subject in any
         current-user store), then create the certificate in Cert:\CurrentUser\My with
         New-SelfSignedCertificate -Type CodeSigningCert, subject
         "CN=handuPHASE signed-swap test (throwaway)", valid for one day, private key not
         exportable. It is never put into a trusted store (Root, AuthRoot, TrustedPublisher,
         TrustedPeople), and the script checks that it is in none of them;
      3. sign every .exe and .dll of the copy with signtool (/sha1 <thumbprint> /fd SHA256, no time
         stamp server);
      4. check that every file carries a signature by that certificate (Get-AuthenticodeSignature;
         the status is UnknownError or NotTrusted because the root is not trusted);
      5. replace Qt6Core.dll in the copy with the unsigned file of the original package, and record
         its SHA-256 and that it has no signature;
      6. start each program of the copy: handuphase.exe on the offscreen platform with the software
         Qt Quick back end and the update check off (it closes its window after -QuitAfterMs and
         must exit with 0; the script also records which Qt6Core.dll the process loaded),
         hp-render.exe --help (exit 0) and hp-scanner.exe without arguments (exit 2, the usage
         error it returns after restricting its DLL search; 3 would mean that restriction failed);
      7. finally: remove the certificate by thumbprint from every current-user store it is in
         (My, with its private key, and CA), check that no certificate with the test subject is
         left in any current-user store, and delete the temporary folder;
      8. write signed-swap-result.json and signed-swap-result.md to -Out.

    Exit codes: 0 every step passed, 1 a step failed, 2 usage or configuration error.

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools/release/signed_swap.ps1 `
        -Package build/release-dry-run/package -QtDir <Qt>/6.12.1/msvc2022_64 -Out build/signed-swap
#>
[CmdletBinding()]
param(
    # The deployed package folder (from tools/release/dry_run.py or deploy.py).
    [Parameter(Mandatory = $true)]
    [string] $Package,

    # Qt installation the package was deployed from; supplies platforms/qoffscreen.dll for the
    # headless run of handuphase.exe. Required when the package contains handuphase.exe.
    [string] $QtDir,

    # Folder for the result files. Default: build/signed-swap in the repository.
    [string] $Out,

    # signtool.exe; default: the newest one under the Windows 10/11 SDK bin folders (x64).
    [string] $SignTool,

    # How long handuphase.exe runs before it closes its window.
    [ValidateRange(500, 30000)]
    [int] $QuitAfterMs = 3000,

    # Time limit for each program.
    [ValidateRange(5, 60)]
    [int] $TimeoutSeconds = 60
)

Set-StrictMode -Version 3.0
$ErrorActionPreference = 'Stop'

$CertSubject = 'CN=handuPHASE signed-swap test (throwaway)'
$SwapName = 'Qt6Core.dll'

function Find-SignTool {
    $roots = @()
    foreach ($base in @(${env:ProgramFiles(x86)}, $env:ProgramFiles)) {
        if ($base) { $roots += (Join-Path $base 'Windows Kits\10\bin') }
    }
    $found = @()
    foreach ($root in $roots) {
        if (-not (Test-Path -LiteralPath $root)) { continue }
        foreach ($dir in Get-ChildItem -LiteralPath $root -Directory) {
            $version = $null
            if (-not [version]::TryParse($dir.Name, [ref] $version)) { continue }
            $candidate = Join-Path $dir.FullName 'x64\signtool.exe'
            if (Test-Path -LiteralPath $candidate) {
                $found += [pscustomobject]@{ Version = $version; Path = $candidate }
            }
        }
    }
    if ($found.Count -eq 0) { return $null }
    return ($found | Sort-Object Version -Descending | Select-Object -First 1).Path
}

function Get-RelativePath([string] $Base, [string] $Full) {
    $b = $Base.TrimEnd('\') + '\'
    if ($Full.StartsWith($b, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $Full.Substring($b.Length).Replace('\', '/')
    }
    return $Full
}

function Get-TestCertificate {
    <# Every certificate with the test subject (or the given thumbprint) in any current-user store. #>
    param([string] $Subject, [string] $Thumbprint)
    $found = @()
    foreach ($store in Get-ChildItem Cert:\CurrentUser) {
        # Build the path from the store name: a store's own PSPath does not name the location.
        $items = @()
        try { $items = @(Get-ChildItem -LiteralPath ('Cert:\CurrentUser\' + $store.Name) -ErrorAction Stop) } catch { continue }
        foreach ($c in $items) {
            if (-not ($c -is [System.Security.Cryptography.X509Certificates.X509Certificate2])) { continue }
            if (($Subject -and $c.Subject -eq $Subject) -or ($Thumbprint -and $c.Thumbprint -eq $Thumbprint)) {
                $found += [pscustomobject]@{ Store = $store.Name; Thumbprint = $c.Thumbprint; HasPrivateKey = $c.HasPrivateKey }
            }
        }
    }
    return $found
}

function Remove-TestCertificate {
    <# Removes the listed certificates; the private key goes with the copy that holds it. Returns the number removed. #>
    param([object[]] $Certificates)
    $removed = 0
    foreach ($c in $Certificates) {
        $path = 'Cert:\CurrentUser\{0}\{1}' -f $c.Store, $c.Thumbprint
        try {
            if ($c.HasPrivateKey) { Remove-Item -LiteralPath $path -DeleteKey -ErrorAction Stop }
            else { Remove-Item -LiteralPath $path -ErrorAction Stop }
            $removed++
        } catch {
            Write-Host ("could not remove {0}: {1}" -f $path, $_.Exception.Message)
        }
    }
    return $removed
}

function Invoke-Program {
    param([string] $Exe, [string[]] $Arguments, [hashtable] $Environment, [string] $WorkingDirectory,
          [int] $TimeoutSeconds, [string] $WatchModule)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $quoted = foreach ($a in $Arguments) { if ($a -match '[\s"]') { '"' + ($a -replace '"', '\"') + '"' } else { $a } }
    $psi.Arguments = ($quoted -join ' ')
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $psi.WorkingDirectory = $WorkingDirectory
    if ($Environment) {
        foreach ($k in $Environment.Keys) { $psi.EnvironmentVariables[$k] = $Environment[$k] }
    }
    $p = [System.Diagnostics.Process]::Start($psi)
    $stdout = $p.StandardOutput.ReadToEndAsync()
    $stderr = $p.StandardError.ReadToEndAsync()
    $loaded = $null
    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    while (-not $p.HasExited -and (Get-Date) -lt $deadline) {
        if ($WatchModule -and -not $loaded) {
            try {
                $p.Refresh()
                foreach ($m in $p.Modules) {
                    if ($m.ModuleName -ieq $WatchModule) { $loaded = $m.FileName; break }
                }
            } catch { }
        }
        Start-Sleep -Milliseconds 50
    }
    $timedOut = $false
    if (-not $p.HasExited) {
        $timedOut = $true
        try { $p.Kill() } catch { }
    }
    $p.WaitForExit()
    $exit = $p.ExitCode
    return [pscustomobject]@{
        ExitCode = $exit
        TimedOut = $timedOut
        Stdout   = $stdout.Result
        Stderr   = $stderr.Result
        Loaded   = $loaded
    }
}

# ---------------------------------------------------------------------------------------------
# Arguments
# ---------------------------------------------------------------------------------------------
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not (Test-Path -LiteralPath $Package -PathType Container)) {
    Write-Error "package folder not found: $Package" -ErrorAction Continue
    exit 2
}
$Package = (Resolve-Path -LiteralPath $Package).Path
if (-not (Test-Path -LiteralPath (Join-Path $Package $SwapName))) {
    Write-Error "the package has no $SwapName (deploy it from a build with HP_BUILD_UI=ON)" -ErrorAction Continue
    exit 2
}
$hasUi = Test-Path -LiteralPath (Join-Path $Package 'handuphase.exe')
$offscreen = $null
if ($hasUi) {
    if (-not $QtDir) {
        Write-Error '-QtDir is required for the headless run of handuphase.exe' -ErrorAction Continue
        exit 2
    }
    $offscreen = Join-Path $QtDir 'plugins\platforms\qoffscreen.dll'
    if (-not (Test-Path -LiteralPath $offscreen)) {
        Write-Error "offscreen platform plug-in not found: $offscreen" -ErrorAction Continue
        exit 2
    }
}
if (-not $SignTool) { $SignTool = Find-SignTool }
if (-not $SignTool -or -not (Test-Path -LiteralPath $SignTool)) {
    Write-Error 'signtool.exe not found (install the Windows 10/11 SDK or pass -SignTool)' -ErrorAction Continue
    exit 2
}
if (-not $Out) { $Out = Join-Path $repo 'build\signed-swap' }
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$Out = (Resolve-Path -LiteralPath $Out).Path

$commit = ''
try { $commit = (& git -C $repo rev-parse HEAD 2>$null) } catch { }
$result = [ordered]@{
    format            = 'handuPHASE-signed-swap'
    version           = 1
    date              = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
    commit            = "$commit".Trim()
    windows           = [System.Environment]::OSVersion.Version.ToString()
    signtool          = (Split-Path -Leaf (Split-Path -Parent (Split-Path -Parent $SignTool))) + '/x64/signtool.exe'
    certificate       = [ordered]@{ subject = $CertSubject; thumbprint = ''; not_after = ''; exportable = $false;
                                    stores = @(); in_trusted_store = $false; removed = $false;
                                    leftovers_found = 0; leftovers_removed = 0; left_after = @() }
    steps             = @()
    signed            = @()
    swap              = $null
    programs          = @()
    temp_folder_removed = $false
    outcome           = 'FAIL'
}
$failed = $false
function Add-Step([string] $Name, [bool] $Ok, [string] $Detail) {
    $script:result.steps += [ordered]@{ step = $Name; status = $(if ($Ok) { 'PASS' } else { 'FAIL' }); detail = $Detail }
    if (-not $Ok) { $script:failed = $true }
    $mark = 'PASS'
    if (-not $Ok) { $mark = 'FAIL' }
    Write-Host ("[{0}] {1}: {2}" -f $mark, $Name, $Detail)
}

# The temporary folder is next to the package, so it is on the same drive.
$work = Join-Path (Split-Path -Parent $Package) ('signed-swap-' + [guid]::NewGuid().ToString('N').Substring(0, 12))
$copy = Join-Path $work 'package-signed'
$cert = $null

try {
    # 1. Copy the package.
    New-Item -ItemType Directory -Path $work | Out-Null
    Copy-Item -LiteralPath $Package -Destination $copy -Recurse
    $extra = ''
    if ($hasUi) {
        New-Item -ItemType Directory -Force -Path (Join-Path $copy 'platforms') | Out-Null
        Copy-Item -LiteralPath $offscreen -Destination (Join-Path $copy 'platforms\qoffscreen.dll')
        $extra = '; platforms/qoffscreen.dll added from the Qt installation (test-only, as in the dry run)'
    }
    $sameDrive = ([System.IO.Path]::GetPathRoot($work) -ieq [System.IO.Path]::GetPathRoot($Package))
    Add-Step 'copy the package to a temporary folder on the same drive' $sameDrive `
        ("{0} files copied{1}" -f (Get-ChildItem -LiteralPath $copy -Recurse -File).Count, $extra)

    # 2. The throwaway certificate. Leftovers of an interrupted earlier run (same subject, in any
    #    current-user store) go first.
    $leftovers = @(Get-TestCertificate -Subject $CertSubject)
    $result.certificate.leftovers_found = $leftovers.Count
    $result.certificate.leftovers_removed = Remove-TestCertificate $leftovers
    $leftoverText = 'none'
    if ($leftovers.Count -gt 0) {
        $leftoverText = ('{0} of {1} removed ({2})' -f $result.certificate.leftovers_removed, $leftovers.Count,
            (($leftovers | ForEach-Object { '{0} in {1}' -f $_.Thumbprint, $_.Store }) -join ', '))
    }
    Add-Step 'remove leftovers of earlier runs from every current-user store' `
        ($result.certificate.leftovers_removed -eq $leftovers.Count) $leftoverText
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $CertSubject `
        -CertStoreLocation 'Cert:\CurrentUser\My' -NotAfter (Get-Date).AddDays(1) `
        -KeyExportPolicy NonExportable -KeyAlgorithm RSA -KeyLength 3072 -HashAlgorithm SHA256
    $result.certificate.thumbprint = $cert.Thumbprint
    $result.certificate.not_after = $cert.NotAfter.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')
    $stores = @(Get-TestCertificate -Thumbprint $cert.Thumbprint | ForEach-Object { $_.Store } | Sort-Object -Unique)
    $result.certificate.stores = $stores
    $trustedNames = @('Root', 'AuthRoot', 'TrustedPublisher', 'TrustedPeople')
    $inTrusted = @($stores | Where-Object { $trustedNames -contains $_ }).Count -gt 0
    if (-not $inTrusted) {
        $inTrusted = @(foreach ($n in $trustedNames) {
                Get-ChildItem -LiteralPath "Cert:\LocalMachine\$n" -ErrorAction SilentlyContinue |
                    Where-Object { $_.Thumbprint -eq $cert.Thumbprint }
            }).Count -gt 0
    }
    $result.certificate.in_trusted_store = $inTrusted
    $ekuOk = @($cert.EnhancedKeyUsageList | Where-Object { $_.ObjectId -eq '1.3.6.1.5.5.7.3.3' }).Count -eq 1
    Add-Step 'create the throwaway code-signing certificate (current user, 1 day, key not exportable)' `
        ($ekuOk -and -not $inTrusted -and $cert.HasPrivateKey -and ($stores -contains 'My')) `
        ("thumbprint {0}, valid until {1}, code-signing usage: {2}, current-user stores holding it: {3}, in a trusted store: {4}" -f `
            $cert.Thumbprint, $result.certificate.not_after, $ekuOk, ($stores -join ', '), $inTrusted)

    # 3./4. Sign every .exe and .dll of the copy and check each signature.
    $files = @(Get-ChildItem -LiteralPath $copy -Recurse -File | Where-Object { $_.Extension -in '.exe', '.dll' } |
               Sort-Object FullName)
    $signFailures = 0
    foreach ($f in $files) {
        $before = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash
        # Through Process, not "& signtool 2>&1": with $ErrorActionPreference = 'Stop', Windows
        # PowerShell 5.1 would turn signtool's standard error into a terminating error.
        $s = Invoke-Program -Exe $SignTool -Arguments @('sign', '/sha1', $cert.Thumbprint, '/s', 'My', '/fd', 'SHA256', '/q', $f.FullName) `
                            -WorkingDirectory $work -TimeoutSeconds $TimeoutSeconds
        $signOut = ("{0}`n{1}" -f $s.Stdout, $s.Stderr)
        $signExit = $s.ExitCode
        $sig = Get-AuthenticodeSignature -LiteralPath $f.FullName
        $thumb = ''
        if ($sig.SignerCertificate) { $thumb = $sig.SignerCertificate.Thumbprint }
        $after = (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash
        $ok = ($signExit -eq 0) -and ($thumb -eq $cert.Thumbprint) -and ($before -ne $after) -and
              ("$($sig.Status)" -in 'UnknownError', 'NotTrusted')
        if (-not $ok) { $signFailures++ }
        $result.signed += [ordered]@{
            file = (Get-RelativePath $copy $f.FullName); signtool_exit = $signExit
            status = "$($sig.Status)"; signer_thumbprint = $thumb; ok = $ok
            detail = $(if ($ok) { '' } else { ("$signOut").Trim() })
        }
    }
    Add-Step 'sign every .exe and .dll of the copy (SHA-256, no time stamp)' (($files.Count -gt 0) -and ($signFailures -eq 0)) `
        ("{0} files signed by {1}; {2} failed" -f $files.Count, $cert.Thumbprint, $signFailures)
    $statuses = ($result.signed | ForEach-Object { $_.status } | Sort-Object -Unique) -join ', '
    Add-Step 'every signed file carries the test signature (root not trusted)' ($signFailures -eq 0) `
        ("Get-AuthenticodeSignature status: {0}; signer thumbprint {1} on every file" -f $statuses, $cert.Thumbprint)

    # 5. Replace Qt6Core.dll with an unsigned copy: the file of the original package, with any
    #    signature it carries (a Qt installation may ship signed libraries) removed by
    #    signtool remove /s.
    $target = Join-Path $copy $SwapName
    $signedHash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
    $original = Join-Path $Package $SwapName
    $origHash = (Get-FileHash -LiteralPath $original -Algorithm SHA256).Hash
    $origStatus = "$((Get-AuthenticodeSignature -LiteralPath $original).Status)"
    $unsigned = Join-Path $work $SwapName
    Copy-Item -LiteralPath $original -Destination $unsigned
    $removeOut = ''
    $source = 'the file of the original package (it carries no signature)'
    if ($origStatus -ne 'NotSigned') {
        $rm = Invoke-Program -Exe $SignTool -Arguments @('remove', '/s', '/q', $unsigned) -WorkingDirectory $work `
                             -TimeoutSeconds $TimeoutSeconds
        $removeOut = ("exit code {0}; {1} {2}" -f $rm.ExitCode, $rm.Stdout, $rm.Stderr).Trim()
        $source = "the file of the original package (signature status $origStatus) with its signature removed by signtool remove /s"
    }
    Copy-Item -LiteralPath $unsigned -Destination $target -Force
    $swapHash = (Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash
    $swapSig = Get-AuthenticodeSignature -LiteralPath $target
    $result.swap = [ordered]@{
        file = $SwapName; source = $source
        original_sha256 = $origHash; original_status = $origStatus
        test_signed_sha256 = $signedHash
        replacement_sha256 = $swapHash; replacement_status = "$($swapSig.Status)"
    }
    $swapOk = ("$($swapSig.Status)" -eq 'NotSigned') -and ($swapHash -ne $signedHash) -and
              (($origStatus -ne 'NotSigned') -or ($swapHash -eq $origHash))
    $swapDetail = "SHA-256 {0}, signature status {1}; {2} (original SHA-256 {3}, test-signed SHA-256 {4})" -f `
        $swapHash, $swapSig.Status, $source, $origHash, $signedHash
    if ($removeOut -and -not $swapOk) { $swapDetail += "; signtool: $removeOut" }
    Add-Step "replace $SwapName with an unsigned copy" $swapOk $swapDetail

    # 6. Start each program of the copy.
    $programs = @(Get-ChildItem -LiteralPath $copy -File -Filter '*.exe' | Sort-Object Name)
    foreach ($exe in $programs) {
        $runDir = Join-Path $work ('run-' + $exe.BaseName)
        New-Item -ItemType Directory -Path $runDir | Out-Null
        $envVars = @{}
        $watch = $null
        switch ($exe.Name.ToLowerInvariant()) {
            'handuphase.exe' {
                $settings = Join-Path $runDir 'settings'
                New-Item -ItemType Directory -Path $settings | Out-Null
                [System.IO.File]::WriteAllText((Join-Path $settings 'settings.json'),
                    '{"format": "handuPHASE-settings", "version": 1, "updateCheck": "off"}' + "`n")
                $progArgs = @('-platform', 'offscreen', '--settings-dir', $settings, '--quit-after', "$QuitAfterMs", '--tracks', '8')
                $envVars = @{ QT_QPA_PLATFORM = 'offscreen'; QT_QUICK_BACKEND = 'software' }
                $expect = 0
                $mode = "offscreen, software Quick back end, update check off, --quit-after $QuitAfterMs"
                $watch = $SwapName
            }
            'hp-render.exe' { $progArgs = @('--help'); $expect = 0; $mode = '--help' }
            'hp-scanner.exe' { $progArgs = @(); $expect = 2; $mode = 'no arguments (usage error after the DLL search restriction)' }
            default { $progArgs = $null }
        }
        if ($null -eq $progArgs) {
            $result.programs += [ordered]@{ program = $exe.Name; mode = ''; ok = $false; detail = 'no known no-op mode' }
            Add-Step "start $($exe.Name) with the replaced library" $false 'no known no-op mode for this program'
            continue
        }
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $r = Invoke-Program -Exe $exe.FullName -Arguments $progArgs -Environment $envVars -WorkingDirectory $runDir `
                            -TimeoutSeconds $TimeoutSeconds -WatchModule $watch
        $sw.Stop()
        $ok = (-not $r.TimedOut) -and ($r.ExitCode -eq $expect)
        $loadedRel = ''
        if ($watch) {
            $loadedOk = $false
            if ($r.Loaded) {
                $loadedRel = Get-RelativePath $copy $r.Loaded
                $loadedOk = ($r.Loaded -ieq $target)
            }
            $ok = $ok -and $loadedOk
            if ($exe.Name -ieq 'handuphase.exe' -and (Test-Path -LiteralPath (Join-Path $settings 'update-state.txt'))) {
                $ok = $false; $loadedRel += ' (update-state.txt written)'
            }
        }
        $result.programs += [ordered]@{
            program = $exe.Name; mode = $mode; expected_exit = $expect; exit = $r.ExitCode; timed_out = $r.TimedOut
            seconds = [math]::Round($sw.Elapsed.TotalSeconds, 2); loaded_qt6core = $loadedRel; ok = $ok
            stderr_tail = ("$($r.Stderr)".Trim() -split "`n" | Select-Object -Last 5) -join "`n"
        }
        $detail = "{0}: exit {1} (expected {2}) in {3:N2} s" -f $mode, $r.ExitCode, $expect, $sw.Elapsed.TotalSeconds
        if ($r.TimedOut) { $detail += ', timed out' }
        if ($watch) { $detail += "; loaded $SwapName from the copy: " + $(if ($loadedRel) { $loadedRel } else { 'not seen' }) }
        Add-Step "start $($exe.Name) with the replaced library" $ok $detail
    }
} catch {
    Add-Step 'unexpected error' $false ("$($_.Exception.Message)")
} finally {
    # 7. Remove the certificate by thumbprint from every current-user store (My with its private
    #    key, and the copy in CA), check all current-user stores, then delete the temporary folder.
    $removedFrom = @()
    try {
        if ($cert) {
            $copies = @(Get-TestCertificate -Thumbprint $cert.Thumbprint)
            [void](Remove-TestCertificate $copies)
            $removedFrom = @($copies | ForEach-Object { $_.Store } | Sort-Object -Unique)
            # The copy with the private key, also if the search above missed it.
            $mine = 'Cert:\CurrentUser\My\' + $cert.Thumbprint
            if (Test-Path -LiteralPath $mine) { Remove-Item -LiteralPath $mine -DeleteKey -ErrorAction Stop; $removedFrom += 'My' }
        }
        $left = @(Get-TestCertificate -Subject $CertSubject -Thumbprint $(if ($cert) { $cert.Thumbprint } else { '' }))
    } catch {
        $left = @([pscustomobject]@{ Store = '?'; Thumbprint = "check failed: $($_.Exception.Message)"; HasPrivateKey = $false })
    }
    $result.certificate.left_after = @($left | ForEach-Object { '{0} in {1}' -f $_.Thumbprint, $_.Store })
    $result.certificate.removed = ($left.Count -eq 0)
    Add-Step 'remove the certificate from every current-user store' ($left.Count -eq 0) `
        ("removed from: {0}; certificates with the test subject left in any current-user store: {1}" -f `
            $(if ($removedFrom.Count -gt 0) { $removedFrom -join ', ' } else { 'none' }), $left.Count)
    if (Test-Path -LiteralPath $work) {
        try { Remove-Item -LiteralPath $work -Recurse -Force } catch { }
    }
    $result.temp_folder_removed = -not (Test-Path -LiteralPath $work)
    Add-Step 'delete the temporary copy' $result.temp_folder_removed $(if ($result.temp_folder_removed) { 'removed' } else { 'still present' })
}

# 8. Results.
$result.outcome = $(if ($failed) { 'FAIL' } else { 'PASS' })
$utf8 = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText((Join-Path $Out 'signed-swap-result.json'), ($result | ConvertTo-Json -Depth 6) + "`n", $utf8)

$md = New-Object System.Text.StringBuilder
[void]$md.AppendLine('# Signed-swap test result').AppendLine()
[void]$md.AppendLine("- Date (UTC): $($result.date)")
[void]$md.AppendLine("- Commit: $($result.commit)")
[void]$md.AppendLine("- Windows: $($result.windows); signtool from SDK $($result.signtool)")
[void]$md.AppendLine("- Certificate: ``$CertSubject``, thumbprint $($result.certificate.thumbprint), valid until $($result.certificate.not_after), current-user stores: $($result.certificate.stores -join ', '), removed from all of them: $($result.certificate.removed)")
[void]$md.AppendLine("- Outcome: **$($result.outcome)**").AppendLine()
[void]$md.AppendLine('| Step | Status | Detail |').AppendLine('|---|---|---|')
foreach ($s in $result.steps) { [void]$md.AppendLine("| $($s.step) | $($s.status) | $(($s.detail -replace '\|', '/')) |") }
[void]$md.AppendLine().AppendLine('| Program | Mode | Exit (expected) | Seconds | Qt6Core.dll loaded from (in the copy) | Result |').AppendLine('|---|---|---|---|---|---|')
foreach ($p in $result.programs) {
    $res = $(if ($p.ok) { 'PASS' } else { 'FAIL' })
    $exitText = ''
    if ($p.Contains('exit')) { $exitText = "$($p.exit) ($($p.expected_exit))" }
    $secs = ''
    if ($p.Contains('seconds')) { $secs = "$($p.seconds)" }
    $loadedText = ''
    if ($p.Contains('loaded_qt6core')) { $loadedText = $p.loaded_qt6core }
    [void]$md.AppendLine("| $($p.program) | $($p.mode) | $exitText | $secs | $loadedText | $res |")
}
[void]$md.AppendLine().AppendLine("Signed files: $($result.signed.Count); statuses: " +
    (($result.signed | ForEach-Object { $_.status } | Sort-Object -Unique) -join ', '))
[System.IO.File]::WriteAllText((Join-Path $Out 'signed-swap-result.md'), $md.ToString(), $utf8)
Write-Host ("signed-swap: {0} (results in {1})" -f $result.outcome, $Out)
if ($failed) { exit 1 }
exit 0
