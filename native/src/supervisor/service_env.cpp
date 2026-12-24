// Domain: local-control
#include "supervisor/service_env.hpp"

#include "catalog/roots.hpp"
#include "common/json_fields.hpp"
#include "process/inject.hpp"
#include "process/topology.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/config_store.hpp"
#include "secrets/master_key.hpp"
#include "vault/vault.hpp"

#include <vector>

namespace excubitor::supervisor {

ServiceEnv::ServiceEnv(const env::Reader& env, std::string root_dir, Log log)
    : env_(env), root_dir_(std::move(root_dir)), log_(std::move(log)) {}

void ServiceEnv::use_catalog(const Json& catalog) {
    std::vector<std::string> warnings;
    Json topology = process::topology_from_catalog(catalog, env_, warnings);
    for (const auto& warning : warnings) log_(40, warning, Json::object());
    Json global_env = Json::object();
    if (const Json* global = fields::member(catalog, "global")) {
        if (const Json* values = fields::member(*global, "env"); values != nullptr && values->is_object()) global_env = *values;
    }
    std::lock_guard lock(mutex_);
    topology_ = std::move(topology);
    global_env_ = std::move(global_env);
}

Json ServiceEnv::resolve(const Json& service) const {
    secrets::MasterKeys keys(env_);
    secrets::ConfigStore config(env_, keys);
    vault::SharedVault shared(secrets::vault_dir(env_));
    std::vector<std::string> warnings;
    process::InjectContext context;
    context.env = &env_;
    context.cwd = root_dir_;
    context.ars_root = catalog::ars_root(env_, root_dir_);
    {
        std::lock_guard lock(mutex_);
        context.global_env = global_env_;
        context.topology = topology_;
    }
    context.config = &config;
    context.master_keys = &keys;
    context.vault = &shared;
    context.vault_source = vault_source_;
    context.warnings = &warnings;
    Json resolved = process::resolve_inject_env(service, context);
    for (const auto& warning : warnings) log_(40, warning, Json::object());
    return resolved;
}

std::optional<Json> ServiceEnv::infisical(const Json& service) const {
    try {
        secrets::MasterKeys keys(env_);
        secrets::ConfigStore config(env_, keys);
        if (const auto code = fields::text(service, "code")) {
            if (auto mapped = config.service_infisical(*code)) return mapped;
        }
    } catch (const std::exception& error) {
        log_(40, "config store unreadable for the service map", Json{{"err", error.what()}});
    }
    const Json* own = fields::member(service, "infisical");
    if (own == nullptr || !own->is_object()) return std::nullopt;
    return *own;
}

} // namespace excubitor::supervisor
