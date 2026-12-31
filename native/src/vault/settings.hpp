// Domain: secrets
#pragma once
#include "vault/vault.hpp"
#include <functional>

namespace excubitor::vault {
// Used only under the supervisor's existing exclusive Vault writer lock.
struct SettingsView {
    Json public_values;
    bool local_writer;
    std::function<Json(const std::string&)> metadata;
    std::function<void(const std::string&,const std::string&,long long)> save_secret;
};
// No arbitrary key, value, target or general writer capability.
void bind_concordia_mode(Vault&,const std::function<void()>& revalidate);
Json with_settings(Vault&,const std::string&,const std::function<Json(SettingsView&)>&);
}
