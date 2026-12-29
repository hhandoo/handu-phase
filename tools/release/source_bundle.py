#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Reproducible source-mirror bundle: the repository at a commit plus the exact pinned sources of
every dependency, with a SHA-256 manifest.

  python -I tools/release/source_bundle.py --out FILE.tar.gz [--rev HEAD] [--build-dir BUILD]
                                           [--dep-dir NAME=PATH ...]
  python -I tools/release/source_bundle.py --verify FILE.tar.gz

Layout inside the archive (PREFIX is handuPHASE-<version>-<12 hex digits of the commit>):
  PREFIX/handuPHASE/...                 git archive of the commit (tracked files only, never the
                                        working tree)
  PREFIX/third_party/<name>-<commit>/   git archive of each dependency at its pinned commit, from
                                        the build's source tree (offline override or FetchContent
                                        clone); the tree's HEAD must be the pin
  PREFIX/BUNDLE.json                    what the bundle contains (commit, version, pins)
  PREFIX/MANIFEST.sha256                "<sha256>  <path>" for every file, sorted by path

Determinism: the archives ignore local line-ending settings (core.autocrlf); entries are sorted by path; every entry gets the same time stamp (SOURCE_DATE_EPOCH,
or the commit time), owner 0/0 without names, and mode 0644 (0755 for files git records as
executable); the tar is PAX format; gzip stores no file name and time 0. The same inputs give the
same tar stream and MANIFEST.sha256 on any machine, and a byte-identical .tar.gz with the same
Python and zlib build; the compressed bytes can differ between zlib builds.

Qt's sources are not included: they are published from the Qt project's own source archive of
the exact version (docs/release.md).

Exit codes: 0 success, 1 a release problem, 2 usage error.
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import json
import os
import sys
import tarfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hp_release_common import (  # noqa: E402
    REPO, ReleaseError, dependency_source_dir, git, load_dependencies, project_version, verify_pinned_tree)

NAME = "source_bundle"


def _archive_members(tree: Path, commit: str) -> list[tuple[str, bytes | None, str, bool]]:
    """(path, data or None for a link, link target, executable) of a git archive."""
    # The repository's bytes, whatever the local line-ending settings are (core.autocrlf would
    # otherwise rewrite text files on the way out and make the bundle depend on the machine).
    raw = git("-c", "core.autocrlf=false", "-c", "core.eol=lf", "archive", "--format=tar", commit,
              cwd=tree, binary=True)
    assert isinstance(raw, bytes)
    out = []
    with tarfile.open(fileobj=io.BytesIO(raw), mode="r:") as tar:
        for m in tar.getmembers():
            if m.isdir() or m.type == tarfile.XGLTYPE or m.name == "pax_global_header":
                continue
            if m.issym():
                out.append((m.name, None, m.linkname, False))
            elif m.isfile():
                f = tar.extractfile(m)
                assert f is not None
                out.append((m.name, f.read(), "", bool(m.mode & 0o100)))
            else:
                raise ReleaseError(f"{tree}: unexpected archive entry type for {m.name}")
    return out


