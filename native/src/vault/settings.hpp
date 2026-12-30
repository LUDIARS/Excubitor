#pragma once
#include "vault/vault.hpp"
#include <functional>

namespace excubitor::vault {
// Used only under the supervisor's existing exclusive Vault writer lock.
struct SettingsView {
    Json public_values;
    std::function<Json(const std::string&)> metadata;
    std::function<void(const std::string&,const std::string&,long long)> save_secret;
};
Json with_settings(Vault&,const std::string&,const std::function<Json(SettingsView&)>&);
}
