// Domain: secrets
#include "vault/vault_inject.hpp"

#include <stdexcept>

namespace excubitor::vault {

namespace {

std::string joined(const std::vector<std::string>& names) {
    std::string out;
    for (const std::string& name : names) {
        if (!out.empty()) out += ", ";
        out += name;
    }
    return out;
}

} // namespace

VaultLookup look_up(const std::string& code, Vault& vault) {
    if (auto local = vault.env_for(code)) {
        if (!local->missing.empty()) {
            throw MissingValuesError("service " + code + " uses Vault values that are not set: " + joined(local->missing));
        }
        return {std::move(local->env), std::nullopt};
    }
    return {Json::object(), vault.source_peer_id()};
}

Json resolve_vault_env(const std::string& code, bool cache_allowed, SharedVault& vault, const VaultSource& source) {
    VaultLookup found = vault.with([&code](Vault& own) { return look_up(code, own); });
    if (!found.source_peer_id) return std::move(found.env);
    if (!source) throw std::runtime_error("vault_source_not_available_here");
    return source(vault, code, cache_allowed, *found.source_peer_id).env;
}

} // namespace excubitor::vault
