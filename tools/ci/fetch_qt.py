#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Install the prebuilt Qt archives listed in a pinned manifest, verified by SHA-256.

Used by the CI job windows-ui instead of an installer that pulls its own tools from a package
index. Everything it downloads is named in the manifest (tools/ci/qt-<version>-<arch>.json) with
its SHA-256; nothing else is fetched and nothing is run from the downloads.

Steps:

1. Download every archive over HTTPS (redirects are followed to https URLs only) into the
   download folder, unless a file with the pinned digest is already there. A network error, a
   redirect to a non-https mirror or a body shorter than its Content-Length is tried again.
2. Check the SHA-256 of every file before anything is extracted; a mismatch deletes the file and
   stops (exit 1).
3. Binary archives (.7z): list them with the preinstalled 7z, reject absolute or '..' paths, find
   the archive's own root from its marker file (for qtbase bin/Qt6Core.dll), extract into a
   staging folder and move that root into <out>/<version>/<arch>.
4. Source tarballs (.tar.xz): read as a stream with tarfile; only regular files directly under
   <top>/LICENSES/ are written, to <out>/<version>/Src/<module>/LICENSES/, after tarfile's "data"
   filter accepts them. A member with an absolute or '..' path stops the run.
5. Write <arch>/bin/qt.conf (Prefix=..) when the archives do not provide one, check that the
   licence data of every binary module (sbom/<module>-*.cdx.json) is present, and append QT_ROOT_DIR=<out>/<version>/<arch> to
   the file named by GITHUB_ENV when that variable is set.

Exit codes: 0 installed, 1 download, digest or archive error, 2 usage or configuration error.

Run with:  python -I tools/ci/fetch_qt.py --manifest tools/ci/qt-6.12.1-msvc2022_64.json
                                          --out DIR [--downloads DIR] [--seven-zip PATH]
           python -I tools/ci/fetch_qt.py --manifest FILE --validate-only
