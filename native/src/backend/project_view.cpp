// Domain: launch
#include "backend/project_view.hpp"

#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "supervisor/launch.hpp"

#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::backend {
namespace {

using lapilli::Json;
using fields::or_null;

/** service[key] ?? null */
Json field_or_null(const Json& service, const char* key) {
    const Json* value = fields::member(service, key);
    return value == nullptr ? Json(nullptr) : *value;
}

Json text_column(const db::Value& value) { return or_null(db::as_text(value)); }
Json integer_column(const db::Value& value) { return or_null(db::as_integer(value)); }
Json flag_column(const db::Value& value) {
    const auto number = db::as_integer(value);
    return number ? Json(*number != 0) : Json(nullptr);
}

/** parseHealthDetail */
std::pair<Json, Json> health_detail(const db::Value& raw) {
    const auto text = db::as_text(raw);
    if (!text) return {nullptr, nullptr};
    const auto value = lapilli::json::try_parse(*text);
    if (value && value->is_array()) return {nullptr, nullptr};
    if (value && value->is_object()) return {or_null(fields::text(*value, "reason")), or_null(fields::text(*value, "detail"))};
    return {nullptr, *text};
}

bool catalog_info_complete(const Json& project) {
    for (const Json& component : project["components"]) {
        const bool frontend = !fields::text_or_empty(component, "frontend_url").empty() || !fields::text_or_empty(component, "domain").empty() ||
                              !fields::text_or_empty(component, "subdomain").empty();
        if (!frontend) continue;
        return !fields::text_or_empty(component, "project_code").empty() && !fields::text_or_empty(component, "subdomain").empty() &&
               !fields::text_or_empty(component, "domain").empty();
    }
    return false;
}

double last_seen(const Json& project) {
    double latest = 0;
    for (const Json& component : project["components"]) latest = std::max(latest, fields::number(component, "last_seen_at").value_or(0));
    return latest;
}

std::string display_name(const Json& project) {
    for (const Json& component : project["components"]) {
        const std::string name = fields::text_or_empty(component, "name");
        if (!name.empty() && lapilli::text::ascii_lower(name) != lapilli::text::ascii_lower(fields::text_or_empty(component, "code"))) return name;
    }
    return fields::text_or_empty(project, "project_name");
}

/** Complete catalog info first, then the one seen last, then the name. */
bool project_before(const Json& a, const Json& b) {
    const bool complete_a = catalog_info_complete(a);
    if (complete_a != catalog_info_complete(b)) return complete_a;
    const double seen_a = last_seen(a);
    const double seen_b = last_seen(b);
    if (seen_a != seen_b) return seen_a > seen_b;
    return js::locale_compare(display_name(a), display_name(b)) < 0;
}

constexpr const char* kDetail = R"SQL(
    SELECT s.code, si.git_branch, si.git_hash, si.git_dirty, si.package_version, si.last_seen_at, si.docker_id, lh.ok, lh.probed_at, lh.detail
    FROM services s
    LEFT JOIN service_instances si ON si.service_id = s.id
    LEFT JOIN liveness_history lh ON lh.id = (
        SELECT lh2.id FROM liveness_history lh2 WHERE lh2.service_instance_id = si.id ORDER BY lh2.probed_at DESC, lh2.id DESC LIMIT 1
    )
    WHERE s.is_active = 1
)SQL";

} // namespace

const std::vector<std::string>& tier_order() {
    static const std::vector<std::string> order{"saas", "infra", "personal", "local-app"};
    return order;
}

std::string service_tier(const Json& service) {
    const std::string tier = fields::text_or_empty(service, "tier");
    if (!tier.empty()) return tier;
    return fields::text(service, "runtime") == "app" ? "local-app" : "saas";
}

std::optional<std::set<std::string>> parse_tier_filter(const std::string& raw) {
    std::set<std::string> tiers;
    for (const auto& part : lapilli::text::js_split(raw, ",")) {
        const std::string name = lapilli::text::js_trim(part);
        if (std::find(tier_order().begin(), tier_order().end(), name) != tier_order().end()) tiers.insert(name);
    }
    return tiers.empty() ? std::nullopt : std::optional(std::move(tiers));
}

std::map<std::string, std::string> read_states(db::Database& database) {
    std::map<std::string, std::string> states;
    for (const auto& row : database.all(R"SQL(
        SELECT s.code, CASE WHEN lh.ok = 1 THEN 'running' WHEN lh.ok = 0 THEN 'stopped' ELSE si.state END
        FROM services s
        LEFT JOIN service_instances si ON si.service_id = s.id
        LEFT JOIN liveness_history lh ON lh.id = (
            SELECT lh2.id FROM liveness_history lh2 WHERE lh2.service_instance_id = si.id ORDER BY lh2.probed_at DESC, lh2.id DESC LIMIT 1
        )
        WHERE s.is_active = 1
    )SQL")) {
        states[db::as_text(row[0]).value_or("")] = db::as_text(row[1]).value_or("unknown");
    }
    return states;
}

