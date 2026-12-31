// Domain: local-control
#pragma once
#include "db/sqlite.hpp"
#include "secrets/master_key.hpp"
#include "vault/vault_inject.hpp"

namespace excubitor::supervisor {
vault::PeerReply fetch_peer_env(db::Database&, const env::Reader&, secrets::MasterKeys&,
                                const std::string& id, const std::string& code);
}
