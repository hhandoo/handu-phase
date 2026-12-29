// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// POSIX implementation of the project file-system layer (hp::project::IBundleFileSystem).
//
// Every operation walks the bundle path from a descriptor of the project folder with openat()
// and O_NOFOLLOW | O_DIRECTORY, one component at a time, so no symbolic link is ever followed
// and nothing outside the folder can be reached, even if the folder is changed while the
// operation runs. Targets are opened with O_NOFOLLOW and checked with fstat()/fstatat().
//
// write_atomic() is AtomicFile: a new temporary file (O_CREAT | O_EXCL, random name) in the
// target's folder, written, fsync()ed (F_FULLFSYNC on macOS), closed, renamed over the target
// with renameat(), and then the folder itself is fsync()ed so that the rename is durable.

#include "hp/platform/bundle_fs.hpp"

#include "hp/project/bundle_path.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/random.h>
#endif

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace hp::platform {

using project::DirEntry;
using project::EntryKind;
using project::FsError;
using project::FsStatus;

namespace {

class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) noexcept : fd_(fd) {}
    ~Fd() { reset(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept {
        if (this != &o) {
            reset();
            fd_ = std::exchange(o.fd_, -1);
        }
        return *this;
    }
    [[nodiscard]] bool valid() const noexcept { return fd_ >= 0; }
    [[nodiscard]] int get() const noexcept { return fd_; }
    int release() noexcept { return std::exchange(fd_, -1); }
    void reset() noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = -1;
    }

private:
    int fd_ = -1;
};

FsStatus from_errno(int code, std::string what = {}) {
    FsError e = FsError::io;
    switch (code) {
    case ENOENT: e = FsError::not_found; break;
    case EEXIST: e = FsError::exists; break;
    case ELOOP: e = FsError::link; break;
    case ENOTDIR: e = FsError::not_a_folder; break;
    case EISDIR: e = FsError::not_a_file; break;
    case EACCES:
    case EPERM:
    case EROFS: e = FsError::access_denied; break;
    case ENOSPC:
#ifdef EDQUOT
    case EDQUOT:
#endif
        e = FsError::no_space;
        break;
    case ENAMETOOLONG: e = FsError::invalid_path; break;
    default: break;
    }
    return FsStatus::failure(e, static_cast<std::uint32_t>(code), std::move(what));
}

FsStatus last_errno(std::string what = {}) {
    return from_errno(errno, std::move(what));
}

EntryKind kind_of(const struct stat& s) noexcept {
    if (S_ISLNK(s.st_mode)) {
        return EntryKind::link;
    }
    if (S_ISDIR(s.st_mode)) {
        return EntryKind::folder;
    }
    if (S_ISREG(s.st_mode)) {
        return EntryKind::file;
    }
    return EntryKind::other;
}

/// True if linkat() failed because the file system has no hard links.
bool no_hard_links(int code) noexcept {
    switch (code) {
    case EPERM:
    case EOPNOTSUPP:
#if defined(ENOTSUP) && ENOTSUP != EOPNOTSUPP
    case ENOTSUP:
#endif
    case EMLINK:
    case ENOSYS:
        return true;
    default:
        return false;
    }
}

int sync_fd(int fd) noexcept {
#if defined(__APPLE__)
    if (::fcntl(fd, F_FULLFSYNC) == 0) {
        return 0;
    }
#endif
    return ::fsync(fd);
}

FsStatus write_all(int fd, std::string_view data) {
    const char* p = data.data();
    std::size_t left = data.size();
    while (left > 0) {
        const std::size_t chunk = left > (std::size_t{1} << 30) ? (std::size_t{1} << 30) : left;
        const ssize_t n = ::write(fd, p, chunk);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return last_errno("write");
        }
        if (n == 0) {
            return FsStatus::failure(FsError::io, 0, "write made no progress");
        }
        p += n;
        left -= static_cast<std::size_t>(n);
    }
    return FsStatus::success();
}

/// AtomicFile: writes a new temporary file next to the target and renames it over the target.
class AtomicFile {
public:
    explicit AtomicFile(int folder) noexcept : folder_(folder) {}
    ~AtomicFile() { abort(); }
    AtomicFile(const AtomicFile&) = delete;
    AtomicFile& operator=(const AtomicFile&) = delete;
    AtomicFile(AtomicFile&&) = delete;
    AtomicFile& operator=(AtomicFile&&) = delete;

