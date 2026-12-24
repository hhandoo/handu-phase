// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/test/memory_fs.hpp"

#include "hp/project/bundle_path.hpp"

namespace hp::test {

using project::DirEntry;
using project::EntryKind;
using project::FsError;
using project::FsStatus;

namespace {

std::string parent_of(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string_view::npos ? std::string() : std::string(path.substr(0, slash));
}

std::string leaf_of(std::string_view path) {
    const std::size_t slash = path.rfind('/');
    return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

FsStatus crashed_status() {
    return FsStatus::failure(FsError::io, 0, "simulated crash");
}

} // namespace

void MemoryFs::assign_from(const MemoryFs& other) {
    files_ = other.files_;
    links_ = other.links_;
    folders_ = other.folders_;
    names_ = other.names_;
}

void MemoryFs::put(const std::string& path, std::string data) {
    files_[path] = std::move(data);
}

void MemoryFs::put_link(const std::string& path) {
    links_.insert(path);
}

void MemoryFs::put_folder(const std::string& path) {
    folders_.insert(path);
}

bool MemoryFs::has(const std::string& path) const {
    return files_.count(path) != 0;
}

std::string MemoryFs::get(const std::string& path) const {
    const auto it = files_.find(path);
    return it == files_.end() ? std::string() : it->second;
}

std::vector<std::string> MemoryFs::files() const {
    std::vector<std::string> out;
    for (const auto& [k, v] : files_) {
        out.push_back(k);
    }
    return out;
}

bool MemoryFs::step() {
    if (crashed_) {
        return false;
    }
    if (budget_ == 0) {
        crashed_ = true;
        return false;
    }
    if (budget_ > 0) {
        --budget_;
    }
    ++steps_;
    return true;
}

bool MemoryFs::folder_exists(const std::string& folder) const {
    return folder.empty() || folders_.count(folder) != 0;
}

FsStatus MemoryFs::check(std::string_view path, bool) const {
    if (crashed_) {
        return crashed_status();
    }
    if (project::validate_bundle_path(path) != project::PathError::none) {
        return FsStatus::failure(FsError::invalid_path, 0, std::string(path));
    }
    // Every folder above the leaf must be a real folder; the leaf is the caller's business.
    const auto parts = project::split_bundle_path(path);
    std::string prefix;
    for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
        if (!prefix.empty()) {
            prefix.push_back('/');
        }
        prefix.append(parts[i]);
        if (links_.count(prefix) != 0) {
            return FsStatus::failure(FsError::link, 0, prefix);
        }
        if (folders_.count(prefix) == 0) {
            return FsStatus::failure(files_.count(prefix) ? FsError::not_a_folder : FsError::not_found, 0, prefix);
        }
    }
    return FsStatus::success();
}

FsStatus MemoryFs::read_file(std::string_view path, std::uint64_t max_bytes, std::string& out) {
    out.clear();
    FsStatus st = check(path, false);
    if (!st.ok()) {
        return st;
    }
    const std::string p(path);
    if (links_.count(p) != 0) {
        return FsStatus::failure(FsError::link, 0, p);
    }
    const auto it = files_.find(p);
    if (it == files_.end()) {
        return FsStatus::failure(folders_.count(p) ? FsError::not_a_file : FsError::not_found, 0, p);
    }
    if (it->second.size() > max_bytes) {
        return FsStatus::failure(FsError::too_large, 0, p);
    }
    out = it->second;
    return FsStatus::success();
}

FsStatus MemoryFs::write_atomic(std::string_view path, std::string_view data) {
    FsStatus st = check(path, true);
    if (!st.ok()) {
        return st;
    }
    const std::string p(path);
    if (!folder_exists(parent_of(p))) {
        return FsStatus::failure(FsError::not_found, 0, parent_of(p));
    }
    if (links_.count(p) != 0) {
        return FsStatus::failure(FsError::link, 0, p);
    }
    if (folders_.count(p) != 0) {
        return FsStatus::failure(FsError::not_a_file, 0, p);
    }
    const std::string folder = parent_of(p);
    const std::string temp_leaf = project::temp_name_for(leaf_of(p), 0x1000 + ++names_);
    const std::string temp = folder.empty() ? temp_leaf : folder + "/" + temp_leaf;
    if (!step()) {
        return crashed_status();
    }
    files_[temp] = std::string();
    if (!step()) {
        return crashed_status();
    }
    files_[temp] = std::string(data.substr(0, data.size() / 2));
    if (!step()) {
        return crashed_status();
    }
    files_[temp] = std::string(data);
    if (!step()) {
        return crashed_status();
    }
    files_[p] = std::move(files_[temp]);
    files_.erase(temp);
    return FsStatus::success();
}

FsStatus MemoryFs::create_exclusive(std::string_view path, std::string_view data) {
    FsStatus st = check(path, true);
    if (!st.ok()) {
        return st;
    }
    const std::string p(path);
    if (!folder_exists(parent_of(p))) {
        return FsStatus::failure(FsError::not_found, 0, parent_of(p));
    }
    if (files_.count(p) || links_.count(p) || folders_.count(p)) {
        return FsStatus::failure(FsError::exists, 0, p);
    }
    if (!step()) {
        return crashed_status();
    }
    files_[p] = std::string();
    if (!step()) {
        return crashed_status();
    }
    files_[p] = std::string(data);
    return FsStatus::success();
}

FsStatus MemoryFs::create_folder(std::string_view path) {
    FsStatus st = check(path, true);
    if (!st.ok()) {
        return st;
    }
    const std::string p(path);
    if (!folder_exists(parent_of(p))) {
        return FsStatus::failure(FsError::not_found, 0, parent_of(p));
    }
    if (links_.count(p) != 0) {
        return FsStatus::failure(FsError::link, 0, p);
    }
    if (files_.count(p) != 0) {
        return FsStatus::failure(FsError::not_a_folder, 0, p);
    }
    if (folders_.count(p) != 0) {
        return FsStatus::success();
    }
    if (!step()) {
        return crashed_status();
    }
    folders_.insert(p);
    return FsStatus::success();
}

FsStatus MemoryFs::list(std::string_view path, std::vector<DirEntry>& out) {
    out.clear();
    if (crashed_) {
        return crashed_status();
    }
    const std::string folder(path);
    if (!folder.empty()) {
        FsStatus st = check(path, false);
        if (!st.ok()) {
            return st;
        }
        if (links_.count(folder) != 0) {
            return FsStatus::failure(FsError::link, 0, folder);
        }
        if (folders_.count(folder) == 0) {
            return FsStatus::failure(files_.count(folder) ? FsError::not_a_folder : FsError::not_found, 0, folder);
        }
    }
    auto direct = [&](const std::string& p) { return parent_of(p) == folder; };
    for (const auto& [p, data] : files_) {
        if (direct(p) && !links_.count(p)) {
            out.push_back(DirEntry{leaf_of(p), EntryKind::file, data.size(), 1});
        }
    }
    for (const auto& p : folders_) {
        if (direct(p) && !links_.count(p)) {
            out.push_back(DirEntry{leaf_of(p), EntryKind::folder, 0, 1});
        }
    }
    for (const auto& p : links_) {
        if (direct(p)) {
            out.push_back(DirEntry{leaf_of(p), EntryKind::link, 0, 1});
        }
    }
    return FsStatus::success();
}

FsStatus MemoryFs::stat(std::string_view path, DirEntry& out) {
    FsStatus st = check(path, true);
    if (!st.ok()) {
        return st;
    }
    const std::string p(path);
    out.name = leaf_of(p);
    out.size = 0;
    out.link_count = 1;
    if (links_.count(p) != 0) {
        out.kind = EntryKind::link;
    } else if (folders_.count(p) != 0) {
        out.kind = EntryKind::folder;
    } else if (const auto it = files_.find(p); it != files_.end()) {
        out.kind = EntryKind::file;
        out.size = it->second.size();
    } else {
        return FsStatus::failure(FsError::not_found, 0, p);
    }
    return FsStatus::success();
}

FsStatus MemoryFs::remove_file(std::string_view path) {
    FsStatus st = check(path, true);
    if (!st.ok()) {
        return st;
    }
    const std::string p(path);
    if (folders_.count(p) != 0 && links_.count(p) == 0) {
        return FsStatus::failure(FsError::not_a_file, 0, p);
    }
    if (files_.count(p) == 0 && links_.count(p) == 0) {
        return FsStatus::failure(FsError::not_found, 0, p);
    }
    if (!step()) {
        return crashed_status();
    }
    files_.erase(p);
    links_.erase(p);
    return FsStatus::success();
}

FsStatus MemoryFs::rename(std::string_view from, std::string_view to, bool replace) {
    FsStatus st = check(from, true);
    if (!st.ok()) {
        return st;
    }
    st = check(to, true);
    if (!st.ok()) {
        return st;
    }
    const std::string a(from);
    const std::string b(to);
    if (links_.count(a) != 0) {
        return FsStatus::failure(FsError::link, 0, a);
    }
    if (files_.count(a) == 0) {
        return FsStatus::failure(FsError::not_found, 0, a);
    }
    if (links_.count(b) != 0) {
        return FsStatus::failure(FsError::link, 0, b);
    }
    if (folders_.count(b) != 0) {
        return FsStatus::failure(FsError::not_a_file, 0, b);
    }
    if (files_.count(b) != 0 && !replace) {
        return FsStatus::failure(FsError::exists, 0, b);
    }
    if (!step()) {
        return crashed_status();
    }
    files_[b] = std::move(files_[a]);
    files_.erase(a);
    return FsStatus::success();
}

} // namespace hp::test
