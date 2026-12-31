// Domain: http-api
#pragma once
#ifdef __linux__
#include "backend/local_queue.hpp"
#include "backend/isolated_colab.hpp"
#include <lapilli/crypto.hpp>

namespace excubitor::backend {
constexpr std::string_view colab_jobs="/api/v1/colab/site/jobs/";
inline bool colab_cancel_path(const LocalRequest& r) {
    return r.method=="POST" && r.path.starts_with(colab_jobs) && r.path.ends_with("/cancel");
}

// Only a pinned, unallocated reservation in the disposable local journal.
// No runner owns this row. Never infer release from an absent endpoint alone.
inline LocalResponse cancel_reservation(const LocalRequest& r,const std::string& file,
                                        const offline::ColabSelection& selected) {
    using namespace offline::colab_detail;
    using lapilli::Json;
    const auto expected=env::get("EXCUBITOR_ISOLATED_COLAB_CANCEL_SHA256");
    if (!expected || !hex(*expected,64)) return local_error(503,"colab_unavailable");
    if (r.path!=std::string(colab_jobs)+selected.id+"/cancel")
        return local_error(404,"colab_job_missing");
    db::Database db(file,db::Database::Mode::existing);
    db.exec("PRAGMA trusted_schema=OFF; BEGIN IMMEDIATE");
    const auto rows=db.all("SELECT active,state FROM colab_site_jobs WHERE id=?1 "
                           "AND length(CAST(state AS BLOB))<=65536",{selected.id});
    if (rows.empty()) return local_error(404,"colab_job_missing");
    require(rows.size()==1);
    const auto active=std::get<std::int64_t>(rows.front().at(0));
    const auto raw=std::get<std::string>(rows.front().at(1));
    auto job=lapilli::json::parse(raw,{65536,4096,32});
    require(job.at("allocationAttempted")==false && job.at("endpoint").is_null() &&
            job.at("files")==Json::array() && job.at("events").is_array());
    auto& events=job.at("events");
    const bool replay=active==0;
    if (replay) {
        require(job.at("phase")=="released" && job.at("outcome")=="cancelled" &&
                job.at("stopReason")=="cancelled" && events.size()==3 &&
                events[1].at("phase")=="releasing" && events[2].at("phase")=="released" &&
                number(events[1].at("at")) && number(events[2].at("at")) &&
                events[1].at("at")>=job.at("createdAt") && events[2].at("at")>=events[1].at("at"));
        job["phase"]="accepted";
        job["stopReason"]=nullptr;
        job["outcome"]=nullptr;
        events.erase(events.begin()+1,events.end());
    }
    require((active==1 || replay) && job.at("phase")=="accepted" && events.size()==1 &&
            job.at("stopReason").is_null() && job.at("outcome").is_null() &&
            lapilli::crypto::sha256_hex(lapilli::json::stringify(job))==*expected);
    auto receipt=project(job,selected);
    receipt["stopReason"]="cancelled";
    if (replay) {
        receipt["phase"]="released";
        receipt["outcome"]="cancelled";
        const auto saved=lapilli::json::parse(raw,{65536,4096,32});
        for (int i:{1,2}) {
            const auto& event=saved.at("events").at(i);
            receipt["events"].push_back(Json{{"at",event.at("at")},{"phase",event.at("phase")}});
        }
    } else {
        const auto now=local_queue::now_ms();
        require(job.at("createdAt")<=now && job.at("deadlineAt")>now);
        job["stopReason"]="cancelled";
        job["outcome"]="cancelled";
        for (const char* phase:{"releasing","released"}) {
            job["phase"]=phase;
            events.push_back(Json{{"phase",phase},{"at",now}});
        }
        const auto final_state=lapilli::json::stringify(job);
        require(final_state.size()<=65536);
        require(db.run("UPDATE colab_site_jobs SET active=0,state=?1 WHERE id=?2 AND active=1 AND state=?3",
                       {final_state,selected.id,raw})==1);
        require(db.all("SELECT 1 FROM colab_site_jobs WHERE id=?1 AND active=0 AND state=?2",
                       {selected.id,final_state}).size()==1);
    }
    LocalResponse response{200,"application/json",lapilli::json::stringify(receipt)};
    db.exec("COMMIT");
    return response;
}

// Settings absent is the only supported runner configuration. A receipt pin
// limits projection further and never grants access to the listener.
inline LocalResponse local_colab(const LocalRequest& r,const std::string& file) {
    if (!r.verified_loopback || r.proxied || r.ambiguous || r.has_body ||
        r.target!=r.path || browser_gate(r,false)!=BrowserGate::local)
        return local_error(403,"colab_loopback_required");
    try {
        if (!env::get("EXCUBITOR_COLAB_CONFIG_FILE").value_or("").empty() ||
            !local_queue::disposable(file)) return local_error(503,"colab_unavailable");
        const auto pin=env::get("EXCUBITOR_ISOLATED_COLAB_RECEIPT");
        if (!pin) return local_error(503,"colab_unavailable");
        const auto fields=lapilli::json::parse(*pin,{1024,32,4});
        if (!fields.is_object() || fields.size()!=4) return local_error(503,"colab_unavailable");
        const offline::ColabSelection selected{fields.at("id").get<std::string>(),
            fields.at("program").get<std::string>(),fields.at("revision").get<std::string>(),
            fields.at("gpu").get<std::string>(),{}};
        if (colab_cancel_path(r)) return cancel_reservation(r,file,selected);
        if (r.method=="POST")
            return {200,"application/json",R"({"ready":false})"};
        auto state=offline::active_state(file,selected);
        if (!state.is_null()) state=offline::colab_detail::project(state,selected);
        return {200,"application/json",lapilli::json::stringify(lapilli::Json{
            {"enabled",false},{"ready",false},{"job",std::move(state)}})};
    } catch (...) { return local_error(503,"colab_unavailable"); }
}
} // namespace excubitor::backend
#endif
