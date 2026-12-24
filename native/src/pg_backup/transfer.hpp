// Domain: pg-backup
// A generation's way out of the databases and back (src/pg-backup/backup.ts, restore.ts, tools.ts). pg_dump's output is encrypted before it
// reaches the disk and pg_restore reads what was decrypted from its input, so a plain dump is never in a file. The passwords go through the
// secret launcher, and what the programs print is told as an SQLSTATE only.
#pragma once

#include "local_postgres/runners.hpp"
#include "pg_backup/postgres.hpp"
#include "pg_backup/store.hpp"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::pg_backup {

/** In the custom format, from the snapshot in which the rows were counted, without the rows of the excluded tables. Throws for a snapshot id that is none. */
std::vector<std::string> dump_args(int port, const std::string& database, const std::string& snapshot, const std::vector<std::string>& excluded);
/** Everything or nothing, owned by `owner`, from the input. */
std::vector<std::string> restore_args(int port, const std::string& database, const std::string& owner);

struct DumpRequest {
    int port = 0;
    /** The reader's. */
    std::string password;
    std::string database;
    std::string snapshot;
    std::vector<std::string> excluded;
    std::function<void(std::string_view bytes)> output;
};
struct RestoreRequest {
    int port = 0;
    /** The superuser's. */
    std::string password;
    std::string database;
    std::string owner;
    /** Nothing: the end. When it throws, pg_restore is ended and nothing stays. */
    std::function<std::string()> input;
};
/** What reaches the databases. */
struct Tools {
    Connect connect;
    std::function<void(const DumpRequest& request)> dump;
    std::function<void(const RestoreRequest& request)> restore;
};
/** The pinned programs, with the environment and temporary folder of `context`. */
Tools real_tools(const local_postgres::RunnerContext& context);

struct BackupOptions {
    Paths paths;
    /** The reader's. */
    std::string password;
    int port = 0;
    std::string key;
    long long retention_days = 0;
    std::function<long long()> now_ms;
};
struct BackupResult {
    std::string stamp;
    struct Database {
        std::string name;
        long long bytes = 0;
        std::size_t tables = 0;
    };
    std::vector<Database> databases;
};
/** One generation of every database. Throws after it wrote failed.json; whatever was dumped is gone then. */
BackupResult take_backup(const Tools& tools, const BackupOptions& options);

struct AdminConnection {
    int port = 0;
    std::string password;
};
/** Signs in as the superuser. */
std::unique_ptr<Client> as_admin(const Tools& tools, const AdminConnection& admin, const std::string& database = "postgres");
void drop_database(const Tools& tools, const AdminConnection& admin, const std::string& name);

struct RestoreTarget {
    std::string file;
    std::vector<std::string> keys;
    /** Made here. */
    std::string database;
    std::string owner;
};
/** Restores a dump into a new database and counts its rows: {matched, tables, mismatches: [{table, expected, restored}]}. When it throws the database is gone. */
lapilli::Json restore_into_new(const Tools& tools, const AdminConnection& admin, const RestoreTarget& target, const std::vector<TableRows>& expected);
/** Excluded tables have to come back empty, every other one with its rows. */
lapilli::Json compare_counts(const std::vector<TableRows>& expected, const std::vector<TableRows>& restored);

} // namespace excubitor::pg_backup
