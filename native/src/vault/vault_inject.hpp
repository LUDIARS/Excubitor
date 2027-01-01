// Domain: secrets
#pragma once
#include "vault/vault.hpp"
#include <functional>
#include <stdexcept>

namespace excubitor::vault {

class MissingValuesError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** What a head office gave, or what it gave last. */
struct SourcedEnv {
    Json env = Json::object();
    bool from_cache = false;
};
/** The values from the node `peer_id`; `cache_allowed` is the catalog's vault_cache_fallback. Throws when the service must not start. */
using VaultSource = std::function<SourcedEnv(SharedVault& vault, const std::string& code, bool cache_allowed, const std::string& peer_id)>;

enum class Verdict { approved, unbound, outage, revoked, invalid };
struct PeerReply {
    Verdict verdict = Verdict::invalid;
    Json body;
};
struct PeerSource {
    std::function<PeerReply(const std::string&,const std::string&)> fetch;
    std::function<void(const char*,const std::string&,std::int64_t)> notice;
    // Set elsewhere than on Linux: it asks and keeps the cache itself (vault/vault_source.hpp), and the two above are not used.
    std::function<Json(const std::string& peer_id, const std::string& code, bool fallback)> elsewhere = {};
};

// No implicit authority for offline readers, including dump.
Json resolve_vault_env(const std::string& code, Vault& vault,
                       const PeerSource* source = nullptr, bool fallback = true,
                       const std::set<std::string>& skip = {}, const std::set<std::string>& ephemeral = {});
} // namespace excubitor::vault