"""

from __future__ import annotations

import argparse
import hashlib
import http.client
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path, PurePosixPath

NAME = "fetch_qt"

ALLOWED_MANIFEST_HOSTS = {"download.qt.io"}
MAX_DOWNLOAD_BYTES = 1024 * 1024 * 1024
CHUNK = 1024 * 1024
RETRIES = 3
TIMEOUT_SECONDS = 60

_SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
_MODULE_RE = re.compile(r"^[a-z][a-z0-9]*$")
_FILE_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*$")
_VERSION_RE = re.compile(r"^\d+\.\d+\.\d+$")
_ARCH_RE = re.compile(r"^[a-z0-9_]+$")


class FetchError(Exception):
    """A download, digest or archive problem (exit 1)."""


class TransientFetchError(FetchError):
    """A download problem that another attempt may not have (a refused mirror, a short body)."""


class ManifestError(Exception):
    """An invalid manifest or missing tool (exit 2)."""


# --- manifest ---------------------------------------------------------------------------------


def _safe_relative(text: str) -> bool:
    """True for a non-empty relative POSIX path without '.', '..' or empty parts."""
    if not text or "\\" in text or text.startswith("/") or ":" in text:
        return False
    return all(part not in ("", ".", "..") for part in text.split("/"))


def _check_url(url: object, where: str) -> str:
    if not isinstance(url, str):
        raise ManifestError(f"{where}: url must be a string")
    parts = urllib.parse.urlsplit(url)
    if parts.scheme != "https":
        raise ManifestError(f"{where}: url must use https: {url}")
    if parts.hostname not in ALLOWED_MANIFEST_HOSTS or parts.port is not None:
        raise ManifestError(f"{where}: url host must be one of {sorted(ALLOWED_MANIFEST_HOSTS)}: {url}")
    if parts.query or parts.fragment or parts.username or parts.password:
        raise ManifestError(f"{where}: url must not have a query, fragment or user part: {url}")
    if not _FILE_RE.match(file_name(url)):
        raise ManifestError(f"{where}: url must end in a plain file name: {url}")
    return url


def file_name(url: str) -> str:
    return PurePosixPath(urllib.parse.urlsplit(url).path).name


def _check_entry(entry: object, where: str, keys: set[str]) -> dict:
    if not isinstance(entry, dict):
        raise ManifestError(f"{where}: must be an object")
    if set(entry) != keys:
        raise ManifestError(f"{where}: keys must be exactly {sorted(keys)}, got {sorted(entry)}")
    module = entry["module"]
    if not isinstance(module, str) or not _MODULE_RE.match(module):
        raise ManifestError(f"{where}: invalid module name {module!r}")
    _check_url(entry["url"], where)
    digest = entry["sha256"]
    if not isinstance(digest, str) or not _SHA256_RE.match(digest):
        raise ManifestError(f"{where}: sha256 must be 64 lower-case hex digits")
    return entry


def validate_manifest(data: object) -> dict:
    """Return the manifest if it is valid, else raise ManifestError."""
    if not isinstance(data, dict):
        raise ManifestError("manifest must be a JSON object")
    expected = {"qt_version", "arch_dir", "binaries", "sources"}
    if set(data) != expected:
        raise ManifestError(f"manifest keys must be exactly {sorted(expected)}, got {sorted(data)}")
    version, arch = data["qt_version"], data["arch_dir"]
    if not isinstance(version, str) or not _VERSION_RE.match(version):
        raise ManifestError(f"invalid qt_version {version!r}")
    if not isinstance(arch, str) or not _ARCH_RE.match(arch):
        raise ManifestError(f"invalid arch_dir {arch!r}")
    binaries, sources = data["binaries"], data["sources"]
    if not isinstance(binaries, list) or not binaries:
        raise ManifestError("binaries must be a non-empty list")
    if not isinstance(sources, list):
        raise ManifestError("sources must be a list")
    names: set[str] = set()
    for i, entry in enumerate(binaries):
        where = f"binaries[{i}]"
        _check_entry(entry, where, {"module", "url", "sha256", "marker"})
        if not file_name(entry["url"]).endswith(".7z"):
            raise ManifestError(f"{where}: binary archives must be .7z files")
        marker = entry["marker"]
        if not isinstance(marker, str) or not _safe_relative(marker):
            raise ManifestError(f"{where}: marker must be a safe relative path")
    for i, entry in enumerate(sources):
        where = f"sources[{i}]"
        _check_entry(entry, where, {"module", "url", "sha256", "top"})
        if not file_name(entry["url"]).endswith(".tar.xz"):
            raise ManifestError(f"{where}: source archives must be .tar.xz files")
        top = entry["top"]
        if not isinstance(top, str) or not _FILE_RE.match(top) or top in (".", ".."):
            raise ManifestError(f"{where}: top must be a plain folder name")
    for entry in [*binaries, *sources]:
        name = file_name(entry["url"])
        if name in names:
            raise ManifestError(f"file name {name} is listed twice")
        names.add(name)
    if not any(entry["marker"] == "bin/Qt6Core.dll" for entry in binaries):
        raise ManifestError("one binary archive must have the marker bin/Qt6Core.dll (qtbase)")
    for kind in ("binaries", "sources"):
        modules = [entry["module"] for entry in data[kind]]
        if len(modules) != len(set(modules)):
            raise ManifestError(f"{kind}: a module is listed twice")
    return data


def load_manifest(path: Path) -> dict:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise ManifestError(f"cannot read manifest {path}: {exc}") from exc
    return validate_manifest(data)


# --- download ---------------------------------------------------------------------------------


class HttpsOnlyRedirectHandler(urllib.request.HTTPRedirectHandler):
    """Follow redirects only to https URLs."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):  # noqa: D401, ANN001
        target = urllib.parse.urljoin(req.full_url, newurl)
        if urllib.parse.urlsplit(target).scheme != "https":
            # download.qt.io picks a mirror per request; another attempt may get an https one.
            raise TransientFetchError(f"refused redirect from {req.full_url} to non-https URL {target}")
        return super().redirect_request(req, fp, code, msg, headers, target)


def build_opener() -> urllib.request.OpenerDirector:
    """An opener with only the HTTPS, redirect and error handlers (no plain HTTP, FTP or file)."""
    opener = urllib.request.OpenerDirector()
    for handler in (urllib.request.HTTPSHandler(), HttpsOnlyRedirectHandler(),
                    urllib.request.HTTPDefaultErrorHandler(), urllib.request.HTTPErrorProcessor()):
        opener.add_handler(handler)
    return opener


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(CHUNK), b""):
            digest.update(block)
    return digest.hexdigest()


def verify_digest(path: Path, expected: str) -> None:
    """Raise FetchError (and delete the file) unless its SHA-256 is the expected one."""
    actual = sha256_file(path)
    if actual != expected:
        try:
            path.unlink()
        except OSError:
            pass
        raise FetchError(f"SHA-256 mismatch for {path.name}: expected {expected}, got {actual}")


