// Domain: http-api
#pragma once
#include "backend/browser_guard.hpp"
#include "backend/offline_reads.hpp"

namespace excubitor::offline {
// Dedicated loopback fixture. A filter is never an authorization grant.
// Generation comes from the trusted launcher, never the HTTP request.
struct RunScope { bool all_services = false; };
using RunGrant = std::shared_ptr<const RunScope>;
inline backend::RelayOptions isolated_runs(Reads& reads, std::uint64_t generation,
                                           std::string file, std::function<RunGrant()> current) {
    namespace be = backend;
    be::RelayOptions options;
    options.local = [&reads,generation,file=std::move(file),current=std::move(current)]
        (const be::LocalRequest& r)->std::optional<be::LocalResponse> {
        const be::LocalResponse deny{403,"application/json",R"({"error":"forbidden"})"};
        const be::LocalResponse unavailable{503,"application/json",R"({"error":"snapshot_unavailable"})"};
        if (r.path!="/api/v1/auto-fix/runs")
            return be::LocalResponse{404,"application/json",R"({"error":"not_found"})"};
        if (r.proxied || r.ambiguous) return deny;
        const auto gate=be::browser_gate(r,false);
        if (gate!=be::BrowserGate::local) {
            if (auto rejection=be::browser_rejection(gate)) return rejection;
            return deny;
        }
        if (!current) return deny;
        const auto grant=current();
        if (!grant || !grant->all_services) return deny;
        if (r.method!="GET") return be::LocalResponse{405,"application/json",R"({"error":"method_not_allowed"})"};
        if (r.has_body || !r.target.starts_with(r.path)) return deny;
        std::string_view task(r.target);
        task.remove_prefix(r.path.size());
        if (!task.empty()) {
            constexpr std::string_view key="?error_task_id=";
            if (!task.starts_with(key)) return deny;
            task.remove_prefix(key.size());
            if (task.size()>128 || task.find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")!=std::string_view::npos)
                return deny;
        }
        Local caller{grant->all_services,r.ambiguous,"127.0.0.1",r.host.value_or(""),r.origin,r.fetch_site,{},r.listener_port};
        try {
            db::Database database(file,db::Database::Mode::read_only);
            auto result=reads.runs(generation,caller,database,std::string(task));
            auto body=lapilli::json::stringify(result.body);
            if (current()!=grant) return deny;
            return be::LocalResponse{result.status,"application/json",std::move(body)};
        } catch (const std::exception&) { return unavailable; }
    };
    return options;
}
} // namespace excubitor::offline
