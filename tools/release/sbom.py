#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Software bill of materials and third-party notices for a handuPHASE package (ADR 0013 item 10).

Generate:
  python -I tools/release/sbom.py --build-dir BUILD --out-dir DIR
                                  [--qt-dir QTDIR --qt-components Core,Gui,...]
                                  [--dep-dir NAME=PATH ...]
  writes DIR/sbom.cdx.json (CycloneDX 1.5 JSON) and DIR/NOTICES.txt.

Check:
  python -I tools/release/sbom.py --check DIR/sbom.cdx.json
  verifies an SBOM against the dependency list (every shipped dependency present with its pinned
  commit, package URL and licence; no other non-Qt component).

Inputs:
- the pinned dependencies from cmake/Dependencies.cmake, which must agree with the tables in
  docs/third-party.md (hp_release_common.load_dependencies); only dependencies marked as shipped
  there are part of the package (the test framework is not);
- each shipped dependency's licence file, from its pinned source tree (the FETCHCONTENT_SOURCE_DIR
  override of the build, or the folder FetchContent cloned into), which must be at the pin;
- for a package with the UI: the Qt modules and plugins actually deployed, their licence data from
  the Qt installation's own SBOM files (<QTDIR>/sbom/*.cdx.json) and the licence texts from the Qt
  source licence folders (<QTDIR>/../Src/<repo>/LICENSES). A Qt component is accepted only if it
  offers LGPL-3.0-only or a permissive licence; one whose every option is GPL-only or
  commercial-only is refused, and one without licence data needs review (docs/third-party.md).

The output is deterministic: the time stamp is SOURCE_DATE_EPOCH or the commit time of HEAD, the
serial number is derived from the content, and every list is sorted.

