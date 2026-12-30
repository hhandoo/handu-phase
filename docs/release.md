# Release mechanics (dry run)

This page describes how a handuPHASE release is put together and checked (roadmap row M2.6). In
milestone 2 everything below runs as a **dry run only: nothing is uploaded, tagged, signed or
published**. Real releases are built only in CI (ADR 0013 item 10); a workstation run is for
checking the mechanics.

## Running the dry run

From a developer environment (an x64 Native Tools Command Prompt, so that `dumpbin` and the
compiler's run-time folder are available), on a configured and built release build with tests:

```
cmake --preset win-msvc-release -DHP_BUILD_UI=ON -DCMAKE_PREFIX_PATH=<Qt 6 installation>
cmake --build --preset win-msvc-release
python -I tools/release/dry_run.py --build-dir out/build/win-msvc-release
```

With the UI in the build (`HP_BUILD_UI=ON`), the package contains `handuphase.exe` and the Qt
libraries `windeployqt` deploys for it; the Qt installation is taken from the build's
`CMAKE_PREFIX_PATH` unless `--qt-dir` names one. Without the UI, the command-line programs are
packaged alone, and `--qt-dir` builds the Qt stand-in instead (see below). Output goes to `build/release-dry-run` unless `--out` says otherwise: the
packages, SBOM and notices, the source bundle, one log per step in `logs/` and the report
`dry-run-report.txt` (and `.json`). The tool prints a table of every step with PASS, FAIL, SKIP
or BLOCKED and exits with 1 if any step failed (`--strict` also fails on BLOCKED). `--trim`
removes the packages and source bundles after the report is written; the report and `logs/` are
always kept, and the report's last step checks that every log it cites is there.

The CI job `release-dry-run` runs the same command on a hosted Windows runner without the UI, and
the job `windows-ui` runs it with the UI and Qt 6.12.1. Neither uploads anything; their logs are
the only record.

## The tools

All tools are in `tools/release`, use only the Python standard library and are run with
`python -I`. Their unit tests are in `tests/tools/test_release.py`.

| Tool | What it does |
|---|---|
| `deploy.py` | Installs the `runtime` component of the build (`cmake --install`), runs `windeployqt` with explicit options when a program uses Qt, copies the C++ run-time DLLs the programs import, generates the SBOM and notices, copies `LICENSE` as `LICENSE.txt`, and verifies the result (below). `--verify PACKAGE` runs the verification alone. |
| `deploy-allowlist.json` | Every file a package may contain, the forbidden patterns, the network libraries and the `windeployqt` options. |
| `sbom.py` | Writes `sbom.cdx.json` (CycloneDX 1.5) and `NOTICES.txt`; `--check` verifies an SBOM against the dependency list. |
| `netcheck.py` | Runs a program and samples the TCP and UDP socket tables for it and its child processes (SEC-001 b). |
| `source_bundle.py` | Writes the reproducible source bundle; `--verify` checks a bundle against its manifest. |
| `dry_run.py` | Runs all of the above and the update-check tests, and prints the table. |
| `qt_standin/` | A small Qt Widgets program that stands in for the UI when a build has no UI. It is never shipped. |

## What a package contains

The package is a flat folder (an installer is a later step):

- the programs: `hp-render.exe`, `hp-scanner.exe` and, in a build with the UI, `handuphase.exe`;
- the C++ run-time DLLs the programs import, next to them (`vcruntime140.dll`,
  `vcruntime140_1.dll`, `msvcp140*.dll`); the Universal C run-time is part of Windows;
- with the UI: the Qt libraries and plugins `windeployqt` deploys for it, limited by the options in
  `deploy-allowlist.json`: no translations, no software OpenGL renderer, no shader-compiler DLLs,
  no compiler run-time installer, no FFmpeg, no QML import scan unless the UI uses QML, and no
  plugins of the types `generic`, `networkinformation`, `tls`, `qmltooling`,
  `platforminputcontexts` and `sqldrivers`;
- `LICENSE.txt` (GPL-3.0), `NOTICES.txt` and `sbom.cdx.json`. The application's About box and its
  licence page (Help > Licences) show this `NOTICES.txt`, the file next to the executable.

`hp-timing-harness` is a measurement tool for the reference machine and is not part of the
package (CMake install component `devtools`).

## Release checks

| Check | How | Fails when |
|---|---|---|
| Dependency list | `hp_release_common.load_dependencies()` | `cmake/Dependencies.cmake` and the tables in [third-party.md](third-party.md) disagree on a name, repository, commit, tag or licence |
| Release build | `CMakeCache.txt` | the build is a debug or sanitizer build |
| Allow-list | `deploy.py` | a file is not on the list, a file matches a forbidden pattern (GPL-only Qt modules such as Charts or Quick 3D, the software OpenGL renderer, shader compilers, debug libraries, PDB files, translations, TLS or QML debugging plugins), or a required program or document is missing |
| Import closure | `deploy.py` | a binary imports (directly or delay-loaded) a DLL that is neither in the package nor part of Windows, or imports the debug run-time; the C++ run-time must come with the package |
| Network imports | `deploy.py` | one of handuPHASE's own programs imports a network library (`ws2_32`, `winhttp`, `wininet`, ...) that the allow-list does not name for it; only the UI may import WinHTTP, for the update check |
| Qt plug-in folders | `handuphase.exe` with `QT_DEBUG_PLUGINS` on the test-only copy (below) | Qt searches a folder named by `QT_PLUGIN_PATH`, `QT_QPA_PLATFORM_PLUGIN_PATH`, `QML_IMPORT_PATH`, `QML2_IMPORT_PATH` or `-platformpluginpath` (ADR 0001, ADR 0013 rule 1) |
| SBOM | `sbom.py --check` | a shipped dependency is missing or has another commit or licence, or there is a component that is not a shipped dependency, Qt or the C++ run-time |
| Reproducible SBOM and notices | generated twice | the two runs differ |
| Hardening | `tools/ci/check_hardening.ps1` on every shipped program | ASLR, NX, CFG, CET, `/GS`, the dependent load flag or W^X is missing |
| Qt licence policy | `sbom.py` with the Qt installation's own licence data | a deployed Qt module or plugin offers neither LGPL-3.0-only nor a permissive licence (refused), or has no licence data (review) |
| SEC-001 a: exact request | `ctest -R platform.win.update.` | the update probe sends anything other than the one request below to a loopback server |
| SEC-001 b: no sockets | `netcheck.py` on the shipped programs, including `handuphase.exe` on the offscreen platform (a first start with the question unanswered, and a start with the check off), or the Qt stand-in in a build without the UI | a socket owned by the program or a child process is seen while it runs with the update check off, or the run leaves an update state file behind |
| Notices shown by the UI | `handuphase.exe --notices-report` | the About box and the licence page would show anything other than the package's `NOTICES.txt`, byte for byte |
| UI behaviour of the check | `ctest -L ui` | the first-start question pre-selects a choice or sends a request before an answer, "Leave off" or the settings switch leaves a check running, "Open releases page" sends a request, or the notice shows or opens anything from the response |
| Source bundle | `source_bundle.py` twice, then `--verify` | the two bundles differ, or a file does not match the manifest |
| Negative controls | the dry run plants a GPL-only Qt module and the software renderer in a copy of the package, runs the Qt policy on a GPL-only Qt module (Charts, or Quick Test Utils where the Charts licence data is not installed, as in CI), and runs `netcheck.py` on a process with a loopback socket | a planted violation is not reported |

The network-import check covers only handuPHASE's own programs (`handuphase.exe`, `hp-render.exe`,
`hp-scanner.exe`), not the Qt libraries. In particular it does not check `Qt6Network.dll`: the
package contains it because Qt Qml and Qt Quick load it, and handuPHASE's own code does not use
Qt Network. That such a library opens no connection with the update check off is shown only by
the socket check and, once it can run, the packet capture (below).

