#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Release dry run (roadmap M2.6): every release check on a local build, nothing published.

  python -I tools/release/dry_run.py --build-dir BUILD [--out build/release-dry-run]
                                     [--qt-dir QTDIR] [--netcheck-seconds N] [--strict]

BUILD is a configured and built Windows release build with tests (for example the win-msvc-release
preset). Run it from a developer environment (vcvars64), which provides dumpbin for the hardening
check and the C++ run-time folder for the deployment. Everything is written below OUT: the
packages, the SBOM and notices, the source bundles, one log per step (OUT/logs) and the report
(OUT/dry-run-report.txt and .json). Nothing is uploaded, signed or published.

With --qt-dir (a Qt 6 installation with its licence data and sources), the Qt part runs as well:
the stand-in in tools/release/qt_standin is built and deployed with windeployqt, checked against
the allow-list and the Qt licence policy, and run under netcheck on the offscreen platform.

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
from hp_release_common import REPO, ReleaseError, load_dependencies, read_cmake_cache  # noqa: E402

NAME = "dry_run"
MARKER = ".hp-dry-run"
TOOLS = Path(__file__).resolve().parent

BLOCKED_STEPS = [
    ("packet capture of a clean installation",
     "pktmon/ETW capture needs administrator rights; procedure in docs/release.md"),
    ("capture of the real update request to api.github.com",
     "needs the UI with its settings switch and a network-connected test machine; the loopback test "
     "records the exact request instead"),
    ("signed-swap test (signed binaries, user-replaced Qt library)",
     "needs a test code-signing certificate; owner decision D-65 is not approved, so no certificate "
     "is created"),
    ("first-start question and settings switch of the update check",
     "the UI is not part of this branch; the check is off unless the caller passes enabled=true"),
]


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
        return ok


def _prepare(out: Path) -> None:
    if out.exists():
        if not (out / MARKER).is_file() and any(out.iterdir()):
            raise ReleaseError(f"{out} exists and was not made by this tool")
        shutil.rmtree(out)
    out.mkdir(parents=True)
    (out / MARKER).write_text("output folder of tools/release/dry_run.py\n", encoding="utf-8")


def _same_bytes(a: Path, b: Path) -> bool:
    return a.read_bytes() == b.read_bytes()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--out", type=Path, default=REPO / "build" / "release-dry-run")
    parser.add_argument("--qt-dir", type=Path)
    parser.add_argument("--netcheck-seconds", type=float, default=10.0)
    parser.add_argument("--strict", action="store_true")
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

    # 3. Command-line package (no UI).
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
            sbom.generate(build, again, None, [], {}, runtime_files=sorted(
                f.name for f in package.glob("*.dll")), toolset_version=os.environ.get("VCToolsVersion", ""))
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
        shutil.rmtree(work, ignore_errors=True)

    # 5. Qt / UI package.
    qt_dir = args.qt_dir
    if qt_dir is None:
        report.add("UI package with Qt (windeployqt, Qt allow-list, Qt licence policy)", "SKIP",
                   "no --qt-dir; the UI is not in this branch")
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
            env = dict(os.environ)
            env["QT_QPA_PLATFORM"] = "offscreen"
            env["QT_QPA_PLATFORM_PLUGIN_PATH"] = str(qt_dir / "plugins" / "platforms")
            report.run("SEC-001b: Qt stand-in (offscreen, update check off) opens no socket",
                       [*py, str(TOOLS / "netcheck.py"), "--seconds", seconds if package.is_dir() else "10",
                        "--expect-exit", "0", "--", str(qt_package / "hp-qt-standin.exe"), "3000"],
                       "netcheck-qt-standin.log", env=env)
            report.run("hardening of the Qt stand-in", ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
                                                       "-Command", "& '" + str(REPO / "tools" / "ci" /
                                                                               "check_hardening.ps1") +
                                                       "' -Path '" + str(qt_package / "hp-qt-standin.exe") +
                                                       "'; exit $LASTEXITCODE"], "hardening-qt-standin.log")
        try:
            sbom.generate(build, out / "sbom-qt-refused", qt_dir, ["Core", "Charts"], {})
            report.add("negative control: a GPL-only Qt module fails the licence policy", "FAIL",
                       "Charts was accepted")
        except ReleaseError as e:
            report.add("negative control: a GPL-only Qt module fails the licence policy",
                       "PASS" if "Charts" in str(e) and "refused" in str(e) else "FAIL", str(e).splitlines()[-1].strip())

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
    for step, why in BLOCKED_STEPS:
        report.add(step, "BLOCKED", why)
    report.add("publishing", "SKIP", "dry run: nothing is uploaded, tagged, signed or published")

    counts = {s: sum(1 for r in report.rows if r["status"] == s) for s in ("PASS", "FAIL", "BLOCKED", "SKIP")}
    width = max(len(r["step"]) for r in report.rows)
    lines = [f"handuPHASE release dry run, build {build}", ""]
    lines += [f"{r['status']:<8} {r['step']:<{width}}  {r['detail']}" for r in report.rows]
    lines += ["", "  ".join(f"{k} {v}" for k, v in counts.items())]
    text = "\n".join(lines) + "\n"
    (out / "dry-run-report.txt").write_text(text, encoding="utf-8")
    (out / "dry-run-report.json").write_text(json.dumps({"rows": report.rows, "counts": counts}, indent=2) + "\n",
                                             encoding="utf-8")
    print()
    print(text)
    failed = counts["FAIL"] > 0 or (args.strict and counts["BLOCKED"] > 0)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
