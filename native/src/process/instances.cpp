// Domain: service-startup
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
#include "process/instances.hpp"

namespace excubitor::process {
namespace {

db::Value optional_value(const std::optional<long long>& value) {
    if (!value) return std::monostate{};
    return static_cast<std::int64_t>(*value);
}

/** node / dev-process-md have no row until the first write (the docker scanner makes none). */
void ensure_instance_row(db::Database& database, const std::string& code) {
    database.run(
        "INSERT INTO service_instances (id, service_id, state, created_at, updated_at) "
        "SELECT lower(hex(randomblob(16))), s.id, 'pending', unixepoch() * 1000, unixepoch() * 1000 "
        "FROM services s "
        "WHERE s.code = ?1 "
        "AND NOT EXISTS (SELECT 1 FROM service_instances si WHERE si.service_id = s.id)",
        {code});
}

} // namespace

std::vector<PersistedInstance> reconcile_candidates(db::Database& database) {
    const auto rows = database.all(
        "SELECT s.code AS code, si.pid AS pid, si.state AS state, si.started_at AS started_at, "
        "CASE WHEN json_valid(si.extra) THEN json_extract(si.extra, '$.executable') END AS executable "
        "FROM service_instances si "
        "JOIN services s ON s.id = si.service_id "
        "WHERE si.state IN ('running', 'pending') "
        "OR (si.state = 'crashed' AND si.pid IS NOT NULL)");
    std::vector<PersistedInstance> out;
    for (const db::Row& row : rows) {
        PersistedInstance instance;
        instance.code = db::as_text(row[0]).value_or("");
        if (const auto pid = db::as_integer(row[1])) instance.pid = *pid;
        instance.state = db::as_text(row[2]).value_or("");
        if (const auto started_at = db::as_integer(row[3])) instance.started_at = *started_at;
        if (const auto executable = db::as_text(row[4])) instance.executable = *executable;
        out.push_back(std::move(instance));
    }
    return out;
}

void mark_instance_crashed(db::Database& database, const std::string& code) {
    database.run(
        "UPDATE service_instances "
        "SET state = 'crashed', pid = NULL, updated_at = unixepoch() * 1000 "
        "WHERE service_id IN (SELECT id FROM services WHERE code = ?1)",
        {code});
}

void persist_adopted_identity(db::Database& database, const std::string& code, const Identity& identity) {
    ensure_instance_row(database, code);
    database.run(
        "UPDATE service_instances "
        "SET state = 'running', pid = ?2, started_at = ?3, "
        "last_seen_at = unixepoch() * 1000, updated_at = unixepoch() * 1000 "
        "WHERE service_id IN (SELECT id FROM services WHERE code = ?1)",
        {code, static_cast<std::int64_t>(identity.pid), static_cast<std::int64_t>(identity.started_at)});
}

void update_instance_status(db::Database& database, const std::string& code, const std::string& state,
                            std::optional<long long> pid, std::optional<long long> exit_code,
                            std::optional<EpochMs> started_at) {
    ensure_instance_row(database, code);
    database.run(
        "UPDATE service_instances "
        "SET state = ?2, pid = ?3, last_seen_at = unixepoch() * 1000, "
        "started_at = CASE "
        "WHEN ?5 IS NOT NULL THEN ?5 "
        "WHEN ?2 = 'running' OR (?2 = 'pending' AND ?3 IS NOT NULL) THEN unixepoch() * 1000 "
        "ELSE started_at END, "
        "exit_code = ?4, updated_at = unixepoch() * 1000 "
        "WHERE service_id IN (SELECT id FROM services WHERE code = ?1)",
        {code, state, optional_value(pid), optional_value(exit_code), optional_value(started_at)});
}

void record_instance_executable(db::Database& database, const std::string& code, const std::optional<std::string>& executable) {
    ensure_instance_row(database, code);
    database.run(
        "UPDATE service_instances "
        "SET extra = CASE WHEN ?2 IS NULL "
        "THEN CASE WHEN json_valid(extra) THEN json_remove(extra, '$.executable') ELSE extra END "
        "ELSE json_set(CASE WHEN json_valid(extra) AND json_type(extra) = 'object' THEN extra ELSE '{}' END, '$.executable', ?2) END, "
        "updated_at = unixepoch() * 1000 "
        "WHERE service_id IN (SELECT id FROM services WHERE code = ?1)",
        {code, executable ? db::Value(*executable) : db::Value(std::monostate{})});
}

} // namespace excubitor::process
