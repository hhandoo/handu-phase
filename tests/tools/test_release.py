# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Tests for the release tools in tools/release.

They run on synthetic inputs in temporary folders: a small git repository with its own
Dependencies.cmake and third-party.md, dependency trees as git repositories at a "pinned" commit,
synthetic PE files with chosen imports, and fake Qt licence data. The socket sampler test runs on
Windows only.

Run with:  python -I -m unittest discover -s tests/tools -p "test_*.py" -v
"""

from __future__ import annotations

import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import textwrap
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
RELEASE = REPO / "tools" / "release"
sys.path.insert(0, str(RELEASE))

import deploy  # noqa: E402
import dry_run  # noqa: E402
import hp_release_common as common  # noqa: E402
import sbom  # noqa: E402
import source_bundle  # noqa: E402

GIT_ID = ["-c", "user.name=hp-test", "-c", "user.email=hp-test", "-c", "commit.gpgsign=false",
          "-c", "core.autocrlf=false"]
HAVE_GIT = shutil.which("git") is not None


def git(cwd: Path, *args: str) -> str:
    env = dict(os.environ, GIT_AUTHOR_DATE="2026-01-01T00:00:00Z", GIT_COMMITTER_DATE="2026-01-01T00:00:00Z")
    return subprocess.run(["git", *GIT_ID, *args], cwd=str(cwd), capture_output=True, text=True, check=True,
                          env=env).stdout.strip()


def make_git_tree(path: Path, files: dict[str, str]) -> str:
    path.mkdir(parents=True)
    git(path, "init", "-q")
    for rel, content in files.items():
        f = path / rel
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text(content, encoding="utf-8", newline="\n")
    git(path, "add", "-A")
    git(path, "commit", "-q", "-m", "init")
    return git(path, "rev-parse", "HEAD")


def dependencies_cmake(pins: dict[str, tuple[str, str, str, str]]) -> str:
    """pins: name -> (repository, commit, tag, licence)."""
    parts = []
    for name, (repository, commit, tag, licence) in pins.items():
        var = "HP_" + name.upper()
        parts.append(f"# {name} {tag} ({licence}): test dependency.\n"
                     f"set({var}_REPOSITORY \"{repository}\")\nset({var}_COMMIT \"{commit}\")\n")
    for name in pins:
        var = "HP_" + name.upper()
        parts.append(f"FetchContent_Declare({name}\n    GIT_REPOSITORY \"${{{var}_REPOSITORY}}\"\n"
                     f"    GIT_TAG        \"${{{var}_COMMIT}}\"\n    SYSTEM)\n")
    return "\n".join(parts)


def third_party_md(pins: dict[str, tuple[str, str, str, str]], shipped: dict[str, bool]) -> str:
    rows = "\n".join(f"| `{n}` | {r} | {t} | `{c}` | {lic} | test |" for n, (r, c, t, lic) in pins.items())
    used = "\n".join(f"| `{n}` | x | y | {'compiled in' if shipped[n] else 'no'} |" for n in pins)
    return ("# Third-party\n\n| CMake name | Upstream repository | Tag | Pinned commit | SPDX licence | Used for |\n"
            "|---|---|---|---|---|---|\n" + rows + "\n\n| CMake name | Mechanism | Linked into | Shipped |\n"
            "|---|---|---|---|\n" + used + "\n")


def make_pe(imports: list[str], delayed: list[str] = ()) -> bytes:
    """A minimal PE32+ image with one section holding the import and delay-import tables."""
    section_rva, section_raw = 0x1000, 0x200
    body = bytearray()
    descriptors = 20 * (len(imports) + 1)
    delay_off = descriptors
    names_off = delay_off + 32 * (len(delayed) + 1)
    names = bytearray()
    name_rvas = []
    for dll in list(imports) + list(delayed):
        name_rvas.append(section_rva + names_off + len(names))
        names += dll.encode("ascii") + b"\0"
    for i in range(len(imports)):
        body += struct.pack("<IIIII", 0, 0, 0, name_rvas[i], 0)
    body += b"\0" * 20
    for i in range(len(delayed)):
        body += struct.pack("<IIIIIIII", 1, name_rvas[len(imports) + i], 0, 0, 0, 0, 0, 0)
    body += b"\0" * 32
    body += names
    dos = bytearray(b"MZ" + b"\0" * 0x3A + struct.pack("<I", 0x40))
    coff = struct.pack("<HHIIIHH", 0x8664, 1, 0, 0, 0, 240, 0x22)
    opt = bytearray(240)
    struct.pack_into("<H", opt, 0, 0x20B)
    struct.pack_into("<I", opt, 108, 16)
    struct.pack_into("<II", opt, 112 + 8 * 1, section_rva, descriptors)
    if delayed:
        struct.pack_into("<II", opt, 112 + 8 * 13, section_rva + delay_off, 32 * (len(delayed) + 1))
    section = bytearray(40)
    section[0:6] = b".idata"
    struct.pack_into("<IIII", section, 8, len(body), section_rva, len(body), section_raw)
    image = dos + b"PE\0\0" + coff + opt + section
    image += b"\0" * (section_raw - len(image))
    return bytes(image + body)


class Temp(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="hp-release-")
        self.tmp = Path(self._tmp.name)

    def tearDown(self) -> None:
        self._tmp.cleanup()


@unittest.skipUnless(HAVE_GIT, "git is needed")
class FakeProject(Temp):
    """A repository with two pinned dependencies (one shipped, one test-only)."""

    def setUp(self) -> None:
        super().setUp()
        self.lib = self.tmp / "deps" / "lib"
        self.tst = self.tmp / "deps" / "tst"
        self.lib_commit = make_git_tree(self.lib, {"LICENSE": "Library licence text\r\n", "lib.hpp": "x\n"})
        self.tst_commit = make_git_tree(self.tst, {"LICENSE.txt": "Test licence\n", "t.hpp": "y\n"})
        self.pins = {
            "fakelib": ("https://github.com/example/fakelib.git", self.lib_commit, "v1.0.0", "MIT"),
            "faketest": ("https://github.com/example/faketest.git", self.tst_commit, "v2.0.0", "BSL-1.0"),
        }
        self.repo = self.tmp / "repo"
        make_git_tree(self.repo, {
            "CMakeLists.txt": "project(handuPHASE\n    VERSION 1.2.3\n    LANGUAGES CXX)\n",
            "LICENSE": "GPL text\n",
            "cmake/Dependencies.cmake": dependencies_cmake(self.pins),
            "docs/third-party.md": third_party_md(self.pins, {"fakelib": True, "faketest": False}),
            "tool.sh": "#!/bin/sh\n",
        })
        git(self.repo, "update-index", "--chmod=+x", "tool.sh")
        git(self.repo, "commit", "-q", "-m", "exec")
        self.dirs = {"fakelib": self.lib, "faketest": self.tst}


class DependencyListTest(FakeProject):
    def test_pins_are_read_and_checked_against_the_documentation(self) -> None:
        deps = common.load_dependencies(self.repo)
        self.assertEqual([d.name for d in deps], ["fakelib", "faketest"])
        self.assertEqual(deps[0].commit, self.lib_commit)
        self.assertTrue(deps[0].shipped)
        self.assertFalse(deps[1].shipped)
        self.assertEqual(deps[0].purl, f"pkg:github/example/fakelib@{self.lib_commit}")

    def test_a_mismatch_between_cmake_and_the_documentation_fails(self) -> None:
        doc = self.repo / "docs" / "third-party.md"
        doc.write_text(doc.read_text(encoding="utf-8").replace("| MIT |", "| Apache-2.0 |"), encoding="utf-8")
        with self.assertRaisesRegex(common.ReleaseError, "fakelib: licence differs"):
            common.load_dependencies(self.repo)

    def test_an_undocumented_dependency_fails(self) -> None:
        cmake = self.repo / "cmake" / "Dependencies.cmake"
        pins = dict(self.pins)
        pins["extra"] = ("https://github.com/example/extra.git", "a" * 40, "v0", "MIT")
        cmake.write_text(dependencies_cmake(pins), encoding="utf-8")
        with self.assertRaisesRegex(common.ReleaseError, "extra: declared in Dependencies.cmake"):
            common.load_dependencies(self.repo)

    def test_the_real_dependency_list_is_consistent(self) -> None:
        names = [d.name for d in common.load_dependencies(REPO)]
        self.assertIn("nlohmann_json", names)


class SbomTest(FakeProject):
    def generate(self, out: Path, **kwargs) -> tuple[Path, Path]:
        return sbom.generate(None, out, None, [], self.dirs, repo=self.repo, **kwargs)

    def test_sbom_lists_shipped_dependencies_and_notices_carry_their_licence(self) -> None:
        bom_path, notices_path = self.generate(self.tmp / "out")
        bom = json.loads(bom_path.read_text(encoding="utf-8"))
        self.assertEqual(bom["bomFormat"], "CycloneDX")
        self.assertEqual(bom["specVersion"], "1.5")
        self.assertTrue(bom["serialNumber"].startswith("urn:uuid:"))
        self.assertEqual(bom["metadata"]["component"]["version"], "1.2.3")
        refs = [c["bom-ref"] for c in bom["components"]]
        self.assertEqual(refs, [f"pkg:github/example/fakelib@{self.lib_commit}"])
        self.assertEqual(bom["metadata"]["timestamp"], "2026-01-01T00:00:00Z")
        notices = notices_path.read_text(encoding="utf-8")
        self.assertIn("Library licence text\n", notices)
        self.assertNotIn("\r", notices)
        self.assertNotIn("Test licence", notices)  # not shipped
        self.assertEqual(sbom.check(bom_path, self.repo), [])

    def test_output_is_deterministic(self) -> None:
        a = self.generate(self.tmp / "a", runtime_files=["vcruntime140.dll"], toolset_version="1.0")
        b = self.generate(self.tmp / "b", runtime_files=["vcruntime140.dll"], toolset_version="1.0")
        for x, y in zip(a, b):
            self.assertEqual(x.read_bytes(), y.read_bytes())

    def test_check_finds_a_changed_pin_and_extra_components(self) -> None:
        bom_path, _ = self.generate(self.tmp / "out")
        bom = json.loads(bom_path.read_text(encoding="utf-8"))
        bom["components"][0]["properties"][0]["value"] = "b" * 40
        bom["components"].append({"bom-ref": "pkg:github/x/y@1"})
        bom_path.write_text(json.dumps(bom), encoding="utf-8")
        problems = sbom.check(bom_path, self.repo)
        self.assertTrue(any("pinned commit differs" in p for p in problems), problems)
        self.assertTrue(any("unexpected component" in p for p in problems), problems)

    def test_a_tree_that_is_not_at_the_pin_is_refused(self) -> None:
        (self.lib / "lib.hpp").write_text("changed\n", encoding="utf-8")
        git(self.lib, "commit", "-q", "-am", "moved")
        with self.assertRaisesRegex(common.ReleaseError, "expected the pin"):
            self.generate(self.tmp / "out")


class QtPolicyTest(Temp):
    def fake_qt(self) -> Path:
        qt = self.tmp / "qt" / "msvc"
        (qt / "sbom").mkdir(parents=True)
        lic = lambda *ids: [{"license": {"id": i}} for i in ids]  # noqa: E731
        prop = lambda kind: [{"name": "qt:sbom:entity_type", "value": kind}]  # noqa: E731
        base = {"components": [
            {"bom-ref": "core", "name": "Core", "version": "6.0.0", "properties": prop("QT_MODULE"),
             "licenses": lic("GPL-2.0-only", "GPL-3.0-only", "LGPL-3.0-only", "LicenseRef-Qt-Commercial")},
            {"bom-ref": "zlib", "name": "Core_Attribution_zlib", "version": "1.3", "properties":
             prop("QT_THIRD_PARTY_SOURCES"), "licenses": [{"expression": "Zlib"}], "copyright": "(c) zlib"},
            {"bom-ref": "nolic", "name": "Mystery", "properties": prop("QT_MODULE")},
        ], "dependencies": [{"ref": "core", "dependsOn": ["zlib"]}]}
        charts = {"components": [
            {"bom-ref": "charts", "name": "Charts", "version": "6.0.0", "properties": prop("QT_MODULE"),
             "licenses": lic("GPL-3.0-only", "LicenseRef-Qt-Commercial")},
            {"bom-ref": "core", "name": "Core", "properties": prop("QT_MODULE")},  # repeated, no data
        ], "dependencies": [{"ref": "core"}]}
        (qt / "sbom" / "qtbase-6.0.0.cdx.json").write_text(json.dumps(base), encoding="utf-8")
        (qt / "sbom" / "qtcharts-6.0.0.cdx.json").write_text(json.dumps(charts), encoding="utf-8")
        licences = self.tmp / "qt" / "Src" / "qtbase" / "LICENSES"
        licences.mkdir(parents=True)
        for lid in ("LGPL-3.0-only", "GPL-3.0-only", "Zlib"):
            (licences / f"{lid}.txt").write_text(f"text of {lid}\n", encoding="utf-8")
        return qt

    def test_decisions(self) -> None:
        self.assertEqual(sbom.qt_decision(["GPL-3.0-only", "LGPL-3.0-only"]), "accepted")
        self.assertEqual(sbom.qt_decision(["BSD-3-Clause", "LicenseRef-Qt-Commercial"]), "accepted")
        self.assertEqual(sbom.qt_decision(["GPL-3.0-only", "LicenseRef-Qt-Commercial"]), "refused")
        self.assertEqual(sbom.qt_decision([]), "review")
        self.assertEqual(sbom.qt_decision(["LicenseRef-Unknown"]), "review")

    def test_installation_data_keeps_the_entry_with_licences(self) -> None:
        qt = sbom.QtInstallation(self.fake_qt())
        core = qt.components[qt.find("Core")]
        self.assertEqual(sbom.qt_decision(sbom._licence_options(core)), "accepted")
        self.assertEqual(qt.bundled(qt.find("Core")), ["zlib"])
        self.assertEqual(sbom.qt_decision(sbom._licence_options(qt.components[qt.find("Charts")])), "refused")
        self.assertEqual(sbom.qt_decision(sbom._licence_options(qt.components[qt.find("Mystery")])), "review")
        with self.assertRaises(common.ReleaseError):
            qt.find("Nope")
        self.assertIsNotNone(qt.licence_text("core", "Zlib"))


class PeImportsTest(Temp):
    def test_imports_and_delay_imports_are_listed(self) -> None:
        exe = self.tmp / "a.exe"
        exe.write_bytes(make_pe(["KERNEL32.dll", "Qt6Core.dll"], ["winhttp.dll"]))
        self.assertEqual(common.pe_imports(exe), (["KERNEL32.dll", "Qt6Core.dll"], ["winhttp.dll"]))

    def test_non_pe_files_are_refused(self) -> None:
        f = self.tmp / "x.dll"
        f.write_bytes(b"not a binary")
        with self.assertRaises(common.ReleaseError):
            common.pe_imports(f)


class DeployVerifyTest(Temp):
    def setUp(self) -> None:
        super().setUp()
        self.allow = deploy.load_allowlist()
        self.pkg = self.tmp / "pkg"
        self.pkg.mkdir()
        for doc in self.allow["documents"]:
            (self.pkg / doc).write_text("x\n", encoding="utf-8")
        self.system = self.tmp / "system32"
        self.system.mkdir()
        (self.system / "KERNEL32.dll").write_bytes(b"")
        self._saved = deploy.system_dir
        deploy.system_dir = lambda: self.system

    def tearDown(self) -> None:
        deploy.system_dir = self._saved
        super().tearDown()

    def put(self, rel: str, imports: list[str], delayed: list[str] = ()) -> None:
        path = self.pkg / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(make_pe(imports, delayed))

    def problems(self) -> list[str]:
        return deploy.verify(self.pkg, self.allow, check_sbom=False)[0]

    def test_a_clean_command_line_package_passes(self) -> None:
        self.put("hp-render.exe", ["KERNEL32.dll", "VCRUNTIME140.dll", "api-ms-win-crt-runtime-l1-1-0.dll"])
        self.put("hp-scanner.exe", ["KERNEL32.dll", "MSVCP140.dll"])
        self.put("vcruntime140.dll", ["KERNEL32.dll"])
        self.put("msvcp140.dll", ["KERNEL32.dll", "VCRUNTIME140.dll"])
        self.assertEqual(self.problems(), [])

    def test_unexpected_forbidden_and_missing_files_fail(self) -> None:
        self.put("hp-render.exe", ["KERNEL32.dll"])
        self.put("Qt6Charts.dll", ["KERNEL32.dll"])
        self.put("opengl32sw.dll", ["KERNEL32.dll"])
        self.put("translations/qt_de.qm", [])
        (self.pkg / "notes.txt").write_text("?", encoding="utf-8")
        (self.pkg / "LICENSE.txt").unlink()
        problems = "\n".join(self.problems())
        for expected in ("Qt6Charts.dll: forbidden", "opengl32sw.dll: forbidden", "translations/qt_de.qm: forbidden",
                         "notes.txt: not on the allow-list", "LICENSE.txt: required document missing",
                         "hp-scanner.exe: required program missing"):
            self.assertIn(expected, problems)

    def test_import_closure_debug_runtime_and_network_imports(self) -> None:
        self.put("hp-render.exe", ["KERNEL32.dll", "missing.dll", "ucrtbased.dll"], ["WS2_32.dll"])
        self.put("hp-scanner.exe", ["KERNEL32.dll", "VCRUNTIME140.dll"])  # run-time not in the package
        problems = "\n".join(self.problems())
        self.assertIn("hp-render.exe: imports missing.dll", problems)
        self.assertIn("debug run-time ucrtbased.dll", problems)
        self.assertIn("hp-render.exe: imports the network library WS2_32.dll", problems)
        self.assertIn("hp-scanner.exe: imports VCRUNTIME140.dll", problems)

    def test_only_the_ui_may_import_winhttp(self) -> None:
        (self.system / "winhttp.dll").write_bytes(b"")
        self.put("hp-render.exe", ["KERNEL32.dll"])
        self.put("hp-scanner.exe", ["KERNEL32.dll", "winhttp.dll"])
        self.put("handuPHASE.exe", ["KERNEL32.dll", "WINHTTP.dll", "Qt6Core.dll"])
        self.put("Qt6Core.dll", ["KERNEL32.dll"])
        self.put("platforms/qwindows.dll", ["KERNEL32.dll", "Qt6Core.dll"])
        problems = self.problems()
        self.assertEqual(problems, ["hp-scanner.exe: imports the network library winhttp.dll"])


@unittest.skipUnless(HAVE_GIT, "git is needed")
class SourceBundleTest(FakeProject):
    def bundle(self, name: str) -> Path:
        out = self.tmp / name / "src.tar.gz"
        source_bundle.build(out, "HEAD", None, self.dirs, repo=self.repo)
        return out

    def test_bundle_is_byte_identical_and_complete(self) -> None:
        a = self.bundle("a")
        (self.repo / "untracked.txt").write_text("working tree only\n", encoding="utf-8")
        (self.repo / "LICENSE").write_text("modified, not committed\n", encoding="utf-8")
        b = self.bundle("b")
        self.assertEqual(a.read_bytes(), b.read_bytes())
        self.assertEqual(source_bundle.verify(a), [])
        with a.open("rb") as raw:
            header = raw.read(10)
        self.assertEqual(header[4:8], b"\0\0\0\0")  # gzip time stamp 0
        with tarfile.open(a, "r:gz") as tar:
            members = tar.getmembers()
            names = [m.name for m in members]
            self.assertEqual(names, sorted(names))
            prefix = names[0].split("/")[0]
            self.assertTrue(prefix.startswith("handuPHASE-1.2.3-"))
            self.assertIn(f"{prefix}/handuPHASE/LICENSE", names)
            self.assertNotIn(f"{prefix}/handuPHASE/untracked.txt", names)
            self.assertIn(f"{prefix}/third_party/fakelib-{self.lib_commit}/LICENSE", names)
            self.assertIn(f"{prefix}/third_party/faketest-{self.tst_commit}/t.hpp", names)
            self.assertEqual({m.mtime for m in members}, {1767225600})
            self.assertEqual({(m.uid, m.gid, m.uname, m.gname) for m in members}, {(0, 0, "", "")})
            modes = {m.name.rsplit("/", 1)[-1]: m.mode for m in members}
            self.assertEqual(modes["tool.sh"], 0o755)
            self.assertEqual(modes["LICENSE"], 0o644)
            licence = tar.extractfile(f"{prefix}/handuPHASE/LICENSE")
            self.assertEqual(licence.read(), b"GPL text\n")
            info = json.loads(tar.extractfile(f"{prefix}/BUNDLE.json").read())
            self.assertEqual([d["commit"] for d in info["dependencies"]], [self.lib_commit, self.tst_commit])

    def test_verify_detects_a_changed_file(self) -> None:
        a = self.bundle("a")
        tampered = self.tmp / "t.tar.gz"
        with tarfile.open(a, "r:gz") as src, tarfile.open(tampered, "w:gz") as dst:
            for m in src.getmembers():
                data = src.extractfile(m).read()
                if m.name.endswith("/lib.hpp"):
                    data = b"evil\n"
                    m.size = len(data)
                dst.addfile(m, io.BytesIO(data))
        self.assertTrue(any("hash differs" in p for p in source_bundle.verify(tampered)))


class DryRunTrimTest(Temp):
    def test_trim_keeps_the_report_and_the_logs(self) -> None:
        out = self.tmp / "out"
        (out / "logs").mkdir(parents=True)
        (out / "logs" / "deploy.log").write_text("log\n", encoding="utf-8")
        for name in (dry_run.MARKER, "dry-run-report.txt", "dry-run-report.json"):
            (out / name).write_text("x\n", encoding="utf-8")
        (out / "package" / "platforms").mkdir(parents=True)
        (out / "package" / "hp-render.exe").write_bytes(b"MZ")
        (out / "source").mkdir()
        (out / "stray.txt").write_text("x\n", encoding="utf-8")
        dry_run._trim(out)
        self.assertEqual(sorted(p.relative_to(out).as_posix() for p in out.rglob("*")),
                         sorted([dry_run.MARKER, "dry-run-report.json", "dry-run-report.txt", "logs",
                                 "logs/deploy.log"]))


@unittest.skipUnless(sys.platform == "win32", "the socket sampler uses the Windows socket tables")
class NetcheckTest(unittest.TestCase):
    def run_netcheck(self, *args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run([sys.executable, "-I", str(RELEASE / "netcheck.py"), *args], capture_output=True,
                              text=True, check=False)

    def test_a_process_without_sockets_passes(self) -> None:
        r = self.run_netcheck("--seconds", "5", "--expect-exit", "0", "--", sys.executable, "-I", "-c",
                              "import time; time.sleep(0.5)")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("0 socket(s)", r.stdout)

    def test_sockets_of_the_process_and_its_children_are_found(self) -> None:
        child = ("import socket,time;s=socket.socket(socket.AF_INET6,socket.SOCK_STREAM);"
                 "s.bind(('::1',0));s.listen();u=socket.socket(socket.AF_INET,socket.SOCK_DGRAM);"
                 "u.bind(('127.0.0.1',0));time.sleep(1.5)")
        parent = textwrap.dedent(f"""
            import subprocess, sys
            sys.exit(subprocess.call([sys.executable, '-I', '-c', {child!r}]))
        """)
        r = self.run_netcheck("--seconds", "8", "--", sys.executable, "-I", "-c", parent)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("tcp6 LISTEN", r.stdout)
        self.assertIn("udp local=127.0.0.1:", r.stdout)
        self.assertRegex(r.stdout, r"\b[2-9] process\(es\)")
        r = self.run_netcheck("--seconds", "8", "--expect-sockets", "--", sys.executable, "-I", "-c", parent)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_too_few_processes_fail_the_run(self) -> None:
        quiet_child = "import time; time.sleep(1.0)"
        parent = textwrap.dedent(f"""
            import subprocess, sys
            sys.exit(subprocess.call([sys.executable, '-I', '-c', {quiet_child!r}]))
        """)
        r = self.run_netcheck("--seconds", "8", "--min-processes", "2", "--", sys.executable, "-I", "-c", parent)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        r = self.run_netcheck("--seconds", "8", "--min-processes", "2", "--", sys.executable, "-I", "-c",
                              "import time; time.sleep(0.5)")
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("expected at least 2 process(es)", r.stdout)

    def test_a_program_that_outlives_the_limit_is_stopped(self) -> None:
        r = self.run_netcheck("--seconds", "1", "--expect-exit", "0", "--", sys.executable, "-I", "-c",
                              "import time; time.sleep(30)")
        self.assertEqual(r.returncode, 1)
        self.assertIn("stopped after the time limit", r.stdout)


if __name__ == "__main__":
    unittest.main()
