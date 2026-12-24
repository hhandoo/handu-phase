// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "fuzz_targets.hpp"

#include "hp/scan/cache.hpp"
#include "hp/scan/protocol.hpp"
#include "hp/scan/sha256.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <span>
#include <vector>

namespace hp::fuzz {

namespace {

[[noreturn]] void fail(const char* what) {
    std::fputs("fuzz invariant broken: ", stderr);
    std::fputs(what, stderr);
    std::fputs("\n", stderr);
    std::abort();
}

void check(bool condition, const char* what) {
    if (!condition) {
        fail(what);
    }
}

std::span<const std::byte> as_bytes(const std::uint8_t* data, std::size_t size) {
    return {reinterpret_cast<const std::byte*>(data), size};
}

scan::PluginInfo sample_info() {
    scan::PluginInfo info;
    info.descriptor.id = "org.example.fuzz";
    info.descriptor.name = "Fuzz";
    info.descriptor.vendor = "Example";
    info.descriptor.version = "1.0";
    info.descriptor.description = "seed";
    info.descriptor.features = {"audio-effect", "stereo"};
    info.layout.inputs = {2};
    info.layout.outputs = {2, 1};
    info.flags = scan::kInfoInstantiated;
    info.format_major = 1;
    info.format_minor = 2;
    return info;
}

} // namespace

void scan_protocol(const std::uint8_t* data, std::size_t size) {
    const std::span<const std::byte> bytes = as_bytes(data, size);
    // The first byte picks the piece size, so that splits are explored too.
    const std::size_t piece = size == 0 ? 1 : (static_cast<std::size_t>(data[0]) % 17u) + 1u;
    scan::FrameReader reader;
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const std::size_t take = std::min(piece, bytes.size() - offset);
        const bool fed = reader.feed(bytes.subspan(offset, take));
        offset += take;
        check(reader.buffered() <= scan::kFrameHeaderBytes + scan::kMaxFramePayload + piece, "reader buffer bound");
        scan::Message message;
        for (;;) {
            const scan::FrameReader::Status status = reader.next(message);
            if (status != scan::FrameReader::Status::Ready) {
                break;
            }
            std::vector<std::byte> encoded;
            check(scan::encode(message, encoded), "a decoded message must encode");
            check(encoded.size() >= scan::kFrameHeaderBytes, "frame size");
            scan::Message again;
            const auto payload = std::span<const std::byte>(encoded).subspan(scan::kFrameHeaderBytes);
            check(scan::decode_payload(static_cast<std::uint8_t>(encoded[4]), payload, again) == scan::DecodeError::None,
                  "re-decode");
            check(again == message, "round trip");
        }
        if (!fed) {
            check(reader.error() != scan::DecodeError::None, "a refused feed sets an error");
            break;
        }
    }
}

namespace {

void decode_cache(std::span<const std::byte> bytes) {
    scan::ScanCache cache;
    if (!cache.decode(bytes)) {
        check(cache.size() == 0, "a rejected cache is empty");
        return;
    }
    std::vector<std::byte> encoded;
    check(cache.encode(encoded), "a decoded cache must encode");
    check(encoded.size() == bytes.size(), "cache size round trip");
    check(std::equal(encoded.begin(), encoded.end(), bytes.begin()), "cache bytes round trip");
}

} // namespace

void scan_cache(const std::uint8_t* data, std::size_t size) {
    // As given: almost always refused by the checksum.
    decode_cache(as_bytes(data, size));
    // With the checksum the file format puts at the end (the first 16 bytes of the SHA-256 of
    // everything before it) recomputed, so that mutations reach the entry decoder. Seeds are
    // complete files, so their own checksum is dropped first.
    if (size < 16) {
        return;
    }
    std::vector<std::byte> fixed(reinterpret_cast<const std::byte*>(data),
                                 reinterpret_cast<const std::byte*>(data) + (size - 16));
    const scan::Digest digest = scan::Sha256::of(fixed);
    for (std::size_t i = 0; i < 16; ++i) {
        fixed.push_back(static_cast<std::byte>(digest[i]));
    }
    decode_cache(fixed);
}

void seed_protocol(void (*sink)(const std::uint8_t*, std::size_t, void*), void* user) {
    const std::vector<scan::Message> messages = {
        scan::HelloMsg{scan::kProtocolVersion, 1},
        scan::BeginMsg{1},
        scan::HeartbeatMsg{1},
        scan::PluginMsg{1, sample_info()},
        scan::EndMsg{1, scan::ProbeResult::InitFailed, 5, "detail"},
        scan::ProbeMsg{2, "/plugins/example.clap"},
        scan::QuitMsg{},
    };
    std::vector<std::byte> all;
    for (const scan::Message& message : messages) {
        std::vector<std::byte> one;
        (void)scan::encode(message, one);
        sink(reinterpret_cast<const std::uint8_t*>(one.data()), one.size(), user);
        all.insert(all.end(), one.begin(), one.end());
    }
    sink(reinterpret_cast<const std::uint8_t*>(all.data()), all.size(), user);
}

void seed_cache(void (*sink)(const std::uint8_t*, std::size_t, void*), void* user) {
    scan::ScanCache cache;
    scan::CacheEntry ok;
    ok.path = "/plugins/a.clap";
    ok.fingerprint.size = 100;
    ok.fingerprint.mtime = 12345;
    ok.state = scan::EntryState::Ok;
    ok.plugins.push_back(sample_info());
    cache.put(ok);
    scan::CacheEntry crashed;
    crashed.path = "/plugins/b.clap";
    crashed.state = scan::EntryState::Crashed;
    crashed.exit_code = 0xC0000005u;
    crashed.detail = "crashed";
    cache.put(crashed);
    std::vector<std::byte> bytes;
    (void)cache.encode(bytes);
    sink(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), user);
    scan::ScanCache empty;
    bytes.clear();
    (void)empty.encode(bytes);
    sink(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size(), user);
}

void handle_seed_request(int argc, char** argv, SeedFunction seeds) {
    constexpr std::string_view kFlag = "--write-seeds=";
    if (argc < 2 || argv[1] == nullptr || std::string_view(argv[1]).substr(0, kFlag.size()) != kFlag) {
        return;
    }
    struct Writer {
        std::string folder;
        int count = 0;
        bool ok = true;
    } writer{std::string(std::string_view(argv[1]).substr(kFlag.size())), 0, true};
    seeds(
        [](const std::uint8_t* data, std::size_t size, void* user) {
            auto* w = static_cast<Writer*>(user);
            std::ofstream out(w->folder + "/seed-" + std::to_string(w->count++), std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
            w->ok = w->ok && static_cast<bool>(out);
        },
        &writer);
    std::exit(writer.ok ? 0 : 1);
}

} // namespace hp::fuzz
