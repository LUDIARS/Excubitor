// Domain: pg-backup
// The files of the backups (src/pg-backup/generations.ts, records.ts, lock.ts, paths.ts):
//   <root>\generations\<stamp>\   <database>.dump.enc and, written last, manifest.json; a run that failed leaves failed.json alone
//   <root>\restores\<id>.json     a restore: names and which steps are done
//   <root>\last-drill.json        table names and counts of the latest restore drill
//   <root>\backup.lock            one backup at a time, by the job or the API
// No file holds a value or an address. A generation goes by its age only, good or not, so that failures never keep an old one alive.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace excubitor::pg_backup {

struct Paths {
    /** %LOCALAPPDATA%\LUDIARS\pg-backup, or EXCUBITOR_PG_BACKUP_ROOT: outside every repository, for this user only. */
    std::string root;
    std::string generations_dir;
    std::string restores_dir;
    std::string drill_file;
    std::string lock_file;
    /** The programs installed for pg-local. */
    std::string bin_dir;
};
Paths paths(const env::Reader& env);

/** With two spaces and a line's end, through another name. */
void write_json(const std::string& path, const lapilli::Json& value);
/** null when it is not there or no JSON. */
lapilli::Json read_json(const std::string& path);

/** {format, stamp, createdAt, keyId, retentionDays, databases: [{name, file, bytes, sha256, excluded, tables}]}; null without a complete one. */
lapilli::Json read_manifest(const std::string& generations_dir, const std::string& stamp);
/** Its entry for a database; null without one. */
lapilli::Json manifest_database(const lapilli::Json& manifest, const std::string& name);
/** Newest first: [{stamp, createdAt, state: complete | failed | incomplete, keyId, databases, error?}] */
lapilli::Json list_generations(const std::string& generations_dir);

struct Pruned {
    std::vector<std::string> removed;
    /** In use just now; the next prune tries again. */
    std::vector<std::string> failed;
};
Pruned prune_generations(const std::string& generations_dir, long long retention_days, long long now_ms);

/** {id, database, generation, createdAt, state, steps, countsMatched, publishedAt?, replaced?, replacedDroppedAt?, discardedAt?} */
void save_record(const std::string& restores_dir, const lapilli::Json& record);
/** Throws "no restore ..." */
lapilli::Json load_record(const std::string& restores_dir, const std::string& id);
lapilli::Json list_records(const std::string& restores_dir);
/** Why a restored database may not be published yet; empty when it may. */
std::vector<std::string> publish_blockers(const lapilli::Json& record);

/** Holds the lock file while `run` works. One whose process is gone, or that is older than 12 hours, is taken over. Throws "another backup is running". */
void with_lock(const std::string& path, long long now_ms, const std::function<void()>& run);

} // namespace excubitor::pg_backup
