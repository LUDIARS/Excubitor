#include "backend/service_routes.hpp"

#include "common/json_fields.hpp"
#include "process/port_rules.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>

namespace excubitor::backend {
namespace {

using lapilli::Json;
using fields::or_null;

std::optional<long long> valid_port(const std::optional<double>& value) {
    if (!value || std::floor(*value) != *value || *value <= 0 || *value > 65535) return std::nullopt;
    return static_cast<long long>(*value);
}

/** The columns of both service queries. */
constexpr const char* kSelect = R"SQL(
    SELECT s.id, s.code, s.name, s.catalog_snapshot, s.updated_at,
           si.id, si.state, si.pid, si.docker_id, si.last_seen_at,
           si.git_branch, si.git_hash, si.git_dirty, si.package_version, si.disk_version, si.reported_version, si.port,
           lh.ok, lh.probed_at, lh.detail,
           h.hostname, h.name,
           si.exit_code, si.updated_at, has.down_since
    FROM services s
    LEFT JOIN service_instances si ON si.service_id = s.id
    LEFT JOIN liveness_history lh ON lh.id = (
        SELECT lh2.id FROM liveness_history lh2 WHERE lh2.service_instance_id = si.id ORDER BY lh2.probed_at DESC, lh2.id DESC LIMIT 1
    )
    LEFT JOIN hosts h ON h.id = si.host_id
    LEFT JOIN health_alert_state has ON has.service_code = s.code
)SQL";
enum Column {
    kId, kCode, kName, kSnapshot, kUpdatedAt, kInstanceId, kState, kPid, kDockerId, kLastSeenAt, kGitBranch, kGitHash, kGitDirty,
    kPackageVersion, kDiskVersion, kReportedVersion, kPort, kHealthOk, kHealthAt, kHealthDetail, kHostname, kHostName, kExitCode,
    kInstanceUpdatedAt, kDownSince,
};

Json json_value(const db::Value& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value)) return Json(*integer);
    if (const auto* real = std::get_if<double>(&value)) return Json(*real);
    if (const auto* text = std::get_if<std::string>(&value)) return Json(*text);
    return nullptr;
}

/** parseHealthDetail */
std::pair<Json, Json> health_detail(const db::Value& raw) {
    const auto text = db::as_text(raw);
    if (!text) return {nullptr, nullptr};
    const auto value = lapilli::json::try_parse(*text);
    if (!value) return {nullptr, *text};
    if (value->is_object()) return {or_null(fields::text(*value, "reason")), or_null(fields::text(*value, "detail"))};
    if (value->is_array()) return {nullptr, nullptr};
    return {nullptr, *text};
}

/** The part Node has no answer for (duet-ops-requirements.md). */
Json ops_view(const db::Row& row, const Json& service, const std::string& state) {
    const Json* watch = fields::member(service, "watch");
    const bool autostart = fields::is_true(service, "autostart");
    const std::string policy = fields::text(service, "restart_policy").value_or("no");
    Json ops = Json::object();
    ops["always_on"] = watch == nullptr ? autostart : fields::boolean(*watch, "always_on").value_or(autostart);
    ops["importance"] = watch == nullptr ? std::string("normal") : fields::text(*watch, "importance").value_or("normal");
    ops["down_since"] = json_value(row[kDownSince]);
    Json last_exit = nullptr;
    if (db::as_integer(row[kExitCode])) {
        last_exit = Json::object();
        last_exit["code"] = json_value(row[kExitCode]);
        last_exit["recorded_at"] = state == "crashed" || state == "stopped" ? json_value(row[kInstanceUpdatedAt]) : Json(nullptr);
    }
    ops["last_exit"] = std::move(last_exit);
    Json restart = Json::object();
    restart["policy"] = policy;
    restart["max_restart"] = policy == "no" ? Json(nullptr) : or_null(fields::number(service, "max_restart"));
    ops["restart"] = std::move(restart);
    Json reason = nullptr;
    if (state == "unknown" || state == "pending") {
        if (!db::as_text(row[kInstanceId])) {
            const bool checkable = fields::member(service, "health") != nullptr || !process::managed_ports_for_service(service).empty();
            reason = checkable ? "まだ一度も確かめていない" : "確かめ方が無い (health も port も catalog に無い)";
        } else reason = db::as_integer(row[kHealthOk]) ? "確かめた結果がまだ状態に入っていない" : "確かめ方が無い (health も port も catalog に無い)";
    }
    ops["state_reason"] = std::move(reason);
    return ops;
}