## The update check request (SEC-001 a)

`tests/platform/test_update_probe_win.cpp` compiles the Windows probe with a test-only loopback
endpoint (the shipped library has no way to change the endpoint) and records what it sends. The
probe sends exactly one request:

```
GET /repos/hhandoo/handu-phase/releases/latest HTTP/1.1
Connection: Close
Accept: application/vnd.github+json
User-Agent: handuPHASE
Host: <host>
```

In production the request goes to `api.github.com` on port 443 over TLS (`Host: api.github.com`);
the loopback test uses plain HTTP to `127.0.0.1`, so its `Host` line carries the test port. The
tests also check that no `Accept-Language`, `Accept-Encoding`, `Cookie`, `Authorization`,
`Proxy-Authorization` or `Referer` header is ever sent, that cookies set by the server are not
returned on a redirect, that an authentication challenge is not answered, that a redirect to
another host, to another scheme, with user information or with a query string is refused before
any further request, that a redirect loop stops after three redirects, and that oversized bodies,
error statuses and a silent server end the check within its time limits.

The probe opens its WinHTTP session without a proxy (`WINHTTP_ACCESS_TYPE_NO_PROXY`): it never
runs proxy discovery or downloads a proxy script, and never sends proxy credentials. On a network
that allows Internet access only through a proxy, the check therefore fails silently. Whether a
later version should offer the system proxy as an option is an open question for the project
owner.

