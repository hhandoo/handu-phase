# Third-party dependencies

Third-party source code is not stored in this repository. CMake fetches each dependency from its
upstream repository at configure time (`cmake/Dependencies.cmake`), pinned to a full commit hash.
The tag in the table is for reference only; the commit hash is authoritative.

## Source dependencies

| CMake name | Upstream repository | Tag | Pinned commit | SPDX licence | Used for |
|---|---|---|---|---|---|
| `Catch2` | https://github.com/catchorg/Catch2.git | v3.16.1 | `08092139210881f01a34e60c5f2fd6afa0ea4024` | BSL-1.0 | unit tests (not shipped) |
| `nlohmann_json` | https://github.com/nlohmann/json.git | v3.12.0 | `55f93686c01528224f448c19128836e7df245f72` | MIT | project document reading and writing (`hp::project`) |
| `clap` | https://github.com/free-audio/clap.git | 1.2.11 | `e0657772aac32bb40ab383d9bc2e342ee77aab6a` | MIT | plugin interface headers |

### How they are consumed

| CMake name | Mechanism | Linked into | Shipped |
|---|---|---|---|
| `Catch2` | `FetchContent_MakeAvailable` when `HP_BUILD_TESTS` is on; built as a static library | test executables only | no |
| `nlohmann_json` | declared with `FetchContent_Declare`; made available by `hp_project` through `hp_require_dependency(nlohmann_json)`; header-only | `hp_project` and everything that links it | compiled into handuPHASE binaries |
| `clap` | declared with `FetchContent_Declare`; made available through `hp_require_dependency(clap)`, which uses the headers only and defines its own `clap` interface target (the upstream CMake project is not run) | `hp_plugin_clap`, `hp-scanner` and the test plugins | compiled into handuPHASE binaries |

All three are added with `SYSTEM` and `EXCLUDE_FROM_ALL`, so their headers do not trigger
handuPHASE warnings and none of their own targets are built unless something uses them.

### How the pins are verified

