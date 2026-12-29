// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/scan/wire.hpp"

#include "hp/plugin_api/types.hpp"

namespace hp::scan {

bool WireReader::str(std::string& out, std::size_t max_bytes) {
    std::uint32_t size = 0;
    if (!u32(size)) {
        return false;
    }
    if (size > max_bytes || !need(size)) {
        ok_ = false;
        return false;
    }
    const auto* text = reinterpret_cast<const char*>(data_.data() + pos_);
    if (!plugin::is_valid_utf8(text, size)) {
        ok_ = false;
        return false;
    }
    out.assign(text, size);
    pos_ += size;
    return true;
}

} // namespace hp::scan