struct RowContext {
    const monitor::PortReportSnapshot& ports;
    const std::map<std::string, monitor::DowntimeSummary>& downtime;
    const std::string& hostname;
};

/** serviceRowView with portOwnershipByCode for one row. */
Json row_view(const db::Row& row, const RowContext& context) {
    const std::string code = db::as_text(row[kCode]).value_or("");
    const auto parsed = lapilli::json::try_parse(db::as_text(row[kSnapshot]).value_or(""));
    if (!parsed) throw std::runtime_error("catalog snapshot of " + code + " is not JSON");
    const Json& service = *parsed;
    const std::string state = db::as_text(row[kState]).value_or("unknown");
    const std::optional<bool> health_ok =
        db::as_integer(row[kHealthOk]) ? std::optional<bool>(*db::as_integer(row[kHealthOk]) != 0) : std::nullopt;
    const Json ports = service_port_view(service, true, db::as_integer(row[kPort]));
    const auto declared = fields::number(ports, "port");
    const auto pid = db::as_integer(row[kPid]);
    const auto host = db::as_text(row[kHostname]);
    // A listener list of this PC says nothing about another host's or a container's service.
    const bool local = context.ports.listeners_observed && !db::as_text(row[kDockerId]) &&
                       (!host || lapilli::text::ascii_lower(*host) == lapilli::text::ascii_lower(context.hostname));
    const auto ownership = monitor::classify_port_ownership(
        declared ? std::optional<long long>(static_cast<long long>(*declared)) : std::nullopt,
        pid && *pid > 0 ? std::optional<long long>(*pid) : std::nullopt,
        process::listeners_for_service(service, context.ports.report->listeners), health_ok, local);
    const auto [reason, detail] = health_detail(row[kHealthDetail]);

    Json view = Json::object();
    view["id"] = json_value(row[kId]);
    view["code"] = code;
    view["name"] = json_value(row[kName]);
    view["catalog_snapshot"] = service;
    view["state"] = state;
    view["docker_id"] = json_value(row[kDockerId]);
    view["last_seen_at"] = json_value(row[kLastSeenAt]);
    view["git_branch"] = json_value(row[kGitBranch]);
    view["git_hash"] = json_value(row[kGitHash]);
    view["git_dirty"] = json_value(row[kGitDirty]);
    view["package_version"] = json_value(row[kPackageVersion]);
    view["disk_version"] = json_value(row[kDiskVersion]);
    view["reported_version"] = json_value(row[kReportedVersion]);
    view["version_reconcile"] = reconcile_status(db::as_text(row[kDiskVersion]), db::as_text(row[kReportedVersion]));
    for (auto it = ports.begin(); it != ports.end(); ++it) view[it.key()] = it.value();
    Json host_view = nullptr;
    if (host && !host->empty()) {
        host_view = Json::object();
        host_view["hostname"] = *host;
        host_view["name"] = json_value(row[kHostName]);
    }
    view["host"] = std::move(host_view);
    view["health_ok"] = or_null(health_ok);
    view["health_reason"] = reason;
    view["health_detail"] = detail;
    view["health_checked_at"] = json_value(row[kHealthAt]);
    view["port_owner"] = monitor::port_owner_name(ownership.owner);
    view["port_holder_pids"] = ownership.holder_pids;
    view["health_trusted"] = ownership.health_trusted;
    view["port_owner_reason"] = or_null(ownership.reason);
    const auto downtime = context.downtime.find(code);
    view["downtime_24h"] = downtime == context.downtime.end() ? Json(nullptr) : downtime->second.to_json();
    view["updated_at"] = json_value(row[kUpdatedAt]);
    view["ops"] = ops_view(row, service, state);
    return view;
}

/** serviceFunctionMetricPort */
std::optional<long long> function_metric_port(const Json& service) {
    if (const auto port = fields::number(service, "backend_port")) return static_cast<long long>(*port);
    const Json& ports = fields::list(service, "ports");
    for (const Json& entry : ports) {
        const std::string role = fields::text_or_empty(entry, "role");
        if (role != "backend" && role != "api" && role != "service") continue;
        if (const auto port = fields::number(entry, "port")) return static_cast<long long>(*port);
        break;
    }
    for (const char* key : {"port", "frontend_port"}) {
        if (const auto port = fields::number(service, key)) return static_cast<long long>(*port);
    }
    if (!ports.empty()) {
        if (const auto port = fields::number(ports[0], "port")) return static_cast<long long>(*port);
    }
    return std::nullopt;
}

