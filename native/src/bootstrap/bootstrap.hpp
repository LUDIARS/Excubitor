// Domain: service-startup
// A service's first checkout on this site, and moving its data in or out (src/bootstrap/):
//   bootstrap     clone main (from GitHub, or from the asking site where GitHub cannot be reached), check the
//                 repository's own contract (excubitor.bootstrap.json), run its setup script, start the service
//   data-export   the service's own script writes <data>/transfers/<code>/<artifact>.bundle
//   data-import   its script reads <taildrop folder>/<artifact>.bundle, once the SHA-256 is the expected one
// The service must be in the catalog with this very repository and folder, with autostart off, and stopped. Its
// scripts run with the Node program this machine has; what they print is dropped, since it may hold secrets.
#pragma once

#include "common/env.hpp"
#include "local_control/service_adapter.hpp"
#include "operations/mesh_source.hpp"
#include "operations/runner.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::bootstrap {

using lapilli::Json;

/** One script of the service: false with the reason when it did not end well. */
struct HookResult {
    bool started = true;
    bool timed_out = false;
    int exit_code = 0;
};

struct Deps {
    const env::Reader* env = nullptr;
    /** Excubitor's own checkout (data/transfers). */
    std::string root;
    std::string ars_root;
    /** Reads the catalog afresh, since the clone may have brought it. Throws. */
    std::function<Json()> load_catalog;
    const local_control::ServiceAdapter* control = nullptr;
    process::ExecCapture exec;
    operations::MeshSourceDeps mesh;
    /** Runs `node <script> <args>` in `cwd` with these variables set. */
    std::function<HookResult(const std::string& script, const std::vector<std::string>& args, const std::string& cwd,
                             const std::vector<std::pair<std::string, std::string>>& env)> run_script;
    /** The service's own secret-agent token; throws without a master key. */
    std::function<std::string(const std::string& code)> service_token;
};

/** runBootstrapOperation; `existing` is the catalog's entry before the clone, or null. */
operations::Outcome run(const operations::Job& job, const Json* existing, const Deps& deps);

/** runBootstrapHook's program: no output kept, 15 minutes at most. */
HookResult run_node_script(const std::string& node, const std::string& script, const std::vector<std::string>& args, const std::string& cwd,
                           const std::vector<std::pair<std::string, std::string>>& env);

struct Manifest {
    std::string service;
    std::string setup;
    std::string export_script;
    std::string import_script;
};
/** readBootstrapManifest: excubitor.bootstrap.<code>.json, else excubitor.bootstrap.json. Throws std::runtime_error. */
Manifest read_manifest(const std::string& checkout, const std::string& code);
/** containedFile: the real path of a regular file inside `root`. Throws std::runtime_error. */
std::string contained_file(const std::string& root, const std::string& name);
/** bootstrapHookEnv: what a script needs to reach this Excubitor. Throws for an EXCUBITOR_PORT that is no port. */
std::vector<std::pair<std::string, std::string>> hook_env(const env::Reader& env, const std::optional<std::string>& service_token);

} // namespace excubitor::bootstrap
