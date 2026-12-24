#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Check the project's C and C++ sources for calls to banned functions.

Comments, string literals and character literals are blanked out before matching, so a name in
a comment or a log message is not reported. The rules are:

1. BANNED: calls that are never allowed (unbounded copies and formatting, unsafe input, shell
   execution, functions without error reporting). Each entry names its replacement.
2. Library loading: LoadLibrary, LoadLibraryA and LoadLibraryW are banned because they search the
   current directory and PATH. LoadLibraryExW is allowed only when its flags argument contains a
   LOAD_LIBRARY_SEARCH_* flag and not LOAD_WITH_ALTERED_SEARCH_PATH. LoadLibraryExA and the
   generic LoadLibraryEx are banned (ANSI paths).
3. File opening on Windows: CreateFile, CreateFileA, CreateFileW, CreateFile2 and CreateFile3
   open devices, pipes and alternate streams as well as files, so a path that comes from a user or
   a project file must be validated first. Direct calls are allowed only in the files listed in
   CREATE_FILE_ALLOWED_FILES, which are the reviewed wrappers that do that validation.

Exit codes: 0 no findings, 1 findings, 2 usage or configuration error.

Run with:  python -I tools/ci/check_banned_apis.py [--root DIR] [--staged] [PATH ...]
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hp_ci_common import add_file_selection_args, describe_selection, select_files  # noqa: E402

NAME = "check_banned_apis"

SOURCE_SUFFIXES = (".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".ipp", ".inl",
                   ".tpp", ".m", ".mm")

# Function name -> reason and replacement.
BANNED: dict[str, str] = {
    # Unbounded or truncating string copies and concatenation.
    "strcpy": "unbounded copy; use std::string or std::span with explicit sizes",
    "strcat": "unbounded concatenation; use std::string",
    "strncpy": "may leave the result unterminated; use std::string or an explicit-size copy",
    "strncat": "error-prone size argument; use std::string",
    "wcscpy": "unbounded copy; use std::wstring",
    "wcscat": "unbounded concatenation; use std::wstring",
    "wcsncpy": "may leave the result unterminated; use std::wstring",
    "wcsncat": "error-prone size argument; use std::wstring",
    "_mbscpy": "unbounded copy; use std::string",
    "_mbscat": "unbounded concatenation; use std::string",
    "_tcscpy": "unbounded copy; use std::basic_string",
    "_tcscat": "unbounded concatenation; use std::basic_string",
    "lstrcpy": "unbounded copy; use std::wstring",
    "lstrcpyA": "unbounded copy; use std::wstring",
    "lstrcpyW": "unbounded copy; use std::wstring",
    "lstrcpyn": "error-prone size argument; use std::wstring",
    "lstrcpynA": "error-prone size argument; use std::wstring",
    "lstrcpynW": "error-prone size argument; use std::wstring",
    "lstrcat": "unbounded concatenation; use std::wstring",
    "lstrcatA": "unbounded concatenation; use std::wstring",
    "lstrcatW": "unbounded concatenation; use std::wstring",
    "StrCpy": "unbounded copy; use std::wstring",
    "StrCpyA": "unbounded copy; use std::wstring",
    "StrCpyW": "unbounded copy; use std::wstring",
    "StrCat": "unbounded concatenation; use std::wstring",
    "StrCatA": "unbounded concatenation; use std::wstring",
    "StrCatW": "unbounded concatenation; use std::wstring",
    # Unbounded formatting.
    "sprintf": "unbounded output; use std::format or std::to_chars",
    "vsprintf": "unbounded output; use std::vformat",
    "_stprintf": "unbounded output; use std::format",
    "wsprintf": "unbounded output; use std::format",
    "wsprintfA": "unbounded output; use std::format",
    "wsprintfW": "unbounded output; use std::format",
    "wvsprintf": "unbounded output; use std::vformat",
    "wvsprintfA": "unbounded output; use std::vformat",
    "wvsprintfW": "unbounded output; use std::vformat",
    # Unsafe input.
    "gets": "unbounded input; use std::getline",
    "_getws": "unbounded input; use std::getline",
    # Shell and process execution through a command interpreter.
    "system": "runs a command interpreter; start processes through the platform layer",
    "_wsystem": "runs a command interpreter; start processes through the platform layer",
    "popen": "runs a command interpreter; start processes through the platform layer",
    "_popen": "runs a command interpreter; start processes through the platform layer",
    "_wpopen": "runs a command interpreter; start processes through the platform layer",
    "WinExec": "parses an unquoted command line; start processes through the platform layer",
    # Unsafe temporary files.
    "tmpnam": "race between name and creation; use the platform layer",
    "_tempnam": "race between name and creation; use the platform layer",
    "mktemp": "race between name and creation; use the platform layer",
    "_mktemp": "race between name and creation; use the platform layer",
    # No error reporting or hidden shared state.
    "atoi": "no error reporting; use std::from_chars",
    "atol": "no error reporting; use std::from_chars",
    "atoll": "no error reporting; use std::from_chars",
    "atof": "no error reporting; use std::from_chars",
    "strtok": "hidden shared state; use std::string_view splitting",
    # Stack allocation of run-time size.
    "alloca": "unbounded stack allocation; use a fixed-size buffer or a preallocated arena",
    "_alloca": "unbounded stack allocation; use a fixed-size buffer or a preallocated arena",
    # Library loading with the default (unsafe) search order.
    "LoadLibrary": "searches the current directory and PATH; use LoadLibraryExW with "
                   "LOAD_LIBRARY_SEARCH_* flags",
    "LoadLibraryA": "searches the current directory and PATH; use LoadLibraryExW with "
                    "LOAD_LIBRARY_SEARCH_* flags",
    "LoadLibraryW": "searches the current directory and PATH; use LoadLibraryExW with "
                    "LOAD_LIBRARY_SEARCH_* flags",
    "LoadLibraryEx": "generic name may resolve to the ANSI version; use LoadLibraryExW",
    "LoadLibraryExA": "ANSI path; use LoadLibraryExW with LOAD_LIBRARY_SEARCH_* flags",
}

