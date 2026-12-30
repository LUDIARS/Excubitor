// Domain: secrets
// prepareSpawnEnv (process/cernere-launch-credential.ts): a service with
// cernere_launch_credentials gets a credential issued by Cernere for this one start. Excubitor
// holds the issuer's client id / secret; Cernere's /api/auth/project-launch-credential creates the
// target project's client for a fresh launch id and secret, and the child gets
// CERNERE_PROJECT_CLIENT_ID / CERNERE_PROJECT_CLIENT_SECRET / CORPUS_ADMIN_IDS with the issuer
// variables removed. Retries reuse the same launch id and secret (Cernere's idempotency).
#pragma once

#include "process/service_spawn.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>

#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

namespace excubitor::process {

/** No credential could be had for a start. The supervisor wraps what prepare_spawn_env() throws in it. */
class LaunchCredentialError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** isTailscaleAddress: an IPv4 address in 100.64.0.0/10. */
bool is_tailscale_ipv4(const std::string& hostname);

/** normalizeCernereBaseUrl: https, or http for loopback / Tailscale; no credentials, query or fragment. */
std::string normalize_cernere_base_url(const std::string& value);

struct LaunchCredentialOptions {
    /** The HTTP exchange (lapilli::http::fetch in the supervisor; empty = no network, the start fails). */
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
    std::optional<std::string> launch_id;
    std::optional<std::string> target_client_secret;
    std::chrono::milliseconds timeout{10000};
    int max_attempts = 3;
};

/** prepareSpawnEnv. Throws std::runtime_error with Node's messages. */
EnvList prepare_spawn_env(const lapilli::Json& service, const EnvList& base, const LaunchCredentialOptions& options = {});

} // namespace excubitor::process