LocalResponse function_metrics(const ApiRequest& request, const CatalogState& catalog, long long timeout_ms) {
    const std::string code = request.param("code");
    const auto current = catalog.get();
    const Json* service = find_service(*current, code);
    if (service == nullptr) return json_response(Json{{"error", "service_not_found"}, {"code", code}}, 404);
    const auto port = function_metric_port(*service);
    if (!port) {
        return json_response(Json{{"error", "function_metrics_unavailable"}, {"code", code}, {"message", "service has no local port configured"}}, 400);
    }
    lapilli::url::QueryList query;
    for (const char* key : {"limit", "kind", "domain", "sort", "service"}) {
        const auto value = request.query_value(key);
        if (value && !value->empty()) query.emplace_back(key, *value);
    }
    const std::string text = lapilli::url::serialize_query(query);
    const std::string source = "http://127.0.0.1:" + std::to_string(*port) + "/v1/instrumentation/functions" + (text.empty() ? "" : "?" + text);
    lapilli::http::ClientRequest upstream;
    upstream.url = source;
    upstream.redirect = lapilli::http::RedirectMode::follow;
    upstream.headers.emplace_back("accept", "application/json");
    upstream.timeout = std::chrono::milliseconds(timeout_ms);
    upstream.connect_timeout = upstream.timeout;
    lapilli::http::FetchFailure failure;
    const auto response = lapilli::http::try_fetch(upstream, &failure);
    if (!response) {
        return json_response(Json{{"error", "function_metrics_request_failed"}, {"code", code}, {"source_url", source}, {"message", failure.message}}, 502);
    }
    const std::string body_text = lapilli::text::sanitize_utf8(response->body);
    Json body = nullptr;
    if (!body_text.empty()) {
        if (auto parsed = lapilli::json::try_parse(body_text)) body = std::move(*parsed);
        else {
            const std::u16string units = lapilli::text::to_utf16(body_text);
            body = units.size() > 4000 ? lapilli::text::to_utf8(units.substr(0, 4000)) + "..." : body_text;
        }
    }
    if (response->ok()) return json_response(Json{{"code", code}, {"source_url", source}, {"snapshot", body}});
    Json message = body.is_string() ? body : Json(nullptr);
    if (body.is_object()) {
        const Json* given = fields::member(body, "message") != nullptr ? fields::member(body, "message") : fields::member(body, "error");
        if (given != nullptr && given->is_string()) message = *given;
    }
    if (message.is_null()) message = std::string(lapilli::http::reason_phrase(response->status));
    return json_response(Json{{"error", "function_metrics_upstream_failed"}, {"code", code}, {"source_url", source}, {"status", response->status},
                              {"message", message}, {"upstream", body}}, 502);
}

} // namespace

std::string reconcile_status(const std::optional<std::string>& disk, const std::optional<std::string>& reported) {
    const std::string a = lapilli::text::js_trim(disk.value_or(""));
    const std::string b = lapilli::text::js_trim(reported.value_or(""));
    const auto unresolved = [](const std::string& value) { return value.empty() || value == "unknown" || value == "0.0.0+unversioned"; };
    if (unresolved(a) || unresolved(b)) return "unknown";
    return a == b ? "match" : "mismatch";
}

Json service_port_view(const Json& catalog_snapshot, bool snapshot_readable, const std::optional<long long>& observed_port) {
    const auto observed = valid_port(observed_port ? std::optional<double>(static_cast<double>(*observed_port)) : std::nullopt);
    Json view = Json::object();
    if (!snapshot_readable) {
        view["port"] = nullptr;
        view["observed_port"] = or_null(observed);
        view["port_source"] = "invalid_catalog";
        view["port_mismatch"] = false;
        return view;
    }
    if (catalog_snapshot.is_object() && catalog_snapshot.contains("port")) {
        const Json& value = catalog_snapshot["port"];
        const auto declared = valid_port(value.is_number() ? std::optional<double>(value.get<double>()) : std::nullopt);
        view["port"] = or_null(declared);
        view["observed_port"] = or_null(observed);
        view["port_source"] = value.is_null() || declared ? "catalog" : "invalid_catalog";
        view["port_mismatch"] = observed && declared && *observed != *declared;
        return view;
    }
    view["port"] = or_null(observed);
    view["observed_port"] = or_null(observed);
    view["port_source"] = observed ? "observation" : "none";
    view["port_mismatch"] = false;
    return view;
}

