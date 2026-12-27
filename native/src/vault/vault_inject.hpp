#pragma once
#include "vault/vault.hpp"
#include <functional>

namespace excubitor::vault {

enum class Verdict { approved, unbound, outage, revoked, invalid };
struct PeerReply {
    Verdict verdict = Verdict::invalid;
    Json body;
};
struct PeerSource {
    std::function<PeerReply(const std::string&,const std::string&)> fetch;
    std::function<void(const char*,const std::string&,std::int64_t)> notice;
};

// No implicit authority for offline readers, including dump.
Json resolve_vault_env(const std::string& code, Vault& vault,
                       const PeerSource* source = nullptr, bool fallback = true);
} // namespace excubitor::vault