Exit codes: 0 success, 1 a release problem (mismatch, missing licence, refused Qt component),
2 usage error.
"""

from __future__ import annotations

import argparse
import datetime
import json
import sys
import uuid
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hp_release_common import (  # noqa: E402
    PROJECT_REPOSITORY, REPO, Dependency, ReleaseError, dependency_source_dir, find_licence_file,
    head_commit, load_dependencies, project_version, source_date_epoch, verify_pinned_tree)

NAME = "sbom"
SBOM_FILE = "sbom.cdx.json"
NOTICES_FILE = "NOTICES.txt"
UUID_NAMESPACE = uuid.UUID("6b1f1d0e-6a39-4c1e-9d47-6875a2a1f0c3")  # fixed, project-specific

# Licences under which a Qt module or plugin may be used (ADR 0001, docs/third-party.md).
QT_ACCEPTED = {"LGPL-3.0-only"}
PERMISSIVE = {"MIT", "BSD-2-Clause", "BSD-3-Clause", "BSL-1.0", "Zlib", "Apache-2.0", "ISC",
              "Unicode-3.0", "Unicode-DFS-2016", "CC0-1.0", "Libpng", "libpng-2.0", "FTL", "IJG",
              "HPND", "X11", "MIT-open-group", "MIT-Khronos-old", "Bitstream-Vera", "blessing"}
QT_REFUSED_ONLY = {"GPL-2.0-only", "GPL-3.0-only", "GPL-2.0-or-later", "GPL-3.0-or-later",
                   "LicenseRef-Qt-Commercial", "Qt-GPL-exception-1.0"}


def normalise_text(text: str) -> str:
    lines = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    return "\n".join(line.rstrip() for line in lines).strip("\n") + "\n"


def read_text(path: Path) -> str:
    return normalise_text(path.read_bytes().decode("utf-8", errors="replace"))


# ---- Qt ------------------------------------------------------------------------------------------

def _licence_options(component: dict) -> list[str]:
    options = []
    for entry in component.get("licenses", []):
        if "expression" in entry:
            options.append(entry["expression"])
        elif "license" in entry:
            lic = entry["license"]
            options.append(lic.get("id") or lic.get("name") or "")
    return [o for o in options if o]


def _properties(component: dict) -> dict[str, str]:
    return {p.get("name", ""): p.get("value", "") for p in component.get("properties", [])}


class QtInstallation:
    """Licence data of a Qt installation, read from its CycloneDX files."""

    def __init__(self, qt_dir: Path) -> None:
        self.qt_dir = qt_dir
        sbom_dir = qt_dir / "sbom"
        files = sorted(sbom_dir.glob("*.cdx.json"))
        if not files:
            raise ReleaseError(f"no Qt licence data (*.cdx.json) in {sbom_dir}")
        self.components: dict[str, dict] = {}      # bom-ref -> component
        self.depends: dict[str, list[str]] = {}    # bom-ref -> refs
        self.by_name: dict[tuple[str, str], str] = {}  # (entity type, name) -> bom-ref
        self.repo_of: dict[str, str] = {}          # bom-ref -> qt repository (qtbase, ...)
        self.version = ""
        for f in files:
            data = json.loads(f.read_text(encoding="utf-8"))
            repo_name = f.name.split("-")[0]
            for c in data.get("components", []):
                ref = c["bom-ref"]
                if ref in self.components and not _licence_options(c):
                    continue  # a repeated entry without licence data (listed by a dependent repository)
                self.components[ref] = c
                self.repo_of.setdefault(ref, repo_name)
                kind = _properties(c).get("qt:sbom:entity_type", "")
                key = (kind, c.get("name", ""))
                # Other repositories' files list the modules they use again, usually without
                # licence data; keep the entry that has it.
                if key not in self.by_name or (_licence_options(c) and
                                               not _licence_options(self.components[self.by_name[key]])):
                    self.by_name[key] = ref
                if kind == "QT_MODULE" and c.get("name") == "Core":
                    self.version = c.get("version", "")
            for d in data.get("dependencies", []):
                merged = self.depends.setdefault(d["ref"], [])
                merged.extend(r for r in d.get("dependsOn", []) if r not in merged)

    def find(self, name: str) -> str:
        for kind in ("QT_MODULE", "QT_PLUGIN"):
            if (kind, name) in self.by_name:
                return self.by_name[(kind, name)]
        raise ReleaseError(f"Qt component {name!r} not found in the Qt licence data (needs review)")

    def bundled(self, ref: str) -> list[str]:
        """Third-party code compiled into a Qt module or plugin (transitively through bundled
        third-party modules, not through other Qt modules)."""
        seen: set[str] = set()
        stack = list(self.depends.get(ref, []))
        while stack:
            r = stack.pop()
            if r in seen or r not in self.components:
                continue
            kind = _properties(self.components[r]).get("qt:sbom:entity_type", "")
            if kind in ("QT_THIRD_PARTY_SOURCES", "QT_THIRD_PARTY_MODULE"):
                seen.add(r)
                stack.extend(self.depends.get(r, []))
        return sorted(seen)

    def licence_text(self, ref: str, licence_id: str) -> Path | None:
        repo_name = self.repo_of.get(ref, "qtbase")
        src = self.qt_dir.parent / "Src"
        for candidate in (src / repo_name / "LICENSES" / f"{licence_id}.txt",
                          src / "qtbase" / "LICENSES" / f"{licence_id}.txt",
                          src / "LICENSES" / f"{licence_id}.txt"):
            if candidate.is_file():
                return candidate
        for candidate in sorted(src.glob(f"*/LICENSES/{licence_id}.txt")):
            return candidate
        return None


def qt_decision(options: list[str]) -> str:
    """'accepted', 'refused' or 'review' for the licence options of a Qt module or plugin."""
    if not options:
        return "review"
    if any(o in QT_ACCEPTED or o in PERMISSIVE for o in options):
        return "accepted"
    if all(o in QT_REFUSED_ONLY for o in options):
        return "refused"
    return "review"


# ---- generation ---------------------------------------------------------------------------------

def dependency_component(dep: Dependency) -> dict:
    return {
        "type": "library",
        "bom-ref": dep.purl,
        "name": dep.name,
        "version": dep.tag,
        "purl": dep.purl,
        "licenses": [{"license": {"id": dep.licence}} if " " not in dep.licence
                     else {"expression": dep.licence}],
        "externalReferences": [{"type": "vcs", "url": dep.repository}],
        "properties": [
            {"name": "handuPHASE:pinned-commit", "value": dep.commit},
            {"name": "handuPHASE:purpose", "value": dep.purpose},
        ],
    }


def runtime_component(files: list[str], toolset_version: str) -> dict:
    """The compiler's C++ run-time DLLs when the package carries them next to the programs."""
    return {
        "type": "library",
        "bom-ref": "runtime:cxx",
        "name": "C++ run-time of the compiler toolset",
        "version": toolset_version or "unknown",
        "licenses": [{"license": {"name": "redistributable files of the compiler toolset"}}],
        "properties": [{"name": "handuPHASE:file", "value": f} for f in sorted(files)],
    }