## SEC-001 b: no connections with the check off

`netcheck.py` starts a program and samples `GetExtendedTcpTable` and `GetExtendedUdpTable` (IPv4
and IPv6, all states including listening) every 20 ms, for the program and every process it
starts, until the program exits or the time limit is reached. No administrator rights are needed.
The dry run applies it to `hp-render` (rendering to a file), `hp-scanner` during a real scan
(the scanner test that probes ten fixture modules, among them crashing and hanging ones, runs
under the sampler with `--min-processes 3`, so the scanner processes it starts are watched while
they load and describe plugins; the test starts the build's `hp-scanner.exe`, which the dry run
first checks is byte-identical to the packaged one), `hp-timing-harness
--simulate` (no audio device is opened) and, in a build with the UI, the packaged
`handuphase.exe` itself: it runs on the offscreen platform with the software Qt Quick back end
for five seconds and then closes its window, once with an empty settings folder (a first start:
the question is shown and not answered) and once with "Leave off" stored. Both runs must also
leave no `update-state.txt`. The package does not ship the offscreen platform plug-in, and
`handuphase.exe` loads plug-ins only from its own folder (it removes `QT_PLUGIN_PATH`,
`QT_QPA_PLATFORM_PLUGIN_PATH`, `QML_IMPORT_PATH` and `QML2_IMPORT_PATH` from its environment and
drops `-platformpluginpath` from its arguments before Qt starts; `-platform` and
`QT_QPA_PLATFORM` still choose among the plug-ins in that folder). These runs, the notices check
and the plug-in folder check therefore use a throwaway test-only copy of the package
(`package-headless-test-only`) with `qoffscreen.dll` from the Qt installation added to its
`platforms/` folder. The package and `deploy-allowlist.json` are not changed: afterwards the dry
run checks that the package has the files it was deployed with and passes the allow-list, that
the same allow-list refuses the copy because of the offscreen plug-in, and removes the copy. In
a build without the UI the Qt stand-in runs instead, also from a test-only copy. A
socket that is opened and closed between two samples is not seen, and name resolution done by a
system service on the program's behalf leaves no row for the program; the packet capture below
closes these gaps.

### Packet capture of a clean installation (BLOCKED: no isolated test machine)

The capture needs a clean Windows installation that is isolated from other software and an
elevated prompt on it. No isolated test machine or Windows Sandbox has been approved for this
(owner decision of 2026-12-30), and the capture is never made on the reference machine
([measurements/rig.md](measurements/rig.md)), which is a development machine with other software
installed. The dry run therefore reports it as BLOCKED. Procedure, for when such a machine
exists:

1. Install the package on a clean Windows installation (or a fresh user account with the package
   unpacked into a protected folder).
2. In an elevated prompt: `pktmon filter remove`, then `pktmon start --capture --comp nics
   --pkt-size 0 --file-name hp-clean.etl`.
3. Start the application with the update check off, open and save a project, render a file, scan
   the plugin folder, and close the application. Note the start and end times.
4. `pktmon stop`, then `pktmon etl2pcap hp-clean.etl --out hp-clean.pcapng`.
5. In the capture, select the traffic of the test window by process (`pktmon` records the process
   ID with each packet on recent Windows versions; otherwise compare against a capture of the same
   length with the application not running). The result must contain no packet from the
   application's processes and no DNS query for any name the application could use.
6. Repeat with the update check on and "Check now": the capture must show one TLS connection to
   `api.github.com` (one DNS query for it, one TCP connection, one TLS session) and nothing else
   from the application. Record the TLS client hello parameters and the server certificate chain
   in the release notes. Certificate checks may make Windows fetch an intermediate certificate or
   revocation data from the certificate authority; record such connections separately, since they
   come from the operating system's certificate service.

## SBOM and notices