LOAD_LIBRARY_EX_W = "LoadLibraryExW"

CREATE_FILE_FUNCTIONS = ("CreateFile", "CreateFileA", "CreateFileW", "CreateFile2", "CreateFile3")

# Reviewed wrappers that validate user-supplied paths before opening them (POSIX paths relative
# to the repository root). Adding a file here requires review of its path validation.
CREATE_FILE_ALLOWED_FILES: frozenset[str] = frozenset({
    # Project file-system layer: every path is checked by hp::project::validate_bundle_path(),
    # opened relative to a held folder handle, and reparse points are refused.
    "src/platform/win/src/bundle_fs.cpp",
    # Test helper that creates junctions inside a temporary scratch folder only.
    "tests/platform/support/links.cpp",
})

_ALL_NAMES = sorted(set(BANNED) | {LOAD_LIBRARY_EX_W} | set(CREATE_FILE_FUNCTIONS),
                    key=len, reverse=True)
CALL_RE = re.compile(r"(?<![A-Za-z0-9_])(" + "|".join(map(re.escape, _ALL_NAMES)) + r")\s*\(")

_RAW_PREFIXES = ("R", "LR", "uR", "UR", "u8R")


def blank_comments_and_literals(text: str) -> str:
    """Replace comments, string and character literals with spaces, keeping line breaks."""
    out = list(text)
    i = 0
    n = len(text)

    def blank(start: int, end: int) -> None:
        for k in range(start, min(end, n)):
            if out[k] != "\n":
                out[k] = " "

    while i < n:
        c = text[i]
        if c == "/" and i + 1 < n and text[i + 1] == "/":
            end = text.find("\n", i)
            end = n if end < 0 else end
            blank(i, end)
            i = end
        elif c == "/" and i + 1 < n and text[i + 1] == "*":
            end = text.find("*/", i + 2)
            end = n if end < 0 else end + 2
            blank(i, end)
            i = end
        elif c == '"':
            # Identifier characters right before the quote form the literal prefix.
            j = i
            while j > 0 and (text[j - 1].isalnum() or text[j - 1] == "_"):
                j -= 1
            prefix = text[j:i]
            if prefix in _RAW_PREFIXES:
                open_paren = text.find("(", i + 1)
                delimiter = text[i + 1:open_paren] if open_paren >= 0 else ""
                end = text.find(")" + delimiter + '"', open_paren + 1) if open_paren >= 0 else -1
                end = n if end < 0 else end + len(delimiter) + 2
            else:
                end = i + 1
                while end < n and text[end] != '"' and text[end] != "\n":
                    end += 2 if text[end] == "\\" else 1
                end = min(end + 1, n)
            blank(i + 1, end - 1)
            i = end
        elif c == "'":
            # A quote inside a number is a digit separator (1'000'000), not a literal.
            j = i
            while j > 0 and (text[j - 1].isalnum() or text[j - 1] in "_."):
                j -= 1
            if j < i and text[j].isdigit():
                i += 1
                continue
            end = i + 1
            while end < n and text[end] != "'" and text[end] != "\n":
                end += 2 if text[end] == "\\" else 1
            end = min(end + 1, n)
            blank(i + 1, end - 1)
            i = end
        else:
            i += 1
    return "".join(out)


