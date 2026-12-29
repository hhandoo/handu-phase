#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Check that the core libraries stay free of operating-system, UI toolkit and platform code.

1. Sources. Every #include and __has_include in src/core must name either a project header
   ("hp/..." or <hp/...>), a C++20 standard library header, a compiler intrinsics header, or a
   header of a reviewed header-only third-party library that is itself OS-free (nlohmann/json),
   from the allow-lists below. '#include MACRO' and '#pragma comment(lib, ...)' are rejected because
   they cannot be checked.
2. Binaries (optional, repeatable). The shared libraries that a built binary imports must all be
   on the allow-list for its kind and format:
     --binary PATH           a core test binary: the C and C++ run-time allow-list only;
     --platform-binary PATH  a platform-layer test binary (hp_platform_win_tests): the run-time
                             allow-list plus the operating-system libraries that the platform
                             layer is allowed to use (PE_PLATFORM_ALLOWED, ELF_PLATFORM_ALLOWED).
     --ui-binary PATH        a UI binary (handuphase.exe, hp_ui_tests.exe): the platform
                             allow-list plus the Qt modules on the allow-list of
                             docs/third-party.md#qt-module-policy (PE_UI_ALLOWED), so that a
                             Qt module outside the LGPL allow-list cannot be linked unnoticed.
   Imports are read with:
     PE (Windows):  dumpbin /dependents if it is on PATH, otherwise llvm-readobj
                    --coff-imports (or the tool given with --readobj).
     ELF (Linux):   readelf -d, otherwise objdump -p.
   The run-time allow-lists hold the C and C++ run-time libraries only (and the sanitizer run-time
   DLL on Windows); libgcc_s is accepted on Linux. The platform allow-lists add only libraries
   the platform layer links today (on Windows: AVRT for MMCSS, OLE32 for the COM calls of the
   WASAPI back end, BCRYPT for the random temporary names of the project file-system layer); a
   new operating-system library is added there in the same reviewed change that links it. If no
   tool can read a binary, or the tool output lists no imported library at all, the check fails
   with exit code 2 rather than passing silently.

Exit codes: 0 no findings, 1 findings, 2 usage or configuration error (including a missing tool).

Run with:  python -I tools/ci/check_osfree.py [--root DIR] [--staged] [--binary FILE ...]
                  [--platform-binary FILE ...] [PATH ...]
