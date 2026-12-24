# CI tools

Checks used by CI and by the pre-commit hook. Run the Python scripts with `python -I` (Python 3.8
or newer, standard library only). Each check prints what it checked and a summary line, and exits
with 0 (no findings), 1 (findings) or 2 (usage or configuration error, for example a missing tool).

The Python checks share the same file selection (see `hp_ci_common.py`): with no arguments they
check tracked files plus new files that are not ignored; `--staged` checks the staged version of
the files in the index (used by the hook); explicit paths check only those files.

| Script | What it checks |
| --- | --- |
| `check_names.py` | Names from a deny-list kept outside the repository (path in the environment variable `HP_NAME_DENYLIST`) and personal home-directory paths. Without the variable the name-list part is skipped with a message, so CI does not fail; matches are reported by entry number, never by name. |
| `check_spdx.py` | Every source file has `SPDX-License-Identifier: GPL-3.0-or-later` and `SPDX-FileCopyrightText: <year> The handuPHASE contributors` in its first ten lines. Markdown, JSON and licence texts are covered by `REUSE.toml`. |
| `check_banned_apis.py` | Banned C and C++ functions (unbounded string copies and formatting, `gets`, shell execution, unsafe temporary files, `atoi`-style parsing, `alloca`), `LoadLibrary*` without `LOAD_LIBRARY_SEARCH_*` flags, and direct `CreateFile*` calls outside reviewed path-validating wrappers. The full list with replacements is in the script. Comments and string literals are ignored. |
| `check_action_pins.py` | Every `uses:` in `.github/` names a full 40-character commit hash with a `# <tag>` comment; no `pull_request_target`; workflows declare top-level `permissions:` and never `write-all`; no `${{ }}` expressions inside `run:` scripts (values go through `env:`); no `secrets.` references. |
| `check_osfree.py` | `src/core` includes only standard library, compiler intrinsics and project headers. With `--binary FILE` it also checks the libraries a built core test binary imports (dumpbin or llvm-readobj for PE, readelf or objdump for ELF) against an allow-list of C and C++ run-time libraries. |
| `check_hardening.ps1` | Windows binaries: `dumpbin /headers /loadconfig` shows high-entropy ASLR, dynamic base, NX, Control Flow Guard, CET compatibility, a security cookie, CF instrumentation, the expected dependent load flag, and no writable and executable section. |
| `export_msvc_env.ps1` | CI helper: loads the MSVC x64 developer environment (found with vswhere) into later GitHub Actions steps, optionally with the Visual Studio clang-cl first on `PATH`. |

The tests for these checks are in `tests/tools/test_checks.py`; each check is run on seeded
violations that must fail:

```sh
python -I -m unittest discover -s tests/tools -p "test_*.py" -v
```

The pre-commit hook in `tools/hooks/` runs the names, SPDX, banned-function and action-pin checks
on staged files. Install it with `sh tools/hooks/install.sh` or
`powershell -NoProfile -ExecutionPolicy Bypass -File tools/hooks/install.ps1`.
