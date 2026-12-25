// Domain: env-management-and-injection
#include "process/inject.hpp"

#include "common/js_object.hpp"
#include "common/json_fields.hpp"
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
    throw vault::MissingValuesError("service " + service["code"].get<std::string>()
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

Json resolve_inject_env(const Json& service, const InjectContext& context) {
    if (context.config == nullptr || context.master_keys == nullptr || context.vault == nullptr) {
        throw std::logic_error("InjectContext is incomplete");
    }
    const std::string code = service["code"].get<std::string>();
    const auto static_env = service.find("env");
    const Json runtime_config = runtime_config_env(service, context);

    Json vault_env = vault::resolve_vault_env(code, fields::boolean(service, "vault_cache_fallback").value_or(true), *context.vault, context.vault_source);
    if (legacy_inject_configured(service, context) && vault_env.empty()) {
        throw vault::MissingValuesError("service " + code + " requires Vault bindings before legacy inject can be retired");
    }
    const Json requires_secret = requires_secret_env(service, vault_env);

    Json env = Json::object();
    env["LUDIARS_ROOT"] = context.ars_root;
    env["VESTIGIUM_LOGS_DIR"] = vestigium_logs_dir(service, *context.env, context.cwd);
    assign(env, context.global_env);
    assign(env, context.topology);
    if (static_env != service.end()) assign(env, *static_env);
    assign(env, runtime_config);
    assign(env, requires_secret);
    assign(env, vault_env);
    assign(env, secret_agent_env(service, context));
    const std::string version = service_runtime_version(service);
    env["EXCUBITOR_SERVICE_VERSION"] = version;
    env["VITE_EXCUBITOR_SERVICE_VERSION"] = version;
    js::order_keys(env);
    return env;
}

} // namespace excubitor::process
