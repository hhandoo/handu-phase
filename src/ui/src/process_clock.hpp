// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Process facts the UI needs from the operating system: the time since the process was created
// (for the cold-start measurement) and the folder of the executable.

#pragma once

#include <QString>

namespace hp::ui {

/// Milliseconds since the process was created (system wall clock; may be off by the clock's
/// resolution). Returns a negative value if the creation time is not available.
[[nodiscard]] double process_uptime_ms() noexcept;

/// Folder of the running executable, available before the application object exists. Empty on
/// failure.
[[nodiscard]] QString executable_dir();

} // namespace hp::ui
