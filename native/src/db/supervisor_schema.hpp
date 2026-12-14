// The part of applyMigrations (src/db/schema.ts) the supervisor's own tables need: services,
// hosts, service_instances, error_rules, error_tasks, audit_log, launch_profile, service_prefs,
// service_deployments, federation_operations and the daily update's tables, with the columns
// added later. The statements are Node's, verbatim, so
// a database either side created is the same. The backend still applies the rest (logs, memory,
// federation ...) when it opens the file.
#pragma once
#include "db/sqlite.hpp"

namespace excubitor::db {

/** journal_mode = WAL, foreign_keys = ON, then the supervisor's tables (idempotent). Throws SqliteError. */
void ensure_supervisor_schema(Database& database);

} // namespace excubitor::db
