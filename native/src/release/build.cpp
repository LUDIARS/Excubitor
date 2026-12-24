// Domain: release
#include "release/build.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "release/launcher.hpp"
#include "release/manifest.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <stdexcept>

namespace excubitor::release {
namespace {

using lapilli::Json;
namespace stdfs = std::filesystem;

constexpr const char* kProdInstall = "npm ci --omit=dev --no-audit --no-fund";
constexpr std::chrono::minutes kStepLimit{10};

stdfs::path path_of(const std::string& text) { return lapilli::fs::from_utf8(text); }

std::string last_part(const std::string& text) { return lapilli::text::js_slice(text, -2000); }

/** `version` of a package.json; nullopt when there is none. */
std::optional<Json> package_version(const std::string& repo_dir) {
    const auto text = lapilli::fs::read_file(path_of(node_path::join(repo_dir, "package.json")), 4u << 20);
    if (text.status != lapilli::fs::ReadStatus::ok) return std::nullopt;
    const auto package = lapilli::json::try_parse(text.bytes);
    const Json* version = package ? fields::member(*package, "version") : nullptr;
    return version == nullptr ? std::nullopt : std::optional(*version);
}

void copy_into(const std::string& from, const std::string& to) {
    stdfs::create_directories(path_of(to).parent_path());
    stdfs::copy(path_of(from), path_of(to), stdfs::copy_options::recursive | stdfs::copy_options::overwrite_existing | stdfs::copy_options::copy_symlinks);
}

void write_program(const std::string& path, const std::string& text) {
    lapilli::fs::write_file(path_of(path), text);
    using stdfs::perms;
    stdfs::permissions(path_of(path), perms::owner_all | perms::group_read | perms::group_exec | perms::others_read | perms::others_exec);
}

/** The steps up to the first that fails. */
Json run_steps(const PlannedComponent& component, const BuildOptions& options, std::optional<std::string>& failed) {
    Json steps = Json::array();
    for (const auto& step : fields::list(component.component, "build")) {
        const std::string command = step.get<std::string>();
        const auto result = options.run(command, component.repo_dir);
        Json entry = Json::object();
        entry["cmd"] = command;
        entry["ok"] = result.ok;
        entry["code"] = fields::or_null(result.code);
        entry["stderr"] = result.ok ? "" : last_part(result.stderr_text);
        steps.push_back(std::move(entry));
        if (result.ok) continue;
        failed = "component \"" + component.code + "\": build 失敗: " + command + " (code " + (result.code ? std::to_string(*result.code) : "null") + ")";
        break;
    }
    return steps;
}

Json assemble(const PlannedComponent& component, const std::string& bundle_dir, const BuildOptions& options) {
    const std::string target = node_path::join(bundle_dir, component.bundle_subdir);
    stdfs::create_directories(path_of(target));
    Json copied = Json::array();
    Json missing = Json::array();
    for (const auto& item : fields::list(component.component, "include")) {
        const std::string part = item.get<std::string>();
        const std::string source = node_path::join(component.repo_dir, part);
        const bool there = stdfs::exists(path_of(source));
        if (there) copy_into(source, node_path::join(target, part));
        (there ? copied : missing).push_back(part);
    }
    Json install = nullptr;
    if (fields::is_true(component.component, "prod_install") && !options.skip_install) {
        const auto result = options.run(kProdInstall, target);
        install = Json::object();
        install["ran"] = true;
        install["ok"] = result.ok;
        install["stderr"] = result.ok ? "" : last_part(result.stderr_text);
    }
    Json assembled = Json::object();
    assembled["code"] = component.code;
    assembled["bundleSubdir"] = component.bundle_subdir;
    assembled["copied"] = std::move(copied);
    assembled["missing"] = std::move(missing);
    assembled["prodInstall"] = std::move(install);
    return assembled;
}

std::vector<std::string> texts(const Json& list) { return list.get<std::vector<std::string>>(); }

/** start.*, bin/, README.txt and VERSION.json. */
void write_starters(const std::string& bundle_dir, const LauncherOptions& launcher, const Json& version_info) {
    lapilli::fs::write_file(path_of(node_path::join(bundle_dir, "start.bat")), start_bat(launcher));
    write_program(node_path::join(bundle_dir, "start.sh"), start_sh(launcher));
    lapilli::fs::write_file(path_of(node_path::join(bundle_dir, "README.txt")), readme(launcher));
    lapilli::fs::write_file(path_of(node_path::join(bundle_dir, "VERSION.json")), lapilli::json::stringify(version_info, 2));
    for (const auto& bin : launcher.cli_bins) {
        lapilli::fs::write_file(path_of(node_path::join(bundle_dir, "bin/" + bin.name + ".cmd")), shim_bat(bin, launcher.bundled_node));
        write_program(node_path::join(bundle_dir, "bin/" + bin.name), shim_sh(bin, launcher.bundled_node));
    }
}

/** With the defaults filled in. */
Json run_release(const Json& manifest, const BuildOptions& options) {
    const std::string name = manifest["name"].get<std::string>();
    Json result = Json::object();
    result["name"] = name;
    result["version"] = "";
    result["bundleDir"] = nullptr;
    result["zipPath"] = nullptr;
    result["errors"] = Json::array();
    result["build"] = Json::array();
    result["assemble"] = Json::array();
    result["components"] = Json::array();
    const auto stopped = [&result](const char* stage) {
        result["ok"] = false;
        result["stage"] = stage;
        return result;
    };
    auto& errors = result["errors"];

    // The names become part of paths: nothing runs or is written before they are known to be fit.
    if (!is_identifier(name)) errors.push_back("invalid manifest.name: expected release identifier");
    if (options.version && !is_identifier(*options.version)) errors.push_back("invalid version: expected release identifier");
    if (!errors.empty()) return stopped("plan");

    const Plan plan = plan_release(manifest, options.catalog, options.root);
    if (!plan.errors.empty()) {
        errors = plan.errors;
        return stopped("plan");
    }
    const Json version = options.version ? Json(*options.version) : package_version(plan.primary()->repo_dir).value_or("0.0.0");
    result["version"] = version;
    if (!version.is_string() || !is_identifier(version.get<std::string>())) {
        errors.push_back("invalid primary version: expected release identifier");
        return stopped("plan");
    }

    for (const PlannedComponent* component : plan.build_order()) {
        if (options.skip_build || fields::list(component->component, "build").empty()) continue;
        std::optional<std::string> failed;
        Json steps = run_steps(*component, options, failed);
        Json built = Json::object();
        built["code"] = component->code;
        built["steps"] = std::move(steps);
        result["build"].push_back(std::move(built));
        if (failed) {
            errors.push_back(*failed);
            return stopped("build");
        }
    }

    const std::string output_root = node_path::resolve(options.root, manifest["output_dir"].get<std::string>());
    const std::string bundle_dir = node_path::join(output_root, name + "-" + version.get<std::string>());
    stdfs::remove_all(path_of(bundle_dir));
    stdfs::create_directories(path_of(bundle_dir));
    result["bundleDir"] = bundle_dir;
    for (const auto& component : plan.components) {
        Json assembled = assemble(component, bundle_dir, options);
        if (!assembled["prodInstall"].is_null() && !fields::is_true(assembled["prodInstall"], "ok")) errors.push_back("component \"" + component.code + "\": prod install 失敗");
        result["assemble"].push_back(std::move(assembled));
    }

    LauncherOptions launcher;
    launcher.name = name;
    launcher.display_name = fields::text(manifest, "display_name").value_or(name);
    launcher.version = version.get<std::string>();
    launcher.start_cmd = manifest["start_command"]["cmd"].get<std::string>();
    launcher.start_args = texts(manifest["start_command"]["args"]);
    launcher.readme_notes = texts(manifest["readme_notes"]);
    if (const std::string node = fields::text_or_empty(manifest["runtime"], "node_path"); fields::is_true(manifest["runtime"], "bundle") && !node.empty()) {
        const std::string source = node_path::resolve(options.root, node);
#ifdef _WIN32
        const char* const file = "runtime/node.exe";
#else
        const char* const file = "runtime/node";
#endif
        launcher.bundled_node = stdfs::exists(path_of(source));
        if (launcher.bundled_node) copy_into(source, node_path::join(bundle_dir, file));
        else errors.push_back("runtime.node_path が存在しない: " + source);
    }
    for (const auto& component : plan.components) {
        if (component.role == "cli") launcher.cli_bins.push_back({fields::text_or_empty(component.component, "bin_name"), component.bundle_subdir, fields::text_or_empty(component.component, "bin_entry")});
        Json entry = Json::object();
        entry["code"] = component.code;
        entry["role"] = component.role;
        entry.update(git_meta(component.repo_dir));
        result["components"].push_back(std::move(entry));
    }
    Json version_info = Json::object();
    version_info["name"] = name;
    version_info["version"] = version;
    version_info["built_at"] = options.built_at;
    version_info["components"] = result["components"];
    write_starters(bundle_dir, launcher, version_info);

    if (!options.skip_archive) {
        const std::string zip = node_path::join(output_root, name + "-" + version.get<std::string>() + ".zip");
        if (const auto failed = options.archive(bundle_dir, zip)) errors.push_back("zip 化失敗: " + last_part(*failed));
        else result["zipPath"] = zip;
    }
    const bool ok = errors.empty();
    result["ok"] = ok;
    result["stage"] = "done";
    return result;
}

} // namespace

Json build_release(const Json& manifest, const BuildOptions& options) {
    BuildOptions filled = options;
    if (!filled.run) filled.run = [](const std::string& command, const std::string& cwd) { return process::exec_capture(command, {}, cwd, kStepLimit, true); };
    if (!filled.archive) filled.archive = archive_bundle;
    return run_release(manifest, filled);
}

std::optional<std::string> archive_bundle(const std::string& bundle_dir, const std::string& zip_path) {
    lapilli::process::Spec spec;
    spec.cwd = lapilli::fs::from_utf8(node_path::dirname(bundle_dir));
    spec.timeout = kStepLimit;
#ifdef _WIN32
    // The paths go over the environment: quotes and wildcards in them stay what they are.
    spec.argv = {"powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
                 "$ErrorActionPreference = 'Stop'; $paths = @(Get-ChildItem -LiteralPath $env:EXCUBITOR_ARCHIVE_SOURCE -Force | ForEach-Object { $_.FullName }); "
                 "Compress-Archive -LiteralPath $paths -DestinationPath $env:EXCUBITOR_ARCHIVE_DESTINATION -Force"};
    spec.env = {{"EXCUBITOR_ARCHIVE_SOURCE", bundle_dir}, {"EXCUBITOR_ARCHIVE_DESTINATION", zip_path}};
#else
    spec.argv = {"zip", "-rq", zip_path, "--", lapilli::fs::to_utf8(path_of(bundle_dir).filename())};
#endif
    const auto result = lapilli::process::run(spec);
    if (result.ok()) return std::nullopt;
    if (result.spawn_error) return "spawn " + spec.argv[0] + " " + result.spawn_error->errno_name;
    return result.err.empty() ? "exit " + std::to_string(result.exit_code) : result.err;
}

} // namespace excubitor::release