def generate(build_dir: Path | None, out_dir: Path, qt_dir: Path | None, qt_components: list[str],
             overrides: dict[str, Path], repo: Path = REPO,
             runtime_files: list[str] | None = None, toolset_version: str = "") -> tuple[Path, Path]:
    deps = [d for d in load_dependencies(repo) if d.shipped]
    version = project_version(repo)
    commit = head_commit(repo)
    epoch = source_date_epoch(repo)
    timestamp = datetime.datetime.fromtimestamp(epoch, tz=datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")

    components = []
    notices = [
        f"handuPHASE {version} (source commit {commit})",
        "",
        "handuPHASE is free software: you can redistribute it and/or modify it under the terms of",
        "the GNU General Public License as published by the Free Software Foundation, either",
        "version 3 of the License, or (at your option) any later version (GPL-3.0-or-later). The",
        "full text is in LICENSE.txt. The corresponding source code, including the exact sources of",
        f"the components below, is published with each release at {PROJECT_REPOSITORY}.",
        "",
        "This package contains the following third-party components.",
        "",
    ]
    texts: list[str] = []
    for dep in deps:
        source = dependency_source_dir(dep, build_dir, overrides)
        verify_pinned_tree(dep, source)
        licence = find_licence_file(source)
        components.append(dependency_component(dep))
        texts += ["=" * 78, f"{dep.name} {dep.tag} ({dep.licence})",
                  f"Source: {dep.repository} at commit {dep.commit}",
                  f"Licence text (from {licence.name} in the source tree):", "", read_text(licence)]

    qt_refs: list[str] = []
    if qt_components:
        if qt_dir is None:
            raise ReleaseError("--qt-components needs --qt-dir")
        qt = QtInstallation(qt_dir)
        licence_ids: set[str] = set()
        bundled: set[str] = set()
        problems = []
        for name in sorted(set(qt_components)):
            ref = qt.find(name)
            c = qt.components[ref]
            options = _licence_options(c)
            decision = qt_decision(options)
            if decision != "accepted":
                problems.append(f"Qt {name}: licence options {options or 'missing'} -> {decision}")
                continue
            used = "LGPL-3.0-only" if "LGPL-3.0-only" in options else sorted(set(options) & PERMISSIVE)[0]
            licence_ids.add(used)
            if used == "LGPL-3.0-only":
                licence_ids.add("GPL-3.0-only")  # the LGPL incorporates the GPL by reference
            purl = next((v for k, v in (_properties(c).items()) if k.endswith("purl")), "")
            components.append({
                "type": "library",
                "bom-ref": f"qt:{name}",
                "name": f"Qt {name}",
                "version": c.get("version", qt.version),
                "purl": purl,
                "licenses": [{"expression": " OR ".join(options)}],
                "properties": [{"name": "handuPHASE:licence-used", "value": used},
                               {"name": "handuPHASE:linkage", "value": "dynamic, replaceable"}],
            })
            qt_refs.append(f"qt:{name}")
            bundled.update(qt.bundled(ref))
        if problems:
            raise ReleaseError("Qt licence policy:\n  " + "\n  ".join(problems))
        for ref in sorted(bundled):
            c = qt.components[ref]
            options = _licence_options(c)
            components.append({
                "type": "library",
                "bom-ref": f"qt-bundled:{c.get('name', ref)}",
                "name": c.get("name", ref),
                "version": c.get("version", ""),
                "purl": c.get("purl", ""),
                "licenses": [{"expression": " AND ".join(f"({o})" if " " in o else o for o in options)}]
                if options else [],
                "copyright": c.get("copyright", ""),
                "properties": [{"name": "handuPHASE:included-in", "value": "Qt"}],
            })
        texts += ["=" * 78, f"Qt {qt.version} (used under LGPL-3.0-only)",
                  "The Qt libraries in this package are linked dynamically and can be replaced with",
                  "compatible builds of your own. Their source code is available from the Qt project",
                  "and is published with each handuPHASE release that ships them.",
                  "Modules and plugins: " + ", ".join(sorted(set(qt_components))), ""]
        texts += ["Third-party code included in these Qt libraries:", ""]
        for ref in sorted(bundled):
            c = qt.components[ref]
            options = _licence_options(c)
            for o in options:
                for token in o.replace("(", " ").replace(")", " ").split():
                    if token not in ("AND", "OR", "WITH"):
                        licence_ids.add(token)
            texts.append(f"- {c.get('name', ref)} {c.get('version', '')}: {' AND '.join(options) or 'no licence data'}")
            if c.get("copyright"):
                texts.append("  " + c["copyright"].strip().replace("\n", "\n  "))
        texts.append("")
        anchor = qt.find(sorted(set(qt_components))[0])
        for lid in sorted(licence_ids):
            path = qt.licence_text(anchor, lid)
            texts += ["=" * 78, f"Licence text: {lid}", ""]
            if path is None:
                raise ReleaseError(f"Qt: licence text for {lid} not found under {qt_dir.parent / 'Src'}")
            texts.append(read_text(path))

    if runtime_files:
        components.append(runtime_component(runtime_files, toolset_version))
        texts += ["=" * 78, "C++ run-time",
                  "The files " + ", ".join(sorted(runtime_files)) + " are the redistributable C++",
                  f"run-time of the compiler toolset (version {toolset_version or 'unknown'}). They are",
                  "distributed under the toolset's own terms and are not covered by handuPHASE's licence.", ""]

    components.sort(key=lambda c: c["bom-ref"])
    root_ref = "handuPHASE"
    bom = {
        "bomFormat": "CycloneDX",
        "specVersion": "1.5",
        "version": 1,
        "metadata": {
            "timestamp": timestamp,
            "tools": {"components": [{"type": "application", "name": "handuPHASE tools/release/sbom.py"}]},
            "component": {
                "type": "application",
                "bom-ref": root_ref,
                "name": "handuPHASE",
                "version": version,
                "licenses": [{"license": {"id": "GPL-3.0-or-later"}}],
                "externalReferences": [{"type": "vcs", "url": PROJECT_REPOSITORY}],
                "properties": [{"name": "handuPHASE:source-commit", "value": commit}],
            },
        },
        "components": components,
        "dependencies": [{"ref": root_ref, "dependsOn": sorted(c["bom-ref"] for c in components
                                                                if not c["bom-ref"].startswith("qt-bundled:"))}],
    }
    body = json.dumps(bom, sort_keys=True, indent=2, ensure_ascii=False)
    bom["serialNumber"] = "urn:uuid:" + str(uuid.uuid5(UUID_NAMESPACE, body))
    out_dir.mkdir(parents=True, exist_ok=True)
    sbom_path = out_dir / SBOM_FILE
    sbom_path.write_text(json.dumps(bom, sort_keys=True, indent=2, ensure_ascii=False) + "\n",
                         encoding="utf-8", newline="\n")
    notices_path = out_dir / NOTICES_FILE
    notices_path.write_text("\n".join(notices + texts).rstrip("\n") + "\n", encoding="utf-8", newline="\n")
    return sbom_path, notices_path


def check(sbom_path: Path, repo: Path = REPO) -> list[str]:
    """Problems of an SBOM against the dependency list (empty if it matches)."""
    problems = []
    try:
        bom = json.loads(sbom_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return [f"{sbom_path}: cannot read: {e}"]
    if bom.get("bomFormat") != "CycloneDX" or bom.get("specVersion") != "1.5":
        problems.append("not a CycloneDX 1.5 document")
    if not str(bom.get("serialNumber", "")).startswith("urn:uuid:"):
        problems.append("serialNumber missing")
    meta = bom.get("metadata", {}).get("component", {})
    if meta.get("name") != "handuPHASE" or meta.get("version") != project_version(repo):
        problems.append("metadata.component is not this version of handuPHASE")
    components = {c.get("bom-ref"): c for c in bom.get("components", [])}
    shipped = [d for d in load_dependencies(repo) if d.shipped]
    for dep in shipped:
        c = components.pop(dep.purl, None)
        if c is None:
            problems.append(f"{dep.name}: missing (expected {dep.purl})")
            continue
        props = {p["name"]: p["value"] for p in c.get("properties", [])}
        if props.get("handuPHASE:pinned-commit") != dep.commit:
            problems.append(f"{dep.name}: pinned commit differs")
        lic = c.get("licenses", [{}])[0]
        if lic.get("license", {}).get("id", lic.get("expression")) != dep.licence:
            problems.append(f"{dep.name}: licence differs")
    for ref in sorted(components):
        if not (ref.startswith("qt:") or ref.startswith("qt-bundled:") or ref == "runtime:cxx"):
            problems.append(f"unexpected component {ref}")
    return problems


def parse_overrides(values: list[str]) -> dict[str, Path]:
    result = {}
    for v in values:
        if "=" not in v:
            raise SystemExit(f"{NAME}: --dep-dir expects NAME=PATH, got {v!r}")
        name, path = v.split("=", 1)
        result[name] = Path(path)
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--out-dir", type=Path)
    parser.add_argument("--qt-dir", type=Path)
    parser.add_argument("--qt-components", default="", help="comma-separated Qt module and plugin names")
    parser.add_argument("--dep-dir", action="append", default=[], help="NAME=PATH source tree of a dependency")
    parser.add_argument("--check", type=Path, help="verify an existing SBOM instead of generating one")
    parser.add_argument("--repo", type=Path, default=REPO, help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    try:
        if args.check:
            problems = check(args.check, args.repo)
            for p in problems:
                print(f"{NAME}: {p}")
            print(f"{NAME}: {args.check}: {'OK' if not problems else f'{len(problems)} problem(s)'}")
            return 1 if problems else 0
        if args.out_dir is None:
            parser.error("--out-dir is required unless --check is given")
        qt = [c.strip() for c in args.qt_components.split(",") if c.strip()]
        sbom_path, notices_path = generate(args.build_dir, args.out_dir, args.qt_dir, qt,
                                           parse_overrides(args.dep_dir), args.repo)
        print(f"{NAME}: wrote {sbom_path} and {notices_path}")
        return 0
    except ReleaseError as e:
        print(f"{NAME}: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