    FsStatus begin(std::string_view target) {
        for (int attempt = 0; attempt < 16; ++attempt) {
            std::string name = project::temp_name_for(target, random_u64());
            const int fd = ::openat(folder_, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
            if (fd < 0) {
                if (errno == EEXIST) {
                    continue;
                }
                return last_errno("create temporary file");
            }
            file_ = Fd(fd);
            name_ = std::move(name);
            return FsStatus::success();
        }
        return FsStatus::failure(FsError::exists, 0, "no free temporary name");
    }

    FsStatus write(std::string_view data) { return write_all(file_.get(), data); }

    FsStatus commit(const std::string& target) {
        if (sync_fd(file_.get()) != 0) {
            return last_errno("flush temporary file");
        }
        if (::close(file_.release()) != 0) {
            return last_errno("close temporary file");
        }
        if (::renameat(folder_, name_.c_str(), folder_, target.c_str()) != 0) {
            return last_errno("replace target");
        }
        name_.clear();
        // Make the new directory entry durable.
        if (sync_fd(folder_) != 0) {
            return last_errno("flush folder");
        }
        return FsStatus::success();
    }

    void abort() noexcept {
        file_.reset();
        if (!name_.empty()) {
            ::unlinkat(folder_, name_.c_str(), 0);
            name_.clear();
        }
    }

private:
    int folder_;
    Fd file_;
    std::string name_;
};

class PosixBundleFileSystem final : public project::IBundleFileSystem {
public:
    explicit PosixBundleFileSystem(Fd root) noexcept : root_(std::move(root)) {}

