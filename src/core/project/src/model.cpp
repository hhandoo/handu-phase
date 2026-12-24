// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/project/model.hpp"

#include "hp/project/encoding.hpp"
#include "hp/project/limits.hpp"
#include "hp/project/sha256.hpp"

namespace hp::project {

bool is_valid_entity_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 64) {
        return false;
    }
    for (const char c : id) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::string state_file_path(std::string_view sha256) {
    std::string path = "state/";
    path.append(sha256);
    path.append(".bin");
    return path;
}

void assign_plugin_state(PluginState& state, std::string_view bytes) {
    state.ext = Json::object();
    state.size = bytes.size();
    if (bytes.empty()) {
        state.storage = StateStorage::none;
        state.sha256.clear();
        state.base64.clear();
        return;
    }
    state.sha256 = sha256_hex(bytes);
    if (bytes.size() <= product_maxima().inline_state_bytes) {
        state.storage = StateStorage::inline_base64;
        state.base64 = base64_encode(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    } else {
        state.storage = StateStorage::file;
        state.base64.clear();
    }
}

} // namespace hp::project
