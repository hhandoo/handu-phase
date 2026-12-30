# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Tests for tools/ci/fetch_qt.py, the pinned Qt installer of the CI job windows-ui.

They use small synthetic files in temporary folders, a fake opener and a stand-in for 7z;
nothing is downloaded and 7z is not run.

Run with:  python -I -m unittest discover -s tests/tools -p "test_*.py" -v
"""

from __future__ import annotations

import copy
import email.message
import hashlib
import http.client
import io
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
import urllib.parse
import urllib.request
import urllib.response
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
CI = REPO / "tools" / "ci"
sys.path.insert(0, str(CI))

import fetch_qt  # noqa: E402

MANIFEST = CI / "qt-6.12.1-msvc2022_64.json"
HAVE_FILTERS = hasattr(tarfile, "data_filter")


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class FakeResponse(io.BytesIO):
    def __init__(self, data: bytes, url: str, length: int | None = None) -> None:
        super().__init__(data)
        self._url = url
        self.headers = email.message.Message()
        if length is not None:
            self.headers["Content-Length"] = str(length)

    def geturl(self) -> str:
        return self._url


class FakeOpener:
    def __init__(self, data: bytes, final_url: str | None = None) -> None:
        self.data = data
        self.final_url = final_url
        self.calls = 0

    def open(self, url: str, timeout: float | None = None) -> FakeResponse:
        self.calls += 1
        return FakeResponse(self.data, self.final_url or url, len(self.data))


class ScriptedOpener:
    """Plays one scripted result per call: an exception to raise or a FakeResponse to return."""

    def __init__(self, results: list[object]) -> None:
        self.results = list(results)
        self.calls = 0

    def open(self, url: str, timeout: float | None = None) -> FakeResponse:
        self.calls += 1
        result = self.results.pop(0)
        if isinstance(result, BaseException):
            raise result
        return result


class TempCase(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="hp-fetch-qt-")
        self.root = Path(self._tmp.name)

    def tearDown(self) -> None:
        self._tmp.cleanup()


class ManifestTests(unittest.TestCase):
    def setUp(self) -> None:
        self.good = json.loads(MANIFEST.read_text(encoding="utf-8"))

    def assertInvalid(self, data: object) -> None:
        with self.assertRaises(fetch_qt.ManifestError):
            fetch_qt.validate_manifest(data)

    def test_repository_manifest_is_valid(self) -> None:
        fetch_qt.validate_manifest(self.good)
        result = subprocess.run([sys.executable, "-I", str(CI / "fetch_qt.py"), "--manifest",
                                 str(MANIFEST), "--validate-only"],
                                capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_plain_http_url_rejected(self) -> None:
        bad = copy.deepcopy(self.good)
        bad["sources"][0]["url"] = bad["sources"][0]["url"].replace("https://", "http://")
        self.assertInvalid(bad)

    def test_other_host_rejected(self) -> None:
        bad = copy.deepcopy(self.good)
        bad["binaries"][0]["url"] = "https://example.invalid/qtbase.7z"
        self.assertInvalid(bad)

    def test_query_rejected(self) -> None:
        bad = copy.deepcopy(self.good)
        bad["binaries"][0]["url"] += "?x=1"
        self.assertInvalid(bad)

    def test_bad_digest_rejected(self) -> None:
        for digest in ("", "0" * 63, "G" * 64, "A" * 64, 5):
            bad = copy.deepcopy(self.good)
            bad["binaries"][0]["sha256"] = digest
            self.assertInvalid(bad)

    def test_unknown_or_missing_key_rejected(self) -> None:
        bad = copy.deepcopy(self.good)
        bad["binaries"][0]["extra"] = "x"
        self.assertInvalid(bad)
        bad = copy.deepcopy(self.good)
        del bad["sources"][0]["top"]
        self.assertInvalid(bad)
        bad = copy.deepcopy(self.good)
        bad["unexpected"] = 1
        self.assertInvalid(bad)

    def test_unsafe_marker_and_top_rejected(self) -> None:
        for marker in ("../bin/Qt6Core.dll", "/bin/Qt6Core.dll", "bin\\Qt6Core.dll", "C:/x", ""):
            bad = copy.deepcopy(self.good)
            bad["binaries"][1]["marker"] = marker
            self.assertInvalid(bad)
        for top in ("..", "a/b", ""):
            bad = copy.deepcopy(self.good)
            bad["sources"][0]["top"] = top
            self.assertInvalid(bad)

    def test_qtbase_marker_required(self) -> None:
        bad = copy.deepcopy(self.good)
        bad["binaries"] = [bad["binaries"][1]]
        self.assertInvalid(bad)

    def test_duplicates_and_wrong_types_rejected(self) -> None:
        bad = copy.deepcopy(self.good)
        bad["binaries"].append(copy.deepcopy(bad["binaries"][0]))
        self.assertInvalid(bad)
        bad = copy.deepcopy(self.good)
        bad["sources"][0]["url"] = bad["sources"][0]["url"].replace(".tar.xz", ".zip")
        self.assertInvalid(bad)
        self.assertInvalid([])
        bad = copy.deepcopy(self.good)
        bad["qt_version"] = "6.12"
        self.assertInvalid(bad)

    def test_invalid_manifest_exits_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "m.json"
            path.write_text("{}", encoding="utf-8")
            result = subprocess.run([sys.executable, "-I", str(CI / "fetch_qt.py"), "--manifest",
                                     str(path), "--validate-only"],
                                    capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 2, result.stdout + result.stderr)


class DownloadTests(TempCase):
    URL = "https://download.qt.io/x/file.7z"

    def test_matching_digest_accepted(self) -> None:
        data = b"synthetic archive"
        dest = self.root / "file.7z"
        fetch_qt.download(self.URL, dest, sha(data), FakeOpener(data))
        self.assertEqual(dest.read_bytes(), data)
        self.assertFalse((self.root / "file.7z.part").exists())

    def test_hash_mismatch_rejected_and_deleted(self) -> None:
        dest = self.root / "file.7z"
        with self.assertRaises(fetch_qt.FetchError) as ctx:
            fetch_qt.download(self.URL, dest, sha(b"expected"), FakeOpener(b"tampered"))
        self.assertIn("SHA-256 mismatch", str(ctx.exception))
        self.assertFalse(dest.exists())
        self.assertFalse((self.root / "file.7z.part").exists())

    def test_cached_copy_reused_or_replaced(self) -> None:
        data = b"good"
        dest = self.root / "file.7z"
        dest.write_bytes(data)
        opener = FakeOpener(b"unused")
        fetch_qt.download(self.URL, dest, sha(data), opener)
        self.assertEqual(opener.calls, 0)
        dest.write_bytes(b"stale")
        opener = FakeOpener(data)
        fetch_qt.download(self.URL, dest, sha(data), opener)
        self.assertEqual(opener.calls, 1)
        self.assertEqual(dest.read_bytes(), data)

    def test_verify_digest_deletes_on_mismatch(self) -> None:
        path = self.root / "a.bin"
        path.write_bytes(b"abc")
        fetch_qt.verify_digest(path, sha(b"abc"))
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.verify_digest(path, sha(b"abd"))
        self.assertFalse(path.exists())

    def test_non_https_url_refused(self) -> None:
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.download("http://download.qt.io/x/file.7z", self.root / "f", sha(b""),
                              FakeOpener(b""))

    def test_non_https_final_url_refused(self) -> None:
        with mock.patch.object(fetch_qt.time, "sleep"), self.assertRaises(fetch_qt.FetchError):
            fetch_qt.download(self.URL, self.root / "f", sha(b"x"),
                              FakeOpener(b"x", final_url="http://mirror.invalid/f"))
        self.assertFalse((self.root / "f").exists())

    def test_transient_failures_retried(self) -> None:
        data = b"complete archive"
        refused = fetch_qt.TransientFetchError("refused redirect to non-https URL")
        for first in (refused, http.client.IncompleteRead(b"partial"), OSError("reset"),
                      FakeResponse(data[:5], self.URL, len(data))):
            dest = self.root / "file.7z"
            dest.unlink(missing_ok=True)
            opener = ScriptedOpener([first, FakeResponse(data, self.URL, len(data))])
            with mock.patch.object(fetch_qt.time, "sleep"):
                fetch_qt.download(self.URL, dest, sha(data), opener)
            self.assertEqual(opener.calls, 2, repr(first))
            self.assertEqual(dest.read_bytes(), data)

    def test_short_body_reported_after_retries(self) -> None:
        data = b"complete archive"
        opener = ScriptedOpener([FakeResponse(data[:5], self.URL, len(data))
                                 for _ in range(fetch_qt.RETRIES)])
        with mock.patch.object(fetch_qt.time, "sleep"), self.assertRaises(fetch_qt.FetchError) as ctx:
            fetch_qt.download(self.URL, self.root / "file.7z", sha(data), opener)
        self.assertIn(f"received 5 of {len(data)} bytes", str(ctx.exception))
        self.assertNotIn("SHA-256", str(ctx.exception))
        self.assertFalse((self.root / "file.7z.part").exists())

    def test_size_limit_not_retried(self) -> None:
        opener = ScriptedOpener([FakeResponse(b"abcd", self.URL)])
        with mock.patch.object(fetch_qt, "MAX_DOWNLOAD_BYTES", 3), self.assertRaises(fetch_qt.FetchError):
            fetch_qt.download(self.URL, self.root / "file.7z", sha(b"abcd"), opener)
        self.assertEqual(opener.calls, 1)


class RedirectTests(unittest.TestCase):
    def redirect(self, start: str, target: str) -> urllib.request.Request | None:
        handler = fetch_qt.HttpsOnlyRedirectHandler()
        return handler.redirect_request(urllib.request.Request(start), None, 302, "Found", {}, target)

    def test_https_redirect_followed(self) -> None:
        req = self.redirect("https://download.qt.io/a/f.7z", "https://mirror.invalid/qt/f.7z")
        self.assertIsNotNone(req)
        self.assertEqual(req.full_url, "https://mirror.invalid/qt/f.7z")

    def test_relative_redirect_stays_https(self) -> None:
        req = self.redirect("https://download.qt.io/a/f.7z", "/b/f.7z")
        self.assertEqual(req.full_url, "https://download.qt.io/b/f.7z")

    def test_protocol_relative_redirect_from_https_followed(self) -> None:
        req = self.redirect("https://download.qt.io/a/f.7z", "//mirror.invalid/f.7z")
        self.assertEqual(req.full_url, "https://mirror.invalid/f.7z")

    def test_http_and_other_schemes_refused(self) -> None:
        for target in ("http://mirror.invalid/f.7z", "ftp://mirror.invalid/f.7z",
                       "file:///etc/passwd"):
            with self.assertRaises(fetch_qt.TransientFetchError, msg=target):
                self.redirect("https://download.qt.io/a/f.7z", target)
        # A protocol-relative target keeps the scheme of the URL it came from.
        with self.assertRaises(fetch_qt.FetchError):
            self.redirect("http://download.qt.io/a/f.7z", "//mirror.invalid/f.7z")

    def test_redirects_inside_the_real_opener(self) -> None:
        class FakeHttps(urllib.request.BaseHandler):
            """Answers https requests: a 302 from download.qt.io, the body from anywhere else."""

            def __init__(self, location: str) -> None:
                self.location = location
                self.seen: list[str] = []

            def https_open(self, req: urllib.request.Request) -> urllib.response.addinfourl:
                self.seen.append(req.full_url)
                headers = email.message.Message()
                if urllib.parse.urlsplit(req.full_url).hostname == "download.qt.io":
                    headers["Location"] = self.location
                    response = urllib.response.addinfourl(io.BytesIO(b""), headers, req.full_url, 302)
                    response.msg = "Found"
                    return response
                headers["Content-Length"] = "4"
                response = urllib.response.addinfourl(io.BytesIO(b"body"), headers, req.full_url, 200)
                response.msg = "OK"
                return response

        for location, ok in (("https://mirror.invalid/f.7z", True), ("//mirror.invalid/f.7z", True),
                             ("http://mirror.invalid/f.7z", False)):
            opener = fetch_qt.build_opener()
            fake = FakeHttps(location)
            for handler in [h for h in opener.handlers if isinstance(h, urllib.request.HTTPSHandler)]:
                opener.handlers.remove(handler)
                opener.handle_open["https"].remove(handler)
            opener.add_handler(fake)
            if ok:
                with opener.open("https://download.qt.io/a/f.7z") as response:
                    self.assertEqual(response.read(), b"body")
                    self.assertEqual(response.geturl(), "https://mirror.invalid/f.7z")
                self.assertEqual(fake.seen, ["https://download.qt.io/a/f.7z", "https://mirror.invalid/f.7z"])
            else:
                with self.assertRaises(fetch_qt.TransientFetchError):
                    opener.open("https://download.qt.io/a/f.7z")
                self.assertEqual(fake.seen, ["https://download.qt.io/a/f.7z"])

    def test_opener_has_no_plain_http_handler(self) -> None:
        opener = fetch_qt.build_opener()
        kinds = {type(h) for h in opener.handlers}
        self.assertNotIn(urllib.request.HTTPHandler, kinds)
        self.assertNotIn(urllib.request.FileHandler, kinds)
        self.assertIn(fetch_qt.HttpsOnlyRedirectHandler, kinds)


def make_tarball(path: Path, members: list[tuple[str, bytes | None, bytes]]) -> None:
    """members: (name, data or None, type)."""
    with tarfile.open(path, "w:xz") as tar:
        for name, data, kind in members:
            info = tarfile.TarInfo(name)
            info.type = kind
            if kind == tarfile.SYMTYPE:
                info.linkname = "../../outside.txt"
                tar.addfile(info)
            elif kind == tarfile.DIRTYPE:
                info.mode = 0o755
                tar.addfile(info)
            else:
                info.size = len(data or b"")
                tar.addfile(info, io.BytesIO(data or b""))


@unittest.skipUnless(HAVE_FILTERS, "tarfile extraction filters not available")
class TarTests(TempCase):
    TOP = "qtbase-everywhere-src-6.12.1"

    def test_only_licence_files_extracted(self) -> None:
        tarball = self.root / "src.tar.xz"
        make_tarball(tarball, [
            (f"{self.TOP}", None, tarfile.DIRTYPE),
            (f"{self.TOP}/LICENSES", None, tarfile.DIRTYPE),
            (f"{self.TOP}/LICENSES/LGPL-3.0-only.txt", b"lgpl", tarfile.REGTYPE),
            (f"{self.TOP}/LICENSES/BSD-3-Clause.txt", b"bsd", tarfile.REGTYPE),
            (f"{self.TOP}/LICENSES/sub/nested.txt", b"nested", tarfile.REGTYPE),
            (f"{self.TOP}/src/corelib/LICENSES/Other.txt", b"other", tarfile.REGTYPE),
            (f"{self.TOP}/src/main.cpp", b"int main() {}", tarfile.REGTYPE),
        ])
        dest = self.root / "out" / "Src" / "qtbase"
        written = fetch_qt.extract_licences(tarball, self.TOP, dest)
        self.assertEqual(sorted(written), ["LICENSES/BSD-3-Clause.txt", "LICENSES/LGPL-3.0-only.txt"])
        files = sorted(p.relative_to(dest).as_posix() for p in dest.rglob("*") if p.is_file())
        self.assertEqual(files, ["LICENSES/BSD-3-Clause.txt", "LICENSES/LGPL-3.0-only.txt"])
        self.assertEqual((dest / "LICENSES" / "LGPL-3.0-only.txt").read_bytes(), b"lgpl")

    def assertRejected(self, members: list[tuple[str, bytes | None, bytes]]) -> None:
        tarball = self.root / "bad.tar.xz"
        make_tarball(tarball, members)
        dest = self.root / "out" / "Src" / "qtbase"
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.extract_licences(tarball, self.TOP, dest)
        self.assertFalse((self.root / "out" / "evil.txt").exists())
        self.assertFalse((self.root / "evil.txt").exists())

    def test_traversal_rejected(self) -> None:
        self.assertRejected([(f"{self.TOP}/LICENSES/a.txt", b"a", tarfile.REGTYPE),
                             (f"{self.TOP}/../evil.txt", b"x", tarfile.REGTYPE)])
        self.assertRejected([(f"{self.TOP}/LICENSES/../../evil.txt", b"x", tarfile.REGTYPE)])

    def test_absolute_path_rejected(self) -> None:
        self.assertRejected([("/evil.txt", b"x", tarfile.REGTYPE)])
        self.assertRejected([("C:/evil.txt", b"x", tarfile.REGTYPE)])

    def test_member_outside_top_rejected(self) -> None:
        self.assertRejected([("other-top/LICENSES/a.txt", b"a", tarfile.REGTYPE)])

    def test_link_in_licences_rejected(self) -> None:
        self.assertRejected([(f"{self.TOP}/LICENSES/link.txt", None, tarfile.SYMTYPE)])

    def test_no_licences_rejected(self) -> None:
        self.assertRejected([(f"{self.TOP}/README", b"r", tarfile.REGTYPE)])

    def test_licence_target(self) -> None:
        self.assertEqual(fetch_qt.licence_target(f"{self.TOP}/LICENSES/X.txt", self.TOP),
                         "LICENSES/X.txt")
        self.assertEqual(fetch_qt.licence_target(f"./{self.TOP}/LICENSES/X.txt", self.TOP),
                         "LICENSES/X.txt")
        self.assertIsNone(fetch_qt.licence_target(f"{self.TOP}/LICENSES", self.TOP))
        self.assertIsNone(fetch_qt.licence_target(f"{self.TOP}/x/LICENSES/X.txt", self.TOP))


LISTING = """7-Zip (x64)