void add_service_routes(ApiRouter& router, monitor::Monitor& monitor, const CatalogState& catalog, ServiceRoutesOptions options) {
    router.add("GET", "/api/v1/services", [&monitor, options](const ApiRequest&) {
        const auto rows = monitor.read_database().with([](db::Database& db) {
            return db.all(std::string(kSelect) + " WHERE s.is_active = 1 ORDER BY s.code ASC");
        });
        std::vector<std::string> codes;
        for (const auto& row : rows) codes.push_back(db::as_text(row[kCode]).value_or(""));
        const auto downtime = monitor.downtime().read(codes);
        const auto ports = monitor.ports().snapshot();
        Json services = Json::array();
        for (const auto& row : rows) services.push_back(row_view(row, {ports, downtime, options.hostname}));
        return json_response(Json{{"services", std::move(services)}});
    });
    router.add("GET", "/api/v1/services/:code", [&monitor, options](const ApiRequest& request) {
        const std::string code = request.param("code");
        const auto rows = monitor.read_database().with([&code](db::Database& db) {
            return db.all(std::string(kSelect) + " WHERE s.code = ?1 LIMIT 1", {code});
        });
        if (rows.empty()) return json_response(Json{{"error", "not_found"}}, 404);
        const auto downtime = monitor.downtime().read({code});
        const auto ports = monitor.ports().snapshot();
        Json view = row_view(rows[0], {ports, downtime, options.hostname});
        view["instance_id"] = json_value(rows[0][kInstanceId]);
        return json_response(view);
    });
    router.add("GET", "/api/v1/services/:code/liveness", [&monitor, options](const ApiRequest& request) {
        const std::string code = request.param("code");
        double window = 120;
        if (const auto given = request.query_value("window_min")) {
            const std::string text = lapilli::text::js_trim(*given);
            char* end = nullptr;
            const double value = std::strtod(text.c_str(), &end);
            // An unreadable number keeps the default (Node answers null and no rows).
            if (text.empty()) window = 0;
            else if (end == text.c_str() + text.size() && std::isfinite(value)) window = value;
        }
        window = std::clamp(window, 1.0, 1440.0);
        const auto since = static_cast<std::int64_t>(static_cast<double>(options.now_ms()) - window * 60000);
        const auto rows = monitor.read_database().with([&](db::Database& db) {
            return db.all(R"SQL(
                SELECT lh.probed_at, lh.ok FROM liveness_history lh
                JOIN service_instances si ON si.id = lh.service_instance_id
                JOIN services s ON s.id = si.service_id
                WHERE s.code = ?1 AND lh.probed_at >= ?2
                ORDER BY lh.probed_at ASC LIMIT 2000
            )SQL", {code, since});
        });
        Json series = Json::array();
        double sum = 0;
        for (const auto& row : rows) {
            const auto ok = db::as_integer(row[1]).value_or(0);
            sum += static_cast<double>(ok);
            series.push_back(Json{{"t", db::as_integer(row[0]).value_or(0)}, {"ok", ok}});
        }
        const Json ratio = rows.empty() ? Json(nullptr) : Json(sum / static_cast<double>(rows.size()));
        const auto summaries = monitor.downtime().read({code}, window);
        const auto downtime = summaries.find(lapilli::text::js_trim(code));
        Json body = Json::object();
        body["code"] = code;
        body["window_min"] = window;
        body["uptime_ratio"] = downtime != summaries.end() && downtime->second.uptime_ratio ? Json(*downtime->second.uptime_ratio) : ratio;
        body["sample_uptime_ratio"] = ratio;
        body["downtime"] = downtime != summaries.end() ? downtime->second.to_json() : Json(nullptr);
        body["series"] = std::move(series);
        return json_response(body);
    });
    router.add("GET", "/api/v1/services/:code/function-metrics", [&catalog, options](const ApiRequest& request) {
        return function_metrics(request, catalog, options.function_metrics_timeout_ms);
    });
    router.add("GET", "/api/v1/ports", [&monitor](const ApiRequest&) { return json_response(monitor.ports().snapshot().report->to_json()); });
    router.add("GET", "/api/v1/processes/snapshot", [&monitor](const ApiRequest&) {
        const auto snapshot = monitor.processes().fresh();
        if (!snapshot) return json_response(Json{{"error", "process_snapshot_unavailable"}}, 503);
        return json_response(monitor::process_snapshot_json(*snapshot));
    });
}

} // namespace excubitor::backend
