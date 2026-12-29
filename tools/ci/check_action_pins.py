#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Check GitHub Actions workflow files: every external action is pinned to a full commit hash.

Rules for each YAML file under .github/ (workflows and composite actions):

- Every 'uses:' reference to another repository must be 'owner/repo[/path]@<40 hex digits>' and
  carry a trailing comment naming the release tag, for example
      uses: actions/checkout@0123...cdef # v5.1.0
  Tags, branches and short hashes are rejected because they can be moved.
- Local actions ('./path') are allowed; container actions must use 'docker://image@sha256:<64 hex>'.
- The 'pull_request_target' trigger is rejected.
- Workflow files must declare a top-level 'permissions:' block, and 'write-all' is rejected at
  any level.
- 'run:' scripts must not contain '${{ ... }}' expressions: the runner pastes the value into the
  script before the shell parses it, so an attacker-controlled value (a branch name, a pull
  request title) becomes code. Pass values through 'env:' and read them as environment variables.
- 'secrets.' references are rejected: the workflows need no secrets.
- Every 'actions/checkout' step must set 'persist-credentials: false' in its 'with:' block (or,
  for a flow-style step written on one line, in its 'with: {...}' mapping), so that the job token
  is not left in the checked-out repository's git configuration for later steps to read.

The check is line-based (no YAML library is needed) and reports every offending line.

Exit codes: 0 no findings, 1 findings, 2 usage or configuration error.

Run with:  python -I tools/ci/check_action_pins.py [--root DIR] [--staged] [PATH ...]
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hp_ci_common import add_file_selection_args, describe_selection, select_files  # noqa: E402

NAME = "check_action_pins"

USES_RE = re.compile(r"""(?:^|[\s{,-])uses\s*:\s*(?P<q>['"]?)(?P<ref>[^'"\s#,}]*)(?P=q)(?P<rest>.*)$""")
PINNED_RE = re.compile(r"^[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+(?:/[^@\s]+)?@[0-9a-f]{40}$")
DOCKER_RE = re.compile(r"^docker://[^@\s]+@sha256:[0-9a-f]{64}$")
TAG_COMMENT_RE = re.compile(r"#\s*\S+")
PRT_RE = re.compile(r"\bpull_request_target\b")
TOP_PERMISSIONS_RE = re.compile(r"^permissions\s*:")
WRITE_ALL_RE = re.compile(r"(?:^|[\s{,-])permissions\s*:\s*['\"]?write-all\b")
RUN_RE = re.compile(r"^(?P<lead>\s*(?:-\s+)?)run\s*:(?P<value>.*)$")
EXPRESSION_RE = re.compile(r"\$\{\{")
SECRETS_RE = re.compile(r"\bsecrets\s*(?:\.|\[)")
# Owner and repository names are case-insensitive on GitHub, so "Actions/Checkout@..." is the same
# action and must not escape the rule.
CHECKOUT_RE = re.compile(r"^actions/checkout(?:@|/)", re.IGNORECASE)
KEY_RE = re.compile(r"^(?P<indent>\s*)(?P<dash>-\s+)?(?P<key>[A-Za-z0-9_-]+)\s*:(?P<value>.*)$")
PERSIST_FALSE_RE = re.compile(r"""^\s*persist-credentials\s*:\s*(?P<q>['"]?)false(?P=q)\s*$""")
FLOW_PERSIST_FALSE_RE = re.compile(
    r"""\bwith\s*:\s*\{[^}]*\bpersist-credentials\s*:\s*(?P<q>['"]?)false(?P=q)\s*[,}]""")


def strip_comment(line: str) -> str:
    """Remove a YAML comment (a '#' at line start or after whitespace, outside quotes)."""
    quote = ""
    for index, char in enumerate(line):
        if quote:
            if char == quote:
                quote = ""
        elif char in "'\"":
            quote = char
        elif char == "#" and (index == 0 or line[index - 1].isspace()):
            return line[:index]
    return line


def is_workflow_file(rel: str) -> bool:
    return rel.startswith(".github/") and rel.endswith((".yml", ".yaml"))


