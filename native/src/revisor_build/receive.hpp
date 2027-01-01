// Domain: federation
// @spec Revisor の OS 別ビルド依頼
// The site that builds: another site's request is checked and its files put in place, whichever way it came
// (src/revisor-build/mesh-routes.ts).
#pragma once

#include "operations/accept.hpp"
#include "revisor_build/build_request.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

namespace excubitor {
class TempFolder;
}

namespace excubitor::revisor_build {

struct ReceiveDeps {
    const env::Reader* env = nullptr;
    std::function<std::shared_ptr<const Json>()> catalog;
    operations::AcceptDeps accept;
    bool is_mac = false;
    std::string arch;
};

/** A request that can go into the queue. Its folder goes with this object, unless the queue has it. */
struct ReceivedBuild {
    operations::Prepared prepared;
    operations::Requester requester;
    std::shared_ptr<TempFolder> folder;

    /** Once it is in the queue: the folder stays when this very one is built from. */
    void keep(operations::OperationStore& store) const;
};

/**
 * `payload`: {"request", "digest", "files"}. The record when the same request is here already. The caller's right to ask for
 * builds was checked; `requester.build` is set here.
 */
std::variant<operations::Record, ReceivedBuild, operations::Rejection> receive_build(const Json& payload, operations::Requester requester, const ReceiveDeps& deps);

/** What became of a request of `peer_id`. */
struct BuildReport {
    Json operation;
    /** Set when there is a result in it. */
    std::optional<std::string> directory;
};
std::variant<BuildReport, operations::Rejection> report_build(const std::string& operation_id, const std::string& peer_id, operations::OperationStore& store);

} // namespace excubitor::revisor_build
