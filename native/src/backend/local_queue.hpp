// Domain: http-api
#pragma once
#ifdef __linux__
#include "backend/job_journal_read.hpp"
#include "backend/native_local.hpp"
#include "common/env.hpp"
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <sys/stat.h>
#include <unistd.h>

namespace excubitor::backend::local_queue {
// An additional opt-in for a disposable, loopback-only Linux guest. This cannot
// authorize any caller. No provider, credentials, dispatch or remote actions.
inline bool disposable(const std::string& file) {
    struct stat st{};
    struct statfs volume{};
    if(::lstat(file.c_str(),&st) || !S_ISREG(st.st_mode) || st.st_uid!=::geteuid() ||
       st.st_nlink!=1 || ::statfs(file.c_str(),&volume) || volume.f_type!=TMPFS_MAGIC) return false;
    ifaddrs* interfaces=nullptr;
    if(::getifaddrs(&interfaces) || !interfaces) return false;
    bool ok=true;
    for(auto p=interfaces;p;p=p->ifa_next) if(!(p->ifa_flags & IFF_LOOPBACK)) ok=false;
    ::freeifaddrs(interfaces);
    return ok;
}
inline bool isolated(const std::string& file) {
    return env::get("EXCUBITOR_ISOLATED_QUEUE")=="1" && disposable(file);
}
inline std::int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}
inline bool allowed(db::Database& db,const std::string& id) {
    if(id.empty() || id.size()>64 || id.find_first_not_of("0123456789abcdef-")!=id.npos) return false;
    return db.all(R"SQL(SELECT 1 FROM aws_compute_jobs WHERE id=?1
        AND length(job_id)>0 AND length(target_id)>0 AND length(runner)>0
        AND typeof(created_at)='integer' AND typeof(deadline)='integer' AND deadline>created_at
        AND typeof(next_check_at)='integer'
        AND resource_id IS NULL AND submitted_at IS NULL AND observation IS NULL
        AND observed_at IS NULL AND length(fingerprint)>0 AND length(launch_token)>0
        AND json_extract(target,'$.id')=target_id AND json_extract(target,'$.kind') IN ('ec2','fargate')
        AND ((submission='queued' AND issue IS NULL AND json_type(inputs)='object' AND released_at IS NULL
          AND ((release='pending' AND stop_requested_at IS NULL)
            OR (release='requested' AND typeof(stop_requested_at)='integer')))
          OR (release='not_allocated' AND submission='discarded' AND issue='cancelled_before_submit'
            AND inputs IS NULL AND stop_requested_at IS NOT NULL AND released_at IS NOT NULL)))SQL",{id}).size()==1;
}
inline LocalResponse cancel(const LocalRequest& r,const std::string& file,bool ready) {
    if(auto denied=browser_rejection(browser_gate(r,false))) return *denied;
    if(!r.json_media) return local_error(415,"json_required");
    if(!r.verified_loopback || r.proxied || r.ambiguous) return local_error(403,"loopback_required");
    constexpr std::string_view prefix="/api/v1/aws-compute/jobs/",suffix="/cancel";
    if(r.method!="POST" || r.has_body || r.path!=r.target || !r.path.starts_with(prefix) ||
       !r.path.ends_with(suffix) || r.path.size()<=prefix.size()+suffix.size()) return local_error(400,"invalid_request");
    auto id=r.path.substr(prefix.size(),r.path.size()-prefix.size()-suffix.size());
    if(!ready || !isolated(file)) return local_error(503,"queue_unavailable");
    if(id.size()>64 || id.find_first_not_of("0123456789abcdef-")!=id.npos) return local_error(404,"job_not_found");
    try {
        db::Database db(file);
        db.exec("PRAGMA trusted_schema=OFF; BEGIN IMMEDIATE");
        if(db.all("SELECT 1 FROM aws_compute_jobs WHERE id=?1",{id}).empty()) return local_error(404,"job_not_found");
        if(!allowed(db,id)) return local_error(503,"queue_unavailable");
        db.run("UPDATE aws_compute_jobs SET release='requested',stop_requested_at=?1,next_check_at=?1 "
               "WHERE id=?2 AND release='pending'",{now_ms(),id});
        auto result=journal::project_jobs(db,true,id,false,1,0);
        if(result.status!=200 || !allowed(db,id)) return local_error(503,"queue_unavailable");
        const auto& state=result.body.at("release");
        if(state!="requested" && state!="not_allocated") return local_error(503,"queue_unavailable");
        LocalResponse answer{state=="requested"?202:200,"application/json",lapilli::json::stringify(result.body)};
        db.exec("COMMIT");
        return answer;
    } catch(...) { return local_error(500,"aws_compute_internal_error"); }
}
// Only the legacy worker's 'discard' branch. Interrupted requests remain due.
inline void discard_one(const std::string& file) {
    if(!isolated(file)) return;
    db::Database db(file);
    db.exec("PRAGMA trusted_schema=OFF; PRAGMA busy_timeout=0; BEGIN IMMEDIATE");
    const auto now=now_ms();
    auto rows=db.all("SELECT id FROM aws_compute_jobs WHERE release='requested' AND submission='queued' "
                     "AND next_check_at<=?1 ORDER BY next_check_at,created_at LIMIT 1",{now});
    if(rows.empty()) return;
    auto id=std::get<std::string>(rows.at(0).at(0));
    if(!allowed(db,id) || journal::project_jobs(db,true,id,false,1,0).status!=200)
        throw std::runtime_error("invalid queued job");
    if(db.run("UPDATE aws_compute_jobs SET submission='discarded',release='not_allocated',inputs=NULL,"
              "issue='cancelled_before_submit',released_at=?1,next_check_at=?2 WHERE id=?3 "
              "AND release='requested' AND submission='queued' AND resource_id IS NULL",{now,now+15000,id})!=1 ||
       !allowed(db,id)) throw std::runtime_error("discard failed");
    db.exec("COMMIT");
}
}
#endif
