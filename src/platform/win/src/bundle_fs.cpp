// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Windows implementation of the project file-system layer (hp::project::IBundleFileSystem).
//
// Path handling. Every path is first checked with hp::project::validate_bundle_path(), which
// rejects "..", drive letters, '\\', ':', device names, short-name aliases and trailing dots or
// spaces. Paths are then built under the project folder's final path in "\\?\" form (no Win32
// path rewriting) as UTF-16, never through the ANSI code page.
//
// Link handling. Each folder on the way to the target is opened with
// FILE_FLAG_OPEN_REPARSE_POINT and refused if it is a reparse point (symbolic link, junction,
// mount point or any other kind). The handles are kept open, without FILE_SHARE_DELETE, until
// the operation ends, so none of those folders can be renamed or replaced by a link while it
// runs. The final path of the target's folder is compared with the expected path as a last
// check that the operation stays inside the project folder. Targets are opened with
// FILE_FLAG_OPEN_REPARSE_POINT as well and refused if they are reparse points.
//
// Writes. Content is never written into an existing file. write_atomic() is AtomicFile: a new
// temporary file (CREATE_NEW, random name) in the target's folder, written, flushed with
// FlushFileBuffers, closed and moved over the target with MoveFileExW(MOVEFILE_REPLACE_EXISTING
// | MOVEFILE_WRITE_THROUGH). A hard link at the target is replaced as a name; the data it
// shares with another name is never modified.

#include "hp/platform/bundle_fs.hpp"

#include "hp/project/bundle_path.hpp"

#include <windows.h>

#include <bcrypt.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace hp::platform {

using project::DirEntry;
using project::EntryKind;
using project::FsError;
using project::FsStatus;

namespace {

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) noexcept : h_(h) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& o) noexcept : h_(std::exchange(o.h_, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& o) noexcept {
        if (this != &o) {
            reset();
            h_ = std::exchange(o.h_, INVALID_HANDLE_VALUE);
        }
        return *this;
    }
    [[nodiscard]] bool valid() const noexcept { return h_ != INVALID_HANDLE_VALUE && h_ != nullptr; }
    [[nodiscard]] HANDLE get() const noexcept { return h_; }
    void reset() noexcept {
        if (valid()) {
            CloseHandle(h_);
        }
        h_ = INVALID_HANDLE_VALUE;
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
};

FsStatus from_win32(DWORD code, std::string what = {}) {
    FsError e = FsError::io;
    switch (code) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
        e = FsError::not_found;
        break;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        e = FsError::exists;
        break;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
    case ERROR_WRITE_PROTECT:
        e = FsError::access_denied;
        break;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        e = FsError::no_space;
        break;
    case ERROR_CANT_ACCESS_FILE:
    case ERROR_CANT_RESOLVE_FILENAME:
    case ERROR_STOPPED_ON_SYMLINK:
        e = FsError::link;
        break;
    case ERROR_DIRECTORY:
        e = FsError::not_a_folder;
        break;
    default:
        break;
    }
    return FsStatus::failure(e, code, std::move(what));
}

FsStatus last_error(std::string what = {}) {
    return from_win32(GetLastError(), std::move(what));
}

bool to_wide(std::string_view utf8, std::wstring& out) {
    out.clear();
    if (utf8.empty()) {
        return true;
    }
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                      static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) {
        return false;
    }
    out.resize(static_cast<std::size_t>(n));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()),
                               out.data(), n) == n;
}

bool to_utf8(const wchar_t* w, std::size_t len, std::string& out) {
    out.clear();
    if (len == 0) {
        return true;
    }
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, static_cast<int>(len), nullptr, 0,
                                      nullptr, nullptr);
    if (n <= 0) {
        return false;
    }
    out.resize(static_cast<std::size_t>(n));
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, static_cast<int>(len), out.data(), n, nullptr,
                               nullptr) == n;
}

bool final_path(HANDLE h, std::wstring& out) {
    std::wstring buf(512, L'\0');
    for (int attempt = 0; attempt < 4; ++attempt) {
        const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), static_cast<DWORD>(buf.size()),
                                                  FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0) {
            return false;
        }
        if (n < buf.size()) {
            buf.resize(n);
            out = std::move(buf);
            return true;
        }
        buf.assign(static_cast<std::size_t>(n) + 1, L'\0');
    }
    return false;
}

bool same_path(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()),
                                TRUE) == CSTR_EQUAL;
}

