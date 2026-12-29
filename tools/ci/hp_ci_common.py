# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Shared helpers for the repository checks in tools/ci.

Every check accepts the same file-selection options:

  (no paths)      check tracked files plus untracked files that are not ignored (git ls-files)
  PATH ...        check only the given files (relative to --root or absolute); no git needed
  --staged        check the staged (index) version of files added, copied, modified or renamed
                  in the index; used by the pre-commit hook

Only read-only git commands are used (ls-files, diff --cached, cat-file).
"""

from __future__ import annotations

import argparse
import subprocess
from dataclasses import dataclass
from pathlib import Path

# Files larger than this are not scanned as text.
MAX_TEXT_BYTES = 8 * 1024 * 1024


def repo_root_default() -> Path:
    return Path(__file__).resolve().parents[2]


def add_file_selection_args(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--root", type=Path, default=repo_root_default(),
                        help="repository root (default: two levels above tools/ci)")
    parser.add_argument("--staged", action="store_true",
                        help="check the staged version of files changed in the index")
    parser.add_argument("paths", nargs="*", type=Path,
                        help="files to check instead of the repository file list")


@dataclass(frozen=True)
class SourceFile:
    """A file to check: its path relative to the root (POSIX form) and how to read it."""

    rel: str
    root: Path
    staged: bool

    def read_bytes(self) -> bytes | None:
        """File content, or None if it cannot be read or is too large."""
        if self.staged:
            result = subprocess.run(["git", "-C", str(self.root), "cat-file", "blob", f":{self.rel}"],
                                    capture_output=True, check=False)
            if result.returncode != 0 or len(result.stdout) > MAX_TEXT_BYTES:
                return None
            return result.stdout
        path = self.root / self.rel
        try:
            if path.stat().st_size > MAX_TEXT_BYTES:
                return None
            return path.read_bytes()
        except OSError:
            return None

    def read_text(self) -> str | None:
        """Text content, or None for unreadable, oversized or binary files (see decode_text)."""
        data = self.read_bytes()
        if data is None:
            return None
        return decode_text(data)


# Byte-order marks, longest first so that UTF-32 LE is not taken for UTF-16 LE.
_BOMS = (
    (b"\xff\xfe\x00\x00", "utf-32-le"),
    (b"\x00\x00\xfe\xff", "utf-32-be"),
    (b"\xef\xbb\xbf", "utf-8"),
    (b"\xff\xfe", "utf-16-le"),
    (b"\xfe\xff", "utf-16-be"),
)


def _looks_like_bomless_utf16(data: bytes) -> str | None:
    """Return 'utf-16-le' or 'utf-16-be' for BOM-less UTF-16 text, else None.

    Text in UTF-16 written by Windows tools without a BOM is mostly ASCII, so one byte of every
    pair is NUL. The file is taken as UTF-16 when it has an even length, at least 90% of the bytes
    at one parity are NUL, at most 10% at the other parity are NUL, and it decodes cleanly.
    """
    if len(data) < 2 or len(data) % 2:
        return None
    even, odd = data[0::2], data[1::2]
    pairs = len(data) // 2
    even_nul = even.count(0) / pairs
    odd_nul = odd.count(0) / pairs
    if odd_nul >= 0.9 and even_nul <= 0.1:
        encoding = "utf-16-le"
    elif even_nul >= 0.9 and odd_nul <= 0.1:
        encoding = "utf-16-be"
    else:
        return None
    try:
        data.decode(encoding)
    except UnicodeDecodeError:
        return None
    return encoding


def decode_text(data: bytes) -> str | None:
    """Decode file content as text, or return None if it is binary.

    - A UTF-8, UTF-16 or UTF-32 byte-order mark selects that encoding (the mark is removed).
    - Without a mark, NUL-free content is UTF-8 (invalid bytes are replaced).
    - Without a mark, content that looks like ASCII-range UTF-16 (one NUL byte in almost every
      pair, see _looks_like_bomless_utf16) is decoded as UTF-16.
    - Anything else that contains a NUL byte is binary.
    """
    for bom, encoding in _BOMS:
        if data.startswith(bom):
            body = data[len(bom):]
            if encoding == "utf-8" or len(body) % (4 if "32" in encoding else 2) == 0:
                return body.decode(encoding, errors="replace")
            break  # A mark followed by a truncated code unit: fall through to the checks below.
    if b"\0" not in data:
        return data.decode("utf-8", errors="replace")
    encoding = _looks_like_bomless_utf16(data)
    if encoding:
        return data.decode(encoding)
    return None


def _git_names(root: Path, args: list[str]) -> list[str]:
    result = subprocess.run(["git", "-C", str(root), *args], check=True, capture_output=True)
    return [n for n in result.stdout.decode("utf-8").split("\0") if n]


def select_files(args: argparse.Namespace) -> list[SourceFile]:
    """Resolve the file-selection options into a sorted list of files.

    Raises OSError or subprocess.CalledProcessError if git is needed and fails.
    """
    root: Path = args.root.resolve()
    if args.paths:
        files = []
        for raw in args.paths:
            path = raw if raw.is_absolute() else root / raw
            path = path.resolve()
            try:
                rel = path.relative_to(root).as_posix()
            except ValueError:
                raise OSError(f"{raw} is outside the root {root}") from None
            files.append(SourceFile(rel, root, staged=False))
        return sorted(files, key=lambda f: f.rel)
    if args.staged:
        names = _git_names(root, ["diff", "--cached", "--name-only", "--diff-filter=ACMR", "-z"])
        return [SourceFile(n, root, staged=True) for n in sorted(names)]
    names = _git_names(root, ["ls-files", "-z", "--cached", "--others", "--exclude-standard"])
    # Files deleted from the working tree but still tracked are skipped.
    return [SourceFile(n, root, staged=False) for n in sorted(set(names)) if (root / n).is_file()]


def describe_selection(args: argparse.Namespace) -> str:
    if args.paths:
        return "given files"
    if args.staged:
        return "staged files"
    return "repository files"
