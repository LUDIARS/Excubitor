// Domain: secrets
// Read-only port of src/secrets/config-store.ts readConfig(): config.enc decrypted with the master
// secret (then the legacy one). Every failure reads as an empty config, as in Node, and leaves a
// warning; the native code never re-encrypts or writes the file.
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

class ServiceRuntimeConfigValidationError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class ConfigStore {
public:
    ConfigStore(const env::Reader& env, MasterKeys& keys);

    /** The decrypted document ({} when missing or unreadable). Read once. */
    const Json& value();
    /** True when the blob only opened with the legacy secret (Node would re-encrypt it). */
    bool opened_with_legacy_key();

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
    bool legacy_ = false;
    std::vector<std::string> warnings_;
};

/** JavaScript truthiness of a JSON value (false, 0, "", null are falsy). */
bool js_truthy(const Json& value);

} // namespace excubitor::secrets
