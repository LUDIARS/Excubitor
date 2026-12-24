// Domain: pg-backup
// What the nightly backup takes, how long it may live and when it runs (src/pg-backup/policy.ts, config.ts, names.ts, schedule.ts,
// SPEC-EX-PG-BACKUP). The periods come from the owning services' specs (Concordia spec/data/log-retention.md, Revisor
// spec/feature/state-retention.md); a service that changes one changes this table too.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::pg_backup {

/** Catalog code of the nightly job. */
inline constexpr const char* kCode = "pg-backup";
/** Vault secrets: the reader's address (made with pg-local's roles), the key, and the one before the last rotation. */
inline constexpr const char* kReaderUrlEntry = "PG_LOCAL_BACKUP_READER_URL";
inline constexpr const char* kKeyEntry = "PG_BACKUP_ENCRYPTION_KEY";
inline constexpr const char* kPreviousKeyEntry = "PG_BACKUP_ENCRYPTION_KEY_PREVIOUS";
/** Reads everything and writes nothing (pg_read_all_data). */
inline constexpr const char* kReaderRole = "backup_reader";

struct Retention {
    std::string what;
    long long days = 0;
    /** The owning service's variable that can shorten it. */
    std::string env = {};
};
/** Must be done on a restored database before a service gets it. */
struct RestoreStep {
    std::string id;
    std::string description;
};
struct BackupDatabase {
    std::string name;
    /** Owns what is restored. */
    std::string owner;
    /** Catalog code of the service that uses it. */
    std::string service;
    /** Tables whose rows stay out: their own period is shorter than a generation lives. */
    std::vector<std::string> excluded;
    std::vector<Retention> included;
    std::vector<RestoreStep> restore_steps;
};
const std::vector<BackupDatabase>& databases();
/** Throws "unknown database: ..." */
const BackupDatabase& find_database(const std::string& name);

/** PG_BACKUP_RETENTION_DAYS, 3 without it. Throws. */
long long retention_days(const env::Reader& env);
/** PG_BACKUP_AT as minutes after midnight, 03:30 without it. Throws for a time in 01:00-02:59, when the services sweep. */
int schedule_minute(const env::Reader& env);

struct RetentionViolation {
    std::string database;
    std::string what;
    long long days = 0;
};
/** Periods of data in the backup that are shorter than a generation lives; a job with one of these does not start. */
std::vector<RetentionViolation> retention_violations(long long generation_days, const env::Reader& env);
/** {ok, generationDays, shortest: {database, what, days}, violations} */
lapilli::Json check_retention(long long generation_days, const env::Reader& env);

struct ReaderConnection {
    std::string password;
    int port = 0;
};
/** Only backup_reader on this machine is taken, so that a wrong binding cannot dump as another role. Throws without quoting it. */
ReaderConnection parse_reader_url(const std::string& url);

/** Fit to stand in SQL as it is. Throws for any other. */
const std::string& ident(const std::string& name);
/** "schema"."table" for any name. */
std::string quote_qualified(const std::string& schema, const std::string& table);

/** YYYYMMDDTHHMMSSZ */
std::string stamp_of(long long ms);
std::optional<long long> parse_stamp(const std::string& stamp);
/** <database>_<kind>_<yyyymmddhhmmss>; `kind` is "restore", "drill" or "replaced". */
std::string restored_name(const std::string& database, const std::string& kind, long long ms);

/** From 01:00 to 02:59 here: the services remove what is past its period. */
bool in_sweep_window(long long now_ms);
/** The latest time at `minute` after midnight (local) that has passed. */
long long latest_slot(long long now_ms, int minute);
/**
 * No run, good or bad, since the latest slot. A night that was missed is made up for, but never inside the sweep window; a run that
 * failed counts as the night's.
 */
bool backup_due(long long now_ms, int minute, std::optional<long long> last_run_ms);

} // namespace excubitor::pg_backup