def _content_length(response: object) -> int | None:
    """The Content-Length of a response, or None when it has none (or an unusable one)."""
    headers = getattr(response, "headers", None)
    value = headers.get("Content-Length") if headers is not None else None
    if value is None or not value.strip().isdigit():
        return None
    return int(value.strip())


def download(url: str, dest: Path, expected: str,
             opener: urllib.request.OpenerDirector | None = None) -> Path:
    """Download url to dest (unless a verified copy is there) and verify its SHA-256."""
    if urllib.parse.urlsplit(url).scheme != "https":
        raise FetchError(f"refused non-https URL {url}")
    if dest.is_file():
        if sha256_file(dest) == expected:
            print(f"{NAME}: {dest.name}: cached copy verified")
            return dest
        print(f"{NAME}: {dest.name}: cached copy has the wrong digest, downloading again")
        dest.unlink()
    opener = opener or build_opener()
    part = dest.with_name(dest.name + ".part")
    last_error: Exception | None = None
    for attempt in range(1, RETRIES + 1):
        try:
            with opener.open(url, timeout=TIMEOUT_SECONDS) as response:
                final = response.geturl()
                if urllib.parse.urlsplit(final).scheme != "https":
                    raise TransientFetchError(f"{url} ended at non-https URL {final}")
                length = _content_length(response)
                total = 0
                with part.open("wb") as out:
                    for block in iter(lambda: response.read(CHUNK), b""):
                        total += len(block)
                        if total > MAX_DOWNLOAD_BYTES:
                            raise FetchError(f"{dest.name} is larger than {MAX_DOWNLOAD_BYTES} bytes")
                        out.write(block)
                if length is not None and total != length:
                    # http.client returns a short body silently when the connection drops.
                    raise TransientFetchError(f"{dest.name}: received {total} of {length} bytes")
            print(f"{NAME}: {dest.name}: {total} bytes from {urllib.parse.urlsplit(final).hostname}")
            break
        except (TransientFetchError, urllib.error.URLError, http.client.HTTPException, OSError) as exc:
            part.unlink(missing_ok=True)
            last_error = exc
            print(f"{NAME}: {dest.name}: attempt {attempt} failed: {exc}")
            if attempt < RETRIES:
                time.sleep(5 * attempt)
        except FetchError:
            part.unlink(missing_ok=True)
            raise
    else:
        raise FetchError(f"cannot download {url}: {last_error}")
    verify_digest(part, expected)
    os.replace(part, dest)
    print(f"{NAME}: {dest.name}: SHA-256 verified")
    return dest


# --- 7z archives ------------------------------------------------------------------------------


def find_seven_zip(explicit: Path | None = None) -> Path:
    if explicit is not None:
        if explicit.is_file():
            return explicit
        raise ManifestError(f"7z not found at {explicit}")
    found = shutil.which("7z") or shutil.which("7z.exe")
    if found:
        return Path(found)
    for env in ("ProgramFiles", "ProgramW6432", "ProgramFiles(x86)"):
        base = os.environ.get(env)
        if base:
            candidate = Path(base) / "7-Zip" / "7z.exe"
            if candidate.is_file():
                return candidate
    raise ManifestError("7z not found on PATH or under Program Files\\7-Zip")


def parse_7z_listing(text: str) -> list[str]:
    """Entry paths (POSIX form) from the output of '7z l -slt'."""
    paths: list[str] = []
    body = text.split("\n----------", 1)
    if len(body) != 2:
        raise FetchError("unexpected 7z listing format (no '----------' separator)")
    for line in body[1].splitlines():
        if line.startswith("Path = "):
            paths.append(line[len("Path = "):].strip().replace("\\", "/"))
    return paths


def check_member_path(name: str) -> str:
    """Return the normalised relative path, or raise FetchError for absolute or '..' paths."""
    norm = name.replace("\\", "/")
    while norm.startswith("./"):
        norm = norm[2:]
    norm = norm.rstrip("/")
    if (not norm or norm.startswith("/") or re.match(r"^[A-Za-z]:", norm)
            or any(part == ".." for part in norm.split("/"))):
        raise FetchError(f"archive member with an unsafe path: {name!r}")
    return norm


