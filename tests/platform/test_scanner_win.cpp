// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Integration tests for hp-scanner.exe and the restricted library loader, using only the in-tree
// test plugins:
//
//   - a scan of a folder with well-behaved, crashing, hanging, slow, refusing and broken modules
//     attributes each result to the right module, and a rescan of the unchanged folder starts no
//     process and takes a small fraction of the first scan's time
//   - the planted-library matrix: a plugin's dependency that is absent from the plugin's folder
//     is never taken from the scanner's current directory, from PATH or from the scanner's own
//     folder, while a copy in the plugin's folder is used
//   - command-line quoting matches the rules the C runtime uses to split it again
//   - cache entries under a folder whose access-control list denies listing are kept

#include "hp/platform/win/library.hpp"
#include "hp/platform/win/process.hpp"
#include "hp/plugin_clap/clap.hpp"
#include "hp/scan/fingerprint.hpp"
#include "hp/scan/scanner.hpp"
#include "support/temp_dir.hpp"

#include <windows.h>

#include <aclapi.h>
#include <shellapi.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace win = hp::platform::win;
using namespace hp::scan;
using hp::test::TempDir;

namespace {

const fs::path kScanner = HP_TEST_SCANNER_EXE;
const fs::path kGood = HP_TEST_PLUGIN_GOOD;
const fs::path kCrash = HP_TEST_PLUGIN_CRASH;
const fs::path kHang = HP_TEST_PLUGIN_HANG;
const fs::path kSlow = HP_TEST_PLUGIN_SLOW;
const fs::path kBadVersion = HP_TEST_PLUGIN_BADVERSION;
const fs::path kInitFail = HP_TEST_PLUGIN_INITFAIL;
const fs::path kNeedsDep = HP_TEST_PLUGIN_NEEDSDEP;
const fs::path kDepGenuine = HP_TEST_DEP_GENUINE;
const fs::path kDepPlanted = HP_TEST_DEP_PLANTED;
constexpr const wchar_t* kDepName = L"hp_test_dep.dll";

ScanOptions test_options() {
    ScanOptions options;
    options.probe_timeout = std::chrono::milliseconds(4000);
    options.heartbeat_timeout = std::chrono::milliseconds(2000);
    options.startup_timeout = std::chrono::milliseconds(10000);
    options.exit_timeout = std::chrono::milliseconds(2000);
    return options;
}

win::ScannerLaunchOptions launch_options() {
    win::ScannerLaunchOptions options;
    options.executable = kScanner;
    options.heartbeat_ms = 100;
    return options;
}

std::string key(const fs::path& file) {
    return path_to_utf8(file.lexically_normal());
}

void put_file(const fs::path& from, const fs::path& to) {
    fs::create_directories(to.parent_path());
    fs::copy_file(from, to, fs::copy_options::overwrite_existing);
}

const CacheEntry& entry(const ScanCache& cache, const fs::path& file) {
    const CacheEntry* found = cache.find(key(file));
    INFO(key(file));
    REQUIRE(found != nullptr);
    return *found;
}

/// Scans `folder` with the real scanner and returns the cache entry of `module`.
CacheEntry scan_one(const fs::path& folder, const fs::path& module, win::ScannerLaunchOptions launch) {
    win::WinScannerLauncher launcher(std::move(launch));
    ScanCache cache;
    const std::vector<fs::path> roots = {folder};
    const ScanReport report = run_scan(roots, cache, launcher, test_options());
    INFO(report.launch_error);
    REQUIRE(report.launch_error.empty());
    return entry(cache, module);
}

/// Sanitizer builds load their run-time library from PATH. The tests that replace the scanner's
/// PATH append that library's folder (after the folders under test) so that the scanner starts.
HMODULE sanitizer_runtime() {
    return GetModuleHandleW(L"clang_rt.asan_dynamic-x86_64.dll");
}

std::wstring runtime_path_suffix() {
    const HMODULE runtime = sanitizer_runtime();
    if (runtime == nullptr) {
        return {};
    }
    wchar_t file[MAX_PATH + 1] = {};
    const DWORD length = GetModuleFileNameW(runtime, file, MAX_PATH);
    REQUIRE(length > 0);
    REQUIRE(length < MAX_PATH);
    return L";" + fs::path(file).parent_path().wstring();
}

std::string plugin_description(const CacheEntry& e) {
    REQUIRE(e.plugins.size() == 1);
    return e.plugins.front().descriptor.description;
}

/// Replaces a folder's access-control list with an empty, protected one, so that nobody can list
/// it, and puts the inherited list back when it goes away. The owner keeps the right to change
/// the list, so the restore works without any privilege.
class ListingDenied {
public:
    explicit ListingDenied(fs::path folder) : folder_(std::move(folder)) {
        REQUIRE(InitializeAcl(reinterpret_cast<PACL>(acl_), sizeof(acl_), ACL_REVISION));
        applied_ = set(PROTECTED_DACL_SECURITY_INFORMATION);
        REQUIRE(applied_);
    }
    ~ListingDenied() {
        if (applied_) {
            (void)set(UNPROTECTED_DACL_SECURITY_INFORMATION);
        }
    }
    ListingDenied(const ListingDenied&) = delete;
    ListingDenied& operator=(const ListingDenied&) = delete;
    ListingDenied(ListingDenied&&) = delete;
    ListingDenied& operator=(ListingDenied&&) = delete;

private:
    bool set(SECURITY_INFORMATION protection) {
        return SetNamedSecurityInfoW(const_cast<wchar_t*>(folder_.c_str()), SE_FILE_OBJECT,
                                     DACL_SECURITY_INFORMATION | protection, nullptr, nullptr,
                                     reinterpret_cast<PACL>(acl_), nullptr) == ERROR_SUCCESS;
    }

