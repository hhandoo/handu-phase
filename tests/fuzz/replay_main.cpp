// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Driver for fuzz targets in builds without libFuzzer (MSVC, g++): runs the target on every
// file given (folders are read recursively) and optionally on simple random mutations of them.
// Fuzz builds with clang (-DHP_FUZZ=ON) link libFuzzer instead of this file.
//
//   hp_fuzz_<target> [--mutate=N] [--seed=S] <file or folder>...
//
// A failing input makes the target abort, which fails the test.

#include <algorithm>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <crtdbg.h>
#include <stdlib.h>
#endif

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

namespace fs = std::filesystem;

std::string read_all(const fs::path& p) {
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

/// The input being run, saved to a file if the target aborts.
const std::string* g_current = nullptr;

extern "C" void on_abort(int) {
    if (g_current != nullptr) {
        // Not async-signal-safe, but the process is ending anyway; this is a test driver.
        std::ofstream out("hp-fuzz-failure.bin", std::ios::binary | std::ios::trunc);
        out.write(g_current->data(), static_cast<std::streamsize>(g_current->size()));
        std::fputs("failing input written to hp-fuzz-failure.bin\n", stderr);
    }
    std::_Exit(1);
}

void run(const std::string& input) {
    g_current = &input;
    // Copy into an exactly sized buffer so that sanitizers catch reads past the end.
    std::vector<std::uint8_t> buf(input.begin(), input.end());
    (void)LLVMFuzzerTestOneInput(buf.data(), buf.size());
    g_current = nullptr;
}

/// Interesting bytes and tokens for JSON and paths.
constexpr std::string_view kTokens[] = {
    "{", "}", "[", "]", ",", ":", "\"", "\\", "\\u0000", "\\ud800", "\\udc00", "0", "-0", "1e999",
    "9223372036854775808", "-9223372036854775809", "1.5", "true", "null", "\"schema\"", "\"kind\"",
    "\"id\"", "\"tracks\"", "\"clips\"", "..", "/", "CON", "\xC0\xAF", "\xED\xA0\x80", "\xF4\x90\x80\x80",
    "\xEF\xBB\xBF", "~1", " ", ".", "\"x.ext\"",
};

std::string mutate(const std::string& base, const std::vector<std::string>& corpus, std::mt19937_64& rng) {
    std::string s = base;
    const int edits = 1 + static_cast<int>(rng() % 8);
    for (int e = 0; e < edits; ++e) {
        const std::size_t pos = s.empty() ? 0 : rng() % (s.size() + 1);
        switch (rng() % 7) {
        case 0: // flip a bit
            if (!s.empty()) {
                const std::size_t at = pos % s.size();
                const unsigned mask = 1u << (rng() % 8);
                s[at] = static_cast<char>(static_cast<unsigned char>(s[at]) ^ mask);
            }
            break;
        case 1: // random byte
            s.insert(s.begin() + static_cast<std::ptrdiff_t>(pos), static_cast<char>(rng() & 0xFF));
            break;
        case 2: { // delete a run
            const std::size_t n = std::min<std::size_t>(s.size() - std::min(pos, s.size()), 1 + rng() % 16);
            s.erase(std::min(pos, s.size()), n);
            break;
        }
        case 3: { // insert a token
            const std::string_view t = kTokens[rng() % std::size(kTokens)];
            s.insert(pos, t);
            break;
        }
        case 4: { // duplicate a run (deep nesting, repeated members)
            if (!s.empty()) {
                const std::size_t from = rng() % s.size();
                const std::size_t n = std::min<std::size_t>(s.size() - from, 1 + rng() % 64);
                const std::string chunk = s.substr(from, n);
                const int times = 1 + static_cast<int>(rng() % 4);
                for (int i = 0; i < times; ++i) {
                    s.insert(pos, chunk);
                }
            }
            break;
        }
        case 5: { // splice with another corpus input
            const std::string& other = corpus[rng() % corpus.size()];
            if (!other.empty()) {
                const std::size_t from = rng() % other.size();
                s = s.substr(0, pos) + other.substr(from);
            }
            break;
        }
        default: // change a digit
            if (!s.empty()) {
                const std::size_t at = pos % s.size();
                if (s[at] >= '0' && s[at] <= '9') {
                    s[at] = static_cast<char>('0' + rng() % 10);
                }
            }
            break;
        }
        if (s.size() > (1u << 20)) {
            s.resize(1u << 20);
        }
    }
    return s;
}

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    // No abort dialog: a failure must end the test, not wait for a click.
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    std::signal(SIGABRT, &on_abort);
    std::uint64_t mutations = 0;
    std::uint64_t seed = 1;
    std::vector<fs::path> files;
    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a.rfind("--mutate=", 0) == 0) {
            mutations = std::stoull(std::string(a.substr(9)));
        } else if (a.rfind("--seed=", 0) == 0) {
            seed = std::stoull(std::string(a.substr(7)));
        } else if (a.rfind("-", 0) == 0) {
            // libFuzzer-style options (for example -runs=) are accepted and ignored.
        } else {
            const fs::path p = fs::path(std::string(a));
            if (fs::is_directory(p)) {
                for (const auto& e : fs::recursive_directory_iterator(p)) {
                    if (e.is_regular_file()) {
                        files.push_back(e.path());
                    }
                }
            } else {
                files.push_back(p);
            }
        }
    }
    std::sort(files.begin(), files.end());
    std::vector<std::string> corpus;
    corpus.reserve(files.size());
    for (const fs::path& f : files) {
        corpus.push_back(read_all(f));
    }
    corpus.emplace_back(); // the empty input
    for (const std::string& input : corpus) {
        run(input);
    }
    std::mt19937_64 rng(seed);
    for (std::uint64_t i = 0; i < mutations; ++i) {
        const std::string input = mutate(corpus[i % corpus.size()], corpus, rng);
        run(input);
    }
    std::printf("ran %zu corpus inputs and %llu mutations (seed %llu)\n", corpus.size(),
                static_cast<unsigned long long>(mutations), static_cast<unsigned long long>(seed));
    return 0;
}
