// Domain: pg-backup
// The backup's operations that need the Vault or the superuser (src/pg-backup/admin.ts): the key, removing what is past its age, the
// restore drill, and the way back into use (restore, steps, publish).
#pragma once

#include "pg_backup/policy.hpp"
#include "pg_backup/transfer.hpp"
#include "vault/vault.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::pg_backup {

struct AdminDeps {
    vault::SharedVault* vault = nullptr;
    /** The catalog's port of pg-local. */
    std::function<std::optional<int>()> port;
    /** `env` of the catalog entry pg-backup: how long a generation lives and the services' own periods. */
    std::function<lapilli::Json()> job_env;
    std::function<long long()> now_ms;
    Paths paths = pg_backup::paths(env::process_reader());
    Tools tools;
};

class Admin {
public:
    explicit Admin(AdminDeps deps) : deps_(std::move(deps)) {}

    /** {retention, entries: [{name, set}], keyId, generations, restores, lastDrill} */
    lapilli::Json status();
    /**
     * Makes the key in the Vault (nobody types one) and binds it and the reader's address to pg-backup: {key_id, generated, reader_url,
     * restart}. A rotation keeps the old key for the generations it wrote; another one before those are gone is refused.
     */
    lapilli::Json apply_key(bool rotate);
    /**
     * Generations, copies of a database that were restored or replaced, and the previous key once nothing needs it: {removed, failed,
     * droppedDatabases, previousKeyRemoved}. Without a connection to pg-local only the files go.
     */
    lapilli::Json prune();
    /** Restores each database of a generation (the latest without a stamp) into one that is dropped again, and compares the row counts. */
    lapilli::Json drill(const std::string& generation, const std::string& database);
    /** Into a new database that no service uses yet; the record tells the steps to run on it. */
    lapilli::Json restore(const std::string& database, const std::string& generation);
    /** The operator ran a step on the restored database. */
    lapilli::Json mark_step(const std::string& id, const std::string& step);
    /** Puts it in the place of the one in use, which is renamed. Refused while a step is open or anything is connected to either. */
    lapilli::Json publish(const std::string& id);
    /** Drops the restored database, or after publishing the one it replaced. */
    lapilli::Json discard(const std::string& id);

private:
    lapilli::Json values_of(const std::vector<std::string>& names);
    long long days();
    AdminConnection connection();
    /** Every key that may have written a generation that is still there. */
    std::vector<std::string> keys();
    std::string pick_generation(const std::string& stamp);
    std::vector<std::string> prune_databases(long long days, long long now);
    bool drop_unused_previous_key();
    lapilli::Json restore_generation(const std::string& stamp, const lapilli::Json& entry, const BackupDatabase& database, const std::string& target);

    AdminDeps deps_;
};

} // namespace excubitor::pg_backup
