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

Qt is not used yet. When the UI is added it comes from prebuilt Qt 6 binaries of a pinned version,
linked dynamically and used only by the UI application (ADR 0001). handuPHASE uses Qt under its
`LGPL-3.0-only` licence option.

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

**How the policy is checked:** the gate reads Qt's own licence data (its SBOM files) and the list of
deployed files. A shipped package is allowed if it offers an `LGPL-3.0-only` or a permissive
option, denied if every option is GPL-only or commercial-only, and flagged for review if its
licence data is missing. Any deployed file that is not on the allowed list fails the check. The
CMake `find_package(Qt6 COMPONENTS ...)` list is checked against the allowed modules.

The deployment part of this gate exists: `tools/release/deploy.py` runs `windeployqt` with the
options in `tools/release/deploy-allowlist.json`, refuses every file that is not on that list or
matches a forbidden pattern, and `tools/release/sbom.py` applies the licence rule above to every
deployed Qt module and plugin using the installation's `sbom/*.cdx.json` files. The release dry run
exercises both with a small Qt stand-in program while the UI is not in the build
([release.md](release.md)). The `find_package` check is added together with the UI.

**LGPL duties for releases:** Qt libraries stay replaceable by the user; the LGPL and GPL texts and
a Qt notice ship with the application and appear in the About box; the exact Qt sources used for
a release are published next to it.
