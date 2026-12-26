// Domain: federation
// What one site may ask of another, or of itself (src/federation/operations/types.ts, validate.ts,
// src/bootstrap/options.ts, repository.ts, security/operation-scope.ts):
//   update   fast-forward only            restart / start / stop
//   deploy   fetch, install, build, and a restart when it runs
//   reflect  build, and a restart when the running version is not the one on disk
//   stash    uncommitted changes put aside
//   bootstrap, data-export, data-import   a service's first checkout and its data
//   concordia-federation-site, revisor-build
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <variant>

namespace excubitor::operations {

using lapilli::Json;

inline constexpr const char* kConcordiaSiteAction = "concordia-federation-site";
inline constexpr const char* kConcordiaService = "concordia";
inline constexpr const char* kBuildAction = "revisor-build";
inline constexpr const char* kBuildService = "revisor";
/** service.update as an operation of the queue; no one can ask for it as operation.request. */
inline constexpr const char* kServiceUpdateAction = "service-update";
inline constexpr const char* kSelfService = "excubitor";

struct Target {
    /** Excubitor itself; otherwise the service `code`. */
    bool self = false;
    std::string code;

    [[nodiscard]] Json json() const;
};

struct Request {
    Target target;
    std::string action;
    /** {"repository", "start"} */
    std::optional<Json> bootstrap;
    /** {"artifact", "sha256"?} */
    std::optional<Json> data;
    /** {"hq_url", "site_id", "token"} */
    std::optional<Json> federation_site;

    /** As JSON.stringify gives the parsed request: what another site gets and what its digest is taken of. */
    [[nodiscard]] Json json() const;
};

/** OperationRequestSchema: the request, or zod's flattened issues. */
std::variant<Request, Json> parse_request(const Json& body);

/** BootstrapRepositorySchema: a repository this node may clone. */
bool is_bootstrap_repository(const std::string& repository);
/** bootstrapCheckoutName: its folder under the workspace. */
std::string bootstrap_checkout_name(const std::string& repository);
/** DataOptionsSchema */
bool is_artifact_name(const std::string& name);
/** 64 lower-case hex digits */
bool is_sha256(const std::string& text);

/** What a request needs of Cernere. */
struct Scope {
    std::string action;
    std::string resource;

    bool operator==(const Scope&) const = default;
};
Scope scope_of(const Target& target, const std::string& action);

} // namespace excubitor::operations
