// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Fuzz entry points for the decoders that read data from outside the process (ADR 0013 rule 2):
// scanner protocol frames, which come from a process that loads untrusted plugins, and the scan
// cache file. Each function checks the decoder's own invariants and aborts if one is broken.

#pragma once

#include <cstddef>
#include <cstdint>

namespace hp::fuzz {

/// Feeds `data` to a FrameReader in pieces whose sizes are taken from the data itself, and
/// checks that every decoded message encodes and decodes to itself.
void scan_protocol(const std::uint8_t* data, std::size_t size);

/// Decodes `data` as a cache file; a cache that decodes must encode to exactly the same bytes.
void scan_cache(const std::uint8_t* data, std::size_t size);

/// Seeds for both targets: valid encodings of representative values.
void seed_protocol(void (*sink)(const std::uint8_t* data, std::size_t size, void* user), void* user);
void seed_cache(void (*sink)(const std::uint8_t* data, std::size_t size, void* user), void* user);

using SeedFunction = void (*)(void (*sink)(const std::uint8_t* data, std::size_t size, void* user), void* user);

/// If argv[1] is "--write-seeds=<folder>", writes the seeds of `seeds` to files in that
/// existing folder and exits the process (status 0 on success, 1 on failure).
void handle_seed_request(int argc, char** argv, SeedFunction seeds);

} // namespace hp::fuzz
