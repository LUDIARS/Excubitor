// Domain: service-chain
// @spec サービスの作業チェーン / サービスへの口
// The entrance for other services (AIFormat protocol/service-transport.md): this service's place in Celeritas on this
// machine, named `excubitor`. It stays shut until it knows its own key, the keys of its callers and how to verify a
// `serviceAuth`, whose form is not settled yet.
#pragma once

#include <celeritas/node.hpp>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace excubitor::chain {

struct ServiceNodeOptions {
    /** Of this service. Secret. */
    celeritas::Identity identity{};
    /** The callers by the SHA-256 of their public key. A screen has no place here: its rows and names are not a service's. */
    std::map<std::string, std::string> callers{};
    /** Checks a request's `serviceAuth`. `subjectAuth` is refused before, as nothing here tells when a user's proof ended. */
    celeritas::Verifier verify{};
    std::vector<celeritas::Operation> operations{};
    /** Never with a credential. */
    std::function<void(const std::string&)> log{};
    /** The name on this machine; empty: `excubitor`. */
    std::string local_name{};
};

struct ServiceNode {
    /** Null: shut. */
    std::unique_ptr<celeritas::Node> node;
    /** Why it is shut. */
    std::string reason;
};
ServiceNode open_service_node(ServiceNodeOptions options);

} // namespace excubitor::chain
