// Domain: env-management-and-injection
#include "process/startup_env.hpp"

#include <set>

namespace excubitor::process {
namespace {

std::string trim(const std::string& text) {
    const char* space = " \t\r\n\f\v";
    const std::size_t begin = text.find_first_not_of(space);
    if (begin == std::string::npos) return {};
    return text.substr(begin, text.find_last_not_of(space) - begin + 1);
}

void add_strings(std::vector<std::string>& out, const lapilli::Json& object, const char* key) {
    if (!object.is_object()) return;
    const auto found = object.find(key);
    if (found == object.end() || !found->is_array()) return;
    for (const auto& value : *found) {
        if (value.is_string()) out.push_back(value.get<std::string>());
    }
}

} // namespace

std::vector<std::string> required_env_keys(const lapilli::Json& service, const std::optional<lapilli::Json>& infisical) {
    std::vector<std::string> raw;
    add_strings(raw, service, "required_env");
    if (const auto tokens = service.find("ephemeral_env"); tokens != service.end())
        for (const auto& [name, policy] : tokens->items()) raw.push_back(name);
    if (infisical) add_strings(raw, *infisical, "required_env");
    const auto secrets = service.find("requires_secret");
    if (secrets != service.end() && secrets->is_array()) {
        for (const auto& requirement : *secrets) add_strings(raw, requirement, "keys");
    }
    const auto credentials = service.find("cernere_launch_credentials");
    if (credentials != service.end() && credentials->is_object()) {
        for (const char* key : {"issuer_client_id_env", "issuer_client_secret_env"}) {
            const auto value = credentials->find(key);
            if (value != credentials->end() && value->is_string()) raw.push_back(value->get<std::string>());
        }
    }
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (const std::string& entry : raw) {
        const std::string key = trim(entry);
        if (key.empty() || !seen.insert(key).second) continue;
        out.push_back(key);
    }
    return out;
}

std::vector<std::string> missing_env_keys(const std::vector<std::string>& required,
                                          const std::function<std::optional<std::string>(const std::string&)>& env) {
    std::vector<std::string> missing;
    for (const std::string& key : required) {
        const auto value = env(key);
        if (!value || trim(*value).empty()) missing.push_back(key);
    }
    return missing;
}

void assert_startup_env(const lapilli::Json& service, const std::optional<lapilli::Json>& infisical,
                        const std::function<std::optional<std::string>(const std::string&)>& env) {
    const auto missing = missing_env_keys(required_env_keys(service, infisical), env);
    if (missing.empty()) return;
    std::string list;
    for (const std::string& key : missing) {
        if (!list.empty()) list += ", ";
        list += key;
    }
    const auto code = service.find("code");
    throw StartupEnvError("service " + (code != service.end() && code->is_string() ? code->get<std::string>() : std::string()) +
                          " missing required env: " + list);
}

} // namespace excubitor::process
