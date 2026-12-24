// Domain: update
// What npm found, sorted into safe, major and native (src/update/package-audit/{classify,native-detector,
// update-factory,aggregate,vulnerability}.ts). An update is
//   {scope, target, projects, packageName, current, wanted, latest, category, semverImpact, requiresRebuild,
//    nativeReasons, dependencyType, releaseNotes, releaseUrl}
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::package_audit {

using lapilli::Json;

/** Another major version, another minor one of 0.x, or a version that cannot be read. */
bool is_breaking_change(const std::optional<std::string>& current, const std::optional<std::string>& latest);

struct NativeDetection {
    bool requires_rebuild = false;
    /** In JavaScript's string order. */
    std::vector<std::string> reasons;
};
/** Whether the installed package is built for this Node: binding.gyp, a binary manifest, a build script or tool. */
NativeDetection detect_native(const std::optional<std::string>& package_dir);

/** A checkout with a package.json, and the projects in it. */
struct LocalTarget {
    std::string cwd;
    std::vector<std::string> projects;

    [[nodiscard]] std::string label() const;
};

/** nullopt when npm names no latest version. */
std::optional<Json> local_update(const LocalTarget& target, const std::string& package, const Json& entry);
std::optional<Json> global_update(const std::string& package, const Json& entry, const std::optional<std::string>& global_root);
/** A CLI the config names that npm does not list: `target` is its id. */
Json cli_update(const std::string& target, const std::string& package, const std::string& current, const std::string& latest, const NativeDetection& native);

/** The same package and versions once, with all of their projects; native first, then major, then safe. */
Json aggregate_updates(const Json& updates);
std::size_t count_category(const Json& updates, const std::string& category);

/** `npm audit --json` as [{packageName, severity, projects, range, fixVersion, isBreakingFix, advisoryTitles, advisoryUrls}]. */
Json vulnerabilities_of(const Json& audit, const std::vector<std::string>& projects);
/** The same vulnerability once; the worst first. */
Json aggregate_vulnerabilities(const Json& vulnerabilities);

} // namespace excubitor::package_audit
