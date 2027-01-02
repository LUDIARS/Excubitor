// Domain: scanner
#include "overview/overview.hpp"

#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "monitor/local_observation.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace excubitor::overview {
namespace {

Json text_or_null(const Json& object, const char* key) { return fields::or_null(fields::text(object, key)); }

/** The state, name and versions of a project from its components. */
void finish(Json& group) {
    std::size_t active = 0;
    std::size_t up = 0;
    bool all_observed = true;
    bool startup = false;
    std::vector<std::string> versions;
    const std::string code = group["code"].get<std::string>();
    std::string name = code;
    bool named = false;
    for (const Json& component : group["components"]) {
        if (const auto version = fields::text(component, "version"); version && !version->empty() &&
                                                                     std::find(versions.begin(), versions.end(), *version) == versions.end()) {
            versions.push_back(*version);
        }
        if (!named && component["code"] == code) {
            name = component["name"].get<std::string>();
            named = true;
        }
        if (fields::is_true(component, "disabled")) continue;
        ++active;
        const bool observed = fields::is_true(component, "observed");
        all_observed = all_observed && observed;
        if (observed && component["state"] == "up") ++up;
        startup = startup || fields::is_true(component, "startup");
    }
    const bool observed = active > 0 && all_observed;
    group["observed"] = observed;
    group["state"] = up == active && observed ? "up" : up > 0 ? "partial" : "down";
    group["startup"] = startup;
    group["versions"] = versions;
    group["name"] = group["components"].size() == 1 ? group["components"][0]["name"].get<std::string>() : name;
}

Json local_rows(const OverviewInput& input) {
    Json rows = Json::array();
    for (const Json& project : input.projects) {
        for (const Json& component : project["components"]) {
            const std::string code = component["code"].get<std::string>();
            const monitor::ServiceHealth* health = nullptr;
            if (input.health) {
                const auto found = input.health->results.find(code);
                if (found != input.health->results.end()) health = &found->second;
            }
            Json row = Json::object();
            row["project"] = project["project_code"];
            row["code"] = code;
            row["name"] = component["name"];
            row["state"] = health != nullptr && health->ok ? "up" : "down";
            row["observed"] = health != nullptr && health->reason != "not_configured";
            row["checked_at"] = health == nullptr ? Json(nullptr) : Json(input.health->completed_at);
            row["version"] = health != nullptr && health->reported_version ? Json(*health->reported_version) : text_or_null(component, "package_version");
            row["startup"] = input.profile_configured ? input.startup.contains(code) : fields::is_true(component, "autostart");
            row["subdomain"] = text_or_null(component, "subdomain");
            row["frontend_url"] = text_or_null(component, "frontend_url");
            row["disabled"] = fields::is_true(component, "disabled");
            rows.push_back(std::move(row));
        }
    }
    return rows;
}

Json peer_rows(const federation::PeerState& peer) {
    Json rows = Json::array();
    if (!peer.payload) return rows;
    for (const Json& service : (*peer.payload)["services"]) {
        const std::string state = service["health"]["state"].get<std::string>();
        const Json* startup = fields::member(service, "startup");
        Json row = Json::object();
        row["project"] = service["project_code"].is_null() ? service["code"] : service["project_code"];
        row["code"] = service["code"];
        row["name"] = service["name"];
        row["state"] = state == "up" ? "up" : "down";
        row["observed"] = state == "up" || state == "down";
        row["checked_at"] = service["health"]["checked_at"];
        row["version"] = service["health"]["reported_version"];
        row["startup"] = startup == nullptr ? Json(nullptr) : *startup;
        row["subdomain"] = nullptr;
        row["frontend_url"] = nullptr;
        row["disabled"] = false;
        rows.push_back(std::move(row));
    }
    return rows;
}

Json site(const std::string& id, const std::string& name, bool local, bool connected, bool stale, Json checked_at, const Json& rows) {
    Json out = Json::object();
    out["id"] = id;
    out["name"] = name;
    out["local"] = local;
    out["connected"] = connected;
    out["stale"] = stale;
    out["checked_at"] = std::move(checked_at);
    out["services"] = group_services(rows);
    return out;
}

} // namespace

Json group_services(const Json& rows) {
    std::vector<Json> groups;
    std::map<std::string, std::size_t> index;
    for (const Json& row : rows) {
        const std::string project = row["project"].get<std::string>();
        const auto [at, added] = index.emplace(project, groups.size());
        if (added) {
            Json group = Json::object();
            group["code"] = project;
            for (const char* key : {"name", "state", "observed", "startup", "versions"}) group[key] = nullptr;
            group["components"] = Json::array();
            groups.push_back(std::move(group));
        }
        groups[at->second]["components"].push_back(row);
    }
    for (Json& group : groups) finish(group);
    std::stable_sort(groups.begin(), groups.end(), [](const Json& a, const Json& b) {
        return js::locale_compare(a["name"].get<std::string>(), b["name"].get<std::string>()) < 0;
    });
    return Json(std::move(groups));
}

void append_peer_sites(Json& sites, const std::vector<federation::PeerState>& peers, long long now_ms, long long stale_after_ms) {
    for (const auto& peer : peers) {
        const Json checked = peer.payload ? (*peer.payload)["scan"]["completed_at"] : Json(nullptr);
        const bool stale = !checked.is_number() || checked.get<double>() == 0 ||
            static_cast<double>(now_ms) - checked.get<double>() > static_cast<double>(stale_after_ms);
        sites.push_back(site(peer.peer_id, peer.node(), false, peer.status == "up", stale, checked, peer_rows(peer)));
    }
}

Json collect_overview(const OverviewInput& input) {
    const long long interval = input.health ? input.health->interval_ms : 60'000;
    const long long stale_after = monitor::local_observation_max_age(interval);
    Json sites = Json::array();
    sites.push_back(site("local", input.node, true, true, false, input.health ? Json(input.health->completed_at) : Json(nullptr), local_rows(input)));
    append_peer_sites(sites, input.peers, input.now_ms, input.peer_stale_after_ms);
    Json out = Json::object();
    out["generated_at"] = input.now_ms;
    out["stale_after_ms"] = stale_after;
    out["sites"] = std::move(sites);
    const auto age = input.health ? monitor::local_observation_age(*input.health, input.now_ms) : std::nullopt;
    if (!age || *age > stale_after) mark_local_unobserved(out);
    return out;
}

void mark_local_unobserved(Json& overview) {
    for (Json& site : overview["sites"]) {
        if (!fields::is_true(site, "local")) continue;
        site["stale"] = true;
        for (Json& project : site["services"]) {
            project["observed"] = false;
            project["state"] = "down";
            for (Json& component : project["components"]) {
                component["observed"] = false;
                component["state"] = "down";
            }
        }
    }
}

} // namespace excubitor::overview
