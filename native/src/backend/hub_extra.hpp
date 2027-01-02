// Domain: http-api
#pragma once
#include "backend/hub_reads.hpp"
#include "catalog/loader.hpp"
#include "process/topology.hpp"
#include <set>
#include <cmath>

namespace excubitor::backend {
// Independent whole-view grants for the isolated reader only. No grant is
// inherited from the three Hub listings. Replace the object on scope changes.
struct ErrorInventory {
    std::string database;
    std::set<std::string> approved_summaries;
};
struct TopologyInventory {
    // Only publish a complete, validated catalog with no host overrides.
    std::optional<catalog::LoadedCatalog> loaded;
};
using CurrentErrors = std::function<std::shared_ptr<const ErrorInventory>()>;
using CurrentTopology = std::function<std::shared_ptr<const TopologyInventory>()>;

namespace hub_detail {
inline std::optional<Json> errors(const ErrorInventory& inventory) {
    db::Database database(inventory.database,db::Database::Mode::read_only);
    database.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF");
    auto entries=Json::array();
    for (const auto& row:database.all(
        "SELECT et.id,et.severity,et.summary,et.last_seen_at,s.code AS service_code "
        "FROM error_tasks et LEFT JOIN service_instances si ON si.id=et.service_instance_id "
        "LEFT JOIN services s ON s.id=si.service_id "
        "WHERE et.state='open' ORDER BY et.last_seen_at DESC LIMIT 100")) {
        const auto summary=text(row.at(2));
        if (!inventory.approved_summaries.contains(summary)) return {};
        entries.push_back(Json{{"id",text(row.at(0))},{"severity",text(row.at(1))},{"summary",summary},
            {"last_seen_at",std::get<std::int64_t>(row.at(3))},
            {"service_code",absent(row.at(4)) ? Json(nullptr) : Json(text(row.at(4)))}});
    }
    return Json{{"errors",std::move(entries)}};
}

inline std::optional<Json> topology(const TopologyInventory& inventory) {
    if (!inventory.loaded || !inventory.loaded->warnings.empty()) return {};
    const auto& catalog=inventory.loaded->catalog;
    // Only localhost-derived PORT/URL. Never pass through arbitrary templates,
    // process environment values, or a partially resolved inventory.
    for (const auto& service:catalog.at("services").get_ref<const Json::array_t&>()) {
        const auto& code=service.at("code").get_ref<const std::string&>();
        if (code.empty() || code.find_first_not_of(
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")!=std::string::npos ||
            service.contains("provides")) return {};
        // The JS-compatible YAML loader may represent an integral port as a double.
        if (service.contains("port")) {
            const auto port=service.at("port").get<double>();
            if (!std::isfinite(port) || port<1 || port>65535 || std::trunc(port)!=port) return {};
        }
    }
    return Json{{"env",process::build_topology_env(catalog,{})}};
}

template<class Current,class Project>
inline LocalResponse scoped(const Current& current,Project project) {
    const LocalResponse denied{403,"application/json; charset=utf-8",R"({"error":"forbidden"})"};
    const LocalResponse failed{500,"application/json; charset=utf-8",R"({"error":"internal_server_error"})"};
    try {
        if (!current) return denied;
        const auto grant=current();
        if (!grant) return denied;
        const auto body=project(*grant);
        LocalResponse response=failed;
        if (body) response=LocalResponse{200,"application/json; charset=utf-8",lapilli::json::stringify(*body)};
        if (grant!=current()) return denied;
        return response;
    } catch (...) { return failed; }
}
} // namespace hub_detail

inline RelayOptions isolated_inventory_routes(const HealthCache& health,CurrentErrors errors,
                                               CurrentTopology topology) {
    auto options=isolated_hub_routes(health,{});
    options.monitor_read=[errors=std::move(errors),topology=std::move(topology)]
        (const LocalRequest& r)->std::optional<LocalResponse>{
        if (r.method!="GET" || (r.path!="/api/hub/errors" && r.path!="/api/v1/topology")) return {};
        if (r.has_body || r.proxied || browser_gate(r,false)!=BrowserGate::local)
            return LocalResponse{403,"application/json; charset=utf-8",R"({"error":"forbidden"})"};
        if (r.path=="/api/hub/errors") return hub_detail::scoped(errors,hub_detail::errors);
        return hub_detail::scoped(topology,hub_detail::topology);
    };
    return options;
}
} // namespace excubitor::backend
