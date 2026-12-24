# ADR 0001: UI framework

## Status

Accepted as working decision 2026-12-24.

## Context

handuPHASE needs a professional desktop interface on Windows first and on Linux and macOS later:
dockable panels, full keyboard operation, per-monitor high-DPI scaling, fast redrawing of dense
views (timeline, mixer, waveforms, meters) and support for each operating system's accessibility
interface. The interface must be a client of a headless engine and must never make the audio
thread wait. The project licence is GPL-3.0-or-later, so every UI dependency must be usable
under it.

## Decision

- Use **Qt 6**, **LGPL-licensed modules only**, linked dynamically, in the UI process only.
- **Shell:** the conventional parts of the window (menus, toolbars, inspectors, browsers,
  preferences, keyboard shortcuts) use Qt Widgets, docked with Qt's built-in dock widgets. A third-party docking library under a compatible licence may be
  added if the built-in docking proves insufficient.
- **Dense views:** custom Qt Quick scene-graph items behind a project-owned render-list
  interface, so that the drawing back end can be replaced without touching view code. If the
  scene graph cannot meet the frame-time goals, the fallbacks are, in order, Qt's lower-level
  rendering interface and then a native swap chain inside a Qt window. The shell and
  accessibility stay in Qt either way.
- **Accessibility:** custom accessibility trees for the views that Qt cannot describe on its own
  (track list, transport, mixer), with an explicitly defined focus order across the Widgets and
  Qt Quick parts.
- **Module allow-list:** only the modules and plugins listed in
  [third-party.md](../third-party.md#qt-module-policy) may be linked or shipped. CI checks the
  CMake module list, the deployed files and Qt's own licence data against it.
- **Deployment:** a curated deployment step, never the deployment tool's default output. Qt
  libraries stay user-replaceable; no integrity or repair feature may lock out a Qt library the
  user has replaced. Qt's plugin search path is fixed by the installation and not taken from
  environment variables.
- **Layout persistence:** dock layouts are saved per screen configuration, with a fallback when a
  saved geometry cannot be restored at a different display scale.
- No other component uses Qt: the core libraries, the scanner, the plugin host and the
  command-line renderer are free of it.

## Consequences

- A mature shell and accessibility bridges on all three desktop operating systems are available
  from the start.
- The project carries LGPL compliance work: dynamic linking, licence texts, an About-box notice
  and the matching Qt source for each release.
- Two UI paradigms (Widgets and Qt Quick) live side by side, with a defined boundary between them.
- Qt's release and support policy affects the supported Windows versions (ADR 0011).
- Revisit if the dense views cannot meet their frame-time goals with any of the fallback back
  ends, if a required module stops being available under the LGPL, or if LGPL relinking turns out
  to conflict with release signing.
