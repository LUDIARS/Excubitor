// Domain: local-control
#include "supervisor/service_env.hpp"

#include "catalog/roots.hpp"
#include "common/json_fields.hpp"
#include "common/local_redis.hpp"
#include "process/inject.hpp"
#include "process/public_env.hpp"
#include "process/topology.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/config_store.hpp"
#include "supervisor/settings.hpp"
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

Json ServiceEnv::resolve(const Json& service, const Json* runtime) const {
    if (service.value("code", "") == local_redis::code) return Json::object();
    secrets::MasterKeys keys(env_);
    secrets::ConfigStore config(env_, keys);
    vault::Vault shared(secrets::vault_dir(env_));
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
    context.warnings = &warnings;
    const vault::PeerSource source = peer_source(keys);
    if (peer_fetch_) context.peer_source = &source;
    context.runtime_env = runtime;
    Json configured = service;
#ifdef __linux__
    if (env_.get("EXCUBITOR_SETTINGS") == "1" && service.value("runtime", "") == "native") configured = settings::applied(service, config, shared);
#endif
    Json resolved = process::resolve_inject_env(configured, context);
    for (const auto& warning : warnings) log_(40, warning, Json::object());
    return resolved;
}

vault::PeerSource ServiceEnv::peer_source(secrets::MasterKeys& keys) const {
    vault::PeerSource source;
    source.fetch = [this, &keys](const std::string& id, const std::string& code) { return peer_fetch_(keys, id, code); };
    source.notice = [this](const char* event, const std::string& code, std::int64_t fetched) {
        log_(40, event, Json{{"code", code}, {"fetched_at", fetched}});
    };
#ifndef __linux__
    if (peer_source_) {
        source.elsewhere = [this](const std::string& id, const std::string& code, bool fallback) {
            vault::SharedVault own(secrets::vault_dir(env_));
            return peer_source_(own, code, fallback, id).env;
        };
    }
#endif
    return source;
}

Json ServiceEnv::vault_values(const Json& service) const {
    secrets::MasterKeys keys(env_);
    vault::Vault shared(secrets::vault_dir(env_));
    const vault::PeerSource source = peer_source(keys);
    return vault::resolve_vault_env(fields::text_or_empty(service, "code"), shared, peer_fetch_ ? &source : nullptr,
                                    fields::boolean(service, "vault_cache_fallback").value_or(true));
}

Json ServiceEnv::provided() const {
    std::lock_guard lock(mutex_);
    return process::provided_env(global_env_, topology_);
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
