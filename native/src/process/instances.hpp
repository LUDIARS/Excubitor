// Domain: service-startup
// The service_instances writes the supervisor makes (reconcile.ts and manager.ts
// updateInstanceStatus), with the same SQL so both versions leave the same rows.
#pragma once

#include "db/sqlite.hpp"
#include "process/identity.hpp"

#include <optional>
#include <string>
#include <vector>

namespace excubitor::process {

struct PersistedInstance {
    std::string code;
    std::optional<long long> pid;
    std::string state;
    std::optional<EpochMs> started_at;
    /** extra.executable: the executable path recorded for a runtime-native service. */
    std::optional<std::string> executable;
};

/** Rows reconcile looks at: running / pending, and crashed rows that kept a pid. */
std::vector<PersistedInstance> reconcile_candidates(db::Database& database);

/** reconcile: the row is not ours any more (state crashed, pid NULL). */
void mark_instance_crashed(db::Database& database, const std::string& code);

/** persistAdoptedIdentity: ensure a row, then running with the identity's pid and start time. */
void persist_adopted_identity(db::Database& database, const std::string& code, const Identity& identity);

/** updateInstanceStatus(code, state, pid, exit_code, startedAt). */
void update_instance_status(db::Database& database, const std::string& code, const std::string& state,
                            std::optional<long long> pid, std::optional<long long> exit_code = std::nullopt,
                            std::optional<EpochMs> started_at = std::nullopt);

/** Sets (or, with nullopt, removes) extra.executable, keeping the rest of extra. */
void record_instance_executable(db::Database& database, const std::string& code, const std::optional<std::string>& executable);

} // namespace excubitor::process