def call_arguments(code: str, open_index: int) -> list[str] | None:
    """Top-level comma-separated arguments of the call whose '(' is at open_index."""
    depth = 0
    args: list[str] = []
    current: list[str] = []
    for k in range(open_index, len(code)):
        ch = code[k]
        if ch in "([{":
            depth += 1
            if depth == 1:
                continue
        elif ch in ")]}":
            depth -= 1
            if depth == 0:
                args.append("".join(current).strip())
                return args
        elif ch == "," and depth == 1:
            args.append("".join(current).strip())
            current = []
            continue
        current.append(ch)
    return None


def check_text(rel: str, text: str) -> list[str]:
    code = blank_comments_and_literals(text)
    line_starts = [0] + [m.end() for m in re.finditer("\n", code)]

    def line_of(index: int) -> int:
        lo, hi = 0, len(line_starts) - 1
        while lo < hi:
            mid = (lo + hi + 1) // 2
            if line_starts[mid] <= index:
                lo = mid
            else:
                hi = mid - 1
        return lo + 1

    findings = []
    for match in CALL_RE.finditer(code):
        name = match.group(1)
        where = f"{rel}:{line_of(match.start())}"
        if name in BANNED:
            findings.append(f"{where}: banned call '{name}': {BANNED[name]}")
        elif name == LOAD_LIBRARY_EX_W:
            args = call_arguments(code, match.end() - 1)
            if args is None or len(args) != 3:
                findings.append(f"{where}: '{name}' call could not be checked (expected three "
                                "arguments); pass LOAD_LIBRARY_SEARCH_* flags explicitly")
            elif "LOAD_WITH_ALTERED_SEARCH_PATH" in args[2]:
                findings.append(f"{where}: '{name}' with LOAD_WITH_ALTERED_SEARCH_PATH; use "
                                "LOAD_LIBRARY_SEARCH_* flags")
            elif "LOAD_LIBRARY_SEARCH_" not in args[2]:
                findings.append(f"{where}: '{name}' without LOAD_LIBRARY_SEARCH_* flags "
                                f"(flags argument: '{args[2]}')")
        elif name in CREATE_FILE_FUNCTIONS and rel not in CREATE_FILE_ALLOWED_FILES:
            findings.append(f"{where}: direct '{name}' call outside the reviewed path-validating "
                            "wrappers; open files through the platform file layer")
    return findings


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    add_file_selection_args(parser)
    args = parser.parse_args()

    try:
        files = select_files(args)
    except (OSError, subprocess.CalledProcessError) as error:
        print(f"{NAME}: cannot list files: {error}", file=sys.stderr)
        return 2

    checked = 0
    findings: list[str] = []
    for source in files:
        if not source.rel.lower().endswith(SOURCE_SUFFIXES):
            continue
        text = source.read_text()
        if text is None:
            findings.append(f"{source.rel}: cannot be read as text")
            continue
        checked += 1
        findings.extend(check_text(source.rel, text))

    for finding in findings:
        print(finding)
    print(f"{NAME}: {checked} C/C++ source file(s) among {describe_selection(args)} checked "
          f"against {len(BANNED) + 1 + len(CREATE_FILE_FUNCTIONS)} rules, "
          f"{len(findings)} finding(s)")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
