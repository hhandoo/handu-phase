// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/project/file_system.hpp"

#include "hp/project/encoding.hpp"

#include <array>

namespace hp::project {

std::string_view fs_error_name(FsError e) noexcept {
    switch (e) {
    case FsError::none: return "none";
    case FsError::invalid_path: return "invalid_path";
    case FsError::not_found: return "not_found";
    case FsError::exists: return "exists";
    case FsError::link: return "link";
    case FsError::not_a_file: return "not_a_file";
    case FsError::not_a_folder: return "not_a_folder";
    case FsError::outside: return "outside";
    case FsError::too_large: return "too_large";
    case FsError::access_denied: return "access_denied";
    case FsError::no_space: return "no_space";
    case FsError::io: return "io";
    }
    return "unknown";
}

bool is_temp_name_for(std::string_view name, std::string_view target) noexcept {
    if (name.size() != target.size() + kTempInfix.size() + 16) {
        return false;
    }
    if (name.substr(0, target.size()) != target ||
        name.substr(target.size(), kTempInfix.size()) != kTempInfix) {
        return false;
    }
    return is_lower_hex(name.substr(target.size() + kTempInfix.size()), 16);
}

bool is_temp_name(std::string_view name) noexcept {
    const std::size_t at = name.rfind(kTempInfix);
    if (at == std::string_view::npos || at == 0) {
        return false;
    }
    return is_temp_name_for(name, name.substr(0, at));
}

std::string temp_name_for(std::string_view target, std::uint64_t random_bits) {
    std::array<std::uint8_t, 8> bytes{};
    for (std::size_t i = 0; i < 8; ++i) {
        bytes[i] = static_cast<std::uint8_t>(random_bits >> (56 - 8 * i));
    }
    std::string name(target);
    name.append(kTempInfix);
    name.append(to_hex(bytes));
    return name;
}

} // namespace hp::project
