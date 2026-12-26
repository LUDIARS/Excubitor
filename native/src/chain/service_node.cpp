// Domain: service-chain
#include "chain/service_node.hpp"

#include <optional>
#include <utility>

namespace excubitor::chain {
namespace {

/** The names the screens' chains are kept under (HttpChains). */
bool is_screen(const std::string& service) { return service == "browser" || service == "browser-guest"; }

} // namespace

ServiceNode open_service_node(ServiceNodeOptions options) {
    std::erase_if(options.callers, [](const auto& caller) { return is_screen(caller.second); });
    if (options.identity.certificate_pem.empty() || options.identity.private_key_pem.empty()) return {nullptr, "this service has no key"};
    if (options.callers.empty()) return {nullptr, "no caller's key is registered"};
    if (!options.verify) return {nullptr, "nothing verifies serviceAuth"};

    celeritas::NodeOptions node;
    node.service = "excubitor";
    node.local_name = std::move(options.local_name);
    node.identity = std::move(options.identity);
    node.peer_check = [callers = std::move(options.callers)](const celeritas::PeerKey& key) -> std::optional<std::string> {
        const auto found = callers.find(key.sha256);
        return found == callers.end() ? std::nullopt : std::optional(found->second);
    };
    node.verify = [verify = std::move(options.verify)](const celeritas::Credentials& credentials) -> std::optional<celeritas::Caller> {
        return credentials.subject_auth.empty() ? verify(credentials) : std::nullopt;
    };
    node.operations = std::move(options.operations);
    node.log = std::move(options.log);
    auto started = celeritas::Node::start(std::move(node));
    std::string reason = started.node ? std::string() : std::string(celeritas::to_string(started.error)) + ": " + started.detail;
    return {std::move(started.node), std::move(reason)};
}

} // namespace excubitor::chain
