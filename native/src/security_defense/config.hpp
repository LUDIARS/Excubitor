// Domain: intrusion
// data/security-defense.json (src/security-defense/config.ts): what is watched on this machine and when the day is reported.
// Without the file it only observes, with the limits written here.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <string>
#include <vector>

namespace excubitor::security_defense {

using Json = lapilli::Json;

struct ServiceLimits {
    std::string service;
    std::vector<std::string> auth_paths;
    long long requests_per_minute = 600;
    long long auth_failures_per_minute = 20;
    long long not_found_per_minute = 60;
    /** Named in the file, not only added because a public route leads to it. */
    bool configured = false;
};

struct Config {
    /** Else it only observes. */
    bool enforce = false;
    int daily_hour_jst = 9;
    long long block_seconds = 60;
    std::vector<ServiceLimits> services;
    std::vector<std::string> watch_paths;
};

/** Throws std::runtime_error with the first problem. */
Config parse_config(const Json& document);
/** EXCUBITOR_SECURITY_DEFENSE_CONFIG, else <root>/data/security-defense.json, which may be missing. Throws. */
Config read_config(const env::Reader& env, const std::string& root);
/** The services public routes lead to are watched too, each once. */
void add_services(Config& config, const std::vector<std::string>& codes);

} // namespace excubitor::security_defense
