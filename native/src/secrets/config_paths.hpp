// Domain: secrets
// Where the Node version keeps its per-user files (src/secrets/config-dir.ts, config-store.ts
// configPath, master-key.ts masterKeyDir, vault/vault-store.ts vaultDir). The same variables with
// the same precedence; `??` keeps an empty-but-set variable, `||` and trim() are copied where Node
// uses them.
#pragma once

#include "common/env.hpp"

#include <string>

namespace excubitor::secrets {

/** os.homedir() */
std::string home_dir(const env::Reader& env);
/** APPDATA ?? XDG_CONFIG_HOME ?? ~/.config, then /Excubitor. */
std::string excubitor_config_dir(const env::Reader& env);
/** EXCUBITOR_CONFIG_PATH (non-empty) or <config dir>/config.enc. */
std::string config_path(const env::Reader& env);
/** EXCUBITOR_MASTER_KEY_DIR (non-empty) or the config dir. */
std::string master_key_dir(const env::Reader& env);
/** EXCUBITOR_VAULT_DIR (trimmed, non-empty) or dirname(config_path). */
std::string vault_dir(const env::Reader& env);

} // namespace excubitor::secrets
