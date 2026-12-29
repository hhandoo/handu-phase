# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Tests for the repository checks in tools/ci and tools/hooks.

Every check is run as a subprocess on files written to a temporary directory: a clean case must
pass and each seeded violation must fail. Seeded content is built at run time so that this file
itself passes every check.

Run with:  python -I -m unittest discover -s tests/tools -p "test_*.py" -v
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
CI = REPO / "tools" / "ci"
HOOKS = REPO / "tools" / "hooks"

SPDX_LICENSE = "SPDX-License-" + "Identifier: GPL-3.0-or-later"
SPDX_COPYRIGHT = "SPDX-File" + "CopyrightText: 2026 The handuPHASE contributors"
CPP_HEADER = f"// {SPDX_LICENSE}\n// {SPDX_COPYRIGHT}\n\n"
FULL_SHA = "0123456789abcdef0123456789abcdef01234567"
CHECKOUT_STEP = (f"      - uses: actions/checkout@{FULL_SHA} # v5.1.0\n"
                 "        with:\n"
                 "          persist-credentials: false\n")


def run_check(script: str, root: Path, *args: str, env: dict[str, str] | None = None
              ) -> subprocess.CompletedProcess[str]:
    run_env = {k: v for k, v in os.environ.items() if k != "HP_NAME_DENYLIST"}
    if env:
        run_env.update(env)
    return subprocess.run([sys.executable, "-I", str(CI / script), "--root", str(root), *args],
                          capture_output=True, text=True, env=run_env, check=False)


class TempRepoCase(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="hp-check-")
        self.root = Path(self._tmp.name)

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def write(self, rel: str, content: str) -> str:
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8", newline="\n")
        return rel

    def assertExit(self, result: subprocess.CompletedProcess[str], code: int) -> None:
        self.assertEqual(result.returncode, code,
                         msg=f"expected exit {code}\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}")


class CheckNamesTest(TempRepoCase):
    WORD = "zzforbiddenzz"

    def denylist(self, content: str) -> dict[str, str]:
        path = self.root / "outside" / "list.txt"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
        return {"HP_NAME_DENYLIST": str(path)}

    def test_clean_file_passes(self) -> None:
        rel = self.write("a.txt", "nothing to see here\n")
        self.assertExit(run_check("check_names.py", self.root, rel,
                                  env=self.denylist(f"# comment\n{self.WORD}\n")), 0)

    def test_seeded_name_fails_without_printing_it(self) -> None:
        rel = self.write("a.txt", f"line one\nmentions {self.WORD.upper()} here\n")
        result = run_check("check_names.py", self.root, rel, env=self.denylist(f"{self.WORD}\n"))
        self.assertExit(result, 1)
        self.assertIn("a.txt:2: matches name list entry 1", result.stdout)
        self.assertNotIn(self.WORD, (result.stdout + result.stderr).lower())

    def test_seeded_name_in_path_fails(self) -> None:
        rel = self.write(f"dir/{self.WORD}.txt", "clean\n")
        result = run_check("check_names.py", self.root, rel, env=self.denylist(f"{self.WORD}\n"))
        self.assertExit(result, 1)
        self.assertIn("(path): matches name list entry 1", result.stdout)

    def names_result(self, entries: str, text: str) -> subprocess.CompletedProcess[str]:
        rel = self.write("a.txt", text + "\n")
        return run_check("check_names.py", self.root, rel, env=self.denylist(entries))

    def test_long_entries_match_inside_identifiers(self) -> None:
        # Synthetic names only. WORD has more than five letters, so it is found anywhere.
        word = self.WORD
        cases = [f"x{word}y", f"my{word}plugin", f"use{word.capitalize()}Widget",
                 f"{word.upper()}_DIR", f"lib{word}2.so", f"{word}-host"]
        for text in cases:
            with self.subTest(text=text):
                self.assertExit(self.names_result(f"{word}\n", text), 1)

    def test_multi_part_entries_match_joined_forms(self) -> None:
        entry = "Zqalpha Zqomega"
        for text in ("Zqalpha Zqomega", "zqalpha_zqomega", "ZQALPHA-ZQOMEGA", "zqalpha.zqomega",
                     "ZqalphaZqomega", "myzqalphazqomegahost"):
            with self.subTest(text=text):
                self.assertExit(self.names_result(f"{entry}\n", text), 1)
        for text in ("zqalpha and zqomega", "zqalpha only", "zqomega zqalpha"):
            with self.subTest(text=text):
                self.assertExit(self.names_result(f"{entry}\n", text), 0)

    def test_short_entries_match_identifier_parts_only(self) -> None:
        entry = "qxz"
        for text in ("qxz", "QxzWidget", "useQxz", "QXZ_FOO", "qxz2", "2qxz", "QXZBar",
                     "my_qxz_host", "a-qxz.b"):
            with self.subTest(text=text):
                self.assertExit(self.names_result(f"{entry}\n", text), 1)
        for text in ("aqxzb", "qxzed", "Qxzed", "XQXZ", "squxzy", "aqxz"):
            with self.subTest(text=text):
                self.assertExit(self.names_result(f"{entry}\n", text), 0)

    def test_entry_modifiers(self) -> None:
        # '=' keeps a long entry to identifier parts; '*' lets a short entry match anywhere.
        self.assertExit(self.names_result("=zqlongname\n", "myzqlongnamex"), 0)
        self.assertExit(self.names_result("=zqlongname\n", "MyZqlongnameHost"), 1)
        self.assertExit(self.names_result("=zqlongname\n", "zqlongname_dir"), 1)
        self.assertExit(self.names_result("*qxz\n", "aqxzb"), 1)
        self.assertExit(self.names_result("qxz\n", "aqxzb"), 0)

    def test_entry_without_letters_is_a_configuration_error(self) -> None:
        self.assertExit(self.names_result("--\n", "x"), 2)

    def test_utf16_and_utf32_files_are_checked(self) -> None:
        text = f"line one\nmentions {self.WORD} here\n"
        encodings = {
            "utf16-bom.txt": text.encode("utf-16"),
            "utf16le-nobom.txt": text.encode("utf-16-le"),
            "utf16be-bom.txt": b"\xfe\xff" + text.encode("utf-16-be"),
            "utf16be-nobom.txt": text.encode("utf-16-be"),
            "utf32-bom.txt": text.encode("utf-32"),
            "utf8-bom.txt": b"\xef\xbb\xbf" + text.encode("utf-8"),
        }
        env = self.denylist(f"{self.WORD}\n")
        for name, data in encodings.items():
            with self.subTest(file=name):
                (self.root / name).write_bytes(data)
                result = run_check("check_names.py", self.root, name, env=env)
                self.assertExit(result, 1)
                self.assertIn(f"{name}:2: matches name list entry 1", result.stdout)
                self.assertIn("0 binary or unreadable", result.stdout)

    def test_utf16_personal_path_fails_without_list(self) -> None:
        sample = "C:" + "\\Users\\" + "someone\\project"
        (self.root / "p.txt").write_bytes(f"path = {sample}\r\n".encode("utf-16"))
        self.assertExit(run_check("check_names.py", self.root, "p.txt"), 1)

    def test_binary_files_are_checked_by_path_only(self) -> None:
        data = b"\x00\x01\x02\xff" + self.WORD.encode("ascii") + b"\x00\x10\x00\x00\x7f"
        (self.root / "blob.bin").write_bytes(data)
        result = run_check("check_names.py", self.root, "blob.bin", env=self.denylist(f"{self.WORD}\n"))
        self.assertExit(result, 0)
        self.assertIn("1 binary or unreadable", result.stdout)

    def test_decode_text(self) -> None:
        sys.path.insert(0, str(CI))
        try:
            import hp_ci_common as common  # noqa: PLC0415
        finally:
            sys.path.remove(str(CI))
        self.assertEqual(common.decode_text(b"abc"), "abc")
        self.assertEqual(common.decode_text("abc".encode("utf-16")), "abc")
        self.assertEqual(common.decode_text("abc".encode("utf-16-le")), "abc")
        self.assertEqual(common.decode_text("abc".encode("utf-16-be")), "abc")
        self.assertEqual(common.decode_text("abc".encode("utf-32")), "abc")
        self.assertEqual(common.decode_text(b"\xef\xbb\xbfabc"), "abc")
        self.assertIsNone(common.decode_text(b"\x00\x00\x00\x01binary\x00"))
        self.assertIsNone(common.decode_text(b"ab\x00"))  # odd length with NUL: binary

    def test_unset_variable_skips_and_passes(self) -> None:
        rel = self.write("a.txt", f"{self.WORD}\n")
        result = run_check("check_names.py", self.root, rel)
        self.assertExit(result, 0)
        self.assertIn("HP_NAME_DENYLIST is not set", result.stdout)
        self.assertIn("SKIPPED", result.stdout)

    def test_personal_paths_fail_even_without_list(self) -> None:
        samples = [
            "C:" + "\\Users\\" + "someone\\project",
            "c:/" + "Users/" + "someone/project",
            "/ho" + "me/someone/project",
            "/Us" + "ers/someone/project",
        ]
        for sample in samples:
            with self.subTest(sample=sample):
                rel = self.write("p.txt", f"path = {sample}\n")
                self.assertExit(run_check("check_names.py", self.root, rel), 1)

    def test_generic_paths_pass(self) -> None:
        rel = self.write("p.txt", "C:" + "\\Users\\" + "Public\\x and /ho" + "me/runner/work\n")
        self.assertExit(run_check("check_names.py", self.root, rel), 0)

    def test_empty_list_is_a_configuration_error(self) -> None:
        rel = self.write("a.txt", "x\n")
        self.assertExit(run_check("check_names.py", self.root, rel, env=self.denylist("# only\n\n")), 2)

    def test_missing_list_is_a_configuration_error(self) -> None:
        rel = self.write("a.txt", "x\n")
        missing = {"HP_NAME_DENYLIST": str(self.root / "does-not-exist.txt")}
        self.assertExit(run_check("check_names.py", self.root, rel, env=missing), 2)


