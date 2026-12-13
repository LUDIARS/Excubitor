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

Json resolve_vault_env(const std::string& code, Vault& vault) {
    if (auto local = vault.env_for(code)) {
        if (!local->missing.empty()) {
            throw std::runtime_error("service " + code + " uses Vault values that are not set: " + joined(local->missing));
        }
        return local->env;
    }
    if (!vault.source_peer_id()) return Json::object();
    throw std::runtime_error("vault_source_peer_not_supported_by_native");
}

} // namespace excubitor::vault
