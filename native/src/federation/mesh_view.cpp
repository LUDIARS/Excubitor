// Domain: federation
#include "federation/mesh_view.hpp"

#include "common/js_object.hpp"
#include "common/json_fields.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace excubitor::federation {
namespace {

struct Source {
    const Json* payload = nullptr;
    bool stale = false;
};

/** services_total, covered_total, covered_down */
void add_counts(Json& node, const Json* payload) {
    std::size_t total = 0;
    std::size_t covered = 0;
    std::size_t down = 0;
    if (payload != nullptr) {
        for (const Json& service : (*payload)["services"]) {
            ++total;
            if (!fields::is_true(service, "covered")) continue;
            ++covered;
            if (service["health"]["state"] == "down") ++down;
        }
    }
    node["services_total"] = total;
    node["covered_total"] = covered;
    node["covered_down"] = down;
}

Json self_node(const Json& self, const monitor::LocalObservationStatus& observation, long long now_ms) {
    const bool stale = observation.stale;
    Json out = Json::object();
    out["node"] = self["node"];
    out["peer_id"] = nullptr;
    out["is_self"] = true;
    out["status"] = stale ? "pending" : "up";
    out["stale"] = stale;
    out["checked_at"] = self["generated_at"];
    const auto last_ok_at = observation.last_ok_at;
    out["last_ok_at"] = last_ok_at && *last_ok_at <= now_ms ? Json(*last_ok_at) : Json(nullptr);
    out["latency_ms"] = nullptr;
    out["error"] = stale ? Json("local_observation_stale") : Json(nullptr);
    out["scan_completed_at"] = self["scan"]["completed_at"];
    add_counts(out, &self);
    if (stale) out["covered_down"] = 0;
    out["node_info"] = self["node_info"];
    out["host"] = self["host"];
    out["operations"] = self["operations"];
    return out;
}

Json peer_node(const PeerState& peer, bool stale) {
    const Json* payload = peer.payload.get();
    Json out = Json::object();
    out["node"] = peer.node();
    out["peer_id"] = peer.peer_id;
    out["is_self"] = false;
    out["status"] = peer.status;
    out["stale"] = stale;
    out["checked_at"] = fields::or_null(peer.checked_at);
    out["last_ok_at"] = fields::or_null(peer.last_ok_at);
    out["latency_ms"] = fields::or_null(peer.latency_ms);
    out["error"] = fields::or_null(peer.error);
    out["scan_completed_at"] = payload == nullptr ? Json(nullptr) : (*payload)["scan"]["completed_at"];
    add_counts(out, payload);
    out["node_info"] = payload == nullptr ? Json(nullptr) : (*payload)["node_info"];
    out["host"] = payload == nullptr ? Json(nullptr) : (*payload)["host"];
    out["operations"] = payload == nullptr ? Json::array() : (*payload)["operations"];
    return out;
}

Json links_of(const std::vector<Source>& sources) {
    std::vector<Json> out;
    const auto& self = sources.front();
    for (const Json& link : (*self.payload)["links"]) {
        Json entry = link;
        entry["from"] = (*self.payload)["node"];
        entry["reported_by"] = (*self.payload)["node"];
        entry["stale"] = false;
        out.push_back(std::move(entry));
    }
    const auto order = [](const Json& a, const Json& b, const char* key) { return js::locale_compare(a[key].get<std::string>(), b[key].get<std::string>()); };
    std::stable_sort(out.begin(), out.end(), [&order](const Json& a, const Json& b) {
        const int from = order(a, b, "from");
        return from != 0 ? from < 0 : order(a, b, "node") < 0;
    });
    return Json(std::move(out));
}

/** coverageIssues */
Json issues_of(const Json& row) {
    Json issues = Json::array();
    if (row["managed_by"].size() >= 2) issues.push_back("duplicate_managed");
    bool covered = false;
    bool up = false;
    bool down = false;
    for (const Json& node : row["nodes"]) {
        if (!fields::is_true(node, "covered")) continue;
        covered = true;
        up = up || node["health"] == "up";
        down = down || node["health"] == "down";
    }
    if (!covered) issues.push_back("uncovered");
    else if (!up && down) issues.push_back("down");
    return issues;
}

Json coverage_of(const std::vector<Source>& sources) {
    std::vector<Json> rows;
    std::map<std::string, std::size_t> index;
    std::map<std::string, std::set<std::string>> repositories;
    // This node's catalog says what may be installed; a peer adds nothing to that.
    std::map<std::string, Json> candidates;
    for (const Json& service : (*sources.front().payload)["services"]) {
        if (const Json* value = fields::member(service, "server_install_candidate")) candidates[service["code"].get<std::string>()] = *value;
    }
    for (const auto& source : sources) {
        if (source.payload == nullptr) continue;
        const bool local = &source == &sources.front();
        const bool stale_local = local && source.stale;
        for (const Json& service : (*source.payload)["services"]) {
            const std::string code = service["code"].get<std::string>();
            const auto [at, added] = index.emplace(code, rows.size());
            if (added) {
                Json row = Json::object();
                row["code"] = code;
                row["name"] = service["name"];
                row["project_code"] = service["project_code"];
                row["repository"] = nullptr;
                row["nodes"] = Json::array();
                row["managed_by"] = Json::array();
                row["issues"] = Json::array();
                rows.push_back(std::move(row));
            }
            Json entry = Json::object();
            entry["node"] = (*source.payload)["node"];
            entry["kind"] = service["kind"];
            entry["covered"] = service["covered"];
            entry["source"] = service["source"];
            entry["health"] = stale_local ? Json("unknown") : service["health"]["state"];
            entry["checked_at"] = service["health"]["checked_at"];
            entry["stale"] = source.stale;
            rows[at->second]["nodes"].push_back(std::move(entry));
            const std::string repository = fields::text_or_empty(service, "repository");
            if ((local || !source.stale) && !repository.empty()) repositories[code].insert(repository);
        }
    }
    for (Json& row : rows) {
        const std::string code = row["code"].get<std::string>();
        const auto known = repositories.find(code);
        if (known != repositories.end() && known->second.size() == 1) row["repository"] = *known->second.begin();
        const auto candidate = candidates.find(code);
        row["server_install_candidate"] = candidate == candidates.end() ? Json(nullptr) : candidate->second;
        for (const Json& node : row["nodes"]) {
            if (fields::is_true(node, "covered") && node["kind"] == "managed") row["managed_by"].push_back(node["node"]);
        }
        row["issues"] = issues_of(row);
    }
    std::stable_sort(rows.begin(), rows.end(), [](const Json& a, const Json& b) {
        return js::locale_compare(a["code"].get<std::string>(), b["code"].get<std::string>()) < 0;
    });
    return Json(std::move(rows));
}

} // namespace