class CheckSpdxTest(TempRepoCase):
    def test_file_with_headers_passes(self) -> None:
        rel = self.write("src/a.cpp", CPP_HEADER + "int x;\n")
        self.assertExit(run_check("check_spdx.py", self.root, rel), 0)

    def test_headers_after_shebang_pass(self) -> None:
        rel = self.write("tools/x.py", f"#!/usr/bin/env python3\n# {SPDX_LICENSE}\n# {SPDX_COPYRIGHT}\n")
        self.assertExit(run_check("check_spdx.py", self.root, rel), 0)

    def test_missing_headers_fail(self) -> None:
        cases = {
            "none.cpp": "int x;\n",
            "no_copyright.cpp": f"// {SPDX_LICENSE}\nint x;\n",
            "no_license.cmake": f"# {SPDX_COPYRIGHT}\n",
            "wrong_license.hpp": f"// SPDX-License-Identifier: MIT\n// {SPDX_COPYRIGHT}\n",
            "too_late.py": "\n" * 12 + f"# {SPDX_LICENSE}\n# {SPDX_COPYRIGHT}\n",
        }
        for name, content in cases.items():
            with self.subTest(file=name):
                rel = self.write(f"src/{name}", content)
                self.assertExit(run_check("check_spdx.py", self.root, rel), 1)

    def test_markdown_and_json_are_exempt(self) -> None:
        md = self.write("docs/a.md", "# Title\n")
        js = self.write("CMakePresets.json", "{}\n")
        self.assertExit(run_check("check_spdx.py", self.root, md, js), 0)

    def test_fuzz_corpus_is_exempt_but_other_tests_are_not(self) -> None:
        corpus = self.write("tests/fuzz/corpus/bundle_path/valid--x.txt", "media/x.wav")
        self.assertExit(run_check("check_spdx.py", self.root, corpus), 0)
        other = self.write("tests/fuzz/x.txt", "media/x.wav")
        self.assertExit(run_check("check_spdx.py", self.root, other), 1)


