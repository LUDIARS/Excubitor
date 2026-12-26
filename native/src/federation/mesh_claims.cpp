// Domain: federation
#include "federation/mesh_claims.hpp"

#include "catalog/zod.hpp"
#include "common/iso_datetime.hpp"
#include "common/json_fields.hpp"
#include "federation/mesh_policy.hpp"
#include "federation/mesh_proof.hpp"

#include <algorithm>

namespace excubitor::federation {
namespace {

const zod::Schema& claims_schema() {
    static const zod::SchemaPtr schema = [] {
        const auto workload = zod::string({.max = 200, .pattern = "^[a-zA-Z0-9._-]+/[a-zA-Z0-9._-]+$"});
        const auto grant = zod::object(
            {{"action", zod::enumeration({"monitor", "bundle", "vault", "hq-config", "operation:update", "operation:restart", "operation:deploy",
                                          "operation:reflect", "operation:start", "operation:stop", "operation:bootstrap", "operation:data-export",
                                          "operation:data-import", "operation:revisor-build"})},
             {"resource", zod::string({.min = 1, .max = 400})},
             {"keys", zod::optional(zod::array(zod::string({.max = 200, .pattern = "^[A-Za-z_][A-Za-z0-9_]*$"})))}},
            true);
        return zod::object({{"kind", zod::enumeration({"workload"})},
                            {"sub", workload},
                            {"aud", workload},
                            {"iat", zod::string()},
                            {"exp", zod::string()},
                            {"jti", zod::string({.min = 1, .max = 200})},
                            {"cnf", zod::object({{"public_key", zod::string({.min = 1, .max = 2048})}}, true)},
                            {"grants", zod::array(grant)}},
                           true);
    }();
    return *schema;
}

} // namespace

WorkloadClaims validate_claims(const Json& claims, const std::string& audience, const std::string& subject, long long now_ms) {
    constexpr std::size_t kMaxGrants = 200;
    constexpr std::size_t kMaxKeys = 500;
    constexpr long long kMaxLifeMs = 60'000;
    zod::Context context;
    const auto parsed = zod::safe_parse(claims_schema(), claims, context);
    if (!parsed) throw MeshError("invalid_workload_claims");
    const auto issued = parse_iso_datetime((*parsed)["iat"].get<std::string>());
    const auto expires = parse_iso_datetime((*parsed)["exp"].get<std::string>());
    WorkloadClaims out;
    out.subject = (*parsed)["sub"].get<std::string>();
    out.audience = (*parsed)["aud"].get<std::string>();
    out.public_key = (*parsed)["cnf"]["public_key"].get<std::string>();
    const bool times = issued && expires && *issued <= now_ms && *expires > now_ms && *expires > *issued && *expires - *issued <= kMaxLifeMs;
    if (!times || out.audience != audience || out.subject != subject || (*parsed)["grants"].size() > kMaxGrants) throw MeshError("invalid_workload_claims");
    out.expires_at = *expires;
    for (const Json& item : (*parsed)["grants"]) {
        MeshGrant grant{item["action"].get<std::string>(), item["resource"].get<std::string>(), {}};
        for (const Json& key : fields::list(item, "keys")) grant.keys.push_back(key.get<std::string>());
        if (grant.keys.size() > kMaxKeys) throw MeshError("invalid_workload_claims");
        out.grants.push_back(std::move(grant));
    }
    if (!is_ed25519_public_key(out.public_key)) throw MeshError("invalid_workload_key");
    return out;
}

bool Caller::permits(const std::string& action, const std::string& resource, long long now_ms) const {
    if (auth_mode == "legacy-monitor") return action == "monitor";
    if (auth_mode != "cr-v1" || expires_at <= now_ms) return false;
    return std::any_of(grants.begin(), grants.end(), [&](const MeshGrant& grant) { return grant.action == action && grant.resource == resource; });
}

std::vector<std::string> Caller::vault_keys(const std::string& service, long long now_ms) const {
    const std::string resource = "service:" + service;
    std::vector<std::string> out;
    if (!permits("vault", resource, now_ms)) return out;
    for (const auto& grant : grants) {
        if (grant.action != "vault" || grant.resource != resource) continue;
        for (const auto& key : grant.keys) {
            if (std::find(out.begin(), out.end(), key) == out.end()) out.push_back(key);
        }
    }
    return out;
}

} // namespace excubitor::federation