"""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hp_ci_common import add_file_selection_args, describe_selection, select_files  # noqa: E402

NAME = "check_osfree"

CORE_PREFIX = "src/core/"
CORE_SUFFIXES = (".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".ipp", ".inl", ".tpp")

# C++20 standard library headers ([headers] tables 24 and 25) plus <version> and <source_location>.
STANDARD_HEADERS = frozenset("""
algorithm any array atomic barrier bit bitset charconv chrono codecvt compare complex concepts
condition_variable coroutine deque exception execution filesystem format forward_list fstream
functional future initializer_list iomanip ios iosfwd iostream istream iterator latch limits list
locale map memory memory_resource mutex new numbers numeric optional ostream queue random ranges
ratio regex scoped_allocator semaphore set shared_mutex source_location span sstream stack
stdexcept stop_token streambuf string string_view syncstream system_error thread tuple type_traits
typeindex typeinfo unordered_map unordered_set utility valarray variant vector version
cassert cctype cerrno cfenv cfloat cinttypes climits clocale cmath csetjmp csignal cstdarg cstddef
cstdint cstdio cstdlib cstring ctime cuchar cwchar cwctype
""".split())

# Compiler-provided intrinsics headers (no operating-system API).
INTRINSIC_HEADERS = frozenset("""
immintrin.h xmmintrin.h emmintrin.h pmmintrin.h tmmintrin.h smmintrin.h nmmintrin.h
x86intrin.h intrin.h arm_neon.h arm_acle.h
""".split())

# Headers of reviewed, header-only, OS-free third-party libraries (the project file format uses
# nlohmann/json; see docs/third-party.md). Adding an entry requires review that the library
# makes no operating-system calls.
THIRD_PARTY_HEADERS = frozenset("""
nlohmann/json.hpp nlohmann/json_fwd.hpp
""".split())

INCLUDE_RE = re.compile(r"^\s*#\s*include\s*(?P<spec><[^>]*>|\"[^\"]*\"|\S+)")
HAS_INCLUDE_RE = re.compile(r"__has_include\s*\(\s*(?P<spec><[^>]*>|\"[^\"]*\")\s*\)")
PRAGMA_LIB_RE = re.compile(r"^\s*#\s*pragma\s+comment\s*\(\s*lib\b")

# Run-time libraries a core binary may import. Names are compared case-insensitively for PE.
PE_ALLOWED = [
    re.compile(p, re.IGNORECASE) for p in (
        r"kernel32\.dll",                       # needed by the C run-time start-up code
        r"ucrtbased?\.dll",
        r"api-ms-win-crt-[a-z0-9-]+-l\d+-\d+-\d+\.dll",
        r"vcruntime140(?:_1)?d?\.dll",
        r"msvcp140(?:_1|_2|_atomic_wait|_codecvt_ids)?d?\.dll",
        r"msvcp140d_(?:atomic_wait|codecvt_ids)\.dll",  # debug names put the 'd' before the suffix
        r"clang_rt\.asan_dynamic-x86_64\.dll",  # AddressSanitizer builds only
    )
]
ELF_ALLOWED = [
    re.compile(p) for p in (
        r"libc\.so\.6",
        r"libm\.so\.6",
        r"libstdc\+\+\.so\.6",
        r"libgcc_s\.so\.1",                     # accepted by the project owner's decision
        r"ld-linux-(?:x86-64|aarch64)\.so\.[12]",
        # Parts of glibc that sanitizer run-times still link by name.
        r"libpthread\.so\.0",
        r"libdl\.so\.2",
        r"librt\.so\.1",
        r"libresolv\.so\.2",
    )
]


# Operating-system libraries the platform layers may import in addition to the run-time
# libraries. Keep these lists to what the platform code links (see src/platform/*/CMakeLists.txt).
PE_PLATFORM_ALLOWED = PE_ALLOWED + [
    re.compile(p, re.IGNORECASE) for p in (
        r"avrt\.dll",                           # MMCSS thread registration (src/platform/win)
        r"ole32\.dll",                          # COM for the WASAPI back end (src/platform/win)
        r"bcrypt\.dll",                         # BCryptGenRandom, project file system (src/platform/win)
    )
]
ELF_PLATFORM_ALLOWED = list(ELF_ALLOWED)  # the POSIX layer needs only the C and C++ run-time

# Qt modules the UI may link directly (debug builds add 'd' before '.dll'). This mirrors
# HP_QT_ALLOWED_MODULES in cmake/HpQt.cmake and the module policy in docs/third-party.md; OpenGL
# and Network are allowed there only as load-time dependencies of Qml and Quick, so handuPHASE
# binaries must not import them directly.
QT_UI_MODULES = ("Core", "Gui", "Widgets", "Svg", "Qml", "QmlMeta", "QmlModels", "QmlWorkerScript",
                 "Quick", "QuickWidgets", "QuickControls2", "QuickTemplates2", "Test")
PE_UI_ALLOWED = PE_PLATFORM_ALLOWED + [
    re.compile(rf"Qt6{module}d?\.dll", re.IGNORECASE) for module in QT_UI_MODULES
] + [
    re.compile(r"winhttp\.dll", re.IGNORECASE),  # the update check of handuphase.exe (ADR 0012)
]

ALLOW_LISTS = {
    ("core", "pe"): (PE_ALLOWED, "PE run-time"),
    ("core", "elf"): (ELF_ALLOWED, "ELF run-time"),
    ("platform", "pe"): (PE_PLATFORM_ALLOWED, "PE platform"),
    ("platform", "elf"): (ELF_PLATFORM_ALLOWED, "ELF platform"),
    ("ui", "pe"): (PE_UI_ALLOWED, "PE UI"),
    ("ui", "elf"): (ELF_PLATFORM_ALLOWED, "ELF platform"),
}


def check_include(spec: str) -> str | None:
    """Return why an include spec is not allowed, or None if it is allowed."""
    if spec.startswith('"') and spec.endswith('"'):
        name = spec[1:-1]
        if name.startswith("hp/"):
            return None
        return "quoted includes in core must name a project header under hp/"
    if spec.startswith("<") and spec.endswith(">"):
        name = spec[1:-1].strip()
        if (name.startswith("hp/") or name in STANDARD_HEADERS or name in INTRINSIC_HEADERS
                or name in THIRD_PARTY_HEADERS):
            return None
        return "not a standard library, intrinsics, reviewed third-party or project header"
    return "computed include cannot be checked"


def check_source(rel: str, text: str) -> list[str]:
    findings = []
    for line_no, line in enumerate(text.splitlines(), start=1):
        match = INCLUDE_RE.match(line)
        if match:
            reason = check_include(match.group("spec"))
            if reason:
                findings.append(f"{rel}:{line_no}: include {match.group('spec')}: {reason}")
        for has in HAS_INCLUDE_RE.finditer(line):
            reason = check_include(has.group("spec"))
            if reason:
                findings.append(f"{rel}:{line_no}: __has_include({has.group('spec')}): {reason}")
        if PRAGMA_LIB_RE.match(line):
            findings.append(f"{rel}:{line_no}: '#pragma comment(lib, ...)' is not allowed in core")
    return findings


def binary_format(path: Path) -> str | None:
    with path.open("rb") as handle:
        magic = handle.read(4)
    if magic[:2] == b"MZ":
        return "pe"
    if magic == b"\x7fELF":
        return "elf"
    return None


def _run(command: list[str]) -> str:
    result = subprocess.run(command, capture_output=True, check=False)
    if result.returncode != 0:
        raise RuntimeError(f"{Path(command[0]).name} failed with exit code {result.returncode}")
    return result.stdout.decode("utf-8", errors="replace")


def parse_dumpbin_dependents(output: str) -> list[str]:
    names = []
    in_list = False
    for line in output.splitlines():
        stripped = line.strip()
        if "has the following dependencies" in stripped:
            in_list = True
            continue
        if in_list:
            if not stripped:
                if names:
                    break
                continue
            if stripped.lower().endswith(".dll"):
                names.append(stripped)
            else:
                break
    return names


def parse_readobj_imports(output: str) -> list[str]:
    return re.findall(r"^\s*Name:\s*(\S+\.dll)\s*$", output, re.MULTILINE | re.IGNORECASE)


def parse_readelf_needed(output: str) -> list[str]:
    return re.findall(r"\(NEEDED\)\s+Shared library:\s*\[([^\]]+)\]", output)


def parse_objdump_needed(output: str) -> list[str]:
    return re.findall(r"^\s*NEEDED\s+(\S+)\s*$", output, re.MULTILINE)


def read_imports(path: Path, fmt: str, readobj: str | None) -> tuple[str, list[str]]:
    """Return (tool description, imported library names). Raises LookupError if no tool."""
    if fmt == "pe":
        if readobj is None and shutil.which("dumpbin"):
            return "dumpbin /dependents", parse_dumpbin_dependents(
                _run(["dumpbin", "/nologo", "/dependents", str(path)]))
        tool = readobj or shutil.which("llvm-readobj")
        if tool:
            imports = parse_readobj_imports(_run([tool, "--coff-imports", str(path)]))
            # Delay-loaded imports are listed by --coff-imports as well.
            return "llvm-readobj --coff-imports", imports
        raise LookupError("neither dumpbin nor llvm-readobj is available")
    if shutil.which("readelf"):
        return "readelf -d", parse_readelf_needed(_run(["readelf", "-d", "-W", str(path)]))
    if shutil.which("objdump"):
        return "objdump -p", parse_objdump_needed(_run(["objdump", "-p", str(path)]))
    raise LookupError("neither readelf nor objdump is available")


def check_binary(path: Path, readobj: str | None, kind: str = "core") -> tuple[list[str], int]:
    """Return (findings, exit-status contribution)."""
    try:
        fmt = binary_format(path)
    except OSError as error:
        print(f"{NAME}: cannot read {path}: {error.strerror}", file=sys.stderr)
        return [], 2
    if fmt is None:
        print(f"{NAME}: {path} is neither a PE nor an ELF file", file=sys.stderr)
        return [], 2
    try:
        tool, imports = read_imports(path, fmt, readobj)
    except LookupError as error:
        print(f"{NAME}: cannot check imports of {path}: {error}", file=sys.stderr)
        return [], 2
    except RuntimeError as error:
        print(f"{NAME}: cannot check imports of {path}: {error}", file=sys.stderr)
        return [], 2
    allowed, list_name = ALLOW_LISTS[(kind, fmt)]
    unique = sorted(set(imports), key=str.lower)
    if not unique:
        # Every dynamically linked core test binary imports at least the C run-time. An empty
        # list means the tool output was not understood, so passing would be vacuous.
        print(f"{NAME}: no imported libraries could be read from {path} with {tool}; "
              "the tool output may not be in the expected format", file=sys.stderr)
        return [], 2
    print(f"{NAME}: {path.name} ({kind}): {len(unique)} imported librar{'y' if len(unique) == 1 else 'ies'} "
          f"read with {tool}: {', '.join(unique) if unique else '(none)'}")
    findings = [f"{path}: imports '{name}', which is not on the {list_name} allow-list"
                for name in unique if not any(p.fullmatch(name) for p in allowed)]
    return findings, 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    add_file_selection_args(parser)
    parser.add_argument("--binary", action="append", type=Path, default=[],
                        help="built core test binary whose imports to check (repeatable)")
    parser.add_argument("--platform-binary", action="append", type=Path, default=[],
                        help="built platform-layer test binary whose imports to check against "
                             "the platform allow-list (repeatable)")
    parser.add_argument("--ui-binary", action="append", type=Path, default=[],
                        help="built UI binary whose imports to check against the UI allow-list "
                             "(platform allow-list plus the allowed Qt modules; repeatable)")
    parser.add_argument("--readobj", help="path to llvm-readobj to use for PE files")
    parser.add_argument("--no-sources", action="store_true",
                        help="check only the binaries given with --binary, --platform-binary "
                             "and --ui-binary")
    args = parser.parse_args()

    status = 0
    findings: list[str] = []

    if not args.no_sources:
        try:
            files = select_files(args)
        except (OSError, subprocess.CalledProcessError) as error:
            print(f"{NAME}: cannot list files: {error}", file=sys.stderr)
            return 2
        checked = 0
        for source in files:
            if not (source.rel.startswith(CORE_PREFIX) and source.rel.lower().endswith(CORE_SUFFIXES)):
                continue
            text = source.read_text()
            if text is None:
                findings.append(f"{source.rel}: cannot be read as text")
                continue
            checked += 1
            findings.extend(check_source(source.rel, text))
        print(f"{NAME}: {checked} core source file(s) among {describe_selection(args)} checked "
              "for includes")

    binaries = ([(b, "core") for b in args.binary] + [(b, "platform") for b in args.platform_binary]
                + [(b, "ui") for b in args.ui_binary])
    for binary, kind in binaries:
        binary_findings, binary_status = check_binary(binary, args.readobj, kind)
        findings.extend(binary_findings)
        status = max(status, binary_status)

    for finding in findings:
        print(finding)
    print(f"{NAME}: {len(binaries)} binar{'y' if len(binaries) == 1 else 'ies'} checked, "
          f"{len(findings)} finding(s)")
    if findings:
        status = max(status, 1)
    return status


if __name__ == "__main__":
    sys.exit(main())