    fs::path folder_;
    alignas(DWORD) unsigned char acl_[sizeof(ACL)] = {};
    bool applied_ = false;
};

} // namespace

TEST_CASE("the scanner attributes every result to its module and a rescan is fast", "[scanner]") {
    const TempDir dir("scan");
    const fs::path plugins = dir.path() / "plugins";
    put_file(kGood, plugins / "good.clap");
    put_file(kCrash, plugins / "crash.clap");
    put_file(kHang, plugins / "hang.clap");
    put_file(kSlow, plugins / "slow.clap");
    put_file(kBadVersion, plugins / "badversion.clap");
    put_file(kInitFail, plugins / "initfail.clap");
    put_file(kNeedsDep, plugins / "deps" / "needsdep.clap");
    put_file(kDepGenuine, plugins / "deps" / kDepName);
    put_file(kDepGenuine, plugins / "noentry.clap"); // a valid DLL without a clap_entry export
    dir.write("plugins/notpe.clap", "this is not a module");
    dir.write("plugins/empty.clap", "");

    win::WinScannerLauncher launcher(launch_options());
    ScanCache cache;
    const std::vector<fs::path> roots = {plugins};
    const ScanReport first = run_scan(roots, cache, launcher, test_options());
    INFO(first.launch_error);
    REQUIRE(first.launch_error.empty());
    REQUIRE(first.modules.size() == 10);
    CHECK(first.probes == 10);

    const CacheEntry& good = entry(cache, plugins / "good.clap");
    CHECK(good.state == EntryState::Ok);
    REQUIRE(good.plugins.size() == 2);
    CHECK(good.plugins[0].descriptor.id == "org.handuphase.test.gain");
    CHECK(good.plugins[1].descriptor.id == "org.handuphase.test.synth");
    CHECK(good.plugins[0].layout.outputs == std::vector<std::uint32_t>{2});

    const CacheEntry& crash = entry(cache, plugins / "crash.clap");
    CHECK(crash.state == EntryState::Crashed);
    if (sanitizer_runtime() == nullptr) {
        CHECK(crash.exit_code == 0xC0000005u); // the sanitizer reports the fault and exits with 1
    } else {
        CHECK(crash.exit_code != 0u);
    }

    const CacheEntry& hang = entry(cache, plugins / "hang.clap");
    CHECK(hang.state == EntryState::Hung);

    const CacheEntry& slow = entry(cache, plugins / "slow.clap");
    CHECK(slow.state == EntryState::Ok);
    CHECK(slow.plugins.size() == 1);

    const CacheEntry& badversion = entry(cache, plugins / "badversion.clap");
    CHECK(badversion.state == EntryState::Failed);
    CHECK(badversion.result == ProbeResult::IncompatibleVersion);

    const CacheEntry& initfail = entry(cache, plugins / "initfail.clap");
    CHECK(initfail.state == EntryState::Failed);
    CHECK(initfail.result == ProbeResult::InitFailed);

    const CacheEntry& noentry = entry(cache, plugins / "noentry.clap");
    CHECK(noentry.state == EntryState::Failed);
    CHECK(noentry.result == ProbeResult::NoEntry);

    const CacheEntry& notpe = entry(cache, plugins / "notpe.clap");
    CHECK(notpe.state == EntryState::Failed);
    CHECK(notpe.result == ProbeResult::LoadFailed);
    CHECK(notpe.os_error == ERROR_BAD_EXE_FORMAT);

    const CacheEntry& empty = entry(cache, plugins / "empty.clap");
    CHECK(empty.state == EntryState::Failed);
    CHECK(empty.result == ProbeResult::LoadFailed);

    const CacheEntry& needsdep = entry(cache, plugins / "deps" / "needsdep.clap");
    CHECK(needsdep.state == EntryState::Ok);
    CHECK(plugin_description(needsdep) == "dep:genuine");

    for (const auto& [path, e] : cache.entries()) {
        CHECK(e.state != EntryState::InProgress);
    }

    // The cache survives a save and load, and a rescan of the unchanged folder uses it alone.
    const fs::path cache_file = dir.path() / "scan.cache";
    REQUIRE(cache.save(cache_file));
    ScanCache loaded;
    REQUIRE(loaded.load(cache_file) == CacheLoadStatus::Loaded);
    const ScanReport second = run_scan(roots, loaded, launcher, test_options());
    CHECK(second.processes_started == 0);
    CHECK(second.probes == 0);
    CHECK(second.hashed == 0);
    CHECK(loaded.entries() == cache.entries());
    const double ratio = static_cast<double>(second.elapsed.count()) / static_cast<double>(first.elapsed.count());
    INFO("first scan " << first.elapsed.count() / 1000000 << " ms, rescan " << second.elapsed.count() / 1000
                       << " us, ratio " << ratio);
    CHECK(ratio < 0.10);
}

