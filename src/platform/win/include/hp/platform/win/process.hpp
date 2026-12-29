// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_platform_win: helper processes (ADR 0005 item 1, ADR 0013 rule 6).
//
//   quote_argument(), build_command_line()  the one quoting helper for command lines; the result
//       splits back into the same arguments with the rules of CommandLineToArgvW and of the C
//       run-time start-up code
//   WinScannerLauncher  starts hp-scanner.exe suspended, places it in a job object (killed when
//       the job handle closes, one process only, a memory limit, no error dialogs), connects it
//       with two anonymous pipes whose child ends are the only handles it inherits, gives it an
//       explicit working directory and no standard handles, and then lets it run
//
// This header includes no Windows headers.

#pragma once

#include "hp/scan/scanner.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace hp::platform::win {

/// Quotes one argument. Throws std::invalid_argument if it contains a NUL character.
[[nodiscard]] std::wstring quote_argument(std::wstring_view argument);
/// Joins quoted arguments with single spaces.
[[nodiscard]] std::wstring build_command_line(std::span<const std::wstring> arguments);

/// Folder of the running executable.
[[nodiscard]] std::filesystem::path executable_directory();
/// The Windows system folder (normally C:\Windows\System32).
[[nodiscard]] std::filesystem::path system_directory();

/// Exit status the launcher uses when it kills a scanner.
inline constexpr std::uint32_t kKilledExitCode = 0x4B494C4Cu;

struct ScannerLaunchOptions {
    std::filesystem::path executable;        ///< absolute path of hp-scanner.exe
    std::filesystem::path working_directory; ///< empty: the system folder
    /// Replaces PATH in the scanner's environment (used by tests); nullopt keeps the parent's.
    std::optional<std::wstring> path_variable;
    std::uint64_t memory_limit_bytes = std::uint64_t{4} << 30;
    std::uint32_t heartbeat_ms = 250;
};

class WinScannerLauncher final : public scan::IScannerLauncher {
public:
    explicit WinScannerLauncher(ScannerLaunchOptions options) : options_(std::move(options)) {}
    std::unique_ptr<scan::IScannerChannel> launch(std::string& error) override;

private:
    ScannerLaunchOptions options_;
};

} // namespace hp::platform::win
