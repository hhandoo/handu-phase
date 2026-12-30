// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/platform/win/process.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cwctype>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace hp::platform::win {

// ---- command lines ------------------------------------------------------------------------------

std::wstring quote_argument(std::wstring_view argument) {
    if (argument.find(L'\0') != std::wstring_view::npos) {
        throw std::invalid_argument("command-line argument contains a NUL character");
    }
    if (!argument.empty() && argument.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        return std::wstring(argument);
    }
    std::wstring out;
    out.reserve(argument.size() + 2);
    out.push_back(L'"');
    std::size_t backslashes = 0;
    for (const wchar_t ch : argument) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        if (ch == L'"') {
            // Backslashes before a quote are doubled, and the quote itself is escaped.
            out.append(backslashes * 2 + 1, L'\\');
        } else {
            out.append(backslashes, L'\\');
        }
        backslashes = 0;
        out.push_back(ch);
    }
    // Backslashes before the closing quote are doubled.
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring build_command_line(std::span<const std::wstring> arguments) {
    std::wstring line;
    for (const std::wstring& argument : arguments) {
        if (!line.empty()) {
            line.push_back(L' ');
        }
        line += quote_argument(argument);
    }
    return line;
}

namespace {

/// Calls a Windows function that fills a buffer and returns the length it needs.
template <class Fill>
std::wstring sized_string(Fill fill) {
    std::wstring buffer(MAX_PATH, L'\0');
    for (int attempt = 0; attempt < 16; ++attempt) {
        const DWORD length = fill(buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            return buffer;
        }
        buffer.resize(std::max<std::size_t>(buffer.size() * 2, std::size_t{length} + 1));
    }
    return {};
}

} // namespace

std::filesystem::path executable_directory() {
    const std::wstring path = sized_string([](wchar_t* data, DWORD size) {
        const DWORD length = GetModuleFileNameW(nullptr, data, size);
        // A truncated result reports the buffer size; ask for a larger buffer.
        return length == size ? size : length;
    });
    return std::filesystem::path(path).parent_path();
}

std::filesystem::path system_directory() {
    return std::filesystem::path(sized_string([](wchar_t* data, DWORD size) {
        const UINT length = GetSystemDirectoryW(data, size);
        return static_cast<DWORD>(length);
    }));
}

// ---- scanner process ----------------------------------------------------------------------------

namespace {

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE handle) noexcept : handle_(handle) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }
    void reset() noexcept {
        if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) {
            (void)CloseHandle(handle_);
        }
        handle_ = nullptr;
    }
    [[nodiscard]] HANDLE get() const noexcept { return handle_; }
    [[nodiscard]] explicit operator bool() const noexcept {
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }

private:
    HANDLE handle_ = nullptr;
};

std::string win_error(const char* what, DWORD code) {
    return std::string(what) + " failed (Windows error " + std::to_string(code) + ")";
}

bool equals_ignore_case(std::wstring_view a, std::wstring_view b) noexcept {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](wchar_t x, wchar_t y) {
               return std::towupper(x) == std::towupper(y);
           });
}

/// The parent's environment with PATH replaced, as a sorted, double-NUL-terminated block.
std::vector<wchar_t> environment_with_path(const std::wstring& path) {
    std::vector<std::wstring> entries;
    if (wchar_t* block = GetEnvironmentStringsW(); block != nullptr) {
        for (const wchar_t* p = block; *p != L'\0';) {
            std::wstring entry(p);
            p += entry.size() + 1;
            const std::size_t equals = entry.find(L'=', 1); // entries such as "=C:=C:\x" start with '='
            if (equals != std::wstring::npos && equals_ignore_case(std::wstring_view(entry).substr(0, equals), L"PATH")) {
                continue;
            }
            entries.push_back(std::move(entry));
        }
        (void)FreeEnvironmentStringsW(block);
    }
    entries.push_back(L"PATH=" + path);
    std::sort(entries.begin(), entries.end(), [](const std::wstring& a, const std::wstring& b) {
        return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()),
                                    TRUE) == CSTR_LESS_THAN;
    });
    std::vector<wchar_t> out;
    for (const std::wstring& entry : entries) {
        out.insert(out.end(), entry.begin(), entry.end());
        out.push_back(L'\0');
    }
    out.push_back(L'\0');
    return out;
}

