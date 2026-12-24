// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp-scanner: the plugin scanner process (ADR 0004 item 5, ADR 0005 item 1).
//
// Started by hp::platform::win::WinScannerLauncher with two inherited pipe handles and nothing
// else. It restricts the DLL search before anything else, then answers Probe requests one at a
// time: for each it sends Begin, loads the module by absolute path with the restricted search,
// describes it through the CLAP adapter, sends one Plugin message per plugin and End, and frees
// the module. A heartbeat thread sends Heartbeat while a probe runs. The scanner has no UI and
// writes nothing but protocol frames.
//
// Command line: hp-scanner --in <handle> --out <handle> [--heartbeat-ms <n>]
// Exit codes: 0 normal end, 2 bad command line, 3 the DLL search could not be restricted,
// 4 the host broke the protocol, 5 a pipe failed. A crash in plugin code ends the process
// with the exception code (the job object suppresses error dialogs).

#include "hp/platform/win/library.hpp"
#include "hp/plugin_clap/clap.hpp"
#include "hp/scan/protocol.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace scan = hp::scan;

constexpr int kExitOk = 0;
constexpr int kExitUsage = 2;
constexpr int kExitDllSearch = 3;
constexpr int kExitProtocol = 4;
constexpr int kExitPipe = 5;

std::optional<std::uint64_t> parse_unsigned(std::wstring_view text) noexcept {
    if (text.empty() || text.size() > 19) {
        return std::nullopt;
    }
    std::uint64_t value = 0;
    for (const wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') {
            return std::nullopt;
        }
        value = value * 10 + static_cast<std::uint64_t>(ch - L'0');
    }
    return value;
}

std::optional<std::wstring> utf8_to_wide(const std::string& text) {
    if (text.empty() || text.size() > 0x7FFFFFFF) {
        return std::nullopt;
    }
    const int size = static_cast<int>(text.size());
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (length <= 0) {
        return std::nullopt;
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, wide.data(), length) != length) {
        return std::nullopt;
    }
    return wide;
}

class Output {
public:
    explicit Output(HANDLE pipe) noexcept : pipe_(pipe) {}

    bool send(const scan::Message& message) {
        std::vector<std::byte> frame;
        if (!scan::encode(message, frame)) {
            return false;
        }
        const std::lock_guard lock(mutex_);
        std::span<const std::byte> rest(frame);
        while (!rest.empty()) {
            DWORD written = 0;
            if (WriteFile(pipe_, rest.data(), static_cast<DWORD>(rest.size()), &written, nullptr) == FALSE ||
                written == 0) {
                failed_.store(true, std::memory_order_relaxed);
                return false;
            }
            rest = rest.subspan(written);
        }
        return true;
    }
    /// Any thread: true once a write to the pipe failed.
    [[nodiscard]] bool failed() const noexcept { return failed_.load(std::memory_order_relaxed); }

private:
    HANDLE pipe_;
    std::mutex mutex_;
    std::atomic<bool> failed_{false}; // written by both threads, read without the lock
};