Scanning the drives for archives:
1 file, 123 bytes

Listing archive: qtbase.7z

--
Path = qtbase.7z
Type = 7z

----------
Path = 6.12.1\\msvc2022_64\\bin
Folder = +

Path = 6.12.1\\msvc2022_64\\bin\\Qt6Core.dll
Size = 10

Path = 6.12.1\\msvc2022_64\\sbom\\qtbase-6.12.1.cdx.json
Size = 2
"""


class SevenZipTests(TempCase):
    def test_listing_parsed_and_root_found(self) -> None:
        paths = fetch_qt.parse_7z_listing(LISTING)
        self.assertEqual(paths[1], "6.12.1/msvc2022_64/bin/Qt6Core.dll")
        self.assertNotIn("qtbase.7z", paths)
        self.assertEqual(fetch_qt.archive_root(paths, "bin/Qt6Core.dll"), "6.12.1/msvc2022_64")

    def test_root_at_archive_top(self) -> None:
        self.assertEqual(fetch_qt.archive_root(["bin", "bin/Qt6Core.dll"], "bin/Qt6Core.dll"), "")

    def test_missing_marker_fails(self) -> None:
        with self.assertRaises(fetch_qt.FetchError) as ctx:
            fetch_qt.archive_root(["lib/Qt6Core.lib"], "bin/Qt6Core.dll")
        self.assertIn("bin/Qt6Core.dll not found", str(ctx.exception))

    def test_ambiguous_marker_fails(self) -> None:
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.archive_root(["a/bin/Qt6Core.dll", "b/bin/Qt6Core.dll"], "bin/Qt6Core.dll")

    def test_unsafe_paths_rejected(self) -> None:
        for path in ("../x", "a/../../x", "/abs", "C:\\abs", "a\\..\\..\\x"):
            with self.assertRaises(fetch_qt.FetchError, msg=path):
                fetch_qt.archive_root([path, "bin/Qt6Core.dll"], "bin/Qt6Core.dll")

    def test_bad_listing_fails(self) -> None:
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.parse_7z_listing("no separator here")

    def test_merge_tree(self) -> None:
        a = self.root / "a"
        (a / "bin").mkdir(parents=True)
        (a / "bin" / "one.dll").write_bytes(b"1")
        dest = self.root / "dest"
        (dest / "bin").mkdir(parents=True)
        (dest / "bin" / "zero.dll").write_bytes(b"0")
        self.assertEqual(fetch_qt.merge_tree(a, dest), 0)
        self.assertEqual(sorted(p.name for p in (dest / "bin").iterdir()), ["one.dll", "zero.dll"])


class PostInstallTests(TempCase):
    def make_prefix(self, sbom: bool = True) -> Path:
        prefix = self.root / "6.12.1" / "msvc2022_64"
        (prefix / "bin").mkdir(parents=True)
        (prefix / "bin" / "Qt6Core.dll").write_bytes(b"x")
        if sbom:
            (prefix / "sbom").mkdir()
            (prefix / "sbom" / "qtbase-6.12.1.cdx.json").write_text("{}", encoding="utf-8")
        return prefix

    def test_qt_conf_written_when_absent(self) -> None:
        prefix = self.make_prefix()
        fetch_qt.post_install(prefix, ["qtbase"])
        self.assertEqual((prefix / "bin" / "qt.conf").read_text(encoding="utf-8"),
                         "[Paths]\nPrefix=..\n")

    def test_existing_qt_conf_kept(self) -> None:
        prefix = self.make_prefix()
        (prefix / "bin" / "qt.conf").write_text("[Paths]\nPrefix=..\nX=1\n", encoding="utf-8")
        fetch_qt.post_install(prefix, ["qtbase"])
        self.assertIn("X=1", (prefix / "bin" / "qt.conf").read_text(encoding="utf-8"))

    def test_missing_core_or_sbom_fails(self) -> None:
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.post_install(self.root / "nothing", ["qtbase"])
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.post_install(self.make_prefix(sbom=False), ["qtbase"])

    def test_licence_data_needed_for_every_binary_module(self) -> None:
        prefix = self.make_prefix()
        with self.assertRaises(fetch_qt.FetchError) as ctx:
            fetch_qt.post_install(prefix, ["qtbase", "qtdeclarative"])
        self.assertIn("qtdeclarative", str(ctx.exception))
        self.assertNotIn("qtbase,", str(ctx.exception))

    def test_github_env(self) -> None:
        env_file = self.root / "github_env"
        prefix = self.root / "Qt" / "6.12.1" / "msvc2022_64"
        with mock.patch.dict(os.environ, {"GITHUB_ENV": str(env_file)}):
            fetch_qt.write_github_env(prefix)
        self.assertEqual(env_file.read_text(encoding="utf-8"), f"QT_ROOT_DIR={prefix}\n")
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("GITHUB_ENV", None)
            fetch_qt.write_github_env(prefix)  # no variable: nothing written, no error


class FakeSevenZip:
    """Stands in for subprocess.run of 7z: 'l -slt' lists, 'x' writes the files of an archive.

    archives maps an archive file name to {member path: bytes}."""

    def __init__(self, archives: dict[str, dict[str, bytes]]) -> None:
        self.archives = archives
        self.calls: list[list[str]] = []

    def __call__(self, cmd: list[str], **kwargs: object) -> subprocess.CompletedProcess:
        self.calls.append(cmd)
        members = self.archives[Path(cmd[-1]).name]
        if cmd[1] == "l":
            entries = "\n".join(f"Path = {name.replace('/', chr(92))}\nSize = {len(data)}\n"
                                 for name, data in members.items())
            return subprocess.CompletedProcess(cmd, 0, f"Listing\n\n----------\n{entries}", "")
        if cmd[1] == "x":
            staging = Path(next(a for a in cmd if a.startswith("-o"))[2:])
            for name, data in members.items():
                (staging / name).parent.mkdir(parents=True, exist_ok=True)
                (staging / name).write_bytes(data)
            return subprocess.CompletedProcess(cmd, 0, "", "")
        raise AssertionError(f"unexpected 7z call {cmd}")


@unittest.skipUnless(HAVE_FILTERS, "tarfile extraction filters not available")
class InstallTests(TempCase):
    BASE = "https://download.qt.io/q/"

    def setUp(self) -> None:
        super().setUp()
        self.blobs: dict[str, bytes] = {}
        self.archives = {
            "qtbase.7z": {"6.12.1/msvc2022_64/bin/Qt6Core.dll": b"core",
                          "6.12.1/msvc2022_64/sbom/qtbase-6.12.1.cdx.json": b"{}"},
            "qtdeclarative.7z": {"6.12.1/msvc2022_64/bin/Qt6Qml.dll": b"qml",
                                 "6.12.1/msvc2022_64/sbom/qtdeclarative-6.12.1.cdx.json": b"{}"},
        }
        for name in self.archives:
            self.blobs[name] = f"archive {name}".encode()
        for module in ("qtbase", "qtdeclarative"):
            path = self.root / f"{module}-src.tar.xz"
            top = f"{module}-everywhere-src-6.12.1"
            make_tarball(path, [(f"{top}/LICENSES/LGPL-3.0-only.txt", b"lgpl " + module.encode(),
                                 tarfile.REGTYPE),
                                (f"{top}/LICENSES/odd name.txt", b"x", tarfile.REGTYPE),
                                (f"{top}/src/a.cpp", b"code", tarfile.REGTYPE)])
            self.blobs[path.name] = path.read_bytes()
            path.unlink()
        self.manifest = {
            "qt_version": "6.12.1", "arch_dir": "msvc2022_64",
            "binaries": [
                {"module": "qtbase", "url": self.BASE + "qtbase.7z", "sha256": sha(self.blobs["qtbase.7z"]),
                 "marker": "bin/Qt6Core.dll"},
                {"module": "qtdeclarative", "url": self.BASE + "qtdeclarative.7z",
                 "sha256": sha(self.blobs["qtdeclarative.7z"]), "marker": "bin/Qt6Qml.dll"},
            ],
            "sources": [
                {"module": m, "url": self.BASE + f"{m}-src.tar.xz", "sha256": sha(self.blobs[f"{m}-src.tar.xz"]),
                 "top": f"{m}-everywhere-src-6.12.1"} for m in ("qtbase", "qtdeclarative")
            ],
        }
        fetch_qt.validate_manifest(self.manifest)
        self.seven = self.root / "7z.exe"
        self.seven.write_bytes(b"")

    def run_install(self, served: dict[str, bytes]) -> tuple[Path, FakeSevenZip]:
        class Opener:
            def open(self, url: str, timeout: float | None = None) -> FakeResponse:
                data = served[fetch_qt.file_name(url)]
                return FakeResponse(data, url, len(data))

        fake = FakeSevenZip(self.archives)
        with mock.patch.object(fetch_qt, "build_opener", Opener), \
                mock.patch.object(fetch_qt.subprocess, "run", fake), \
                mock.patch.dict(os.environ, {"GITHUB_ENV": str(self.root / "github_env")}):
            prefix = fetch_qt.install(self.manifest, self.root / "Qt", self.root / "dl", self.seven)
        return prefix, fake

    def test_install_merges_archives_and_licences(self) -> None:
        prefix, fake = self.run_install(self.blobs)
        out = self.root / "Qt"
        self.assertEqual(prefix, out.resolve() / "6.12.1" / "msvc2022_64")
        self.assertEqual((prefix / "bin" / "Qt6Core.dll").read_bytes(), b"core")
        self.assertEqual((prefix / "bin" / "Qt6Qml.dll").read_bytes(), b"qml")
        self.assertEqual(sorted(p.name for p in (prefix / "sbom").iterdir()),
                         ["qtbase-6.12.1.cdx.json", "qtdeclarative-6.12.1.cdx.json"])
        self.assertEqual((prefix / "bin" / "qt.conf").read_text(encoding="utf-8"), fetch_qt.QT_CONF)
        for module in ("qtbase", "qtdeclarative"):
            licences = out / "6.12.1" / "Src" / module / "LICENSES"
            self.assertEqual([p.name for p in licences.iterdir()], ["LGPL-3.0-only.txt"])
        self.assertFalse((out / ".staging").exists())
        self.assertEqual([c[1] for c in fake.calls], ["l", "x", "l", "x"])
        self.assertEqual((self.root / "github_env").read_text(encoding="utf-8"), f"QT_ROOT_DIR={prefix}\n")

    def test_any_mismatch_stops_before_extraction(self) -> None:
        for name in self.blobs:
            served = dict(self.blobs)
            served[name] = b"tampered"
            with self.assertRaises(fetch_qt.FetchError, msg=name) as ctx:
                self.run_install(served)
            self.assertIn(f"SHA-256 mismatch for {name}", str(ctx.exception))
            self.assertFalse((self.root / "Qt" / "6.12.1").exists(), name)
            self.assertFalse((self.root / "dl" / name).exists(), name)

    def test_verified_cache_changed_before_extraction_stops(self) -> None:
        real_download = fetch_qt.download

        def download_then_tamper(url: str, dest: Path, expected: str, opener: object = None) -> Path:
            path = real_download(url, dest, expected, opener)
            if dest.name == "qtbase.7z":
                path.write_bytes(b"changed after the download")
            return path

        with mock.patch.object(fetch_qt, "download", download_then_tamper), \
                self.assertRaises(fetch_qt.FetchError):
            self.run_install(self.blobs)
        self.assertFalse((self.root / "Qt" / "6.12.1").exists())


if __name__ == "__main__":
    unittest.main()