Every source tree is checked against its pin when it is made available
(`cmake/HpDependencyPins.cmake`): it must be the root of a git checkout whose `HEAD` is the pinned
commit, with a clean working tree (no modified, staged or untracked files; files matched by the
dependency's own `.gitignore` are allowed). A wrong commit or a dirty tree stops the configure
step. This applies to clones that FetchContent makes and to local copies given through
`FETCHCONTENT_SOURCE_DIR_<NAME>`; a local copy that is not a git checkout only gives a warning.

Setting `HP_FETCH_ALL_DEPENDENCIES=ON` makes every declared dependency available, including those
no target uses yet, and turns a local copy that cannot be verified into an error. The
`dependencies` job in CI configures with it ON (fetching from upstream), so every pin in the
table above is resolved and verified on every run.

For offline builds, see [building.md](building.md#offline-builds).

## Rules for dependencies

- Pin by full 40-character commit hash; never by branch or tag alone.
- Do not copy third-party source files into this repository.
- Record the SPDX licence expression here and keep the upstream licence text with any binary
  distribution.
- Only licences compatible with `GPL-3.0-or-later` are accepted. GPL-2.0-only code, code without
  a known licence, and anything with terms that add restrictions to the GPL are not accepted.
- The OS-free core libraries take no copyleft-only dependencies (ADR 0010), and every header they
  include from a dependency is on the reviewed list in `tools/ci/check_osfree.py` (currently
  `nlohmann/json.hpp` and `nlohmann/json_fwd.hpp`).
- A new dependency, or a new pin for an existing one, is a reviewed change that updates this page
  and `cmake/Dependencies.cmake` together.

## Qt module policy

Qt is used only by the UI application (`src/ui`, built with `HP_BUILD_UI=ON`; ADR 0001). It comes
from the prebuilt Qt 6 packages of a pinned version (6.12.1 for M2: the local builds and the
`windows-ui` CI job, which installs it with `tools/ci/fetch_qt.py` from the archives pinned by
SHA-256 in `tools/ci/qt-6.12.1-msvc2022_64.json`), is
linked dynamically, and is never part of the core libraries, the scanner or the command-line
tools. handuPHASE uses Qt under its `LGPL-3.0-only` licence option. Qt is not fetched by CMake
and is not in the source dependency table above.

**Modules the UI uses today:** Core, Gui, Widgets and Quick (with Qml, QmlMeta, QmlModels and
QmlWorkerScript, and OpenGL and Network, which Quick loads), plus Test for the UI tests only. The
plug-ins used are the Windows and offscreen platform plug-ins and the Windows style plug-in. No
QML file is loaded and no QML import folder is used: the dense view is a C++ scene-graph item.

**Allowed modules:**

- Core, Gui, Widgets, Svg
- Qml, together with the internal libraries it needs at load time (QmlMeta, QmlModels,
  QmlWorkerScript)
- Quick, QuickWidgets (to host Qt Quick views in the Widgets shell)
- QuickControls2 with the Basic style and its implementation libraries, and QuickTemplates2
- OpenGL and Network, only as load-time dependencies of Qml and Quick; handuPHASE code does not use
  them directly (the update check uses the operating system's network stack, ADR 0012)
- QuickShapes only if a later decision adds it

**Allowed plugins:** the Windows platform plugin, the Windows style plugin, the GIF, ICO, JPEG and
SVG image-format plugins, the SVG icon engine, and the QML import folders of the allowed modules.

**Forbidden (a CI failure if linked or deployed):**

- any module, plugin or data package whose every licence option is GPL-only or commercial-only;
- Quick 3D, Charts, Graphs, Quick Timeline, Virtual Keyboard, Canvas Painter, Multimedia and
  Insight Tracker;
- all QML debugging and profiling plugins;
- the QML ahead-of-time compiler as a linked or shipped component;
- the OpenSSL TLS back end (no Qt TLS back end is needed);
- the software OpenGL renderer and shader-compiler libraries that deployment tools add by default;
- static linking of any Qt library.

**How the policy is checked:**

- Configure time (M2.5): `cmake/HpQt.cmake` checks the `find_package(Qt6 COMPONENTS ...)` list
  against the allowed modules and stops the configure step for any other module.
- Imports (M2.5): `check_osfree.py --ui-binary` (CI job `windows-ui`) fails if `handuphase.exe` or
  the UI test binary imports a library other than the C and C++ run-time, the platform libraries
  and the allowed Qt modules (OpenGL and Network may not be imported directly).
- Deployment (M2.6): `tools/release/deploy.py` runs `windeployqt` with the options in
  `tools/release/deploy-allowlist.json` and refuses every file that is not on that list or matches
  a forbidden pattern. `tools/release/sbom.py` reads Qt's own licence data (the installation's
  `sbom/*.cdx.json` files) for every deployed Qt module and plugin: a package is allowed if it
  offers an `LGPL-3.0-only` or a permissive option, denied if every option is GPL-only or
  commercial-only, and flagged for review if its licence data is missing. The release dry run
  ([release.md](release.md)) runs both on the real `handuphase.exe`.

**LGPL duties for releases:**

- **Dynamic linking.** Every Qt library is a separate DLL next to the executable; no Qt library is
  linked statically. The executable uses its own `main` entry point (`/ENTRY:mainCRTStartup`), so
  Qt's static entry-point library is not linked either.
- **Replaceable libraries (relinking).** A user can replace the Qt DLLs with their own build of the
  same Qt version (or a binary-compatible later 6.x build) without relinking handuPHASE, because
  only the public, dynamically exported Qt interface is used. The DLL search is restricted to the
  application folder and the system folder, so a replacement goes into the application folder.
  No integrity or repair feature may refuse or undo such a replacement. The object files are not
  needed for this, but the complete corresponding source of handuPHASE is available under the
  GPL, which also allows relinking against a modified Qt.
- **Notices.** The release step (M2.6, `tools/release/sbom.py`) generates `NOTICES.txt` with the
  licence texts (LGPL-3.0, GPL-3.0 and the Qt notice, plus every other component); the package has
  it next to `handuphase.exe`. The UI's Help menu shows an About box (licence of handuPHASE, Qt
  version, the LGPL statement and where the notices come from, with a button to the licence page)
  and a display-only licence page that reads that file (or `share/handuphase/NOTICES.txt`, or a
  copy embedded at build time with `HP_NOTICES_FILE`), and shows a placeholder that says so when
  none exists. The release dry run checks that the packaged application shows the generated file
  byte for byte.
- **Source.** The exact Qt sources used for a release are published next to it.