TEST_CASE("an asynchronous scan returns at once and can be cancelled during a hang", "[scanner]") {
    const TempDir dir("async");
    const fs::path plugins = dir.path() / "plugins";
    put_file(kHang, plugins / "a_hang.clap");
    put_file(kGood, plugins / "b_good.clap");
    auto launcher = std::make_shared<win::WinScannerLauncher>(launch_options());
    ScanOptions options = test_options();
    options.probe_timeout = std::chrono::milliseconds(60000);

    const auto start = std::chrono::steady_clock::now();
    AsyncScan scan({plugins}, ScanCache{}, launcher, options);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(250));
    CHECK_FALSE(scan.done());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (scan.progress().probing.load() == 0 && std::chrono::steady_clock::now() < deadline) {
        Sleep(5);
    }
    REQUIRE(scan.progress().probing.load() == 1);
    Sleep(300); // well inside the hanging init
    scan.cancel();
    const auto cancelled = std::chrono::steady_clock::now();
    AsyncScan::Result result = scan.wait();
    CHECK(std::chrono::steady_clock::now() - cancelled < std::chrono::seconds(5));
    CHECK(result.report.cancelled);
    CHECK(result.report.modules.size() == 2);
    for (const ModuleReport& m : result.report.modules) {
        CHECK(m.outcome == Outcome::Cancelled);
    }
    CHECK(result.cache.size() == 0);
}

