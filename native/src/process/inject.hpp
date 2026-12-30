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

/** Throws std::runtime_error (or a subclass) with the Node message when the service must not start. */
Json resolve_inject_env(const Json& service, const InjectContext& context);

/** vestigiumEnvFor: dirname(log_path), else VESTIGIUM_LOGS_DIR (resolved), else <cwd>/../logs. */
std::string vestigium_logs_dir(const Json& service, const env::Reader& env, const std::string& cwd);

} // namespace excubitor::process