class CheckBannedApisTest(TempRepoCase):
    def check(self, body: str) -> subprocess.CompletedProcess[str]:
        rel = self.write("src/x.cpp", CPP_HEADER + textwrap.dedent(body))
        return run_check("check_banned_apis.py", self.root, rel)

    def test_clean_source_passes(self) -> None:
        result = self.check("""
            #include <string>
            // strcpy(dst, src) in a comment is fine; so is "sprintf(" in a string.
            /* gets(buffer); */
            const char* text = "strcat(a, b)";
            const char* raw = R"x(LoadLibraryW(L"a.dll") )" x)x";
            int big = 1'000'000; char c = '(';
            int my_strcpy(int);  int v = my_strcpy(1);
            void f() { auto h = LoadLibraryExW(L"a.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }
            """)
        self.assertExit(result, 0)

    def test_seeded_banned_calls_fail(self) -> None:
        cases = [
            "void f(char* d, const char* s) { strcpy(d, s); }",
            "void f(char* d, const char* s) { std::strcat (d, s); }",
            "void f(char* d) { sprintf(d, \"%d\", 1); }",
            "void f(char* d) { gets(d); }",
            "int f(const char* s) { return atoi(s); }",
            "void f() { auto h = LoadLibraryA(\"a.dll\"); }",
            "void f() { auto h = LoadLibraryW(L\"a.dll\"); }",
            "void f() { auto h = LoadLibrary(TEXT(\"a.dll\")); }",
            "void f() { auto h = LoadLibraryExW(L\"a.dll\", nullptr, 0); }",
            "void f() { auto h = LoadLibraryExW(L\"a.dll\", nullptr, LOAD_WITH_ALTERED_SEARCH_PATH); }",
            "void f() { auto h = LoadLibraryExA(\"a.dll\", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }",
            "void f(const wchar_t* p) { CreateFileW(p, 0, 0, nullptr, 3, 0, nullptr); }",
            "void f(const wchar_t* p) { CreateFile2(p, 0, 0, 3, nullptr); }",
            "void f() { std::system(\"ls\"); }",
        ]
        for body in cases:
            with self.subTest(body=body):
                result = self.check(body + "\n")
                self.assertExit(result, 1)
                self.assertIn("src/x.cpp:", result.stdout)

    def test_line_numbers(self) -> None:
        result = self.check("\n\nvoid f(char* d) {\n  sprintf(d, \"x\");\n}\n")
        self.assertExit(result, 1)
        # Three header lines, two blank lines and the function line put the call on line 7.
        self.assertIn("src/x.cpp:7:", result.stdout)

    def test_non_source_files_are_ignored(self) -> None:
        rel = self.write("docs/x.txt", "strcpy(a, b);\n")
        self.assertExit(run_check("check_banned_apis.py", self.root, rel), 0)


class CheckActionPinsTest(TempRepoCase):
    def workflow(self, steps: str, *, permissions: bool = True, trigger: str = "pull_request") -> str:
        perms = "permissions:\n  contents: read\n" if permissions else ""
        return self.write(".github/workflows/w.yml",
                          f"name: w\non:\n  {trigger}:\n{perms}jobs:\n  a:\n    runs-on: x\n"
                          f"    steps:\n{steps}")

    def test_pinned_workflow_passes(self) -> None:
        rel = self.workflow(CHECKOUT_STEP +
                            f"      - uses: 'owner/repo/sub/dir@{FULL_SHA}'  # v1\n"
                            "      - uses: ./.github/actions/local\n"
                            "      - run: echo hi # uses: not-a-reference\n")
        self.assertExit(run_check("check_action_pins.py", self.root, rel), 0)

    def test_seeded_unpinned_references_fail(self) -> None:
        cases = [
            "      - uses: actions/checkout@v5\n",
            "      - uses: actions/checkout@main\n",
            "      - uses: actions/checkout@0123456 # v5\n",
            f"      - uses: actions/checkout@{FULL_SHA}\n",
            f"      - uses: actions/checkout@{FULL_SHA.upper()} # v5\n",
            "      - uses: actions/checkout\n",
            "      - uses: docker://alpine:3\n",
            "      - {uses: actions/checkout@v5}\n",
        ]
        for steps in cases:
            with self.subTest(steps=steps.strip()):
                self.assertExit(run_check("check_action_pins.py", self.root, self.workflow(steps)), 1)

    def test_pull_request_target_fails(self) -> None:
        rel = self.workflow(CHECKOUT_STEP, trigger="pull_request_target")
        self.assertExit(run_check("check_action_pins.py", self.root, rel), 1)

    def test_env_passing_and_plain_scripts_pass(self) -> None:
        rel = self.workflow(CHECKOUT_STEP +
                            "      - name: build\n"
                            "        env:\n"
                            "          REF: ${{ github.head_ref }}\n"
                            "        run: |\n"
                            "          echo \"$REF\"\n"
                            "          echo done\n"
                            "        shell: bash\n"
                            "      - run: echo \"$REF\"\n")
        self.assertExit(run_check("check_action_pins.py", self.root, rel), 0)

    def test_seeded_injection_write_all_and_secrets_fail(self) -> None:
        expr = "${{ github.event.pull_request.title }}"
        cases = [
            f"      - run: echo \"{expr}\"\n",
            f"      - run: |\n          echo hi\n          echo \"{expr}\"\n",
            f"      - run: >-\n          echo {expr}\n",
            f"      - run: |\n          # {expr}\n",
            f"      - name: x\n        run: |\n          make\n\n          echo {expr}\n",
            "    permissions: write-all\n",
            "      - env:\n          TOKEN: ${{ secrets.TOKEN }}\n        run: echo hi\n",
        ]
        for steps in cases:
            with self.subTest(steps=steps.strip()):
                self.assertExit(run_check("check_action_pins.py", self.root, self.workflow(steps)), 1)
        rel = self.write(".github/workflows/w.yml",
                         "name: w\non: push\npermissions: write-all\njobs: {}\n")
        self.assertExit(run_check("check_action_pins.py", self.root, rel), 1)

    def test_checkout_without_persisted_credentials_passes(self) -> None:
        sha = FULL_SHA
        cases = {
            "block, name first": (f"      - name: Check out\n        uses: actions/checkout@{sha} # v5\n"
                                  "        with:\n          fetch-depth: 1\n"
                                  "          persist-credentials: false\n"),
            "block, with before uses": ("      - name: Check out\n        with:\n"
                                        "          persist-credentials: false # keep the token out\n"
                                        f"        uses: actions/checkout@{sha} # v5\n"),
            "quoted value": (f"      - uses: actions/checkout@{sha} # v5\n        with:\n"
                             "          persist-credentials: 'false'\n"),
            "flow with": (f"      - uses: actions/checkout@{sha} # v5\n"
                          "        with: {fetch-depth: 1, persist-credentials: false}\n"),
            "flow step": (f"      - {{uses: actions/checkout@{sha}, with: {{persist-credentials: false}}}} # v5\n"),
            "two checkouts": CHECKOUT_STEP + "      - run: echo hi\n" + CHECKOUT_STEP,
        }
        for label, steps in cases.items():
            with self.subTest(case=label):
                self.assertExit(run_check("check_action_pins.py", self.root, self.workflow(steps)), 0)

    def test_seeded_persisted_credentials_fail(self) -> None:
        sha = FULL_SHA
        cases = {
            "no with": f"      - uses: actions/checkout@{sha} # v5\n",
            "name first, no with": f"      - name: x\n        uses: actions/checkout@{sha} # v5\n",
            "true": (f"      - uses: actions/checkout@{sha} # v5\n        with:\n"
                     "          persist-credentials: true\n"),
            "other inputs only": (f"      - uses: actions/checkout@{sha} # v5\n        with:\n"
                                  "          fetch-depth: 0\n"),
            "under env": (f"      - uses: actions/checkout@{sha} # v5\n        env:\n"
                          "          persist-credentials: false\n"),
            "in a comment": (f"      - uses: actions/checkout@{sha} # v5\n        with:\n"
                             "          fetch-depth: 1 # persist-credentials: false\n"),
            "in the next step": (f"      - uses: actions/checkout@{sha} # v5\n"
                                 "      - uses: ./local\n        with:\n"
                                 "          persist-credentials: false\n"),
            "flow without": f"      - {{uses: actions/checkout@{sha}}} # v5\n",
            "second checkout": CHECKOUT_STEP + f"      - uses: actions/checkout@{sha} # v5\n",
            "mixed-case name": f"      - uses: Actions/Checkout@{sha} # v5\n",
        }
        for label, steps in cases.items():
            with self.subTest(case=label):
                result = run_check("check_action_pins.py", self.root, self.workflow(steps))
                self.assertExit(result, 1)
                self.assertIn("persist-credentials: false", result.stdout)

    def test_missing_top_level_permissions_fails(self) -> None:
        rel = self.workflow(CHECKOUT_STEP, permissions=False)
        self.assertExit(run_check("check_action_pins.py", self.root, rel), 1)


