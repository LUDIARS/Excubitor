// Domain: mcp-server
// The tools the remote MCP server offers (src/remote-mcp/tools.ts, service-view.ts, downstream.ts, audit-log.ts). Each call goes: scope, rate limit, allow
// list, for a restart the confirmation, then Excubitor or Concordia on this machine, then the audit log. The caller's token goes nowhere.
//
// What spec/plan/duet-ops-requirements.md (2) asks of the C++ version and Node does not have: two reading tools more (ex_overview, ex_recent_problems), no
// ex_stop_service, and a tool that would always be refused by the config is not offered. Without allowed_services and spawn templates
// everything offered only reads.
#pragma once

#include "mcp/protocol.hpp"
#include "remote_mcp/config.hpp"
#include "remote_mcp/pending.hpp"

#include <lapilli/http/client.hpp>

#include <functional>
#include <string>
#include <vector>

namespace excubitor::remote_mcp {

/** One audit line's fields: event, outcome (ok / denied / error / pending_confirmation), and what belongs to them; never a token or a prompt. */
using AuditLog = std::function<void(const Json& event)>;

struct ToolDeps {
    const Config* config = nullptr;
    ConfirmTokens* confirms = nullptr;
    RateLimiter* limiter = nullptr;
    AuditLog audit;
    /** To Excubitor and Concordia. */
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
};

class RemoteTools final : public mcp::ToolHost {
public:
    RemoteTools(ToolDeps deps, std::string subject, std::vector<std::string> scopes);

    [[nodiscard]] Json info() const override;
    [[nodiscard]] Json list() const override;
    [[nodiscard]] Json call(const std::string& name, const Json* arguments, const std::atomic<bool>* cancel) const override;

private:
    ToolDeps deps_;
    std::string subject_;
    std::vector<std::string> scopes_;
};

} // namespace excubitor::remote_mcp
