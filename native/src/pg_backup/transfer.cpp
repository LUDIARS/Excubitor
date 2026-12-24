// Domain: pg-backup
// @spec 管制の Postgres のバックアップ
#include "pg_backup/transfer.hpp"

#include "common/file_digest.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "local_postgres/credentials.hpp"
#include "local_postgres/roles.hpp"
#include "pg_backup/format.hpp"
#include "pg_backup/policy.hpp"
#include "process/process_log.hpp"
#include "secret_launcher/launch.hpp"
#include "secret_launcher/private_dir.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <stdexcept>

namespace excubitor::pg_backup {
namespace {

using lapilli::Json;

constexpr const char* kPassword = "PG_BACKUP_LAUNCH_PASSWORD";

/** Both programs, but for their arguments and streams. */
void launch(const local_postgres::RunnerContext& context, const char* program, const char* name, const char* application, const char* role, int port, const std::string& password,
            const std::vector<std::string>& arguments, const secret_launcher::OnceOptions& streams) {
    local_postgres::Collector messages;
    secret_launcher::LaunchOptions options;
    options.name = name;
    options.secrets = {{kPassword, password}};
    options.files = {{"pgpass", ".conf", [role, port](const auto& secrets) { return local_postgres::pgpass_line(role, secrets.at(kPassword), port); }}};
    options.command = node_path::join(context.bin_dir, std::string(program) + ".exe");
    options.args = [&arguments](const auto&) { return arguments; };
    options.extra_env = [application](const auto& files) {
        return lapilli::process::EnvList{{"PGPASSFILE", files.at("pgpass")}, {"PGCONNECT_TIMEOUT", "10"}, {"PGAPPNAME", application}};
    };
    options.env = local_postgres::program_env(*context.env);
    options.secret_dir = context.secret_dir;
    options.out = options.err = messages.sink();
    const auto exit = secret_launcher::run_once(options, streams);
    if (exit.code != 0) {
        throw std::runtime_error(std::string(program) + " failed (exit " + (exit.code ? std::to_string(*exit.code) : "null") + "): " + local_postgres::sqlstate_only(messages.text()));
    }
}

/** A read-only transaction whose snapshot pg_dump reads too. */
class Snapshot {
public:
    explicit Snapshot(std::unique_ptr<Client> client) : client_(std::move(client)) {
        (void)client_->query("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
        id_ = client_->query("SELECT pg_export_snapshot() AS snapshot").at(0).at(0).value_or("");
    }
    [[nodiscard]] Client& client() const { return *client_; }
    [[nodiscard]] const std::string& id() const { return id_; }

private:
    std::unique_ptr<Client> client_;
    std::string id_;
};

/** The database's entry of the manifest. */
Json dump_database(const Tools& tools, const BackupOptions& options, const std::string& dir, const BackupDatabase& database) {
    const std::string name = database.name + ".dump.enc";
    const std::string file = node_path::join(dir, name);
    const auto partial = lapilli::fs::from_utf8(file + ".partial");
    const Snapshot snapshot(tools.connect({options.port, kReaderRole, options.password, database.name}));
    const auto tables = count_tables(snapshot.client(), database.excluded);

    std::ofstream out(partial, std::ios::binary | std::ios::trunc);
    const auto write = [&out](const std::string& bytes) {
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out) throw std::runtime_error("could not write the backup file");
    };
    Sealer sealer(options.key);
    std::exception_ptr broken;
    DumpRequest request;
    request.port = options.port;
    request.password = options.password;
    request.database = database.name;
    request.snapshot = snapshot.id();
    request.excluded = database.excluded;
    request.output = [&](std::string_view bytes) {
        try {
            write(sealer.add(bytes));
        } catch (...) {
            broken = std::current_exception();
            throw;
        }
    };
    try {
        tools.dump(request);
    } catch (const std::exception&) {
        if (broken) std::rethrow_exception(broken);
        throw;
    }
    write(sealer.finish());
    out.close();
    if (!out) throw std::runtime_error("could not write the backup file");
    lapilli::fs::stdfs::rename(partial, lapilli::fs::from_utf8(file));

