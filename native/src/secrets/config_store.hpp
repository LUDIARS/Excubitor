// Domain: secrets
// Read-only port of src/secrets/config-store.ts readConfig(): config.enc decrypted with the master
// secret (then the legacy one). Every failure reads as an empty config, as in Node, and leaves a
// warning. The settings page writes the file through secrets/settings.hpp.
#pragma once

#include "common/env.hpp"
#include "secrets/master_key.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::secrets {

using Json = lapilli::Json;

/** A larger config.enc is not read, so a larger one is not written either. */
inline constexpr std::size_t kMaxConfigBytes = 16u << 20;

class ServiceRuntimeConfigValidationError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** What became of config.enc. */
enum class ConfigState {
    missing,
    ok,
    /** Opened with the old guessable key: to be written again with the stored one. */
    legacy,
    /** No encrypted blob, or none of the keys opens it. */
    unreadable,
    /** The master key could not be loaded: the file is fine and must not be replaced. */
    locked,
};

class ConfigStore {
public:
    ConfigStore(const env::Reader& env, MasterKeys& keys);

    /** The decrypted document ({} when missing or unreadable). Read once. */
    const Json& value();
    ConfigState state();

    /** settings.domainRoot, normalized; nullopt when unset or invalid (invalid adds a warning). */
    std::optional<std::string> domain_root_override();
    /** getServiceRuntimeConfig(code). Throws ServiceRuntimeConfigValidationError like Node. */
    std::optional<Json> service_runtime_config(const std::string& code);
    /** getServiceMap()[code]. */
    std::optional<Json> service_infisical(const std::string& code);

    [[nodiscard]] const std::vector<std::string>& warnings() const { return warnings_; }

private:
    void load();

    const env::Reader& env_;
    MasterKeys& keys_;
    std::optional<Json> value_;
    ConfigState state_ = ConfigState::missing;
    std::vector<std::string> warnings_;
};

/** JavaScript truthiness of a JSON value (false, 0, "", null are falsy). */
bool js_truthy(const Json& value);

} // namespace excubitor::secrets
