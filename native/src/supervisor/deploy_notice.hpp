// Domain: local-control
// dispatchServiceDeployment (src/deploy/deployed-dispatch.ts): when a service comes up on another commit
// than last time, Concordia is told (POST /v1/events/service-deployed). The commit is written down before
// the call, so a restart loop never tells the same change twice; a call that fails changes nothing.
#pragma once

#include "common/env.hpp"
#include "db/sqlite.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace excubitor::supervisor {

using lapilli::Json;

struct ServiceDeployed {
    std::string code;
    std::optional<std::string> git_hash;
    std::string version;
    /** ISO 8601 */
    std::string started_at;
    long long restart_count = 0;
};

/** The hash of the start before, when it was another one; writes the new one down. */
std::optional<std::string> record_deployment(db::Database& database, const ServiceDeployed& deployed);

/** concordia-endpoint.ts: EXCUBITOR_CONCORDIA_URL / _TIMEOUT_MS / _DISPATCH_TOKEN. */
lapilli::http::ClientRequest concordia_request(const env::Reader& env, const std::string& path, const Json& body);

class DeployNotifier {
public:
    using Fetch = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;
    using Log = std::function<void(int level, const std::string& message, const Json& fields)>;

    DeployNotifier(db::Database& database, const env::Reader& env, Fetch fetch, Log log);
    ~DeployNotifier();
    DeployNotifier(const DeployNotifier&) = delete;
    DeployNotifier& operator=(const DeployNotifier&) = delete;

    /** Writes the commit down here; the call to Concordia runs on its own thread. Never throws. */
    void service_started(const ServiceDeployed& deployed);

private:
    struct Shared;
    db::Database& database_;
    const env::Reader& env_;
    /** Outlives this object while a call is still on its way. */
    std::shared_ptr<Shared> shared_;
};

} // namespace excubitor::supervisor