TEST_CASE("planted-library matrix: a dependency is found only in the plugin's folder", "[scanner][dll]") {
    const TempDir dir("dll");
    const fs::path with_dep = dir.path() / "with-dep";
    const fs::path without_dep = dir.path() / "without-dep";
    const fs::path planted = dir.path() / "planted";
    put_file(kNeedsDep, with_dep / "needsdep.clap");
    put_file(kDepGenuine, with_dep / kDepName);
    put_file(kNeedsDep, without_dep / "needsdep.clap");
    put_file(kDepPlanted, planted / kDepName);
    const std::wstring system_path = win::system_directory().wstring() + runtime_path_suffix();

    SECTION("dependency in the plugin's folder: loads the genuine copy") {
        const CacheEntry e = scan_one(with_dep, with_dep / "needsdep.clap", launch_options());
        CHECK(e.state == EntryState::Ok);
        CHECK(plugin_description(e) == "dep:genuine");
    }
    SECTION("genuine copy in the plugin's folder and planted copies elsewhere: the genuine one wins") {
        win::ScannerLaunchOptions launch = launch_options();
        launch.working_directory = planted;
        launch.path_variable = planted.wstring() + L";" + system_path;
        const CacheEntry e = scan_one(with_dep, with_dep / "needsdep.clap", launch);
        CHECK(e.state == EntryState::Ok);
        CHECK(plugin_description(e) == "dep:genuine");
    }
    SECTION("planted copy in the scanner's current directory: not loaded") {
        win::ScannerLaunchOptions launch = launch_options();
        launch.working_directory = planted;
        const CacheEntry e = scan_one(without_dep, without_dep / "needsdep.clap", launch);
        CHECK(e.state == EntryState::Failed);
        CHECK(e.result == ProbeResult::LoadFailed);
        CHECK(e.os_error == ERROR_MOD_NOT_FOUND);
    }
    SECTION("planted copy in a folder on PATH: not loaded") {
        win::ScannerLaunchOptions launch = launch_options();
        launch.path_variable = planted.wstring() + L";" + system_path;
        const CacheEntry e = scan_one(without_dep, without_dep / "needsdep.clap", launch);
        CHECK(e.state == EntryState::Failed);
        CHECK(e.os_error == ERROR_MOD_NOT_FOUND);
    }
    SECTION("planted copy next to the scanner executable: not loaded") {
        const fs::path app = dir.path() / "app";
        put_file(kScanner, app / kScanner.filename());
        put_file(kDepPlanted, app / kDepName);
        win::ScannerLaunchOptions launch = launch_options();
        launch.executable = app / kScanner.filename();
        launch.working_directory = app;
        launch.path_variable = app.wstring() + L";" + system_path;
        const CacheEntry e = scan_one(without_dep, without_dep / "needsdep.clap", launch);
        CHECK(e.state == EntryState::Failed);
        CHECK(e.os_error == ERROR_MOD_NOT_FOUND);
    }
    SECTION("in-process restricted load ignores the current directory") {
        REQUIRE_FALSE(win::is_module_loaded(kDepName));
        wchar_t previous[MAX_PATH + 1] = {};
        REQUIRE(GetCurrentDirectoryW(MAX_PATH, previous) != 0);
        REQUIRE(SetCurrentDirectoryW(planted.c_str()));
        const win::LoadedLibrary loaded = win::load_library_restricted(without_dep / "needsdep.clap");
        REQUIRE(SetCurrentDirectoryW(previous));
        CHECK(loaded.handle == nullptr);
        CHECK(loaded.error == ERROR_MOD_NOT_FOUND);
        CHECK_FALSE(win::is_module_loaded(kDepName));
    }
    SECTION("control: a search that includes the planted folder does load the planted copy") {
        // Shows that the fixture detects planting: with the planted folder added to the search,
        // the same plugin loads and reports the planted dependency.
        REQUIRE_FALSE(win::is_module_loaded(kDepName));
        DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(planted.c_str());
        REQUIRE(cookie != nullptr);
        HMODULE module = LoadLibraryExW((without_dep / "needsdep.clap").c_str(), nullptr,
                                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_USER_DIRS |
                                            LOAD_LIBRARY_SEARCH_SYSTEM32);
        RemoveDllDirectory(cookie);
        REQUIRE(module != nullptr);
        HMODULE dep = GetModuleHandleW(kDepName);
        REQUIRE(dep != nullptr);
        using Marker = const char* (*)();
        const auto marker = reinterpret_cast<Marker>(reinterpret_cast<void*>(GetProcAddress(dep, "hp_test_dep_marker")));
        REQUIRE(marker != nullptr);
        CHECK(std::string(marker()) == "planted");
        FreeLibrary(module);
        CHECK_FALSE(win::is_module_loaded(kDepName));
    }
}

TEST_CASE("load_module opens a CLAP module from disk", "[scanner][clap]") {
    std::string error;
    const auto module = hp::plugin_clap::load_module(kGood, error);
    INFO(error);
    REQUIRE(module != nullptr);
    CHECK(module->descriptors().size() == 2);
    auto instance = module->create("org.handuphase.test.gain", {}, error);
    REQUIRE(instance != nullptr);
    CHECK(instance->param_count() == 2);

    CHECK(hp::plugin_clap::load_module(kBadVersion, error) == nullptr);
    CHECK(hp::plugin_clap::load_module(fs::path(L"relative.clap"), error) == nullptr);
    CHECK(hp::plugin_clap::load_module(kDepGenuine, error) == nullptr); // no clap_entry
}

