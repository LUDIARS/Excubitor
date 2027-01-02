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
// Only an already private, exclusively bound local override. No change
// to bindings, visibility, project documents, peer configuration or cache.
void replace_private_override(Vault&,const std::string& code,const std::string& name,
                              const std::string& source,const std::string& value,long long revision,
                              const std::function<void()>& consume,const std::function<void()>& revalidate);
Json with_settings(Vault&,const std::string&,const std::function<Json(SettingsView&)>&);
}