class CheckOsFreeSourcesTest(TempRepoCase):
    def check(self, body: str, rel: str = "src/core/x/src/x.cpp") -> subprocess.CompletedProcess[str]:
        return run_check("check_osfree.py", self.root, self.write(rel, CPP_HEADER + body))

    def test_standard_and_project_includes_pass(self) -> None:
        body = ("#include \"hp/rt/rt.hpp\"\n#include <hp/timing/timing.hpp>\n#include <vector>\n"
                "#include <atomic>\n#include <cstdint>\n#include <immintrin.h>\n"
                "#include <nlohmann/json.hpp>\n#include <nlohmann/json_fwd.hpp>\n"
                "#if __has_include(<version>)\n#endif\n")
        self.assertExit(self.check(body), 0)

    def test_seeded_platform_includes_fail(self) -> None:
        cases = [
            "#include <windows.h>\n",
            "#include <Windows.h>\n",
            "#include <unistd.h>\n",
            "#include <pthread.h>\n",
            "#include <QtCore/QObject>\n",
            "#include <QObject>\n",
            "#include <CoreAudio/CoreAudio.h>\n",
            "#include <stdio.h>\n",
            "#include <nlohmann/detail/input/input_adapters.hpp>\n",
            "#include \"nlohmann/json.hpp\"\n",
            "#include \"platform/win/file.hpp\"\n",
            "#define H <windows.h>\n#include H\n",
            "#if __has_include(<sys/mman.h>)\n#endif\n",
            "#pragma comment(lib, \"winmm\")\n",
        ]
        for body in cases:
            with self.subTest(body=body.strip()):
                self.assertExit(self.check(body), 1)

    def test_files_outside_core_are_ignored(self) -> None:
        self.assertExit(self.check("#include <windows.h>\n", rel="src/platform/win/x.cpp"), 0)


def find_import_reader() -> list[str] | None:
    """Arguments that let check_osfree read imports on this machine, or None if it cannot."""
    if os.name == "nt":
        readobj = os.environ.get("HP_LLVM_READOBJ") or shutil.which("llvm-readobj")
        if not readobj:
            vswhere = Path(os.environ.get("ProgramFiles(x86)", "")) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
            if vswhere.is_file():
                found = subprocess.run([str(vswhere), "-latest", "-products", "*", "-property",
                                        "installationPath"], capture_output=True, text=True, check=False)
                for line in found.stdout.splitlines():
                    candidate = Path(line.strip()) / "VC" / "Tools" / "Llvm" / "x64" / "bin" / "llvm-readobj.exe"
                    if candidate.is_file():
                        readobj = str(candidate)
                        break
        if readobj:
            return ["--readobj", readobj]
        return [] if shutil.which("dumpbin") else None
    return [] if (shutil.which("readelf") or shutil.which("objdump")) else None