    FsStatus read_file(std::string_view path, std::uint64_t max_bytes, std::string& out) override {
        out.clear();
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        Fd fd(::openat(r.dir(), r.leaf.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
        if (!fd.valid()) {
            return link_aware_error(r, "open for reading");
        }
        struct stat s {};
        if (::fstat(fd.get(), &s) != 0) {
            return last_errno("stat");
        }
        if (!S_ISREG(s.st_mode)) {
            return FsStatus::failure(FsError::not_a_file, 0, std::string(path));
        }
        const auto size = static_cast<std::uint64_t>(s.st_size);
        if (size > max_bytes) {
            return FsStatus::failure(FsError::too_large, 0, std::string(path));
        }
        out.resize(static_cast<std::size_t>(size));
        std::size_t done = 0;
        while (done < out.size()) {
            const ssize_t n = ::read(fd.get(), out.data() + done, out.size() - done);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                out.clear();
                return last_errno("read");
            }
            if (n == 0) {
                break;
            }
            done += static_cast<std::size_t>(n);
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
        st = stat_at(r, existing);
        if (st.ok() && existing.kind != EntryKind::file) {
            return FsStatus::failure(existing.kind == EntryKind::link ? FsError::link : FsError::not_a_file, 0,
                                     std::string(path));
        }
        if (!st.ok() && st.error != FsError::not_found) {
            return st;
        }
        AtomicFile file(r.dir());
        st = file.begin(r.leaf);
        if (!st.ok()) {
            return st;
        }
        st = file.write(data);
        if (!st.ok()) {
            return st;
        }
        return file.commit(r.leaf);
    }

    FsStatus create_exclusive(std::string_view path, std::string_view data) override {
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        Fd fd(::openat(r.dir(), r.leaf.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
        if (!fd.valid()) {
            return last_errno("create");
        }
        st = write_all(fd.get(), data);
        if (st.ok() && sync_fd(fd.get()) != 0) {
            st = last_errno("flush");
        }
        if (!st.ok()) {
            fd.reset();
            ::unlinkat(r.dir(), r.leaf.c_str(), 0);
            return st;
        }
        fd.reset();
        (void)sync_fd(r.dir());
        return FsStatus::success();
    }

    FsStatus create_folder(std::string_view path) override {
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        if (::mkdirat(r.dir(), r.leaf.c_str(), 0755) != 0 && errno != EEXIST) {
            return last_errno("create folder");
        }
        DirEntry e;
        st = stat_at(r, e);
        if (!st.ok()) {
            return st;
        }
        if (e.kind == EntryKind::link) {
            return FsStatus::failure(FsError::link, 0, std::string(path));
        }
        if (e.kind != EntryKind::folder) {
            return FsStatus::failure(FsError::not_a_folder, 0, std::string(path));
        }
        (void)sync_fd(r.dir());
        return FsStatus::success();
    }

    FsStatus list(std::string_view path, std::vector<DirEntry>& out) override {
        out.clear();
        Fd dir;
        if (path.empty()) {
            dir = Fd(::openat(root_.get(), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
            if (!dir.valid()) {
                return last_errno("open project folder");
            }
        } else {
            if (project::validate_bundle_path(path) != project::PathError::none) {
                return FsStatus::failure(FsError::invalid_path, 0, std::string(path));
            }
            const auto parts = project::split_bundle_path(path);
            FsStatus st = open_chain(parts, parts.size(), dir);
            if (!st.ok()) {
                return st;
            }
        }
        DIR* d = ::fdopendir(dir.get());
        if (d == nullptr) {
            return last_errno("list folder");
        }
        const int dfd = dir.release(); // now owned by the DIR stream
        while (true) {
            errno = 0;
            const dirent* ent = ::readdir(d);
            if (ent == nullptr) {
                if (errno != 0) {
                    const int code = errno;
                    ::closedir(d);
                    return from_errno(code, "list folder");
                }
                break;
            }
            const std::string_view name(ent->d_name);
            if (name == "." || name == "..") {
                continue;
            }
            struct stat s {};
            if (::fstatat(dfd, ent->d_name, &s, AT_SYMLINK_NOFOLLOW) != 0) {
                continue; // removed meanwhile
            }
            DirEntry e;
            e.name = std::string(name);
            e.kind = kind_of(s);
            e.size = e.kind == EntryKind::file ? static_cast<std::uint64_t>(s.st_size) : 0;
            e.link_count = static_cast<std::uint32_t>(s.st_nlink);
            out.push_back(std::move(e));
        }
        ::closedir(d);
        return FsStatus::success();
    }

    FsStatus stat(std::string_view path, DirEntry& out) override {
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        return stat_at(r, out);
    }

    FsStatus remove_file(std::string_view path) override {
        Resolved r;
        FsStatus st = resolve(path, r);
        if (!st.ok()) {
            return st;
        }
        DirEntry e;
        st = stat_at(r, e);
        if (!st.ok()) {
            return st;
        }
        if (e.kind == EntryKind::folder) {
            return FsStatus::failure(FsError::not_a_file, 0, std::string(path));
        }
        if (::unlinkat(r.dir(), r.leaf.c_str(), 0) != 0) {
            return last_errno("remove");
        }
        (void)sync_fd(r.dir());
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
        st = stat_at(a, src);
        if (!st.ok()) {
            return st;
        }
        if (src.kind != EntryKind::file) {
            return FsStatus::failure(src.kind == EntryKind::link ? FsError::link : FsError::not_a_file, 0,
                                     std::string(from));
        }
        DirEntry dst;
        st = stat_at(b, dst);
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
        if (replace) {
            if (::renameat(a.dir(), a.leaf.c_str(), b.dir(), b.leaf.c_str()) != 0) {
                return last_errno("rename");
            }
        } else {
            st = rename_no_replace(a, b);
            if (!st.ok()) {
                return st;
            }
        }
        (void)sync_fd(b.dir());
        if (a.dir() != b.dir()) {
            (void)sync_fd(a.dir());
        }
        return FsStatus::success();
    }

private:
    struct Resolved {
        Fd folder;      ///< the target's folder, or invalid for the project folder itself
        int root = -1;
        std::string leaf;
        [[nodiscard]] int dir() const noexcept { return folder.valid() ? folder.get() : root; }
    };

    /// Opens components [0, count) of `parts` as real folders below the project folder.
    FsStatus open_chain(const std::vector<std::string_view>& parts, std::size_t count, Fd& out) const {
        Fd current;
        int at = root_.get();
        for (std::size_t i = 0; i < count; ++i) {
            const std::string name(parts[i]);
            Fd next(::openat(at, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (!next.valid()) {
                const int code = errno;
                struct stat s {};
                if (::fstatat(at, name.c_str(), &s, AT_SYMLINK_NOFOLLOW) == 0) {
                    if (S_ISLNK(s.st_mode)) {
                        return FsStatus::failure(FsError::link, 0, name);
                    }
                    if (!S_ISDIR(s.st_mode)) {
                        return FsStatus::failure(FsError::not_a_folder, 0, name);
                    }
                }
                return from_errno(code, "open folder " + name);
            }
            current = std::move(next);
            at = current.get();
        }
        out = std::move(current);
        return FsStatus::success();
    }

    FsStatus resolve(std::string_view path, Resolved& r) const {
        if (const auto e = project::validate_bundle_path(path); e != project::PathError::none) {
            return FsStatus::failure(FsError::invalid_path, 0, std::string(project::path_error_name(e)));
        }
        const auto parts = project::split_bundle_path(path);
        FsStatus st = open_chain(parts, parts.size() - 1, r.folder);
        if (!st.ok()) {
            return st;
        }
        r.root = root_.get();
        r.leaf = std::string(parts.back());
        return FsStatus::success();
    }

    static FsStatus stat_at(const Resolved& r, DirEntry& out) {
        struct stat s {};
        if (::fstatat(r.dir(), r.leaf.c_str(), &s, AT_SYMLINK_NOFOLLOW) != 0) {
            return last_errno("stat");
        }
        out.name = r.leaf;
        out.kind = kind_of(s);
        out.size = out.kind == EntryKind::file ? static_cast<std::uint64_t>(s.st_size) : 0;
        out.link_count = static_cast<std::uint32_t>(s.st_nlink);
        return FsStatus::success();
    }

    /// Renames a.leaf to b.leaf, failing with `exists` if b.leaf exists.
    static FsStatus rename_no_replace(const Resolved& a, const Resolved& b) {
#if defined(__linux__) && defined(RENAME_NOREPLACE)
        // Atomic where the file system supports it.
        if (::renameat2(a.dir(), a.leaf.c_str(), b.dir(), b.leaf.c_str(), RENAME_NOREPLACE) == 0) {
            return FsStatus::success();
        }
        if (errno != EINVAL && errno != ENOSYS && errno != EOPNOTSUPP) {
            return last_errno("rename");
        }
#endif
        // Link, then unlink the old name: linkat() fails with EEXIST if the target appeared
        // meanwhile.
        if (::linkat(a.dir(), a.leaf.c_str(), b.dir(), b.leaf.c_str(), 0) == 0) {
            if (::unlinkat(a.dir(), a.leaf.c_str(), 0) != 0) {
                return last_errno("rename");
            }
            return FsStatus::success();
        }
        const int code = errno;
        // File systems without hard links (FAT, exFAT, some network shares) refuse linkat().
        // Fall back to a checked rename; the window between the check and the rename is only
        // open to another process writing the same bundle, which the lock file excludes.
        if (!no_hard_links(code)) {
            return from_errno(code, "rename");
        }
        struct stat s {};
        if (::fstatat(b.dir(), b.leaf.c_str(), &s, AT_SYMLINK_NOFOLLOW) == 0) {
            return FsStatus::failure(FsError::exists, 0, b.leaf);
        }
        if (errno != ENOENT) {
            return last_errno("rename");
        }
        if (::renameat(a.dir(), a.leaf.c_str(), b.dir(), b.leaf.c_str()) != 0) {
            return last_errno("rename");
        }
        return FsStatus::success();
    }

    static FsStatus link_aware_error(const Resolved& r, const char* what) {
        const int code = errno;
        struct stat s {};
        if (::fstatat(r.dir(), r.leaf.c_str(), &s, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(s.st_mode)) {
            return FsStatus::failure(FsError::link, 0, r.leaf);
        }
        return from_errno(code, what);
    }

    Fd root_;
};

} // namespace

std::uint64_t random_u64() {
    std::uint64_t value = 0;
#if defined(__linux__)
    if (::getrandom(&value, sizeof(value), 0) == static_cast<ssize_t>(sizeof(value))) {
        return value;
    }
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    ::arc4random_buf(&value, sizeof(value));
    return value;
#endif
    // Fallback: distinct values, not secret ones.
    static std::atomic<std::uint64_t> counter{0};
    const auto now = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::uint64_t pid = static_cast<std::uint64_t>(::getpid());
    const std::uint64_t golden = UINT64_C(0x9E3779B97F4A7C15);
    return now * golden + (counter.fetch_add(1) + 1) + pid;
}

std::unique_ptr<project::IBundleFileSystem> open_bundle_folder(const std::filesystem::path& folder,
                                                               const BundleFolderOptions& options,
                                                               FsStatus& status) {
    const std::string path = folder.string();
    if (options.create && ::mkdir(path.c_str(), 0755) != 0 && errno != EEXIST) {
        status = last_errno("create project folder");
        return nullptr;
    }
    Fd root(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!root.valid()) {
        const int code = errno;
        struct stat s {};
        if (::lstat(path.c_str(), &s) == 0 && S_ISLNK(s.st_mode)) {
            status = FsStatus::failure(FsError::link, 0, "the project folder is a link");
        } else {
            status = from_errno(code, "open project folder");
        }
        return nullptr;
    }
    status = FsStatus::success();
    return std::make_unique<PosixBundleFileSystem>(std::move(root));
}

} // namespace hp::platform