class WinScannerChannel final : public scan::IScannerChannel {
public:
    WinScannerChannel(Handle process, Handle job, Handle to_child, Handle from_child)
        : process_(std::move(process)), job_(std::move(job)), to_child_(std::move(to_child)),
          from_child_(std::move(from_child)) {
        reader_ = std::thread([this] { read_loop(); });
    }

    ~WinScannerChannel() override {
        kill();
        to_child_.reset();
        {
            const std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        space_.notify_all();
        if (reader_.joinable()) {
            // The pipe breaks when the process is gone; cancel the read in case it does not.
            if (WaitForSingleObject(process_.get(), 5000) != WAIT_OBJECT_0) {
                (void)CancelSynchronousIo(reader_.native_handle());
            }
            reader_.join();
        }
    }
    WinScannerChannel(const WinScannerChannel&) = delete;
    WinScannerChannel& operator=(const WinScannerChannel&) = delete;
    WinScannerChannel(WinScannerChannel&&) = delete;
    WinScannerChannel& operator=(WinScannerChannel&&) = delete;

    bool write(std::span<const std::byte> data) override {
        while (!data.empty()) {
            DWORD written = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size(), 64 * 1024));
            if (WriteFile(to_child_.get(), data.data(), chunk, &written, nullptr) == FALSE || written == 0) {
                return false;
            }
            data = data.subspan(written);
        }
        return true;
    }

    scan::ReadResult read(std::span<std::byte> out, std::chrono::milliseconds timeout) override {
        std::unique_lock lock(mutex_);
        (void)data_.wait_for(lock, timeout, [&] { return !queue_.empty() || closed_; });
        if (!queue_.empty()) {
            const std::size_t take = std::min(out.size(), queue_.size());
            std::copy_n(queue_.begin(), take, out.begin());
            queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(take));
            lock.unlock();
            space_.notify_all();
            return {scan::ReadResult::Kind::Data, take};
        }
        if (closed_) {
            return {scan::ReadResult::Kind::Closed, 0};
        }
        return {scan::ReadResult::Kind::Timeout, 0};
    }

    void kill() noexcept override {
        if (job_) {
            (void)TerminateJobObject(job_.get(), kKilledExitCode);
        }
    }

    std::optional<std::uint32_t> wait_exit(std::chrono::milliseconds timeout) override {
        const auto ms = static_cast<DWORD>(std::clamp<long long>(timeout.count(), 0, 0x7FFFFFFF));
        if (WaitForSingleObject(process_.get(), ms) != WAIT_OBJECT_0) {
            return std::nullopt;
        }
        DWORD code = 0;
        if (GetExitCodeProcess(process_.get(), &code) == FALSE) {
            return std::nullopt;
        }
        return static_cast<std::uint32_t>(code);
    }

private:
    static constexpr std::size_t kQueueLimit = 1024 * 1024;

    void read_loop() noexcept {
        std::array<std::byte, 4096> buffer{};
        for (;;) {
            DWORD got = 0;
            if (ReadFile(from_child_.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) == FALSE ||
                got == 0) {
                break;
            }
            std::unique_lock lock(mutex_);
            space_.wait(lock, [&] { return queue_.size() < kQueueLimit || stopping_; });
            if (stopping_) {
                break;
            }
            try {
                queue_.insert(queue_.end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(got));
            } catch (...) {
                break;
            }
            lock.unlock();
            data_.notify_all();
        }
        {
            const std::lock_guard lock(mutex_);
            closed_ = true;
        }
        data_.notify_all();
    }

    Handle process_;
    Handle job_;
    Handle to_child_;
    Handle from_child_;
    std::mutex mutex_;
    std::condition_variable data_;
    std::condition_variable space_;
    std::deque<std::byte> queue_;
    bool closed_ = false;
    bool stopping_ = false;
    std::thread reader_;
};

} // namespace

