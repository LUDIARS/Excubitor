// Domain: http-api
#pragma once
#include "backend/hub_extra.hpp"
#include "vault/vault.hpp"
#include <lapilli/crypto.hpp>
#include <map>
#include <filesystem>
#include <algorithm>

namespace excubitor::backend {
// Independent whole-registry grant. The fixture owner pins exact schema-checked
// configurations outside SQLite. A jobs grant cannot authorize this response.
struct TargetInventory {
    std::string database,owner;
    std::map<std::string,std::string> approved_sha256;
    std::optional<vault::VaultDoc> shared;
};
using CurrentTargets=std::function<std::shared_ptr<const TargetInventory>()>;

// Caller owns a transaction and verifies the empty shared Vault precondition.
inline std::optional<Json> project_registry(db::Database& db,const TargetInventory& view) {
    const auto owners=db.all("SELECT owner FROM aws_compute_identity WHERE id=1");
    if (owners.size()!=1 || std::get<std::string>(owners.front().at(0))!=view.owner) return {};
    const auto rows=db.all("SELECT id,CASE WHEN length(CAST(config AS BLOB))<=65536 THEN config END "
                           "FROM aws_compute_targets ORDER BY id LIMIT 25");
    if (rows.size()!=view.approved_sha256.size()) return {};
    Json targets=Json::array();
    for (const auto& row:rows) {
        const auto& id=std::get<std::string>(row.at(0));
        const auto& raw=std::get<std::string>(row.at(1));
        if (view.approved_sha256.at(id)!=lapilli::crypto::sha256_hex(raw)) return {};
        const auto t=lapilli::json::parse(raw,{65536,4096,12});
        // Narrow subset of target-schema.ts. No command, profile or launch data.
        if (t.at("id")!=id || t.at("kind")!="fargate" || t.at("assignPublicIp")!=false ||
            t.value("orphanPolicy","report")!="report" || t.size()!=(t.contains("orphanPolicy")?12u:11u))
            return {};
        const auto seconds=t.at("maxRuntimeSeconds").get<int>();
        if (seconds<60 || seconds>604800 || t.at("maxRuntimeSeconds")!=seconds) return {};
        auto name=t.at("name").get<std::string>();
        const auto first=name.find_first_not_of(" ");
        if (first==name.npos || !std::all_of(name.begin(),name.end(),[](unsigned char c){return c>=32 && c<=126;}))
            return {};
        name=name.substr(first,name.find_last_not_of(" ")-first+1);
        if (name.size()>100) return {};
        Json runners=Json::array();
        for (const auto& r:t.at("runners").get_ref<const Json::array_t&>()) {
            if (r.size()!=3 || r.at("inputKeys")!=Json::array()) return {};
            runners.push_back(Json{{"id",r.at("id")},{"inputKeys",Json::array()},{"container",r.at("container")}});
        }
        if (runners.empty() || runners.size()>12) return {};
        targets.push_back(Json{{"id",id},{"name",name},{"region",t.at("region")},
            {"maxRuntimeSeconds",seconds},{"orphanPolicy","report"},{"kind","fargate"},
            {"cluster",t.at("cluster")},{"taskDefinition",t.at("taskDefinition")},
            {"subnets",t.at("subnets")},{"securityGroups",t.at("securityGroups")},
            {"assignPublicIp",false},{"runners",std::move(runners)}});
    }
    return Json{{"targets",std::move(targets)},{"owner",view.owner},{"credentials",{{"configured",false}}}};
}

inline std::optional<Json> target_list(const TargetInventory& view) {
    // Only a known empty shared document proves the supported readiness state.
    if (!view.shared || !view.shared->entries.is_object() || !view.shared->entries.empty() ||
        view.shared->source_peer_id || !view.shared->cache.empty() || view.owner.empty() ||
        view.database.empty() || view.approved_sha256.size()>24) return {};
    // The isolated owner must keep its WAL reader open for this generation.
    // SQLite mode=ro alone may create sidecars on a cold WAL database.
    for (const auto* suffix:{"","-wal","-shm"}) {
        const auto path=view.database+suffix;
        if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path))) return {};
    }
    db::Database db(view.database,db::Database::Mode::read_only);
    db.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
    auto result=project_registry(db,view);
    db.exec("COMMIT");
    return result;
}

template<class Current,class Project>
inline RelayOptions isolated_compute_read(std::string path,Current current,Project project) {
    RelayOptions options;
    options.local=[path=std::move(path),current=std::move(current),project](const LocalRequest& r)->std::optional<LocalResponse>{
        if (r.path!=path || r.target!=r.path)
            return LocalResponse{404,"application/json",R"({"error":"not_found"})"};
        const LocalResponse deny{403,"application/json",R"({"error":"loopback_required"})"};
        if (r.proxied || r.ambiguous || r.has_body) return deny;
        const auto gate=browser_gate(r,false);
        if (auto blocked=browser_rejection(gate)) return blocked;
        if (gate!=BrowserGate::local) return deny;
        if (r.method!="GET") return LocalResponse{405,"application/json",R"({"error":"read_only"})"};
        auto result=hub_detail::scoped(current,project);
        if (result.status==500) result.body=R"({"error":"aws_compute_internal_error"})";
        return result;
    };
    return options;
}
inline RelayOptions isolated_targets(CurrentTargets current) {
    return isolated_compute_read("/api/v1/aws-compute/targets",std::move(current),target_list);
}
} // namespace excubitor::backend
