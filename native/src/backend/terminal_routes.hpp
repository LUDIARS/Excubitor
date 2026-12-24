// Domain: http-api
// The terminal page (src/terminal/router.ts): SSH connections and one command at a time, for a page of Excubitor on this machine
// only (a loopback Host, that page's Origin and the header x-excubitor-terminal: 1).
//   GET    /api/v1/terminal/profiles          PUT | DELETE /api/v1/terminal/profiles/:id
//   POST   /api/v1/terminal/profiles/:id/import-vault | exec
//   POST   /api/v1/terminal/inspect
#pragma once

#include "backend/api_router.hpp"
#include "terminal/credentials.hpp"

#include <functional>
#include <memory>
#include <string>

namespace excubitor::backend {

struct TerminalRoutesDeps {
    /** Where vault.json is. */
    std::string vault_dir;
    /** The environment Vault, read by an import only. */
    vault::SharedVault* environment = nullptr;
    /** Unset: a Vault of its own under vault_dir. */
    std::shared_ptr<vault::SharedVault> credentials;
    terminal::Resolver resolver = terminal::system_addresses;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    /** excubitor.terminal; never a command, its output or a credential. */
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

void add_terminal_routes(ApiRouter& router, TerminalRoutesDeps deps);

/** isLocalTerminalRequest */
bool is_local_terminal_request(const LocalRequest& request);

} // namespace excubitor::backend
