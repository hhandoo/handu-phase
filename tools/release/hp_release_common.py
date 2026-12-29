#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Shared helpers for the release tools in tools/release (standard library only).

- The pinned dependency list, read from cmake/Dependencies.cmake, and its cross-check against the
  tables in docs/third-party.md.
- Where each dependency's source tree is for a given build folder (the FETCHCONTENT_SOURCE_DIR_*
  override in CMakeCache.txt, or the folder FetchContent cloned into).
- A small PE reader that lists the imported and delay-loaded DLLs of a Windows binary.
- Deterministic time stamps (SOURCE_DATE_EPOCH, or the commit time of HEAD).
"""

from __future__ import annotations

import dataclasses
import hashlib
import os
import re
import struct
import subprocess
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

# GitHub repository of the project (fixed; used for SBOM references).
PROJECT_REPOSITORY = "https://github.com/hhandoo/handu-phase"


class ReleaseError(Exception):
    """A problem that stops a release tool (exit code 1)."""


@dataclasses.dataclass(frozen=True)
class Dependency:
    name: str          # CMake name, e.g. "nlohmann_json"
    repository: str    # upstream git URL
    commit: str        # full 40-hex pin
    tag: str           # reference tag (informational)
    licence: str       # SPDX expression
    purpose: str
    shipped: bool      # compiled into shipped binaries (docs/third-party.md)

    @property
    def purl(self) -> str:
        match = re.match(r"https://github\.com/([^/]+)/([^/]+?)(?:\.git)?$", self.repository)
        if not match:
            raise ReleaseError(f"{self.name}: cannot derive a package URL from {self.repository}")
        return f"pkg:github/{match.group(1)}/{match.group(2)}@{self.commit}"


_DECLARE_RE = re.compile(
    r"FetchContent_Declare\(\s*(?P<name>[A-Za-z0-9_]+)\s+GIT_REPOSITORY\s+\"\$\{(?P<var>HP_[A-Z0-9_]+)_REPOSITORY\}\""
    r"\s+GIT_TAG\s+\"\$\{(?P=var)_COMMIT\}\"",
    re.MULTILINE)
_COMMENT_RE = re.compile(
    r"^# (?P<label>\S+) (?P<tag>\S+) \((?P<licence>[^)]+)\): (?P<purpose>.+?)\.?\s*\n"
    r"set\((?P<var>HP_[A-Z0-9_]+)_REPOSITORY \"(?P<repo>[^\"]+)\"\)\s*\n"
    r"set\((?P=var)_COMMIT \"(?P<commit>[0-9a-f]{40})\"\)",
    re.MULTILINE)


def parse_dependencies_cmake(text: str) -> dict[str, dict[str, str]]:
    """Returns {cmake name: {repository, commit, tag, licence, purpose}} from Dependencies.cmake."""
    by_var: dict[str, dict[str, str]] = {}
    for m in _COMMENT_RE.finditer(text):
        by_var[m.group("var")] = {
            "repository": m.group("repo"), "commit": m.group("commit"), "tag": m.group("tag"),
            "licence": m.group("licence").strip(), "purpose": m.group("purpose").strip(),
        }
    result: dict[str, dict[str, str]] = {}
    used: set[str] = set()
    for m in _DECLARE_RE.finditer(text):
        var = m.group("var")
        if var not in by_var:
            raise ReleaseError(f"Dependencies.cmake: {m.group('name')} uses {var}_* but its pin block "
                               "(comment line, REPOSITORY and COMMIT) is missing or malformed")
        result[m.group("name")] = by_var[var]
        used.add(var)
    declares = len(re.findall(r"FetchContent_Declare\(", text))
    if declares != len(result):
        raise ReleaseError("Dependencies.cmake: a FetchContent_Declare does not use the "
                           "\"${HP_<NAME>_REPOSITORY}\" / \"${HP_<NAME>_COMMIT}\" form")
    if used != set(by_var):
        raise ReleaseError(f"Dependencies.cmake: pin blocks without FetchContent_Declare: {sorted(set(by_var) - used)}")
    if not result:
        raise ReleaseError("Dependencies.cmake: no dependencies found")
    return result


def _table_rows(text: str, heading_cells: list[str]) -> list[list[str]]:
    """Rows of the first Markdown table whose header starts with heading_cells."""
    lines = text.splitlines()
    for i, line in enumerate(lines):
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if cells[:len(heading_cells)] == heading_cells and i + 1 < len(lines):
            rows = []
            for row in lines[i + 2:]:
                if not row.strip().startswith("|"):
                    break
                rows.append([c.strip() for c in row.strip().strip("|").split("|")])
            return rows
    raise ReleaseError(f"docs/third-party.md: table starting with {heading_cells} not found")


def parse_third_party_doc(text: str) -> dict[str, dict[str, object]]:
    """Returns {cmake name: {repository, tag, commit, licence, shipped}} from docs/third-party.md."""
    result: dict[str, dict[str, object]] = {}
    for row in _table_rows(text, ["CMake name", "Upstream repository", "Tag", "Pinned commit"]):
        if len(row) < 5:
            raise ReleaseError(f"docs/third-party.md: short row {row}")
        name = row[0].strip("`")
        result[name] = {"repository": row[1], "tag": row[2], "commit": row[3].strip("`"),
                        "licence": row[4]}
    for row in _table_rows(text, ["CMake name", "Mechanism", "Linked into", "Shipped"]):
        name = row[0].strip("`")
        if name not in result:
            raise ReleaseError(f"docs/third-party.md: {name} is in the consumption table only")
        result[name]["shipped"] = row[3].lower() != "no"
    for name, entry in result.items():
        if "shipped" not in entry:
            raise ReleaseError(f"docs/third-party.md: {name} is missing from the consumption table")
    return result


def load_dependencies(repo: Path = REPO) -> list[Dependency]:
    """The pinned dependencies, after checking that Dependencies.cmake and third-party.md agree."""
    cmake = parse_dependencies_cmake((repo / "cmake" / "Dependencies.cmake").read_text(encoding="utf-8"))
    doc = parse_third_party_doc((repo / "docs" / "third-party.md").read_text(encoding="utf-8"))
    problems = []
    for name in sorted(set(cmake) | set(doc)):
        if name not in cmake:
            problems.append(f"{name}: listed in docs/third-party.md but not declared in Dependencies.cmake")
            continue
        if name not in doc:
            problems.append(f"{name}: declared in Dependencies.cmake but not listed in docs/third-party.md")
            continue
        for key in ("repository", "commit", "tag", "licence"):
            if cmake[name][key] != doc[name][key]:
                problems.append(f"{name}: {key} differs: Dependencies.cmake has {cmake[name][key]!r}, "
                                f"docs/third-party.md has {doc[name][key]!r}")
    if problems:
        raise ReleaseError("dependency list mismatch:\n  " + "\n  ".join(problems))
    return [Dependency(name=n, repository=cmake[n]["repository"], commit=cmake[n]["commit"],
                       tag=cmake[n]["tag"], licence=cmake[n]["licence"], purpose=cmake[n]["purpose"],
                       shipped=bool(doc[n]["shipped"]))
            for n in sorted(cmake, key=str.lower)]


def read_cmake_cache(build_dir: Path) -> dict[str, str]:
    cache = build_dir / "CMakeCache.txt"
    if not cache.is_file():
        raise ReleaseError(f"{cache} not found (configure the build first)")
    values: dict[str, str] = {}
    for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"^([A-Za-z0-9_.+-]+):[A-Z_]+=(.*)$", line)
        if m:
            values[m.group(1)] = m.group(2)
    return values


def dependency_source_dir(dep: Dependency, build_dir: Path | None,
                          overrides: dict[str, Path] | None = None) -> Path:
    """The source tree of `dep`: an explicit override, the build's FETCHCONTENT_SOURCE_DIR_<NAME>,
    or the folder FetchContent cloned into (<build>/_deps/<name>-src)."""
    if overrides and dep.name in overrides:
        return overrides[dep.name]
    if build_dir is None:
        raise ReleaseError(f"{dep.name}: no build folder and no explicit source folder given")
    cache = read_cmake_cache(build_dir)
    override = cache.get(f"FETCHCONTENT_SOURCE_DIR_{dep.name.upper()}", "")
    if override:
        return Path(override)
    fetched = build_dir / "_deps" / f"{dep.name.lower()}-src"
    if fetched.is_dir():
        return fetched
    raise ReleaseError(f"{dep.name}: source tree not found (no override in {build_dir / 'CMakeCache.txt'} "
                       f"and no {fetched})")


def git(*args: str, cwd: Path, binary: bool = False) -> str | bytes:
    result = subprocess.run(["git", *args], cwd=str(cwd), capture_output=True, check=False)
    if result.returncode != 0:
        raise ReleaseError(f"git {' '.join(args)} failed in {cwd}: "
                           f"{result.stderr.decode('utf-8', 'replace').strip()}")
    return result.stdout if binary else result.stdout.decode("utf-8", "replace").strip()


def verify_pinned_tree(dep: Dependency, source: Path) -> None:
    """The tree must be a git checkout whose HEAD is the pin (the same rule as the configure step)."""
    top = Path(str(git("rev-parse", "--show-toplevel", cwd=source)))
    if top.resolve() != source.resolve():
        raise ReleaseError(f"{dep.name}: {source} is not the root of a git checkout")
    head = git("rev-parse", "--verify", "HEAD", cwd=source)
    if head != dep.commit:
        raise ReleaseError(f"{dep.name}: {source} is at {head}, expected the pin {dep.commit}")


LICENCE_FILE_NAMES = ("LICENSE", "LICENSE.txt", "LICENSE.md", "LICENSE.MIT", "LICENCE", "COPYING")


def find_licence_file(source: Path) -> Path:
    for name in LICENCE_FILE_NAMES:
        candidate = source / name
        if candidate.is_file():
            return candidate
    raise ReleaseError(f"no licence file ({', '.join(LICENCE_FILE_NAMES)}) in {source}")


def source_date_epoch(repo: Path = REPO) -> int:
    value = os.environ.get("SOURCE_DATE_EPOCH", "")
    if value:
        if not value.isdigit():
            raise ReleaseError("SOURCE_DATE_EPOCH must be a decimal number of seconds")
        return int(value)
    return int(str(git("log", "-1", "--format=%ct", "HEAD", cwd=repo)))


def head_commit(repo: Path = REPO) -> str:
    return str(git("rev-parse", "--verify", "HEAD", cwd=repo))


def project_version(repo: Path = REPO) -> str:
    text = (repo / "CMakeLists.txt").read_text(encoding="utf-8")
    m = re.search(r"project\(handuPHASE\s+VERSION\s+(\d+\.\d+\.\d+)", text)
    if not m:
        raise ReleaseError("CMakeLists.txt: project(handuPHASE VERSION x.y.z) not found")
    return m.group(1)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


# ---- PE imports --------------------------------------------------------------------------------

def _rva_to_offset(sections: list[tuple[int, int, int, int]], rva: int) -> int:
    for va, vsize, raw, rawsize in sections:
        if va <= rva < va + max(vsize, rawsize):
            return raw + (rva - va)
    raise ReleaseError(f"RVA {rva:#x} is outside every section")


def _cstring(data: bytes, offset: int) -> str:
    end = data.find(b"\0", offset, offset + 512)
    if end < 0:
        raise ReleaseError("unterminated DLL name in the import table")
    return data[offset:end].decode("ascii", "replace")


def pe_imports(path: Path) -> tuple[list[str], list[str]]:
    """Names of the DLLs a PE file imports directly and through delay loading."""
    data = path.read_bytes()
    if data[:2] != b"MZ" or len(data) < 0x40:
        raise ReleaseError(f"{path}: not a PE file")
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        raise ReleaseError(f"{path}: no PE signature")
    num_sections, = struct.unpack_from("<H", data, pe + 6)
    opt_size, = struct.unpack_from("<H", data, pe + 20)
    opt = pe + 24
    magic, = struct.unpack_from("<H", data, opt)
    if magic == 0x20B:
        dirs = opt + 112
    elif magic == 0x10B:
        dirs = opt + 96
    else:
        raise ReleaseError(f"{path}: unknown optional header magic {magic:#x}")
    sections = []
    sec = opt + opt_size
    for i in range(num_sections):
        vsize, va, rawsize, raw = struct.unpack_from("<IIII", data, sec + i * 40 + 8)
        sections.append((va, vsize, raw, rawsize))

    def directory(index: int) -> tuple[int, int]:
        return struct.unpack_from("<II", data, dirs + index * 8)

    imports: list[str] = []
    rva, size = directory(1)
    if rva and size:
        off = _rva_to_offset(sections, rva)
        while True:
            entry = struct.unpack_from("<IIIII", data, off)
            if entry == (0, 0, 0, 0, 0):
                break
            imports.append(_cstring(data, _rva_to_offset(sections, entry[3])))
            off += 20
    delayed: list[str] = []
    rva, size = directory(13)
    if rva and size:
        off = _rva_to_offset(sections, rva)
        while True:
            entry = struct.unpack_from("<IIIIIIII", data, off)
            if entry[1] == 0:
                break
            name_rva = entry[1]
            if not entry[0] & 1:  # old-style descriptors hold virtual addresses
                image_base = struct.unpack_from("<Q" if magic == 0x20B else "<I", data,
                                                opt + (24 if magic == 0x20B else 28))[0]
                name_rva -= image_base
            delayed.append(_cstring(data, _rva_to_offset(sections, name_rva)))
            off += 32
    return imports, delayed
