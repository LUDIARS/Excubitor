// Domain: federation
// "concordia-federation-site" (src/federation/operations/concordia-site.ts): gives this site's Concordia the head office's
// address, the site's id and its token. Concordia takes them from this machine only, so the head office sends them to
// this site's Excubitor, which writes them in. The token is in memory from accepting the request to here, once,
// and in no record; Concordia's answer is told by its state only.
#pragma once

#include "common/env.hpp"
#include "federation/mesh_client.hpp"
#include "operations/permits.hpp"
#include "operations/runner.hpp"

#include <functional>

namespace excubitor::operations {

struct ConcordiaSiteDeps {
    const env::Reader* env = nullptr;
    const federation::MeshClient* client = nullptr;
    SiteTokens* tokens = nullptr;
    std::function<long long()> now_ms;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
};

/** runConcordiaSiteOperation; `service` is the catalog's Concordia, or null. */
Outcome set_concordia_site(const Job& job, const Json* service, const ConcordiaSiteDeps& deps);

} // namespace excubitor::operations