std::unique_ptr<scan::IScannerChannel> WinScannerLauncher::launch(std::string& error) {
    if (!options_.executable.is_absolute()) {
        error = "the scanner path is not absolute";
        return nullptr;
    }
    const std::filesystem::path cwd =
        options_.working_directory.empty() ? system_directory() : options_.working_directory;
    if (cwd.empty() || !cwd.is_absolute()) {
        error = "no usable working directory for the scanner";
        return nullptr;
    }

    // Two pipes, created non-inheritable. Any other thread of this process may call
    // CreateProcess with inheritance switched on and no handle list of its own (plugin code, a
    // library), and such a child would inherit every handle that is inheritable at that moment.
    // So the parent's ends are never inheritable, and the child's ends become inheritable only
    // immediately before CreateProcessW below (the handle list requires the flag).
    HANDLE raw_child_in = nullptr;
    HANDLE raw_parent_out = nullptr;
    if (CreatePipe(&raw_child_in, &raw_parent_out, nullptr, 64 * 1024) == FALSE) {
        error = win_error("CreatePipe", GetLastError());
        return nullptr;
    }
    Handle child_in(raw_child_in);
    Handle parent_out(raw_parent_out);
    HANDLE raw_parent_in = nullptr;
    HANDLE raw_child_out = nullptr;
    if (CreatePipe(&raw_parent_in, &raw_child_out, nullptr, 64 * 1024) == FALSE) {
        error = win_error("CreatePipe", GetLastError());
        return nullptr;
    }
    Handle parent_in(raw_parent_in);
    Handle child_out(raw_child_out);

    // The job: killed with its handle, one process, a memory limit, no error-reporting dialogs.
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (!job) {
        error = win_error("CreateJobObjectW", GetLastError());
        return nullptr;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
                                              JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION |
                                              JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = static_cast<SIZE_T>(options_.memory_limit_bytes);
    if (SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof limits) == FALSE) {
        error = win_error("SetInformationJobObject", GetLastError());
        return nullptr;
    }

    // Only the two child pipe ends are inherited.
    std::array<HANDLE, 2> inherited = {child_in.get(), child_out.get()};
    SIZE_T attribute_size = 0;
    (void)InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    std::vector<std::byte> attribute_storage(attribute_size);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());
    if (InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size) == FALSE) {
        error = win_error("InitializeProcThreadAttributeList", GetLastError());
        return nullptr;
    }
    struct AttributeListGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~AttributeListGuard() { DeleteProcThreadAttributeList(list); }
    } attribute_guard{attributes};
    if (UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(),
                                  sizeof(HANDLE) * inherited.size(), nullptr, nullptr) == FALSE) {
        error = win_error("UpdateProcThreadAttribute", GetLastError());
        return nullptr;
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = nullptr;
    startup.StartupInfo.hStdOutput = nullptr;
    startup.StartupInfo.hStdError = nullptr;
    startup.lpAttributeList = attributes;

    const auto handle_text = [](HANDLE handle) { return std::to_wstring(reinterpret_cast<std::uintptr_t>(handle)); };
    const std::wstring arguments[] = {
        options_.executable.native(),
        L"--in",
        handle_text(child_in.get()),
        L"--out",
        handle_text(child_out.get()),
        L"--heartbeat-ms",
        std::to_wstring(options_.heartbeat_ms),
    };
    std::wstring command_line = build_command_line(arguments);

    std::vector<wchar_t> environment;
    if (options_.path_variable) {
        environment = environment_with_path(*options_.path_variable);
    }

    // The shortest possible window: the child's ends are inheritable from here until they are
    // closed after CreateProcessW, and on every failure path they are closed on return.
    if (SetHandleInformation(child_in.get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) == FALSE ||
        SetHandleInformation(child_out.get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) == FALSE) {
        error = win_error("SetHandleInformation", GetLastError());
        return nullptr;
    }
    PROCESS_INFORMATION info{};
    const DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT;
    if (CreateProcessW(options_.executable.c_str(), command_line.data(), nullptr, nullptr, TRUE, flags,
                       environment.empty() ? nullptr : environment.data(), cwd.c_str(), &startup.StartupInfo,
                       &info) == FALSE) {
        error = win_error("CreateProcessW", GetLastError());
        return nullptr;
    }
    // The child has its copies; ours are closed now rather than after the job set-up, so they
    // are inheritable for as short a time as possible. Closing them also lets a read see the end
    // of the pipe when the child exits.
    child_in.reset();
    child_out.reset();
    Handle process(info.hProcess);
    Handle thread(info.hThread);
    if (AssignProcessToJobObject(job.get(), process.get()) == FALSE) {
        const DWORD code = GetLastError();
        (void)TerminateProcess(process.get(), kKilledExitCode);
        error = win_error("AssignProcessToJobObject", code);
        return nullptr;
    }
    if (ResumeThread(thread.get()) == static_cast<DWORD>(-1)) {
        const DWORD code = GetLastError();
        (void)TerminateJobObject(job.get(), kKilledExitCode);
        error = win_error("ResumeThread", code);
        return nullptr;
    }
    return std::make_unique<WinScannerChannel>(std::move(process), std::move(job), std::move(parent_out),
                                               std::move(parent_in));
}

} // namespace hp::platform::win
