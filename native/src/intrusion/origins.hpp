// Domain: intrusion
// @spec Existing public origin adoption
// Which origins the gateway may lead to (src/intrusion/origin-policy.ts, origin-adoption.ts, origin-approvals.ts). A route goes to a
// port its catalog service has; any other origin, this Excubitor's own page among them, only when a tunnel already led there and
// that was proven once. The proof is kept, and any later change of the route or the tunnel's rule stops the start.
#pragma once

#include "intrusion/tunnel_rules.hpp"

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::intrusion {

/** The gateway's keys of the routes to this Excubitor's own page. Throws when a route may not go where it goes. */
std::set<std::string> validate_origin_targets(const Json& catalog, const Config& config, int gateway_port);

/** SHA-256 of a tunnel's rule and the general options, whatever the order of their keys. */
std::string public_rule_hash(const Json& rule, const Json& config);

struct OriginApproval {
    std::string fingerprint;
    /** The rule as it was, as it leads to the gateway, and both closed. */
    std::vector<std::string> hashes;
};

/** data/intrusion-origin-approvals.json. An approval is never changed; a file that cannot be read stops the start. */
class OriginApprovals {
public:
    explicit OriginApprovals(std::string path) : path_(std::move(path)) {}
    [[nodiscard]] std::optional<OriginApproval> get(const std::string& key) const;
    void save(const std::string& key, const OriginApproval& approval) const;

private:
    [[nodiscard]] Json read() const;
    std::string path_;
};

/** Every route that takes over an existing origin; `record_new` false: none is approved now. Changes nothing at Cloudflare. Throws. */
void verify_existing_origins(const TunnelControl& api, const Config& config, int port, const OriginApprovals& approvals,
                             const std::set<std::string>& management_keys, bool record_new = true);

} // namespace excubitor::intrusion