    Json entry = Json::object();
    entry["name"] = database.name;
    entry["file"] = name;
    entry["bytes"] = static_cast<long long>(std::filesystem::file_size(lapilli::fs::from_utf8(file)));
    entry["sha256"] = file_sha256(file);
    entry["excluded"] = database.excluded;
    entry["tables"] = tables_json(tables);
    return entry;
}

/** One line for failed.json. */
std::string reason_of(const std::string& message) { return message.substr(0, std::min(message.find_first_of("\r\n"), std::size_t{300})); }

} // namespace

std::vector<std::string> dump_args(int port, const std::string& database, const std::string& snapshot, const std::vector<std::string>& excluded) {
    static const std::regex kSnapshot("[0-9A-Fa-f]+-[0-9A-Fa-f]+-[0-9]+");
    if (!std::regex_match(snapshot, kSnapshot)) throw std::runtime_error("unexpected snapshot id");
    // The nightly VACUUM FULL locks tables for a while.
    std::vector<std::string> args{"-h", "127.0.0.1", "-p", std::to_string(port), "-U", kReaderRole, "-d", ident(database), "-w", "--format=custom", "--snapshot=" + snapshot, "--lock-wait-timeout=10min"};
    for (const auto& table : excluded) args.push_back("--exclude-table-data-and-children=*." + ident(table));
    return args;
}

std::vector<std::string> restore_args(int port, const std::string& database, const std::string& owner) {
    return {"-h", "127.0.0.1", "-p", std::to_string(port), "-U", local_postgres::kSuperuser, "-d", ident(database), "-w", "--no-owner", "--role=" + ident(owner), "--exit-on-error", "--single-transaction"};
}

Tools real_tools(const local_postgres::RunnerContext& context) {
    Tools tools;
    tools.connect = libpq_connect(context.bin_dir);
    tools.dump = [context](const DumpRequest& request) {
        secret_launcher::OnceOptions streams;
        streams.raw_output = request.output;
        launch(context, "pg_dump", "pg-backup-dump", "ludiars-pg-backup", kReaderRole, request.port, request.password, dump_args(request.port, request.database, request.snapshot, request.excluded), streams);
    };
    tools.restore = [context](const RestoreRequest& request) {
        secret_launcher::OnceOptions streams;
        streams.input = request.input;
        launch(context, "pg_restore", "pg-backup-restore", "ludiars-pg-restore", local_postgres::kSuperuser, request.port, request.password, restore_args(request.port, request.database, request.owner), streams);
    };
    return tools;
}

BackupResult take_backup(const Tools& tools, const BackupOptions& options) {
    secret_launcher::ensure_private_dir(options.paths.root);
    std::filesystem::create_directories(lapilli::fs::from_utf8(options.paths.generations_dir));
    BackupResult result;
    with_lock(options.paths.lock_file, options.now_ms(), [&] {
        const long long started = options.now_ms();
        result.stamp = stamp_of(started);
        const std::string dir = node_path::join(options.paths.generations_dir, result.stamp);
        if (!std::filesystem::create_directory(lapilli::fs::from_utf8(dir))) throw std::runtime_error("generation " + result.stamp + " exists already");
        try {
            Json manifest = Json::object();
            manifest["format"] = 1;
            manifest["stamp"] = result.stamp;
            manifest["createdAt"] = process::iso_time(started);
            manifest["keyId"] = key_id(options.key);
            manifest["retentionDays"] = options.retention_days;
            manifest["databases"] = Json::array();
            for (const auto& database : databases()) {
                Json entry = dump_database(tools, options, dir, database);
                result.databases.push_back({database.name, entry["bytes"].get<long long>(), entry["tables"].size()});
                manifest["databases"].push_back(std::move(entry));
            }
            write_json(node_path::join(dir, "manifest.json"), manifest);
        } catch (const std::exception& error) {
            std::error_code ignored;
            std::filesystem::remove_all(lapilli::fs::from_utf8(dir), ignored);
            Json failed = Json::object();
            failed["stamp"] = result.stamp;
            failed["error"] = reason_of(error.what());
            try {
                write_json(node_path::join(dir, "failed.json"), failed);
            } catch (const std::exception&) {
                // The run's own error is the one to tell.
            }
            throw;
        }
    });
    return result;
}

std::unique_ptr<Client> as_admin(const Tools& tools, const AdminConnection& admin, const std::string& database) {
    return tools.connect({admin.port, local_postgres::kSuperuser, admin.password, database});
}

void drop_database(const Tools& tools, const AdminConnection& admin, const std::string& name) {
    (void)as_admin(tools, admin)->query("DROP DATABASE IF EXISTS " + ident(name) + " WITH (FORCE)");
}

Json compare_counts(const std::vector<TableRows>& expected, const std::vector<TableRows>& restored) {
    std::map<std::string, std::optional<long long>> found;
    for (const auto& table : restored) found[table.table] = table.rows;
    Json mismatches = Json::array();
    const auto differs = [&mismatches](const std::string& table, const std::optional<long long>& want, const std::optional<long long>& got) {
        Json item = Json::object();
        item["table"] = table;
        item["expected"] = fields::or_null(want);
        item["restored"] = fields::or_null(got);
        mismatches.push_back(std::move(item));
    };
    for (const auto& table : expected) {
        const auto got = found.find(table.table);
        const auto rows = got == found.end() ? std::nullopt : got->second;
        if (rows != std::optional(table.rows.value_or(0))) differs(table.table, table.rows, rows);
    }
    for (const auto& table : restored) {
        const bool known = std::any_of(expected.begin(), expected.end(), [&table](const auto& item) { return item.table == table.table; });
        if (!known) differs(table.table, std::nullopt, table.rows);
    }
    Json comparison = Json::object();
    comparison["matched"] = mismatches.empty();
    comparison["tables"] = expected.size();
    comparison["mismatches"] = std::move(mismatches);
    return comparison;
}

Json restore_into_new(const Tools& tools, const AdminConnection& admin, const RestoreTarget& target, const std::vector<TableRows>& expected) {
    const std::string& name = ident(target.database);
    const std::string& owner = ident(target.owner);
    {
        const auto client = as_admin(tools, admin);
        (void)client->query("CREATE DATABASE " + name + " OWNER " + owner + " TEMPLATE template0 ENCODING 'UTF8' LOCALE_PROVIDER builtin BUILTIN_LOCALE 'C.UTF-8' LOCALE 'C'");
        (void)client->query("REVOKE CONNECT, TEMPORARY ON DATABASE " + name + " FROM PUBLIC");
        (void)client->query("GRANT CONNECT ON DATABASE " + name + " TO " + owner);
    }
    try {
        std::ifstream in(lapilli::fs::from_utf8(target.file), std::ios::binary);
        if (!in) throw std::runtime_error("could not read the backup file (ENOENT)");
        Opener opener(target.keys);
        std::exception_ptr broken;
        RestoreRequest request;
        request.port = admin.port;
        request.password = admin.password;
        request.database = target.database;
        request.owner = target.owner;
        request.input = [&]() -> std::string {
            try {
                std::string piece(256 * 1024, '\0');
                std::string plain;
                while (plain.empty()) {
                    in.read(piece.data(), static_cast<std::streamsize>(piece.size()));
                    const auto count = static_cast<std::size_t>(in.gcount());
                    if (count == 0) {
                        if (in.bad()) throw std::runtime_error("could not read the backup file (EIO)");
                        opener.finish();
                        break;
                    }
                    plain = opener.add(std::string_view(piece).substr(0, count));
                }
                return plain;
            } catch (...) {
                broken = std::current_exception();
                throw;
            }
        };
        try {
            tools.restore(request);
        } catch (const std::exception&) {
            if (broken) std::rethrow_exception(broken);
            throw;
        }
        if (broken) std::rethrow_exception(broken);
        // The excluded tables too: they must be empty.
        return compare_counts(expected, count_tables(*as_admin(tools, admin, target.database), {}));
    } catch (const std::exception&) {
        try {
            drop_database(tools, admin, target.database);
        } catch (const std::exception&) {
            // The restore's own error is the one to tell; prune drops what is left.
        }
        throw;
    }
}

} // namespace excubitor::pg_backup
