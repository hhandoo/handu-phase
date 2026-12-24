// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 The handuPHASE contributors

#include "hp/project/migrations.hpp"

#include "hp/project/document.hpp"

#include <new>
#include <stdexcept>

namespace hp::project {

MigrationRegistry::MigrationRegistry(std::int64_t current_schema, std::int64_t oldest_schema) noexcept
    : current_(current_schema), oldest_(oldest_schema) {}

const MigrationStep* MigrationRegistry::find(std::int64_t from) const noexcept {
    for (const MigrationStep& s : steps_) {
        if (s.from == from) {
            return &s;
        }
    }
    return nullptr;
}

bool MigrationRegistry::add(const MigrationStep& step) {
    if (step.apply == nullptr || step.from < oldest_ || step.from >= current_ || find(step.from)) {
        return false;
    }
    steps_.push_back(step);
    return true;
}

bool MigrationRegistry::complete() const noexcept {
    for (std::int64_t v = oldest_; v < current_; ++v) {
        if (find(v) == nullptr) {
            return false;
        }
    }
    return true;
}

MigrationOutcome MigrationRegistry::migrate(Json& root, std::int64_t from, MigrationReport& report) const {
    MigrationOutcome outcome;
    report.from_schema = from;
    report.to_schema = from;
    if (from > current_) {
        outcome.status = MigrationStatus::step_failed;
        outcome.failed_from = from;
        outcome.error = "document is newer than this build";
        return outcome;
    }
    if (from < oldest_) {
        outcome.status = MigrationStatus::too_old;
        outcome.error = "document schema is older than the oldest this build reads";
        return outcome;
    }
    for (std::int64_t v = from; v < current_; ++v) {
        const MigrationStep* step = find(v);
        if (step == nullptr) {
            outcome.status = MigrationStatus::too_old;
            outcome.error = "no migration step from schema " + std::to_string(v);
            return outcome;
        }
        std::vector<std::string> changes;
        std::string error;
        bool ok = false;
        try {
            ok = step->apply(root, changes, error);
        } catch (const std::bad_alloc&) {
            error = "out of memory";
        } catch (const std::exception& e) {
            error = e.what();
        }
        if (!ok || !root.is_object()) {
            outcome.status = MigrationStatus::step_failed;
            outcome.failed_from = v;
            outcome.error = error.empty() ? "migration step failed" : error;
            return outcome;
        }
        root["schema"] = v + 1;
        report.changes.push_back("schema " + std::to_string(v) + " to " + std::to_string(v + 1) +
                                 ": " + std::string(step->summary));
        for (std::string& c : changes) {
            report.changes.push_back("  " + std::move(c));
        }
        report.to_schema = v + 1;
    }
    return outcome;
}

const MigrationRegistry& builtin_migrations() {
    // Add steps here as the schema changes, for example:
    //   r.add({1, "rename track member 'volume' to 'gain'", &migrate_1_to_2});
    static const MigrationRegistry registry(kSchemaVersion, kOldestReadableSchema);
    return registry;
}

} // namespace hp::project