class CheckOsFreeBinaryTest(TempRepoCase):
    def test_seeded_binary_with_foreign_imports_fails(self) -> None:
        # The Python interpreter imports libraries outside the core run-time allow-list
        # (pythonX.Y.dll on Windows; libz, libexpat or libpython on Linux).
        reader = find_import_reader()
        if reader is None:
            self.skipTest("no tool to read binary imports is available")
        result = run_check("check_osfree.py", self.root, "--no-sources", "--binary",
                           str(Path(sys.executable).resolve()), *reader)
        self.assertExit(result, 1)
        self.assertIn("not on the", result.stdout)

    def test_unknown_file_format_is_an_error(self) -> None:
        self.write("not-a-binary.bin", "hello\n")
        result = run_check("check_osfree.py", self.root, "--no-sources", "--binary",
                           str(self.root / "not-a-binary.bin"))
        self.assertExit(result, 2)

    def test_unreadable_import_list_is_an_error(self) -> None:
        # A PE file whose import reader prints nothing recognisable must not pass.
        (self.root / "fake.exe").write_bytes(b"MZ" + b"\0" * 62)
        if os.name == "nt":
            reader = self.root / "readobj.cmd"
            reader.write_text("@echo File: fake.exe\r\n@exit /b 0\r\n", encoding="ascii")
        else:
            reader = self.root / "readobj.sh"
            reader.write_text("#!/bin/sh\necho 'File: fake.exe'\n", encoding="ascii")
            reader.chmod(0o755)
        result = run_check("check_osfree.py", self.root, "--no-sources", "--binary",
                           str(self.root / "fake.exe"), "--readobj", str(reader))
        self.assertExit(result, 2)
        self.assertIn("no imported libraries", result.stderr)

    def fake_reader(self, *dlls: str) -> Path:
        """A stand-in for llvm-readobj that lists the given DLLs as imports."""
        lines = [f"Name: {dll}" for dll in dlls]
        if os.name == "nt":
            reader = self.root / "readobj.cmd"
            reader.write_text("".join(f"@echo {line}\r\n" for line in lines) + "@exit /b 0\r\n",
                              encoding="ascii")
        else:
            reader = self.root / "readobj.sh"
            reader.write_text("#!/bin/sh\n" + "".join(f"echo '{line}'\n" for line in lines),
                              encoding="ascii")
            reader.chmod(0o755)
        return reader

    def run_kind(self, option: str, *dlls: str) -> subprocess.CompletedProcess[str]:
        (self.root / "fake.exe").write_bytes(b"MZ" + b"\0" * 62)
        return run_check("check_osfree.py", self.root, "--no-sources", option,
                         str(self.root / "fake.exe"), "--readobj", str(self.fake_reader(*dlls)))

    def test_platform_binary_may_import_platform_libraries(self) -> None:
        self.assertExit(self.run_kind("--platform-binary", "KERNEL32.dll", "AVRT.dll", "ole32.dll",
                                      "VCRUNTIME140.dll"), 0)

    def test_seeded_core_binary_with_platform_library_fails(self) -> None:
        result = self.run_kind("--binary", "KERNEL32.dll", "AVRT.dll")
        self.assertExit(result, 1)
        self.assertIn("'AVRT.dll', which is not on the PE run-time allow-list", result.stdout)

    def test_seeded_platform_binary_with_foreign_library_fails(self) -> None:
        for dll in ("USER32.dll", "OLEAUT32.dll", "Qt6Core.dll", "WINMM.dll"):
            with self.subTest(dll=dll):
                result = self.run_kind("--platform-binary", "KERNEL32.dll", "AVRT.dll", dll)
                self.assertExit(result, 1)
                self.assertIn(f"'{dll}', which is not on the PE platform allow-list", result.stdout)

    def test_ui_binary_may_import_allowed_qt_modules(self) -> None:
        self.assertExit(self.run_kind("--ui-binary", "KERNEL32.dll", "bcrypt.dll", "Qt6Core.dll",
                                      "Qt6Guid.dll", "Qt6Widgets.dll", "Qt6Quick.dll", "Qt6Test.dll",
                                      "MSVCP140.dll"), 0)

    def test_seeded_ui_binary_with_forbidden_qt_module_fails(self) -> None:
        for dll in ("Qt6Charts.dll", "Qt6Quick3D.dll", "Qt6Network.dll", "Qt6OpenGL.dll",
                    "Qt6VirtualKeyboard.dll", "Qt6Multimediad.dll", "USER32.dll"):
            with self.subTest(dll=dll):
                result = self.run_kind("--ui-binary", "KERNEL32.dll", "Qt6Core.dll", dll)
                self.assertExit(result, 1)
                self.assertIn(f"'{dll}', which is not on the PE UI allow-list", result.stdout)

    def test_only_ui_binaries_may_import_winhttp(self) -> None:
        # The update check (ADR 0012) lives in handuphase.exe; nothing else may import WinHTTP.
        self.assertExit(self.run_kind("--ui-binary", "KERNEL32.dll", "Qt6Core.dll", "WINHTTP.dll"), 0)
        for option in ("--binary", "--platform-binary"):
            with self.subTest(option=option):
                self.assertExit(self.run_kind(option, "KERNEL32.dll", "WINHTTP.dll"), 1)
        for dll in ("WININET.dll", "WS2_32.dll"):
            with self.subTest(dll=dll):
                self.assertExit(self.run_kind("--ui-binary", "KERNEL32.dll", dll), 1)

    def test_core_and_platform_binaries_may_not_import_qt(self) -> None:
        for option in ("--binary", "--platform-binary"):
            with self.subTest(option=option):
                self.assertExit(self.run_kind(option, "KERNEL32.dll", "Qt6Core.dll"), 1)

    def test_parsers_and_allow_lists(self) -> None:
        sys.path.insert(0, str(CI))
        try:
            import check_osfree as osfree  # noqa: PLC0415
        finally:
            sys.path.remove(str(CI))
        readelf = (" 0x0000000000000001 (NEEDED)             Shared library: [libstdc++.so.6]\n"
                   " 0x0000000000000001 (NEEDED)             Shared library: [libQt6Core.so.6]\n")
        self.assertEqual(osfree.parse_readelf_needed(readelf), ["libstdc++.so.6", "libQt6Core.so.6"])
        self.assertEqual(osfree.parse_objdump_needed("  NEEDED               libasound.so.2\n"),
                         ["libasound.so.2"])
        dumpbin = ("Dump of file x.exe\n\nFile Type: EXECUTABLE IMAGE\n\n"
                   "  Image has the following dependencies:\n\n    KERNEL32.dll\n    USER32.dll\n\n"
                   "  Summary\n")
        self.assertEqual(osfree.parse_dumpbin_dependents(dumpbin), ["KERNEL32.dll", "USER32.dll"])
        self.assertEqual(osfree.parse_readobj_imports("Import {\n  Name: ole32.dll\n}\n"), ["ole32.dll"])

        def allowed(name: str, patterns: list) -> bool:
            return any(p.fullmatch(name) for p in patterns)

        for name in ("KERNEL32.dll", "VCRUNTIME140_1.dll", "MSVCP140D.dll", "ucrtbased.dll",
                     "MSVCP140_ATOMIC_WAIT.dll", "MSVCP140D_ATOMIC_WAIT.dll", "VCRUNTIME140_1D.dll",
                     "api-ms-win-crt-runtime-l1-1-0.dll"):
            self.assertTrue(allowed(name, osfree.PE_ALLOWED), name)
        for name in ("USER32.dll", "ole32.dll", "Qt6Core.dll", "WINMM.dll", "api-ms-win-core-synch-l1-2-0.dll"):
            self.assertFalse(allowed(name, osfree.PE_ALLOWED), name)
        for name in ("libc.so.6", "libm.so.6", "libstdc++.so.6", "libgcc_s.so.1", "ld-linux-x86-64.so.2"):
            self.assertTrue(allowed(name, osfree.ELF_ALLOWED), name)
        for name in ("libQt6Core.so.6", "libasound.so.2", "libX11.so.6", "libz.so.1"):
            self.assertFalse(allowed(name, osfree.ELF_ALLOWED), name)
        self.assertFalse(allowed("AVRT.dll", osfree.PE_ALLOWED))
        self.assertTrue(allowed("AVRT.dll", osfree.PE_PLATFORM_ALLOWED))
        self.assertTrue(allowed("avrt.dll", osfree.PE_PLATFORM_ALLOWED))
        self.assertFalse(allowed("ole32.dll", osfree.PE_ALLOWED))
        self.assertTrue(allowed("ole32.dll", osfree.PE_PLATFORM_ALLOWED))
        self.assertTrue(allowed("OLE32.dll", osfree.PE_PLATFORM_ALLOWED))
        self.assertFalse(allowed("bcrypt.dll", osfree.PE_ALLOWED))
        self.assertTrue(allowed("bcrypt.dll", osfree.PE_PLATFORM_ALLOWED))
        for name in ("USER32.dll", "OLEAUT32.dll", "Qt6Core.dll", "avrt2.dll", "ole32x.dll",
                     "bcryptprimitives.dll", "ncrypt.dll"):
            self.assertFalse(allowed(name, osfree.PE_PLATFORM_ALLOWED), name)
        # The platform list extends the run-time list; it never drops an entry.
        for pattern in osfree.PE_ALLOWED:
            self.assertIn(pattern, osfree.PE_PLATFORM_ALLOWED)
        # The UI list extends the platform list with the allowed Qt modules only.
        for pattern in osfree.PE_PLATFORM_ALLOWED:
            self.assertIn(pattern, osfree.PE_UI_ALLOWED)
        for name in ("Qt6Core.dll", "Qt6Cored.dll", "qt6quick.dll", "Qt6QuickWidgetsd.dll", "Qt6Svg.dll"):
            self.assertTrue(allowed(name, osfree.PE_UI_ALLOWED), name)
        for name in ("Qt6Charts.dll", "Qt6Quick3D.dll", "Qt6Network.dll", "Qt6Cored2.dll", "Qt5Core.dll",
                     "Qt6Graphs.dll", "Qt6QuickTimeline.dll"):
            self.assertFalse(allowed(name, osfree.PE_UI_ALLOWED), name)


