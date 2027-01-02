// Domain: http-api
#pragma once
#include "backend/hub_extra.hpp"
#include "vault/vault.hpp"
#include <lapilli/crypto.hpp>

namespace excubitor::backend {
// One immutable authorized generation for this endpoint only. Never infer a
// grant from topology, a service binding or the existence of a shared vault.
struct ClusterInventory {
    std::optional<catalog::LoadedCatalog> loaded;
    std::optional<vault::VaultDoc> shared;
    std::shared_ptr<vault::DataKey> fixture_key; // DataKey::with_key only
};
using CurrentClusters=std::function<std::shared_ptr<const ClusterInventory>()>;

inline std::optional<Json> inventory_ports(const ClusterInventory& view,Json ports) {
    if (!view.loaded || !view.loaded->warnings.empty() || !view.shared) return {};
    std::set<std::string> seen;
    for (const auto& service:view.loaded->catalog.at("services").get_ref<const Json::array_t&>()) {
        const auto& code=service.at("code").get_ref<const std::string&>();
        if (!ports.contains(code)) continue;
        if (!seen.insert(code).second) return {};
        if (!service.contains("port")) continue;
        const auto& value=service.at("port");
        if (!value.is_number()) return {};
        const double port=value.get<double>();
        if (!std::isfinite(port) || port<1 || port>65535 || std::trunc(port)!=port) return {};
        ports[code]=static_cast<int>(port);
    }
    return ports;
}

inline std::optional<Json> inventory_flags(const ClusterInventory& view,
                                           std::initializer_list<const char*> names) {
    if (!view.shared) return {};
    // TestClustersSetup.status uses Object.keys(valuesOf(...)). Presence
    // includes an authenticated empty string. A failed open aborts the list.
    auto entries=Json::array();
    const auto& stored=view.shared->entries;
    if (!stored.is_object()) return {};
    for (const auto* name:names) {
        const bool present=stored.contains(name);
        if (present) {
            if (!view.fixture_key) return {};
            auto value=vault::open_value(view.fixture_key->get(),name,stored.at(name).at("sealed"));
            lapilli::crypto::cleanse(value);
        }
        entries.push_back(Json{{"name",name},{"set",present}});
    }
    return entries;
}

inline std::optional<Json> cluster_status(const ClusterInventory& view) {
    auto ports=inventory_ports(view,{{"pg-test",nullptr},{"garnet-test",nullptr}});
    if (!ports) return {};
    auto entries=inventory_flags(view,{"PG_TEST_PASSWORD","PG_TEST_ROLE_VERIFIER","TEST_DATABASE_URL",
                           "GARNET_TEST_PASSWORD","GARNET_TEST_ACL_HASHES","TEST_KVS_URL"});
    if (!entries) return {};
    return Json{{"ports",std::move(*ports)},{"entries",std::move(*entries)}};
}

template<class Current,class Project>
inline RelayOptions isolated_inventory(std::string path,Current current,Project project) {
    RelayOptions options;
    options.local=[path=std::move(path),current=std::move(current),project](const LocalRequest& r)->std::optional<LocalResponse>{
        if (r.path!=path || r.target!=r.path)
            return LocalResponse{404,"application/json",R"({"error":"not_found"})"};
        const LocalResponse deny{403,"application/json",R"({"error":"forbidden"})"};
        if (r.proxied || r.ambiguous || r.has_body) return deny;
        const auto gate=browser_gate(r,false);
        if (gate!=BrowserGate::local) {
            if (auto blocked=browser_rejection(gate)) return blocked;
            return deny;
        }
        if (r.method!="GET") return LocalResponse{405,"application/json",R"({"error":"read_only"})"};
        return hub_detail::scoped(current,project);
    };
    return options;
}
inline RelayOptions isolated_clusters(CurrentClusters current) {
    return isolated_inventory("/api/v1/test-clusters",std::move(current),cluster_status);
}
} // namespace excubitor::backend
