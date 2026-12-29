// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// hp-render: renders a graph offline to a WAV file, deterministically.
//
//   hp-render --graph mix --seconds 2 --out mix.wav
//   hp-render --graph impulse --frames 4096 --format int24 --out impulse.wav --expect-hash <hex>
//   hp-render --list
//
// The same graph and options give a byte-identical file on every run, for any --block and
// --workers value. The tool prints the FNV-1a 64-bit hash of the file; with --expect-hash it
// exits with status 1 if the hash differs. No UI toolkit, no device, no network.
//
// Exit status: 0 success, 1 hash mismatch, 2 usage error, 3 render or file error.

#include "hp/audio/sample_format.hpp"
#include "hp/audio/wav.hpp"
#include "hp/render/offline.hpp"

#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

constexpr int kExitOk = 0;
constexpr int kExitMismatch = 1;
constexpr int kExitUsage = 2;
constexpr int kExitError = 3;

constexpr std::uint64_t kMaxFrames = 192000ull * 60ull * 60ull; // one hour at 192 kHz

void usage(std::ostream& out) {
    out << "usage: hp-render --graph NAME (--seconds S | --frames N) --out FILE [options]\n"
           "       hp-render --list\n"
           "\n"
           "options:\n"
           "  --rate HZ          sample rate (default 48000)\n"
           "  --channels N       channels, 1-8 (default 2)\n"
           "  --block N          frames per engine call (default 256)\n"
           "  --max-block N      largest block of the render plan (default 1024)\n"
           "  --workers N        helper threads (default 0)\n"
           "  --format F         float32 | int16 | int24 | int32 (default float32)\n"
           "  --iterations N     filter cost of the mix graph (default 4)\n"
           "  --force            replace FILE if it exists\n"
           "  --expect-hash HEX  exit with status 1 unless the file hash is HEX\n"
           "  --quiet            print only the hash\n";
}

