// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// An in-process stand-in for the scanner process, for testing the scan driver without an
// operating system. Each probe is answered from a script chosen by the module's file name prefix:
//
//   ok         Begin, one Plugin, End(Ok)
//   empty      Begin, End(Ok) without plugins
//   fail       Begin, End(LoadFailed, 193)
//   crash      Begin, then the process ends with status 0xC0000005
//   hang       Begin, then heartbeats forever, never End (probe deadline)
//   silent     Begin, then nothing at all (heartbeat timeout)
//   slow       Begin, heartbeats every 10 ms for 150 ms, then Plugin and End(Ok)
//   garbage    Begin, then a frame of an unknown type
//   toomany    Begin, then more Plugin messages than the protocol allows
//   exitafter  like ok, but the process exits right after End (between probes)
//   latebeat   like ok, but a heartbeat of this probe follows its End
//   anything else: like ok

#pragma once

#include "hp/scan/protocol.hpp"
#include "hp/scan/scanner.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace hp::test {

struct FakeStats {
    std::atomic<std::uint32_t> launches{0};
    std::atomic<std::uint32_t> probes{0};
    std::atomic<std::uint32_t> alive{0};
};

class FakeScanner final : public scan::IScannerChannel {
public:
    explicit FakeScanner(std::shared_ptr<FakeStats> stats) : stats_(std::move(stats)) {
        stats_->alive.fetch_add(1);
        push_message(scan::HelloMsg{scan::kProtocolVersion, 4242});
    }
    ~FakeScanner() override { stats_->alive.fetch_sub(1); }
    FakeScanner(const FakeScanner&) = delete;
    FakeScanner& operator=(const FakeScanner&) = delete;
    FakeScanner(FakeScanner&&) = delete;
    FakeScanner& operator=(FakeScanner&&) = delete;

    bool write(std::span<const std::byte> data) override {
        if (exit_code_) {
            return false;
        }
        reader_.feed(data);
        scan::Message message;
        while (reader_.next(message) == scan::FrameReader::Status::Ready) {
            if (std::holds_alternative<scan::QuitMsg>(message)) {
                exit_code_ = 0;
                return true;
            }
            if (const auto* probe = std::get_if<scan::ProbeMsg>(&message)) {
                stats_->probes.fetch_add(1);
                start(*probe);
            }
        }
        return true;
    }

    scan::ReadResult read(std::span<std::byte> out, std::chrono::milliseconds timeout) override {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        for (;;) {
            advance();
            if (!output_.empty()) {
                const std::size_t take = std::min(out.size(), output_.size());
                std::copy_n(output_.begin(), take, out.begin());
                output_.erase(output_.begin(), output_.begin() + static_cast<std::ptrdiff_t>(take));
                return {scan::ReadResult::Kind::Data, take};
            }
            if (exit_code_) {
                return {scan::ReadResult::Kind::Closed, 0};
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return {scan::ReadResult::Kind::Timeout, 0};
            }
            std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(deadline - now,
                                                                                     std::chrono::milliseconds(2)));
        }
    }

    void kill() noexcept override {
        if (!exit_code_) {
            exit_code_ = 0x4B494C4Cu;
        }
        output_.clear();
        script_ = Script::None;
    }

    std::optional<std::uint32_t> wait_exit(std::chrono::milliseconds) override {
        advance();
        return exit_code_;
    }

