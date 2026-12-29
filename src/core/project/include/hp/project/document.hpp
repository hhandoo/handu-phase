// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Reading and writing project.hdp.json (ADR 0006, items 2 to 4).
//
// Writing produces canonical text: the same project always gives the same bytes, and loading
// a canonical document and writing it again reproduces it byte for byte. Reading is
//   bounded decode -> header check -> migrations -> model -> validation,
// and nothing reaches the caller unless every stage succeeds.
//
// Document layout (members in this order; unknown members follow the known ones):
//   { "format": "handuphase.project", "schema": 1, "minReader": 1, "writer": "...",
//     "project": { ... } }
// A document whose "minReader" is newer than this build is refused. A document with a newer
// "schema" but a "minReader" this build satisfies is opened read-only: everything it does not
// know is kept, but it must not be saved over the original.

#pragma once

#include "hp/project/json.hpp"
#include "hp/project/limits.hpp"
#include "hp/project/migrations.hpp"
#include "hp/project/model.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace hp::project {

inline constexpr std::string_view kFormatName = "handuphase.project";
/// Schema this build writes.
inline constexpr std::int64_t kSchemaVersion = 1;
/// Oldest schema a reader must support to read what this build writes.
inline constexpr std::int64_t kMinReaderVersion = 1;
/// Oldest schema this build can read (through migrations).
inline constexpr std::int64_t kOldestReadableSchema = 1;

/// Writer name stored in the header.
[[nodiscard]] std::string_view writer_name() noexcept;

enum class LoadError : std::uint8_t {
    none = 0,
    decode,        ///< JSON decoding failed; see decode_error
    not_a_project, ///< root is not an object or "format" is not kFormatName
    bad_header,    ///< "schema", "minReader" or "writer" missing or invalid
    too_new,       ///< "minReader" is newer than this build
    too_old,       ///< no migration path from the document's schema
    migration,     ///< a migration step failed
    schema,        ///< a member is missing or has the wrong type
    limits,        ///< more entities than the product maxima allow
    invalid,       ///< the content is inconsistent (references, ranges, IDs)
    internal,      ///< unexpected failure; a bug if it ever happens
};

[[nodiscard]] std::string_view load_error_name(LoadError e) noexcept;

struct LoadOptions {
    DecodeLimits limits = default_decode_limits();
    ProductMaxima maxima = product_maxima();
    const MigrationRegistry* migrations = nullptr; ///< null: builtin_migrations()
    bool allow_newer_read_only = true;
};

struct LoadResult {
    Project project;
    LoadError error = LoadError::none;
    DecodeError decode_error = DecodeError::none;
    std::uint64_t offset = 0; ///< decode errors: byte offset
    std::string path;         ///< schema, limits and invalid errors: JSON pointer of the member
    std::string message;
    MigrationReport migration;
    std::int64_t document_schema = 0;
    std::int64_t document_min_reader = 0;
    std::string document_writer;
    bool read_only = false; ///< opened a newer schema; must not be saved over the original

    [[nodiscard]] bool ok() const noexcept { return error == LoadError::none; }
};

/// Reads a document. Never throws.
[[nodiscard]] LoadResult load_document(std::string_view text, const LoadOptions& options = {});

/// First problem found by validate_project().
struct ValidationIssue {
    LoadError kind = LoadError::invalid; ///< invalid, limits, or too_new for a read-only project
    std::string path;                    ///< JSON pointer
    std::string message;
};

/// Checks a model against the maxima and its own consistency rules. Linear in the size of the
/// project; all arithmetic on positions is overflow-checked.
[[nodiscard]] std::optional<ValidationIssue> validate_project(const Project& project,
                                                              const ProductMaxima& maxima = product_maxima());

struct SerializeResult {
    std::string text;
    std::optional<ValidationIssue> issue; ///< set if the project failed validation

    [[nodiscard]] bool ok() const noexcept { return !issue.has_value(); }
};

/// Writes the canonical document for a project after validating it. A project opened read-only
/// (Project::read_only) is refused with LoadError::too_new.
[[nodiscard]] SerializeResult serialize_document(const Project& project,
                                                 const ProductMaxima& maxima = product_maxima());

/// The document tree for a project, without validation.
[[nodiscard]] Json to_json(const Project& project);

} // namespace hp::project
