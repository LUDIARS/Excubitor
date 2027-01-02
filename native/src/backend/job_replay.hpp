// Domain: http-api
#pragma once
#ifdef __linux__
#include "backend/compute_job_input.hpp"
#include "backend/local_registry.hpp"

namespace excubitor::backend::local_queue {
// Only the existing-row branch of JobJournal.reserve. No launch, allocation,
// credential resolution, state transition or new-operation acknowledgement.
inline std::optional<std::string> replay_digest(const Json& input) {
    std::int64_t requested{};
    if (!job_input_detail::deadline(input.at("deadline").get<std::string>(),&requested)) return {};
    const auto& values=input.at("inputs");
    std::vector<std::string> keys;
    for (const auto& [key,value]:values.items()) {
        // localeCompare order outside the simple alphanumeric subset is
        // deployment dependent. Never guess a conflict on a valid replay.
        if (values.size()>1 && key.contains('_')) return {};
        keys.push_back(key);
    }
    std::ranges::sort(keys);
    Json pairs=Json::array();
    for (const auto& key:keys) pairs.push_back(Json::array({key,values.at(key)}));
    return lapilli::crypto::sha256_hex(Json::array({input.at("target_id"),input.at("runner"),pairs,requested}).dump());
}

inline LocalResponse replay(const LocalRequest& r,const std::string& file,const std::string& root,bool active) {
    if (auto denied=browser_rejection(browser_gate(r,false))) return *denied;
    if (!r.verified_loopback || r.ambiguous || r.proxied) return local_error(403,"loopback_required");
    if (r.method!="POST" || r.path!="/api/v1/aws-compute/jobs" || r.path!=r.target)
        return local_error(400,"invalid_request");
    if (r.compute_body.size()>128*1024) return local_error(413,"payload_too_large");
    const auto unavailable=[] {return local_error(503,"queue_unavailable");};
    if (!active || !isolated(file) || env::get("EXCUBITOR_VAULT_DIR")!=root+"/vault")
        return local_error(503,"launch_disabled");
    if (!r.json_media) return local_error(415,"json_required");
    try {
        auto raw=strict_control_json(r.compute_body);
        if (!raw) return local_error(400,"invalid_job");
        const auto input=parse_compute_job_input(*raw);
        if (!input) return local_error(400,"invalid_job");
        const auto digest=replay_digest(*input);
        if (!digest || !local_registry::vault_absent()) return unavailable();
        db::Database db(file,db::Database::Mode::read_only);
        db.exec("PRAGMA trusted_schema=OFF; PRAGMA query_only=ON; BEGIN");
        const auto rows=db.all("SELECT id,fingerprint FROM aws_compute_jobs WHERE job_id=?1 LIMIT 2",
                               {input->at("job_id").get<std::string>()});
        if (rows.empty()) return local_error(503,"launch_disabled");
        if (rows.size()!=1) return unavailable();
        const auto& id=std::get<std::string>(rows[0][0]);
        const auto& stored=std::get<std::string>(rows[0][1]);
        if (stored.size()!=64 || stored.find_first_not_of("0123456789abcdef")!=stored.npos ||
            !allowed(db,id)) return unavailable();
        if (stored!=*digest) return local_error(409,"job_conflict");
        auto result=journal::project_jobs(db,true,id,false,1,0);
        if (result.status!=200 || !local_registry::vault_absent()) return unavailable();
        for (const auto* field:{"job_id","runner","target_id"})
            if (result.body.at(field)!=input->at(field)) return unavailable();
        return {200,"application/json",lapilli::json::stringify(result.body)};
    } catch (...) {return unavailable();}
}
} // namespace excubitor::backend::local_queue
#endif
