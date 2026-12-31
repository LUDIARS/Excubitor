// Domain: http-api
#pragma once
#include "backend/isolated_releases.hpp"
#include <map>
#include <set>

namespace excubitor::offline {
// Separate from list approval. Paths here are synthetic public labels only.
// No host path, Git client or executable is supplied to this reader.
struct DetailApproval {
    ReleaseApproval manifest;
    std::string catalog_sha256;
};
using DetailGrant=std::shared_ptr<const DetailApproval>;
enum class PublicDirectory { missing, no_git, unsupported };
struct DetailSource {
    ReleaseSource manifest,catalog;
    std::function<PublicDirectory(const std::string&)> directory;
};

namespace detail_read {
inline void require(bool ok) {
    if (!ok) throw std::invalid_argument("unsupported release metadata");
}
inline void fields(const Json& object,const std::set<std::string>& allowed) {
    require(object.is_object());
    for (const auto& [key,value]:object.items()) require(allowed.contains(key));
}
inline Json pinned(const ReleaseSource& source,const std::string& hash) {
    const auto bytes=source();
    require(bytes && bytes->size()<=65536 && lapilli::crypto::sha256_hex(*bytes)==hash);
    return catalog::load_yaml(*bytes).value();
}
inline Json project(const Json& raw,const Json& services,const DetailSource& source) {
    fields(raw,{"name","display_name","description","primary","components"});
    const std::string prefix="/public-fixture/";
    std::map<std::string,std::string> dirs;
    for (const auto& svc:services.get_ref<const Json::array_t&>()) {
        fields(svc,{"code","cwd","compose_file"});
        const auto code=svc.at("code").get<std::string>();
        require(release_identifier(code) && svc.size()==2);
        auto path=svc.contains("cwd") ? svc.at("cwd").get<std::string>() :
                  svc.at("compose_file").get<std::string>();
        if (!svc.contains("cwd")) {
            require(path.ends_with("/compose.yaml"));
            path.resize(path.size()-std::string_view("/compose.yaml").size());
        }
        require(path.starts_with(prefix) && release_identifier(path.substr(prefix.size())));
        require(dirs.emplace(code,path).second);
    }
    Json manifest={{"name",raw.at("name")}};
    for (auto key:{"display_name","description"})
        if (raw.contains(key)) manifest[key]=raw.at(key).get<std::string>();
    manifest["primary"]=raw.at("primary");
    manifest["components"]=Json::array();
    auto components=Json::array(),errors=Json::array();
    std::set<std::string> codes;
    for (const auto& c:raw.at("components").get_ref<const Json::array_t&>()) {
        fields(c,{"code","role","prod_install"});
        const auto code=c.at("code").get<std::string>();
        const auto role=c.at("role").get<std::string>();
        require(release_identifier(code) && codes.insert(code).second &&
                (role=="primary" || role=="lib" || role=="optional"));
        manifest["components"].push_back(Json{{"code",code},{"role",role},{"build",Json::array()},
            {"include",Json::array({"dist","package.json","package-lock.json"})},
            {"prod_install",c.value("prod_install",true)}});
        Json repo=nullptr;
        const auto label="component \""+code+"\": ";
        if (auto it=dirs.find(code);it!=dirs.end()) {
            repo=it->second;
            const auto state=source.directory(it->second.substr(prefix.size()));
            if (state==PublicDirectory::missing)
                errors.push_back(label+"repo dir が存在しない: "+it->second);
            else require(state==PublicDirectory::no_git);
        } else errors.push_back(label+"repo パス未解決 (path 未指定かつ catalog に無い)");
        components.push_back(Json{{"code",code},{"role",role},{"repoDir",repo},
            {"bundleSubdir",role=="primary"?"app":"packages/"+code},
            {"git",{{"branch",nullptr},{"commit",nullptr},{"dirty",false}}}});
    }
    manifest["output_dir"]="dist/releases";
    manifest["start_command"]={{"cmd","node"},{"args",Json::array({"dist/index.js"})}};
    manifest["runtime"]={{"bundle",false}};
    manifest["readme_notes"]=Json::array();
    return Json{{"manifest",manifest},{"plan",{{"errors",errors},{"components",components}}}};
}
} // namespace detail_read

inline backend::RelayOptions isolated_release_detail(Reads& reads,std::uint64_t generation,
        DetailSource source,std::function<DetailGrant()> current) {
    namespace be=backend;
    be::RelayOptions options;
    options.local=[&reads,generation,source=std::move(source),current=std::move(current)]
        (const be::LocalRequest& r)->std::optional<be::LocalResponse>{
        const be::LocalResponse deny{403,"application/json",R"({"error":"forbidden"})"};
        if (r.proxied || r.ambiguous || r.has_body || !current) return deny;
        const auto gate=be::browser_gate(r,false);
        if (auto blocked=be::browser_rejection(gate)) return blocked;
        if (gate!=be::BrowserGate::local) return deny;
        try {
            const auto grant=current();
            if (!grant || !release_identifier(grant->manifest.name) ||
                grant->manifest.sha256.size()!=64 || grant->catalog_sha256.size()!=64) return deny;
            if (r.target!=r.path || r.path!="/api/v1/releases/"+grant->manifest.name)
                return be::LocalResponse{404,"application/json",R"({"error":"not_found"})"};
            Local caller{true,false,"127.0.0.1",r.host.value_or(""),r.origin,r.fetch_site,{},r.listener_port};
            Json detail;
            // Reuse the same ownership lock and primary/role validation as the list.
            auto checked=reads.local(generation,caller,r.method,"/api/v1/releases",nullptr,[&]{
                auto m=detail_read::pinned(source.manifest,grant->manifest.sha256);
                detail_read::require(m.at("name")==grant->manifest.name);
                detail=detail_read::project(m,detail_read::pinned(source.catalog,grant->catalog_sha256),source);
                return Json::array({m});
            });
            auto body=lapilli::json::stringify(checked.status==200?detail:checked.body);
            if (current()!=grant) return deny;
            return be::LocalResponse{checked.status,"application/json",std::move(body)};
        } catch (...) { return deny; }
    };
    return options;
}
} // namespace excubitor::offline
