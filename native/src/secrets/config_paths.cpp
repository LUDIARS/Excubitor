// Domain: secrets
#include "secrets/config_paths.hpp"

#include "common/node_path.hpp"

#include <lapilli/text.hpp>

namespace excubitor::secrets {

namespace {

std::string home_dir(const env::Reader& env) {
#ifdef _WIN32
    // os.homedir() on Windows: USERPROFILE, which is always set for a logged-on user.
    return env.get("USERPROFILE").value_or("");
#else
    return env::posix_homedir(env);
#endif
}

} // namespace

std::string excubitor_config_dir(const env::Reader& env) {
    std::string base;
    if (auto appdata = env.get("APPDATA")) {
        base = *appdata;
    } else if (auto xdg = env.get("XDG_CONFIG_HOME")) {
        base = *xdg;
    } else {
        base = node_path::join(home_dir(env), ".config");
    }
    return node_path::join(base, "Excubitor");
}

std::string config_path(const env::Reader& env) {
    if (auto override_path = env.get("EXCUBITOR_CONFIG_PATH"); override_path && !override_path->empty()) {
        return *override_path;
    }
    return node_path::join(excubitor_config_dir(env), "config.enc");
}

std::string master_key_dir(const env::Reader& env) {
    if (auto dir = env.get("EXCUBITOR_MASTER_KEY_DIR"); dir && !dir->empty()) return *dir;
    return excubitor_config_dir(env);
}

std::string vault_dir(const env::Reader& env) {
    if (auto dir = env.get("EXCUBITOR_VAULT_DIR")) {
        const std::string trimmed = lapilli::text::js_trim(*dir);
        if (!trimmed.empty()) return trimmed;
    }
    return node_path::dirname(config_path(env));
}

} // namespace excubitor::secrets
