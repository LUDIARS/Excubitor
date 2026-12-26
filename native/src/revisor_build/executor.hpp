// Domain: federation
// Building for Revisor on a Mac (src/revisor-build/operation.ts, process.ts and the running half of revisor.ts). The
// site's own file says which tests of which repository may run here and what the machine is; a request can only name
// them. Their output is the build's log, 16 MiB at most, and nothing outlives the request's end.
#pragma once

#include "common/env.hpp"
#include "operations/runner.hpp"
#include "revisor_build/build_request.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::revisor_build {

struct BuildTest {
    std::string name;
    std::string cwd;
    std::string command;
    std::vector<std::string> args;
    long long timeout_ms = 0;
};

struct SiteConfig {
    Json environment;
    /** By repository. */
    std::vector<std::pair<std::string, std::vector<BuildTest>>> repositories;
};

/** Where this site keeps its builds, from the environment. */
struct ExecutorPlace {
    std::string site_config;
    std::string state;
};
/** Unset unless both are given (the state folder absolute) and this is a Mac. */
std::optional<ExecutorPlace> executor_place(const env::Reader& env, bool is_mac);

/** readSiteConfig. Throws. */
SiteConfig read_site_config(const std::string& path);
/** selectBuildTests: the tests the request names, as the site's file has them. Throws BuildError. */
std::vector<BuildTest> select_tests(const SiteConfig& config, const BuildRequest& request, bool is_mac, const std::string& arch);

/** "arm64", "x64", ...: process.arch */
std::string machine_arch();
bool runs_on_mac();

struct ExecutorDeps {
    const env::Reader* env = nullptr;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const Json& fields)> log;
    bool is_mac = runs_on_mac();
    std::string arch = machine_arch();
};

/** executeBuildOperation */
operations::Outcome execute_build(const operations::Job& job, const ExecutorDeps& deps);

/** revisorRoot: the checkout of Revisor here. Throws BuildError("revisor_checkout_unavailable"). */
std::string revisor_root(const Json& catalog);

} // namespace excubitor::revisor_build
