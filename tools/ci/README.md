# CI tools

Checks used by CI and by the pre-commit hook. Run the Python scripts with `python -I` (Python 3.8
or newer, standard library only). Each check prints what it checked and a summary line, and exits
with 0 (no findings), 1 (findings) or 2 (usage or configuration error, for example a missing tool).

The Python checks share the same file selection (see `hp_ci_common.py`): with no arguments they
check tracked files plus new files that are not ignored; `--staged` checks the staged version of
the files in the index (used by the hook); explicit paths check only those files. Files are read
as text when they are UTF-8, or UTF-16 or UTF-32 with a byte-order mark, or BOM-less UTF-16 of
mostly ASCII text (as some Windows tools write it); any other file that contains a NUL byte is
treated as binary (`decode_text` in `hp_ci_common.py`).

| Script | What it checks |
| --- | --- |
| `check_names.py` | Names from a deny-list kept outside the repository (path in the environment variable `HP_NAME_DENYLIST`) and personal home-directory paths. Without the variable the name-list part is skipped with a message, so CI does not fail; matches are reported by entry number, never by name. Names are also found inside identifiers; see the matching rules below. Binary files are checked by path only. |
| `check_spdx.py` | Every source file has `SPDX-License-Identifier: GPL-3.0-or-later` and `SPDX-FileCopyrightText: <year> The handuPHASE contributors` in its first ten lines. Markdown, JSON and licence texts are covered by `REUSE.toml`. |
| `check_banned_apis.py` | Banned C and C++ functions (unbounded string copies and formatting, `gets`, shell execution, unsafe temporary files, `atoi`-style parsing, `alloca`), `LoadLibrary*` without `LOAD_LIBRARY_SEARCH_*` flags, and direct `CreateFile*` calls outside reviewed path-validating wrappers. The full list with replacements is in the script. Comments and string literals are ignored. |
| `check_action_pins.py` | Every `uses:` in `.github/` names a full 40-character commit hash with a `# <tag>` comment; every `actions/checkout` step sets `persist-credentials: false` under `with:`; no `pull_request_target`; workflows declare top-level `permissions:` and never `write-all`; no `${{ }}` expressions inside `run:` scripts (values go through `env:`); no `secrets.` references. |
| `check_osfree.py` | `src/core` includes only standard library, compiler intrinsics and project headers. With `--binary FILE` it also checks the libraries a built core test binary imports (dumpbin or llvm-readobj for PE, readelf or objdump for ELF) against an allow-list of C and C++ run-time libraries. With `--platform-binary FILE` it checks a platform-layer test binary against the platform allow-list: the run-time libraries plus the operating-system libraries the platform layer links (today `avrt.dll`, `ole32.dll` and `bcrypt.dll` on Windows). With `--ui-binary FILE` it checks a UI executable against the platform allow-list plus the allowed Qt modules (`Qt6<Module>.dll` and its debug name, for the modules of the Qt module policy in `docs/third-party.md`; OpenGL and Network may not be imported directly). |
| `check_hardening.ps1` | Windows binaries: `dumpbin /headers /loadconfig` shows high-entropy ASLR, dynamic base, NX, Control Flow Guard, CET compatibility, a security cookie, CF instrumentation, the expected dependent load flag, and no writable and executable section. |
| `fetch_qt.py` | CI helper, not a check: installs the prebuilt Qt archives and the licence texts of their source tarballs listed in a pinned manifest (`qt-<version>-<arch>.json`, every URL with its SHA-256) into `<out>/<version>/<arch>` and `<out>/<version>/Src/<module>/LICENSES`. HTTPS only (redirects too); network errors, a redirect to a non-https mirror and a body shorter than its Content-Length are tried again; every digest is checked before anything is extracted, and a mismatch stops the run. The `.7z` archives are listed and unpacked with the preinstalled 7z (absolute and `..` paths are refused, and the Qt prefix is found from `bin/Qt6Core.dll`); from the source tarballs only the files directly under `<top>/LICENSES/` are written, through tarfile's `data` filter. `--validate-only` checks the manifest only. Checks that each binary module brought its licence data (`sbom/<module>-*.cdx.json`). Writes `QT_ROOT_DIR` to `GITHUB_ENV` when that is set. |
| `export_msvc_env.ps1` | CI helper: loads the MSVC x64 developer environment (found with vswhere) into later GitHub Actions steps, optionally with the Visual Studio clang-cl first on `PATH`. |

## Name matching rules

Each line of the deny-list is one entry; blank lines and lines starting with `#` are ignored.

- Matching ignores case. An entry is split into parts at every character that is not an ASCII
  letter or digit; in the text the parts may be joined by nothing or by one space, `_`, `-` or `.`.
  The entry `Foo Bar` matches `Foo Bar`, `foo_bar`, `FOO-BAR`, `foo.bar`, `FooBar` and `foobar`.
- An entry with five or more letters and digits also matches inside a longer word, so a name
  concatenated into an identifier (`myfoobarplugin`, `useFoobarHost`) is found.
- A shorter entry matches only as a whole identifier part, to avoid hits inside ordinary words.
  Parts are separated by any non-alphanumeric character, by a lower-to-upper-case change
  (`use|Foo`), by the end of a capital run followed by a lower-case letter (`FOO|Bar`) and by a
  letter-digit change (`foo|2`). The entry `foo` matches `FooWidget`, `useFoo`, `FOO_X`,
  `FOOBar` and `foo2`, but not `food` or `buffoon`.
- A line starting with `=` matches its entry as whole identifier parts only, whatever its length
  (for names that are also common words); a line starting with `*` matches anywhere, even if it
  is short. The marker is not part of the name.

## Tests

The tests for `fetch_qt.py` are in `tests/tools/test_fetch_qt.py` (synthetic files, a fake opener and a 7z stand-in, no network).
The tests for these checks are in `tests/tools/test_checks.py`; each check is run on seeded
violations that must fail (with synthetic names only, never entries of the real list):

```sh
python -I -m unittest discover -s tests/tools -p "test_*.py" -v
```

The tests also run the pre-commit hook in `--staged` mode and the dependency pin verification
(`cmake/HpDependencyPins.cmake`, in CMake script mode) against throw-away git repositories that
they create in the system temporary folder; they skip themselves when `git`, `sh` or `cmake` is
not available.

The pre-commit hook in `tools/hooks/` runs the names, SPDX, banned-function and action-pin checks
on staged files. Install it with `sh tools/hooks/install.sh` or
`powershell -NoProfile -ExecutionPolicy Bypass -File tools/hooks/install.ps1`.