struct Info {
    DWORD attributes = 0;
    std::uint64_t size = 0;
    DWORD links = 1;
    DWORD type = FILE_TYPE_UNKNOWN;
};

bool query(HANDLE h, Info& info) {
    BY_HANDLE_FILE_INFORMATION bhi{};
    if (!GetFileInformationByHandle(h, &bhi)) {
        return false;
    }
    info.attributes = bhi.dwFileAttributes;
    info.size = (std::uint64_t{bhi.nFileSizeHigh} << 32) | bhi.nFileSizeLow;
    info.links = bhi.nNumberOfLinks;
    info.type = GetFileType(h);
    return true;
}

EntryKind kind_of(DWORD attributes) noexcept {
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return EntryKind::link;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return EntryKind::folder;
    }
    if ((attributes & (FILE_ATTRIBUTE_DEVICE)) != 0) {
        return EntryKind::other;
    }
    return EntryKind::file;
}

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
constexpr DWORD kShareNoDelete = FILE_SHARE_READ | FILE_SHARE_WRITE;

/// AtomicFile: writes a new temporary file next to the target and moves it over the target.
class AtomicFile {
public:
    AtomicFile() = default;
    ~AtomicFile() { abort(); }
    AtomicFile(const AtomicFile&) = delete;
    AtomicFile& operator=(const AtomicFile&) = delete;
    AtomicFile(AtomicFile&&) = delete;
    AtomicFile& operator=(AtomicFile&&) = delete;

    /// Creates the temporary file in `folder` (a full "\\?\" path) for target name `target`.
    FsStatus begin(const std::wstring& folder, std::string_view target) {
        for (int attempt = 0; attempt < 16; ++attempt) {
            const std::string name = project::temp_name_for(target, random_u64());
            std::wstring wname;
            if (!to_wide(name, wname)) {
                return FsStatus::failure(FsError::invalid_path, 0, name);
            }
            std::wstring path = folder + L"\\" + wname;
            // CREATE_NEW fails if anything, including a link, already has the name.
            HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                const DWORD code = GetLastError();
                if (code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS) {
                    continue;
                }
                return from_win32(code, "create temporary file");
            }
            file_ = Handle(h);
            path_ = std::move(path);
            return FsStatus::success();
        }
        return FsStatus::failure(FsError::exists, 0, "no free temporary name");
    }

    FsStatus write(std::string_view data) {
        const char* p = data.data();
        std::size_t left = data.size();
        while (left > 0) {
            const DWORD chunk = left > (1u << 30) ? (1u << 30) : static_cast<DWORD>(left);
            DWORD written = 0;
            if (!WriteFile(file_.get(), p, chunk, &written, nullptr)) {
                return last_error("write temporary file");
            }
            if (written == 0) {
                return FsStatus::failure(FsError::io, 0, "write made no progress");
            }
            p += written;
            left -= written;
        }
        return FsStatus::success();
    }

    /// Flushes, closes and renames over `target` (a full path). On failure the temporary file
    /// is removed.
    FsStatus commit(const std::wstring& target) {
        if (!FlushFileBuffers(file_.get())) {
            return last_error("flush temporary file");
        }
        file_.reset();
        if (!MoveFileExW(path_.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return last_error("replace target");
        }
        path_.clear();
        return FsStatus::success();
    }

    void abort() noexcept {
        file_.reset();
        if (!path_.empty()) {
            DeleteFileW(path_.c_str());
            path_.clear();
        }
    }

private:
    Handle file_;
    std::wstring path_;
};

class WinBundleFileSystem final : public project::IBundleFileSystem {
public:
    WinBundleFileSystem(Handle root, std::wstring root_path) noexcept
        : root_(std::move(root)), root_path_(std::move(root_path)) {}

