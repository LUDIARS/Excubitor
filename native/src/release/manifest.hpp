// Domain: release
// What a distribution is made of (src/release/manifest.ts, plan.ts, identifier.ts): releases/<name>.yaml names the program that is started
// (primary), what goes with it (lib, cli, optional), how each is built and which paths of its repository are taken.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::release {

/** Fit for a file name: a letter or digit, then up to 63 of those and "._+-". */
bool is_identifier(const std::string& value);

struct ManifestFile {
    std::string name;
    std::string path;
};
/** The .yaml files of <root>/releases, by name. */
std::vector<ManifestFile> list_manifests(const std::string& root);
/** The path of one of them; nullopt when there is none of that name. */
std::optional<std::string> manifest_path(const std::string& root, const std::string& name);

/** The checked manifest with its defaults filled in, in the schema's order. Throws std::runtime_error. */
lapilli::Json parse_manifest(const lapilli::Json& raw);
lapilli::Json load_manifest(const std::string& path);

struct PlannedComponent {
    /** Its entry in the manifest. */
    lapilli::Json component;
    std::string code;
    std::string role;
    /** Empty when it is not known. */
    std::string repo_dir;
    /** app for the primary one, packages/<code> for the others. */
    std::string bundle_subdir;
};
struct Plan {
    std::vector<PlannedComponent> components;
    std::vector<std::string> errors;

    /** The others first, the primary one last. */
    [[nodiscard]] std::vector<const PlannedComponent*> build_order() const;
    [[nodiscard]] const PlannedComponent* primary() const;
};
/** Finds the repositories: a component's `path`, else the catalog's service of its code (`catalog` may be null). Builds nothing. */
Plan plan_release(const lapilli::Json& manifest, const lapilli::Json& catalog, const std::string& root);

/** {branch, commit, dirty} of a repository. */
lapilli::Json git_meta(const std::string& repo_dir);

} // namespace excubitor::release
