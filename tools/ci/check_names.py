#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Check repository files for names that must not appear in the project, and for personal paths.

Two checks run on every selected file (its path and its content):

1. Name list. The list is kept outside the repository; its location is given by the environment
   variable HP_NAME_DENYLIST (a UTF-8 text file, one name per line; blank lines and lines starting
   with '#' are ignored). If the variable is not set, this part is skipped with a message and does
   not fail (CI does not have the list). Matches are reported by file, line and list entry
   number; the name itself is never printed, so the list does not leak into logs.
2. Personal paths. Home-directory paths (Windows, Linux, macOS) are always reported.

Name matching rules (see compile_entry):

- Matching ignores case. An entry is split into parts at every character that is not an ASCII
  letter or digit, and the parts may be joined in the text by nothing or by one space, '_', '-'
  or '.'. So the entry "Foo Bar" matches "Foo Bar", "foo_bar", "FOO-BAR", "foo.bar", "FooBar"
  and "foobar".
- Entries whose letters and digits number at least SUBSTRING_MIN_LENGTH (5) also match anywhere
  inside a longer word, so names concatenated into identifiers ("myfoobarplugin") are found.
- Shorter entries match only as a whole identifier part, which avoids hits inside ordinary words
  (a three-letter entry must not match in the middle of an unrelated word). An identifier part
  starts and ends at a non-alphanumeric character, at the start or end of the line, at a
  lower-case-to-upper-case change ("my|Foo|Bar"), before the last capital of an upper-case run
  that is followed by a lower-case letter ("FOO|Bar") or at a letter-digit change ("foo|2"). So
  a short entry "foo" is found in "FooWidget", "useFoo", "FOO_X", "FOOBar" and "foo2", but not
  in "food" or "buffoon".
- An entry line starting with '=' (the '=' is not part of the name) is always matched as whole
  identifier parts only, for names that are also common words; an entry line starting with '*'
  is always matched anywhere, even if it is short.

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


# Entries with at least this many letters and digits also match inside longer words.
SUBSTRING_MIN_LENGTH = 5

_ALNUM = "0-9A-Za-z"
# Where an identifier part may start: not after a letter or digit, or at a camel-case hump
# ("x|Foo"), at the end of an upper-case run followed by lower case ("XML|Parser"), or at a
# letter-digit change. The patterns are compiled without IGNORECASE so that [a-z] and [A-Z]
# keep their meaning; the name itself is matched case-insensitively with a scoped (?i:...) group.
_PART_START = (rf"(?:(?<![{_ALNUM}])|(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])"
               r"|(?<=[A-Za-z])(?=[0-9])|(?<=[0-9])(?=[A-Za-z]))")
_PART_END = (rf"(?:(?![{_ALNUM}])|(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])"
             r"|(?<=[A-Za-z])(?=[0-9])|(?<=[0-9])(?=[A-Za-z]))")
_SEPARATOR = r"[ _.\-]?"


def compile_entry(entry: str) -> re.Pattern[str] | None:
    """Compile one deny-list line into a pattern (see the module documentation), or None if the
    line holds no letters or digits."""
    mode = "auto"
    if entry[:1] in ("=", "*"):
        mode = "parts" if entry[0] == "=" else "anywhere"
        entry = entry[1:].strip()
    parts = [p for p in re.split(rf"[^{_ALNUM}]+", entry) if p]
    if not parts:
        return None
    body = "(?i:" + _SEPARATOR.join(re.escape(p) for p in parts) + ")"
    length = sum(len(p) for p in parts)
    if mode == "anywhere" or (mode == "auto" and length >= SUBSTRING_MIN_LENGTH):
        return re.compile(body)
    return re.compile(_PART_START + body + _PART_END)


def load_denylist(path: Path) -> list[re.Pattern[str]]:
    patterns: list[re.Pattern[str]] = []
    with path.open("r", encoding="utf-8-sig") as handle:
        for raw in handle:
            entry = raw.strip()
            if not entry or entry.startswith("#"):
                continue
            pattern = compile_entry(entry)
            if pattern is None:
                raise ValueError("an entry holds no letters or digits")
            patterns.append(pattern)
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
        except (OSError, UnicodeDecodeError, ValueError) as error:
            if isinstance(error, OSError):
                reason = error.strerror
            elif isinstance(error, UnicodeDecodeError):
                reason = "not valid UTF-8"
            else:
                reason = str(error)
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