private:
    enum class Script : std::uint8_t { None, Hang, Slow, ExitAfterEnd };

    void push_message(const scan::Message& message) {
        std::vector<std::byte> frame;
        (void)scan::encode(message, frame);
        output_.insert(output_.end(), frame.begin(), frame.end());
    }

    static scan::PluginInfo info_for(const std::string& name) {
        scan::PluginInfo info;
        info.descriptor.id = "org.fake." + name;
        info.descriptor.name = name;
        info.layout.inputs = {2};
        info.layout.outputs = {2};
        info.flags = scan::kInfoInstantiated;
        info.format_major = 1;
        return info;
    }

    void start(const scan::ProbeMsg& probe) {
        seq_ = probe.seq;
        const std::string name = std::filesystem::path(std::u8string(probe.path.begin(), probe.path.end()))
                                     .stem()
                                     .string();
        const auto starts = [&](const char* prefix) { return name.rfind(prefix, 0) == 0; };
        push_message(scan::BeginMsg{seq_});
        if (starts("empty")) {
            push_message(scan::EndMsg{seq_, scan::ProbeResult::Ok, 0, ""});
        } else if (starts("fail")) {
            push_message(scan::EndMsg{seq_, scan::ProbeResult::LoadFailed, 193, "not a module"});
        } else if (starts("crash")) {
            exit_code_ = 0xC0000005u;
        } else if (starts("hang")) {
            script_ = Script::Hang;
            next_beat_ = std::chrono::steady_clock::now();
        } else if (starts("silent")) {
            // nothing more
        } else if (starts("slow")) {
            script_ = Script::Slow;
            next_beat_ = std::chrono::steady_clock::now();
            finish_at_ = next_beat_ + std::chrono::milliseconds(150);
            name_ = name;
        } else if (starts("garbage")) {
            const std::byte frame[] = {std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0}, std::byte{0x63}};
            output_.insert(output_.end(), std::begin(frame), std::end(frame));
        } else if (starts("toomany")) {
            for (std::uint32_t i = 0; i <= scan::kMaxPluginsPerModule; ++i) {
                push_message(scan::PluginMsg{seq_, info_for(name + std::to_string(i))});
            }
            push_message(scan::EndMsg{seq_, scan::ProbeResult::Ok, 0, ""});
        } else {
            push_message(scan::PluginMsg{seq_, info_for(name)});
            push_message(scan::EndMsg{seq_, scan::ProbeResult::Ok, 0, ""});
            if (starts("exitafter")) {
                script_ = Script::ExitAfterEnd;
            } else if (starts("latebeat")) {
                push_message(scan::HeartbeatMsg{seq_});
            }
        }
    }

    void advance() {
        const auto now = std::chrono::steady_clock::now();
        switch (script_) {
        case Script::None:
            break;
        case Script::Hang:
            while (next_beat_ <= now) {
                push_message(scan::HeartbeatMsg{seq_});
                next_beat_ += std::chrono::milliseconds(10);
            }
            break;
        case Script::Slow:
            while (next_beat_ <= now && next_beat_ < finish_at_) {
                push_message(scan::HeartbeatMsg{seq_});
                next_beat_ += std::chrono::milliseconds(10);
            }
            if (now >= finish_at_) {
                push_message(scan::PluginMsg{seq_, info_for(name_)});
                push_message(scan::EndMsg{seq_, scan::ProbeResult::Ok, 0, ""});
                script_ = Script::None;
            }
            break;
        case Script::ExitAfterEnd:
            if (output_.empty()) {
                exit_code_ = 1;
                script_ = Script::None;
            }
            break;
        }
    }

    std::shared_ptr<FakeStats> stats_;
    scan::FrameReader reader_;
    std::deque<std::byte> output_;
    std::optional<std::uint32_t> exit_code_;
    Script script_ = Script::None;
    std::uint32_t seq_ = 0;
    std::chrono::steady_clock::time_point next_beat_{};
    std::chrono::steady_clock::time_point finish_at_{};
    std::string name_;
};

class FakeLauncher final : public scan::IScannerLauncher {
public:
    std::shared_ptr<FakeStats> stats = std::make_shared<FakeStats>();
    bool fail = false;

    std::unique_ptr<scan::IScannerChannel> launch(std::string& error) override {
        if (fail) {
            error = "launch refused by the test";
            return nullptr;
        }
        stats->launches.fetch_add(1);
        return std::make_unique<FakeScanner>(stats);
    }
};

} // namespace hp::test
