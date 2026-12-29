// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Accessible interfaces for the controls whose values Qt cannot describe on its own: the volume
// fader (value in decibels) and the transport position display (value as time). Every other
// control uses Qt's standard interfaces with an explicit accessible name.

#pragma once

namespace hp::ui {

/// Installs the factory (once per process; later calls do nothing).
void install_accessibility();

} // namespace hp::ui
