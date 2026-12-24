// Domain: update
// npm asked for its JSON (src/update/package-audit/npm-client.ts). npm is run through node itself and its
// npm-cli.js, never the npm.cmd shim, so no shell stands in between.
#pragma once

#include "common/env.hpp"
#include "process/exec_capture.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::package_audit {

using lapilli::Json;

struct NpmAnswer {
    std::optional<Json> value;
    /** Of a failure: npm_command_failed, npm_json_invalid or npm_global_root_failed, and why. */
    std::string code;
    std::string message;
};

/** A diagnostic without this computer's paths, tokens and URLs. `cwd` is shown as [audit-target]. */
std::string sanitize_diagnostic(const std::string& message, const std::string& cwd, const std::string& home);

class Npm {
public:
    /** Finds node on PATH, and npm-cli.js through EXCUBITOR_NPM_CLI, npm_execpath or beside node. Throws. */
    Npm(const env::Reader& env, std::chrono::milliseconds timeout, process::ExecCapture exec);

    /** {name: {current, wanted, latest, location, type}} */
    [[nodiscard]] NpmAnswer outdated(const std::string& cwd, bool global) const;
    [[nodiscard]] NpmAnswer audit(const std::string& cwd) const;
    /** {name: {version, resolved}} of the global packages. */
    [[nodiscard]] NpmAnswer global_packages(const std::string& cwd) const;
    /** The folder of the global packages, as a JSON string. */
    [[nodiscard]] NpmAnswer global_root(const std::string& cwd) const;
    /** A JSON string. */
    [[nodiscard]] NpmAnswer latest_version(const std::string& cwd, const std::string& package) const;
    /** {repository, homepage} */
    [[nodiscard]] NpmAnswer metadata(const std::string& cwd, const std::string& package, const std::string& version) const;

private:
    [[nodiscard]] process::ExecResult run(const std::string& cwd, std::vector<std::string> args) const;
    [[nodiscard]] NpmAnswer json(const std::string& cwd, std::vector<std::string> args, bool one_is_fine) const;

    std::string node_;
    std::string cli_;
    std::string home_;
    std::chrono::milliseconds timeout_;
    process::ExecCapture exec_;
};

} // namespace excubitor::package_audit
