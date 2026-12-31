// Domain: persistence
#include "db/excubitor_schema.hpp"

#include <string>

namespace excubitor::db {
namespace {
// Generated from src/db/schema.ts (MIGRATIONS), src/aws-compute/schema.ts and the daily update block of
// applyMigrations, verbatim: sqlite_master keeps each statement's text, so both sides must write the same text.
// native/tests/parity/schema-parity.mjs compares a database each side created.
const char* const kStatements[] = {
    R"SQL(CREATE TABLE IF NOT EXISTS hosts (id TEXT PRIMARY KEY, name TEXT NOT NULL, hostname TEXT NOT NULL, agent_version TEXT, last_heartbeat_at INTEGER, is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS services (id TEXT PRIMARY KEY, code TEXT NOT NULL UNIQUE, name TEXT NOT NULL, catalog_snapshot TEXT NOT NULL, is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS service_instances (id TEXT PRIMARY KEY, service_id TEXT NOT NULL REFERENCES services(id), host_id TEXT REFERENCES hosts(id), pid INTEGER, docker_id TEXT, state TEXT NOT NULL DEFAULT 'unknown', last_seen_at INTEGER, started_at INTEGER, exit_code INTEGER, git_branch TEXT, git_hash TEXT, git_dirty INTEGER, package_version TEXT, port INTEGER, extra TEXT, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS service_instance_logs (id INTEGER PRIMARY KEY AUTOINCREMENT, service_instance_id TEXT NOT NULL REFERENCES service_instances(id), ts INTEGER NOT NULL, level TEXT, line TEXT NOT NULL))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS liveness_history (id INTEGER PRIMARY KEY AUTOINCREMENT, service_instance_id TEXT NOT NULL REFERENCES service_instances(id), probed_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), ok INTEGER NOT NULL, latency_ms INTEGER, detail TEXT))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS health_alert_state (service_code TEXT PRIMARY KEY, down_since INTEGER, notified_at INTEGER, last_probe_at INTEGER NOT NULL, last_attempt_at INTEGER, last_error TEXT, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_services_active_code ON services (is_active, code))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_service_instances_service_id ON service_instances (service_id))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_service_instance_logs_ts ON service_instance_logs (ts DESC, id DESC))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_service_instance_logs_instance_ts ON service_instance_logs (service_instance_id, ts DESC, id DESC))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_liveness_history_instance_latest ON liveness_history (service_instance_id, probed_at DESC, id DESC))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_liveness_history_instance_time ON liveness_history (service_instance_id, probed_at))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS error_rules (id TEXT PRIMARY KEY, name TEXT NOT NULL, pattern TEXT NOT NULL, pattern_type TEXT NOT NULL DEFAULT 'regex', severity TEXT NOT NULL DEFAULT 'error', service_codes TEXT, is_active INTEGER NOT NULL DEFAULT 1, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS error_tasks (id TEXT PRIMARY KEY, rule_id TEXT REFERENCES error_rules(id), service_instance_id TEXT REFERENCES service_instances(id), severity TEXT NOT NULL DEFAULT 'error', summary TEXT NOT NULL, log_excerpt TEXT, occurrence_count INTEGER NOT NULL DEFAULT 1, first_seen_at INTEGER NOT NULL, last_seen_at INTEGER NOT NULL, state TEXT NOT NULL DEFAULT 'open', snooze_until INTEGER, triaged_by TEXT, triaged_at INTEGER, note TEXT, auto_fix_state TEXT, auto_fix_attempts INTEGER NOT NULL DEFAULT 0, auto_fix_run_id TEXT, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_error_tasks_state_seen ON error_tasks (state, last_seen_at DESC))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_error_tasks_seen ON error_tasks (last_seen_at DESC))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS auto_fix_runs (id TEXT PRIMARY KEY, error_task_id TEXT NOT NULL REFERENCES error_tasks(id), service_code TEXT NOT NULL, agent TEXT NOT NULL DEFAULT 'claude-code', state TEXT NOT NULL DEFAULT 'pending', triggered_by TEXT, prompt TEXT, started_at INTEGER, finished_at INTEGER, exit_code INTEGER, stdout_tail TEXT, stderr_tail TEXT, branch TEXT, commit_hash TEXT, pr_url TEXT, verify_result TEXT, error_message TEXT, action_type TEXT NOT NULL DEFAULT 'fix', created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_auto_fix_runs_task_created ON auto_fix_runs (error_task_id, created_at DESC))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_auto_fix_runs_created ON auto_fix_runs (created_at DESC))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS audit_log (id INTEGER PRIMARY KEY AUTOINCREMENT, ts INTEGER NOT NULL DEFAULT (unixepoch() * 1000), actor TEXT, action TEXT NOT NULL, target_type TEXT, target_id TEXT, payload TEXT))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS memory_samples (id INTEGER PRIMARY KEY AUTOINCREMENT, target_kind TEXT NOT NULL, target_key TEXT NOT NULL, service_instance_id TEXT REFERENCES service_instances(id), source TEXT NOT NULL, sampled_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), rss_bytes INTEGER, heap_used_bytes INTEGER, heap_total_bytes INTEGER, external_bytes INTEGER, array_buffers_bytes INTEGER, pid INTEGER, detail TEXT))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_memory_samples_target ON memory_samples (target_kind, target_key, sampled_at))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_memory_samples_target_source_latest ON memory_samples (target_kind, target_key, source, sampled_at DESC))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS launch_profile (id INTEGER PRIMARY KEY, configured INTEGER NOT NULL DEFAULT 0, auto_launch INTEGER NOT NULL DEFAULT 1, selection TEXT NOT NULL DEFAULT '[]', updated_at INTEGER NOT NULL))SQL",
    R"SQL(INSERT OR IGNORE INTO launch_profile (id, configured, auto_launch, selection, updated_at) VALUES (1, 0, 1, '[]', unixepoch() * 1000))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS service_prefs (code TEXT PRIMARY KEY, uses_corpus INTEGER, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS service_deployments (service_code TEXT PRIMARY KEY, git_hash TEXT NOT NULL, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    // Notices to Concordia that have not arrived yet (supervisor/deploy_notice).
    R"SQL(CREATE TABLE IF NOT EXISTS deploy_notices (id INTEGER PRIMARY KEY AUTOINCREMENT, service_code TEXT NOT NULL, body TEXT NOT NULL, created_at INTEGER NOT NULL))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS remote_peers (id TEXT PRIMARY KEY, name TEXT NOT NULL, base_url TEXT NOT NULL, token TEXT NOT NULL, enabled INTEGER NOT NULL DEFAULT 1, last_ok_at INTEGER, last_error TEXT, created_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000), updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS mesh_request_nonces (subject TEXT NOT NULL, nonce TEXT NOT NULL, expires_at INTEGER NOT NULL, PRIMARY KEY(subject, nonce)))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS mesh_request_nonces_expiry ON mesh_request_nonces(expires_at))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS federation_coverage_prefs (code TEXT PRIMARY KEY, covered INTEGER NOT NULL, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000)))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS federation_operations (id TEXT PRIMARY KEY, requested_by TEXT NOT NULL, requester_peer_id TEXT, target_kind TEXT NOT NULL, target_code TEXT, action TEXT NOT NULL, source TEXT NOT NULL, status TEXT NOT NULL, steps TEXT NOT NULL DEFAULT '[]', error TEXT, meta TEXT, created_at INTEGER NOT NULL, started_at INTEGER, finished_at INTEGER))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_federation_operations_status ON federation_operations (status, created_at))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS aws_compute_identity (id INTEGER PRIMARY KEY CHECK(id=1), owner TEXT NOT NULL))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS aws_compute_targets (id TEXT PRIMARY KEY, config TEXT NOT NULL))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS aws_compute_jobs (
    id TEXT PRIMARY KEY,
    job_id TEXT NOT NULL UNIQUE,
    target_id TEXT NOT NULL,
    target TEXT NOT NULL,
    runner TEXT NOT NULL,
    launch_token TEXT NOT NULL UNIQUE,
    fingerprint TEXT NOT NULL,
    inputs TEXT,
    submission TEXT NOT NULL,
    release TEXT NOT NULL,
    resource_id TEXT,
    observation TEXT,
    issue TEXT,
    created_at INTEGER NOT NULL,
    deadline INTEGER NOT NULL,
    submitted_at INTEGER,
    observed_at INTEGER,
    stop_requested_at INTEGER,
    released_at INTEGER,
    next_check_at INTEGER NOT NULL
  ))SQL",
    R"SQL(CREATE UNIQUE INDEX IF NOT EXISTS idx_aws_compute_active_target ON aws_compute_jobs(target_id)
    WHERE release IN ('pending', 'requested'))SQL",
    R"SQL(CREATE INDEX IF NOT EXISTS idx_aws_compute_due ON aws_compute_jobs(next_check_at)
    WHERE release IN ('pending', 'requested'))SQL",
    R"SQL(CREATE TABLE IF NOT EXISTS daily_update_state (id INTEGER PRIMARY KEY CHECK(id=1), settings TEXT NOT NULL);
      CREATE TABLE IF NOT EXISTS daily_update_runs (id TEXT PRIMARY KEY, day TEXT NOT NULL UNIQUE, started_at TEXT NOT NULL, status TEXT NOT NULL, payload TEXT NOT NULL);
      CREATE UNIQUE INDEX IF NOT EXISTS idx_daily_update_active ON daily_update_runs(status) WHERE status='running';
      CREATE TABLE IF NOT EXISTS daily_manual_updates (id TEXT PRIMARY KEY);)SQL",
};

