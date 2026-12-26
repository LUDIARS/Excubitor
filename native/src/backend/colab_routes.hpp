// Domain: http-api
// The Colab jobs of this site (src/colab/runtime.ts). On this machine only, /api/v1/colab (local-routes.ts):
//   GET /site, POST /site/readiness, POST /site/jobs/:id/cancel      this site's own
//   POST /peers/:site/jobs, GET .../:id, POST .../:id/cancel, POST .../:id/collect   asked of the site this one leads
// and for the head office, over the mesh, /api/v1/federation/colab/jobs (federation-routes.ts).
#pragma once

#include "backend/api_router.hpp"
#include "colab/peer_chains.hpp"
#include "colab/runner.hpp"
#include "federation/mesh_claims.hpp"
#include "federation/mesh_node.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::backend {

struct ColabOptions {
    db::SharedDatabase* database = nullptr;
    /** colab::load_settings */
    lapilli::Json settings;
    federation::PeerStore* peers = nullptr;
    const federation::MeshClient* client = nullptr;
    colab::RunCommand run;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch = lapilli::http::fetch;
    /** False in safe mode. */
    std::function<bool()> allow_launch;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

class Colab {
public:
    explicit Colab(ColabOptions options);

    void add_routes(ApiRouter& router);
    /** `caller` is who the mesh door found the request to come from. nullopt: not such a route. */
    std::optional<LocalResponse> answer_peer(const federation::Caller& caller, const LocalRequest& request);

    /** The site this one leads, when its entry is there and not shut. */
    [[nodiscard]] std::optional<federation::RemotePeer> led_site(const std::string& id) const;
    /** colab::PeerChainsDeps::ask */
    [[nodiscard]] colab::PeerAnswer ask(const std::string& site, const char* action, const std::string& id, const lapilli::Json& payload) const;

    colab::Runner& runner() { return runner_; }
    void start() { runner_.start(); }
    bool stop(std::chrono::milliseconds limit) { return runner_.stop(limit); }

private:
    LocalResponse collect(const std::string& id, const LocalRequest& request);
    /** ColabSiteClient: what the site answered, once it was checked; 502 for anything else. */
    LocalResponse ask_site(const federation::RemotePeer& peer, const char* action, const std::string& suffix, const std::optional<lapilli::Json>& payload,
                           const std::string& file = {}) const;

    ColabOptions options_;
    colab::Journal journal_;
    colab::Runner runner_;
};

} // namespace excubitor::backend
