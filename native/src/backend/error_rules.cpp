// Domain: http-api
#include <lapilli/url.hpp>
#include "backend/error_rules.hpp"
#include "db/sqlite.hpp"
#include <lapilli/json.hpp>
#include <array>

namespace excubitor::backend {
namespace {
using lapilli::Json;

std::optional<LocalResponse> unavailable(bool standalone) {
    if (!standalone) return std::nullopt;
    LocalResponse result;
    result.status = 503;
    result.body = R"({"error":"observation_unavailable"})";
    return result;
}
} // namespace

std::optional<LocalResponse> error_rules_read(const std::string& path, bool standalone) {
    try {
        db::Database database(path,db::Database::Mode::read_only);
        database.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF");
        // src/index.ts GET /api/v1/error-rules. Pin the projection to the
        // original schema. Do not expose future columns or interpret patterns.
        constexpr std::array fields{"id","name","pattern","pattern_type","severity",
                                    "service_codes","is_active","created_at","updated_at"};
        Json rules = Json::array();
        for (const auto& row : database.all(
                "SELECT id,name,pattern,pattern_type,severity,service_codes,is_active,created_at,updated_at "
                "FROM error_rules ORDER BY name ASC")) {
            Json item = Json::object();
            for (std::size_t i=0; i<fields.size(); ++i) {
                const auto& value = row.at(i);
                if (std::holds_alternative<std::monostate>(value)) item[fields[i]] = nullptr;
                else if (auto text = std::get_if<std::string>(&value)) item[fields[i]] = *text;
                else if (auto integer = std::get_if<std::int64_t>(&value)) item[fields[i]] = *integer;
                else item[fields[i]] = std::get<double>(value);
            }
            rules.push_back(std::move(item));
        }
        LocalResponse response;
        Json body = Json::object();
        body["rules"] = std::move(rules);
        response.body = lapilli::json::stringify(body);
        return response;
    } catch (const db::SqliteError&) {
        return unavailable(standalone);
    } catch (const Json::exception&) {
        return unavailable(standalone);
    }
}

// src/index.ts GET /api/v1/error-tasks. Keep the projection fixed even if
// a future writer adds private fields. SQLite chooses the order of ties.
LocalResponse error_tasks_read(const std::string& path, std::string_view target) {
    const auto pos = target.find('?');
    const auto params = pos == target.npos ? lapilli::url::QueryList{} : lapilli::url::parse_query(target.substr(pos));
    const auto state = lapilli::url::query_get(params,"state").value_or("");
    constexpr std::array fields{
        "id","rule_id","service_instance_id","severity","summary","log_excerpt","occurrence_count",
        "first_seen_at","last_seen_at","state","snooze_until","triaged_by","triaged_at","note",
        "auto_fix_state","auto_fix_attempts","auto_fix_run_id","created_at","updated_at",
        "issue_dispatch_attempts","issue_dispatch_next_at","service_code","service_name"};
    std::string sql = "SELECT ";
    // The SQLite wrapper returns BLOB bytes as strings. Preserve the Node
    // Buffer JSON representation instead of interpreting them as UTF-8.
    for (std::string_view key : fields) {
        if (sql != "SELECT ") sql += ',';
        const std::string col = key == "service_code" ? "s.code" :
                                key == "service_name" ? "s.name" : "et." + std::string(key);
        sql += col + ",typeof(" + col + ")='blob'";
    }
    sql += " FROM error_tasks et LEFT JOIN service_instances si ON si.id=et.service_instance_id"
           " LEFT JOIN services s ON s.id=si.service_id";
    std::vector<db::Value> bindings;
    if (!state.empty()) {
        sql += " WHERE et.state=?";
        bindings.emplace_back(state);
    }
    sql += " ORDER BY et.last_seen_at DESC LIMIT 200";
    LocalResponse response;
    try {
        db::Database database(path,db::Database::Mode::read_only);
        database.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF");
        Json tasks = Json::array();
        for (const auto& row : database.all(sql,bindings)) {
            Json task = Json::object();
            for (std::size_t i=0; i<fields.size(); ++i) {
                const auto& value = row.at(2*i);
                auto& out = task[fields[i]];
                if (std::get<std::int64_t>(row.at(2*i+1))) {
                    Json data = Json::array();
                    for (unsigned char byte : std::get<std::string>(value)) data.push_back(byte);
                    out = Json{{"type","Buffer"},{"data",std::move(data)}};
                } else if (auto text = std::get_if<std::string>(&value)) out = *text;
                else if (auto n = std::get_if<std::int64_t>(&value)) {
                    if (*n > 9007199254740991LL || *n < -9007199254740991LL) out = static_cast<double>(*n);
                    else out = *n;
                } else if (auto real = std::get_if<double>(&value)) out = *real;
                else out = nullptr;
            }
            tasks.push_back(std::move(task));
        }
        Json body = Json::object();
        body["tasks"] = std::move(tasks);
        response.body = lapilli::json::stringify(body);
    } catch (const db::SqliteError& e) {
        response.status = 500;
        Json failure{{"error","internal_server_error"}};
        // Never expose a file name or arbitrary SQLite diagnostics.
        for (std::string table : {"error_tasks","service_instances","services"}) {
            const auto message = "no such table: " + table;
            if (e.what() == "prepare: " + message) failure["message"] = message;
        }
        response.body = lapilli::json::stringify(failure);
    }
    return response;
}
} // namespace excubitor::backend
