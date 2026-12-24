// Domain: secrets
#include "secrets/config_store.hpp"

#include "secrets/config_paths.hpp"
#include "secrets/domain_root.hpp"
#include "secrets/encrypted_blob.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <regex>

namespace excubitor::secrets {

namespace {

constexpr std::size_t kMaxConfigBytes = 16u << 20;

const Json* own_object_member(const Json& object, const char* key) {
    if (!object.is_object()) return nullptr;
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &*found;
}

const Json* own_object_member(const Json& object, const std::string& key) {
    return own_object_member(object, key.c_str());
}

} // namespace

bool js_truthy(const Json& value) {
    if (value.is_null()) return false;
    if (value.is_boolean()) return value.get<bool>();
    if (value.is_number()) {
        const double number = lapilli::json::js_number_value(value);
        return number != 0.0 && number == number;
    }
    if (value.is_string()) return !value.get_ref<const std::string&>().empty();
    return true;
}

ConfigStore::ConfigStore(const env::Reader& env, MasterKeys& keys) : env_(env), keys_(keys) {}

const Json& ConfigStore::value() {
    if (!value_) load();
    return *value_;
}

ConfigState ConfigStore::state() {
    value();
    return state_;
}

void ConfigStore::load() {
    value_ = Json::object();
    const std::string path = config_path(env_);
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxConfigBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return;
    state_ = ConfigState::unreadable;
    if (read.status != lapilli::fs::ReadStatus::ok) {
        warnings_.push_back("config decrypt failed: " + read.error);
        return;
    }
    const auto blob = lapilli::json::try_parse(lapilli::text::sanitize_utf8(read.bytes));
    if (!blob) {
        warnings_.push_back("config decrypt failed: config.enc is not JSON");
        return;
    }
    if (!is_encrypted_blob(*blob)) {
        warnings_.push_back("config file is not an encrypted blob - ignoring");
        return;
    }
    const std::string* secret = nullptr;
    try {
        secret = &keys_.current();
    } catch (const std::exception& error) {
        warnings_.push_back(std::string("master key unavailable - config.enc is read-only: ") + error.what());
        state_ = ConfigState::locked;
        return;
    }
    if (auto opened = open_encrypted_blob(*blob, *secret)) {
        value_ = std::move(*opened);
        state_ = ConfigState::ok;
        return;
    }
    for (const std::string& legacy : keys_.legacy()) {
        if (auto opened = open_encrypted_blob(*blob, legacy)) {
            value_ = std::move(*opened);
            state_ = ConfigState::legacy;
            return;
        }
    }
    warnings_.push_back("config decrypt failed (master key changed?) - treating as empty");
}

std::optional<std::string> ConfigStore::domain_root_override() {
    const Json* settings = own_object_member(value(), "settings");
    const Json* raw = settings == nullptr ? nullptr : own_object_member(*settings, "domainRoot");
    if (raw == nullptr || !js_truthy(*raw)) return std::nullopt;
    if (!raw->is_string()) {
        warnings_.push_back("stored domain root is invalid - ignoring");
        return std::nullopt;
    }
    try {
        return normalize_domain_root(raw->get<std::string>());
    } catch (const std::invalid_argument& error) {
        warnings_.push_back(std::string("stored domain root is invalid - ignoring: ") + error.what());
        return std::nullopt;
    }
}

std::optional<Json> ConfigStore::service_runtime_config(const std::string& code) {
    static const std::regex kServiceCode("^[a-z][a-z0-9-]*$");
    if (!std::regex_match(code, kServiceCode)) {
        throw ServiceRuntimeConfigValidationError(
            "service code must contain lowercase letters, digits, and hyphens only");
    }
    const Json* configs = own_object_member(value(), "serviceRuntimeConfigs");
    const Json* configured = configs == nullptr ? nullptr : own_object_member(*configs, code);
    if (configured == nullptr) return std::nullopt;
    if (!configured->is_object()) throw ServiceRuntimeConfigValidationError("runtime config must be a JSON object");
    return *configured;
}

std::optional<Json> ConfigStore::service_infisical(const std::string& code) {
    const Json* services = own_object_member(value(), "services");
    const Json* entry = services == nullptr ? nullptr : own_object_member(*services, code);
    if (entry == nullptr || entry->is_null()) return std::nullopt;
    return *entry;
}

} // namespace excubitor::secrets