template <class T>
std::optional<T> parse_unsigned(std::string_view text) {
    T value{};
    const char* end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

std::optional<double> parse_seconds(std::string_view text) {
    // Accept "N" or "N.M" with up to six decimals, without locale-dependent parsing.
    const std::size_t dot = text.find('.');
    const std::string_view whole = text.substr(0, dot);
    const auto integer = parse_unsigned<std::uint64_t>(whole.empty() ? std::string_view("0") : whole);
    if (!integer) {
        return std::nullopt;
    }
    double value = static_cast<double>(*integer);
    if (dot != std::string_view::npos) {
        const std::string_view frac = text.substr(dot + 1);
        if (frac.empty() || frac.size() > 6) {
            return std::nullopt;
        }
        const auto digits = parse_unsigned<std::uint64_t>(frac);
        if (!digits) {
            return std::nullopt;
        }
        double scale = 1.0;
        for (std::size_t i = 0; i < frac.size(); ++i) {
            scale *= 10.0;
        }
        value += static_cast<double>(*digits) / scale;
    }
    return value;
}

std::optional<hp::audio::SampleFormat> parse_format(std::string_view text) {
    using hp::audio::SampleFormat;
    if (text == "float32" || text == "f32") {
        return SampleFormat::Float32;
    }
    if (text == "int16" || text == "s16") {
        return SampleFormat::Int16;
    }
    if (text == "int24" || text == "s24") {
        return SampleFormat::Int24Packed;
    }
    if (text == "int32" || text == "s32") {
        return SampleFormat::Int32;
    }
    return std::nullopt;
}

struct Options {
    std::string graph;
    std::optional<double> seconds;
    std::optional<std::uint64_t> frames;
    std::string out;
    std::uint32_t rate = 48000;
    std::uint32_t channels = 2;
    std::uint32_t block = 256;
    std::uint32_t max_block = 1024;
    unsigned workers = 0;
    std::uint32_t iterations = 4;
    hp::audio::SampleFormat format = hp::audio::SampleFormat::Float32;
    bool force = false;
    bool quiet = false;
    bool list = false;
    std::optional<std::string> expect;
};

/// Returns an error message, or an empty string on success.
std::string parse(int argc, char** argv, Options& o) {
    std::vector<std::string_view> args;
    for (int i = 1; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string_view a = args[i];
        auto value = [&]() -> std::optional<std::string_view> {
            if (i + 1 >= args.size()) {
                return std::nullopt;
            }
            return args[++i];
        };
        auto need = [&](std::optional<std::string_view> v) -> std::string_view { return v ? *v : std::string_view{}; };
        if (a == "--help" || a == "-h") {
            return "help";
        }
        if (a == "--list") {
            o.list = true;
        } else if (a == "--force") {
            o.force = true;
        } else if (a == "--quiet") {
            o.quiet = true;
        } else if (a == "--graph" || a == "--out" || a == "--expect-hash" || a == "--format" || a == "--seconds") {
            const auto v = value();
            if (!v) {
                return std::string("missing value for ") + std::string(a);
            }
            if (a == "--graph") {
                o.graph = std::string(*v);
            } else if (a == "--out") {
                o.out = std::string(*v);
            } else if (a == "--expect-hash") {
                o.expect = std::string(*v);
            } else if (a == "--format") {
                const auto f = parse_format(*v);
                if (!f) {
                    return "unknown format " + std::string(*v);
                }
                o.format = *f;
            } else {
                o.seconds = parse_seconds(*v);
                if (!o.seconds) {
                    return "invalid --seconds value " + std::string(*v);
                }
            }
        } else if (a == "--frames") {
            o.frames = parse_unsigned<std::uint64_t>(need(value()));
            if (!o.frames) {
                return "invalid --frames value";
            }
        } else if (a == "--rate" || a == "--channels" || a == "--block" || a == "--max-block" || a == "--workers" ||
                   a == "--iterations") {
            const auto v = parse_unsigned<std::uint32_t>(need(value()));
            if (!v) {
                return "invalid value for " + std::string(a);
            }
            if (a == "--rate") {
                o.rate = *v;
            } else if (a == "--channels") {
                o.channels = *v;
            } else if (a == "--block") {
                o.block = *v;
            } else if (a == "--max-block") {
                o.max_block = *v;
            } else if (a == "--workers") {
                o.workers = *v;
            } else {
                o.iterations = *v;
            }
        } else {
            return "unknown argument " + std::string(a);
        }
    }
    if (o.list) {
        return {};
    }
    if (o.graph.empty()) {
        return "--graph is required";
    }
    if (o.out.empty()) {
        return "--out is required";
    }
    if (o.seconds.has_value() == o.frames.has_value()) {
        return "give exactly one of --seconds and --frames";
    }
    if (o.rate < 8000 || o.rate > 384000) {
        return "--rate must be between 8000 and 384000";
    }
    if (o.channels == 0 || o.channels > 8) {
        return "--channels must be between 1 and 8";
    }
    if (o.block == 0 || o.max_block == 0 || o.max_block > 65536) {
        return "--block and --max-block must be between 1 and 65536";
    }
    if (o.workers > 64) {
        return "--workers must be at most 64";
    }
    if (o.seconds) {
        const double frames = *o.seconds * static_cast<double>(o.rate);
        if (frames > static_cast<double>(kMaxFrames)) {
            return "render too long";
        }
        o.frames = static_cast<std::uint64_t>(frames + 0.5);
    }
    if (*o.frames > kMaxFrames) {
        return "render too long";
    }
    return {};
}

/// Creates `path` for writing only if nothing of that name exists (exclusive creation), so that
/// an existing file, or a link planted under that name, is never truncated or written through.
/// `existed` tells whether the name was taken.
std::FILE* create_new(const std::filesystem::path& path, bool& existed) {
    std::FILE* file = nullptr;
#if defined(_WIN32)
    const errno_t error = _wfopen_s(&file, path.c_str(), L"wbx");
    existed = error == EEXIST;
    return error == 0 ? file : nullptr;
#else
    file = std::fopen(path.c_str(), "wbx");
    existed = file == nullptr && errno == EEXIST;
    return file;
#endif
}

/// AtomicFile-style output: the bytes go to a newly created FILE.partial, which then becomes FILE
/// in one step. With `force` it replaces FILE (rename); without, it is linked in under the name
/// FILE, which fails if FILE exists, so an existing file is never replaced even if it appears
/// while the tool runs. File systems without hard links reserve the name by creating an empty
/// FILE exclusively first, then rename over that file.
bool write_file(const std::filesystem::path& path, const std::vector<std::byte>& bytes, bool force, std::string& error) {
    std::error_code ec;
    std::filesystem::path partial = path;
    partial += ".partial";
    // The temporary file is replaced too, so it gets the same protection as the output. With
    // --force a leftover is removed and a new file created in its place, never written through.
    if (force) {
        std::filesystem::remove(partial, ec);
        if (ec) {
            error = "cannot remove the temporary file FILE.partial";
            return false;
        }
    }
    bool existed = false;
    std::FILE* file = create_new(partial, existed);
    if (file == nullptr) {
        error = existed ? "temporary file FILE.partial exists (use --force to replace it)"
                        : "cannot create the output file";
        return false;
    }
    const bool written = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    const bool closed = std::fclose(file) == 0;
    if (!written || !closed) {
        error = "cannot write the output file";
        std::filesystem::remove(partial, ec);
        return false;
    }
    if (force) {
        std::filesystem::rename(partial, path, ec);
    } else {
        std::filesystem::create_hard_link(partial, path, ec);
        if (!ec) {
            std::filesystem::remove(partial, ec);
            return true; // FILE is complete; at worst FILE.partial is left behind
        }
        if (ec != std::errc::file_exists) {
            // No hard links here: reserve the name, then replace the empty file just created.
            std::FILE* placeholder = create_new(path, existed);
            if (placeholder != nullptr) {
                std::fclose(placeholder);
                std::filesystem::rename(partial, path, ec);
                if (ec) {
                    std::error_code ignored;
                    std::filesystem::remove(path, ignored);
                }
            } else if (existed) {
                ec = std::make_error_code(std::errc::file_exists);
            }
        }
    }
    if (ec) {
        error = ec == std::errc::file_exists ? "output file exists (use --force to replace it)"
                                             : "cannot move the output file into place";
        std::filesystem::remove(partial, ec);
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    Options options;
    const std::string problem = parse(argc, argv, options);
    if (problem == "help") {
        usage(std::cout);
        return kExitOk;
    }
    if (!problem.empty()) {
        std::cerr << "hp-render: " << problem << "\n";
        usage(std::cerr);
        return kExitUsage;
    }
    if (options.list) {
        for (const std::string_view name : hp::render::preset_names()) {
            std::cout << name << "  " << hp::render::preset_description(name) << "\n";
        }
        return kExitOk;
    }

    hp::render::PresetOptions preset;
    preset.channels = options.channels;
    preset.max_block = options.max_block;
    preset.filter_iterations = options.iterations;
    const auto graph = hp::render::make_preset(options.graph, preset);
    if (!graph) {
        std::cerr << "hp-render: unknown graph " << options.graph << " (see --list)\n";
        return kExitUsage;
    }

    hp::render::OfflineOptions render;
    render.sample_rate = options.rate;
    render.frames = *options.frames;
    render.callback_frames = options.block;
    render.workers = options.workers;
    render.format = options.format;

    hp::render::OfflineResult result;
    try {
        result = hp::render::render_offline(*graph, render);
    } catch (const std::exception& e) {
        std::cerr << "hp-render: " << e.what() << "\n";
        return kExitError;
    }

    std::string error;
    if (!write_file(std::filesystem::path(options.out), result.wav, options.force, error)) {
        std::cerr << "hp-render: " << error << "\n";
        return kExitError;
    }

    const std::string hash = hp::audio::hash_hex(result.hash);
    if (options.quiet) {
        std::cout << hash << "\n";
    } else {
        std::cout << "graph:        " << options.graph << "\n"
                  << "frames:       " << result.frames << "\n"
                  << "rate:         " << options.rate << "\n"
                  << "channels:     " << result.channels << "\n"
                  << "format:       " << hp::audio::to_string(options.format) << "\n"
                  << "plan latency: " << result.plan_latency << " frames\n"
                  << "bytes:        " << result.wav.size() << "\n"
                  << "fnv1a64:      " << hash << "\n";
    }
    if (options.expect && *options.expect != hash) {
        std::cerr << "hp-render: hash mismatch: expected " << *options.expect << ", got " << hash << "\n";
        return kExitMismatch;
    }
    return kExitOk;
}
