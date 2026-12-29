#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Check that every source file carries the project's SPDX licence and copyright headers.

A file passes when its first HEADER_LINES lines contain both:

  SPDX-License-Identifier: GPL-3.0-or-later
  SPDX-FileCopyrightText: <year or year range> The handuPHASE contributors

Files that cannot carry a comment (Markdown, JSON, the licence texts, fuzz corpus inputs) are
covered by REUSE.toml
and are exempt here; see EXEMPT_PATTERNS. Every other text file is treated as a source file.

Exit codes: 0 all files pass, 1 findings, 2 usage or configuration error.

Run with:  python -I tools/ci/check_spdx.py [--root DIR] [--staged] [PATH ...]
"""

from __future__ import annotations

import argparse
import fnmatch
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hp_ci_common import add_file_selection_args, describe_selection, select_files  # noqa: E402

NAME = "check_spdx"

HEADER_LINES = 10

LICENSE_RE = re.compile(r"SPDX-License-Identifier:\s*GPL-3\.0-or-later\s*(?:\*/|-->)?\s*$")
COPYRIGHT_RE = re.compile(
    r"SPDX-FileCopyrightText:\s*\d{4}(?:-\d{4})?\s+The handuPHASE contributors\s*(?:\*/|-->)?\s*$")

# Files covered by REUSE.toml or that are licence texts themselves (fnmatch patterns on the
# POSIX path relative to the repository root).
EXEMPT_PATTERNS = [
    "*.md",
    "*.json",
    "LICENSE",
    "LICENSES/*",
    "REUSE.toml",
    "tests/fuzz/corpus/*",
]


def is_exempt(rel: str) -> bool:
    return any(fnmatch.fnmatchcase(rel, pattern) for pattern in EXEMPT_PATTERNS)


def check_text(text: str) -> list[str]:
    """Return the missing header kinds for one file's text."""
    head = text.splitlines()[:HEADER_LINES]
    missing = []
    if not any(LICENSE_RE.search(line) for line in head):
        missing.append("SPDX-License-Identifier: GPL-3.0-or-later")
    if not any(COPYRIGHT_RE.search(line) for line in head):
        missing.append("SPDX-FileCopyrightText: <year> The handuPHASE contributors")
    return missing


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    add_file_selection_args(parser)
    args = parser.parse_args()

    try:
        files = select_files(args)
    except (OSError, subprocess.CalledProcessError) as error:
        print(f"{NAME}: cannot list files: {error}", file=sys.stderr)
        return 2

    checked = exempt = 0
    findings = 0
    for source in files:
        if is_exempt(source.rel):
            exempt += 1
            continue
        text = source.read_text()
        if text is None:
            print(f"{source.rel}: binary or unreadable file is not covered by REUSE.toml")
            findings += 1
            continue
        checked += 1
        for header in check_text(text):
            print(f"{source.rel}: missing '{header}' in the first {HEADER_LINES} lines")
            findings += 1

    print(f"{NAME}: {checked} {describe_selection(args)} checked, {exempt} exempt "
          f"(covered by REUSE.toml), {findings} finding(s)")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
