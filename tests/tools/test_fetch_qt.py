# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Tests for tools/ci/fetch_qt.py, the pinned Qt installer of the CI job windows-ui.

They use small synthetic files in temporary folders and a fake opener; nothing is downloaded and
7z is not run.

Run with:  python -I -m unittest discover -s tests/tools -p "test_*.py" -v
"""

from __future__ import annotations

import copy
import hashlib
import io
import json
import os
import subprocess
import sys
import tarfile
import tempfile
import unittest
import urllib.request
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
    def __init__(self, data: bytes, url: str) -> None:
        super().__init__(data)
        self._url = url

    def geturl(self) -> str:
        return self._url


class FakeOpener:
    def __init__(self, data: bytes, final_url: str | None = None) -> None:
        self.data = data
        self.final_url = final_url
        self.calls = 0

    def open(self, url: str, timeout: float | None = None) -> FakeResponse:
        self.calls += 1
        return FakeResponse(self.data, self.final_url or url)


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
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.download(self.URL, self.root / "f", sha(b"x"),
                              FakeOpener(b"x", final_url="http://mirror.invalid/f"))
        self.assertFalse((self.root / "f").exists())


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

    def test_http_and_other_schemes_refused(self) -> None:
        for target in ("http://mirror.invalid/f.7z", "ftp://mirror.invalid/f.7z",
                       "file:///etc/passwd", "//mirror.invalid/f.7z"):
            start = "https://download.qt.io/a/f.7z" if not target.startswith("//") else \
                "http://download.qt.io/a/f.7z"
            with self.assertRaises(fetch_qt.FetchError, msg=target):
                self.redirect(start, target)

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
        fetch_qt.post_install(prefix)
        self.assertEqual((prefix / "bin" / "qt.conf").read_text(encoding="utf-8"),
                         "[Paths]\nPrefix=..\n")

    def test_existing_qt_conf_kept(self) -> None:
        prefix = self.make_prefix()
        (prefix / "bin" / "qt.conf").write_text("[Paths]\nPrefix=..\nX=1\n", encoding="utf-8")
        fetch_qt.post_install(prefix)
        self.assertIn("X=1", (prefix / "bin" / "qt.conf").read_text(encoding="utf-8"))

    def test_missing_core_or_sbom_fails(self) -> None:
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.post_install(self.root / "nothing")
        with self.assertRaises(fetch_qt.FetchError):
            fetch_qt.post_install(self.make_prefix(sbom=False))

    def test_github_env(self) -> None:
        env_file = self.root / "github_env"
        prefix = self.root / "Qt" / "6.12.1" / "msvc2022_64"
        with mock.patch.dict(os.environ, {"GITHUB_ENV": str(env_file)}):
            fetch_qt.write_github_env(prefix)
        self.assertEqual(env_file.read_text(encoding="utf-8"), f"QT_ROOT_DIR={prefix}\n")
        with mock.patch.dict(os.environ, {}, clear=False):
            os.environ.pop("GITHUB_ENV", None)
            fetch_qt.write_github_env(prefix)  # no variable: nothing written, no error


if __name__ == "__main__":
    unittest.main()
