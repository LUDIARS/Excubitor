// Domain: env-management-and-injection
// resolveInjectEnv (src/process/inject.ts): the environment Excubitor gives a service it starts,
// later sources winning:
//   LUDIARS_ROOT < VESTIGIUM_LOGS_DIR < catalog global.env < topology < service env:
//   < EXCUBITOR_SERVICE_CONFIG_JSON (config.enc) < requires_secret < Vault < EXCUBITOR_AGENT_TOKEN
// then EXCUBITOR_SERVICE_VERSION / VITE_EXCUBITOR_SERVICE_VERSION, which nothing overrides.
// The result has the variables in the order Node's object spreads leave them.
#pragma once

#include "common/env.hpp"
#include "secrets/config_store.hpp"
#include "secrets/master_key.hpp"
#include "vault/vault_inject.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::process {

using Json = lapilli::Json;

struct InjectContext {
    const env::Reader* env = &env::process_reader();
    std::string cwd;
    std::string ars_root;
    /** catalog.global.env ({} when absent). */
    Json global_env = Json::object();
    /** topology_from_catalog(...) */
    Json topology = Json::object();
    secrets::ConfigStore* config = nullptr;
    secrets::MasterKeys* master_keys = nullptr;
    vault::Vault* vault = nullptr;
    /** Non-fatal problems (an unavailable secret-agent token). */
    std::vector<std::string>* warnings = nullptr;
    const vault::PeerSource* peer_source = nullptr;
    // Only from the supervised, authenticated Concordia path. Never part of a catalog.
    const Json* runtime_env = nullptr;
};

/** Which names a service must have and where each may come from. Names only, no values but the catalog's own. */
struct EnvRequirements {
    /** Required names (duplicates possible); each needs a Vault value unless `fixed`, `defaults` or `ephemeral` has it. */
    std::vector<std::string> keys;
    /** The public web settings the catalog's `env` pins; they win over the Vault. */
    Json fixed = Json::object();
    /**
     * Required names that the catalog's `env` or Excubitor's own values satisfy when neither Concordia nor
     * the Vault has them (process/public_env.hpp). The child receives exactly these values.
     */
    Json defaults = Json::object();
    /** Like `defaults`, but the value is not certain to be public, so it satisfies nothing. */
    std::set<std::string> refused;
    /** Handed over per run by Concordia; never read from the Vault. */
    std::set<std::string> ephemeral;
    /** Cernere itself: its keys never come from a peer. */
    bool bootstrap = false;
};

/**
 * The one definition of a service's env requirements, shared by resolve_inject_env and the preflight.
 * `infisical` as for required_env_keys; `provided` is provided_env() of the start. Throws like resolve_inject_env for a declaration it refuses.
 */
EnvRequirements env_requirements(const Json& service, const std::optional<Json>& infisical, const Json& provided);

/** Throws std::runtime_error (or a subclass) with the Node message when the service must not start. */
Json resolve_inject_env(const Json& service, const InjectContext& context);

/** vestigiumEnvFor: dirname(log_path), else VESTIGIUM_LOGS_DIR (resolved), else <cwd>/../logs. */
std::string vestigium_logs_dir(const Json& service, const env::Reader& env, const std::string& cwd);

} // namespace excubitor::process
