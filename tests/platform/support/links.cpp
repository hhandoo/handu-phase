// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "links.hpp"

#include "hp/platform/bundle_fs.hpp"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <vector>

#ifdef _WIN32
#include <windows.h>

#include <winioctl.h>
#else
#include <unistd.h>
#endif

namespace hp::test {

namespace fs = std::filesystem;

namespace {

/// Refuses to create a link outside the system's temporary folder.
void require_scratch(const fs::path& p) {
    const fs::path temp = fs::weakly_canonical(fs::temp_directory_path());
    const fs::path parent = fs::weakly_canonical(p.parent_path());
    const auto rel = parent.lexically_relative(temp);
    if (rel.empty() || rel.native().empty() || *rel.begin() == "..") {
        throw std::runtime_error("refusing to create a link outside the temporary folder");
    }
}

#ifdef _WIN32
bool make_junction(const fs::path& link, const fs::path& target, std::string& why) {
    if (!CreateDirectoryW(link.c_str(), nullptr)) {
        why = "CreateDirectoryW failed: " + std::to_string(GetLastError());
        return false;
    }
    HANDLE h = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        why = "open junction folder failed: " + std::to_string(GetLastError());
        RemoveDirectoryW(link.c_str());
        return false;
    }
    const std::wstring abs = fs::absolute(target).wstring();
    const std::wstring substitute = L"\\??\\" + abs;
    const std::wstring print = abs;
    // REPARSE_DATA_BUFFER (mount point form), laid out by hand: the type is not in the
    // user-mode headers.
    const std::size_t sub_bytes = substitute.size() * sizeof(wchar_t);
    const std::size_t print_bytes = print.size() * sizeof(wchar_t);
    const std::size_t path_bytes = sub_bytes + sizeof(wchar_t) + print_bytes + sizeof(wchar_t);
    const std::size_t data_len = 8 + path_bytes;
    std::vector<unsigned char> buf(8 + data_len, 0);
    auto put32 = [&](std::size_t at, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            buf[at + static_cast<std::size_t>(i)] = static_cast<unsigned char>(v >> (8 * i));
        }
    };
    auto put16 = [&](std::size_t at, std::size_t v) {
        buf[at] = static_cast<unsigned char>(v & 0xFF);
        buf[at + 1] = static_cast<unsigned char>((v >> 8) & 0xFF);
    };
    put32(0, IO_REPARSE_TAG_MOUNT_POINT);
    put16(4, data_len);
    put16(8, 0);                               // SubstituteNameOffset
    put16(10, sub_bytes);                      // SubstituteNameLength
    put16(12, sub_bytes + sizeof(wchar_t));    // PrintNameOffset
    put16(14, print_bytes);                    // PrintNameLength
    std::memcpy(buf.data() + 16, substitute.data(), sub_bytes);
    std::memcpy(buf.data() + 16 + sub_bytes + sizeof(wchar_t), print.data(), print_bytes);
    DWORD returned = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf.data(), static_cast<DWORD>(buf.size()), nullptr,
                                    0, &returned, nullptr);
    const DWORD err = GetLastError();
    CloseHandle(h);
    if (!ok) {
        why = "FSCTL_SET_REPARSE_POINT failed: " + std::to_string(err);
        RemoveDirectoryW(link.c_str());
        return false;
    }
    return true;
}
#endif

} // namespace

fs::path make_scratch_folder(const std::string& tag) {
    const fs::path base = fs::temp_directory_path();
    for (int attempt = 0; attempt < 16; ++attempt) {
        char hex[17];
        const std::uint64_t r = hp::platform::random_u64();
        for (int i = 0; i < 16; ++i) {
            hex[i] = "0123456789abcdef"[(r >> (60 - 4 * i)) & 0xF];
        }
        hex[16] = '\0';
        const fs::path p = base / ("hp-" + tag + "-" + hex);
        std::error_code ec;
        if (fs::create_directory(p, ec)) {
            return p;
        }
    }
    throw std::runtime_error("cannot create a scratch folder");
}

void remove_scratch_folder(const fs::path& folder) {
    std::error_code ec;
    // Remove links first, without following them, then everything else.
    std::vector<fs::path> links;
    for (auto it = fs::recursive_directory_iterator(folder, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto st = it->symlink_status(ec);
        bool is_link = fs::is_symlink(st);
#ifdef _WIN32
        const DWORD attrs = GetFileAttributesW(it->path().c_str());
        is_link = is_link || (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0);
#endif
        if (is_link) {
            links.push_back(it->path());
            it.disable_recursion_pending();
        }
    }
    for (const fs::path& l : links) {
#ifdef _WIN32
        if (!RemoveDirectoryW(l.c_str())) {
            DeleteFileW(l.c_str());
        }
#else
        ::unlink(l.c_str());
#endif
    }
    fs::remove_all(folder, ec);
}

bool make_link(LinkKind kind, const fs::path& link, const fs::path& target, std::string& why) {
    require_scratch(link);
    require_scratch(target);
#ifdef _WIN32
    switch (kind) {
    case LinkKind::junction:
        return make_junction(link, target, why);
    case LinkKind::dir_symlink:
    case LinkKind::file_symlink: {
        DWORD flags = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
        if (kind == LinkKind::dir_symlink) {
            flags |= SYMBOLIC_LINK_FLAG_DIRECTORY;
        }
        if (!CreateSymbolicLinkW(link.c_str(), fs::absolute(target).c_str(), flags)) {
            why = "symbolic links need developer mode or a privilege (error " + std::to_string(GetLastError()) + ")";
            return false;
        }
        return true;
    }
    case LinkKind::hard_link:
        if (!CreateHardLinkW(link.c_str(), target.c_str(), nullptr)) {
            why = "CreateHardLinkW failed: " + std::to_string(GetLastError());
            return false;
        }
        return true;
    }
    return false;
#else
    int rc = 0;
    switch (kind) {
    case LinkKind::junction:
    case LinkKind::dir_symlink:
    case LinkKind::file_symlink:
        rc = ::symlink(fs::absolute(target).c_str(), link.c_str());
        break;
    case LinkKind::hard_link:
        rc = ::link(target.c_str(), link.c_str());
        break;
    }
    if (rc != 0) {
        why = "link creation failed";
        return false;
    }
    return true;
#endif
}

void write_text(const fs::path& p, const std::string& text) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::string read_text(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::string data;
    if (in.seekg(0, std::ios::end)) {
        const auto size = static_cast<std::streamoff>(in.tellg());
        if (size > 0) {
            data.resize(static_cast<std::size_t>(size));
            in.seekg(0, std::ios::beg);
            in.read(data.data(), static_cast<std::streamsize>(size));
            data.resize(static_cast<std::size_t>(in.gcount()));
        }
    }
    return data;
}

} // namespace hp::test
