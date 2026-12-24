#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Check repository files for names that must not appear in the project, and for personal paths.

Two checks run on every selected file (its path and its content):

1. Name list. The list is kept outside the repository; its location is given by the environment
   variable HP_NAME_DENYLIST (a UTF-8 text file, one name per line; blank lines and lines starting
   with '#' are ignored). Matching is case-insensitive and on word boundaries. If the variable is
   not set, this part is skipped with a message and does not fail (CI does not have the list).
   Matches are reported by file, line and list entry number; the name itself is never printed, so
   the list does not leak into logs.
2. Personal paths. Home-directory paths (Windows, Linux, macOS) are always reported.

Exit codes: 0 no findings, 1 findings, 2 usage or configuration error.

Run with:  python -I tools/ci/check_names.py [--root DIR] [--staged] [PATH ...]
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hp_ci_common import add_file_selection_args, describe_selection, select_files  # noqa: E402

NAME = "check_names"

# Personal paths that must never be committed (home directories on Windows, Linux and macOS).
# Generic CI and placeholder accounts are allowed.
PERSONAL_PATH_PATTERNS = [
    re.compile(r"[A-Za-z]:[\\/]+Users[\\/]+(?!(?:Public|Default|runneradmin)\b)[^\\/\s\"'<>]+",
               re.IGNORECASE),
    re.compile(r"/home/(?!(?:runner|user)/)[a-z_][a-z0-9_-]*/"),
    re.compile(r"/Users/(?!(?:Shared|runner)/)[A-Za-z0-9._-]+/"),
]


def load_denylist(path: Path) -> list[re.Pattern[str]]:
    patterns: list[re.Pattern[str]] = []
    with path.open("r", encoding="utf-8") as handle:
        for raw in handle:
            entry = raw.strip()
            if not entry or entry.startswith("#"):
                continue
            patterns.append(re.compile(r"(?<![0-9A-Za-z])" + re.escape(entry) + r"(?![0-9A-Za-z])",
                                       re.IGNORECASE))
    return patterns


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    add_file_selection_args(parser)
    args = parser.parse_args()

    denylist: list[re.Pattern[str]] = []
    list_path = os.environ.get("HP_NAME_DENYLIST")
    if not list_path:
        print(f"{NAME}: HP_NAME_DENYLIST is not set: name-list check SKIPPED "
              "(personal-path check still runs)")
    else:
        try:
            denylist = load_denylist(Path(list_path))
        except (OSError, UnicodeDecodeError) as error:
            reason = error.strerror if isinstance(error, OSError) else "not valid UTF-8"
            print(f"{NAME}: cannot read the name list named by HP_NAME_DENYLIST: {reason}",
                  file=sys.stderr)
            return 2
        if not denylist:
            print(f"{NAME}: the name list named by HP_NAME_DENYLIST is empty", file=sys.stderr)
            return 2
        print(f"{NAME}: name list loaded ({len(denylist)} entries)")

    try:
        files = select_files(args)
    except (OSError, subprocess.CalledProcessError) as error:
        print(f"{NAME}: cannot list files: {error}", file=sys.stderr)
        return 2

    findings = 0
    skipped = 0
    for source in files:
        text = source.read_text()
        if text is None:
            skipped += 1
            text = ""  # The path itself is still checked.
        lines = [source.rel] + text.splitlines()
        for line_no, line in enumerate(lines):
            where = f"{source.rel}:{line_no}" if line_no else f"{source.rel} (path)"
            for index, pattern in enumerate(denylist, start=1):
                if pattern.search(line):
                    print(f"{where}: matches name list entry {index}")
                    findings += 1
            if any(pattern.search(line) for pattern in PERSONAL_PATH_PATTERNS):
                print(f"{where}: contains a personal path")
                findings += 1

    checks = "name list and personal paths" if denylist else "personal paths only"
    print(f"{NAME}: {len(files)} {describe_selection(args)} checked ({checks}; "
          f"{skipped} binary or unreadable, path only), {findings} finding(s)")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
