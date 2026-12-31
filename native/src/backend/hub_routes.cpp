// Domain: http-api
#include "backend/hub_routes.hpp"

#include "backend/service_routes.hpp"
#include "common/json_fields.hpp"

#include <utility>

namespace excubitor::backend {
namespace {

using lapilli::Json;

/** excubitorManifest without its version. */
constexpr const char* kManifest = R"json({
  "service": "excubitor",
  "displayName": "Excubitor (運用コア)",
  "version": null,
  "corpusApi": 1,
  "health": "/api/hub/health",
  "data": [
    {"id": "summary", "path": "/api/hub/summary", "scope": "multi", "title": "運用サマリ"},
    {"id": "services", "path": "/api/hub/services", "scope": "multi", "title": "サービス一覧"},
    {"id": "apps", "path": "/api/hub/apps", "scope": "multi", "title": "ローカルアプリ"},
    {"id": "errors", "path": "/api/hub/errors", "scope": "multi", "title": "エラータスク"},
    {"id": "app-control", "path": "/api/v1/services/:code/control", "scope": "multi", "title": "アプリ操作"}
  ],
  "actions": [
    {"id": "app-launch", "title": "起動", "method": "POST", "path": "/api/v1/services/:code/control", "body": {"action": "start"}, "appliesTo": "apps"},
    {"id": "app-stop", "title": "停止", "method": "POST", "path": "/api/v1/services/:code/control", "body": {"action": "stop"}, "appliesTo": "apps"}
  ],
  "panels": [{
    "id": "local-apps",
    "kind": "declarative",
    "title": "ローカルアプリ",
    "icon": "🖥",
    "ui": {
      "descriptorVersion": 1,
      "title": "ローカルアプリ",
      "sections": [{
        "components": [{
          "type": "list",
          "dataSource": "apps",
          "itemsPath": "apps",
          "itemKey": "code",
          "empty": "ローカルアプリが登録されていません",
          "item": {
            "title": "{name}",
            "subtitle": "{app_kind}",
            "meta": "状態: {state}",
            "actions": [
              {"label": "起動", "dataId": "app-control", "method": "POST", "params": {"code": "{code}"}, "body": {"action": "start"}, "success": "起動しました"},
              {"label": "停止", "dataId": "app-control", "method": "POST", "params": {"code": "{code}"}, "body": {"action": "stop"}, "success": "停止しました", "confirm": "停止しますか？"}
            ]
          }
        }]
      }]
    }
  }],
  "auth": "none"
})json";

Json rows(db::SharedDatabase& database, const char* sql) {
    return database.with([sql](db::Database& db) { return db.objects(sql); });
}

/** The field, or `otherwise` for null. */
Json field_or(const Json& row, const char* key, Json otherwise) {
    const Json* value = fields::member(row, key);
    return value == nullptr ? std::move(otherwise) : *value;
}

LocalResponse summary(db::SharedDatabase& database) {
    const Json services = rows(database, R"(
      SELECT si.state AS state
      FROM services s
      LEFT JOIN service_instances si ON si.service_id = s.id
      WHERE s.is_active = 1)");
    int up = 0;
    int down = 0;
    int unknown = 0;
    for (const Json& service : services) {
        const std::string state = fields::text(service, "state").value_or("unknown");
        ++(state == "running" ? up : state == "unknown" ? unknown : down);
    }
    const Json errors = rows(database, "SELECT COUNT(*) AS n FROM error_tasks WHERE state = 'open'");
    Json body = Json::object();
    body["service"] = "excubitor";
    body["services_total"] = services.size();
    body["up"] = up;
    body["down"] = down;
    body["unknown"] = unknown;
    body["open_errors"] = errors[0]["n"];
    return json_response(body);
}

LocalResponse services(db::SharedDatabase& database) {
    const Json found = rows(database, R"(
      SELECT s.code, s.name, s.catalog_snapshot, si.state, si.port
      FROM services s
      LEFT JOIN service_instances si ON si.service_id = s.id
      WHERE s.is_active = 1
      ORDER BY s.code ASC)");
    Json out = Json::array();
    for (const Json& row : found) {
        // The port of GET /api/v1/services: what the catalog says, not what was seen once.
        const auto snapshot = lapilli::json::try_parse(fields::text_or_empty(row, "catalog_snapshot"));
        const auto observed = fields::number(row, "port");
        const Json ports = service_port_view(snapshot.value_or(Json(nullptr)), snapshot.has_value(), observed ? std::optional<long long>(static_cast<long long>(*observed)) : std::nullopt);
        out.push_back(Json{{"code", row["code"]}, {"name", row["name"]}, {"state", field_or(row, "state", "unknown")}, {"port", ports["port"]}});
    }
    return json_response(Json{{"services", std::move(out)}});
}

LocalResponse apps(db::SharedDatabase& database) {
    const Json found = rows(database, R"(
      SELECT s.code AS code, s.name AS name, si.state AS state,
             json_extract(s.catalog_snapshot, '$.app_kind') AS app_kind
      FROM services s
      LEFT JOIN service_instances si ON si.service_id = s.id
      WHERE s.is_active = 1
        AND json_extract(s.catalog_snapshot, '$.runtime') = 'app'
      ORDER BY s.code ASC)");
    Json out = Json::array();
    for (const Json& row : found) {
        out.push_back(Json{{"code", row["code"]},
                           {"name", row["name"]},
                           {"app_kind", field_or(row, "app_kind", "native")},
                           {"state", field_or(row, "state", "unknown")},
                           {"launchable", true}});
    }
    return json_response(Json{{"apps", std::move(out)}});
}

LocalResponse errors(db::SharedDatabase& database) {
    return json_response(Json{{"errors", rows(database, R"(
      SELECT et.id, et.severity, et.summary, et.last_seen_at, s.code AS service_code
      FROM error_tasks et
      LEFT JOIN service_instances si ON si.id = et.service_instance_id
      LEFT JOIN services s ON s.id = si.service_id
      WHERE et.state = 'open'
      ORDER BY et.last_seen_at DESC
      LIMIT 100)")}});
}

} // namespace

void add_hub_routes(ApiRouter& router, db::SharedDatabase& database, std::function<std::string()> version) {
    router.add("GET", "/.well-known/corpus-service.json", [version = std::move(version)](const ApiRequest&) {
        static const Json kDocument = lapilli::json::parse(kManifest);
        Json manifest = kDocument;
        const std::string running = version();
        manifest["version"] = running.empty() ? "unknown" : running;
        return json_response(manifest);
    });
    router.add("GET", "/api/hub/health", [](const ApiRequest&) { return json_response(Json{{"status", "up"}, {"service", "excubitor"}}); });
    router.add("GET", "/api/hub/summary", [&database](const ApiRequest&) { return summary(database); });
    router.add("GET", "/api/hub/services", [&database](const ApiRequest&) { return services(database); });
    router.add("GET", "/api/hub/apps", [&database](const ApiRequest&) { return apps(database); });
    router.add("GET", "/api/hub/errors", [&database](const ApiRequest&) { return errors(database); });
}

} // namespace excubitor::backend