Json mesh_view(const Json& self, const std::vector<PeerState>& peers, long long now_ms, long long stale_after_ms,
               const monitor::LocalObservationStatus& observation) {
    const bool self_stale = observation.stale;
    std::vector<Source> sources{{&self, self_stale}};
    Json nodes = Json::array();
    nodes.push_back(self_node(self, observation, now_ms));
    for (const auto& peer : peers) {
        const bool stale = peer.stale(now_ms, stale_after_ms);
        sources.push_back({peer.payload.get(), stale});
        nodes.push_back(peer_node(peer, stale));
    }
    Json out = Json::object();
    out["generated_at"] = now_ms;
    out["self"] = self["node"];
    out["stale_after_ms"] = stale_after_ms;
    out["nodes"] = std::move(nodes);
    out["links"] = links_of(sources);
    out["coverage"] = coverage_of(sources);
    return out;
}

Json local_coverage_view(const Json& self, bool stale) {
    Json services = self["services"];
    if (stale) {
        for (Json& service : services) {
            auto& health = service["health"];
            health["state"] = "unknown";
            health["reason"] = nullptr;
            health["detail"] = nullptr;
        }
    }
    return Json{{"node", self["node"]}, {"scan", self["scan"]}, {"services", std::move(services)}, {"stale", stale}};
}

Json legacy_node_view(const PeerState& peer, const std::string& base_url, long long now_ms, long long stale_after_ms) {
    Json services = Json::array();
    if (peer.payload) {
        for (const Json& service : (*peer.payload)["services"]) {
            Json entry = Json::object();
            for (const char* key : {"code", "name", "state", "port", "git_branch", "covered", "kind"}) entry[key] = service[key];
            services.push_back(std::move(entry));
        }
    }
    Json out = Json::object();
    out["peer_id"] = peer.peer_id;
    out["name"] = peer.name;
    out["base_url"] = base_url.empty() ? Json(nullptr) : Json(base_url);
    out["ok"] = peer.status == "up";
    out["error"] = fields::or_null(peer.error);
    out["status"] = peer.status;
    out["checked_at"] = fields::or_null(peer.checked_at);
    out["stale"] = peer.stale(now_ms, stale_after_ms);
    out["node"] = peer.node();
    out["summary"] = peer.payload ? (*peer.payload)["summary"] : Json(nullptr);
    out["services"] = std::move(services);
    out["host"] = peer.payload ? (*peer.payload)["host"] : Json(nullptr);
    return out;
}

} // namespace excubitor::federation