    FsStatus read_file(std::string_view path, std::uint64_t max_bytes, std::string& out) override {
        out.clear();
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        Handle h(CreateFileW(r.full.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!h.valid()) {
            return last_error("open for reading");
        }
        Info info;
        if (!query(h.get(), info)) {
            return last_error("query file");
        }
        if (kind_of(info.attributes) == EntryKind::link) {
            return FsStatus::failure(FsError::link, 0, std::string(path));
        }
        if (kind_of(info.attributes) != EntryKind::file || info.type != FILE_TYPE_DISK) {
            return FsStatus::failure(FsError::not_a_file, 0, std::string(path));
        }
        if (info.size > max_bytes) {
            return FsStatus::failure(FsError::too_large, 0, std::string(path));
        }
        out.resize(static_cast<std::size_t>(info.size));
        std::size_t done = 0;
        while (done < out.size()) {
            const std::size_t left = out.size() - done;
            const DWORD chunk = left > (1u << 30) ? (1u << 30) : static_cast<DWORD>(left);
            DWORD got = 0;
            if (!ReadFile(h.get(), out.data() + done, chunk, &got, nullptr)) {
                out.clear();
                return last_error("read");
            }
            if (got == 0) {
                break; // the file shrank while it was read
            }
            done += got;
        }
        if (done != out.size()) {
            out.clear();
            return FsStatus::failure(FsError::io, 0, "file changed size while it was read");
        }
        return FsStatus::success();
    }

    FsStatus write_atomic(std::string_view path, std::string_view data) override {
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        DirEntry existing;
        st = stat_resolved(r, existing);
        if (st.ok() && existing.kind != EntryKind::file) {
            return FsStatus::failure(existing.kind == EntryKind::link ? FsError::link : FsError::not_a_file, 0,
                                     std::string(path));
        }
        if (!st.ok() && st.error != FsError::not_found) {
            return st;
        }
        AtomicFile file;
        st = file.begin(r.folder, r.leaf);
        if (!st.ok()) {
            return st;
        }
        st = file.write(data);
        if (!st.ok()) {
            return st;
        }
        return file.commit(r.full);
    }

    FsStatus create_exclusive(std::string_view path, std::string_view data) override {
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        Handle h(CreateFileW(r.full.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!h.valid()) {
            return last_error("create");
        }
        const char* p = data.data();
        std::size_t left = data.size();
        bool ok = true;
        while (ok && left > 0) {
            const DWORD chunk = left > (1u << 30) ? (1u << 30) : static_cast<DWORD>(left);
            DWORD written = 0;
            ok = WriteFile(h.get(), p, chunk, &written, nullptr) && written != 0;
            p += written;
            left -= written;
        }
        if (!ok || !FlushFileBuffers(h.get())) {
            st = last_error("write");
            FILE_DISPOSITION_INFO del{TRUE};
            SetFileInformationByHandle(h.get(), FileDispositionInfo, &del, sizeof(del));
            return st;
        }
        return FsStatus::success();
    }

    FsStatus create_folder(std::string_view path) override {
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        if (!CreateDirectoryW(r.full.c_str(), nullptr)) {
            const DWORD code = GetLastError();
            if (code != ERROR_ALREADY_EXISTS) {
                return from_win32(code, "create folder");
            }
        }
        DirEntry e;
        st = stat_resolved(r, e);
        if (!st.ok()) {
            return st;
        }
        if (e.kind == EntryKind::link) {
            return FsStatus::failure(FsError::link, 0, std::string(path));
        }
        if (e.kind != EntryKind::folder) {
            return FsStatus::failure(FsError::not_a_folder, 0, std::string(path));
        }
        return FsStatus::success();
    }

    FsStatus list(std::string_view path, std::vector<DirEntry>& out) override {
        out.clear();
        Handle dir;
        std::vector<Handle> chain;
        if (path.empty()) {
            // The project folder itself: a second handle so that the listing position of the
            // kept handle is never shared between threads.
            dir = Handle(CreateFileW(root_path_.c_str(), FILE_LIST_DIRECTORY | SYNCHRONIZE, kShareNoDelete,
                                     nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                     nullptr));
            if (!dir.valid()) {
                return last_error("open project folder");
            }
        } else {
            if (project::validate_bundle_path(path) != project::PathError::none) {
                return FsStatus::failure(FsError::invalid_path, 0, std::string(path));
            }
            const auto parts = project::split_bundle_path(path);
            std::wstring folder;
            FsStatus st = open_chain(parts, parts.size(), chain, folder);
            if (!st.ok()) {
                return st;
            }
            dir = std::move(chain.back());
            chain.pop_back();
        }
        alignas(8) std::array<unsigned char, 64 * 1024> buffer{};
        bool first = true;
        while (true) {
            const FILE_INFO_BY_HANDLE_CLASS cls = first ? FileFullDirectoryRestartInfo : FileFullDirectoryInfo;
            first = false;
            if (!GetFileInformationByHandleEx(dir.get(), cls, buffer.data(), static_cast<DWORD>(buffer.size()))) {
                const DWORD code = GetLastError();
                if (code == ERROR_NO_MORE_FILES) {
                    break;
                }
                return from_win32(code, "list folder");
            }
            std::size_t offset = 0;
            while (true) {
                FILE_FULL_DIR_INFO info;
                std::memcpy(&info, buffer.data() + offset, offsetof(FILE_FULL_DIR_INFO, FileName));
                const auto* name = reinterpret_cast<const wchar_t*>(buffer.data() + offset +
                                                                     offsetof(FILE_FULL_DIR_INFO, FileName));
                const std::size_t len = info.FileNameLength / sizeof(wchar_t);
                const bool dot = (len == 1 && name[0] == L'.') || (len == 2 && name[0] == L'.' && name[1] == L'.');
                DirEntry e;
                if (!dot && to_utf8(name, len, e.name)) {
                    e.kind = kind_of(info.FileAttributes);
                    e.size = e.kind == EntryKind::file ? static_cast<std::uint64_t>(info.EndOfFile.QuadPart) : 0;
                    out.push_back(std::move(e));
                }
                if (info.NextEntryOffset == 0) {
                    break;
                }
                offset += info.NextEntryOffset;
            }
        }
        return FsStatus::success();
    }

    FsStatus stat(std::string_view path, DirEntry& out) override {
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        return stat_resolved(r, out);
    }

    FsStatus remove_file(std::string_view path) override {
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        Handle h(CreateFileW(r.full.c_str(), DELETE | FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!h.valid()) {
            return last_error("open for removal");
        }
        Info info;
        if (!query(h.get(), info)) {
            return last_error("query file");
        }
        if (kind_of(info.attributes) == EntryKind::folder) {
            return FsStatus::failure(FsError::not_a_file, 0, std::string(path));
        }
        // Removes the file, or the link itself (never a link's target).
        FILE_DISPOSITION_INFO del{TRUE};
        if (!SetFileInformationByHandle(h.get(), FileDispositionInfo, &del, sizeof(del))) {
            return last_error("remove");
        }
        return FsStatus::success();
    }

    FsStatus rename(std::string_view from, std::string_view to, bool replace) override {
        Resolved a;
        FsStatus st = resolve(from, a);
        if (!st.ok()) {
            return st;
        }
        Resolved b;
        st = resolve(to, b);
        if (!st.ok()) {
            return st;
        }
        DirEntry src;
        st = stat_resolved(a, src);
        if (!st.ok()) {
            return st;
        }
        if (src.kind != EntryKind::file) {
            return FsStatus::failure(src.kind == EntryKind::link ? FsError::link : FsError::not_a_file, 0,
                                     std::string(from));
        }
        DirEntry dst;
        st = stat_resolved(b, dst);
        if (st.ok()) {
            if (!replace) {
                return FsStatus::failure(FsError::exists, 0, std::string(to));
            }
            if (dst.kind != EntryKind::file) {
                return FsStatus::failure(dst.kind == EntryKind::link ? FsError::link : FsError::not_a_file, 0,
                                         std::string(to));
            }
        } else if (st.error != FsError::not_found) {
            return st;
        }
        const DWORD flags = (replace ? MOVEFILE_REPLACE_EXISTING : 0u) | MOVEFILE_WRITE_THROUGH;
        if (!MoveFileExW(a.full.c_str(), b.full.c_str(), flags)) {
            return last_error("rename");
        }
        return FsStatus::success();
    }

private:
    /// A validated path: handles on every folder above the target (kept open so the folders
    /// cannot be swapped), the target folder's full path and the target's full path.
    struct Resolved {
        std::vector<Handle> chain;
        std::wstring folder;
        std::wstring full;
        std::string leaf;
    };

    /// Opens components [0, count) of `parts` as real folders below the project folder.
    FsStatus open_chain(const std::vector<std::string_view>& parts, std::size_t count, std::vector<Handle>& chain,
                        std::wstring& folder) const {
        folder = root_path_;
        std::wstring wpart;
        for (std::size_t i = 0; i < count; ++i) {
            if (!to_wide(parts[i], wpart)) {
                return FsStatus::failure(FsError::invalid_path, 0, std::string(parts[i]));
            }
            folder += L'\\';
            folder += wpart;
            Handle h(CreateFileW(folder.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                                 kShareNoDelete, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!h.valid()) {
                return last_error("open folder " + std::string(parts[i]));
            }
            Info info;
            if (!query(h.get(), info)) {
                return last_error("query folder");
            }
            const EntryKind k = kind_of(info.attributes);
            if (k == EntryKind::link) {
                return FsStatus::failure(FsError::link, 0, std::string(parts[i]));
            }
            if (k != EntryKind::folder) {
                return FsStatus::failure(FsError::not_a_folder, 0, std::string(parts[i]));
            }
            chain.push_back(std::move(h));
        }
        // Last check: the folder that will hold the target is where the path says it is.
        std::wstring actual;
        const HANDLE last = chain.empty() ? root_.get() : chain.back().get();
        if (!final_path(last, actual)) {
            return last_error("final path");
        }
        if (!same_path(actual, folder)) {
            return FsStatus::failure(FsError::outside, 0, "folder resolved outside the expected path");
        }
        return FsStatus::success();
    }

    FsStatus resolve(std::string_view path, Resolved& r) const {
        if (const auto e = project::validate_bundle_path(path); e != project::PathError::none) {
            return FsStatus::failure(FsError::invalid_path, 0, std::string(project::path_error_name(e)));
        }
        const auto parts = project::split_bundle_path(path);
        FsStatus st = open_chain(parts, parts.size() - 1, r.chain, r.folder);
        if (!st.ok()) {
            return st;
        }
        std::wstring wleaf;
        if (!to_wide(parts.back(), wleaf)) {
            return FsStatus::failure(FsError::invalid_path, 0, std::string(path));
        }
        r.leaf = std::string(parts.back());
        r.full = r.folder + L"\\" + wleaf;
        return FsStatus::success();
    }

    static FsStatus stat_resolved(const Resolved& r, DirEntry& out) {
        Handle h(CreateFileW(r.full.c_str(), FILE_READ_ATTRIBUTES, kShareAll, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!h.valid()) {
            return last_error("stat");
        }
        Info info;
        if (!query(h.get(), info)) {
            return last_error("query");
        }
        out.name = r.leaf;
        out.kind = kind_of(info.attributes);
        if (out.kind == EntryKind::file && info.type != FILE_TYPE_DISK) {
            out.kind = EntryKind::other;
        }
        out.size = out.kind == EntryKind::file ? info.size : 0;
        out.link_count = info.links;
        return FsStatus::success();
    }

    Handle root_;
    std::wstring root_path_;
};

} // namespace

std::uint64_t random_u64() {
    std::uint64_t value = 0;
    if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&value), sizeof(value),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        // The system generator does not fail on supported Windows versions; fall back to a
        // counter mixed with the performance counter so that names stay distinct.
        static std::atomic<std::uint64_t> counter{0};
        LARGE_INTEGER qpc;
        QueryPerformanceCounter(&qpc);
        value = static_cast<std::uint64_t>(qpc.QuadPart) * 0x9E3779B97F4A7C15ull + ++counter;
    }
    return value;
}

std::unique_ptr<project::IBundleFileSystem> open_bundle_folder(const std::filesystem::path& folder,
                                                               const BundleFolderOptions& options,
                                                               FsStatus& status) {
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(folder, ec);
    if (ec) {
        status = FsStatus::failure(FsError::invalid_path, static_cast<std::uint32_t>(ec.value()), "absolute path");
        return nullptr;
    }
    const std::wstring path = absolute.wstring();
    if (options.create && !CreateDirectoryW(path.c_str(), nullptr)) {
        const DWORD code = GetLastError();
        if (code != ERROR_ALREADY_EXISTS) {
            status = from_win32(code, "create project folder");
            return nullptr;
        }
    }
    Handle root(CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES | SYNCHRONIZE, kShareNoDelete,
                            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                            nullptr));
    if (!root.valid()) {
        status = last_error("open project folder");
        return nullptr;
    }
    Info info;
    if (!query(root.get(), info)) {
        status = last_error("query project folder");
        return nullptr;
    }
    if (kind_of(info.attributes) == EntryKind::link) {
        status = FsStatus::failure(FsError::link, 0, "the project folder is a link");
        return nullptr;
    }
    if (kind_of(info.attributes) != EntryKind::folder) {
        status = FsStatus::failure(FsError::not_a_folder, 0, "not a folder");
        return nullptr;
    }
    std::wstring final_root;
    if (!final_path(root.get(), final_root)) {
        status = last_error("final path of project folder");
        return nullptr;
    }
    status = FsStatus::success();
    return std::make_unique<WinBundleFileSystem>(std::move(root), std::move(final_root));
}

} // namespace hp::platform
