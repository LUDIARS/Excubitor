// Domain: mcp-server
#pragma once
#include "backend/browser_guard.hpp"
#include "mcp/readonly.hpp"
#include <memory>

namespace excubitor::mcp {
// The caller holds BackendLease until all HTTP requests have drained. The
// snapshot identity must remain current through response serialization.
using CurrentCatalog=std::function<std::shared_ptr<const void>()>;
inline void attach_local_reads(backend::RelayOptions& options,CurrentCatalog current) {
    namespace be=backend;
    if (options.host!="127.0.0.1" || options.access_guard || !options.local ||
        options.isolated_mcp || !current) return;
    options.isolated_mcp=[api=options.local,current=std::move(current)]
        (const be::LocalRequest& r,std::string_view body,bool accepts)->be::LocalResponse {
        const bool authorized=r.verified_loopback && !r.proxied && !r.ambiguous &&
            r.path=="/mcp" && r.target==r.path && r.method=="POST" &&
            be::browser_gate(r,false)==be::BrowserGate::local;
        if (!authorized) return {403,"application/json",R"({"error":"forbidden"})"};
        const auto generation=current();
        const be::LocalResponse unavailable{503,"application/json",R"({"error":"catalog_unavailable"})"};
        if (!generation) return unavailable;
        const auto read=[&](std::string_view path)->Snapshot {
            if (current()!=generation || (path!="/api/v1/services" && path!="/api/v1/ports" &&
                path!="/api/v1/memory/summary")) return {403,nullptr};
            auto get=r;
            get.method="GET";
            get.target=get.path=std::string(path);
            get.has_body=get.json_media=false;
            const auto reply=api(get);
            if (!reply) return {503,nullptr};
            if (reply->status!=200) return {reply->status,nullptr};
            return {200,lapilli::json::parse(reply->body,{1u<<20,131072,48})};
        };
        const auto journal=[&](std::string_view operation,const std::string& query)->Snapshot {
            if (current()!=generation) return {403,nullptr};
            auto get=r;
            get.method="GET";
            get.has_body=get.json_media=false;
            get.path="/api/v1/aws-compute/jobs";
            if (!operation.empty()) get.path+="/"+std::string(operation);
            get.target=get.path+query;
            const auto reply=api(get);
            if (!reply || reply->status!=200) return {reply?reply->status:503,nullptr};
            return {200,lapilli::json::parse(reply->body,{1u<<20,131072,48})};
        };
        const auto jobs=[&](bool active,int limit,int offset) {
            return journal({},std::string("?active=")+(active?"true":"false")+"&limit="+
                           std::to_string(limit)+"&offset="+std::to_string(offset));
        };
        const auto status=[&](std::string_view operation) { return journal(operation,{}); };
        auto result=http({authorized,bool(generation)},{r.method,r.json_media,accepts,body},read,jobs,status);
        if (current()!=generation) return unavailable;
        return {result.status,std::move(result.type),std::move(result.body)};
    };
}
} // namespace excubitor::mcp
