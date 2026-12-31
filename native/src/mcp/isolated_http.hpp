// Domain: mcp-server
#pragma once
#include "backend/browser_guard.hpp"
#include "backend/memory_summary.hpp"
#include "backend/observation_owner.hpp"
#include "mcp/readonly.hpp"

namespace excubitor::mcp {
// Full read-only tool scope for one trusted, isolated launcher. No grant for
// partial permission. Withdrawal or replacement invalidates in-flight replies.
struct ReadScope {
    Admission admission;
    std::shared_ptr<const backend::MemorySummary> summary;
    std::shared_ptr<const process::PortReportCache> ports;
};
using CurrentScope = std::function<std::shared_ptr<const ReadScope>()>;

// One fixed workspace and one listener. The lease is acquired before bind,
// and released only after RelayServer has closed and joined all requests.
class IsolatedHttp {
    backend::BackendLease lease_;
    backend::RelayServer server_;
    std::uint16_t port_;

    static backend::RelayOptions routes(const std::string& root,std::uint16_t port,CurrentScope scope) {
        namespace be=backend;
        be::RelayOptions options;
        options.port=port;
        options.body_bytes=65536;
        options.local=[](const be::LocalRequest& r)->std::optional<be::LocalResponse>{
            if (r.path!="/mcp") return be::LocalResponse{404,"application/json",R"({"error":"not_found"})"};
            return be::browser_rejection(be::browser_gate(r,false));
        };
        options.isolated_mcp=[scope=std::move(scope),file=root+"/data/excubitor.sqlite"]
            (const be::LocalRequest& r,std::string_view bytes,bool accepts)->be::LocalResponse {
            const be::LocalResponse denied{403,"application/json",R"({"error":"forbidden"})"};
            if (!scope) return denied;
            const auto grant=scope();
            if (!grant) return denied;
            const auto read=[&](std::string_view path)->Snapshot {
                if (scope()!=grant) return {403,nullptr};
                std::optional<be::LocalResponse> reply;
                if (path=="/api/v1/memory/summary" && grant->summary)
                    reply=grant->summary->read(file,true);
                else if ((path=="/api/v1/services" || path=="/api/v1/ports") && grant->ports)
                    reply=be::observed_list(*grant->ports,path);
                if (!reply) return {503,nullptr};
                if (reply->status!=200) return {reply->status,nullptr};
                return {200,lapilli::json::parse(reply->body,{1u<<20,131072,48})};
            };
            // The only dispatch path runs while this object holds BackendLease.
            auto reply=http(grant->admission,{r.method,r.json_media,accepts,bytes},read);
            if (scope()!=grant) return denied;
            return {reply.status,std::move(reply.type),std::move(reply.body)};
        };
        return options;
    }
public:
    IsolatedHttp(const std::string& root,std::uint16_t port,CurrentScope scope)
        :lease_(root),server_(routes(root,port,std::move(scope))),port_(server_.listen()) {
        server_.start();
    }
    std::uint16_t port() const {return port_;}
};
} // namespace excubitor::mcp
