// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

// Schema migrations (ADR 0006, item 4).
//
// A migration step turns a document of schema N into schema N + 1. Steps work on the decoded
// JSON tree, before any model object is built, so that they can rename, move or reshape
// members freely. Steps run one at a time from the document's schema up to the schema this
// build writes; each one records what it changed, and the collected report is shown to the
// user. The runner updates the header's "schema" member after every step.
//
// Every format change adds exactly one step and increments kSchemaVersion. A step must not
// drop data it does not understand: unknown members stay where they are.

#pragma once

#include "hp/project/json.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hp::project {

/// One schema step: `from` to `from + 1`.
struct MigrationStep {
    using Apply = bool (*)(Json& root, std::vector<std::string>& changes, std::string& error);

    std::int64_t from = 0;
    std::string_view summary; ///< one line for the report; must point to static storage
    Apply apply = nullptr;
};

/// What a migration run did.
struct MigrationReport {
    std::int64_t from_schema = 0;
    std::int64_t to_schema = 0;
    std::vector<std::string> changes; ///< one line per change, in order

    [[nodiscard]] bool migrated() const noexcept { return from_schema != to_schema; }
};

enum class MigrationStatus : std::uint8_t {
    ok,          ///< document is at the current schema (possibly after migrating)
    too_old,     ///< no chain of steps starts at the document's schema
    step_failed, ///< a step reported an error; the tree is left as that step left it
};

struct MigrationOutcome {
    MigrationStatus status = MigrationStatus::ok;
    std::int64_t failed_from = 0; ///< step_failed: the step that failed
    std::string error;
};

class MigrationRegistry {
public:
    /// `current_schema` is the schema the steps lead to. `oldest_schema` is the oldest
    /// document schema this build reads; steps must cover every version between the two.
    MigrationRegistry(std::int64_t current_schema, std::int64_t oldest_schema) noexcept;

    /// Adds a step. Returns false (and adds nothing) if `step.from` is outside
    /// [oldest_schema, current_schema), already has a step, or `apply` is null.
    bool add(const MigrationStep& step);

    [[nodiscard]] std::int64_t current_schema() const noexcept { return current_; }
    [[nodiscard]] std::int64_t oldest_schema() const noexcept { return oldest_; }
    /// True if every version from oldest_schema() up to current_schema() has a step.
    [[nodiscard]] bool complete() const noexcept;
    [[nodiscard]] const std::vector<MigrationStep>& steps() const noexcept { return steps_; }

    /// Migrates `root` (a document whose header says schema `from`) to current_schema().
    /// `from` must not be newer than current_schema().
    MigrationOutcome migrate(Json& root, std::int64_t from, MigrationReport& report) const;

private:
    [[nodiscard]] const MigrationStep* find(std::int64_t from) const noexcept;

    std::int64_t current_;
    std::int64_t oldest_;
    std::vector<MigrationStep> steps_;
};

/// The migrations this build ships with. Schema 1 is the first schema, so there are no steps
/// yet; the registry is still used on every load so that the path is always exercised.
[[nodiscard]] const MigrationRegistry& builtin_migrations();

} // namespace hp::project