`sbom.py` reads the pinned dependencies from `cmake/Dependencies.cmake` (checked against
[third-party.md](third-party.md)) and includes only the dependencies marked as shipped there (the
test framework is not). Each component carries its package URL with the pinned commit, its SPDX
licence and the repository. The licence text in `NOTICES.txt` is read from each dependency's own
source tree at the pin (the offline override or the FetchContent clone of the build).

For Qt, the deployed modules and plugins are looked up in the Qt installation's own licence data
(`<Qt>/sbom/*.cdx.json`). Each one must offer LGPL-3.0-only (or a permissive licence); the SBOM
records all options and the one used. The third-party code compiled into those Qt libraries is
listed with its licence and copyright from the same data, and the licence texts come from the Qt
source licence folders (`<Qt>/../Src/*/LICENSES`). The C++ run-time DLLs are listed as one
component.

The time stamp is `SOURCE_DATE_EPOCH` or the commit time of HEAD, and the serial number is derived
from the content, so the same inputs give the same files.

## Source bundle

`source_bundle.py` writes `handuPHASE-<version>-<commit>/` containing `handuPHASE/` (`git archive`
of the commit, never the working tree), `third_party/<name>-<commit>/` for every pinned dependency
(`git archive` of the pinned commit from the build's source tree, whose HEAD must be the pin),
`BUNDLE.json` and `MANIFEST.sha256`. Entries are sorted, all times are the commit time, owners are
0/0 without names, modes are 0644 or 0755, local line-ending settings are ignored, and the gzip
header has no name and time. The tar stream inside the bundle and `MANIFEST.sha256` are therefore
the same on every run and machine with the same inputs, and the `.tar.gz` file is byte-identical
on reruns with the same Python and zlib build. The compressed bytes can differ between zlib builds
(a Windows and a Linux run of the same test input gave files of different sizes), so compare
releases by the manifest or the uncompressed tar, not by the hash of the `.tar.gz`.

The Qt sources are not in the bundle. A release that ships Qt publishes the Qt project's own source
archive of the exact version next to it (the LGPL duty in [third-party.md](third-party.md)); the
dry run does not download it.

## Signing

Decision D-65 (2026-12-30): releases ship **unsigned**, with SHA-256 checksums, until a signing
service is chosen. Every release says that it is unsigned (ADR 0013 item 11). The release tools
sign nothing and hold no certificate.

### Signed-swap test

The test shows that signing a package does not stop a user from replacing a Qt library (ADR 0001,
ADR 0013 item 11). For this test only, D-65 approves a local, throwaway, self-signed code-signing
test certificate in the current user's certificate store. It is never used for a release, never
published and never put into a trusted store, and the test creates and deletes it itself.

`tools/release/signed_swap.ps1` runs the test on a deployed package (from the dry run) without
administrator rights or network access:

1. Copy the deployed package to a temporary folder next to it; the deployed package itself is not
   changed. With `-QtDir`, the offscreen platform plug-in is added to the copy so that
   `handuphase.exe` can run without a display.
2. Remove leftovers of an interrupted earlier run (certificates with the test subject in any
   current-user store), then create the throwaway certificate in `Cert:\CurrentUser\My`. Windows
   also puts a copy without the private key into `Cert:\CurrentUser\CA`. The script checks that
   it is in no trusted store.
3. Sign every program and DLL of the copy with that certificate (SHA-256, no time stamp server).
4. Replace `Qt6Core.dll` in the signed copy with an unsigned copy of the same file.
5. Start each program of the copy: it must start and run with the replaced library. No signature
   or hash check may stop it.
6. Remove the certificate from every current-user store that holds it, also when an earlier step
   failed, check that no certificate with the test subject is left in any current-user store,
   delete the temporary folder, and write a result file with the outcome of each step and each
   program.

The dry run lists the test as SKIP ("run separately"), because it changes the user's certificate
store. Result: [measurements/m2.6-signed-swap.md](measurements/m2.6-signed-swap.md).

## What is BLOCKED and why

| Step | Needs |
|---|---|
| Packet capture of a clean installation | an isolated clean test machine or Windows Sandbox, with administrator rights on it; none has been approved, and the reference machine is not used for it |
| Capture of the real update request to `api.github.com` | the same isolated, network-connected test machine and administrator rights for the capture; the loopback test records the request instead |
| Signing of releases | a signing service (D-65); until one is chosen, releases are unsigned and published with SHA-256 checksums |

Measurements and timings reported by a dry run on a workstation are not release evidence; a real
release runs these checks in CI.
