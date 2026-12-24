// Domain: release
// Makes a distribution (src/release/orchestrator.ts, steps.ts, assemble.ts, archive.ts): build each component, copy what the manifest takes
// into <output_dir>/<name>-<version>, install its production modules there, write the starters and VERSION.json, and zip it.
#pragma once

#include "process/exec_capture.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>

namespace excubitor::release {

struct BuildOptions {
    /** Relative paths start here. */
    std::string root;
    /** For components without a path; may be null. */
    lapilli::Json catalog;
    /** Unset: the primary component's package.json, else 0.0.0. */
    std::optional<std::string> version = std::nullopt;
    bool skip_build = false;
    bool skip_install = false;
    bool skip_archive = false;
    std::string built_at;
    /** Runs a build step in a shell. */
    std::function<process::ExecResult(const std::string& command, const std::string& cwd)> run = {};
    /** Zips a folder's contents; the reason when it failed. */
    std::function<std::optional<std::string>(const std::string& bundle_dir, const std::string& zip_path)> archive = {};
};

/** {name, version, bundleDir, zipPath, errors, build, assemble, components, ok, stage}; stage tells how far it came. */
lapilli::Json build_release(const lapilli::Json& manifest, const BuildOptions& options);

/** With PowerShell's Compress-Archive on Windows, else with `zip`. */
std::optional<std::string> archive_bundle(const std::string& bundle_dir, const std::string& zip_path);

} // namespace excubitor::release
