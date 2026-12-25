// Domain: pg-backup
#include "pg_backup/admin.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "local_postgres/roles.hpp"
#include "local_postgres/setup.hpp"
#include "pg_backup/format.hpp"
#include "process/process_log.hpp"
#include "secret_launcher/private_dir.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <stdexcept>

namespace excubitor::pg_backup {
namespace {

using lapilli::Json;

constexpr long long kDay = 24LL * 60 * 60 * 1000;

/** A catalog entry's `env:`. */
class JsonEnv final : public env::Reader {
public:
    explicit JsonEnv(Json values) : values_(std::move(values)) {}
    [[nodiscard]] std::optional<std::string> get(std::string_view name) const override { return fields::text(values_, std::string(name).c_str()); }

private:
    Json values_;
};

const std::vector<std::string>& entry_names() {
    static const std::vector<std::string> kNames{kKeyEntry, kPreviousKeyEntry, kReaderUrlEntry};
    return kNames;
}

/** nullopt for a value that is no key. */
std::optional<std::string> id_of_key(const std::string& value) {
    try {
        return key_id(parse_key(value));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

/** A publish began to swap the databases; the record does not say whether it got through. */
bool swap_begun(const Json& record) { return fields::text(record, "swapStartedAt").has_value(); }

Json with(Json record, const char* key, const Json& value) {
    record[key] = value;
    return record;
}

} // namespace

Json Admin::values_of(const std::vector<std::string>& names) {
    return deps_.vault->with([&names](vault::Vault& vault) { return vault.values_of(names); });
}

long long Admin::days() { return retention_days(JsonEnv(deps_.job_env())); }

AdminConnection Admin::connection() {
    const auto port = deps_.port();
    if (!port) throw std::runtime_error("catalog entry pg-local has no port");
    const std::string& entry = local_postgres::find_role(local_postgres::kSuperuser).password_entry;
    const std::string password = fields::text_or_empty(values_of({entry}), entry.c_str());
    if (password.empty()) throw std::runtime_error("Vault has no " + entry + "; set up pg-local first");
    return {*port, password};
}

std::vector<std::string> Admin::keys() {
    const Json values = values_of(entry_names());
    std::vector<std::string> keys;
    for (const char* name : {kKeyEntry, kPreviousKeyEntry}) {
        if (const std::string value = fields::text_or_empty(values, name); !value.empty()) keys.push_back(parse_key(value));
    }
    if (keys.empty()) throw std::runtime_error(std::string("Vault has no ") + kKeyEntry + "; run `npm run pg-backup -- key`");
    return keys;
}

Json Admin::status() {
    const Json values = values_of(entry_names());
    Json status = Json::object();
    try {
        status["retention"] = check_retention(days(), JsonEnv(deps_.job_env()));
    } catch (const std::exception& error) {
        status["retention"] = Json{{"ok", false}, {"error", error.what()}};
    }
    status["entries"] = local_postgres::entry_list(entry_names(), values);
    status["keyId"] = fields::or_null(id_of_key(fields::text_or_empty(values, kKeyEntry)));
    status["generations"] = list_generations(deps_.paths.generations_dir);
    status["restores"] = list_records(deps_.paths.restores_dir);
    status["lastDrill"] = read_json(deps_.paths.drill_file);
    return status;
}

Json Admin::apply_key(bool rotate) {
    const long long lives = rotate ? days() : 0;
    return deps_.vault->with([&](vault::Vault& vault) {
        const Json current = vault.values_of(entry_names());
        std::string key = fields::text_or_empty(current, kKeyEntry);
        const bool generated = key.empty() || rotate;
        if (generated) {
            if (!key.empty()) {
                if (!fields::text_or_empty(current, kPreviousKeyEntry).empty()) {
                    throw std::runtime_error("the key before the last rotation is still needed by a kept generation; rotate again after it ages out (" + std::to_string(lives) + " days)");
                }
                vault.set_entry(kPreviousKeyEntry, key, "secret", deps_.now_ms());
            }
            key = generate_key();
            vault.set_entry(kKeyEntry, key, "secret", deps_.now_ms());
        }
        const bool reader = !fields::text_or_empty(current, kReaderUrlEntry).empty();
        local_postgres::bind_to_service(vault, kCode, kKeyEntry);
        if (reader) local_postgres::bind_to_service(vault, kCode, kReaderUrlEntry);
        Json result = Json::object();
        result["key_id"] = key_id(parse_key(key));
        result["generated"] = generated;
        result["reader_url"] = reader;
        result["restart"] = generated ? std::vector<std::string>{kCode} : std::vector<std::string>{};
        return result;
    });
}

Json Admin::prune() {
    const long long lives = days();
    const long long now = deps_.now_ms();
    const auto files = prune_generations(deps_.paths.generations_dir, lives, now);
    std::vector<std::string> dropped;
    std::optional<std::string> database_error;
    try {
        dropped = prune_databases(lives, now);
    } catch (const std::exception& error) {
        // pg-local is not there just now; the next prune tries again.
        database_error = error.what();
    }
    Json result = Json::object();
    result["removed"] = files.removed;
    result["failed"] = files.failed;
    result["droppedDatabases"] = dropped;
    if (database_error) result["databaseError"] = *database_error;
    result["previousKeyRemoved"] = drop_unused_previous_key();
    return result;
}

std::vector<std::string> Admin::prune_databases(long long days, long long now) {
    static const std::regex kCopy("([a-z_]+)_(drill|restore|replaced)_([0-9]{8})([0-9]{6})");
    const auto admin = connection();
    const auto names = as_admin(deps_.tools, admin)->query("SELECT datname FROM pg_database");
    const Json records = list_records(deps_.paths.restores_dir);
    std::vector<std::string> dropped;
    for (const auto& row : names) {
        const std::string name = row.at(0).value_or("");
        std::smatch parts;
        if (!std::regex_match(name, parts, kCopy)) continue;
        const std::string of = parts[1];
        if (std::none_of(databases().begin(), databases().end(), [&of](const auto& database) { return database.name == of; })) continue;
        // A drill drops its own; one that a crash left goes after a day.
        const long long limit = parts[2] == "drill" ? kDay : days * kDay;
        const auto at = parse_stamp(parts[3].str() + "T" + parts[4].str() + "Z");
        if (!at || now - *at < limit) continue;
        drop_database(deps_.tools, admin, name);
        dropped.push_back(name);
        for (const auto& record : records) {
            const bool own = fields::text(record, "id") == name;
            const bool replaced = fields::text(record, "replaced") == name;
            if (own && fields::text(record, "state") == "restored") {
                save_record(deps_.paths.restores_dir, with(with(record, "state", "discarded"), "discardedAt", process::iso_time(now)));
            }
            if (replaced) save_record(deps_.paths.restores_dir, with(record, "replacedDroppedAt", process::iso_time(now)));
            if (own || replaced) break;
        }
    }
    return dropped;
}

bool Admin::drop_unused_previous_key() {
    const std::string previous = fields::text_or_empty(values_of({kPreviousKeyEntry}), kPreviousKeyEntry);
    if (previous.empty()) return false;
    const auto id = id_of_key(previous);
    const Json generations = list_generations(deps_.paths.generations_dir);
    if (id && std::any_of(generations.begin(), generations.end(), [&id](const Json& item) { return fields::text(item, "keyId") == id; })) return false;
    deps_.vault->with([](vault::Vault& vault) { (void)vault.delete_entry(kPreviousKeyEntry); });
    return true;
}

std::string Admin::pick_generation(const std::string& stamp) {
    if (!stamp.empty()) {
        if (!parse_stamp(stamp)) throw std::runtime_error("generation must be a stamp like 20261209T183000Z");
        return stamp;
    }
    const Json generations = list_generations(deps_.paths.generations_dir);
    for (const auto& item : generations) {
        if (fields::text(item, "state") == "complete") return fields::text_or_empty(item, "stamp");
    }
    throw std::runtime_error("there is no complete generation");
}

Json Admin::restore_generation(const std::string& stamp, const Json& entry, const BackupDatabase& database, const std::string& target) {
    RestoreTarget into;
    into.file = node_path::join(deps_.paths.generations_dir, stamp + "/" + fields::text_or_empty(entry, "file"));
    into.keys = keys();
    into.database = target;
    into.owner = database.owner;
    return restore_into_new(deps_.tools, connection(), into, tables_of(fields::list(entry, "tables")));
}

Json Admin::drill(const std::string& generation, const std::string& only) {
    const std::string stamp = pick_generation(generation);
    const Json manifest = read_manifest(deps_.paths.generations_dir, stamp);
    if (manifest.is_null()) throw std::runtime_error("generation " + stamp + " is not complete");
    const auto admin = connection();
    (void)keys();
    std::vector<const BackupDatabase*> chosen;
    if (!only.empty()) chosen.push_back(&find_database(only));
    else for (const auto& database : databases()) chosen.push_back(&database);
    Json compared = Json::array();
    bool ok = true;
    for (const BackupDatabase* database : chosen) {
        const Json entry = manifest_database(manifest, database->name);
        if (entry.is_null()) throw std::runtime_error("generation " + stamp + " has no " + database->name);
        const std::string target = restored_name(database->name, "drill", deps_.now_ms());
        const Json comparison = restore_generation(stamp, entry, *database, target);
        try {
            drop_database(deps_.tools, admin, target);
        } catch (const std::exception&) {
            // prune drops it after a day.
        }
        ok = ok && fields::is_true(comparison, "matched");
        Json item = Json::object();
        item["name"] = database->name;
        item.update(comparison);
        compared.push_back(std::move(item));
    }
    Json result = Json::object();
    result["at"] = process::iso_time(deps_.now_ms());
    result["generation"] = stamp;
    result["databases"] = std::move(compared);
    result["ok"] = ok;
    secret_launcher::ensure_private_dir(deps_.paths.root);
    write_json(deps_.paths.drill_file, result);
    return result;
}

Json Admin::restore(const std::string& name, const std::string& generation) {
    const BackupDatabase& database = find_database(name);
    const std::string stamp = pick_generation(generation);
    const Json entry = manifest_database(read_manifest(deps_.paths.generations_dir, stamp), database.name);
    if (entry.is_null()) throw std::runtime_error("generation " + stamp + " has no complete " + database.name);
    (void)connection();
    const std::string target = restored_name(database.name, "restore", deps_.now_ms());
    const Json comparison = restore_generation(stamp, entry, database, target);
    Json record = Json::object();
    record["id"] = target;
    record["database"] = database.name;
    record["generation"] = stamp;
    record["createdAt"] = process::iso_time(deps_.now_ms());
    record["state"] = "restored";
    record["steps"] = Json::array();
    for (const auto& step : database.restore_steps) {
        Json item = Json::object();
        item["id"] = step.id;
        item["description"] = step.description;
        item["doneAt"] = nullptr;
        record["steps"].push_back(std::move(item));
    }
    record["countsMatched"] = fields::is_true(comparison, "matched");
    secret_launcher::ensure_private_dir(deps_.paths.root);
    save_record(deps_.paths.restores_dir, record);
    return with(record, "comparison", comparison);
}

Json Admin::mark_step(const std::string& id, const std::string& step) {
    Json record = load_record(deps_.paths.restores_dir, id);
    const std::string state = fields::text_or_empty(record, "state");
    if (state != "restored") throw std::runtime_error("the restore is " + state);
    std::vector<std::string> names;
    std::string open;
    for (auto& item : record["steps"]) {
        const std::string name = fields::text_or_empty(item, "id");
        const bool done = !fields::text_or_empty(item, "doneAt").empty();
        if (name == step) {
            if (!open.empty()) throw std::runtime_error("step " + open + " comes first");
            if (!done) item["doneAt"] = process::iso_time(deps_.now_ms());
            save_record(deps_.paths.restores_dir, record);
            return record;
        }
        if (!done && open.empty()) open = name;
        names.push_back(name);
    }
    throw std::runtime_error("unknown step: " + step + " (steps: " + lapilli::text::js_join(names, ", ") + ")");
}

Json Admin::publish(const std::string& id) {
    const Json record = load_record(deps_.paths.restores_dir, id);
    if (const auto blockers = publish_blockers(record); !blockers.empty()) throw std::runtime_error("cannot publish: " + lapilli::text::js_join(blockers, "; "));
    const std::string of = fields::text_or_empty(record, "database");
    const BackupDatabase& database = find_database(of);
    const std::string& now_used = ident(database.name);
    const std::string restored = ident(fields::text_or_empty(record, "id"));
    const auto client = as_admin(deps_.tools, connection());
    const auto exists = [&client](const std::string& name) { return !client->query("SELECT 1 FROM pg_database WHERE datname = $1", {name}).empty(); };
    const auto finish = [&](const std::optional<std::string>& replaced) {
        if (replaced) (void)client->query("REVOKE CONNECT, TEMPORARY ON DATABASE " + *replaced + " FROM PUBLIC");
        for (const auto& known : local_postgres::databases()) {
            if (known.name != now_used) continue;
            for (const auto& statement : local_postgres::database_access_statements(known)) (void)client->query(statement);
        }
        save_record(deps_.paths.restores_dir, with(with(with(record, "state", "published"), "publishedAt", process::iso_time(deps_.now_ms())), "replaced", fields::or_null(replaced)));
        Json result = Json::object();
        result["database"] = database.name;
        result["replaced"] = fields::or_null(replaced);
        result["restart"] = std::vector<std::string>{database.service};
        return result;
    };
    // An earlier publish ended between the swap and its record: the rest of it is done, whoever is connected by now.
    if (swap_begun(record) && !exists(restored) && exists(now_used)) return finish(fields::text(record, "replaced"));
    const auto busy = client->query("SELECT DISTINCT datname FROM pg_stat_activity WHERE datname = ANY($1::text[]) AND pid <> pg_backend_pid()", {"{" + now_used + "," + restored + "}"});
    if (!busy.empty()) {
        std::vector<std::string> names;
        for (const auto& row : busy) names.push_back(row.at(0).value_or(""));
        throw std::runtime_error("stop the service first: " + lapilli::text::js_join(names, ", ") + " still has connections");
    }
    std::optional<std::string> replaced;
    if (exists(now_used)) replaced = restored_name(now_used, "replaced", deps_.now_ms());
    save_record(deps_.paths.restores_dir, with(with(record, "swapStartedAt", process::iso_time(deps_.now_ms())), "replaced", fields::or_null(replaced)));
    (void)client->query("BEGIN");
    try {
        if (replaced) (void)client->query("ALTER DATABASE " + now_used + " RENAME TO " + *replaced);
        (void)client->query("ALTER DATABASE " + restored + " RENAME TO " + now_used);
        (void)client->query("COMMIT");
    } catch (const std::exception&) {
        try {
            (void)client->query("ROLLBACK");
        } catch (const std::exception&) {
            // The connection's end does it.
        }
        throw;
    }
    return finish(replaced);
}

Json Admin::discard(const std::string& id) {
    const Json record = load_record(deps_.paths.restores_dir, id);
    const auto admin = connection();
    const std::string state = fields::text_or_empty(record, "state");
    const std::string now = process::iso_time(deps_.now_ms());
    const std::string replaced = fields::text_or_empty(record, "replaced");
    if (state == "restored") {
        const std::string name = fields::text_or_empty(record, "id");
        if (swap_begun(record) && as_admin(deps_.tools, admin)->query("SELECT 1 FROM pg_database WHERE datname = $1", {name}).empty()) {
            throw std::runtime_error("the publish of this restore was interrupted; run publish again first");
        }
        drop_database(deps_.tools, admin, name);
        save_record(deps_.paths.restores_dir, with(with(record, "state", "discarded"), "discardedAt", now));
        return Json{{"dropped", name}};
    }
    if (state == "published" && !replaced.empty() && fields::text_or_empty(record, "replacedDroppedAt").empty()) {
        drop_database(deps_.tools, admin, replaced);
        save_record(deps_.paths.restores_dir, with(record, "replacedDroppedAt", now));
        return Json{{"dropped", replaced}};
    }
    return Json{{"dropped", nullptr}};
}

} // namespace excubitor::pg_backup