GOOD_DUMPBIN = """\
Dump of file fake.exe

PE signature found

File Type: EXECUTABLE IMAGE

OPTIONAL HEADER VALUES
            C160 DLL characteristics
                   High Entropy Virtual Addresses
                   Dynamic base
                   NX compatible
                   Control Flow Guard
                   Terminal Server Aware

SECTION HEADER #1
   .text name
60000020 flags
         Code
         Execute Read

SECTION HEADER #2
  .rdata name
40000040 flags
         Initialized Data
         Read Only

        00000001 extended DLL characteristics
                   CET compatible

  Section contains the following load config:

                0A00 Dependent Load Flag
    000000014006F080 Security Cookie
            00017500 Guard Flags
                       CF instrumented
                       FID table present
"""


@unittest.skipUnless(os.name == "nt", "check_hardening.ps1 checks Windows PE files")
class CheckHardeningTest(TempRepoCase):
    def setUp(self) -> None:
        super().setUp()
        self.shell = shutil.which("pwsh") or shutil.which("powershell")
        if not self.shell:
            self.skipTest("PowerShell is not available")
        self.write("fake.exe", "placeholder\n")
        # A stand-in for dumpbin that prints the prepared output.
        (self.root / "dumpbin.cmd").write_text('@type "%~dp0dump.txt"\r\n@exit /b 0\r\n', encoding="ascii")

    def run_hardening(self, dump: str, *extra: str) -> subprocess.CompletedProcess[str]:
        (self.root / "dump.txt").write_text(dump, encoding="ascii")
        return subprocess.run([self.shell, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                               "-File", str(CI / "check_hardening.ps1"),
                               "-Path", str(self.root / "fake.exe"),
                               "-DumpbinPath", str(self.root / "dumpbin.cmd"), *extra],
                              capture_output=True, text=True, check=False)

    def test_hardened_binary_passes(self) -> None:
        self.assertExit(self.run_hardening(GOOD_DUMPBIN), 0)

    def test_seeded_missing_flags_fail(self) -> None:
        removals = ["High Entropy Virtual Addresses", "Dynamic base", "NX compatible",
                    "Control Flow Guard", "CET compatible", "CF instrumented",
                    "Security Cookie", "Dependent Load Flag"]
        for text in removals:
            with self.subTest(missing=text):
                dump = "\n".join(line for line in GOOD_DUMPBIN.splitlines() if text not in line)
                self.assertExit(self.run_hardening(dump), 1)

    def test_seeded_wrong_values_fail(self) -> None:
        cases = {
            "zero cookie": GOOD_DUMPBIN.replace("000000014006F080 Security Cookie",
                                                "0000000000000000 Security Cookie"),
            "wrong load flag": GOOD_DUMPBIN.replace("0A00 Dependent Load Flag", "0000 Dependent Load Flag"),
            "writable code": GOOD_DUMPBIN.replace("Execute Read\n", "Execute Read Write\n"),
        }
        for label, dump in cases.items():
            with self.subTest(case=label):
                self.assertExit(self.run_hardening(dump), 1)

    def test_directory_selects_only_exe_and_dll_files(self) -> None:
        # The directory holds fake.exe, the stand-in dumpbin.cmd and dump.txt; only fake.exe and
        # the DLL below are binaries. Files under CMakeFiles and _deps are skipped.
        self.write("sub/fake.DLL", "placeholder\n")
        self.write("sub/notes.pdb", "placeholder\n")
        self.write("CMakeFiles/skipped.exe", "placeholder\n")
        (self.root / "dump.txt").write_text(GOOD_DUMPBIN, encoding="ascii")
        result = subprocess.run([self.shell, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                                 "-File", str(CI / "check_hardening.ps1"), "-Path", str(self.root),
                                 "-DumpbinPath", str(self.root / "dumpbin.cmd")],
                                capture_output=True, text=True, check=False)
        self.assertExit(result, 0)
        self.assertIn("2 binaries checked, 0 finding(s)", result.stdout)

    def test_load_flag_can_be_skipped_for_sanitizer_builds(self) -> None:
        dump = GOOD_DUMPBIN.replace("0A00 Dependent Load Flag", "0000 Dependent Load Flag")
        self.assertExit(self.run_hardening(dump, "-NoDependentLoadFlag"), 0)

    def test_missing_dumpbin_is_an_error(self) -> None:
        result = subprocess.run([self.shell, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                                 "-File", str(CI / "check_hardening.ps1"), "-Path", str(self.root / "fake.exe"),
                                 "-DumpbinPath", str(self.root / "missing.exe")],
                                capture_output=True, text=True, check=False)
        self.assertExit(result, 2)


