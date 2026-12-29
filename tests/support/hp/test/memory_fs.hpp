// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// In-memory IBundleFileSystem for tests, with a simulated crash: after a set number of
// primitive steps every further operation fails, exactly as if the process had died there.
// Each primitive step is durable in the simulation; write_atomic() takes four steps (create
// the temporary file, write half, write the rest, rename), so a crash can leave a partial
// temporary file but never a partial target.

#pragma once

#include "hp/project/file_system.hpp"

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace hp::test {

class MemoryFs final : public project::IBundleFileSystem {
public:
    MemoryFs() = default;

    /// Copies the contents (not the crash state) of another instance.
    void assign_from(const MemoryFs& other);

    /// Crash after `steps` more primitive steps (negative: never).
    void crash_after(std::int64_t steps) noexcept { budget_ = steps; crashed_ = false; }
    [[nodiscard]] bool crashed() const noexcept { return crashed_; }
    /// Clears the crash so that recovery can run, as after a restart.
    void restart() noexcept { crashed_ = false; budget_ = -1; }
    [[nodiscard]] std::uint64_t steps_taken() const noexcept { return steps_; }

    // Direct access for tests.
    void put(const std::string& path, std::string data);
    void put_link(const std::string& path);
    void put_folder(const std::string& path);
    [[nodiscard]] bool has(const std::string& path) const;
    [[nodiscard]] std::string get(const std::string& path) const;
    [[nodiscard]] std::vector<std::string> files() const;

    project::FsStatus read_file(std::string_view path, std::uint64_t max_bytes, std::string& out) override;
    project::FsStatus write_atomic(std::string_view path, std::string_view data) override;
    project::FsStatus create_exclusive(std::string_view path, std::string_view data) override;
    project::FsStatus create_folder(std::string_view path) override;
    project::FsStatus list(std::string_view path, std::vector<project::DirEntry>& out) override;
    project::FsStatus stat(std::string_view path, project::DirEntry& out) override;
    project::FsStatus remove_file(std::string_view path) override;
    project::FsStatus rename(std::string_view from, std::string_view to, bool replace) override;

private:
    bool step();
    project::FsStatus check(std::string_view path, bool parent_only) const;
    [[nodiscard]] bool folder_exists(const std::string& folder) const;

    std::map<std::string, std::string> files_;
    std::set<std::string> links_;
    std::set<std::string> folders_;
    std::int64_t budget_ = -1;
    bool crashed_ = false;
    std::uint64_t steps_ = 0;
    std::uint64_t names_ = 0;
};

} // namespace hp::test