def archive_root(paths: list[str], marker: str) -> str:
    """The archive folder that holds the marker file ('' for the archive top)."""
    roots = []
    for path in paths:
        norm = check_member_path(path)
        if norm == marker:
            roots.append("")
        elif norm.endswith("/" + marker):
            roots.append(norm[: -len(marker) - 1])
    if not roots:
        raise FetchError(f"{marker} not found in the archive; cannot locate the Qt prefix")
    if len(set(roots)) != 1:
        raise FetchError(f"{marker} found under several folders: {sorted(set(roots))}")
    return roots[0]


def merge_tree(src: Path, dest: Path) -> int:
    """Move the contents of src into dest; returns the number of files that replaced others."""
    replaced = 0
    dest.mkdir(parents=True, exist_ok=True)
    for item in src.iterdir():
        target = dest / item.name
        if item.is_dir() and not item.is_symlink():
            if target.is_dir():
                replaced += merge_tree(item, target)
                continue
            if target.exists():
                raise FetchError(f"cannot merge folder {item} over file {target}")
            os.replace(item, target)
        else:
            if target.is_dir():
                raise FetchError(f"cannot merge file {item} over folder {target}")
            if target.exists():
                replaced += 1
            os.replace(item, target)
    return replaced


def install_binary(seven_zip: Path, archive: Path, marker: str, prefix: Path, staging: Path) -> None:
    listing = subprocess.run([str(seven_zip), "l", "-slt", "--", str(archive)],
                             capture_output=True, text=True, errors="replace", check=False)
    if listing.returncode != 0:
        raise FetchError(f"7z l failed for {archive.name} (exit {listing.returncode}): "
                         f"{listing.stderr.strip()}")
    paths = parse_7z_listing(listing.stdout)
    for path in paths:
        check_member_path(path)
    root = archive_root(paths, marker)
    tops = sorted({check_member_path(p).split("/", 1)[0] for p in paths})
    print(f"{NAME}: {archive.name}: {len(paths)} entries, top level {tops[:5]}, "
          f"prefix {root or '(archive top)'!s}")
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True)
    result = subprocess.run([str(seven_zip), "x", "-y", "-bd", f"-o{staging}", "--", str(archive)],
                            capture_output=True, text=True, errors="replace", check=False)
    if result.returncode != 0:
        raise FetchError(f"7z x failed for {archive.name} (exit {result.returncode}): "
                         f"{result.stderr.strip() or result.stdout[-2000:]}")
    source = staging / root if root else staging
    if not (source / marker).is_file():
        raise FetchError(f"{marker} missing after extracting {archive.name}")
    replaced = merge_tree(source, prefix)
    if replaced:
        print(f"{NAME}: {archive.name}: {replaced} files replaced files of an earlier archive")
    shutil.rmtree(staging)


# --- source tarballs --------------------------------------------------------------------------


def licence_target(member_name: str, top: str) -> str | None:
    """'LICENSES/<file>' for a file directly under <top>/LICENSES/, else None.

    Raises FetchError for an unsafe path or a member outside <top>/."""
    norm = check_member_path(member_name)
    parts = norm.split("/")
    if parts[0] != top:
        raise FetchError(f"tar member outside the expected top folder {top}/: {member_name!r}")
    if len(parts) == 3 and parts[1] == "LICENSES" and _FILE_RE.match(parts[2]):
        return f"LICENSES/{parts[2]}"
    return None


def extract_licences(tarball: Path, top: str, dest: Path) -> list[str]:
    """Write the files under <top>/LICENSES/ of an .tar.xz stream into dest/LICENSES/."""
    if not hasattr(tarfile, "data_filter"):
        raise ManifestError("this Python has no tarfile extraction filters (needs 3.12 or a backport)")
    written: list[str] = []
    dest.mkdir(parents=True, exist_ok=True)
    with tarfile.open(tarball, mode="r|*") as tar:
        for member in tar:
            target = licence_target(member.name, top)
            if target is None:
                parts = check_member_path(member.name).split("/")
                if len(parts) == 3 and parts[1] == "LICENSES":
                    print(f"{NAME}: {tarball.name}: skipped {member.name!r} (not a plain file name)")
                continue
            if not member.isfile():
                raise FetchError(f"{member.name!r} is not a regular file")
            try:
                checked = tarfile.data_filter(member.replace(name=target, deep=False), str(dest))
            except tarfile.FilterError as exc:
                raise FetchError(f"tar member rejected by the data filter: {exc}") from exc
            out = dest / checked.name
            if out.resolve().parent != (dest / "LICENSES").resolve():
                raise FetchError(f"tar member would be written outside {dest}: {member.name!r}")
            source = tar.extractfile(member)
            if source is None:
                raise FetchError(f"cannot read {member.name!r}")
            out.parent.mkdir(parents=True, exist_ok=True)
            with source, out.open("wb") as f:
                shutil.copyfileobj(source, f)
            written.append(checked.name)
    if not written:
        raise FetchError(f"no files under {top}/LICENSES/ in {tarball.name}")
    return written


