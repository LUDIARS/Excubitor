// Domain: http-api
#pragma once
#include "backend/isolated_colab.hpp"

namespace excubitor::offline {
// In-memory response only. No URL, credential, transport or runner dependency.
struct PeerReply {
    int status;
    std::string bytes,declared_size;
};
struct PeerFixture {
    Local local;
    std::string configured_site,registered_site;
    bool enabled;
    ColabSelection selected;
    std::optional<PeerReply> response;
};
using PeerGrant=std::shared_ptr<const PeerFixture>;

inline backend::RelayOptions isolated_peer_status(Reads& reads,std::uint64_t generation,
                                                 std::function<PeerGrant()> current) {
    namespace be=backend;
    be::RelayOptions options;
    options.local=[&reads,generation,current=std::move(current)](const be::LocalRequest& r)
            ->std::optional<be::LocalResponse>{
        const be::LocalResponse deny{403,"application/json",R"({"error":"colab_loopback_required"})"};
        const be::LocalResponse missing{404,"application/json",R"({"error":"not_found"})"};
        if (!current || r.proxied || r.ambiguous || r.has_body) return deny;
        const auto gate=be::browser_gate(r,false);
        if (auto blocked=be::browser_rejection(gate)) return blocked;
        if (gate!=be::BrowserGate::local) return deny;
        constexpr std::string_view prefix="/api/v1/colab/peers/";
        if (!r.path.starts_with(prefix) || r.target!=r.path) return missing;
        const auto tail=std::string_view(r.path).substr(prefix.size());
        const auto pos=tail.find("/jobs/");
        if (pos==tail.npos || pos==0 || tail.find('/')!=pos) return missing;
        const auto id=tail.substr(pos+6);
        if (id.empty() || id.find('/')!=id.npos) return missing;
        try {
            auto scope=current();
            if (!scope || !scope->local.authorized || scope->local.peer!="127.0.0.1" ||
                scope->local.host!=r.host) return deny;
            if (r.method!="GET") return be::LocalResponse{405,"application/json",R"({"error":"read_only"})"};
            auto caller=scope->local;
            caller.origin=r.origin;
            caller.fetch_site=r.fetch_site;
            auto result=reads.peer_status(generation,caller,tail.substr(0,pos),id,*scope);
            auto body=lapilli::json::stringify(result.body);
            if (current()!=scope) return deny;
            return be::LocalResponse{result.status,"application/json",std::move(body)};
        } catch (...) { return deny; }
    };
    return options;
}
} // namespace excubitor::offline
