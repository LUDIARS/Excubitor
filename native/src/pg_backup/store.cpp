// Domain: pg-backup
#include "pg_backup/store.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/private_file.hpp"
#include "local_postgres/setup.hpp"
#include "pg_backup/policy.hpp"
#include "process/identity.hpp"
#include "process/process_log.hpp"
#include "secret_launcher/private_dir.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <regex>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace excubitor::pg_backup {
namespace {

using lapilli::Json;

constexpr long long kDay = 24LL * 60 * 60 * 1000;

long long own_pid() {
#ifdef _WIN32
    return _getpid();
#else
    return getpid();
#endif
}

/** Sorted; empty when the folder is not there. */
std::vector<std::string> names_in(const std::string& dir) {
    std::vector<std::string> names;
    std::error_code error;
    for (std::filesystem::directory_iterator entry(lapilli::fs::from_utf8(dir), error), end; !error && entry != end; entry.increment(error)) {
        names.push_back(lapilli::fs::to_utf8(entry->path().filename()));
    }
    std::sort(names.begin(), names.end());
    return names;
}

bool remove_folder(const std::string& path) {
    std::error_code error;
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::filesystem::remove_all(lapilli::fs::from_utf8(path), error);
        if (!error) return true;
    }
    return false;
}

} // namespace

Paths paths(const env::Reader& env) {
    Paths paths;
    paths.root = env.get("EXCUBITOR_PG_BACKUP_ROOT").value_or(node_path::join(secret_launcher::local_app_data(env), "LUDIARS/pg-backup"));
    paths.generations_dir = node_path::join(paths.root, "generations");
    paths.restores_dir = node_path::join(paths.root, "restores");
    paths.drill_file = node_path::join(paths.root, "last-drill.json");
    paths.lock_file = node_path::join(paths.root, "backup.lock");
    paths.bin_dir = local_postgres::paths(env).bin_dir;
    return paths;
}

void write_json(const std::string& path, const Json& value) { lapilli::fs::write_file_atomic(lapilli::fs::from_utf8(path), lapilli::json::stringify(value, 2) + "\n"); }

Json read_json(const std::string& path) {
    try {
        return lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(path), 64u << 20));
    } catch (const std::exception&) {
        return nullptr;
    }
}

Json read_manifest(const std::string& generations_dir, const std::string& stamp) {
    if (!parse_stamp(stamp)) return nullptr;
    Json manifest = read_json(node_path::join(generations_dir, stamp + "/manifest.json"));
    return manifest.is_object() && fields::member(manifest, "databases") != nullptr ? manifest : Json(nullptr);
}

Json manifest_database(const Json& manifest, const std::string& name) {
    for (const auto& database : fields::list(manifest, "databases")) {
        if (fields::text(database, "name") == name) return database;
    }
    return nullptr;
}

Json list_generations(const std::string& generations_dir) {
    Json list = Json::array();
    auto names = names_in(generations_dir);
    std::reverse(names.begin(), names.end());
    for (const auto& stamp : names) {
        const auto at = parse_stamp(stamp);
        if (!at) continue;
        const Json manifest = read_manifest(generations_dir, stamp);
        Json item = Json::object();
        item["stamp"] = stamp;
        item["createdAt"] = process::iso_time(*at);
        const Json failed = manifest.is_null() ? read_json(node_path::join(generations_dir, stamp + "/failed.json")) : Json(nullptr);
        item["state"] = !manifest.is_null() ? "complete" : failed.is_object() ? "failed" : "incomplete";
        item["keyId"] = fields::or_null(fields::text(manifest, "keyId"));
        item["databases"] = Json::array();
        for (const auto& database : fields::list(manifest, "databases")) {
            Json one = Json::object();
            one["name"] = fields::text_or_empty(database, "name");
            one["bytes"] = fields::or_null(fields::number(database, "bytes"));
            item["databases"].push_back(std::move(one));
        }
        if (const std::string error = fields::text_or_empty(failed, "error"); !error.empty()) item["error"] = error;
        list.push_back(std::move(item));
    }
    return list;
}

Pruned prune_generations(const std::string& generations_dir, long long retention_days, long long now_ms) {
    Pruned pruned;
    for (const auto& stamp : names_in(generations_dir)) {
        const auto at = parse_stamp(stamp);
        if (!at || *at > now_ms - retention_days * kDay) continue;
        (remove_folder(node_path::join(generations_dir, stamp)) ? pruned.removed : pruned.failed).push_back(stamp);
    }
    return pruned;
}

void save_record(const std::string& restores_dir, const Json& record) { write_json(node_path::join(restores_dir, ident(fields::text_or_empty(record, "id")) + ".json"), record); }

Json load_record(const std::string& restores_dir, const std::string& id) {
    Json record = read_json(node_path::join(restores_dir, ident(id) + ".json"));
    if (!record.is_object()) throw std::runtime_error("no restore " + id);
    return record;
}

Json list_records(const std::string& restores_dir) {
    static const std::regex kName("[a-z0-9_]+\\.json");
    Json records = Json::array();
    for (const auto& name : names_in(restores_dir)) {
        if (!std::regex_match(name, kName)) continue;
        // One that is being written is listed the next time.
        if (Json record = read_json(node_path::join(restores_dir, name)); record.is_object()) records.push_back(std::move(record));
    }
    return records;
}

std::vector<std::string> publish_blockers(const Json& record) {
    const std::string state = fields::text_or_empty(record, "state");
    if (state != "restored") return {"the restore is " + state};
    std::vector<std::string> blockers;
    if (!fields::is_true(record, "countsMatched")) blockers.emplace_back("the row counts did not match the backup");
    for (const auto& step : fields::list(record, "steps")) {
        if (fields::text_or_empty(step, "doneAt").empty()) blockers.push_back("step " + fields::text_or_empty(step, "id") + " is not done");
    }
    return blockers;
}

void with_lock(const std::string& path, long long now_ms, const std::function<void()>& run) {
    constexpr double kStale = 12.0 * 60 * 60 * 1000;
    Json own = Json::object();
    own["pid"] = own_pid();
    own["at"] = now_ms;
    const std::string text = lapilli::json::stringify(own);
    const auto remove = [&path] {
        std::error_code error;
        std::filesystem::remove(lapilli::fs::from_utf8(path), error);
    };
    if (!create_private_file(path, text)) {
        const Json held = read_json(path);
        const auto pid = fields::number(held, "pid");
        const auto at = fields::number(held, "at");
        const bool stale = !pid || !at || !process::is_pid_alive(static_cast<long long>(*pid)) || static_cast<double>(now_ms) - *at > kStale;
        if (stale) remove();
        if (!stale || !create_private_file(path, text)) throw std::runtime_error("another backup is running");
    }
    struct Release {
        const decltype(remove)& now;
        ~Release() { now(); }
    } const release{remove};
    run();
}

} // namespace excubitor::pg_backup