def checkout_persists_credentials(lines: list[str], index: int) -> bool:
    """True if the checkout step whose 'uses:' is on lines[index] does not set
    'persist-credentials: false' under its 'with:' key."""
    code = strip_comment(lines[index])
    if "{" in code:
        # Flow-style step on one line: '- {uses: actions/checkout@..., with: {...}}'.
        return not FLOW_PERSIST_FALSE_RE.search(code)
    match = KEY_RE.match(code)
    if not match:
        return True
    # Column of the step's keys: the 'uses' key itself, also when it follows the '- ' marker.
    key_column = len(match.group("indent")) + len(match.group("dash") or "")
    # Find the first line of the step: walk back over sibling keys to the '- ' marker.
    start = index
    if not match.group("dash"):
        for back in range(index - 1, -1, -1):
            other = strip_comment(lines[back])
            if not other.strip() or len(other) - len(other.lstrip()) > key_column:
                continue  # blank, or nested under a sibling key such as an earlier 'with:'
            other_match = KEY_RE.match(other)
            if not other_match:
                return True
            column = len(other_match.group("indent")) + len(other_match.group("dash") or "")
            if column != key_column:
                return True  # not inside a block-style step
            if other_match.group("dash"):
                start = back
                break
        else:
            return True
    # Walk the step's keys to find 'with:' and read its block.
    in_with = False
    for offset, line in enumerate(lines[start:]):
        code = strip_comment(line)
        if not code.strip():
            continue
        if offset and len(code) - len(code.lstrip()) < key_column:
            break  # the step has ended (next step or a parent key)
        key = KEY_RE.match(code)
        if key and len(key.group("indent")) + len(key.group("dash") or "") == key_column:
            in_with = key.group("key") == "with"
            if in_with and FLOW_PERSIST_FALSE_RE.search(code):
                return False
            continue
        if in_with and PERSIST_FALSE_RE.match(code):
            return False
    return True


def check_text(rel: str, text: str) -> list[str]:
    findings = []
    has_top_permissions = False
    is_workflow = rel.startswith(".github/workflows/")
    run_block_column = -1  # key column of the 'run: |' block being read, or -1
    lines = text.splitlines()
    for line_no, line in enumerate(lines, start=1):
        code = strip_comment(line)
        if run_block_column >= 0:
            indent = len(line) - len(line.lstrip())
            if not line.strip() or indent > run_block_column:
                # Expressions are expanded in shell comments too, so the raw line is checked.
                if EXPRESSION_RE.search(line):
                    findings.append(f"{rel}:{line_no}: '${{{{ }}}}' expression inside a 'run:' script; "
                                    "pass the value through 'env:'")
                continue
            run_block_column = -1
        run = RUN_RE.match(code)
        if run:
            value = line[len(run.group("lead")):].split(":", 1)[1].strip()
            if value[:1] in ("|", ">"):
                run_block_column = len(run.group("lead"))
            elif EXPRESSION_RE.search(value):
                findings.append(f"{rel}:{line_no}: '${{{{ }}}}' expression inside a 'run:' script; "
                                "pass the value through 'env:'")
        if TOP_PERMISSIONS_RE.match(code):
            has_top_permissions = True
        if WRITE_ALL_RE.search(code):
            findings.append(f"{rel}:{line_no}: 'permissions: write-all' is not allowed; grant "
                            "individual scopes")
        if SECRETS_RE.search(code):
            findings.append(f"{rel}:{line_no}: 'secrets.' reference; the workflows must not use "
                            "secrets")
        if PRT_RE.search(code):
            findings.append(f"{rel}:{line_no}: 'pull_request_target' is not allowed")
        match = USES_RE.search(code)
        if not match:
            continue
        ref = match.group("ref")
        if ref.startswith("./"):
            continue
        if ref.startswith("docker://"):
            if not DOCKER_RE.match(ref):
                findings.append(f"{rel}:{line_no}: container action '{ref}' is not pinned to a "
                                "sha256 digest")
            continue
        if not PINNED_RE.match(ref):
            findings.append(f"{rel}:{line_no}: '{ref}' is not pinned to a full 40-character "
                            "commit hash")
            continue
        comment = line[len(code):]
        if not TAG_COMMENT_RE.search(comment):
            findings.append(f"{rel}:{line_no}: '{ref}' has no trailing '# <tag>' comment")
        if CHECKOUT_RE.match(ref) and checkout_persists_credentials(lines, line_no - 1):
            findings.append(f"{rel}:{line_no}: '{ref}' does not set 'persist-credentials: false' "
                            "under 'with:'")
    if is_workflow and not has_top_permissions:
        findings.append(f"{rel}: no top-level 'permissions:' block")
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
    references = 0
    findings: list[str] = []
    for source in files:
        if not is_workflow_file(source.rel):
            continue
        text = source.read_text()
        if text is None:
            findings.append(f"{source.rel}: cannot be read as text")
            continue
        checked += 1
        references += sum(1 for line in text.splitlines() if USES_RE.search(strip_comment(line)))
        findings.extend(check_text(source.rel, text))

    for finding in findings:
        print(finding)
    print(f"{NAME}: {checked} workflow file(s) among {describe_selection(args)} checked, "
          f"{references} 'uses:' reference(s), {len(findings)} finding(s)")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