class HookScriptsTest(unittest.TestCase):
    def test_shell_scripts_parse(self) -> None:
        sh = shutil.which("sh")
        if not sh:
            self.skipTest("sh is not available")
        for script in ("pre-commit", "install.sh"):
            with self.subTest(script=script):
                result = subprocess.run([sh, "-n", str(HOOKS / script)], capture_output=True,
                                        text=True, check=False)
                self.assertEqual(result.returncode, 0, msg=result.stderr)

    def test_hook_runs_the_required_checks(self) -> None:
        text = (HOOKS / "pre-commit").read_text(encoding="utf-8")
        for check in ("check_names", "check_spdx", "check_banned_apis", "check_action_pins"):
            self.assertIn(check, text)
        self.assertIn("--staged", text)


def isolated_git_env(scratch: Path) -> dict[str, str]:
    """Environment for git in a throw-away repository: no inherited repository variables, no
    user or system configuration (so no hooks, signing or templates from the developer), and
    no deny-list."""
    env = {k: v for k, v in os.environ.items()
           if not k.startswith("GIT_") and k != "HP_NAME_DENYLIST"}
    empty_config = scratch / "empty.gitconfig"
    empty_config.write_text("", encoding="ascii")
    env.update({"GIT_CONFIG_NOSYSTEM": "1", "GIT_CONFIG_GLOBAL": str(empty_config),
                "GIT_TERMINAL_PROMPT": "0"})
    return env


class GitScratchCase(unittest.TestCase):
    """A temporary git repository in the system temporary folder, never inside this repository."""

    def setUp(self) -> None:
        self.git = shutil.which("git")
        if not self.git:
            self.skipTest("git is not available")
        self._tmp = tempfile.TemporaryDirectory(prefix="hp-git-", dir=tempfile.gettempdir())
        scratch = Path(self._tmp.name).resolve()
        repo = REPO.resolve()
        if scratch == repo or repo in scratch.parents:
            self.fail(f"the temporary folder {scratch} is inside the project repository")
        self.env = isolated_git_env(scratch)
        self.repo = scratch / "repo"
        self.repo.mkdir()
        self.run_git("init", "-q")

    def tearDown(self) -> None:
        # Git marks object files read-only; clear that so the folder can be removed on Windows.
        for path in Path(self._tmp.name).rglob("*"):
            try:
                path.chmod(0o700 if path.is_dir() else 0o600)
            except OSError:
                pass
        self._tmp.cleanup()

    def run_git(self, *args: str) -> str:
        result = subprocess.run([self.git, "-C", str(self.repo), "-c", "init.defaultBranch=main",
                                 "-c", "user.name=test", "-c", "user.email=test@example.invalid",
                                 "-c", "commit.gpgsign=false", "-c", "core.autocrlf=false", *args],
                                capture_output=True, text=True, env=self.env, check=False)
        self.assertEqual(result.returncode, 0, msg=f"git {' '.join(args)}: {result.stderr}")
        return result.stdout.strip()

    def put(self, rel: str, content: str) -> None:
        path = self.repo / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content.encode("utf-8"))

    def assertExit(self, result: subprocess.CompletedProcess[str], code: int) -> None:
        self.assertEqual(result.returncode, code,
                         msg=f"expected exit {code}\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}")


