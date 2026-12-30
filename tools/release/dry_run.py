#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Release dry run (roadmap M2.6): every release check on a local build, nothing published.

  python -I tools/release/dry_run.py --build-dir BUILD [--out build/release-dry-run]
                                     [--qt-dir QTDIR] [--netcheck-seconds N] [--strict] [--trim]

BUILD is a configured and built Windows release build with tests (for example the win-msvc-release
preset), with or without the UI (HP_BUILD_UI). Run it from a developer environment (vcvars64), which provides dumpbin for the hardening
check and the C++ run-time folder for the deployment. Everything is written below OUT: the
packages, the SBOM and notices, the source bundles, one log per step (OUT/logs) and the report
(OUT/dry-run-report.txt and .json). --trim removes everything else after the report is written;
the report and logs/ are always kept, and the report checks that every log it cites exists.
Nothing is uploaded, signed or published.

With the UI in the build, the package contains handuphase.exe with the Qt libraries windeployqt
deploys for it (--qt-dir, default: the build's CMAKE_PREFIX_PATH). The package does not contain the
offscreen platform plug-in, and handuphase.exe loads plug-ins only from its own folder (it ignores
QT_PLUGIN_PATH, QT_QPA_PLATFORM_PLUGIN_PATH, the QML import path variables and
-platformpluginpath). The headless runs therefore use a throwaway test-only copy of the package with
qoffscreen.dll from the Qt installation added to its platforms/ folder; the package itself and the
allow-list are not changed, which the dry run checks afterwards. On that copy the dry run checks that
the application shows the NOTICES.txt next to it, that planted plug-in folders given by those
variables or that argument are not searched, and runs the real application on the offscreen platform
with the software Qt Quick back end under netcheck with the update check off (a first start with
nothing answered, and a start with "Leave off" stored); then it runs the UI tests (first-start
question, settings switch, notice-only result). Without the UI, --qt-dir builds the stand-in in
tools/release/qt_standin instead and checks its deployment the same way, also on a test-only copy.

Each step is PASS, FAIL, SKIP (not applicable here, with the reason) or BLOCKED (needs something
this machine or the project does not have yet, with the reason; docs/release.md). The exit code is
1 if any step failed (with --strict also if any is BLOCKED), otherwise 0.
"""

from __future__ import annotations

import argparse
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import deploy  # noqa: E402
import sbom  # noqa: E402
import source_bundle  # noqa: E402
from hp_release_common import REPO, ReleaseError, load_dependencies, read_cmake_cache, sha256_file  # noqa: E402

NAME = "dry_run"
MARKER = ".hp-dry-run"
TOOLS = Path(__file__).resolve().parent

BLOCKED_STEPS = [
    ("packet capture of a clean installation",
     "needs an isolated clean test machine or Windows Sandbox with administrator rights; none is "
     "approved, and the reference machine is not used for it; procedure in docs/release.md"),
    ("capture of the real update request to api.github.com",
     "needs the same isolated, network-connected test machine and administrator rights for the "
     "capture; the loopback test records the exact request instead"),
]
# Run on its own, not by the dry run: it creates and deletes a certificate in the user's store.
SEPARATE_STEPS = [
    ("signed-swap test (signed binaries, user-replaced Qt library)",
     "run separately on this package with tools/release/signed_swap.ps1 (D-65 approves a "
     "throwaway self-signed test certificate for it, which the test creates and deletes); see "
     "docs/release.md"),
]
NO_UI_STEP = ("first-start question and settings switch of the update check",
              "the build has no UI (configure with HP_BUILD_UI=ON and Qt to include it)")


class Report:
    def __init__(self, out: Path) -> None:
        self.rows: list[dict] = []
        self.logs = out / "logs"
        self.logs.mkdir(parents=True, exist_ok=True)

    def add(self, step: str, status: str, detail: str, seconds: float = 0.0) -> None:
        self.rows.append({"step": step, "status": status, "detail": detail, "seconds": round(seconds, 1)})
        print(f"{NAME}: [{status}] {step}: {detail}", flush=True)

    def run(self, step: str, command: list[str], log: str, env: dict | None = None,
            expect: int = 0, cwd: Path | None = None) -> bool:
        start = time.monotonic()
        result = subprocess.run(command, capture_output=True, text=True, check=False, env=env,
                                cwd=str(cwd) if cwd else None)
        (self.logs / log).write_text(f"$ {' '.join(command)}\nexit code {result.returncode}\n\n"
                                     f"{result.stdout}\n{result.stderr}", encoding="utf-8")
        last = [line for line in (result.stdout + result.stderr).splitlines() if line.strip()]
        detail = f"exit code {result.returncode}" + (f"; {last[-1].strip()}" if last else "")
        ok = result.returncode == expect
        self.add(step, "PASS" if ok else "FAIL", detail + f" (log: logs/{log})", time.monotonic() - start)
        if not ok:
            # The logs folder is not uploaded by CI, so a failure must be diagnosable from stdout.
            print(f"dry_run: last lines of logs/{log}:", flush=True)
            for line in last[-FAILED_LOG_LINES:]:
                print(f"dry_run:   {line}", flush=True)
        return ok


def _prepare(out: Path) -> None:
    if out.exists():
        if not (out / MARKER).is_file() and any(out.iterdir()):
            raise ReleaseError(f"{out} exists and was not made by this tool")
        shutil.rmtree(out)
    out.mkdir(parents=True)
    (out / MARKER).write_text("output folder of tools/release/dry_run.py\n", encoding="utf-8")


KEEP = (MARKER, "logs", "dry-run-report.txt", "dry-run-report.json")

# How many non-empty lines of a failing step's output the dry run prints.
FAILED_LOG_LINES = 40

# Qt modules licensed only under the GPL or commercially, tried in order as the negative control
# of the Qt licence policy (the first whose licence data is installed).
GPL_ONLY_QT_MODULES = ("Charts", "QuickTestUtilsPrivate")


def _trim(out: Path) -> None:
    """Removes the bulky output (packages, source bundles, SBOM copies); the report and logs/ stay."""
    for entry in out.iterdir():
        if entry.name in KEEP:
            continue
        if entry.is_dir():
            shutil.rmtree(entry)
        else:
            entry.unlink()


def _same_bytes(a: Path, b: Path) -> bool:
    return a.read_bytes() == b.read_bytes()


OFFSCREEN = "platforms/qoffscreen.dll"
# Variables that would add plug-in folders; handuphase.exe removes them (ADR 0001, ADR 0013).
PLUGIN_PATH_VARIABLES = ("QT_PLUGIN_PATH", "QT_QPA_PLATFORM_PLUGIN_PATH", "QML_IMPORT_PATH", "QML2_IMPORT_PATH")


def _headless_env() -> dict:
    """Environment for a run on the offscreen platform with the software Qt Quick back end."""
    env = {k: v for k, v in os.environ.items() if k.upper() not in PLUGIN_PATH_VARIABLES}
    env["QT_QPA_PLATFORM"] = "offscreen"
    env["QT_QUICK_BACKEND"] = "software"
    return env


def _headless_copy(report: Report, package: Path, qt_dir: Path, copy: Path) -> bool:
    """A throwaway copy of the package with the offscreen platform plug-in added, for the headless
    runs only. The package does not ship that plug-in, and the shipped programs load plug-ins from
    their own folder only, so the plug-in has to be in the copy's platforms/ folder."""
    step = f"test-only copy of the package for the headless runs ({copy.name})"
    source = qt_dir / "plugins" / OFFSCREEN
    if not source.is_file():
        report.add(step, "FAIL", f"{source} not found in the Qt installation")
        return False
    shutil.copytree(package, copy)
    (copy / OFFSCREEN).parent.mkdir(exist_ok=True)
    shutil.copy2(source, copy / OFFSCREEN)
    report.add(step, "PASS", f"copy of the package with {OFFSCREEN} added from the Qt installation; used for "
               "the runs below and removed afterwards; the package and its allow-list are unchanged")
    return True


def _package_unchanged(report: Report, package: Path, copy: Path, before: list[str]) -> None:
    """The package still has the files it had and passes the allow-list; the copy, with the
    offscreen plug-in, is refused by the same allow-list."""
    allow = deploy.load_allowlist()
    problems, _ = deploy.verify(package, allow, check_sbom=False)
    copy_problems, _ = deploy.verify(copy, allow, check_sbom=False)
    caught = any(p.startswith(OFFSCREEN + ":") for p in copy_problems)
    same = deploy.package_files(package) == before
    ok = same and not problems and caught and len(copy_problems) == 1
    report.add("the package is unchanged; the offscreen plug-in exists only in the test-only copy",
               "PASS" if ok else "FAIL",
               ("same files as deployed" if same else "the package's files changed") +
               f", {len(problems)} allow-list problem(s) in the package; in the copy: " +
               ("; ".join(copy_problems) if copy_problems else "no problem reported (expected the offscreen plug-in)"))


def _plugin_paths_ignored(report: Report, exe: Path, work: Path) -> None:
    """handuphase.exe does not look for plug-ins in folders named by environment variables or by
    -platformpluginpath. Qt's plug-in loader lists every folder it searches when QT_DEBUG_PLUGINS
    is set; no planted folder may appear there, while the copy's own platforms/ folder must."""
    planted = {name: work / f"planted-{name.lower()}" for name in (*PLUGIN_PATH_VARIABLES, "platformpluginpath")}
    for folder in planted.values():
        (folder / "platforms").mkdir(parents=True, exist_ok=True)
    env = _headless_env()
    env.update({name: str(planted[name]) for name in PLUGIN_PATH_VARIABLES})
    env["QT_DEBUG_PLUGINS"] = "1"
    env["QT_FORCE_STDERR_LOGGING"] = "1"
    own = (exe.parent / "platforms").as_posix().lower()
    # The argument takes precedence over the variable inside Qt, so each is tried in its own run.
    runs = (("environment variables", []), ("-platformpluginpath", ["-platformpluginpath", str(planted["platformpluginpath"])]))
    for label, extra in runs:
        step = f"handuphase.exe ignores plug-in folders given by {label}" + (
            "" if extra else f" ({', '.join(PLUGIN_PATH_VARIABLES)})")
        log = "plugin-path-" + ("env" if not extra else "arg") + ".log"
        command = [str(exe), "-platform", "offscreen", *extra, "--notices-report", str(work / f"notices-{log.removesuffix('.log')}.json")]
        start = time.monotonic()
        result = subprocess.run(command, capture_output=True, text=True, check=False, env=env)
        output = result.stdout + result.stderr
        (report.logs / log).write_text(f"$ {' '.join(command)}\n(with {', '.join(f'{k}={env[k]}' for k in PLUGIN_PATH_VARIABLES)})\n"
                                       f"exit code {result.returncode}\n\n{output}", encoding="utf-8")
        searched = [line.split('"')[1].lower() for line in output.splitlines()
                    if "checking directory path" in line and line.count('"') >= 2]
        leaked = sorted({name for name, folder in planted.items()
                         if any(folder.as_posix().lower() in path for path in searched)})
        own_seen = any(path.startswith(own) for path in searched)
        ok = result.returncode == 0 and own_seen and not leaked
        detail = (f"exit code {result.returncode}; {len(searched)} folder(s) searched, " +
                  (f"planted folder(s) searched: {', '.join(leaked)}" if leaked else "no planted folder among them") +
                  ("" if own_seen else "; the loader log does not show the package's platforms/ folder") +
                  f" (log: logs/{log})")
        report.add(step, "PASS" if ok else "FAIL", detail, time.monotonic() - start)


def _ui_checks(report: Report, py: list[str], build: Path, package: Path, qt_dir: Path, work: Path,
               seconds: float) -> None:
    """The real application in the package: notices, sockets with the check off, UI tests."""
    exe = package / "handuphase.exe"
    if not exe.is_file():
        report.add("UI in the package", "FAIL", "handuphase.exe is not in the package")
        return
    allow = deploy.load_allowlist()
    before = deploy.package_files(package)
    qt_files = [rel for rel in before if deploy.classify(rel, allow) == "qt"]
    libraries = sum(1 for rel in qt_files if "/" not in rel)
    report.add("UI in the package", "PASS", f"handuphase.exe with {len(qt_files)} Qt files "
               f"({libraries} libraries, {len(qt_files) - libraries} plug-ins), as deploy.py counts them")

    # The package does not ship the offscreen platform plug-in, and handuphase.exe loads plug-ins
    # only from its own folder; every run below uses a throwaway copy that has it.
    copy = work.parent / "package-headless-test-only"
    if not _headless_copy(report, package, qt_dir, copy):
        return
    copy_exe = copy / "handuphase.exe"
    env = _headless_env()

    # The About box and the licence page show the NOTICES.txt next to the executable.
    notices_json = work / "notices-report.json"
    if report.run("UI shows the NOTICES.txt next to it (About box and licence page; test-only copy, offscreen)",
                  [str(copy_exe), "-platform", "offscreen", "--notices-report", str(notices_json)], "ui-notices.log",
                  env=env):
        try:
            data = json.loads(notices_json.read_text(encoding="utf-8"))
            expected = copy / sbom.NOTICES_FILE
            same_file = Path(data.get("source", "")).resolve() == expected.resolve()
            same_text = data.get("sha256") == sha256_file(package / sbom.NOTICES_FILE) == sha256_file(expected)
            ok = bool(data.get("found")) and same_file and same_text and bool(data.get("aboutNamesSource"))
            report.add("UI notices are the package's generated file, byte for byte", "PASS" if ok else "FAIL",
                       f"source {data.get('source')} (the copy of the package's file), {data.get('bytes')} bytes, "
                       f"sha256 {data.get('sha256')}")
        except (OSError, ValueError) as e:
            report.add("UI notices are the package's generated file, byte for byte", "FAIL", str(e))

    _plugin_paths_ignored(report, copy_exe, work)

    # SEC-001 (b) with the real UI, the update check off: once on a first start (the question is
    # shown and not answered) and once with "Leave off" stored.
    quit_ms = 5000
    budget = str(max(seconds, quit_ms / 1000 + 10))
    for label, preset in (("first start, nothing answered", None), ("update check off", "off")):
        settings = work / ("ui-settings-" + ("fresh" if preset is None else preset))
        settings.mkdir()
        if preset is not None:
            (settings / "settings.json").write_text(
                json.dumps({"format": "handuPHASE-settings", "version": 1, "updateCheck": preset}) + "\n",
                encoding="utf-8")
        step = f"SEC-001b: handuphase.exe (test-only copy, offscreen, software Quick back end, {label}) opens no socket"
        ok = report.run(step, [*py, str(TOOLS / "netcheck.py"), "--seconds", budget, "--expect-exit", "0",
                               "--cwd", str(work), "--", str(copy_exe), "-platform", "offscreen",
                               "--settings-dir", str(settings), "--quit-after", str(quit_ms), "--tracks", "8"],
                        f"netcheck-handuphase-{'fresh' if preset is None else preset}.log", env=env)
        state = settings / "update-state.txt"
        report.add(f"no update check ran ({label})", "PASS" if ok and not state.exists() else "FAIL",
                   "no update-state.txt was written" if not state.exists() else "update-state.txt exists")

    _package_unchanged(report, package, copy, before)
    shutil.rmtree(copy, ignore_errors=True)

    report.run("UI tests: first-start question, settings switch, notice-only result, ignored plug-in paths "
               "(build tree, offscreen)",
               ["ctest", "--test-dir", str(build), "-L", "ui", "--output-on-failure", "--no-tests=error"],
               "ctest-ui.log")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--out", type=Path, default=REPO / "build" / "release-dry-run")
    parser.add_argument("--qt-dir", type=Path)
    parser.add_argument("--netcheck-seconds", type=float, default=10.0)
    parser.add_argument("--strict", action="store_true")
    parser.add_argument("--trim", action="store_true",
                        help="after the report is written, remove everything in OUT except the report and logs/")
    args = parser.parse_args(argv)
    if sys.platform != "win32":
        print(f"{NAME}: the dry run needs Windows", file=sys.stderr)
        return 2
    build = args.build_dir.resolve()
    out = args.out.resolve()
    try:
        _prepare(out)
    except ReleaseError as e:
        print(f"{NAME}: {e}", file=sys.stderr)
        return 2
    report = Report(out)
    py = [sys.executable, "-I"]

    # 1. Inputs.
    try:
        deps = load_dependencies()
        report.add("dependency list (Dependencies.cmake = docs/third-party.md)", "PASS",
                   ", ".join(f"{d.name} {d.tag}{' (shipped)' if d.shipped else ''}" for d in deps))
    except ReleaseError as e:
        report.add("dependency list (Dependencies.cmake = docs/third-party.md)", "FAIL", str(e))
    cache = read_cmake_cache(build)
    build_type = cache.get("CMAKE_BUILD_TYPE", "")
    sanitizers = cache.get("HP_SANITIZERS", "")
    release_ok = build_type in ("Release", "RelWithDebInfo", "MinSizeRel") and not sanitizers
    report.add("release build", "PASS" if release_ok else "FAIL",
               f"CMAKE_BUILD_TYPE={build_type or '-'}, HP_SANITIZERS={sanitizers or '-'}")
    ui_exe = build / "ui" / "handuphase.exe"
    has_ui = cache.get("HP_BUILD_UI", "").upper() in ("ON", "TRUE", "1", "YES") and ui_exe.is_file()
    qt_dir = args.qt_dir
    if qt_dir is None and has_ui:
        prefix = [p for p in cache.get("CMAKE_PREFIX_PATH", "").split(";") if p]
        qt_dir = Path(prefix[0]) if prefix else None
    if has_ui and (qt_dir is None or not (qt_dir / "bin" / "windeployqt.exe").is_file()):
        report.add("Qt installation for the UI package", "FAIL",
                   f"windeployqt not found (--qt-dir or CMAKE_PREFIX_PATH: {qt_dir})")
        has_ui = False
        qt_dir = None

    # 2. SEC-001 (a): the update probe against a loopback server, and the update unit tests.
    report.run("SEC-001a: update probe sends exactly one request with the documented headers (loopback)",
               ["ctest", "--test-dir", str(build), "-R", r"^platform\.win\.update\.", "--output-on-failure",
                "--no-tests=error"], "ctest-update-probe.log")
    report.run("update check: tag parser, response decoder, policy, state (unit tests)",
               ["ctest", "--test-dir", str(build), "-R", r"^core\.update: ",
                "--output-on-failure", "--no-tests=error"], "ctest-update-core.log")
    report.run("update response fuzz target (corpus replay)",
               ["ctest", "--test-dir", str(build), "-R", r"^fuzz\.update_response$", "--output-on-failure",
                "--no-tests=error"], "ctest-update-fuzz.log")

    # 3. The package: the command-line programs, and the UI with its Qt libraries if it is built.
    if has_ui:
        package = out / "package"
        report.run("curated deployment, command-line programs and the UI (cmake --install, windeployqt, "
                   "allow-list, Qt licence policy)",
                   [*py, str(TOOLS / "deploy.py"), "--build-dir", str(build), "--qt-dir", str(qt_dir), "--out",
                    str(package)], "deploy.log")
    else:
        package = out / "package-cli"
        report.run("curated deployment, command-line programs (cmake --install + allow-list)",
                   [*py, str(TOOLS / "deploy.py"), "--build-dir", str(build), "--out", str(package)],
                   "deploy-cli.log")
    if package.is_dir():
        report.run("SBOM matches the dependency list", [*py, str(TOOLS / "sbom.py"), "--check",
                                                       str(package / sbom.SBOM_FILE)], "sbom-check.log")
        # Determinism: generate again elsewhere and compare.
        again = out / "sbom-again"
        try:
            allow = deploy.load_allowlist()
            qt_lower = {k.lower(): v for k, v in allow["qt_files"].items()}
            qt_components = [qt_lower[rel.lower()] for rel in deploy.package_files(package) if rel.lower() in qt_lower]
            runtime = {r.lower() for r in allow["compiler_runtime"]}
            sbom.generate(build, again, qt_dir if has_ui else None, qt_components, {}, runtime_files=sorted(
                f.name for f in package.iterdir() if f.name.lower() in runtime),
                toolset_version=os.environ.get("VCToolsVersion", ""))
            same = all(_same_bytes(package / f, again / f) for f in (sbom.SBOM_FILE, sbom.NOTICES_FILE))
            report.add("SBOM and NOTICES are reproducible", "PASS" if same else "FAIL",
                       "byte-identical on a second run" if same else "a second run differs")
        except ReleaseError as e:
            report.add("SBOM and NOTICES are reproducible", "FAIL", str(e))
        # Negative control: a forbidden file must be refused.
        tampered = out / "package-tampered"
        shutil.copytree(package, tampered)
        (tampered / "Qt6Charts.dll").write_bytes((package / "hp-render.exe").read_bytes())
        (tampered / "opengl32sw.dll").write_bytes(b"MZ")
        problems, _ = deploy.verify(tampered, deploy.load_allowlist())
        caught = any("Qt6Charts.dll" in p for p in problems) and any("opengl32sw.dll" in p for p in problems)
        report.add("negative control: a GPL-only Qt module and the software renderer are refused",
                   "PASS" if caught else "FAIL", f"{len(problems)} problem(s) reported for the tampered copy")
        shutil.rmtree(tampered)
        exes = sorted(str(p) for p in package.glob("*.exe"))
        report.run("hardening of the shipped programs (check_hardening.ps1)",
                   ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command",
                    "& '" + str(REPO / "tools" / "ci" / "check_hardening.ps1") + "' -Path @(" +
                    ",".join(f"'{e}'" for e in exes) + "); exit $LASTEXITCODE"], "hardening.log")

        # 4. SEC-001 (b): no sockets with the update check off.
        work = out / "netcheck-work"
        work.mkdir()
        seconds = str(args.netcheck_seconds)
        report.run("SEC-001b: hp-render opens no socket (render to a file)",
                   [*py, str(TOOLS / "netcheck.py"), "--seconds", seconds, "--expect-exit", "0", "--cwd", str(work),
                    "--", str(package / "hp-render.exe"), "--graph", "mix", "--frames", "4800000", "--workers", "2",
                    "--force", "--quiet", "--out", "netcheck.wav"], "netcheck-hp-render.log")
        # The scanner only works when a host starts it with its pipes, so the check runs the
        # scanner test that scans ten fixture modules (good, crashing, hanging, ...): every
        # hp-scanner process it starts is a child under the sampler. The test starts the build's
        # hp-scanner.exe, so it must be the same file as the packaged one.
        scan_step = "SEC-001b: hp-scanner opens no socket during a real scan of fixture plugins"
        scan_tests = build / "tests" / "hp_scanner_win_tests.exe"
        built_scanner = build / "src" / "scanner" / "hp-scanner.exe"
        if not scan_tests.is_file():
            report.add(scan_step, "FAIL", f"{scan_tests} not found (build with the tests on)")
        elif not built_scanner.is_file() or not _same_bytes(built_scanner, package / "hp-scanner.exe"):
            report.add(scan_step, "FAIL", "the packaged hp-scanner.exe differs from the one the test starts")
        else:
            report.run(scan_step,
                       [*py, str(TOOLS / "netcheck.py"), "--seconds", str(max(args.netcheck_seconds, 60)),
                        "--expect-exit", "0", "--min-processes", "3", "--cwd", str(work), "--", str(scan_tests),
                        "the scanner attributes every result to its module and a rescan is fast"],
                       "netcheck-hp-scanner.log")
        harness = build / "src" / "tools" / "hp-timing-harness.exe"
        if harness.is_file():
            report.run("SEC-001b: hp-timing-harness --simulate opens no socket",
                       [*py, str(TOOLS / "netcheck.py"), "--seconds", seconds, "--expect-exit", "0", "--",
                        str(harness), "--simulate", "--runs", "1", "--seconds", "3", "--edits", "4",
                        "--period", "1024", "--workers", "1"], "netcheck-hp-timing-harness.log")
        report.run("netcheck negative control: a process with a loopback socket is detected",
                   [*py, str(TOOLS / "netcheck.py"), "--seconds", "5", "--expect-sockets", "--", sys.executable,
                    "-I", "-c", "import socket,time;s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM);"
                    "s.bind(('127.0.0.1',0));time.sleep(1.5)"], "netcheck-control.log")
        if has_ui:
            _ui_checks(report, py, build, package, qt_dir, work, args.netcheck_seconds)
        shutil.rmtree(work, ignore_errors=True)

    # 5. Without the UI: the Qt stand-in. With it, the real UI was checked above.
    if has_ui:
        pass
    elif qt_dir is None:
        report.add("UI package with Qt (windeployqt, Qt allow-list, Qt licence policy)", "SKIP",
                   "no --qt-dir and no UI in the build")
    elif not (qt_dir / "bin" / "windeployqt.exe").is_file():
        report.add("UI package with Qt (windeployqt, Qt allow-list, Qt licence policy)", "FAIL",
                   f"windeployqt not found in {qt_dir / 'bin'}")
    else:
        standin_build = out / "qt-standin-build"
        ok = report.run("Qt stand-in for the UI: configure", ["cmake", "-S", str(TOOLS / "qt_standin"), "-B",
                                                             str(standin_build), "-G", "Ninja",
                                                             "-DCMAKE_BUILD_TYPE=Release",
                                                             f"-DCMAKE_PREFIX_PATH={qt_dir}"], "qt-standin-configure.log")
        ok = ok and report.run("Qt stand-in for the UI: build", ["cmake", "--build", str(standin_build)],
                               "qt-standin-build.log")
        qt_package = out / "package-ui-standin"
        if ok and report.run("curated deployment with Qt (windeployqt allow-list, licence policy)",
                             [*py, str(TOOLS / "deploy.py"), "--build-dir", str(build), "--extra-build",
                              str(standin_build), "--qt-dir", str(qt_dir), "--out", str(qt_package)],
                             "deploy-ui-standin.log"):
            standin_copy = out / "package-ui-standin-headless-test-only"
            if _headless_copy(report, qt_package, qt_dir, standin_copy):
                report.run("SEC-001b: Qt stand-in (test-only copy, offscreen, update check off) opens no socket",
                           [*py, str(TOOLS / "netcheck.py"), "--seconds", seconds if package.is_dir() else "10",
                            "--expect-exit", "0", "--", str(standin_copy / "hp-qt-standin.exe"), "3000"],
                           "netcheck-qt-standin.log", env=_headless_env())
                shutil.rmtree(standin_copy, ignore_errors=True)
            report.run("hardening of the Qt stand-in", ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
                                                       "-Command", "& '" + str(REPO / "tools" / "ci" /
                                                                               "check_hardening.ps1") +
                                                       "' -Path '" + str(qt_package / "hp-qt-standin.exe") +
                                                       "'; exit $LASTEXITCODE"], "hardening-qt-standin.log")
    if qt_dir is not None and (qt_dir / "bin" / "windeployqt.exe").is_file():
        step = "negative control: a GPL-only Qt module fails the licence policy"
        # Charts when its licence data is installed; CI installs only qtbase and qtdeclarative,
        # whose GPL-only test-support module serves the same purpose.
        try:
            names = {name for kind, name in sbom.QtInstallation(qt_dir).by_name if kind == "QT_MODULE"}
        except ReleaseError as e:
            report.add(step, "FAIL", str(e))
        else:
            refused = next((m for m in GPL_ONLY_QT_MODULES if m in names), None)
            if refused is None:
                report.add(step, "FAIL", "no known GPL-only Qt module in the Qt licence data: "
                           + ", ".join(GPL_ONLY_QT_MODULES))
            else:
                try:
                    sbom.generate(build, out / "sbom-qt-refused", qt_dir, ["Core", refused], {})
                    report.add(step, "FAIL", f"{refused} was accepted")
                except ReleaseError as e:
                    report.add(step, "PASS" if refused in str(e) and "refused" in str(e) else "FAIL",
                               str(e).splitlines()[-1].strip())

    # 6. Source bundle.
    try:
        first = source_bundle.build(out / "source" / "handuPHASE-source.tar.gz", "HEAD", build, {})
        second = source_bundle.build(out / "source-again" / "handuPHASE-source.tar.gz", "HEAD", build, {})
        report.add("source bundle (HEAD + pinned dependency sources) is reproducible",
                   "PASS" if first == second else "FAIL", f"sha256 {first}" + ("" if first == second else f" vs {second}"))
        problems = source_bundle.verify(out / "source" / "handuPHASE-source.tar.gz")
        report.add("source bundle manifest matches its content", "PASS" if not problems else "FAIL",
                   "every file hash matches" if not problems else f"{len(problems)} problem(s): {problems[0]}")
        shutil.rmtree(out / "source-again")
    except ReleaseError as e:
        report.add("source bundle", "FAIL", str(e))

    # 7. What cannot run here.
    for step, why in BLOCKED_STEPS + ([] if has_ui else [NO_UI_STEP]):
        report.add(step, "BLOCKED", why)
    for step, why in SEPARATE_STEPS:
        report.add(step, "SKIP", why)
    report.add("publishing", "SKIP", "dry run: nothing is uploaded, tagged, signed or published")

    # Every log the report cites must exist next to it (logs/ is never trimmed).
    cited = sorted({r["detail"].rsplit("(log: ", 1)[1].rstrip(")") for r in report.rows if "(log: " in r["detail"]})
    missing = [c for c in cited if not (out / c).is_file()]
    report.add("every log the report cites is in logs/", "PASS" if not missing else "FAIL",
               f"{len(cited)} log(s) cited" + (f"; missing: {', '.join(missing)}" if missing else ", all present"))
    if args.trim:
        report.add("output trimmed", "PASS", "the packages and source bundles were removed after the run; "
                   "this report and logs/ are kept")

    counts = {s: sum(1 for r in report.rows if r["status"] == s) for s in ("PASS", "FAIL", "BLOCKED", "SKIP")}
    width = max(len(r["step"]) for r in report.rows)
    lines = [f"handuPHASE release dry run, build {build}", ""]
    lines += [f"{r['status']:<8} {r['step']:<{width}}  {r['detail']}" for r in report.rows]
    lines += ["", "  ".join(f"{k} {v}" for k, v in counts.items())]
    text = "\n".join(lines) + "\n"
    (out / "dry-run-report.txt").write_text(text, encoding="utf-8")
    (out / "dry-run-report.json").write_text(json.dumps({"rows": report.rows, "counts": counts}, indent=2) + "\n",
                                             encoding="utf-8")
    if args.trim:
        _trim(out)
    print()
    print(text)
    failed = counts["FAIL"] > 0 or (args.strict and counts["BLOCKED"] > 0)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
