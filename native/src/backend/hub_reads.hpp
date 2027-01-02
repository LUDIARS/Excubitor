// Domain: http-api
#pragma once
#include "backend/browser_guard.hpp"
#include "backend/health_cache.hpp"
#include "db/sqlite.hpp"
#include <lapilli/text.hpp>

namespace excubitor::backend {
// A trusted caller supplies a new immutable generation for the entire Hub DB.
// Withdraw it for partial access, revocation or a change of owner. Never read
// a path, grant or scope from an HTTP request.
struct HubInventory { std::string database; };
using CurrentHub = std::function<std::shared_ptr<const HubInventory>()>;

namespace hub_detail {
using lapilli::Json;
inline std::string text(const db::Value& value) {
    const auto& s=std::get<std::string>(value);
    if (lapilli::text::sanitize_utf8(s)!=s) throw db::SqliteError("invalid text");
    return s;
}
inline bool absent(const db::Value& value) { return std::holds_alternative<std::monostate>(value); }

// Keep the LEFT JOIN multiplicity and SQLite ordering of src/hub/router.ts.
// There is no LIMIT on these three views. Never return catalog_snapshot.
inline Json summary(db::Database& db) {
    const auto rows=db.all(
        "SELECT si.state AS state FROM services s LEFT JOIN service_instances si ON si.service_id=s.id "
        "WHERE s.is_active=1");
    std::size_t up=0,unknown=0;
    for (const auto& row:rows) {
        const auto state=absent(row.at(0)) ? "unknown" : text(row.at(0));
        if (state=="running") ++up;
        else if (state=="unknown") ++unknown;
    }
    const auto count=db.all("SELECT COUNT(*) FROM error_tasks WHERE state='open'");
    return Json{{"service","excubitor"},{"services_total",rows.size()},{"up",up},
        {"down",rows.size()-up-unknown},{"unknown",unknown},
        {"open_errors",std::get<std::int64_t>(count.at(0).at(0))}};
}
inline Json list(db::Database& db,bool apps) {
    const auto rows=db.all(apps ?
        "SELECT s.code,s.name,si.state,json_extract(s.catalog_snapshot,'$.app_kind') "
        "FROM services s LEFT JOIN service_instances si ON si.service_id=s.id "
        "WHERE s.is_active=1 AND json_extract(s.catalog_snapshot,'$.runtime')='app' ORDER BY s.code ASC" :
        "SELECT s.code,s.name,si.state,si.port FROM services s "
        "LEFT JOIN service_instances si ON si.service_id=s.id WHERE s.is_active=1 ORDER BY s.code ASC");
    auto result=Json::array();
    for (const auto& row:rows) {
        Json item{{"code",text(row.at(0))},{"name",text(row.at(1))}};
        if (apps) item["app_kind"]=absent(row.at(3)) ? "native" : text(row.at(3));
        item["state"]=absent(row.at(2)) ? "unknown" : text(row.at(2));
        if (apps) item["launchable"]=true;
        else item["port"]=absent(row.at(3)) ? Json(nullptr) : Json(std::get<std::int64_t>(row.at(3)));
        result.push_back(std::move(item));
    }
    return Json{{apps?"apps":"services",std::move(result)}};
}

inline std::optional<LocalResponse> read(const LocalRequest& r,const CurrentHub& current) {
    if (r.method!="GET" || (r.path!="/api/hub/summary" && r.path!="/api/hub/services" &&
                            r.path!="/api/hub/apps")) return {};
    const LocalResponse denied{403,"application/json; charset=utf-8",R"({"error":"forbidden"})"};
    if (r.has_body || r.proxied || browser_gate(r,false)!=BrowserGate::local || !current) return denied;
    try {
        const auto inventory=current();
        if (!inventory || inventory->database.empty()) return denied;
        db::Database database(inventory->database,db::Database::Mode::read_only);
        database.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
        const auto body=r.path=="/api/hub/summary" ? summary(database) : list(database,r.path=="/api/hub/apps");
        database.exec("COMMIT");
        LocalResponse response;
        response.body=lapilli::json::stringify(body);
        if (current()!=inventory) return denied;
        return response;
    } catch (...) {
        return LocalResponse{500,"application/json; charset=utf-8",R"({"error":"internal_server_error"})"};
    }
}
} // namespace hub_detail

// Dedicated read-only configuration only. Use the normal browser gate and
// post-Access hook. No upstream, public route, application control or CLI flag.
inline RelayOptions isolated_hub_routes(const HealthCache& health,CurrentHub current) {
    auto options=backend_routes(health,false,{},true);

    options.monitor_read=[current=std::move(current)](const LocalRequest& request) {
        return hub_detail::read(request,current);
    };
    return options;
}
} // namespace excubitor::backend