class PreCommitStagedTest(GitScratchCase):
    """Runs tools/hooks/pre-commit in a scratch repository, which checks staged content only."""

    CLEAN = CPP_HEADER + "int answer() { return 42; }\n"
    BAD = "void f(char* d, const char* s) { strcpy(d, s); }\n"  # no SPDX header, banned call

    def setUp(self) -> None:
        super().setUp()
        self.sh = shutil.which("sh")
        if not self.sh:
            self.skipTest("sh is not available")
        # The hook runs the checks from the repository it is in; copy them there. The copies are
        # left untracked, so --staged does not see them.
        (self.repo / "tools" / "ci").mkdir(parents=True)
        for script in CI.glob("*.py"):
            shutil.copy2(script, self.repo / "tools" / "ci" / script.name)
        (self.repo / "tools" / "hooks").mkdir(parents=True)
        shutil.copy2(HOOKS / "pre-commit", self.repo / "tools" / "hooks" / "pre-commit")

    def hook(self, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        run_env = dict(self.env)
        if env:
            run_env.update(env)
        return subprocess.run([self.sh, "tools/hooks/pre-commit"], cwd=str(self.repo),
                              capture_output=True, text=True, env=run_env, check=False)

    def test_clean_staged_file_passes(self) -> None:
        self.put("src/a.cpp", self.CLEAN)
        self.run_git("add", "src/a.cpp")
        result = self.hook()
        self.assertExit(result, 0)
        self.assertIn("pre-commit: all checks passed", result.stdout)
        self.assertIn("check_spdx: 1 staged files checked", result.stdout)

    def test_seeded_staged_violations_fail(self) -> None:
        self.put("src/a.cpp", self.BAD)
        self.run_git("add", "src/a.cpp")
        result = self.hook()
        self.assertExit(result, 1)
        self.assertIn("check_spdx(exit 1)", result.stderr)
        self.assertIn("check_banned_apis(exit 1)", result.stderr)

    def test_staged_version_is_checked_not_the_working_tree(self) -> None:
        # Bad content staged, then fixed only in the working tree: still fails.
        self.put("src/a.cpp", self.BAD)
        self.run_git("add", "src/a.cpp")
        self.put("src/a.cpp", self.CLEAN)
        self.assertExit(self.hook(), 1)
        # Clean content staged, then broken only in the working tree: passes.
        self.run_git("add", "src/a.cpp")
        self.put("src/a.cpp", self.BAD)
        self.assertExit(self.hook(), 0)
        # An unstaged new file is not checked either.
        self.put("src/new.cpp", self.BAD)
        self.assertExit(self.hook(), 0)

    def test_seeded_staged_name_and_workflow_fail(self) -> None:
        word = "zzhookwordzz"
        listing = Path(self._tmp.name) / "list.txt"
        listing.write_text(f"{word}\n", encoding="utf-8")
        self.put("docs/a.txt", f"mentions {word}\n")
        self.put(".github/workflows/w.yml",
                 "name: w\non: push\npermissions:\n  contents: read\njobs:\n  a:\n    runs-on: x\n"
                 "    steps:\n      - uses: actions/checkout@v5\n")
        self.run_git("add", "docs/a.txt", ".github/workflows/w.yml")
        result = self.hook({"HP_NAME_DENYLIST": str(listing)})
        self.assertExit(result, 1)
        self.assertIn("check_names(exit 1)", result.stderr)
        self.assertIn("check_action_pins(exit 1)", result.stderr)
        self.assertNotIn(word, result.stdout + result.stderr)

    def test_deleted_files_are_not_checked(self) -> None:
        self.put("src/a.cpp", self.CLEAN)
        self.run_git("add", "src/a.cpp")
        self.run_git("commit", "-q", "-m", "initial")
        self.run_git("rm", "-q", "src/a.cpp")
        self.assertExit(self.hook(), 0)


class DependencyPinTest(GitScratchCase):
    """Runs hp_verify_dependency_tree (cmake/HpDependencyPins.cmake) in CMake script mode on a
    scratch repository standing in for a dependency checkout."""

    def setUp(self) -> None:
        super().setUp()
        self.cmake = shutil.which("cmake")
        if not self.cmake:
            self.skipTest("cmake is not available")
        self.put("include/dep.hpp", "#pragma once\n")
        self.put(".gitignore", "*.log\n")
        self.run_git("add", "include/dep.hpp", ".gitignore")
        self.run_git("commit", "-q", "-m", "initial")
        self.head = self.run_git("rev-parse", "HEAD")
        self.driver = Path(self._tmp.name) / "driver.cmake"
        self.driver.write_text(
            "cmake_minimum_required(VERSION 3.28)\n"
            f'list(APPEND CMAKE_MODULE_PATH "{(REPO / "cmake").as_posix()}")\n'
            "include(HpDependencyPins)\n"
            'hp_verify_dependency_tree(dep "${EXPECTED}" "${DIR}" "local override" "${UNVERIFIABLE}")\n',
            encoding="utf-8")

    def verify(self, *, expected: str | None = None, directory: Path | None = None,
               unverifiable: str = "WARNING", allow: bool = False) -> subprocess.CompletedProcess[str]:
        args = [self.cmake, f"-DEXPECTED={expected or self.head}",
                f"-DDIR={(directory or self.repo).as_posix()}", f"-DUNVERIFIABLE={unverifiable}",
                f"-DGIT_EXECUTABLE={Path(self.git).as_posix()}"]
        if allow:
            args.append("-DHP_ALLOW_UNPINNED_DEPENDENCIES=ON")
        result = subprocess.run([*args, "-P", str(self.driver)], capture_output=True, text=True,
                                env=self.env, check=False)
        # CMake wraps message text; join the lines so that phrases can be searched for.
        return subprocess.CompletedProcess(result.args, result.returncode,
                                           " ".join(result.stdout.split()),
                                           " ".join(result.stderr.split()))

    def test_clean_tree_at_pin_passes(self) -> None:
        result = self.verify()
        self.assertExit(result, 0)
        self.assertIn("verified at pinned commit", result.stdout + result.stderr)

    def test_ignored_files_are_allowed(self) -> None:
        self.put("build.log", "output\n")
        self.assertExit(self.verify(), 0)

    def test_seeded_wrong_commit_fails(self) -> None:
        result = self.verify(expected="0" * 40)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("expected the pinned commit", result.stderr)

    def test_seeded_dirty_trees_fail(self) -> None:
        cases = {
            "modified": lambda: self.put("include/dep.hpp", "#pragma once\nint injected;\n"),
            "untracked": lambda: self.put("include/extra.hpp", "int injected;\n"),
            "staged": lambda: (self.put("include/new.hpp", "int x;\n"),
                               self.run_git("add", "include/new.hpp")),
            "deleted": lambda: (self.repo / "include" / "dep.hpp").unlink(),
        }
        for label, make_dirty in cases.items():
            with self.subTest(case=label):
                make_dirty()
                result = self.verify()
                self.assertNotEqual(result.returncode, 0, msg=result.stdout + result.stderr)
                self.assertIn("modified, staged or untracked", result.stderr)
                self.run_git("reset", "-q", "--hard")
                self.run_git("clean", "-q", "-f", "-d")
                self.assertExit(self.verify(), 0)

    def test_allow_unpinned_downgrades_to_a_warning(self) -> None:
        self.put("include/extra.hpp", "int injected;\n")
        result = self.verify(allow=True)
        self.assertExit(result, 0)
        self.assertIn("allowed by HP_ALLOW_UNPINNED_DEPENDENCIES", result.stderr)
        result = self.verify(expected="0" * 40, allow=True)
        self.assertExit(result, 0)
        self.assertIn("allowed by HP_ALLOW_UNPINNED_DEPENDENCIES", result.stderr)

    def test_unverifiable_trees(self) -> None:
        plain = Path(self._tmp.name) / "plain"
        plain.mkdir()
        subdir = self.repo / "include"
        for label, directory in (("not a checkout", plain), ("inside a checkout", subdir)):
            with self.subTest(case=label):
                warned = self.verify(directory=directory)
                self.assertExit(warned, 0)
                self.assertIn("not the root of a git checkout", warned.stderr)
                failed = self.verify(directory=directory, unverifiable="FATAL_ERROR")
                self.assertNotEqual(failed.returncode, 0)
                self.assertIn("not the root of a git checkout", failed.stderr)

    def test_missing_directory_fails(self) -> None:
        result = self.verify(directory=Path(self._tmp.name) / "missing")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("is not a directory", result.stderr)

    def test_checked_tree_cannot_run_a_monitor_hook(self) -> None:
        # A dependency tree's own git configuration may name a file-system monitor command, which
        # 'git status' would run; the check must not execute it.
        marker = Path(self._tmp.name) / "hook-ran"
        hook = Path(self._tmp.name) / "fsmonitor-hook"
        hook.write_text(f"#!/bin/sh\necho ran > '{marker.as_posix()}'\nexit 1\n", encoding="ascii",
                        newline="\n")
        hook.chmod(0o755)
        self.run_git("config", "core.fsmonitor", hook.as_posix())
        self.assertExit(self.verify(), 0)
        self.assertFalse(marker.exists(), msg="the fsmonitor hook of the checked tree was run")

if __name__ == "__main__":
    unittest.main()