def build(out: Path, rev: str, build_dir: Path | None, overrides: dict[str, Path], repo: Path = REPO) -> str:
    commit = str(git("rev-parse", "--verify", f"{rev}^{{commit}}", cwd=repo))
    env_epoch = os.environ.get("SOURCE_DATE_EPOCH", "")
    epoch = int(env_epoch) if env_epoch.isdigit() else int(str(git("log", "-1", "--format=%ct", commit, cwd=repo)))
    version = project_version(repo)
    prefix = f"handuPHASE-{version}-{commit[:12]}/"

    entries: dict[str, tuple[bytes | None, str, bool]] = {}

    def add(path: str, data: bytes | None, link: str = "", executable: bool = False) -> None:
        if path in entries:
            raise ReleaseError(f"duplicate path {path}")
        entries[path] = (data, link, executable)

    for name, data, link, executable in _archive_members(repo, commit):
        add(prefix + "handuPHASE/" + name, data, link, executable)

    pins = []
    for dep in load_dependencies(repo):
        source = dependency_source_dir(dep, build_dir, overrides)
        verify_pinned_tree(dep, source)
        base = f"{prefix}third_party/{dep.name}-{dep.commit}/"
        for name, data, link, executable in _archive_members(source, dep.commit):
            add(base + name, data, link, executable)
        pins.append({"name": dep.name, "repository": dep.repository, "commit": dep.commit, "tag": dep.tag,
                     "licence": dep.licence, "path": f"third_party/{dep.name}-{dep.commit}"})

    info = {"name": "handuPHASE", "version": version, "commit": commit, "source_date_epoch": epoch,
            "dependencies": pins,
            "not_included": ["Qt: published from the Qt project's source archive of the exact version"]}
    add(prefix + "BUNDLE.json", (json.dumps(info, indent=2, sort_keys=True) + "\n").encode("utf-8"))

    manifest_lines = []
    for path in sorted(entries):
        data, link, _ = entries[path]
        rel = path[len(prefix):]
        if data is None:
            manifest_lines.append(f"symlink {rel} -> {link}")
        else:
            manifest_lines.append(f"{hashlib.sha256(data).hexdigest()}  {rel}")
    add(prefix + "MANIFEST.sha256", ("\n".join(manifest_lines) + "\n").encode("utf-8"))

    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.with_name(out.name + ".partial")
    with tmp.open("wb") as raw_file:
        with gzip.GzipFile(filename="", mode="wb", fileobj=raw_file, mtime=0, compresslevel=9) as gz:
            with tarfile.open(fileobj=gz, mode="w", format=tarfile.PAX_FORMAT) as tar:
                for path in sorted(entries):
                    data, link, executable = entries[path]
                    info_entry = tarfile.TarInfo(path)
                    info_entry.mtime = epoch
                    info_entry.uid = info_entry.gid = 0
                    info_entry.uname = info_entry.gname = ""
                    if data is None:
                        info_entry.type = tarfile.SYMTYPE
                        info_entry.linkname = link
                        info_entry.mode = 0o777
                        tar.addfile(info_entry)
                    else:
                        info_entry.size = len(data)
                        info_entry.mode = 0o755 if executable else 0o644
                        tar.addfile(info_entry, io.BytesIO(data))
    tmp.replace(out)
    digest = hashlib.sha256(out.read_bytes()).hexdigest()
    print(f"{NAME}: wrote {out} ({out.stat().st_size} bytes, {len(entries)} entries, sha256 {digest})")
    return digest


def verify(bundle: Path) -> list[str]:
    """Problems found when checking every file of a bundle against its manifest."""
    problems = []
    with tarfile.open(bundle, mode="r:gz") as tar:
        members = tar.getmembers()
        names = [m.name for m in members]
        if names != sorted(names):
            problems.append("entries are not sorted")
        manifests = [m for m in members if m.name.endswith("/MANIFEST.sha256") and m.name.count("/") == 1]
        if len(manifests) != 1:
            return problems + ["no single top-level MANIFEST.sha256"]
        prefix = manifests[0].name.split("/")[0] + "/"
        f = tar.extractfile(manifests[0])
        assert f is not None
        expected = {}
        for line in f.read().decode("utf-8").splitlines():
            if line.startswith("symlink "):
                rel = line[len("symlink "):].split(" -> ")[0]
                expected[rel] = None
            else:
                digest, rel = line.split("  ", 1)
                expected[rel] = digest
        seen = set()
        for m in members:
            rel = m.name[len(prefix):]
            if rel == "MANIFEST.sha256":
                continue
            if rel not in expected:
                problems.append(f"{rel}: not in the manifest")
                continue
            seen.add(rel)
            if m.isfile():
                data = tar.extractfile(m)
                assert data is not None
                if hashlib.sha256(data.read()).hexdigest() != expected[rel]:
                    problems.append(f"{rel}: hash differs from the manifest")
        for rel in sorted(set(expected) - seen):
            problems.append(f"{rel}: in the manifest but not in the archive")
    return problems


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--out", type=Path)
    parser.add_argument("--rev", default="HEAD")
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--dep-dir", action="append", default=[], help="NAME=PATH source tree of a dependency")
    parser.add_argument("--verify", type=Path)
    parser.add_argument("--repo", type=Path, default=REPO, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    try:
        if args.verify:
            problems = verify(args.verify)
            for p in problems[:50]:
                print(f"{NAME}: {p}")
            print(f"{NAME}: {args.verify}: {'OK' if not problems else f'{len(problems)} problem(s)'}")
            return 1 if problems else 0
        if args.out is None:
            parser.error("--out is required unless --verify is given")
        overrides = {}
        for v in args.dep_dir:
            if "=" not in v:
                parser.error(f"--dep-dir expects NAME=PATH, got {v!r}")
            name, path = v.split("=", 1)
            overrides[name] = Path(path)
        build(args.out, args.rev, args.build_dir, overrides, args.repo)
        return 0
    except ReleaseError as e:
        print(f"{NAME}: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
