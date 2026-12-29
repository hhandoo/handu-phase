#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Curated Windows deployment of a release build (ADR 0001, ADR 0013, docs/third-party.md).

  python -I tools/release/deploy.py --build-dir BUILD --out PACKAGE [--extra-build DIR ...]
                                    [--qt-dir QTDIR] [--config Release] [--force]
  python -I tools/release/deploy.py --verify PACKAGE [--qt-dir QTDIR]

Deployment:
 1. `cmake --install BUILD --component runtime` into PACKAGE (and the same for every
    --extra-build, used by the dry run for the Qt stand-in while the UI is not in the build);
 2. if an installed program imports Qt, windeployqt with the explicit options of
    deploy-allowlist.json (no translations, no software OpenGL, no shader compilers, no compiler
    run-time installer, no debugging, TLS, network-information or generic plugins);
 3. the C++ run-time DLLs the programs import, copied from the toolset's redistributable folder
    (VCToolsRedistDir) next to the programs; a debug run-time import stops the deployment;
 4. NOTICES.txt and sbom.cdx.json (tools/release/sbom.py, with the deployed Qt modules and
    plugins), and LICENSE.txt;
 5. verification (also available alone with --verify):
    - every file is on the allow-list and none matches a forbidden pattern (a GPL-only Qt module,
      the software OpenGL renderer, debug files, translations, ...);
    - every required program and document is present;
    - every DLL that a binary imports (directly or delay-loaded) is in the package or is an
      operating-system DLL (an API set, or present in the system folder and not one of the
      compiler run-time DLLs, which must be in the package);
    - handuPHASE's own programs import no network library except the ones the allow-list names
      for them (only the UI may import WinHTTP, for the update check);
    - the SBOM matches the dependency list (sbom.py --check).
    A file list with SHA-256 hashes is written next to the package (PACKAGE.files.sha256).

Works without the UI (the command-line programs only) and with it.

