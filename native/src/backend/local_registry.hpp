// Domain: http-api
#pragma once
#ifdef __linux__
#include "backend/isolated_orphans.hpp"
#include <mutex>
#include "backend/local_inventory.hpp"
#include "backend/local_queue.hpp"

namespace excubitor::backend::local_registry {
inline constexpr std::string_view path="/api/v1/aws-compute/targets";

// A launch-time allowlist of schema-checked synthetic rows, independent of DB contents.
// A missing row stays missing after deletion. Never infer approval from a stored row.
inline std::optional<Json> snapshot(db::Database& db,const Json& pins) {
    TargetInventory view;
    view.owner=pins.at("owner").get<std::string>();
    const auto& hashes=pins.at("hashes");
    if(pins.size()!=(pins.contains("writes")?3u:2u) || !view.owner.starts_with("excubitor-") || view.owner.size()!=46 ||
       !hashes.is_object() || hashes.empty() || hashes.size()>24) return {};
    if(pins.contains("writes") && (!pins.at("writes").is_object() || pins.at("writes").size()>24)) return {};
    auto rows=db.all("SELECT id,CASE WHEN length(CAST(config AS BLOB))<=65536 THEN config END "
                     "FROM aws_compute_targets LIMIT 25");
    if(rows.size()>24) return {};
    for(const auto& row:rows) {
        auto id=std::get<std::string>(row.at(0));
        if(!hashes.contains(id)) return {};
        const auto digest=lapilli::crypto::sha256_hex(std::get<std::string>(row.at(1)));
        // Both sides of an approved replacement remain readable after restart.
        if(hashes.at(id)==digest) view.approved_sha256.emplace(id,hashes.at(id).get<std::string>());
        else if(pins.contains("writes") && pins.at("writes").contains(id) && pins.at("writes").at(id)==digest)
            view.approved_sha256.emplace(id,pins.at("writes").at(id).get<std::string>());
        else return {};
    }
    return project_registry(db,view);
}

inline constexpr std::string_view orphans="/api/v1/aws-compute/orphans";
inline bool vault_absent() {
    local_inventory::Descriptor dir(local_inventory::confined(AT_FDCWD,"vault",true));
    struct stat st{};
    return ::fstatat(dir.fd,"vault.json",&st,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT;
}

// Only the missing-credentials branch. One failed readiness check per distinct
// Fargate cluster, one yield per tick. Never create a provider or infer success.
class Sweep {
    std::mutex mutex_;
    Json source_;
    OrphanView view_;
    std::map<std::string,std::string> scopes_;
    std::vector<OrphanScopeResult> failed_;
    std::chrono::steady_clock::time_point next_{};
public:
    void clear() {
        std::lock_guard lock(mutex_);
        source_=nullptr;
        view_={};
    }
    void tick(const std::string& file,const std::string& root) {
        const auto grant=env::get("EXCUBITOR_ISOLATED_REGISTRY");
        if(!grant || !local_queue::isolated(file) || env::get("EXCUBITOR_VAULT_DIR")!=root+"/vault" ||
           !vault_absent()) return clear();
        db::Database db(file,db::Database::Mode::read_only);
        db.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
        auto result=snapshot(db,lapilli::json::parse(*grant,{8192,128,4}));
        if(!result || !db.all("SELECT 1 FROM aws_compute_jobs LIMIT 1").empty()) return clear();
        std::lock_guard lock(mutex_);
        if(source_!=*result) {
            source_=*result;
            view_={};
            view_.owner=result->at("owner").get<std::string>();
            failed_.clear();
            scopes_.clear();
            next_={};
            for(const auto& t:result->at("targets"))
                scopes_[t.at("cluster").get<std::string>()]=t.at("id").get<std::string>();
            for(const auto& [cluster,id]:scopes_) view_.targets.insert(id);
        }
        auto now=std::chrono::steady_clock::now();
        if(scopes_.empty() || now<next_) return;
        if(failed_.size()<scopes_.size()) {
            if(!vault_absent()) {source_=nullptr;view_={};return;}
            failed_.push_back({std::next(scopes_.begin(),failed_.size())->second,true,{}});
            return;
        }
        auto stamp=journal::iso(Json{{"at",local_queue::now_ms()}},"at").get<std::string>();
        view_.completed=std::make_shared<OrphanBatch>(OrphanBatch{view_.owner,stamp,true,true,failed_});
        failed_.clear();
        next_=now+std::chrono::minutes(5);
    }
    std::optional<Json> read(const Json& registry) {
        std::lock_guard lock(mutex_);
        if(source_!=registry) return Json{{"sweep",nullptr}};
        return orphan_detail::report(view_);
    }
};

inline LocalResponse serve(const LocalRequest& r,const std::string& file,const std::string& root,bool ready,Sweep* sweep=nullptr) {
    if(auto denied=browser_rejection(browser_gate(r,false))) return *denied;
    if(!r.verified_loopback || r.proxied || r.ambiguous) return local_error(403,"loopback_required");
    const bool remove=r.method=="DELETE";
    const bool put=r.method=="PUT";
    const bool report=r.path==orphans;
    if(((remove || put) && !r.path.starts_with("/api/v1/aws-compute/targets/")) ||
       (!remove && !put && (r.method!="GET" || (r.path!=path && !report)))) return local_error(404,"not_found");
    if((r.has_body && !put) || r.target!=r.path) return local_error(400,"invalid_request");
    auto unavailable=[] { return local_error(503,"registry_unavailable"); };
    const auto grant=env::get("EXCUBITOR_ISOLATED_REGISTRY");
    if(!ready || !grant || !local_queue::isolated(file) ||
       env::get("EXCUBITOR_VAULT_DIR")!=root+"/vault" ||
       (put && env::get("EXCUBITOR_ISOLATED_REGISTRY_PUT")!="1") ||
       (remove && env::get("EXCUBITOR_ISOLATED_REGISTRY_DELETE")!="1")) return unavailable();
    try {
        const auto pins=lapilli::json::parse(*grant,{8192,128,4});
        if(!vault_absent()) return unavailable();
        if(!remove && !put) {
            db::Database db(file,db::Database::Mode::read_only);
            db.exec("PRAGMA query_only=ON; PRAGMA trusted_schema=OFF; BEGIN");
            auto result=snapshot(db,pins);
            if(!result || !vault_absent()) return unavailable();
            if(report) {
                if(!sweep || !db.all("SELECT 1 FROM aws_compute_jobs LIMIT 1").empty()) return unavailable();
                result=sweep->read(*result);
                if(!result) return unavailable();
            }
            db.exec("COMMIT");
            return {200,"application/json",lapilli::json::stringify(*result)};
        }
        const auto id=r.path.substr(path.size()+1);
        if(id.empty() || id.size()>64 || id.find_first_not_of(
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")!=id.npos)
            return local_error(404,"target_not_found");
        Json target;
        std::string raw;
        if(put) {
            if(!r.json_media) return local_error(415,"json_required");
            if(r.compute_body.size()>131072) return local_error(413,"payload_too_large");
            try {target=lapilli::json::parse(r.compute_body,{65536,4096,12});}
            catch(...) {return local_error(400,"invalid_target");}
            if(!target.is_object() || !target.contains("id")) return local_error(400,"invalid_target");
            if(target.at("id")!=id) return local_error(400,"target_id_mismatch");
            // Only pre-validated canonical bytes may enter storage. No runner commands.
            raw=std::string(r.compute_body);
            if(!pins.contains("writes") || !pins.at("writes").contains(id) ||
               pins.at("writes").at(id)!=lapilli::crypto::sha256_hex(raw))
                return unavailable();
        }
        db::Database db(file);
        db.exec("PRAGMA trusted_schema=OFF; BEGIN IMMEDIATE");
        auto before=snapshot(db,pins);
        if(!before) return unavailable();
        // Never query occupancy outside the pinned registry, even for a dangling job.
        if(!pins.at("hashes").contains(id)) return local_error(404,"target_not_found");
        if(!db.all("SELECT 1 FROM aws_compute_jobs WHERE target_id=?1 AND release IN ('pending','requested') LIMIT 1",{id}).empty())
            return local_error(409,"target_busy");
        if(!db.all("SELECT 1 FROM aws_compute_jobs WHERE target_id=?1 AND (release IS NULL OR "
                   "release NOT IN ('confirmed','not_allocated') OR released_at IS NULL) LIMIT 1",{id}).empty())
            return unavailable();
        auto& list=before->at("targets");
        auto it=std::find_if(list.begin(),list.end(),[&](const Json& t){return t.at("id")==id;});
        if(put) {
            if(it==list.end() && list.size()>=24) return local_error(409,"target_limit");
            if(it==list.end()) list.push_back(target); else *it=target;
            std::sort(list.begin(),list.end(),[](const Json& a,const Json& b){return a.at("id")<b.at("id");});
            db.run("INSERT INTO aws_compute_targets(id,config) VALUES(?1,?2) "
                   "ON CONFLICT(id) DO UPDATE SET config=excluded.config",{id,raw});
            if(snapshot(db,pins)!=before || !vault_absent()) return unavailable();
            auto body=lapilli::json::stringify(Json{{"target",target}});
            db.exec("COMMIT");
            return {200,"application/json",std::move(body)};
        }
        if(it==list.end()) return local_error(404,"target_not_found");
        list.erase(it);
        if(db.run("DELETE FROM aws_compute_targets WHERE id=?1",{id})!=1 ||
           snapshot(db,pins)!=before || !vault_absent()) return unavailable();
        db.exec("COMMIT");
        return {204,"application/json",""};
    } catch(...) {return local_error(500,"aws_compute_internal_error");}
}
}
#endif
