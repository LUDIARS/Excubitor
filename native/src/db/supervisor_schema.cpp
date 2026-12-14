#include "db/supervisor_schema.hpp"

#include <string>
#include <vector>

namespace excubitor::db {
namespace {

// Copied from MIGRATIONS in src/db/schema.ts (keep them identical).
const char* const kStatements[] = {
    "CREATE TABLE IF NOT EXISTS hosts (id TEXT PRIMARY KEY, name TEXT NOT NULL, hostname TEXT NOT NULL, agent_version TEXT, last_heartbeat_at INTEGER, is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))",
    "CREATE TABLE IF NOT EXISTS services (id TEXT PRIMARY KEY, code TEXT NOT NULL UNIQUE, name TEXT NOT NULL, catalog_snapshot TEXT NOT NULL, is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))",
    "CREATE TABLE IF NOT EXISTS service_instances (id TEXT PRIMARY KEY, service_id TEXT NOT NULL REFERENCES services(id), host_id TEXT REFERENCES hosts(id), pid INTEGER, docker_id TEXT, state TEXT NOT NULL DEFAULT 'unknown', last_seen_at INTEGER, started_at INTEGER, exit_code INTEGER, git_branch TEXT, git_hash TEXT, git_dirty INTEGER, package_version TEXT, port INTEGER, extra TEXT, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))",
    "CREATE INDEX IF NOT EXISTS idx_services_active_code ON services (is_active, code)",
    "CREATE INDEX IF NOT EXISTS idx_service_instances_service_id ON service_instances (service_id)",
    "CREATE TABLE IF NOT EXISTS error_rules (id TEXT PRIMARY KEY, name TEXT NOT NULL, pattern TEXT NOT NULL, pattern_type TEXT NOT NULL DEFAULT 'regex', severity TEXT NOT NULL DEFAULT 'error', service_codes TEXT, is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))",
    "CREATE TABLE IF NOT EXISTS error_tasks (id TEXT PRIMARY KEY, rule_id TEXT REFERENCES error_rules(id), service_instance_id TEXT REFERENCES service_instances(id), severity TEXT NOT NULL DEFAULT 'error', summary TEXT NOT NULL, log_excerpt TEXT, occurrence_count INTEGER NOT NULL DEFAULT 1, first_seen_at INTEGER NOT NULL, last_seen_at INTEGER NOT NULL, state TEXT NOT NULL DEFAULT 'open', snooze_until INTEGER, triaged_by TEXT, triaged_at INTEGER, note TEXT, auto_fix_state TEXT, auto_fix_attempts INTEGER NOT NULL DEFAULT 0, auto_fix_run_id TEXT, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))",
    "CREATE INDEX IF NOT EXISTS idx_error_tasks_state_seen ON error_tasks (state, last_seen_at DESC)",
    "CREATE INDEX IF NOT EXISTS idx_error_tasks_seen ON error_tasks (last_seen_at DESC)",
    "CREATE TABLE IF NOT EXISTS audit_log (id INTEGER PRIMARY KEY AUTOINCREMENT, ts INTEGER NOT NULL DEFAULT (unixepoch() * 1000), actor TEXT, action TEXT NOT NULL, target_type TEXT, target_id TEXT, payload TEXT)",
    "CREATE TABLE IF NOT EXISTS launch_profile (id INTEGER PRIMARY KEY, configured INTEGER NOT NULL DEFAULT 0, auto_launch INTEGER NOT NULL DEFAULT 1, selection TEXT NOT NULL DEFAULT '[]', updated_at INTEGER NOT NULL)",
    "INSERT OR IGNORE INTO launch_profile (id, configured, auto_launch, selection, updated_at) VALUES (1, 0, 1, '[]', unixepoch() * 1000)",
    "CREATE TABLE IF NOT EXISTS service_prefs (code TEXT PRIMARY KEY, uses_corpus INTEGER, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))",
    "CREATE TABLE IF NOT EXISTS service_deployments (service_code TEXT PRIMARY KEY, git_hash TEXT NOT NULL, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))",
    // The daily update checks for federation operations before it begins a run.
    "CREATE TABLE IF NOT EXISTS federation_operations (id TEXT PRIMARY KEY, requested_by TEXT NOT NULL, requester_peer_id TEXT, target_kind TEXT NOT NULL, target_code TEXT, action TEXT NOT NULL, source TEXT NOT NULL, status TEXT NOT NULL, steps TEXT NOT NULL DEFAULT '[]', error TEXT, meta TEXT, created_at INTEGER NOT NULL, started_at INTEGER, finished_at INTEGER)",
    "CREATE INDEX IF NOT EXISTS idx_federation_operations_status ON federation_operations (status, created_at)",
    // applyMigrations' daily update tables.
    "CREATE TABLE IF NOT EXISTS daily_update_state (id INTEGER PRIMARY KEY CHECK(id=1), settings TEXT NOT NULL)",
    "CREATE TABLE IF NOT EXISTS daily_update_runs (id TEXT PRIMARY KEY, day TEXT NOT NULL UNIQUE, started_at TEXT NOT NULL, status TEXT NOT NULL, payload TEXT NOT NULL)",
    "CREATE UNIQUE INDEX IF NOT EXISTS idx_daily_update_active ON daily_update_runs(status) WHERE status='running'",
    "CREATE TABLE IF NOT EXISTS daily_manual_updates (id TEXT PRIMARY KEY)",
};

struct AddedColumn {
    const char* table;
    const char* column;
    const char* ddl;
};

// ADD_COLUMNS entries for these tables.
const AddedColumn kColumns[] = {
    {"error_tasks", "issue_dispatch_attempts", "issue_dispatch_attempts INTEGER NOT NULL DEFAULT 0"},
    {"error_tasks", "issue_dispatch_next_at", "issue_dispatch_next_at INTEGER"},
    {"service_instances", "disk_version", "disk_version TEXT"},
    {"service_instances", "reported_version", "reported_version TEXT"},
    {"service_prefs", "autostart", "autostart INTEGER"},
};

void ensure_column(Database& database, const AddedColumn& added) {
    for (const auto& row : database.all(std::string("PRAGMA table_info(") + added.table + ")")) {
        if (row.size() > 1 && as_text(row[1]) == std::string(added.column)) return;
    }
    database.exec(std::string("ALTER TABLE ") + added.table + " ADD COLUMN " + added.ddl);
}

} // namespace

void ensure_supervisor_schema(Database& database) {
    database.exec("PRAGMA journal_mode = WAL");
    database.exec("PRAGMA foreign_keys = ON");
    database.exec("BEGIN");
    try {
        for (const char* statement : kStatements) database.exec(statement);
        for (const auto& added : kColumns) ensure_column(database, added);
        database.exec("COMMIT");
    } catch (...) {
        try {
            database.exec("ROLLBACK");
        } catch (...) {
        }
        throw;
    }
}

} // namespace excubitor::db