# --- install ----------------------------------------------------------------------------------


QT_CONF = "[Paths]\nPrefix=..\n"


def post_install(prefix: Path, modules: list[str]) -> None:
    if not (prefix / "bin" / "Qt6Core.dll").is_file():
        raise FetchError(f"bin/Qt6Core.dll not found under {prefix}")
    qt_conf = prefix / "bin" / "qt.conf"
    if not qt_conf.exists():
        qt_conf.write_text(QT_CONF, encoding="utf-8", newline="\n")
        print(f"{NAME}: wrote bin/qt.conf (Prefix=..)")
    missing = [m for m in modules if not sorted((prefix / "sbom").glob(f"{m}-*.cdx.json"))]
    if missing:
        raise FetchError(f"no Qt licence data (sbom/<module>-*.cdx.json) under {prefix} for: "
                         + ", ".join(missing))


def write_github_env(prefix: Path) -> None:
    env_file = os.environ.get("GITHUB_ENV")
    if not env_file:
        return
    value = str(prefix)
    if "\n" in value or "\r" in value:
        raise ManifestError("install path contains a line break")
    with open(env_file, "a", encoding="utf-8") as f:
        f.write(f"QT_ROOT_DIR={value}\n")
    print(f"{NAME}: QT_ROOT_DIR={value} written to GITHUB_ENV")


def install(manifest: dict, out: Path, downloads: Path, seven_zip: Path | None) -> Path:
    version, arch = manifest["qt_version"], manifest["arch_dir"]
    out = out.resolve()
    downloads.mkdir(parents=True, exist_ok=True)
    prefix = out / version / arch
    if prefix.exists():
        raise ManifestError(f"{prefix} exists already; use an empty --out folder")
    opener = build_opener()
    files: dict[str, Path] = {}
    # Download and verify everything before anything is extracted.
    for entry in [*manifest["binaries"], *manifest["sources"]]:
        name = file_name(entry["url"])
        files[name] = download(entry["url"], downloads / name, entry["sha256"], opener)
    for entry in [*manifest["binaries"], *manifest["sources"]]:
        verify_digest(files[file_name(entry["url"])], entry["sha256"])
    tool = find_seven_zip(seven_zip)
    print(f"{NAME}: using {tool}")
    staging = out / ".staging"
    for entry in manifest["binaries"]:
        install_binary(tool, files[file_name(entry["url"])], entry["marker"], prefix, staging)
    for entry in manifest["sources"]:
        dest = out / version / "Src" / entry["module"]
        written = extract_licences(files[file_name(entry["url"])], entry["top"], dest)
        print(f"{NAME}: {entry['module']}: {len(written)} licence texts in Src/{entry['module']}/LICENSES")
    post_install(prefix, [entry["module"] for entry in manifest["binaries"]])
    write_github_env(prefix)
    return prefix


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--out", type=Path, help="install root; Qt goes to <out>/<version>/<arch>")
    parser.add_argument("--downloads", type=Path,
                        help="folder for the downloaded archives (default: <out>/downloads)")
    parser.add_argument("--seven-zip", type=Path, help="path of 7z.exe (default: PATH, Program Files)")
    parser.add_argument("--validate-only", action="store_true", help="only check the manifest")
    args = parser.parse_args(argv)
    try:
        manifest = load_manifest(args.manifest)
        count = len(manifest["binaries"]) + len(manifest["sources"])
        if args.validate_only:
            print(f"{NAME}: manifest {args.manifest.name} is valid ({count} files)")
            return 0
        if args.out is None:
            parser.error("--out is required unless --validate-only is given")
        prefix = install(manifest, args.out, args.downloads or args.out / "downloads", args.seven_zip)
    except ManifestError as exc:
        print(f"{NAME}: error: {exc}", file=sys.stderr)
        return 2
    except FetchError as exc:
        print(f"{NAME}: FAILED: {exc}", file=sys.stderr)
        return 1
    print(f"{NAME}: OK: Qt {manifest['qt_version']} installed in {prefix} ({count} files verified)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