class Heartbeat {
public:
    Heartbeat(Output& output, std::chrono::milliseconds interval)
        : output_(output), interval_(interval), thread_([this] { run(); }) {}
    ~Heartbeat() {
        {
            const std::lock_guard lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }
    Heartbeat(const Heartbeat&) = delete;
    Heartbeat& operator=(const Heartbeat&) = delete;
    Heartbeat(Heartbeat&&) = delete;
    Heartbeat& operator=(Heartbeat&&) = delete;

    void begin(std::uint32_t seq) {
        const std::lock_guard lock(mutex_);
        seq_ = seq;
        active_ = true;
    }
    /// Once end() has returned, no heartbeat of the finished probe is sent any more.
    void end() {
        const std::lock_guard lock(mutex_);
        active_ = false;
    }

private:
    void run() noexcept {
        std::unique_lock lock(mutex_);
        while (!stop_) {
            (void)wake_.wait_for(lock, interval_, [&] { return stop_; });
            if (stop_) {
                break;
            }
            if (active_) {
                // Sent while holding the lock: if end() could return while a heartbeat was still
                // on its way, that heartbeat would follow End and the host would blame the next
                // module for it.
                try {
                    (void)output_.send(scan::HeartbeatMsg{seq_});
                } catch (...) {
                    // Out of memory: skip this heartbeat; the host's timeouts still apply.
                }
            }
        }
    }

    Output& output_;
    std::chrono::milliseconds interval_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stop_ = false;
    bool active_ = false;
    std::uint32_t seq_ = 0;
    std::thread thread_; // last: starts after the other members exist
};

scan::EndMsg probe(const scan::ProbeMsg& request, Output& output) {
    scan::EndMsg end;
    end.seq = request.seq;
    const std::optional<std::wstring> wide = utf8_to_wide(request.path);
    if (!wide) {
        end.result = scan::ProbeResult::BadPath;
        end.detail = "the path is not valid UTF-8";
        return end;
    }
    const std::filesystem::path path(*wide);
    if (!path.is_absolute()) {
        end.result = scan::ProbeResult::BadPath;
        end.detail = "the path is not absolute";
        return end;
    }
    const hp::platform::win::LoadedLibrary library = hp::platform::win::load_library_restricted(path);
    if (library.handle == nullptr) {
        end.result = library.error == ERROR_BAD_PATHNAME || library.error == ERROR_FILE_NOT_FOUND
                         ? scan::ProbeResult::BadPath
                         : scan::ProbeResult::LoadFailed;
        end.os_error = static_cast<std::uint32_t>(library.error);
        return end;
    }
    const auto* entry =
        static_cast<const clap_plugin_entry*>(hp::platform::win::library_symbol(library.handle, "clap_entry"));
    if (entry == nullptr) {
        end.result = scan::ProbeResult::NoEntry;
        return end;
    }
    hp::plugin_clap::DescribeResult described = hp::plugin_clap::describe_entry(entry, request.path, true);
    end.result = described.result;
    end.detail = hp::plugin::bounded_utf8(described.detail.c_str(), scan::kMaxDetailBytes);
    for (scan::PluginInfo& info : described.plugins) {
        if (!output.send(scan::PluginMsg{request.seq, std::move(info)})) {
            // A plugin reported a value outside the protocol limits; it is left out.
            if (output.failed()) {
                break;
            }
        }
    }
    return end;
}

int run(HANDLE in, HANDLE out, std::chrono::milliseconds heartbeat_interval) {
    Output output(out);
    if (!output.send(scan::HelloMsg{scan::kProtocolVersion, GetCurrentProcessId()})) {
        return kExitPipe;
    }
    Heartbeat heartbeat(output, heartbeat_interval);
    scan::FrameReader reader;
    std::array<std::byte, 4096> buffer{};
    for (;;) {
        scan::Message message;
        const scan::FrameReader::Status status = reader.next(message);
        if (status == scan::FrameReader::Status::Error) {
            return kExitProtocol;
        }
        if (status == scan::FrameReader::Status::NeedMore) {
            DWORD got = 0;
            if (ReadFile(in, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) == FALSE || got == 0) {
                return kExitOk; // the host closed the pipe
            }
            if (!reader.feed(std::span<const std::byte>(buffer.data(), got))) {
                return kExitProtocol;
            }
            continue;
        }
        if (std::holds_alternative<scan::QuitMsg>(message)) {
            return kExitOk;
        }
        const auto* request = std::get_if<scan::ProbeMsg>(&message);
        if (request == nullptr) {
            return kExitProtocol;
        }
        if (!output.send(scan::BeginMsg{request->seq})) {
            return kExitPipe;
        }
        heartbeat.begin(request->seq);
        scan::EndMsg end = probe(*request, output);
        heartbeat.end();
        if (!output.send(end)) {
            return kExitPipe;
        }
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    // First: no DLL may come from the current directory, the application folder or PATH.
    if (!hp::platform::win::restrict_dll_search()) {
        return kExitDllSearch;
    }
    (void)SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);

    std::optional<std::uint64_t> in;
    std::optional<std::uint64_t> out;
    std::uint64_t heartbeat_ms = 250;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::wstring_view name = argv[i];
        const std::optional<std::uint64_t> value = parse_unsigned(argv[i + 1]);
        if (!value) {
            return kExitUsage;
        }
        if (name == L"--in") {
            in = value;
        } else if (name == L"--out") {
            out = value;
        } else if (name == L"--heartbeat-ms") {
            heartbeat_ms = *value;
        } else {
            return kExitUsage;
        }
    }
    if (!in || !out || argc % 2 == 0 || heartbeat_ms == 0 || heartbeat_ms > 60000) {
        return kExitUsage;
    }
    HANDLE in_pipe = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(*in));
    HANDLE out_pipe = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(*out));
    if (GetFileType(in_pipe) != FILE_TYPE_PIPE || GetFileType(out_pipe) != FILE_TYPE_PIPE) {
        return kExitUsage;
    }
    try {
        return run(in_pipe, out_pipe, std::chrono::milliseconds(static_cast<long long>(heartbeat_ms)));
    } catch (...) {
        return kExitPipe;
    }
}
