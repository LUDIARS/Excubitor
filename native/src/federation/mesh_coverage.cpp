// Domain: federation
#include "federation/mesh_coverage.hpp"
#include "common/js_object.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <string>

namespace excubitor::federation {
namespace {
using lapilli::Json;
bool is_stale(const CoveragePeer& peer, double now, double stale_after_ms) {
    return !peer.received_at || now - *peer.received_at > stale_after_ms;
}

bool sortable(const std::string& key) {
    return std::all_of(key.begin(), key.end(), [](unsigned char c){ return c >= 32 && c <= 126; });
}

struct Row {
    Json view;
    std::set<std::string> repositories;
    bool covered = false;
    bool up = false;
    bool down = false;
};
}

std::optional<Json> mesh_coverage(const Json& self, std::span<const CoveragePeer> peers,
                                  double now, double stale_after_ms) {
    std::map<std::string, Row> rows;
    Json result = Json::array();
    const auto append = [&](const Json& payload, bool local, bool stale) {
        for (const auto& svc : payload.at("services")) {
            const auto code = svc.at("code").get<std::string>();
            if (!sortable(code))
                return false;
            auto [it, fresh] = rows.try_emplace(code);
            auto& row = it->second;
            auto& view = row.view;
            if (fresh) {
                view = Json{{"code",code},{"name",svc.at("name")},{"project_code",svc.at("project_code")},
                            {"repository",nullptr},{"nodes",Json::array()},{"managed_by",Json::array()},
                            {"issues",Json::array()},{"server_install_candidate",nullptr}};
            }
            if (local) view["server_install_candidate"] = svc.value("server_install_candidate", Json(nullptr));
            const auto& health = svc.at("health");
            const auto& node = payload.at("node");
            view["nodes"].push_back(Json{{"node",node},{"kind",svc.at("kind")},{"covered",svc.at("covered")},
                {"source",svc.at("source")},{"health",health.at("state")},
                {"checked_at",health.at("checked_at")},{"stale",stale}});
            // Freshness affects repository consensus only, not coverage issues.
            if (!stale && svc.contains("repository") && !svc.at("repository").is_null()) {
                auto repo = svc.at("repository").get<std::string>();
                if (!repo.empty()) row.repositories.insert(std::move(repo));
            }
            if (!svc.at("covered").get<bool>()) continue;
            if (svc.at("kind") == "managed") view["managed_by"].push_back(node);
            row.covered = true;
            row.up |= health.at("state") == "up";
            row.down |= health.at("state") == "down";
        }
        return true;
    };
    if (!append(self, true, false)) return std::nullopt;
    for (const auto& peer : peers) {
        const bool stale = is_stale(peer, now, stale_after_ms);
        if (peer.payload && !append(*peer.payload, false, stale)) return std::nullopt;
    }
    for (auto& [code,row] : rows) {
        auto& view = row.view;
        if (row.repositories.size() == 1) view["repository"] = *row.repositories.begin();
        auto& issues = view["issues"];
        if (view.at("managed_by").size() >= 2) issues.push_back("duplicate_managed");
        if (!row.covered) issues.push_back("uncovered");
        else if (!row.up && row.down) issues.push_back("down");
        result.push_back(std::move(view));
    }
    std::stable_sort(result.begin(), result.end(), [](const Json& a, const Json& b) {
        return js::locale_compare(a.at("code").get_ref<const std::string&>(),
                                  b.at("code").get_ref<const std::string&>()) < 0;
    });
    return result;
}

Json mesh_node_counts(const Json& self, std::span<const CoveragePeer> peers,
                      double now, double stale_after_ms) {
    Json result = Json::array();
    const auto append = [&](const Json* payload, bool stale) {
        std::size_t total = 0, covered = 0, down = 0;
        if (payload) {
            const auto& services = payload->at("services").get_ref<const Json::array_t&>();
            total = services.size();
            for (const auto& service : services) {
                if (!service.at("covered").get<bool>()) continue;
                ++covered;
                if (service.at("health").at("state") == "down") ++down;
            }
        }
        result.push_back(Json{{"stale",stale},{"services_total",total},
                              {"covered_total",covered},{"covered_down",down}});
    };
    append(&self, false);
    for (const auto& peer : peers) append(peer.payload, is_stale(peer, now, stale_after_ms));
    return result;
}

std::optional<Json> mesh_links(const Json& self, std::span<const CoveragePeer> peers,
                               double now, double stale_after_ms) {
    Json links = Json::array();
    const auto append = [&](const Json& payload, bool stale) {
        const auto& rows = payload.at("links").get_ref<const Json::array_t&>();
        if (rows.empty()) return true;
        const auto& from = payload.at("node").get_ref<const std::string&>();
        if (!sortable(from)) return false;
        for (const auto& link : rows) {
            const auto& node = link.at("node").get_ref<const std::string&>();
            if (!sortable(node)) return false;
            // Only NodePeerLinkSchema fields, with provenance from the enclosing report.
            links.push_back(Json{{"node",node},{"status",link.at("status")},
                {"latency_ms",link.at("latency_ms")},{"checked_at",link.at("checked_at")},
                {"last_ok_at",link.at("last_ok_at")},{"error",link.at("error")},
                {"from",from},{"reported_by",from},{"stale",stale}});
        }
        return true;
    };
    if (!append(self, false)) return std::nullopt;
    for (const auto& peer : peers)
        if (peer.payload && !append(*peer.payload, is_stale(peer, now, stale_after_ms)))
            return std::nullopt;
    std::stable_sort(links.begin(), links.end(), [](const Json& a, const Json& b) {
        for (const auto key : {"from", "node"}) {
            const int order = js::locale_compare(a.at(key).get_ref<const std::string&>(),
                                                 b.at(key).get_ref<const std::string&>());
            if (order != 0) return order < 0;
        }
        return false;
    });
    return links;
}
}