Json plan_projects(const Json& services, const PlanInput& input) {
    Json projects = Json::array();
    std::map<std::string, std::size_t> index;
    for (const Json& service : services) {
        const std::string tier = service_tier(service);
        if (input.tiers && input.tiers->count(tier) == 0) continue;
        const std::string code = fields::text_or_empty(service, "code");
        const std::string project = fields::text(service, "project_code").value_or(code);
        const std::string runtime = fields::text_or_empty(service, "runtime");
        const bool disabled = fields::is_true(service, "disabled");
        const auto state = input.states.find(code);
        const auto corpus = input.corpus_prefs.find(code);
        Json entry = Json::object();
        entry["code"] = code;
        entry["name"] = field_or_null(service, "name");
        entry["disabled"] = disabled;
        entry["description"] = field_or_null(service, "description");
        entry["project_code"] = project;
        entry["component"] = field_or_null(service, "component");
        entry["runtime"] = runtime;
        entry["tier"] = tier;
        entry["port"] = field_or_null(service, "port");
        entry["frontend_port"] = field_or_null(service, "frontend_port");
        entry["backend_port"] = field_or_null(service, "backend_port");
        entry["ports"] = fields::list(service, "ports");
        entry["frontend_url"] = field_or_null(service, "frontend_url");
        entry["subdomain"] = field_or_null(service, "subdomain");
        entry["domain"] = field_or_null(service, "domain");
        entry["monitor_only"] = fields::is_true(service, "monitor_only");
        entry["startable"] = !disabled && (runtime == "docker-compose" || runtime == "node" || runtime == "dev-process-md");
        entry["start_tier"] = supervisor::start_tier(service);
        entry["state"] = state == input.states.end() ? "unknown" : state->second;
        entry["selected"] = input.selection.count(code) > 0;
        entry["has_vestigium"] = !fields::text_or_empty(service, "log_path").empty();
        entry["log_path"] = field_or_null(service, "log_path");
        const auto autostart = input.autostart_prefs.find(code);
        entry["autostart"] = supervisor::effective_autostart(service, input.autostart_prefs);
        entry["autostart_pref"] = autostart != input.autostart_prefs.end() ? Json(autostart->second) : Json(nullptr);
        entry["allow_hot_reload"] = fields::is_true(service, "allow_hot_reload");
        entry["start_script"] = field_or_null(service, "start_script");
        entry["depends_on"] = fields::list(service, "depends_on");
        entry["uses_corpus"] = corpus != input.corpus_prefs.end() ? corpus->second : fields::is_true(service, "uses_corpus");
        const auto [slot, added] = index.emplace(project, projects.size());
        if (added) projects.push_back(Json{{"project_code", project}, {"services", Json::array()}});
        projects[slot->second]["services"].push_back(std::move(entry));
    }
    return projects;
}

Json project_view(const Json& plan, db::Database& database, const std::map<std::string, monitor::DowntimeSummary>& downtime) {
    std::map<std::string, db::Row> details;
    for (auto& row : database.all(kDetail)) details[db::as_text(row[0]).value_or("")] = row;
    std::vector<Json> projects;
    for (const Json& project : plan) {
        Json components = Json::array();
        for (const Json& service : project["services"]) {
            const std::string code = fields::text_or_empty(service, "code");
            const auto found = details.find(code);
            const db::Row row = found == details.end() ? db::Row(10) : found->second;
            const auto [reason, detail] = health_detail(row[9]);
            const auto down = downtime.find(code);
            Json view = Json::object();
            for (const char* key : {"code", "name", "project_code", "disabled", "description", "component", "runtime", "tier", "state", "port",
                                    "frontend_port", "backend_port", "ports", "frontend_url", "subdomain", "domain"}) {
                view[key] = service[key];
            }
            view["git"] = Json{{"branch", text_column(row[1])}, {"hash", text_column(row[2])}, {"dirty", flag_column(row[3])}};
            view["package_version"] = text_column(row[4]);
            for (const char* key : {"monitor_only", "has_vestigium", "log_path", "autostart", "autostart_pref", "allow_hot_reload", "start_script", "uses_corpus"}) {
                view[key] = service[key];
            }
            view["host"] = nullptr;
            view["last_seen_at"] = integer_column(row[5]);
            view["docker_id"] = text_column(row[6]);
            view["health_ok"] = flag_column(row[7]);
            view["health_reason"] = reason;
            view["health_detail"] = detail;
            view["health_checked_at"] = integer_column(row[8]);
            view["downtime_24h"] = down == downtime.end() ? Json(nullptr) : down->second.to_json();
            components.push_back(std::move(view));
        }
        projects.push_back(Json{{"project_code", project["project_code"]}, {"project_name", project["project_code"]}, {"components", std::move(components)}});
    }
    std::stable_sort(projects.begin(), projects.end(), project_before);
    return Json(projects);
}

} // namespace excubitor::backend
