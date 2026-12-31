// Domain: env-management-and-injection
#include "process/inject.hpp"
#include "common/runtime_env.hpp"
#include "process/public_env.hpp"
#include "process/startup_env.hpp"

#include "common/js_object.hpp"
#include "common/node_path.hpp"
#include "process/service_version.hpp"
#include "secrets/service_agent_token.hpp"
#include "vault/vault_inject.hpp"

#include <lapilli/text.hpp>

#include <stdexcept>

namespace excubitor::process {

namespace {

/** Object.assign / spread: existing keys keep their place, new ones go last. */
void assign(Json& target, const Json& source) {
    if (!source.is_object()) return;
    for (const auto& [key, value] : source.items()) target[key] = value;
}

std::string string_field(const Json& service, const char* key) {
    const auto found = service.find(key);
    return found != service.end() && found->is_string() ? found->get<std::string>() : std::string();
}

bool fixed_web_key(const std::string& name) {
    static const std::set<std::string> names{
        "DISPLAY_LABEL","HOST","PORT","LISTEN_HOST","LISTEN_PORT","APP_ENV","NODE_ENV","CERNERE_ENV",
        "PUBLIC_URL","BASE_URL","FRONTEND_URL","CERNERE_PUBLIC_URL","CERNERE_TRUSTED_PROXIES"};
    return names.contains(name);
}

Json runtime_config_env(const Json& service, const InjectContext& context) {
    Json env = Json::object();
    const auto config = context.config->service_runtime_config(service["code"].get<std::string>());
    if (config) env["EXCUBITOR_SERVICE_CONFIG_JSON"] = lapilli::json::stringify(*config);
    return env;
}

/** planRequiresSecret + resolveRequiresSecretEnv. */
Json requires_secret_env(const Json& service, const Json& vault_env) {
    Json from_vault = Json::object();
    const auto requests = service.find("requires_secret");
    if (requests == service.end() || requests->empty()) return from_vault;
    std::vector<std::string> remaining;
    for (const Json& request : *requests) {
        for (const Json& key_json : request["keys"]) {
            const std::string key = key_json.get<std::string>();
            const auto value = vault_env.find(key);
            if (value != vault_env.end() && value->is_string()
                && !lapilli::text::js_trim(value->get_ref<const std::string&>()).empty()) {
                from_vault[key] = *value;
            } else {
                remaining.push_back(key);
            }
        }
    }
    if (remaining.empty()) return from_vault;
    std::string listed;
    for (const std::string& key : remaining) listed += (listed.empty() ? "" : ", ") + key;
    throw std::runtime_error("service " + service["code"].get<std::string>()
                             + " missing required Vault bindings or values: " + listed);
}

bool legacy_inject_configured(const Json& service, const InjectContext& context) {
    std::optional<Json> infisical = context.config->service_infisical(service["code"].get<std::string>());
    if (!infisical) {
        const auto catalog = service.find("infisical");
        if (catalog != service.end()) infisical = *catalog;
    }
    if (!infisical || !infisical->is_object()) return false;
    const auto inject = infisical->find("inject");
    return inject != infisical->end() && secrets::js_truthy(*inject);
}

Json secret_agent_env(const Json& service, const InjectContext& context) {
    Json env = Json::object();
    const std::string code = service["code"].get<std::string>();
    if (code == "excubitor" || code.rfind("excubitor-", 0) == 0 || string_field(service, "project_code") == "Ex") return env;
    if (!secrets::is_service_code(code)) return env;
    try {
        env["EXCUBITOR_AGENT_TOKEN"] = secrets::service_agent_token(code, context.master_keys->current());
    } catch (const std::exception& error) {
        // Without the master key the service falls back to the legacy shared token file.
        if (context.warnings != nullptr) {
            context.warnings->push_back("service secret-agent token unavailable: " + code + ": " + error.what());
        }
    }
    return env;
}

} // namespace

std::string vestigium_logs_dir(const Json& service, const env::Reader& env, const std::string& cwd) {
    const std::string log_path = string_field(service, "log_path");
    if (!log_path.empty()) return node_path::dirname(log_path);
    if (auto configured = env.get("VESTIGIUM_LOGS_DIR")) {
        const std::string trimmed = lapilli::text::js_trim(*configured);
        if (!trimmed.empty()) return node_path::resolve(cwd, trimmed);
    }
    return node_path::resolve(node_path::resolve(cwd, ".."), "logs");
}

EnvRequirements env_requirements(const Json& service, const std::optional<Json>& infisical, const Json& provided) {
    const std::string code = string_field(service, "code");
    EnvRequirements needs;
    needs.keys=required_env_keys(service,infisical);
    if (const auto static_env = service.find("env"); static_env!=service.end()) {
        for (const auto& [name,value]:static_env->items()) {
            if (fixed_web_key(name)) needs.fixed[name]=value;
            else if (is_vault_only_name(name)) needs.keys.push_back(name);
        }
    }
    const auto policies=service.value("ephemeral_env",Json::object());
    needs.bootstrap=code=="cernere" || string_field(service,"project_code")=="Cr";
    if (needs.bootstrap && string_field(service,"runtime")=="native" && needs.keys.empty())
        throw StartupEnvError("service "+code+" requires a Vault key manifest");
    for (const auto& name:needs.keys) {
        if (policies.contains(name) && (fixed_web_key(name) || is_vault_only_name(name)))
            throw std::runtime_error("invalid ephemeral key policy");
        if (policies.contains(name) || runtime_env::reserved(name)) needs.ephemeral.insert(name);
        if (needs.ephemeral.contains(name) || needs.fixed.contains(name)) continue;
        const auto found=public_value(service,provided,name);
        if (found.state==PublicValue::State::usable) needs.defaults[name]=found.value;
        else if (found.state==PublicValue::State::refused) needs.refused.insert(name);
    }
    return needs;
}

Json resolve_inject_env(const Json& service, const InjectContext& context) {
    if (context.config == nullptr || context.master_keys == nullptr || context.vault == nullptr) {
        throw std::logic_error("InjectContext is incomplete");
    }
    const std::string code = service["code"].get<std::string>();
    const auto static_env = service.find("env");
    const Json runtime_config = runtime_config_env(service, context);

    auto infisical=context.config->service_infisical(code);
    if (!infisical && service.contains("infisical")) infisical=service.at("infisical");
    const auto needs=env_requirements(service,infisical,provided_env(context.global_env,context.topology));
    const auto& [keys,fixed,defaults,refused,ephemeral,bootstrap]=needs;
    const auto policies=service.value("ephemeral_env",Json::object());
    std::set<std::string> skip=ephemeral;
    for (const auto& [name,value]:fixed.items()) skip.insert(name);
    Json supplied=Json::object();
    if (context.runtime_env) {
        const std::set<std::string> allowed(keys.begin(),keys.end());
        for (const auto& [name,value]:context.runtime_env->items()) {
            if (!allowed.contains(name) || fixed_web_key(name) || runtime_env::authority(name) ||
                (code=="concordia" && name=="CONCORDIA_MODE") ||
                !runtime_env::injectable(name) || !value.is_string() ||
                (ephemeral.contains(name) && !policies.contains(name)) ||
                (bootstrap && !policies.contains(name))) throw std::runtime_error("runtime injection denied");
            const auto& text=value.get_ref<const std::string&>();
            if (text.find('\0')!=text.npos) throw std::runtime_error("runtime injection denied");
            if (lapilli::text::js_trim(text).empty()) continue;
            supplied[name]=value;
            skip.insert(name);
        }
    }
    Json vault_env = vault::resolve_vault_env(code, *context.vault, bootstrap ? nullptr : context.peer_source,
                                             service.value("vault_cache_fallback", true),skip,ephemeral);
    assign(vault_env,supplied);
    for (const auto& name:keys) {
        if (is_vault_only_name(name) && lapilli::text::js_trim(string_field(vault_env,name.c_str())).empty())
            throw StartupEnvError("service "+code+" missing required env: "+name);
    }
    // The parent's environment never satisfies a required key; a catalog or provided value only when it is public.
    const Json requires_secret = requires_secret_env(service, vault_env);
    for (const auto& name:keys) if (fixed.contains(name)) vault_env[name]=fixed.at(name);
    const bool nothing_bound=vault_env.empty();
    for (const auto& [name,value]:defaults.items()) if (!vault_env.contains(name)) vault_env[name]=value;
    assert_startup_env(service,infisical,[&](const std::string& name)->std::optional<std::string>{
        const auto it=vault_env.find(name);
        if (it==vault_env.end() || !it->is_string()) return std::nullopt;
        const auto& text=it->get_ref<const std::string&>();
        if (text.find('\0')!=text.npos || lapilli::text::js_trim(text).empty()) return std::nullopt;
        return text;
    });
    if (legacy_inject_configured(service, context) && nothing_bound) {
        throw std::runtime_error("service " + code + " requires Vault bindings before legacy inject can be retired");
    }

    Json env = Json::object();
    env["LUDIARS_ROOT"] = context.ars_root;
    env["VESTIGIUM_LOGS_DIR"] = vestigium_logs_dir(service, *context.env, context.cwd);
    assign(env, context.global_env);
    assign(env, context.topology);
    if (static_env != service.end()) assign(env, *static_env);
    assign(env, runtime_config);
    for (auto it=env.begin(); it!=env.end();) {
        if (runtime_env::reserved(it.key()) || ephemeral.contains(it.key()) || is_vault_only_name(it.key())) it=env.erase(it);
        else ++it;
    }
    assign(env, requires_secret);
    assign(env, vault_env);
    assign(env, fixed);
    assign(env, secret_agent_env(service, context));
    const std::string version = service_runtime_version(service);
    env["EXCUBITOR_SERVICE_VERSION"] = version;
    env["VITE_EXCUBITOR_SERVICE_VERSION"] = version;
    js::order_keys(env);
    return env;
}

} // namespace excubitor::process