// The colab site runner's journal (src/colab/journal.ts, ColabJournal's constructor).
const char* const kColab = R"SQL(
      CREATE TABLE IF NOT EXISTS colab_site_jobs (
        id TEXT PRIMARY KEY,
        idempotency_key TEXT NOT NULL UNIQUE,
        active INTEGER NOT NULL CHECK(active IN (0, 1)),
        state TEXT NOT NULL
      );
      CREATE UNIQUE INDEX IF NOT EXISTS colab_site_single_active ON colab_site_jobs(active) WHERE active = 1;
    )SQL";

struct AddedColumn {
    const char* table;
    const char* column;
    const char* ddl;
};

// ADD_COLUMNS in src/db/schema.ts.
const AddedColumn kColumns[] = {
    {"memory_samples", "cpu_pct", "cpu_pct REAL"},
    {"remote_peers", "cf_access_id", "cf_access_id TEXT"},
    {"remote_peers", "cf_access_secret", "cf_access_secret TEXT"},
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

void ensure_excubitor_schema(Database& database) {
    database.exec("PRAGMA journal_mode = WAL");
    database.exec("PRAGMA foreign_keys = ON");
    database.exec("BEGIN IMMEDIATE");
    try {
        for (const char* statement : kStatements) database.exec(statement);
        for (const auto& added : kColumns) ensure_column(database, added);
        database.exec(kColab);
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
