// Domain: http-api
#pragma once
#include "backend/browser_guard.hpp"
#include "backend/offline_reads.hpp"
#include "catalog/yaml_js.hpp"
#include <lapilli/crypto.hpp>

namespace excubitor::offline {
// A single immutable approval supplied out of band by the fixture owner.
// A digest from the directory or request must never establish trust.
struct ReleaseApproval {
    std::string name, sha256;
};
using ReleaseGrant=std::shared_ptr<const ReleaseApproval>;
using ReleaseSource=std::function<std::optional<std::string>()>;

inline backend::RelayOptions isolated_releases(Reads& reads, std::uint64_t generation,
        ReleaseSource load, std::function<ReleaseGrant()> current) {
    namespace be=backend;
    be::RelayOptions options;
    options.local=[&reads,generation,load=std::move(load),current=std::move(current)]
        (const be::LocalRequest& r)->std::optional<be::LocalResponse> {
        const be::LocalResponse deny{403,"application/json",R"({"error":"forbidden"})"};
        if (r.proxied || r.ambiguous || r.has_body || !current || !load) return deny;
        const auto gate=be::browser_gate(r,false);
        if (gate!=be::BrowserGate::local) {
            if (auto blocked=be::browser_rejection(gate)) return blocked;
            return deny;
        }
        if (r.path!="/api/v1/releases" || r.target!=r.path)
            return be::LocalResponse{404,"application/json",R"({"error":"not_found"})"};
        ReleaseGrant grant;
        try { grant=current(); } catch (...) { return deny; }
        if (!grant || !release_identifier(grant->name) || grant->sha256.size()!=64) return deny;
        Local caller{true,r.ambiguous,"127.0.0.1",r.host.value_or(""),r.origin,r.fetch_site,{},r.listener_port};
        auto reply=reads.local(generation,caller,r.method,r.path,nullptr,[&] {
            const auto bytes=load();
            if (!bytes || bytes->size()>65536 || lapilli::crypto::sha256_hex(*bytes)!=grant->sha256)
                throw std::invalid_argument("unavailable manifest");
            auto m=catalog::load_yaml(*bytes);
            if (!m || m->at("name")!=grant->name)
                throw std::invalid_argument("unexpected manifest");
            for (const auto key:{"description","display_name"})
                if (m->contains(key) && !m->at(key).is_string())
                    throw std::invalid_argument("invalid display field");
            return Json::array({*m});
        });
        auto body=lapilli::json::stringify(reply.body);
        try { if (current()!=grant) return deny; } catch (...) { return deny; }
        return be::LocalResponse{reply.status,"application/json",std::move(body)};
    };
    return options;
}
} // namespace excubitor::offline