Exit codes: 0 success, 1 a deployment or verification problem, 2 usage error.
"""

from __future__ import annotations

import argparse
import fnmatch
import functools
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sbom  # noqa: E402
from hp_release_common import REPO, ReleaseError, pe_imports, sha256_file  # noqa: E402

NAME = "deploy"
ALLOWLIST = Path(__file__).resolve().parent / "deploy-allowlist.json"
MARKER = ".hp-deploy-staging"
DEBUG_RUNTIME = ("ucrtbased.dll", "vcruntime140d.dll", "vcruntime140_1d.dll", "msvcp140d.dll")


def load_allowlist(path: Path = ALLOWLIST) -> dict:
    data = json.loads(path.read_text(encoding="utf-8"))
    for key in ("documents", "programs", "compiler_runtime", "qt_files", "forbidden", "network_dlls", "windeployqt"):
        if key not in data:
            raise ReleaseError(f"{path}: missing key {key!r}")
    return data


def package_files(package: Path) -> list[str]:
    return sorted(p.relative_to(package).as_posix() for p in package.rglob("*") if p.is_file())


def _matches(rel: str, pattern: str) -> bool:
    rel_l, pat_l = rel.lower(), pattern.lower()
    if "/" in pat_l:
        return fnmatch.fnmatchcase(rel_l, pat_l)
    return fnmatch.fnmatchcase(rel_l.rsplit("/", 1)[-1], pat_l)


def classify(rel: str, allow: dict) -> str | None:
    """'document', 'program', 'runtime', 'qt' for an allowed file, None otherwise."""
    lower = rel.lower()
    if lower in (d.lower() for d in allow["documents"]):
        return "document"
    if lower in (p.lower() for p in allow["programs"]):
        return "program"
    if lower in (r.lower() for r in allow["compiler_runtime"]):
        return "runtime"
    if lower in (q.lower() for q in allow["qt_files"]):
        return "qt"
    return None


def system_dir() -> Path:
    return Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32"


def is_system_dll(name: str, allow: dict) -> bool:
    lower = name.lower()
    if lower.startswith(("api-ms-win-", "ext-ms-")):
        return True
    if lower in (r.lower() for r in allow["compiler_runtime"]) or lower in DEBUG_RUNTIME:
        return False  # must come with the package, never from whatever the machine has installed
    return lower in _system_names(str(system_dir()))


@functools.lru_cache(maxsize=4)
def _system_names(folder: str) -> frozenset[str]:
    try:
        return frozenset(p.name.lower() for p in Path(folder).iterdir() if p.is_file())
    except OSError:
        return frozenset()


def verify(package: Path, allow: dict, check_sbom: bool = True) -> tuple[list[str], dict]:
    problems: list[str] = []
    files = package_files(package)
    kinds: dict[str, str] = {}
    for rel in files:
        if rel == MARKER:
            continue
        forbidden = next((p for p in allow["forbidden"] if _matches(rel, p)), None)
        if forbidden:
            problems.append(f"{rel}: forbidden (matches {forbidden!r})")
            continue
        kind = classify(rel, allow)
        if kind is None:
            problems.append(f"{rel}: not on the allow-list")
            continue
        kinds[rel] = kind
    names_lower = {rel.lower() for rel in files}
    for doc in allow["documents"]:
        if doc.lower() not in names_lower:
            problems.append(f"{doc}: required document missing")
    for program, rules in allow["programs"].items():
        if rules.get("required") and program.lower() not in names_lower:
            problems.append(f"{program}: required program missing")

    root_names = {rel.lower() for rel in files if "/" not in rel}
    network = {n.lower() for n in allow["network_dlls"]}
    import_count = 0
    for rel, kind in sorted(kinds.items()):
        if not rel.lower().endswith((".exe", ".dll")):
            continue
        try:
            imports, delayed = pe_imports(package / rel)
        except ReleaseError as e:
            problems.append(f"{rel}: {e}")
            continue
        import_count += len(imports) + len(delayed)
        for dll in imports + delayed:
            lower = dll.lower()
            if lower in DEBUG_RUNTIME:
                problems.append(f"{rel}: imports the debug run-time {dll} (deploy a release build)")
            elif lower in root_names:
                continue
            elif not is_system_dll(dll, allow):
                problems.append(f"{rel}: imports {dll}, which is neither in the package nor an "
                                "operating-system DLL")
        if kind == "program":
            rules = next(v for k, v in allow["programs"].items() if k.lower() == rel.lower())
            permitted = {n.lower() for n in rules.get("network_imports", [])}
            for dll in imports + delayed:
                if dll.lower() in network and dll.lower() not in permitted:
                    problems.append(f"{rel}: imports the network library {dll}")
    if check_sbom and (package / sbom.SBOM_FILE).is_file():
        problems += [f"{sbom.SBOM_FILE}: {p}" for p in sbom.check(package / sbom.SBOM_FILE)]
    summary = {"files": len(kinds), "programs": sorted(r for r, k in kinds.items() if k == "program"),
               "qt": sorted(r for r, k in kinds.items() if k == "qt"),
               "runtime": sorted(r for r, k in kinds.items() if k == "runtime"), "imports": import_count}
    return problems, summary


def _run(command: list[str], what: str) -> str:
    result = subprocess.run(command, capture_output=True, text=True, check=False)
    if result.returncode != 0:
        raise ReleaseError(f"{what} failed with exit code {result.returncode}:\n{result.stdout}\n{result.stderr}")
    return result.stdout


def _prepare(package: Path, force: bool) -> None:
    if package.exists():
        if not (package / MARKER).is_file():
            if any(package.iterdir()):
                raise ReleaseError(f"{package} exists and was not made by this tool; choose an empty folder")
        elif not force:
            raise ReleaseError(f"{package} exists; pass --force to replace it")
        shutil.rmtree(package)
    package.mkdir(parents=True)
    (package / MARKER).write_text("staging folder of tools/release/deploy.py\n", encoding="utf-8")


def _redist_dir() -> Path:
    root = os.environ.get("VCToolsRedistDir", "")
    if not root:
        raise ReleaseError("VCToolsRedistDir is not set; run from a developer environment (vcvars64)")
    matches = sorted(Path(root, "x64").glob("*.CRT"))
    matches = [m for m in matches if "debug" not in m.name.lower() and "onecore" not in m.name.lower()]
    if len(matches) != 1:
        raise ReleaseError(f"cannot find the one x64 run-time folder under {root}: {matches}")
    return matches[0]


def deploy(build_dirs: list[Path], package: Path, qt_dir: Path | None, config: str, force: bool,
           allow: dict) -> dict:
    _prepare(package, force)
    for build in build_dirs:
        command = ["cmake", "--install", str(build), "--prefix", str(package), "--component", "runtime"]
        if config:
            command += ["--config", config]
        _run(command, f"cmake --install {build}")

    programs = [p for p in package.glob("*.exe")]
    qt_programs = [p for p in programs
                   if any(d.lower().startswith("qt6") for d in sum(pe_imports(p), []))]
    if qt_programs:
        if qt_dir is None:
            raise ReleaseError(f"{[p.name for p in qt_programs]} use Qt; pass --qt-dir")
        windeployqt = qt_dir / "bin" / "windeployqt.exe"
        for program in qt_programs:
            _run([str(windeployqt), *allow["windeployqt"], "--dir", str(package), str(program)],
                 f"windeployqt {program.name}")

    # The compiler run-time, app-local, for whatever the binaries import.
    wanted = set()
    for p in sorted(package.rglob("*")):
        if p.suffix.lower() in (".exe", ".dll") and p.is_file():
            for dll in sum(pe_imports(p), []):
                if dll.lower() in DEBUG_RUNTIME:
                    raise ReleaseError(f"{p.name} imports the debug run-time {dll}: deploy a release build")
                if dll.lower() in (r.lower() for r in allow["compiler_runtime"]):
                    wanted.add(dll.lower())
    if wanted:
        redist = _redist_dir()
        available = {f.name.lower(): f for f in redist.iterdir() if f.is_file()}
        # msvcp140.dll and its satellites need vcruntime140*.dll.
        wanted |= {"vcruntime140.dll", "vcruntime140_1.dll"} & set(available)
        for name in sorted(wanted):
            if name not in available:
                raise ReleaseError(f"{name} not found in {redist}")
            if not (package / available[name].name).exists():
                shutil.copy2(available[name], package / available[name].name)

    qt_components = []
    qt_lower = {k.lower(): v for k, v in allow["qt_files"].items()}
    for rel in package_files(package):
        if rel.lower() in qt_lower:
            qt_components.append(qt_lower[rel.lower()])
    runtime_files = sorted(f.name for f in package.iterdir()
                           if f.name.lower() in (r.lower() for r in allow["compiler_runtime"]))
    sbom.generate(build_dirs[0], package, qt_dir, qt_components, {}, runtime_files=runtime_files,
                  toolset_version=os.environ.get("VCToolsVersion", ""))
    shutil.copyfile(REPO / "LICENSE", package / "LICENSE.txt")
    (package / MARKER).unlink()

    problems, summary = verify(package, allow)
    listing = package.with_name(package.name + ".files.sha256")
    listing.write_text("".join(f"{sha256_file(package / rel)}  {rel}\n" for rel in package_files(package)),
                       encoding="utf-8", newline="\n")
    summary["problems"] = problems
    summary["listing"] = str(listing)
    return summary


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--extra-build", type=Path, action="append", default=[])
    parser.add_argument("--out", type=Path)
    parser.add_argument("--qt-dir", type=Path)
    parser.add_argument("--config", default="")
    parser.add_argument("--force", action="store_true")
    parser.add_argument("--verify", type=Path)
    parser.add_argument("--allowlist", type=Path, default=ALLOWLIST)
    args = parser.parse_args(argv)
    try:
        allow = load_allowlist(args.allowlist)
        if args.verify:
            problems, summary = verify(args.verify, allow)
        else:
            if args.build_dir is None or args.out is None:
                parser.error("--build-dir and --out are required unless --verify is given")
            summary = deploy([args.build_dir, *args.extra_build], args.out, args.qt_dir, args.config,
                             args.force, allow)
            problems = summary["problems"]
    except ReleaseError as e:
        print(f"{NAME}: {e}", file=sys.stderr)
        return 1
    for p in problems:
        print(f"{NAME}: {p}")
    print(f"{NAME}: {summary['files']} files: programs {', '.join(summary['programs']) or '-'}; "
          f"Qt files {len(summary['qt'])}; run-time DLLs {', '.join(summary['runtime']) or '-'}; "
          f"{summary['imports']} imports checked; {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
