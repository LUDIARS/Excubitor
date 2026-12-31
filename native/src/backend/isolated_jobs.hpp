// Domain: http-api
#pragma once
#include "backend/browser_guard.hpp"
#include "backend/offline_reads.hpp"

namespace excubitor::offline {
// Never infer job access from service access or the resource identifier.
struct JournalScope { bool all_jobs = false; };
using JournalGrant=std::shared_ptr<const JournalScope>;
inline backend::RelayOptions isolated_jobs(Reads& reads,std::uint64_t generation,
        std::string file,std::function<JournalGrant()> current) {
    namespace be=backend;
    be::RelayOptions options;
    options.local=[&reads,generation,file=std::move(file),current=std::move(current)]
        (const be::LocalRequest& r)->std::optional<be::LocalResponse> {
        constexpr std::string_view root="/api/v1/aws-compute/jobs";
        const be::LocalResponse deny{403,"application/json",R"({"error":"loopback_required"})"};
        if (r.proxied || r.ambiguous || !current) return deny;
        if (auto blocked=be::browser_rejection(be::browser_gate(r,false))) return blocked;
        auto grant=current();
        if (!grant || !grant->all_jobs || r.has_body) return deny;
        if (r.method!="GET") return be::LocalResponse{405,"application/json",R"({"error":"read_only"})"};
        if ((r.path!=root && !r.path.starts_with("/api/v1/aws-compute/jobs/")) || !r.target.starts_with(root))
            return be::LocalResponse{404,"application/json",R"({"error":"not_found"})"};
        Local caller{grant->all_jobs,r.ambiguous,"127.0.0.1",r.host.value_or(""),r.origin,r.fetch_site,{},r.listener_port};
        auto reply=reads.jobs(generation,caller,file,std::string_view(r.target).substr(root.size()));
        auto body=lapilli::json::stringify(reply.body);
        if (current()!=grant) return deny;
        return be::LocalResponse{reply.status,"application/json",std::move(body)};
    };
    return options;
}
} // namespace excubitor::offline
