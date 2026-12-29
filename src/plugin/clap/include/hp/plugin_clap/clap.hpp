// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp_plugin_clap: the CLAP adapter (ADR 0004 item 2).
//
// ClapModule owns an initialised CLAP entry point and creates hp::plugin::PluginInstance objects
// for the plugins its factory offers. Each instance carries the host side of the CLAP interface:
//
//   thread-check  "main" is the thread that created the instance; "audio" is any thread inside
//                 process() or inside a thread-pool task started from it (engine workers)
//   thread-pool   tasks run on HostOptions::task_pool when one is given, free and its helpers
//                 have left every earlier job, otherwise serially on the calling audio thread;
//                 request_exec() returns once every task has finished (CLAP requires it)
//   log, params, state, latency, audio-ports, tail: requests (from any thread) only set flags;
//                 main_thread_tick() runs the main-thread callback, flushes the parameters of an
//                 inactive plugin, and returns the rest as hp::plugin::kHostRequest* bits for
//                 the host (restart, process, latency, parameter rescan, state dirty), which
//                 hp::plugin::PluginHost carries out
//   note ids      every note-on reaches the plugin with a concrete note id (generated when the
//                 source has none); note-offs, chokes and expressions addressed with wildcards are
//                 sent to each matching voice with its concrete id, port, channel and key, and
//                 the plugin's NOTE_END events are reported with the source's id and the voice's
//                 concrete port, channel and key. Parameter events are passed unchanged.
//
// Every value read from the plugin is bounded: strings are cut to the hp::plugin limits and
// checked as UTF-8, port and parameter counts are capped, and state is limited to
// hp::plugin::kMaxStateBytes.
//
// describe_entry() is what the scanner process runs for one module: initialise the entry, list
// the factory's descriptors, optionally create each plugin to read its audio ports, and
// deinitialise.

#pragma once

#include "hp/engine/worker_pool.hpp"
#include "hp/plugin_api/instance.hpp"
#include "hp/scan/protocol.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct clap_plugin_entry;

namespace hp::plugin_clap {

/// Logging hook. Called on any thread, including audio threads, so it must be real-time safe.
using LogFunction = void (*)(void* user, std::int32_t severity, const char* message) noexcept;

struct HostOptions {
    /// Pool for the CLAP thread-pool extension. It must not be the pool that runs the engine's
    /// render plan, because plugins call it from inside that plan. It must outlive every
    /// instance created with it: an instance's destructor waits for the pool's helpers to be idle.
    /// Null: tasks run serially.
    engine::IWorkerPool* task_pool = nullptr;
    LogFunction log = nullptr;
    void* log_user = nullptr;
    std::uint32_t input_event_capacity = 1024; ///< events converted per process call
};

class ClapModule : public std::enable_shared_from_this<ClapModule> {
public:
    /// Calls entry->init(path). `keep_alive` (for example the loaded library) is released only
    /// after deinit has run and every instance is gone. Returns null and sets `error` on failure.
    static std::shared_ptr<ClapModule> open(const clap_plugin_entry* entry, const std::string& path_utf8,
                                            std::shared_ptr<void> keep_alive, std::string& error);
    ~ClapModule();
    ClapModule(const ClapModule&) = delete;
    ClapModule& operator=(const ClapModule&) = delete;
    ClapModule(ClapModule&&) = delete;
    ClapModule& operator=(ClapModule&&) = delete;

    [[nodiscard]] const std::vector<plugin::PluginDescriptor>& descriptors() const noexcept { return descriptors_; }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }

    /// Main thread. Creates and initialises the plugin with `id`. Returns null and sets `error`
    /// on failure. The instance keeps the module alive.
    std::unique_ptr<plugin::PluginInstance> create(std::string_view id, const HostOptions& options,
                                                   std::string& error);

private:
    struct Token {
        explicit Token() = default;
    };

public:
    ClapModule(Token, const clap_plugin_entry* entry, std::string path, std::shared_ptr<void> keep_alive);

private:
    const clap_plugin_entry* entry_;
    std::string path_;
    std::shared_ptr<void> keep_alive_;
    const void* factory_ = nullptr; // const clap_plugin_factory_t*
    std::vector<plugin::PluginDescriptor> descriptors_;
};

struct DescribeResult {
    scan::ProbeResult result = scan::ProbeResult::Ok;
    std::string detail;
    std::vector<scan::PluginInfo> plugins;
};

/// Probes an entry point the way the scanner does. With `instantiate`, each plugin is created,
/// initialised and destroyed again to read its audio ports and extension support.
[[nodiscard]] DescribeResult describe_entry(const clap_plugin_entry* entry, const std::string& path_utf8,
                                            bool instantiate = true);

#if defined(_WIN32)
/// Loads a CLAP module from an absolute path with the restricted DLL search (ADR 0013 rule 1)
/// and opens its entry point. Returns null and sets `error` on failure.
std::shared_ptr<ClapModule> load_module(const std::filesystem::path& file, std::string& error);
#endif

} // namespace hp::plugin_clap