TEST_CASE("the restricted loader refuses relative, device and missing paths", "[scanner][dll]") {
    CHECK(win::load_library_restricted(L"kernel32.dll").handle == nullptr);
    CHECK(win::load_library_restricted(L"\\\\.\\C:\\x.dll").handle == nullptr);
    CHECK(win::load_library_restricted(L"\\\\?\\GLOBALROOT\\Device\\x.dll").handle == nullptr);
    // Object names are case-insensitive and '/' works as a separator in these prefixes. Use a
    // real file behind each spelling, so that only the prefix check can refuse it.
    const std::wstring kernel_volume_path = win::system_directory().wstring().substr(2) + L"\\kernel32.dll";
    wchar_t volume[MAX_PATH + 1] = {};
    REQUIRE(QueryDosDeviceW(win::system_directory().wstring().substr(0, 2).c_str(), volume, MAX_PATH) != 0);
    for (const std::wstring& prefix : {std::wstring(L"\\\\?\\globalroot"), std::wstring(L"\\\\?\\GlobalRoot"),
                                       std::wstring(L"//?/GLOBALROOT")}) {
        const fs::path spelled = prefix + volume + kernel_volume_path;
        INFO(spelled.string());
        const win::LoadedLibrary loaded = win::load_library_restricted(spelled);
        CHECK(loaded.handle == nullptr);
        CHECK(loaded.error == ERROR_BAD_PATHNAME);
    }
    CHECK(win::load_library_restricted(L"//./C:/x.dll").error == ERROR_BAD_PATHNAME);
    CHECK(win::load_library_restricted(win::system_directory() / L"no-such-module.dll").handle == nullptr);
    CHECK(win::load_library_restricted(win::system_directory()).handle == nullptr);
    const win::LoadedLibrary kernel = win::load_library_restricted(win::system_directory() / L"kernel32.dll");
    CHECK(kernel.handle != nullptr);
    CHECK(win::library_symbol(kernel.handle, "GetTickCount64") != nullptr);
    CHECK(win::library_symbol(kernel.handle, "NoSuchFunction") == nullptr);
}

TEST_CASE("command-line quoting round-trips through the system's splitter", "[scanner][quote]") {
    const std::vector<std::wstring> arguments = {
        L"C:\\Program Files\\app\\hp-scanner.exe",
        L"plain",
        L"",
        L"with space",
        L"tab\there",
        L"quote\"inside",
        L"trailing\\",
        L"trailing space\\",
        L"many\\\\\\\"slashes",
        L"\\\\server\\share\\",
        L"\"",
        L"\\\"",
        L"--in",
        L"1234",
    };
    const std::wstring line = win::build_command_line(arguments);
    int count = 0;
    LPWSTR* split = CommandLineToArgvW(line.c_str(), &count);
    REQUIRE(split != nullptr);
    REQUIRE(count == static_cast<int>(arguments.size()));
    for (int i = 0; i < count; ++i) {
        CHECK(std::wstring(split[i]) == arguments[static_cast<std::size_t>(i)]);
    }
    LocalFree(split);
    CHECK_THROWS_AS(win::quote_argument(std::wstring(L"a\0b", 3)), std::invalid_argument);
}

TEST_CASE("cache entries under a folder that cannot be listed are kept", "[scanner][listing]") {
    const TempDir dir("locked");
    const fs::path root = dir.path() / "root";
    put_file(kGood, root / "open" / "good.clap");
    const fs::path locked = root / "locked";
    put_file(kGood, locked / "crashed.clap");
    ScanCache cache;
    CacheEntry kept;
    kept.path = key(locked / "crashed.clap");
    kept.state = EntryState::Crashed;
    cache.put(kept);
    CacheEntry gone;
    gone.path = key(root / "open" / "gone.clap");
    gone.state = EntryState::Ok;
    cache.put(gone);

    const ListingDenied deny(locked);
    std::error_code ec;
    const fs::directory_iterator probe(locked, ec);
    REQUIRE(ec);

    win::WinScannerLauncher launcher(launch_options());
    const std::vector<fs::path> roots = {root};
    const ScanReport report = run_scan(roots, cache, launcher, test_options());
    INFO(report.launch_error);
    CHECK_FALSE(report.truncated);
    REQUIRE(report.modules.size() == 1);
    CHECK(report.modules.front().path == key(root / "open" / "good.clap"));
    REQUIRE(report.removed.size() == 1);
    CHECK(report.removed.front() == gone.path);
    REQUIRE(cache.find(kept.path) != nullptr);
    CHECK(cache.find(kept.path)->state == EntryState::Crashed);
}
